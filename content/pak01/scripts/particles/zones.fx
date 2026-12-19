// Zone particles: what the map's water, jump pads, teleporters, hurt zones
// and open sky emit (cg_ambientParticles 1, or 2 for demos only).
//
// Same rules as ambient.fx (read its header for every `particle` setting);
// a block of the same name in scripts/particles/maps/<map>.fx replaces one
// here, and an empty block switches it off for that map. These settings
// matter most here:
//
//   swirl   radians/s around the vertical axis through the zone's centre
//   spin    radians/s the sprite turns on screen (leaves, flies)
//   lit     0..1, how much the map's light where it is born colours it;
//           for things that are not lights themselves
//   collide 2 keeps a particle only in water (bubbles)
//   flat    1 lies flat (ripples on the water) instead of facing the camera
//
// A particle of hook X that dies crossing a water surface (a drip falling
// in, a bubble coming out) runs X/splash just above that spot, dir up.
//
// For every hook parentOrigin is the centre of its zone.
//
//   ambient/water/steam        born just above water; dir is up
//   ambient/water/drip         born on the ceiling above water, dir down;
//                              only where there is a roof within 640 units
//   ambient/water/insect       born just above water
//   ambient/water/ripple       born just above water: a drop that falls in
//                              and leaves a ring (its /splash)
//   ambient/slime              born just above slime
//   ambient/slime/<colour>     instead, for slime whose shader name has
//                              blue, red, yellow, purple or orange in it
//      rate: per 64x64 units of surface
//   ambient/underwater/bubble  born anywhere in the water around the camera
//   ambient/underwater/speck
//   ambient/underwater/fish    a school of fish born together in the water
//                              around the camera (cg_ambientFish). The
//                              script runs once per school: shader, size
//                              (half the length), colour and alpha are the
//                              fish's, |velocity| its cruise speed, and in
//                              the particle block life, fadeIn/fadeOut, lit,
//                              glow, minPixels, school (how many fish) and
//                              flee (how near a player or the camera scares
//                              them). The sprite has the head to the right
//                              and four frames of the swim cycle stacked.
//                              rate: schools per 64x64x64 units of water
//                              Fish flee from missiles in the water too, and
//                              dash away from explosions in or on it
//   ambient/underwater/blast   once where a missile explodes or a bullet
//                              hits in the water (a burst of bubbles)
//   ambient/outdoor/dust       born in the open air around the camera,
//   ambient/outdoor/leaf       where the sky is straight above (not on maps
//   ambient/outdoor/smoke      with a space sky)
//      rate: per 64x64x64 units of that space
//   ambient/outdoor/hell/ember  under a hell or fire sky (by the sky
//   ambient/outdoor/hell/ash    shader's name) these replace dust, leaf and
//   ambient/outdoor/hell/smoke  smoke; without them the usual ones run
//   ambient/jumppad            born on a trigger_push; dir is the push
//                              direction, parentVelocity the launch velocity
//                              (it flies at gravity 800), end the landing spot
//   ambient/teleporter         born in a trigger_teleport; end is its exit
//   ambient/teleporter/exit    born around where players come out
//      rate: per trigger
//   ambient/hurt               born just above a trigger_hurt
//   ambient/hurt/fog           instead, when the top of the trigger is in a
//                              fog volume, where dark flies are lost; born
//                              up to the top of the fog, most of them
//                              around the camera, where fog lets them be seen
//   ambient/hurt/dark          instead, when the top of the trigger is dark
//                              (light grid): flies whose wings glint
//      rate: per 64x64 of its footprint, counted from 64x64 up to 256x256
//
// cg_ambientWater, cg_ambientUnderwater, cg_ambientJumppads,
// cg_ambientTeleporters, cg_ambientHurt, cg_ambientOutdoor and cg_ambientFish
// switch each family off (0); cg_ambientParticleDensity, Size and Brightness
// scale them.

// A light vapour that rises off the water and spreads.
ambient/water/steam {
	shader ioqlZoneWisp
	size 10 + 8*rand
	color 0.85 0.9 0.95
	alpha 0.045 + 0.03*rand
	velocity0 3*crand
	velocity1 3*crand
	velocity2 5 + 6*rand
	particle {
		life 4 + 3*rand
		endSize 36 + 20*rand
		endAlpha 0
		alphaCurve 0.7
		glow 0.5
		fadeIn 1.2
		gravity -1.5
		drag 0.3
		drift 2
		driftFreq 0.3
		breeze 1
		lit 1
		rate 0.2
		minPixels 0
	}
}

