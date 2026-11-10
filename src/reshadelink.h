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

// A whole 2x photo (user 2026-11-10: AO and DOF were rendered four times, once per quarter, each with the whole
// screen's depth): ReShade's effects on our own render target `rt` (not multisampled, the back buffer's format), sized
// unlike the back buffer. ReShade then uses an effect permutation for that size, compiled on first use: a call before
// that renders nothing (runtime.cpp render_effects: _reload_required_effects), hence NotYet, to be tried next frame.
// [game] 2026-11-10: the first build re-checked Wanted() on the retry, which is false while ReShade compiles (it lists no
// techniques while loading), so the 2x photo was taken without effects; the choice is now made once per photo.
// Its depth is the game's 1x depth of the same view, sampled by UV, so it lines up with the 2x picture.
enum class Result { Done, NotYet, Off };
Result ApplyToTarget(void* rt);
// ReShade is there with its effects on and at least one technique enabled.
bool Wanted();

}  // namespace photomode::reshadelink
