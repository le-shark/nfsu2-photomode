#pragma once
// Pool-0 consistency check (2026-11-12, user's crash on the first Add Car: the game's pool-0 free list held a node
// overwritten with bMalloc's new-block fill 0xAAAAAAAA; research docs 2026-11-12-composition-crash-paint-layers.md).
// The cause is not proven; this walks the pool's lists at each Composition load step so a tester's log says when the
// damage appeared and where photo mode was at the time.
//
// Pool 0: the bMemoryPool object [0x828154] (0x828218, InitPool 0x440330). Free list: sentinel at pool+4, node +0 next,
// +4 prev, +8 size, +0xC magic 0x44443333 (insert 0x43FA50..0x43FAA8), kept in address order. Allocated list: sentinel
// at pool+0xC, node (block header) +0 next, +4 prev, +8 pool byte, +9 magic 0x22 (bMalloc 0x4404DA..0x4404FB, bFree
// 0x4405A3..0x4405D2). Read without the pool lock: a block changing on the file thread can give a false alarm, so a
// break is re-checked once before it is logged.
namespace photomode::pooldiag {

// False (and logged, first break only) when pool 0's lists are inconsistent; `where` names the step.
bool Check(const char* where);

}  // namespace photomode::pooldiag
