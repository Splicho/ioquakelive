// Volumetric smoke simulation (cg_smoke 2), compute shaders.
//
// tr_smoke.c compiles this file several times with a different PASS:
//
//   PASS_CLEAR    zero a grid.
//   PASS_STEP     one fixed step of game time: semi-Lagrangian advection of
//                 velocity, density and temperature, dissipation, buoyancy,
//                 curl noise and vorticity confinement, trail injection, and
//                 what moves through the smoke (players and missiles push it,
//                 missiles punch a tunnel and shed a swirling wake,
//                 explosions heat it, rail slugs cut it).  With
//                 r_smokeTurbulence the velocity's w carries how young the
//                 smoke is, so the turbulence can grow as a trail ages, and
//                 players leave a swirling wake too.
//   PASS_DIVERGENCE  divergence and curl of the new velocity.  Explosions
//                 add a divergence source here, so the pressure solve makes
//                 them blow the smoke outwards.
//   PASS_RESTRICT the divergence on a grid of half the resolution: each
//                 coarse cell averages its eight free children.
//   PASS_JACOBI_COARSE  one Jacobi iteration on the coarse grid.  Most of
//                 the pressure solve happens here, on an eighth of the
//                 voxels; walls are the cells that are mostly solid.
//   PASS_PROLONG  the coarse pressure, read back trilinearly, as the start
//                 of the full resolution iterations.
//   PASS_JACOBI   one Jacobi iteration of the pressure Poisson equation at
//                 full resolution, for the detail the coarse grid misses.
//   PASS_PROJECT  subtract the pressure gradient: the flow goes around
//                 players and walls instead of piling up in them.  When
//                 the preset runs no full resolution iterations it reads
//                 the coarse pressure directly.
//   PASS_LIGHT    once a frame: the light that reaches each voxel (light
//                 grid, sun shadow and self-shadowing towards the dominant
//                 light, dynamic lights, the missiles' motors), so the ray
//                 march only has to read it back.  With r_smokeTurbulence
//                 its alpha says how hard the smoke swirls there (from the
//                 curl of the last step), for the detail of the march.  The light volume can be
//                 coarser than the grid (half the resolution by default).
//   PASS_OCCUPANCY  after the steps: the most density in each cell of
//                 SMOKE_OCC_CELL^3 voxels and the voxels one past its sides,
//                 all a trilinear read inside the cell can reach.  The ray
//                 march hops over the cells where that is too thin to show.
//
// The grid follows the camera in steps of 8 voxels; u_Shift is how far it
// moved since the previous step, so old contents are read from their new
// place.  The solid world comes from the BSP brushes as a toroidal 3D
// texture in world voxel coordinates (u_Obstacle, 0 free, 1 solid).
// The pressure passes only run over the box that can hold smoke.

#if PASS == PASS_CLEAR || PASS == PASS_STEP || PASS == PASS_JACOBI || PASS == PASS_DIVERGENCE || PASS == PASS_PROJECT || PASS == PASS_PROLONG
layout(local_size_x = 8, local_size_y = 8, local_size_z = 4) in;
#else
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
#endif

uniform ivec3 u_GridSize;
uniform vec3  u_GridMin;            // world position of the grid corner
uniform float u_VoxelSize;
uniform ivec3 u_BoxMin;             // the voxels this dispatch covers
uniform ivec3 u_BoxMax;
uniform ivec3 u_ObstacleOrigin;     // grid corner in the toroidal obstacle texture

uniform sampler3D u_Obstacle;

float solidAt(ivec3 c)
{
	ivec3 size = textureSize(u_Obstacle, 0);
	if (size.x < 2)
		return 0.0;
	return texelFetch(u_Obstacle, (c + u_ObstacleOrigin) % size, 0).r;
}

bool outside(ivec3 c)
{
	return any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, u_GridSize));
}

ivec3 cellId()
{
	return ivec3(gl_GlobalInvocationID) + u_BoxMin;
}

// ---------------------------------------------------------------------------
#if PASS == PASS_CLEAR

layout(rgba16f, binding = 0) writeonly uniform image3D u_OutVelocity;
layout(rg16f,   binding = 1) writeonly uniform image3D u_OutScalar;

void main()
{
	ivec3 id = cellId();
	if (any(greaterThanEqual(id, u_BoxMax)))
		return;
	imageStore(u_OutVelocity, id, vec4(0.0));
	imageStore(u_OutScalar, id, vec4(0.0));
}

// ---------------------------------------------------------------------------
#elif PASS == PASS_STEP

