// Lava and slime surfaces (r_lava, tr_lava.c): what the surface
// (lava_fp.glsl) and the simulation (lava_sim_fp.glsl) share.
//
// cg_lavafx.c replays the bubble schedule to throw droplets where a dome
// bursts: keep BUBBLE_*, LavaHash, LavaCellHash and Bubbles() in step with it.

#define BUBBLE_SMALL   18.0
#define BUBBLE_BIG     48.0
#define BUBBLE_CLUSTER 160.0
#define BUBBLE_BURST   0.86

// ---------------------------------------------------------------------------
// hashes and noise

// Integer hash shared with cg_lavafx.c: the bubble schedule must match.
uint LavaHash(uint x)
{
	x ^= x >> 16u;
	x *= 0x7feb352du;
	x ^= x >> 15u;
	x *= 0x846ca68bu;
	x ^= x >> 16u;
	return x;
}

uint LavaCellHash(ivec2 c)
{
	return LavaHash(uint(c.x + 65536) ^ LavaHash(uint(c.y + 65536) + 0x9e3779b9u));
}

float Unit16(uint h)
{
	return float(h & 0xffffu) * (1.0 / 65535.0);
}

float Hash12(vec2 p)
{
	vec3 p3 = fract(vec3(p.xyx) * 0.1031);
	p3 += dot(p3, p3.yzx + 33.33);
	return fract((p3.x + p3.y) * p3.z);
}

vec2 Hash22(vec2 p)
{
	vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
	p3 += dot(p3, p3.yzx + 33.33);
	return fract((p3.xx + p3.yz) * p3.zy);
}

