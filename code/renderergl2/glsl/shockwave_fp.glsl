// Shock waves: the image bends in a ring around each explosion.
//
// One pass for every wave in view.  For each wave, the pixel's view ray is
// taken to the plane through the blast that faces the camera; its distance
// from the blast in that plane, against the ring radius, says how far to push
// the image, radially.  A heat shimmer (kind 1) instead wobbles a small disc
// with ripples anchored to the world.
//
// Depth keeps it honest: what stands clearly in front of a blast is left alone
// and is never fetched from, so the view weapon or a pillar between camera and
// explosion does not smear.

#define MAX_WAVES 16

uniform sampler2D u_TextureMap;
uniform sampler2D u_ScreenDepthMap;

uniform vec2      u_InvTexRes;
uniform vec4      u_ViewInfo;      // x: zFar / zNear, y: zFar, z: time
uniform vec4      u_EffectRect;    // xy: viewport origin in texture space, zw: 1 / viewport size
uniform vec4      u_EffectParams;  // x: number of waves, y: largest push in pixels
uniform vec3      u_ViewOrigin;
uniform vec3      u_ViewForward;
uniform vec3      u_ViewLeft;      // scaled by tan(fovX / 2)
uniform vec3      u_ViewUp;        // scaled by tan(fovY / 2)

// Per wave, column 0: blast centre, its distance along the view axis;
// column 1: ring radius, ring width, push in pixels, kind.
uniform mat4      u_Waves[MAX_WAVES];

varying vec2      var_TexCoords;

float ViewDistance(vec2 uv)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, texture2D(u_ScreenDepthMap, uv).r);
}

void main()
{
	vec2  uv  = var_TexCoords;
	vec2  ndc = (uv - u_EffectRect.xy) * u_EffectRect.zw * 2.0 - 1.0;
	vec3  ray = u_ViewForward - u_ViewLeft * ndc.x + u_ViewUp * ndc.y;
	vec3  leftDir = normalize(u_ViewLeft);
	vec3  upDir   = normalize(u_ViewUp);
	float z = ViewDistance(uv);
	int   count = int(u_EffectParams.x + 0.5);

	vec2  push = vec2(0.0);
	float nearestFront = 1.0e9;
	float soft = 8.0;

	for (int i = 0; i < MAX_WAVES; i++)
	{
		if (i >= count)
			break;

		vec4  centre = u_Waves[i][0];
		vec4  wave   = u_Waves[i][1];
		float depth  = centre.w;
		float radius = wave.x;
		float width  = wave.y;

		vec3  rel = u_ViewOrigin + ray * depth - centre.xyz;
		float rho = length(rel);
		vec2  dir = vec2(-dot(rel, leftDir), dot(rel, upDir)) / max(rho, 0.001);
		vec2  p;
		float front;

		if (wave.w < 0.5)
		{
			// The derivative of a bump: the image is pulled in just inside
			// the ring and pushed out just outside it, which reads as a lens.
			float s = (rho - radius) / width;
			p = dir * (-1.65 * s * exp(-s * s));

			// Nothing at the very centre, where the direction flips: the
			// fireball stays whole while the ring is still small.
			p *= smoothstep(0.0, 0.6 * radius, rho);

			// The shell faces the camera at roughly the blast depth; leave
			// room so the floor and wall the blast sits on still bend.
			front = depth - (radius * 0.35 + width);
		}
		else
		{
			vec3  q = (rel + centre.xyz) / max(width, 1.0);
			float t = u_ViewInfo.z * 9.0;
			vec2  wobble = vec2(sin(q.z * 1.3 - t * 1.7 + q.x) + 0.5 * sin((q.x + q.y) * 2.1 + t * 2.3),
			                    cos(q.z * 1.7 - t * 1.9 + q.y) + 0.5 * cos((q.x - q.z) * 1.8 - t * 2.9)) / 1.5;
			float fade = 1.0 - smoothstep(radius * 0.3, radius, rho);

			p = wobble * fade * fade;
			front = depth - radius;
		}

		// The view weapon sits a few units away; never bend anything that close.
		front = max(front, 24.0);

		float w = max(width, 8.0);
		float amount = clamp((z - front) / w + 1.0, 0.0, 1.0);

		if (amount > 0.0 && dot(p, p) > 1.0e-6)
		{
			push += p * amount * wave.z;
			nearestFront = min(nearestFront, front);
			soft = max(soft, w);
		}
	}

	vec2 offset = vec2(0.0);

	if (nearestFront < 1.0e9)
	{
		// Waves on top of each other add up, but only so far.
		float len = length(push);
		if (len > u_EffectParams.y)
			push *= u_EffectParams.y / len;

		vec2 inset = 0.5 * u_InvTexRes;
		vec2 moved = clamp(uv + push * u_InvTexRes,
		                   u_EffectRect.xy + inset, u_EffectRect.xy + 1.0 / u_EffectRect.zw - inset);

		// Fetch only from something that is itself behind the front, or the
		// weapon would leak into the ring.
		offset = (moved - uv) * clamp((ViewDistance(moved) - nearestFront) / soft + 1.0, 0.0, 1.0);
	}

	// Red and blue bend a little more and less than green: a faint fringe
	// that lets the ring read on dark, flat walls too.
	gl_FragColor = vec4(texture2D(u_TextureMap, uv + offset * 1.12).r,
	                    texture2D(u_TextureMap, uv + offset).g,
	                    texture2D(u_TextureMap, uv + offset * 0.88).b, 1.0);
}
