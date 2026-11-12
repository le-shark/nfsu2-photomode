#include "skinslots.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "pooldiag.h"
#include "u2sdk/log.h"
#include "u2sdk/game.h"
#include "u2sdk/mem.h"

namespace photomode::skinslots {
namespace {
template <typename F>
F Fn(uintptr_t a) { return reinterpret_cast<F>(a); }

// The game's chunk walker over a buffer (0x570D70 per chunk), as crowd.cpp loads its bundle [checked there].
auto LoadChunks = Fn<void(__cdecl*)(void*, int)>(0x577AB0);
// GetTextureInfo 0x4901D0 cdecl(hash, returnDefault, includeUnloaded) (verified-in-binary.md; Unlimiter
// InGameFunctions.h:234).
auto GetTextureInfo = Fn<uint8_t*(__cdecl*)(uint32_t, int, int)>(0x4901D0);
auto StringHash = Fn<uint32_t(__cdecl*)(const char*)>(0x43DB50);
auto SetCompositeSkin = Fn<void(__fastcall*)(void*, void*, int)>(0x61C280);  // ret 4

// TPK layout (tools/tracks/tpk.py, checked on the TRACKMAP packs; the recipe: investigation agent 2026-11-11):
// 0xB3300000 { 0 (0x30 bytes), 0xB3310000 { 0x33310001 header, 0x33310002 {hash, 0} sorted ascending (binary search
// 0x488BC0), 0x33310004 records 0x7C, 0x33310005 slots 0x20 }, 0 (pad to 0x80), 0xB3320000 { 0x33320001
// {0, 0, 1, key, 0, 0}, 0 (pad to 0x80), 0x33320002 pixels from (chunk + 0x87) & ~0x7F } }. Records, slots and hashes pair by index
// (0x4919E0). The data container is matched to the header by the key (0x48FBC0(header + 0x60)).
constexpr uint32_t kTpk = 0xB3300000, kInfo = 0xB3310000, kData = 0xB3320000, kHeader = 0x33310001,
                   kHashes = 0x33310002, kRecords = 0x33310004, kSlots = 0x33310005, kDataHeader = 0x33320001,
                   kPixels = 0x33320002;
constexpr char kPath[] = "PhotoMode\\CompositionSkins.tpk";
constexpr size_t kRecord = 0x7C;

enum { kSkin, kWheel, kSpinner };
struct Tex {
  uint32_t hash;
  std::string name;
  int w, h, lw, lh;
  int kind;  // kSkin, kWheel, kSpinner
  uint32_t offset = 0, size = 0;
};

uint8_t* g_buf = nullptr;
bool g_loaded = false;
bool g_failed = false;

std::string Name(const char* kind, int k) {
  char b[32];
  std::snprintf(b, sizeof b, "PHOTOMODE_%s%d", kind, k);
  return b;
}

// One record: the game's own DUMMY_SKIN1 / DUMMY_WHEEL1 record when it is loaded and has the expected shape (copied
// whole: every flag as the game has it), else the values read from the vanilla data (agent 2026-11-11: 512 x 512 or
// 128 x 128, log2 9 / 7, +0x4A 0x20 = 32-bit, one mip). The first 0xC bytes are runtime links: zero.
void Record(uint8_t* r, const Tex& t, const uint8_t* tmpl) {
  std::memset(r, 0, kRecord);
  if (tmpl) {
    // Only the plain fields: class key / unknown (+0x28..0x2F) and the byte flags up to the scale words (+0x4B..0x67).
    // The tail (+0x68..0x7B) may hold run-time values in a loaded TextureInfo, so it stays zero, as in the TPK files.
    std::memcpy(r + 0x28, tmpl + 0x28, 8);
    std::memcpy(r + 0x4B, tmpl + 0x4B, 0x68 - 0x4B);
  }
  std::memcpy(r + 0xC, t.name.c_str(), (std::min)(t.name.size(), size_t{0x17}));
  *reinterpret_cast<uint32_t*>(r + 0x24) = t.hash;
  *reinterpret_cast<uint32_t*>(r + 0x30) = t.offset;
  *reinterpret_cast<uint32_t*>(r + 0x34) = 0xFFFFFFFFu;  // no palette (DUMMY_SKIN1's in the loaded record)
  *reinterpret_cast<uint32_t*>(r + 0x38) = t.size;
  *reinterpret_cast<uint32_t*>(r + 0x3C) = 0;
  // The top level's byte size, not w * h: texture creation copies this many bytes into level 0 (0x5CE1BF [esi+0x40],
  // shifted per mip at 0x5CE39E); DUMMY_SKIN1's loaded record holds 0x100000 here.
  *reinterpret_cast<uint32_t*>(r + 0x40) = t.size;
  *reinterpret_cast<uint16_t*>(r + 0x44) = static_cast<uint16_t>(t.w);
  *reinterpret_cast<uint16_t*>(r + 0x46) = static_cast<uint16_t>(t.h);
  r[0x48] = static_cast<uint8_t>(t.lw);
  r[0x49] = static_cast<uint8_t>(t.lh);
  r[0x4A] = 0x20;
  if (!tmpl) {
    r[0x4E] = 1;  // one mip level
    *reinterpret_cast<uint16_t*>(r + 0x62) = 256;  // the scale words as in the TRACKMAP records (tpk.py)
    *reinterpret_cast<uint16_t*>(r + 0x64) = 256;
  }
  r[0x53] = 0;             // the "used" byte GetTextureInfo sets at run time
}

// The template, when it matches what we build (else the vanilla values alone).
const uint8_t* Template(const char* name, int w, int h) {
  const uint8_t* ti = GetTextureInfo(StringHash(name), 0, 0);
  if (!ti) return nullptr;
  const bool same = *reinterpret_cast<const uint16_t*>(ti + 0x44) == w &&
                    *reinterpret_cast<const uint16_t*>(ti + 0x46) == h && ti[0x4A] == 0x20;
  char hex[kRecord * 2 + 1];
  for (size_t i = 0; i < kRecord; ++i) std::snprintf(hex + 2 * i, 3, "%02X", ti[i]);
  U2LOG("skinslots: %s record %s (%s)", name, hex, same ? "used as the template" : "not as expected: vanilla values");
  return same ? ti : nullptr;
}

void Fill(uint8_t* px, const Tex& t) {
  auto p = reinterpret_cast<uint32_t*>(px);
  if (t.kind == kWheel) {
    std::fill(p, p + t.w * t.h, 0xFF0000FFu);  // DUMMY_WHEEL1's fill (vanilla data)
    return;
  }
  if (t.kind == kSpinner) {  // painted by every load of a spinner car (CompositeSkin 0x61E040); black until then
    std::fill(p, p + t.w * t.h, 0xFF000000u);
    return;
  }
  std::fill(p, p + t.w * t.h, 0xBF000000u);  // DUMMY_SKIN1's fill and its seven 4 x 4 colour markers (vanilla data)
  const uint32_t marks[7] = {0xBFFFFFFF, 0xBFFFFF00, 0xBF00FFFF, 0xBFFF00FF, 0xBF0000FF, 0xBF00FF00, 0xBFFF0000};
  for (int k = 0; k < 7; ++k)
    for (int y = t.h - 4; y < t.h; ++y)
      for (int x = 484 + 4 * k; x < 488 + 4 * k; ++x) p[y * t.w + x] = marks[k];
}

struct Writer {
  std::vector<uint8_t> b;
  std::vector<size_t> open;
  void u32(uint32_t v) { b.insert(b.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4); }
  void zeros(size_t n) { b.insert(b.end(), n, 0); }
  void begin(uint32_t id) {
    u32(id);
    open.push_back(b.size());
    u32(0);
  }
  void end(size_t extra = 0) {  // extra: payload bytes written later, outside this vector
    const size_t at = open.back();
    open.pop_back();
    *reinterpret_cast<uint32_t*>(&b[at]) = static_cast<uint32_t>(b.size() - at - 4 + extra);
  }
};

bool Build() {
  std::vector<Tex> tex;
  for (int k = 1; k <= kCount; ++k) {
    tex.push_back({StringHash(Name("SKIN", k).c_str()), Name("SKIN", k), 512, 512, 9, 9, kSkin});
    tex.push_back({StringHash(Name("WHEEL", k).c_str()), Name("WHEEL", k), 128, 128, 7, 7, kWheel});
    // Spinner paint (user 2026-11-12: every spinner car showed the paint of the car loaded last). DUMMY_SPINNER1 is
    // 64 x 64 A8R8G8B8, one mip, in both installs (research 2026-11-12-composition-crash-paint-layers.md section 2).
    tex.push_back({StringHash(Name("SPINNER", k).c_str()), Name("SPINNER", k), 64, 64, 6, 6, kSpinner});
  }
  std::sort(tex.begin(), tex.end(), [](const Tex& a, const Tex& b) { return a.hash < b.hash; });
  uint32_t off = 0;
  for (Tex& t : tex) {
    t.offset = off;
    t.size = static_cast<uint32_t>(t.w * t.h * 4);
    off += (t.size + 0x7F) & ~0x7Fu;
  }
  const uint32_t pixelBytes = off;
  const uint8_t* skinTmpl = Template("DUMMY_SKIN1", 512, 512);
  const uint8_t* wheelTmpl = Template("DUMMY_WHEEL1", 128, 128);
  const uint8_t* spinnerTmpl = Template("DUMMY_SPINNER1", 64, 64);
  const uint32_t key = StringHash(kPath);

  Writer w;
  w.begin(kTpk);
  w.u32(0);
  w.u32(0x30);
  w.zeros(0x30);
  w.begin(kInfo);
  w.begin(kHeader);
  w.u32(5);
  char name[0x1C] = "PHOTOMODESKINS";
  w.b.insert(w.b.end(), name, name + sizeof name);
  char path[0x40] = {};
  std::memcpy(path, kPath, sizeof kPath);
  w.b.insert(w.b.end(), path, path + sizeof path);
  w.u32(key);
  w.zeros(0x18);
  w.end();
  w.begin(kHashes);
  for (const Tex& t : tex) {
    w.u32(t.hash);
    w.u32(0);
  }
  w.end();
  w.begin(kRecords);
  for (const Tex& t : tex) {
    uint8_t r[kRecord];
    Record(r, t, t.kind == kSkin ? skinTmpl : t.kind == kWheel ? wheelTmpl : spinnerTmpl);
    w.b.insert(w.b.end(), r, r + kRecord);
  }
  w.end();
  w.begin(kSlots);
  for (size_t i = 0; i < tex.size(); ++i) {  // {0, 0, 0, 5, 6, 0x15 (D3DFMT_A8R8G8B8), 0, 0} (DUMMY_SKIN1's)
    const uint32_t slot[8] = {0, 0, 0, 5, 6, 0x15, 0, 0};
    for (uint32_t v : slot) w.u32(v);
  }
  w.end();
  w.end();  // info
  const size_t padAt = w.b.size() + 8;
  w.u32(0);
  const uint32_t pad = static_cast<uint32_t>((0x80 - padAt % 0x80) % 0x80);
  w.u32(pad);
  w.zeros(pad);
  w.begin(kData);
  w.begin(kDataHeader);
  for (uint32_t v : {0u, 0u, 1u, key, 0u, 0u}) w.u32(v);
  w.end();
  // A pad chunk (id 0) after the data header, so that the pixel chunk starts on a 0x80 boundary, as in the game's files
  // (CARS\TEXTURES.BIN, TRACKMAP*.BIN: 0x33320001 0x18, 0 0x50, 0x33320002). The loader needs it: it reads the size
  // of the chunk that follows the data header and takes the pixel chunk to start where that chunk ends
  // (0x494EEA..0x494F0A). [game] 2026-11-11 without the pad no texture of the pack was attached (GetTextureInfo found
  // none of them).
  {
    const size_t at = w.b.size() + 8;  // the pad's payload
    const uint32_t padLen = static_cast<uint32_t>((0x80 - at % 0x80) % 0x80);
    w.u32(0);
    w.u32(padLen);
    w.zeros(padLen);
  }
  const size_t pixChunk = w.b.size();
  const size_t pixStart = (pixChunk + 0x87) & ~size_t{0x7F};  // the buffer is 64 KB aligned: offsets = addresses
  w.begin(kPixels);
  w.zeros(pixStart - w.b.size());
  const size_t total = pixStart + pixelBytes;
  w.end(pixelBytes);  // pixels
  w.end(pixelBytes);  // data container
  w.end(pixelBytes);  // tpk

  g_buf = static_cast<uint8_t*>(VirtualAlloc(nullptr, total, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  if (!g_buf) {
    U2LOG("skinslots: %zu bytes not available", total);
    return false;
  }
  std::memcpy(g_buf, w.b.data(), w.b.size());
  for (const Tex& t : tex) Fill(g_buf + pixStart + t.offset, t);
  LoadChunks(g_buf, static_cast<int>(total));
  const uint8_t* first = GetTextureInfo(SkinHash(1), 0, 0);
  const uint8_t* wheel = GetTextureInfo(StringHash(Name("WHEEL", 1).c_str()), 0, 0);
  const uint8_t* spinner = GetTextureInfo(StringHash(Name("SPINNER", 1).c_str()), 0, 0);
  U2LOG("skinslots: %d paint slots loaded (%zu KB in memory): PHOTOMODE_SKIN1 %p (%dx%d, D3D %p), PHOTOMODE_WHEEL1 %p, "
        "PHOTOMODE_SPINNER1 %p",
        kCount, total / 1024, first, first ? *reinterpret_cast<const uint16_t*>(first + 0x44) : 0,
        first ? *reinterpret_cast<const uint16_t*>(first + 0x46) : 0,
        first && *reinterpret_cast<uint8_t* const*>(first) ? *reinterpret_cast<void* const*>(
                                                                *reinterpret_cast<uint8_t* const*>(first) + 0x18)
                                                          : nullptr,
        wheel, spinner);
  return first && wheel && spinner;
}
}  // namespace

uint32_t SkinHash(int k) { return StringHash(Name("SKIN", k).c_str()); }

bool Ready() { return g_loaded && GetTextureInfo(SkinHash(1), 0, 0) != nullptr; }

bool Ensure() {
  if (g_loaded) {
    if (GetTextureInfo(SkinHash(1), 0, 0)) return true;
    // Not expected (the pack is ours, outside streaming): log it, leave the old buffer alone (the game may still point
    // into it) and build a fresh one.
    U2LOG("skinslots: our pack is no longer found; loading a new copy");
    g_loaded = false;
    g_buf = nullptr;
  }
  if (g_failed) return false;
  pooldiag::Check("before the paint slots");
  g_loaded = Build();
  pooldiag::Check("after the paint slots");
  if (!g_loaded) {
    g_failed = true;
    U2LOG("skinslots: not available; Composition cars cannot be painted");
  }
  return g_loaded;
}

void Apply(void* ride, int k) {
  auto r = static_cast<uint8_t*>(ride);
  SetCompositeSkin(ride, nullptr, 1);
  *reinterpret_cast<uint32_t*>(r + 0x588) = StringHash(Name("WHEEL", k).c_str());
  // The wheel and spinner hashes are used only with a composite skin (0x631F2A); the spinner then gets its own slot
  // instead of the shared DUMMY_SPINNER1 (research 2026-11-12-composition-crash-paint-layers.md section 4a).
  if (*reinterpret_cast<uint32_t*>(r + 0x584)) {
    *reinterpret_cast<uint32_t*>(r + 0x584) = SkinHash(k);
    *reinterpret_cast<uint32_t*>(r + 0x58C) = StringHash(Name("SPINNER", k).c_str());
  }
}

}  // namespace photomode::skinslots
