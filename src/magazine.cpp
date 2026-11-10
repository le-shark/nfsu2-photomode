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
  // The front-end covers (MAGAZINES_FRONTEND.BIN, textures in HIGH) and the in-world shoot's (MAGAZINES_SHOWCASE.BIN,
  // textures in LOW): magazine.h "Pack". Either set alone is enough.
  std::vector<uint8_t> table, shoot;
  std::vector<Cover> all;
  if (ReadFile(dir + L"FRONTEND\\MAGAZINES_FRONTEND.BIN", &table) &&
      ReadFile(dir + L"FRONTEND\\MAGAZINES_STREAMING_HIGH.BIN", &pack_[kPackFrontEnd])) {
    index_[kPackFrontEnd] = ParsePackIndex(pack_[kPackFrontEnd].data(), pack_[kPackFrontEnd].size());
    all = ParseCovers(table.data(), table.size());
  } else {
    U2LOG("magazine: FRONTEND\\MAGAZINES_FRONTEND.BIN or MAGAZINES_STREAMING_HIGH.BIN not readable");
  }
  if (ReadFile(dir + L"FRONTEND\\MAGAZINES_SHOWCASE.BIN", &shoot) &&
      ReadFile(dir + L"FRONTEND\\MAGAZINES_STREAMING_LOW.BIN", &pack_[kPackShoot])) {
    index_[kPackShoot] = ParsePackIndex(pack_[kPackShoot].data(), pack_[kPackShoot].size());
    for (const Cover& c : ParseShootCovers(shoot.data(), shoot.size())) all.push_back(c);
  } else {
    U2LOG("magazine: FRONTEND\\MAGAZINES_SHOWCASE.BIN or MAGAZINES_STREAMING_LOW.BIN not readable");
  }
  // Names: the record's title, numbered ("Import Tuner 1".."4"); records sharing a title count on (GTI Magazine 1..4,
  // Street Car Magazine 1..4), so every name is different. A model or background missing from the pack leaves its row;
  // a missing masthead or extra, the cover.
  int dvds = 0;
  for (Cover& c : all) {
    if (!Find(c.pack, c.mast) || (c.extra && !Find(c.pack, c.extra))) {
      U2LOG("magazine: %s cover %d: a texture is not in the pack; left out", c.title->code, c.variant + 1);
      continue;
    }
    std::vector<uint32_t> models, backs;
    for (uint32_t m : c.models)
      if (Find(c.pack, m)) models.push_back(m);
    for (uint32_t b : c.backgrounds)
      if (Find(c.pack, b)) backs.push_back(b);
    c.models = models;
    c.backgrounds = backs;
    const std::string label = std::string("MAGAZINE_SETUP_") + c.title->code + "_TITLE";
    const char* s = GameString(StringHash(label.c_str()));
    std::string title = MenuText(s ? s : c.title->english);
    int n = 0;
    for (const Entry& e : covers_)
      if (e.title == title) ++n;
    Entry e;
    e.cover = c;
    e.title = title;
    e.name = title + " " + std::to_string(n + 1);
    covers_.push_back(e);
    dvds += c.title->dvd;
  }
  U2LOG("magazine: %zu covers (%d DVD) from %zu masthead / extra pairs (packs: %zu + %zu textures)", covers_.size(),
        dvds, all.size(), index_[0].size(), index_[1].size());
  return !covers_.empty();
}

const PackEntry* Library::Find(int pack, uint32_t hash) const {
  for (const PackEntry& e : index_[pack])
    if (e.hash == hash) return &e;
  return nullptr;
}

bool Library::DecodeTexture(int pack, uint32_t hash, std::vector<uint8_t>* rgba, std::string* name) const {
  const PackEntry* e = Find(pack, hash);
  const std::vector<uint8_t>& data = pack_[pack];
  if (!e || e->offset > data.size() || e->size > data.size() - e->offset) return false;
  std::vector<uint8_t> dec;
  if (!u2::jdlz::Decompress(data.data() + e->offset, e->size, &dec)) return false;
  TexInfo t;
  const size_t n = static_cast<size_t>(kTexSize) * kTexSize;
  if (!EntryInfo(dec, &t) || t.w != kTexSize || t.h != kTexSize ||
      !((t.format == 0x24 && dec.size() >= n + 0x9C) || (t.format == 0x22 && dec.size() >= n / 2 + 0x9C) ||
        (t.format == 0x08 && dec.size() >= n + 1024 + 0x9C))) {
    U2LOG("magazine: texture %08X is %dx%d format 0x%02X, not 512x512 DXT1 / DXT3 / 8-bit; skipped", hash, t.w, t.h,
          t.format);
    return false;
  }
  if (name) *name = t.name;
  if (!rgba) return true;
  rgba->resize(n * 4);
  if (t.format == 0x24) DecodeDxt3(dec.data(), kTexSize, kTexSize, rgba->data());
  else if (t.format == 0x22) DecodeDxt1(dec.data(), kTexSize, kTexSize, rgba->data());
  else DecodeP8(dec.data(), kTexSize, kTexSize, rgba->data());
  return true;
}

