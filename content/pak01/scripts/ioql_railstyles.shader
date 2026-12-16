// Rail trail styles 3 to 6 (cg_railStyle, cg_railstyles.c).
// Textures from code/tools/gen_railfx_textures.py.
//
// The additive ones take their whole colour from the vertex: the game fades
// a trail by darkening its vertices.

// A glowing line, drawn as a camera-facing ribbon: t runs across it.
ioqlRailBeam
{
	nopicmip
	cull none
	sort additive
	{
		clampmap gfx/misc/ioql_railbeam.png
		blendFunc GL_ONE GL_ONE
		rgbGen exactVertex
	}
}

// A glowing dot: ash, sparkles, the impact flash.
ioqlRailGlow
{
	nopicmip
	cull none
	sort additive
	{
		clampmap gfx/misc/ioql_railglow.png
		blendFunc GL_ONE GL_ONE
		rgbGen exactVertex
	}
}

// A crystal shard.
ioqlRailShard
{
	nopicmip
	cull none
	sort additive
	{
		clampmap gfx/misc/ioql_railshard.png
		blendFunc GL_ONE GL_ONE
		rgbGen exactVertex
	}
}

// Condensation.  Premultiplied like ioqlChip: the vertex colour is the lit
// colour times the cover, the vertex alpha the cover.
ioqlRailVapor
{
	nopicmip
	cull none
	sort additive
	{
		clampmap gfx/misc/ioql_railvapor.png
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
}

// The inside of the Reality Tear when the view is not refracted (r_shockwave
// off, or another renderer): a dark sliver over the world.
ioqlRailVoid
{
	nopicmip
	cull none
	sort additive
	{
		clampmap gfx/misc/ioql_railbeam.png
		blendFunc GL_ZERO GL_ONE_MINUS_SRC_COLOR
		rgbGen exactVertex
	}
}