layout(rgba16f, binding = 0) writeonly uniform image3D u_OutVelocity;
layout(rg16f,   binding = 1) writeonly uniform image3D u_OutScalar;

uniform sampler3D u_Velocity;       // previous step, world units per second
uniform sampler3D u_Scalar;         // r: density, g: temperature
uniform sampler3D u_Noise;          // tiling noise, rgb independent channels
uniform sampler3D u_Curl;           // xyz: curl of the last step, w: divergence

uniform ivec3 u_Shift;
uniform ivec3 u_ActiveMin;          // smoke can only be in here
uniform ivec3 u_ActiveMax;
uniform ivec3 u_KeepMin;            // and outside this it is about to be cut away
uniform ivec3 u_KeepMax;
uniform vec4  u_Step;               // x: dt, y: time, z: density keep per step, w: heat keep per step
uniform vec4  u_Forces;             // x: buoyancy, y: weight, z: turbulence, w: velocity keep per step
uniform vec4  u_Interact;           // x: vorticity confinement, y: interaction strength, z: keep per step of fading smoke
uniform vec4  u_Turbulence;         // x: r_smokeTurbulence (0 off), y: youth (velocity w) kept per step

#define MAX_SMOKE_SOURCES 32
uniform int  u_NumSources;
uniform vec4 u_Sources[MAX_SMOKE_SOURCES * 3];

// players and missiles: a capsule a..b of radius r moving at v
#define MAX_SMOKE_MOVERS 24
uniform int  u_NumMovers;
uniform vec4 u_Movers[MAX_SMOKE_MOVERS * 3];      // a, radius | b, kind | velocity, unused

// explosions and rail shots
#define MAX_SMOKE_IMPULSES 8
uniform int  u_NumImpulses;
uniform vec4 u_Impulses[MAX_SMOKE_IMPULSES * 3];  // a, radius | b, kind | strength, age (s), unused

vec3 curlNoise(vec3 p)
{
	const float e = 0.04;
	vec3 dx = texture(u_Noise, p + vec3(e, 0, 0)).rgb - texture(u_Noise, p - vec3(e, 0, 0)).rgb;
	vec3 dy = texture(u_Noise, p + vec3(0, e, 0)).rgb - texture(u_Noise, p - vec3(0, e, 0)).rgb;
	vec3 dz = texture(u_Noise, p + vec3(0, 0, e)).rgb - texture(u_Noise, p - vec3(0, 0, e)).rgb;
	return vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x) / (2.0 * e);
}

// closest point parameter of p on the segment a..b
float segmentT(vec3 p, vec3 a, vec3 b)
{
	vec3 ab = b - a;
	return clamp(dot(p - a, ab) / max(dot(ab, ab), 0.0001), 0.0, 1.0);
}

