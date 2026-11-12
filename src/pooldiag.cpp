#include "pooldiag.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>

#include "u2sdk/log.h"

namespace photomode::pooldiag {
namespace {

constexpr uintptr_t kPool0 = 0x828154;  // bMemoryPool* per index (verified-in-binary.md "CountFreeMemory")
constexpr uint32_t kFreeMagic = 0x44443333u;
constexpr int kMaxNodes = 400000;

struct Result {
  int freeNodes = 0, usedNodes = 0;
  uintptr_t bad = 0;  // the node at fault
  const char* what = nullptr;
};

uint32_t U32(uintptr_t a) { return *reinterpret_cast<const uint32_t*>(a); }

// Plain C-style walk (no objects with destructors) so it can sit inside __try.
bool Walk(uintptr_t pool, Result* r) {
  __try {
    // Free list, address order.
    uintptr_t s = pool + 4, prev = s, n = U32(s);
    for (int i = 0; n != s; ++i, prev = n, n = U32(n)) {
      if (i > kMaxNodes) return r->what = "free list does not end", r->bad = n, false;
      if (n < 0x10000 || (n & 3)) return r->what = "free list: bad pointer", r->bad = n, false;
      if (U32(n + 0xC) != kFreeMagic) return r->what = "free list: node without the free magic", r->bad = n, false;
      if (U32(n + 4) != prev) return r->what = "free list: back link broken", r->bad = n, false;
      if (prev != s && n <= prev) return r->what = "free list: out of address order", r->bad = n, false;
      if (U32(n + 8) == 0 || U32(n + 8) > 0x40000000u) return r->what = "free list: bad size", r->bad = n, false;
      ++r->freeNodes;
    }
    // Allocated list.
    s = pool + 0xC, prev = s, n = U32(s);
    for (int i = 0; n != s; ++i, prev = n, n = U32(n)) {
      if (i > kMaxNodes) return r->what = "allocated list does not end", r->bad = n, false;
      if (n < 0x10000 || (n & 3)) return r->what = "allocated list: bad pointer", r->bad = n, false;
      if (*reinterpret_cast<const uint8_t*>(n + 9) != 0x22) return r->what = "allocated list: header without 0x22", r->bad = n, false;
      if (U32(n + 4) != prev) return r->what = "allocated list: back link broken", r->bad = n, false;
      ++r->usedNodes;
    }
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    r->what = "unreadable node";
    return false;
  }
}

bool g_reported = false;
int g_checks = 0;

}  // namespace

bool Check(const char* where) {
  const uintptr_t pool = *reinterpret_cast<const uintptr_t*>(kPool0);
  if (!pool || g_reported) return true;
  Result r;
  if (Walk(pool, &r)) {
    if (g_checks++ == 0) U2LOG("pooldiag: pool 0 consistent at %s (%d free, %d used blocks)", where, r.freeNodes, r.usedNodes);
    return true;
  }
  Sleep(1);  // a block changing on the file thread: look again
  Result again;
  if (Walk(pool, &again)) return true;
  g_reported = true;
  U2LOG("pooldiag: POOL 0 DAMAGED at %s: %s (node %08X; first walk: %s at %08X). Please send this log.", where,
        again.what, static_cast<unsigned>(again.bad), r.what, static_cast<unsigned>(r.bad));
  return false;
}

}  // namespace photomode::pooldiag
