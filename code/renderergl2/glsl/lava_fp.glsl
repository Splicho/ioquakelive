// Lava and slime surfaces (r_lava, tr_lava.c): pixel side.
//
// Everything is procedural and in world units, on the plane of the surface:
// world xy for pools, (along the wall, z) for falls.
//
//   crust   plates of cooled rock: Voronoi (F1, F2) on domain warped
//           coordinates; F2 - F1 is the distance to the edge of a plate, so
//           the cracks between plates are where it is small.  Each plate
//           slowly heats, melts and crusts over again.
//   colour  the temperature of each pixel goes through Planck's law at three
//           wavelengths, so crust is black, warm cracks dark red, hot ones
//           orange and fresh melt yellow-white, with radiance far above 1
//           for the tonemapper and the bloom.
//   flow    two-phase flow mapping: the pattern is sampled twice, offset
//           along the flow by two phases half a cycle apart, and cross-faded.
//           Rivers flow along the original shader's tcMod scroll, falls run
//           down, pools turn over slowly (curl of a low frequency noise).
//   domes   (r_lava 2 and 3) bubbles grow on a fixed grid, burst into a
//           ring of fresh melt and crust over again.  cg_lavafx.c replays
//           the same schedule to throw droplets where they burst: keep
//           BUBBLE_* and LavaHash in step with it.
//   sim     (r_lava 3) a 2D simulation of crust and heat (lava_sim_fp.glsl)
//           drives where the crust is thick, thin or torn open.
//
// Slime and acid use the same pieces with another look: a glowing liquid
// of the colour of the original texture, dark scum floating on it, and
// bubbles that pop leaving rings.

in vec3 var_Position;
in vec3 var_Normal;
in vec2 var_TexCoord;

uniform float u_Time;
uniform vec4  u_Params;     // x: mode 1..3, y: preset (0 lava, 1 slime), z: plate size, w: glow
uniform vec4  u_Flow;       // xy: tcMod scroll of the original stage (texture units/s), z: speed, w: 1 with r_hdr
uniform vec4  u_Tint;       // rgb: slime colour, a: opacity
uniform vec3  u_ViewOrigin;
uniform vec4  u_SimInfo;    // x: 1 / tile size, y: 1 when the simulation is on, z: look, w: 1 with u_CrustMap
uniform sampler2D u_SimMap;
uniform sampler2D u_CrustMap;   // CrustFieldTile over one tile, with mipmaps
uniform sampler2D u_DiffuseMap; // the original texture of the liquid
uniform sampler2D u_DepthMap;   // depth of the opaque world (prepass)
uniform vec4  u_DepthInfo;  // x: zFar / zNear, y: zFar (0: no depth), zw: 1 / size of u_DepthMap

out vec4 out_Color;

// ---------------------------------------------------------------------------
// temperature -> light

// Spectral radiance at 610, 550 and 465 nm, relative to 550 nm at 1400 K,
// scaled per channel to follow a CIE integration into linear sRGB (red
// dominates far more than single wavelengths suggest; blue only comes in at
// the very top).  K in kelvin.
vec3 Blackbody(float K)
{
	vec3 x = vec3(23587.0, 26160.0, 30942.0) / max(K, 300.0);
	return vec3(0.536, 0.40, 0.25 * 2.313) * exp(vec3(18.686) - x);
}

// ---------------------------------------------------------------------------
// the original texture as a heat signal, and floating crust

// Brightness of the original texture: its dark cells are cooler melt, its
// yellow veins the hottest
float TexHeat(vec2 st)
{
	vec3 c = texture(u_DiffuseMap, st).rgb;
	return smoothstep(0.06, 0.85, dot(c, vec3(0.55, 0.38, 0.07)));
}

