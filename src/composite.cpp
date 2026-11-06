// Composite mode, feasibility build (composite.h). Engine facts: docs/research/2026-11-06-composite-cars.md and
// 2026-11-06-composite-mycars.md (workspace), each address re-read with tools/re/u2re.py where marked [checked].
#include "composite.h"

#include <windows.h>
#include <malloc.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <intrin.h>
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

// ---- the part packs a car's aftermarket parts come from (research docs/research/2026-11-06-composite-wheels.md) -------
// A CarRenderInfo resolves each part's model by name hash when it is built and keeps 0 when the solid is not in memory
// (0x634A8A..0x634ABD); it loads nothing. Rims of a brand are in CARS\WHEELS\GEOMETRY_<brand>.BIN (format 0x7A0AAC);
// spoilers, mirrors, roof scoops, exhausts, brakes and audio parts are in the 11 shared packs named by the table
// 0x86658C (filled at boot from 0x7FA978..0x7FA9A0). Every load (FE 0x57FDD7, race state 4 0x57F5E2) loads them all,
// mode 1 of 0x57F030: LoadResourceFile 0x4941C0, refcounted. Race load state 5 (0x57F71D..0x57F844) then, per pack,
// keeps only the chunks its built cars use (0x48DAE0 at 0x57F733 / 0x57F78F) and unloads the file (0x4941F0 at
// 0x57F7BF / 0x57F822) [checked]. So a part no race car uses is gone by the time our car is built ([game] 2026-11-06:
// a My Cars Eclipse drew without tyres and rims).
//
// Loading a pack again mid-race crashed ([game] 2026-11-06: GEOMETRY_VOLK.BIN, which a race car used; a draw read a
// freed texture at 0x5CEB38). The game never loads these while a race draws, so we never do either. At state 5 we
// skip the keep and the unload for the packs the player's cars need (the 11 shared ones and each profile car's rim
// brand), so they stay loaded exactly as in the FE and a spawned car finds every part. Our extra reference is dropped
// right after the next load's own mode-1 pass (FE or race state 4), which has taken its own reference first, so the
// refcount ends as the game would have it.
// A rim's brand: its BRAND_NAME attribute, 0x61B500 thiscall(part; bStringHash("BRAND_NAME"), 0) ret 8 (Unlimiter
// ChooseRimBrand.h), equals bStringHash 0x43DB50 of a brand part's name. The race walks the brand parts with 0x61B670
// thiscall(0x8A2B68; 0xA6E1B733, 0x43, 0, prev, -1) ret 0x14 and names each file after 0x610000 (CarPart_GetName) of
// the brand part [checked 0x57F103..0x57F1BF]. 0 = stock rim (in the car's own geometry). Front / rear rims are part
// slots 29 / 30 (Unlimiter CarSlotID.h).
auto PartName = Fn<const char*(__fastcall*)(void*, void*)>(0x610000);
auto PartAttrU = Fn<uint32_t(__fastcall*)(void*, void*, uint32_t, uint32_t)>(0x61B500);
auto NextPart = Fn<uint8_t*(__fastcall*)(void*, void*, uint32_t, int, int, uint8_t*, int)>(0x61B670);
auto StringHash = Fn<uint32_t(__cdecl*)(const char*)>(0x43DB50);
void* const kPartDb = reinterpret_cast<void*>(0x8A2B68);
constexpr uint32_t kBrandCarType = 0xA6E1B733;
constexpr int kBrandSlot = 0x43;
constexpr uintptr_t kSharedPacks = 0x86658C, kBrandPackFormat = 0x7A0AAC;
constexpr int kSharedPackCount = 11;
constexpr int kSlotFrontWheel = 29, kSlotRearWheel = 30;
// State 5's call sites, as return addresses: keep 0x57F733 / 0x57F78F, unload 0x57F7BF / 0x57F822 [checked].
constexpr uintptr_t kKeepRet1 = 0x57F738, kKeepRet2 = 0x57F794, kUnloadRet1 = 0x57F7C4, kUnloadRet2 = 0x57F827;
constexpr uintptr_t kKeepChunks = 0x48DAE0, kUnloadFile = 0x4941F0, kPackWalk = 0x57F030;

// The brand part's name of a rim part (nullptr for a stock rim or an unknown brand).
const char* RimBrand(uint8_t* rim) {
  const uint32_t want = PartAttrU(rim, nullptr, StringHash("BRAND_NAME"), 0);
  if (!want) return nullptr;
  for (uint8_t* b = NextPart(kPartDb, nullptr, kBrandCarType, kBrandSlot, 0, nullptr, -1); b;
       b = NextPart(kPartDb, nullptr, kBrandCarType, kBrandSlot, 0, b, -1)) {
    const char* n = PartName(b, nullptr);
    if (n && StringHash(n) == want) return n;
  }
  return nullptr;
}

std::vector<std::string> g_wanted;  // this race's packs to hold, chosen at its state 5
std::vector<std::string> g_held;    // packs whose state-5 unload we skipped (one extra reference each)
bool g_chooseWanted = true;

bool Wanted(const char* name) {
  for (const std::string& w : g_wanted)
    if (_stricmp(w.c_str(), name) == 0) return true;
  return false;
}