void main()
{
	ivec3 id = cellId();
	if (any(greaterThanEqual(id, u_GridSize)))
		return;

	// nothing lives outside the active box; a grid that moved still has to
	// carry everything over
	if (u_Shift == ivec3(0) && (any(lessThan(id, u_ActiveMin)) || any(greaterThanEqual(id, u_ActiveMax))))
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

	vec4 vy = texture(u_Velocity, from * invSize);
	vel = vy.xyz;
	vec2 s = texture(u_Scalar, from * invSize).rg;

	// how young the smoke here is: 1 where a trail just left it, fading
	// over about half a second; it rides with the flow like the density
	float turb = u_Turbulence.x;
	float youth = clamp(vy.w * u_Turbulence.y, 0.0, 1.0);

	s.r *= u_Step.z;
	s.g *= u_Step.w;

	// fade out what will soon be outside the active box, more the farther
	// out it is, so there is no seam where the fading starts
	vec3 outKeep = max(vec3(u_KeepMin) - cell, cell - vec3(u_KeepMax));
	float fadeOut = clamp(max(max(outKeep.x, outKeep.y), outKeep.z) / 3.0, 0.0, 1.0);
	s.r *= mix(1.0, u_Interact.z, fadeOut);

	// hot smoke rises, and the heat bleeds into the air around it
	vel.z += (u_Forces.x * s.g - u_Forces.y * s.r) * dt;

	if (s.r > 0.002)
	{
		float thick = min(s.r * 4.0, 1.0);
		vec3 np = world * (1.0 / 1536.0) + vec3(0.0, 0.0, u_Step.y * 0.02);
		float stir = 1.0;
		float confine = u_Interact.x;
		if (turb > 0.0)
		{
			// a trail is tight near the missile and breaks up into eddies as
			// it ages: the stirring grows with age, and a finer octave of
			// it, which churns faster, takes over at the tail
			float age = 1.0 - youth;
			stir = max(0.25, 1.0 + turb * (0.8 * age - 0.45 * youth));
			confine *= 1.0 + turb * age * 1.5;
			vec3 fp = world * (1.0 / 384.0) + vec3(u_Step.y * 0.07, 0.0, u_Step.y * 0.12);
			vel += curlNoise(fp) * (u_Forces.z * 3.5 * turb * age * age * dt * min(s.r * 10.0, 1.0));
		}
		vel += curlNoise(np) * (u_Forces.z * stir * dt * thick);

		// vorticity confinement: feed back the small swirls the coarse
		// grid and the advection smear away
		ivec3 pc = ivec3(prev);
		if (confine > 0.0 && !outside(pc - 1) && !outside(pc + 1))
		{
			vec4 c = texelFetch(u_Curl, pc, 0);
			vec3 grad = vec3(
				length(texelFetch(u_Curl, pc + ivec3(1, 0, 0), 0).xyz) - length(texelFetch(u_Curl, pc - ivec3(1, 0, 0), 0).xyz),
				length(texelFetch(u_Curl, pc + ivec3(0, 1, 0), 0).xyz) - length(texelFetch(u_Curl, pc - ivec3(0, 1, 0), 0).xyz),
				length(texelFetch(u_Curl, pc + ivec3(0, 0, 1), 0).xyz) - length(texelFetch(u_Curl, pc - ivec3(0, 0, 1), 0).xyz));
			float gl = length(grad);
			if (gl > 0.0001)
				vel += cross(grad / gl, c.xyz) * (confine * u_VoxelSize * dt);
		}
	}

	vel *= u_Forces.w;

	// trail sources: capsule from a to b, gaussian across
	for (int i = 0; i < u_NumSources; i++)
	{
		vec4 sa = u_Sources[i * 3 + 0];   // a, radius
		vec4 sb = u_Sources[i * 3 + 1];   // b, density
		vec4 sv = u_Sources[i * 3 + 2];   // velocity, heat
		vec3 off = world - mix(sa.xyz, sb.xyz, segmentT(world, sa.xyz, sb.xyz));
		float d2 = dot(off, off) / (sa.w * sa.w);
		if (d2 < 4.0)
		{
			float w = exp(-d2 * 1.5);
			s.r += sb.w * w;
			s.g += sv.w * w;
			if (turb > 0.0)
				youth = max(youth, min(w * 2.5, 1.0));
			// the puff expands away from the trail and keeps a little of
			// the missile's speed
			vec3 radial = off / max(length(off), 0.001);
			vel = mix(vel, sv.xyz, w * 0.5) + radial * (w * sa.w * 1.5);
		}
	}

	float strength = u_Interact.y;

	// players and missiles
	for (int i = 0; i < u_NumMovers; i++)
	{
		vec4 ma = u_Movers[i * 3 + 0];
		vec4 mb = u_Movers[i * 3 + 1];
		vec3 mv = u_Movers[i * 3 + 2].xyz;
		float r = ma.w;
		float t = segmentT(world, ma.xyz, mb.xyz);
		vec3 off = world - mix(ma.xyz, mb.xyz, t);
		float d = length(off);

		// (turbulence makes the wakes longer: they reach further out)
		if (d > r * (6.0 + 5.0 * turb))
			continue;

		// inside the body the air moves with it; at the skin it is
		// dragged along
		float inside = 1.0 - smoothstep(r * 0.8, r * 1.3, d);
		vel = mix(vel, mv, inside * strength);

		float speed = length(mv);

		if (mb.w < 1.5)
		{
			// a player: the smoke is shoved out of the body
			s.r *= 1.0 - inside * 0.3 * strength;

			// and the air behind a running player rolls up into eddies
			// that shed to one side then the other (a vortex street),
			// stirring the smoke it passes through into turbulence
			float hspeed = length(mv.xy);
			if (turb > 0.0 && hspeed > 40.0)
			{
				vec3 dir = vec3(mv.xy / hspeed, 0.0);
				float behind = -dot(off, dir);
				vec3 side = off + dir * behind;
				float rd = length(side);
				float len = r * (5.0 + 2.0 * turb);
				if (behind > -r && behind < len)
				{
					float wake = (1.0 - smoothstep(len * 0.5, len, behind)) * exp(-(rd * rd) / (r * r * 3.0));
					vec3 lateral = vec3(-dir.y, dir.x, 0.0);
					float roll = sin(behind / r * 1.6 + sign(dot(side, lateral)) * 1.5708);
					float k = min(hspeed, 900.0) * wake * strength * turb;
					vel += (dir * 0.15 + lateral * 0.22 * roll) * k;
					vel.z += 0.06 * k * cos(behind / r * 1.1);
					// what it stirred is no longer a tight young trail
					youth *= 1.0 - min(wake * turb, 1.0) * 0.8;
				}
			}
			continue;
		}

		// a missile: the step's sweep a..b is the tunnel it punched
		s.r *= 1.0 - inside * 0.9 * strength;
		s.g += inside * 0.15 * strength;

		// its wake: air dragged along behind it, rolling up into swirls
		// that turn one way then the other down the trail; with turbulence
		// it reaches further back and, away from the missile (so the trail
		// stays tight near it), rolls harder the faster the missile flies
		if (speed > 1.0)
		{
			vec3 dir = mv / speed;
			vec3 rel = world - mb.xyz;
			float behind = -dot(rel, dir);
			vec3 side = rel + dir * behind;
			float rd = length(side);
			float fast = turb * clamp(speed / 1000.0, 0.5, 1.6);
			if (behind > -r && behind < r * (10.0 + 4.0 * fast))
			{
				float wake = exp(-max(behind, 0.0) / (r * (4.0 + 1.5 * fast))) * exp(-(rd * rd) / (r * r * 4.0));
				vec3 tangent = cross(dir, side / max(rd, 0.001));
				float far = fast * smoothstep(r * 2.0, r * 7.0, behind);
				float roll = sin(behind / r * 1.3) + 0.6 * far * sin(behind / r * 3.1 + 1.0);
				vel += (dir * 0.12 + tangent * (0.18 + 0.1 * far) * roll) * (speed * wake * strength);
				// and the bow pushes it aside
				if (behind < 0.0)
					vel += side / max(rd, 0.001) * (speed * 0.1 * wake * strength);
			}
		}
	}

	// explosions and rails
	for (int i = 0; i < u_NumImpulses; i++)
	{
		vec4 ia = u_Impulses[i * 3 + 0];
		vec4 ib = u_Impulses[i * 3 + 1];
		vec4 ip = u_Impulses[i * 3 + 2];
		float r = ia.w;

		if (ib.w < 1.5)
		{
			// explosion: a short burst of heat; the push is a divergence
			// source in the pressure solve
			vec3 off = world - ia.xyz;
			float d2 = dot(off, off) / (r * r);
			if (d2 < 2.0 && ip.y < 0.12)
			{
				float w = exp(-d2 * 3.0) * ip.x * strength;
				s.g += w * 0.2;
				vel += off / max(length(off), 0.001) * (w * 400.0 * dt / 0.016);
			}
		}
		else
		{
			// rail: a thin line through the smoke, cut and blown open
			vec3 off = world - mix(ia.xyz, ib.xyz, segmentT(world, ia.xyz, ib.xyz));
			float d = length(off);
			if (d < r * 3.0 && ip.y < 0.08)
			{
				float w = exp(-(d * d) / (r * r)) * ip.x * strength;
				s.r *= 1.0 - w * 0.5;
				vel += off / max(d, 0.001) * (w * 260.0);
			}
		}
	}

	// world solids hold no smoke and stop it
	float solid = solidAt(id);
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

	imageStore(u_OutVelocity, id, vec4(vel, s.r > 0.0 ? youth : 0.0));
	imageStore(u_OutScalar, id, vec4(s, 0.0, 0.0));
}

