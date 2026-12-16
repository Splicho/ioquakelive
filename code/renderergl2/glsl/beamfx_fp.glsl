// Energy beams (tr_beamfx.c): shades by where the eye ray passes closest
// to the segment.  Additive into the (HDR) scene target.
//
// kinds (BEAMFX_* in tr_types.h): 0 a soft line, 1 a hot core with a halo,
// 2 a liquid plasma tube (ray marched), 3 an ion beam with packets,
// 4 light scattered by the air around a beam

uniform sampler2D u_Data;
uniform vec4 u_ViewOrigin;
uniform vec4 u_Pixel;       // x: size of a pixel one unit away
uniform vec4 u_Crosshair;   // xy: middle of the view (window pixels), z: calm radius, w: dimmest

in vec3 var_World;
in float var_Side;
flat in int var_Id;

out vec4 out_Color;

#define FLAG_OWN 1
#define FLAG_TAPER 2
#define FLAG_CHEAP 4

float Hash(vec3 p)
{
	p = fract(p * 0.1031);
	p += dot(p, p.zyx + 31.32);
	return fract((p.x + p.y) * p.z);
}

float Noise(vec3 p)
{
	vec3 i = floor(p);
	vec3 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	return mix(mix(mix(Hash(i), Hash(i + vec3(1, 0, 0)), f.x),
	               mix(Hash(i + vec3(0, 1, 0)), Hash(i + vec3(1, 1, 0)), f.x), f.y),
	           mix(mix(Hash(i + vec3(0, 0, 1)), Hash(i + vec3(1, 0, 1)), f.x),
	               mix(Hash(i + vec3(0, 1, 1)), Hash(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}

void main()
{
	vec4 d0 = texelFetch(u_Data, ivec2(0, var_Id), 0);
	vec4 d1 = texelFetch(u_Data, ivec2(1, var_Id), 0);
	vec4 d2 = texelFetch(u_Data, ivec2(2, var_Id), 0);
	vec4 d3 = texelFetch(u_Data, ivec2(3, var_Id), 0);
	vec4 d4 = texelFetch(u_Data, ivec2(4, var_Id), 0);

	int kind = int(d3.x + 0.5);
	int flags = int(d3.w + 0.5);
	float time = d3.y;
	float seed = d1.w;

	vec3 ro = u_ViewOrigin.xyz;
	vec3 rd = normalize(var_World - ro);
	vec3 a = d0.xyz;
	vec3 u = d1.xyz - a;
	float len2 = dot(u, u);
	float len = sqrt(len2);

	// closest approach of the ray (ro + s rd) and the line (a + t u)
	vec3 w0 = ro - a;
	float B = dot(rd, u);
	float D = dot(rd, w0);
	float E = dot(u, w0);
	float t, s;
	if (len < 0.01)
	{
		t = 0.0;
	}
	else
	{
		float den = len2 - B * B;
		t = den > 1e-5 * len2 ? (E - B * D) / den : 0.5;
	}
	// lines measure to the infinite line (their quad already ends at the
	// segment's ends), the rest to the segment: round caps
	if (kind != 0)
		t = clamp(t, 0.0, 1.0);
	vec3 q = a + t * u;
	s = max(dot(q - ro, rd), 0.0);
	float dist = length(ro + s * rd - q);

	// a pixel's worth: thinner lines get wider and dimmer, not aliased
	float r = d0.w;
	float re = max(r, s * u_Pixel.x * 0.75);
	float energy = r / re;
	float x = dist / re;
	float along = d3.z + t * len;   // distance along the whole beam

	vec3 color = d2.rgb;
	float intensity = d2.a * energy;
	vec3 col = vec3(0.0);
	// glows right in front of the eye (the own gun) would fill the view
	float nearK = mix(0.25, 1.0, smoothstep(6.0, 90.0, s));

	if (kind == 0)
	{
		// d4.x: softness, 1 keeps the white out of the middle (haze)
		float core = exp(-x * x * 3.0);
		float halo = exp(-x * 1.6) * 0.3 * nearK;
		col = color * (halo + core) + vec3(core * core * 0.8 * (1.0 - d4.x));
		// a spark or an arc brushing the lens is a smear, not a light
		intensity *= smoothstep(6.0, 40.0, s);
	}
	else if (kind == 1)
	{
		// a white hot core that crackles along its length
		float n = Noise(vec3(along * 0.05 - time * 37.0, seed, time * 23.0));
		float flicker = 0.75 + 0.5 * n;
		float core = exp(-x * x * 6.0) * 1.7;
		float halo = exp(-x * 1.3) * 0.45 * flicker * nearK;
		// d4.x tints the core: 0 white hot, 1 the beam's colour
		col = mix(vec3(core), color * core, clamp(d4.x, 0.0, 1.0)) + color * (halo + core * 0.35);
	}
	else if (kind == 2)
	{
		// a liquid stream: march the chord of the ray through the tube,
		// noise stretched along the axis and scrolled down it
		vec3 dir = len > 0.01 ? u / len : vec3(0.0, 0.0, 1.0);
		vec3 e1 = normalize(cross(dir, abs(dir.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0)));
		vec3 e2 = cross(dir, e1);
		float flow = d4.x;
		float wobble = d4.y;
		float R = r;
		vec3 acc = vec3(0.0);
		if (dist < R)
		{
			float h = sqrt(R * R - dist * dist);
			// close to the eye (the own gun) the noise is big on screen anyway:
			// half the steps there, where the tube covers the most pixels
			int steps = ((flags & FLAG_CHEAP) != 0 || s < 96.0) ? 3 : 6;
			float dt = 2.0 * h / float(steps);
			for (int i = 0; i < 6; i++)
			{
				if (i >= steps)
					break;
				vec3 p = ro + (s - h + (float(i) + 0.5) * dt) * rd - a;
				float ta = dot(p, dir);
				vec3 rq = p - dir * ta;
				float ly = dot(rq, e1), lz = dot(rq, e2);
				float sw = ta * 0.045 + time * 2.5;
				float cs = cos(sw), sn = sin(sw);
				vec2 sp = vec2(cs * ly - sn * lz, sn * ly + cs * lz) / R;
				float n = 0.65 * Noise(vec3((d3.z + ta - time * flow) * 0.04, sp * 1.6 + seed))
				        + 0.35 * Noise(vec3((d3.z + ta - time * flow * 1.3) * 0.11, sp * 3.7 - seed));
				float rr = length(rq) / R;
				float surface = 0.5 + wobble * (n - 0.5) + 0.25;
				float dens = smoothstep(surface, surface - 0.3, rr);
				float hot = exp(-rr * rr * 7.0);
				acc += dens * mix(color, vec3(0.9, 1.2, 1.3), hot * 0.55) * (0.3 + 1.1 * n * n) * (dt / R);
			}
		}
		float halo = exp(-max(dist - R * 0.6, 0.0) / R * 2.2) * 0.18 * nearK;
		col = acc + color * halo;
		intensity = d2.a;
	}
	else if (kind == 4)
	{
		// light the beam scatters off the air: an infinite line light in a
		// thin homogeneous medium shows a glow falling as 1 / distance; it
		// fades out before the edge of the quad
		float scatter = 1.0 / (1.0 + x * 1.5);
		scatter *= 1.0 - smoothstep(4.5, 8.5, x);
		col = color * scatter * nearK;
	}
	else
	{
		// ion beam: a hard core with packets running down to the target
		float speed = d4.x, spacing = max(d4.y, 1.0), plen = max(d4.z, 1.0);
		float f = fract((along - time * speed) / spacing) - 0.5;
		float pk = exp(-pow(f * spacing / plen, 2.0) * 3.0);
		float core = exp(-x * x * 10.0) * 2.4 * (1.0 + 1.2 * pk);
		float halo = exp(-x * 1.1) * 0.32 * (1.0 + 2.0 * pk) * nearK;
		float wide = exp(-x * 0.55) * 0.1 * pk * nearK;
		col = vec3(core) + color * (halo + wide + core * 0.3);
	}

	// whatever the glow, nothing at the edge of the quad: close to the eye
	// the quad's width and the glow's reach can part
	intensity *= 1.0 - smoothstep(kind == 4 ? 0.5 : 0.85, 1.0, abs(var_Side));

	if ((flags & FLAG_TAPER) != 0)
		intensity *= pow(clamp(sin(3.14159 * clamp(t, 0.0, 1.0)), 0.0, 1.0), 0.6);

	if ((flags & FLAG_OWN) != 0)
	{
		// never blind the shooter where they aim
		float c = length(gl_FragCoord.xy - u_Crosshair.xy);
		intensity *= mix(u_Crosshair.w, 1.0, smoothstep(u_Crosshair.z * 0.35, u_Crosshair.z, c));
	}

	out_Color = vec4(col * intensity, 0.0);
}
