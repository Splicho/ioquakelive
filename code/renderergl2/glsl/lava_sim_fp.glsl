// Lava simulation (r_lava 3, tr_lava.c): crust and heat of the pools.
//
// One texel covers LAVA_TILE / size world units of every pool; the texture
// repeats, and so does the flow (lava_common.glsl), so the tile has no seam.
// Each step, at a fixed rate:
//   - the state is carried along by the pool flow (semi-Lagrangian);
//   - exposed melt cools and a crust grows over it;
//   - where the melt wells up and spreads the crust is torn open, and where
//     the flows meet it piles up and thickens;
//   - burst bubbles (the same schedule the surface draws) blow it away and
//     leave fresh, hot melt that crusts over again.
//
//   r: crust thickness 0..1   g: extra heat of the melt 0..1   b: crust age, s

in vec2 var_TexCoords;

uniform sampler2D u_State;
uniform vec4 u_Step;    // x: dt (s), y: time at the end of the step (s), z: 1 to start over, w: flow speed
uniform vec4 u_Tile;    // x: tile size (world units), y: 1 / texture size

out vec4 out_Color;

#ifdef LAVA_BAKE_CRUST
// Bakes the crust field (lava_common.glsl) into its texture.
void main()
{
	out_Color = vec4(CrustFieldTile(var_TexCoords), 0.0, 0.0, 1.0);
}
#else
void main()
{
	float dt = u_Step.x;
	float t = u_Step.y;
	float speed = u_Step.w;
	vec2 uv = var_TexCoords * u_Tile.x;

	float up = LavaUpwelling(uv, t * speed);

	if (u_Step.z > 0.5)
	{
		// a plausible state to start from: open where it wells up
		float crust = 1.0 - smoothstep(0.55, 0.75, up);
		crust *= 0.75 + 0.25 * Noise(uv / 40.0);
		out_Color = vec4(crust, smoothstep(0.6, 0.8, up), 20.0 * crust, 1.0);
		return;
	}

	vec2 v = LavaPoolVelocity(uv, t * speed) * speed;
	vec4 s = texture(u_State, var_TexCoords - v * dt / u_Tile.x);

	float crust = s.r;
	float heat = s.g;
	float age = s.b;

	// spreading and converging: the upwelling field is the divergence
	float spread = smoothstep(0.58, 0.78, up);
	float sink = 1.0 - smoothstep(0.2, 0.4, up);

	// a crust forms over exposed melt in some seconds and thickens slowly;
	// heat from below slows it down
	crust += dt * (0.10 * (1.0 - crust) * (1.0 - 0.7 * heat) + 0.35 * sink * (1.0 - crust));
	crust -= dt * (0.9 * spread + 0.25 * heat) * crust;

	// old thin crust breaks up on its own, in patches
	float brk = Noise(uv / 70.0 + vec2(t * 0.05, -t * 0.03));
	crust -= dt * 0.25 * smoothstep(0.7, 0.9, brk) * (1.0 - crust) * crust * 4.0;

	heat += dt * (0.5 * spread * (1.0 - heat) - 0.12 * heat);

	// bursts blow the crust away
	Dome dm = Bubbles(uv, t, 1.0, 1.0, 0.0);
	crust -= dt * 7.0 * dm.open * dm.open * crust;
	heat = max(heat, dm.open * dm.open * 0.8);

	crust = clamp(crust, 0.0, 1.0);
	heat = clamp(heat, 0.0, 1.0);
	age = crust < 0.1 ? 0.0 : min(age + dt, 60.0);

	out_Color = vec4(crust, heat, age, 1.0);
}
#endif
