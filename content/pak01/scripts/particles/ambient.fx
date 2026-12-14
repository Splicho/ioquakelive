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
//     flake n        a flat flake turning in 3D instead of a sprite facing the
//                    camera, one of n shapes side by side in the shader's
//                    image (ioqlAmbientFlake has 8); tumble radians/s it turns
//                    about an axis that wanders; curl how far its halves bend
//     cool           seconds the colour and glow take to reach their end
//                    values (an ember that dies early), instead of the life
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

// Ash over lava (FX-18): small flakes of burnt paper, broken and ragged,
// thin and a little crumpled, that rise from the surface on the hot air,
// tumbling on every axis and carried by gusts and swirls (sideways drifts,
// brief drops). Almost entirely black: only a thin stretch of the torn edge
// still burns, and that ember dies early in the climb (cool); then they go
// on as black ash and fade. Mostly tiny, a few larger. Tiny bright sparks
// fly among them.
ambient/lava {
	shader ioqlAmbientFlake
	size 0.22 + 0.8*rand*rand*rand
	color 1 0.42 0.1
	alpha 0.95 + 0.05*rand
	velocity0 10*crand
	velocity1 10*crand
	velocity2 10 + 22*rand
	particle {
		life 3 + 3.5*rand
		endColor 0 0 0
		endAlpha 1
		glow 0
		endGlow 0
		cool 0.5 + 0.9*rand
		fadeIn 0.15
		fadeOut 1.2
		gravity -9
		drag 0.8
		turbulence 80
		turbulenceFreq 1.2 + 2.6*rand
		turbulenceZ 0.9
		drift 7
		driftFreq 0.25 + 0.5*rand
		tumble 2.5 + 6*rand
		flake 8
		curl 0.7
		minPixels 1.5
		minPixelsDim 0.5
		rate 2.5
	}
	// A tiny bright spark now and then.
	if rand < 0.3 {
		shader ioqlAmbientMote
		size 0.22 + 0.22*rand
		color 1 0.5 0.12
		alpha 1 + 0.8*rand
		velocity0 18*crand
		velocity1 18*crand
		velocity2 40 + 50*rand
		particle {
			life 0.6 + 1.2*rand
			endColor 1 0.25 0.03
			endAlpha 0
			alphaCurve 1.4
			fadeIn 0.05
			flicker 0.35
			flickerFreq 23
			gravity -20
			drag 0.7
			turbulence 70
			turbulenceFreq 3.3
			turbulenceZ 0.5
			stretch 0.025
			minPixels 1.6
			minPixelsDim 0.5
			rate 2.5
		}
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
