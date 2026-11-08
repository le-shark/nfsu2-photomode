// Composition, real-car spike (realcar.h). Every address: docs/research/2026-11-08-composite-real-cars.md (workspace);
// the ones marked [checked] were re-read with tools/re/u2re.py for this file.
#include "realcar.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>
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

auto GameMalloc = Fn<void*(__cdecl*)(size_t)>(0x575620);  // ExOpts InGameFunctions.h:11
auto GameFree = Fn<void(__cdecl*)(void*)>(0x575630);
// DriverInfo ctor thiscall(number, type, ride*, name, a, b) ret 0x18; the traffic adder passes (0x32 + i, 3, ride,
// 0x783FE5, -1, 0) (0x4FEA7E..0x4FEA92); the sub-object dtor is the stub 0x4022C0 (0x4FEAC3), so a plain free ends it
// [checked].
auto DriverInfo_ctor = Fn<void(__fastcall*)(void*, void*, int, int, void*, const char*, int, int)>(0x6373E0);
// RidePrepare thiscall(DriverInfo+0x10; isRacer, 1, 1, 1) ret 0x10, as 0x6064A5..0x6064BE [checked].
auto RidePrepare = Fn<void(__fastcall*)(void*, void*, int, int, int, int)>(0x639CE0);
// Car ctor thiscall(DriverInfo*, pos*, heading u16, float routeDist) ret 0x10 (0x604260..0x604738). routeDist < 0
// takes the route position from pos alone (0x5DA3D0; >= 0 goes to 0x5DA410, 0x604395..0x6043BF) [checked].
auto Car_ctor = Fn<void(__fastcall*)(void*, void*, void*, const void*, int, float)>(0x604260);
auto Car_dtor = Fn<void(__fastcall*)(void*, void*)>(0x5F44D0);                // plain ret (World dtor 0x5FF732) [checked]
auto SetMovementMode = Fn<void(__fastcall*)(void*, void*, int)>(0x5F46A0);    // ret 4 (0x606571..0x606573) [checked]
auto CarSection = Fn<void(__fastcall*)(void*, void*)>(0x5F6CD0);              // plain ret (0x609FF3) [checked]
auto CarCollider = Fn<void(__fastcall*)(void*, void*, float)>(0x5FBBE0);      // ret 4 (0x60A011..0x60A017) [checked]

constexpr size_t kDriverInfoSize = 0x940, kCarSize = 0x9E0;
// Car fields: +0x00 / +0x04 World render list links, +0x08 word mirror-table index, +0x14 DriverInfo, +0x28 movement
// mode, +0x3C collision body, +0x50 position, +0x468 catch-up scale, +0x550 drawn, +0x5C0 track section, +0x968 audio,
// +0x96C AI reset request (research sections 1.3, 1.4, 5).
constexpr size_t kIndex = 0x08, kDriver = 0x14, kMode = 0x28, kBody = 0x3C, kPos = 0x50, kRows = 0x90, kCatchUp = 0x468,
                 kDrawn = 0x550, kSection = 0x5C0, kAudio = 0x968, kReset = 0x96C;
// The audio-on flag the ctor tests before it makes the car's sound object (0x604704..0x604713) [checked].
constexpr uintptr_t kAudioOn = 0x7FAAA8;

struct RealCar {
  uint8_t* car = nullptr;
  uint8_t* driver = nullptr;
  int mode = -1, drawn = -1, section = -1, reset = -1;  // last logged
};
std::vector<RealCar> g_cars;
uint8_t* g_world = nullptr;
bool g_installed = false;  // both hooks: without them a car of ours would never be updated or cleaned up

uint8_t* World() { return Var<uint8_t*>(addr::pWorld); }

void LogChanges(RealCar& r, int k) {
  const int mode = At<int>(r.car, kMode), drawn = r.car[kDrawn], section = At<int>(r.car, kSection),
            reset = At<int>(r.car, kReset);
  if (mode == r.mode && drawn == r.drawn && section == r.section && reset == r.reset) return;
  const float* p = reinterpret_cast<const float*>(r.car + kPos);
  U2LOG("realcar %d: mode %d drawn %d section %d reset %d at (%.1f %.1f %.1f)", k + 1, mode, drawn, section, reset,
        p[0], p[1], p[2]);
  r.mode = mode, r.drawn = drawn, r.section = section, r.reset = reset;
}

