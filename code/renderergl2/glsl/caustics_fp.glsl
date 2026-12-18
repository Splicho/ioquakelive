// Water caustics (r_caustics): the light a rippling water surface focuses
// onto what is under it, and throws back onto the walls just above it.
//
// Drawn over the opaque surfaces near water, blended as dst * (rgb + a): the
// caustic is light, so it scales the lit colour of the surface (see
// tr_caustics.c).  It moves light rather than adding it: rgb brightens the
// lines, a = 1 - their mean darkens the rest by as much on average.  The pattern is projected from the water plane, in world
// space: two layers of a tileable caustic net drifting apart, combined with
// min(), each sampled three times with a small offset for the colour fringe.

uniform sampler2D u_DiffuseMap;   // the caustic net
uniform sampler2D u_LightMap;

uniform vec4  u_EnableTextures;   // x: 0 vertex colour, 1 lightmap, 2 entity light
uniform vec3  u_ViewOrigin;

#define MAX_CAUSTIC_VIEW 16
// the water boxes: [0] mins, w the height of the surface; [1] maxs, w 1 if
// the top of the box is that surface; [2] the tint
uniform mat4  u_CausticVolumes[MAX_CAUSTIC_VIEW];
// [0] scroll: xy, zw offsets of the two layers, in tiles
// [1] params: x 1 / tile size, y intensity, z reach above the surface, w warp phase
// [2] fade: x 1 / depth falloff, y view distance where the fade starts, z 1 / fade length, w shadow test
// [3] info: x number of boxes, y debug view
uniform mat4  u_CausticConsts;

varying vec3  var_Position;
varying vec3  var_Normal;
varying vec2  var_LightTex;
varying float var_Light;
varying float var_Fog;

// one fringe channel of both layers: the net where the two layers cross
float Caustic(vec2 uv1, vec2 uv2, vec2 offset, float bias)
{
	float a = texture2D(u_DiffuseMap, uv1 + offset, bias).r;
	float b = texture2D(u_DiffuseMap, uv2 + offset, bias).r;
	float m = min(a, b);
	return m * sqrt(m) * 1.6;
}

