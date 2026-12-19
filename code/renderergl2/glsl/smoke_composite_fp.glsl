// Puts the reduced resolution smoke over the scene.  tr_smoke.c compiles
// this file with a PASS:
//
//   PASS_COMPOSITE  plain: the lit particles of cg_smoke 1.
//   PASS_TEMPORAL   cg_smoke 2: blend this frame's ray march into the
//                   history of the last frames, reprojected to where each
//                   pixel was then and held to the colours around it in
//                   this frame, so the dithered march settles into smooth
//                   smoke without trails behind what moves.
//   PASS_UPSAMPLE   cg_smoke 2: from reduced to full resolution, weighting
//                   the four nearest smoke texels by how close their scene
//                   depth is to this pixel's, so smoke stops sharply at the
//                   edges of walls and players instead of bleeding over them.
//   PASS_DEPTH      cg_smoke 2: the depth of the smoke goes into the depth
//                   buffer (no colour), on as many samples as it covers, so
//                   the blended surfaces drawn after it (sprites,
//                   explosions, beams) are hidden behind it as much as it
//                   hides the scene instead of showing through.
//
// Drawn with ONE / ONE_MINUS_SRC_ALPHA over the scene: the smoke is
// premultiplied.

#ifndef PASS
#define PASS_COMPOSITE 0
#define PASS PASS_COMPOSITE
#endif

uniform sampler2D u_TextureMap;   // smoke colour, premultiplied
uniform vec4 u_EffectRect;        // xy: origin, zw: size of the smoke viewport in its texture

in vec2 var_TexCoords;

#if PASS == PASS_COMPOSITE

out vec4 out_Color;

void main()
{
	out_Color = texture(u_TextureMap, u_EffectRect.xy + var_TexCoords * u_EffectRect.zw);
	// most of the screen has no smoke: leave it without blending (below 1/256
	// the smoke changes the scene by less than a step of an 8 bit colour)
	if (out_Color.a < 1.0 / 256.0)
		discard;
}

#elif PASS == PASS_TEMPORAL

uniform sampler2D u_History;      // last frame's result, same layout
uniform sampler2D u_Info;         // x: scene depth, y: smoke depth (forward distance)
uniform mat4 u_PrevViewProj;
uniform vec3 u_ViewOrigin;
uniform vec3 u_ViewForward;
uniform vec3 u_ViewLeft;          // scaled by tan(fovX / 2)
uniform vec3 u_ViewUp;            // scaled by tan(fovY / 2)
uniform vec4 u_Blend;             // x: history weight, y: history valid

out vec4 out_Color;

void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	vec4 cur = texelFetch(u_TextureMap, p, 0);

	if (u_Blend.y <= 0.0)
	{
		out_Color = cur;
		return;
	}

	// the colours around this pixel bound what the history may say
	vec4 lo = cur, hi = cur;
	for (int y = -1; y <= 1; y++)
	{
		for (int x = -1; x <= 1; x++)
		{
			vec4 c = texelFetch(u_TextureMap, p + ivec2(x, y), 0);
			lo = min(lo, c);
			hi = max(hi, c);
		}
	}

	// where this pixel's smoke was on screen last frame
	float depth = texelFetch(u_Info, p, 0).y;
	vec2 ndc = var_TexCoords * 2.0 - 1.0;
	vec3 world = u_ViewOrigin + (u_ViewForward - ndc.x * u_ViewLeft + ndc.y * u_ViewUp) * depth;
	vec4 clip = u_PrevViewProj * vec4(world, 1.0);
	vec2 prev = clip.xy / clip.w * 0.5 + 0.5;

	if (clip.w <= 0.0 || any(lessThan(prev, vec2(0.0))) || any(greaterThan(prev, vec2(1.0))))
	{
		out_Color = cur;
		return;
	}

	vec4 hist = clamp(texture(u_History, u_EffectRect.xy + prev * u_EffectRect.zw), lo, hi);
	out_Color = mix(cur, hist, u_Blend.x);
}

#elif PASS == PASS_UPSAMPLE

uniform sampler2D u_Info;            // x: scene depth of each smoke texel
uniform sampler2D u_ScreenDepthMap;  // full resolution
uniform vec4 u_ViewInfo;             // x: zFar / zNear, y: zFar
uniform vec4 u_DepthRect;            // xy: viewport origin, zw: size, in depth texture coordinates
uniform vec4 u_Blend;                // z: depth aware on, w: unused

out vec4 out_Color;

float ViewDistance(float depth)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, depth);
}