// World update 0x5F0F00 thiscall(World, dt) ret 4 (0x5F0F6C), called once per world update at 0x60A032, after the
// array loop's section (0x5F6CD0) and collider (0x5FBBE0) calls and before the bodies step; the same section call
// follows it (0x60A040..0x60A053) [checked]. Our cars are not in the array, so their two calls are made here.
using WorldUpdateFn = void(__fastcall*)(void*, void*, float);
WorldUpdateFn oWorldUpdate;
void __fastcall WorldUpdateDetour(void* world, void* edx, float dt) {
  const bool ours = world == g_world && !g_cars.empty();
  if (ours)
    for (RealCar& r : g_cars) {
      CarSection(r.car, nullptr);
      CarCollider(r.car, nullptr, dt);
    }
  oWorldUpdate(world, edx, dt);
  if (ours)
    for (size_t k = 0; k < g_cars.size(); ++k) {
      CarSection(g_cars[k].car, nullptr);
      LogChanges(g_cars[k], static_cast<int>(k));
    }
}

// World dtor 0x5FF6F0 (thiscall, called at 0x60AA1C) destroys every car in the World list: unlink, 0x5F44D0, free
// (0x5FF71D..0x5FF744) [checked]; ours too. Car dtor reads Car+0x14 (the DriverInfo), so our blocks are freed after.
using WorldDtorFn = void(__fastcall*)(void*, void*);
WorldDtorFn oWorldDtor;
void __fastcall WorldDtorDetour(void* world, void* edx) {
  oWorldDtor(world, edx);
  if (world != g_world) return;
  if (!g_cars.empty()) U2LOG("realcar: world destroyed with %zu real cars (the game destroyed them)", g_cars.size());
  for (RealCar& r : g_cars) GameFree(r.driver);
  g_cars.clear();
  g_world = nullptr;
}

void Destroy(RealCar& r) {
  // Unlink from the World render list as the World dtor does (0x5FF726..0x5FF72D), then dtor and free.
  uint8_t* next = At<uint8_t*>(r.car, 0);
  uint8_t* prev = At<uint8_t*>(r.car, 4);
  At<uint8_t*>(prev, 0) = next;
  At<uint8_t*>(next, 4) = prev;
  Car_dtor(r.car, nullptr);
  GameFree(r.car);
  GameFree(r.driver);
  r.car = r.driver = nullptr;
}

bool InRace() { return Var<int>(addr::GameFlowState) == 6 && World(); }
}  // namespace

