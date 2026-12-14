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