void ChooseWanted() {
  g_wanted.clear();
  for (int i = 0; i < kSharedPackCount; ++i)
    if (const char* n = Var<const char*>(kSharedPacks + 4 * i)) g_wanted.emplace_back(n);
  uint8_t* ride = static_cast<uint8_t*>(_aligned_malloc(kRideSize, 16));
  if (!ride) return;
  for (const Model& m : ListModels()) {
    std::memset(ride, 0, kRideSize);
    RideInfo_ctor(ride, nullptr);
    (*reinterpret_cast<BuildRideFn*>(*reinterpret_cast<uint8_t**>(m.rec) + 0xC))(m.rec, nullptr, 0, ride, 0);
    for (int slot : {kSlotFrontWheel, kSlotRearWheel}) {
      uint8_t* part = At<uint8_t*>(ride, 0x590 + 4 * slot);
      const char* brand = part ? RimBrand(part) : nullptr;
      if (!brand || std::strlen(brand) >= 0x1E3) continue;
      char name[0x200];
      std::snprintf(name, sizeof name, reinterpret_cast<const char*>(kBrandPackFormat), brand);
      if (!Wanted(name)) {
        g_wanted.emplace_back(name);
        U2LOG("composite: %s needs %s", m.name.c_str(), name);
      }
    }
  }
  _aligned_free(ride);
}

using KeepFn = void(__cdecl*)(const char*);
using UnloadFn = void(__cdecl*)(const char*, int, int);
using PackWalkFn = void(__cdecl*)(int);
KeepFn oKeep;
UnloadFn oUnload;
PackWalkFn oPackWalk;

void __cdecl KeepDetour(const char* name) {
  const auto ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
  if (name && (ret == kKeepRet1 || ret == kKeepRet2)) {
    if (g_chooseWanted) {
      g_chooseWanted = false;
      ChooseWanted();
    }
    if (Wanted(name)) return;  // stays whole: none of its chunks moves to the kept table
  }
  oKeep(name);
}

void __cdecl UnloadDetour(const char* name, int a, int b) {
  const auto ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
  if (name && (ret == kUnloadRet1 || ret == kUnloadRet2) && Wanted(name)) {
    g_held.emplace_back(name);
    U2LOG("composite: keeping %s loaded through the race (pack %u of %zu)", name,
          static_cast<unsigned>(g_held.size()), g_wanted.size());
    return;
  }
  oUnload(name, a, b);
}

// Free memory over every game pool (CountFreeMemory 0x43E8E0 reads pool i from 0x828154 + 4i, else 0x82802C + 4i)
// [checked 0x43E8E0..0x43E905].
int TotalFree() {
  int sum = 0;
  for (int i = 0; i < 16; ++i)
    if (Var<void*>(0x828154 + 4 * i) || Var<void*>(0x82802C + 4 * i)) sum += CountFreeMemory(i);
  return sum;
}

void __cdecl PackWalkDetour(int mode) {
  if (mode == 1 && !g_held.empty()) {
    // A new load (FE or race state 4) starts and the old race's cars are gone, so the game's own count for these packs
    // is 0 here: dropping our reference now leaves memory exactly as the game would have it, and measures what holding
    // them cost (the pass below loads them again, as it always does).
    int total = 0;
    for (const std::string& n : g_held) {
      const int before = TotalFree();
      oUnload(n.c_str(), 0, 0);
      const int freed = TotalFree() - before;
      total += freed;
      U2LOG("composite: held %s cost %d bytes (freed on release)", n.c_str(), freed);
    }
    U2LOG("composite: %zu held part packs released before the load; they cost %d KB in all", g_held.size(),
          total / 1024);
    g_held.clear();
  }
  oPackWalk(mode);
  if (mode == 1) g_chooseWanted = true;
}

void InstallPackHold() {
  // Entry bytes from u2re: mov eax, [esp+4]; sub esp, 0xC / mov eax, [esp+0xC]; mov ecx, [esp+8] / sub esp, 0x200.
  if (!hook::EntryIs(kKeepChunks, "\x8B\x44\x24\x04\x83\xEC\x0C", 7) ||
      !hook::EntryIs(kUnloadFile, "\x8B\x44\x24\x0C\x8B\x4C\x24\x08", 8) ||
      !hook::EntryIs(kPackWalk, "\x81\xEC\x00\x02\x00\x00", 6)) {
    U2LOG("composite: part pack functions' entry bytes differ (another mod?); spawned cars may lack aftermarket parts");
    return;
  }
  if (hook::Create(kPackWalk, &PackWalkDetour, &oPackWalk, "part pack walk (composite)") &&
      hook::Create(kUnloadFile, &UnloadDetour, &oUnload, "resource unload (composite)"))
    hook::Create(kKeepChunks, &KeepDetour, &oKeep, "keep used chunks (composite)");
}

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
  // The stand-in Car (docs/research/2026-11-06-composite-standin-car.md): never in the World list or the car tables;
  // set as CRI+0 only for our own Render / flare calls, so the game's shadow, flares and reflection run for it.
  uint8_t* standin = nullptr;
  uint8_t* driver = nullptr;    // its DriverInfo: type 2 (racer), else zero
  uint8_t* collision = nullptr; // its collision object: our table (slot 0x7C = 0x59E590), +0xC = the volume
  uint32_t volumeHash = 0;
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
constexpr int kMaxSpawned = 7;  // user 2026-11-07; the loader's record pool is the hard limit (AddSpawned)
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