bool Add(const Vec3& at, float headingDeg, std::string* why) {
  if (!g_installed) return *why = "hooks not installed (see the log)", false;
  if (!InRace()) return *why = "not in a race", false;
  if (World() != g_world) {  // a world we did not see destroyed (the dtor hook missing): forget, never touch
    if (!g_cars.empty()) U2LOG("realcar: new world, %zu real cars forgotten", g_cars.size());
    g_cars.clear();
    g_world = World();
  }
  uint8_t* player = PlayerCar();
  uint8_t* pdi = player ? At<uint8_t*>(player, kDriver) : nullptr;
  if (!pdi) return *why = "no player car", false;
  if (g_cars.size() >= 6) return *why = "6 real cars at most (spike)", false;
  const int k = static_cast<int>(g_cars.size());

  RealCar r;
  r.driver = static_cast<uint8_t*>(GameMalloc(kDriverInfoSize));
  r.car = static_cast<uint8_t*>(GameMalloc(kCarSize));
  if (!r.driver || !r.car) {
    if (r.driver) GameFree(r.driver);
    if (r.car) GameFree(r.car);
    return *why = "out of memory", false;
  }
  std::memset(r.driver, 0, kDriverInfoSize);
  std::memset(r.car, 0, kCarSize);
  // Type 2 (a racer's car kind: racer physics, no traffic hooks in the dtor, 0x5F45FD), the player's own ride (its
  // model is loaded), never added to the driver list (AddDriver 0x601600).
  DriverInfo_ctor(r.driver, nullptr, 0x60 + k, 2, pdi + 0x10, "", -1, 0);
  RidePrepare(r.driver + 0x10, nullptr, 1, 1, 1, 1);
  const float pos[3] = {at.x, at.y, at.z + 0.3f};  // the ctor's ground snap (0x5F5010) settles it
  const int heading = static_cast<int>(std::lround(headingDeg / 360.f * 65536.f)) & 0xFFFF;  // [INF] same as Car+0x40E
  // Spike: no sound object of its own (the research's fallback for the racer audio slot; every user of Car+0x968 tests
  // it for null).
  const int audio = Var<int>(kAudioOn);
  Var<int>(kAudioOn) = 0;
  Car_ctor(r.car, nullptr, r.driver, pos, heading, -1.f);
  Var<int>(kAudioOn) = audio;
  // A mirror-table index no array car uses (0..21, write-only tables 0x89CCF8 + n * 0x58), the catch-up scale 1.
  At<uint16_t>(r.car, kIndex) = static_cast<uint16_t>(21 - k);
  At<float>(r.car, kCatchUp) = 1.f;
  // Linked at the World render list tail, as 0x606578..0x60658C [checked]; not into the car array.
  uint8_t* w = World();
  uint8_t* tail = At<uint8_t*>(w, 4);
  At<uint8_t*>(tail, 0) = r.car;
  At<uint8_t*>(w, 4) = r.car;
  At<uint8_t*>(r.car, 0) = w;
  At<uint8_t*>(r.car, 4) = tail;
  SetMovementMode(r.car, nullptr, 0);  // parked, as 0x606571 for a non-player car outside class 3
  g_cars.push_back(r);

  const float* p = reinterpret_cast<const float*>(r.car + kPos);
  const float* f = reinterpret_cast<const float*>(r.car + kRows);
  uint8_t* body = At<uint8_t*>(r.car, kBody);
  U2LOG("realcar %d: car %p driver %p body %p (index %u) audio %p heading %.0f (u16 %d) -> fwd (%.2f %.2f) at "
        "(%.1f %.1f %.1f), asked (%.1f %.1f %.1f)",
        k + 1, r.car, r.driver, body, body ? At<uint16_t>(body, 0x14) : 0u, At<void*>(r.car, kAudio), headingDeg,
        heading, f[0], f[1], p[0], p[1], p[2], at.x, at.y, at.z);
  LogChanges(g_cars.back(), k);
  return true;
}

void RemoveLast() {
  if (g_cars.empty() || World() != g_world || !InRace()) return;
  Destroy(g_cars.back());
  g_cars.pop_back();
  U2LOG("realcar: removed, %zu left", g_cars.size());
}

void RemoveAll() {
  while (!g_cars.empty() && World() == g_world && InRace()) RemoveLast();
}

int Count() { return static_cast<int>(g_cars.size()); }

bool Install() {
  // Entry bytes from u2re: mov eax, [0x86B4C8]; sub esp, 0x2D8 / push -1; push 0x779E4D.
  if (!hook::EntryIs(0x5F0F00, "\xA1\xC8\xB4\x86\x00\x81\xEC\xD8\x02\x00\x00", 11) ||
      !hook::EntryIs(0x5FF6F0, "\x6A\xFF\x68\x4D\x9E\x77\x00", 7)) {
    U2LOG("realcar: world update / World dtor entry bytes differ (another mod?); no real cars");
    return false;
  }
  g_installed = hook::Create(0x5F0F00, &WorldUpdateDetour, &oWorldUpdate, "world update (real cars)") &&
                hook::Create(0x5FF6F0, &WorldDtorDetour, &oWorldDtor, "World dtor (real cars)");
  return g_installed;
}

}  // namespace photomode::realcar
