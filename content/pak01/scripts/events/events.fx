// Event effects: teleports, respawns, impacts, rail and lightning hits,
// jump pads. Each one is off until its cvar is set (1 always, 2 only in
// demos):
//
//   cg_eventFxTeleport   event/teleport/in, event/teleport/out, event/respawn
//   cg_eventFxImpacts    event/impact/metal, event/impact/stone
//   cg_eventFxRail       event/rail/impact
//   cg_eventFxLightning  event/lightning/hit
//   cg_eventFxJumpPad    event/jumppad
//
// cg_eventFxDistance (3000) skips events farther than that from the view.
//
// Every .fx file in scripts/events is read in alphabetical order; a block
// in a later file replaces the block of the same name, so a copy of a block
// in a file of your own (in your home baseq3) changes it. eventFxReload
// reads them again, eventFxList lists them, and eventFxTest <hook> runs one
// against whatever the view looks at (demo or sv_cheats).
//
// These are ordinary WolfcamQL/q3mme .fx scripts (see q3mme.fx); the
// `particle` command hands a particle to the native pool of
// scripts/particles/ambient.fx (life, endColor, glow, gravity, drag...).
//
// Inputs, besides the usual ones (team, clientnum, enemy, teammate...
// for the player hooks):
//
//   event/teleport/in, event/teleport/out, event/respawn
//       origin   where the player arrives or leaves (the middle of the body;
//                the stock spawn sphere is drawn 16 units above it)
//       color1, color2   the player's colours
//   event/jumppad
//       origin   the player, dir up, velocity the player's velocity
//   event/impact/metal, event/impact/stone
//       also event/impact/<metal|stone>/<weapon> to change one weapon:
//       machinegun shotgun grenade rocket plasma bfg nailgun proxmine
//       chaingun hmg
//       origin   the hit, dir the surface normal
//       width    how hard: 1 bullet, 0.6 shotgun pellet, 0.8 plasma, 3 blast
//       color1   the map's light at the hit (0..1), to shade what is not
//                additive
//   event/rail/impact
//       origin, dir as above, color1 the rail colour, color2 the light
//   event/lightning/hit  (a few times a second while the beam is on a player)
//       origin   where the beam enters, dir the beam direction
//       end      the middle of the body, velocity the body's velocity

// ---------------------------------------------------------------------
// Teleports and respawns: a burst of motes centred on the stock spawn
// sphere (models/powerups/pop.md3, drawn at origin + 16 z, radius 27),
// thrown out in every direction, through its surface, then fading while
// they turn slowly round it.
//
// Directions are uniform on the sphere: z = crand, angle = 360*rand, and
// x, y = sqrt(1 - z*z) * cos|sin(angle). Note that sin and cos take
// DEGREES in these scripts (q3mme), not radians.

event/teleport/in {
	copy origin v9
	v92 v92 + 16
	copy v9 origin
	color 0.5 0.75 1
	size 260
	emitter 0.4 {
		size 260 * (1 - lerp)
		light
	}

	shader ioqlAmbientMote
	color 0.25 0.4 0.6
	size 48
	emitter 0.3 {
		size 48 + 40*lerp
		colorFade 0
		sprite
	}

	// Motes that open out to about the sphere and hang there.
	repeat 56 {
		t0 crand
		t1 360*rand
		t2 sqrt(1 - t0*t0)
		v00 t2*cos(t1)
		v01 t2*sin(t1)
		v02 t0
		addScale v9 v0 origin 3 + 6*rand
		scale v0 velocity 90 + 90*rand
		size 1.3 + 1.7*rand
		red 0.6 + 0.3*rand
		green 0.85
		blue 1
		alpha 2.4
		particle {
			life 0.6 + 0.6*rand
			endColor 0.2 0.4 1
			endAlpha 0
			endSize 0.4
			glow 1
			fadeIn 0.03
			drag 3
			swirl 1.5
			turbulence 30
			turbulenceFreq 4
			stretch 0.02
			minPixels 2
			minPixelsDim 0.5
		}
	}
	// Fast sparks that streak out past it.
	repeat 16 {
		t0 crand
		t1 360*rand
		t2 sqrt(1 - t0*t0)
		v00 t2*cos(t1)
		v01 t2*sin(t1)
		v02 t0
		addScale v9 v0 origin 4
		scale v0 velocity 260 + 140*rand
		size 1 + rand
		color 0.75 0.9 1
		alpha 2.4
		particle {
			life 0.3 + 0.2*rand
			endColor 0.2 0.4 1
			endAlpha 0
			glow 1
			drag 4
			stretch 0.04
			minPixels 2
			minPixelsDim 0.5
		}
	}
}

