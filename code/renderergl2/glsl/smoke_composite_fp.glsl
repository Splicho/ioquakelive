// Puts the reduced resolution smoke over the scene (cg_smoke 2).
// Drawn with ONE / ONE_MINUS_SRC_ALPHA: the smoke buffer is premultiplied.

uniform sampler2D u_TextureMap;
uniform vec4 u_EffectRect;   // xy: origin, zw: size of the smoke viewport in its texture

in vec2 var_TexCoords;
out vec4 out_Color;

void main()
{
	out_Color = texture(u_TextureMap, u_EffectRect.xy + var_TexCoords * u_EffectRect.zw);
}
