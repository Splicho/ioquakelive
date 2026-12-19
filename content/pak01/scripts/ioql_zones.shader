// Sprites of the zone particles (FX-02, FX-06, FX-11), drawn by code/tools/gen_zone_sprites.py.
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

// The fly with its wings catching the light, for dark pits (FX-11).
ioqlZoneFlyGlint
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_flyglint.png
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

// Fish (FX-06): four frames of the swim cycle stacked in one image; the
// cgame picks the strip.
// FX-30: drawn before the blended surfaces, and the solid part of each fish
// writes its depth (second stage, no colour), so what comes later covers or
// leaves the fish by distance: blood clouds in water (cg_goreWater, the
// renderer's fluid pass integrates them up to the scene depth), missile
// smoke, the water surface seen from above.
ioqlZoneFish
{
	nopicmip
	cull none
	sort underwater
	{
		map gfx/misc/ioql_fish.png
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
	{
		map gfx/misc/ioql_fish.png
		blendFunc GL_ZERO GL_ONE
		alphaFunc GE128
		depthWrite
		rgbGen identity
		alphaGen vertex
	}
}

// A ring spreading on the water (`flat 1` particles).
ioqlZoneRipple
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_ripple.png
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
}
