// "Photo Mode" icon in the game's pause menu (user 2026-10-20), after Options and before Replay.
//
// - The pause menu (UI_Pause.fng, PauseFNGObject vtable 0x797CB0) is an IconScrollerMenu; Setup 0x4D9300 adds its
//   icons through AddOption 0x50DAB0 (slot 6). In 0x4C2900 Options is added (option vtable 0x795510, 0x4C2A66) only
//   when 0x4A7BF0 allows it, then Replay (0x4C2AB4, built by 0x4C2640). We add our IconOption right after Options,
//   as the flight sim adds its Quick Race icon after Free Run (scripts/flightsim/qrentry.cpp, [game] 2026-10-16) and
//   the career hub builds its icons (scripts/career/hub.cpp, [game]): game malloc 0x575620(0x48), IconOption ctor
//   0x51F670 thiscall(tex, name, 0), our vtable {0x4AEB70 dtor, React}.
// - Icon: ICON_SHOWCASE 0xD1D9D8A4 (bStringHash), in GLOBAL\GLOBALB.BUN, which stays loaded for the whole game.
// - Caption: RefreshHeader 0x50DA50 writes ICON_TITLE (+0x134) from the option's language hash; there is no "Photo
//   Mode" string, so we print it after the original (qrentry.cpp RefreshDetour).
// - React: on select (0xC407210) we run the Resume Race option's own React 0x4C24C0 (option vtable 0x7954D0:
//   RaceCoordinator [0x8900D8] post 0x5F4240(1), FEngSetLastButton, RemoveFNGFromUIObject), so the game unpauses
//   exactly as Resume does, and ask photo mode to open once the game is no longer paused (TakeRequest).
// - Back to the pause menu (user 2026-10-20: closing photo mode returns to where it was opened from): the game's own
//   JOY_EVENT_PAUSE handler 0x602BD0, thiscall(player, port, 0xBD, 0) `ret 0xC` (case 0x602BF5: it checks the pause
//   blocks 0x5004C0 / 0x5012C0, sets Career+0x7138 and posts event 7 with the port, 0x602C56..0x602C62). The port is
//   the one that paused, RaceCoordinator+0x20 (written by the state-4 event 7 handler, native-screen.md 2.1); the
//   player is the one of 0x8900AC / 0x8900B0 whose +8 equals it, as 0x4A7BF0 picks it.
// - That pause menu opens on our icon (user 2026-10-20). Setup 0x4D9300 always starts on the first icon: it sets the
//   last button to 0 (0x4D9391) and passes it to the scroller's SetInitialPos (menu+0x4C, vtable +0x20 = 0x538A30;
//   ExOpts LanguageSelectScreen.h:205-209, career hub.cpp), then Update (+4), then tail-calls RefreshHeader
//   (0x4D93BC). SetInitialPos takes a 1-based position in the order the icons were added (0 = the first): it picks
//   GetAt(pos - 1) only when pos > 0 (0x538A4D..0x538A55; GetAt 0x43BE60 is 0-based). Our RefreshHeader hook does the
//   same two calls with our icon's position first.
#include "pauseentry.h"

#include <cstdint>

#include "u2sdk/game.h"
#include "u2sdk/hook.h"
#include "u2sdk/log.h"

