#pragma once
// Magazine (user 2026-11-08): the photo as a cover of one of the game's career magazines and DVDs, the masthead and
// cover lines over it, the photo cropped to the cover's shape. Pure parts here (unit-tested); file reading and the
// game's strings in magazine.cpp.
//
// The game's own data, read from the install at run time (never copied, never written) [checked 2026-11-08, static decode
// of the installed files, nothing tested in game when written]:
// - FRONTEND\MAGAZINES_FRONTEND.BIN (exe string 0x79ACC8, loaded at 0x510CA8): 16 cover records of 0x68 bytes from file
//   offset 0x1110. Record: +0x04 key = bStringHash("MAGAZINE_SETUP_<code>") (the career's cover ids, enums.txt
//   MAGAZINE_SETUP_CAE 0x601417C3 ...), +0x0C counts {backgrounds, mastheads, models, extras, cameras, 1}, +0x24
//   background hashes [3], +0x30 masthead hashes [2], +0x38 model hashes [5], +0x4C extra (cover line) hashes [3],
//   +0x58 camera ids [3] (MAGAZINES_SHOWCASE.BIN records), +0x64 a hash. Every texture hash in the 16 records names a
//   texture of the streaming pack below (CAE: CAE_BG_01..03, CAE_MASTHEAD_01/02, CAE_CRYSTAL/HEIDI/LAYLA_01, CAE_XT_01
//   x3), and the counts match the filled slots in all 16.
// - FRONTEND\MAGAZINES_STREAMING_HIGH.BIN (exe string 0x7993FC, the stream-pack table at 0x7FA293): a streaming texture
//   pack "Global\Magazines_Streaming_HIGH.tpk", index chunk 0x33310003 of {hash, file offset, size, decoded size, flags}
//   x 124 (tools/binarius/check_tpk.py, the game reads it at 0x4943EB); each entry one JDLZ stream that decodes to the
//   pixels, the 0x7C texture record and a 0x20 slot. Every masthead and extra is 512 x 512 DXT3 (record +0x4A = 0x24).
// - The cover is the top-left 335 x 430 texels of those 512 x 512 textures: ten of the 16 backgrounds fill exactly
//   (0,0)-(335,430), the mastheads and extras stay inside it, and an extra continues where its masthead stops (IT
//   masthead rows 0..94, IT_XT from row 95; RSU masthead 0..87, its extras below). The in-game shoot frames the same
//   window: UI_ShowCase_Preview.fng's GROUP_MASK leaves a 335 x 430-unit hole (refs/data/fng_json; verified-in-binary.md
//   "Showcase crop mask"), MAGAZINEMAST (512 x 512 units) at its left edge.
// - How the game picks a cover's layers [checked]: 0x5105C0 thiscall(record + 4, out*) draws each one at random on its
//   own: out[0] = background[rand % n] (+0x24), out[1] = masthead[rand % n] (+0x30), out[2] = model (+0x38), out[3] =
//   extra (+0x4C), out[4] = camera (+0x58); a count of 0 or 1 takes slot 0 (0x43C1C0 is the game's rand % n). So a
//   masthead goes with any of the record's extras, and a record without extras has none (slot 0 is empty). Our list:
//   every distinct masthead x extra pair (ParseCovers).
// - How the game draws a cover [checked]: 0x523BC0 thiscall(0x863780; back, mast, model, extra) stores the four hashes
//   at 0x863790..0x86379C and streams them in (0x494D30); the front-end cover screen then lays them on its objects with
//   FEngSetTextureHash 0x495400: MagazineBack (0x54B0EF, UI_MagazineBack.fng, its own package under the 3D car),
//   MagazineMast / MagazineChick / MagazineExtra (0x55B3DD..0x55B490, UI_MagazineReward.fng), each hidden (0x4954C0)
//   when its hash is 0. All four objects are 512 x 512 units at (84, 35), the same frame as the shoot preview's
//   MAGAZINEMAST, so every layer uses the same 335 x 430 window. In UI_MagazineReward the three share z = 500 and are
//   listed MAGAZINEEXTRA, MAGAZINECHICK, MAGAZINEMAST; equal z draws in list order (verified-in-binary.md "FE draw
//   order"), so bottom to top: background, car, extra, model, masthead. The shoot preview agrees (MAGAZINEEXTRA z 286
//   behind MAGAZINEMAST z 276).
// - The models are 512 x 512 with alpha: DXT3, or 8-bit palettised (+0x4A = 0x08; STF_ANNA_01, STF_JAMIE_01: 512 x 512
//   indices then 256 BGRA entries, alpha 0..254; the BGRA order checked by eye on the decoded picture). Some run below
//   row 430 (CAE_CRYSTAL_01 to row 512): the window crops them, as the reward screen's black bands do.
// Names: the career's own titles, MAGAZINE_SETUP_<code>_TITLE (language strings; English kept for a missing string).
// Models: the game shows no names; the row uses the texture's own (CAE_CRYSTAL_01 -> "Crystal", IT_ANNA_HEIDI_01 ->
// "Anna & Heidi").
// - Scale and placement are the same for every layer [checked 2026-11-08]: all 124 textures of the pack have the same
//   record apart from the format (512 x 512, log2 9 / 9, one mip level, the same offset / scale / scroll fields; the
//   8-bit ones hold a full 512 x 512 index block), MagazineExtra / Chick / Mast in UI_MagazineReward are all 512 x 512
//   units at (84, 35) with UV (0,0)-(1,1) and an INIT script without tracks, and FEngSetTextureHash 0x495400 ->
//   0x50C990 only stores the hash at obj+0x24 and marks it changed (0x50C9A1..0x50C9A4): no size from the texture. So
//   the Stuff models are as large as the game draws them.
// - Background (user 2026-11-08): the game draws its covers in the front end, the car alone over UI_MagazineBack. Our
//   photo is the whole scene, so the player's car is cut out of it with a second, car-only render into the stencil
//   (composite.h SetMask) and the background drawn where the stencil is clear (photomode.cpp DrawBackdrop). The
//   backgrounds are DXT1, DXT3 or 8-bit; within the window they are opaque but for the last column of the 334-wide ones,
//   which takes its left neighbour (OpaqueFromLeft).
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace photomode::magazine {

constexpr int kCoverW = 335, kCoverH = 430;  // texels of a 512 x 512 cover texture
constexpr int kTexSize = 512;
constexpr size_t kRecordsAt = 0x1110, kRecordSize = 0x68;
constexpr int kRecords = 16;
// MAGAZINES_SHOWCASE.BIN (exe string 0x78F9A8, loaded at 0x499ED8): the in-world shoot's covers [checked 2026-11-10,
// static decode]: chunk 0x30231 with 14 records of 0x38 bytes from file offset 0xC90 (count 14 at +0x10). Record: +0x04
// key = bStringHash("MAGAZINE_SETUP_<code>"), +0x0C masthead count (2), +0x14 camera count (3), +0x1C masthead hashes
// [2], +0x28 camera ids [3], +0x34 a hash. No extras, models or backgrounds.
constexpr size_t kShootRecordsAt = 0xC90, kShootRecordSize = 0x38;
constexpr int kShootRecords = 14;
// Which pack a cover's textures are in: the two "MAGAZINES" packs are not two detail levels but two sets. The pack
// table 0x7FA294 holds [0] FRONTEND\MAGAZINES_STREAMING_HIGH.BIN and [1] ..._LOW.BIN; the front-end cover screen
// opens [0] (0x510940 thiscall(0x863780; 0, 0) at 0x565873), the in-world shoot [1] (thiscall(0x8364F4; 1, 1) at
// 0x499E6C) [checked]. LOW holds the 28 shoot mastheads (AM .. USZ), HIGH the front-end covers' 124 textures. Both
// hold a texture of hash FDAF89C9 (BB_MASTHEAD_01) with different pictures: "Bayview's Best" in LOW, "Blacktop Bandits"
// in HIGH; so a cover looks its textures up in its own pack only.
enum Pack { kPackFrontEnd = 0, kPackShoot = 1 };

inline uint32_t StringHash(const char* s) {  // bStringHash 0x43DB50
  uint32_t h = 0xFFFFFFFFu;
  for (; *s; ++s) h = h * 33u + static_cast<uint8_t>(*s);
  return h;
}

// The career's cover codes in each file's order (MAGAZINE_SETUP_<code>; each key found at its record), their English
// titles (the language file's MAGAZINE_SETUP_<code>_TITLE, docs unused-strings.txt) and whether the career calls the
// cover a DVD. The career's cover events (GLOBALB.BUN, 30 records of 0x40 from file offset 0x75F988: name "DVD_n" or
// "SHOW_n_PICTURE", key at +0x28) carry a type byte at +0x24: 1 shoot magazine, 2 shoot DVD, 3 front-end magazine,
// 4 front-end DVD; the game counts 1 / 3 as magazines and 2 / 4 as DVDs (0x510BB2..0x510BC8) and names them "Magazine
// %d" (0x79ACB4) or "DVD %d" (0x79ACC0) by it (0x510BD2..0x510C15) [checked]. Types 3 / 4 are exactly the 16 records
// of MAGAZINES_FRONTEND.BIN, 1 / 2 exactly the 14 of MAGAZINES_SHOWCASE.BIN. The DVD bodies agree ("^^DVD cover
// awarded for building a N Star Car!"). A DVD has the same shape: the same 512 x 512 textures, the same 335 x 430
// window (the shoot's UI_ShowCase_Preview mask is shared by all its covers; every DVD masthead stays within 335 wide,
// as the magazines' do).
struct Title {
  const char* code;
  const char* english;
  bool dvd;
};
inline const Title* Titles() {
  static const Title t[kRecords] = {
      {"CAE", "Car Audio and Electronics", false}, {"EGT", "Elaborare", false},
      {"IT", "Import Tuner", false},               {"SP", "Spoiler", false},
      {"SSC", "Sports Compact Car", false},        {"STF", "Stuff Magazine", false},
      {"SS", "Super Street", false},               {"GTF", "GTI Magazine", false},
      {"GTFIN", "GTI Magazine", false},            {"ST", "Street Tuner", false},
      {"SWT", "Swiss Tuner Magazine", false},      {"BB_1", "Blacktop Bandits", true},
      {"FOTF", "Four on the Floor", true},         {"MTTM", "Modified to the Max", true},
      {"SAS", "Slammed & Stretched", true},        {"RSU", "Racing Street Unleashed", true}};
  return t;
}
inline const Title* ShootTitles() {
  static const Title t[kShootRecords] = {
      {"AM", "AutoMaxx Magazine", false},     {"AMT", "Auto Motor", false},
      {"CAF", "Chrom & Flammen", false},      {"H4", "Hot 4's", false},
      {"MT", "Maxi Tuning", false},           {"PM", "Power Magazine", false},
      {"SC", "Street Car Magazine", false},   {"SCNORWAY", "Street Car Magazine", false},
      {"TUR", "Turbo", false},                {"BB", "Bayview's Best", true},
      {"BW", "Burning Wheels", true},         {"SD3", "Speed Demons 3", true},
      {"SFTS", "Straight From the Streets IV", true}, {"USZ", "Underground Speed Zone", true}};
  return t;
}

// One cover of the Magazine row: a masthead and maybe an extra (texture hashes in the streaming pack), and the record's
// models for the Cover Model row.
struct Cover {
  const Title* title = nullptr;
  int pack = kPackFrontEnd;  // where its textures are (Pack)
  int record = 0;    // index into its table (Titles() or ShootTitles())
  int variant = 0;   // 0-based among the record's covers
  uint32_t mast = 0, extra = 0;
  std::vector<uint32_t> models;
  std::vector<uint32_t> backgrounds;
};

inline uint32_t U32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}

