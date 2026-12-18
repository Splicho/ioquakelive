// SPDX-License-Identifier: GPL-2.0-or-later
// Keep ordinary depth tests for all geometry, including the translucent strips.
pp/edge
{
    cull none
    {
        map $whiteimage
        blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
        rgbGen exactVertex
        alphaGen vertex
    }
}

pp/glow
{
    cull none
    nopicmip
    {
        clampmap gfx/plusplus/glow.tga
        blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
        rgbGen exactVertex
        alphaGen vertex
    }
}

pp/flat
{
    {
        map $whiteimage
        rgbGen entity
        alphaGen identity
    }
}

// The second pass darkens the opaque base. Entity alpha controls strength.
pp/shaded
{
    novlcollapse
    nopicmip
    {
        map $whiteimage
        rgbGen entity
        alphaGen identity
    }
    {
        clampmap gfx/plusplus/shade.tga
        tcGen environment
        blendFunc GL_ZERO GL_ONE_MINUS_SRC_ALPHA
        rgbGen identity
        alphaGen entity
    }
}

pp/twoTone
{
    novlcollapse
    nopicmip
    {
        map $whiteimage
        rgbGen entity
        alphaGen identity
    }
    {
        clampmap gfx/plusplus/tone.tga
        tcGen environment
        blendFunc GL_ZERO GL_ONE_MINUS_SRC_ALPHA
        rgbGen identity
        alphaGen entity
    }
}
