#pragma once
// Composition's people (user 2026-11-08: "add people spawning. select the Guy type, move and place like car"; the crowd
// spike of 2026-11-07 proved the mechanism in game). The race-start / post-race spectators, built with the game's own
// character class (CBasicCharacterAnimEntity) from the resources of the post-race scene
// NIS\Scene_EndingNis04_BundleB.bun, loaded from our own buffer. Recipe: docs/research/2026-11-07-crowd-spawn-recipe.md
// (workspace), every address cited there. They are drawn only: no collision, no simulation (the class has neither).
#include <string>

#include "follow.h"

namespace photomode::crowd {

// The Guy types: the bundle's distinct spectators (model and pose), e.g. "Cap - Cheer".
int TypeCount();
std::string TypeName(int type);  // wrapped

// A new person of `type` (wrapped) standing at `at`, facing facingDeg (0 = +x, towards +y; the direction the person
// looks, measured from the posed skeleton). Returns its index, or -1 with a reason.
int Add(const Vec3& at, float facingDeg, int type, std::string* why);
int Count();
int TypeOf(int i);
Vec3 PosOf(int i);
float FacingOf(int i);
// Moves / turns person i (re-posed and re-grounded there).
void Place(int i, const Vec3& at, float facingDeg);
// Person i becomes `type` (wrapped), where it stands.
bool SetType(int i, int type, std::string* why);
void Remove(int i);
// See-through (Composition's person being placed): kept out of the game's body pass and drawn by composite.cpp's ghost
// pass (SubmitGhosts) instead.
void SetGhost(int i, bool ghost);
bool HasGhost();
// The ghost people's strips into the draw queue for `view` (composite.cpp flushes them in its two rounds).
void SubmitGhosts(void* view);
// The placed (not see-through) people's strips into the draw queue for `view`: Magazine Background's mask round keeps
// them in the cut-out like the cars (user 2026-11-12).
void SubmitPlaced(void* view);
// Removes everyone and unloads the bundle. Must run before the world runs again (photo mode closing).
void Clear();
// The shadow hook (crowd pass 0x611060); without it the people have no ground shadow.
bool Install();

}  // namespace photomode::crowd
