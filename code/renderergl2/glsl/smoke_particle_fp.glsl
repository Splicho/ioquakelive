// Lit smoke particles (cg_smoke 1), see smoke_particle_vp.glsl.
//
// The six way textures tell how bright this texel of the puff is when lit
// from each axis direction; the vertex shader has split the real lights over
// the same six directions.  Soft particles: the puff fades out where it
// meets the scene instead of cutting a hard line through walls and floors.

uniform sampler2D u_SmokeMapA;        // right, left, top, bottom
uniform sampler2D u_SmokeMapB;        // front, back, opacity
uniform sampler2D u_ScreenDepthMap;

uniform vec4 u_ViewInfo;              // x: zFar / zNear, y: zFar
uniform vec4 u_DepthRect;             // xy: 1 / depth texture size
uniform vec4 u_SmokeColor;            // rgb: albedo, a: opacity scale

in vec2  var_Tex0;
in vec2  var_Tex1;
in float var_Blend;
in float var_Alpha;
in float var_Soft;
in float var_ViewDepth;
in float var_Radius;
in vec3  var_Heat;
in vec3  var_Ambient;
in vec3  var_LRight;
in vec3  var_LLeft;
in vec3  var_LTop;
in vec3  var_LBottom;
in vec3  var_LFront;
in vec3  var_LBack;
in vec3  var_World;
in vec2  var_Corner;

uniform vec3 u_ViewOrigin;

#define MAX_SMOKE_HEADS 16
uniform int  u_NumHeads;
uniform vec4 u_Heads[MAX_SMOKE_HEADS];   // missiles in flight: xyz, radius

out vec4 out_Color;

float ViewDistance(float depth)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, depth);
}

void main()
{
	// the corners of the quad are empty in every frame
	if (dot(var_Corner, var_Corner) > 0.92)
		discard;

	// opacity first: most of a puff's quad is its soft fringe, and those
	// fragments leave before the lighting maps are read
	float opacity = mix(texture(u_SmokeMapB, var_Tex0).b, texture(u_SmokeMapB, var_Tex1).b, var_Blend);
	float alpha = opacity * var_Alpha * u_SmokeColor.a;
	if (var_Soft > 0.0)
	{
		float r2 = max(1.0 - dot(var_Corner, var_Corner) / 0.92, 0.0);
		alpha *= r2 * r2;
	}
	if (alpha < 0.002)
		discard;

	float sceneZ = ViewDistance(texture(u_ScreenDepthMap, gl_FragCoord.xy * u_DepthRect.xy).r);
	float soft = clamp((sceneZ - var_ViewDepth) / max(var_Radius * 0.6, 4.0), 0.0, 1.0);
	// a puff the camera sits in would cover the screen: fade it on approach
	soft *= clamp((var_ViewDepth - 4.0) / max(var_Radius, 8.0), 0.0, 1.0);

	// a missile's glow writes no depth: keep puffs behind it off it
	vec3 ray = var_World - u_ViewOrigin;
	for (int h = 0; h < u_NumHeads; h++)
	{
		vec3 rel = u_Heads[h].xyz - u_ViewOrigin;
		float th = dot(rel, ray) / dot(ray, ray);
		if (th > 0.0 && th < 1.0)
		{
			float d = length(rel - ray * th);
			soft *= smoothstep(u_Heads[h].w * 0.5, u_Heads[h].w, d);
		}
	}

	alpha *= soft;
	if (alpha < 0.002)
		discard;

	vec4 a = mix(texture(u_SmokeMapA, var_Tex0), texture(u_SmokeMapA, var_Tex1), var_Blend);
	vec4 b = mix(texture(u_SmokeMapB, var_Tex0), texture(u_SmokeMapB, var_Tex1), var_Blend);

	float avg = (a.r + a.g + a.b + a.a + b.r + b.g) * (1.0 / 6.0);
	vec3 light = a.r * var_LRight + a.g * var_LLeft + a.b * var_LTop + a.a * var_LBottom
	           + b.r * var_LFront + b.g * var_LBack + var_Ambient * (0.4 + 0.6 * avg);

	// a hot puff glows from its dense middle outwards
	vec3 color = light * u_SmokeColor.rgb + var_Heat * opacity * opacity;

	out_Color = vec4(color * alpha, alpha);
}