// The distinct non-zero hashes of n slots (n 0 or 1: slot 0 only, as the game's pick).
inline std::vector<uint32_t> Distinct(const uint8_t* slots, uint32_t n) {
  std::vector<uint32_t> out;
  for (uint32_t i = 0; i < (n > 1 ? n : 1); ++i) {
    const uint32_t h = U32(slots + 4 * i);
    bool seen = !h;
    for (uint32_t x : out) seen = seen || x == h;
    if (!seen) out.push_back(h);
  }
  return out;
}

// The covers of MAGAZINES_FRONTEND.BIN, in file order: every distinct masthead x extra pair of a record (masthead
// first); a record whose key is not its code's is left out.
inline std::vector<Cover> ParseCovers(const uint8_t* d, size_t size) {
  std::vector<Cover> out;
  for (int r = 0; r < kRecords; ++r) {
    const size_t o = kRecordsAt + r * kRecordSize;
    if (o + kRecordSize > size) break;
    const uint8_t* p = d + o;
    const std::string label = std::string("MAGAZINE_SETUP_") + Titles()[r].code;
    if (U32(p + 0x04) != StringHash(label.c_str())) continue;
    const uint32_t nBack = U32(p + 0x0C), nMast = U32(p + 0x10), nModel = U32(p + 0x14), nExtra = U32(p + 0x18);
    if (nBack > 3 || nMast > 2 || nModel > 5 || nExtra > 3) continue;
    const std::vector<uint32_t> masts = Distinct(p + 0x30, nMast), models = Distinct(p + 0x38, nModel),
                                backs = Distinct(p + 0x24, nBack);
    std::vector<uint32_t> extras = Distinct(p + 0x4C, nExtra);
    if (extras.empty()) extras.push_back(0);
    int variant = 0;
    for (uint32_t m : masts)
      for (uint32_t x : extras) {
        Cover c;
        c.title = &Titles()[r];
        c.record = r;
        c.variant = variant++;
        c.mast = m;
        c.extra = x;
        c.models = models;
        c.backgrounds = backs;
        out.push_back(c);
      }
  }
  return out;
}

