// Ambient particles (cg_ambientParticles 1, or 2 for demo playback only).
//
// Every .fx file in scripts/particles is read in alphabetical order, then
// scripts/particles/maps/<map>.fx; a block in a later file replaces the block
// of the same name. Edit a copy in your home baseq3 and run particlesReload
// to see the change; particlesList shows what was loaded.
//
// These are ordinary WolfcamQL/q3mme .fx scripts. Each hook runs once when a
// particle is born, with origin set to where it is born and dir to the
// surface normal (straight up for dust), and ends with `particle`:
//
//   shader, color (r g b), alpha, size, velocity   the particle at birth
//   particle {
//     life           seconds
//     endColor r g b colour at death (endRed/endGreen/endBlue take maths)
//     endAlpha       alpha at death; alphaCurve n eases it as 1-(1-t)^n
//     endSize        size at death
//     glow, endGlow  1 adds light, 0 covers what is behind (ash, soot);
//                    needs the default premultiplied shader ioqlAmbientParticle
//     fadeIn, fadeOut  seconds at each end
//     gravity        units/s^2 down (negative rises); drag in 1/s
//     turbulence     erratic push in units/s^2, turbulenceFreq how fast it
//                    changes, turbulenceZ how much of it is vertical
//     drift          slow wobble of the position in units/s, driftFreq;
//                    breeze 0..1 joins the air that moves all dust
//     flicker, flickerFreq   brightness flicker, 0..1
//     twinkle, twinkleFreq   brief glints
//     stretch        smear along the motion, seconds of travel
//     minPixels      far particles stay this wide, dimmed by grow^minPixelsDim
//     rate           lava and flames: particles/s from a 64x64 patch
//     collide        0 lets it fly through walls and water
//     flat           1 lies flat on the water instead of facing the camera
//     school, flee   fish only (zones.fx): how many are born together, and
//                    how near a player or the camera scares them
//   }
//
// Hooks:
//   ambient/dust              motes floating around the camera; they take
//                             their light from the map, color only tints it
//   ambient/lava              born on top of lava
//   ambient/flame             born on flame shaders (torches, braziers)
//   ambient/surface/<shader>  replaces lava/flame for that shader, or makes
//                             any shader emit; an empty block turns it off
//
// cg_ambientParticleDensity, cg_ambientParticleSize and
// cg_ambientParticleBrightness scale everything on top.

// Dust that catches the light.
ambient/dust {
	shader ioqlAmbientMote
	size 0.45 + 0.9*rand*rand
	alpha 0.7
	color 1 1 1
	if inwater {
		color 0.6 0.9 1
	}
	velocity2 -0.5
	particle {
		life 6 + 10*rand
		fadeIn 1.5
		fadeOut 1.5
		drift 3
		driftFreq 0.15 + 0.35*rand
		breeze 1
		twinkle 1.1
		twinkleFreq 0.6 + 2.2*rand
		minPixels 1.4
		minPixelsDim 2
	}
}

// Ash over lava: small orange embers that rise erratically, cool and go
// out as dark flakes.
ambient/lava {
	size 0.6 + 0.6*rand
	color 1 0.42 0.08
	alpha 1.3 + 0.4*rand
	velocity0 12*crand
	velocity1 12*crand
	velocity2 12 + 24*rand
	particle {
		life 2.5 + 3*rand
		endColor 0 0 0
		endAlpha 1
		endSize 1.1
		glow 1
		endGlow 0
		fadeIn 0.15
		fadeOut 0.8
		flicker 0.25
		flickerFreq 17
		gravity -5
		drag 0.9
		turbulence 60
		turbulenceFreq 3.1
		turbulenceZ 0.6
		stretch 0.015
		minPixels 2
		minPixelsDim 0.5
		rate 1.5
	}
}

// Sparks from flames: they rise, wander and cool from yellow to deep red.
ambient/flame {
	shader ioqlAmbientMote
	size 0.9 + 1.1*rand
	color 1 0.85 0.45
	alpha 2.5*(0.75 + 0.25*rand)
	velocity0 14*crand
	velocity1 14*crand
	velocity2 30 + 45*rand
	particle {
		life 0.7 + 1.4*rand
		endColor 1 0.25 0.03
		endAlpha 0
		alphaCurve 1.3
		fadeIn 0.12
		flicker 0.3
		flickerFreq 23
		gravity -16
		drag 0.8
		turbulence 40
		turbulenceFreq 2.3
		stretch 0.03
		minPixels 2.5
		minPixelsDim 0.5
		rate 10
	}
}