// ---------------------------------------------------------------------------
#elif PASS == PASS_DIVERGENCE

layout(rgba16f, binding = 2) writeonly uniform image3D u_OutCurl;

uniform sampler3D u_Velocity;

#define MAX_SMOKE_IMPULSES 8
uniform int  u_NumImpulses;
uniform vec4 u_Impulses[MAX_SMOKE_IMPULSES * 3];
uniform vec4 u_Interact;

vec3 velAt(ivec3 c)
{
	// walls and the grid edge: still air
	if (outside(c) || solidAt(c) > 0.5)
		return vec3(0.0);
	return texelFetch(u_Velocity, c, 0).xyz;
}

void main()
{
	ivec3 id = cellId();
	if (any(greaterThanEqual(id, u_BoxMax)))
		return;

	vec3 xp = velAt(id + ivec3(1, 0, 0)), xm = velAt(id - ivec3(1, 0, 0));
	vec3 yp = velAt(id + ivec3(0, 1, 0)), ym = velAt(id - ivec3(0, 1, 0));
	vec3 zp = velAt(id + ivec3(0, 0, 1)), zm = velAt(id - ivec3(0, 0, 1));
	float h2 = 0.5 / u_VoxelSize;

	float div = ((xp.x - xm.x) + (yp.y - ym.y) + (zp.z - zm.z)) * h2;
	vec3 curl = vec3((yp.z - ym.z) - (zp.y - zm.y),
	                 (zp.x - zm.x) - (xp.z - xm.z),
	                 (xp.y - xm.y) - (yp.x - ym.x)) * h2;

	// explosions: the air in the fireball expands, fast at first
	vec3 world = u_GridMin + (vec3(id) + 0.5) * u_VoxelSize;
	for (int i = 0; i < u_NumImpulses; i++)
	{
		vec4 ia = u_Impulses[i * 3 + 0];
		vec4 ib = u_Impulses[i * 3 + 1];
		vec4 ip = u_Impulses[i * 3 + 2];
		if (ib.w > 1.5 || ip.y > 0.2)
			continue;
		vec3 off = world - ia.xyz;
		float d2 = dot(off, off) / (ia.w * ia.w);
		float env = 1.0 - ip.y / 0.2;
		div -= 45.0 * env * env * exp(-d2 * 2.0) * ip.x * u_Interact.y;
	}

	imageStore(u_OutCurl, id, vec4(curl, div));
}