// Drops falling from the roof into the water.
ambient/water/drip {
	shader ioqlZoneDrop
	size 0.45 + 0.25*rand
	color 0.75 0.85 0.95
	alpha 0.9
	velocity2 -10
	particle {
		life 3
		gravity 600
		stretch 0.012
		glow 0.6
		fadeIn 0.2
		lit 0.8
		rate 0.1
		minPixels 1.2
		minPixelsDim 0.5
	}
}

// Now and then something touches the water: an unseen drop falls in from
// just above it and leaves a ring (ambient/water/ripple/splash).
ambient/water/ripple {
	alpha 0
	velocity2 -40
	particle {
		life 1
		collide 1
		rate 0.3
		minPixels 0
	}
}

// Small dark insects skimming the surface.
ambient/water/insect {
	shader ioqlZoneFly
	origin2 origin2 + 3 + 14*rand
	size 0.45 + 0.25*rand
	color 0.02 0.02 0.02
	alpha 1
	velocity0 40*crand
	velocity1 40*crand
	particle {
		life 2 + 4*rand
		glow 0
		fadeIn 0.3
		fadeOut 0.5
		turbulence 320
		turbulenceFreq 4 + 3*rand
		turbulenceZ 0.12
		drag 2.5
		spin 6*crand
		rate 0.025
		minPixels 1.2
		minPixelsDim 0.5
	}
}

// Toxic fumes off slime: green, faintly glowing.
ambient/slime {
	shader ioqlZoneWisp
	size 4 + 4*rand
	color 0.35 0.9 0.25
	alpha 0.14 + 0.06*rand
	velocity0 4*crand
	velocity1 4*crand
	velocity2 8 + 8*rand
	particle {
		life 3 + 2*rand
		endSize 14 + 10*rand
		endColor 0.15 0.45 0.1
		endAlpha 0
		glow 0.8
		endGlow 0.3
		fadeIn 0.6
		gravity -3
		drag 0.4
		turbulence 6
		turbulenceFreq 0.7
		breeze 1
		rate 0.3
		minPixels 0
	}
}

// Blue slime (troubledwaters' channels look like glowing water): a cold
// blue haze over it, and a sparkle now and then.
ambient/slime/blue {
	shader ioqlZoneWisp
	size 5 + 4*rand
	color 0.3 0.5 1
	alpha 0.1 + 0.05*rand
	velocity0 3*crand
	velocity1 3*crand
	velocity2 6 + 6*rand
	particle {
		life 3 + 2*rand
		endSize 16 + 10*rand
		endColor 0.15 0.25 0.7
		endAlpha 0
		glow 0.85
		endGlow 0.4
		fadeIn 0.8
		gravity -2
		drag 0.4
		turbulence 5
		turbulenceFreq 0.6
		breeze 1
		rate 0.25
		minPixels 0
	}
	shader ioqlZoneSpark
	size 0.5 + 0.5*rand
	color 0.55 0.75 1
	alpha 1.5
	velocity2 4 + 6*rand
	particle {
		life 1 + rand
		endAlpha 0
		glow 1
		twinkle 0.8
		twinkleFreq 8
		gravity -4
		fadeIn 0.2
		rate 0.25
		minPixels 1.4
		minPixelsDim 0.5
	}
}

// Red slime: a dark red glow rising off it.
ambient/slime/red {
	shader ioqlZoneWisp
	size 5 + 4*rand
	color 1 0.22 0.12
	alpha 0.1 + 0.05*rand
	velocity0 3*crand
	velocity1 3*crand
	velocity2 6 + 6*rand
	particle {
		life 3 + 2*rand
		endSize 16 + 10*rand
		endColor 0.5 0.06 0.03
		endAlpha 0
		glow 0.85
		endGlow 0.4
		fadeIn 0.8
		gravity -2
		drag 0.4
		turbulence 5
		turbulenceFreq 0.6
		breeze 1
		rate 0.25
		minPixels 0
	}
	shader ioqlZoneSpark
	size 0.5 + 0.5*rand
	color 1 0.45 0.25
	alpha 1.5
	velocity2 4 + 6*rand
	particle {
		life 1 + rand
		endAlpha 0
		glow 1
		twinkle 0.8
		twinkleFreq 8
		gravity -4
		fadeIn 0.2
		rate 0.25
		minPixels 1.4
		minPixelsDim 0.5
	}
}

