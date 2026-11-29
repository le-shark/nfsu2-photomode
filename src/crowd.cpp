// Composition's people (crowd.h). Every address and step: docs/research/2026-11-07-crowd-spawn-recipe.md (workspace),
// section 9 "Build recipe"; the facts are also in docs/kb/verified-in-binary.md.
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
// The Guy types: the 12 actor records (0x37040 chunks; the 0x90-byte info at +0x10 after the 8 bytes of 0x11 pad)
// [checked], mesh and clip per record (research section 7.1). 0xAFF30 is 0xAFDF0 again (CROWD_MALE_01,
// crowd_male_cheer_01_s, loop 0-95), so 11 types. Meshes named by their one texture: CROWD_MALE_01 CAP, CROWD_MALE_02
// ARMY, CROWD_FEMALE_02 FEMALE_BUNS, CROWD_FEMALE_01 DREADS.
struct Type {
  uint32_t record;
  const char* name;
};
constexpr Type kTypes[] = {
    {0xAFDF0, "Cap Guy - Cheer"},     {0xAF990, "Cap Guy - Couple"},    {0xB0070, "Cap Guy - Group Cheer"},
    {0xAFE90, "Army Guy - Cheer"},    {0xAFA30, "Army Guy - Couple"},   {0xAFFD0, "Army Guy - Group Cheer"},
    {0xAFAD0, "Buns Girl - Cheer"},   {0xAFB70, "Buns Girl - Arm Out"}, {0xAFCB0, "Buns Girl - Group Cheer"},
    {0xAFC10, "Dreads Girl - Cheer"}, {0xAFD50, "Dreads Girl - Group Cheer"},
};
constexpr int kTypeCount = static_cast<int>(sizeof kTypes / sizeof kTypes[0]);
// The four meshes and the one texture each uses (one 0x134012 entry each; research section 7.1) [checked, file walk].
struct Mesh {
  const char* solid;
  const char* texture;
};
constexpr Mesh kMeshes[] = {
    {"CROWD_MALE_01", "CAP"}, {"CROWD_MALE_02", "ARMY"}, {"CROWD_FEMALE_02", "FEMALE_BUNS"}, {"CROWD_FEMALE_01", "DREADS"}};
constexpr int kMeshCount = static_cast<int>(sizeof kMeshes / sizeof kMeshes[0]);
int WrapType(int t) { return ((t % kTypeCount) + kTypeCount) % kTypeCount; }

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
// 0x431280 thiscall(e; bone, float* out) ret 8: the bone's world position, as Init's ground snap uses it (0x437EC9);
// SetLocalMatrix 0x40EFE0 thiscall(node; m) ret 4 [checked].
auto BonePos = Fn<void(__fastcall*)(void*, void*, int, float*)>(0x431280);
auto SetLocal = Fn<void(__fastcall*)(void*, void*, const float*)>(0x40EFE0);
// WorldModel draw 0x61D150 thiscall(wm; view, flags) ret 8 (0x61D4A7) [checked].
auto DrawModel = Fn<void(__fastcall*)(void*, void*, void*, int)>(0x61D150);