// The covers of MAGAZINES_SHOWCASE.BIN, in file order: each distinct masthead of a record (no extras, models,
// backgrounds); textures in the shoot pack. A record whose key is not its code's is left out.
inline std::vector<Cover> ParseShootCovers(const uint8_t* d, size_t size) {
  std::vector<Cover> out;
  for (int r = 0; r < kShootRecords; ++r) {
    const size_t o = kShootRecordsAt + r * kShootRecordSize;
    if (o + kShootRecordSize > size) break;
    const uint8_t* p = d + o;
    const std::string label = std::string("MAGAZINE_SETUP_") + ShootTitles()[r].code;
    if (U32(p + 0x04) != StringHash(label.c_str())) continue;
    const uint32_t nMast = U32(p + 0x0C);
    if (nMast > 2) continue;
    int variant = 0;
    for (uint32_t m : Distinct(p + 0x1C, nMast)) {
      Cover c;
      c.title = &ShootTitles()[r];
      c.pack = kPackShoot;
      c.record = r;
      c.variant = variant++;
      c.mast = m;
      out.push_back(c);
    }
  }
  return out;
}

// A model's row name from its texture's name and its masthead's: the part between the magazine's prefix and the number,
// words joined with " & " ("CAE_CRYSTAL_01" with "CAE_MASTHEAD_01" -> "Crystal"; "SS_CRYSTAL_ALEX_01" -> "Crystal &
// Alex"). Empty when the names do not fit that pattern.
inline std::string ModelLabel(const std::string& model, const std::string& mast) {
  const size_t m = mast.find("MASTHEAD");
  if (m == std::string::npos) return "";
  const std::string prefix = mast.substr(0, m);
  if (model.compare(0, prefix.size(), prefix) != 0) return "";
  std::string core = model.substr(prefix.size());
  const size_t last = core.find_last_of('_');
  if (last != std::string::npos && last + 1 < core.size() && core.find_first_not_of("0123456789", last + 1) == std::string::npos)
    core = core.substr(0, last);
  std::string out;
  bool start = true;
  for (char ch : core) {
    if (ch == '_') {
      out += " & ";
      start = true;
      continue;
    }
    out += start ? ch : static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
    start = false;
  }
  return out;
}