// Large patches with ragged edges at several scales: where crust floats.
// p in world units.  Read from u_CrustMap when it is there (the same field
// made to repeat every LAVA_TILE units, its mipmaps fading the fine scales
// with distance as the footprint does here).
float CrustField(vec2 p, float footprint)
{
	if (u_SimInfo.w > 0.5)
		return texture(u_CrustMap, p * (1.0 / LAVA_TILE)).r;

	vec2 warp = vec2(Fbm(p / 210.0 + 3.7, footprint * 4.0, 3), Fbm(p / 210.0 + 9.1, footprint * 4.0, 3)) - 0.47;
	p += warp * 120.0;
	return Fbm(p / 260.0, footprint * 3.3, 3) * 0.6 + Fbm(p / 64.0 + 5.0, footprint * 13.0, 3) * 0.3 + Noise(p / 19.0) * 0.1;
}

struct Floe
{
	float crust;  // 0 melt .. 1 crust
	float inner;  // 0 at the edge of a patch .. 1 deep inside
	float pores;  // glowing holes in the crust
	float rim;    // hot edge of each floe
	float height; // relief of the crust, world units
};

// threshold: the higher, the less crust.  px: world units per pixel.
Floe LavaFloe(vec2 p, float px, float threshold)
{
	Floe f;
	float field = CrustField(p, px / 64.0);
	float cover = smoothstep(threshold, threshold + 0.05, field);
	f.inner = smoothstep(threshold, threshold + 0.22, field);

	// the patches are broken into small floes, more so near their edges;
	// their outlines are ragged
	vec2 id;
	vec2 rag = vec2(Noise(p / 2.3), Noise(p / 2.3 + 7.0)) * 0.18 + vec2(Noise(p / 9.0), Noise(p / 9.0 + 4.0)) * 0.6;
	vec2 F = Voronoi(p / 17.0 + rag, id);
	float edge = F.y - F.x;
	float gap = mix(0.3, 0.02, f.inner) * (0.6 + 0.8 * Hash12(id));
	float aa = fwidth(edge);
	float solid = smoothstep(gap - aa, gap + aa + 0.1, edge);
	// tiny floes far from the patch melt away
	solid *= step(0.25, Hash12(id + 3.1) + f.inner);
	f.crust = cover * solid;
	// the crust is thin and hot along the edge of each floe
	f.rim = 1.0 - smoothstep(gap, gap + 0.22, edge);

	// glowing pores and a net of fine cracks in the crust; the cracks are
	// gone from 1.5 units a pixel on (fine is 0 there), so their Voronoi
	// only runs below that.  The test has a margin of the pixel's quad
	// (fwidth): every neighbour of a pixel that needs the cracks runs it
	// too, which keeps fwidth(hedge) defined.
	f.pores = smoothstep(0.72, 0.92, Noise(p / 2.7 + id * 7.0)) * smoothstep(0.35, 0.8, Noise(p / 13.0 + 2.0));
	if (px - 2.0 * fwidth(px) < 1.5)
	{
		vec2 id2;
		vec2 G = Voronoi(p / 4.0 + rag * 2.0 + id * 5.0, id2);
		float hedge = G.y - G.x;
		float haa = fwidth(hedge) + px / 4.0 * 0.5;
		float fine = (1.0 - smoothstep(0.02, 0.06 + haa, hedge)) * (1.0 - smoothstep(0.5, 1.5, px));
		f.pores = max(f.pores, fine * 0.6 * Hash12(id2 + 1.7));
	}

	// rough, clinkery relief (the fine noise only where lod is not 0)
	float lod = 1.0 - smoothstep(0.25, 0.7, px);
	float rough = Fbm(p / 3.0 + id * 3.0, px / 3.0, 4);
	if (lod > 0.0)
		rough += 0.3 * lod * Noise(p / 1.3);
	f.height = f.crust * smoothstep(gap, gap + 0.35, edge) * (1.0 + 3.0 * rough) * (1.0 - 0.7 * f.pores);
	return f;
}

Floe MixFloe(Floe a, Floe b, float w)
{
	Floe f;
	f.crust = mix(a.crust, b.crust, w);
	f.inner = mix(a.inner, b.inner, w);
	f.pores = mix(a.pores, b.pores, w);
	f.rim = mix(a.rim, b.rim, w);
	f.height = mix(a.height, b.height, w);
	return f;
}

