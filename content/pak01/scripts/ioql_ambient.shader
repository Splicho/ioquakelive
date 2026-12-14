// Ambient particles (cg_ambientParticles): dust motes and embers.
// Additive, so the vertex colour sets the brightness.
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
