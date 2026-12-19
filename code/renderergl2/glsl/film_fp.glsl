// Film look: one full screen pass over the finished 3D scene, before the HUD.
//
// In order: chromatic aberration, sharpening, contrast, saturation, split
// toning, 3D LUT, vignette and grain.  Every stage is scaled by its own amount and
// costs nothing visible at zero; the two that need extra texture fetches are
// skipped outright.

uniform sampler2D u_TextureMap;
uniform sampler2D u_LutMap;     // 3D LUT, one N x N tile per blue slice

uniform vec2      u_InvTexRes;
uniform vec4      u_ViewInfo;   // xy: viewport origin in texture space, zw: 1 / viewport size
uniform vec4      u_FilmGrade;  // x: saturation, y: contrast, z: split toning, w: sharpen
uniform vec4      u_FilmLens;   // x: vignette, y: grain, z: chromatic aberration, w: grain size in pixels
uniform vec4      u_FilmLut;    // x: points per axis, y: tiles per row, z: strength
uniform vec4      u_FilmDisplay; // last colour step after this pass: x gamma exponent, y scale, z contrast
uniform float     u_Time;

varying vec2      var_TexCoords;

const vec3 LUMINANCE_VECTOR = vec3(0.2125, 0.7154, 0.0721);

// Both tints add up to roughly zero luminance, so toning shifts hue only.
const vec3 SHADOW_TINT    = vec3(-0.060,  0.010,  0.075);
const vec3 HIGHLIGHT_TINT = vec3( 0.050, -0.003, -0.080);

// Keeps a fetch inside the 3D view, which may be smaller than the screen.
vec2 InView(vec2 uv)
{
	vec2 inset = 0.5 * u_InvTexRes;

	return clamp(uv, u_ViewInfo.xy + inset, u_ViewInfo.xy + 1.0 / u_ViewInfo.zw - inset);
}

// Hash without sine: sin() of large arguments loses precision on GPUs and
// shows up as diagonal stripes, which this avoids.
vec3 Hash3(vec2 p)
{
	vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));

	p3 += dot(p3, p3.yxz + 33.33);

	return fract((p3.xxy + p3.yzz) * p3.zyx);
}

// Smoothly interpolated random values on a lattice, so a grain covers
// several pixels with soft edges instead of being one hard pixel.
vec3 ValueNoise(vec2 p)
{
	vec2 i = floor(p);
	vec2 f = fract(p);

	f = f * f * (3.0 - 2.0 * f);

	vec3 a = Hash3(i);
	vec3 b = Hash3(i + vec2(1.0, 0.0));
	vec3 c = Hash3(i + vec2(0.0, 1.0));
	vec3 d = Hash3(i + vec2(1.0, 1.0));

	return mix(mix(a, b, f.x), mix(c, d, f.x), f.y) - 0.5;
}

// Film grain: two sizes of clumps, a new random layout every frame, and a
// little colour of its own like the separate dye layers of colour stock.
vec3 Grain(vec2 pixel, float size)
{
	vec2 seed = floor(Hash3(vec2(u_Time * 61.0, u_Time * 17.0)).xy * 4096.0);
	vec2 p    = pixel / size + seed;

	// The two octaves are rotated against each other and against the
	// pixel grid, which hides the lattice.
	vec3 g = ValueNoise(p) * 0.7
	       + ValueNoise(mat2(0.8, -0.6, 0.6, 0.8) * p * 2.03 + 17.0) * 0.45;

	// Interpolation lowers the spread, most of all at one pixel where every
	// pixel lands halfway between lattice points; win it back.
	g *= mix(1.75, 1.35, clamp((size - 1.0) * 2.0, 0.0, 1.0));

	float mono = g.x;

	return vec3(mono) + (g - dot(g, vec3(1.0 / 3.0))) * 0.35;
}

// Reads one blue slice of the LUT: bilinear in red and green, from texel
// centres only, so no filtering bleeds in from the neighbouring tile.
vec3 LutSlice(float slice, vec2 rg, vec2 invSize)
{
	float n   = u_FilmLut.x;
	float row = floor((slice + 0.5) / u_FilmLut.y);  // + 0.5: division may round down
	float col = slice - row * u_FilmLut.y;

	return texture2D(u_LutMap, (vec2(col, row) * n + rg + 0.5) * invSize).rgb;
}

