// Sprites of the zone particles (FX-02), drawn by code/tools/gen_zone_sprites.py.
// Premultiplied like ioqlAmbientParticle: the vertex colour is the light a
// particle adds, the vertex alpha how much it covers (glow 0 in the script).

ioqlZoneFly
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_fly.png
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
}

ioqlZoneLeaf
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_leaf.png
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
}

ioqlZoneBubble
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_bubble.png
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
}

ioqlZoneSpark
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_spark.png
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
}

ioqlZoneDrop
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_drop.png
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
}

ioqlZoneWisp
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_wisp.png
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
}
