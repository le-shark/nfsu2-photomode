#pragma once
// Composition's cars as real game Cars (user 2026-11-08: they must collide, drive and steer like real cars). Each is
// built mid-session with the game's own constructor, the way the race load builds racers (0x606480), kept out of the
// World car array and the driver list (no traffic, AI, HUD or results), with the constructor's empty driver (class 0,
// no AI). Parked (mode 0) it is kinematic until something hits it; the game's own hit notice then wakes it into full
// physics, as with traffic. Driven, our code holds its speed and steering angle through its controller each world
// update. Recipe and every address: docs/research/2026-11-08-composite-real-cars.md (workspace); the first car of the
// player's own model confirmed in game 2026-11-08.
#include <cstdint>
#include <string>

#include "follow.h"

namespace photomode::realcar {

// A parked real car of `ride` (a RideInfo whose model is in the car loader), drawn with its origin (Car+0x50) at `origin`
// facing headingDeg (0 = +x, towards +y; the ground snap sets height and tilt). Null with a reason when it cannot.
uint8_t* Create(const void* ride, int skin, const Vec3& origin, float headingDeg, std::string* why);
// Taken out of the world for good from Composition's side: hidden and deactivated, but never destroyed mid-race (the
// game's effects keep pointers to their Car); its model's loader handle is unloaded once the car no longer needs it
// (reused for another model, or destroyed with the world).
void Retire(uint8_t* car, int loaderHandle);
// False once the game destroyed it with its world, or after Retire.
bool Alive(const uint8_t* car);
// Called at the start of the World destructor (track unload), before the game destroys the cars.
void SetBeforeWorldDies(void (*fn)());
// Teleport, at rest, its movement mode kept: its drawn origin (Car+0x50) to `origin` facing headingDeg (the ground snap
// settles it).
void Place(uint8_t* car, const Vec3& origin, float headingDeg);
// Any car (the player's: test commands), with the game's teleport as it is: centre of gravity to `centre`, at rest.
void TeleportRaw(uint8_t* car, const Vec3& centre, float headingDeg);
// Teleport, at rest: turned to headingDeg about its own centre of gravity.
void Turn(uint8_t* car, float headingDeg);
void SetShown(uint8_t* car, bool shown);
// What its driver holds while the world runs: speed (0 = parked, brake held) and the front wheels' angle (+ = left).
// driftDeg (user 2026-11-22): the body's angle to its direction of travel (+ = nose left, 0 = no drift); with a speed
// the car slides straight at that angle, Steer only turns its front wheels (user 2026-11-22), and the rear tyres smoke
// (wheelbase in metres, for Steer's curve without Drift).
void SetDrive(uint8_t* car, float kmh, float steerDeg, float driftDeg, float wheelbase);
// The world is frozen (photo mode open): a drifting car whose smoke trail is not in the scene yet gets one, the game's
// own: its last ~4 s (the smoke's life) of tyre smoke replayed along its path and aged with the particle step, while
// every other smoke group in the scene is set aside so it stays as it is (user 2026-11-22). True when a trail was made.
// Live on the car's screen (user 2026-11-22: to see what the car's smoke is like while adjusting it): made 0.5 s after
// the last change of the car, or at once with now (a photo starts).
bool PreRoll(bool now = false);
// The world is about to run (Drive, an exposure with a shutter): every car with a speed starts at it, from where it is;
// a moving car set to speed 0 stops there at once.
void Kick();
// Its pose as the car pass draws it: Car+0x50 position, Car+0x90 rows (row 0 forward).
bool Pose(const uint8_t* car, Vec3* pos, Vec3 rows[3]);
float HeadingDeg(const uint8_t* car);
// The world-update hook (our cars' per-frame duties, which the World car array loop does for its own, and the drivers)
// and the World destructor hook (our blocks freed after the game destroys the cars). False when an entry is not the
// game's; Create then refuses.
bool Install();

}  // namespace photomode::realcar
