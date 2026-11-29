// Composition's real cars (realcar.h). Every address: docs/research/2026-11-08-composite-real-cars.md (workspace); the
// ones marked [checked] were re-read with tools/re/u2re.py for this file.
#include "realcar.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>

#include "skinslots.h"
#include <vector>

#include "u2sdk/game.h"
#include "u2sdk/hook.h"
#include "u2sdk/log.h"

namespace photomode::realcar {
namespace {
using namespace u2;

template <typename F>
F Fn(uintptr_t a) { return reinterpret_cast<F>(a); }
template <typename T>
T& At(uint8_t* p, size_t off) { return *reinterpret_cast<T*>(p + off); }
template <typename T>
const T& At(const uint8_t* p, size_t off) { return *reinterpret_cast<const T*>(p + off); }

auto GameMalloc = Fn<void*(__cdecl*)(size_t)>(0x575620);  // ExOpts InGameFunctions.h:11
auto GameFree = Fn<void(__cdecl*)(void*)>(0x575630);
// DriverInfo ctor thiscall(number, type, ride*, name, a, b) ret 0x18; the traffic adder passes (0x32 + i, 3, ride,
// 0x783FE5, -1, 0) (0x4FEA7E..0x4FEA92); it copies the ride into +0x10 (0x413440 at 0x637449); the sub-object dtor is
// the stub 0x4022C0 (0x4FEAC3), so a plain free ends it [checked].
auto DriverInfo_ctor = Fn<void(__fastcall*)(void*, void*, int, int, const void*, const char*, int, int)>(0x6373E0);
// Car ctor thiscall(DriverInfo*, pos*, heading u16, float routeDist) ret 0x10 (0x604260..0x604738); pos -> Car+0x60;
// routeDist < 0 takes the route position from pos alone (0x5DA3D0; >= 0 goes to 0x5DA410, 0x604395..0x6043BF); its
// SetRide (0x6046AA) prepares the ride itself [checked].
auto Car_ctor = Fn<void(__fastcall*)(void*, void*, void*, const void*, int, float)>(0x604260);
auto Car_dtor = Fn<void(__fastcall*)(void*, void*)>(0x5F44D0);              // plain ret (World dtor 0x5FF732) [checked]
auto SetMovementMode = Fn<void(__fastcall*)(void*, void*, int)>(0x5F46A0);  // ret 4 (0x606571..0x606573) [checked]
// The car's track section: 0x5F6CD0 writes byte Car+0x5C0 (0x5F6CEB..0x5F6D00) [checked]; only the world update calls it,
// so a car built in the frozen photo-mode world has none until the world runs ([game] 2026-11-08: "not started (no track
// section loaded under it)" at the first exposure, section 1 one update later). Called at once after the ctor and
// before a start.
auto CarSection = Fn<void(__fastcall*)(void*, void*)>(0x5F6CD0);            // plain ret (0x609FF3) [checked]
auto CarCollider = Fn<void(__fastcall*)(void*, void*, float)>(0x5FBBE0);    // ret 4 (0x60A011..0x60A017) [checked]
// Teleport thiscall(pos*, speed, heading u16) ret 0xC: saves the mode, SetMovementMode(0), pos -> Car+0x60, heading ->
// Car+0x40C, steer Car+0x40E = 0, speed -> Car+0x42C, then the old mode again with a new mover (0x5F52C0..0x5F532B)
// [checked].
auto Teleport = Fn<void(__fastcall*)(void*, void*, const void*, float, int)>(0x5F52C0);
// Deactivate 0x5F6E20 thiscall, plain ret: Car+0x550 = 0, collision body off (0x5930F0: body+0x17 += 1), mode 0,
// Car+0x60 to the park point [0x8025B0], driver class 0; the race load uses it on the free-roam encounter racers it
// parks (0x606560) [checked 0x5F6E20..0x5F6E65]. Its counterpart Activate 0x5F6D50 sets Car+0x550 = 1 and the body on
// with 0x593100(1) (body+0x17 = 0, ret 4) but also installs the AI class of the DriverInfo type (0x5F6D9E..0x5F6DB8), so
// we revive by hand [checked].
auto Deactivate = Fn<void(__fastcall*)(void*, void*)>(0x5F6E20);
auto BodyOn = Fn<void(__fastcall*)(void*, void*, int)>(0x593100);
// Car::SetRide 0x601110 thiscall(ride*) ret 4 (0x6012AD): copies the ride into DriverInfo+0x10, new CPI, collision
// body, CarRenderInfo (old one deleted) and mover; the game re-models its traffic with it at load (0x4200AB) [checked].
auto SetRide = Fn<void(__fastcall*)(void*, void*, const void*)>(0x601110);
// The car loader's unload by handle (composite.cpp: 0x63AE00, ret 4), the loader 0x8A3288.
auto Loader_Unload = Fn<void(__fastcall*)(void*, void*, int)>(0x63AE00);
void* const kLoader = reinterpret_cast<void*>(0x8A3288);
// Front-wheel matrices from Car+0x40E (photo mode's Wheel Angle: 0x5921B0 thiscall(Car+0x40; wheel) ret 4, [game]
// 2026-11-01).
auto BuildWheel = Fn<void(__fastcall*)(void*, void*, int)>(0x5921B0);
constexpr size_t kSteerAngle = 0x40E;

constexpr size_t kDriverInfoSize = 0x940, kCarSize = 0x9E0;
// Car fields: +0x00 / +0x04 World render list links, +0x08 word mirror-table index, +0x14 DriverInfo, +0x28 movement
// mode, +0x30 controller, +0x3C collision body, +0x50 position, +0x60 centre of gravity, +0x90 rows, +0x40C heading u16,
// +0x42C speed m/s, +0x468 catch-up scale, +0x550 drawn, +0x5C0 track section, +0x968 audio, +0x96C AI reset request
// (research sections 1.3, 1.4, 5; teleport above).
constexpr size_t kIndex = 0x08, kDriver = 0x14, kMode = 0x28, kCtrl = 0x30, kBody = 0x3C, kPos = 0x50, kCentre = 0x60,
                 kRows = 0x90, kHeading = 0x40C, kSpeed = 0x42C, kCatchUp = 0x468, kDrawn = 0x550, kSection = 0x5C0,
                 kAudio = 0x968, kReset = 0x96C;
// Controller pedals, read by the mode-3 mover update 0x5AAD90 (research 2026-10-18-mode3-dynamics.md, [checked] there):
// steer word +0x1E0 (the AI writes degrees x 65536 / 360: fmul 65536.0 [0x784238], then / 360, 0x42201C..0x422050
// [checked]); gas float +0x20C, handbrake +0x210, brake +0x214 (setters 0x5EB910 / 0x5EB900 / 0x5EB8F0 [checked]); gear
// request int +0x1E4 (-1 automatic, 1 neutral: the base controller ctor's value; 0x422049 [checked]). Sign: the mode-3
// tyres add the word to the car's heading bATan(forward) for the front wheels (0x5A3A1F..0x5A3A5A, 2 pi / 65536
// [0x784240]) [checked], and headings grow towards +y (ctor heading [game] 2026-11-08), so + = left.
constexpr size_t kSteerWord = 0x1E0, kGear = 0x1E4, kGas = 0x20C, kHandbrake = 0x210, kBrake = 0x214;
// The audio-on flag the ctor tests before it makes the car's sound object (0x604704..0x604713) [checked].
constexpr uintptr_t kAudioOn = 0x7FAAA8;
constexpr int kModeParked = 0, kModePhysics = 3;  // mode 3: the racers' physics (research section 5)
constexpr int kSlots = 8;                         // Composition places 7 at most

struct RealCar {
  uint8_t* car = nullptr;
  uint8_t* driver = nullptr;
  int slot = 0;
  float cg[3] = {};  // the model's centre of gravity offset, as the ground snap subtracts it (MeasureCg)
  float kmh = 0, steerDeg = 0;
  bool drove = false;  // held a speed since it was placed: brakes to a stop at speed 0
  // Removed from Composition but never destroyed mid-race (Retire): effects keep pointers to their Car (skid marks,
  // tyre smoke: [game] 2026-11-08 two crashes reading a freed car's Car+0x5B4), so it stays allocated and deactivated
  // until the next Create takes it (SetRide) or the World dtor destroys it. heldHandle: its model's loader handle,
  // unloaded once its CarRenderInfo is gone.
  bool retired = false;
  int heldHandle = 0;
  int mode = -1, drawn = -1, section = -1, reset = -1;  // last logged
  DWORD lastSpeedLog = 0;
  // Drift (user 2026-11-22): the body this far from the direction of travel (+ = nose left), held by HoldDrift while
  // the world runs; wheelbase for the path's curve (Steer). driftBroken: a hit knocked it off its line, so the car is
  // left to its own physics until the next start. trailMade: its smoke trail exists in the frozen scene (PreRoll).
  float driftDeg = 0, wheelbase = 2.6f;
  bool holding = false, driftBroken = false, trailMade = false;
  DWORD changedAt = 0;  // the last change of its pose or settings: the trail waits 0.5 s after it (PreRoll)
  float setVel[3] = {};
  int holdCount = 0;
  float fxCarry = 0;  // world time since its last tyre-effect pass (Effects at the game's frame rate)
  DWORD lastDriftLog = 0;
};
std::vector<RealCar> g_cars;
uint8_t* g_world = nullptr;
bool g_installed = false;  // both hooks: without them a car of ours would never be updated or cleaned up
void (*g_beforeWorldDies)() = nullptr;

uint8_t* World() { return Var<uint8_t*>(addr::pWorld); }
float RowsHeadingDeg(const uint8_t* car);  // below
float WrapDegF(float d);

// ---- Drift (research docs/research/2026-11-22-composition-drift.md, workspace) ------------------------------------------
// The mode-3 mover is Car+0x34 (0x5F485B); its rigid body RB = [mover+0x20] (post step 0x5A2C36). RB +0x20 position,
// +0x30 rows (a 4x4 copied by 0x4012B0), +0x70 / +0x80 linear / angular momentum (the integrated state), +0xA0 velocity,
// +0xC0 angular velocity. RigidBody::SetState 0x59B9B0 thiscall(pos*, rows*, vel*, angvel*, 0) ret 0x14 writes all of it
// (0x59B9B0..0x59BA0C) [checked]; the game's own callers are the mode-3 init 0x5A2AC7 and 0x5A468D / 0x5A48C0 / 0x5ADC53.
// The post step copies RB to the Car each step: velocity Car+0x70, angular velocity Car+0x110, heading Car+0x40C
// (0x5A2C36..0x5A2D33) [checked]. Left alone a set slip dies in about 0.25 s (mode-3 tyres, 4 g per wheel), so a drift is
// held by setting the state before every world update: our world-update hook runs at 0x60A032, before the bodies step
// 0x60A05B, so the tyres' first sub-step sees it.
// (SetState is not used: HoldDrift below says why.)
// The per-car tyre-effect pass 0x5F5730 thiscall(float dist) ret 4 (skid smoke, tyre spew, drive-over...): its only
// caller is DoTimestep's loop over the World car array (0x60A1F5), gated by dist < 150, DriverInfo+4 != 3, Car+0x998 ==
// 0, Car+0x550 != 0, Car+0x5CC != 0 [checked]. Our cars are not in that array, so the game never smoked them (tester
// 2026-11-15: "no smoke or wheelspin"); we run it for them after the world update.
auto TyreEffects = Fn<void(__fastcall*)(void*, void*, float)>(0x5F5730);
// Skid smoke per wheel i (0x5F57C0..0x5F598E) [checked]: on the ground (byte Car+0x390+i), slip s = |Car+0x3B4+8i| (two
// floats, longitudinal and lateral, from the mode-3 tyres) above the surface's minimum (TerrainTypeInfo 0x800EE0 +
// surface Car+0x394+4i x 0x98, min +0x60, max +0x64; road 5..40 m/s), intensity (s - min) / (max - min) times a ramp on
// the wheel's skid timer Car+0x99C+4i (< 0.15 s nothing, < 0.7 s 0.25, < 2 s 0.5, < 4 s 0.75, then 1), emitted as effect
// 3 on wheel position 5 + i. Rear wheels are 2 and 3 (tyre spew skips positions 5 and 6, 0x5F5A01..0x5F5A15).
constexpr size_t kMover = 0x34, kVelocity = 0x70, kGround = 0x390, kSurface = 0x394, kSlip = 0x3B4, kSkidTimer = 0x99C,
                 kCri = 0x554, kEffectsOff = 0x998, kEffectsOn = 0x5CC;
constexpr uintptr_t kTerrainTable = 0x800EE0;
constexpr int kTerrainStride = 0x98, kRoad = 1;
// CarRenderInfo::TriggerEffect 0x615CC0 thiscall(effect, power, terrain u16, position, pos*, matrix*, vel*) ret 0x1C
// (Unlimiter InGameFunctions.h:270); Car::TriggerEffect calls it at 0x61FB92 with Car+0x60 / Car+0x90 for wheel effects
// (0x61FB62) [checked]; the matrix's translation row is replaced by pos (0x615D32..0x615D67) [checked]. Unlimiter moves
// that call to its own wrapper (custom tyre smoke per car, UnlimiterStuff.h:638), so we call whatever 0x61FB92 calls.
using TriggerFn = void(__fastcall*)(void*, void*, int, float, int, int, const float*, const float*, const float*);
// The particle manager 0x8357E0 and its step 0x492E10 thiscall(dt) (DoTimestep 0x60A17C..0x60A181) [checked]; the garage
// calls the step on its own (0x4D8A3C), and particle ages are whole 1/1024 s ticks (verified-in-binary.md).
auto ParticleStep = Fn<void(__fastcall*)(void*, void*, float)>(0x492E10);
void* const kParticles = reinterpret_cast<void*>(0x8357E0);
// Emulated rear wheelspin for the smoke (m/s of tread over the road). A drift's smoke comes from the spinning rear tyres;
// the mode-3 tyres only see the sideways slide (v sin(drift), 7 m/s at 50 km/h and 30 deg: almost no smoke). In
// The game drops one particle per call whatever the power in (0, 1) (verified-in-binary.md "Tyre smoke, end to end"), so
// the amount of smoke is on / off by the road's 5 m/s threshold; any drift smokes ([game] 2026-11-22, user: "no smoke on
// 5 deg" with 0.8 m/s per degree).
float DriftSpin(float driftDeg) { return 6.f + 0.8f * std::fabs(driftDeg); }
// How long a drifting car has been sliding when it is shown (user 2026-11-22: "our code emulates only a car that is in
// perpetual drift for 4 seconds, not one that maybe has just started drifting"; chose a fixed 1 s, no row).
constexpr float kDriftSeconds = 1.f;
// The game's smoke ramp on a wheel's skid time (0x5F58A8..0x5F5904): nothing under 0.15 s, then a growing share.
float SkidRamp(float t) { return t < 0.15f ? 0.f : t < 0.7f ? 0.25f : t < 2.f ? 0.5f : t < 4.f ? 0.75f : 1.f; }

uint8_t* Rb(const uint8_t* car) {
  uint8_t* mover = At<uint8_t*>(car, kMover);
  return mover ? At<uint8_t*>(mover, 0x20) : nullptr;
}
bool InRace() { return Var<int>(addr::GameFlowState) == 6 && World(); }

// Our list is the truth until the World dtor hook clears it (the game may null the World pointer first).
RealCar* Find(const uint8_t* car) {
  if (!car || !g_world) return nullptr;
  for (RealCar& r : g_cars)
    if (r.car == car && !r.retired) return &r;
  return nullptr;
}

int HeadingU16(float deg) { return static_cast<int>(std::lround(deg / 360.f * 65536.f)) & 0xFFFF; }
}  // namespace
void TeleportRaw(uint8_t* car, const Vec3& centre, float headingDeg) {
  const float pos[3] = {centre.x, centre.y, centre.z};
  if (car) Teleport(car, nullptr, pos, 0.f, HeadingU16(headingDeg));
}
namespace {

void LogChanges(RealCar& r) {
  const int mode = At<int>(r.car, kMode), drawn = r.car[kDrawn], section = r.car[kSection],
            reset = At<int>(r.car, kReset);
  if (mode == r.mode && drawn == r.drawn && section == r.section && reset == r.reset) return;
  const float* p = reinterpret_cast<const float*>(r.car + kPos);
  U2LOG("realcar %d: mode %d drawn %d section %d reset %d at (%.1f %.1f %.1f)", r.slot + 1, mode, drawn, section, reset,
        p[0], p[1], p[2]);
  r.mode = mode, r.drawn = drawn, r.section = section, r.reset = reset;
}

bool Drifting(const RealCar& r) { return r.driftDeg != 0 && r.kmh > 0; }
// The front wheels' angle: always Steer (user 2026-11-22: each row one visible thing; Steer is the wheels you see, in a
// drift too, so countersteer is the user's choice).
float WheelDeg(const RealCar& r) { return r.steerDeg; }

// Physics mode only on a loaded track section: with Car+0x5C0 = 0 the mode switch turns 1 / 3 into 4, the belt, whose
// mover follows the AI planner (0x5F471E; research section 5).
bool ToPhysics(RealCar& r) {
  if (At<int>(r.car, kMode) == kModePhysics) return true;
  if (!r.car[kSection]) return false;
  SetMovementMode(r.car, nullptr, kModePhysics);
  return At<int>(r.car, kMode) == kModePhysics;
}

// The driver: steering angle as set, gas / brake toward the set speed (a P loop with a holding share of gas), automatic
// gears. Parked cars (speed 0) that never drove hold the brake once a hit wakes them.
void Drive(RealCar& r) {
  if (At<int>(r.car, kMode) != kModePhysics) return;
  uint8_t* ctrl = At<uint8_t*>(r.car, kCtrl);
  if (!ctrl) return;
  // The steering always: a mode-3 car's mover draws its front wheels from the tyre state, which follows this word
  // (0x5A2C2F / 0x5A5711 write Car+0x40E from it), so SetDrive's parked-car wheel write does not reach it. [game]
  // 2026-11-08: a kept car woke into mode 3 at rest after photo mode closed, and Steer no longer turned its wheels.
  At<int16_t>(ctrl, kSteerWord) = static_cast<int16_t>(std::lround(WheelDeg(r) * 65536.f / 360.f));
  if (r.kmh <= 0 && !r.drove) {
    // Parked, woken into mode 3 by a hit: it stands in neutral (the teleport's car-state reset puts gear 1 at CS+0x3F4,
    // 0x59F971; the new mover copies it, 0x5A2B0D; request 1 leaves the gear alone, 0x5AB364) with no brake (the base
    // controller ctor zeroes the pedals, 0x423383..0x42338F) [checked], so it rolled freely away from the push ([game]
    // 2026-11-14, tester: "they drive away in reverse gear"). A parked car holds its brake (locked at > 0.95, 0x5AB1B0).
    At<float>(ctrl, kGas) = 0;
    At<float>(ctrl, kHandbrake) = 0;
    At<float>(ctrl, kBrake) = 1.f;
    return;
  }
  const float target = r.kmh / 3.6f, v = At<float>(r.car, kSpeed), e = target - v;
  At<int>(ctrl, kGear) = -1;
  At<float>(ctrl, kHandbrake) = 0;
  if (r.holding) {  // HoldDrift sets the speed itself; full gas, as a drifting driver
    At<float>(ctrl, kGas) = 1.f;
    At<float>(ctrl, kBrake) = 0;
    return;
  }
  if (target <= 0) {
    At<float>(ctrl, kGas) = 0;
    At<float>(ctrl, kBrake) = v > 0.3f ? 1.f : 0.f;
  } else {
    At<float>(ctrl, kGas) = std::clamp(0.25f + e * 0.25f, 0.f, 1.f);
    At<float>(ctrl, kBrake) = e < -2.f ? std::clamp(-e * 0.2f, 0.f, 1.f) : 0.f;
  }
  const DWORD now = GetTickCount();
  if (target > 0 && now - r.lastSpeedLog > 2000) {
    r.lastSpeedLog = now;
    U2LOG("realcar %d: speed %.0f km/h (holding %.0f), steer %.1f deg, gas %.2f", r.slot + 1, v * 3.6f, r.kmh,
          r.steerDeg, At<float>(ctrl, kGas));
  }
}

// Before each world update: the drift's speed and yaw rate, written into the rigid body the way the game's own movers do
// (investigation 2026-11-22, docs/research/2026-11-22-composition-drift.md "Nosedive"). Not SetState 0x59B9B0: it builds
// angular momentum with the free-body inverse inertia RB+0x170 (0x59BA25..0x59BA47) while the mode-3 integrator, on the
// ground (RB+0x158 = 1, set each update at 0x5AAF48 from Car+0x424), turns momentum back into angular velocity with RB+
// 0x1B0, the same inertia with I_zz x CarTypeInfo+0x160 (k about 2.2) (0x59C71F..0x59C72A) [checked]; fed back every
// update that mismatch pumped pitch and roll up ([game] 2026-11-22: the car nosedived within a 1/30 s photo). So:
// - linear: momentum RB+0x70/+0x74 = mass [RB+0x164] x v and velocity RB+0xA0/+0xA4 (SetState's p = m v, 0x59B9E4); the
//   vertical stays the physics' own;
// - yaw about the body's up axis u (rows row 2, RB+0x50) only, as the game's 0x5A4615..0x5A4646 does with the inverse
//   inertia the integrator uses ([RB+0x158] ? RB+0x1B0 : RB+0x170, element +0x28): L += d I_up u, w += d u. Pitch and roll
//   are never written: they stay the springs' and tyres' own.
// A hit (the velocity after the step more than 4 m/s off what we set; tyre forces alone move it under 1 m/s per 60 Hz
// step at their 4 g) ends the hold.
// A drifting car goes round a corner on its own, towards the side its nose points (Drift Left turns left; user
// 2026-11-22: a straight slide is no drift). How tight, from the game's own player physics (research 2026-11-22,
// docs/research/2026-11-22-composition-drift.md "Drift curve"): in a power drift the rear tyres are in the slide branch
// of the tyre law 0x5A8280 (0x5A855A: |F| = mu_slide x N along the slip), so a steady drift's sideways acceleration is
// about 0.93 x mu_slide x g whatever the angle and speed (a full steady-state solve over 10..35 deg and 60..150 km/h stays
// within about 5 % of it). mu_slide is the car's own: rear slide grip at [Car+0x20] + 0x100 (dyno build: Eclipse 1.56,
// 350Z 1.585, 206 1.20, so about 30 deg/s at 100 km/h for the Eclipse, 23 for the 206). Steer only turns the wheels in a
// drift (in the game the countersteer follows from speed and angle). Without Drift the car turns at the bicycle-model
// rate from Steer.
float SlideGrip(const RealCar& r) {
  const uint8_t* phys = At<uint8_t*>(r.car, 0x20);
  const float mu = phys ? At<float>(phys, 0x100) : 0.f;
  return mu > 0.5f && mu < 3.f ? mu : 1.5f;  // outside the dumped range: a typical car's
}
float YawRateOf(const RealCar& r) {
  const float v = r.kmh / 3.6f;
  if (r.driftDeg != 0) {
    const float lateral = 0.93f * SlideGrip(r) * 9.81f;
    constexpr float kMaxYaw = 90.f / 57.29578f;  // only binds below about 30 km/h (the game has no cap)
    return std::copysign(std::min(lateral / std::max(v, 1.f), kMaxYaw), r.driftDeg);
  }
  return r.wheelbase > 0.5f ? v * std::tan(r.steerDeg / 57.29578f) / r.wheelbase : 0.f;
}
void HoldDrift(RealCar& r) {
  if (!r.holding) return;
  uint8_t* rb = Rb(r.car);
  if (!rb || At<int>(r.car, kMode) != kModePhysics) return;
  const float* now = reinterpret_cast<const float*>(r.car + kVelocity);
  const float dx = now[0] - r.setVel[0], dy = now[1] - r.setVel[1];
  if ((r.setVel[0] != 0 || r.setVel[1] != 0) && dx * dx + dy * dy > 16.f) {
    r.holding = false, r.driftBroken = true;
    U2LOG("realcar %d: drift let go: velocity %.1f m/s off after a step (a hit?)", r.slot + 1, std::sqrt(dx * dx + dy * dy));
    return;
  }
  const float v = r.kmh / 3.6f, yawRate = YawRateOf(r);
  const float travel = (RowsHeadingDeg(r.car) - r.driftDeg) / 57.29578f;
  const float mass = At<float>(rb, 0x164);
  const float vx = v * std::cos(travel), vy = v * std::sin(travel);
  At<float>(rb, 0x70) = mass * vx, At<float>(rb, 0x74) = mass * vy;
  At<float>(rb, 0xA0) = vx, At<float>(rb, 0xA4) = vy;
  const float* u = reinterpret_cast<const float*>(rb + 0x50);
  float* w = reinterpret_cast<float*>(rb + 0xC0);
  float* L = reinterpret_cast<float*>(rb + 0x80);
  const bool grounded = At<int>(rb, 0x158) != 0;
  const float iinv = At<float>(rb, (grounded ? 0x1B0 : 0x170) + 0x28);
  const float before = w[0] * u[0] + w[1] * u[1] + w[2] * u[2];
  const float d = yawRate - before;
  if (iinv > 0)
    for (int k = 0; k < 3; ++k) L[k] += d / iinv * u[k], w[k] += d * u[k];
  r.setVel[0] = vx, r.setVel[1] = vy, r.setVel[2] = 0;
  ++r.holdCount;
  if (r.holdCount <= 16 || r.holdCount % 16 == 0) {
    const float tilt = std::acos(std::clamp(u[2], -1.f, 1.f)) * 57.29578f;
    U2LOG("realcar %d: hold #%d grounded %d tilt %.2f deg pitch/roll %.1f deg/s yaw set %.1f / after last step %.1f deg/s, "
          "speed %.0f km/h",
          r.slot + 1, r.holdCount, grounded, tilt, std::hypot(w[0] - yawRate * u[0], w[1] - yawRate * u[1]) * 57.29578f,
          yawRate * 57.29578f, before * 57.29578f, std::hypot(now[0], now[1]) * 3.6f);
  }
}

// After the world update: the game's tyre effects for our cars, as DoTimestep's array loop does for its own. A drifting
// car's rear slip is raised by its wheelspin for the length of the call (the next post step writes the physics' own).
void Effects(RealCar& r) {
  if (At<int>(r.car, kMode) != kModePhysics || !r.car[kDrawn] || !At<void*>(r.car, kEffectsOn) ||
      r.car[kEffectsOff] || At<int>(r.driver, 4) == 3)  // 0x998 is a byte (0x60A1D1)
    return;
  float saved[4];
  float* slip = reinterpret_cast<float*>(r.car + kSlip + 16);  // wheels 2 and 3
  std::memcpy(saved, slip, sizeof saved);
  if (r.holding) {
    const float spin = DriftSpin(r.driftDeg);
    slip[0] -= spin, slip[2] -= spin;  // longitudinal: tread faster than the road
  }
  TyreEffects(r.car, nullptr, 0.f);
  const DWORD t = GetTickCount();
  if (r.holding && t - r.lastDriftLog > 500) {
    r.lastDriftLog = t;
    const float* vel = reinterpret_cast<const float*>(r.car + kVelocity);
    const float beta = WrapDegF(RowsHeadingDeg(r.car) - std::atan2(vel[1], vel[0]) * 57.29578f);
    U2LOG("realcar %d: drift set %.1f / measured %.1f deg, speed %.0f / %.0f km/h, yaw %.1f deg/s; rear smoke %.2f %.2f "
          "(slip %.1f %.1f m/s, ground %d %d, surface %d)",
          r.slot + 1, r.driftDeg, beta, r.kmh, std::sqrt(vel[0] * vel[0] + vel[1] * vel[1]) * 3.6f,
          At<float>(r.car, 0x118) * 57.29578f, At<float>(r.car, 0x3E4 + 8), At<float>(r.car, 0x3E4 + 12),
          std::hypot(slip[0], slip[1]), std::hypot(slip[2], slip[3]), r.car[kGround + 2], r.car[kGround + 3],
          At<int>(r.car, kSurface + 8));
  }
  if (r.holding) std::memcpy(slip, saved, sizeof saved);
}

// World update 0x5F0F00 thiscall(World, dt) ret 4 (0x5F0F6C), called once per world update at 0x60A032, after the
// array loop's section (0x5F6CD0) and collider (0x5FBBE0) calls and before the bodies step; the same section call
// follows it (0x60A040..0x60A053) [checked]. Our cars are not in the array, so their two calls are made here.
void ApplyDrawOrigin(RealCar& r);  // below
using WorldUpdateFn = void(__fastcall*)(void*, void*, float);
WorldUpdateFn oWorldUpdate;
void __fastcall WorldUpdateDetour(void* world, void* edx, float dt) {
  const bool ours = world == g_world && !g_cars.empty();
  if (ours)
    for (RealCar& r : g_cars) {
      CarSection(r.car, nullptr);
      CarCollider(r.car, nullptr, dt);
      if (!r.retired) Drive(r), HoldDrift(r);
    }
  oWorldUpdate(world, edx, dt);
  if (ours)
    for (RealCar& r : g_cars) {
      CarSection(r.car, nullptr);
      if (r.retired) continue;
      if (At<int>(r.car, kMode) != kModePhysics) ApplyDrawOrigin(r);  // a snap may have run (section change)
      // The game runs the tyre effects once per world update, and each call emits; a shutter photo splits 1/30 s into
      // over a hundred updates ([game] 2026-11-22 log: 127 holds in one 1/30 s photo), which would emit a burst of
      // smoke ("it still changes when I press the shutter"). So at most once per 1/60 s of world time, as in play.
      r.fxCarry += dt;
      if (r.fxCarry >= 1.f / 60) {
        // Keep the remainder (investigation 2026-11-22: zeroing it fired every other update whenever the frame was
        // shorter than 1/60 s, half the game's rate); one call per update at most, as the game.
        r.fxCarry = std::min(r.fxCarry - 1.f / 60, 1.f / 60);
        Effects(r);
      }
      if (r.holding) r.trailMade = true;  // the world made its real smoke: no made-up trail on top
      LogChanges(r);
    }
}

// World dtor 0x5FF6F0 (thiscall, called at 0x60AA1C) destroys every car in the World list: unlink, 0x5F44D0, free
// (0x5FF71D..0x5FF744) [checked]; ours too. Car dtor reads Car+0x14 (the DriverInfo), so our blocks are freed after.
using WorldDtorFn = void(__fastcall*)(void*, void*);
WorldDtorFn oWorldDtor;
void __fastcall WorldDtorDetour(void* world, void* edx) {
  // Composition tears down while the world, the car loader and the FE list are still whole (its cars kept after photo
  // mode closed); whatever is left the game destroys below.
  if (world == g_world && g_beforeWorldDies) g_beforeWorldDies();
  oWorldDtor(world, edx);
  if (world != g_world) return;
  if (!g_cars.empty()) U2LOG("realcar: world destroyed with %zu real cars (the game destroyed them)", g_cars.size());
  for (RealCar& r : g_cars) {
    if (r.heldHandle) Loader_Unload(kLoader, nullptr, r.heldHandle);  // its CarRenderInfo went with the car
    GameFree(r.driver);
  }
  g_cars.clear();
  g_world = nullptr;
}

// Skid marks keep their car. A wheel's skid generator (wheel object +0x198, 0x59DE69) makes a mark with 0x5E6D80 ->
// 0x5E6CC0, which stores the Car at mark+0x24 (0x5E6CDF) and links the mark into the list 0x88F270 (head +0 first,
// mark +0 / +4 links, 0x5E6E48..0x5E6E5C) [checked]. The draw loop 0x5D7D70 reads mark+0x24 for the car's view mask
// (Car+0x5B4, 0x5D7D84) and skips that test when it is 0 (0x5D7D76) [checked]; no other reader in the skid code
// (0x5E6400..0x5E6E00, 0x5D30D0). The game never destroys a Car mid-race, so nothing clears it: [game] 2026-11-08 a car
// that had skidded was removed and the next frame read its freed Car+0x5B4 at 0x5D7D84. Its marks stay on the road,
// drawn in every view.
void ForgetSkids(const uint8_t* car) {
  auto head = reinterpret_cast<uint8_t*>(0x88F270);
  int n = 0, cleared = 0;
  for (uint8_t* m = At<uint8_t*>(head, 0); m && m != head && n < 100000; m = At<uint8_t*>(m, 0), ++n)
    if (At<const uint8_t*>(m, 0x24) == car) At<const uint8_t*>(m, 0x24) = nullptr, ++cleared;
  if (cleared) U2LOG("realcar: %d skid marks let go of the car (of %d)", cleared, n);
}

// Where a car is drawn from (Car+0x50) depends on who wrote it last [checked]:
// - the ground snap 0x5F5010 (ctor, teleport, section changes): Car+0x50 = Car+0x60 - cg, the model's centre-of-gravity
//   offset NOT turned by the car's rows (0x5F5062..0x5F5085; cg = [Car+0x20] (CPI) +0..+8, or the mover's +0x1F0);
// - the mode-3 mover's post step: Car+0x50 = Car+0x60 - rows x cg (0x5A2C60..0x5A2C9B, 0x43C9C0 -> 0x441000).
// So a parked car (snap) and the same car once it drives (mover) are drawn 2 x cg apart when it faces away from +x:
// [game] 2026-11-08 a car facing -178 deg jumped 0.6 m backwards on the first step of a photo (cg x 0.31). We draw parked
// cars by the mover's rule too (ApplyDrawOrigin), so nothing moves when they start.
void MeasureCg(RealCar& r) {  // right after a snap, before ApplyDrawOrigin
  const float* o = reinterpret_cast<const float*>(r.car + kPos);
  const float* c = reinterpret_cast<const float*>(r.car + kCentre);
  for (int k = 0; k < 3; ++k) r.cg[k] = c[k] - o[k];
  U2LOG("realcar %d: centre of gravity offset %.3f %.3f %.3f", r.slot + 1, r.cg[0], r.cg[1], r.cg[2]);
}
auto BuildDrawRows = Fn<void(__fastcall*)(void*, void*)>(0x592460);  // thiscall(Car+0x40): rows +0x90 -> +0xD0 [checked]
void ApplyDrawOrigin(RealCar& r) {
  const float* m = reinterpret_cast<const float*>(r.car + kRows);
  const float* c = reinterpret_cast<const float*>(r.car + kCentre);
  float* o = reinterpret_cast<float*>(r.car + kPos);
  for (int k = 0; k < 3; ++k) o[k] = c[k] - (r.cg[0] * m[k] + r.cg[1] * m[4 + k] + r.cg[2] * m[8 + k]);
  BuildDrawRows(r.car + 0x40, nullptr);
}

float RowsHeadingDeg(const uint8_t* car) {
  const float* m = reinterpret_cast<const float*>(car + kRows);
  return std::atan2(m[1], m[0]) * 57.29578f;
}
float WrapDegF(float d) {
  while (d > 180) d -= 360;
  while (d <= -180) d += 360;
  return d;
}

// The set steering angle, shown at once. The teleport zeroes both the drawn wheel angle Car+0x40E (0x5F5303, and the
// car-state reset 0x59F880 at CS+0x3CE) and the controller's steer word (0x5F53B7) [checked], so after every teleport
// the wheels stood straight: [game] 2026-11-14 (tester): Heading put the wheels back to zero, and in a shutter photo
// the driving cars' wheels went back to zero. In mode 3 the mover's post step only slews Car+0x40E toward the word at
// 120 deg/s ([0x78AF80], 0x5A2B71..0x5A2C2F) [checked], so a 30 deg steer took 0.25 s to show again, longer than most
// exposures. Writing both puts the slew at its target; the mover takes the word each update (0x5AAF55).
void ShowSteer(RealCar& r) {
  const int w = static_cast<int>(std::lround(WheelDeg(r) * 65536.f / 360.f));
  if (uint8_t* ctrl = At<uint8_t*>(r.car, kCtrl)) At<int16_t>(ctrl, kSteerWord) = static_cast<int16_t>(w);
  At<uint16_t>(r.car, kSteerAngle) = static_cast<uint16_t>(w & 0xFFFF);
  for (int i = 0; i < 2; ++i) BuildWheel(r.car + 0x40, nullptr, i);
}

// The teleport takes the centre of gravity (Car+0x60) and a heading, then the game's ground snap settles the car, so
// where it is drawn (Car+0x50, rows Car+0x90) ends up a little off what a computed centre aims at ([game] 2026-11-08:
// placed cars a bit off the preview, and shifting when a photo started the cars). So place by measurement: teleport,
// read the drawn origin and heading back, move the centre and the heading by the error and teleport again, until the
// drawn pose is within 1 cm and 0.05 deg (3 tries at most). Height and tilt stay the ground snap's.
void PlaceExact(RealCar& r, const Vec3& origin, float headingDeg, float speedMs) {
  const float a0 = headingDeg / 57.29578f;
  const float* d = r.cg;  // yaw-only guess; the loop corrects the rest
  float cx = origin.x + d[0] * std::cos(a0) - d[1] * std::sin(a0);
  float cy = origin.y + d[0] * std::sin(a0) + d[1] * std::cos(a0);
  const float cz = origin.z + d[2] + 0.05f;
  float h = headingDeg, ex = 0, ey = 0, eh = 0;
  int tries = 0;
  for (; tries < 3; ++tries) {
    const float pos[3] = {cx, cy, cz};
    Teleport(r.car, nullptr, pos, speedMs, HeadingU16(h));
    ApplyDrawOrigin(r);
    const float* o = reinterpret_cast<const float*>(r.car + kPos);
    ex = origin.x - o[0], ey = origin.y - o[1], eh = WrapDegF(headingDeg - RowsHeadingDeg(r.car));
    if (std::fabs(ex) < 0.01f && std::fabs(ey) < 0.01f && std::fabs(eh) < 0.05f) break;
    cx += ex, cy += ey, h += eh;
  }
  ShowSteer(r);
  U2LOG("realcar %d: placed after %d teleports, left off by %.3f %.3f m, %.2f deg", r.slot + 1, tries + (tries < 3),
        ex, ey, eh);
}

int FreeSlot() {
  for (int k = 0; k < kSlots; ++k) {
    bool used = false;
    for (const RealCar& r : g_cars) used |= r.slot == k;
    if (!used) return k;
  }
  return -1;
}
}  // namespace

uint8_t* Create(const void* ride, int skin, const Vec3& origin, float headingDeg, std::string* why) {
  if (!g_installed) return *why = "hooks not installed (see the log)", nullptr;
  if (!InRace()) return *why = "not in a race", nullptr;
  if (World() != g_world) {  // a world we did not see destroyed (the dtor hook missing): forget, never touch
    if (!g_cars.empty()) U2LOG("realcar: new world, %zu real cars forgotten", g_cars.size());
    g_cars.clear();
    g_world = World();
  }
  for (RealCar& old : g_cars) {
    if (!old.retired) continue;
    // A retired car takes the new ride (SetRide builds its new render info; then the old model can go), comes back on
    // and is teleported here, parked.
    SetRide(old.car, nullptr, ride);
    if (skin) skinslots::Apply(old.driver + 0x10, skin);
    if (old.heldHandle) Loader_Unload(kLoader, nullptr, old.heldHandle);
    old.heldHandle = 0;
    old.retired = false;
    old.kmh = old.steerDeg = old.driftDeg = 0;
    old.drove = old.holding = old.driftBroken = old.trailMade = false;
    old.mode = old.drawn = old.section = old.reset = -1;
    old.car[kDrawn] = 1;
    if (uint8_t* body = At<uint8_t*>(old.car, kBody)) BodyOn(body, nullptr, 1);
    SetMovementMode(old.car, nullptr, kModeParked);
    CarSection(old.car, nullptr);
    MeasureCg(old);  // the new model's own offset (SetRide snapped it)
    PlaceExact(old, origin, headingDeg, 0.f);
    U2LOG("realcar %d: reused for a new car (skin %d) heading %.0f", old.slot + 1, skin, headingDeg);
    LogChanges(old);
    return old.car;
  }
  const int slot = FreeSlot();
  if (slot < 0) return *why = "no free slot", nullptr;
  RealCar r;
  r.slot = slot;
  r.driver = static_cast<uint8_t*>(GameMalloc(kDriverInfoSize));
  r.car = static_cast<uint8_t*>(GameMalloc(kCarSize));
  if (!r.driver || !r.car) {
    if (r.driver) GameFree(r.driver);
    if (r.car) GameFree(r.car);
    return *why = "out of memory", nullptr;
  }
  std::memset(r.driver, 0, kDriverInfoSize);
  std::memset(r.car, 0, kCarSize);
  // Type 2 (a racer's car kind: racer physics, no traffic call in the dtor, 0x5F45FD), never added to the driver list
  // (AddDriver 0x601600). The copied ride keeps the paint slot the loader loaded it with.
  DriverInfo_ctor(r.driver, nullptr, 0x60 + slot, 2, ride, "", -1, 0);
  if (skin) skinslots::Apply(r.driver + 0x10, skin);
  const float pos[3] = {origin.x, origin.y, origin.z + 0.3f};  // the ground snap settles it; PlaceExact below
  // No sound object of its own (the research's fallback for the racer audio slot; every user of Car+0x968 tests it).
  const int audio = Var<int>(kAudioOn);
  Var<int>(kAudioOn) = 0;
  Car_ctor(r.car, nullptr, r.driver, pos, HeadingU16(headingDeg), -1.f);
  Var<int>(kAudioOn) = audio;
  // A mirror-table index (0..21, write-only tables 0x89CCF8 + n * 0x58), the catch-up scale 1.
  At<uint16_t>(r.car, kIndex) = static_cast<uint16_t>(21 - slot);
  At<float>(r.car, kCatchUp) = 1.f;
  // Linked at the World render list tail, as 0x606578..0x60658C [checked]; not into the car array.
  uint8_t* w = World();
  uint8_t* tail = At<uint8_t*>(w, 4);
  At<uint8_t*>(tail, 0) = r.car;
  At<uint8_t*>(w, 4) = r.car;
  At<uint8_t*>(r.car, 0) = w;
  At<uint8_t*>(r.car, 4) = tail;
  SetMovementMode(r.car, nullptr, kModeParked);  // as 0x606571 for a non-player car outside class 3
  CarSection(r.car, nullptr);
  MeasureCg(r);
  PlaceExact(r, origin, headingDeg, 0.f);
  g_cars.push_back(r);
  const float* p = reinterpret_cast<const float*>(r.car + kPos);
  uint8_t* body = At<uint8_t*>(r.car, kBody);
  U2LOG("realcar %d: car %p driver %p body %p audio %p heading %.0f at (%.1f %.1f %.1f) skin %d", slot + 1, r.car,
        r.driver, body, At<void*>(r.car, kAudio), headingDeg, p[0], p[1], p[2], skin);
  LogChanges(g_cars.back());
  return r.car;
}

void Retire(uint8_t* car, int loaderHandle) {
  RealCar* r = Find(car);
  if (!r) {  // gone with its world (its render info too): nothing draws from the model any more
    if (loaderHandle) Loader_Unload(kLoader, nullptr, loaderHandle);
    return;
  }
  ForgetSkids(r->car);  // its marks are drawn in every view from now on (the car is hidden)
  Deactivate(r->car, nullptr);
  r->retired = true;
  r->kmh = r->steerDeg = r->driftDeg = 0;
  r->drove = r->holding = r->driftBroken = r->trailMade = false;
  r->heldHandle = loaderHandle;
  U2LOG("realcar %d: removed (kept deactivated until reused or the race ends)", r->slot + 1);
}

bool Alive(const uint8_t* car) { return Find(car) != nullptr; }
void SetBeforeWorldDies(void (*fn)()) { g_beforeWorldDies = fn; }

void Place(uint8_t* car, const Vec3& origin, float headingDeg) {
  RealCar* r = Find(car);
  if (!r) return;
  PlaceExact(*r, origin, headingDeg, 0.f);
  r->drove = r->holding = r->trailMade = false;
  r->changedAt = GetTickCount();
}

void Turn(uint8_t* car, float headingDeg) {
  RealCar* r = Find(car);
  if (!r) return;
  // About its own centre of gravity (user 2026-11-08: Heading turned the car along a curve): the drawn origin that keeps
  // Car+0x60 where it is at the new heading.
  const float* c = reinterpret_cast<const float*>(r->car + kCentre);
  const float* o = reinterpret_cast<const float*>(r->car + kPos);
  const float a = headingDeg / 57.29578f;
  const float* d = r->cg;
  const Vec3 origin{c[0] - (d[0] * std::cos(a) - d[1] * std::sin(a)), c[1] - (d[0] * std::sin(a) + d[1] * std::cos(a)), o[2]};
  PlaceExact(*r, origin, headingDeg, 0.f);
  r->drove = r->holding = r->trailMade = false;
  r->changedAt = GetTickCount();
}

void SetShown(uint8_t* car, bool shown) {
  if (RealCar* r = Find(car)) r->car[kDrawn] = shown ? 1 : 0;
}

void SetDrive(uint8_t* car, float kmh, float steerDeg, float driftDeg, float wheelbase) {
  RealCar* r = Find(car);
  if (!r) return;
  r->wheelbase = wheelbase;
  if (kmh != r->kmh) r->trailMade = false, r->changedAt = GetTickCount();
  r->kmh = kmh;
  if (kmh <= 0 || driftDeg == 0) r->holding = false;
  if (steerDeg == r->steerDeg && driftDeg == r->driftDeg) return;
  r->trailMade = false;
  r->changedAt = GetTickCount();
  r->steerDeg = steerDeg;
  r->driftDeg = driftDeg;
  ShowSteer(*r);  // at once, parked or not (user 2026-11-08: the wheels did not turn with Steer)
}

void Kick() {
  if (!g_world || World() != g_world) return;
  for (RealCar& r : g_cars) {
    if (r.retired || !r.car[kDrawn]) continue;
    if (r.kmh <= 0) {
      // Speed 0 is instant like every other speed (user 2026-11-15): a car that was driving stands still from here on,
      // where it is drawn, its steering kept (it used to brake to a stop over the next exposures). Parked cars untouched.
      if (!r.drove) continue;
      const float* o = reinterpret_cast<const float*>(r.car + kPos);
      PlaceExact(r, {o[0], o[1], o[2]}, RowsHeadingDeg(r.car), 0.f);
      r.drove = false;  // Drive now holds its brake (the woken-parked rule)
      U2LOG("realcar %d: stopped (speed 0), steer %.1f deg", r.slot + 1, r.steerDeg);
      continue;
    }
    CarSection(r.car, nullptr);
    if (!ToPhysics(r)) {
      U2LOG("realcar %d: not started (no track section loaded under it)", r.slot + 1);
      continue;
    }
    // From exactly where it is drawn, at the set speed (the teleport sets the velocity and the wheel spin; the mode stays
    // 3).
    const float* o = reinterpret_cast<const float*>(r.car + kPos);
    PlaceExact(r, {o[0], o[1], o[2]}, RowsHeadingDeg(r.car), r.kmh / 3.6f);
    r.drove = true;
    r.holding = Drifting(r);
    r.driftBroken = false;
    r.setVel[0] = r.setVel[1] = r.setVel[2] = 0;
    r.holdCount = 0;
    // Sliding for kDriftSeconds already: the skid timers there (they reset when a wheel stops sliding).
    if (r.holding)
      for (int i = 0; i < 4; ++i) At<float>(r.car, kSkidTimer + 4 * i) = kDriftSeconds;
    U2LOG("realcar %d: started at %.0f km/h, steer %.1f deg, drift %.1f deg (slide grip %.2f, turning %.1f deg/s)",
          r.slot + 1, r.kmh, r.steerDeg, r.driftDeg, SlideGrip(r), YawRateOf(r) * 57.29578f);
  }
}

bool PreRoll(bool now) {
  if (!g_world || World() != g_world || !InRace()) return false;
  std::vector<RealCar*> todo;
  const DWORD tick = GetTickCount();
  for (RealCar& r : g_cars)
    if (!r.retired && !r.trailMade && r.car[kDrawn] && Drifting(r) && At<void*>(r.car, kCri) &&
        (now || tick - r.changedAt >= 500))
      todo.push_back(&r);
  if (todo.empty()) return false;
  // The call 0x61FB92 makes (rel32), so a mod's wrapper there (Unlimiter) also sees ours.
  const auto at = reinterpret_cast<const uint8_t*>(0x61FB92);
  if (at[0] != 0xE8) {
    for (RealCar* r : todo) r->trailMade = true;
    U2LOG("realcar: no drift trail: 0x61FB92 is not a call (another mod?)");
    return false;
  }
  const auto trigger = reinterpret_cast<TriggerFn>(0x61FB97 + *reinterpret_cast<const int32_t*>(at + 1));
  // The game's own trail, replayed (investigation 2026-11-22, verified-in-binary.md "Tyre smoke, end to end"): a
  // drifting car's pass 0x5F5730 runs once per frame and drops one particle per sliding wheel per call (XETT_ROAD_SK,
  // rate 1); each lives 2.8..4 s where it was dropped, small at first and swelling to a 3..7 m cloud as it ages, so the
  // trail is the car's last ~4 s of road ([game] 2026-11-22: 1 s gave two thin lines, 0.2 s nothing, while the
  // player's car beside ours trailed long thick clouds). So: the emitter's life back, oldest pose first, one call per
  // rear wheel per 1/60 s with the game's own kick for a spinning wheel (vel = -50 x power along the car's forward
  // row, 0x5F5990..0x5F59E1), the particle step 0x492E10 after each.
  // Other smoke stays as it is (user 2026-11-22, option B): for the length of the replay every particle group not owned
  // by a car of ours, and every continuous emitter, is taken off the manager's lists, so the step ages only ours, then
  // put back. Groups: list head 0x8357E0 (+0 first, +4 last; node +0 next, +4 prev, +0x10 owner Car), walked by the step
  // at 0x492F71..0x492F84 and appended to at 0x492020..0x49203E; continuous emitters: list head 0x8357E8, stepped at
  // 0x492E3C..0x492E8C [checked]. A new particle goes to the emitter's cached group only when that group's emitter and
  // owner match (0x491FC2..0x491FD8), else to a new group on the (now short) list [checked], so none lands in a group
  // that was set aside. Our cars' old trail groups stay on the list and die of age in the replay.
  uint8_t* const groups = static_cast<uint8_t*>(kParticles);
  uint8_t* const emitters = groups + 8;
  auto ours = [&](const uint8_t* car) {
    for (RealCar* r : todo)
      if (r->car == car) return true;
    return false;
  };
  auto takeOff = [](uint8_t* head, std::vector<uint8_t*>* out, const std::function<bool(uint8_t*)>& keep) {
    int n = 0;
    for (uint8_t* node = At<uint8_t*>(head, 0); node && node != head && n < 100000; ++n) {
      uint8_t* next = At<uint8_t*>(node, 0);
      if (!keep(node)) {
        uint8_t* prev = At<uint8_t*>(node, 4);
        At<uint8_t*>(prev, 0) = next;
        At<uint8_t*>(next, 4) = prev;
        out->push_back(node);
      }
      node = next;
    }
  };
  auto putBack = [](uint8_t* head, const std::vector<uint8_t*>& nodes) {  // at the front, in their old order
    for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
      uint8_t* node = *it;
      uint8_t* first = At<uint8_t*>(head, 0);
      At<uint8_t*>(node, 0) = first;
      At<uint8_t*>(node, 4) = head;
      At<uint8_t*>(first, 4) = node;
      At<uint8_t*>(head, 0) = node;
    }
  };
  // The trail's length: the smoke's own life (emitter data +0x3C, 4 s for XETT_ROAD_SK) for the road under the car.
  auto lifeOf = [](int terrain) {
    float life = 4.f;
    if (auto* table = Var<uint8_t*>(0x883E68)) {
      uint8_t* list = table + (3 * 0x1D + terrain) * 8 - 0xE8;  // 0x615D13..0x615D2B [checked]
      uint8_t* em = At<uint8_t*>(list, 0);
      if (em && em != list)
        if (uint8_t* data = At<uint8_t*>(em, 0x1C)) life = At<float>(data, 0x3C);
    }
    return std::clamp(life, 0.5f, 6.f);
  };
  auto terrainOf = [](const RealCar* r, int i) {
    const int terrain = At<int>(r->car, kSurface + 4 * i);
    return terrain <= 0 || terrain > 0x1C ? kRoad : terrain;  // a parked car's wheels were never read
  };
  float trail = 0;
  for (RealCar* r : todo) trail = std::max(trail, lifeOf(terrainOf(r, 2)));
  std::vector<uint8_t*> asideGroups, asideEmitters;
  takeOff(groups, &asideGroups, [&](uint8_t* g) { return ours(At<const uint8_t*>(g, 0x10)); });
  takeOff(emitters, &asideEmitters, [](uint8_t*) { return false; });
  // The replay runs the smoke's whole life (so the car's old trail dies of age), but the car slid only for the last
  // kDriftSeconds: smoke is dropped only then, thickening with the game's ramp from the start of the slide.
  constexpr float kDt = 1.f / 60;
  const int steps = static_cast<int>(trail / kDt);
  for (int k = steps; k >= 1; --k) {
    const float tau = k * kDt;
    const float slidSoFar = kDriftSeconds - tau;  // how long it had been sliding at that moment
    const float ramp = slidSoFar < 0 ? 0.f : SkidRamp(slidSoFar);
    for (RealCar* r : todo) {
      if (ramp <= 0) break;
      const float v = r->kmh / 3.6f;
      const float w = YawRateOf(*r);  // 0: a drift slides straight
      const float body = RowsHeadingDeg(r->car) / 57.29578f, beta = r->driftDeg / 57.29578f;
      const float th0 = body - beta, turn = -w * tau;  // travel heading now; the turn back to tau seconds ago
      // Centre of gravity tau seconds back along the arc (composite_math Arc with t = -tau).
      const float* c = reinterpret_cast<const float*>(r->car + kCentre);
      float px, py;
      if (std::fabs(w) < 1e-4f) {
        px = c[0] - v * tau * std::cos(th0), py = c[1] - v * tau * std::sin(th0);
      } else {
        const float R = v / w;
        px = c[0] + R * (std::sin(th0 + turn) - std::sin(th0));
        py = c[1] - R * (std::cos(th0 + turn) - std::cos(th0));
      }
      const float pos[3] = {px, py, c[2]};
      // The body turned back by the same angle about the vertical.
      float m[16];
      std::memcpy(m, r->car + kRows, sizeof m);
      const float cs = std::cos(turn), sn = std::sin(turn);
      for (int row = 0; row < 3; ++row) {
        const float x = m[row * 4], y = m[row * 4 + 1];
        m[row * 4] = x * cs - y * sn, m[row * 4 + 1] = x * sn + y * cs;
      }
      // The smoke the game makes for this slide with a full ramp: rear slip from the sideways slide and the spin.
      for (int i = 2; i < 4; ++i) {
        const int terrain = terrainOf(r, i);
        const float* t = reinterpret_cast<const float*>(kTerrainTable + kTerrainStride * terrain);
        const float lo = t[0x60 / 4], hi = t[0x64 / 4];
        const float slide = std::hypot(DriftSpin(r->driftDeg), v * std::sin(beta));
        const float power = hi > lo ? std::clamp((slide - lo) / (hi - lo), 0.f, 1.f) * ramp : 0.f;
        if (power <= 0) continue;
        const float vel[3] = {-50.f * power * m[0], -50.f * power * m[1], -50.f * power * m[2]};
        trigger(At<void*>(r->car, kCri), nullptr, 3, power, terrain, 5 + i, pos, m, vel);
      }
    }
    ParticleStep(kParticles, nullptr, kDt);
  }
  putBack(groups, asideGroups);
  putBack(emitters, asideEmitters);
  for (RealCar* r : todo) {
    r->trailMade = true;
    U2LOG("realcar %d: drift trail made (sliding %.1f s, %.0f m; smoke life %.1f s; drift %.0f deg, %.0f km/h); %zu other "
          "smoke groups and %zu emitters set aside meanwhile",
          r->slot + 1, kDriftSeconds, kDriftSeconds * r->kmh / 3.6f, trail, r->driftDeg, r->kmh, asideGroups.size(),
          asideEmitters.size());
  }
  return true;
}