// The streaming pack's index chunk 0x33310003 (nested chunks: id, size; ids with the top bit hold children).
struct PackEntry {
  uint32_t hash, offset, size, decodedSize;
};
inline bool FindChunk(const uint8_t* d, size_t off, size_t end, uint32_t id, size_t* at, uint32_t* len) {
  while (off + 8 <= end) {
    const uint32_t c = U32(d + off), s = U32(d + off + 4);
    if (s > end - off - 8) return false;
    if (c == id) return *at = off + 8, *len = s, true;
    if ((c & 0x80000000u) && FindChunk(d, off + 8, off + 8 + s, id, at, len)) return true;
    off += 8 + s;
  }
  return false;
}
inline std::vector<PackEntry> ParsePackIndex(const uint8_t* d, size_t size) {
  std::vector<PackEntry> out;
  size_t at;
  uint32_t len;
  if (!FindChunk(d, 0, size, 0x33310003u, &at, &len)) return out;
  for (uint32_t k = 0; k + 0x18 <= len; k += 0x18)
    out.push_back({U32(d + at + k), U32(d + at + k + 4), U32(d + at + k + 8), U32(d + at + k + 12)});
  return out;
}

// A decoded entry: pixels, then the 0x7C texture record, then a 0x20 slot (check_tpk.py). Width / height / format of
// the record: +0x44, +0x46 u16, +0x4A u8 (0x24 = DXT3).
// Also the name (+0x0C, 24 characters).
struct TexInfo {
  int w = 0, h = 0, format = 0;
  std::string name;
};
inline bool EntryInfo(const std::vector<uint8_t>& dec, TexInfo* t) {
  if (dec.size() < 0x9C) return false;
  const uint8_t* rec = dec.data() + dec.size() - 0x9C;
  uint16_t w, h;
  std::memcpy(&w, rec + 0x44, 2);
  std::memcpy(&h, rec + 0x46, 2);
  t->w = w;
  t->h = h;
  t->format = rec[0x4A];
  const char* n = reinterpret_cast<const char*>(rec + 0x0C);
  t->name.assign(n, strnlen(n, 24));
  return true;
}