// Stand-in Car fields every path reads (research standin-car, scripted scan of Render 0x620AE0) [checked there]:
// +0x14 DriverInfo (+4 = 2: the trunk-audio block is skipped as for racers, 0x6306D1), +0x30 = 0 (0x620CCF), +0x3C the
// collision object (shadow block, 0x62190E), +0x3F4..+0x3F7 = 1 (each wheel drawn, 0x6275A2..0x62762A), +0x424 = 4 (LOD,
// 0x6211CB), +0x50 / +0xD0 / +0x5B0 = 0 (pose through 0x60BCC0, 0x620F65), +0x554 the CRI, +0x5C4 a collider (ground
// queries 0x621785, 0x620E90, 0x622400; ctor 0x5E0B40 as the Car ctor 0x6042C6, dtor 0x5E0BF0), +0x93D / +0x944
// headlights / brakes (0x60C940, 0x60F550), +0x958 = 0 (no damage record, 0x621094). Nothing writes into it but the
// collider's own cache.
constexpr size_t kDriverSize = 0x940;
auto ColliderCtor = Fn<void(__fastcall*)(void*, void*)>(0x5E0B40);
auto ColliderDtor = Fn<void(__fastcall*)(void*, void*)>(0x5E0BF0);
// The collision volume of a car type: hash 0x61C320 thiscall(ride) (`<TYPE>_CV`), else 0x610310 thiscall(ride); lookup
// 0x5A18C0 cdecl(hash, offset or 0) in list 0x86B598 (the Car's collision sub-object does this, 0x5AECFF..0x5AED4C)
// [checked]; a non-null second argument writes the shared volume (+0x40..+0x48), so we pass 0. The car collision body's
// slot 0x7C returns [this+0xC] for argument 0; the plain getter 0x59E590 (mov eax, [ecx+0xC]; ret 4) does just that.
auto VolumeHashA = Fn<uint32_t(__fastcall*)(void*, void*)>(0x61C320);
auto VolumeHashB = Fn<uint32_t(__fastcall*)(void*, void*)>(0x610310);
auto FindVolume = Fn<void*(__cdecl*)(uint32_t, void*)>(0x5A18C0);
uintptr_t g_collisionVtbl[64];

bool EnsureStandin(Spawn& sp) {
  if (sp.standin) return true;
  sp.standin = static_cast<uint8_t*>(GameMalloc(kCarSize));
  sp.driver = static_cast<uint8_t*>(GameMalloc(kDriverSize));
  sp.collision = static_cast<uint8_t*>(GameMalloc(0x40));
  if (!sp.standin || !sp.driver || !sp.collision) return false;
  std::memset(sp.standin, 0, kCarSize);
  std::memset(sp.driver, 0, kDriverSize);
  std::memset(sp.collision, 0, 0x40);
  if (!g_collisionVtbl[0])
    for (uintptr_t& e : g_collisionVtbl) e = 0x59E590;
  At<void*>(sp.collision, 0) = g_collisionVtbl;
  At<int>(sp.driver, 4) = 2;
  uint8_t* S = sp.standin;
  At<void*>(S, 0x14) = sp.driver;
  At<int>(S, 0x424) = 4;
  for (int i = 0; i < 4; ++i) S[0x3F4 + i] = 1;
  At<int>(S, 0x5B4) = -1;
  ColliderCtor(S + 0x5C4, nullptr);
  return true;
}

