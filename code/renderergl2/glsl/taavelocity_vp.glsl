// Temporal anti-aliasing (r_taa): the motion of the entities.
//
// Drawn over the camera motion, tested against the depth of the scene.  The
// vertex goes to the screen three times: with this frame's jittered matrix,
// so it lands on the same pixels and depth as in the scene; without the
// jitter; and with the entity's matrix, pose and camera of the frame before.

in vec3 attr_Position;

#if defined(USE_VERTEX_ANIMATION)
in vec3 attr_Position2;
uniform float u_VertexLerp;
uniform float u_PrevVertexLerp;
#elif defined(USE_BONE_ANIMATION)
in vec4 attr_BoneIndexes;
in vec4 attr_BoneWeights;
uniform mat4 u_BoneMatrix[MAX_GLSL_BONES];
#endif

uniform mat4 u_ModelViewProjectionMatrix;   // jittered, as the scene was drawn
uniform mat4 u_CurrentMvp;                  // the same without the jitter
uniform mat4 u_PrevMvp;                     // the frame before: its camera times the entity's matrix then

out vec4 var_Current;
out vec4 var_Prev;

void main()
{
#if defined(USE_VERTEX_ANIMATION)
	vec3 position = mix(attr_Position, attr_Position2, u_VertexLerp);
	vec3 prevPosition = mix(attr_Position, attr_Position2, u_PrevVertexLerp);
#elif defined(USE_BONE_ANIMATION)
	mat4 vtxMat  = u_BoneMatrix[int(attr_BoneIndexes.x)] * attr_BoneWeights.x;
	     vtxMat += u_BoneMatrix[int(attr_BoneIndexes.y)] * attr_BoneWeights.y;
	     vtxMat += u_BoneMatrix[int(attr_BoneIndexes.z)] * attr_BoneWeights.z;
	     vtxMat += u_BoneMatrix[int(attr_BoneIndexes.w)] * attr_BoneWeights.w;
	vec3 position = vec3(vtxMat * vec4(attr_Position, 1.0));
	// the pose of the frame before is not kept: the skeleton moves rigidly
	vec3 prevPosition = position;
#else
	vec3 position = attr_Position;
	vec3 prevPosition = attr_Position;
#endif

	gl_Position = u_ModelViewProjectionMatrix * vec4(position, 1.0);
	var_Current = u_CurrentMvp * vec4(position, 1.0);
	var_Prev = u_PrevMvp * vec4(prevPosition, 1.0);
}
