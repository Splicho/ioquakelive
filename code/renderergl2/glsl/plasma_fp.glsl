// Plasma bolts (cg_plasmaStyle 3..7), one draw per bolt over the part of the
// screen it can change.
//
// The pixel's view ray is traced into a small signed distance field around
// the bolt (a few lobes of goo, a boiling star, a jelly, a mercury drop, a
// black core): what it hits is shaded over a copy of the scene, which it
// refracts or reflects.  Around it, the background is bent like light near a
// tiny black hole: a pixel at angle theta from the centre shows what lies at
// theta - thetaE^2 / theta, which makes a bright Einstein ring and a dark
// core.  The bend fades out a few thetaE away and never moves a pixel more
// than a capped distance, and depth keeps it to what is behind the bolt, so a
// player in front of a bolt is never bent, and one behind it only near its
// centre.
//
// Every animation runs from the bolt's age and seed, sent by the game from
// game time, so a demo shows the same frames every time it plays.

uniform sampler2D u_TextureMap;
uniform sampler2D u_ScreenDepthMap;

uniform vec2      u_InvTexRes;
uniform vec4      u_ViewInfo;      // x: zFar / zNear, y: zFar
uniform vec4      u_EffectRect;    // xy: viewport origin in texture space, zw: 1 / viewport size
uniform vec4      u_EffectParams;  // x: quality (0 cheap, 1 full), y: largest bend in pixels, z: viewport height in pixels, w: smallest glow radius in pixels
uniform vec3      u_ViewOrigin;
uniform vec3      u_ViewForward;
uniform vec3      u_ViewLeft;      // scaled by tan(fovX / 2)
uniform vec3      u_ViewUp;        // scaled by tan(fovY / 2)

// Every bolt drawn this frame; var_Index says which one this quad is.
// Column 0: centre, radius; 1: stretch (velocity direction times how much),
// age in seconds (or time since the impact); 2: tint, lens strength (0..1);
// 3: surface normal at an impact, distance along the view axis.
#define MAX_BOLTS 64
uniform mat4      u_Blobs[MAX_BOLTS];
// x: style (0 goo, 1 star, 2 jelly, 3 mercury, 4 void), y: 1 at an impact,
// z: seed (0..1), w: wobble (0..1.5).
uniform vec4      u_BlobInfos[MAX_BOLTS];

varying vec2      var_TexCoords;
varying float     var_Index;

#define STYLE_GOO     0
#define STYLE_STAR    1
#define STYLE_JELLY   2
#define STYLE_MERCURY 3
#define STYLE_VOID    4

// Impact timeline, seconds: the bolt falls in on itself, then pops.
#define IMPLODE 0.10
// How far the neon glow reaches, in radii (the renderer sizes the box to it).
#define GLOW_K  3.4
#define POP     0.24
// The star's core, in radii (FX-47 round 3: a small blinding core with
// spikes, not a ball like the goo).
#define STAR_CORE 0.76

vec3  g_C;
float g_R;
vec3  g_S;
float g_age;
float g_seed;
float g_wobble;
int   g_style;
bool  g_impact;
vec4  g_lobe[6];          // goo lobes / mercury drop, tail and beads (radius units)
float g_unstretchScale;   // keeps the stretched distance field conservative

float hash13(vec3 p)
{
	p = fract(p * 0.1031);
	p += dot(p, p.zyx + 31.32);
	return fract((p.x + p.y) * p.z);
}

float vnoise(vec3 p)
{
	vec3 i = floor(p);
	vec3 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	float a = hash13(i);
	float b = hash13(i + vec3(1.0, 0.0, 0.0));
	float c = hash13(i + vec3(0.0, 1.0, 0.0));
	float d = hash13(i + vec3(1.0, 1.0, 0.0));
	float e = hash13(i + vec3(0.0, 0.0, 1.0));
	float f1 = hash13(i + vec3(1.0, 0.0, 1.0));
	float g = hash13(i + vec3(0.0, 1.0, 1.0));
	float h = hash13(i + vec3(1.0, 1.0, 1.0));
	return mix(mix(mix(a, b, f.x), mix(c, d, f.x), f.y),
	           mix(mix(e, f1, f.x), mix(g, h, f.x), f.y), f.z);
}

float fbm3(vec3 p)
{
	return 0.55 * vnoise(p) + 0.3 * vnoise(p * 2.03 + 17.1) + 0.15 * vnoise(p * 4.07 + 31.7);
}

float smin(float a, float b, float k)
{
	float h = clamp(0.5 + 0.5 * (b - a) / k, 0.0, 1.0);
	return mix(b, a, h) - k * h * (1.0 - h);
}