// Bubbles rising and wobbling until they reach the surface.
ambient/underwater/bubble {
	shader ioqlZoneBubble
	size 0.6 + 1.6*rand*rand
	color 0.8 0.95 1
	alpha 1.2
	velocity0 3*crand
	velocity1 3*crand
	velocity2 15 + 20*rand
	particle {
		life 8
		gravity -25
		drag 0.9
		drift 5
		driftFreq 1.5 + rand
		glow 0.7
		lit 0.7
		fadeIn 0.3
		collide 2
		rate 0.05
		minPixels 1
		minPixelsDim 1
	}
}

// Where a drop falls into the water: a ring spreads and a few droplets jump.
ambient/water/drip/splash {
	shader ioqlZoneRipple
	size 1
	color 0.75 0.85 0.95
	alpha 0.7
	particle {
		life 1.2
		endSize 12
		endAlpha 0
		alphaCurve 0.7
		flat 1
		glow 0.7
		lit 0.8
		collide 0
		minPixels 0
	}
	shader ioqlZoneDrop
	alpha 0.9
	repeat 3 {
		size 0.25 + 0.15*rand
		velocity0 22*crand
		velocity1 22*crand
		velocity2 45 + 35*rand
		particle {
			life 0.5
			gravity 600
			glow 0.6
			lit 0.8
			stretch 0.01
			minPixels 1
			minPixelsDim 0.5
		}
	}
}

// Where a bubble reaches the surface: a small ring.
ambient/underwater/bubble/splash {
	shader ioqlZoneRipple
	size 0.6
	color 0.8 0.9 1
	alpha 0.6
	particle {
		life 1
		endSize 7
		endAlpha 0
		alphaCurve 0.7
		flat 1
		glow 0.7
		lit 0.8
		collide 0
		minPixels 0
	}
}

// The ring an unseen drop leaves (ambient/water/ripple).
ambient/water/ripple/splash {
	shader ioqlZoneRipple
	size 1
	color 0.75 0.85 0.95
	alpha 0.6
	particle {
		life 1.4
		endSize 14
		endAlpha 0
		alphaCurve 0.7
		flat 1
		glow 0.7
		lit 0.8
		collide 0
		minPixels 0
	}
}

// Something exploded in the water: a burst of bubbles that rise to the
// surface (and leave rings there).
ambient/underwater/blast {
	shader ioqlZoneBubble
	color 0.85 0.95 1
	alpha 1.2
	repeat 28 {
		size 0.6 + 2.2*rand*rand
		velocity0 110*crand
		velocity1 110*crand
		velocity2 30 + 90*rand
		particle {
			life 4 + 2*rand
			gravity -30
			drag 2
			drift 5
			driftFreq 2 + rand
			glow 0.7
			lit 0.7
			fadeIn 0.05
			collide 2
			minPixels 1
			minPixelsDim 1
		}
	}
}

ambient/underwater/blast/splash {
	shader ioqlZoneRipple
	size 0.8
	color 0.8 0.9 1
	alpha 0.6
	particle {
		life 1
		endSize 9
		endAlpha 0
		alphaCurve 0.7
		flat 1
		glow 0.7
		lit 0.8
		collide 0
		minPixels 0
	}
}

// Small fish in schools of three to eight, each school its own colours.
ambient/underwater/fish {
	shader ioqlZoneFish
	size 3.5 + 2.5*rand
	red 0.3 + 0.35*rand
	green 0.38 + 0.25*rand
	blue 0.32 + 0.3*rand
	alpha 1
	velocity0 16 + 14*rand
	particle {
		life 40 + 30*rand
		school 3 + 6*rand
		flee 120
		glow 0
		lit 1
		fadeIn 1.5
		fadeOut 2
		rate 0.0012
		minPixels 3
		minPixelsDim 0.5
	}
}

