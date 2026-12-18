// Lens flares and lens dirt (tr_lensflare.c).  One file, one pass per define:
//
// PASS_BRIGHT     a quarter of the resolution: the scene times the exposure
//                 the tone mapping will apply, through a soft threshold, so
//                 only the brightest pixels are left.  4 bilinear taps, 16
//                 pixels per texel.  Plus the map's sun, where the sky shows
//                 in its direction.
// PASS_DOWN       half the size again, a small tent blur on the way.
// PASS_ENERGY     how much bright light reaches each part of the lens: every
//                 texel of the smallest image, weighted by a wide, heavy
//                 tailed kernel.  A tiny target the composite reads blurred;
//                 its alpha is the mean brightness of the whole image.
// PASS_GHOSTS     the ghosts (the bright image scaled through the centre of
//                 the view, tinted, with a slight chromatic split), a halo
//                 ring and a soft glare around each light.
// PASS_COMPOSITE  ghosts * strength + dirt * light * strength (+ the sun's
//                 own glare), divided by the exposure, added to the scene
//                 before the tone mapping.
//
// Everything runs in view coordinates (var_TexCoords, 0..1 over the view)
// and samples each image only inside the view's own rectangle, so split
// views do not bleed into one another.

in vec2 var_TexCoords;
out vec4 out_Color;

uniform sampler2D u_Source;
uniform vec4 u_SourceRect;    // the view inside u_Source: xy origin, zw size, in uv (PASS_ENERGY: in texels)
uniform vec4 u_SourceTexel;   // xy: 1 / size of u_Source
uniform vec4 u_Params;
uniform vec4 u_Params2;

// a point of the view (0..1) inside an image, kept half a texel inside the
// view's rectangle so bilinear taps never reach a neighbouring view
vec2 rectUv(vec4 rect, vec2 texel, vec2 q)
{
	vec2 lo = rect.xy + 0.5 * texel;
	vec2 hi = rect.xy + rect.zw - 0.5 * texel;
	return min(max(rect.xy + q * rect.zw, lo), hi);
}

vec3 fetch(vec2 uv)
{
	vec2 lo = u_SourceRect.xy + 0.5 * u_SourceTexel.xy;
	vec2 hi = u_SourceRect.xy + u_SourceRect.zw - 0.5 * u_SourceTexel.xy;
	return texture(u_Source, min(max(uv, lo), hi)).rgb;
}

#if defined(PASS_BRIGHT) || defined(PASS_COMPOSITE)

// u_Levels   the tone mapping's levels (tonemap_fp.glsl): its g holds the
//            average log luminance it exposes for, 0..1 for -10..10
// u_Tone     x: its average level's linear value over the white point's,
//            yz: the auto exposure range, w: 1 when u_Levels is read, 0
//            when the exposure given is all of it (no tone mapping)
uniform sampler2D u_Levels;
uniform vec4 u_Tone;

// the exposure the tone mapping is about to apply, as tonemap_fp.glsl
// works it out: 1 is then white on screen
float toneExposure(float fixedPart)
{
	if (u_Tone.w <= 0.0)
		return fixedPart;
	float logAvg = clamp(texture(u_Levels, vec2(0.5)).g * 20.0 - 10.0, -u_Tone.z, -u_Tone.y);
	return fixedPart * u_Tone.x * exp2(-logAvg);
}

#endif

#if defined(PASS_BRIGHT)

// u_Params   x: threshold, y: knee (how far below it a pixel starts to
//            count), z: exposure (the part known on the CPU, see toneExposure)
// u_Params2  the map's sun, when the sky shows where it is: xy its place
//            in the view, z its radius in view heights, w its brightness
// u_SunColor rgb: the sun's colour, w: view aspect (width / height)

uniform sampler2D u_Depth;
uniform vec4 u_SunColor;

vec3 brightTap(vec2 uv, float exposure)
{
	vec3 c = clamp(fetch(uv) * exposure, 0.0, 64.0);
	// between luminance and the brightest channel: white light and the hot
	// core of a fire pass, a lit wall in a saturated colour mostly does not
	float b = 0.5 * (dot(c, vec3(0.2126, 0.7152, 0.0722)) + max(c.r, max(c.g, c.b)));
	// past white (HDR) it keeps growing, more slowly
	return c * smoothstep(u_Params.x - u_Params.y, u_Params.x, b) / (1.0 + 0.5 * max(b - 1.0, 0.0));
}

