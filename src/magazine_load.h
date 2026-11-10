#pragma once
// The Magazine row's covers, loaded from the game's install when photo mode first needs them (magazine.h has the data
// layout and its evidence). Index 0 is Off; 1..Count() the covers.
#include <memory>
#include <utility>
#include <string>
#include <vector>

#include "magazine.h"
#include "watermark.h"

namespace photomode::magazine {

class Library {
 public:
  bool Load();  // once; false (logged) when the files are missing or hold no cover
  int Count() const { return static_cast<int>(covers_.size()); }
  bool IsDvd(int i) const { return i >= 1 && i <= Count() && covers_[i - 1].cover.title->dvd; }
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