// ---------------------------------------------------------------------------

// The two flow phases are only both needed while they cross-fade (w is 0 or
// 1 for most of the cycle, and the same over the whole screen).
float TexHeat2(vec2 a, vec2 b, float w)
{
	if (w <= 0.0)
		return TexHeat(a);
	if (w >= 1.0)
		return TexHeat(b);
	return mix(TexHeat(a), TexHeat(b), w);
}

Floe LavaFloe2(vec2 a, vec2 b, float px, float threshold, float w)
{
	if (w <= 0.0)
		return LavaFloe(a, px, threshold);
	if (w >= 1.0)
		return LavaFloe(b, px, threshold);
	return MixFloe(LavaFloe(a, px, threshold), LavaFloe(b, px, threshold), w);
}

// How close the bank or the bottom is under this pixel: 1 at the waterline,
// 0 from some units of depth on (or without the prepass depth).
float Shore(float range)
{
	if (u_DepthInfo.y <= 0.0)
		return 0.0;
	float scene = texture(u_DepthMap, gl_FragCoord.xy * u_DepthInfo.zw).r;
	float zScene = u_DepthInfo.y / mix(u_DepthInfo.x, 1.0, scene);
	float zHere = u_DepthInfo.y / mix(u_DepthInfo.x, 1.0, gl_FragCoord.z);
	return 1.0 - smoothstep(0.0, range, zScene - zHere);
}

vec3 SoftClip(vec3 c)
{
	return u_Flow.w > 0.5 ? c : 1.0 - exp(-c);
}

// Normal from a height field given in world units, with screen derivatives
// (surface gradient bump mapping)
vec3 BumpNormal(vec3 N, vec3 pos, float h)
{
	vec3 dpdx = dFdx(pos);
	vec3 dpdy = dFdy(pos);
	vec3 r1 = cross(dpdy, N);
	vec3 r2 = cross(N, dpdx);
	float det = dot(dpdx, r1);
	vec3 grad = sign(det) * (dFdx(h) * r1 + dFdy(h) * r2);
	return normalize(abs(det) * N - grad);
}

