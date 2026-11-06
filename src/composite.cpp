// Composite mode, feasibility build (composite.h). Engine facts: docs/research/2026-11-06-composite-cars.md (workspace),
// each address re-read with tools/re/u2re.py where marked [checked].
#include "composite.h"

#include <cmath>
#include <cstring>
#include <vector>

#include "composite_math.h"
#include "u2sdk/game.h"
#include "u2sdk/log.h"

namespace photomode::composite {
namespace {
using namespace u2;

// Car fields the in-race car pass 0x6316D0 reads [checked]: draws only when byte +0x550 != 0 (0x631792); Render /
// RenderFast get the position &Car+0x50 and the body matrix &Car+0xD0 (0x63183B, 0x63184B; 0x63189F, 0x6318AF), and
// the wheels from copies of Car+0x130[4] (spin + steer) and +0x230[4] (steer) (0x5F6B9B..0x5F6BD1). The shadow reads
// the same +0x50 / +0xD0 (0x615583, 0x6155BB). Car+0xD0 is a copy of the rows Car+0x90 (0x592460 with ecx = Car+0x40,
// [checked]); photo mode's own readers use +0x90.
constexpr uintptr_t kPos = 0x50, kRows = 0x90, kDrawRows = 0xD0, kWheelMats = 0x130, kWheelMatsSize = 0x200,
                    kSpin = 0x340, kSteer = 0x40E, kActive = 0x550, kCri = 0x554, kSub = 0x40, kCpi = 0x20;
// Wheel builder: thiscall(CarState = Car+0x40), plain ret; builds all four wheels with 0x5921B0 (loop 0x5923E6..0x5923F2)
// from the spin angles Car+0x340[i] (radians x 65536 / 2 pi at 0x5921E1), the steer u16 Car+0x40E (front wheels only,
// 0x592303) and the ride heights Car+0x380[i] [checked]. Traffic uses it too (0x408C0F).
constexpr uintptr_t kBuildWheels = 0x5923E0;
// The car type's physics info [Car+0x20] (CPI): wheel i at +0x10 + 0x30i: x, y, z of its centre in car space, +0x10
// tyre radius (verified-in-binary.md "Car position and height over the road"; the teleport reads the radii at
// 0x5F5364..0x5F53AE [checked]). The model origin stands mean(r - z_w) above flat ground (0x5F4F65..0x5F4F90).
struct Wheels {
  float x[4], y[4], z[4], r[4];
  float originHeight = 0.2f, wheelbase = 2.6f;
};
bool ReadWheels(const uint8_t* car, Wheels* w) {
  auto cpi = *reinterpret_cast<const uint8_t* const*>(car + kCpi);
  if (!cpi) return false;
  float h = 0;
  for (int i = 0; i < 4; ++i) {
    auto p = reinterpret_cast<const float*>(cpi + 0x10 + 0x30 * i);
    w->x[i] = p[0], w->y[i] = p[1], w->z[i] = p[2], w->r[i] = p[4];
    if (!(w->r[i] > 0.15f && w->r[i] < 0.8f) || std::fabs(w->x[i]) > 4 || std::fabs(w->y[i]) > 2) return false;
    h += w->r[i] - w->z[i];
  }
  w->originHeight = h / 4;
  w->wheelbase = (w->x[0] + w->x[1] - w->x[2] - w->x[3]) / 2;
  return w->wheelbase > 1 && w->wheelbase < 5;
}

struct State {
  uint8_t* world = nullptr;
  std::vector<Car> cars;
  int selected = -1;
};
State s;

constexpr float kKmh = 1 / 3.6f;

// The ground height under (x, y): a ray straight down from 4 m above the reference height (the static world's
// collision polygons, u2::WorldRayHit; only streamed sections are seen). False on a miss.
bool GroundZ(float x, float y, float zRef, float* z) {
  constexpr float kAbove = 4, kLen = 14;
  float d;
  if (!WorldRayHit({x, y, zRef + kAbove}, {0, 0, -1}, kLen, &d)) return false;
  *z = zRef + kAbove - d;
  return true;
}

// The pose at time t: the arc on the level, then each wheel's ground point, the plane through them, the origin over it.
struct Pose {
  Vec3 pos, rows[3];
  float steerRad = 0, travel = 0;  // metres driven since t = 0 (the wheels' spin)
};
bool Compute(const Car& c, float t, Pose* out) {
  Wheels w;
  if (!ReadWheels(c.car, &w)) return false;
  const float v = c.speedKmh * kKmh, delta = c.steerDeg * kDegToRad;
  const float wRate = YawRate(v, delta, w.wheelbase);
  Vec3 p;
  float yaw;
  Arc(c.at, c.headingDeg * kDegToRad, v, wRate, t, &p, &yaw);
  const Vec3 fh{std::cos(yaw), std::sin(yaw), 0}, lh{-std::sin(yaw), std::cos(yaw), 0};
  float gz[4];
  int hits = 0;
  for (int i = 0; i < 4; ++i) {
    const Vec3 q = p + fh * w.x[i] + lh * w.y[i];
    if (GroundZ(q.x, q.y, c.at.z, &gz[i])) ++hits;
    else gz[i] = c.at.z;
  }
  float z0 = c.at.z, a = 0, b = 0;
  if (hits == 4) FitPlane(w.x, w.y, gz, &z0, &a, &b);
  else if (float g; GroundZ(p.x, p.y, c.at.z, &g)) z0 = g;  // level on the one point we have
  Rows(yaw, a, b, out->rows);
  out->pos = Vec3{p.x, p.y, z0} + out->rows[2] * w.originHeight;
  out->steerRad = delta;
  out->travel = v * t;
  return true;
}

void Forget() {
  s.cars.clear();
  s.selected = -1;
}
}  // namespace

void SyncWorld() {
  auto w = Var<uint8_t*>(addr::pWorld);
  if (w != s.world) {
    if (!s.cars.empty()) U2LOG("composite: new world, %zu staged cars forgotten", s.cars.size());
    Forget();
    s.world = w;
  }
}

int Count() { return static_cast<int>(s.cars.size()); }
const Car* Get(int i) { return i >= 0 && i < Count() ? &s.cars[i] : nullptr; }
int Selected() { return s.selected; }
Car* SelectedCar() { return s.selected >= 0 && s.selected < Count() ? &s.cars[s.selected] : nullptr; }
void Select(int i) { s.selected = Count() ? ((i % Count()) + Count()) % Count() : -1; }
void Clear() { Forget(); }

bool Contains(const uint8_t* car) {
  for (const Car& c : s.cars)
    if (c.car == car) return true;
  return false;
}

Car* Add(const Vec3& at, float headingDeg) {
  SyncWorld();
  // Racers first (they also get a road reflection: 0x631250 draws racers only), then traffic; the nearest to `at`.
  RacerCar racers[kMaxCars];
  const int nr = RacerCars(racers, kMaxCars);
  uint8_t* cars[kMaxCars];
  const int n = ActiveCars(cars, kMaxCars);
  uint8_t* player = PlayerCar();
  uint8_t* best = nullptr;
  float bestD = 0;
  bool bestRacer = false;
  for (int i = 0; i < n; ++i) {
    uint8_t* c = cars[i];
    if (c == player || Contains(c) || !*reinterpret_cast<uint8_t**>(c + kCri) || !c[kActive]) continue;
    Wheels w;
    if (!ReadWheels(c, &w)) continue;
    bool racer = false;
    for (int k = 0; k < nr; ++k) racer |= racers[k].car == c;
    const Vec3 d = CarPosition(c) - at;
    const float dist = Dot(d, d);
    if (!best || (racer && !bestRacer) || (racer == bestRacer && dist < bestD)) best = c, bestD = dist, bestRacer = racer;
  }
  if (!best) return nullptr;
  Car c;
  c.car = best;
  c.at = at;
  c.headingDeg = WrapDeg(headingDeg);
  std::memcpy(c.spin0, best + kSpin, sizeof c.spin0);
  s.cars.push_back(c);
  s.selected = Count() - 1;
  U2LOG("composite: car %d = %p (%s, mode %d) at (%.1f %.1f %.1f) heading %.0f", s.selected + 1, best,
        bestRacer ? "racer" : "traffic", *reinterpret_cast<int*>(best + 0x28), at.x, at.y, at.z, c.headingDeg);
  return &s.cars.back();
}

void RemoveSelected() {
  if (!SelectedCar()) return;
  s.cars.erase(s.cars.begin() + s.selected);
  if (s.selected >= Count()) s.selected = Count() - 1;
}

bool PoseAt(const uint8_t* car, float t, CarPose* out) {
  for (const Car& c : s.cars) {
    if (c.car != car) continue;
    Pose p;
    if (!Compute(c, t, &p)) return false;
    out->pos = p.pos;
    for (int r = 0; r < 3; ++r) out->axis[r] = p.rows[r];
    CarLocalBox(c.car, &out->boxMin, &out->boxMax);
    return true;
  }
  return false;
}

namespace {
struct SavedCar {
  uint8_t* car;
  uint8_t pos[16], rows[0x40], drawRows[0x40], wheels[kWheelMatsSize], spin[16];
  uint16_t steer;
  uint8_t active;
};
SavedCar g_saved[kMaxCars];
int g_nSaved = 0;
bool g_loggedRow3 = false;

void WriteRows(uint8_t* at, const Vec3 rows[3]) {
  auto m = reinterpret_cast<float*>(at);
  for (int r = 0; r < 3; ++r) m[r * 4] = rows[r].x, m[r * 4 + 1] = rows[r].y, m[r * 4 + 2] = rows[r].z;  // w kept
}
}  // namespace

Scope::Scope(bool active, float t) {
  g_nSaved = 0;
  if (!active || s.cars.empty() || Var<uint8_t*>(addr::pWorld) != s.world) return;
  using BuildFn = void(__fastcall*)(void*, void*);
  for (const Car& c : s.cars) {
    if (g_nSaved == kMaxCars) break;
    Pose p;
    if (!Compute(c, t, &p)) continue;
    uint8_t* car = c.car;
    SavedCar& sv = g_saved[g_nSaved++];
    sv.car = car;
    std::memcpy(sv.pos, car + kPos, sizeof sv.pos);
    std::memcpy(sv.rows, car + kRows, sizeof sv.rows);
    std::memcpy(sv.drawRows, car + kDrawRows, sizeof sv.drawRows);
    std::memcpy(sv.wheels, car + kWheelMats, sizeof sv.wheels);
    std::memcpy(sv.spin, car + kSpin, sizeof sv.spin);
    sv.steer = *reinterpret_cast<uint16_t*>(car + kSteer);
    sv.active = car[kActive];
    if (!g_loggedRow3) {  // what row 3 of the body matrix holds (not written by us): for the research doc
      g_loggedRow3 = true;
      auto m = reinterpret_cast<const float*>(car + kDrawRows);
      U2LOG("composite: body matrix row 3 = (%.2f %.2f %.2f %.2f), car at (%.2f %.2f %.2f)", m[12], m[13], m[14], m[15],
            reinterpret_cast<float*>(car + kPos)[0], reinterpret_cast<float*>(car + kPos)[1],
            reinterpret_cast<float*>(car + kPos)[2]);
    }
    auto pos = reinterpret_cast<float*>(car + kPos);
    pos[0] = p.pos.x, pos[1] = p.pos.y, pos[2] = p.pos.z;
    WriteRows(car + kRows, p.rows);
    WriteRows(car + kDrawRows, p.rows);
    Wheels w;
    ReadWheels(car, &w);
    auto spin = reinterpret_cast<float*>(car + kSpin);
    for (int i = 0; i < 4; ++i) spin[i] = std::fmod(c.spin0[i] + p.travel / w.r[i], 2 * kPi);
    const int steer = static_cast<int>(std::lround(p.steerRad * 65536 / (2 * kPi)));
    *reinterpret_cast<uint16_t*>(car + kSteer) = static_cast<uint16_t>(steer & 0xFFFF);
    reinterpret_cast<BuildFn>(kBuildWheels)(car + kSub, nullptr);
    car[kActive] = 1;  // a traffic car recycled during the exposure (Deactivate 0x5F6E20 writes 0) still draws
  }
}

Scope::~Scope() {
  for (int i = g_nSaved - 1; i >= 0; --i) {
    SavedCar& sv = g_saved[i];
    uint8_t* car = sv.car;
    std::memcpy(car + kPos, sv.pos, sizeof sv.pos);
    std::memcpy(car + kRows, sv.rows, sizeof sv.rows);
    std::memcpy(car + kDrawRows, sv.drawRows, sizeof sv.drawRows);
    std::memcpy(car + kWheelMats, sv.wheels, sizeof sv.wheels);
    std::memcpy(car + kSpin, sv.spin, sizeof sv.spin);
    *reinterpret_cast<uint16_t*>(car + kSteer) = sv.steer;
    car[kActive] = sv.active;
  }
  g_nSaved = 0;
}

}  // namespace photomode::composite
