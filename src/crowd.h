#pragma once
// Composite mode, crowd feasibility spike (user 2026-11-07: "let's try spawning the crowd folks"). The race-start /
// post-race spectators placed anywhere while photo mode is open, built with the game's own character class
// (CBasicCharacterAnimEntity) from the resources of the post-race scene NIS\Scene_EndingNis04_BundleB.bun, loaded from
// our own buffer. Recipe: docs/research/2026-11-07-crowd-spawn-recipe.md (workspace), every address cited there.
#include <string>

#include "follow.h"

namespace photomode::crowd {

// One more person standing at `at` facing yawDeg (0 = +x), the next of the bundle's 12 spectators (model and
// animation). False with a reason when it cannot (no race, pools full, resources missing).
bool Add(const Vec3& at, float yawDeg, std::string* why);
void RemoveLast();
int Count();
// Removes everyone and unloads the bundle. Must run before the world runs again (photo mode closing).
void Clear();
// The shadow hook (crowd pass 0x611060); without it the people have no ground shadow.
bool Install();

}  // namespace photomode::crowd
