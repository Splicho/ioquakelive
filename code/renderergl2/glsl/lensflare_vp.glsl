// Lens flares and lens dirt: one triangle that covers the viewport, from
// gl_VertexID alone.  var_TexCoords runs 0..1 across the viewport.

out vec2 var_TexCoords;

void main()
{
	vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
	var_TexCoords = p;
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
