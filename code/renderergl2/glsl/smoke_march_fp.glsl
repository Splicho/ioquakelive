// Volumetric smoke ray march (cg_smoke 2).
//
// Runs at reduced resolution.  Each pixel walks its view ray through the
// smoke grid up to the scene depth, gathering light scattered towards the
// camera and the glow of hot smoke, and keeps how much of the scene behind
// still shows through.  The result is premultiplied: rgb light, a coverage.
//
// The light comes from the light volume, worked out once a frame for every
// voxel by the PASS_LIGHT compute pass: the light grid and the sun with
// their shadows, the smoke shading itself towards them, dynamic lights and
// the missiles' motors, all with a Henyey-Greenstein phase.  Hot smoke adds
// its own glow.
//
// The steps are spread evenly over the part of the ray inside the volume.
// Most of them land in empty air, so the ray first asks the occupancy volume
// about each cell of it that it enters: where the cell holds nothing a step
// would take, it goes straight to the first step past the cell.  The steps
// it keeps are the same ones, so the picture does not change.
//
// With r_smokeTurbulence the detail noise follows the swirl of the flow: where
// the curl of the last simulation step is strong, its finer octaves are
// warped by a slowly churning field, one more octave about a voxel across
// is mixed in and the erosion gets sharper (in the spirit of wavelet
// turbulence), so eddies down to a voxel and below show without a bigger
// grid.  Calm smoke keeps the old detail.

uniform sampler2D u_ScreenDepthMap;
uniform sampler3D u_Scalar;          // r: density, g: temperature
uniform sampler3D u_LightVolume;     // rgb: light reaching the voxel towards the camera
uniform sampler3D u_Noise;           // tiling detail noise
uniform sampler3D u_Occupancy;       // r: the most density a read inside each cell can find
uniform vec4 u_OccupancyParams;      // x: cell size, y: 1 / cell size
uniform sampler3D u_Curl;            // xyz: curl of the last step, in the grid as it was then
uniform ivec3 u_Shift;               // how far the grid moved since then, in voxels
uniform ivec3 u_GridSize;
uniform vec4 u_Turbulence;           // x: r_smokeTurbulence (0 off)

uniform vec3 u_ViewOrigin;
uniform vec3 u_ViewForward;
uniform vec3 u_ViewLeft;             // scaled by tan(fovX / 2)
uniform vec3 u_ViewUp;               // scaled by tan(fovY / 2)
uniform vec4 u_ViewInfo;             // x: zFar / zNear, y: zFar
uniform vec4 u_DepthRect;            // xy: viewport origin, zw: viewport size, in depth texture coordinates

uniform vec3 u_VolumeMin;
uniform vec3 u_VolumeInvSize;        // 1 / world extent
uniform vec3 u_MarchMin;             // the part of the volume that can hold smoke
uniform vec3 u_MarchMax;
uniform vec4 u_MarchParams;          // x: steps, y: extinction per density per unit, z: jitter seed, w: emission
uniform vec4 u_SmokeColor;           // rgb: albedo, a: detail noise amount

#define MAX_SMOKE_HEADS 16
uniform int  u_NumHeads;
uniform vec4 u_Heads[MAX_SMOKE_HEADS];   // missiles in flight: xyz, radius

in vec2 var_TexCoords;
layout(location = 0) out vec4 out_Color;
layout(location = 1) out vec4 out_Info;   // x: scene depth, y: where the smoke is, z: where it gets half opaque (forward distances)

float ViewDistance(float depth)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, depth);
}

vec3 blackbody(float t)
{
	// dull red to orange to yellow white as it heats up
	t = clamp(t, 0.0, 1.0);
	return vec3(1.0, 0.35, 0.08) * t * t + vec3(0.5, 0.45, 0.3) * t * t * t * t;
}

