qz/frozenIce1
{
    nopicmip
    deformVertexes wave 100 sin 1 0 0 0
    {
        map textures/effects/icemap.tga
        blendFunc GL_SRC_ALPHA GL_ONE
        rgbGen entity
        alphaGen entity
        tcGen environment
        tcMod rotate 30
        tcMod scroll 0.75 -0.075
    }
}

qz/frozenIce2
{
    nopicmip
    deformVertexes wave 100 sin 2 0 0 0
    {
        map textures/effects/icemap.tga
        blendFunc GL_SRC_ALPHA GL_ONE
        rgbGen entity
        alphaGen entity
        tcGen environment
        tcMod rotate 30
        tcMod scroll 0.5 -0.05
    }
}

qz/frozenIce3
{
    nopicmip
    deformVertexes wave 100 sin 3 0 0 0
    {
        map textures/effects/icemap.tga
        blendFunc GL_SRC_ALPHA GL_ONE
        rgbGen entity
        alphaGen entity
        tcGen environment
        tcMod rotate 30
        tcMod scroll 0.25 -0.025
    }
}