constexpr uintptr_t kCrowdEnable = 0x870CD0;   // g_CrowdEnable: gates skinned bodies and the crowd pass
constexpr uintptr_t kShadowTexture = 0x827B24; // CHARACTERSHADOW TextureInfo the shadow quad uses
constexpr uintptr_t kNisFiles = 0x827C60;      // the NIS file list (sentinel = empty)
constexpr uintptr_t kNisQueued = 0x827B00;
// Pools Init takes from with no null check: SpaceNode 224, AnimCtrl 64, WorldModel 160 (shared with the game).
constexpr uintptr_t kPools[3] = {0x8A1BCC, 0x827B54, 0x8A1D08};
constexpr const char* kPoolNames[3] = {"SpaceNode", "AnimCtrl", "WorldModel"};
constexpr int kMaxPeople = 20;
// Textures. eSolid +0x19 texture count (s8), +0x2C table {hash, TextureInfo*} x count: the load bind 0x4907A0 fills
// each entry with 0x4901D0(hash, 1, 0) (0x4907AC..0x4907D7) and the body draw reads the pointer straight from it
// (0x5C5A8C..0x5C5A97) [checked]. Not found, the entry gets the default texture [0x82DB08] (0x4902AF), which is
// DEFAULTALPHA (hash 0x66994F4A, 0x48FDE0..0x48FDF3), and the draw skips every strip whose texture hash is [0x870A18]
// = that hash (0x5C5A9B..0x5C5AA4) [checked]: the body is invisible, only its blob shadow shows. The lookup walks the
// packs from the head of 0x830AF0 (0x4901E0..0x490248) while a new pack joins at the tail (0x48FCC4..0x48FCDF), so a
// texture of the same name in another pack wins [checked]; and it skips the walk when the bucket byte
// [0x833784 + (hash & 0x1FFF)] is 0 (0x4901F6..0x490205).
constexpr uintptr_t kDefaultTexture = 0x82DB08;
constexpr uintptr_t kDefaultAlphaHash = 0x870A18;
constexpr uintptr_t kTextureBuckets = 0x833784;
// The TPK's TextureInfos stay in place in our buffer: 0x494380 passes the 0x33310004 payload to 0x4919E0
// (0x4943FA..0x49441A, 0x4944A7..0x4944B0), which registers entries 0x7C bytes apart (0x491A1B), each one's hash at
// +0x24 (0x48FD51, 0x48FD6A) [checked].
constexpr uint32_t kTpk = 0xB3300000, kTpkInfo = 0xB3310000, kTpkTextures = 0x33310004;
constexpr uint32_t kTextureInfoSize = 0x7C;

// Bones of the crowd skeletons Bip02 / Bip03 (24 bones each): the index is the bone's offset in the skeleton ELF's .data
// / 16, the same order in both [checked: the symtabs of the two 0xE34009 chunks, file offsets 0x6C580 / 0x6D800]:
// 1 Pelvis (the bone Init's ground snap reads), 3 L Thigh, 6 R Thigh, 12 L Clavicle, 18 R Clavicle; the shadow's bone
// table 0x7EA1E0 for bone-map type 1 is {5, 8, 15, 21} = L Foot, R Foot, L Hand, R Hand, which fits.
constexpr int kPelvis = 1, kLThigh = 3, kRThigh = 6, kLClavicle = 12, kRClavicle = 18;

struct Person {
  uint8_t* e = nullptr;
  int type = 0;
  Vec3 at;
  float facingDeg = 0;
  float offsetDeg = 0;  // where the posed body looks, from the model's +x (measured once it is built)
  float t = 1;          // the pose: seconds into the clip
  bool ghost = false;
};

struct State {
  uint8_t* buf = nullptr;  // the whole bundle at its file offsets (the loaders work in place: kept until unloaded)
  uint32_t size = 0;       // its size
  bool loaded = false;     // our chunks are loaded (false in reuse mode)
  bool meshBad[kMeshCount] = {};  // a mesh whose texture could not be made ours: its types are not offered
  bool reuse = false;      // an NIS of the race was resident: its resources are used, nothing loaded
  std::vector<Person> people;
  uint32_t serial = 0;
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
  s.size = ok ? size : 0;
  return ok;
}

// Which part of a type does not resolve: "" when all do.
std::string Unresolved(const uint8_t* info) {
  void* bank = nullptr;
  int idx = 0;
  std::string missing;
  if (!FindSkeleton(*reinterpret_cast<const uint32_t*>(info + 0x70))) missing += " skeleton";
  if (FindAnim(*reinterpret_cast<const uint32_t*>(info + 0x6C), &bank, &idx) != 1) missing += " clip";
  if (!FindSolid(*reinterpret_cast<const uint32_t*>(info + 0x50), 0)) missing += " mesh";
  return missing;
}

bool InBuffer(const void* p) {
  const auto* b = static_cast<const uint8_t*>(p);
  return s.buf && b >= s.buf && b < s.buf + s.size;
}

