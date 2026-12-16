// Temporal anti-aliasing (r_taa): the motion of the entities, see taa_fp.glsl
// for what the motion buffer holds.

in vec4 var_Current;
in vec4 var_Prev;

uniform vec4 u_Kind;       // x: 0.5 an entity, 1 the view weapon

out vec4 out_Color;

void main()
{
	vec2 current = var_Current.xy / var_Current.w * 0.5 + 0.5;
	vec2 prev = var_Prev.xy / max(var_Prev.w, 1e-4) * 0.5 + 0.5;
	out_Color = vec4(current - prev, u_Kind.x, var_Current.w);
}
