// Composite mode, feasibility build (composite.h). Engine facts: docs/research/2026-11-06-composite-cars.md and
// 2026-11-06-composite-mycars.md (workspace), each address re-read with tools/re/u2re.py where marked [checked].
#include "composite.h"

#include <windows.h>
#include <malloc.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

#include "composite_math.h"
#include "u2sdk/game.h"
#include "u2sdk/hook.h"
#include "u2sdk/log.h"
#include "u2sdk/mem.h"

namespace photomode::composite {
namespace {
using namespace u2;

template <typename F>
F Fn(uintptr_t a) { return reinterpret_cast<F>(a); }
template <typename T>
T& At(uint8_t* p, size_t off) { return *reinterpret_cast<T*>(p + off); }

// ---- borrowed cars: Car fields ---------------------------------------------------------------------------------------
// The in-race car pass 0x6316D0 draws a car only with byte Car+0x550 != 0 (0x631792); Render / RenderFast get the
// position &Car+0x50 and the body matrix &Car+0xD0 (0x63183B, 0x63184B; 0x63189F, 0x6318AF), the wheels from copies of
// Car+0x130[4] (spin + steer) and +0x230[4] (steer) (0x5F6B9B..0x5F6BD1) [checked]. The shadow reads the same +0x50 /
// +0xD0 (0x615583, 0x6155BB). Car+0xD0 is a copy of the rows Car+0x90 (0x592460 with ecx = Car+0x40) [checked].
constexpr uintptr_t kPos = 0x50, kRows = 0x90, kDrawRows = 0xD0, kWheelMats = 0x130, kWheelMatsSize = 0x200,
                    kSpin = 0x340, kSteer = 0x40E, kActive = 0x550, kCri = 0x554, kSub = 0x40, kCpi = 0x20;
// Wheel builder: thiscall(CarState = Car+0x40), plain ret; 0x5921B0 for wheels 0..3 (loop 0x5923E6..0x5923F2) [checked].
constexpr uintptr_t kBuildWheels = 0x5923E0;

// ---- the car type's wheels -------------------------------------------------------------------------------------------
// CPI ([Car+0x20], or 0x5B5350(ride+0x10; 1) for a ride: Car::SetRide 0x601110 stores exactly that in Car+0x20): wheel
// i at +0x10 + 0x30i: x, y, z of its centre in car space, +0x10 tyre radius (0x5921B0 reads the centre at
// [CarState]+0x10+0x30i, 0x59233D..0x592349; the teleport the radii at 0x5F5364..0x5F53AE) [checked]. The model origin
// stands mean(r - z_w) above flat ground (placement 0x5F49F0: 0x5F4F65..0x5F4F90, verified-in-binary.md).
struct Wheels {
  float x[4], y[4], z[4], r[4];
  float originHeight = 0.2f, wheelbase = 2.6f;
  float cg[3] = {};  // CPI+0x00: the centre of gravity in car space; Car+0x60 = Car+0x50 + rotate(rows, cg) (0x5A2C60..)
};
bool ReadWheels(const uint8_t* cpi, Wheels* w) {
  if (!cpi) return false;
  for (int k = 0; k < 3; ++k) w->cg[k] = reinterpret_cast<const float*>(cpi)[k];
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

// ---- spawned cars: the game's pieces (career preview.cpp uses the same calls in the FE, [game] 2026-10-06) -----------
auto GameMalloc = Fn<void*(__cdecl*)(size_t)>(0x575620);  // ExOpts InGameFunctions.h:11
auto GameFree = Fn<void(__cdecl*)(void*)>(0x575630);
auto RideInfo_ctor = Fn<void(__fastcall*)(void*, void*)>(0x40C910);                   // plain ret
auto RidePrepare = Fn<void(__fastcall*)(void*, void*, int, int, int, int)>(0x639CE0);  // (0,1,1,1) ret 0x10
auto SetCompositeSkin = Fn<void(__fastcall*)(void*, void*, int)>(0x61C280);           // ret 4
auto Loader_Load = Fn<int(__fastcall*)(void*, void*, void*, int, int)>(0x63BC70);     // (ride, 0, 0) ret 0xC
auto Loader_Commit = Fn<void(__fastcall*)(void*, void*, int, int)>(0x63BCD0);         // (0, 0) ret 8
auto Loader_IsLoaded = Fn<int(__fastcall*)(void*, void*, int)>(0x61CA10);             // (h) ret 4
auto Loader_Unload = Fn<void(__fastcall*)(void*, void*, int)>(0x63AE00);              // (h) ret 4
auto FECar_ctor = Fn<void*(__fastcall*)(void*, void*, void*, int)>(0x63B850);         // (ride 0, viewId 1) ret 8
auto FECar_ReInit = Fn<void(__fastcall*)(void*, void*, void*)>(0x63A650);             // (ride or 0) ret 4
auto FECar_dtor = Fn<void(__fastcall*)(void*, void*)>(0x6380E0);                      // plain ret; unlinks
auto CountFreeMemory = Fn<int(__cdecl*)(int)>(0x43E8E0);
auto LargestMalloc = Fn<int(__cdecl*)(int)>(0x43E910);
auto RemoveCachedRide = Fn<int(__fastcall*)(void*, void*, int)>(0x63A1B0);  // force 0 only (1 can reach int3)
auto RideCpi = Fn<uint8_t*(__fastcall*)(void*, void*, int)>(0x5B5350);      // thiscall(ride+0x10; 1) ret 4 [checked]
void* const kLoader = reinterpret_cast<void*>(0x8A3288);
constexpr int kCarPool = 4;
constexpr size_t kFeCarSize = 0xB80, kFeCri = 0x08, kFeVisible = 0xB64, kFeNoFlares = 0xB6C, kRideSize = 0x900;
// The player's car collection (FEPlayerCarDB, P1 0x83AD90, 0x4E230C..0x4E2317) and the car select's own walk:
// FindCarWithFlagAfterGivenCar 0x5162D0 thiscall(db; mask, prev) ret 8 [checked 0x5162D0..0x516330]; per car
// vtbl[1]() = car type index, -1 when the model is not installed (0x503AE0) [checked 0x4E2345..0x4E234F]; CarTypeInfo
// [0x8A1CCC] + idx * 0x890, geometry installed 0x610180 thiscall(cti) (0x4E2380..0x4E2388) [checked]; the ride
// vtbl[3](player, ride, tuning) = 0x516CA0 ret 0xC [checked], as the car select's entry (0x511E00); a career slot also
// needs byte +0x7F5 (hasCar). Name: 0x5120B0(idx) cdecl -> the localised CAR_NAME_ text [checked entry].
constexpr uintptr_t kCarDb = 0x83AD90, kCarTypes = 0x8A1CCC;
auto FindNextCar = Fn<uint8_t*(__fastcall*)(void*, void*, int, void*)>(0x5162D0);
auto GeometryInstalled = Fn<bool(__fastcall*)(void*, void*)>(0x610180);
auto CarName = Fn<const char*(__cdecl*)(int)>(0x5120B0);
using CarIndexFn = int(__fastcall*)(void*, void*);
using BuildRideFn = void(__fastcall*)(void*, void*, int, void*, int);
// Rotation helpers of the wheel builders, cdecl(out, in, u16 angle): 0x5BADA0 the spin, 0x5BAE60 the steer (0x5921B0:
// 0x5922FB, 0x59231C; the render set 0x5EC7F0: 0x5ECA3A, 0x5ECA5A) [checked].
auto RotSpin = Fn<void(__cdecl*)(float*, const float*, int)>(0x5BADA0);
auto RotSteer = Fn<void(__cdecl*)(float*, const float*, int)>(0x5BAE60);
// CarRenderInfo::Render 0x620AE0, thiscall, ret 0x30 (0x630D21): the race's own arguments (0x631854..0x631881) [checked]:
// (view, 0x7F3F00, &pos, &body, wheels spin+steer [4], wheels steer [4], render wheels [4], 0, 0, 0, [0x8A1C14],
// [0x8A1C10]). The CarRenderInfo of a menu car has CRI+0 = 0 (no Car); Render tests it (0x620CC4).
using RenderFn = void(__fastcall*)(void*, void*, void*, const void*, const float*, const float*, const float*,
                                   const float*, const float*, int, int, int, int, int);
auto CarRender = Fn<RenderFn>(0x620AE0);
// The car's light pack. In GameState 6 Render unlinks the car's own pack CRI+0x1F88 from the dynamic light list
// 0x835850 around its light context (remove 0x48E3B0 at 0x620FC3, add 0x48E380 at 0x62105A) [checked], so the pack must
// be in the list: a race car's is built and linked by BuildCarLights 0x61B2E0 (thiscall(CRI; car) ret 4, called by the
// race CRI maker 0x63A5A0 at 0x63A5F8), a menu car's never is ([game] 2026-11-06: Render's unlink crashed on the menu
// car's unset links, write to 0 / EEEEEEEE at 0x48E3C0). The builder and the per-frame update UpdateCarLights 0x60F550
// (thiscall(CRI; car) ret 4, 0x6317DC..0x6317DF) read from the car only +0x60 (position, 0x401890), +0x90 (forward row,
// 0x4018B0), +0x554 (the CRI) and byte +0x93D (headlights on, 0x60F59F) [checked 0x61B2E0..0x61B458, 0x60F550..0x60F672];
// our "light owner" is a zeroed Car-sized block with just those.
auto BuildCarLights = Fn<void(__fastcall*)(void*, void*, void*)>(0x61B2E0);
auto UpdateLights = Fn<void(__fastcall*)(void*, void*, void*)>(0x60F550);
auto RemoveLightPack = Fn<int(__cdecl*)(void*)>(0x48E3B0);  // cdecl(pack) [checked]
constexpr uintptr_t kLightList = 0x835850;  // head: +0 first, +4 last; a pack's links at +0 / +4 (0x48E380) [checked]
constexpr size_t kLightPack = 0x1F88, kCarSize = 0x9E0, kHeadlightsOn = 0x93D;
constexpr uintptr_t kRenderArg2 = 0x7F3F00, kRenderArg11 = 0x8A1C14, kRenderArg12 = 0x8A1C10;
// The car pass: cdecl(eView*), plain ret (0x631992), called for the main view (0x5CB32A) and once more (0x5CAE6E); it
// queues every Car's strips, the flush 0x5CF420 draws them later [checked].
constexpr uintptr_t kCarPass = 0x6316D0;
using CarPassFn = void(__cdecl*)(void*);
CarPassFn oCarPass;

struct Model {
  uint8_t* rec;
  int idx;
  std::string name;
};
std::vector<Model> ListModels() {
  std::vector<Model> out;
  auto db = reinterpret_cast<void*>(kCarDb);
  const int masks[3] = {2, 4, 1};  // My Cars (tuned), Career, Stock (enums.txt INVENTORY_CAR_FLAGS)
  for (int mask : masks) {
    uint8_t* prev = nullptr;
    for (int guard = 0; guard < 128; ++guard) {
      uint8_t* rec = FindNextCar(db, nullptr, mask, prev);
      if (!rec) break;
      prev = rec;
      if (mask == 4 && !rec[0x7F5]) continue;
      const int idx = (*reinterpret_cast<CarIndexFn*>(*reinterpret_cast<uint8_t**>(rec) + 4))(rec, nullptr);
      if (idx < 0) continue;
      auto cti = Var<uint8_t*>(kCarTypes) + idx * 0x890;
      if (!GeometryInstalled(cti, nullptr)) continue;
      const char* n = CarName(idx);
      std::string name = n ? n : "Car";
      if (mask == 2) name = "My " + name;
      out.push_back({rec, idx, name});
    }
  }
  return out;
}

int g_maxLoadBytes = 0;

}  // namespace

enum class SpawnState { Waiting, Loading, Ready, Failed };
struct Spawn {
  uint8_t* ride = nullptr;  // RideInfo, 16-aligned
  int handle = 0;
  uint8_t* fe = nullptr;
  SpawnState state = SpawnState::Waiting;
  std::string why;
  int model = 0, skin = 0;
  DWORD loadMs = 0;
  int freeBefore = 0;
  Wheels wheels;
  uint8_t* owner = nullptr;  // the light owner (kCarSize, zeroed; BuildCarLights)
  bool lightsLinked = false;
  // Draw buffers, alive until the queue flush (Render may keep pointers to them).
  alignas(16) float pos[4];
  alignas(16) float body[16];
  alignas(16) float spinSteer[4][16];
  alignas(16) float steer[4][16];
};

namespace {
struct State {
  uint8_t* world = nullptr;
  std::vector<Car> cars;
  int selected = -1;
  bool drawActive = false;
  float drawT = 0;
};
State s;

constexpr float kKmh = 1 / 3.6f;
constexpr int kFirstSkin = 7, kLastSkin = 20;  // CARS\TEXTURES.BIN holds DUMMY_SKIN1..20 (research cars, [checked data]);
                                               // 1 is the player, 2..6 the race's AI

bool GroundZ(float x, float y, float zRef, float* z) {
  constexpr float kAbove = 4, kLen = 14;
  float d;
  if (!WorldRayHit({x, y, zRef + kAbove}, {0, 0, -1}, kLen, &d)) return false;
  *z = zRef + kAbove - d;
  return true;
}

const uint8_t* CpiOf(const Car& c) {
  if (c.kind == Kind::Borrowed) return *reinterpret_cast<uint8_t* const*>(c.car + kCpi);
  if (!c.spawn || c.spawn->state != SpawnState::Ready) return nullptr;
  return RideCpi(c.spawn->ride + 0x10, nullptr, 1);
}

struct Pose {
  Vec3 pos, rows[3];
  float steerRad = 0, travel = 0;
};
bool Compute(const Car& c, const Wheels& w, float t, Pose* out) {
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
  else if (float g; GroundZ(p.x, p.y, c.at.z, &g)) z0 = g;
  Rows(yaw, a, b, out->rows);
  out->pos = Vec3{p.x, p.y, z0} + out->rows[2] * w.originHeight;
  out->steerRad = delta;
  out->travel = v * t;
  return true;
}
bool Compute(const Car& c, float t, Pose* out, Wheels* wOut = nullptr) {
  Wheels w;
  if (!ReadWheels(CpiOf(c), &w)) return false;
  if (wOut) *wOut = w;
  return Compute(c, w, t, out);
}

// The light owner follows the drawn pose; the headlights are on when the player's are (Car+0x93D).
void UpdateLightOwner(Spawn& sp, const Pose& p) {
  if (!sp.owner) return;
  const float* cg = sp.wheels.cg;
  const Vec3 c = p.pos + p.rows[0] * cg[0] + p.rows[1] * cg[1] + p.rows[2] * cg[2];
  auto pos = reinterpret_cast<float*>(sp.owner + 0x60);
  pos[0] = c.x, pos[1] = c.y, pos[2] = c.z;
  auto rows = reinterpret_cast<float*>(sp.owner + 0x90);
  for (int r = 0; r < 3; ++r) rows[r * 4] = p.rows[r].x, rows[r * 4 + 1] = p.rows[r].y, rows[r * 4 + 2] = p.rows[r].z;
  rows[15] = 1;
  if (uint8_t* player = PlayerCar()) sp.owner[kHeadlightsOn] = player[kHeadlightsOn];
}

// Takes a pack out of the dynamic light list only if it is in it (the list may have been rebuilt meanwhile).
void UnlinkLights(Spawn& sp) {
  if (!sp.lightsLinked || !sp.fe) return;
  sp.lightsLinked = false;
  auto cri = At<uint8_t*>(sp.fe, kFeCri);
  if (!cri) return;
  uint8_t* pack = cri + kLightPack;
  const auto head = reinterpret_cast<uint8_t*>(kLightList);
  int n = 0;
  for (auto p = *reinterpret_cast<uint8_t**>(head); p && p != head && n < 4096; p = *reinterpret_cast<uint8_t**>(p), ++n)
    if (p == pack) {
      RemoveLightPack(pack);
      return;
    }
  U2LOG("composite: light pack %p was not in the light list any more", pack);
}

void FreeSpawn(Car& c) {
  Spawn* sp = c.spawn;
  if (!sp) return;
  if (sp->fe) {
    UnlinkLights(*sp);  // before the CarRenderInfo that holds the pack goes
    if (At<void*>(sp->fe, kFeCri)) FECar_ReInit(sp->fe, nullptr, nullptr);  // deletes the CarRenderInfo (0x63A687)
    FECar_dtor(sp->fe, nullptr);
    GameFree(sp->fe);
  }
  if (sp->owner) GameFree(sp->owner);
  if (sp->handle) Loader_Unload(kLoader, nullptr, sp->handle);
  if (sp->ride) _aligned_free(sp->ride);
  sp->~Spawn();
  _aligned_free(sp);
  c.spawn = nullptr;
  c.car = nullptr;
}

void Forget() {
  for (Car& c : s.cars) FreeSpawn(c);
  s.cars.clear();
  s.selected = -1;
}

int FreeSkin() {
  for (int k = kFirstSkin; k <= kLastSkin; ++k) {
    bool used = false;
    for (const Car& c : s.cars) used |= c.spawn && c.spawn->skin == k;
    if (!used) return k;
  }
  return 0;
}

// The model list's entry into our ride, then the load (memory guard as the career preview's StartLoad).
void StartLoad(Car& c) {
  Spawn& sp = *c.spawn;
  const std::vector<Model> models = ListModels();
  if (models.empty()) {
    sp.state = SpawnState::Failed;
    sp.why = "no cars in the profile";
    return;
  }
  sp.model = ((sp.model % static_cast<int>(models.size())) + static_cast<int>(models.size())) % static_cast<int>(models.size());
  const Model& m = models[sp.model];
  c.name = m.name;
  RideInfo_ctor(sp.ride, nullptr);
  (*reinterpret_cast<BuildRideFn*>(*reinterpret_cast<uint8_t**>(m.rec) + 0xC))(m.rec, nullptr, 0, sp.ride, 0);
  int need = g_maxLoadBytes + g_maxLoadBytes / 2;
  if (need < 2 * 1024 * 1024) need = 2 * 1024 * 1024;
  int purged = 0;
  while (LargestMalloc(kCarPool) < need && purged < 32 && RemoveCachedRide(kLoader, nullptr, 0)) ++purged;
  const int freeB = CountFreeMemory(kCarPool), largest = LargestMalloc(kCarPool);
  if (largest < need) {
    sp.state = SpawnState::Failed;
    char b[96];
    std::snprintf(b, sizeof b, "not enough car memory (%d KB free)", largest / 1024);
    sp.why = b;
    U2LOG("composite: %s skipped: car memory free %d KB, largest %d KB, need %d KB (purged %d)", c.name.c_str(),
          freeB / 1024, largest / 1024, need / 1024, purged);
    return;
  }
  sp.freeBefore = freeB;
  RidePrepare(sp.ride, nullptr, 0, 1, 1, 1);
  SetCompositeSkin(sp.ride, nullptr, sp.skin);
  sp.handle = Loader_Load(kLoader, nullptr, sp.ride, 0, 0);
  Loader_Commit(kLoader, nullptr, 0, 0);
  sp.loadMs = GetTickCount();
  sp.state = SpawnState::Loading;
  U2LOG("composite: load %s (model %d, type %d) h=%08X skin %d; car memory free %d KB, largest %d KB (purged %d)",
        c.name.c_str(), sp.model, m.idx, sp.handle, sp.skin, freeB / 1024, largest / 1024, purged);
}

void FinishLoad(Car& c) {
  Spawn& sp = *c.spawn;
  sp.fe = static_cast<uint8_t*>(GameMalloc(kFeCarSize));
  if (!sp.fe) {
    sp.state = SpawnState::Failed;
    sp.why = "out of memory";
    return;
  }
  FECar_ctor(sp.fe, nullptr, nullptr, 1);  // view 1, as the GarageMain factory (0x4EB16B); appends to the FE list
  FECar_ReInit(sp.fe, nullptr, sp.ride);   // builds its CarRenderInfo from the loaded ride
  At<int>(sp.fe, kFeNoFlares) = 1;         // no flares, no headlight projector (0x61AD3C, 0x5C2B3C)
  At<int>(sp.fe, kFeVisible) = 0;          // RenderFrontEndCars returns in races anyway (0x630DEC); drawn only by us
  if (!At<void*>(sp.fe, kFeCri) || !ReadWheels(RideCpi(sp.ride + 0x10, nullptr, 1), &sp.wheels)) {
    U2LOG("composite: %s loaded but has no render info (%p) or wheels", c.name.c_str(), At<void*>(sp.fe, kFeCri));
    sp.state = SpawnState::Failed;
    sp.why = "no render info";
    return;
  }
  if (!sp.owner) sp.owner = static_cast<uint8_t*>(GameMalloc(kCarSize));
  if (!sp.owner) {
    sp.state = SpawnState::Failed;
    sp.why = "out of memory";
    return;
  }
  std::memset(sp.owner, 0, kCarSize);
  At<void*>(sp.owner, kCri) = At<void*>(sp.fe, kFeCri);
  Pose p0;
  Compute(c, sp.wheels, 0, &p0);
  UpdateLightOwner(sp, p0);
  BuildCarLights(At<void*>(sp.fe, kFeCri), nullptr, sp.owner);  // builds the pack and links it, as 0x63A5A0
  sp.lightsLinked = true;
  sp.state = SpawnState::Ready;
  c.car = sp.fe;
  const int freeA = CountFreeMemory(kCarPool), used = sp.freeBefore - freeA;
  if (used > g_maxLoadBytes) g_maxLoadBytes = used;
  U2LOG("composite: %s loaded after %u ms; fe %p cri %p; wheelbase %.2f origin %.3f; car memory used %d KB, free %d KB",
        c.name.c_str(), GetTickCount() - sp.loadMs, sp.fe, At<void*>(sp.fe, kFeCri), sp.wheels.wheelbase,
        sp.wheels.originHeight, used / 1024, freeA / 1024);
}

// Wheel matrices as 0x5921B0 builds them: identity, spin (0x5BADA0, radians x 65536 / 2 pi), front wheels steered
// (0x5BAE60, u16), translation = the wheel centre with z + the ride height (Car+0x380[i] in the game; here the height
// that puts the tyre on the ground the origin stands on: (r - z_w) - originHeight).
void BuildWheels(Spawn& sp, float travel, float steerRad) {
  const Wheels& w = sp.wheels;
  const int steer = static_cast<int>(std::lround(steerRad * 65536 / (2 * kPi))) & 0xFFFF;
  for (int i = 0; i < 4; ++i) {
    float* a = sp.spinSteer[i];
    float* b = sp.steer[i];
    for (int k = 0; k < 16; ++k) a[k] = b[k] = (k % 5 == 0) ? 1.f : 0.f;
    const float spin = std::fmod(travel / w.r[i], 2 * kPi);
    RotSpin(a, a, static_cast<int>(spin * 10430.378f));
    if (i < 2) {
      RotSteer(a, a, steer);
      RotSteer(b, b, steer);
    }
    const float rh = (w.r[i] - w.z[i]) - w.originHeight;
    for (float* m : {a, b}) m[12] = w.x[i], m[13] = w.y[i], m[14] = w.z[i] + rh, m[15] = 1;
  }
}

bool g_loggedDraw = false;
void __cdecl CarPassDetour(void* view) {
  oCarPass(view);
  if (!s.drawActive || Var<uint8_t*>(addr::pWorld) != s.world) return;
  for (Car& c : s.cars) {
    if (c.kind != Kind::Spawned || !c.spawn || c.spawn->state != SpawnState::Ready) continue;
    Spawn& sp = *c.spawn;
    void* cri = At<void*>(sp.fe, kFeCri);
    if (!cri) continue;
    Pose p;
    if (!Compute(c, sp.wheels, s.drawT, &p)) continue;
    sp.pos[0] = p.pos.x, sp.pos[1] = p.pos.y, sp.pos[2] = p.pos.z, sp.pos[3] = 1;
    for (int r = 0; r < 3; ++r) {
      sp.body[r * 4] = p.rows[r].x, sp.body[r * 4 + 1] = p.rows[r].y, sp.body[r * 4 + 2] = p.rows[r].z;
      sp.body[r * 4 + 3] = 0;
    }
    sp.body[12] = sp.body[13] = sp.body[14] = 0, sp.body[15] = 1;  // row 3 of a race car's body matrix ([game] log)
    BuildWheels(sp, p.travel, p.steerRad);
    // The car's own lights (its "Car Lights" pack, CRI+0x1F88: the headlamps that light the road and other cars) follow
    // the pose, as the car pass does for every Car right before Render (0x60F550 at 0x6317DF) [checked].
    UpdateLightOwner(sp, p);
    UpdateLights(cri, nullptr, sp.owner);
    CarRender(cri, nullptr, view, reinterpret_cast<const void*>(kRenderArg2), sp.pos, sp.body, &sp.spinSteer[0][0],
              &sp.steer[0][0], &sp.spinSteer[0][0], 0, 0, 0, Var<int>(kRenderArg11), Var<int>(kRenderArg12));
    if (!g_loggedDraw) {
      g_loggedDraw = true;
      U2LOG("composite: first draw of %s (view %p) at (%.1f %.1f %.1f)", c.name.c_str(), view, p.pos.x, p.pos.y, p.pos.z);
    }
  }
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

void Tick() {
  for (Car& c : s.cars) {
    if (c.kind != Kind::Spawned || !c.spawn) continue;
    Spawn& sp = *c.spawn;
    if (sp.state == SpawnState::Waiting) StartLoad(c);
    else if (sp.state == SpawnState::Loading) {
      if (Loader_IsLoaded(kLoader, nullptr, sp.handle)) FinishLoad(c);
      else if (GetTickCount() - sp.loadMs > 20000) {
        U2LOG("composite: %s did not load in 20 s", c.name.c_str());
        sp.state = SpawnState::Failed;
        sp.why = "did not load";
      }
    }
  }
}

int Count() { return static_cast<int>(s.cars.size()); }
const Car* Get(int i) { return i >= 0 && i < Count() ? &s.cars[i] : nullptr; }
int Selected() { return s.selected; }
Car* SelectedCar() { return s.selected >= 0 && s.selected < Count() ? &s.cars[s.selected] : nullptr; }
void Select(int i) { s.selected = Count() ? ((i % Count()) + Count()) % Count() : -1; }
void Clear() { Forget(); }

bool Contains(const uint8_t* car) {
  if (!car) return false;
  for (const Car& c : s.cars)
    if (c.car == car) return true;
  return false;
}
bool IsSpawned(const uint8_t* car) {
  if (!car) return false;
  for (const Car& c : s.cars)
    if (c.car == car) return c.kind == Kind::Spawned;
  return false;
}

Car* Add(const Vec3& at, float headingDeg) {
  SyncWorld();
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
    if (!ReadWheels(*reinterpret_cast<uint8_t**>(c + kCpi), &w)) continue;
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
  c.name = bestRacer ? "racer" : "traffic";
  std::memcpy(c.spin0, best + kSpin, sizeof c.spin0);
  s.cars.push_back(c);
  s.selected = Count() - 1;
  U2LOG("composite: car %d = %p (%s, mode %d) at (%.1f %.1f %.1f) heading %.0f", s.selected + 1, best,
        bestRacer ? "racer" : "traffic", *reinterpret_cast<int*>(best + 0x28), at.x, at.y, at.z, c.headingDeg);
  return &s.cars.back();
}

Car* AddSpawned(const Vec3& at, float headingDeg, int model) {
  SyncWorld();
  const int skin = FreeSkin();
  if (!skin) return nullptr;
  void* mem = _aligned_malloc(sizeof(Spawn), 16);
  uint8_t* ride = static_cast<uint8_t*>(_aligned_malloc(kRideSize, 16));
  if (!mem || !ride) {
    if (mem) _aligned_free(mem);
    if (ride) _aligned_free(ride);
    return nullptr;
  }
  std::memset(ride, 0, kRideSize);
  Car c;
  c.kind = Kind::Spawned;
  c.spawn = new (mem) Spawn();
  c.spawn->ride = ride;
  c.spawn->model = model;
  c.spawn->skin = skin;
  c.at = at;
  c.headingDeg = WrapDeg(headingDeg);
  c.name = "car";
  s.cars.push_back(c);
  s.selected = Count() - 1;
  U2LOG("composite: spawned car %d (model %d, skin %d) at (%.1f %.1f %.1f) heading %.0f", s.selected + 1, model, skin,
        at.x, at.y, at.z, c.headingDeg);
  return &s.cars.back();
}

void CycleModel(int dir) {
  Car* c = SelectedCar();
  if (!c || c->kind != Kind::Spawned || !c->spawn) return;
  Spawn& sp = *c->spawn;
  const int model = sp.model + dir;
  // Drop the old car (its render info, then the ride) and load the next one into the same slot.
  if (sp.fe) {
    UnlinkLights(sp);
    if (At<void*>(sp.fe, kFeCri)) FECar_ReInit(sp.fe, nullptr, nullptr);
    FECar_dtor(sp.fe, nullptr);
    GameFree(sp.fe);
    sp.fe = nullptr;
  }
  if (sp.handle) Loader_Unload(kLoader, nullptr, sp.handle);
  sp.handle = 0;
  c->car = nullptr;
  sp.model = model;
  sp.state = SpawnState::Waiting;
  sp.why.clear();
}

int ModelCount() { return static_cast<int>(ListModels().size()); }

void RemoveSpawned() {
  for (size_t i = s.cars.size(); i-- > 0;) {
    if (s.cars[i].kind != Kind::Spawned) continue;
    FreeSpawn(s.cars[i]);
    s.cars.erase(s.cars.begin() + i);
  }
  if (s.selected >= Count()) s.selected = Count() - 1;
}

void RemoveSelected() {
  Car* c = SelectedCar();
  if (!c) return;
  FreeSpawn(*c);
  s.cars.erase(s.cars.begin() + s.selected);
  if (s.selected >= Count()) s.selected = Count() - 1;
}

bool PoseAt(const uint8_t* car, float t, CarPose* out) {
  if (!car) return false;
  for (const Car& c : s.cars) {
    if (c.car != car) continue;
    Pose p;
    if (!Compute(c, t, &p)) return false;
    out->pos = p.pos;
    for (int r = 0; r < 3; ++r) out->axis[r] = p.rows[r];
    if (c.kind == Kind::Spawned) CriLocalBox(At<uint8_t*>(c.spawn->fe, kFeCri), &out->boxMin, &out->boxMax);
    else CarLocalBox(c.car, &out->boxMin, &out->boxMax);
    return true;
  }
  return false;
}

std::string StateText(const Car& c) {
  if (c.kind == Kind::Borrowed || !c.spawn) return "";
  switch (c.spawn->state) {
    case SpawnState::Waiting:
    case SpawnState::Loading: return "loading";
    case SpawnState::Ready: return "";
    default: return "failed: " + c.spawn->why;
  }
}

void RaiseCarMemory() {
  // Car memory pool sizes in KB (menus / races / L4RG), read at the next load: the career mod's RaiseCarMemory
  // (scripts/career/dllmain.cpp), the tables Unlimiter ExpandMemoryPools writes (UnlimiterStuff.h:679-692). Upward only.
  const uintptr_t kTables[2] = {0x7FA9C8, 0x7FA9D4};
  const int kSizes[3] = {22000, 18000, 32000};
  for (uintptr_t t : kTables)
    for (int i = 0; i < 3; ++i) {
      const uintptr_t a = t + 4 * i;
      if (*reinterpret_cast<int*>(a) < kSizes[i]) mem::Write<int>(a, kSizes[i]);
    }
  U2LOG("composite: car memory pools (KB): menus %d, races %d / %d", Var<int>(0x7FA9D8), Var<int>(0x7FA9D4),
        Var<int>(0x7FA9DC));
}

bool InstallDraw() {
  // Entry bytes from u2re: push ebp; mov ebp, esp; and esp, -16; sub esp, 0x314.
  if (!hook::EntryIs(kCarPass, "\x55\x8B\xEC\x83\xE4\xF0\x81\xEC\x14\x03\x00\x00", 12)) {
    U2LOG("composite: car pass 0x6316D0 entry bytes differ (another mod?); spawned cars are not drawn");
    return false;
  }
  return hook::Create(kCarPass, &CarPassDetour, &oCarPass, "car pass (composite)");
}

void SetDrawState(bool active, float t) {
  s.drawActive = active;
  s.drawT = t;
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
    if (c.kind != Kind::Borrowed || g_nSaved == kMaxCars) continue;
    Pose p;
    Wheels w;
    if (!Compute(c, t, &p, &w)) continue;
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
    auto pos = reinterpret_cast<float*>(car + kPos);
    pos[0] = p.pos.x, pos[1] = p.pos.y, pos[2] = p.pos.z;
    WriteRows(car + kRows, p.rows);
    WriteRows(car + kDrawRows, p.rows);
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
