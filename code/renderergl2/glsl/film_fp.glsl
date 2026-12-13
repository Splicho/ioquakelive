// Film look: one full screen pass over the finished 3D scene, before the HUD.
//
// In order: chromatic aberration, sharpening, contrast, saturation, split
// toning, vignette and grain.  Every stage is scaled by its own amount and
// costs nothing visible at zero; the two that need extra texture fetches are
// skipped outright.

uniform sampler2D u_TextureMap;

uniform vec2      u_InvTexRes;
uniform vec4      u_ViewInfo;   // xy: viewport origin in texture space, zw: 1 / viewport size
uniform vec4      u_FilmGrade;  // x: saturation, y: contrast, z: split toning, w: sharpen
uniform vec4      u_FilmLens;   // x: vignette, y: grain, z: chromatic aberration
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

float Noise(vec2 p)
{
	return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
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

	color *= 1.0 - u_FilmLens.x * 0.7 * smoothstep(0.15, 1.0, edge);

	// Grain: fresh every frame, and weaker over bright areas like real stock.
	float grain = Noise(gl_FragCoord.xy + u_Time * vec2(59.0, 83.0)) - 0.5;

	color += grain * u_FilmLens.y * 0.12 * (1.0 - 0.6 * luma);

	gl_FragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
