// Water refraction: what is seen through a water surface wobbles.
//
// The water surfaces of the view have been drawn into their own depth buffer.
// Where that surface is visible the pixel is looking through water, so the
// scene is fetched from a slightly displaced position.  The
// displacement comes from ripples anchored to the world position of the
// surface, which keeps them still when the camera turns.

uniform sampler2D u_TextureMap;
uniform sampler2D u_ScreenDepthMap;
uniform sampler2D u_WaterDepthMap;

uniform vec2      u_InvTexRes;
uniform vec4      u_ViewInfo;      // x: zFar / zNear, y: zFar, z: ripple time, w: 1 / ripple size
uniform vec4      u_EffectRect;    // xy: viewport origin in texture space, zw: 1 / viewport size
uniform vec4      u_EffectParams;  // x: largest displacement in pixels
uniform vec3      u_ViewOrigin;
uniform vec3      u_ViewForward;
uniform vec3      u_ViewLeft;      // scaled by tan(fovX / 2)
uniform vec3      u_ViewUp;        // scaled by tan(fovY / 2)

varying vec2      var_TexCoords;

float ViewDistance(float depth)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, depth);
}

// Whether the pixel shows a water surface, with its distance in waterZ.
// The scene may be at the surface itself when the water writes depth, or
// further back when it does not; either way it is water unless something
// solid stands in front of it.
bool IsWater(vec2 uv, out float waterZ)
{
	float waterDepth = texture2D(u_WaterDepthMap, uv).r;

	waterZ = ViewDistance(waterDepth);

	if (waterDepth >= 1.0)
		return false;

	return ViewDistance(texture2D(u_ScreenDepthMap, uv).r) > waterZ * 0.998 - 2.0;
}

void main()
{
	vec2  uv = var_TexCoords;
	float waterZ;

	if (IsWater(uv, waterZ))
	{
		vec2 ndc = (uv - u_EffectRect.xy) * u_EffectRect.zw * 2.0 - 1.0;
		vec3 pos = u_ViewOrigin + (u_ViewForward - u_ViewLeft * ndc.x + u_ViewUp * ndc.y) * waterZ;

		// Mostly horizontal surfaces, but let height in so falls ripple too.
		vec2  p = (pos.xy + pos.z * 0.5) * u_ViewInfo.w;
		float t = u_ViewInfo.z;

		vec2 ripple = vec2(sin(p.y + t * 1.7) + 0.5 * sin((p.x + p.y) * 2.3 - t * 2.3),
		                   cos(p.x * 1.1 - t * 1.3) + 0.5 * cos((p.x - p.y) * 1.9 + t * 2.9)) / 1.5;

		// Shrink with distance like any detail does.
		float amount = clamp(192.0 / waterZ, 0.15, 1.0);

		vec2  inset = 0.5 * u_InvTexRes;
		vec2  moved = clamp(uv + ripple * amount * u_EffectParams.x * u_InvTexRes,
		                    u_EffectRect.xy + inset, u_EffectRect.xy + 1.0 / u_EffectRect.zw - inset);
		float movedZ;

		// Only take the displaced sample if it is also behind water, so
		// nothing standing in front of the water bleeds into it.
		if (IsWater(moved, movedZ))
			uv = moved;
	}

	gl_FragColor = vec4(texture2D(u_TextureMap, uv).rgb, 1.0);
}