event/teleport/out {
	copy origin v9
	v92 v92 + 16
	copy v9 origin
	color 0.5 0.75 1
	size 200
	emitter 0.3 {
		size 200 * (1 - lerp)
		light
	}

	// Motes pulled in from a shell round the sphere to its centre.
	shader ioqlAmbientMote
	repeat 36 {
		t0 crand
		t1 360*rand
		t2 sqrt(1 - t0*t0)
		v00 t2*cos(t1)
		v01 t2*sin(t1)
		v02 t0
		scale v0 v1 40 + 20*rand
		add v9 v1 origin
		scale v1 velocity -2.2
		size 1 + 1.4*rand
		color 0.6 0.85 1
		alpha 1.4
		particle {
			life 0.45
			endColor 0.3 0.5 1
			endAlpha 0
			endSize 0.3
			glow 1
			fadeIn 0.1
			drag 0.5
			swirl -2
			// The shell starts partly inside the teleporter's walls and
			// floor; killing those on contact would lopside it.
			collide 0
			stretch 0.03
			minPixels 2
			minPixelsDim 0.5
		}
	}
}

// Respawn: the same burst in warm colours.
event/respawn {
	copy origin v9
	v92 v92 + 16
	copy v9 origin
	color 1 0.85 0.55
	size 240
	emitter 0.5 {
		size 240 * (1 - lerp)
		light
	}

	shader ioqlAmbientMote
	color 0.55 0.45 0.3
	size 44
	emitter 0.3 {
		size 44 + 30*lerp
		colorFade 0
		sprite
	}

	repeat 48 {
		t0 crand
		t1 360*rand
		t2 sqrt(1 - t0*t0)
		v00 t2*cos(t1)
		v01 t2*sin(t1)
		v02 t0
		addScale v9 v0 origin 3 + 6*rand
		scale v0 velocity 90 + 90*rand
		size 1.2 + 1.6*rand
		red 1
		green 0.8 + 0.2*rand
		blue 0.5
		alpha 2.4
		particle {
			life 0.7 + 0.6*rand
			endColor 1 0.4 0.1
			endAlpha 0
			endSize 0.4
			glow 1
			fadeIn 0.05
			drag 3
			swirl 1.5
			turbulence 30
			turbulenceFreq 3
			stretch 0.02
			minPixels 2
			minPixelsDim 0.5
		}
	}
	repeat 16 {
		t0 crand
		t1 360*rand
		t2 sqrt(1 - t0*t0)
		v00 t2*cos(t1)
		v01 t2*sin(t1)
		v02 t0
		addScale v9 v0 origin 4
		scale v0 velocity 260 + 140*rand
		size 1 + rand
		color 1 0.9 0.6
		alpha 2.4
		particle {
			life 0.3 + 0.2*rand
			endColor 1 0.4 0.1
			endAlpha 0
			glow 1
			drag 4
			stretch 0.04
			minPixels 2
			minPixelsDim 0.5
		}
	}
}

// ---------------------------------------------------------------------
// Jump pads: a short gust of dust and sparks blown off the pad.

event/jumppad {
	// A cold flash on the pad.
	copy origin v9
	origin2 origin2 - 20
	color 0.35 0.6 1
	size 170
	emitter 0.25 {
		size 170 * (1 - lerp)
		light
	}

	// A ring of glowing motes blown out along the pad.
	shader ioqlAmbientMote
	repeat 36 {
		copy v9 origin
		origin2 origin2 - 22
		t0 rand*360
		t1 180 + 120*rand
		velocity0 t1*cos(t0)
		velocity1 t1*sin(t0)
		velocity2 20*rand
		size 1.2 + 1.2*rand
		red 0.55
		green 0.8
		blue 1
		alpha 2.2
		particle {
			life 0.35 + 0.25*rand
			endColor 0.2 0.4 1
			endAlpha 0
			glow 1
			drag 4
			stretch 0.03
			minPixels 2
			minPixelsDim 0.5
		}
	}
	// A gust of streaks thrown up with the player.
	repeat 22 {
		copy v9 origin
		origin0 origin0 + 14*crand
		origin1 origin1 + 14*crand
		origin2 origin2 - 22
		velocity0 40*crand
		velocity1 40*crand
		velocity2 380 + 360*rand
		size 1 + 1.2*rand
		red 0.75
		green 0.9
		blue 1
		alpha 2.2
		particle {
			life 0.3 + 0.35*rand
			endColor 0.3 0.5 1
			endAlpha 0
			glow 1
			gravity 500
			drag 2
			stretch 0.04
			minPixels 2
			minPixelsDim 0.5
		}
	}
}

// ---------------------------------------------------------------------
// Impacts on metal: white-hot sparks that bounce and cool to red.

event/impact/metal {
	t9 width
	shader ioqlAmbientMote
	color 1 0.85 0.6
	size 5 + 5*t9
	emitter 0.06 {
		colorFade 0
		sprite
	}
	color 1 0.7 0.35
	size 30 + 40*t9
	emitter 0.12 {
		light
	}

	repeat 3 + 4*t9 {
		wobble dir velocity 65
		scale velocity velocity 220 + 380*rand
		color 1 0.9 0.65
		width (0.7 + 0.5*rand) * (0.7 + 0.3*t9)
		t0 (3 + 5*rand) * (0.7 + 0.3*t9)
		emitter 0.35 + 0.55*rand {
			moveBounce 700 0.45
			size t0 * (1 - 0.6*lerp)
			red 1
			green 0.9 - 0.6*lerp
			blue 0.65 - 0.6*lerp
			colorFade 0.1
			spark
		}
	}
}