void main()
{
	float t = u_Time;
	int mode = int(u_Params.x + 0.5);
	float plate = u_Params.z;
	float glow = u_Params.w;
	float speed = u_Flow.z;
	vec3 N = normalize(var_Normal);
	vec3 pos = var_Position;
	vec3 V = normalize(u_ViewOrigin - pos);

	// the plane of the surface; a pool is seen from both sides
	vec2 uv;
	vec2 down = vec2(0.0);
	float steep = 1.0 - smoothstep(0.55, 0.8, abs(N.z));
	if (steep < 0.5)
	{
		uv = pos.xy;
		if (abs(N.z) < 0.985)
			down = -normalize(N.xy) * (1.0 - abs(N.z)) * 4.0;
	}
	else
	{
		vec3 side = normalize(cross(vec3(0.0, 0.0, 1.0), N));
		uv = vec2(dot(pos, side), pos.z);
		down = vec2(0.0, -1.0);
	}

	// the river of the original shader: its tcMod scroll mapped to the plane
	vec2 river = vec2(0.0);
	if (dot(u_Flow.xy, u_Flow.xy) > 0.0)
	{
		vec2 dux = dFdx(uv), duy = dFdy(uv);
		vec2 dtx = dFdx(var_TexCoord), dty = dFdy(var_TexCoord);
		float det = dtx.x * dty.y - dtx.y * dty.x;
		if (abs(det) > 1e-12)
		{
			// d(uv)/d(st): columns are the plane directions of s and t
			vec2 ds = (dux * dty.y - duy * dtx.y) / det;
			vec2 dt = (duy * dtx.x - dux * dty.x) / det;
			// a scroll moves the picture towards lower texture coordinates
			river = -(ds * u_Flow.x + dt * u_Flow.y);
			float len = length(river);
			if (len > 90.0)
				river *= 90.0 / len;
		}
	}

	// pools turn over slowly
	vec2 convect = steep < 0.5 ? LavaPoolVelocity(uv, t * speed) : vec2(0.0);

	vec2 flow = river * speed + convect * speed + down * 55.0 * steep * speed;
	float fast = clamp(length(river) / 30.0 + steep, 0.0, 1.0);
	float period = mix(9.0, 1.6, fast);

	// two-phase flow mapping, with a short cross-fade so the pattern rarely shows twice
	float ph0 = fract(t / period);
	float ph1 = fract(t / period + 0.5);
	float w = smoothstep(0.3, 0.7, abs(2.0 * ph0 - 1.0));
	vec2 jump0 = vec2(0.31, 0.17) * floor(t / period) * plate;
	vec2 jump1 = vec2(0.23, 0.41) * floor(t / period + 0.5) * plate + vec2(plate * 0.5);
	vec2 uv0 = uv - flow * ph0 * period + jump0;
	vec2 uv1 = uv - flow * ph1 * period + jump1;

	// falls and rivers are stretched along the flow
	vec2 stretch = vec2(1.0);
	mat2 toFlow = mat2(1.0);
	if (fast > 0.3 && dot(flow, flow) > 1.0)
	{
		vec2 fd = normalize(flow);
		toFlow = mat2(fd.y, fd.x, -fd.x, fd.y);
		stretch = vec2(1.0, mix(1.0, 0.45, fast));
	}

	float footprint = length(fwidth(uv)) / plate;

	// the simulation: crust thickness and heat of the pool
	vec4 sim = vec4(0.6, 0.0, 0.0, 0.0);
	float simOn = (mode >= 3 && u_SimInfo.y > 0.5 && steep < 0.5) ? 1.0 : 0.0;
	if (simOn > 0.5)
		sim = texture(u_SimMap, uv * u_SimInfo.x);

	vec3 color;
	float alpha = 1.0;
	int look = int(u_SimInfo.z + 0.5);

	// texture coordinates per world unit of the original shader, so the
	// texture keeps its size; the orientation does not matter for a liquid
	float texScale = (length(dFdx(var_TexCoord)) + length(dFdy(var_TexCoord))) / max(length(dFdx(uv)) + length(dFdy(uv)), 1e-4);
	texScale = clamp(texScale, 1.0 / 2048.0, 1.0 / 8.0);
	const mat2 rot = mat2(0.8, 0.6, -0.6, 0.8);
	vec2 p0 = (toFlow * uv0) * stretch;
	vec2 p1 = (toFlow * uv1) * stretch + vec2(37.0, 91.0);

	Dome dm = NoDome();
	float px = footprint * plate;  // world units per pixel

	float shore = Shore(u_Params.y < 0.5 ? 14.0 : 4.0);

	if (u_Params.y < 0.5)
	{
		// ------------------------------------------------------------- lava
		// the original texture at its size and at three times it, turned, both
		// carried by the flow; slow churn on top
		float hA = TexHeat2(p0 * texScale, p1 * texScale, w);
		float hB = TexHeat2(rot * p0 * texScale * 0.33 + 0.13, rot * p1 * texScale * 0.33 + 0.71, w);
		float churn = Fbm(uv / 300.0 + vec2(t * 0.015, -t * 0.011) * speed, footprint * 6.0, 3);
		float heat = clamp((hA * 0.62 + hB * 0.38) * (0.7 + 0.6 * churn), 0.0, 1.0);

		if (mode >= 2 && steep < 0.5)
			dm = Bubbles(uv, t, 1.0, 1.0 - fast, px);

		float Kmelt = mix(1110.0, 1520.0, pow(heat, 1.25)) + 90.0 * dm.open + 60.0 * dm.ring;

		// floating crust
		Floe fl;
		fl.crust = 0.0;
		fl.inner = 0.0;
		fl.pores = 0.0;
		fl.rim = 0.0;
		fl.height = 0.0;
		if (look >= 2)
		{
			float threshold = look >= 3 ? 0.40 : 0.48;
			if (simOn > 0.5)
				threshold = mix(0.6, 0.42, sim.r);
			threshold -= 0.12 * shore;
			fl = LavaFloe2(p0, p1, px, threshold, w);
			fl.crust *= 1.0 - dm.open;
		}
		// the melt cools against the banks
		Kmelt -= 130.0 * shore;

		// crust: cold inside, warmer towards its edges, glowing pores; the
		// melt next to it is a little cooler
		float Kcrust = 680.0 + 250.0 * (1.0 - fl.inner) + 380.0 * fl.rim * fl.rim + 420.0 * fl.pores + 100.0 * heat;
		Kmelt -= 90.0 * fl.inner * (1.0 - fl.crust);
		float K = mix(Kmelt, Kcrust, fl.crust);
		// a dome is wrapped in a skin of crust that stretches, mottles and
		// glows through as it thins; the fold round its foot stays dark
		float mottle = Noise(uv / 1.6 + 3.0) * 0.6 + Noise(uv / 0.7) * 0.4;
		float Kskin = mix(1060.0, 1430.0, dm.skin) - 150.0 * mottle * (1.0 - dm.skin);
		K = mix(K, Kskin, dm.cover);
		float fold = smoothstep(0.8, 2.5, length(dm.grad)) * dm.cover;
		K -= 120.0 * fold;
		// the crown of a burst is a lip of fresh melt
		K = max(K, mix(K, Kmelt + 40.0, dm.ring));
		vec3 emit = Blackbody(K) * glow;

		// ashy crust: rough, dark grey-brown, lit from above by the sky and
		// from below by the melt round it
		float heightU = fl.height + heat * 0.6;
		vec3 Nb = BumpNormal(N * sign(dot(N, V) + 1e-4), pos, heightU);
		// the domes: an exact slope rather than screen derivatives
		Nb = normalize(Nb - vec3(dm.grad, 0.0) * (1.0 - steep));
		float ash = Noise(uv / 6.0) * 0.6 + Noise(uv / 1.7) * 0.4;
		vec3 albedo = mix(vec3(0.045, 0.04, 0.036), vec3(0.15, 0.135, 0.12), ash);
		vec3 warm = Blackbody(1350.0) * glow;
		vec3 sky = vec3(0.22, 0.2, 0.21);
		float up = clamp(Nb.z * 0.6 + 0.4, 0.0, 1.0);
		vec3 diffuse = albedo * (sky * up + warm * (0.04 + 0.12 * (1.0 - fl.inner)));

		// the melt is glossy, the stretched skin of a dome even more
		float rough = mix(mix(0.2, 0.85, fl.crust), 0.14, dm.cover);
		vec3 Hh = normalize(V + normalize(vec3(0.3, 0.2, 1.0)));
		float nh = max(dot(Nb, Hh), 0.0);
		float a2 = rough * rough * rough * rough;
		float dd = nh * nh * (a2 - 1.0) + 1.0;
		float ggx = min(a2 / (3.14159 * dd * dd), 30.0);
		float fres = 0.04 + 0.96 * pow(1.0 - clamp(dot(Nb, V), 0.0, 1.0), 5.0);
		vec3 spec = (sky * (ggx * 0.2 + 0.5) + warm * 0.03) * fres;

		color = emit + diffuse * max(fl.crust, dm.cover * (1.0 - dm.skin)) * (1.0 - 0.8 * fl.rim) + spec * (1.0 - 0.7 * fl.rim * fl.crust) * (1.0 + 2.0 * dm.cover);
	}
	else
	{
		// ------------------------------------------------------------ slime
		float hA = TexHeat2(p0 * texScale, p1 * texScale, w);
		float hB = TexHeat2(rot * p0 * texScale * 0.4 + 0.3, rot * p1 * texScale * 0.4 + 0.9, w);
		float churn = Fbm(uv / 220.0 + vec2(t * 0.02, -t * 0.013) * speed, footprint * 4.0, 3);
		float activity = clamp((hA * 0.55 + hB * 0.45) * (0.5 + churn), 0.0, 1.0);

		if (mode >= 2 && steep < 0.5)
			dm = Bubbles(uv, t, 0.75, 1.0 - fast, px);

		// scum: dark film drifting in ragged patches that break up
		Floe fl;
		fl.crust = 0.0;
		fl.inner = 0.0;
		fl.pores = 0.0;
		fl.rim = 0.0;
		fl.height = 0.0;
		if (look >= 2)
		{
			fl = LavaFloe2(p0 * 0.8, p1 * 0.8, px, look >= 3 ? 0.5 : 0.58, w);
			fl.crust *= 1.0 - dm.open;
		}

		// foam and residue along the banks and round the rings of popped bubbles:
		// small bubbly cells, broken up
		vec2 fid;
		vec2 FF = Voronoi(uv / 2.2 + vec2(t * 0.05, 0.0) * speed, fid);
		float cellsF = smoothstep(0.02, 0.25, FF.y - FF.x) * (1.0 - smoothstep(0.6, 1.2, footprint * plate / 2.2));
		float foam = clamp(shore * 1.2 - 0.45 + (Noise(uv / 7.0 + t * 0.1) - 0.5) * 0.5, 0.0, 1.0) * 0.85;
		foam = max(foam, dm.ring * 0.45);
		foam *= 0.55 + 0.45 * cellsF;
		foam *= 1.0 - fl.crust * 0.5;

		float heightU = fl.height * 0.4 + activity * 0.8 + foam * 0.8 + (Noise(uv / 9.0 + t * 0.4) - 0.5) * 0.6;
		vec3 Nb = BumpNormal(N * sign(dot(N, V) + 1e-4), pos, heightU);
		Nb = normalize(Nb - vec3(dm.grad, 0.0) * (1.0 - steep));

		vec3 tint = u_Tint.rgb;
		// a sickly glow from inside a murky liquid, not heat
		vec3 emit = tint * glow * (0.06 + 0.7 * activity * activity) * (1.0 - 0.9 * fl.crust) * (1.0 - 0.7 * foam);
		// a dome is a film: the glow of the liquid shows through it
		emit += tint * glow * (dm.ring * 0.12 + dm.cover * (0.15 + 0.35 * dm.skin));
		// the scum glows faintly at its edges and pores
		emit += tint * glow * 0.06 * fl.crust * fl.pores;

		vec3 murk = mix(vec3(0.05, 0.06, 0.03), tint * 0.22, 0.6);
		vec3 albedo = mix(murk, vec3(0.08, 0.075, 0.04) * (0.6 + 0.8 * Noise(uv / 5.0)), fl.crust);
		albedo = mix(albedo, mix(vec3(0.55, 0.58, 0.4), tint * 0.6 + 0.25, 0.35), foam);
		vec3 sky = vec3(0.12, 0.12, 0.13);
		vec3 diffuse = albedo * (sky + tint * glow * 0.1);

		float rough = mix(mix(mix(0.1, 0.7, fl.crust), 0.5, foam), 0.08, dm.cover);
		vec3 Hh = normalize(V + vec3(0.0, 0.0, 1.0));
		float nh = max(dot(Nb, Hh), 0.0);
		float a2 = rough * rough * rough * rough;
		float dd = nh * nh * (a2 - 1.0) + 1.0;
		float ggx = min(a2 / (3.14159 * dd * dd), 30.0);
		float fres = 0.02 + 0.98 * pow(1.0 - clamp(dot(Nb, V), 0.0, 1.0), 5.0);
		vec3 spec = (sky * 2.0 + tint * glow * 0.15) * (ggx * 0.2 + 0.5) * fres;

		color = emit + diffuse + spec * (1.0 + 2.5 * dm.cover);
		alpha = mix(u_Tint.a, 1.0, max(max(fl.crust, foam), dm.cover));
	}

	out_Color = vec4(SoftClip(color), alpha);
}
