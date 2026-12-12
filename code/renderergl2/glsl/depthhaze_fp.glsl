// Distance haze driven by the scene depth buffer.
//
// This is the in-engine version of the depth-layer trick: normalise view
// distance into 0..1 between two ranges, then blend a tint over the scene by
// that amount.  One depth fetch, one alpha blend, no raymarching.
//
// Drawn with SRC_ALPHA / ONE_MINUS_SRC_ALPHA so the output alpha is exactly
// the blend weight:
//
//     result = tint * (f * amount) + scene * (1 - f * amount)

uniform sampler2D u_ScreenDepthMap;

uniform vec4      u_ViewInfo;     // x: zFar/zNear, y: zFar
uniform vec4      u_HazeParams;   // x: near, y: far, z: 1/width, w: 1/height
uniform vec4      u_Color;        // rgb: haze tint, a: amount

varying vec2      var_TexCoords;

// Same depth convention the SSAO and shadow mask passes use.
float ViewDistance( const float depth )
{
	return u_ViewInfo.y / mix( u_ViewInfo.x, 1.0, depth );
}

void main()
{
	// Framebuffer space on both sides: gl_FragCoord and the stored depth
	// share an origin, so no flip is needed and sub-viewports stay correct.
	vec2 uv = gl_FragCoord.xy * u_HazeParams.zw;

	float z  = ViewDistance( texture2D( u_ScreenDepthMap, uv ).r );
	float f  = clamp( ( z - u_HazeParams.x ) / max( u_HazeParams.y - u_HazeParams.x, 1.0 ), 0.0, 1.0 );

	gl_FragColor = vec4( u_Color.rgb, f * u_Color.a );
}
