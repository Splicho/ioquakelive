// Event effects (cg_eventFx*, scripts/events/*.fx).
// Textures from code/tools/gen_eventfx_textures.py.

// A stone chip. Premultiplied like ioqlAmbientParticle: the vertex colour is
// the chip's lit colour, the vertex alpha how much it covers.
ioqlChip
{
	nopicmip
	cull none
	sort additive
	{
		clampmap gfx/misc/ioql_chip.png
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
}

// A glowing line for electric arcs, drawn with `beam`; additive.
ioqlArc
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_arc.png
		blendFunc GL_ONE GL_ONE
		rgbGen exactVertex
	}
}