// Specks of silt floating in the water.
ambient/underwater/speck {
	size 0.3 + 0.4*rand
	color 0.65 0.75 0.55
	alpha 0.55
	particle {
		life 8 + 6*rand
		glow 0.3
		fadeIn 2
		fadeOut 2
		drift 2
		driftFreq 0.2 + 0.3*rand
		lit 1
		collide 2
		rate 0.03
		minPixels 1.2
		minPixelsDim 2
	}
}

// Glints that follow the jump: same path as a player, sped down by t0, so
// gravity scales by t0*t0 and they live a part of the flight.
ambient/jumppad {
	shader ioqlZoneSpark
	t0 0.15 + 0.35*rand
	size 1.6 + 1.4*rand
	color 0.6 0.85 1
	alpha 4
	velocity0 parentVelocity0*t0 + 10*crand
	velocity1 parentVelocity1*t0 + 10*crand
	velocity2 parentVelocity2*t0
	particle {
		life parentVelocity2/(800*t0)*(0.3 + 0.5*rand)
		endColor 0.2 0.45 1
		endAlpha 0
		alphaCurve 0.6
		gravity 800*t0*t0
		stretch 0.012
		glow 1
		twinkle 0.6
		twinkleFreq 9
		fadeIn 0.08
		rate 24
		minPixels 2.5
		minPixelsDim 0.5
	}
}

// A slow whirl of violet light around the teleporter.
ambient/teleporter {
	shader ioqlZoneSpark
	size 1.4 + 1.2*rand
	color 0.65 0.45 1
	alpha 2
	velocity2 6 + 22*rand
	particle {
		life 1.5 + 1.5*rand
		endColor 0.3 0.65 1
		endAlpha 0
		swirl 2.5 + 1.5*rand
		gravity -12
		drag 0.4
		glow 1
		fadeIn 0.3
		twinkle 0.8
		twinkleFreq 6
		rate 20
		minPixels 1.6
		minPixelsDim 0.5
	}
}

// Fewer, turning the other way, where players come out.
ambient/teleporter/exit {
	shader ioqlZoneSpark
	size 0.5 + 0.5*rand
	color 0.45 0.65 1
	alpha 1.1
	velocity2 4 + 12*rand
	particle {
		life 1 + rand
		endAlpha 0
		swirl -2 - rand
		gravity -8
		glow 1
		fadeIn 0.3
		rate 5
		minPixels 1.4
		minPixelsDim 0.5
	}
}

// Flies buzzing over pits and spikes: dark bodies, and wings that catch
// the light of the place and glint as they turn, which is what makes them
// out against a dark floor; kept a little bigger far away.
ambient/hurt {
	shader ioqlZoneFlyGlint
	size 0.6 + 0.3*rand
	color 0.3 0.28 0.24
	alpha 1
	velocity0 30*crand
	velocity1 30*crand
	velocity2 15*crand
	particle {
		life 3 + 4*rand
		glow 0
		fadeIn 0.4
		fadeOut 0.6
		turbulence 520
		turbulenceFreq 3 + 3*rand
		turbulenceZ 0.6
		drag 3
		spin 4*crand
		twinkle 0.8
		twinkleFreq 6 + 6*rand
		lit 1
		rate 1.5
		minPixels 2.5
		minPixelsDim 0.3
	}
}

// Over a dark pit the same flies are lost in the dark: here their wings
// catch what light there is and glint as they turn.
ambient/hurt/dark {
	shader ioqlZoneFlyGlint
	size 0.6 + 0.3*rand
	color 0.75 0.8 0.9
	alpha 1
	velocity0 30*crand
	velocity1 30*crand
	velocity2 15*crand
	particle {
		life 3 + 4*rand
		glow 0
		fadeIn 0.4
		fadeOut 0.6
		turbulence 520
		turbulenceFreq 3 + 3*rand
		turbulenceZ 0.6
		drag 3
		spin 4*crand
		twinkle 1
		twinkleFreq 6 + 6*rand
		lit 0.25
		rate 1.5
		minPixels 3
		minPixelsDim 0.3
	}
}

