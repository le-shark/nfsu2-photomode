#include "reshadelink.h"

#include <d3d9.h>
#include <windows.h>

#include "reshade/reshade.hpp"
#include "u2sdk/log.h"

namespace photomode::reshadelink {
namespace {

bool g_registered = false;
reshade::api::effect_runtime* g_runtime = nullptr;  // the D3D9 swap chain's runtime (one in this game)
bool g_loggedMismatch = false;
int g_rendered = 0;  // techniques ReShade rendered (reshade_render_technique), counted around our calls

void OnInitRuntime(reshade::api::effect_runtime* rt) {
  if (rt->get_device()->get_api() != reshade::api::device_api::d3d9) return;
  g_runtime = rt;
  U2LOG("reshade: effect runtime %p ready", static_cast<void*>(rt));
}

void OnRenderTechnique(reshade::api::effect_runtime*, reshade::api::effect_technique, reshade::api::command_list*,
                       reshade::api::resource_view, reshade::api::resource_view) {
  ++g_rendered;
}

void OnDestroyRuntime(reshade::api::effect_runtime* rt) {
  if (rt != g_runtime) return;
  g_runtime = nullptr;
  U2LOG("reshade: effect runtime gone");
}

// The current render target 0, if it is the back buffer ReShade presents (its handle is the IDirect3DSurface9:
// d3d9 resource and view handles are the object pointers, reshade d3d9_device.cpp resource_view{reinterpret_cast...}).
bool OnBackBuffer(IDirect3DDevice9* dev, reshade::api::resource_view* rtv) {
  if (!g_runtime || !g_runtime->get_effects_state()) return false;
  IDirect3DSurface9* rt = nullptr;
  if (FAILED(dev->GetRenderTarget(0, &rt)) || !rt) return false;
  const uint64_t bb = g_runtime->get_current_back_buffer().handle;
  const bool same = reinterpret_cast<uintptr_t>(rt) == bb;
  rt->Release();
  if (!same) {
    if (!g_loggedMismatch)
      U2LOG("reshade: the scene's render target is not ReShade's back buffer (%p vs %p); effects left to ReShade",
            static_cast<void*>(rt), reinterpret_cast<void*>(static_cast<uintptr_t>(bb)));
    g_loggedMismatch = true;
    return false;
  }
  *rtv = reshade::api::resource_view{bb};
  return true;
}

}  // namespace

void Init(void* module) {
  if (!reshade::internal::get_reshade_module_handle()) return;  // no ReShade in the process
  if (!reshade::register_addon(module)) {
    U2LOG("reshade: loaded, but it refused photo mode as an add-on (a build without full add-on support?): photos "
          "stay without ReShade effects");
    return;
  }
  reshade::register_event<reshade::addon_event::init_effect_runtime>(&OnInitRuntime);
  reshade::register_event<reshade::addon_event::destroy_effect_runtime>(&OnDestroyRuntime);
  reshade::register_event<reshade::addon_event::reshade_render_technique>(&OnRenderTechnique);
  g_registered = true;
  U2LOG("reshade: registered as an add-on (API %d)", RESHADE_API_VERSION);
}

bool Ready(IDirect3DDevice9* dev) {
  reshade::api::resource_view rtv{};
  return g_registered && OnBackBuffer(dev, &rtv);
}

bool Wanted() {
  if (!g_registered || !g_runtime || !g_runtime->get_effects_state()) return false;
  bool any = false;
  g_runtime->enumerate_techniques(nullptr, [&any](reshade::api::effect_runtime* rt, reshade::api::effect_technique t) {
    any = any || rt->get_technique_state(t);
  });
  return any;
}

Result ApplyToTarget(void* rt) {
  // Not Wanted(): while ReShade compiles the new size it reports no techniques at all (runtime_api.cpp
  // enumerate_techniques returns at is_loading()), and render_effects renders nothing (NotYet) until it is done.
  if (!g_registered || !g_runtime || !g_runtime->get_effects_state()) return Result::Off;
  const reshade::api::resource_view rtv{reinterpret_cast<uintptr_t>(rt)};
  g_rendered = 0;
  g_runtime->render_effects(g_runtime->get_command_queue()->get_immediate_command_list(), rtv, rtv);
  return g_rendered > 0 ? Result::Done : Result::NotYet;
}

bool ApplyToBackBuffer(IDirect3DDevice9* dev) {
  reshade::api::resource_view rtv{};
  if (!g_registered || !OnBackBuffer(dev, &rtv)) return false;
  // ReShade captures and restores the device state around it when called outside Present (runtime.cpp
  // render_effects: capture_state / apply_state(_app_state)).
  g_runtime->render_effects(g_runtime->get_command_queue()->get_immediate_command_list(), rtv, rtv);
  return true;
}

}  // namespace photomode::reshadelink