// how much of the sky shows at a tap: the sky is drawn at the far plane
float skyTap(vec2 uv)
{
	vec2 lo = u_SourceRect.xy + 0.5 * u_SourceTexel.xy;
	vec2 hi = u_SourceRect.xy + u_SourceRect.zw - 0.5 * u_SourceTexel.xy;
	return step(0.99999, texture(u_Depth, min(max(uv, lo), hi)).r);
}

void main()
{
	vec2 uv = u_SourceRect.xy + var_TexCoords * u_SourceRect.zw;
	vec2 t = u_SourceTexel.xy;
	float e = toneExposure(u_Params.z);
	vec3 c = brightTap(uv + vec2(-t.x, -t.y), e) + brightTap(uv + vec2(t.x, -t.y), e) +
	         brightTap(uv + vec2(-t.x, t.y), e) + brightTap(uv + vec2(t.x, t.y), e);
	c *= 0.25;

	// The map's sun (q3map_sun), for skies that do not draw one: a small,
	// very bright disc where the sky is visible at its place, so walls and
	// players in front of it hide it.
	if (u_Params2.w > 0.0) {
		float d = length((var_TexCoords - u_Params2.xy) * vec2(u_SunColor.w, 1.0)) / u_Params2.z;

		if (d < 1.0) {
			float sky = 0.25 * (skyTap(uv + vec2(-t.x, -t.y)) + skyTap(uv + vec2(t.x, -t.y)) +
			                    skyTap(uv + vec2(-t.x, t.y)) + skyTap(uv + vec2(t.x, t.y)));
			c += u_SunColor.rgb * (u_Params2.w * sky * (1.0 - smoothstep(0.5, 1.0, d)));
		}
	}

	out_Color = vec4(c, 0.0);
}

#elif defined(PASS_DOWN)

void main()
{
	vec2 uv = u_SourceRect.xy + var_TexCoords * u_SourceRect.zw;
	vec2 t = u_SourceTexel.xy;
	vec3 c = 0.5 * fetch(uv);
	c += 0.125 * (fetch(uv + vec2(-t.x, -t.y)) + fetch(uv + vec2(t.x, -t.y)) +
	              fetch(uv + vec2(-t.x, t.y)) + fetch(uv + vec2(t.x, t.y)));
	out_Color = vec4(c, 0.0);
}

#elif defined(PASS_ENERGY)

// u_SourceRect  the view inside the smallest image, in texels
// u_Params      x: kernel radius, in view heights, y: view aspect (width / height)
//
// rgb: the light reaching this part of the lens; a: the mean brightness of
// the whole bright image (the same in every texel), which tells a few
// bright things on a dark screen from a screen that is bright all over

void main()
{
	ivec2 o = ivec2(u_SourceRect.xy);
	ivec2 n = max(ivec2(u_SourceRect.zw), ivec2(1));
	vec2 aspect = vec2(u_Params.y, 1.0);
	float invR2 = 1.0 / (u_Params.x * u_Params.x);
	vec3 sum = vec3(0.0);
	float wsum = 0.0, mean = 0.0;

	for (int y = 0; y < n.y; y++) {
		for (int x = 0; x < n.x; x++) {
			vec2 d = (var_TexCoords - (vec2(x, y) + 0.5) / vec2(n)) * aspect;
			// lens scatter: most of it close by, a long tail across the frame
			float w = 1.0 / (1.0 + dot(d, d) * invR2);
			vec3 c = texelFetch(u_Source, o + ivec2(x, y), 0).rgb;
			sum += w * c;
			wsum += w;
			mean += dot(c, vec3(0.2126, 0.7152, 0.0722));
		}
	}
	out_Color = vec4(sum / wsum, mean / float(n.x * n.y));
}

#elif defined(PASS_GHOSTS)

// u_Source   the bright image at 1/8, for the glare
// u_Blur     the bright image at 1/16, for the ghosts, each read through a
//            small defocus kernel (four taps), wider for the large ones.
//            Ghosts are defocused images of the light: read from 1/8 a wall
//            lit by a blast came back as a sharp copy of its relief, in
//            colours (FX-40 on Titan, HD textures); from 1/32 a small light
//            came back blocky
// u_Halo     the bright image at 1/32, for the halo
// u_Energy   its alpha: the mean brightness of the bright image
// u_Params   x: view aspect, y: halo radius in view heights, z: chromatic
//            split, w: halo weight
// u_Params2  xy: 1 / size of u_Halo, z: how much a screen bright all over
//            dims the flares, w: glare weight

