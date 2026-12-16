// Weapon effects (FX-52, cg_weaponfx.c).
// Textures from code/tools/gen_weaponfx_textures.py.
//
// The sprites take their colour from the vertex colour, so one shader
// serves sparks, embers, glows, arcs and smoke of any colour.

// Every sprite shares one texture and one shader, so the effects are drawn
// in one batch: on macOS every batch is a draw call of dynamic geometry
// that costs about 0.15 ms.  Premultiplied blending covers both kinds: the
// glows, sparks, arcs, discs and scorches are drawn with vertex alpha 0,
// which makes them plain additive; smoke and dust carry their coverage in
// the vertex alpha (the vertex colour is the smoke's own light).  No
// mipmaps, so tiles never bleed into each other; the generator leaves a
// black gutter round every tile.
wfxAtlas
{
	nopicmip
	nomipmaps
	cull none
	sort additive
	{
		clampmap gfx/misc/wfx_atlas.png
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
}

// The BFG dome: cells that drift over the surface.
wfxEnergy
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/wfx_energy.png
		blendFunc GL_ONE GL_ONE
		rgbGen exactVertex
		tcMod scroll 0.13 0.21
	}
}

// A hot or charged weapon part: the model drawn again on top of itself,
// adding the entity colour, stronger where it faces away from the view
// (the glow texture through the environment mapping), so it reads as
// glowing metal rather than a flat sticker.
wfxHeat
{
	nopicmip
	sort additive
	{
		map $whiteimage
		blendFunc GL_ONE GL_ONE
		rgbGen entity
	}
	{
		map gfx/misc/wfx_glow.png
		blendFunc GL_ONE GL_ONE
		rgbGen entity
		tcGen environment
	}
}