float Noise(vec2 p)
{
	vec2 i = floor(p);
	vec2 f = fract(p);
	vec2 u = f * f * (3.0 - 2.0 * f);
	float a = Hash12(i);
	float b = Hash12(i + vec2(1.0, 0.0));
	float c = Hash12(i + vec2(0.0, 1.0));
	float d = Hash12(i + vec2(1.0, 1.0));
	return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// 0..~0.94; octaves fade out once they get smaller than a pixel
float Fbm(vec2 p, float footprint, int octaves)
{
	float s = 0.0, a = 0.5;
	for (int i = 0; i < 5; i++)
	{
		if (i >= octaves)
			break;
		float fade = 1.0 - smoothstep(0.25, 0.5, footprint);
		s += a * mix(0.5, Noise(p), fade);
		p = p * 2.03 + vec2(17.1, 9.3);
		footprint *= 2.03;
		a *= 0.5;
	}
	return s;
}

// Noise that repeats every `period` lattice cells, so the flow of the pools
// tiles with the simulation (LAVA_TILE world units)
float PNoise(vec2 p, float period)
{
	vec2 i = floor(p);
	vec2 f = fract(p);
	vec2 u = f * f * (3.0 - 2.0 * f);
	vec2 i0 = mod(i, period);
	vec2 i1 = mod(i + 1.0, period);
	float a = Hash12(i0);
	float b = Hash12(vec2(i1.x, i0.y));
	float c = Hash12(vec2(i0.x, i1.y));
	float d = Hash12(i1);
	return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

#define LAVA_TILE      2048.0
#define LAVA_FLOWCELL  512.0

// Three octaves of PNoise: x in cells of the first, which repeats every
// periods.x cells, the next every periods.y and periods.z; a tile holds a
// whole number of cells of each.
float FbmTile(vec2 x, vec3 periods)
{
	float s = 0.5 * PNoise(x, periods.x);
	x = x * (periods.y / periods.x) + vec2(17.1, 9.3);
	s += 0.25 * PNoise(x, periods.y);
	x = x * (periods.z / periods.y) + vec2(17.1, 9.3);
	return s + 0.125 * PNoise(x, periods.z);
}

// The field of floating crust of lava_fp.glsl (CrustField) over one tile of
// LAVA_TILE units, uv 0..1, made to repeat: each of its scales rounded to a
// whole number of cells a tile (210 units: 9.75 -> 10 a tile, and so on).
// Baked once into a texture with mipmaps (tr_lava.c), which the surface
// reads instead of working the field out for every pixel.
float CrustFieldTile(vec2 uv)
{
	vec2 warp = vec2(FbmTile(uv * 10.0 + 3.7, vec3(10.0, 20.0, 40.0)), FbmTile(uv * 10.0 + 9.1, vec3(10.0, 20.0, 40.0))) - 0.47;
	uv += warp * (120.0 / LAVA_TILE);
	return FbmTile(uv * 8.0, vec3(8.0, 16.0, 32.0)) * 0.6 + FbmTile(uv * 32.0 + 5.0, vec3(32.0, 65.0, 132.0)) * 0.3 +
	       PNoise(uv * 108.0, 108.0) * 0.1;
}

// Where hot melt wells up in a pool (0..1): it spreads from there, tears the
// crust open and sinks where the flows meet.
float LavaUpwelling(vec2 uv, float t)
{
	vec2 p = uv / LAVA_FLOWCELL + vec2(-t * 0.006, t * 0.004);
	vec2 q = uv / (LAVA_FLOWCELL * 0.5) + vec2(t * 0.009, t * 0.005);
	return PNoise(p, LAVA_TILE / LAVA_FLOWCELL) * 0.7 + PNoise(q, 2.0 * LAVA_TILE / LAVA_FLOWCELL) * 0.3;
}

// Pool flow, world units/s: the curl of a slow noise (turning cells) plus
// the spread away from the upwellings.
vec2 LavaPoolVelocity(vec2 uv, float t)
{
	float period = LAVA_TILE / LAVA_FLOWCELL;
	vec2 p = uv / LAVA_FLOWCELL + vec2(t * 0.011, -t * 0.007);
	float e = 0.06;
	float nx = PNoise(p + vec2(e, 0.0), period) - PNoise(p - vec2(e, 0.0), period);
	float ny = PNoise(p + vec2(0.0, e), period) - PNoise(p - vec2(0.0, e), period);
	vec2 curl = vec2(ny, -nx) / (2.0 * e);

	float ew = 8.0;
	vec2 grad = vec2(LavaUpwelling(uv + vec2(ew, 0.0), t) - LavaUpwelling(uv - vec2(ew, 0.0), t),
	                 LavaUpwelling(uv + vec2(0.0, ew), t) - LavaUpwelling(uv - vec2(0.0, ew), t)) / (2.0 * ew);
	return curl * 4.0 - grad * 2600.0;
}

// x: F1, y: F2 (distances to the nearest and second nearest seed), id: cell of F1
vec2 Voronoi(vec2 p, out vec2 id)
{
	vec2 n = floor(p);
	vec2 f = p - n;
	float d1 = 8.0, d2 = 8.0;
	id = n;
	for (int j = -1; j <= 1; j++)
	{
		for (int i = -1; i <= 1; i++)
		{
			vec2 g = vec2(float(i), float(j));
			vec2 o = Hash22(n + g);
			vec2 r = g + o - f;
			float d = dot(r, r);
			if (d < d1)
			{
				d2 = d1;
				d1 = d;
				id = n + g;
			}
			else if (d < d2)
			{
				d2 = d;
			}
		}
	}
	return sqrt(vec2(d1, d2));
}

// ---------------------------------------------------------------------------
// bubbles

struct Dome
{
	float height;  // world units
	vec2 grad;     // slope of the surface it adds (d height / d uv)
	float skin;    // 0..1: how thin and stretched the skin of a dome is
	float cover;   // 0..1: inside a dome
	float open;    // fresh melt where one burst
	float ring;    // the crown spreading from a burst
};

Dome NoDome()
{
	Dome dm;
	dm.height = 0.0;
	dm.grad = vec2(0.0);
	dm.skin = 0.0;
	dm.cover = 0.0;
	dm.open = 0.0;
	dm.ring = 0.0;
	return dm;
}

/*
The schedule, shared with cg_lavafx.c (LavaFx_Bubble).  Two layers: small
quick bubbles on an 18 unit grid and big slow ones on a 48 unit grid (times
`scale`: 1 for lava, 0.75 for slime).  How many cells bubble comes from the
160 unit cluster they are in, so bubbles come in groups.
*/
struct BubbleCell
{
	bool live;
	vec2 center;
	float rmax;
	float period;
	float phase;
};

BubbleCell LavaBubbleCell(ivec2 ci, int layer, float cell)
{
	BubbleCell b;
	uint h = LavaHash(LavaCellHash(ci) ^ (0x68e31da4u * uint(layer + 1)));
	uint h2 = LavaHash(h);
	uint h3 = LavaHash(h2);
	b.center = (vec2(ci) + 0.5 + (vec2(Unit16(h3), Unit16(h3 >> 16u)) - 0.5) * 0.2) * cell;

	vec2 cl = floor((vec2(ci) + 0.5) * cell / BUBBLE_CLUSTER);
	float cs = Unit16(LavaCellHash(ivec2(cl) + ivec2(7919, 104729)));
	float share = layer == 0 ? 0.03 + 0.32 * cs * cs : 0.02 + 0.14 * cs;
	b.live = Unit16(h) < share;

	if (layer == 0)
	{
		b.period = 1.3 + 1.7 * Unit16(h2);
		b.rmax = cell * (0.16 + 0.2 * Unit16(h >> 16u));
	}
	else
	{
		b.period = 3.5 + 5.5 * Unit16(h2);
		b.rmax = cell * (0.2 + 0.18 * Unit16(h >> 16u));
	}
	b.phase = Unit16(h2 >> 16u);
	return b;
}

/*
One bubble: it emerges, swells into a dome whose skin stretches and thins,
bursts at BUBBLE_BURST of its cycle (the dome collapses in 0.07 s and leaves
a hole of fresh melt) and a crown spreads from it and dies away.
px: world units per pixel; bubbles smaller than a few pixels fade out.
*/
void LavaBubble(inout Dome dm, BubbleCell b, vec2 uv, float t, float px, float reach)
{
	if (!b.live)
		return;
	float lod = 1.0 - smoothstep(b.rmax * 0.2, b.rmax * 0.6, px);
	if (lod <= 0.0)
		return;

	float s = fract(t / b.period + b.phase);
	vec2 dv = uv - b.center;
	vec2 dir = dv / max(length(dv), 1e-3);
	// not quite round
	float wob = Noise(dir * 1.7 + b.center * 0.37) - 0.5;
	float d = length(dv) * (1.0 + 0.22 * wob);

	if (s < BUBBLE_BURST)
	{
		float g = s / BUBBLE_BURST;
		float r = b.rmax * (0.45 + 0.55 * g);
		float H = r * (0.18 + 0.32 * g * g) * smoothstep(0.0, 0.12, g) * lod;
		float x = d / r;
		if (x < 1.0)
		{
			float q = max(1.0 - x * x, 0.02);
			float pq = pow(q, 0.6);
			dm.height += H * pq;
			dm.grad += dir * (-H * 0.6 * pq / q * 2.0 * x / r);
			dm.skin = max(dm.skin, pow(g, 2.5) * pq * lod);
			dm.cover = max(dm.cover, (1.0 - smoothstep(0.9, 1.0, x)) * lod);
		}
	}
	else
	{
		float tb = (s - BUBBLE_BURST) * b.period;  // seconds since the burst
		float r = b.rmax;
		float H = r * 0.5 * lod;
		float c = clamp(tb / 0.07, 0.0, 1.0);
		float x = d / r;
		if (x < 1.0 && c < 1.0)
		{
			// the dome falls in, torn from the middle
			float q = max(1.0 - x * x, 0.02);
			float pq = pow(q, 0.6) * (1.0 - c) * (1.0 - c) * step(c * 1.2, x);
			dm.height += H * pq;
			dm.grad += dir * (-H * 0.6 * pow(q, -0.4) * 2.0 * x / r) * (1.0 - c) * (1.0 - c);
			dm.cover = max(dm.cover, (1.0 - smoothstep(0.9, 1.0, x)) * lod * (1.0 - c));
			// the torn skin is at its thinnest and hottest as it falls
			dm.skin = max(dm.skin, (1.0 - c) * lod);
		}
		// the hole: fresh melt
		dm.open = max(dm.open, (1.0 - smoothstep(0.7, 1.0, x)) * lod * exp(-tb * 1.5));
		// the crown spreads fast, then slowly, and dies away
		float ringR = min(r * (1.0 + 1.8 * (1.0 - exp(-tb * 3.0))), reach);
		float w = r * 0.22 + 0.4;
		float a = exp(-tb * 2.2) * lod;
		float e = (d - ringR) / w;
		float gauss = exp(-e * e);
		dm.ring = max(dm.ring, gauss * a);
		dm.height += r * 0.2 * gauss * a;
		dm.grad += dir * (-2.0 * e / w) * r * 0.2 * gauss * a;
		dm.open = max(dm.open, (1.0 - smoothstep(r * 0.5, ringR, d)) * exp(-tb * 1.2) * lod);
	}
}

// Both layers of bubbles at uv.  scale: 1 lava, 0.75 slime; share: 0..1
// (none on fast rivers and falls).
Dome Bubbles(vec2 uv, float t, float scale, float share, float px)
{
	Dome dm = NoDome();
	if (share <= 0.0)
		return dm;

	// small ones: one cell
	float c0 = BUBBLE_SMALL * scale;
	LavaBubble(dm, LavaBubbleCell(ivec2(floor(uv / c0)), 0, c0), uv, t, px, c0 * 0.48);

	// big ones: the four cells round the pixel, so their crowns can spread
	float c1 = BUBBLE_BIG * scale;
	vec2 f = uv / c1 - 0.5;
	ivec2 base = ivec2(floor(f));
	for (int j = 0; j <= 1; j++)
	{
		for (int i = 0; i <= 1; i++)
			LavaBubble(dm, LavaBubbleCell(base + ivec2(i, j), 1, c1), uv, t, px, c1 * 0.9);
	}

	dm.height *= share;
	dm.grad *= share;
	dm.skin *= share;
	dm.cover *= share;
	dm.open *= share;
	dm.ring *= share;
	return dm;
}
