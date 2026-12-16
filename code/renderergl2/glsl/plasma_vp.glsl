// Plasma bolts: every bolt's quad in one draw.  The position's z carries the
// bolt's index into the fragment shader's bolt arrays.

attribute vec3 attr_Position;
attribute vec4 attr_TexCoord0;

uniform mat4   u_ModelViewProjectionMatrix;

varying vec2   var_TexCoords;
varying float  var_Index;

void main()
{
	gl_Position = u_ModelViewProjectionMatrix * vec4(attr_Position.xy, 0.0, 1.0);
	var_TexCoords = attr_TexCoord0.st;
	var_Index = attr_Position.z;
}