// Our TextureInfo with this hash: the TPKs' 0x33310004 arrays inside the load range (chunk = id, size, payload;
// containers have the top bit set) [checked, file walk: one texture per TPK].
uint8_t* OurTexture(uint32_t hash) {
  auto walk = [](uint32_t begin, uint32_t end, uint32_t id, auto&& each) {
    for (uint32_t o = begin; o + 8 <= end;) {
      const uint32_t cid = At<uint32_t>(s.buf, o), sz = At<uint32_t>(s.buf, o + 4);
      if (o + 8 + sz > end) break;
      if (cid == id && each(o + 8, o + 8 + sz)) return true;
      o += 8 + sz;
    }
    return false;
  };
  uint8_t* found = nullptr;
  walk(kLoadBegin, kLoadEnd, kTpk, [&](uint32_t b, uint32_t e) {
    return walk(b, e, kTpkInfo, [&](uint32_t b2, uint32_t e2) {
      return walk(b2, e2, kTpkTextures, [&](uint32_t b3, uint32_t e3) {
        for (uint32_t t = b3; t + kTextureInfoSize <= e3; t += kTextureInfoSize)
          if (At<uint32_t>(s.buf, t + 0x24) == hash) return found = s.buf + t, true;
        return false;
      });
    });
  });
  return found;
}

// After our load: every crowd mesh must draw with our own texture. An entry left on the default (DEFAULTALPHA: an
// invisible body) or bound to another pack's texture of the same name is pointed at ours, as the game's own repoint
// 0x4907E0 writes entry +4 (0x490800..0x49082B) [checked]. Nothing to undo before the unload: 0x577B10 unloads the
// solids before the TPKs (reverse file order), and the solid unload 0x493F20 never reads the texture table
// (0x493F20..0x49405B: platform data, hash table, eModels, unlink) [checked]; a pack unload repoints only entries whose
// TextureInfo +0x68 is that pack (0x490870..0x490886) [checked], and ours stay in our pack until our solids are gone.
void CheckTextures() {
  const auto defaultTexture = Var<uint8_t*>(kDefaultTexture);
  const uint32_t defaultAlpha = Var<uint32_t>(kDefaultAlphaHash);
  for (int m = 0; m < kMeshCount; ++m) {
    s.meshBad[m] = false;
    auto* solid = static_cast<uint8_t*>(FindSolid(StringHash(kMeshes[m].solid), 0));
    if (!solid || !InBuffer(solid)) {
      s.meshBad[m] = true;
      U2LOG("crowd: mesh %s %s: its types are not offered", kMeshes[m].solid, solid ? "is another file's copy" : "not found");
      continue;
    }
    const int count = static_cast<int8_t>(At<uint8_t>(solid, 0x19));
    auto* table = At<uint8_t*>(solid, 0x2C);
    for (int i = 0; i < count && table; ++i) {
      const uint32_t hash = At<uint32_t>(table, i * 8);
      auto* ti = At<uint8_t*>(table, i * 8 + 4);
      const bool isDefault = !ti || ti == defaultTexture || At<uint32_t>(ti, 0x24) == defaultAlpha;
      const bool ours = ti && InBuffer(ti) && !isDefault;
      bool repointed = false;
      if (!ours) {
        if (uint8_t* mine = OurTexture(hash)) {
          At<uint8_t*>(table, i * 8 + 4) = mine;
          repointed = true;
        } else {
          s.meshBad[m] = true;
        }
      }
      U2LOG("crowd: mesh %s texture %s (hash %08X) %p: in our file %s, DEFAULTALPHA %s, repointed %s, bucket byte %u%s",
            kMeshes[m].solid, kMeshes[m].texture, hash, static_cast<void*>(ti), ours ? "yes" : "no",
            isDefault ? "yes" : "no", repointed ? "yes" : "no", Var<uint8_t>(kTextureBuckets + (hash & 0x1FFF)),
            s.meshBad[m] ? "; not ours and not found in our file: its types are not offered" : "");
    }
  }
}

