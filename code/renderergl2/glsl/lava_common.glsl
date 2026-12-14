// Lava and slime surfaces (r_lava, tr_lava.c): what the surface
// (lava_fp.glsl) and the simulation (lava_sim_fp.glsl) share.
//
// cg_lavafx.c replays the bubble schedule to throw droplets where a dome
// bursts: keep BUBBLE_*, LavaHash, LavaCellHash and Bubbles() in step with it.

#define BUBBLE_CELL    40.0
#define BUBBLE_SHARE   0.45
#define BUBBLE_BURST   0.82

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
	float height;  // in world units
	vec2 grad;     // slope of the dome
	float skin;    // 0..1: how thin and hot the skin on top is
	float open;    // fresh melt where it burst, and the torn crust round it
	float ring;    // the expanding ring of a burst
};

Dome Bubbles(vec2 uv, float t, float cellSize, float share)
{
	Dome dm;
	dm.height = 0.0;
	dm.grad = vec2(0.0);
	dm.skin = 0.0;
	dm.open = 0.0;
	dm.ring = 0.0;

	ivec2 ci = ivec2(floor(uv / cellSize));
	uint h = LavaCellHash(ci);
	if (Unit16(h) >= share)
		return dm;

	uint h2 = LavaHash(h);
	uint h3 = LavaHash(h2);
	float period = 3.0 + 5.0 * Unit16(h2);
	float s = fract(t / period + Unit16(h2 >> 16u));
	vec2 c = (vec2(ci) + 0.5 + (vec2(Unit16(h3), Unit16(h3 >> 16u)) - 0.5) * 0.3) * cellSize;
	float rmax = cellSize * (0.12 + 0.26 * Unit16(h >> 16u));
	vec2 dv = uv - c;
	float d = length(dv);

	if (s < BUBBLE_BURST)
	{
		float g = s / BUBBLE_BURST;
		float r = rmax * pow(g, 0.6) + 0.01;
		float x = d / r;
		if (x < 1.0)
		{
			// a smooth swelling, no hard rim
			float z = (1.0 - x * x) * (1.0 - x * x);
			float hgt = r * 0.45 * g;
			dm.height = z * hgt;
			dm.grad = -dv / (r * r) * 4.0 * (1.0 - x * x) * hgt;
			dm.skin = g * g * g * z;
		}
		// the crust tears round the base of the dome as it rises
		dm.open = exp(-pow((d - r) / (0.25 * r + 1.0), 2.0)) * g * 0.6;
	}
	else
	{
		float b = (s - BUBBLE_BURST) / (1.0 - BUBBLE_BURST);
		float ringR = rmax * (1.0 + 1.3 * b);
		float fade = (1.0 - b) * (1.0 - b);
		dm.ring = exp(-pow((d - ringR) / (rmax * 0.16 + 0.5), 2.0)) * (1.0 - b);
		dm.open = max((1.0 - smoothstep(rmax * 0.5, ringR, d)) * fade, dm.ring * 0.7);
		// the ring is a small wave
		dm.height = dm.ring * rmax * 0.12;
		dm.grad = -normalize(dv + 1e-4) * dm.ring * (d - ringR) / (rmax * 0.16 + 0.5) * rmax * 0.12;
	}
	return dm;
}

