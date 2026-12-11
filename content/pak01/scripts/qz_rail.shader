railCoreBlack
{
    nopicmip
    sort nearest
    cull none
    {
        map gfx/misc/railcoreblack.tga
        blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
        rgbGen vertex
        tcMod scroll -1 0
    }
}

railDiscBlack
{
    nopicmip
    sort nearest
    cull none
    deformVertexes wave 100 sin 0 .5 0 2.4
    {
        clampmap gfx/misc/raildiscblack.tga
        blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
        rgbGen vertex
        tcMod rotate -30
    }
}