bool Pose(const uint8_t* car, Vec3* pos, Vec3 rows[3]) {
  const RealCar* r = Find(car);
  if (!r) return false;
  const float* p = reinterpret_cast<const float*>(r->car + kPos);
  const float* m = reinterpret_cast<const float*>(r->car + kRows);
  *pos = {p[0], p[1], p[2]};
  for (int k = 0; k < 3; ++k) rows[k] = {m[k * 4], m[k * 4 + 1], m[k * 4 + 2]};
  return true;
}

float HeadingDeg(const uint8_t* car) {
  Vec3 p, rows[3];
  if (!Pose(car, &p, rows)) return 0;
  return std::atan2(rows[0].y, rows[0].x) * 57.29578f;
}

bool Install() {
  // Entry bytes from u2re: mov eax, [0x86B4C8]; sub esp, 0x2D8 / push -1; push 0x779E4D.
  if (!hook::EntryIs(0x5F0F00, "\xA1\xC8\xB4\x86\x00\x81\xEC\xD8\x02\x00\x00", 11) ||
      !hook::EntryIs(0x5FF6F0, "\x6A\xFF\x68\x4D\x9E\x77\x00", 7)) {
    U2LOG("realcar: world update / World dtor entry bytes differ (another mod?); Composition cars stay draw-only");
    return false;
  }
  g_installed = hook::Create(0x5F0F00, &WorldUpdateDetour, &oWorldUpdate, "world update (real cars)") &&
                hook::Create(0x5FF6F0, &WorldDtorDetour, &oWorldDtor, "World dtor (real cars)");
  return g_installed;
}

}  // namespace photomode::realcar