// ---------------------------------------------------------------------------
#elif PASS == PASS_JACOBI

layout(r16f, binding = 3) writeonly uniform image3D u_OutPressure;

uniform sampler3D u_Pressure;
uniform sampler3D u_Curl;           // w: divergence

float pAt(ivec3 c, float self)
{
	// open at the edge of the box, closed at walls
	if (any(lessThan(c, u_BoxMin)) || any(greaterThanEqual(c, u_BoxMax)))
		return 0.0;
	if (solidAt(c) > 0.5)
		return self;
	return texelFetch(u_Pressure, c, 0).r;
}

void main()
{
	ivec3 id = cellId();
	if (any(greaterThanEqual(id, u_BoxMax)))
		return;

	float self = texelFetch(u_Pressure, id, 0).r;
	float sum = pAt(id + ivec3(1, 0, 0), self) + pAt(id - ivec3(1, 0, 0), self)
	          + pAt(id + ivec3(0, 1, 0), self) + pAt(id - ivec3(0, 1, 0), self)
	          + pAt(id + ivec3(0, 0, 1), self) + pAt(id - ivec3(0, 0, 1), self);
	float div = texelFetch(u_Curl, id, 0).w;

	imageStore(u_OutPressure, id, vec4((sum - div * u_VoxelSize * u_VoxelSize) / 6.0));
}

// ---------------------------------------------------------------------------
#elif PASS == PASS_RESTRICT

layout(rg16f, binding = 5) writeonly uniform image3D u_OutCoarse;

uniform sampler3D u_Curl;           // w: divergence, valid in the active box
uniform ivec3 u_ActiveMin;          // the box the divergence pass covered
uniform ivec3 u_ActiveMax;

void main()
{
	ivec3 id = cellId();
	if (any(greaterThanEqual(id, u_BoxMax)))
		return;

	float div = 0.0, free = 0.0;
	for (int i = 0; i < 8; i++)
	{
		ivec3 c = id * 2 + ivec3(i & 1, (i >> 1) & 1, i >> 2);
		if (outside(c) || solidAt(c) > 0.5)
			continue;
		free += 1.0;
		// past the box the air is still
		if (all(greaterThanEqual(c, u_ActiveMin)) && all(lessThan(c, u_ActiveMax)))
			div += texelFetch(u_Curl, c, 0).w;
	}

	imageStore(u_OutCoarse, id, vec4(free > 0.0 ? div / free : 0.0, free / 8.0, 0.0, 0.0));
}

// ---------------------------------------------------------------------------
#elif PASS == PASS_JACOBI_COARSE

layout(r16f, binding = 3) writeonly uniform image3D u_OutPressure;

uniform sampler3D u_Pressure;       // coarse, last iteration
uniform sampler3D u_Coarse;         // r: divergence, g: free part of the cell

float pAt(ivec3 c, float self)
{
	if (any(lessThan(c, u_BoxMin)) || any(greaterThanEqual(c, u_BoxMax)))
		return 0.0;
	if (texelFetch(u_Coarse, c, 0).g < 0.5)
		return self;
	return texelFetch(u_Pressure, c, 0).r;
}

