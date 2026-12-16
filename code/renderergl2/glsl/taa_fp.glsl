// Temporal anti-aliasing (r_taa), the full screen passes.
//
// The motion buffer (written by PASS_CAMERA, then by taavelocity_* for the
// entities) holds, for every pixel of the view:
//   rg  where it was on screen the frame before, as a motion in viewport uv:
//       current position minus previous position, both without the jitter
//   b   what it is: 0 the world, 0.5 an entity, 1 the view weapon (RF_DEPTHHACK)
//   a   its distance along the view axis, in world units
// The frame before's motion buffer is kept, so the resolve can tell whether
// what it finds in the history is the same surface.
//
// PASS_CAMERA: the world moves only with the camera.  The depth of each pixel
// is taken back to the world with this frame's jittered projection and sent
// to the screen of the frame before with its view and projection.
//
// PASS_RESOLVE: the jittered frame blended into the history.  The history is
// fetched where the pixel was (Catmull-Rom, so it does not blur as it is
// resampled), clipped to the colours of the 3x3 neighbourhood of the new
// frame (variance clip in YCoCg, on colours compressed by 1 / (1 + max) so a
// few HDR highlights do not widen the box), and blended in by r_taaFeedback,
// less where it was just uncovered, moves fast or is the view weapon.
//
// PASS_SHARPEN: the resolved image, sharpened a little to make up for the
// resampling, into the scene.  The history itself stays unsharpened.
//
// PASS_DEBUG: r_taaDebug.

in vec2 var_TexCoords;
out vec4 out_Color;

uniform vec4 u_Rect;       // the viewport in the full screen textures, in uv: xy origin, zw size
uniform vec4 u_Texel;      // xy: 1 / texture size; zw: viewport size in pixels

#if defined(PASS_CAMERA)
uniform sampler2D u_Depth;
uniform mat4 u_Reproject;  // this frame's viewport ndc (jittered) -> the frame before's clip space
uniform vec4 u_Jitter;     // xy: the jitter, in viewport uv; zw: projection [10] and [14]

