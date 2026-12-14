// Edge wear (r_edgeWear): the convex edges of the map, worn, in screen space,
// after the depth prepass, before the main pass.  No geometry changes: the
// silhouettes stay as they are.
//
// PASS_WEAR  per pixel: a plane rebuilt from the depth; a march along 8 screen
//            directions, as far as the band reaches, finds where the depth
//            falls away behind that plane (a convex edge or a silhouette)
//            and how far that is in world units.  Where something rises in
//            front of the plane first (a concave corner, an object) the
//            direction is dropped: corners are left to the ambient occlusion.
//            On the band: world space noise (stable as the camera moves) for
//            an irregular outline, chips, nicks and grime, and a rounded
//            bevel: the normal tilted towards the edge.
//            Out: rgb the tilt to add to the world normal, a what the light
//            of the surface is multiplied by (1 none).
// PASS_SHOW  r_edgeWearDebug: the result on screen (3: PASS_WEAR writes its
//            detection instead: sharpness, nearness, facing).

uniform sampler2D u_Depth;     // the prepass depth, full resolution
uniform sampler2D u_Input;     // PASS_SHOW: the result

uniform vec4 u_Proj;           // x: tan(fovX / 2), y: tan(fovY / 2), z: zFar / zNear, w: zFar
uniform vec4 u_TexSize;        // xy: size, z: pixels per world unit at distance 1, w: longest march in pixels
uniform vec4 u_Params;         // x: band width (world units), y: strength, z: fade start, w: fade end
uniform vec4 u_Params2;        // PASS_SHOW x: debug mode; PASS_WEAR y: 1 write the detection
uniform vec4 u_Origin;         // the view, in the world
uniform vec4 u_AxisX;          // right
uniform vec4 u_AxisY;          // up
uniform vec4 u_AxisZ;          // forward

in vec2 var_TexCoords;
out vec4 out_Color;

float Linear(float d)
{
	return u_Proj.w / mix(u_Proj.z, 1.0, d);
}

// the direction of the view ray through a pixel, z = 1
vec3 Ray(vec2 pix)
{
	vec2 s = pix / u_TexSize.xy;
	return vec3((s * 2.0 - 1.0) * u_Proj.xy, 1.0);
}

// view space (x right, y up, z forward) at the centre of a pixel
vec3 PosAt(ivec2 ip)
{
	return Ray(vec2(ip) + 0.5) * Linear(texelFetch(u_Depth, ip, 0).r);
}

vec3 ToWorld(vec3 v)
{
	return v.x * u_AxisX.xyz + v.y * u_AxisY.xyz + v.z * u_AxisZ.xyz;
}

#if defined(PASS_WEAR)
// integer hash (pcg3d, Jarzynski & Olano 2020): no sin(), so large world
// coordinates do not turn into patterns
float Hash(ivec3 c)
{
	uvec3 v = uvec3(c) * 1664525u + 1013904223u;
	v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
	v ^= v >> 16u;
	v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
	return float(v.x & 0xffffu) / 65535.0;
}

// value noise, smooth, 0..1
float Noise(vec3 p)
{
	vec3 f = floor(p);
	ivec3 i = ivec3(f);
	vec3 u = p - f;
	u = u * u * (3.0 - 2.0 * u);
	float a = mix(Hash(i), Hash(i + ivec3(1, 0, 0)), u.x);
	float b = mix(Hash(i + ivec3(0, 1, 0)), Hash(i + ivec3(1, 1, 0)), u.x);
	float c = mix(Hash(i + ivec3(0, 0, 1)), Hash(i + ivec3(1, 0, 1)), u.x);
	float d = mix(Hash(i + ivec3(0, 1, 1)), Hash(i + ivec3(1, 1, 1)), u.x);
	return mix(mix(a, b, u.y), mix(c, d, u.y), u.z);
}

const vec4 NEUTRAL = vec4(0.0, 0.0, 0.0, 1.0);

#define DIRS 8
#define STEPS 7