void main()
{
	vec4  u_CausticScroll = u_CausticConsts[0];
	vec4  u_CausticParams = u_CausticConsts[1];
	vec4  u_CausticFade = u_CausticConsts[2];
	vec4  u_CausticInfo = u_CausticConsts[3];
	vec3  pos = var_Position;
	vec3  n = normalize(var_Normal);
	float above = u_CausticParams.z;
	float under = 0.0, reflected = 0.0, depth = 0.0;
	vec3  tintUnder = vec3(1.0), tintAbove = vec3(1.0);
	int   count = int(u_CausticInfo.x);

	for (int i = 0; i < MAX_CAUSTIC_VIEW; i++)
	{
		if (i >= count)
			break;

		vec4 mn = u_CausticVolumes[i][0];
		vec4 mx = u_CausticVolumes[i][1];

		// under water: inside the box, with a unit of slack for the surfaces that bound it
		if (all(greaterThanEqual(pos, mn.xyz - 1.0)) && all(lessThanEqual(pos, mx.xyz + 1.0)))
		{
			float d = mn.w - pos.z;

			// from a few units under the surface (shallow pools get them too), fading with depth
			float w = exp(-max(d, 0.0) * u_CausticFade.x) * smoothstep(0.5, 6.0, d);
			if (w > under)
			{
				under = w;
				depth = d;
				tintUnder = u_CausticVolumes[i][2].rgb;
			}
		}
		// above it: the walls around the water and what hangs over it, a little way up
		else if (mx.w > 0.5 && above > 0.0)
		{
			float h = pos.z - mx.z;
			vec2  outside = max(mn.xy - pos.xy, 0.0) + max(pos.xy - mx.xy, 0.0);
			float off = length(outside);

			if (h > -1.0 && h < above && off < above)
			{
				// what faces back over the water: walls turned to it, ceilings over it
				vec2  toWater = normalize((mn.xy + mx.xy) * 0.5 - pos.xy + vec2(0.001));
				float facing = max(clamp(dot(n.xy, toWater) * 1.5, 0.0, 1.0) * (1.0 - abs(n.z)), -n.z);
				float w = (1.0 - smoothstep(0.0, above, h)) * (1.0 - smoothstep(0.0, above, off)) * facing * 0.5;

				if (w > reflected)
				{
					reflected = w;
					tintAbove = u_CausticVolumes[i][2].rgb;
				}
			}
		}
	}

	// nothing here: leave the pixel as it is (no discard, which would cost
	// the GPU its hidden surface removal for the whole pass)
	if (under <= 0.0 && reflected <= 0.0)
	{
		gl_FragColor = vec4(0.0, 0.0, 0.0, 1.0);
		return;
	}

	// light falls from above: floors get the most, walls some, ceilings little
	under *= n.z >= 0.0 ? mix(0.5, 1.0, n.z) : mix(0.5, 0.12, -n.z);

	// the shadow test: dark light means no caustics
	float light = u_EnableTextures.x > 0.5 && u_EnableTextures.x < 1.5 ?
	              dot(texture2D(u_LightMap, var_LightTex).rgb, vec3(0.2126, 0.7152, 0.0722)) : var_Light;
	float lit = mix(1.0, smoothstep(0.04, 0.22, light), u_CausticFade.w);

	// fade with the view distance, and under fog as the fog pass covers it
	float dist = distance(pos, u_ViewOrigin);
	float fade = (1.0 - clamp((dist - u_CausticFade.y) * u_CausticFade.z, 0.0, 1.0)) * (1.0 - sqrt(clamp(var_Fog, 0.0, 1.0)));

	if (u_CausticInfo.y > 1.5)
	{
		gl_FragColor = vec4(under, reflected, lit, 1.0);
		return;
	}

	vec3  color;
	float s = u_CausticParams.x;
	float gain = u_CausticParams.y * 1.2 * lit * fade;

	if (under >= reflected)
	{
		// projected down from the water plane along the refracted light, which
		// drifts sideways with depth: a little for all, and towards a wall for
		// the wall itself, so the net runs down it stretched rather than in streaks.
		// Not on models (lit by the light grid): their normals turn within a few
		// units, and a drift of 0.6 x depth along them squeezed the net into thin
		// vertical stripes across a player's legs and arms
		float wall = u_EnableTextures.x > 1.5 ? 0.0 : 0.6;
		vec2  p = pos.xy + (vec2(0.3, 0.2) - n.xy * wall) * depth;
		vec2  warp = 0.035 * sin(p.yx * (s * 4.4) + vec2(u_CausticParams.w, u_CausticParams.w * 1.3));
		vec2  uv1 = p * s + u_CausticScroll.xy + warp;
		vec2  uv2 = mat2(0.799, 0.602, -0.602, 0.799) * p * (s / 1.37) + u_CausticScroll.zw - warp * 0.7;
		// the colours part a little more the deeper the light has gone
		vec2  fringe = vec2(0.6, 0.35) * (0.004 + depth * s * 0.004);

		color = vec3(Caustic(uv1, uv2, -fringe, 0.0), Caustic(uv1, uv2, vec2(0.0), 0.0), Caustic(uv1, uv2, fringe, 0.0));
		color *= tintUnder * (under * gain);
	}
	else
	{
		// thrown back up: wavy bands along the wall, softer than under water
		vec2  p = vec2(pos.x + pos.y, pos.z * 3.0);
		vec2  warp = 0.03 * sin(p.yx * (s * 3.1) + vec2(u_CausticParams.w));
		vec2  uv1 = p * s + u_CausticScroll.xy + warp;
		vec2  uv2 = p * (s / 1.37) + u_CausticScroll.zw - warp;
		vec2  fringe = vec2(0.005, 0.0);

		color = vec3(Caustic(uv1, uv2, -fringe, 1.0), Caustic(uv1, uv2, vec2(0.0), 1.0), Caustic(uv1, uv2, fringe, 1.0));
		color *= tintAbove * (reflected * gain);
	}

	// 0.123: the mean of the net (min of two layers, as in Caustic)
	float mean = 0.123 * dot(tintUnder * (under >= reflected ? under : 0.0) + tintAbove * (under >= reflected ? 0.0 : reflected), vec3(1.0 / 3.0)) * gain;
	gl_FragColor = vec4(color, clamp(1.0 - mean, 0.0, 1.0));
}
