#include "magazine_load.h"

#include <windows.h>

#include <cstdio>
#include <fstream>
#include <iterator>

#include "u2sdk/jdlz.h"
#include "u2sdk/log.h"

namespace photomode::magazine {
namespace {

std::wstring GameDir() {  // SPEED2.EXE's folder (the game's FRONTEND\ is next to it)
  wchar_t buf[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, buf, MAX_PATH);
  std::wstring p = buf;
  return p.substr(0, p.find_last_of(L"\\/") + 1);
}

bool ReadFile(const std::wstring& path, std::vector<uint8_t>* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !out->empty();
}

// The game's language strings: SearchForString 0x4FF9D0 searches {hash, char*}[] at [0x8383D8], count [0x8383D0]
// (verified-in-binary.md "Strings"; nfsu2-re a_funcs.c:68). Read directly (a linear scan, once per open) instead of
// calling it: its hash comes in EDX.
const char* GameString(uint32_t hash) {
  const auto* table = *reinterpret_cast<const uint32_t* const*>(0x8383D8);
  const int count = *reinterpret_cast<const int*>(0x8383D0);
  if (!table || count <= 0 || count > 100000) return nullptr;
  for (int i = 0; i < count; ++i)
    if (table[i * 2] == hash) return reinterpret_cast<const char*>(table[i * 2 + 1]);
  return nullptr;
}

std::string MenuText(const char* s) {  // the menu font is ASCII (watermark::ListName)
  std::string out;
  for (; *s; ++s)
    if (*s != '^') out += static_cast<unsigned char>(*s) < 0x80 ? *s : '?';
  return out;
}

}  // namespace

bool Library::Load() {
  if (loaded_) return !covers_.empty();
  loaded_ = true;
  const std::wstring dir = GameDir();
  std::vector<uint8_t> table;
  if (!ReadFile(dir + L"FRONTEND\\MAGAZINES_FRONTEND.BIN", &table)) {
    U2LOG("magazine: FRONTEND\\MAGAZINES_FRONTEND.BIN not readable; no magazines");
    return false;
  }
  if (!ReadFile(dir + L"FRONTEND\\MAGAZINES_STREAMING_HIGH.BIN", &pack_)) {
    U2LOG("magazine: FRONTEND\\MAGAZINES_STREAMING_HIGH.BIN not readable; no magazines");
    return false;
  }
  index_ = ParsePackIndex(pack_.data(), pack_.size());
  std::vector<Cover> all = ParseCovers(table.data(), table.size());
  // Names: the record's title and its masthead number when it has two ("Import Tuner 2"); the two GTI Magazine records
  // count on (1..4), so every name is different.
  for (const Cover& c : all) {
    if (!Find(c.mast) || (c.extra && !Find(c.extra))) {
      U2LOG("magazine: %s cover %d: a texture is not in the pack; left out", Titles()[c.record].code, c.variant + 1);
      continue;
    }
    const std::string label = std::string("MAGAZINE_SETUP_") + Titles()[c.record].code + "_TITLE";
    const char* s = GameString(StringHash(label.c_str()));
    std::string title = MenuText(s ? s : Titles()[c.record].english);
    int n = 0;
    for (const Entry& e : covers_)
      if (e.title == title) ++n;
    Entry e;
    e.cover = c;
    e.title = title;
    e.name = title + " " + std::to_string(n + 1);
    covers_.push_back(e);
  }
  U2LOG("magazine: %zu covers from %zu records' mastheads (pack: %zu textures, %zu bytes)", covers_.size(), all.size(),
        index_.size(), pack_.size());
  return !covers_.empty();
}

const PackEntry* Library::Find(uint32_t hash) const {
  for (const PackEntry& e : index_)
    if (e.hash == hash) return &e;
  return nullptr;
}

bool Library::DecodeTexture(uint32_t hash, std::vector<uint8_t>* rgba) const {
  const PackEntry* e = Find(hash);
  if (!e || e->offset > pack_.size() || e->size > pack_.size() - e->offset) return false;
  std::vector<uint8_t> dec;
  if (!u2::jdlz::Decompress(pack_.data() + e->offset, e->size, &dec)) return false;
  TexInfo t;
  if (!EntryInfo(dec, &t) || t.w != kTexSize || t.h != kTexSize || t.format != 0x24 ||
      dec.size() < static_cast<size_t>(kTexSize) * kTexSize + 0x9C) {
    U2LOG("magazine: texture %08X is %dx%d format 0x%02X, not 512x512 DXT3; skipped", hash, t.w, t.h, t.format);
    return false;
  }
  rgba->resize(static_cast<size_t>(kTexSize) * kTexSize * 4);
  DecodeDxt3(dec.data(), kTexSize, kTexSize, rgba->data());
  return true;
}

std::shared_ptr<const watermark::Image> Library::Image(int i) {
  if (i < 1 || i > static_cast<int>(covers_.size())) return nullptr;
  Entry& e = covers_[i - 1];
  if (e.image) return e.image;
  std::vector<uint8_t> mast, extra;
  if (!DecodeTexture(e.cover.mast, &mast) || (e.cover.extra && !DecodeTexture(e.cover.extra, &extra))) {
    U2LOG("magazine: \"%s\" could not be decoded", e.name.c_str());
    return nullptr;
  }
  auto img = std::make_shared<watermark::Image>();
  img->w = kCoverW;
  img->h = kCoverH;
  ComposeCover(mast.data(), e.cover.extra ? extra.data() : nullptr, &img->rgba);
  U2LOG("magazine: \"%s\" (masthead %08X, extra %08X) ready", e.name.c_str(), e.cover.mast, e.cover.extra);
  // Only the chosen cover is kept decoded (580 KB each).
  for (Entry& o : covers_)
    if (&o != &e) o.image.reset();
  e.image = img;
  return img;
}

const char* Library::Name(int i) const {
  return i >= 1 && i <= static_cast<int>(covers_.size()) ? covers_[i - 1].name.c_str() : "Off";
}

}  // namespace photomode::magazine