void main()
{
	ivec3 id = cellId();
	if (any(greaterThanEqual(id, u_BoxMax)))
		return;

	float self = texelFetch(u_Pressure, id, 0).r;
	float sum = pAt(id + ivec3(1, 0, 0), self) + pAt(id - ivec3(1, 0, 0), self)
	          + pAt(id + ivec3(0, 1, 0), self) + pAt(id - ivec3(0, 1, 0), self)
	          + pAt(id + ivec3(0, 0, 1), self) + pAt(id - ivec3(0, 0, 1), self);
	float h = 2.0 * u_VoxelSize;

	imageStore(u_OutPressure, id, vec4((sum - texelFetch(u_Coarse, id, 0).r * h * h) / 6.0));
}

// ---------------------------------------------------------------------------
#elif PASS == PASS_PROLONG

layout(r16f, binding = 3) writeonly uniform image3D u_OutPressure;

uniform sampler3D u_Pressure;       // coarse, filtered

void main()
{
	ivec3 id = cellId();
	if (any(greaterThanEqual(id, u_BoxMax)))
		return;

	// a fine cell centre in the coarse texture is at the same normalised spot
	imageStore(u_OutPressure, id, vec4(texture(u_Pressure, (vec3(id) + 0.5) / vec3(u_GridSize)).r));
}

// ---------------------------------------------------------------------------
#elif PASS == PASS_PROJECT

layout(rgba16f, binding = 0) uniform image3D u_InOutVelocity;

uniform sampler3D u_Pressure;
uniform int u_PressureMode;         // 0: full resolution, 1: the coarse grid, filtered

float pressure(ivec3 c)
{
	if (u_PressureMode != 0)
		return texture(u_Pressure, (vec3(c) + 0.5) / vec3(u_GridSize)).r;
	return texelFetch(u_Pressure, c, 0).r;
}

float pAt(ivec3 c, float self)
{
	if (any(lessThan(c, u_BoxMin)) || any(greaterThanEqual(c, u_BoxMax)))
		return 0.0;
	if (solidAt(c) > 0.5)
		return self;
	return pressure(c);
}

void main()
{
	ivec3 id = cellId();
	if (any(greaterThanEqual(id, u_BoxMax)))
		return;
	if (any(equal(id, ivec3(0))) || any(equal(id, u_GridSize - 1)))
		return;

	float self = pressure(id);
	vec3 grad = vec3(pAt(id + ivec3(1, 0, 0), self) - pAt(id - ivec3(1, 0, 0), self),
	                 pAt(id + ivec3(0, 1, 0), self) - pAt(id - ivec3(0, 1, 0), self),
	                 pAt(id + ivec3(0, 0, 1), self) - pAt(id - ivec3(0, 0, 1), self)) * (0.5 / u_VoxelSize);

	vec4 v = imageLoad(u_InOutVelocity, id);
	v.xyz = clamp(v.xyz - grad, vec3(-2000.0), vec3(2000.0));
	imageStore(u_InOutVelocity, id, v);
}

// ---------------------------------------------------------------------------
#elif PASS == PASS_LIGHT

layout(rgba16f, binding = 4) writeonly uniform image3D u_OutLight;

uniform sampler3D u_Scalar;

uniform sampler3D u_GridAmbient;
uniform sampler3D u_GridDirected;
uniform sampler3D u_GridDir;
uniform vec3 u_GridScale;
uniform vec3 u_GridOffset;
uniform vec4 u_LightParams;          // x: grid present, y: light scale, z: ambient floor, w: shadowed directed

uniform sampler2DShadow u_ShadowMap;
uniform sampler2DShadow u_ShadowMap2;
uniform sampler2DShadow u_ShadowMap3;
uniform sampler2DShadow u_ShadowMap4;
uniform mat4 u_ShadowMvp;
uniform mat4 u_ShadowMvp2;
uniform mat4 u_ShadowMvp3;
uniform mat4 u_ShadowMvp4;
uniform vec4 u_SunParams;            // x: shadows on, y: add sun explicitly, z: self shadow strength
uniform vec3 u_SunDir;
uniform vec3 u_SunColor;

uniform vec3 u_ViewOrigin;
uniform vec4 u_MarchParams;          // y: extinction per density per unit

#define MAX_SMOKE_DLIGHTS 16
uniform int  u_NumDlights;
uniform vec4 u_Dlights[MAX_SMOKE_DLIGHTS];        // xyz origin, w radius
uniform vec4 u_DlightColors[MAX_SMOKE_DLIGHTS];   // rgb, w unused

