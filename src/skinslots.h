#pragma once
// Composition's own paint slots (user 2026-11-11: "composition doesn't work without unlimiter???").
//
// A spawned car's paint is a composite texture: the loader paints the car's colour and vinyls into the texture its
// ride names at +0x584 (CompositeSkin 0x61D790 locks that texture and overwrites it, 0x5B96A0 / 0x611F10), and the body
// is drawn with it. The game's slots are DUMMY_SKIN1..6 in vanilla CARS\TEXTURES.BIN (1 the player, 2..6 the race's
// AI; Unlimiter v4's data adds 7..20), so on a normal install there is no slot left for our cars, and a slot whose
// texture is missing draws the body with a texture that does not exist (investigation agents 2026-11-10 / 2026-11-11).
//
// So photo mode brings its own: a texture pack built in memory with kCount PHOTOMODE_SKIN<n> (512 x 512 A8R8G8B8, as
// DUMMY_SKIN1), PHOTOMODE_WHEEL<n> (128 x 128, as DUMMY_WHEEL1) and PHOTOMODE_SPINNER<n> (64 x 64) textures, loaded
// once through the game's chunk loader (0x577AB0, as the crowd bundle) and never unloaded. No game file is touched.
// Built when photo mode opens in free roam (photomode.cpp Enter), not inside the first Add Car (2026-11-12: spreads the
// main thread's pool-0 work; research 2026-11-12-composition-crash-paint-layers.md section 4c).
#include <cstdint>

namespace photomode::skinslots {

constexpr int kCount = 12;  // slots 1..kCount (7 spawned cars plus the loader's cached records)

// Builds and loads the pack the first time (main thread, in a world). False (logged) when it could not.
bool Ensure();
bool Ready();
uint32_t SkinHash(int k);  // bStringHash("PHOTOMODE_SKIN<k>")
// The ride's paint slot k: the game's own SetCompositeSkin (0x61C280: +0x584 skin, +0x588 wheel, +0x58C spinner) with
// slot 1, then all three moved to ours (the skin stays 0 when the car type has no composite skin, 0x61C2B3; the spinner
// then stays the game's, unused). PHOTOMODE_SPINNER<k>: 64 x 64 as DUMMY_SPINNER1 (user 2026-11-12: with the shared
// DUMMY_SPINNER1 every spinner car, the player's too, showed the spinner paint of the car loaded last).
void Apply(void* ride, int k);

}  // namespace photomode::skinslots
