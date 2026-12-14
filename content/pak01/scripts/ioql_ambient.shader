// Ambient particles (cg_ambientParticles and the `particle` fx command).

// Additive, so the vertex colour sets the brightness: dust and sparks.
ioqlAmbientMote
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_mote.tga
		blendFunc GL_ONE GL_ONE
		rgbGen exactVertex
	}
}

// Premultiplied alpha: the vertex colour is the light a particle adds and
// the vertex alpha how much of what is behind it it covers. Alpha 0 is the
// same as additive; colour 0 with some alpha is dark ash or soot.
ioqlAmbientParticle
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_particle.tga
		blendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA
		rgbGen exactVertex
		alphaGen vertex
	}
}

// Ash flakes over lava (FX-18), from code/tools/gen_flake_sprites.py: eight
// flakes of burnt paper side by side; the particle picks one (flake 8 in the
// script). The first stage is the black, crumpled body, covering what is
// behind by the vertex alpha; the others the thin ember along part of its
// torn edge, added by the vertex colour (twice, brighter than a vertex
// colour can say), which the script fades out quickly (cool).
ioqlAmbientFlake
{
	nopicmip
	cull none
	sort additive
	{
		map gfx/misc/ioql_flake.png
		blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
		rgbGen const ( 0.035 0.03 0.028 )
		alphaGen vertex
	}
	{
		map gfx/misc/ioql_flake_glow.png
		blendFunc GL_ONE GL_ONE
		rgbGen exactVertex
	}
	// Twice: a hot flake glows brighter than the vertex colour can say.
	{
		map gfx/misc/ioql_flake_glow.png
		blendFunc GL_ONE GL_ONE
		rgbGen exactVertex
	}
}