void main()
{
	vec2 uv = u_EffectRect.xy + var_TexCoords * u_EffectRect.zw;
	vec4 filtered = texture(u_TextureMap, uv);

	// no visible smoke in any of the four texels: leave the pixel without
	// blending, which is what costs on a multisampled HDR target
	if (filtered.a < 1.0 / 256.0)
		discard;

	if (u_Blend.z <= 0.0)
	{
		out_Color = filtered;
		return;
	}

	vec2 size = vec2(textureSize(u_TextureMap, 0));
	vec2 pos = uv * size - 0.5;
	ivec2 base = ivec2(floor(pos));
	vec2 f = pos - vec2(base);
	ivec2 lo = ivec2(u_EffectRect.xy * size);
	ivec2 hi = ivec2((u_EffectRect.xy + u_EffectRect.zw) * size) - 1;

	float z = ViewDistance(texture(u_ScreenDepthMap, u_DepthRect.xy + var_TexCoords * u_DepthRect.zw).r);
	float tolerance = z * 0.04 + 6.0;

	// away from depth edges the plain filtered value is the answer
	// the four scene depths in one fetch (gather order: (0,1) (1,1) (1,0) (0,0));
	// at the edge of the smoke viewport the texels are clamped as below
	vec4 d4;
	if (all(greaterThanEqual(base, lo)) && all(lessThan(base, hi)))
		d4 = textureGather(u_Info, (vec2(base) + 1.0) / size, 0).wzxy;
	else
		d4 = vec4(texelFetch(u_Info, clamp(base, lo, hi), 0).x,
		          texelFetch(u_Info, clamp(base + ivec2(1, 0), lo, hi), 0).x,
		          texelFetch(u_Info, clamp(base + ivec2(0, 1), lo, hi), 0).x,
		          texelFetch(u_Info, clamp(base + ivec2(1, 1), lo, hi), 0).x);
	vec4 dz = abs(d4 - z);
	if (max(max(dz.x, dz.y), max(dz.z, dz.w)) < tolerance * 0.5)
	{
		out_Color = filtered;
		return;
	}

	vec4 sum = vec4(0.0);
	float wsum = 0.0;
	vec4 nearest = vec4(0.0);
	float nearestD = 1e30;

	for (int i = 0; i < 4; i++)
	{
		ivec2 o = ivec2(i & 1, i >> 1);
		ivec2 t = clamp(base + o, lo, hi);
		vec4 c = texelFetch(u_TextureMap, t, 0);
		float d = dz[i];
		float wb = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
		float w = wb / (1.0 + (d * d) / (tolerance * tolerance) * 16.0);
		sum += c * w;
		wsum += w;
		if (d < nearestD)
		{
			nearestD = d;
			nearest = c;
		}
	}

	// no texel at this depth (a thin edge): take the closest one
	out_Color = wsum > 0.02 ? sum / wsum : nearest;
}

#elif PASS == PASS_DEPTH

uniform sampler2D u_Info;          // z: where the smoke gets half opaque (forward distance)
uniform vec4 u_ViewInfo;           // x: zFar / zNear, y: zFar
uniform vec4 u_Blend;              // x: coverage above which a single sample target takes the depth
uniform vec3 u_ViewOrigin;
uniform vec3 u_ViewForward;
uniform vec3 u_ViewLeft;           // scaled by tan(fovX / 2)
uniform vec3 u_ViewUp;             // scaled by tan(fovY / 2)

#define MAX_SMOKE_HEADS 16
uniform int  u_NumHeads;
uniform vec4 u_Heads[MAX_SMOKE_HEADS];   // missiles in flight: xyz, radius

out vec4 out_Color;

void main()
{
	vec2 uv = u_EffectRect.xy + var_TexCoords * u_EffectRect.zw;
	float a = texture(u_TextureMap, uv).a;
	float z = textureLod(u_Info, uv, 0.0).z;

	// a missile seen through the smoke stays in sight: around its glow
	// the smoke hides less, fading in so there is no edge
	vec2 ndc = var_TexCoords * 2.0 - 1.0;
	vec3 dir = u_ViewForward - ndc.x * u_ViewLeft + ndc.y * u_ViewUp;
	for (int h = 0; h < u_NumHeads; h++)
	{
		vec3 rel = u_Heads[h].xyz - u_ViewOrigin;
		float th = dot(rel, dir) / dot(dir, dir);
		float r = u_Heads[h].w;
		if (th > 0.0)
			a *= smoothstep(r, r * 3.0, length(rel - dir * th));
	}

	if (a < 0.2 || z <= 1.0)
		discard;

	// With multisampling the smoke's depth goes to as many samples of the
	// pixel as the smoke covers (dithered between neighbours), so once
	// resolved what is behind it shows through as much as the smoke lets
	// it.  A single sample target takes it where the smoke is dense.
	int n = gl_NumSamples;
	if (n > 1)
	{
		float dither = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
		int k = clamp(int(a * float(n) + dither - 0.5), 0, n);
		if (k == 0)
			discard;
		gl_SampleMask[0] = (1 << k) - 1;
	}
	else if (a < u_Blend.x)
		discard;

	// the inverse of the view distance of a depth buffer value
	gl_FragDepth = clamp((u_ViewInfo.x - u_ViewInfo.y / z) / (u_ViewInfo.x - 1.0), 0.0, 1.0);
	out_Color = vec4(0.0);
}

#endif