// interleaved gradient noise: a dither that the eye reads as fine grain
float dither(vec2 p)
{
	return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

void main()
{
	vec2 ndc = var_TexCoords * 2.0 - 1.0;
	vec3 dir = u_ViewForward - ndc.x * u_ViewLeft + ndc.y * u_ViewUp;

	// scene depth is distance along the forward axis, which is the ray
	// parameter for this unnormalised direction
	vec2 depthUv = u_DepthRect.xy + var_TexCoords * u_DepthRect.zw;
	float sceneT = ViewDistance(texture(u_ScreenDepthMap, depthUv).r);

	// a missile's glow writes no depth: treat it as a solid ball, so the
	// trail behind it does not swallow it
	for (int h = 0; h < u_NumHeads; h++)
	{
		vec3 rel = u_Heads[h].xyz - u_ViewOrigin;
		float th = dot(rel, dir) / dot(dir, dir);
		vec3 off = rel - dir * th;
		float r = u_Heads[h].w;
		if (th > 0.0 && dot(off, off) < r * r)
			sceneT = min(sceneT, th);
	}

	// clip the ray to the smoke volume
	vec3 invDir = 1.0 / dir;
	vec3 t0 = (u_MarchMin - u_ViewOrigin) * invDir;
	vec3 t1 = (u_MarchMax - u_ViewOrigin) * invDir;
	vec3 tmin = min(t0, t1);
	vec3 tmax = max(t0, t1);
	float tNear = max(max(tmin.x, tmin.y), max(tmin.z, 0.0));
	float tFar = min(min(tmax.x, tmax.y), min(tmax.z, sceneT));

	float far = min(sceneT, 8192.0);
	out_Info = vec4(far, far, far, 0.0);

	if (tFar <= tNear)
	{
		out_Color = vec4(0.0);
		return;
	}

	float steps = u_MarchParams.x;
	float dt = (tFar - tNear) / steps;
	float rayLen = length(dir);
	float stepLen = dt * rayLen;
	float jitter = dither(gl_FragCoord.xy + vec2(u_MarchParams.z * 5.588238, 0.0));

	float transmittance = 1.0;
	vec3 light = vec3(0.0);
	float depthSum = 0.0;
	float halfT = -1.0;

	// where the ray leaves the occupancy cell it is in: on the far side of
	// it on every axis (a ray flat along an axis never reaches that side)
	vec3 cellDir = mix(dir, vec3(1e-6), lessThan(abs(dir), vec3(1e-6)));
	vec3 cellInv = 1.0 / cellDir;
	vec3 cellSide = step(0.0, cellDir);
	ivec3 cellLast = textureSize(u_Occupancy, 0) - 1;
	float cellEnd = -1.0;

	float i = 0.0;
	while (i < steps)
	{
		float t = tNear + (i + jitter) * dt;
		vec3 pos = u_ViewOrigin + dir * t;

		if (t >= cellEnd)
		{
			vec3 cell = floor((pos - u_VolumeMin) * u_OccupancyParams.y);
			vec3 te = (u_VolumeMin + (cell + cellSide) * u_OccupancyParams.x - u_ViewOrigin) * cellInv;
			cellEnd = min(min(te.x, te.y), te.z);
			// a little under the 0.003 below, for the rounding of the filter
			if (texelFetch(u_Occupancy, clamp(ivec3(cell), ivec3(0), cellLast), 0).r < 0.0029)
			{
				i = max(i + 1.0, ceil((cellEnd - tNear) / dt - jitter));
				continue;
			}
		}
		i += 1.0;

		vec2 s = texture(u_Scalar, (pos - u_VolumeMin) * u_VolumeInvSize).rg;

		if (s.r < 0.003)
			continue;

		// detail finer than the voxels: three octaves of tiling noise rising
		// with the warm air erode the thin edges of the cloud into wisps
		// and leave its dense core whole
		vec3 np = pos + vec3(0.0, 0.0, -u_ViewInfo.z * 24.0);
		vec3 dp = np;
		float swirl = 0.0;
		if (u_Turbulence.x > 0.0)
		{
			vec3 cc = (pos - u_VolumeMin) * u_VolumeInvSize + vec3(u_Shift) / vec3(u_GridSize);
			swirl = u_Turbulence.x * smoothstep(0.5, 6.0, length(texture(u_Curl, cc).xyz));
			if (swirl > 0.02)
			{
				vec3 warp = texture(u_Noise, np * (1.0 / 70.0) + vec3(0.0, u_ViewInfo.z * 0.07, 0.0)).rgb - 0.5;
				dp = np + warp * (swirl * 30.0);
			}
		}
		float detail = texture(u_Noise, np * (1.0 / 150.0)).r * 0.55
		             + texture(u_Noise, dp * (1.0 / 53.0)).g * 0.3
		             + texture(u_Noise, dp * (1.0 / 19.0)).b * 0.15;
		float sw = min(swirl, 1.0);
		if (swirl > 0.02)
			detail = mix(detail, texture(u_Noise, dp * (1.0 / 11.0)).r, sw * 0.25);
		float erode = smoothstep(0.3 + 0.1 * sw, 0.75 - 0.08 * sw, detail + min(s.r, 1.0) * 0.35);
		// (the sharper erosion of swirling smoke takes away more of it: give it back)
		float density = s.r * mix(1.0, erode * (1.6 + 0.7 * sw), u_SmokeColor.a);

		float sigma = density * u_MarchParams.y;
		float stepT = exp(-sigma * stepLen);

		vec3 lit = texture(u_LightVolume, (pos - u_VolumeMin) * u_VolumeInvSize).rgb;

		// emission grows with density like scattering does, so both share
		// the step integral below
		vec3 src = lit * u_SmokeColor.rgb + blackbody(s.g) * u_MarchParams.w;
		light += transmittance * src * (1.0 - stepT);
		depthSum += t * transmittance * (1.0 - stepT);
		if (halfT < 0.0 && transmittance * stepT < 0.5)
			halfT = t;
		transmittance *= stepT;

		if (transmittance < 0.01)
			break;
	}

	out_Color = vec4(light, 1.0 - transmittance);
	if (transmittance < 0.999)
		out_Info.y = depthSum / (1.0 - transmittance);
	out_Info.z = halfT > 0.0 ? halfT : out_Info.y;
}
