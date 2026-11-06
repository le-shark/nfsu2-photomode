#pragma once
// Composite mode, feasibility build (user 2026-11-06, idea for 2.0): extra cars staged in the photo, each "driving" at
// a chosen speed and steering angle through the exposure. Research: docs/research/2026-11-06-composite-cars.md (workspace).
//
// The game creates every Car at world start (0x6065B0, only caller 0x60A774), so the extra cars are the race's own
// racers and traffic, borrowed: for the length of Render3D only, the draw fields of each borrowed car are written from
// our pose at the sample's time t along an arc, its wheels rebuilt with the game's builder, and everything is put back
// (as WheelScope). The simulation never sees our pose. The borrowed car is no longer drawn where it really is.
#include <cstdint>

#include "follow.h"

namespace photomode::composite {

struct Car {
  uint8_t* car = nullptr;
  Vec3 at;              // where it stands at t = 0 (the model origin's ground point)
  float headingDeg = 0; // 0 = +x, towards +y
  float speedKmh = 80;
  float steerDeg = 0;   // front wheels, + = left
  float spin0[4] = {};  // the wheels' spin angles when borrowed (Car+0x340, radians)
};

// The world the list belongs to: a new race or free roam forgets it.
void SyncWorld();
int Count();
const Car* Get(int i);
int Selected();               // -1 = none
Car* SelectedCar();
void Select(int i);
// Borrows the nearest unused racer, else traffic car (not the player), standing at `at` facing headingDeg. Null when
// every car is in use.
Car* Add(const Vec3& at, float headingDeg);
void RemoveSelected();
void Clear();
bool Contains(const uint8_t* car);
// The drawn pose at time t (seconds since the shutter opened; 0 outside an exposure), for the camera, focus and tags.
bool PoseAt(const uint8_t* car, float t, CarPose* out);

// For the length of one Render3D call: every staged car drawn at time t. Put back on destruction.
class Scope {
 public:
  explicit Scope(bool active, float t);
  ~Scope();
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;
};

}  // namespace photomode::composite
