#pragma once
// The Magazine row's covers, loaded from the game's install when photo mode first needs them (magazine.h has the data
// layout and its evidence). Index 0 is Off; 1..Count() the covers.
#include <memory>
#include <string>
#include <vector>

#include "magazine.h"
#include "watermark.h"

namespace photomode::magazine {

class Library {
 public:
  bool Load();  // once; false (logged) when the files are missing or hold no cover
  int Count() const { return static_cast<int>(covers_.size()); }
  const char* Name(int i) const;  // "Off" for 0
  // The cover image (kCoverW x kCoverH, straight alpha), decoded on first use; only the last one asked is kept.
  std::shared_ptr<const watermark::Image> Image(int i);

 private:
  struct Entry {
    Cover cover;
    std::string title, name;
    std::shared_ptr<const watermark::Image> image;
  };
  const PackEntry* Find(uint32_t hash) const;
  bool DecodeTexture(uint32_t hash, std::vector<uint8_t>* rgba) const;
  bool loaded_ = false;
  std::vector<uint8_t> pack_;
  std::vector<PackEntry> index_;
  std::vector<Entry> covers_;
};

}  // namespace photomode::magazine