void main()
{
	vec2 uv = u_Rect.xy + var_TexCoords * u_Rect.zw;
	float depth = texture(u_Depth, uv).r;
	vec4 ndc = vec4(var_TexCoords * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
	vec4 prev = u_Reproject * ndc;
	vec2 prevUv = prev.xy / prev.w * 0.5 + 0.5;
	float viewDepth = u_Jitter.w / (ndc.z + u_Jitter.z);

	out_Color = vec4(var_TexCoords - u_Jitter.xy - prevUv, 0.0, viewDepth);
}
#endif

#if defined(PASS_RESOLVE) || defined(PASS_SHARPEN)
uniform sampler2D u_Current;

vec3 Compress(vec3 c)
{
	return c / (1.0 + max(max(c.r, c.g), c.b));
}

vec3 Expand(vec3 c)
{
	return c / max(1.0 - max(max(c.r, c.g), c.b), 1.0 / 65504.0);
}

vec3 RGBToYCoCg(vec3 c)
{
	return vec3(dot(c, vec3(0.25, 0.5, 0.25)), dot(c, vec3(0.5, 0.0, -0.5)), dot(c, vec3(-0.25, 0.5, -0.25)));
}

vec3 YCoCgToRGB(vec3 c)
{
	return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

vec3 FetchCurrent(vec2 uv)
{
	return Compress(max(texture(u_Current, uv).rgb, vec3(0.0)));
}
#endif

#if defined(PASS_RESOLVE)
uniform sampler2D u_History;
uniform sampler2D u_Velocity;
uniform sampler2D u_PrevVelocity;
uniform vec4 u_Params;     // x: feedback, y: history valid, z: previous motion buffer valid, w: camera move, world units
uniform vec4 u_Params2;    // x: feedback of the view weapon, y: feedback where uncovered

// Catmull-Rom from 5 bilinear taps (the corners of the 4x4 have little weight)
vec3 FetchHistory(vec2 uv)
{
	vec2 size = 1.0 / u_Texel.xy;
	vec2 pos = uv * size;
	vec2 center = floor(pos - 0.5) + 0.5;
	vec2 f = pos - center;
	vec2 f2 = f * f, f3 = f2 * f;

	vec2 w0 = -0.5 * f3 + f2 - 0.5 * f;
	vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
	vec2 w2 = -1.5 * f3 + 2.0 * f2 + 0.5 * f;
	vec2 w3 = 0.5 * f3 - 0.5 * f2;
	vec2 w12 = w1 + w2;

	vec2 tc0 = (center - 1.0) * u_Texel.xy;
	vec2 tc3 = (center + 2.0) * u_Texel.xy;
	vec2 tc12 = (center + w2 / w12) * u_Texel.xy;

	vec3 c = vec3(0.0);
	c += texture(u_History, vec2(tc12.x, tc0.y)).rgb * (w12.x * w0.y);
	c += texture(u_History, vec2(tc0.x, tc12.y)).rgb * (w0.x * w12.y);
	c += texture(u_History, vec2(tc12.x, tc12.y)).rgb * (w12.x * w12.y);
	c += texture(u_History, vec2(tc3.x, tc12.y)).rgb * (w3.x * w12.y);
	c += texture(u_History, vec2(tc12.x, tc3.y)).rgb * (w12.x * w3.y);
	float wsum = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
	return max(c / wsum, vec3(0.0));
}

// clip the history towards the centre of the box, not to its nearest corner,
// so its hue does not shift
vec3 ClipToBox(vec3 boxMin, vec3 boxMax, vec3 c)
{
	vec3 center = 0.5 * (boxMax + boxMin);
	vec3 extent = 0.5 * (boxMax - boxMin) + 1e-5;
	vec3 v = c - center;
	vec3 a = abs(v / extent);
	float m = max(a.x, max(a.y, a.z));
	return m > 1.0 ? center + v / m : c;
}

void main()
{
	vec2 uv = u_Rect.xy + var_TexCoords * u_Rect.zw;
	vec3 m1 = vec3(0.0), m2 = vec3(0.0), cmin = vec3(1e9), cmax = vec3(-1e9), center = vec3(0.0);
	float closest = 1e9;
	vec2 closestUv = uv;

	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			vec2 tuv = uv + vec2(x, y) * u_Texel.xy;
			vec3 c = RGBToYCoCg(FetchCurrent(tuv));
			m1 += c;
			m2 += c * c;
			cmin = min(cmin, c);
			cmax = max(cmax, c);
			if (x == 0 && y == 0)
				center = c;
			// the motion of the nearest surface around: edges move with what is in front
			float d = texture(u_Velocity, tuv).a;
			if (d < closest) {
				closest = d;
				closestUv = tuv;
			}
		}
	}

	vec4 here = texture(u_Velocity, uv);
	vec2 motion = texture(u_Velocity, closestUv).rg;
	vec2 prevUv = uv - motion * u_Rect.zw;
	float feedback = here.b > 0.75 ? u_Params2.x : u_Params.x;

	bool valid = u_Params.y > 0.5 &&
	             all(greaterThanEqual(prevUv, u_Rect.xy)) &&
	             all(lessThanEqual(prevUv, u_Rect.xy + u_Rect.zw));

	vec3 mean = m1 / 9.0;
	vec3 sigma = sqrt(max(m2 / 9.0 - mean * mean, vec3(0.0)));
	float gamma = here.b > 0.75 ? 0.75 : 1.0;

	if (valid && u_Params.z > 0.5) {
		// uncovered: what was there the frame before is another surface, at
		// another depth, or the weapon where there is none now (or the reverse).
		// Looked for in the 3x3 around where it was: the jitter moves every
		// silhouette by up to a pixel from one frame to the next, so the pixel
		// itself often held the other side of the edge then.  Testing only it
		// took every edge for uncovered and left all silhouettes aliased.
		float tolerance = 0.1 * here.a + u_Params.w + 8.0;
		bool seen = false;
		for (int y = -1; y <= 1; y++) {
			for (int x = -1; x <= 1; x++) {
				vec4 before = texture(u_PrevVelocity, prevUv + vec2(x, y) * u_Texel.xy);
				if (abs(before.a - here.a) <= tolerance && (before.b > 0.75) == (here.b > 0.75))
					seen = true;
			}
		}
		if (!seen) {
			feedback = min(feedback, u_Params2.y);
			gamma = 0.5;
		}
	}

	vec3 history = center;
	if (valid)
		history = RGBToYCoCg(Compress(FetchHistory(prevUv)));

	vec3 boxMin = max(mean - gamma * sigma, cmin);
	vec3 boxMax = min(mean + gamma * sigma, cmax);
	history = ClipToBox(boxMin, boxMax, history);

	// fast motion: the history has been resampled many times, trust it less
	float speed = length(motion * u_Texel.zw);
	feedback *= mix(1.0, 0.8, clamp(speed / 40.0, 0.0, 1.0));
	if (!valid)
		feedback = 0.0;

	out_Color = vec4(Expand(YCoCgToRGB(mix(center, history, feedback))), 1.0);
}
#endif

#if defined(PASS_SHARPEN)
uniform vec4 u_Params;     // x: sharpening, 0 to 1

void main()
{
	vec2 uv = u_Rect.xy + var_TexCoords * u_Rect.zw;
	vec3 c = FetchCurrent(uv);
	vec3 n = FetchCurrent(uv + vec2(0.0, u_Texel.y));
	vec3 s = FetchCurrent(uv - vec2(0.0, u_Texel.y));
	vec3 e = FetchCurrent(uv + vec2(u_Texel.x, 0.0));
	vec3 w = FetchCurrent(uv - vec2(u_Texel.x, 0.0));
	vec3 lo = min(c, min(min(n, s), min(e, w)));
	vec3 hi = max(c, max(max(n, s), max(e, w)));
	vec3 sharp = c + (c - 0.25 * (n + s + e + w)) * (2.0 * u_Params.x);
	// never past the neighbours: no halos
	out_Color = vec4(Expand(clamp(sharp, lo, hi)), 1.0);
}
#endif

#if defined(PASS_DEBUG)
uniform sampler2D u_Velocity;
uniform vec4 u_Params;     // x: 1 motion, 2 what each pixel is

void main()
{
	vec2 uv = u_Rect.xy + var_TexCoords * u_Rect.zw;
	vec4 v = texture(u_Velocity, uv);
	if (u_Params.x > 1.5) {
		out_Color = vec4(v.b > 0.75 ? 1.0 : 0.0, v.b > 0.25 && v.b < 0.75 ? 1.0 : 0.0, clamp(v.a / 2048.0, 0.0, 1.0), 1.0);
		return;
	}
	vec2 px = v.rg * u_Texel.zw;
	out_Color = vec4(0.5 + px * 0.05, clamp(length(px) * 0.05, 0.0, 1.0), 1.0);
}
#endif
