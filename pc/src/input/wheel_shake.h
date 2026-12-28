// What the Arcade1Up cabinet's wheel motor is asked for, 0 to 1 (main_android.cpp; the motor: WheelMotor.java). The
// arcade's motor pulled the wheel round; the cabinet's only buzzes, in four strengths and with no direction, and the
// games' force as it is would hold the buzz on through every bend. So, once a frame and in a race only:
//   - the force's sudden changes: its distance from its own running average (kerbs, slides, the tug of a knock),
//   - the hits the games themselves count (Telemetry): other cars, walls, trees, signs; landings, somersaults,
//   - a light buzz off the road and in a slide, for as long as it lasts.
// A jolt fades over some frames, or it would be over before the motor has heard of it.
#pragma once

#include "machine/telemetry.h"

#include <algorithm>
#include <cmath>
#include <cstring>

struct ShakeStrength
{
	float gain;     // times the force's changes
	float hit;      // a full hit; the lighter ones are parts of it
	float fade;     // what is left of a jolt a frame later
	float ground;   // what lasts: off the road, sliding, along a wall (0 = not felt)
	// the launcher's "rumble": off (or 0), weak, normal, strong; false = off
	static bool named(const char *name, ShakeStrength &s)
	{
		if (!std::strcmp(name, "off") || !std::strcmp(name, "0")) return false;
		if (!std::strcmp(name, "weak")) s = {1.0f, 0.6f, 0.90f, 0.0f};
		else if (!std::strcmp(name, "strong")) s = {2.5f, 1.0f, 0.94f, 0.45f};
		else s = {1.5f, 0.8f, 0.92f, 0.3f};
		return true;
	}
};

class WheelShake
{
public:
	// motor: the game's own force, a signed byte (-126..126); race: the player drives (not the attract mode, not a menu)
	float tick(const ShakeStrength &s, bool race, const Telemetry &t, int motor) { return tick(s, race, t, motor, motor); }
	// ...or the least and the most it was since the last frame
	float tick(const ShakeStrength &s, bool race, const Telemetry &t, int least, int most)
	{
		if (!race || !t.valid) { *this = WheelShake{}; return 0.0f; }
		const float low = float(std::clamp(least, -126, 126)) / 126.0f, high = float(std::clamp(most, -126, 126)) / 126.0f;
		if (!m_raced) { m_raced = true; m_steady = low; m_was = t; }
		const float force = high - m_steady > m_steady - low ? high : low;
		m_steady += (force - m_steady) / 4.0f;
		// (one hit after another, along a wall or against a car that stays there: only the first is a knock, the rest a light
		//  buzz for as long as it lasts, whatever force they throw the wheel about with)
		const bool again = m_since < 20;
		m_since++;
		m_jolt = std::max(m_jolt * s.fade, again ? 0.0f : std::clamp((std::fabs(force - m_steady) - kSpring) * s.gain, 0.0f, 1.0f));
		if (m_rub > 0) m_rub--;
		auto hit = [&](bool now, float part)
		{
			if (!now) return;
			if (again) m_rub = 12; else m_jolt = std::max(m_jolt, s.hit * part);
			m_since = 0;
		};
		hit(t.hits_hard != m_was.hits_hard || t.hits_wall != m_was.hits_wall, 1.0f);
		hit(t.car_hits != m_was.car_hits, 1.0f);
		hit(t.hits_object != m_was.hits_object || t.hits_animal != m_was.hits_animal, 0.7f);
		hit(t.hits_light != m_was.hits_light, 0.5f);
		hit(t.wreck != 0, 1.0f);
		if (t.game_force)
		{	// Off Road Challenge counts no hits, but keeps how hard the truck is thrown (below 1.5 in a drive) and its contact
			const float thrown = std::hypot(t.lat_acc, t.long_acc);
			hit(t.contact != 0 || thrown > 4.0f, std::clamp(thrown / 15.0f, 0.5f, 1.0f));
		}
		// a landing: the wheels back on the ground, the harder the longer the car flew
		if (t.air_front && t.air_rear) m_air++;
		else { if (m_air >= 6) hit(true, std::min(0.5f + float(m_air) / 60.0f, 1.0f)); m_air = 0; }
		m_was = t;
		// (its races are off the road from end to end: there, only the roughest ground)
		const bool off = t.game_force ? t.surf_amp > 0.2f : t.onroad != 0 && t.onroad != 0x300, moving = t.speed > 40.0f && !m_air;
		// what lasts is felt when it begins, then in short pulses: a buzz that goes on and on tells nothing, and tires
		const float lasting = m_rub || (moving && (off || t.skid > 0.5f)) ? s.ground : 0.0f;
		m_lasts = lasting > 0 ? m_lasts + 1 : 0;
		const bool felt = m_lasts < 30 || m_lasts % 50 < 10;
		return std::min(std::max(m_jolt, felt ? lasting : 0.0f), 1.0f);
	}

private:
	static constexpr float kSpring = 0.3f;   // as much is only the wheel's spring, following quick steering
	bool m_raced = false;
	float m_steady = 0, m_jolt = 0;
	int m_air = 0, m_since = 1000, m_rub = 0, m_lasts = 0;
	Telemetry m_was;
};
