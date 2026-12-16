// Liquid gore (tr_fluid.c): blood mist and dye clouds in water.  A camera
// facing quad around each gaussian volume; the light at its centre (grid
// and dynamic lights) is gathered here once.

uniform sampler2D u_Data;   // 3 texels per puff: centre + radius, colour + density, seed, water, age, look

// FX-32: the dye in water (look 1): light floor, where strong light starts to roll
// off, and how much more it can add above that
#define WATER_FLOOR 0.7
#define WATER_KNEE 1.0
#define WATER_KNEE_RANGE 0.8

out vec3 var_World;
flat out vec4 var_Center;
flat out vec4 var_Color;    // lit colour, density
flat out vec4 var_Info;     // seed, water, age

void main()
{
	int id = gl_VertexID / 6;
	int corner = gl_VertexID - id * 6;

	vec4 d0 = texelFetch(u_Data, ivec2(0, id), 0);
	vec4 d1 = texelFetch(u_Data, ivec2(1, id), 0);
	vec4 d2 = texelFetch(u_Data, ivec2(2, id), 0);

	vec2 c;
	if (corner == 0)      c = vec2(-1.0, -1.0);
	else if (corner == 1) c = vec2( 1.0, -1.0);
	else if (corner == 2) c = vec2( 1.0,  1.0);
	else if (corner == 3) c = vec2(-1.0, -1.0);
	else if (corner == 4) c = vec2( 1.0,  1.0);
	else                  c = vec2(-1.0,  1.0);

	vec3 center = d0.xyz;
	float bound = d0.w;
	vec3 toCam = u_ViewOrigin - center;
	float dist = length(toCam);
	vec3 right = u_ViewRight, up = u_ViewUp;
	if (dist < bound * 1.3)
	{
		// around the camera: a quad right in front of it, over everything
		center = u_ViewOrigin + u_ViewForward * 8.0;
		bound = 256.0;
	}
	var_World = center + (c.x * right + c.y * up) * bound;
	gl_Position = u_MVP * vec4(var_World, 1.0);

	vec3 ambient, directed, L;
	GridLight(d0.xyz, ambient, directed, L);
	// a cloud is not a surface: light from any side counts, a little more
	// when it comes from behind the cloud (forward scattering)
	vec3 V = normalize(u_ViewOrigin - d0.xyz);
	vec3 light = ambient + directed * (0.55 + 0.35 * max(dot(-L, V), 0.0));
	vec3 dspec = vec3(0.0);
	Dlights(d0.xyz, V, V, 1.0, 1.0, light, dspec);

	bool water = d2.y > 0.5;
	// blood mist is a fine spray: deep red, lit; dye in water is darker
	vec3 albedo = water ? vec3(0.11, 0.014, 0.012) : vec3(0.08, 0.028, 0.026);
	vec3 tint = d1.rgb;
	if (water && d2.w > 0.5)
	{
		// FX-32: dye in water scatters what the water around it carries, so
		// even in a dark pool it keeps a floor of light and reads as red
		// instead of black; strong light (a powerup carrier swimming by)
		// rolls off softly past 1, so it stays a dark red cloud and does not
		// burn to orange
		float lum = dot(light, vec3(0.2126, 0.7152, 0.0722));
		float over = max(lum - WATER_KNEE, 0.0);
		float knee = WATER_KNEE + over / (1.0 + over / WATER_KNEE_RANGE);
		light *= lum > WATER_KNEE ? knee / lum : 1.0;
		light = max(light, vec3(WATER_FLOOR));
		albedo = vec3(0.13, 0.016, 0.013);
		tint = max(tint, vec3(0.6));
	}
	var_Color = vec4(albedo * light * tint, d1.a);
	var_Center = d0;
	var_Info = d2;
}