#define MAX_SMOKE_HEADS 16
uniform int  u_NumHeads;
uniform vec4 u_Heads[MAX_SMOKE_HEADS];   // missiles in flight: xyz, radius

uniform sampler3D u_Occupancy;       // see PASS_OCCUPANCY

uniform sampler3D u_Curl;            // xyz: curl of the last step, in the grid as it was then
uniform ivec3 u_Shift;               // how far the grid moved since, in voxels
uniform vec4  u_Turbulence;          // x: r_smokeTurbulence (0 off)

float sunShadow(vec3 pos)
{
	vec4 sp = u_ShadowMvp * vec4(pos, 1.0);
	if (all(lessThan(abs(sp.xyz), vec3(abs(sp.w)))))
		return texture(u_ShadowMap, sp.xyz * (0.5 / sp.w) + vec3(0.5));
	sp = u_ShadowMvp2 * vec4(pos, 1.0);
	if (all(lessThan(abs(sp.xyz), vec3(abs(sp.w)))))
		return texture(u_ShadowMap2, sp.xyz * (0.5 / sp.w) + vec3(0.5));
	sp = u_ShadowMvp3 * vec4(pos, 1.0);
	if (all(lessThan(abs(sp.xyz), vec3(abs(sp.w)))))
		return texture(u_ShadowMap3, sp.xyz * (0.5 / sp.w) + vec3(0.5));
	sp = u_ShadowMvp4 * vec4(pos, 1.0);
	if (all(lessThan(abs(sp.xyz), vec3(abs(sp.w)))))
		return texture(u_ShadowMap4, sp.xyz * (0.5 / sp.w) + vec3(0.5));
	return 1.0;
}

// Two lobe Henyey-Greenstein: a strong forward lobe (smoke glows when
// backlit) and a weak backward one, normalised so isotropic is 1.
float phaseHG(float cosTheta, float g)
{
	float g2 = g * g;
	return (1.0 - g2) / pow(1.0 + g2 - 2.0 * g * cosTheta, 1.5);
}

float phase2(float cosTheta)
{
	return mix(phaseHG(cosTheta, -0.15), phaseHG(cosTheta, 0.6), 0.55);
}

vec3 invSize;

// transmittance from p towards a light along dir, through the smoke
float towards(vec3 p, vec3 dir, float maxDist)
{
	float optical = 0.0;
	float d = u_VoxelSize * 0.75;
	for (int i = 0; i < 6 && d < maxDist; i++)
	{
		vec3 q = p + dir * d;
		float step = d * 0.6;
		optical += texture(u_Scalar, (q - u_GridMin) * invSize).r * step;
		d += step;
	}
	return exp(-optical * u_MarchParams.y * u_SunParams.z);
}

