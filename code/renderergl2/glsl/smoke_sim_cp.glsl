// Volumetric smoke simulation step (cg_smoke 2), compute shader.
//
// One dispatch advances the grid by one fixed step of game time:
//   - semi-Lagrangian advection of velocity, density and temperature,
//   - dissipation of density and cooling of temperature,
//   - buoyancy (hot smoke rises, dense smoke sinks a little),
//   - curl noise turbulence where there is smoke,
//   - injection of the missile trails as capsules of hot, dense smoke.
// The grid follows the camera; u_Shift is how many voxels it moved since the
// previous step, so the old contents are read from their new position.
//
// Hooks for later rounds: u_Obstacle is the solid world (0 free, 1 solid,
// all free for now) and the velocity field is where players, missiles and
// explosions will push the smoke.

layout(local_size_x = 8, local_size_y = 8, local_size_z = 4) in;

layout(rgba16f, binding = 0) writeonly uniform image3D u_OutVelocity;
layout(rg16f,   binding = 1) writeonly uniform image3D u_OutScalar;

uniform sampler3D u_Velocity;       // previous step, world units per second
uniform sampler3D u_Scalar;         // r: density, g: temperature
uniform sampler3D u_Noise;          // tiling noise, rgb independent channels
uniform sampler3D u_Obstacle;

uniform ivec3 u_GridSize;
uniform vec3  u_GridMin;            // world position of the grid corner
uniform float u_VoxelSize;
uniform ivec3 u_Shift;
uniform vec4  u_Step;               // x: dt, y: time, z: density keep per step, w: heat keep per step
uniform vec4  u_Forces;             // x: buoyancy, y: weight, z: turbulence, w: velocity keep per step
uniform int   u_Clear;

#define MAX_SMOKE_SOURCES 32
uniform int  u_NumSources;
uniform vec4 u_Sources[MAX_SMOKE_SOURCES * 3];

vec3 curlNoise(vec3 p)
{
	const float e = 0.04;
	vec3 dx = texture(u_Noise, p + vec3(e, 0, 0)).rgb - texture(u_Noise, p - vec3(e, 0, 0)).rgb;
	vec3 dy = texture(u_Noise, p + vec3(0, e, 0)).rgb - texture(u_Noise, p - vec3(0, e, 0)).rgb;
	vec3 dz = texture(u_Noise, p + vec3(0, 0, e)).rgb - texture(u_Noise, p - vec3(0, 0, e)).rgb;
	return vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x) / (2.0 * e);
}

void main()
{
	ivec3 id = ivec3(gl_GlobalInvocationID);
	if (any(greaterThanEqual(id, u_GridSize)))
		return;

	if (u_Clear != 0)
	{
		imageStore(u_OutVelocity, id, vec4(0.0));
		imageStore(u_OutScalar, id, vec4(0.0));
		return;
	}

	vec3 invSize = 1.0 / vec3(u_GridSize);
	vec3 cell = vec3(id) + 0.5;
	vec3 world = u_GridMin + cell * u_VoxelSize;
	float dt = u_Step.x;

	// where this voxel was in the grid of the previous step
	vec3 prev = cell + vec3(u_Shift);
	vec3 vel = texture(u_Velocity, prev * invSize).xyz;
	vec3 from = prev - vel * (dt / u_VoxelSize);

	vel = texture(u_Velocity, from * invSize).xyz;
	vec2 s = texture(u_Scalar, from * invSize).rg;

	s.r *= u_Step.z;
	s.g *= u_Step.w;

	// hot smoke rises, and the heat bleeds into the air around it
	vel.z += (u_Forces.x * s.g - u_Forces.y * s.r) * dt;

	if (s.r > 0.002)
	{
		vec3 np = world * (1.0 / 1536.0) + vec3(0.0, 0.0, u_Step.y * 0.02);
		vel += curlNoise(np) * (u_Forces.z * dt * min(s.r * 4.0, 1.0));
	}

	vel *= u_Forces.w;

	// trail sources: capsule from a to b, gaussian across
	for (int i = 0; i < u_NumSources; i++)
	{
		vec4 sa = u_Sources[i * 3 + 0];   // a, radius
		vec4 sb = u_Sources[i * 3 + 1];   // b, density
		vec4 sv = u_Sources[i * 3 + 2];   // velocity, heat
		vec3 ab = sb.xyz - sa.xyz;
		float t = clamp(dot(world - sa.xyz, ab) / max(dot(ab, ab), 0.0001), 0.0, 1.0);
		vec3 off = world - (sa.xyz + ab * t);
		float d2 = dot(off, off) / (sa.w * sa.w);
		if (d2 < 4.0)
		{
			float w = exp(-d2 * 1.5);
			s.r += sb.w * w;
			s.g += sv.w * w;
			// the puff expands away from the trail and keeps a little of
			// the missile's speed
			vec3 radial = off / max(length(off), 0.001);
			vel = mix(vel, sv.xyz, w * 0.5) + radial * (w * sa.w * 1.5);
		}
	}

	// world solids hold no smoke and stop it
	float solid = texture(u_Obstacle, cell * invSize).r;
	vel *= 1.0 - solid;
	s *= 1.0 - solid;

	// the edge of the grid is open: smoke leaving it is gone
	if (any(equal(id, ivec3(0))) || any(equal(id, u_GridSize - 1)))
	{
		vel = vec3(0.0);
		s = vec2(0.0);
	}

	s = clamp(s, vec2(0.0), vec2(2.0, 1.0));
	vel = clamp(vel, vec3(-2000.0), vec3(2000.0));

	imageStore(u_OutVelocity, id, vec4(vel, 0.0));
	imageStore(u_OutScalar, id, vec4(s, 0.0, 0.0));
}