// Impacts on stone: a puff of dust, a few chips that bounce and roll, and a
// couple of sparks.
event/impact/stone {
	t9 width
	pushparent color1
	pop v8

	// Dust, lit like the wall it came from.
	shader ioqlAmbientParticle
	copy origin v9
	repeat 2 + 2*t9 {
		copy v9 origin
		wobble dir velocity 40
		scale velocity velocity 30 + 50*rand*t9
		size 3 + 2*t9
		red 0.55*v80
		green 0.52*v81
		blue 0.48*v82
		alpha 0.5
		particle {
			life 0.6 + 0.5*rand
			endAlpha 0
			endSize 10 + 8*t9
			glow 0
			drag 3
			gravity -6
			turbulence 20
		}
	}

	// Chips.
	shader ioqlChip
	repeat 2 + 4*t9 {
		copy v9 origin
		wobble dir velocity 55
		scale velocity velocity 140 + 220*rand
		size 1 + 1.4*rand + 0.8*t9
		red 0.5*v80
		green 0.47*v81
		blue 0.44*v82
		alpha 1
		rotate rand*360
		emitter 0.7 + 0.8*rand {
			moveBounce 800 0.35
			rotate rotate + 900*lerp
			alphaFade 0
			sprite
		}
	}

	// A spark or two.
	shader ioqlAmbientMote
	repeat 1 + 2*t9 {
		copy v9 origin
		wobble dir velocity 60
		scale velocity velocity 200 + 250*rand
		color 1 0.75 0.4
		width 0.5 + 0.25*t9
		t0 3 + 1.5*t9
		emitter 0.2 + 0.3*rand {
			moveBounce 700 0.4
			size t0 * (1 - lerp)
			colorFade 0
			spark
		}
	}
}

// ---------------------------------------------------------------------
// Rail impacts: sparks in the rail colour, brightened towards white.

event/rail/impact {
	pushparent color1
	pop v8
	shader ioqlAmbientMote
	copy origin v9
	repeat 14 {
		copy v9 origin
		wobble dir velocity 70
		scale velocity velocity 180 + 420*rand
		red 0.5 + 0.5*v80
		green 0.5 + 0.5*v81
		blue 0.5 + 0.5*v82
		width 0.6 + 0.6*rand
		t0 3 + 5*rand
		emitter 0.3 + 0.5*rand {
			moveBounce 600 0.5
			size t0 * (1 - 0.5*lerp)
			colorFade 0.05
			spark
		}
	}
	// Motes that hang in the air for a moment.
	repeat 10 {
		copy v9 origin
		wobble dir velocity 80
		scale velocity velocity 40 + 80*rand
		size 0.8 + rand
		red 0.4 + 0.6*v80
		green 0.4 + 0.6*v81
		blue 0.4 + 0.6*v82
		alpha 1.5
		particle {
			life 0.6 + 0.6*rand
			endAlpha 0
			glow 1
			drag 3
			turbulence 60
			turbulenceFreq 5
			minPixels 2
			minPixelsDim 0.5
		}
	}
}

// ---------------------------------------------------------------------
// Lightning hits: short jagged arcs from where the beam enters to random
// points on the body, each living a frame or three.

event/lightning/hit {
	shader ioqlArc
	copy origin v9
	repeat 3 + rand*2 {
		// Where the arc ends: somewhere on a 32x32x56 body round end.
		copy end v8
		v80 v80 + 16*crand
		v81 v81 + 16*crand
		v82 v82 + 28*crand
		copy v9 v7
		// Four segments of a quarter of the way each, kicked sideways.
		sub v8 v9 v6
		scale v6 v6 0.25
		repeat 4 {
			random v5
			addScale v6 v5 v4 8
			copy v7 origin
			copy v4 dir
			size 2.6 + 1.4*rand
			color 0.6 0.75 1
			emitter 0.06 + 0.05*rand {
				colorFade 0
				beam
			}
			add v7 v4 v7
		}
	}
	// A blue glow on the body and a few sparks off it.
	copy v9 origin
	color 0.35 0.5 1
	size 120
	emitter 0.07 {
		light
	}
	shader ioqlAmbientMote
	repeat 2 {
		copy v9 origin
		wobble dir velocity 120
		scale velocity velocity -100 - 150*rand
		color 0.7 0.85 1
		width 0.5
		emitter 0.15 + 0.2*rand {
			moveBounce 500 0.5
			size 3 * (1 - lerp)
			colorFade 0
			spark
		}
	}
}