std::shared_ptr<const watermark::Image> Library::Image(int i, int model) {
  if (i < 1 || i > static_cast<int>(covers_.size())) return nullptr;
  Entry& e = covers_[i - 1];
  if (model < 0 || model > static_cast<int>(e.cover.models.size())) model = 0;
  if (image_ && imageCover_ == i && imageModel_ == model) return image_;
  std::vector<uint8_t> mast, extra, chick;
  const uint32_t m = model ? e.cover.models[model - 1] : 0;
  const int pk = e.cover.pack;
  if (!DecodeTexture(pk, e.cover.mast, &mast) || (e.cover.extra && !DecodeTexture(pk, e.cover.extra, &extra)) ||
      (m && !DecodeTexture(pk, m, &chick))) {
    U2LOG("magazine: \"%s\" (model %d) could not be decoded", e.name.c_str(), model);
    return nullptr;
  }
  auto img = std::make_shared<watermark::Image>();
  img->w = kCoverW;
  img->h = kCoverH;
  ComposeCover(e.cover.extra ? extra.data() : nullptr, m ? chick.data() : nullptr, mast.data(), &img->rgba);
  U2LOG("magazine: \"%s\" (masthead %08X, extra %08X, model %08X) ready", e.name.c_str(), e.cover.mast, e.cover.extra,
        m);
  // Only the chosen cover is kept decoded (580 KB).
  image_ = img;
  imageCover_ = i;
  imageModel_ = model;
  return img;
}

const char* Library::Name(int i) const {
  return i >= 1 && i <= static_cast<int>(covers_.size()) ? covers_[i - 1].name.c_str() : "Off";
}

int Library::BackgroundCount(int i) const {
  return i >= 1 && i <= static_cast<int>(covers_.size()) ? static_cast<int>(covers_[i - 1].cover.backgrounds.size())
                                                         : 0;
}

std::shared_ptr<const watermark::Image> Library::Background(int i, int k) {
  if (k < 1 || k > BackgroundCount(i)) return nullptr;
  const uint32_t h = covers_[i - 1].cover.backgrounds[k - 1];
  if (back_ && backHash_ == h) return back_;
  std::vector<uint8_t> tex;
  if (!DecodeTexture(covers_[i - 1].cover.pack, h, &tex)) {
    U2LOG("magazine: background %08X could not be decoded", h);
    return nullptr;
  }
  auto img = std::make_shared<watermark::Image>();
  img->w = kCoverW;
  img->h = kCoverH;
  img->rgba.resize(static_cast<size_t>(kCoverW) * kCoverH * 4);
  for (int y = 0; y < kCoverH; ++y)
    std::memcpy(&img->rgba[static_cast<size_t>(y) * kCoverW * 4], &tex[static_cast<size_t>(y) * kTexSize * 4],
                static_cast<size_t>(kCoverW) * 4);
  OpaqueFromLeft(&img->rgba);
  U2LOG("magazine: background %08X ready", h);
  back_ = img;
  backHash_ = h;
  return img;
}

int Library::ModelCount(int i) const {
  return i >= 1 && i <= static_cast<int>(covers_.size()) ? static_cast<int>(covers_[i - 1].cover.models.size()) : 0;
}

std::string Library::ModelName(int i, int model) {
  if (model < 1 || model > ModelCount(i)) return "Off";
  const Cover& c = covers_[i - 1].cover;
  const uint32_t h = c.models[model - 1];
  for (const auto& kv : modelNames_)
    if (kv.first == h) return kv.second;
  // The game shows no model names: the texture's own (magazine.h ModelLabel), else the number.
  std::string tex, mast;
  std::string label;
  if (DecodeTexture(c.pack, h, nullptr, &tex) && DecodeTexture(c.pack, c.mast, nullptr, &mast))
    label = ModelLabel(tex, mast);
  if (label.empty()) label = std::to_string(model);
  modelNames_.push_back({h, label});
  return label;
}

}  // namespace photomode::magazine