// DXT1 -> RGBA (straight alpha); w and h multiples of 4, blocks w*h/2 bytes. Colour 0 <= colour 1 is the three-colour
// mode with a transparent black fourth entry.
inline void DecodeDxt1(const uint8_t* blocks, int w, int h, uint8_t* rgba) {
  for (int by = 0; by < h / 4; ++by)
    for (int bx = 0; bx < w / 4; ++bx) {
      const uint8_t* b = blocks + (static_cast<size_t>(by) * (w / 4) + bx) * 8;
      uint16_t c0, c1;
      std::memcpy(&c0, b, 2);
      std::memcpy(&c1, b + 2, 2);
      uint8_t pal[4][4];
      auto expand = [](uint16_t c, uint8_t* o) {
        o[0] = static_cast<uint8_t>(((c >> 11) & 31) * 255 / 31);
        o[1] = static_cast<uint8_t>(((c >> 5) & 63) * 255 / 63);
        o[2] = static_cast<uint8_t>((c & 31) * 255 / 31);
        o[3] = 255;
      };
      expand(c0, pal[0]);
      expand(c1, pal[1]);
      for (int k = 0; k < 3; ++k) {
        if (c0 > c1) {
          pal[2][k] = static_cast<uint8_t>((2 * pal[0][k] + pal[1][k]) / 3);
          pal[3][k] = static_cast<uint8_t>((pal[0][k] + 2 * pal[1][k]) / 3);
        } else {
          pal[2][k] = static_cast<uint8_t>((pal[0][k] + pal[1][k]) / 2);
          pal[3][k] = 0;
        }
      }
      pal[2][3] = 255;
      pal[3][3] = c0 > c1 ? 255 : 0;
      uint32_t idx;
      std::memcpy(&idx, b + 4, 4);
      for (int i = 0; i < 16; ++i) {
        uint8_t* o = rgba + ((static_cast<size_t>(by) * 4 + i / 4) * w + bx * 4 + i % 4) * 4;
        std::memcpy(o, pal[(idx >> (2 * i)) & 3], 4);
      }
    }
}

// A background's cover window made opaque: a texel under half alpha takes the nearest opaque one to its left in its row
// (the 334-wide backgrounds' last column), then every alpha is 255. img: kCoverW x kCoverH RGBA.
inline void OpaqueFromLeft(std::vector<uint8_t>* img) {
  for (int y = 0; y < kCoverH; ++y) {
    uint8_t* row = img->data() + static_cast<size_t>(y) * kCoverW * 4;
    for (int x = 0; x < kCoverW; ++x) {
      uint8_t* p = row + x * 4;
      if (p[3] < 128 && x > 0) std::memcpy(p, p - 4, 3);
      p[3] = 255;
    }
  }
}

// 8-bit palettised (format 0x08) -> RGBA: w*h indices, then 256 entries of B, G, R, A.
inline void DecodeP8(const uint8_t* data, int w, int h, uint8_t* rgba) {
  const uint8_t* pal = data + static_cast<size_t>(w) * h;
  for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i) {
    const uint8_t* e = pal + data[i] * 4;
    rgba[i * 4] = e[2];
    rgba[i * 4 + 1] = e[1];
    rgba[i * 4 + 2] = e[0];
    rgba[i * 4 + 3] = e[3];
  }
}

