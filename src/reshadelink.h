#pragma once
// ReShade support (user 2026-11-10: "keep ReShade effects when taking pic in photomode").
//
// ReShade renders its effects at Present, after photo mode has read its picture back, so photos never had them. With a
// ReShade build that has full add-on support, photo mode registers as an add-on (reshade.hpp register_addon) and calls
// effect_runtime::render_effects itself (third_party/reshade, ReShade 6.8.0 API 20):
// - on screen, while photo mode is open: on the back buffer right after the scene, before our overlays and the FE pass,
//   so the effects show on the scene but not on the menu, the grid, the watermark or a magazine cover;
// - for a photo: on the back buffer holding the mean of the samples, which is then copied to the photo's target before
//   its overlays (ResolvePhoto).
// Passing the swap chain's own back buffer makes ReShade render as it does at Present, with its default effect
// permutation (runtime.cpp render_effects: "Special case for when add-on passed in the back buffer"), so nothing new
// is compiled; it then skips its own rendering at that frame's Present ("Do not render effects twice in a frame").
// Without ReShade, or with a ReShade that refuses add-ons, all of this does nothing.

struct IDirect3DDevice9;

namespace photomode::reshadelink {

// DllMain: registers with ReShade when its module is loaded (by the game's d3d9.dll import, before ASIs).
void Init(void* module);
// The ReShade effects on the scene in the current render target, if that is the back buffer ReShade presents, ReShade
// has a runtime for it and its effects are on. True if it called render_effects.
bool ApplyToBackBuffer(IDirect3DDevice9* dev);
// True if ReShade would apply effects now (runtime, effects on, the current render target is its back buffer).
bool Ready(IDirect3DDevice9* dev);

// Our own render target `rt` through ReShade (not used for photos: at any size but the screen's, ReShade runs multi-pass
// effects on their screen-sized textures, ResolvePhoto). NotYet while ReShade compiles that size.
enum class Result { Done, NotYet, Off };
Result ApplyToTarget(void* rt);
// ReShade is there with its effects on and at least one technique enabled.
bool Wanted();

}  // namespace photomode::reshadelink