// u_Params: x band width, y strength, z fade start, w fade end
void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 last = ivec2(u_TexSize.xy) - 1;
	vec3 P = PosAt(p);
	float z = P.z;
	float width = u_Params.x;

	if (z >= u_Params.w || z >= u_Proj.w * 0.999)
	{
		out_Color = NEUTRAL;
		return;
	}

	// the band, in pixels, where it faces the view
	float bandPx = width * u_TexSize.z / z;
	if (bandPx < 1.0)
	{
		out_Color = NEUTRAL;
		return;
	}

	// the plane of the pixel: on each axis the neighbour that is nearer in
	// depth, so a pixel on an edge takes the face it is on
	vec3 r = PosAt(min(p + ivec2(1, 0), last)) - P;
	vec3 l = P - PosAt(max(p - ivec2(1, 0), ivec2(0)));
	vec3 u = PosAt(min(p + ivec2(0, 1), last)) - P;
	vec3 d = P - PosAt(max(p - ivec2(0, 1), ivec2(0)));
	vec3 N = normalize(cross(abs(r.z) < abs(l.z) ? r : l, abs(u.z) < abs(d.z) ? u : d));
	if (dot(N, P) > 0.0)
		N = -N;
	float facing = -dot(N, P) / length(P);
	if (facing < 0.08)
	{
		// grazing: the plane is not to be trusted
		out_Color = NEUTRAL;
		return;
	}

	float planeD = dot(P, N);
	float reach = min(bandPx * 1.5, u_TexSize.w);
	float eps = 0.04 + 0.0006 * z;
	float best = 1e9, bestSharp = 0.0;
	vec3 bestT = vec3(0.0);

	for (int k = 0; k < DIRS; k++)
	{
		float a = float(k) * (6.2831853 / float(DIRS));
		vec2 dir = vec2(cos(a), sin(a));
		float tOn = 0.0, tOff = -1.0;

		// most of the screen is flat within reach: halfway and at the end
		// still on the plane, the direction has no edge (a groove narrower
		// than the reach is missed: its lips are, at worst, left sharp)
		bool onPlane = true;
		for (int j = 1; j <= 2; j++)
		{
			ivec2 q = ivec2(vec2(p) + 0.5 + dir * (reach * 0.5 * float(j)));
			if (any(lessThan(q, ivec2(0))) || any(greaterThan(q, last)))
			{
				onPlane = false;
				break;
			}
			vec3 v = PosAt(q) - P;
			if (abs(dot(v, N)) > eps + 0.03 * length(v))
			{
				onPlane = false;
				break;
			}
		}
		if (onPlane)
			continue;

		for (int i = 1; i <= STEPS; i++)
		{
			float t = reach * float(i) / float(STEPS);
			ivec2 q = ivec2(vec2(p) + 0.5 + dir * t);
			if (any(lessThan(q, ivec2(0))) || any(greaterThan(q, last)))
				break;
			vec3 v = PosAt(q) - P;
			float off = dot(v, N);
			float tol = eps + 0.03 * length(v);
			if (off > tol)
				break;  // something in front: a concave corner or an object
			if (off < -tol)
			{
				tOff = t;
				break;
			}
			tOn = t;
		}
		if (tOff < 0.0)
			continue;

		// the edge, between the last pixel on the plane and the first off it
		for (int i = 0; i < 3; i++)
		{
			float m = 0.5 * (tOn + tOff);
			vec3 v = PosAt(ivec2(vec2(p) + 0.5 + dir * m)) - P;
			if (dot(v, N) < -(eps + 0.03 * length(v)))
				tOff = m;
			else
				tOn = m;
		}

		// how far, on the plane: the view ray through the edge, met with it
		vec2 e = vec2(p) + 0.5 + dir * (0.5 * (tOn + tOff));
		vec3 R = Ray(e);
		vec3 X = R * (planeD / dot(R, N)) - P;
		float dist = length(X);

		// how steeply it falls past the edge: a crease, not a gentle curve
		// (pipes, arches); behind a silhouette it is the view ray itself
		vec2 f = vec2(p) + 0.5 + dir * (tOff + max(0.6 * bandPx, 2.0));
		ivec2 fq = clamp(ivec2(f), ivec2(0), last);
		vec3 F = PosAt(fq) - (P + X);
		float drop = -dot(F, N) / max(length(F), 1e-3);
		// (sine of the bend: from 24 degrees, full at 37; tessellated curves bend less)
		float sharp = smoothstep(0.4, 0.6, drop);

		if (sharp > 0.0 && dist < best)
		{
			best = dist;
			bestSharp = sharp;
			bestT = X / max(dist, 1e-4);
			if (dist < 1e-3)
			{
				// on the edge itself: the march direction, on the plane
				vec3 R1 = Ray(vec2(p) + 0.5 + dir);
				vec3 X1 = R1 * (planeD / dot(R1, N)) - P;
				bestT = normalize(X1);
			}
		}
	}

	if (u_Params2.y > 0.5)
	{
		out_Color = vec4(bestSharp, best < 1e8 ? 1.0 - best / (width * 2.0) : 0.0, facing, 1.0);
		return;
	}

	if (best > width * 1.6)
	{
		out_Color = NEUTRAL;
		return;
	}

	// near the view only: by distance, and where the band is a few pixels
	float fade = (1.0 - smoothstep(u_Params.z, u_Params.w, z)) * smoothstep(3.0, 7.0, bandPx);
	float amount = fade * bestSharp * u_Params.y;

	vec3 W = u_Origin.xyz + ToWorld(P);
	vec3 Tw = ToWorld(bestT);
	vec3 Nw = ToWorld(N);

	// an irregular outline: the band is wider and narrower along the edge
	float jag = Noise(W * (1.0 / 7.0)) * 0.6 + Noise(W * (1.0 / 2.2)) * 0.4;
	float local = width * (0.45 + 0.9 * jag);
	float e = best / local;                 // 0 on the edge, 1 at the band's end

	// chips: patches broken off, many on the edge, fewer inwards; each with
	// a lip of the broken face that catches the light
	float chipField = Noise(W * (1.0 / 1.7) + 17.0) * 0.65 + Noise(W * (1.0 / 0.6) + 31.0) * 0.35;
	float chipD = chipField - (0.42 + 0.8 * e);
	float chip = smoothstep(0.0, 0.1, chipD);
	float lip = smoothstep(-0.07, 0.0, chipD) * (1.0 - chip);

	// nicks: small dents right on the edge
	float nick = smoothstep(0.64, 0.72, Noise(W * (1.0 / 0.45) + 53.0)) * (1.0 - smoothstep(0.0, 0.3, e));

	// grime, in patches over the band, not an outline
	float grime = (1.0 - smoothstep(0.3, 1.0, e)) * smoothstep(0.45, 0.8, Noise(W * (1.0 / 9.0) + 71.0));

	// the rounded bevel: the normal turns towards the edge, up to half the
	// bend at the edge itself; broken where a chip took it
	float bevelR = local * 0.6;
	float x = clamp(best / bevelR, 0.0, 1.0);
	float sinA = (1.0 - x) * (1.0 - x * 0.35) * 0.7 * (1.0 - 0.6 * chip);
	vec3 tilt = Tw * (sinA / sqrt(max(1.0 - sinA * sinA, 0.05)));

	// a light that does not know the normal (lightmaps, vertex light): the
	// worn rim catches the light, a little more from above and towards the
	// view, a little less below
	vec3 toView = -normalize(ToWorld(P));
	float rim = (1.0 - smoothstep(0.0, 0.4, e)) * (1.0 - chip) * (1.0 - nick);
	float shade = 1.0 + sinA * (0.3 * Tw.z + 0.2 * dot(Tw, toView)) + 0.4 * rim + 0.3 * lip;

	float material = mix(1.0, 0.5, chip) * mix(1.0, 0.55, nick) * (1.0 - 0.18 * grime);

	float m = mix(1.0, material * shade, amount);
	out_Color = vec4(tilt * amount, m);
}
#endif

#if defined(PASS_SHOW)
// u_Params2.x: 1 the light factor over black (red darker, green brighter,
// blue the tilt), 2 the tilt as a world direction (grey: none)
void main()
{
	vec4 w = texelFetch(u_Input, ivec2(gl_FragCoord.xy), 0);
	if (u_Params2.x > 2.5)
		out_Color = vec4(w.rgb, 1.0);
	else if (u_Params2.x > 1.5)
		out_Color = vec4(w.rgb * 0.5 + 0.5, 1.0);
	else
		out_Color = vec4(max(1.0 - w.a, 0.0) * 2.0, max(w.a - 1.0, 0.0) * 3.0, length(w.rgb), 1.0);
}
#endif