// Emissive light of intensity I in a colour: the tint, burning to white
// where it is strong, so the core reads hot and the halo reads as colour.
vec3 Neon(vec3 tint, float I)
{
	return tint * I + vec3(max(I - 1.3, 0.0) * 0.45);
}

float ViewDistance(vec2 uv)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, texture2D(u_ScreenDepthMap, uv).r);
}

// Squeeze the point along the direction of flight: the bolt stretches with
// speed.  Returns the point in round space.
vec3 Unstretch(vec3 p)
{
	float s = length(g_S);
	if (s < 0.001)
		return p;
	vec3 d = g_S / s;
	float along = dot(p, d);
	return p + d * along * (1.0 / (1.0 + s) - 1.0);
}

float Shrink()
{
	// At an impact the bolt falls into its core.
	if (!g_impact)
		return 1.0;
	float k = clamp(g_age / IMPLODE, 0.0, 1.0);
	return 1.0 - 0.9 * k * k;
}

// The parts of the shape that depend only on time: once per pixel, not per
// step of the march.
void PrepareShape()
{
	float t = g_age;
	float sh = Shrink();
	float s = length(g_S);

	g_unstretchScale = 1.0 / (1.0 + s);
	if (g_style == STYLE_GOO)
	{
		// Six lobes of different sizes, each bolt its own layout from its
		// seed (FX-47 round 3: every blob shapeless and unlike the next),
		// drifting round their places so the silhouette keeps changing.
		for (int i = 0; i < 6; i++)
		{
			float fi = float(i);
			vec3 hs = vec3(hash13(vec3(g_seed * 91.0, fi, 1.3)),
			               hash13(vec3(g_seed * 53.0, fi, 7.1)),
			               hash13(vec3(g_seed * 17.0, fi, 3.7)));
			float hr = hash13(vec3(g_seed * 29.0, fi, 5.9));
			// A place on a lopsided shell: some lobes hug the centre,
			// some stick out.
			vec3 home = normalize(hs * 2.0 - 1.0 + vec3(0.001, 0.002, 0.003)) * mix(0.15, 0.62, hr);
			vec3 ph = vec3(1.7, 2.9, 4.3) * (fi + 1.0) + g_seed * 37.0;
			vec3 c = home + vec3(sin(t * (5.1 + fi * 1.3) + ph.x),
			                     sin(t * (6.3 + fi * 0.9) + ph.y),
			                     sin(t * (4.7 + fi * 1.7) + ph.z)) * (0.12 + 0.16 * g_wobble);
			float r = mix(0.2, 0.5, hash13(vec3(g_seed * 61.0, fi, 2.2)));
			r *= 1.0 + 0.15 * sin(t * (6.0 + fi) + fi * 2.1 + g_seed * 11.0);
			g_lobe[i] = vec4(c * sh, r * sh);
		}
	}
	else if (g_style == STYLE_MERCURY)
	{
		// FX-47 round 3: one teardrop of liquid metal (a rounded cone from
		// the head to a thin tail), its tail pinching off a droplet now
		// and then: a neck forms, thins and lets go, and the drop shrinks
		// away behind.  No separate balls.
		vec3 back = s > 0.001 ? -g_S / s : vec3(0.0, 0.0, -1.0);
		vec3 sideDir = normalize(cross(back, vec3(0.31, 0.57, 0.76)));
		float tailLen = (0.75 + 0.8 * s) * (1.0 + 0.08 * sin(t * 11.0 + g_seed * 9.0));

		g_lobe[0] = vec4(0.0, 0.0, 0.0, 0.52 * sh);
		g_lobe[1] = vec4(back * tailLen * sh, 0.13 * sh);
		float cyc = fract(t * 1.7 + g_seed);
		float dist = tailLen * (0.95 + 0.8 * cyc);
		vec3 c = (back * dist + sideDir * (0.06 * sin(t * 5.0 + g_seed * 4.0))) * sh;
		g_lobe[2] = vec4(c, 0.15 * (1.0 - cyc * cyc * cyc) * sh);
		g_lobe[3] = vec4(0.32 * (1.0 - cyc) + 0.02, 0.0, 0.0, 0.0);   // x: how fused the drop still is
	}
}

