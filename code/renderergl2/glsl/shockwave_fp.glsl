// Shock waves: the image bends in a ring around each explosion.
//
// One pass for every wave in view.  For each wave, the pixel's view ray is
// taken to the plane through the blast that faces the camera; its distance
// from the blast in that plane, against the ring radius, says how far to push
// the image, radially.  A heat shimmer (kind 1) instead wobbles a small disc
// with ripples anchored to the world.
//
// Two kinds run along a rail shot instead (cg_railStyle 3 and 6): the pixel's
// view ray is taken to its closest point on the line, and the distance between
// them plays the part of the distance from the blast.  A shock cone (kind 2)
// is a lens shell round the line whose radius grows behind a tip that sweeps
// from the muzzle to the impact; a tear (kind 3) is a thin slit where the
// world is pushed aside and the gap shows it again split into its colour
// channels, with glowing edges.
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
uniform vec4      u_EffectParams;  // x: number of waves, y: largest push in pixels,
                                   // z: pixels per world unit at distance 1
uniform vec3      u_ViewOrigin;
uniform vec3      u_ViewForward;
uniform vec3      u_ViewLeft;      // scaled by tan(fovX / 2)
uniform vec3      u_ViewUp;        // scaled by tan(fovY / 2)

// Per wave, column 0: blast centre, its distance along the view axis;
// column 1: ring radius, ring width, push in pixels, kind.
// A line (kinds 2, 3): column 0 its start, column 1 radius, width, strength
// (0 to 3), kind; column 2 its end and where the cone's tip is / how much
// of the tear is open; column 3 the tear's edge colour.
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
	float gap = 0.0;          // inside a tear, 0 to 1
	vec2  gapShift = vec2(0.0);
	vec3  gapTint = vec3(0.0);
	float chroma = 0.0;       // a tear near: a stronger colour split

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
		float pushScale = wave.z;  // rings: p is a direction, lines: pixels already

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
		else if (wave.w > 1.5)
		{
			pushScale = 1.0;
			// Closest points of the view ray (its depth s) and the line (u).
			vec3  B  = u_Waves[i][2].xyz;
			vec3  E  = B - centre.xyz;
			vec3  w0 = u_ViewOrigin - centre.xyz;
			float a  = dot(ray, ray);
			float b  = dot(ray, E);
			float c  = max(dot(E, E), 1.0);
			float d  = dot(ray, w0);
			float e  = dot(E, w0);
			float u  = clamp((a * e - b * d) / max(a * c - b * b, 1.0e-4 * a * c), 0.0, 1.0);
			float s  = (b * u - d) / a;

			if (s < 2.0)
				continue;

			vec3  lrel = w0 + ray * s - E * u;
			float dist = length(lrel);
			vec2  ldir = vec2(-dot(lrel, leftDir), dot(lrel, upDir)) / max(dist, 0.001);
			float len  = sqrt(c);
			float along = u * len;
			// Thin out at the muzzle and at the wall, so neither the shooter's
			// gun nor the target is bent.
			float ends = smoothstep(0.0, 40.0, along) * smoothstep(0.0, 24.0, len - along);
			float scale = u_EffectParams.z / s;  // pixels per world unit there
			float tip = u_Waves[i][2].w;

			if (wave.w < 2.5)
			{
				float r  = radius * sqrt(clamp((tip - u) / max(tip, 0.001), 0.0, 1.0));
				float sh = (dist - r) / width;
				p = ldir * (-1.65 * sh * exp(-sh * sh)) * smoothstep(0.0, width, r) * ends;
				front = s - (r + width);
				p *= wave.z * width * 0.9 * scale;
			}
			else
			{
				float m = abs(2.0 * u - 1.0);
				// As thin as a few pixels far away, never wide right at the eye.
				float h = radius * ends * smoothstep(0.0, 0.12, tip - m) * (0.35 + 0.65 * sqrt(max(1.0 - m * m, 0.0))) *
				          clamp(s / 400.0, 1.0, 4.0) * smoothstep(24.0, 120.0, s);
				float hp = h * scale;

				// The world beside the slit is pushed aside, by most of the
				// slit's width at its edge.
				p = -ldir * hp * 0.9 * wave.z * exp(-max(dist - h, 0.0) / max(width, 1.0)) * step(h, dist);
				front = s - (h + width);

				if (h > 0.05 && dist < h * 1.25 && z > front)
				{
					float g = 1.0 - smoothstep(h * 0.75, h * 1.05, dist);
					if (g > gap)
					{
						gap = g;
						gapShift = ldir * max(hp, 1.0) * 1.6;
						gapTint = u_Waves[i][3].rgb * (0.25 + 1.4 * pow(clamp(dist / h, 0.0, 1.0), 6.0));
					}
				}
				chroma = max(chroma, step(0.05, h));
			}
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
			push += p * amount * pushScale;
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
	float k = mix(0.12, 0.45, chroma);
	vec3 color = vec3(texture2D(u_TextureMap, uv + offset * (1.0 + k)).r,
	                  texture2D(u_TextureMap, uv + offset).g,
	                  texture2D(u_TextureMap, uv + offset * (1.0 - k)).b);

	if (gap > 0.0)
	{
		// The gap: the world again, split into its channels across the
		// slit, dimmed, lit by its edges.
		vec2 lo = u_EffectRect.xy + 0.5 * u_InvTexRes;
		vec2 hi = u_EffectRect.xy + 1.0 / u_EffectRect.zw - 0.5 * u_InvTexRes;
		vec2 shift = gapShift * u_InvTexRes;
		vec3 split = vec3(texture2D(u_TextureMap, clamp(uv + shift, lo, hi)).r,
		                  texture2D(u_TextureMap, clamp(uv - shift * 0.15, lo, hi)).g,
		                  texture2D(u_TextureMap, clamp(uv - shift, lo, hi)).b);
		color = mix(color, split * 0.6 + gapTint, gap);
	}

	gl_FragColor = vec4(color, 1.0);
}
