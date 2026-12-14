// Lava and slime surfaces (r_lava, tr_lava.c): vertex side.
//
// World surfaces only, drawn untransformed. The wave deform of the original
// shader is kept (the liquid bobs a few units), and everything else is
// computed per pixel from the world position.

in vec3 attr_Position;
in vec3 attr_Normal;
in vec4 attr_TexCoord0;

uniform mat4  u_ModelViewProjectionMatrix;
uniform vec4  u_Deform;      // wave deform: base, amplitude, phase, frequency
uniform vec2  u_DeformInfo;  // x: spread, y: 1 when the deform is applied here
uniform float u_Time;

out vec3 var_Position;
out vec3 var_Normal;
out vec2 var_TexCoord;

void main()
{
	vec3 position = attr_Position;
	vec3 normal = attr_Normal;

	if (u_DeformInfo.y > 0.5)
	{
		float value = u_Deform.z + dot(position, vec3(u_DeformInfo.x)) + u_Time * u_Deform.w;
		position += normal * (u_Deform.x + sin(value * 6.2831853) * u_Deform.y);
	}

	gl_Position = u_ModelViewProjectionMatrix * vec4(position, 1.0);
	var_Position = position;
	var_Normal = normal;
	var_TexCoord = attr_TexCoord0.st;
}