void main()
{
	ivec3 id = cellId();
	if (any(greaterThanEqual(id, u_BoxMax)))
		return;

	// the light volume may be coarser than the grid: its cells are bigger
	float cellSize = u_VoxelSize * float(u_GridSize.x) / float(imageSize(u_OutLight).x);
	invSize = 1.0 / (vec3(u_GridSize) * u_VoxelSize);
	vec3 pos = u_GridMin + (vec3(id) + 0.5) * cellSize;

	// The march reads this cell's light only at steps dense enough to
	// shade, less than a cell away.  When the occupancy says there are none
	// there, nothing will read what is worked out here.
	{
		float occCell = u_VoxelSize * float(SMOKE_OCC_CELL);
		ivec3 last = textureSize(u_Occupancy, 0) - 1;
		ivec3 a = clamp(ivec3(floor((pos - cellSize - u_GridMin) / occCell)), ivec3(0), last);
		ivec3 b = clamp(ivec3(floor((pos + cellSize - u_GridMin) / occCell)), ivec3(0), last);
		float most = 0.0;
		for (int z = a.z; z <= b.z; z++)
			for (int y = a.y; y <= b.y; y++)
				for (int x = a.x; x <= b.x; x++)
					most = max(most, texelFetch(u_Occupancy, ivec3(x, y, z), 0).r);
		if (most < 0.0029)
		{
			imageStore(u_OutLight, id, vec4(0.0));
			return;
		}
	}

	vec3 viewDir = normalize(pos - u_ViewOrigin);

	vec3 ambient, direct = vec3(0.0);

	// ambient: the light grid, dimmed where the cloud is thick around it
	float occl = 0.0;
	occl += texture(u_Scalar, (pos + vec3(0, 0, 2.0 * u_VoxelSize) - u_GridMin) * invSize).r;
	occl += texture(u_Scalar, (pos + vec3(2.0 * u_VoxelSize, 0, 0) - u_GridMin) * invSize).r;
	occl += texture(u_Scalar, (pos - vec3(2.0 * u_VoxelSize, 0, 0) - u_GridMin) * invSize).r;
	occl += texture(u_Scalar, (pos + vec3(0, 2.0 * u_VoxelSize, 0) - u_GridMin) * invSize).r;
	occl += texture(u_Scalar, (pos - vec3(0, 2.0 * u_VoxelSize, 0) - u_GridMin) * invSize).r;
	float ambientKeep = exp(-occl * u_VoxelSize * 2.0 * u_MarchParams.y * u_SunParams.z * 0.35);

	if (u_LightParams.x <= 0.0)
		ambient = vec3(u_LightParams.z);
	else
	{
		vec3 tc = pos * u_GridScale + u_GridOffset;
		vec3 directed = texture(u_GridDirected, tc).rgb;
		vec3 gdir = texture(u_GridDir, tc).xyz * 2.0 - 1.0;

		if (u_SunParams.x > 0.0 && u_SunParams.y == 0.0)
			directed *= mix(u_LightParams.w, 1.0, sunShadow(pos));

		ambient = texture(u_GridAmbient, tc).rgb * 0.6;
		if (dot(gdir, gdir) > 0.0001)
		{
			// the dominant light of the grid: shadowed by the smoke towards it
			gdir = normalize(gdir);
			direct += directed * (towards(pos, gdir, 400.0) * phase2(dot(viewDir, -gdir)) * 0.45);
		}
		else
			ambient += directed * 0.3;
	}
	if (u_SunParams.y > 0.0)
	{
		float sh = u_SunParams.x > 0.0 ? sunShadow(pos) : 1.0;
		direct += u_SunColor * (sh * towards(pos, u_SunDir, 600.0) * phase2(dot(viewDir, -u_SunDir)) * 0.6);
	}

	vec3 light = min((ambient * ambientKeep + direct) * u_LightParams.y, vec3(1.0));

	// dynamic lights: explosions, plasma, the rocket's own flame
	for (int i = 0; i < u_NumDlights; i++)
	{
		vec3 delta = u_Dlights[i].xyz - pos;
		float dist = length(delta);
		float r = u_Dlights[i].w;
		float atten = 2.0 * r * r / max(dist * dist, 48.0 * 48.0) / 255.0;
		atten *= 1.0 - smoothstep(r * 0.6, r * 1.2, dist);
		if (atten > 0.002)
		{
			vec3 l = delta / max(dist, 0.001);
			light += u_DlightColors[i].rgb * (atten * phase2(dot(viewDir, -l)) * towards(pos, l, min(dist, 200.0)));
		}
	}

	// the motor of each missile lights the smoke around it, so a rocket
	// inside a cloud still reads as a glow
	for (int h = 0; h < u_NumHeads; h++)
	{
		vec3 d = u_Heads[h].xyz - pos;
		light += vec3(1.0, 0.55, 0.2) * (1500.0 / (dot(d, d) + 400.0));
	}

	// how hard the smoke swirls here, 0..r_smokeTurbulence: the march
	// sharpens its detail by it
	float swirl = 0.0;
	if (u_Turbulence.x > 0.0)
		swirl = u_Turbulence.x * smoothstep(0.5, 6.0, length(texture(u_Curl, (pos - u_GridMin) * invSize + vec3(u_Shift) / vec3(u_GridSize)).xyz));

	imageStore(u_OutLight, id, vec4(light, swirl));
}

// ---------------------------------------------------------------------------
#elif PASS == PASS_OCCUPANCY

layout(r16f, binding = 6) writeonly uniform image3D u_OutOccupancy;

uniform sampler3D u_Scalar;

void main()
{
	ivec3 id = cellId();
	if (any(greaterThanEqual(id, u_BoxMax)))
		return;

	ivec3 lo = max(id * SMOKE_OCC_CELL - 1, ivec3(0));
	ivec3 hi = min(id * SMOKE_OCC_CELL + SMOKE_OCC_CELL, u_GridSize - 1);
	float most = 0.0;
	for (int z = lo.z; z <= hi.z; z++)
		for (int y = lo.y; y <= hi.y; y++)
			for (int x = lo.x; x <= hi.x; x++)
				most = max(most, texelFetch(u_Scalar, ivec3(x, y, z), 0).r);

	imageStore(u_OutOccupancy, id, vec4(most, 0.0, 0.0, 0.0));
}

#endif