// The stand-in follows the drawn pose; the headlights are on when the player's are (Car+0x93D).
void UpdateLightOwner(Spawn& sp, const Pose& p) {
  if (!sp.standin) return;
  uint8_t* S = sp.standin;
  auto o = reinterpret_cast<float*>(S + 0x50);
  o[0] = p.pos.x, o[1] = p.pos.y, o[2] = p.pos.z, o[3] = 1;
  auto d = reinterpret_cast<float*>(S + 0xD0);
  for (int r = 0; r < 3; ++r) d[r * 4] = p.rows[r].x, d[r * 4 + 1] = p.rows[r].y, d[r * 4 + 2] = p.rows[r].z, d[r * 4 + 3] = 0;
  d[12] = d[13] = d[14] = 0, d[15] = 1;
  S[0x944] = 0;  // brakes off
  if (sp.volumeHash) {
    void* vol = FindVolume(sp.volumeHash, nullptr);
    At<void*>(sp.collision, 0xC) = vol;
    At<void*>(S, 0x3C) = vol ? sp.collision : nullptr;  // none: the shadow block is skipped
  }
  const float* cg = sp.wheels.cg;
  const Vec3 c = p.pos + p.rows[0] * cg[0] + p.rows[1] * cg[1] + p.rows[2] * cg[2];
  auto pos = reinterpret_cast<float*>(sp.standin + 0x60);
  pos[0] = c.x, pos[1] = c.y, pos[2] = c.z;
  std::memcpy(S + 0x90, S + 0xD0, 0x40);
  if (uint8_t* player = PlayerCar()) sp.standin[kHeadlightsOn] = player[kHeadlightsOn];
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
  if (sp->standin) {
    ColliderDtor(sp->standin + 0x5C4, nullptr);
    GameFree(sp->standin);
  }
  if (sp->driver) GameFree(sp->driver);
  if (sp->collision) GameFree(sp->collision);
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

void LogRecords(const char* when);  // diagnostics, below

// A car's paint is a composite texture that stands in for DUMMY_SKIN<n> (SetCompositeSkin 0x61C280 writes
// bStringHash("DUMMY_SKIN%d") at ride+0x584, format 0x7A8664 [checked]); the loader copies the ride into its record at
// +0x20 (0x637860 -> 0x633A40, +0x584 copied at 0x633A8B) [checked], so record+0x5A4 is the record's skin. The records
// are in the list loader+0x58 (next at +0, handle +0x123C; 0x63AE00 walks it) [checked]. An unloaded car can stay there
// as a cached record (refcount 0) until the loader evicts it (0x63A1B0 -> 0x63A000) when memory runs short.
// [game] 2026-11-06, twice: a crash drawing a freed texture (0x5CEB38, EEEEEEEE) right when a load evicted; both times a
// cached record of ours shared its DUMMY_SKIN number with a live car (we gave M's next model the same number). [INF]
// Evicting it freed the composite texture the live car was drawn with. So a load never takes a number any record in
// the loader still has, live or cached.
uint32_t SkinHash(int k) {
  char b[32];
  std::snprintf(b, sizeof b, reinterpret_cast<const char*>(0x7A8664), k);
  return StringHash(b);
}

bool SkinInLoader(int k) {
  const uint32_t h = SkinHash(k);
  auto head = static_cast<uint8_t*>(kLoader) + 0x58;
  int guard = 0;
  for (uint8_t* r = At<uint8_t*>(head, 0); r && r != head && guard < 512; r = At<uint8_t*>(r, 0), ++guard)
    if (At<uint32_t>(r, 0x5A4) == h) return true;
  return false;
}

int PickSkin(const Spawn& self) {
  for (int pass = 0; pass < 2; ++pass) {
    for (int k = kFirstSkin; k <= kLastSkin; ++k) {
      bool used = false;
      for (const Car& c : s.cars) used |= c.spawn && c.spawn != &self && c.spawn->skin == k;
      if (!used && !SkinInLoader(k)) return k;
    }
    // Every number is still held by a cached record: let the loader drop its cached cars (refcount 0 only), as it
    // does itself when memory is short; none of them shares a number with a live car of ours.
    int evicted = 0;
    while (evicted < 64 && RemoveCachedRide(kLoader, nullptr, 0)) ++evicted;
    U2LOG("composite: every paint slot was held by a cached car; %d cached cars dropped", evicted);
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
  // A free loader record, with two left for the race's own traffic (the record pool: see AddSpawned). Pool fields:
  // +0x18 used, +0x2C total (full test 0x43CD10, free count 0x43CD20 = +0x2C - +0x18) [checked]. A cached record
  // (unloaded by M) still counts until the loader evicts it, so let the loader drop cached cars first.
  auto records = Var<uint8_t*>(0x8A1D00);
  auto freeRecords = [&] { return records ? At<int>(records, 0x2C) - At<int>(records, 0x18) : 0; };
  for (int k = 0; k < 8 && freeRecords() < 3 && RemoveCachedRide(kLoader, nullptr, 0); ++k) {
  }
  if (freeRecords() < 3) {
    sp.state = SpawnState::Failed;
    sp.why = "the game's car slots are full";
    U2LOG("composite: %s skipped: %d free car loader records", c.name.c_str(), freeRecords());
    return;
  }
  const int skin = PickSkin(sp);
  if (!skin) {
    sp.state = SpawnState::Failed;
    sp.why = "no free paint slot";
    U2LOG("composite: %s skipped: no free paint slot", c.name.c_str());
    return;
  }
  if (skin != sp.skin)
    U2LOG("composite: %s takes paint slot %d (%d is still held in the car loader)", c.name.c_str(), skin, sp.skin);
  sp.skin = skin;
  RidePrepare(sp.ride, nullptr, 0, 1, 1, 1);
  SetCompositeSkin(sp.ride, nullptr, sp.skin);
  sp.handle = Loader_Load(kLoader, nullptr, sp.ride, 0, 0);
  Loader_Commit(kLoader, nullptr, 0, 0);
  sp.loadMs = GetTickCount();
  sp.state = SpawnState::Loading;
  U2LOG("composite: load %s (model %d, type %d) h=%08X skin %d; car memory free %d KB, largest %d KB (purged %d)",
        c.name.c_str(), sp.model, m.idx, sp.handle, sp.skin, freeB / 1024, largest / 1024, purged);
  LogRecords("after Load");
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
  if (!EnsureStandin(sp)) {
    sp.state = SpawnState::Failed;
    sp.why = "out of memory";
    return;
  }
  At<void*>(sp.standin, kCri) = At<void*>(sp.fe, kFeCri);
  At<void*>(sp.standin, 0x10) = sp.ride;
  At<const void*>(sp.standin, kCpi) = RideCpi(sp.ride + 0x10, nullptr, 1);
  sp.volumeHash = VolumeHashA(sp.ride, nullptr);
  if (!sp.volumeHash || !FindVolume(sp.volumeHash, nullptr)) {
    const uint32_t b = VolumeHashB(sp.ride, nullptr);
    if (b && FindVolume(b, nullptr)) sp.volumeHash = b;
  }
  U2LOG("composite: %s collision volume %08X %s", c.name.c_str(), sp.volumeHash,
        FindVolume(sp.volumeHash, nullptr) ? "found (shadow)" : "not found (no shadow)");
  Pose p0;
  Compute(c, sp.wheels, 0, &p0);
  UpdateLightOwner(sp, p0);
  BuildCarLights(At<void*>(sp.fe, kFeCri), nullptr, sp.standin);  // builds the pack and links it, as 0x63A5A0
  sp.lightsLinked = true;
  {
    auto cri = At<uint8_t*>(sp.fe, kFeCri);
    // Render's wheel gates (research composite-wheels section 1): ride+0x855 visible byte, the models, their scale.
    U2LOG("composite: %s wheel models front %p rear %p (0 = not drawn), visible %d, scale %.3f %.3f", c.name.c_str(),
          At<void*>(cri, 0x1B48), At<void*>(cri, 0x1B68), At<uint8_t>(At<uint8_t*>(cri, 4), 0x855),
          At<float>(cri, 0x430), At<float>(cri, 0x434));
  }
  sp.state = SpawnState::Ready;
  c.car = sp.fe;
  LogRecords("after FinishLoad");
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
int g_preparedFrame = -1;
float g_preparedT = -1;
constexpr uintptr_t kRenderFrames = 0x870818;  // render frame counter, runs while paused (verified-in-binary.md)

bool Drawable(const Car& c) {
  return c.kind == Kind::Spawned && c.spawn && c.spawn->state == SpawnState::Ready && c.spawn->fe &&
         At<void*>(c.spawn->fe, kFeCri) && c.spawn->standin;
}

// Once per frame, before the first of our draws (the road reflection 0x631250 runs at 0x5CAB6C, before the car pass at
// 0x5CB32A): each spawned car's pose at the frame's time into its stand-in, its wheels, its lights (0x60F550).
void PrepareFrame() {
  const int frame = Var<int>(kRenderFrames);
  if (frame == g_preparedFrame && s.drawT == g_preparedT) return;
  g_preparedFrame = frame;
  g_preparedT = s.drawT;
  for (Car& c : s.cars) {
    if (!Drawable(c)) continue;
    Spawn& sp = *c.spawn;
    Pose p;
    if (!Compute(c, sp.wheels, s.drawT, &p)) continue;
    UpdateLightOwner(sp, p);
    BuildWheels(sp, p.travel, p.steerRad);
    UpdateLights(At<void*>(sp.fe, kFeCri), nullptr, sp.standin);
  }
}

bool Active() { return s.drawActive && Var<uint8_t*>(addr::pWorld) == s.world && Var<int>(addr::GameFlowState) == 6; }

// ---- DIAGNOSTICS (logging only, no behaviour change): the composite crash 0x5CEB38 ----------------------------------
// Research docs/research/2026-11-06-composite-carloader-crash.md and -crash-forensics.md (workspace). Hypothesis to
// prove or refute in one run: a car load that does not fit makes the loader strip a LIVE record's textures
// (RemoveSomething 0x63A1B0 -> UnloadSkinPerms 0x639F20 on live records, 0x63A1F6..0x63A22F), refreshes only World cars
// of that type (0x5F4650, 0x63A25E), and our menu car's CarRenderInfo keeps a TextureInfo pointer into the freed chunk.
// Each hook only logs and calls the original with the same arguments.
using UnloadSkinPermsFn = int(__fastcall*)(void*, void*, uint8_t*);         // thiscall(loader; skin) ret 4
using RemoveSomethingFn = int(__fastcall*)(void*, void*, int);              // thiscall(loader; force) ret 4
using UnloadRideFn = int(__fastcall*)(void*, void*, uint8_t*, int);         // thiscall(loader; record, flag) ret 8
using RefreshRenderInfoFn = void(__cdecl*)(int);                            // cdecl(car type)
UnloadSkinPermsFn oUnloadSkinPerms;
RemoveSomethingFn oRemoveSomething;
UnloadRideFn oUnloadRide;
RefreshRenderInfoFn oRefreshRenderInfo;
constexpr size_t kRecHandle = 0x123C, kRecRefs = 8, kRecBusy = 0xC, kRecPriority = 0x10, kRecType = 0x910,
                 kRecSkinObj = 0x95C, kRecSkinHash = 0x5A4, kSkinInRec = 0xCF0, kSkinPermState = 0x308;

int RecType(uint8_t* rec) {
  uint8_t* cti = At<uint8_t*>(rec, kRecType);
  return cti ? static_cast<int>((cti - Var<uint8_t*>(kCarTypes)) / 0x890) : -1;
}

// "ours car N" for one of our handles, else "game".
std::string Owner(int handle) {
  for (size_t i = 0; i < s.cars.size(); ++i)
    if (s.cars[i].spawn && s.cars[i].spawn->handle == handle) {
      char b[48];
      std::snprintf(b, sizeof b, "ours car %zu (%s)", i + 1, s.cars[i].name.c_str());
      return b;
    }
  return "game";
}

std::string RecText(uint8_t* rec) {
  char b[200];
  uint8_t* skin = At<uint8_t*>(rec, kRecSkinObj);
  std::snprintf(b, sizeof b, "rec %p h=%08X refs %d busy %d prio %d type %d skinhash %08X perm %d [%s]", rec,
                At<int>(rec, kRecHandle), At<int>(rec, kRecRefs), At<int>(rec, kRecBusy), At<int>(rec, kRecPriority),
                RecType(rec), At<uint32_t>(rec, kRecSkinHash), skin ? At<uint8_t>(skin, kSkinPermState) : -1,
                Owner(At<int>(rec, kRecHandle)).c_str());
  return b;
}

void LogRecords(const char* when) {
  auto head = static_cast<uint8_t*>(kLoader) + 0x58;
  int n = 0;
  for (uint8_t* r = At<uint8_t*>(head, 0); r && r != head && n < 128; r = At<uint8_t*>(r, 0), ++n)
    U2LOG("diag: records %s: %s", when, RecText(r).c_str());
  U2LOG("diag: records %s: %d in the loader; car pool free %d KB, largest %d KB", when, n,
        CountFreeMemory(kCarPool) / 1024, LargestMalloc(kCarPool) / 1024);
}

int __fastcall UnloadSkinPermsDetour(void* loader, void*, uint8_t* skin) {
  uint8_t* rec = skin - kSkinInRec;
  const int before = CountFreeMemory(kCarPool);
  const std::string what = RecText(rec);
  const int r = oUnloadSkinPerms(loader, nullptr, skin);
  U2LOG("diag: UnloadSkinPerms(ret %p) %s -> %d, car pool freed %d KB", _ReturnAddress(), what.c_str(), r,
        (CountFreeMemory(kCarPool) - before) / 1024);
  return r;
}

int __fastcall RemoveSomethingDetour(void* loader, void*, int force) {
  const int before = CountFreeMemory(kCarPool);
  const int r = oRemoveSomething(loader, nullptr, force);
  U2LOG("diag: RemoveSomething(force %d, ret %p) -> %d, car pool freed %d KB, free %d KB, largest %d KB", force,
        _ReturnAddress(), r, (CountFreeMemory(kCarPool) - before) / 1024, CountFreeMemory(kCarPool) / 1024,
        LargestMalloc(kCarPool) / 1024);
  return r;
}

int __fastcall UnloadRideDetour(void* loader, void*, uint8_t* rec, int flag) {
  const std::string what = RecText(rec);
  const int r = oUnloadRide(loader, nullptr, rec, flag);
  U2LOG("diag: UnloadRideInfo(flag %d, ret %p) %s -> %d", flag, _ReturnAddress(), what.c_str(), r);
  return r;
}

void __cdecl RefreshRenderInfoDetour(int type) {
  U2LOG("diag: RefreshAllRenderInfo(type %d, ret %p): World cars of this type rebuilt; menu cars are not", type,
        _ReturnAddress());
  oRefreshRenderInfo(type);
}

// Is this TextureInfo pointer freed (pool fill 0xEEEEEEEE, 0x43FAFA)? SEH-guarded read.
bool FreedTi(uintptr_t ti) {
  if (!ti || ti == 0xFFFFFFFF) return false;
  __try {
    return *reinterpret_cast<const uint32_t*>(ti) == 0xEEEEEEEE;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return true;
  }
}

uint32_t SafeU32(uintptr_t a) {
  __try {
    return *reinterpret_cast<const uint32_t*>(a);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return 0xBAADF00D;
  }
}

std::vector<uintptr_t> g_reported;  // freed pointers already logged (once each)

void ReportFreed(int car, const char* where, int slot, uintptr_t holder, uintptr_t ti, uint32_t hash) {
  for (uintptr_t r : g_reported)
    if (r == holder) return;
  g_reported.push_back(holder);
  U2LOG("diag: FREED TEXTURE in car %d (%s): %s slot %d, pointer at %p -> TI %p, texture hash %08X", car,
        car > 0 && car <= static_cast<int>(s.cars.size()) ? s.cars[car - 1].name.c_str() : "?", where, slot,
        reinterpret_cast<void*>(holder), reinterpret_cast<void*>(ti), hash);
}

// Every TextureInfo pointer our CarRenderInfo keeps (forensics doc section 4; carloader doc finding 2): its direct ones
// CRI+0x33C..+0x348, each model's replacement table ([M+0x10], count [M+0x14], 0x10-byte entries: +4 hash, +8 TI,
// 0x4905A0) and its solid's texture table ([[M+0xC]+0x2C], count byte solid+0x19, 8-byte entries {hash, TI}).
int ScanCri(int car, uint8_t* cri) {
  int bad = 0;
  for (int i = 0; i < 4; ++i) {
    const uintptr_t holder = reinterpret_cast<uintptr_t>(cri + 0x33C + 4 * i);
    const uintptr_t ti = SafeU32(holder);
    if (FreedTi(ti)) ReportFreed(car, "CRI direct +0x33C..", i, holder, ti, 0), ++bad;
  }
  for (int k = 0; k < 0x1F8; ++k) {
    const uintptr_t m = SafeU32(reinterpret_cast<uintptr_t>(cri + 0x17A8 + 4 * k));
    if (!m || m == 0xBAADF00D) continue;
    const uintptr_t table = SafeU32(m + 0x10);
    const int count = static_cast<int>(SafeU32(m + 0x14));
    if (table && table != 0xBAADF00D && count > 0 && count < 512)
      for (int e = 0; e < count; ++e) {
        const uintptr_t holder = table + 0x10 * e + 8;
        const uintptr_t ti = SafeU32(holder);
        if (FreedTi(ti)) ReportFreed(car, "model replacement", k, holder, ti, SafeU32(table + 0x10 * e + 4)), ++bad;
      }
    const uintptr_t solid = SafeU32(m + 0xC);
    if (!solid || solid == 0xBAADF00D) continue;
    const int nTex = static_cast<int>(SafeU32(solid + 0x18) >> 8 & 0xFF);
    const uintptr_t tex = SafeU32(solid + 0x2C);
    if (!tex || tex == 0xBAADF00D) continue;
    for (int t = 0; t < nTex; ++t) {
      const uintptr_t holder = tex + 8 * t + 4;
      const uintptr_t ti = SafeU32(holder);
      if (FreedTi(ti)) ReportFreed(car, "solid texture table", k, holder, ti, SafeU32(tex + 8 * t)), ++bad;
    }
  }
  return bad;
}

int g_drawingCar = 0;  // 1-based car being drawn by us, 0 = none (printed with each freed-texture report)

void DiagBeforeDraw(Spawn& sp) {
  g_drawingCar = 0;
  for (size_t i = 0; i < s.cars.size(); ++i)
    if (s.cars[i].spawn == &sp) g_drawingCar = static_cast<int>(i) + 1;
  if (const int bad = ScanCri(g_drawingCar, At<uint8_t*>(sp.fe, kFeCri)))
    U2LOG("diag: car %d is about to be drawn with %d freed texture pointer(s) (frame %d)", g_drawingCar, bad,
          Var<int>(kRenderFrames));
}

void InstallDiagnostics() {
  // Entry bytes from u2re: sub esp, 0x114 (0x639F20, 0x63A000) / push ebx; push ebp; mov ebx, ecx (0x63A1B0) /
  // mov eax, [0x890080] (0x5F4650).
  if (hook::EntryIs(0x639F20, "\x81\xEC\x14\x01\x00\x00", 6))
    hook::Create(0x639F20, &UnloadSkinPermsDetour, &oUnloadSkinPerms, "diag UnloadSkinPerms");
  if (hook::EntryIs(0x63A1B0, "\x53\x55\x8B\xD9", 4))
    hook::Create(0x63A1B0, &RemoveSomethingDetour, &oRemoveSomething, "diag RemoveSomething");
  if (hook::EntryIs(0x63A000, "\x81\xEC\x14\x01\x00\x00", 6))
    hook::Create(0x63A000, &UnloadRideDetour, &oUnloadRide, "diag UnloadRideInfo");
  if (hook::EntryIs(0x5F4650, "\xA1\x80\x00\x89\x00", 5))
    hook::Create(0x5F4650, &RefreshRenderInfoDetour, &oRefreshRenderInfo, "diag RefreshAllRenderInfo");
}

// Render with the stand-in as CRI+0 for this call only.
void RenderSpawned(Spawn& sp, void* view, const float* body, int a8, int a9, int a10, int a11, int a12) {
  DiagBeforeDraw(sp);
  uint8_t* cri = At<uint8_t*>(sp.fe, kFeCri);
  uint8_t* S = sp.standin;
  At<void*>(cri, 0) = S;
  CarRender(cri, nullptr, view, reinterpret_cast<const void*>(kRenderArg2), reinterpret_cast<float*>(S + 0x50), body,
            &sp.spinSteer[0][0], &sp.steer[0][0], &sp.spinSteer[0][0], a8, a9, a10, a11, a12);
  At<void*>(cri, 0) = nullptr;
}

void __cdecl CarPassDetour(void* view) {
  oCarPass(view);
  if (!Active()) return;
  PrepareFrame();
  for (Car& c : s.cars) {
    if (!Drawable(c)) continue;
    Spawn& sp = *c.spawn;
    RenderSpawned(sp, view, reinterpret_cast<float*>(sp.standin + 0xD0), 0, 0, 0, Var<int>(kRenderArg11),
                  Var<int>(kRenderArg12));
    if (!g_loggedDraw) {
      g_loggedDraw = true;
      auto o = reinterpret_cast<const float*>(sp.standin + 0x50);
      U2LOG("composite: first draw of %s (view %p) at (%.1f %.1f %.1f)", c.name.c_str(), view, o[0], o[1], o[2]);
    }
  }
}

// The wet-road reflection, view 4: RenderRoadReflectionCars 0x631250 cdecl(view), plain ret; gates [0x8026CC],
// [0x8026C8], GameState 6 (0x63125C..0x631279); a racer is drawn with its body matrix's row 2 negated (the LOD >= 3
// branch 0x6313CD..0x6313E7) and Render(view, 0x7F3F00, pos, mirrored, w1, w2, w3, 0x401, 0, 1, 2, 2)
// (0x631665..0x63169E) [checked].
constexpr uintptr_t kReflection = 0x631250;
CarPassFn oReflection;
alignas(16) float g_mirror[16];
void __cdecl ReflectionDetour(void* view) {
  oReflection(view);
  if (!Active() || !Var<int>(0x8026CC) || !Var<int>(0x8026C8)) return;
  PrepareFrame();
  for (Car& c : s.cars) {
    if (!Drawable(c)) continue;
    Spawn& sp = *c.spawn;
    std::memcpy(g_mirror, sp.standin + 0xD0, sizeof g_mirror);
    g_mirror[8] = -g_mirror[8], g_mirror[9] = -g_mirror[9], g_mirror[10] = -g_mirror[10];
    RenderSpawned(sp, view, g_mirror, 0x401, 0, 1, 2, 2);
  }
}

// Headlight and tail-light flares: RenderFlares 0x61AE90 cdecl(view, type), plain ret; gates [0x8026C8], [0x7F3D40],
// [0x870CE4], GameState 6 (0x61AE99..0x61AECD); per Car: CarRenderInfo 0x615630 thiscall(CRI; view, pos, body, 0, type,
// 0) ret 0x18 (0x61AFB3..0x61AFE1) [checked]. The flares follow the stand-in's +0x93D / +0x944.
constexpr uintptr_t kFlares = 0x61AE90;
using FlaresFn = void(__cdecl*)(void*, int);
FlaresFn oFlares;
auto CarFlares = Fn<void(__fastcall*)(void*, void*, void*, const float*, const float*, int, int, int)>(0x615630);
void __cdecl FlaresDetour(void* view, int type) {
  oFlares(view, type);
  if (!Active() || !Var<int>(0x8026C8) || !Var<int>(0x7F3D40) || !Var<int>(0x870CE4)) return;
  PrepareFrame();
  for (Car& c : s.cars) {
    if (!Drawable(c)) continue;
    Spawn& sp = *c.spawn;
    uint8_t* cri = At<uint8_t*>(sp.fe, kFeCri);
    uint8_t* S = sp.standin;
    At<void*>(cri, 0) = S;
    CarFlares(cri, nullptr, view, reinterpret_cast<float*>(S + 0x50), reinterpret_cast<float*>(S + 0xD0), 0, type, 0);
    At<void*>(cri, 0) = nullptr;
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

namespace {
// ---- more car memory for spawned cars ---------------------------------------------------------------------------------
// [game] 2026-11-06 (diagnostic run, evidence crash4): a car that does not fit in the car pool (pool 4) makes the
// loader strip the paint of live cars, ours included, and only World cars are rebuilt -> our menu car draws freed
// textures (crash 0x5CEB38). The pool was not short of memory but of one unbroken piece: free memory went 7.7 -> 12.7
// MB while the largest block stayed 5514 KB. So we give the pool one more large unbroken region, the way the game
// itself grows it for races: 0x610750 allocates (race size - base size) and hands it over with AddMemoryToPool
// 0x440090 cdecl(pool, ptr, size), which adds the size to the pool's total (+0x24) and frees the region into the
// pool's address-sorted, coalescing free list (0x43FA50: block header +8 size, +0xC 0x44443333) [checked]. Pool 4 is
// created once (0x610720 from 0x57FD40) and never destroyed (the only pool destroy 0x4400B0 call is pool 0, 0x5FF718)
// [checked], so the region is added once per game session and stays (it serves race and menu cars alike). Taken
// from Windows (VirtualAlloc), outside the game's own heap; sized from the largest free address range (the exe is
// not large-address aware: 2 GB) and logged.
auto AddMemoryToPool = Fn<void(__cdecl*)(int, void*, int)>(0x440090);
constexpr size_t kExtraCarMemory = 64u << 20;
bool g_poolGrown = false;

size_t LargestFreeAddressRange() {
  size_t best = 0;
  MEMORY_BASIC_INFORMATION mbi;
  for (uintptr_t a = 0x10000; a < 0x7FFF0000 && VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi);
       a = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize)
    if (mbi.State == MEM_FREE && mbi.RegionSize > best) best = mbi.RegionSize;
  return best;
}

void GrowCarPool() {
  if (g_poolGrown || !Var<void*>(0x828154 + 4 * kCarPool)) return;
  g_poolGrown = true;
  const size_t range = LargestFreeAddressRange();
  size_t size = kExtraCarMemory;
  if (size > range / 4) size = (range / 4) & ~static_cast<size_t>(0xFFFF);  // leave the game most of what is free
  const int freeA = CountFreeMemory(kCarPool), largestA = LargestMalloc(kCarPool);
  void* block = size >= (8u << 20) ? VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) : nullptr;
  if (!block) {
    U2LOG("composite: car memory not grown (largest free address range %zu MB)", range >> 20);
    return;
  }
  AddMemoryToPool(kCarPool, block, static_cast<int>(size));
  U2LOG("composite: car memory grown by %zu MB at %p (largest free address range was %zu MB): free %d -> %d KB, "
        "largest block %d -> %d KB",
        size >> 20, block, range >> 20, freeA / 1024, CountFreeMemory(kCarPool) / 1024, largestA / 1024,
        LargestMalloc(kCarPool) / 1024);
}
}  // namespace

Car* AddSpawned(const Vec3& at, float headingDeg, int model) {
  SyncWorld();
  // At most 7 spawned cars (user 2026-11-07: "player plus the 7 spawned cars"). The hard limit behind it: the car
  // loader keeps every loaded car in a fixed pool of 22 records ([0x8A1D00], created at 0x61C743: 0x16 x 0x1240)
  // [checked]. A race already holds 11 (player, AI, traffic types). [game] 2026-11-07 (evidence crash5): the 12th
  // spawn was the 23rd record; Load waits for a free record (0x63AE92..0x63AECE), RemoveSomething(1) can only strip
  // paint from live cars (the player's too) and then stops the game at int3 0x43BD50 (0x63A23B).
  int spawned = 0;
  for (const Car& c : s.cars) spawned += c.kind == Kind::Spawned;
  if (spawned >= kMaxSpawned) return nullptr;
  GrowCarPool();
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
  if (sp.standin) At<void*>(sp.standin, kCri) = nullptr;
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
  InstallPackHold();
  InstallDiagnostics();
  // Entry bytes from u2re: push ebp; mov ebp, esp; and esp, -16; sub esp, 0x314.
  if (!hook::EntryIs(kCarPass, "\x55\x8B\xEC\x83\xE4\xF0\x81\xEC\x14\x03\x00\x00", 12)) {
    U2LOG("composite: car pass 0x6316D0 entry bytes differ (another mod?); spawned cars are not drawn");
    return false;
  }
  if (!hook::Create(kCarPass, &CarPassDetour, &oCarPass, "car pass (composite)")) return false;
  // Optional: without them the spawned cars have no road reflection / no light flares. Entry bytes from u2re.
  if (hook::EntryIs(kReflection, "\x55\x8B\xEC\x83\xE4\xF0\x81\xEC\xB4\x03\x00\x00", 12))
    hook::Create(kReflection, &ReflectionDetour, &oReflection, "road reflection cars (composite)");
  else U2LOG("composite: road reflection 0x631250 entry bytes differ (another mod?); no reflection of spawned cars");
  if (hook::EntryIs(kFlares, "\x55\x8B\xEC\x83\xE4\xF0\x83\xEC\x34", 9))
    hook::Create(kFlares, &FlaresDetour, &oFlares, "flares (composite)");
  else U2LOG("composite: flares 0x61AE90 entry bytes differ (another mod?); no flares on spawned cars");
  return true;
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
