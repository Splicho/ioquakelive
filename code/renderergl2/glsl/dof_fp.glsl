// Depth of field: blurs what is nearer or farther than the focus distance.
//
// One gather pass.  Each pixel gets a blur radius from how far its depth is
// from the focus plane, then averages a disc of that radius.  A neighbour that
// is in front and sharp is weighted down, so crisp foreground edges do not
// smear over a blurred background.

uniform sampler2D u_TextureMap;
uniform sampler2D u_ScreenDepthMap;

uniform vec2      u_InvTexRes;
uniform vec4      u_ViewInfo;      // x: zFar / zNear, y: zFar, z: focus distance (0: centre of the view), w: 1 / range
uniform vec4      u_EffectRect;    // xy: viewport origin in texture space, zw: 1 / viewport size
uniform vec4      u_EffectParams;  // x: largest blur radius in pixels, zw: centre of the view in texture space

varying vec2      var_TexCoords;

#define DOF_TAPS 24

// The first person weapon is drawn squeezed into the front of the depth range.
// It is not really that close, so it stays sharp and out of the focus search.
#define WEAPON_DEPTH 0.3

float ViewDistance(float depth)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, depth);
}

// Blur amount of a pixel, 0 to 1, and its view distance.
float BlurAt(vec2 uv, float focus, out float z)
{
	float depth = texture2D(u_ScreenDepthMap, uv).r;

	z = ViewDistance(depth);

	if (depth < WEAPON_DEPTH)
		return 0.0;

	return clamp(abs(z - focus) * u_ViewInfo.w, 0.0, 1.0);
}

// Adds one autofocus sample, skipping the weapon.
void FocusTap(vec2 uv, inout float sum, inout float count)
{
	float depth = texture2D(u_ScreenDepthMap, uv).r;

	if (depth >= WEAPON_DEPTH)
	{
		sum   += ViewDistance(depth);
		count += 1.0;
	}
}

void main()
{
	vec2 uv    = var_TexCoords;
	vec2 inset = 0.5 * u_InvTexRes;
	vec2 lo    = u_EffectRect.xy + inset;
	vec2 hi    = u_EffectRect.xy + 1.0 / u_EffectRect.zw - inset;

	float focus = u_ViewInfo.z;

	if (focus <= 0.0)
	{
		// Autofocus on a small cross around the centre of the view.
		vec2  c = u_EffectParams.zw;
		vec2  d = u_InvTexRes * 16.0;
		float sum = 0.0;
		float count = 0.0;

		FocusTap(c, sum, count);
		FocusTap(c + vec2(d.x, 0.0), sum, count);
		FocusTap(c - vec2(d.x, 0.0), sum, count);
		FocusTap(c + vec2(0.0, d.y), sum, count);
		FocusTap(c - vec2(0.0, d.y), sum, count);

		// Nothing but the weapon there: no distance to focus on, leave the view alone.
		if (count < 0.5)
		{
			gl_FragColor = vec4(texture2D(u_TextureMap, uv).rgb, 1.0);
			return;
		}

		focus = sum / count;
	}

	float z;
	float blur = BlurAt(uv, focus, z);

	vec3  sum   = texture2D(u_TextureMap, uv).rgb;
	float total = 1.0;

	if (blur > 0.01)
	{
		vec2 radius = blur * u_EffectParams.x * u_InvTexRes;

		for (int i = 0; i < DOF_TAPS; i++)
		{
			// Golden angle spiral: even coverage of the disc without a lookup table.
			float a = float(i) * 2.39996323;
			float r = sqrt((float(i) + 0.5) / float(DOF_TAPS));
			vec2  tap = clamp(uv + vec2(cos(a), sin(a)) * r * radius, lo, hi);

			float tapZ;
			float tapBlur = BlurAt(tap, focus, tapZ);
			float w = tapZ < z - 1.0 ? clamp(tapBlur / blur, 0.0, 1.0) : 1.0;

			sum   += texture2D(u_TextureMap, tap).rgb * w;
			total += w;
		}
	}

	gl_FragColor = vec4(sum / total, 1.0);
}