// A cone with rounded ends, radius r1 at a and r2 at b (exact distance).
float SdRoundCone(vec3 p, vec3 a, vec3 b, float r1, float r2)
{
	vec3  ba = b - a;
	float l2 = dot(ba, ba);
	float rr = r1 - r2;
	float a2 = l2 - rr * rr;
	float il2 = 1.0 / l2;
	vec3  pa = p - a;
	float y = dot(pa, ba);
	float z = y - l2;
	vec3  xv = pa * l2 - ba * y;
	float x2 = dot(xv, xv);
	float y2 = y * y * l2;
	float z2 = z * z * l2;
	float k = sign(rr) * rr * rr * x2;
	if (sign(z) * a2 * z2 > k)
		return sqrt(x2 + z2) * il2 - r2;
	if (sign(y) * a2 * y2 < k)
		return sqrt(x2 + y2) * il2 - r1;
	return (sqrt(x2 * a2 * il2) + y * rr) * il2 - r1;
}

// The shapes, in world units, p relative to the centre.
float SdfGoo(vec3 p)
{
	vec3  q = Unstretch(p) / g_R;
	float t = g_age;
	float d = length(q - g_lobe[0].xyz) - g_lobe[0].w;

	for (int i = 1; i < 6; i++)
		d = smin(d, length(q - g_lobe[i].xyz) - g_lobe[i].w, 0.22);
	// A lumpy, boiling skin: low noise moving through the goo, its own
	// pattern per bolt, so no two outlines are alike.
	d += 0.16 * (vnoise(q * 2.6 + vec3(g_seed * 23.0, t * 1.7, -t * 1.3)) - 0.5) * Shrink();
	// Gelatinous ripples riding on it.
	d += 0.05 * g_wobble * sin(q.x * 6.0 + t * 9.0) * sin(q.y * 5.0 - t * 7.0) * sin(q.z * 6.0 + t * 8.0);
	return d * g_R * g_unstretchScale;
}

float SdfStar(vec3 p)
{
	vec3 q = p / g_R;
	float r = STAR_CORE * Shrink();
	float n = vnoise(q * 4.0 + vec3(0.0, 0.0, g_age * 2.0) + g_seed * 13.0);
	return (length(q) - r - 0.05 * n) * g_R;
}

float SdfJelly(vec3 p)
{
	vec3 q = Unstretch(p) / g_R;
	float t = g_age;
	float r = 0.8 * Shrink();
	float wob = 0.07 * (0.4 + g_wobble) * sin(q.x * 3.0 + t * 8.0 + g_seed * 6.0) * sin(q.y * 3.0 + t * 6.5) * sin(q.z * 3.0 - t * 7.0);
	return (length(q) - r + wob) * g_R * g_unstretchScale;
}

float SdfMercury(vec3 p)
{
	vec3 q = p / g_R;
	// The teardrop, and the droplet its tail lets go of.
	float d = SdRoundCone(q, vec3(0.0), g_lobe[1].xyz, g_lobe[0].w, g_lobe[1].w);
	if (g_lobe[2].w > 0.005)
		d = smin(d, length(q - g_lobe[2].xyz) - g_lobe[2].w, g_lobe[3].x);
	// A faint ripple running over the metal.
	d += 0.015 * sin(q.x * 9.0 + g_age * 14.0) * sin(q.y * 8.0 - g_age * 11.0);
	return d * g_R;
}

float SdfVoid(vec3 p)
{
	return length(p) - 0.42 * g_R * Shrink();
}

float Sdf(vec3 p)
{
	if (g_style == STYLE_STAR)    return SdfStar(p);
	if (g_style == STYLE_JELLY)   return SdfJelly(p);
	if (g_style == STYLE_MERCURY) return SdfMercury(p);
	if (g_style == STYLE_VOID)    return SdfVoid(p);
	return SdfGoo(p);
}

vec3 Normal(vec3 p, float e)
{
	// Four taps on a tetrahedron.
	vec2 k = vec2(1.0, -1.0);
	return normalize(k.xyy * Sdf(p + k.xyy * e) + k.yyx * Sdf(p + k.yyx * e) +
	                 k.yxy * Sdf(p + k.yxy * e) + k.xxx * Sdf(p + k.xxx * e));
}

vec2 ToScreen(vec3 d, vec3 leftDir, vec3 upDir)
{
	return vec2(-dot(d, leftDir), dot(d, upDir));
}