bool MeshBad(uint32_t solidHash) {
  for (int m = 0; m < kMeshCount; ++m)
    if (s.meshBad[m] && StringHash(kMeshes[m].solid) == solidHash) return true;
  return false;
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
  if (!s.reuse) {
    LoadChunks(s.buf + kLoadBegin, static_cast<int>(kLoadEnd - kLoadBegin));
    s.loaded = true;
  }
  const bool skel = FindSkeleton(StringHash("Bip02")) != nullptr;
  const bool solid = FindSolid(StringHash("CROWD_MALE_01"), 0) != nullptr;
  const bool tex = FindTexture(StringHash("CAP"), 0, 0) != nullptr;
  U2LOG("crowd: %s %s; skeleton Bip02 %d, solid CROWD_MALE_01 %d, texture CAP %d", kBundle,
        s.reuse ? "not loaded (a race NIS is resident: its copies are used)" : "loaded", skel, solid, tex);
  if (s.loaded) CheckTextures();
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

float Wrap180(float d) {
  while (d > 180) d -= 360;
  while (d <= -180) d += 360;
  return d;
}
Vec3 Bone(uint8_t* e, int i) {
  alignas(16) float p[4] = {};
  BonePos(e, nullptr, i, p);
  return {p[0], p[1], p[2]};
}

// Where the posed body looks: the skeleton's right (R minus L, thighs and clavicles together) turned a quarter left
// about z up, i.e. up x right (the world is z up with headings counter-clockwise from +x, as the cars' [game]
// 2026-11-08).
float BodyFacingDeg(uint8_t* e) {
  const Vec3 l1 = Bone(e, kLThigh), r1 = Bone(e, kRThigh), l2 = Bone(e, kLClavicle), r2 = Bone(e, kRClavicle);
  const float rx = (r1.x - l1.x) + (r2.x - l2.x), ry = (r1.y - l1.y) + (r2.y - l2.y);
  return std::atan2(rx, -ry) * 57.29578f;
}

// Pose and stand person p at p.at facing p.facingDeg. The keep-on-ground step (UpdateTimeStep 0x436050 via SetTime) sets
// e+0x20 to the ground height under the pelvis, smoothed half / half with the last one when e+0x19 != 0 (0x4361D2..
// 0x4361FC), and moves the local z by height - pelvis z + 0.05 (0x436200..0x436216) [checked]: e+0x19 is cleared first,
// so a person moved to other ground takes its height at once. The crowd clips carry the position in the pelvis bone
// (EndingNis04: "crowd runs up to car"; [game] 2026-11-07 bodies stood metres off): the origin then moves by the pelvis's
// ground offset and the pose is redone ([game] 2026-11-07: 0.00 m after it).
void Pose(Person& p, bool log) {
  uint8_t* e = p.e;
  uint8_t* node = At<uint8_t*>(e, 0xC);
  const float yaw = (p.facingDeg - p.offsetDeg) / 57.29578f, c = std::cos(yaw), sn = std::sin(yaw);
  alignas(16) float m[16] = {c, sn, 0, 0, -sn, c, 0, 0, 0, 0, 1, 0, p.at.x, p.at.y, p.at.z, 1};
  At<uint8_t>(e, 0x19) = 0;
  SetLocal(node, nullptr, m);
  Slot<SetTimeFn>(e, 5)(e, nullptr, p.t);
  const Vec3 pelvis = Bone(e, kPelvis);
  const float dx = pelvis.x - p.at.x, dy = pelvis.y - p.at.y;
  if (dx * dx + dy * dy > 0.05f * 0.05f) {
    alignas(16) float local[16];
    std::memcpy(local, node + 0x50, sizeof local);
    local[12] -= dx;
    local[13] -= dy;
    At<uint8_t>(e, 0x19) = 0;
    SetLocal(node, nullptr, local);
    Slot<SetTimeFn>(e, 5)(e, nullptr, p.t);
  }
  if (log) {
    const Vec3 q = Bone(e, kPelvis);
    U2LOG("crowd: %s at (%.1f %.1f %.1f) facing %.0f: pelvis was %.2f m off, now %.2f m; body looks %.0f (model yaw %.0f)",
          kTypes[p.type].name, p.at.x, p.at.y, p.at.z, p.facingDeg, std::sqrt(dx * dx + dy * dy),
          std::sqrt((q.x - p.at.x) * (q.x - p.at.x) + (q.y - p.at.y) * (q.y - p.at.y)), BodyFacingDeg(e),
          p.facingDeg - p.offsetDeg);
  }
}

void HideFromBodyPass(Person& p) {
  // The game's body pass 0x61D4B0 skips a WorldModel with +0x10 == 0 (0x61D4F3..0x61D4F8; its ctor 0x61D050 sets 1)
  // [checked]: a ghost draws only where SubmitGhosts calls its draw.
  if (p.e)
    if (uint8_t* wm = At<uint8_t*>(p.e, 0x10)) At<int>(wm, 0x10) = p.ghost ? 0 : 1;
}

// A character of p.type, built and posed (p.e set). False with a reason.
bool Build(Person& p, std::string* why) {
  if (!Prepare(why)) return false;
  if (!PoolsHaveRoom()) return *why = "the game's character slots are full", false;
  const uint8_t* rec = s.buf + kTypes[p.type].record + 0x10;
  const std::string missing = Unresolved(rec);
  if (!missing.empty() || (s.loaded && MeshBad(At<uint32_t>(const_cast<uint8_t*>(rec), 0x50)))) {
    U2LOG("crowd: %s (record %X) not available: %s", kTypes[p.type].name, kTypes[p.type].record,
          missing.empty() ? "its mesh's texture is not ours" : ("not found:" + missing).c_str());
    return *why = "this type is not available here", false;
  }
  alignas(16) uint8_t info[0x90];
  std::memcpy(info, rec, sizeof info);
  At<uint32_t>(info, 0x04) = 0x50484D00u + (s.serial++ & 0xFF);  // any instance hash
  // The local matrix = the world matrix (parent 0): rows x, y, z axis, then the position; z up, unit scale.
  const float yaw = p.facingDeg / 57.29578f, c = std::cos(yaw), sn = std::sin(yaw);
  const float m[16] = {c, sn, 0, 0, -sn, c, 0, 0, 0, 0, 1, 0, p.at.x, p.at.y, p.at.z, 1};
  std::memcpy(info + 0x10, m, sizeof m);
  uint8_t* e = MakeCharacter(1);
  if (!e) return *why = "out of memory", false;
  if (!Slot<InitFn>(e, 1)(e, nullptr, info, nullptr)) {
    Slot<DeleteFn>(e, 0)(e, nullptr, 1);
    U2LOG("crowd: Init failed for record %X", kTypes[p.type].record);
    return *why = "the game refused the character", false;
  }
  // A pose: the middle of the loop range (0x40 flag) or one second in; time runs 15 frames a second (30 x 0.5).
  const int flags = At<int>(info, 0x0C), ls = At<int>(info, 0x80), le = At<int>(info, 0x84);
  p.t = (flags & 0x40) && le > ls ? (ls + le) * 0.5f / 15.f : 1.f;
  p.e = e;
  // Which way the body looks was not known from the data (the spike's open point), so it is measured on the posed
  // skeleton at model yaw = facing; the difference is this type's offset, and the pose is redone with it.
  p.offsetDeg = 0;
  Pose(p, false);
  p.offsetDeg = Wrap180(BodyFacingDeg(e) - p.facingDeg);
  U2LOG("crowd: %s (record %X, flags %X, t %.2f s): its body looks %+.0f deg from the model's +x", kTypes[p.type].name,
        kTypes[p.type].record, flags, p.t, p.offsetDeg);
  Pose(p, true);
  HideFromBodyPass(p);
  return true;
}

void Destroy(Person& p) {
  if (p.e) Slot<DeleteFn>(p.e, 0)(p.e, nullptr, 1);
  p.e = nullptr;
}

void __cdecl CrowdPassDetour(void* view, int flags) {
  oCrowdPass(view, flags);
  // Our people belong to no scene, so the pass skips them: their shadows here, inside its effect Begin / End.
  for (Person& p : s.people)
    if (p.e) Slot<ShadowFn>(p.e, 7)(p.e, nullptr, view, flags & 0x800);
}

}  // namespace

