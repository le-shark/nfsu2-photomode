#pragma once
// Composition, real-car spike (user 2026-11-08: spawned cars should collide like real cars). A real game Car built
// mid-session with the game's own constructor, the way the race load builds racers (0x606480), kept out of the World
// car array and the driver list (no traffic, AI, HUD or results), with the constructor's empty driver (class 0, no AI).
// Parked in mode 0 it is kinematic until something hits it; the game's own hit notice then wakes it into full physics,
// as with traffic. Recipe and every address: docs/research/2026-11-08-composite-real-cars.md (workspace).
#include <string>

#include "follow.h"

namespace photomode::realcar {

// A real car of the player's own model (already loaded), parked at `at` facing headingDeg (0 = +x, towards +y).
// False with a reason when it cannot (not in a race, no player car).
bool Add(const Vec3& at, float headingDeg, std::string* why);
void RemoveLast();
void RemoveAll();
int Count();
// The world-update hook (our cars' per-frame duties, which the World car array loop does for its own) and the World
// destructor hook (our blocks freed after the game destroys the cars). False when an entry is not the game's.
bool Install();

}  // namespace photomode::realcar
