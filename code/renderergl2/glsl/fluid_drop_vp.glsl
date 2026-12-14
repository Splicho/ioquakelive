// Liquid gore drops and lumps (tr_fluid.c): a camera facing quad around
// each noisy ellipsoid; the fragment shader intersects the eye ray with it.
// No vertex attributes: six vertices per drop, its data from u_Data.

uniform sampler2D u_Data;   // 4 texels per drop, see R_FluidAddEntity

out vec3 var_World;
flat out int var_Id;

void main()
{
	int id = gl_VertexID / 6;
	int corner = gl_VertexID - id * 6;

	vec4 d0 = texelFetch(u_Data, ivec2(0, id), 0);
	vec4 d1 = texelFetch(u_Data, ivec2(1, id), 0);
	vec4 d2 = texelFetch(u_Data, ivec2(2, id), 0);

	// far enough out for the stretch, the squash and the noise
	float bound = d0.w * max(d1.w, 1.0) * inversesqrt(max(d2.w, 0.1)) * 1.55;

	vec3 toCam = u_ViewOrigin - d0.xyz;
	float dist = length(toCam);
	toCam /= max(dist, 0.001);
	vec3 right = normalize(cross(toCam, abs(toCam.z) < 0.98 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0)));
	vec3 up = cross(right, toCam);

	vec2 c;
	if (corner == 0)      c = vec2(-1.0, -1.0);
	else if (corner == 1) c = vec2( 1.0, -1.0);
	else if (corner == 2) c = vec2( 1.0,  1.0);
	else if (corner == 3) c = vec2(-1.0, -1.0);
	else if (corner == 4) c = vec2( 1.0,  1.0);
	else                  c = vec2(-1.0,  1.0);

	// a drop around the camera: its quad just in front of it, all over
	vec3 center = d0.xyz;
	if (dist < bound * 1.2)
	{
		center = u_ViewOrigin + u_ViewForward * 4.0;
		right = u_ViewRight;
		up = u_ViewUp;
		bound = 64.0;
	}

	var_World = center + (c.x * right + c.y * up) * bound;
	var_Id = id;
	gl_Position = u_MVP * vec4(var_World, 1.0);
}