int TypeCount() { return kTypeCount; }
std::string TypeName(int type) { return kTypes[WrapType(type)].name; }

int Add(const Vec3& at, float facingDeg, int type, std::string* why) {
  if (Var<int>(addr::GameFlowState) != 6) return *why = "only in free roam", -1;
  if (static_cast<int>(s.people.size()) >= kMaxPeople) return *why = "20 people at most", -1;
  Person p;
  p.type = WrapType(type);
  p.at = at;
  p.facingDeg = Wrap180(facingDeg);
  if (!Build(p, why)) return -1;
  s.people.push_back(p);
  return static_cast<int>(s.people.size()) - 1;
}

int Count() { return static_cast<int>(s.people.size()); }
int TypeOf(int i) { return i >= 0 && i < Count() ? s.people[i].type : 0; }
Vec3 PosOf(int i) { return i >= 0 && i < Count() ? s.people[i].at : Vec3{}; }
float FacingOf(int i) { return i >= 0 && i < Count() ? s.people[i].facingDeg : 0.f; }

void Place(int i, const Vec3& at, float facingDeg) {
  if (i < 0 || i >= Count() || !s.people[i].e) return;
  Person& p = s.people[i];
  p.at = at;
  p.facingDeg = Wrap180(facingDeg);
  Pose(p, false);
}