uniform sampler2D u_Halo;
uniform sampler2D u_Blur;
uniform sampler2D u_Energy;
uniform vec4 u_HaloRect;
uniform vec4 u_BlurRect;

#define GHOSTS 5

// Where each ghost sits, as a multiple of the light's offset from the centre
// of the view (negative: mirrored through it); its size scales the same way.
// The tints are those of lens coatings; the small ghosts are the bright ones.
const float ghostPos[GHOSTS] = float[GHOSTS](-0.32, -0.62, -1.0, -1.55, 0.42);
const vec3 ghostTint[GHOSTS] = vec3[GHOSTS](vec3(1.0, 0.62, 0.30), vec3(0.35, 0.80, 1.0), vec3(0.80, 0.45, 1.0),
                                            vec3(0.45, 1.0, 0.55), vec3(1.0, 0.85, 0.50));
const float ghostWeight[GHOSTS] = float[GHOSTS](1.0, 0.75, 0.55, 0.3, 0.45);

// fades a tap out near the edge of the view instead of smearing the edge
float window(vec2 q)
{
	vec2 w = smoothstep(vec2(0.0), vec2(0.08), q) * smoothstep(vec2(0.0), vec2(0.08), 1.0 - q);
	return w.x * w.y;
}

// one colour of a ghost at q (view uv): four bilinear taps on a rotated
// grid r texels of the 1/16 image around it, so the ghost is a soft blob
float ghostTap(vec2 q, int ch, float r, vec2 texel)
{
	vec2 uv = rectUv(u_BlurRect, texel, q);
	vec2 lo = u_BlurRect.xy + 0.5 * texel;
	vec2 hi = u_BlurRect.xy + u_BlurRect.zw - 0.5 * texel;
	vec2 a = vec2(0.92, 0.38) * r * texel;
	vec2 b = vec2(-0.38, 0.92) * r * texel;
	return 0.25 * (texture(u_Blur, clamp(uv + a, lo, hi))[ch] + texture(u_Blur, clamp(uv - a, lo, hi))[ch] +
	               texture(u_Blur, clamp(uv + b, lo, hi))[ch] + texture(u_Blur, clamp(uv - b, lo, hi))[ch]);
}

void main()
{
	vec2 c = var_TexCoords - 0.5;
	vec3 ghosts = vec3(0.0);
	vec3 halo = vec3(0.0);
	vec2 blurTexel = 1.0 / vec2(textureSize(u_Blur, 0));
	int i, ch;

	for (i = 0; i < GHOSTS; i++) {
		vec3 g;
		for (ch = 0; ch < 3; ch++) {
			// red a little further out than green, blue a little closer in
			vec2 q = 0.5 + c / (ghostPos[i] * (1.0 + u_Params.z * float(1 - ch)));
			g[ch] = ghostTap(q, ch, abs(ghostPos[i]) < 0.9 ? 0.9 : 1.6, blurTexel);
			g[ch] *= window(q);
		}
		ghosts += g * ghostTint[i] * ghostWeight[i];
	}
	// lens vignetting: the ghosts dim towards the corners
	ghosts *= 1.0 - smoothstep(0.7, 1.4, 2.0 * length(c));

	// The halo: each pixel looks for a light one halo radius closer to the
	// centre.  A light at the centre makes a full ring; further out the ring
	// thins to an arc beyond the light and fades.
	{
		vec2 aspect = vec2(u_Params.x, 1.0);
		vec2 p = c * aspect;
		float len = length(p);
		vec2 dir = p / max(len, 1.0e-4);

		for (ch = 0; ch < 3; ch++) {
			vec2 s = p - dir * (u_Params.y * (1.0 + 0.6 * u_Params.z * float(ch - 1)));
			vec2 q = 0.5 + s / aspect;
			float fade = 1.0 - smoothstep(0.1, 0.8, length(s));
			halo[ch] = texture(u_Halo, rectUv(u_HaloRect, u_Params2.xy, q))[ch] * window(q) * fade;
		}
		halo *= u_Params.w * smoothstep(0.0, 0.05, len);
	}

	// a soft glare around the light itself: a disc of taps, so a small light
	// glows round and not in the squares of the small image
	vec3 glare = vec3(0.0);
	for (i = 0; i < 8; i++) {
		float a = 0.7854 * float(i);
		vec2 o = vec2(cos(a), sin(a)) * 2.5 * u_SourceTexel.xy / u_SourceRect.zw;
		glare += texture(u_Source, rectUv(u_SourceRect, u_SourceTexel.xy, var_TexCoords + o)).rgb;
	}
	glare = u_Params2.w * (glare + 2.0 * texture(u_Source, rectUv(u_SourceRect, u_SourceTexel.xy, var_TexCoords)).rgb) * 0.1;

	// Ghosts are faint copies, strong next to a few very bright things on a
	// dark screen.  A screen that is bright all over (a white sky, the void
	// outside a map) would copy itself in large coloured slabs instead.
	float contrast = 1.0 / (1.0 + u_Params2.z * texture(u_Energy, vec2(0.5)).a);

	out_Color = vec4((ghosts + halo + glare) * contrast, 0.0);
}

