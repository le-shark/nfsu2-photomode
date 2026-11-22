#pragma once
// Composite mode, feasibility build (user 2026-11-06, idea for 2.0): extra cars staged in the photo, each "driving" at
// a chosen speed and steering angle through the exposure. Research: docs/research/2026-11-06-composite-cars.md and
// 2026-11-06-composite-mycars.md (workspace).
//
// Two kinds of extra car:
// - Borrowed: one of the race's own racers or traffic cars. For the length of Render3D only, its draw fields are
//   written from our pose at the sample's time t along an arc, its wheels rebuilt with the game's builder, and
//   everything is put back (as WheelScope). It is no longer drawn where it really is.
// - Spawned: any car of the player's (My Cars, career, then the stock cars), loaded with the game's car loader into a
//   render-only car of our own (a FrontEndRenderingCar: a CarRenderInfo without a Car, as the garage platform), and
//   drawn by us in the race's car pass with the race's own argument list, at our pose, with wheel matrices we build
//   with the game's rotation helpers. No simulation, no AI, no collision. Composition then turns a placed one into a
//   real game Car (MakeReal below).
#include <cstdint>
#include <string>

#include "follow.h"

namespace photomode::composite {

enum class Kind { Borrowed, Spawned };

struct Spawn;  // composite.cpp: the ride, the loader handle, the FE car, the draw buffers

struct Car {
  Kind kind = Kind::Borrowed;
  // The pointer photo mode uses for it (Focus Target, orbit): the Car for a borrowed one; the FrontEndRenderingCar once
  // a spawned one has loaded (null until then).
  uint8_t* car = nullptr;
  Vec3 at;              // where it stands at t = 0 (the model origin's ground point)
  float headingDeg = 0; // 0 = +x, towards +y
  float speedKmh = 80;
  float steerDeg = 0;   // front wheels, + = left
  // Drift (user 2026-11-22): the body turned this far from its direction of travel, + = nose left; 0 = off. headingDeg
  // stays the body's heading, so the path runs straight along headingDeg - driftDeg; steerDeg then only turns the front
  // wheels (user 2026-11-22). Real cars only.
  float driftDeg = 0;
  float spin0[4] = {};  // the wheels' spin angles at t = 0 (radians)
  Spawn* spawn = nullptr;
  std::string name;     // a spawned car's model name
  bool ghost = false;   // drawn see-through (Composition's car being placed): its own pass after the car flush
};

// The world the list belongs to: a new race or free roam forgets it (spawned cars are torn down).
void SyncWorld();
// Per frame (main thread, before the frame renders): spawned cars' loads. Also tears everything down when the game
// leaves the race.
void Tick();
int Count();
const Car* Get(int i);
int Selected();               // -1 = none
Car* SelectedCar();
void Select(int i);
// Borrows the nearest unused racer, else traffic car (not the player), standing at `at` facing headingDeg. Null when
// every car is in use.
Car* Add(const Vec3& at, float headingDeg);
// A new car of the player's (the model list's entry `model`, wrapped) standing at `at`; loads in the next frames.
Car* AddSpawned(const Vec3& at, float headingDeg, int model);
const std::string& AddError();  // why the last AddSpawned returned null, for the toast
// The selected spawned car takes the next / previous model of the list (reloads).
void CycleModel(int dir);
int ModelCount();
std::string ModelName(int model);  // the model list's entry `model` (wrapped), e.g. "My Eclipse"
void RemoveSelected();
// Every spawned car (photo mode closing: they are drawn only while it is open, and never outlive the race).
void RemoveSpawned();
void Clear();
bool Contains(const uint8_t* car);
bool IsSpawned(const uint8_t* car);
// The drawn pose at time t (seconds since the shutter opened; 0 outside an exposure), for the camera, focus and tags.
bool PoseAt(const uint8_t* car, float t, CarPose* out);
// Composition (user 2026-11-08): a placed spawned car becomes a real game Car of its model (realcar.h), now or once the
// model has loaded; the stand-in is then only the see-through preview (ghost) while it is placed or moved. A new model
// rebuilds it where it stands. Its speed and steering (Car::speedKmh / steerDeg) are what its driver holds whenever the
// world runs.
void MakeReal(Car* c);
bool IsReal(const Car* c);
// The game Cars of Composition's real cars (alive ones), at most `max`.
int RealCars(uint8_t** out, int max);
// c->at / c->headingDeg from where the real car is now (it may have driven or been knocked away).
void SyncPose(Car* c);
// Keep Cars, photo mode closing: every real car shown and at rest where it is, with no speed to hold (user 2026-11-08:
// kept cars should stand still after leaving); reopening gives them their Speed back (Tick), the world runs them again
// on Drive or a photo.
void ParkAll();
// The real car to c->at / c->headingDeg, at rest (teleport).
void PlaceReal(Car* c);
// The real car turned by deltaDeg about its own centre, at rest; c->at / c->headingDeg follow.
void TurnReal(Car* c, float deltaDeg);
// A spawned car whose load has failed since the last call (each reported once), or -1: photo mode removes it with a
// toast (user 2026-11-12: Add Car said "placed" for a car that never loaded).
int TakeFailed();
// Status for the toast: "loading", "ready", "failed: ..."
std::string StateText(const Car& c);

// The car pass hook (spawned cars are drawn there); false when its entry bytes are not the game's. Creates hooks only
// (enabled with the others); the game's bytes are left alone until InstallPatches.
bool InstallDraw();
// The byte patches of the placing ghost and the Magazine Background mask (after the car flush 0x5CB3FD, the draws at
// 0x5CF7C3 / 0x5CF866). Called last, once photo mode is sure to run: a photo mode that disables itself leaves the game
// untouched (regression review 2026-11-10).
void InstallPatches();
// The exposure time the draw uses this frame, and whether photo mode is open in a race.
void SetDrawState(bool active, float t);
// The travel arrow (user 2026-11-22): the game's GPS arrow, half size and see-through, over car c pointing along its
// direction of travel (heading minus drift); null hides it. Photo mode sets it each frame only while it may show (a car's
// screen open, no photo or focus probe being rendered), so it never reaches a photo.
void SetArrow(const Car* c);
bool ArrowShown();

// Magazine Background (user 2026-11-08, racers and Composition's cars added 2026-11-09): while on, the player's car,
// every racer and every Composition real car the car pass drew (traffic not) is drawn once more right after the car
// flush, into the stencil only: kCarMaskBit set where it covers the screen, whatever stands in front of it, and
// cleared everywhere else (that bit only). The bit lasts to the end of Render3D (the game's 3D passes set no stencil
// state: verified-in-binary.md "Depth/stencil"). MaskReady: the pass after the car flush is installed.
// Not 0x80: NFSU2Daylight marks night neon with stencil bit 0x80 during the world flush (daylight layers.h kNeonStencil,
// effects.cpp MarkNeon) and, after Render3D, blooms every pixel with that bit (neonglow.cpp After3D: halo and white-hot
// core). [game] 2026-11-08 with 0x80 the car's tail lights became white glare blobs at night with Background on, and
// the stencil Clear the mask pass made wiped the neon marks.
constexpr unsigned kCarMaskBit = 0x40;
void SetMask(bool on);
void FreeMaskStates();  // its recorded state block: before a device reset and on exit
bool MaskReady();

// For the length of one Render3D call: every borrowed car drawn at time t. Put back on destruction.
class Scope {
 public:
  explicit Scope(bool active, float t);
  ~Scope();
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;
};

}  // namespace photomode::composite