bool SetType(int i, int type, std::string* why) {
  if (i < 0 || i >= Count()) return false;
  Person n = s.people[i];
  n.e = nullptr;
  n.type = WrapType(type);
  Destroy(s.people[i]);  // first: its slots go back to the pools
  if (Build(n, why)) {
    s.people[i] = n;
    return true;
  }
  // Back to the old type where it stood (its resources resolved a moment ago)
  std::string ignored;
  if (!Build(s.people[i], &ignored)) s.people.erase(s.people.begin() + i);
  return false;
}

void Remove(int i) {
  if (i < 0 || i >= Count()) return;
  Destroy(s.people[i]);
  s.people.erase(s.people.begin() + i);
}

void SetGhost(int i, bool ghost) {
  if (i < 0 || i >= Count()) return;
  s.people[i].ghost = ghost;
  HideFromBodyPass(s.people[i]);
}

bool HasGhost() {
  for (const Person& p : s.people)
    if (p.ghost && p.e) return true;
  return false;
}

// As the body pass calls it (0x61D5F6..0x61D5FD): LOD, lighting, then 0x5C5930 queues the strips into the shared
// texture-bucket lists 0x870D30 / 0x8712F0 (0x5CEB30), which the flush 0x5CF420 draws [checked]. Render3D gives the body
// pass and the car pass the same view (esi: 0x5CB278, 0x5CB329) and the bodies flags ebx = 0 [checked], so composite's
// car view serves.
void SubmitGhosts(void* view) {
  for (Person& p : s.people)
    if (p.ghost && p.e)
      if (uint8_t* wm = At<uint8_t*>(p.e, 0x10)) DrawModel(wm, nullptr, view, 0);
}

void SubmitPlaced(void* view) {
  for (Person& p : s.people)
    if (!p.ghost && p.e)
      if (uint8_t* wm = At<uint8_t*>(p.e, 0x10)) DrawModel(wm, nullptr, view, 0);
}

void Clear() {
  // Order [research section 8]: the people (unlinks their WorldModels), the shadow texture pointer (it points into our
  // TPK), our chunks (solids before TPKs: the walker's reverse order), the buffer, then the player's crowd setting.
  for (Person& p : s.people) Destroy(p);
  s.people.clear();
  if (s.shadowSet) Var<void*>(kShadowTexture) = nullptr, s.shadowSet = false;
  if (s.loaded) {
    UnloadChunks(s.buf + kLoadBegin, static_cast<int>(kLoadEnd - kLoadBegin));
    s.loaded = false;
    U2LOG("crowd: %s unloaded", kBundle);
  }
  if (s.buf) VirtualFree(s.buf, 0, MEM_RELEASE), s.buf = nullptr;
  s.size = 0;
  for (bool& b : s.meshBad) b = false;
  if (s.crowdSaved) Var<int>(kCrowdEnable) = s.crowdWas, s.crowdSaved = false;
  s.reuse = false;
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