// Trilinear lookup: the hardware filters within each slice, the blend
// across slices is done here.
vec3 ApplyLut(vec3 color)
{
	float n       = u_FilmLut.x;
	float rows    = ceil(n / u_FilmLut.y);
	vec2  invSize = 1.0 / (vec2(u_FilmLut.y, rows) * n);
	vec3  p       = color * (n - 1.0);
	float b0      = min(floor(p.b), n - 2.0);

	return mix(LutSlice(b0, p.rg, invSize), LutSlice(b0 + 1.0, p.rg, invSize), p.b - b0);
}

// What the screen will show for a value of this pass, and back.  LUTs are
// made against screenshots and videos, so they are applied in that space.
vec3 ToDisplay(vec3 c)
{
	c = pow(max(c, 0.0), vec3(u_FilmDisplay.x)) * u_FilmDisplay.y;

	return clamp(mix(vec3(0.5), c, u_FilmDisplay.z), 0.0, 1.0);
}

vec3 FromDisplay(vec3 d)
{
	d = max(((d - 0.5) / u_FilmDisplay.z + 0.5) / u_FilmDisplay.y, 0.0);

	return pow(d, vec3(1.0 / u_FilmDisplay.x));
}

void main()
{
	vec2 uv = var_TexCoords;

	// -0.5..0.5 across the viewport; 0 at the centre and 1 in the corners.
	vec2  centered = (uv - u_ViewInfo.xy) * u_ViewInfo.zw - 0.5;
	float edge     = dot(centered, centered) * 2.0;

	vec3 color = texture2D(u_TextureMap, uv).rgb;

	if (u_FilmLens.z > 0.0)
	{
		// Red and blue drift apart towards the corners, up to a few pixels.
		vec2 shift = centered * edge * u_FilmLens.z * 8.0 * u_InvTexRes;

		color.r = texture2D(u_TextureMap, InView(uv + shift)).r;
		color.b = texture2D(u_TextureMap, InView(uv - shift)).b;
	}

	if (u_FilmGrade.w > 0.0)
	{
		vec3 n = texture2D(u_TextureMap, InView(uv + vec2(0.0, -u_InvTexRes.y))).rgb;
		vec3 s = texture2D(u_TextureMap, InView(uv + vec2(0.0,  u_InvTexRes.y))).rgb;
		vec3 w = texture2D(u_TextureMap, InView(uv + vec2(-u_InvTexRes.x, 0.0))).rgb;
		vec3 e = texture2D(u_TextureMap, InView(uv + vec2( u_InvTexRes.x, 0.0))).rgb;

		vec3 lo = min(color, min(min(n, s), min(w, e)));
		vec3 hi = max(color, max(max(n, s), max(w, e)));

		// Unsharp mask held inside the local range, so edges steepen
		// without growing halos.
		vec3 sharp = color + (color - (n + s + w + e) * 0.25) * u_FilmGrade.w * 1.5;

		color = clamp(sharp, lo, hi);
	}

	color = clamp(color, 0.0, 1.0);

	// Contrast: blend towards an S curve that keeps black, grey and white.
	color = mix(color, color * color * (3.0 - 2.0 * color), u_FilmGrade.y);

	float luma = dot(color, LUMINANCE_VECTOR);

	color = mix(vec3(luma), color, u_FilmGrade.x);

	// Split toning: cool shadows, warm highlights.
	float shadows    = (1.0 - luma) * (1.0 - luma);
	float highlights = luma * luma;

	color += (SHADOW_TINT * shadows + HIGHLIGHT_TINT * highlights) * u_FilmGrade.z;

	// The LUT grades the image as the sliders above left it; vignette and
	// grain come after, so it neither tints the vignette nor stretches the
	// grain.
	if (u_FilmLut.z > 0.0)
	{
		vec3 display = ToDisplay(color);
		vec3 graded  = mix(display, ApplyLut(display), u_FilmLut.z);

		// Replace, not add the change: a colour the screen clips to white
		// must come out as the LUT's white, or matte and tinted looks would
		// leave the brightest areas untouched.
		color = FromDisplay(graded);
		luma  = dot(color, LUMINANCE_VECTOR);
	}

	color *= 1.0 - u_FilmLens.x * 0.7 * smoothstep(0.15, 1.0, edge);

	// Grain: fresh every frame, strongest in the mid tones and weaker in
	// the highlights, like real stock.
	if (u_FilmLens.y > 0.0)
	{
		vec3  grain    = Grain(gl_FragCoord.xy, max(u_FilmLens.w, 1.0));
		float response = 0.45 + 0.55 * 4.0 * luma * (1.0 - luma) - 0.25 * luma;

		color += grain * u_FilmLens.y * 0.12 * response;
	}

	gl_FragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
