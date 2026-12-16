// Energy beams (tr_beamfx.c): a camera facing quad around each segment,
// wide enough for its glow.  No vertex attributes: six vertices a segment,
// its data from u_Data (5 texels, see R_AddBeamFx).

uniform sampler2D u_Data;
uniform mat4 u_MVP;
uniform vec4 u_ViewOrigin;
uniform vec4 u_ViewRight;
uniform vec4 u_ViewUp;
uniform vec4 u_Pixel;       // x: size of a pixel one unit away

out vec3 var_World;
out float var_Side;   // -1 .. 1 across the quad
flat out int var_Id;

void main()
{
	int id = gl_VertexID / 6;
	int corner = gl_VertexID - id * 6;

	vec4 d0 = texelFetch(u_Data, ivec2(0, id), 0);
	vec4 d1 = texelFetch(u_Data, ivec2(1, id), 0);
	vec4 d3 = texelFetch(u_Data, ivec2(3, id), 0);
	int kind = int(d3.x + 0.5);

	vec2 c;
	if (corner == 0)      c = vec2(0.0, -1.0);
	else if (corner == 1) c = vec2(1.0, -1.0);
	else if (corner == 2) c = vec2(1.0,  1.0);
	else if (corner == 3) c = vec2(0.0, -1.0);
	else if (corner == 4) c = vec2(1.0,  1.0);
	else                  c = vec2(0.0,  1.0);

	// how far the glow reaches, in radii
	float spread = kind == 0 ? 4.0 : (kind == 2 ? 2.0 : (kind == 4 ? 9.0 : 6.0));

	vec3 a = d0.xyz, b = d1.xyz;
	vec3 p = c.x < 0.5 ? a : b;
	float dist = max(length(p - u_ViewOrigin.xyz), 1.0);
	// never thinner than about a pixel and a half: the fragment shader
	// widens the profile the same way
	float w = max(d0.w, dist * u_Pixel.x * 0.75) * spread;

	vec3 axis = b - a;
	float len = length(axis);
	vec3 world;
	if (len < 0.01)
	{
		// a dot: a square facing the view
		world = a + ((c.x * 2.0 - 1.0) * u_ViewRight.xyz + c.y * u_ViewUp.xyz) * w;
	}
	else
	{
		vec3 dir = axis / len;
		vec3 toEye = u_ViewOrigin.xyz - p;
		vec3 side = cross(dir, toEye);
		float sl = length(side);
		if (sl < 0.001 * length(toEye))
			side = normalize(cross(dir, abs(dir.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0)));
		else
			side /= sl;
		// lines stop at their ends so the stretches of an arc do not overlap;
		// the rest get round caps (the scatter glow a short one)
		float ext = kind == 0 ? 0.0 : (kind == 4 ? w * 0.4 : w);
		world = p + dir * ext * (c.x * 2.0 - 1.0) + side * c.y * w;
	}

	var_World = world;
	var_Side = c.y;
	var_Id = id;
	gl_Position = u_MVP * vec4(world, 1.0);
}
