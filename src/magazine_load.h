#pragma once
// The Magazine row's covers, loaded from the game's install when photo mode first needs them (magazine.h has the data
// layout and its evidence). Index 0 is Off; 1..Count() the covers: the game's, then the images of the "magazines"
// folder next to the ASI (user 2026-11-11, magazine.h BackgroundOf).
#include <memory>
#include <utility>
#include <string>
#include <vector>

#include "magazine.h"
#include "watermark.h"

namespace photomode::magazine {

class Library {
 public:
  bool Load();  // the game's covers once, the folder each time; false when there is no cover at all
  // The "magazines" folder listed again (each time photo mode opens, so covers can be added or changed in game). Indexes
  // of custom covers may move: keep the choice by name (CustomName / FindCustom).
  void ScanFolder();
  bool Loaded() const { return loaded_; }
  int Count() const { return GameCount() + static_cast<int>(custom_.size()); }
  int GameCount() const { return static_cast<int>(covers_.size()); }
  bool IsCustom(int i) const { return i > GameCount() && i <= Count(); }
  int FindCustom(const std::string& name) const;  // 0 when not listed
  bool IsDvd(int i) const { return i >= 1 && i <= GameCount() && covers_[i - 1].cover.title->dvd; }
  // The photo area's shape for cover i: the game's 335 : 430, or a custom image's width : height (known once Image
  // has decoded it; 0 : 0 before).
  void Shape(int i, int* rw, int* rh) const;
  const char* Name(int i) const;  // "Off" for 0
  // The cover image (kCoverW x kCoverH, straight alpha) with model `model` (0 none, 1..ModelCount), decoded on first
  // use; only the last one asked is kept.
  std::shared_ptr<const watermark::Image> Image(int i, int model);
  int ModelCount(int i) const;
  std::string ModelName(int i, int model);  // "Off" for 0
  // The cover's backgrounds (Background row; the game names none: "1".."n"), opaque kCoverW x kCoverH, decoded on first
  // use; only the last one asked is kept.
  int BackgroundCount(int i) const;
  std::shared_ptr<const watermark::Image> Background(int i, int k);

 private:
  struct Entry {
    Cover cover;
    std::string title, name;
  };
  struct Custom {
    watermark::FolderFile file;
    std::vector<watermark::FolderFile> backgrounds;
    std::vector<char> backBad;  // per background: could not be decoded (logged once)
    int w = 0, h = 0;  // from the decoded image
    bool bad = false;  // could not be decoded (logged once)
  };
  std::shared_ptr<const watermark::Image> DecodeFile(const watermark::FolderFile& f, bool* bad);
  std::vector<Custom> custom_;
  std::wstring imagePath_, backPath_;  // which custom file image_ / back_ hold (empty: a game texture)
  const PackEntry* Find(int pack, uint32_t hash) const;
  // rgba (kTexSize x kTexSize) and / or the texture's name; either may be null.
  bool DecodeTexture(int pack, uint32_t hash, std::vector<uint8_t>* rgba, std::string* name = nullptr) const;
  bool loaded_ = false;
  std::vector<uint8_t> pack_[2];  // Pack: the front-end covers' (HIGH), the shoot's (LOW)
  std::vector<PackEntry> index_[2];
  std::vector<Entry> covers_;
  std::shared_ptr<const watermark::Image> image_;
  int imageCover_ = 0, imageModel_ = 0;
  std::shared_ptr<const watermark::Image> back_;
  uint32_t backHash_ = 0;
  std::vector<std::pair<uint32_t, std::string>> modelNames_;
};

}  // namespace photomode::magazine