// Over a pit filled with fog, where flies would be lost: embers rising out
// of the glow, big and bright enough to show through it, born up through
// the fog and mostly around the camera.
ambient/hurt/fog {
	size 1.4 + 1.2*rand
	color 1 0.62 0.2
	alpha 4
	velocity0 10*crand
	velocity1 10*crand
	velocity2 20 + 30*rand
	particle {
		life 3 + 3*rand
		endColor 1 0.2 0.04
		endAlpha 0
		alphaCurve 0.6
		glow 1
		flicker 0.3
		flickerFreq 15
		gravity -10
		drag 0.8
		turbulence 50
		turbulenceFreq 2.5
		turbulenceZ 0.5
		stretch 0.015
		fadeIn 0.2
		rate 2
		minPixels 3.5
		minPixelsDim 0.3
	}
}

// Pollen and dust blown about in the open air.
ambient/outdoor/dust {
	shader ioqlAmbientMote
	size 0.4 + 0.6*rand
	color 1 0.95 0.85
	alpha 0.6
	particle {
		life 6 + 6*rand
		fadeIn 2
		fadeOut 2
		drift 3
		driftFreq 0.2 + 0.3*rand
		breeze 4
		twinkle 1
		twinkleFreq 1 + 2*rand
		lit 1
		rate 0.01
		minPixels 1.2
		minPixelsDim 2
	}
}

// Leaves fluttering down on the wind.
ambient/outdoor/leaf {
	shader ioqlZoneLeaf
	size 1.8 + 1.4*rand
	red 0.55 + 0.25*rand
	green 0.42 + 0.2*rand
	blue 0.14
	alpha 1
	velocity0 12*crand
	velocity1 12*crand
	velocity2 -8
	particle {
		life 8 + 6*rand
		glow 0
		fadeIn 1
		fadeOut 1.5
		gravity 6
		drag 0.6
		turbulence 25
		turbulenceFreq 0.8 + 0.6*rand
		turbulenceZ 0.5
		breeze 6
		spin 2.5*crand
		lit 1
		rate 0.012
		minPixels 1.5
		minPixelsDim 0.5
	}
}

// Thin haze drifting by.
ambient/outdoor/smoke {
	shader ioqlZoneWisp
	size 30 + 30*rand
	color 0.72 0.72 0.75
	alpha 0.05
	particle {
		life 10 + 8*rand
		endSize 70 + 40*rand
		glow 0
		fadeIn 3
		fadeOut 4
		breeze 8
		drift 3
		driftFreq 0.1
		lit 1
		collide 0
		rate 0.003
		minPixels 0
	}
}

// Under a hell or fire sky: glowing embers carried on the wind instead of
// pollen...
ambient/outdoor/hell/ember {
	size 0.5 + 0.5*rand
	color 1 0.5 0.12
	alpha 1.6
	velocity0 6*crand
	velocity1 6*crand
	velocity2 4 + 6*rand
	particle {
		life 4 + 4*rand
		endColor 0.7 0.12 0.02
		endAlpha 0
		alphaCurve 0.8
		glow 1
		fadeIn 0.6
		flicker 0.35
		flickerFreq 11
		gravity -2
		drag 0.5
		turbulence 30
		turbulenceFreq 1.5
		turbulenceZ 0.6
		breeze 6
		stretch 0.01
		rate 0.008
		minPixels 1.8
		minPixelsDim 0.5
	}
}

// ...flakes of ash drifting down instead of leaves...
ambient/outdoor/hell/ash {
	size 0.6 + 0.8*rand
	color 0.07 0.06 0.06
	alpha 0.9
	velocity0 8*crand
	velocity1 8*crand
	velocity2 -6
	particle {
		life 9 + 6*rand
		glow 0
		fadeIn 1
		fadeOut 1.5
		gravity 4
		drag 0.6
		turbulence 22
		turbulenceFreq 0.8 + 0.6*rand
		turbulenceZ 0.5
		breeze 6
		lit 0.6
		rate 0.016
		minPixels 1.5
		minPixelsDim 0.5
	}
}

// ...and a dark, reddish haze instead of the grey one.
ambient/outdoor/hell/smoke {
	shader ioqlZoneWisp
	size 30 + 30*rand
	color 0.4 0.24 0.18
	alpha 0.06
	particle {
		life 10 + 8*rand
		endSize 70 + 40*rand
		glow 0
		fadeIn 3
		fadeOut 4
		breeze 8
		drift 3
		driftFreq 0.1
		lit 1
		collide 0
		rate 0.003
		minPixels 0
	}
}
