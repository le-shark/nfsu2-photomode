// Crowd feasibility spike (crowd.h). Every address and step: docs/research/2026-11-07-crowd-spawn-recipe.md
// (workspace), section 9 "Build recipe"; the facts are also in docs/kb/verified-in-binary.md.
#include "crowd.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "u2sdk/game.h"
#include "u2sdk/hook.h"
#include "u2sdk/log.h"

namespace photomode::crowd {
namespace {
using namespace u2;

template <typename F>
F Fn(uintptr_t a) { return reinterpret_cast<F>(a); }
template <typename T>
T& At(uint8_t* p, size_t off) { return *reinterpret_cast<T*>(p + off); }

// The post-race crowd scene: 12 spectators, 4 meshes (CROWD_MALE_01/02, CROWD_FEMALE_01/02), skeletons Bip02 / Bip03,
// one bank of 11 clips; every texture inside, CHARACTERSHADOW in its SharedTextures.tpk. The chunks we load are one
// contiguous range (5 TPKs, 2 skeletons, 4 solids, the crowd bank, id-0 pads); outside it: the spotlight props, the
// ZPM_Car paths and the scene itself (0x80037020, never loaded: it would register the scene) [checked, file walk].
constexpr const char* kBundle = "NIS\\Scene_EndingNis04_BundleB.bun";
constexpr uint32_t kLoadBegin = 0x500, kLoadEnd = 0xAECB0;
// The 12 actor records (0x37040 chunks; the 0x90-byte info at +0x10 after the 8 bytes of 0x11 pad) [checked].
constexpr uint32_t kRecords[12] = {0xAF990, 0xAFA30, 0xAFAD0, 0xAFB70, 0xAFC10, 0xAFCB0,
                                   0xAFD50, 0xAFDF0, 0xAFE90, 0xAFF30, 0xAFFD0, 0xB0070};

auto LoadChunks = Fn<void(__cdecl*)(void*, int)>(0x577AB0);    // the game's walker: 0x570D70 per chunk + tail
auto UnloadChunks = Fn<void(__cdecl*)(void*, int)>(0x577B10);  // its twin, reverse order
auto MakeCharacter = Fn<uint8_t*(__cdecl*)(int)>(0x433020);    // factory type 1: new(0x38) + ctor 0x431220
auto FindSkeleton = Fn<void*(__cdecl*)(uint32_t)>(0x434DC0);
auto FindAnim = Fn<int(__cdecl*)(uint32_t, void**, int*)>(0x434850);
auto FindSolid = Fn<void*(__cdecl*)(uint32_t, int)>(0x48DF90);
auto FindTexture = Fn<void*(__cdecl*)(uint32_t, int, int)>(0x4901D0);
auto StringHash = Fn<uint32_t(__cdecl*)(const char*)>(0x43DB50);
// The character's vtable 0x785FB4: [0] delete(flag) ret 4, [1] Init(info, parent) ret 8 -> al, [5] SetTime(t) ret 4,
// [7] RenderEffects(view, isReflection) ret 8 (the CHARACTERSHADOW quad) [checked].
using DeleteFn = void(__fastcall*)(void*, void*, int);
using InitFn = bool(__fastcall*)(void*, void*, const void*, void*);
using SetTimeFn = void(__fastcall*)(void*, void*, float);
using ShadowFn = void(__fastcall*)(void*, void*, void*, int);
template <typename F>
F Slot(uint8_t* e, int i) { return reinterpret_cast<F>((*reinterpret_cast<uintptr_t**>(e))[i]); }

constexpr uintptr_t kCrowdEnable = 0x870CD0;   // g_CrowdEnable: gates skinned bodies and the crowd pass
constexpr uintptr_t kShadowTexture = 0x827B24; // CHARACTERSHADOW TextureInfo the shadow quad uses
constexpr uintptr_t kNisFiles = 0x827C60;      // the NIS file list (sentinel = empty)
constexpr uintptr_t kNisQueued = 0x827B00;
// Pools Init takes from with no null check: SpaceNode 224, AnimCtrl 64, WorldModel 160 (shared with the game).
constexpr uintptr_t kPools[3] = {0x8A1BCC, 0x827B54, 0x8A1D08};
constexpr const char* kPoolNames[3] = {"SpaceNode", "AnimCtrl", "WorldModel"};
constexpr int kMaxPeople = 20;

struct State {
  uint8_t* buf = nullptr;  // the whole bundle at its file offsets (the loaders work in place: kept until unloaded)
  bool loaded = false;     // our chunks are loaded (false in reuse mode)
  bool reuse = false;      // an NIS of the race was resident: its resources are used, nothing loaded
  std::vector<uint8_t*> people;
  int next = 0;
  bool crowdSaved = false;
  int crowdWas = 0;
  bool shadowSet = false;
};
State s;

using CrowdPassFn = void(__cdecl*)(void*, int);
CrowdPassFn oCrowdPass;

// Slot pool: +0x18 used, +0x2C total (0x43CD10 / 0x43CD20); +0x14 bit 0 = grows on demand (0x440D4A) [checked].
bool PoolsHaveRoom() {
  for (int i = 0; i < 3; ++i) {
    auto p = Var<uint8_t*>(kPools[i]);
    if (!p) return false;
    const int freeSlots = At<int>(p, 0x2C) - At<int>(p, 0x18);
    if (freeSlots < 4 && !(At<uint8_t>(p, 0x14) & 1)) {
      U2LOG("crowd: %s pool nearly full (%d free)", kPoolNames[i], freeSlots);
      return false;
    }
  }
  return true;
}

bool ReadBundle() {
  HANDLE f = CreateFileA(kBundle, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  const DWORD size = GetFileSize(f, nullptr);
  bool ok = false;
  if (size > kLoadEnd && size < (4u << 20)) {
    // VirtualAlloc: 64 KB aligned (TPK pixel data is found at (p + 0x87) & ~0x7F, so the buffer keeps 0x80 alignment).
    s.buf = static_cast<uint8_t*>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    DWORD got = 0;
    ok = s.buf && ReadFile(f, s.buf, size, &got, nullptr) && got == size;
  }
  CloseHandle(f);
  if (!ok && s.buf) VirtualFree(s.buf, 0, MEM_RELEASE), s.buf = nullptr;
  return ok;
}

bool Resolves(const uint8_t* info) {
  void* bank = nullptr;
  int idx = 0;
  return FindSkeleton(*reinterpret_cast<const uint32_t*>(info + 0x70)) &&
         FindAnim(*reinterpret_cast<const uint32_t*>(info + 0x6C), &bank, &idx) == 1 &&
         FindSolid(*reinterpret_cast<const uint32_t*>(info + 0x50), 0);
}

bool Prepare(std::string* why) {
  if (s.buf) return true;
  if (!ReadBundle()) {
    *why = "crowd file not found";
    U2LOG("crowd: %s not read", kBundle);
    return false;
  }
  // An Intro / Ending NIS of the race holds the same names: loading them twice is not clean (lookups, unload), so
  // then we load nothing and use its copies [research section 3].
  s.reuse = Var<uint8_t*>(kNisFiles) != reinterpret_cast<uint8_t*>(kNisFiles) || Var<uint8_t>(kNisQueued);
  // Check ([game] 2026-11-07, user: "spawning a guy made my car's headlights a tad dimmer"): the walker's tail
  // re-resolves the car light flare textures 0x82CC10[3] (HEADLIGHTFLAREINNER / OUTER, HEADLIGHTGLOW, 0x4908F0 by hash
  // through 0x4901D0) when [0x82DAB4] is set, and the mirror textures 0x8707E8[3] (0x4887C0 -> 0x5B98B0) [checked].
  // Log them before and after, with the crowd setting, to see whether anything the car's lights use changes.
  auto logLights = [](const char* when) {
    char b[200];
    int n = std::snprintf(b, sizeof b, "crowd: %s: crowd setting %d, refresh flags %d %d %d, flare textures", when,
                          Var<int>(kCrowdEnable), Var<int>(0x82DAAC), Var<int>(0x82DAB0), Var<int>(0x82DAB4));
    for (int i = 0; i < 3; ++i) n += std::snprintf(b + n, sizeof b - n, " %p", Var<void*>(0x82CC10 + 4 * i));
    n += std::snprintf(b + n, sizeof b - n, ", mirror textures");
    for (int i = 0; i < 3; ++i) n += std::snprintf(b + n, sizeof b - n, " %p", Var<void*>(0x8707E8 + 4 * i));
    U2LOG("%s", b);
  };
  logLights("before the load");
  if (!s.reuse) {
    LoadChunks(s.buf + kLoadBegin, static_cast<int>(kLoadEnd - kLoadBegin));
    s.loaded = true;
  }
  logLights("after the load");
  const bool skel = FindSkeleton(StringHash("Bip02")) != nullptr;
  const bool solid = FindSolid(StringHash("CROWD_MALE_01"), 0) != nullptr;
  const bool tex = FindTexture(StringHash("CAP"), 0, 0) != nullptr;
  U2LOG("crowd: %s %s; skeleton Bip02 %d, solid CROWD_MALE_01 %d, texture CAP %d", kBundle,
        s.reuse ? "not loaded (a race NIS is resident: its copies are used)" : "loaded", skel, solid, tex);
  if (!Var<void*>(kShadowTexture)) {
    if (void* t = FindTexture(StringHash("CHARACTERSHADOW"), 0, 0)) {
      Var<void*>(kShadowTexture) = t;
      s.shadowSet = true;
    }
  }
  if (!s.crowdSaved) {
    s.crowdWas = Var<int>(kCrowdEnable);
    s.crowdSaved = true;
    Var<int>(kCrowdEnable) = 1;  // the bodies are skipped without it (0x61D1C1)
  }
  return true;
}

void __cdecl CrowdPassDetour(void* view, int flags) {
  oCrowdPass(view, flags);
  // Our people belong to no scene, so the pass skips them: their shadows here, inside its effect Begin / End.
  for (uint8_t* e : s.people) Slot<ShadowFn>(e, 7)(e, nullptr, view, flags & 0x800);
}

}  // namespace

bool Add(const Vec3& at, float yawDeg, std::string* why) {
  if (Var<int>(addr::GameFlowState) != 6) {
    *why = "only in a race or free roam";
    return false;
  }
  if (static_cast<int>(s.people.size()) >= kMaxPeople) {
    *why = "20 people at most";
    return false;
  }
  if (!Prepare(why)) return false;
  if (!PoolsHaveRoom()) {
    *why = "the game's character slots are full";
    return false;
  }
  // The next spectator whose resources resolve (all of them when we loaded the bundle).
  const uint8_t* rec = nullptr;
  int k = 0;
  for (int tries = 0; tries < 12 && !rec; ++tries) {
    k = (s.next + tries) % 12;
    if (Resolves(s.buf + kRecords[k] + 0x10)) rec = s.buf + kRecords[k] + 0x10;
  }
  if (!rec) {
    *why = "no spectator resources";
    return false;
  }
  s.next = k + 1;
  alignas(16) uint8_t info[0x90];
  std::memcpy(info, rec, sizeof info);
  At<uint32_t>(info, 0x04) = 0x50484D00u + static_cast<uint32_t>(s.people.size());  // any instance hash
  // The local matrix = the world matrix (parent 0): rows x, y, z axis, then the position; z up, unit scale.
  const float yaw = yawDeg * 3.14159265f / 180.f, c = std::cos(yaw), sn = std::sin(yaw);
  const float m[16] = {c, sn, 0, 0, -sn, c, 0, 0, 0, 0, 1, 0, at.x, at.y, at.z, 1};
  std::memcpy(info + 0x10, m, sizeof m);
  uint8_t* e = MakeCharacter(1);
  if (!e) {
    *why = "out of memory";
    return false;
  }
  if (!Slot<InitFn>(e, 1)(e, nullptr, info, nullptr)) {
    Slot<DeleteFn>(e, 0)(e, nullptr, 1);
    *why = "the game refused the character";
    U2LOG("crowd: Init failed for record %X", kRecords[k]);
    return false;
  }
  // A pose: the middle of the loop range (0x40 flag) or one second in; time runs 15 frames a second (30 x 0.5).
  const int flags = At<int>(info, 0x0C), ls = At<int>(info, 0x80), le = At<int>(info, 0x84);
  const float t = (flags & 0x40) && le > ls ? (ls + le) * 0.5f / 15.f : 1.f;
  Slot<SetTimeFn>(e, 5)(e, nullptr, t);
  uint8_t* node = At<uint8_t*>(e, 0xC);
  // The crowd clips carry the person's position in the pelvis bone (EndingNis04: "crowd runs up to car"), so the
  // body can stand metres from the origin we gave ([game] 2026-11-07: "not exactly where aimed but well off
  // sometimes"; the log had origin = aim point every time). Move the origin by the pelvis's ground offset so the
  // body stands where aimed, then pose again (it re-grounds). Pelvis = bone 1: 0x431280 thiscall(e; bone, float* out)
  // ret 8 gives its world position, as Init's ground snap uses it (0x437EC9); SetLocalMatrix 0x40EFE0
  // thiscall(node; m) ret 4 [checked].
  auto BonePos = Fn<void(__fastcall*)(void*, void*, int, float*)>(0x431280);
  auto SetLocal = Fn<void(__fastcall*)(void*, void*, const float*)>(0x40EFE0);
  alignas(16) float p[4] = {};
  BonePos(e, nullptr, 1, p);
  const float dx = p[0] - at.x, dy = p[1] - at.y;
  if (dx * dx + dy * dy > 0.05f * 0.05f) {
    alignas(16) float local[16];
    std::memcpy(local, node + 0x50, sizeof local);
    local[12] -= dx;
    local[13] -= dy;
    SetLocal(node, nullptr, local);
    Slot<SetTimeFn>(e, 5)(e, nullptr, t);
    alignas(16) float q[4] = {};
    BonePos(e, nullptr, 1, q);
    U2LOG("crowd: pelvis was %.2f m off the aim point (%.2f, %.2f); after the move %.2f m", std::sqrt(dx * dx + dy * dy),
          dx, dy, std::sqrt((q[0] - at.x) * (q[0] - at.x) + (q[1] - at.y) * (q[1] - at.y)));
  }
  s.people.push_back(e);
  // Check ([game] 2026-11-07, user: the car's light "changes on further spawns"; the flare and mirror textures did
  // not change, log 01:17). Each lit person takes a 0x1C0-byte light context from the per-frame scratch pool
  // (0x401E30 at 0x61D2F0); that pool is 0x64000 bytes (0x48CD90) and a request past its end returns 0 and only
  // counts the overflow (0x401E4F..0x401E67), and car Render takes its own scratch from it too. The frame-end
  // routine 0x488800 keeps last frame's use [0x82DA7C], the most ever used [0x82DA78] and the largest overflow
  // [0x82DA74] [checked]. Logged with each person: whether the pool runs out as people are added.
  U2LOG("crowd: frame scratch pool: last frame %d KB, most %d KB of %d KB, largest overflow %d KB (with %zu people "
        "drawn before this one)",
        Var<int>(0x82DA7C) / 1024, Var<int>(0x82DA78) / 1024, 0x64000 / 1024, Var<int>(0x82DA74) / 1024,
        s.people.size() - 1);
  const float* w = reinterpret_cast<const float*>(node + 0x10);
  U2LOG("crowd: person %zu = record %X (flags %X, t %.2f s) at (%.1f %.1f %.1f) yaw %.0f: node %p model %p anim %p "
        "palette %p grounded %d bonemap %d world (%.1f %.1f %.1f)",
        s.people.size(), kRecords[k], flags, t, at.x, at.y, at.z, yawDeg, node, At<void*>(e, 0x10), At<void*>(e, 0x14),
        At<void*>(node, 0xE8), At<uint8_t>(e, 0x19), At<int>(e, 0x24), w[12], w[13], w[14]);
  return true;
}

void RemoveLast() {
  if (s.people.empty()) return;
  uint8_t* e = s.people.back();
  s.people.pop_back();
  Slot<DeleteFn>(e, 0)(e, nullptr, 1);
}

int Count() { return static_cast<int>(s.people.size()); }

void Clear() {
  // Order [research section 8]: the people (unlinks their WorldModels), the shadow texture pointer (it points into our
  // TPK), our chunks (solids before TPKs: the walker's reverse order), the buffer, then the player's crowd setting.
  while (!s.people.empty()) RemoveLast();
  if (s.shadowSet) Var<void*>(kShadowTexture) = nullptr, s.shadowSet = false;
  if (s.loaded) {
    UnloadChunks(s.buf + kLoadBegin, static_cast<int>(kLoadEnd - kLoadBegin));
    s.loaded = false;
    U2LOG("crowd: %s unloaded", kBundle);
  }
  if (s.buf) VirtualFree(s.buf, 0, MEM_RELEASE), s.buf = nullptr;
  if (s.crowdSaved) Var<int>(kCrowdEnable) = s.crowdWas, s.crowdSaved = false;
  s.reuse = false;
  s.next = 0;
}

bool Install() {
  constexpr uintptr_t kCrowdPass = 0x611060;  // cdecl(view, flags), plain ret; entry push esi; mov esi,[esp+8]; mov ecx,esi
  if (!hook::EntryIs(kCrowdPass, "\x56\x8B\x74\x24\x08\x8B\xCE\xE8", 8)) {
    U2LOG("crowd: crowd pass 0x611060 entry bytes differ (another mod?); no crowd shadows");
    return false;
  }
  return hook::Create(kCrowdPass, &CrowdPassDetour, &oCrowdPass, "crowd pass (crowd shadows)");
}

}  // namespace photomode::crowd