// DXT3 -> RGBA (straight alpha, rows top to bottom); w and h multiples of 4, blocks w*h bytes.
inline void DecodeDxt3(const uint8_t* blocks, int w, int h, uint8_t* rgba) {
  for (int by = 0; by < h / 4; ++by)
    for (int bx = 0; bx < w / 4; ++bx) {
      const uint8_t* b = blocks + (static_cast<size_t>(by) * (w / 4) + bx) * 16;
      uint16_t c0, c1;
      std::memcpy(&c0, b + 8, 2);
      std::memcpy(&c1, b + 10, 2);
      uint8_t pal[4][3];
      auto expand = [](uint16_t c, uint8_t* o) {
        o[0] = static_cast<uint8_t>(((c >> 11) & 31) * 255 / 31);
        o[1] = static_cast<uint8_t>(((c >> 5) & 63) * 255 / 63);
        o[2] = static_cast<uint8_t>((c & 31) * 255 / 31);
      };
      expand(c0, pal[0]);
      expand(c1, pal[1]);
      for (int k = 0; k < 3; ++k) {  // DXT3 colour is always the four-colour mode
        pal[2][k] = static_cast<uint8_t>((2 * pal[0][k] + pal[1][k]) / 3);
        pal[3][k] = static_cast<uint8_t>((pal[0][k] + 2 * pal[1][k]) / 3);
      }
      uint32_t idx;
      std::memcpy(&idx, b + 12, 4);
      for (int py = 0; py < 4; ++py)
        for (int px = 0; px < 4; ++px) {
          const int i = py * 4 + px;
          const unsigned a4 = (b[i / 2] >> ((i & 1) * 4)) & 15;
          uint8_t* o = rgba + ((static_cast<size_t>(by) * 4 + py) * w + bx * 4 + px) * 4;
          const uint8_t* c = pal[(idx >> (2 * i)) & 3];
          o[0] = c[0];
          o[1] = c[1];
          o[2] = c[2];
          o[3] = static_cast<uint8_t>(a4 * 17);
        }
    }
}

// The cover image: the top-left kCoverW x kCoverH of the layers, each "over" the ones before (straight alpha), bottom
// to top in the game's order: extra, model, masthead (any may be null). Sources kTexSize x kTexSize RGBA; out
// kCoverW x kCoverH RGBA.
inline void ComposeCover(const uint8_t* extra, const uint8_t* model, const uint8_t* mast, std::vector<uint8_t>* out) {
  out->assign(static_cast<size_t>(kCoverW) * kCoverH * 4, 0);
  const uint8_t* layers[3] = {extra, model, mast};
  for (int y = 0; y < kCoverH; ++y)
    for (int x = 0; x < kCoverW; ++x) {
      const size_t s = (static_cast<size_t>(y) * kTexSize + x) * 4, d = (static_cast<size_t>(y) * kCoverW + x) * 4;
      float r = 0, g = 0, b = 0, a = 0;
      for (const uint8_t* l : layers) {
        if (!l) continue;
        const float la = l[s + 3] / 255.f, oa = la + a * (1 - la);
        if (oa > 0) {
          r = (l[s] / 255.f * la + r * a * (1 - la)) / oa;
          g = (l[s + 1] / 255.f * la + g * a * (1 - la)) / oa;
          b = (l[s + 2] / 255.f * la + b * a * (1 - la)) / oa;
        }
        a = oa;
      }
      (*out)[d] = static_cast<uint8_t>(r * 255 + 0.5f);
      (*out)[d + 1] = static_cast<uint8_t>(g * 255 + 0.5f);
      (*out)[d + 2] = static_cast<uint8_t>(b * 255 + 0.5f);
      (*out)[d + 3] = static_cast<uint8_t>(a * 255 + 0.5f);
    }
}

// Custom covers (user 2026-11-11): the images of the "magazines" folder next to the ASI, after the game's covers, each
// in its own shape (the image's width : height). A file named "<cover> background[ ...]" (any case) is not a cover but
// a background of cover <cover> (the Background row, "1".."n" in name order). The cover a list name (file name without
// extension) is a background of, or false when it is a cover itself.
inline bool BackgroundOf(const std::string& name, std::string* cover) {
  static const char kWord[] = " background";
  const size_t n = sizeof kWord - 1;
  for (size_t at = name.size() < n ? std::string::npos : name.size() - n; at != std::string::npos && at > 0; --at) {
    bool same = true;
    for (size_t k = 0; k < n && same; ++k) {
      const char c = name[at + k];
      same = (c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) == kWord[k];
    }
    if (same && (at + n == name.size() || name[at + n] == ' ')) {
      *cover = name.substr(0, at);
      return true;
    }
  }
  return false;
}

// Rows that a chosen magazine greys out (the cover sets the shape and the marks): their own values stay as they were,
// so Off brings them back unchanged. The row ids are the caller's.
inline bool GreyedByMagazine(int magazine, bool isAspectOrWatermarkRow) { return magazine != 0 && isAspectOrWatermarkRow; }

}  // namespace photomode::magazine
