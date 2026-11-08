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
// - Masthead i goes with extra i when the record has one (STF and RSU list one masthead twice and two different extras;
//   CAE lists its one extra three times; seven records have no extras).
// Names: the career's own titles, MAGAZINE_SETUP_<code>_TITLE (language strings; English kept for a missing string).
// Not used: the backgrounds (the game's front-end covers put the car on them), the models (MagazineChick, 0x55B432).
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

inline uint32_t StringHash(const char* s) {  // bStringHash 0x43DB50
  uint32_t h = 0xFFFFFFFFu;
  for (; *s; ++s) h = h * 33u + static_cast<uint8_t>(*s);
  return h;
}

// The career's cover codes in the file's order (MAGAZINE_SETUP_<code>; each key found at kRecordsAt + i * kRecordSize),
// and their English titles (the language file's MAGAZINE_SETUP_<code>_TITLE, docs unused-strings.txt).
struct Title {
  const char* code;
  const char* english;
};
inline const Title* Titles() {
  static const Title t[kRecords] = {
      {"CAE", "Car Audio and Electronics"}, {"EGT", "Elaborare"},          {"IT", "Import Tuner"},
      {"SP", "Spoiler"},                    {"SSC", "Sports Compact Car"}, {"STF", "Stuff Magazine"},
      {"SS", "Super Street"},               {"GTF", "GTI Magazine"},       {"GTFIN", "GTI Magazine"},
      {"ST", "Street Tuner"},               {"SWT", "Swiss Tuner Magazine"}, {"BB_1", "Blacktop Bandits"},
      {"FOTF", "Four on the Floor"},        {"MTTM", "Modified to the Max"}, {"SAS", "Slammed & Stretched"},
      {"RSU", "Racing Street Unleashed"}};
  return t;
}

// One cover of the Magazine row: a masthead and maybe an extra (texture hashes in the streaming pack).
struct Cover {
  int record = 0;    // index into Titles()
  int variant = 0;   // 0-based among the record's mastheads
  uint32_t mast = 0, extra = 0;
};

inline uint32_t U32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}

// The covers of MAGAZINES_FRONTEND.BIN, in file order; a record whose key is not its code's is left out.
inline std::vector<Cover> ParseCovers(const uint8_t* d, size_t size) {
  std::vector<Cover> out;
  for (int r = 0; r < kRecords; ++r) {
    const size_t o = kRecordsAt + r * kRecordSize;
    if (o + kRecordSize > size) break;
    const uint8_t* p = d + o;
    const std::string label = std::string("MAGAZINE_SETUP_") + Titles()[r].code;
    if (U32(p + 0x04) != StringHash(label.c_str())) continue;
    const uint32_t nMast = U32(p + 0x10), nExtra = U32(p + 0x18);
    if (nMast > 2 || nExtra > 3) continue;
    for (uint32_t i = 0; i < nMast; ++i) {
      Cover c;
      c.record = r;
      c.variant = static_cast<int>(i);
      c.mast = U32(p + 0x30 + 4 * i);
      c.extra = i < nExtra ? U32(p + 0x4C + 4 * i) : 0;
      if (c.mast) out.push_back(c);
    }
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
struct TexInfo {
  int w = 0, h = 0, format = 0;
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
  return true;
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

// The cover image: the top-left kCoverW x kCoverH of the masthead with the extra over it ("over", straight alpha).
// src images are kTexSize x kTexSize RGBA; extra may be null. out: kCoverW x kCoverH RGBA.
inline void ComposeCover(const uint8_t* mast, const uint8_t* extra, std::vector<uint8_t>* out) {
  out->assign(static_cast<size_t>(kCoverW) * kCoverH * 4, 0);
  for (int y = 0; y < kCoverH; ++y)
    for (int x = 0; x < kCoverW; ++x) {
      const size_t s = (static_cast<size_t>(y) * kTexSize + x) * 4, d = (static_cast<size_t>(y) * kCoverW + x) * 4;
      float r = mast[s] / 255.f, g = mast[s + 1] / 255.f, b = mast[s + 2] / 255.f, a = mast[s + 3] / 255.f;
      if (extra) {
        const float ea = extra[s + 3] / 255.f, oa = ea + a * (1 - ea);
        if (oa > 0) {
          r = (extra[s] / 255.f * ea + r * a * (1 - ea)) / oa;
          g = (extra[s + 1] / 255.f * ea + g * a * (1 - ea)) / oa;
          b = (extra[s + 2] / 255.f * ea + b * a * (1 - ea)) / oa;
        }
        a = oa;
      }
      (*out)[d] = static_cast<uint8_t>(r * 255 + 0.5f);
      (*out)[d + 1] = static_cast<uint8_t>(g * 255 + 0.5f);
      (*out)[d + 2] = static_cast<uint8_t>(b * 255 + 0.5f);
      (*out)[d + 3] = static_cast<uint8_t>(a * 255 + 0.5f);
    }
}

// Rows that a chosen magazine greys out (the cover sets the shape and the marks): their own values stay as they were,
// so Off brings them back unchanged. The row ids are the caller's.
inline bool GreyedByMagazine(int magazine, bool isAspectOrWatermarkRow) { return magazine != 0 && isAspectOrWatermarkRow; }

}  // namespace photomode::magazine