#elif defined(PASS_COMPOSITE)

// u_Source    the ghosts (or, r_lensFlareDebug 2, the bright pass)
// u_Energy    the light reaching the lens, over the whole view
// u_Dirt      the dirt texture
// u_DirtScale xy: the view's uv scaled about the centre into the dirt
//             texture, so the specks stay round and cover the view
// u_Params    x: flare strength, y: dirt strength, z: dirt gain, w: exposure
//             (the part known on the CPU, see toneExposure)
// u_Params2   x: alpha to write (1 when the lens replaces the scene, r_lensFlareDebug),
//             y: how much a screen bright all over dims the dirt,
//             z: how much the sun lights the dirt (0: no sun, or no dirt)
// u_SunParams the map's sun, when it is in front of the camera: xy its place
//             in the view, z its radius in view heights, w the brightness of
//             its glare (0: no flares)
// u_SunColor  rgb: the sun's colour, w: view aspect
// u_Depth     the scene depth, to keep the sun behind walls

uniform sampler2D u_Energy;
uniform sampler2D u_Dirt;
uniform sampler2D u_Depth;
uniform vec4 u_DirtScale;
uniform vec4 u_SunParams;
uniform vec4 u_SunColor;
uniform vec4 u_DepthRect;

float skyAt(vec2 q)
{
	return step(0.99999, texture(u_Depth, u_DepthRect.xy + clamp(q, 0.0, 1.0) * u_DepthRect.zw).r);
}

void main()
{
	vec2 uv = var_TexCoords;
	vec3 lens = vec3(0.0);

	// the map's sun: how much of it the sky shows, and how far this pixel is
	float seen = 0.0, d = 1.0;
	if (u_SunParams.w > 0.0 || u_Params2.z > 0.0) {
		vec2 aspect = vec2(u_SunColor.w, 1.0);
		vec2 o = vec2(0.7 * u_SunParams.z) / aspect;
		seen = 0.2 * (skyAt(u_SunParams.xy) + skyAt(u_SunParams.xy + vec2(o.x, o.y)) + skyAt(u_SunParams.xy + vec2(-o.x, o.y)) +
		              skyAt(u_SunParams.xy + vec2(o.x, -o.y)) + skyAt(u_SunParams.xy + vec2(-o.x, -o.y)));
		d = length((uv - u_SunParams.xy) * aspect);
	}

	if (u_Params.x > 0.0)
		lens += u_Params.x * texture(u_Source, rectUv(u_SourceRect, u_SourceTexel.xy, uv)).rgb;

	if (u_Params.y > 0.0) {
		// a little bright light lights the dirt near it, a flash lights all
		// of it; against a screen bright all over the dirt shows less.  The
		// sun, far brighter than anything the screen can hold, lights the
		// dirt around it directly.
		vec4 energy = texture(u_Energy, uv);
		vec3 sunLight = u_SunColor.rgb * (u_Params2.z * seen / (1.0 + d * d * 12.0));
		vec3 lit = (1.0 - exp(-u_Params.z * energy.rgb - sunLight)) / (1.0 + u_Params2.y * energy.a);
		vec3 dirt = texture(u_Dirt, 0.5 + (uv - 0.5) * u_DirtScale.xy).rgb;
		lens += u_Params.y * dirt * lit;
	}

	// The sun's own glare, for skies that do not draw it: a blown out core
	// where the sky shows at this pixel, and a soft glow around it as much
	// as the sky shows around the sun.
	if (u_SunParams.w > 0.0) {
		float r = u_SunParams.z;
		float core = (1.0 - smoothstep(0.6 * r, r, d)) * skyAt(uv);
		float glow = r * r / (d * d + r * r);
		lens += u_SunColor.rgb * (u_SunParams.w * (1.5 * core + 0.4 * glow * seen));
	}

	out_Color = vec4(lens / toneExposure(u_Params.w), u_Params2.x);
}

#endif