namespace photomode::pause {
namespace {
using u2::Var;

template <typename F>
F Fn(uintptr_t a) { return reinterpret_cast<F>(a); }

constexpr uintptr_t kAddOption = 0x50DAB0, kRefreshHeader = 0x50DA50;
// The pause menu's vtable; the Options and Resume Race icon options' vtables (slot 1 = their React).
constexpr uintptr_t kPauseVtbl = 0x797CB0, kOptionsOptVtbl = 0x795510, kResumeOptVtbl = 0x7954D0;
constexpr uintptr_t kResumeReact = 0x4C24C0;
constexpr uint32_t kMsgSelect = 0xC407210;
constexpr uint32_t kIconShowcase = 0xD1D9D8A4;
constexpr uint32_t kScShowcase = 0x535A2751;  // SC_SHOWCASE "ShowCase"; the caption is printed by RefreshDetour

auto GameMalloc = Fn<void*(__cdecl*)(size_t)>(0x575620);
auto IconOption_ctor = Fn<void(__fastcall*)(void*, void*, uint32_t, uint32_t, uint32_t)>(0x51F670);
auto FEngPrintf = Fn<void(__cdecl*)(void*, const char*, ...)>(0x537BE0);

using AddOptionFn = int(__fastcall*)(void*, void*, void*);
using RefreshFn = void(__fastcall*)(void*, void*);
using ReactFn = void(__fastcall*)(void*, void*, const char*, uint32_t, void*, uint32_t, uint32_t);
AddOptionFn oAddOption = nullptr;
RefreshFn oRefresh = nullptr;
bool g_request = false;
int g_port = 0;  // the port that paused, read when the icon is selected
// Icon count of the pause menu being built (AddOption), our icon's 1-based position in it, and whether the next pause
// menu should open on it. A RefreshHeader call ends the building: Setup calls it last.
void* g_menu = nullptr;
int g_count = 0, g_ourIndex = -1;
bool g_built = true, g_selectOurs = false;

constexpr uintptr_t kPauseJoyHandler = 0x602BD0, kPauseKeyBlock = 0x861E78, kPauseBlock2 = 0x85EF50 + 0x1C;
constexpr uint32_t kJoyPause = 0xBD;

void __fastcall PhotoReact(void* opt, void* edx, const char* pkg, uint32_t msg, void* obj, uint32_t p1, uint32_t p2) {
  if (msg != kMsgSelect) return;
  U2LOG("pause menu: Photo Mode selected; resuming the race");
  g_request = true;
  if (auto rc = Var<uint8_t*>(u2::addr::pRaceCoordinator)) g_port = *reinterpret_cast<int*>(rc + 0x20);
  Fn<ReactFn>(kResumeReact)(opt, edx, pkg, msg, obj, p1, p2);
}
void* g_vtbl[2] = {reinterpret_cast<void*>(0x4AEB70), reinterpret_cast<void*>(&PhotoReact)};

bool IsOurs(void* opt) { return opt && *static_cast<void**>(opt) == static_cast<void*>(g_vtbl); }
void* CurrentOption(void* menu) { return *reinterpret_cast<void**>(static_cast<uint8_t*>(menu) + 0x58); }

int __fastcall AddOptionDetour(void* menu, void* edx, void* opt) {
  const bool pause = menu && *static_cast<uintptr_t*>(menu) == kPauseVtbl;
  // Read before the call: AddOption may free the option when there is no slot.
  const bool afterOptions = pause && opt && *static_cast<uintptr_t*>(opt) == kOptionsOptVtbl;
  if (pause && (g_built || menu != g_menu)) {
    g_menu = menu;
    g_count = 0;
    g_ourIndex = -1;
    g_built = false;
  }
  int r = oAddOption(menu, edx, opt);
  if (pause && r) ++g_count;
  if (afterOptions && u2::IsInGame() && !u2::IsNetworkSession()) {
    if (void* o = GameMalloc(0x48)) {
      IconOption_ctor(o, nullptr, kIconShowcase, kScShowcase, 0);
      *static_cast<void**>(o) = g_vtbl;
      // Slot 6, as 0x4C2A7D. It is AddOption 0x50DAB0 itself ([0x797CC8]), so this goes through our detour again,
      // which counts our icon: g_count is then its 1-based position, what SetInitialPos takes (RefreshDetour).
      AddOptionFn add = *reinterpret_cast<AddOptionFn*>(*static_cast<uint8_t**>(menu) + 0x18);
      int s = add(menu, nullptr, o);
      if (s) g_ourIndex = g_count;
      U2LOG("pause menu: Photo Mode icon %s", s ? "added" : "NO SLOT (deleted by the game)");
    }
  }
  return r;
}

void __fastcall RefreshDetour(void* menu, void* edx) {
  const bool pause = menu && *static_cast<uintptr_t*>(menu) == kPauseVtbl;
  if (pause && !g_built) {  // Setup's last call: the icons are all in
    g_built = true;
    if (g_selectOurs && menu == g_menu && g_ourIndex >= 0) {
      using PosFn = void(__fastcall*)(void*, void*, int);
      using UpdFn = void(__fastcall*)(void*, void*);
      uint8_t* scroller = static_cast<uint8_t*>(menu) + 0x4C;
      (*reinterpret_cast<PosFn*>(*reinterpret_cast<uint8_t**>(scroller) + 0x20))(scroller, nullptr, g_ourIndex);
      (*reinterpret_cast<UpdFn*>(*reinterpret_cast<uint8_t**>(scroller) + 4))(scroller, nullptr);
      U2LOG("pause menu: opened on Photo Mode (icon %d of %d)", g_ourIndex, g_count);
    }
    g_selectOurs = false;
  }
  oRefresh(menu, edx);
  if (!pause) return;
  void* label = *reinterpret_cast<void**>(static_cast<uint8_t*>(menu) + 0x134);
  if (IsOurs(CurrentOption(menu)) && label) FEngPrintf(label, "%s", "Photo Mode");
}

}  // namespace

bool Install() {
  using u2::hook::EntryIs;
  bool add = EntryIs(kAddOption, "\x8B\x41\x4C\x56\x8B\x74\x24\x08", 8);
  bool ref = EntryIs(kRefreshHeader, "\x56\x8B\xF1\x8B\x46\x58\x85\xC0", 8);
  bool opt = *reinterpret_cast<const uintptr_t*>(kOptionsOptVtbl + 4) == 0x4C2700 &&
             *reinterpret_cast<const uintptr_t*>(kResumeOptVtbl + 4) == kResumeReact;
  if (!add || !ref || !opt) {
    U2LOG("pause menu: code differs (AddOption %d, RefreshHeader %d, option vtables %d); no Photo Mode icon", add, ref, opt);
    return false;
  }
  if (!u2::hook::Create(kAddOption, &AddOptionDetour, &oAddOption, "AddOption 0x50DAB0") ||
      !u2::hook::Create(kRefreshHeader, &RefreshDetour, &oRefresh, "RefreshHeader 0x50DA50"))
    return false;
  return true;
}

bool PauseGame() {
  if (Var<uint8_t>(kPauseKeyBlock) || Var<uint8_t>(kPauseBlock2)) return false;
  auto p = reinterpret_cast<uint8_t**>(u2::addr::PlayersByNumber)[0];
  if (!p) return false;
  using JoyFn = void(__fastcall*)(void*, void*, int, uint32_t, uint32_t);
  Fn<JoyFn>(kPauseJoyHandler)(p, nullptr, *reinterpret_cast<int*>(p + 8), kJoyPause, 0);
  return true;
}

bool PlayerAction(uint32_t id) {
  auto p = reinterpret_cast<uint8_t**>(u2::addr::PlayersByNumber)[0];
  if (!p) return false;
  using JoyFn = void(__fastcall*)(void*, void*, int, uint32_t, uint32_t);
  // 0x602BD0 switches on id - 0x7D (0x602BD7, table 0x6035DC / 0x603588); 0x7D (POV change) is 0x602C6E.
  Fn<JoyFn>(kPauseJoyHandler)(p, nullptr, *reinterpret_cast<int*>(p + 8), id, 0);
  return true;
}

bool ReopenPauseMenu() {
  // The handler refuses silently while either pause block is set (0x602C10..0x602C2E): Career+0x7138 (0x5004C0; the
  // photo menu's block is released a little later) and [0x85EF50]+0x1C (0x5012C0). Asked again next frame meanwhile.
  if (Var<uint8_t>(kPauseKeyBlock) || Var<uint8_t>(kPauseBlock2)) return false;
  for (int i = 0; i < 2; ++i) {
    auto p = reinterpret_cast<uint8_t**>(u2::addr::PlayersByNumber)[i];
    if (!p || *reinterpret_cast<int*>(p + 8) != g_port) continue;
    using JoyFn = void(__fastcall*)(void*, void*, int, uint32_t, uint32_t);
    g_selectOurs = true;
    Fn<JoyFn>(kPauseJoyHandler)(p, nullptr, g_port, kJoyPause, 0);
    U2LOG("pause menu: back to the pause menu (port %d)", g_port);
    return true;
  }
  return false;
}

bool TakeRequest() {
  bool r = g_request;
  g_request = false;
  return r;
}
}  // namespace photomode::pause
