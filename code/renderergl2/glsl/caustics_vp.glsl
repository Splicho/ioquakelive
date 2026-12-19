// Water caustics (r_caustics): the vertex side.
//
// The opaque surfaces near water are drawn once more, over themselves (see
// tr_caustics.c).  Position, animation and deforms are done as the main pass
// does them, so the depth test meets the same depth.  The fragment side gets
// the world position and normal, the lightmap coordinates, and the light of
// a vertex lit surface or of the entity for its shadow test.

attribute vec3 attr_Position;
attribute vec3 attr_Normal;

#if defined(USE_VERTEX_ANIMATION)
attribute vec3 attr_Position2;
attribute vec3 attr_Normal2;
#elif defined(USE_BONE_ANIMATION)
attribute vec4 attr_BoneIndexes;
attribute vec4 attr_BoneWeights;
#endif

attribute vec4 attr_Color;
attribute vec4 attr_TexCoord0;
attribute vec4 attr_TexCoord1;

uniform int    u_DeformGen;
uniform float  u_DeformParams[5];
uniform float  u_Time;

uniform mat4   u_ModelViewProjectionMatrix;
uniform mat4   u_ModelMatrix;

uniform vec4   u_EnableTextures;  // x: 0 vertex colour, 1 lightmap, 2 entity light; y: fogged
uniform vec3   u_AmbientLight;
uniform vec3   u_DirectedLight;

uniform vec4   u_FogDistance;
uniform vec4   u_FogDepth;
uniform float  u_FogEyeT;
uniform vec4   u_Color;           // a: alpha of the fog colour

#if defined(USE_VERTEX_ANIMATION)
uniform float  u_VertexLerp;
#elif defined(USE_BONE_ANIMATION)
uniform mat4 u_BoneMatrix[MAX_GLSL_BONES];
#endif

varying vec3   var_Position;
varying vec3   var_Normal;
varying vec2   var_LightTex;
varying float  var_Light;
varying float  var_Fog;

vec3 DeformPosition(const vec3 pos, const vec3 normal, const vec2 st)
{
	float base =      u_DeformParams[0];
	float amplitude = u_DeformParams[1];
	float phase =     u_DeformParams[2];
	float frequency = u_DeformParams[3];
	float spread =    u_DeformParams[4];

	if (u_DeformGen == DGEN_BULGE)
	{
		phase *= st.x;
	}
	else
	{
		phase += dot(pos.xyz, vec3(spread));
	}

	float value = phase + (u_Time * frequency);
	float func;

	if (u_DeformGen == DGEN_WAVE_SIN)
	{
		func = sin(value * 2.0 * M_PI);
	}
	else if (u_DeformGen == DGEN_WAVE_SQUARE)
	{
		func = sign(fract(0.5 - value));
	}
	else if (u_DeformGen == DGEN_WAVE_TRIANGLE)
	{
		func = abs(fract(value + 0.75) - 0.5) * 4.0 - 1.0;
	}
	else if (u_DeformGen == DGEN_WAVE_SAWTOOTH)
	{
		func = fract(value);
	}
	else if (u_DeformGen == DGEN_WAVE_INVERSE_SAWTOOTH)
	{
		func = (1.0 - fract(value));
	}
	else
	{
		func = sin(value);
	}

	return pos + normal * (base + func * amplitude);
}

float CalcFog(vec3 position)
{
	float s = dot(vec4(position, 1.0), u_FogDistance) * 8.0;
	float t = dot(vec4(position, 1.0), u_FogDepth);

	float eyeOutside = float(u_FogEyeT < 0.0);
	float fogged = float(t >= eyeOutside);

	t += 1e-6;
	t *= fogged / (t - u_FogEyeT * eyeOutside);

	return s * t;
}

void main()
{
#if defined(USE_VERTEX_ANIMATION)
	vec3 position  = mix(attr_Position, attr_Position2, u_VertexLerp);
	vec3 normal    = mix(attr_Normal,   attr_Normal2,   u_VertexLerp);
#elif defined(USE_BONE_ANIMATION)
	mat4 vtxMat  = u_BoneMatrix[int(attr_BoneIndexes.x)] * attr_BoneWeights.x;
	     vtxMat += u_BoneMatrix[int(attr_BoneIndexes.y)] * attr_BoneWeights.y;
	     vtxMat += u_BoneMatrix[int(attr_BoneIndexes.z)] * attr_BoneWeights.z;
	     vtxMat += u_BoneMatrix[int(attr_BoneIndexes.w)] * attr_BoneWeights.w;
	mat3 nrmMat = mat3(cross(vtxMat[1].xyz, vtxMat[2].xyz), cross(vtxMat[2].xyz, vtxMat[0].xyz), cross(vtxMat[0].xyz, vtxMat[1].xyz));

	vec3 position  = vec3(vtxMat * vec4(attr_Position, 1.0));
	vec3 normal    = normalize(nrmMat * attr_Normal);
#else
	vec3 position  = attr_Position;
	vec3 normal    = attr_Normal;
#endif

	// 0 is DGEN_NONE: the deform parameters are only set for surfaces that have one
	if (u_DeformGen != 0)
		position = DeformPosition(position, normal, attr_TexCoord0.st);

	gl_Position = u_ModelViewProjectionMatrix * vec4(position, 1.0);

	// the fog vectors are in the space of the model, like the position here
	var_Fog = u_EnableTextures.y > 0.5 ? CalcFog(position) * u_Color.a * u_Color.a : 0.0;

	var_Position = (u_ModelMatrix * vec4(position, 1.0)).xyz;
	var_Normal = (u_ModelMatrix * vec4(normal, 0.0)).xyz;
	var_LightTex = attr_TexCoord1.st;

	// luminance of the light, for the surfaces without a lightmap
	const vec3 lum = vec3(0.2126, 0.7152, 0.0722);
	if (u_EnableTextures.x > 1.5)
		var_Light = dot(u_AmbientLight + u_DirectedLight * 0.5, lum);
	else
		var_Light = dot(attr_Color.rgb, lum);
}