void main()
{
	vec2  uv  = var_TexCoords;
	vec2  ndc = (uv - u_EffectRect.xy) * u_EffectRect.zw * 2.0 - 1.0;
	vec3  ray = u_ViewForward - u_ViewLeft * ndc.x + u_ViewUp * ndc.y;
	float rayLen = length(ray);
	vec3  rd = ray / rayLen;
	vec3  leftDir = normalize(u_ViewLeft);
	vec3  upDir   = normalize(u_ViewUp);

	int   idx = int(var_Index + 0.5);
	mat4  blob = u_Blobs[idx];
	vec4  info = u_BlobInfos[idx];

	g_C      = blob[0].xyz;
	g_R      = blob[0].w;
	g_S      = blob[1].xyz;
	g_age    = blob[1].w;
	vec3 tint = blob[2].rgb;
	float lens = blob[2].w;
	float depthC = blob[3].w;
	g_style  = int(info.x + 0.5);
	g_impact = info.y > 0.5;
	g_seed   = info.z;
	g_wobble = info.w;
	bool full = u_EffectParams.x > 0.5;

	float ppu = u_EffectParams.z * 0.5 / (length(u_ViewUp) * depthC);  // pixels per world unit at the bolt
	vec2  pixToUv = u_InvTexRes;

	// Where this pixel's ray crosses the plane through the bolt that faces
	// the camera, relative to the bolt.
	vec3  rel = u_ViewOrigin + ray * depthC - g_C;
	float rho = max(length(rel), 1.0e-3);
	vec2  dirS = ToScreen(rel, leftDir, upDir) / rho;

	// Most of the quad is outside everything this bolt does: leave it
	// before any texture fetch.
	vec3  oc = u_ViewOrigin - g_C;
	float b = dot(oc, rd);
	float Rb = g_R * (g_style == STYLE_MERCURY ? 2.2 : (g_style == STYLE_GOO ? 1.9 : 1.45)) * (1.0 + length(g_S));
	float h = b * b - (dot(oc, oc) - Rb * Rb);
	{
		float reach = 5.0 * lens * g_R;
		if (g_impact)
			reach = max(reach, 6.5 * g_R);
		if (g_style == STYLE_STAR)
			reach = max(reach, 3.2 * g_R);
		if (g_style == STYLE_VOID)
			reach = max(reach, 1.8 * g_R);
		reach = max(reach, max(GLOW_K * g_R, u_EffectParams.w / ppu));
		if (h <= 0.0 && rho > reach)
			discard;
	}

	float z = ViewDistance(uv);
	float sceneT = z * rayLen;            // scene distance along this ray

	// What is closer than the bolt is never touched.
	float front = depthC - g_R * 1.5;
	float behind = clamp((z - front) / max(g_R, 4.0), 0.0, 1.0);

	// ---- Gravitational lens ----
	float thetaE = lens * g_R;
	float popRing = 0.0, popPush = 0.0;
	if (g_impact && g_age > IMPLODE)
	{
		// The pop: a thin ring pushes the image outward as it spreads.
		// It is a snap, not a halo (FX-55): it reached 5 radii and glowed
		// until the end of the pop, so a stream of hits on a player (one
		// every 100 ms) kept a wide faint ring round them, several seconds
		// of it in slow motion.  Now it spreads to 2.6 radii, its glow dies
		// in the first half of the pop, and both fall to nothing before the
		// edge of the quad (the old push still bent the image there, which
		// drew a thin circle where the shader stops).
		float k = clamp((g_age - IMPLODE) / POP, 0.0, 1.0);
		float rr = g_R * (0.4 + 2.2 * (1.0 - (1.0 - k) * (1.0 - k)));
		float w = g_R * (0.3 + 0.35 * k);
		float s = (rho - rr) / w;
		float edge = 1.0 - smoothstep(4.0 * g_R, 6.0 * g_R, rho);
		float glow = clamp(1.0 - 2.0 * k, 0.0, 1.0);
		popPush = -1.4 * s * exp(-s * s) * (1.0 - k) * (1.0 - k) * w * edge;
		popRing = exp(-s * s * 2.0) * glow * glow * edge;
		thetaE = 0.0;
	}
	float bend = 0.0;
	if (thetaE > 0.0)
	{
		float fall = 1.0 - smoothstep(2.0 * thetaE, 5.0 * thetaE, rho);
		bend = -(thetaE * thetaE / max(rho, 0.15 * thetaE)) * fall;
	}
	bend += popPush;
	float bendPix = clamp(bend * ppu, -u_EffectParams.y, u_EffectParams.y);
	vec2  offset = dirS * bendPix * pixToUv * vec2(1.0, 1.0);
	vec2  inset = 0.5 * u_InvTexRes;
	vec2  moved = clamp(uv + offset, u_EffectRect.xy + inset, u_EffectRect.xy + 1.0 / u_EffectRect.zw - inset);
	// Fetch only from behind the bolt too, or a player in front would smear in.
	float fetchOk = clamp((ViewDistance(moved) - front) / max(g_R, 4.0), 0.0, 1.0);
	vec2  lensUv = mix(uv, moved, behind * fetchOk);
	vec3  bg = texture2D(u_TextureMap, lensUv).rgb;

	// The event horizon: a thin dark core and a bright photon ring.
	if (thetaE > 0.0)
	{
		float core = thetaE * 0.45;
		float dark = 1.0 - smoothstep(core * 0.75, core * 1.05, rho);
		float ring = exp(-pow((rho - thetaE) / (0.14 * thetaE + 0.5 / ppu), 2.0));
		// A bright rim hugs the dark core, so it never reads as a dull blob.
		float rim = exp(-pow((rho - core * 1.12) / (0.12 * core + 0.6 / ppu), 2.0));
		bg = mix(bg, vec3(0.0), dark * behind);
		bg += Neon(tint, ring * 0.6 * lens + rim * 1.4) * behind;
	}
	if (popRing > 0.0)
		bg += Neon(tint, popRing * 1.8) * behind;

	vec3 col = bg;
	float alpha = clamp(abs(bendPix) * 4.0, 0.0, 1.0) * behind;
	if (thetaE > 0.0)
		alpha = max(alpha, (1.0 - smoothstep(thetaE, 1.5 * thetaE, rho)) * behind);
	alpha = max(alpha, popRing * behind);

	// ---- The bolt itself ----
	float pixWorld = 1.0 / ppu;
	// How close the ray passes to the centre, in units of the radius.
	float dc = length(cross(rd, g_C - u_ViewOrigin)) / g_R;
	float tC = -b;                      // distance to the closest approach

	float cover = 0.0;
	float shapeD = 1.0e3;               // closest the ray came to the shape (goo glow)
	vec3  hitCol = vec3(0.0);
	bool  visible = !(g_impact && g_age > IMPLODE);

	if (visible && h > 0.0)
	{
		PrepareShape();
		float sq = sqrt(h);
		float t0 = max(-b - sq, 0.0);
		float t1 = min(-b + sq, sceneT);
		float t = t0;
		float dmin = 1.0e3;
		bool  hit = false;
		int   steps = full ? (g_style == STYLE_GOO ? 24 : 20) : 8;
		// The goo's noisy skin is not an exact distance: smaller steps.
		float stepK = g_style == STYLE_GOO ? 0.65 : 0.9;

		if (!full && g_style != STYLE_STAR && g_style != STYLE_VOID)
		{
			// Cheap: one squashed sphere, no march.
			vec3 q = Unstretch(oc + rd * tC);
			dmin = length(q) - 0.62 * g_R * Shrink();
			t = tC - sqrt(max(0.0, pow(0.62 * g_R * Shrink(), 2.0) - dot(q, q)));
			hit = dmin < 0.0 && t < sceneT;
		}
		else
		{
			for (int i = 0; i < 24; i++)
			{
				if (i >= steps || t > t1)
					break;
				float d = Sdf(oc + rd * t);
				dmin = min(dmin, d);
				if (d < 0.02 * g_R)
				{
					hit = true;
					break;
				}
				t += max(d * stepK, 0.04 * g_R);
			}
		}

		float edge = 1.5 * pixWorld;
		shapeD = hit ? 0.0 : dmin;
		cover = hit ? 1.0 : 1.0 - smoothstep(0.0, max(edge, 0.02 * g_R), dmin);
		if (t0 > sceneT)
			cover = 0.0;

		if (cover > 0.0)
		{
			vec3 p = oc + rd * t;
			vec3 n = full ? Normal(p, 0.04 * g_R) : normalize(p);
			float ndv = clamp(dot(n, -rd), 0.0, 1.0);
			float fres = pow(1.0 - ndv, 3.0);
			vec2  nS = ToScreen(n, leftDir, upDir);
			vec3  L = normalize(upDir * 0.8 + leftDir * 0.5 - u_ViewForward * 0.3);
			float spec = pow(max(dot(reflect(rd, n), L), 0.0), 48.0);

			if (g_style == STYLE_GOO)
			{
				// Gelatinous: refracts what is behind, glows from inside,
				// with a bright rim and a tiny black hole at its heart.
				vec3 refr = texture2D(u_TextureMap, clamp(lensUv - nS * (0.45 * g_R * ppu) * pixToUv, u_EffectRect.xy, u_EffectRect.xy + 1.0 / u_EffectRect.zw)).rgb;
				// Subsurface: thicker goo (the ray passing near the centre)
				// glows more, from deep blue at the skin to white-hot inside.
				// The thickness follows the shape (how square on the skin
				// faces us), not a circle round the centre.
				float core = pow(ndv, 1.6) * (0.55 + 0.45 * exp(-dc * dc * 3.0));
				vec3 body = refr * mix(vec3(1.0), tint * 0.8, 0.6);
				vec3 glowCol = mix(tint * 0.9, vec3(0.85, 0.95, 1.0), core * 0.6);
				hitCol = body * 0.5 + glowCol * (0.45 + 1.3 * core) + Neon(tint, fres * 1.6) + spec * 0.9;
				// The tiny black hole at its heart: a thin dark core in a
				// bright photon ring, small in flight, swallowing it at impact.
				float hole = 0.06 * (1.0 + 1.5 * lens);
				if (g_impact)
					hole = mix(hole, 0.55, clamp(g_age / IMPLODE, 0.0, 1.0));
				hitCol *= mix(0.08, 1.0, smoothstep(hole * 0.7, hole * 1.2, dc));
				hitCol += Neon(tint, exp(-pow((dc - hole * 1.45) / (hole * 0.3 + 0.01), 2.0)) * 1.8);
			}
			else if (g_style == STYLE_STAR)
			{
				// Boiling granulation, darker at the limb, hot core.
				vec3 q = p / g_R;
				float gran = fbm3(q * 5.0 + vec3(g_age * 1.5, -g_age * 1.1, g_age * 0.7) + g_seed * 9.0);
				float cells = smoothstep(0.35, 0.75, gran);
				float limb = 0.45 + 0.55 * pow(ndv, 0.6);
				vec3 hot = mix(tint * 1.2, vec3(1.0, 1.0, 1.0), 0.7);
				hitCol = mix(mix(tint, vec3(1.0), 0.4), hot, cells) * limb * 1.8 + vec3(1.0) * pow(ndv, 4.0) * 0.8;
			}
			else if (g_style == STYLE_JELLY)
			{
				// Translucent jelly with arcs crawling inside it: the arcs are
				// the lines where two noise fields both cross zero.
				vec3 refr = texture2D(u_TextureMap, clamp(lensUv - nS * (0.6 * g_R * ppu) * pixToUv, u_EffectRect.xy, u_EffectRect.xy + 1.0 / u_EffectRect.zw)).rgb;
				float flick = floor(g_age * 24.0);
				float arcs = 0.0;
				float tIn = t, tOut = -b + sqrt(max(0.0, b * b - dot(oc, oc) + pow(0.85 * g_R, 2.0)));
				int samples = full ? 8 : 3;
				for (int i = 0; i < 8; i++)
				{
					if (i >= samples)
						break;
					float f = (float(i) + 0.5) / float(samples);
					vec3 s = (oc + rd * mix(tIn, tOut, f)) / g_R;
					vec3 a = s * 2.2 + vec3(g_seed * 7.0, flick * 0.37, g_age * 1.5);
					float n1 = vnoise(a) - 0.5;
					float n2 = vnoise(a.yzx * 1.3 + 5.2) - 0.5;
					arcs += exp(-(n1 * n1 + n2 * n2) * 900.0) * (1.0 - smoothstep(0.55, 0.85, length(s)));
				}
				arcs = min(arcs * (8.0 / float(samples)) * 0.5, 2.0);
				vec3 body = refr * mix(vec3(1.0), tint * 0.6, 0.5);
				hitCol = body * 0.7 + Neon(tint, 0.45 + fres * 1.4) + spec * 0.9 + Neon(mix(tint, vec3(0.8, 0.9, 1.0), 0.5), arcs * 1.6);
			}
			else if (g_style == STYLE_MERCURY)
			{
				// Liquid metal: a mirror of the scene around it and a sky
				// over a dark floor, tinted.
				vec3 r = reflect(rd, n);
				vec2 rS = ToScreen(r, leftDir, upDir);
				vec3 env = texture2D(u_TextureMap, clamp(uv + rS * (2.5 * g_R * ppu) * pixToUv, u_EffectRect.xy, u_EffectRect.xy + 1.0 / u_EffectRect.zw)).rgb;
				float sky = clamp(dot(r, upDir) * 0.5 + 0.5, 0.0, 1.0);
				vec3 grad = mix(vec3(0.18, 0.18, 0.2), vec3(1.0, 1.0, 1.05), smoothstep(0.3, 0.8, sky));
				float f = 0.7 + 0.3 * fres;
				vec3 metal = mix(vec3(0.95), tint, 0.4);
				// Dark at the very edge (mercury mirrors the dark round it
				// there), a thin cool rim of light just inside.
				float edgeDark = mix(0.35, 1.0, smoothstep(0.0, 0.35, ndv));
				hitCol = ((env * 0.75 + grad * 0.7) * metal * f * edgeDark + spec * 2.2 + pow(max(dot(r, L), 0.0), 6.0) * 0.35) + Neon(tint, fres * 0.45);
			}
			else
			{
				// The void: pure black, with a thin violet horizon.
				hitCol = vec3(0.0);
			}
		}
	}

	if (g_style == STYLE_STAR && visible)
	{
		// A star, not a ball (FX-47 round 3): round the small core, a thin
		// corona with looping prominences, and six sharp spikes (long and
		// short in turn) that turn slowly, each star its own way.
		float rS = STAR_CORE * Shrink();
		float off = max(dc - rS, 0.0);
		float ang = atan(dirS.y, dirS.x);
		float coronaN = vnoise(vec3(cos(ang) * 3.0, sin(ang) * 3.0, g_age * 1.3 + g_seed * 5.0));
		float corona = exp(-off / (0.1 + 0.07 * coronaN)) * 0.95;
		float prom = 0.0;
		for (int i = 0; i < 3; i++)
		{
			float fi = float(i);
			float a0 = g_seed * 6.283 + fi * 2.1 + 0.4 * sin(g_age * 0.7 + fi);
			float w = 0.55;
			float da = mod(ang - a0 + 3.14159, 6.28318) - 3.14159;
			float u = da / w + 0.5;
			if (u > 0.0 && u < 1.0)
			{
				float hgt = (0.16 + 0.1 * sin(g_age * 2.3 + fi * 1.7)) * sin(u * 3.14159);
				prom += exp(-pow((dc - rS - hgt) / 0.03, 2.0)) * sin(u * 3.14159);
			}
		}
		float spin = (g_seed > 0.5 ? 1.0 : -1.0) * (0.8 + g_seed);
		float rot = g_seed * 6.28318 + g_age * spin;
		float wid = 0.06 * g_R + 0.8 / ppu;
		float spikes = 0.0;
		float rr = rho / g_R;
		for (int i = 0; i < 6; i++)
		{
			float fi = float(i);
			float a = rot + fi * 1.0472;
			vec2  sd = vec2(cos(a), sin(a));
			float along = dot(dirS, sd) * rho;
			float across = abs(dirS.x * sd.y - dirS.y * sd.x) * rho;
			float len = g_R * (mod(fi, 2.0) < 0.5 ? 2.8 : 1.7) * (1.0 + 0.12 * sin(g_age * 9.0 + fi * 1.9 + g_seed * 7.0));
			float k = clamp(1.0 - along / len, 0.0, 1.0);
			spikes += step(0.0, along) * exp(-pow(across / (wid * (0.4 + 0.6 * k)), 2.0)) * k * k;
		}
		spikes *= smoothstep(rS * 0.6, rS * 1.1, rr);
		vec3 white = mix(tint, vec3(1.0), 0.6);
		vec3 glow = tint * corona + mix(tint, vec3(1.0, 0.85, 0.7), 0.5) * prom * 0.9 + Neon(white, spikes * 2.4);
		float gl = clamp(max(max(corona, prom), spikes) * 1.5, 0.0, 1.0);
		col += glow * behind;
		alpha = max(alpha, gl * behind);
	}

	if (g_style == STYLE_VOID && visible)
	{
		// Violet event horizon and an accretion disk tilted to the flight.
		float rC = 0.42 * Shrink();
		float horizon = exp(-pow((dc - rC * 1.08) / 0.05, 2.0));
		// Each shard has its own tilt, precession, spin and particles, all
		// from its seed, so no two look alike.
		vec3 sDir = length(g_S) > 1.0e-5 ? normalize(g_S) : vec3(0.0, 0.0, 1.0);
		vec3 u0 = normalize(cross(sDir, abs(sDir.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0)));
		vec3 v0 = cross(sDir, u0);
		float hA = hash13(vec3(g_seed * 131.0, 1.7, 2.3));
		float hB = hash13(vec3(g_seed * 71.0, 5.1, 0.4));
		float hC = hash13(vec3(g_seed * 29.0, 3.3, 7.9));
		float spinDir = hC > 0.5 ? 1.0 : -1.0;
		float prec = hA * 6.28318 + g_age * (1.2 + 1.6 * hB) * spinDir;
		vec3 tiltAxis = cos(prec) * u0 + sin(prec) * v0;
		vec3 dn = normalize(sDir * 0.8 + tiltAxis * mix(0.35, 1.1, hB));
		float denom = dot(rd, dn);
		float disk = 0.0;
		if (abs(denom) > 1.0e-3)
		{
			float tp = -dot(oc, dn) / denom;
			vec3 pp = oc + rd * tp;
			float r = length(pp) / g_R;
			bool behindCore = cover > 0.5 && tp > tC;
			if (tp > 0.0 && tp < sceneT && r > rC * 1.15 && r < 1.7 && !behindCore)
			{
				vec3 e1 = normalize(cross(dn, tiltAxis));
				vec3 e2 = cross(dn, e1);
				float a = atan(dot(pp, e2), dot(pp, e1)) * spinDir + hA * 6.28318;
				// Particles on a spiral, faster near the core, drifting in.
				float lr = log(r);
				float spin = g_age * 3.0 * pow(r, -1.5);
				float cellA = (a + spin) * 6.0 / 6.28318;
				float cellR = lr * 7.0 + g_age * 2.0;
				vec2 cell = floor(vec2(cellA * 4.0, cellR));
				vec2 fr = fract(vec2(cellA * 4.0, cellR)) - 0.5;
				float hp = hash13(vec3(cell, floor(g_seed * 97.0)));
				float dots = exp(-dot(fr, fr) * 40.0) * step(0.35, hp);
				float swirl = 0.5 + 0.5 * sin(a * 2.0 - lr * 9.0 + g_age * 6.0);
				float rad = smoothstep(1.7, 1.1, r) * smoothstep(rC * 1.15, rC * 1.6, r);
				disk = (dots * 2.6 + swirl * 0.6) * rad;
			}
		}
		vec3 violet = tint;
		vec3 add = Neon(violet, horizon * 2.6) + Neon(mix(violet, vec3(1.0, 0.8, 1.0), 0.3), disk);
		col = mix(col, vec3(0.0), cover * behind);
		col += add * behind;
		alpha = max(alpha, max(cover, clamp(max(horizon, disk) * 1.5, 0.0, 1.0)) * behind);
		cover = 0.0;
	}

	col = mix(col, hitCol, cover);
	alpha = max(alpha, cover);

	// The neon glow every style shares: a white-hot centre and a halo in
	// the tint, never smaller than a few pixels so a far bolt still reads.
	if (visible)
	{
		float gR = max(GLOW_K * g_R, u_EffectParams.w / ppu);
		float I = 1.5 / (1.0 + pow(rho / (0.28 * gR), 2.0)) * (1.0 - smoothstep(0.45 * gR, gR, rho));
		I += 1.0 * exp(-pow(rho / (0.16 * gR), 2.0));
		// Bolts big on screen show their own shape (FX-47 round 3: the
		// round halo made the goo and the star both read as a ball in a
		// ball); far ones keep the round glow so they still read.
		float far = 1.0 - smoothstep(4.0, 12.0, g_R * ppu);
		if (g_style == STYLE_GOO)
		{
			float dd = max(shapeD, 0.0);
			float hug = 1.4 * exp(-dd / (0.28 * g_R)) * (1.0 - smoothstep(0.25 * g_R, 0.7 * g_R, dd));
			I = mix(hug + 0.25 * I, I, far);
		}
		if (g_style == STYLE_STAR)
			I *= mix(0.6, 1.0, far);
		if (g_style == STYLE_VOID)
			I *= smoothstep(0.42 * Shrink() * 0.95, 0.42 * Shrink() * 1.3, dc);   // the core stays black
		if (g_style == STYLE_GOO)
			I *= smoothstep(0.08, 0.14, dc);
		vec3 glowTint = tint;
		if (g_style == STYLE_MERCURY)
		{
			// A cool sheen, whatever the team tint, or it turns warm over the scene;
			// faint, so the chrome reads as metal, not as a glowing ball.
			I *= mix(0.35, 0.8, far);
			glowTint = tint * vec3(0.55, 0.8, 1.0);
		}
		if (g_impact)
			I *= 1.0 - clamp(g_age / IMPLODE, 0.0, 1.0) * 0.6;
		I *= mix(1.0, 0.5, cover);
		col += Neon(glowTint, I) * behind;
		alpha = max(alpha, clamp(I * 3.0, 0.0, 1.0) * behind);
	}

	// The impact flash, at the start of the pop.
	if (g_impact && g_age > IMPLODE * 0.6)
	{
		float k = clamp((g_age - IMPLODE * 0.6) / 0.08, 0.0, 1.0);
		float flash = (1.0 - k) * exp(-dc * dc * 1.2) * smoothstep(0.0, 0.2, k + 0.2);
		col += Neon(mix(tint, vec3(1.0), 0.3), flash * 2.4) * behind;
		alpha = max(alpha, clamp(flash, 0.0, 1.0) * behind);
	}

	if (alpha <= 0.002)
		discard;

	// Blended over the image: where only a weak bend happens, the
	// original shows through.
	gl_FragColor = vec4(col, clamp(alpha, 0.0, 1.0));
}
