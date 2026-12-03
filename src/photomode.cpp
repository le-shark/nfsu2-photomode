// NFSU2 Photo Mode: controller (state machine, hooks, menu, camera, capture glue).
#include <windows.h>
#include <shlobj.h>
#include <d3d9.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "accum.h"
#include "capture.h"
#include "composite.h"
#include "crowd.h"
#include "realcar.h"
#include "composite_math.h"
#include "focusprobe.h"
#include "follow.h"
#include "frame.h"
#include "garage.h"
#include "grid.h"
#include "lens.h"
#include "mute.h"
#include "pauseentry.h"
#include "rig.h"
#include "sampling.h"
#include "supersample.h"
#include "tags.h"
#include "watermark.h"
#include "watermark_res.h"
#include "magazine_load.h"
#include "pooldiag.h"
#include "skinslots.h"
#include "reshadelink.h"
#include "settings.h"
#include "u2sdk/optmenu.h"
#include "u2sdk/crash.h"
#include "u2sdk/d3d.h"
#include "u2sdk/dev.h"
#include "u2sdk/feng.h"
#include "u2sdk/freeze.h"
#include "u2sdk/game.h"
#include "u2sdk/hook.h"
#include "u2sdk/input.h"
#include "u2sdk/log.h"
#include "u2sdk/mem.h"

namespace photomode {
namespace {
using namespace u2;

// ---- world freeze ---------------------------------------------------------------------------
// Through the game's own pause branch at 0x58132C (u2sdk/freeze.h, shared with the daylight tuner).
// (Tweak_GameSpeed = 0 is NOT equivalent: it still runs World::DoTimestep with dt = 0, which left the
// game permanently frozen after exiting.)

enum class State { Off, Active, Capturing };
// Where photo mode is open (2026-11-02, user: also in the garage; research docs/research/2026-11-02-photomode-garage-postrace.md):
// - Race: a race or free roam.
// - Garage: the front end's platform set (garage.h). No world: the subjects are the FE cars, nothing to drive or expose.
// The post-race results scene was built and dropped (user 2026-11-03); there the help bar keeps photo mode closed as before.
enum class Scene { None, Race, Garage };
// User 2026-10-19: Focus Mode got its own row (Enter on Focus cycling the modes was not discoverable); Focus is the
// distance, editable only in Manual. Quality left the menu to free the row: [Capture] DefaultQuality still sets it
// and its code stays (lens.h kQualitySamples).
// User 2026-10-19: Target is "Focus Target", above Focus Mode (it is also the orbit camera's car).
// User 2026-10-20: Drive (beta request), the last row: the menu scrolls to it (12 rows, 11 slots; u2sdk optmenu).
// User 2026-10-20: Watermark (default None) and Watermark Pos. (disabled while None), before Take Picture.
// User 2026-11-08: Magazine (default Off) under Watermark Pos.: a game magazine / DVD cover over the photo, cropped to
// its shape; Aspect Ratio, Crop to Ratio, Watermark and Watermark Pos. are grey meanwhile and keep their values.
// User 2026-11-08: Cover Model under it (the cover's model photo, Off by default; grey while Magazine is Off).
// User 2026-11-08: Background under that (Off by default; races only): the player's car cut out over the cover's
// background, as the game's covers put the car alone on it.
// User 2026-11-08: the three moved to their own Magazine screen, opened by Enter on one Magazine row in the same place
// (its value: the chosen magazine or Off), built as Composition's.
// User 2026-10-22: Take Picture is the last row, Drive above it (MenuRow skips Drive when [PhotoMode] Drive = 0).
// User 2026-10-31 (release): Wheel Angle, Rain Drops and Sound Effects, after Grid. Racer tags are key T only.
// User 2026-11-04: Rain Drops and World Sound left the menu: keys R and M only, as T.
// User 2026-11-07 (Composition, from the interface prototype tools/photomode_ui): Composition between Drive and Take
// Picture opens its own screen: Add Car, Select Car; Select Car's Enter opens move mode with the car's own rows.
enum Row { RowCamera, RowFocal, RowRoll, RowTarget, RowFocusMode, RowFocus, RowAperture, RowShutter, RowFollow, RowResolution,
           RowAspect, RowCrop, RowGrid, RowWheel, RowWatermark, RowWatermarkPos, RowMagazineMenu, RowDrive, RowComposition, RowTake, RowCount,
           // The Composition screens' rows (never in the main list; RowCount itself means "no row")
           RowAddCar = RowCount + 1, RowSelectCar, RowCarModel, RowCarMove, RowCarSpeed, RowCarSteer, RowCarDrift,
           RowCarHeading, RowCarRemove, RowKeepCars,
           // User 2026-11-08: people (crowd.h), placed and moved as cars are: Add Guy / Select Guy, and the guy's screen
           RowAddGuy, RowSelectGuy, RowGuyType, RowGuyMove, RowGuyHeading, RowGuyRemove,
           // User 2026-11-08: the Magazine screen (Enter on the main list's Magazine row)
           RowMagazine, RowDvd, RowCoverModel, RowBackground, RowEnd };
// Which screen the menu shows (SwitchMenu): the main list, Composition, a car's move mode, a guy's screen, Magazine.
enum class MenuScreen { Main, Composition, Move, Guy, Magazine };
// Composition's screens: the free camera, Delete removing the chosen car or guy.
bool IsCompositionScreen(MenuScreen s) {
  return s == MenuScreen::Composition || s == MenuScreen::Move || s == MenuScreen::Guy;
}

constexpr float kMinFocusM = 0.3f, kMaxFocusM = 500;
constexpr float kZoomRepeatFirst = 0.35f, kZoomRepeat = 0.12f;  // pad X / Y held
constexpr const char* kFooterKeys = "H - Hide/Show UI    Space - Take Picture";
constexpr const char* kFooterPad = "B - Hide/Show UI    A - Take Picture";
constexpr float kHintSettleSec = 0.25f;
constexpr float kBackGuardSec = 0.3f;  // after a key cancels a capture, the same press must not also exit
constexpr float kMinFrameLimit = 1 / 1800.f;  // see addr::FrameLimit
// The pause-menu icon resumes the race first (pauseentry.cpp); photo mode opens once the game has unpaused, given up
// after this long. The game unpauses within a few frames (Resume Race's own action); 3 s also covers a slow frame.
constexpr float kPauseOpenWindowSec = 3;
// Closing back to the pause menu: the world stays frozen while the game's pause handler brings it back, given up after
// this long (then the race resumes, logged "did not come back").
constexpr float kPauseReturnWindowSec = 2;

struct Saved {
  float gameSpeed;
  int dofEnable, mbEnable, drawHud;
  uint16_t fov;
  uint8_t cursorVisible;
  int rainEnable;
};

// What the Render3D post-hook does this frame (decided in Tick, before the frame renders).
struct FramePlan {
  bool sample = false;  // fold this frame into the accumulator (projection jittered by adj)
  bool show = false;    // draw the accumulated image over the scene
  bool hold = false;    // tile capture start: keep the frame on screen, then empty the mean
  bool showHold = false;// tile capture: draw the held frame over the zoomed tile sample
  bool resolve = false; // capture resolve frame: the mean is drawn off screen and read back (ResolvePhoto)
  bool warm = false;    // 2x capture warm-up: render into the 2x targets, don't sample
  int region = -1;      // supersample resolve: quarter of the 2x mean to resolve
  bool probeHold = false;// focus probe, frame N: keep this frame (Accum::Hold) without emptying the mean
  bool probe = false;    // focus probe, frame N+1: render the depth (focusprobe.h), show the held frame
  ProjAdjust adj;
};

// One entry of the Watermark row: a built-in (no path) or an image in the watermarks folder.
struct WmEntry {
  std::string name;
  std::wstring path;
  uint64_t stamp = 0;     // the file's write time and size: the image is decoded again only when they change
  watermark::Mark mark;   // its image is null until chosen (folder images; EnsureWatermark)
  bool bad = false;       // it could not be decoded
};

// What the focus probe measured for: the camera, the lens and the Focus Target.
struct PoseKey {
  Vec3 eye, fwd, up;
  float focal = 0;
  uint8_t* car = nullptr;
  bool operator==(const PoseKey& o) const {
    auto same = [](const Vec3& a, const Vec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
    return same(eye, o.eye) && same(fwd, o.fwd) && same(up, o.up) && focal == o.focal && car == o.car;
  }
};

// Center / Closest = autofocus on the target car's centre / nearest corner. Aim = whatever the
// view's centre ray hits first (static world or any car).
enum class FocusMode { Center, Closest, Aim, Manual };

struct PhotoMode {
  Settings cfg;
  Input input;
  Rig rig;
  Capture capture;
  State state = State::Off;
  Saved saved{};

  // menu values
  float focalMm = 50;  // any whole mm between the table's ends (lens::StepFocal)
  int fstopIdx = lens::kDefaultFStop, shutterIdx = 0, qualityIdx = 1, tiles = 1;
  FocusMode focusMode = FocusMode::Closest;  // user 2026-10-19: default Closest
  float focusDist = 5;
  float aimDist = 10;           // last aim hit; kept while the ray hits nothing
  bool aimHit = false;          // the ray hit something this frame
  int aimLogged = -2;           // verbose: last logged aim source (-1 none, 0 world, 1 car)
  float aimLoggedDist = 0;
  Follow follow = Follow::Rig;  // how the camera follows the target car while the shutter is open
  CamPose captureCam{};         // camera and car when the shutter opened
  CarPose captureCar{};
  bool uiHidden = false;
  bool grid = false;            // Grid row (grid.h): thirds lines on screen, never in the photo
  bool racerTags = false;       // key T: stays as left for the session (DrawTags)
  bool tagsDrawn = false;       // this frame: racer tags (T) or Composition's chosen-car tag (ChosenTagWanted)
  bool rainDrops = true;        // key R: the drops on the lens (g_RainEnable, ApplyRain)
  // Wheel Angle row: only what is drawn (WheelScope), per car, forgotten on closing and on Drive.
  struct WheelSet { uint8_t* car; float deg; };
  std::vector<WheelSet> wheels;
  // Composite mode (feasibility, 2026-11-06; composite.h): the exposure time the staged cars are drawn at (0 outside a
  // shutter capture), set in Tick before the frame renders.
  float compositeT = 0;
  int spawnModel = 0;  // the model list entry the next Add Car starts with (the last one placed)
  MenuScreen menuScreen = MenuScreen::Main;
  bool placing = false;  // Add Car / Move: the selected car follows the aim point until Enter places it
  bool placingNew = false;  // Add Car (Esc removes the car); else Move (Esc puts it back where it was)
  Vec3 placingFrom{};       // Move: where the car stood, and its heading
  float placingFromHeading = 0;
  bool placingGuy = false;  // placing / moving is a guy (crowd index `guy`), not the chosen car
  int guy = -1;             // the chosen guy (Select Guy), -1 = none
  int spawnGuyType = 0;     // the type the next Add Guy starts with (the last one placed)
  const char* footerShown = nullptr;  // the menu's footer text now (SyncFooter)
  int menuReopen = 0;    // frames in which a failed Open is retried (unused since SwitchMenu keeps the menu open)
  RigMode modeBeforeComposition = RigMode::Orbit;  // Camera Mode to give back when Composition is left
  Mat4 viewProj{};              // view 1's, without the sample jitter (ProjDetour), for the tags
  bool viewProjValid = false;
  float particleCarry = 0;      // shutter exposures: particle time not stepped yet (ParticleStepDetour)
  float zoomRepeat = 0;         // pad X / Y held: seconds to the next focal length step
  probe::FocusProbe probe;      // precise Aim / Closest (focusprobe.h)
  int probeStage = 0;           // 1: frame held, the probe renders next frame
  PoseKey lastPose, probedPose;
  bool probed = false;          // the probe ran for probedPose
  bool probeOk = false;         // and read: probeRes is valid
  probe::Result probeRes;
  bool captureAfterProbe = false;  // Take Picture before the probe ran: the capture starts after it
  int aspect = 0;               // Aspect Ratio row (frame.h), 0 Native
  bool crop = true;             // Crop to Ratio: the PNG without the bars
  bool keepCars = false;        // Composition's Keep Cars (user 2026-11-08): placed cars stay after photo mode closes
  grid::Overlay quadOverlay;    // the Aspect Ratio bars and the Grid lines (grid.h)
  // Watermarks (watermark.h): 0 None, 1 NFS-Planet, 2 NFS (both inside the ASI), then the images in the "watermarks" folder.
  int watermark = 0;
  watermark::Corner wmCorner = watermark::Corner::BottomRight;
  std::vector<WmEntry> wm;      // the Watermark row's list (LoadWatermarks): None, the built-ins, the folder images
  watermark::Overlay wmOverlay;
  // Magazine row (magazine_load.h): 0 Off, else a cover of the game's magazines; read from the game's files at the row's first change.
  int magazine = 0;
  int coverModel = 0;           // Cover Model row: 0 Off, else the magazine's model 1..n (magazine_load.h)
  int coverBg = 0;              // Background row: 0 Off, else the magazine's background 1..n
  watermark::Overlay bgOverlay;
  magazine::Library magazines;
  watermark::Overlay magOverlay;
  bool driving = false;         // Drive: the world runs and the car takes the driving keys (StartDrive)
  uint8_t savedShowcaseKeys = 0, savedShowcaseDpad = 0;
  int finishAtDrive = 0;        // the player's finish tick when driving started (PlayerFinishTick)
  bool openedBefore = false;    // Camera Mode, Focal Length and Roll are kept from the previous opening (Enter)
  Scene scene = Scene::None;    // where it is open (Enter)
  std::vector<int> rows;        // the menu's rows there, in order (RowsFor)
  // The camera when photo mode closed, relative to its car (SaveView / RestoreView); the garage keeps its own.
  struct View {
    bool valid = false;
    Rig rig;
    uint8_t* ref = nullptr;     // the car it was relative to; null = the default subject (the player, the garage car)
    uint8_t* target = nullptr;  // the Focus Target; null = the default subject
    Vec3 carPos{};
    float carHeading = 0;       // degrees
  };
  View view, garageView;
  std::string toast;
  float toastTime = 0;
  float backGuard = 0;          // seconds left in which Back/close keys are ignored
  float hintSettle = 0;         // seconds after opening in which keys and the mouse do not count for the footer
  bool padHint = false;         // the last input came from the pad: the menu's footer shows its buttons
  bool stickHint = false;       // a stick or trigger was off centre last frame

  Vec3 anchor{};
  // Free mode: the car the camera's MaxDistance range stays around (the target when Free mode began), so a new
  // Focus Target only changes what Center / Closest focus on (user 2026-10-19).
  uint8_t* rangeCar = nullptr;
  uint8_t* target = nullptr;  // orbit target car (World car array entry); null = player
  LARGE_INTEGER lastQpc{}, qpcFreq{};
  float lastDt = 1 / 60.f;      // the previous open frame's time (the camera and shutter steps use it)
  alignas(16) bMatrix4 camMatrix{};  // world->view matrix applied in the SetCameraMatrix hook
  bool firstFrameDone = false;
  float postExitLog = 0;      // verbose: seconds left to log game state after exit
  float pauseRequest = 0;     // seconds left to open photo mode after its pause-menu icon resumed the race
  bool fromPause = false;     // opened from the pause-menu icon: closing it goes back to the pause menu
  float returnToPause = 0;    // seconds left to bring the pause menu back (the world stays frozen meanwhile)
  bool pauseAsked = false;    // the game's pause handler was called for this return
  POINT cursorAtEnter{};

  // GPU accumulation (live preview and capture)
  Accum accum{"accum"};
  // 2x photos: the 3D pass renders into a 2W x 2H target; its own accumulator at that size.
  Supersample super;
  Accum bigAccum{"accum2x"};
  // A capture other than supersampled 2x with in-game FSAA: sample frames render into `super` at screen size,
  // without MSAA (StartCapture).
  bool noMsaa = false;
  bool reshadeLogged = false;  // ResolvePhoto said once that ReShade is in use
  bool reshadeOnScreen = false;  // this frame's back buffer already holds the photo through ReShade (ResolvePhoto)
  bool resetBeforeSample = false;  // a fresh 1x capture: empty the mean at its first sample (Render3DDetour)
  int savedStreaks = -1, savedFog = -1, savedRain = -1;  // -1 = not changed
  bool rezeroNativeFx = false;  // a device reset put the player's DOF/MB flags back; zero them again
  SampleKey accKey{};          // what the accumulated image shows
  float stillTime = 0;         // seconds the key has not changed
  FramePlan frame;
  bool uncapped = false;       // frame limiter lowered (SetUncapped)
  float savedFrameLimit = 0;
  int savedMirror = 0;
  void* savedHiddenCar = nullptr;  // the player camera's car to hide (Camera +0x280), see HiddenCarSlot
  LARGE_INTEGER previewStart{};
  bool captureContinued = false;  // the capture started from the preview's samples
  bool arrowShown = false;        // Composition's travel arrow is drawn (composite::SetArrow): never continue from its mean
  int captureFromSample = 0;
  LARGE_INTEGER captureStart{};
};
PhotoMode* g = nullptr;

// ---- original functions -------------------------------------------------------------------
using SetCameraMatrixFn = void(__fastcall*)(CameraParams*, void*, bMatrix4*, float);
using MoverUpdateFn = void(__fastcall*)(void*, void*);
using ProjFn = void(__fastcall*)(void*, void*, eView*, float, float, int);
using FeRenderFn = void(__fastcall*)(void*, void*);
using FrameFn = void(__cdecl*)();
SetCameraMatrixFn oSetCameraMatrix;
MoverUpdateFn oCubicMoverUpdate;
ProjFn oProj;
FeRenderFn oFeRender;
FrameFn oFrame;
FrameFn oRender3D;

// ---- helpers --------------------------------------------------------------------------------
float FovCal() { return g->cfg.fovCalibration > 0 ? g->cfg.fovCalibration : kDefaultVertFovScale; }
float Focal() { return g->focalMm; }
float FStop() { return lens::kFStops[g->fstopIdx]; }

void Toast(const std::string& s, float seconds = 3) {
  g->toast = s;
  g->toastTime = seconds;
  U2LOG("toast: %s", s.c_str());
}

// The whole path (OutputDir may name nested folders); an existing folder is fine.
void EnsureOutputDir() { SHCreateDirectoryExA(nullptr, g->cfg.outputDir.c_str(), nullptr); }

// The cars photo mode can aim at. In a race and after it: the player and the active AI racers (u2::RacerCars, Car*). In
// the garage: the FE cars on the set (u2::FrontEndCars, FrontEndRenderingCar*), numbered from 1. The two kinds keep
// their pose in different places, so every read goes through these.
bool InGarage() { return g->scene == Scene::Garage; }
int Subjects(RacerCar* out, int max) {
  if (!InGarage()) {  // and the composite mode's staged traffic cars, numbered -1, -2, ...
    int n = RacerCars(out, max);
    for (int k = 0; k < composite::Count() && n < max; ++k) {
      uint8_t* c = composite::Get(k)->car;
      if (!c) continue;  // a spawned car still loading
      bool listed = false;
      for (int i = 0; i < n; ++i) listed |= out[i].car == c;
      if (!listed) out[n++] = {c, -(k + 1)};
    }
    return n;
  }
  uint8_t* cars[kMaxCars];
  const int n = FrontEndCars(cars, max < kMaxCars ? max : kMaxCars);
  for (int i = 0; i < n; ++i) out[i] = {cars[i], i + 1};
  return n;
}
uint8_t* DefaultSubject() {
  if (!InGarage()) return PlayerCar();
  uint8_t* car = nullptr;
  return FrontEndCars(&car, 1) ? car : nullptr;
}
Vec3 SubjectPos(uint8_t* car) { return InGarage() ? FeCarPosition(car) : CarPosition(car); }
void SubjectAxes(uint8_t* car, Vec3 axes[3]) { InGarage() ? FeCarAxes(car, axes) : CarAxes(car, axes); }
bool SubjectBox(uint8_t* car, Vec3* mn, Vec3* mx) { return InGarage() ? FeCarLocalBox(car, mn, mx) : CarLocalBox(car, mn, mx); }

// Index of the Focus Target in that list, or -1.
int TargetIndex(const RacerCar* cars, int n) {
  for (int i = 0; i < n; ++i)
    if (cars[i].car == g->target) return i;
  return -1;
}

uint8_t* TargetCar() { return g->target ? g->target : DefaultSubject(); }

CarPose PoseOf(uint8_t* car, const Vec3& fallback);

bool UpdateAnchor() {
  // A racer that drops out (finished, parked) hands the orbit back to the player, except while the
  // shutter is open: the exposure stays on the car it started with (Car* live for the session).
  if (g->target && g->state != State::Capturing) {
    RacerCar cars[kMaxCars];
    if (TargetIndex(cars, Subjects(cars, kMaxCars)) < 0) g->target = nullptr;
  }
  uint8_t* car = TargetCar();
  if (!car) return false;
  // A staged car (composite mode) is circled where it is drawn, not where it really is.
  g->anchor = !InGarage() && composite::Contains(car) ? PoseOf(car, SubjectPos(car)).pos : SubjectPos(car);
  return true;
}

// User 2026-11-01: a racer's own name in a race, as the standings show it (DriverInfo Car+0x14, +0x90C char[16];
// 0x4C93B8..0x4C93F0); in free roam (race type [0x89E7B0] == 0, verified-in-binary.md) a number.
constexpr uintptr_t kRaceType = 0x89E7B0;
std::string CarLabel(const composite::Car* c);  // Composition's name for its car (below)
std::string RacerName(const RacerCar& c) {
  // Composition's cars by their own name, "My Eclipse" (user 2026-11-10), as on the Composition screen.
  if (c.racer < 0) {
    const composite::Car* cc = composite::Get(-c.racer - 1);
    if (cc && cc->kind == composite::Kind::Spawned && !cc->name.empty()) return CarLabel(cc);
    return "Extra car " + std::to_string(-c.racer);
  }
  if (Var<int>(kRaceType) != 0)
    if (auto driver = *reinterpret_cast<uint8_t**>(c.car + 0x14)) {
      const char* name = reinterpret_cast<const char*>(driver + 0x90C);
      if (name[0]) return std::string(name, strnlen(name, 16));
    }
  char b[32];
  std::snprintf(b, sizeof b, "Racer %d", c.racer);
  return b;
}

std::string TargetName() {
  RacerCar cars[kMaxCars];
  const int n = Subjects(cars, kMaxCars);
  if (InGarage()) {  // "Car", or "Car N" when the set shows more than one
    int i = 0;
    while (i < n && cars[i].car != TargetCar()) ++i;
    if (n <= 1 || i == n) return "Car";
    return "Car " + std::to_string(i + 1);
  }
  int i = TargetIndex(cars, n);
  if (i < 0 || cars[i].racer == 0) return "You";
  return RacerName(cars[i]);
}

// In Orbit mode the camera circles the new target; in Free mode it stays where it is (its range keeps the car it was
// near, rangeCar) and the target is only what Center / Closest focus on.
void CycleTarget(int dir) {
  if (g->rig.mode == RigMode::Free && !g->rangeCar) g->rangeCar = TargetCar();
  RacerCar cars[kMaxCars];
  int n = Subjects(cars, kMaxCars);
  if (n < 2) {
    Toast(InGarage() ? "No other cars" : "No other racers");
    return;
  }
  int i = TargetIndex(cars, n);
  g->target = cars[Wrap((i < 0 ? 0 : i) + dir, n)].car;
  UpdateAnchor();
}

// Target car (orbit target, else the player) as a pose: Car+0x50 position, Car+0x90 orientation
// rows (row 0 = forward; traffic spawner 0x42C8E7, NFSU2_CameraToolkit dllmain.cpp:151). Rows that
// are not unit vectors (car not set up yet) fall back to the world axes.
CarPose PoseOf(uint8_t* car, const Vec3& fallback) {
  CarPose c{fallback, {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
  if (car && !InGarage() && composite::PoseAt(car, g->compositeT, &c)) return c;  // staged: where it is drawn
  // Only a car of the World is read as a Car below (a spawned composite car is a menu car, and one that was just
  // replaced is freed: [game] 2026-11-06 crash reading its Car+0x554 after M). Any World car, in play or not: a racer
  // that finishes or parks during a long exposure is still read where it is, as in 1.0.0 (regression review 2026-11-10).
  if (car && !InGarage() && !IsWorldCar(car)) return c;
  if (car) {
    Vec3 axes[3];
    SubjectAxes(car, axes);
    c.pos = SubjectPos(car);
    if (std::fabs(Length(axes[0]) - 1) < 0.1f && std::fabs(Length(axes[2]) - 1) < 0.1f)
      for (int r = 0; r < 3; ++r) c.axis[r] = axes[r];
    SubjectBox(car, &c.boxMin, &c.boxMax);  // the car's own body box; the fallback box stays without one
  }
  return c;
}
CarPose TargetCarPose() { return PoseOf(TargetCar(), g->anchor); }

CamPose RigPose() {
  Vec3 eye, target, up;
  g->rig.Compute(g->anchor, &eye, &target, &up);
  return {eye, Normalize(target - eye), up};
}

PoseKey CurrentPoseKey() {
  const CamPose c = RigPose();
  return {c.eye, c.fwd, c.up, Focal(), TargetCar()};
}
// The focus probe ran for the camera as it is now (read or not; a failed read is not repeated until it moves).
bool ProbedHere() { return g->probed && g->probedPose == CurrentPoseKey(); }
// Its result (focusprobe.h), or null while the camera moves, before it ran, or when its read failed: the ray and box
// methods then stay (review 2026-10-22: an empty result had overwritten a valid Aim ray hit with "no hit").
const probe::Result* FreshProbe() { return g->probeOk && ProbedHere() ? &g->probeRes : nullptr; }

// Autofocus: the car's centre, or its nearest point (photographers focus on the near headlight): the nearest drawn
// point once the focus probe has run, else the nearest corner of an approximate car box.
float AutoFocusDistance(FocusMode mode) {
  if (mode == FocusMode::Aim) return g->aimDist;
  CamPose cam = RigPose();
  CarPose car = TargetCarPose();
  float d = mode == FocusMode::Closest ? NearestCarDepth(cam, car) : CarCentreDepth(cam, car);
  if (mode == FocusMode::Closest)
    if (const probe::Result* r = FreshProbe(); r && r->carHit) d = r->carZ;
  return d < kMinFocusM ? kMinFocusM : d;
}
// Aim autofocus: nearest hit of the view's centre ray on the static world (u2::WorldRayHit) or a
// car box (every car in play, not only the target). With no hit the last distance is kept. The garage has no collision
// world (the track is unloaded before the FE, 0x5817D0): its cars' boxes, then the focus probe's depth.
void UpdateAim() {
  CamPose cam = RigPose();
  Vec3 dir = Normalize(cam.fwd);
  float best = kMaxFocusM;
  int source = -1;
  if (float d; !InGarage() && WorldRayHit(cam.eye, dir, kMaxFocusM, &d) && d < best) best = d, source = 0;
  uint8_t* cars[kMaxCars];
  for (int i = 0, n = InGarage() ? FrontEndCars(cars, kMaxCars) : ActiveCars(cars, kMaxCars); i < n; ++i) {
    const CarPose pose = PoseOf(cars[i], SubjectPos(cars[i]));
    float d = RayCarBoxHit(cam.eye, dir, pose, best);
    if (d >= 0 && d < best) best = d, source = 1;
  }
  g->aimHit = source >= 0;
  if (g->aimHit) g->aimDist = best < kMinFocusM ? kMinFocusM : best;
  if (const probe::Result* r = FreshProbe()) {  // what is drawn at the centre (focusprobe.h) replaces the ray
    g->aimHit = r->aimHit;
    if (r->aimHit) g->aimDist = r->aimZ < kMinFocusM ? kMinFocusM : r->aimZ;
    source = r->aimHit ? 2 : -1;
  }
  if (g->cfg.verbose && (source != g->aimLogged || std::fabs(g->aimDist - g->aimLoggedDist) > 0.1f * g->aimLoggedDist)) {
    static const char* names[] = {"none", "world", "car", "depth"};
    U2LOG("aim: %s %.2f m (eye %.1f %.1f %.1f dir %.2f %.2f %.2f)", names[source + 1], g->aimDist, cam.eye.x, cam.eye.y,
          cam.eye.z, dir.x, dir.y, dir.z);
    g->aimLogged = source;
    g->aimLoggedDist = g->aimDist;
  }
}

float FocusDistance() { return g->focusMode == FocusMode::Manual ? g->focusDist : AutoFocusDistance(g->focusMode); }

// ---- GPU accumulation --------------------------------------------------------------------
// While samples are accumulated with the world frozen, the game's frame limiter (busy wait in
// 0x57EAD0 on addr::FrameLimit, 1/60 with WidescreenFix FPSLimit=-1) only slows us down.
void SetUncapped(bool on) {
  if (on == g->uncapped) return;
  if (on) {
    g->savedFrameLimit = Var<float>(addr::FrameLimit);
    Var<float>(addr::FrameLimit) = kMinFrameLimit;
  } else {
    Var<float>(addr::FrameLimit) = g->savedFrameLimit;
  }
  g->uncapped = on;
}

SampleKey CurrentKey() {
  CamPose c = RigPose();
  SampleParams p{lens::kQualitySamples[g->qualityIdx], 1, lens::ApertureRadiusM(Focal(), FStop()), FocusDistance(),
                 g->cfg.antialias};
  return {c.eye, c.fwd, c.up, FocalToGameFov(Focal(), FovCal()), p, 0};
}

void StartCapture();

// The focus probe (focusprobe.h) for Aim / Closest with an aperture: once the camera has stood still for a frame,
// that frame is held (frame N) and the next one renders the depth instead (frame N+1). Then nothing until the
// camera, the lens or the Focus Target changes.
bool ProbeWanted() {
  return (g->focusMode == FocusMode::Aim || g->focusMode == FocusMode::Closest) && FStop() > 0 && !g->probe.Failed();
}
bool ProbePending() { return ProbeWanted() && !ProbedHere(); }

// Frame N+1 follows only once frame N was really held (Render3DDetour sets probeStage 1): on a frame the game skips
// Render3D (verified-in-binary.md "Frame pacing"), the probe frame would otherwise show an old or empty copy.
void PlanProbe() {
  const PoseKey k = CurrentPoseKey();
  const bool still = k == g->lastPose;
  g->lastPose = k;
  if (!ProbePending() || !still) {
    g->probeStage = 0;
    if (g->captureAfterProbe && !ProbePending()) {
      g->captureAfterProbe = false;
      StartCapture();
    }
    return;
  }
  if (g->probeStage == 1) {  // frame N+1: the probe replaces this frame's sample
    g->frame = {};
    g->frame.probe = true;
    g->probeStage = 0;
    SetUncapped(false);
    return;
  }
  if (!g->accum.Ensure(Device())) return;  // the held copy lives in the accumulator
  g->frame.probeHold = true;
}

void OnProbe(bool ok, const probe::Result& r) {
  g->probedPose = CurrentPoseKey();
  g->probed = true;
  g->probeOk = ok;
  g->probeRes = ok ? r : probe::Result{};
  if (g->cfg.verbose)
    U2LOG("focus probe: %s, aim %s %.2f m, car %s %.2f m (%d texels)", ok ? "read" : "FAILED",
          g->probeRes.aimHit ? "hit" : "none", g->probeRes.aimZ, g->probeRes.carHit ? "hit" : "none",
          g->probeRes.carZ, g->probeRes.carTexels);
  if (g->focusMode == FocusMode::Aim) UpdateAim();
}

// Live preview: once the camera and settings have been still for [Preview] Delay, accumulate
// jittered samples (the same ones a photo uses) up to the quality's sample count and show the mean.
void UpdatePreview(float dt) {
  SampleKey key = CurrentKey();
  if (key == g->accKey) {
    g->stillTime += dt;
  } else {
    g->accum.Reset();
    g->accKey = key;
    g->stillTime = 0;
  }
  // The accumulator (about 74 MB at 1080p) only once something can use it: the preview with an aperture or AA, or
  // a capture (StartCapture creates it). Opening photo mode allocates nothing more (2026-10-18 review).
  bool want = g->cfg.previewEnable && (key.p.lensRadius > 0 || key.p.antialias);
  bool ready = (want || g->accum.Created()) && g->accum.Ensure(Device());
  int n = g->accum.Count();
  bool sample = ready && g->cfg.previewEnable && g->stillTime >= g->cfg.previewDelay &&
                (key.p.lensRadius > 0 || key.p.antialias) && n < key.p.samples;
  g->frame.sample = sample;
  g->frame.show = ready && n > 0;
  g->frame.adj = sample ? SampleAdjust(key.p, n, 0, g->accum.Width(), g->accum.Height()) : ProjAdjust{};
  SetUncapped(sample);
  if (!g->cfg.verbose) return;
  if (sample && n == 0) QueryPerformanceCounter(&g->previewStart);
  if (!sample && n == key.p.samples && g->previewStart.QuadPart) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double ms = 1000.0 * (now.QuadPart - g->previewStart.QuadPart) / g->qpcFreq.QuadPart;
    U2LOG("preview: %d samples in %.0f ms (%.0f/s)", n, ms, n * 1000.0 / (ms > 0 ? ms : 1));
    g->previewStart.QuadPart = 0;
  }
}

// Camera pose for this frame: the rig, or while a shutter exposure runs the shutter-follow pose.
CamPose CurrentPose() {
  if (g->state == State::Capturing && g->capture.Params().shutterSec > 0)
    return FollowPose(g->follow, g->captureCam, g->captureCar, TargetCarPose());
  return RigPose();
}

std::string NewPicturePath() {
  EnsureOutputDir();
  std::time_t t = std::time(nullptr);
  std::tm tm{};
  localtime_s(&tm, &t);
  char name[64];
  std::strftime(name, sizeof(name), "NFSU2_%Y%m%d_%H%M%S", &tm);
  std::string base = g->cfg.outputDir + "\\" + name;
  std::string path = base + ".png";
  for (int i = 2; GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES; ++i)
    path = base + "_" + std::to_string(i) + ".png";
  return path;
}

// ---- camera ---------------------------------------------------------------------------------
// Camera +0x280 = the car the car pass leaves out for this camera (0x631786 [checked]); written by the camera movers
// (CubicCameraMover::Update 0x4538CF: the player's car in the bumper / hood views, else 0).
void*& HiddenCarSlot() { return *reinterpret_cast<void**>(addr::PlayerCamera + 0x280); }

// While photo mode is open the game's chase camera (CubicCameraMover::Update 0x453570) is frozen,
// like NFSU2 Extra Options' "Freeze Camera" hotkey (HotkeyStuff.h writes `ret` there). That also
// keeps WidescreenFix's mouse-look (which lives inside that update) from accumulating offsets.
// We then feed the player camera ourselves through Camera::SetCameraMatrix 0x447280, the same
// function NFSU2_CameraToolkit drives.
void ApplyCamera(float dt) {
  CameraParams* cam = PlayerCamera();
  CamPose p = CurrentPose();
  CreateLookAtMatrix(&g->camMatrix, p.eye, p.eye + p.fwd, p.up);
  cam->FieldOfView = FocalToGameFov(Focal(), FovCal());
  oSetCameraMatrix(cam, nullptr, &g->camMatrix, dt);
  HiddenCarSlot() = nullptr;  // every frame: the other movers (0x44405A, 0x45257C, 0x453259, ...) write it too
}

// ---- state transitions ----------------------------------------------------------------------
Scene DetectScene() {
  if (IsInGame()) return Scene::Race;
  return garage::Present() ? Scene::Garage : Scene::None;
}

// The game never pauses in a network session (GameLoop 0x581306), so neither do we.
// Not while another ASI holds the freeze (the daylight tuner is open): its menu owns the options screen.
// In a race not over the game's pause, options, dialogs or the post-race results (the help bar is up with them). In the
// garage the help bar is part of the screen; our menu takes the input from the game's screens there (optmenu modal).
bool CanEnter(Scene s) {
  if (s == Scene::None || !Device() || freeze::AnyHeld() || IsNetworkSession()) return false;
  return s != Scene::Race || !IsGamePaused();
}

// Drive needs a race to drive in (user 2026-10-20).
bool DriveAllowed(Scene s) { return g->cfg.drive && s == Scene::Race; }

// User 2026-10-20 (after the beta report on reset settings): the camera comes back where it was left, relative to its
// car (the Focus Target, or in Free mode the car its range stayed around), turned with the car's heading. Height,
// pitch and roll stay level with the world, so a car on a slope or on its roof does not tilt the view.
float CarHeading(uint8_t* car) {
  Vec3 axes[3];
  SubjectAxes(car, axes);  // row 0 = forward (TargetCarPose)
  return std::atan2(axes[0].y, axes[0].x) * kRadToDeg;
}

// One of Subjects (the player or an active racer; in the garage an FE car). Pointers are only compared, never read.
bool IsActiveCar(uint8_t* car) {
  RacerCar cars[kMaxCars];
  for (int i = 0, n = Subjects(cars, kMaxCars); i < n; ++i)
    if (cars[i].car == car) return true;
  return false;
}

PhotoMode::View& SceneView() { return InGarage() ? g->garageView : g->view; }

// In the garage "the default subject" is the platform car, whichever of GarageMain's two FE cars shows it (they take
// turns when the car changes, GarageMain+0x4C / +0x50), so the view stays on the platform car.
void SaveView() {
  PhotoMode::View& v = SceneView();
  uint8_t* ref = g->rig.mode == RigMode::Free && g->rangeCar ? g->rangeCar : TargetCar();
  if (!ref) {
    v.valid = false;
    return;
  }
  v = {true, g->rig, ref == DefaultSubject() ? nullptr : ref, g->target, SubjectPos(ref), CarHeading(ref)};
}

// False when there is nothing to restore or its car has left the race: the camera then starts at the game camera.
bool RestoreView() {
  const auto& v = SceneView();
  uint8_t* ref = v.ref ? v.ref : DefaultSubject();
  if (!v.valid || !ref || !IsActiveCar(ref)) return false;
  g->target = v.target && IsActiveCar(v.target) ? v.target : nullptr;
  UpdateAnchor();
  const float turn = CarHeading(ref) - v.carHeading;
  const Vec3 pos = SubjectPos(ref);
  g->rig = v.rig;
  g->rig.maxDist = g->cfg.maxDistance;
  g->rig.moveSpeed = g->cfg.moveSpeed;
  g->rig.yaw += turn;
  g->rig.eye = pos + RotateAxis(v.rig.eye - v.carPos, Vec3{0, 0, 1}, turn * kDegToRad);
  g->rangeCar = g->rig.mode == RigMode::Free && ref != TargetCar() ? ref : nullptr;
  return true;
}

// ---- watermarks ---------------------------------------------------------------------------------
// User 2026-10-20: each logo at its own pixel size on a 1080-high image (scaled with the image height); margins:
// NFS-Planet a little (10), NFS and the files some (24). The built-ins are decoded once; the images in the "watermarks"
// folder next to the ASI (watermark::ListName, sorted by name) are listed again each time photo mode opens, so they can
// be added or changed in game. A folder image is decoded only when it is chosen, and only the chosen one is kept; an
// unchanged file (same size and time) is not decoded again (review 2026-10-22: every image was decoded on every
// opening, about 14 ms each, up to 470 ms and 64 MB for a large one). The choice is kept by its name.
constexpr int kBuiltinMarks = 3;  // None, NFS-Planet, NFS

// The chosen mark's image, decoding a folder image on first use; false (logged once) when it can't be read.
bool EnsureWatermark(int i) {
  if (i <= 0 || i >= static_cast<int>(g->wm.size())) return false;
  WmEntry& e = g->wm[i];
  if (e.mark.image) return true;
  if (e.bad || e.path.empty()) return false;
  auto img = std::make_shared<watermark::Image>();
  if (!watermark::LoadFileImage(e.path, img.get())) {
    U2LOG("watermark: %ls not readable as an image (or larger than 4096 x 4096); left out", e.path.c_str());
    e.bad = true;
    return false;
  }
  e.mark = {img, 1, 24};
  U2LOG("watermark: \"%s\" from %ls %dx%d", e.name.c_str(), e.path.c_str(), img->w, img->h);
  return true;
}

// Choose mark i (0 = None): a folder image chosen before is released.
void ChooseWatermark(int i) {
  if (g->watermark != i && g->watermark >= kBuiltinMarks && g->watermark < static_cast<int>(g->wm.size()))
    g->wm[g->watermark].mark.image.reset();
  g->watermark = i;
}

void LoadWatermarks() {
  using namespace watermark;
  const std::string chosen = g->watermark < static_cast<int>(g->wm.size()) ? g->wm[g->watermark].name : "";
  if (g->wm.empty()) {
    auto planet = std::make_shared<Image>(), nfs = std::make_shared<Image>();
    g->wm.resize(kBuiltinMarks);
    g->wm[0].name = "None";
    g->wm[1].name = "NFS-Planet";
    g->wm[2].name = "NFS";
    if (LoadResourceImage(IDR_WM_NFSPLANET, planet.get())) g->wm[1].mark = {planet, 1, 10};
    if (LoadResourceImage(IDR_WM_NFS, nfs.get())) g->wm[2].mark = {nfs, 1, 24};
  }
  std::vector<WmEntry> old(g->wm.begin() + kBuiltinMarks, g->wm.end());
  g->wm.resize(kBuiltinMarks);
  std::vector<WmEntry> files;
  for (FolderFile& f : ListFolder(L"watermarks")) {
    WmEntry e;
    e.name = std::move(f.name);
    e.path = std::move(f.path);
    e.stamp = f.stamp;
    for (const WmEntry& o : old)  // unchanged since the last listing: keep its image (or that it can't be read)
      if (o.path == e.path && o.stamp == e.stamp) e.mark = o.mark, e.bad = o.bad;
    files.push_back(std::move(e));
  }
  for (WmEntry& e : files) g->wm.push_back(std::move(e));
  g->watermark = 0;
  for (int i = 1; i < static_cast<int>(g->wm.size()); ++i)
    if (g->wm[i].name == chosen && EnsureWatermark(i)) {
      g->watermark = i;
      break;
    }
  for (int i = kBuiltinMarks; i < static_cast<int>(g->wm.size()); ++i)  // only the chosen one stays decoded
    if (i != g->watermark) g->wm[i].mark.image.reset();
}

// The "magazines" folder listed again as photo mode opens (as the watermarks; user 2026-11-11): a chosen custom cover is
// kept by its name, and dropped (Off) when its file is gone or no longer decodes.
void RescanMagazines() {
  if (!g->magazines.Loaded()) return;  // listed with the game's covers at the Magazine row's first change
  const bool custom = g->magazines.IsCustom(g->magazine);
  const std::string name = custom ? g->magazines.Name(g->magazine) : "";
  g->magazines.ScanFolder();
  if (!custom) return;
  const int i = g->magazines.FindCustom(name);
  if (i && g->magazines.Image(i, 0)) {
    g->magazine = i;
    if (g->coverBg > g->magazines.BackgroundCount(i)) g->coverBg = 0;
  } else {
    U2LOG("magazine: \"%s\" is no longer in the magazines folder; Magazine Off", name.c_str());
    g->magazine = 0;
    g->coverModel = 0;
    g->coverBg = 0;
  }
  g->magOverlay.Free();  // its texture is keyed by the image's address
  g->bgOverlay.Free();
}

// Native DOF and motion blur off while photo mode is open (useless for photos, docs/kb/photomode-internals.md).
// DOF = 0 only when RenderFrame's DOF-off path is the game's own code (2026-10-22, a tester's crash with
// NFSU2HDReflections ImproveMotionBlur): with DOF 0, RenderFrame jumps to 0x5D29D1 (je at 0x5D298C), 2 bytes into the
// mod's 5-byte JMP at 0x5D29CF (AeroWidescreen NFSHDReflections SOURCE/NFSU2 dllmain.cpp:231-232), so its address bytes
// run as code; one outcome changes edi, which the reload test at 0x5D2BFA compares with [0x8707C4], and the game then
// reloads its shaders every frame (the crash in NFSU2ShaderLoader). Writing the saved values back is safe: only 0
// takes that branch. Motion blur's flag is not involved (the mod never reads it). verified-in-binary.md "Effect reload
// condition".
bool DofOffPathIsOriginal() {
  return std::memcmp(reinterpret_cast<const void*>(0x5D29CF), "\x7A\x0C\xC6\x05\xCC\x07\x87\x00\x00", 9) == 0;
}

void ZeroNativeFx(bool log) {
  Var<int>(addr::g_MotionBlurEnable) = 0;
  if (DofOffPathIsOriginal()) Var<int>(addr::g_DepthOfFieldEnable) = 0;
  else if (log) U2LOG("enter: native DOF left as it is: another mod patched its off path at 0x5D29CF (HD Reflections "
                      "ImproveMotionBlur?); zeroing it would crash");
}

// The drops on the lens (rain splatter 0x5C7AB0): g_RainEnable is read per frame only by its gate 0x5CB7E7, the other
// readers are the options and the render-target setup at a device reset (u2re xref), so falling rain stays. Only ever
// turned off, as for the tile capture (verified-in-binary.md "What changes on paused frames").
void ApplyRain() { Var<int>(addr::RainEnable) = g->rainDrops ? g->saved.rainEnable : 0; }

// Wheel Angle (user 2026-10-31: purely visual). The car pass draws the wheels from copies of the matrices Car+0x130[4]
// (spin + steer) and +0x230[4] (steer) that 0x5F6820 makes every frame (0x5F6B9B..0x5F6BD1, args of CarRenderInfo::Render
// read at 0x62710D); the sim builds those with 0x5921B0 (thiscall on Car+0x40, wheel 0 / 1; 0x59CBE6) from the u16
// Car+0x40E, 65536 = 360 degrees. (0x5EC7F0's render-time set is only a second draw: writing +0x40E alone did nothing,
// [game] 2026-11-01.) For the length of Render3D they are rebuilt at our angle and then put back, so the simulation
// never sees it, and each frame keeps the current spin and ride height for shutter blur.
constexpr uintptr_t kCarSteer = 0x40E, kCarWheelSpin = 0x130, kCarWheelSteer = 0x230, kCarSub = 0x40;
constexpr uintptr_t kBuildWheelMatrix = 0x5921B0;
constexpr size_t kFrontMatrices = 2 * 0x40;  // wheels 0 and 1, front only in 0x5921B0 (0x592303)
constexpr float kMaxWheelDeg = 45;
uint16_t& CarSteer(uint8_t* car) { return *reinterpret_cast<uint16_t*>(car + kCarSteer); }

class WheelScope {
 public:
  WheelScope() {
    if (g->state == State::Off) return;
    using BuildFn = void(__fastcall*)(void*, void*, int);
    const auto build = reinterpret_cast<BuildFn>(kBuildWheelMatrix);
    for (const auto& w : g->wheels) {
      if (n_ == kMaxCars) break;
      Saved& sv = saved_[n_++];
      sv.car = w.car;
      sv.steer = CarSteer(w.car);
      std::memcpy(sv.spin, w.car + kCarWheelSpin, kFrontMatrices);
      std::memcpy(sv.turn, w.car + kCarWheelSteer, kFrontMatrices);
      CarSteer(w.car) = static_cast<uint16_t>(static_cast<int>(std::lround(w.deg * 65536 / 360)) & 0xFFFF);
      for (int i = 0; i < 2; ++i) build(w.car + kCarSub, nullptr, i);
    }
  }
  ~WheelScope() {
    for (int i = 0; i < n_; ++i) {
      Saved& sv = saved_[i];
      CarSteer(sv.car) = sv.steer;
      std::memcpy(sv.car + kCarWheelSpin, sv.spin, kFrontMatrices);
      std::memcpy(sv.car + kCarWheelSteer, sv.turn, kFrontMatrices);
    }
  }

 private:
  struct Saved {
    uint8_t* car;
    uint16_t steer;
    uint8_t spin[kFrontMatrices], turn[kFrontMatrices];
  };
  Saved saved_[kMaxCars];
  int n_ = 0;
};

PhotoMode::WheelSet* FindWheel(uint8_t* car) {
  for (auto& w : g->wheels)
    if (w.car == car) return &w;
  return nullptr;
}

// A change the mean must not keep showing (the sample key does not cover it).
void RestartPreview() {
  g->accum.Reset();
  g->stillTime = 0;
}

// The first step starts from where the car's wheels are; Ctrl: tenths of a degree.
void StepWheel(int dir) {
  uint8_t* car = TargetCar();
  if (!car || composite::IsSpawned(car)) return;  // a spawned car is no Car: its wheels are ours (composite.cpp)
  auto* w = FindWheel(car);
  if (!w) {
    const float natural = static_cast<int16_t>(CarSteer(car)) * 360.0f / 65536;
    g->wheels.push_back({car, std::round(natural)});
    w = &g->wheels.back();
  }
  const float step = g->input.KeyDown(VK_CONTROL) ? 0.1f : 1.f;
  w->deg = Clamp(w->deg + dir * step, -kMaxWheelDeg, kMaxWheelDeg);
  RestartPreview();
}

// Key R. With the game's own option off there are no drops to turn off.
void ToggleRain() {
  if (!g->saved.rainEnable) return;
  g->rainDrops = !g->rainDrops;
  ApplyRain();
  RestartPreview();
}

// The sticks are the camera here, so they must not be the menu's directions too (user 2026-11-01). The FE id table 0x7F91C8
// (stride 0x1C: +0 joy event, +4 mask bit; fe-input.md 1.4) maps the events FENG_PAD_*_ALTERNATE 0x2E..0x31 to the same
// direction bits as FENG_PAD_* 0x2A..0x2D; the second set is the left stick (XtendedInput Config-UG2 ini binds them so:
// JOY_EVENT_FENG_PAD_UP_ALTERNATE = XINPUT_GAMEPAD_LS_UP, FENG_PAD_UP = DPAD_UP, VK_UP). With their mask bits 0 the
// GetJoyPadMask 0x50C6D0 never sets a direction from them. In memory, put back on closing.
//
// Pad A and B are the picture and the menu's hiding here, so they are not its select and cancel either. Entries 8..11
// are FENG_SELECT 0x25/0x26 (bit 0x10) and FENG_CANCEL 0x27/0x28 (bit 0x20); pad and keyboard share these events
// (XtendedInput: SELECT = GAMEPAD_A and VK_RETURN), so their bits are given back only while Enter or Esc is down
// (SyncFeSelectCancel): the FE's own path then does the rest, sound and scripts included.
constexpr uintptr_t kFeIdTable = 0x7F91C8, kFeIdStride = 0x1C;
constexpr int kFeFirstEntry = 4, kFeEntries = 8;
constexpr uint32_t kFeEntryIds[kFeEntries] = {0x2E, 0x2F, 0x30, 0x31, 0x25, 0x26, 0x27, 0x28};
uint32_t g_feMasks[kFeEntries];
bool g_feOff = false;
bool g_feKeyArmed[2];  // Enter, Esc seen up since opening: a key still held from before must not press a row
uintptr_t FeEntry(int i) { return kFeIdTable + (kFeFirstEntry + i) * kFeIdStride; }
void SetFePadInput(bool on) {
  if (on == !g_feOff) return;
  for (int i = 0; i < kFeEntries; ++i)
    if (Var<uint32_t>(FeEntry(i)) != kFeEntryIds[i]) {  // not the game's table: leave it
      U2LOG("FE id table entry %d is not the game's; the pad stays on the menu", i);
      return;
    }
  for (int i = 0; i < kFeEntries; ++i) {
    if (on) Var<uint32_t>(FeEntry(i) + 4) = g_feMasks[i];
    else {
      g_feMasks[i] = Var<uint32_t>(FeEntry(i) + 4);
      Var<uint32_t>(FeEntry(i) + 4) = 0;
    }
  }
  g_feKeyArmed[0] = g_feKeyArmed[1] = false;
  g_feOff = !on;
}

void SyncFeSelectCancel() {
  if (!g_feOff) return;
  const int keys[2] = {VK_RETURN, VK_ESCAPE};
  for (int k = 0; k < 2; ++k) {
    const bool down = g->input.KeyDown(keys[k]);
    if (!down) g_feKeyArmed[k] = true;
    // Esc on the Composition screens is ours (HandleControls): as the FE's Back it would also start the package's fade-out
    // of every row (verified-in-binary.md "PAD_BACK fades the whole UI_PauseOptions screen"), and the menu stays open.
    const bool ours = k == 1 && g->menuScreen != MenuScreen::Main;
    for (int i = 4 + k * 2; i < 6 + k * 2; ++i)
      Var<uint32_t>(FeEntry(i) + 4) = down && g_feKeyArmed[k] && !ours ? g_feMasks[i] : 0;
  }
}

// The menu's rows for a scene: Drive only where there is a race to drive in; the garage has no world time to expose
// (GameLoop runs no simulation outside a race, 0x581349) and no Car to steer.
std::vector<int> RowsFor(Scene s) {
  std::vector<int> rows;
  for (int r = 0; r < RowCount; ++r) {
    if (r == RowDrive && !DriveAllowed(s)) continue;
    if (s == Scene::Garage && (r == RowShutter || r == RowFollow || r == RowWheel || r == RowComposition)) continue;
    // Composition in free roam only (user 2026-11-08: too many unknowns and risks in actual races)
    if (r == RowComposition && Var<int>(kRaceType) != 0) continue;
    rows.push_back(r);
  }
  return rows;
}

float ShutterSec() { return InGarage() ? 0 : lens::kShutters[g->shutterIdx]; }

const char* SceneName(Scene s) {
  switch (s) {
    case Scene::Race: return "race";
    case Scene::Garage: return "garage";
    default: return "none";
  }
}

// The garage set's walls (garage.h). The game camera's own spot is always allowed, so the view never jumps on opening.
void ApplyBounds(const Vec3& camPos) {
  g->rig.bounded = InGarage() && garage::CameraBox(&g->rig.boundMin, &g->rig.boundMax);
  if (!g->rig.bounded) return;
  Vec3& mn = g->rig.boundMin;
  Vec3& mx = g->rig.boundMax;
  mn = {(std::min)(mn.x, camPos.x), (std::min)(mn.y, camPos.y), (std::min)(mn.z, camPos.z)};
  mx = {(std::max)(mx.x, camPos.x), (std::max)(mx.y, camPos.y), (std::max)(mx.z, camPos.z)};
  U2LOG("enter: camera inside the set (%.1f %.1f %.1f)-(%.1f %.1f %.1f)", mn.x, mn.y, mn.z, mx.x, mx.y, mx.z);
}

void LogFrontEndCars() {
  uint8_t* cars[kMaxCars];
  const int n = FrontEndCars(cars, kMaxCars);
  U2LOG("FE cars: %d", n);
  for (int i = 0; i < n; ++i) {
    Vec3 p = FeCarPosition(cars[i]), a[3], mn, mx;
    FeCarAxes(cars[i], a);
    const bool box = FeCarLocalBox(cars[i], &mn, &mx);
    U2LOG("  FE car %d %p pos (%.2f %.2f %.2f) fwd (%.2f %.2f %.2f) up (%.2f %.2f %.2f) box %s (%.2f %.2f %.2f)-(%.2f %.2f %.2f)",
          i + 1, cars[i], p.x, p.y, p.z, a[0].x, a[0].y, a[0].z, a[2].x, a[2].y, a[2].z, box ? "yes" : "no", mn.x, mn.y,
          mn.z, mx.x, mx.y, mx.z);
  }
}

void Enter(Scene scene) {
  g->scene = scene;
  composite::SyncWorld();
  g->menuScreen = MenuScreen::Main;
  g->placing = false;
  g->placingGuy = false;
  g->guy = -1;
  g->menuReopen = 0;
  g->rows = RowsFor(scene);
  menu::SetRowCount(static_cast<int>(g->rows.size()));
  LoadWatermarks();
  RescanMagazines();
  // Composition's paint slots now, not inside the first Add Car (skinslots.h): only where Composition is offered.
  if (std::find(g->rows.begin(), g->rows.end(), RowComposition) != g->rows.end()) {
    pooldiag::Check("photo mode opened");
    skinslots::Ensure();
  }
  g->rangeCar = nullptr;
  CameraParams* cam = PlayerCamera();
  g->saved = Saved{Var<float>(addr::GameSpeed), Var<int>(addr::g_DepthOfFieldEnable), Var<int>(addr::g_MotionBlurEnable),
                   Var<int>(addr::DrawHud), cam->FieldOfView, Var<uint8_t>(addr::FECursorVisible),
                   Var<int>(addr::RainEnable)};
  g->target = nullptr;
  if (g->cfg.verbose) InGarage() ? LogFrontEndCars() : LogCars();
  if (!UpdateAnchor()) g->anchor = ToVec3(cam->Position);
  g->rig.maxDist = g->cfg.maxDistance;
  g->rig.moveSpeed = g->cfg.moveSpeed;
  // Beta feedback 2026-10-20 ("the camera settings reset everytime I deactivate it"): Camera Mode, Focal Length,
  // Roll and the camera itself (RestoreView) stay as they were left (the other rows always did); only the first
  // opening takes the game camera's focal length. Without a view to restore the camera starts at the game's.
  const float roll = g->rig.roll;
  float focal = GameFovToFocal(cam->FieldOfView, FovCal());
  const bool restored = RestoreView();
  if (!restored) {
    g->rig.InitFromCamera(ToVec3(cam->Position), ToVec3(cam->Direction), g->anchor);
    g->rig.roll = roll;
  }
  ApplyBounds(ToVec3(cam->Position));
  if (InGarage()) garage::HoldTurntable(true);
  if (!g->openedBefore) {
    g->focalMm = lens::kFocals[lens::Closest(lens::kFocals, focal)];
    g->openedBefore = true;
  }
  g->uiHidden = false;
  g->backGuard = 0;
  freeze::Hold(true);
  ZeroNativeFx(true);
  ApplyRain();
  // World sound off while open (user 2026-11-04: always, no key; mute.h), back while driving; the garage has none.
  mute::Set(!InGarage());
  SetFePadInput(false);
  g->hintSettle = kHintSettleSec;
  GetCursorPos(&g->cursorAtEnter);
  Var<uint8_t>(addr::FECursorVisible) = 0;  // hide the FE cursor, like the game's showcase photo shoot (0x4CEE11)
  g->input.SetMouseCapture(true);
  // Rear-view mirror off: it is drawn after Render3D, outside drawHud (0x5CC0D7), and would be in photos.
  g->savedMirror = Var<int>(addr::MirrorOverride);
  Var<int>(addr::MirrorOverride) = 1;
  // The bumper / hood views hide the player's car: CubicCameraMover::Update writes the car into the player camera's
  // +0x280 for view types other than 0, 1 and 5 (0x453896..0x4538CF), and the car pass skips the car held there
  // (0x631786). The mover is frozen while photo mode is open, so the car would stay hidden from every free camera.
  g->savedHiddenCar = HiddenCarSlot();
  HiddenCarSlot() = nullptr;
  g->accum.Reset();
  g->stillTime = 0;
  g->frame = {};
  g->state = State::Active;
  ApplyCamera(0);
  // Camera::StopUpdating (set only by mods such as ExOpts) makes SetCameraMatrix ignore us.
  auto rc = Var<int*>(addr::pRaceCoordinator);
  U2LOG("enter: %s (flow %d, race state %d, help bar %d, %zu rows) cam pos (%.1f %.1f %.1f) dir (%.2f %.2f %.2f) fov %u "
        "(%.0fmm) car (%.1f %.1f %.1f) stopUpdating=%d view %s",
        SceneName(scene), GameFlowState(), rc && IsInGame() ? *rc : -1, Var<uint8_t>(addr::PCHelpBarUp), g->rows.size(),
        cam->Position.x, cam->Position.y, cam->Position.z, cam->Direction.x, cam->Direction.y, cam->Direction.z,
        cam->FieldOfView, focal, g->anchor.x, g->anchor.y, g->anchor.z, Var<int>(addr::CameraStopUpdating),
        restored ? "restored" : "from the game camera");
}

// Screen-space effects that break at 2x (verified-in-binary.md "What changes on paused frames"):
// horizon fog sizes its grid from the screen. Supersampled 2x keeps light streaks/overbright (their
// buffers are swapped to 2x, supersample.cpp). Tiles also lose the streak/overbright pass (feedback
// ghosts between tiles) and the rain splatter (clip-space drops repeat per tile). Only ever turned
// off; restored by RestoreCaptureEffects.
void SetCaptureEffects(bool tiles) {
  g->savedFog = Var<int>(addr::HorizonFogEnable);
  Var<int>(addr::HorizonFogEnable) = 0;
  if (tiles) {
    g->savedStreaks = Var<int>(addr::LightStreaksEnable);
    g->savedRain = Var<int>(addr::RainEnable);
    Var<int>(addr::LightStreaksEnable) = 0;
    Var<int>(addr::RainEnable) = 0;
  }
}

void RestoreCaptureEffects() {
  if (g->savedStreaks >= 0) Var<int>(addr::LightStreaksEnable) = g->savedStreaks;
  if (g->savedFog >= 0) Var<int>(addr::HorizonFogEnable) = g->savedFog;
  if (g->savedRain >= 0) Var<int>(addr::RainEnable) = g->savedRain;
  g->savedStreaks = g->savedFog = g->savedRain = -1;
}

// SaveRegistrySettings 0x5BEEA0, cdecl(): writes every option global to the registry. The game calls it on every quit
// (the window procedure, 0x5CCE47, before PostQuitMessage), when leaving the options screen (0x49C89C) and from
// 0x4A82C0 / 0x4C5424 (investigation 2026-10-11, verified-in-binary.md "Option saves"). While photo mode is open
// DOF / motion blur (and during a capture fog, streaks, rain) are zeroed in memory, so a quit or a save then wrote
// the zeros as the player's choice ([game] 2026-10-11: "something keeps disabling motion blur and dof in settings").
// The save gets the player's values; ours go back right after. Entry 51 56 8B 35 08 30 78 00, or a leading JMP from
// NFSU2Daylight's hook on the same entry (MinHook chains).
constexpr uintptr_t kSaveRegistry = 0x5BEEA0;
using SaveRegFn = void(__cdecl*)();
SaveRegFn oSaveRegistry;
void __cdecl SaveRegistryDetour() {
  if (!g || g->state == State::Off) return oSaveRegistry();
  int dof = Var<int>(addr::g_DepthOfFieldEnable), mb = Var<int>(addr::g_MotionBlurEnable);
  int streaks = Var<int>(addr::LightStreaksEnable), fog = Var<int>(addr::HorizonFogEnable), rain = Var<int>(addr::RainEnable);
  Var<int>(addr::g_DepthOfFieldEnable) = g->saved.dofEnable;
  Var<int>(addr::g_MotionBlurEnable) = g->saved.mbEnable;
  if (g->savedStreaks >= 0) Var<int>(addr::LightStreaksEnable) = g->savedStreaks;
  if (g->savedFog >= 0) Var<int>(addr::HorizonFogEnable) = g->savedFog;
  Var<int>(addr::RainEnable) = g->saved.rainEnable;  // the R key zeroes it too
  oSaveRegistry();
  Var<int>(addr::g_DepthOfFieldEnable) = dof, Var<int>(addr::g_MotionBlurEnable) = mb;
  Var<int>(addr::LightStreaksEnable) = streaks, Var<int>(addr::HorizonFogEnable) = fog, Var<int>(addr::RainEnable) = rain;
  U2LOG("registry save while photo mode is open: the player's DOF %d / motion blur %d were written", g->saved.dofEnable,
        g->saved.mbEnable);
}

// ---- drive -------------------------------------------------------------------------------------------
// User 2026-10-20 (beta request), like the career Showcase photo shoot's Control Car (research
// docs/research/2026-10-20-photomode-drive-and-scrolling.md): the world runs and the car drives while photo mode stays
// open; the camera stays ours (Orbit follows the car, Free stays put), the menu is hidden, the preview is off.
// - The freeze is released; the race coordinator stayed in state 4 under it, so the car is in its driving input mode.
// - The keyboard gets the game's map back (u2sdk optmenu SetGameInput, 0x5B7ED0 with the saved byte) and byte
//   0x836352 = 1, which the Showcase sets so the map selector 0x5CFBF0 picks its format 2: driving keys only, no
//   pause, camera, HUD, engage, map or SMS keys (template 0x7FD330). Its other readers (0x62118F, 0x630883, 0x630C29,
//   CarRenderInfo::Render) only draw racers at full detail and with their real trunk audio parts; wheels are not
//   affected (verified-in-binary.md "Showcase byte 0x836352"). Restored when driving stops.
// - The pause-key block 0x861E78 set by the menu stays, so pad Start does not pause either.
// - Format 2 also needs [0x836353] clear (u2::addr::ShowcaseDpad); it is saved and cleared as well (review 2026-10-22).

// The player's finish: in-world player 0 ([0x8900AC], PlayersByNumber) +0x50 is the world-frame tick at which it
// finished, 0 while racing (ctor 0x5F1670 clears it at 0x5F1808; 0x5EA530 sets it once from the race-end handlers,
// 0x5EA542..0x5EA54A; verified-in-binary.md "Pause menu icons"). User 2026-10-20: a race that finishes while driving
// in photo mode ends photo mode.
int PlayerFinishTick() {
  auto p = Var<uint8_t*>(addr::PlayersByNumber);
  return p ? *reinterpret_cast<int*>(p + 0x50) : 0;
}

void RestoreDriveKeys() {
  Var<uint8_t>(addr::ShowcaseKeys) = g->savedShowcaseKeys;
  Var<uint8_t>(addr::ShowcaseDpad) = g->savedShowcaseDpad;
}

void StartDrive() {
  if (g->driving || g->state != State::Active || !DriveAllowed(g->scene)) return;
  g->driving = true;
  g->finishAtDrive = PlayerFinishTick();
  g->savedShowcaseKeys = Var<uint8_t>(addr::ShowcaseKeys);
  g->savedShowcaseDpad = Var<uint8_t>(addr::ShowcaseDpad);
  Var<uint8_t>(addr::ShowcaseKeys) = 1;
  Var<uint8_t>(addr::ShowcaseDpad) = 0;
  menu::SetHidden(true);
  menu::SetGameInput(true);
  g->wheels.clear();  // user 2026-10-31: Drive puts the wheels back
  mute::Set(false);
  freeze::Hold(false);
  g->accum.Reset();
  g->frame = {};
  SetUncapped(false);
  realcar::Kick();  // Composition's cars with a speed drive off with the world
  U2LOG("drive: on");
}

void StopDrive() {
  if (!g->driving) return;
  g->driving = false;
  RestoreDriveKeys();
  freeze::Hold(true);
  menu::SetGameInput(false);
  mute::Set(true);
  g->accum.Reset();
  g->stillTime = 0;
  // The pad button that stopped it must not also reach the menu once it shows again.
  g->backGuard = kBackGuardSec;
  U2LOG("drive: off");
}

void FreeSupersample() {
  g->noMsaa = false;
  g->resetBeforeSample = false;
  g->super.Free();
  g->bigAccum.Free();
}

// The focus probe and the overlays' GPU objects: on exit and before a device reset. A Take Picture still waiting for
// the probe stays pending after a reset (the probe runs again, then the capture starts) but not after exit.
void FreeProbeAndOverlays() {
  g->probe.Free();
  g->probed = g->probeOk = false;
  g->probeStage = 0;
  g->wmOverlay.Free();
  g->magOverlay.Free();
  g->bgOverlay.Free();
  composite::FreeMaskStates();
  g->quadOverlay.Free();
}

composite::Car* ChosenCar();  // Composition (below)
bool BackgroundAllowed();     // Magazine Background (below)
// The photo area's shape: the cover's while a magazine is chosen (the game's 335 : 430, or a custom image's own), else
// the Aspect Ratio row's (frame.h).
void PhotoShape(int mag, int aspect, int* rw, int* rh) {
  if (mag) g->magazines.Shape(mag, rw, rh);
  else frame::Ratio(aspect, rw, rh);
}

// Closed by the player (not by the game pausing or leaving gameplay) after opening from the pause menu: back there.
void Exit(const char* why, bool byPlayer = false) {
  if (g->state == State::Off) return;
  const bool backToPause = byPlayer && g->fromPause && IsInGame();
  g->fromPause = false;
  // Composition's free camera: the Camera Mode from before it, also for the view kept for the next opening (SaveView)
  if (IsCompositionScreen(g->menuScreen) && g->rig.mode != g->modeBeforeComposition)
    g->rig.SetMode(g->modeBeforeComposition, g->anchor);
  g->menuScreen = MenuScreen::Main;
  // A guy being placed or moved goes with every other guy (crowd::Clear below): only a car's placing matters here.
  const bool wasPlacing = g->placing && !g->placingGuy, wasPlacingNew = g->placingNew;
  g->placing = false;
  g->placingGuy = false;
  g->guy = -1;
  if (g->driving) {  // the freeze is set below either way
    g->driving = false;
    RestoreDriveKeys();
  }
  // Only while still there: after leaving it the cars may be gone (RestoreView then starts from the game camera).
  if (InGarage() ? garage::Present() : IsInGame()) SaveView();
  else SceneView().valid = false;
  garage::HoldTurntable(false);
  g->capture.Abort("photo mode closed");
  g->frame = {};
  g->accum.Free();  // the targets are recreated on the next enter
  FreeProbeAndOverlays();
  g->captureAfterProbe = false;
  RestoreCaptureEffects();
  FreeSupersample();
  SetUncapped(false);
  g->wheels.clear();
  composite::SetDrawState(false, 0);
  if (g->target && composite::IsSpawned(g->target)) g->target = nullptr;
  if (g->rangeCar && composite::IsSpawned(g->rangeCar)) g->rangeCar = nullptr;
  // Composition's cars: gone with photo mode unless Keep Cars (real cars then stay in the world; a car still being placed
  // is dropped, one being moved stays where it was).
  if (!g->keepCars) composite::RemoveSpawned();
  else if (composite::Car* c = ChosenCar(); c && wasPlacing) {
    if (wasPlacingNew) composite::RemoveSelected();
    else c->at = g->placingFrom, c->headingDeg = g->placingFromHeading, c->ghost = false;
  }
  if (g->keepCars && !InGarage() && IsInGame()) composite::ParkAll();  // kept cars stand still once photo mode is closed
  crowd::Clear();              // before the world runs again (an NIS must never load while ours is resident)
  mute::Set(false);
  SetFePadInput(true);
  Var<int>(addr::RainEnable) = g->saved.rainEnable;
  g->viewProjValid = false;
  Var<int>(addr::MirrorOverride) = g->savedMirror;
  HiddenCarSlot() = g->savedHiddenCar;  // the mover writes it again at its next update anyway
  // Going back to the pause menu: the world stays frozen until the game's own pause has taken over (Tick).
  freeze::Hold(backToPause);
  if (backToPause) {
    g->returnToPause = kPauseReturnWindowSec;
    g->pauseAsked = false;
  }
  Var<float>(addr::GameSpeed) = g->saved.gameSpeed;
  Var<int>(addr::g_DepthOfFieldEnable) = g->saved.dofEnable;
  Var<int>(addr::g_MotionBlurEnable) = g->saved.mbEnable;
  Var<int>(addr::DrawHud) = g->saved.drawHud;
  PlayerCamera()->FieldOfView = g->saved.fov;
  tags::Close();
  menu::Close();
  // The packages we kept from drawing (FeRenderDetour) lost every change made to them meanwhile (their intro fade-in,
  // say): drawn anew from their state now. [game] 2026-11-02: the post-race menu (since dropped) came back with only
  // "Continue".
  feng::RedrawAll();
  g->input.SetMouseCapture(false);
  Var<uint8_t>(addr::FECursorVisible) = g->saved.cursorVisible;
  // Put the cursor back: the game/WidescreenFix mouse-look reads cursor deltas.
  SetCursorPos(g->cursorAtEnter.x, g->cursorAtEnter.y);
  g->state = State::Off;
  if (g->cfg.verbose) g->postExitLog = 3;
  U2LOG("exit (%s, %s): speed=%.2f hud=%d", why, SceneName(g->scene), Var<float>(addr::GameSpeed), Var<int>(addr::DrawHud));
  g->scene = Scene::None;
}

void StartCapture() {
  if (g->driving) return;  // stop driving first (the world is moving)
  if (g->state == State::Active && ProbePending()) {  // focus on the measured point: start right after the probe
    g->captureAfterProbe = true;
    return;
  }
  if (g->capture.Saving()) {
    Toast("Still saving the previous picture");
    return;
  }
  if (!g->accum.Ensure(Device())) {
    Toast("Capture failed: no GPU accumulation");
    return;
  }
  CaptureParams p;
  p.sample = {lens::kQualitySamples[g->qualityIdx], g->tiles, lens::ApertureRadiusM(Focal(), FStop()), FocusDistance(),
              g->cfg.antialias};
  p.shutterSec = ShutterSec();
  p.outPath = NewPicturePath();
  p.aspect = g->magazine ? frame::kMagazine : g->aspect;  // a cover: its own shape, always cropped
  PhotoShape(g->magazine, g->aspect, &p.ratioW, &p.ratioH);
  p.crop = g->magazine || (g->aspect && g->crop);
  p.magazine = g->magazine;
  p.coverModel = g->coverModel;
  p.coverBg = BackgroundAllowed() ? g->coverBg : 0;
  if (p.sample.tiles > 1) {
    // 2x: supersampled in one pass (motion blur works); tiles only when the targets don't fit. The probe's targets and
    // the held copies are not needed meanwhile (7-10 bytes a pixel; rebuilt on demand).
    g->probe.Free();
    g->accum.FreeHold();
    const int w = 2 * g->accum.Width(), h = 2 * g->accum.Height();
    p.supersample = g->super.Create(Device(), w, h) && g->bigAccum.Ensure(Device(), w, h);
    if (!p.supersample) {
      FreeSupersample();
      if (p.shutterSec > 0) {
        Toast("Capture failed: not enough video memory for 2x motion blur");
        return;
      }
    }
  }
  D3DSURFACE_DESC bb;
  if (!p.supersample && d3d::BackBufferDesc(Device(), &bb) && bb.MultiSampleType != D3DMULTISAMPLE_NONE) {
    // User 2026-10-21 ("don't like" the top line of 1x photos): with MSAA the game's full-screen post-FX quads (clip
    // +-1, verified-in-binary.md "Full-screen post-FX quads") leave the top/left half of row 0 and column 0 unwritten,
    // so those samples keep the image from before bleach. Rendered without MSAA, as 2x photos are, every pixel is
    // covered (FSAA-off and 2x photos measured clean). The jittered samples still smooth the edges. Tiles too.
    g->noMsaa = g->super.Create(Device(), g->accum.Width(), g->accum.Height());
    if (!g->noMsaa) {
      FreeSupersample();
      U2LOG("capture: no screen-size target; photo with in-game FSAA (top row / left column)");
    }
  }
  if (realcar::PreRoll(true)) RestartPreview();  // a drift trail still owed (changed in the last 0.5 s)
  composite::SetArrow(nullptr);              // the travel arrow never in a photo (it was set for this frame)
  std::string err;
  if (!g->capture.Start(Device(), p, &err)) {
    FreeSupersample();
    Toast(err);
    return;
  }
  if (p.sample.tiles > 1) SetCaptureEffects(!p.supersample);
  if (p.shutterSec > 0) realcar::Kick();  // the world steps through the exposure: Composition's cars drive in it
  if (p.supersample) g->bigAccum.Reset();
  // A 1x photo without shutter is exactly what the preview accumulates: continue from its samples
  // (instant when it has converged). Anything else starts from an empty mean. Not with in-game FSAA (noMsaa): the
  // preview's samples are MSAA frames with the light top row / left column (user 2026-10-21: fresh samples instead).
  g->captureContinued = p.sample.tiles == 1 && p.shutterSec == 0 && !g->noMsaa && CurrentKey() == g->accKey &&
                        !g->arrowShown;
  // Tiles empty the mean in the Render3D hook, after holding the frame on screen (see FramePlan); a fresh 1x photo
  // empties it at its first sample (Render3DDetour), so the preview stays on screen until then.
  g->resetBeforeSample = !g->captureContinued && p.sample.tiles == 1;
  g->captureFromSample = g->captureContinued ? g->accum.Count() : 0;
  QueryPerformanceCounter(&g->captureStart);
  // Started from the controls (Space / pad X), nothing else plans this frame: keep showing the mean
  // so a converged preview doesn't flash the sharp scene for a frame.
  g->frame = {};
  g->frame.show = true;
  g->frame.hold = p.sample.tiles > 1 && !p.supersample;
  g->captureCam = RigPose();
  g->captureCar = TargetCarPose();
  g->particleCarry = 0;
  g->state = State::Capturing;
}

// Every way a capture ends (done, cancelled, failed, device reset) comes through here from Tick;
// Exit restores the same things itself.
void EndCapture() {
  // After a shutter exposure the camera stays where it ended instead of snapping back.
  if (g->capture.Params().shutterSec > 0) {
    CamPose end = CurrentPose();
    g->rig.SetPose(end.eye, end.fwd, end.up, g->anchor);
  }
  freeze::Hold(true);
  Var<float>(addr::GameSpeed) = g->saved.gameSpeed;
  Var<int>(addr::DrawHud) = g->saved.drawHud;
  RestoreCaptureEffects();
  FreeSupersample();
  SetUncapped(false);
  g->frame = {};
  // Only a continued capture leaves a mean that still matches the preview's key.
  if (!g->captureContinued) g->accum.Reset();
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  U2LOG("capture end: %.0f ms (continued from sample %d: %s)",
        1000.0 * (now.QuadPart - g->captureStart.QuadPart) / g->qpcFreq.QuadPart, g->captureFromSample,
        g->captureContinued ? "yes" : "no");
  g->state = State::Active;
}

// ---- Composition (user 2026-11-07; the flow of the interface prototype, tools/photomode_ui) ----------------------------
// Add Car is a button: Enter puts a car of the player's at the aim point (the ground under the screen centre), where it
// follows the camera; the row is then the model selector (Left / Right), and the next Enter places it (Esc removes it).
// Select Car (off with no cars) chooses a placed car; its Enter opens the car's screen, where WASD / Q E stay the free
// camera (user 2026-11-08: no key moving of the car); its rows are Model, Move, Speed, Steer, Heading, Remove Car. Move (user 2026-11-07) makes the car see-through and follow the aim point again, as Add Car does; Enter
// places it, Esc puts it back. The chosen car carries a racer tag (key T) while Select Car has the cursor and in move
// mode (UpdateTags).
bool AimGround(Vec3* at);
int CursorRow();
// User 2026-11-15: no Enter hint on Add Car / Add Person (the row says it), and "Place Car" overflowed the footer. Each
// text has a pad twin (the pad layout below, HandlePadMenu), shown while the last input was the pad (padHint).
struct Footer {
  const char* keys;
  const char* pad;
};
constexpr Footer kFooterSelect = {"Enter - Select    Esc - Back", "A - Select    B - Back"};
constexpr Footer kFooterPlacing = {"Enter - Place    Q/E - Rotate    Esc - Cancel", "A - Place    LB/RB - Rotate    B - Cancel"};
constexpr Footer kFooterBack = {"Esc - Back", "B - Back"};
constexpr Footer kFooterSpeed = {"Enter - Your Speed    Esc - Back", "A - Your Speed    B - Back"};
constexpr Footer kFooterMain = {kFooterKeys, kFooterPad};
constexpr Footer kFooterOpen = {kFooterKeys, "B - Hide/Show UI    A - Open"};  // the Composition / Magazine rows

const char* FooterText() {
  const Footer* f = &kFooterMain;
  switch (g->menuScreen) {
    case MenuScreen::Composition:
      f = g->placing ? &kFooterPlacing
          : CursorRow() == RowSelectCar || CursorRow() == RowSelectGuy ? &kFooterSelect
                                                                       : &kFooterBack;
      break;
    case MenuScreen::Move: f = g->placing ? &kFooterPlacing : CursorRow() == RowCarSpeed ? &kFooterSpeed : &kFooterBack; break;
    case MenuScreen::Guy: f = g->placing ? &kFooterPlacing : &kFooterBack; break;
    case MenuScreen::Magazine: f = &kFooterBack; break;
    default:
      if (CursorRow() == RowComposition || CursorRow() == RowMagazineMenu) f = &kFooterOpen;
      break;
  }
  return g->padHint ? f->pad : f->keys;
}
// The footer follows the screen, the cursor's row and placing; set only when it changes (u2sdk optmenu SetFooter).
void SyncFooter() {
  const char* f = FooterText();
  if (f == g->footerShown) return;
  g->footerShown = f;
  menu::SetFooter(f);
}

std::vector<int> RowsForScreen() {
  switch (g->menuScreen) {
    case MenuScreen::Composition: return {RowAddCar, RowSelectCar, RowAddGuy, RowSelectGuy, RowKeepCars};
    case MenuScreen::Move: return {RowCarModel, RowCarMove, RowCarSpeed, RowCarSteer, RowCarDrift, RowCarHeading, RowCarRemove};
    case MenuScreen::Guy: return {RowGuyType, RowGuyMove, RowGuyHeading, RowGuyRemove};
    case MenuScreen::Magazine: return {RowMagazine, RowCoverModel, RowBackground};
    default: return RowsFor(g->scene);
  }
}

// Another screen, or Add Car turning into a selector and back: the open menu takes the new rows at once (u2sdk optmenu
// SetRows, Callbacks::dynamicRows). User 2026-11-07: closing and reopening the package for it gave the game's load
// hitch on every change, and a grey Select Car could hold the cursor. The cursor goes to cursorRow.
// Composition always uses the free camera (user 2026-11-07); the main list gets the previous mode back.
void SwitchMenu(MenuScreen s, int cursorRow) {
  if (IsCompositionScreen(s) && g->menuScreen == MenuScreen::Main) {
    g->modeBeforeComposition = g->rig.mode;
    if (g->rig.mode != RigMode::Free) {
      g->rig.SetMode(RigMode::Free, g->anchor);
      g->rangeCar = nullptr;
    }
  } else if (s == MenuScreen::Main && IsCompositionScreen(g->menuScreen) && g->rig.mode != g->modeBeforeComposition) {
    g->rig.SetMode(g->modeBeforeComposition, g->anchor);
    g->rangeCar = nullptr;
  }
  g->menuScreen = s;
  g->rows = RowsForScreen();
  int idx = 0;
  for (size_t i = 0; i < g->rows.size(); ++i)
    if (g->rows[i] == cursorRow) idx = static_cast<int>(i);
  menu::SetRows(static_cast<int>(g->rows.size()), idx);
  SyncFooter();
  g_feKeyArmed[0] = g_feKeyArmed[1] = false;  // the Enter / Esc that switched must not also press a row of the new screen
}

// ---- Composition's guys (user 2026-11-08: "add people spawning. select the Guy type, move and place like car") --------
// Add Guy is a button as Add Car: Enter puts a see-through guy at the aim point, facing the camera; Left / Right choose
// the type, Q / E turn it, Enter places it, Esc removes it. Select Guy (off with no guys) chooses a placed one; its Enter
// opens the guy's screen: Type, Move (see-through, follows the aim point again; Enter places, Esc puts it back), Heading,
// Remove Guy; Delete removes it. Guys are drawn only (the game's character class has no collision) and always go when
// photo mode closes: Keep Cars is for cars, and the crowd bundle must be unloaded before the world runs (crowd.h).
bool HasGuy() { return g->guy >= 0 && g->guy < crowd::Count(); }
// "Cap Guy - Cheer", or "Cap Guy - Cheer 2" when there is more than one
std::string GuyLabel(int i) {
  if (i < 0 || i >= crowd::Count()) return "";
  int same = 0, mine = 0;
  for (int k = 0; k < crowd::Count(); ++k) {
    if (crowd::TypeOf(k) != crowd::TypeOf(i)) continue;
    ++same;
    if (k == i) mine = same;
  }
  const std::string name = crowd::TypeName(crowd::TypeOf(i));
  return same > 1 ? name + " " + std::to_string(mine) : name;
}

// A reason as a toast: its first letter capitalised ("only in free roam" -> "Only in free roam"); the menu calls
// them Person, so no "No guy:" in front (test pass 2026-11-29).
std::string Sentence(std::string s) {
  if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 'a' + 'A');
  return s;
}

void StartPlacingGuy() {
  Vec3 at;
  if (!AimGround(&at)) {
    Toast("Aim at the ground to place a person");
    return;
  }
  const CamPose cam = RigPose();
  const float facing = std::atan2(-cam.fwd.y, -cam.fwd.x) * kRadToDeg;  // looking at the camera
  std::string why;
  const int i = crowd::Add(at, facing, g->spawnGuyType, &why);
  if (i < 0) {
    Toast(Sentence(why));
    return;
  }
  crowd::SetGhost(i, true);
  g->guy = i;
  g->placing = g->placingGuy = g->placingNew = true;
  RestartPreview();
  SwitchMenu(MenuScreen::Composition, RowAddGuy);
}

void FollowAimGuy() {  // per frame while a guy is placed or moved
  if (!HasGuy()) {
    g->placing = g->placingGuy = false;
    return;
  }
  Vec3 at;
  if (AimGround(&at) && Length(at - crowd::PosOf(g->guy)) > 0.005f) {
    crowd::Place(g->guy, at, crowd::FacingOf(g->guy));
    RestartPreview();
  }
}

void StartMovingGuy() {
  if (!HasGuy()) return;
  g->placingFrom = crowd::PosOf(g->guy);
  g->placingFromHeading = crowd::FacingOf(g->guy);
  crowd::SetGhost(g->guy, true);
  g->placing = g->placingGuy = true;
  g->placingNew = false;
  RestartPreview();
  SwitchMenu(MenuScreen::Guy, RowGuyMove);
}

void FinishPlacingGuy(bool keep) {
  g->placing = g->placingGuy = false;
  if (!g->placingNew) {  // Move: placed, or back where it stood
    if (HasGuy()) {
      if (!keep) crowd::Place(g->guy, g->placingFrom, g->placingFromHeading);
      crowd::SetGhost(g->guy, false);
    }
    RestartPreview();
    SwitchMenu(MenuScreen::Guy, RowGuyMove);
    return;
  }
  if (HasGuy()) {
    if (!keep) {
      crowd::Remove(g->guy);
      g->guy = crowd::Count() - 1;
    } else {
      crowd::SetGhost(g->guy, false);
      g->spawnGuyType = crowd::TypeOf(g->guy);
      Toast(GuyLabel(g->guy) + " placed");
    }
  }
  RestartPreview();
  SwitchMenu(MenuScreen::Composition, RowAddGuy);
}

void RemoveChosenGuy() {
  if (!HasGuy()) return;
  const std::string name = GuyLabel(g->guy);
  crowd::Remove(g->guy);
  if (g->guy >= crowd::Count()) g->guy = crowd::Count() - 1;
  Toast(name + " removed");
  RestartPreview();
  SwitchMenu(MenuScreen::Composition, crowd::Count() ? RowSelectGuy : RowAddGuy);
}

void CycleGuyType(int dir) {  // Add Guy while placing, and Type
  if (!HasGuy()) return;
  std::string why;
  if (!crowd::SetType(g->guy, crowd::TypeOf(g->guy) + dir, &why)) Toast(Sentence(why));
  if (!HasGuy()) {  // the old type could not be rebuilt either
    g->guy = crowd::Count() - 1;
    g->placing = g->placingGuy = false;
    SwitchMenu(MenuScreen::Composition, RowAddGuy);
  } else if (g->placingNew) {
    g->spawnGuyType = crowd::TypeOf(g->guy);
  }
  RestartPreview();
}

composite::Car* ChosenCar() {
  composite::Car* c = composite::SelectedCar();
  return c && c->kind == composite::Kind::Spawned ? c : nullptr;
}
int SpawnedCount() {
  int n = 0;
  for (int i = 0; i < composite::Count(); ++i) n += composite::Get(i)->kind == composite::Kind::Spawned;
  return n;
}
// A spawned car's menu car is freed on a model change or removal: nothing may keep the old pointer.
void ForgetCarPointer(const composite::Car* c) {
  if (!c || !c->car) return;
  if (g->target == c->car) g->target = nullptr;
  if (g->rangeCar == c->car) g->rangeCar = nullptr;
}
// "MX-5", or "MX-5 2" when there is more than one
std::string CarLabel(const composite::Car* c) {
  if (!c) return "";
  int same = 0, mine = 0;
  for (int i = 0; i < composite::Count(); ++i) {
    const composite::Car* o = composite::Get(i);
    if (o->kind != composite::Kind::Spawned || o->name != c->name) continue;
    ++same;
    if (o == c) mine = same;
  }
  return same > 1 ? c->name + " " + std::to_string(mine) : c->name;
}

void StartPlacing() {
  Vec3 at;
  if (!AimGround(&at)) {
    Toast("Aim at the ground to place a car");
    return;
  }
  // Side on to the camera, driving to the right of the frame.
  const CamPose cam = RigPose();
  const float heading = composite::HeadingOf({cam.fwd.y, -cam.fwd.x, 0}) * kRadToDeg;
  composite::Car* car = composite::AddSpawned(at, heading, g->spawnModel);
  if (!car) {
    Toast(composite::AddError());
    return;
  }
  car->ghost = true;  // see-through until placed (composite.cpp: drawn in its own pass)
  g->placing = true;
  g->placingNew = true;
  RestartPreview();
  SwitchMenu(MenuScreen::Composition, RowAddCar);
}

void FollowAim() {  // per frame while placing
  if (g->placingGuy) return FollowAimGuy();
  composite::Car* c = ChosenCar();
  if (!c) {
    g->placing = false;
    return;
  }
  Vec3 at;
  if (AimGround(&at) && Length(at - c->at) > 0.005f) {
    c->at = at;
    RestartPreview();
  }
}

// Move: the chosen car see-through under the aim point again; the other rows are off meanwhile (IsRowEnabled).
void StartMoving() {
  composite::Car* c = ChosenCar();
  if (!c) return;
  composite::SyncPose(c);  // a real car may have driven or been knocked away since it was placed
  g->placingFrom = c->at;
  g->placingFromHeading = c->headingDeg;
  c->ghost = true;
  g->placing = true;
  g->placingNew = false;
  RestartPreview();
  SwitchMenu(MenuScreen::Move, RowCarMove);
}

void FinishPlacing(bool keep) {
  if (g->placingGuy) return FinishPlacingGuy(keep);
  composite::Car* c = ChosenCar();
  g->placing = false;
  if (!g->placingNew) {  // Move: placed, or back where it stood
    if (c) {
      if (!keep) c->at = g->placingFrom, c->headingDeg = g->placingFromHeading;
      else composite::PlaceReal(c);  // the real car to the new spot (cancelled: it never left)
      c->ghost = false;
    }
    RestartPreview();
    SwitchMenu(MenuScreen::Move, RowCarMove);
    return;
  }
  if (!keep && c) {
    ForgetCarPointer(c);
    composite::RemoveSelected();
  } else if (c) {
    c->ghost = false;
    composite::MakeReal(c);  // a real game car from here on (now, or once its model has loaded)
    Toast(CarLabel(c) + " placed");  // a load that fails later is reported then (DropFailedCars)
  }
  RestartPreview();
  SwitchMenu(MenuScreen::Composition, RowAddCar);
}

// Enter on Speed (user 2026-11-08): the player car's speed now, the length of its velocity Car+0x70 (the rigid body's,
// research composite-solid-cars; Car+0x42C, the scalar speed, logged beside it).
void MatchPlayerSpeed() {
  composite::Car* c = ChosenCar();
  uint8_t* player = PlayerCar();
  if (!c || !player) return;
  const float* v = reinterpret_cast<const float*>(player + 0x70);
  const float ms = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  c->speedKmh = Clamp(ms * 3.6f, 0.f, 350.f);  // exact (user 2026-11-08); the row shows it rounded
  U2LOG("composite: speed matched to the player's %.1f km/h (Car+0x42C %.1f km/h)", ms * 3.6f,
        *reinterpret_cast<const float*>(player + 0x42C) * 3.6f);
  char b[48];
  std::snprintf(b, sizeof b, "Speed %.0f km/h (yours)", c->speedKmh);
  Toast(b);
  RestartPreview();
}

void RemoveChosen() {
  composite::Car* c = ChosenCar();
  if (!c) return;
  const std::string name = CarLabel(c);
  ForgetCarPointer(c);
  composite::RemoveSelected();
  // The selection moves to another spawned car, if any
  if (!ChosenCar())
    for (int i = 0; i < composite::Count(); ++i)
      if (composite::Get(i)->kind == composite::Kind::Spawned) composite::Select(i);
  Toast(name + " removed");
  RestartPreview();
  SwitchMenu(MenuScreen::Composition, SpawnedCount() ? RowSelectCar : RowAddCar);
}

// A spawned car whose load failed (composite::TakeFailed) is taken out at once with the reason (user 2026-11-12: "placed"
// was shown for a car that never loaded). One being placed or moved stops being placed first.
void DropFailedCars() {
  for (int i; (i = composite::TakeFailed()) >= 0;) {
    composite::Select(i);
    composite::Car* c = ChosenCar();
    if (!c) continue;
    const std::string msg = CarLabel(c) + " could not be loaded (" + composite::StateText(*c).substr(8) + ")";
    U2LOG("composite: %s", msg.c_str());
    const bool wasPlaced = g->placing && !g->placingGuy;
    if (wasPlaced) g->placing = false;
    ForgetCarPointer(c);
    composite::RemoveSelected();
    if (!ChosenCar())
      for (int k = 0; k < composite::Count(); ++k)
        if (composite::Get(k)->kind == composite::Kind::Spawned) composite::Select(k);
    Toast(msg);
    RestartPreview();
    if (g->state != State::Off && (wasPlaced || g->menuScreen == MenuScreen::Move))
      SwitchMenu(MenuScreen::Composition, SpawnedCount() ? RowSelectCar : RowAddCar);
  }
}

void SelectNextCar(int dir) {
  const int n = composite::Count();
  for (int k = 1, i = composite::Selected(); k <= n; ++k) {
    const int j = ((i + dir * k) % n + n) % n;
    if (composite::Get(j)->kind == composite::Kind::Spawned) {
      composite::Select(j);
      return;
    }
  }
}

// ---- menu -----------------------------------------------------------------------------------
// Menu rows are read-only while the shutter is open: the exposure uses the settings it started with.
// Background: a magazine, in a race (the cut-out car is a World Car; the garage has FE cars), the mask pass installed.
bool BackgroundAllowed() { return g->magazine != 0 && g->scene == Scene::Race && composite::MaskReady(); }

// Diagnostic for "magazine makes things brighter" (2026-11-08): on each Magazine / Background change, whether the
// background's car mask pass will run, the player car's draw gates it tests (Car+0x550, the main view's bit in
// Car+0x5B4; composite.cpp MaskPass) and the dynamic light-pack list 0x835850 (head [0x835850], next = [node],
// sentinel 0x835850; 0x48E550..0x48E5CB): its length and the player's pack (CRI+0x1F88) position, which every
// Render of the car moves to the tail (0x620FC3 / 0x62105A).
void LogMagazineDiag(const char* what) {
  uint8_t* car = PlayerCar();
  int count = 0, at = -1;
  const uint8_t* cri = car ? *reinterpret_cast<uint8_t**>(car + 0x554) : nullptr;
  const uint8_t* pack = cri ? cri + 0x1F88 : nullptr;
  const auto head = reinterpret_cast<const uint8_t*>(0x835850);
  for (const uint8_t* n = *reinterpret_cast<const uint8_t* const*>(head); n && n != head && count < 256;
       n = *reinterpret_cast<const uint8_t* const*>(n), ++count)
    if (n == pack) at = count;
  U2LOG("magazine diag (%s): magazine %d, model %d, background %d -> car mask pass %s; player car %p active %d "
        "view mask %08X; dynamic light packs %d, the player's at %d",
        what, g->magazine, g->coverModel, g->coverBg, BackgroundAllowed() && g->coverBg ? "ON" : "off", car,
        car ? car[0x550] : -1, car ? *reinterpret_cast<uint32_t*>(car + 0x5B4) : 0u, count, at);
}

// Magazine on: the shape and the marks are the cover's (user 2026-11-08); the rows keep their values for Off.
bool GreyedByMagazine(int row) {
  return magazine::GreyedByMagazine(g->magazine, row == RowAspect || row == RowCrop || row == RowWatermark ||
                                                     row == RowWatermarkPos);
}

void Adjust(int row, int dir) {
  if (g->state != State::Active) return;
  if (GreyedByMagazine(row)) return;  // their values wait for Magazine Off
  const bool fine = g->input.KeyDown(VK_CONTROL);
  composite::Car* car = ChosenCar();
  switch (row) {
    case RowAddGuy:  // the type selector while placing
      if (g->placing && g->placingGuy) CycleGuyType(dir);
      break;
    case RowGuyType: CycleGuyType(dir); break;
    case RowSelectGuy:
      if (crowd::Count()) g->guy = ((g->guy + dir) % crowd::Count() + crowd::Count()) % crowd::Count();
      break;
    case RowGuyHeading:
      if (HasGuy())
        crowd::Place(g->guy, crowd::PosOf(g->guy), crowd::FacingOf(g->guy) + dir * (fine ? 1.f : 5.f)), RestartPreview();
      break;
    case RowAddCar:  // the model selector while placing
    case RowCarModel:
      if (!car || (row == RowAddCar && (!g->placing || g->placingGuy))) break;
      ForgetCarPointer(car);
      composite::CycleModel(dir);
      g->spawnModel += dir;
      RestartPreview();
      break;
    case RowSelectCar: SelectNextCar(dir); break;
    case RowKeepCars: g->keepCars = !g->keepCars; break;
    case RowCarSpeed: if (car) car->speedKmh = Clamp(car->speedKmh + dir * (fine ? 1.f : 10.f), 0.f, 350.f), RestartPreview(); break;
    case RowCarSteer: if (car) car->steerDeg = Clamp(car->steerDeg + dir * (fine ? 0.1f : 1.f), -40.f, 40.f), RestartPreview(); break;
    case RowCarDrift: {
      // User 2026-11-22: the body turns away from its path by the drift angle (+ = nose left of the direction of travel);
      // the path (Heading - Drift, Speed, Steer) stays, so the car turns about its own centre by the change.
      if (!car) break;
      const float before = car->driftDeg;
      car->driftDeg = Clamp(car->driftDeg + dir * (fine ? 1.f : 5.f), -60.f, 60.f);
      if (std::fabs(car->driftDeg) < 0.5f) car->driftDeg = 0;
      const float delta = car->driftDeg - before;
      if (composite::IsReal(car)) composite::TurnReal(car, delta);
      else car->headingDeg = composite::WrapDeg(car->headingDeg + delta);
      RestartPreview();
      break;
    }
    case RowCarHeading:
      if (!car) break;
      if (composite::IsReal(car)) composite::TurnReal(car, dir * (fine ? 1.f : 5.f));  // about its own centre
      else car->headingDeg = composite::WrapDeg(car->headingDeg + dir * (fine ? 1.f : 5.f));
      RestartPreview();
      break;
    case RowTarget: CycleTarget(dir); break;
    case RowCamera:
      g->rig.SetMode(g->rig.mode == RigMode::Orbit ? RigMode::Free : RigMode::Orbit, g->anchor);
      g->rangeCar = nullptr;  // a new Free mode starts around the target; Orbit circles the target
      break;
    // Ctrl: fine steps (user 2026-10-20), for the menu's Left / Right and the wheel alike.
    case RowFocal: g->focalMm = lens::StepFocal(g->focalMm, dir, g->input.KeyDown(VK_CONTROL)); break;
    case RowRoll: g->rig.roll = Clamp(std::round(g->rig.roll) + dir, -kMaxRoll, kMaxRoll); break;
    case RowFocusMode: {
      FocusMode prev = g->focusMode;
      g->focusMode = static_cast<FocusMode>(Wrap(static_cast<int>(g->focusMode) + dir, 4));
      if (g->focusMode == FocusMode::Aim) UpdateAim();
      // Manual starts at the distance the previous mode had, so the picture does not jump.
      if (g->focusMode == FocusMode::Manual) g->focusDist = Clamp(AutoFocusDistance(prev), kMinFocusM, kMaxFocusM);
      break;
    }
    case RowFocus:  // Manual only (IsRowEnabled)
      if (g->focusMode != FocusMode::Manual) break;
      {  // Ctrl: fine steps of 1 % (user 2026-10-21), as Ctrl on Focal Length
        const float k = g->input.KeyDown(VK_CONTROL) ? 1.01f : 1.08f;
        g->focusDist = Clamp(g->focusDist * (dir > 0 ? k : 1 / k), kMinFocusM, kMaxFocusM);
      }
      break;
    case RowAperture: g->fstopIdx = ClampInt(g->fstopIdx + dir, 0, lens::Count(lens::kFStops) - 1); break;
    case RowShutter: g->shutterIdx = ClampInt(g->shutterIdx + dir, 0, lens::Count(lens::kShutters) - 1); break;
    case RowFollow: g->follow = static_cast<Follow>(Wrap(static_cast<int>(g->follow) + dir, static_cast<int>(Follow::Count))); break;
    case RowResolution: g->tiles = ClampInt(g->tiles + dir, 1, lens::kMaxTiles); break;
    case RowAspect: g->aspect = Wrap(g->aspect + dir, frame::kCount); break;
    case RowCrop: if (g->aspect) g->crop = !g->crop; break;  // only with a ratio (IsRowEnabled)
    case RowGrid: g->grid = !g->grid; break;
    case RowWheel: StepWheel(dir); break;
    case RowWatermark:
      // The next one that can be shown (None always can); an unreadable image is skipped from then on.
      for (int n = static_cast<int>(g->wm.size()), i = Wrap(g->watermark + dir, n); ; i = Wrap(i + dir, n))
        if (i == 0 || EnsureWatermark(i)) {
          ChooseWatermark(i);
          break;
        }
      break;
    case RowWatermarkPos:  // Pos. only matters with a watermark (IsRowEnabled)
      if (g->watermark) {
        constexpr int kCorners = static_cast<int>(watermark::Corner::Count);
        g->wmCorner = static_cast<watermark::Corner>(Wrap(static_cast<int>(g->wmCorner) + dir, kCorners));
      }
      break;
    case RowMagazine:
      // Magazines and DVDs on this one row (user 2026-11-10: "they should not be separate rows"; RowDvd is unused).
      // The next cover that decodes (Off always can); one that does not stays in the list but is stepped over.
      if (g->magazines.Load()) {
        const int from = g->magazine;
        for (int n = g->magazines.Count() + 1, i = Wrap(from + dir, n); ; i = Wrap(i + dir, n)) {
          if (i == from) break;  // nothing else decodes: nothing changes
          if (i == 0 || g->magazines.Image(i, g->coverModel <= g->magazines.ModelCount(i) ? g->coverModel : 0)) {
            if (g->coverBg) RestartPreview();  // another background (or none) in the samples (DrawBackdrop)
            g->magazine = i;
            if (g->coverModel > g->magazines.ModelCount(i)) g->coverModel = 0;  // kept while the next one has it
            if (g->coverBg > g->magazines.BackgroundCount(i)) g->coverBg = 0;
            g->bgOverlay.Free();
            g->magOverlay.Free();  // its texture is keyed by the image's address, which a new cover may reuse
            LogMagazineDiag("Magazine");
            break;
          }
        }
      }
      break;
    case RowCoverModel:  // only with a magazine (IsRowEnabled)
      if (g->magazine) {
        g->coverModel = Wrap(g->coverModel + dir, g->magazines.ModelCount(g->magazine) + 1);
        g->magOverlay.Free();
      }
      break;
    case RowBackground:  // only with a magazine, in a race (IsRowEnabled)
      if (g->magazine) {
        g->coverBg = Wrap(g->coverBg + dir, g->magazines.BackgroundCount(g->magazine) + 1);
        g->bgOverlay.Free();
        RestartPreview();  // the background is drawn into each sample (DrawBackdrop), so the mean holds the old one
        LogMagazineDiag("Background");
      }
      break;
    default: break;
  }
}

bool IsActionRow(int row) {
  return row == RowTake || row == RowDrive || row == RowComposition || row == RowMagazineMenu || row == RowCarRemove ||
         row == RowCarMove ||
         (row == RowAddCar && !g->placing) || row == RowGuyRemove || row == RowGuyMove || (row == RowAddGuy && !g->placing);
}
// The focus distance is shown live in every mode but only editable in Manual (native disabled row: grey, skipped).
bool IsRowEnabled(int row) {
  if (row == RowSelectCar) return SpawnedCount() > 0 && !g->placing;
  if (row == RowSelectGuy) return crowd::Count() > 0 && !g->placing;
  if (g->placing && g->menuScreen == MenuScreen::Move) return row == RowCarMove;  // the cursor stays on Move
  if (g->placing && g->menuScreen == MenuScreen::Guy) return row == RowGuyMove;
  // Add Car / Add Guy while placing: the other rows are off, so Enter elsewhere cannot place the wrong kind
  if (g->placing && g->menuScreen == MenuScreen::Composition) return row == (g->placingGuy ? RowAddGuy : RowAddCar);
  if (row == RowFocus) return g->focusMode == FocusMode::Manual;
  if (GreyedByMagazine(row)) return false;
  if (row == RowCoverModel) return g->magazine != 0 && g->magazines.ModelCount(g->magazine) > 0;
  if (row == RowBackground) return BackgroundAllowed() && g->magazines.BackgroundCount(g->magazine) > 0;
  if (row == RowWatermarkPos) return g->watermark != 0;
  if (row == RowCrop) return g->aspect != 0;
  return true;
}

void Activate(int row) {
  if (g->state != State::Active) return;
  if (row == RowTake) StartCapture();
  else if (row == RowDrive) StartDrive();
  else if (row == RowComposition) SwitchMenu(MenuScreen::Composition, RowAddCar);
  else if (row == RowMagazineMenu) SwitchMenu(MenuScreen::Magazine, RowMagazine);
  else if (row == RowAddCar) g->placing ? FinishPlacing(true) : StartPlacing();
  else if (row == RowSelectCar) {
    if (ChosenCar()) SwitchMenu(MenuScreen::Move, RowCarModel);
  } else if (row == RowCarRemove) RemoveChosen();
  else if (row == RowCarMove) g->placing ? FinishPlacing(true) : StartMoving();
  else if (row == RowCarSpeed) MatchPlayerSpeed();
  else if (row == RowAddGuy) g->placing ? FinishPlacing(true) : StartPlacingGuy();
  else if (row == RowSelectGuy) {
    if (HasGuy()) SwitchMenu(MenuScreen::Guy, RowGuyType);
  } else if (row == RowGuyRemove) RemoveChosenGuy();
  else if (row == RowGuyMove) g->placing ? FinishPlacing(true) : StartMovingGuy();
  else if (row >= RowAddCar) {
  }  // the car's value rows: Left / Right only
  else if (row == RowWheel) {  // Enter: back to the car's own angle
    if (auto* w = FindWheel(TargetCar())) {
      g->wheels.erase(g->wheels.begin() + (w - g->wheels.data()));
      RestartPreview();
    }
  } else Adjust(row, 1);
}

// Row texts for the native menu (u2sdk optmenu draws them into UI_PauseOptions.fng).
std::string RowLabel(int row) {
  static const char* names[RowCount] = {"Camera Mode", "Focal Length", "Roll",     "Focus Target",
                                        "Focus Mode", "Focus",        "Aperture", "Shutter Speed",
                                        "Shutter Follow", "Resolution", "Aspect Ratio", "Crop to Ratio", "Grid", "Wheel Angle",
                                        "Watermark", "Watermark Pos.", "Magazine",
                                        "Drive", "Composition", "Take Picture"};
  static const char* comp[RowEnd - RowAddCar] = {"Add Car", "Select Car", "Model",      "Move",
                                                 "Speed",   "Steer",      "Drift",      "Heading",    "Remove Car", "Keep Cars",
                                                 "Add Person", "Select Person", "Type",       "Move",       "Heading",
                                                 "Remove Person", "Magazine", "DVD", "Cover Model", "Background"};
  if (row >= RowAddCar && row < RowEnd) return comp[row - RowAddCar];
  return row >= 0 && row < RowCount ? names[row] : "";
}

std::string RowValue(int row) {
  char b[64] = "";
  switch (row) {
    case RowCamera: return g->rig.mode == RigMode::Orbit ? "Orbit" : "Free";
    case RowTarget: return TargetName();
    case RowFocal: std::snprintf(b, sizeof b, "%.0f mm", Focal()); break;
    case RowRoll: std::snprintf(b, sizeof b, "%+.0f", g->rig.roll); break;
    case RowFocusMode: {
      static const char* modes[4] = {"Center", "Closest", "Aim", "Manual"};
      return modes[static_cast<int>(g->focusMode)];
    }
    case RowFocus:  // the distance the photo uses, live; Aim with nothing at the centre keeps its last distance
      if (g->focusMode == FocusMode::Aim && !g->aimHit) std::snprintf(b, sizeof b, "-- (%.1f m)", g->aimDist);
      else {  // centimetres under 10 m, so each fine step shows (user 2026-10-21)
        const float d = FocusDistance();
        std::snprintf(b, sizeof b, d < 10 ? "%.2f m" : "%.1f m", d);
      }
      break;
    case RowAperture: lens::FormatFStop(b, sizeof b, FStop()); break;
    case RowShutter: return lens::kShutterNames[g->shutterIdx];
    case RowFollow: return FollowName(g->follow);
    case RowResolution: std::snprintf(b, sizeof b, "%dx", g->tiles); break;
    case RowAspect: return frame::Name(g->aspect);
    case RowCrop: return g->crop ? "Yes" : "No";
    case RowGrid: return g->grid ? "On" : "Off";
    case RowWheel:
      if (const auto* w = FindWheel(TargetCar())) std::snprintf(b, sizeof b, "%+.1f", w->deg);
      else return "Natural";
      break;
    case RowWatermark: return g->watermark < static_cast<int>(g->wm.size()) ? g->wm[g->watermark].name : "None";
    case RowWatermarkPos: return watermark::CornerName(g->wmCorner);
    case RowMagazine: return g->magazines.Name(g->magazine);
    case RowMagazineMenu: return g->magazines.Name(g->magazine);
    case RowCoverModel: return g->magazines.ModelName(g->magazine, g->coverModel);
    case RowBackground:
      if (!g->coverBg) return "Off";
      std::snprintf(b, sizeof b, "%d", g->coverBg);  // the game names none (CAE_BG_01..03)
      break;
    case RowAddCar: return g->placing && !g->placingGuy ? CarLabel(ChosenCar()) : "";
    case RowAddGuy: return g->placing && g->placingGuy ? GuyLabel(g->guy) : "";
    case RowSelectGuy: return g->placing ? "" : GuyLabel(g->guy);
    case RowGuyType: return GuyLabel(g->guy);
    case RowGuyHeading:
      if (!HasGuy()) return "";
      {
        const float h = crowd::FacingOf(g->guy);
        std::snprintf(b, sizeof b, "%.0f\xB0", h < 0 ? h + 360 : h);
      }
      return b;
    case RowSelectCar: return g->placing ? "" : CarLabel(ChosenCar());
    case RowCarModel: return CarLabel(ChosenCar());
    case RowKeepCars: return g->keepCars ? "On" : "Off";
    default: break;
  }
  if (const composite::Car* c = ChosenCar()) {
    // The degree sign is in the menu font (ConduitMdITC_TT21i, glyph 0xB0; tools/photomode_ui)
    if (row == RowCarSpeed) std::snprintf(b, sizeof b, "%.0f km/h", c->speedKmh);
    else if (row == RowCarSteer)
      std::fabs(c->steerDeg) < 0.05f ? std::snprintf(b, sizeof b, "Straight")
                                     : std::snprintf(b, sizeof b, "%.1f\xB0 %s", std::fabs(c->steerDeg), c->steerDeg > 0 ? "Left" : "Right");
    else if (row == RowCarDrift)
      c->driftDeg == 0 ? std::snprintf(b, sizeof b, "Off")
                       : std::snprintf(b, sizeof b, "%.0f\xB0 %s", std::fabs(c->driftDeg), c->driftDeg > 0 ? "Left" : "Right");
    else if (row == RowCarHeading) {
      // User 2026-11-22: Heading is the direction of travel (the body minus its drift), so Drift never changes it.
      const float travel = composite::WrapDeg(c->headingDeg - c->driftDeg);
      std::snprintf(b, sizeof b, "%.0f\xB0", travel < 0 ? travel + 360 : travel);
    }
  }
  return b;
}

// The menu's row index to ours: the scene's rows (RowsFor) in order, so a row left out moves the ones below it up.
int MenuRow(int row) { return row >= 0 && row < static_cast<int>(g->rows.size()) ? g->rows[row] : RowCount; }
std::string MenuLabel(int row) { return RowLabel(MenuRow(row)); }
int CursorRow() { return MenuRow(menu::CurrentRow()); }
std::string MenuValue(int row) { return RowValue(MenuRow(row)); }
void MenuAdjust(int row, int dir) { Adjust(MenuRow(row), dir); }
void MenuActivate(int row) { Activate(MenuRow(row)); }
bool MenuIsAction(int row) { return IsActionRow(MenuRow(row)); }
bool MenuIsEnabled(int row) { return IsRowEnabled(MenuRow(row)); }

std::string StatusText() {
  char b[64];
  if (g->state == State::Capturing) {
    std::snprintf(b, sizeof b, "Capturing %d%%", static_cast<int>(g->capture.Progress() * 100));
    return b;
  }
  if (g->toastTime > 0) return g->toast;
  if (g->menuScreen == MenuScreen::Composition || g->menuScreen == MenuScreen::Move)
    if (const composite::Car* c = ChosenCar()) {
      const std::string st = composite::StateText(*c);  // "loading", "failed: ..."; empty when drawn
      if (!st.empty()) return CarLabel(c) + " " + st;
    }
  return g->menuScreen == MenuScreen::Move ? "Move mode" : std::string();
}

std::string TitleText() {
  switch (g->menuScreen) {
    case MenuScreen::Composition: return "Composition";
    case MenuScreen::Move: return ChosenCar() ? CarLabel(ChosenCar()) : "Composition";
    case MenuScreen::Guy: return HasGuy() ? GuyLabel(g->guy) : "Composition";
    case MenuScreen::Magazine: return "Magazine";
    default: return "Photo Mode";
  }
}

// Esc: move mode -> Composition -> the main list -> closed; while placing it removes the car being placed.
void MenuBack() {
  if (g->state == State::Capturing) g->capture.Abort("cancelled");
  else if (g->backGuard > 0) return;
  else if (g->placing) FinishPlacing(false);
  else if (g->menuScreen == MenuScreen::Move) SwitchMenu(MenuScreen::Composition, RowSelectCar);
  else if (g->menuScreen == MenuScreen::Guy) SwitchMenu(MenuScreen::Composition, RowSelectGuy);
  else if (g->menuScreen == MenuScreen::Composition) SwitchMenu(MenuScreen::Main, RowComposition);
  else if (g->menuScreen == MenuScreen::Magazine) SwitchMenu(MenuScreen::Main, RowMagazineMenu);
  else Exit("menu back", true);
}

// ---- per-frame ------------------------------------------------------------------------------
// Look: the mouse plus a stick (stickX / stickY, degrees per second at full tilt times dt). Narrow lenses get slower
// look so framing stays controllable.
void Look(RigInput* ri, float stickX, float stickY) {
  Input& in = g->input;
  const float zoomScale = Clamp(35.f / Focal(), 0.15f, 1.5f);
  const float ySign = g->cfg.invertY ? -1.f : 1.f;
  ri->lookYawDeg = (-in.MouseDX() * g->cfg.mouseSensitivity - stickX) * zoomScale;
  ri->lookPitchDeg = (-in.MouseDY() * g->cfg.mouseSensitivity + stickY) * zoomScale * ySign;
}

// Free mode keeps its range around rangeCar once the target changed (CycleTarget); else around the target.
// The camera never goes under the ground (tester 2026-11-26, Discord: "lock the free camera so it doesn't pass through
// the ground"; Claude's test pass 2026-11-29: an Orbit camera looking up at its car went 4 m under the courtyard, and a
// Free camera started from there stayed under). Each frame the eye the rig would show is checked against the static
// world (u2::WorldRayHit, as AimGround) and the rig's floor set to the ground plus kClear (rig.h Bound, both modes):
// - the world straight below a point kProbe above the eye: anything within kLen means the eye is in the open (a bridge
//   or roof above it never counts, it only looks down), and that surface is the ground;
// - nothing below at all means the eye is under the world: the surface found looking down from the subject's height
//   (the car the camera is around, which stands on the ground) at the eye's spot is the ground it went under.
// A Free eye is also moved up itself, so it does not keep sinking out of sight below the floor. Not in the garage.
void SetGroundFloor(const Vec3& subject) {
  constexpr float kClear = 0.3f, kProbe = 0.5f, kLen = 50;
  g->rig.floorZ = g->rig.pivotFloorZ = -1e30f;
  if (InGarage()) return;
  float d, ground;
  if (WorldRayHit(subject + Vec3{0, 0, 1}, {0, 0, -1}, 4, &d)) g->rig.pivotFloorZ = subject.z + 1 - d + kClear;
  Vec3 e, t, u;
  g->rig.Compute(subject, &e, &t, &u);
  if (WorldRayHit(e + Vec3{0, 0, kProbe}, {0, 0, -1}, kLen, &d)) ground = e.z + kProbe - d;
  else if (const float top = subject.z + 1; e.z < top && WorldRayHit({e.x, e.y, top}, {0, 0, -1}, top - e.z + kLen, &d))
    ground = top - d;
  else return;
  g->rig.floorZ = ground + kClear;
  if (g->rig.mode == RigMode::Free && g->rig.eye.z < g->rig.floorZ) g->rig.eye.z = g->rig.floorZ;
}

void UpdateRig(const RigInput& ri, float dt) {
  const Vec3 range = g->rig.mode == RigMode::Free && g->rangeCar ? PoseOf(g->rangeCar, g->anchor).pos : g->anchor;
  g->rig.Update(ri, dt, range);
  SetGroundFloor(g->anchor);
}

// While driving the keys and the pad drive the car: only the photo-mode key or pad Start (close), the Drive key or Esc /
// pad Back (stop driving) and mouse look are ours.
void HandleDriveControls() {
  Input& in = g->input;
  if (in.KeyPressed(g->cfg.hotkey) || in.PadPressed(PadStart)) {
    Exit("user", true);
    return;
  }
  if (in.KeyPressed(g->cfg.driveKey) || in.KeyPressed(VK_ESCAPE) || in.PadPressed(PadBack)) {
    StopDrive();
    return;
  }
  RigInput ri;
  Look(&ri, 0, 0);
  UpdateRig(ri, 0);
}

// ---- Composition keys (the menu does the rest: Add Car, Select Car, move mode) ---------------------------------------
// Where the view's centre ray meets the static world, else 15 m ahead on the ground under that point.
bool AimGround(Vec3* at) {
  const CamPose cam = RigPose();
  const Vec3 dir = Normalize(cam.fwd);
  float d;
  if (WorldRayHit(cam.eye, dir, 300, &d)) {
    *at = cam.eye + dir * d;
    return true;
  }
  Vec3 flat = Normalize(Vec3{dir.x, dir.y, 0});
  if (Length(flat) < 0.5f) return false;
  const Vec3 p = cam.eye + flat * 15;
  if (!WorldRayHit(p + Vec3{0, 0, 2}, {0, 0, -1}, 60, &d)) return false;
  *at = p + Vec3{0, 0, 2 - d};
  return true;
}

void HandleCompositeKeys(float dt) {
  Input& in = g->input;
  // While a car follows the aim point (Move, and Add Car's placing alike), Q / E turn it (user 2026-11-08), 60 deg/s,
  // Shift x4, Ctrl x0.25; WASD stay the camera. The see-through preview turns; the real car takes the heading on Enter.
  // A guy being placed or moved turns the same way (user 2026-11-08: "move and place like car").
  if (g->placing) {
    // Pad (user 2026-11-15): LB / RB, as Q / E; roll is off while placing (HandleControls).
    const float turn = (in.KeyDown('Q') || in.PadDown(PadLB) ? 1.f : 0.f) - (in.KeyDown('E') || in.PadDown(PadRB) ? 1.f : 0.f);
    const float mul = in.KeyDown(VK_SHIFT) || in.PadDown(PadLS) ? 4.f : in.KeyDown(VK_CONTROL) || in.PadDown(PadRS) ? 0.25f : 1.f;
    if (turn != 0 && g->placingGuy && HasGuy()) {
      crowd::Place(g->guy, crowd::PosOf(g->guy), crowd::FacingOf(g->guy) + turn * 60.f * mul * dt);
      RestartPreview();
    } else if (turn != 0 && !g->placingGuy)
      if (composite::Car* car = ChosenCar()) {
        car->headingDeg = composite::WrapDeg(car->headingDeg + turn * 60.f * mul * dt);
        RestartPreview();
      }
  }
  // Delete: the chosen guy on its screen or with Select Guy under the cursor; else the chosen car, on the Composition
  // screen and in move mode (not while one is being placed). The crowd spike's V key is gone: Add Guy replaces it.
  if (in.KeyPressed(VK_DELETE) && !g->placing && IsCompositionScreen(g->menuScreen)) {
    if (g->menuScreen == MenuScreen::Guy || (g->menuScreen == MenuScreen::Composition && CursorRow() == RowSelectGuy))
      RemoveChosenGuy();
    else if (ChosenCar())
      RemoveChosen();
  }
}

void HandleControls(float dt) {
  Input& in = g->input;
  const PadState& pad = in.Pad();
  if (g->driving) return HandleDriveControls();

  // Pad layout from a pad player (beta feedback 2026-10-31): A picture, B hide, Y / X lens in / out, the D-pad the menu;
  // The menu takes select and cancel from the keyboard only (SyncFeSelectCancel). Start closes, Back drives (user
  // 2026-11-02, swapped); Start does not also pause: the block byte stays set for 3 frames after closing (optmenu Close).
  if (g->backGuard <= 0 && (in.KeyPressed(g->cfg.hotkey) || in.PadPressed(PadStart))) {
    Exit("user", true);
    return;
  }
  if (g->menuScreen != MenuScreen::Main && in.KeyPressed(VK_ESCAPE) && g->backGuard <= 0) {
    MenuBack();  // one step back (SyncFeSelectCancel keeps this Esc from the FE)
    return;
  }
  // Pad on the Composition / Magazine screens (user 2026-11-15, tester: they worked with the keyboard only): A is Enter
  // on the cursor's row (place, select, open), B is Esc (cancel, back). On the main list A opens the Composition and
  // Magazine rows and takes the picture elsewhere; B hides the UI.
  if (g->menuScreen != MenuScreen::Main && g->backGuard <= 0 && in.PadPressed(PadB)) {
    if (g->uiHidden) g->uiHidden = false;  // hidden (H): B shows it again first
    else MenuBack();
    return;
  }
  if (in.PadPressed(PadA) && !g->uiHidden) {
    const int row = CursorRow();
    if (g->menuScreen != MenuScreen::Main || row == RowComposition || row == RowMagazineMenu) {
      if (IsRowEnabled(row)) Activate(row);
      return;
    }
  }
  if (in.KeyPressed('H') || (g->menuScreen == MenuScreen::Main && in.PadPressed(PadB))) g->uiHidden = !g->uiHidden;
  if (in.KeyPressed('T') && !InGarage()) g->racerTags = !g->racerTags;  // racers only
  // The garage has no rain; a DriveKey set to R stays the Drive key.
  if (in.KeyPressed('R') && !InGarage() && g->cfg.driveKey != 'R') ToggleRain();
  if (!InGarage()) HandleCompositeKeys(dt);
  if (DriveAllowed(g->scene) && (in.KeyPressed(g->cfg.driveKey) || in.PadPressed(PadBack))) {
    StartDrive();
    return;
  }
  if (in.KeyPressed(VK_SPACE) || in.PadPressed(PadA)) {
    StartCapture();
    return;
  }
  // Menu navigation (arrows / Enter / Esc, D-pad) is handled by the game's own FE.
  if (int w = in.Wheel()) Adjust(RowFocal, w);
  // One lens per press, then repeating while held.
  const int zoom = (in.PadDown(PadY) ? 1 : 0) - (in.PadDown(PadX) ? 1 : 0);
  if (in.PadPressed(PadY) || in.PadPressed(PadX)) {
    Adjust(RowFocal, zoom);
    g->zoomRepeat = kZoomRepeatFirst;
  } else if (zoom && (g->zoomRepeat -= dt) <= 0) {
    Adjust(RowFocal, zoom);
    g->zoomRepeat = kZoomRepeat;
  }
  if (in.KeyPressed(VK_OEM_4)) CycleTarget(-1);  // [ ] (pad: the Target row)
  if (in.KeyPressed(VK_OEM_6)) CycleTarget(1);

  RigInput ri;
  auto key = [&](int vk) { return in.KeyDown(vk) ? 1.f : 0.f; };
  auto button = [&](uint16_t b) { return in.PadDown(b) ? 1.f : 0.f; };
  ri.moveForward = key('W') - key('S') + pad.ly;
  ri.moveRight = key('D') - key('A') + pad.lx;
  // Q / E turn the car being placed (HandleCompositeKeys), not the camera
  const float upKeys = g->placing ? 0.f : 1.f;
  ri.moveUp = (key('E') - key('Q')) * upKeys + pad.rt - pad.lt;
  ri.speedMul = (in.KeyDown(VK_SHIFT) || in.PadDown(PadLS)) ? 4.f : ((in.KeyDown(VK_CONTROL) || in.PadDown(PadRS)) ? 0.25f : 1.f);
  Look(&ri, pad.rx * g->cfg.stickLookSpeed * dt, pad.ry * g->cfg.stickLookSpeed * dt);
  ri.rollDeg = (key('C') - key('Z') + (g->placing ? 0.f : button(PadRB) - button(PadLB))) * g->cfg.rollSpeed * dt;
  UpdateRig(ri, dt);
  if (g->placing) FollowAim();  // after the camera moved: the car stays under the screen centre
}

void LogPostExit(float dt) {
  float before = g->postExitLog;
  g->postExitLog -= dt;
  if (static_cast<int>(before) == static_cast<int>(g->postExitLog) && g->postExitLog > 0) return;
  auto rc = Var<int*>(addr::pRaceCoordinator);
  U2LOG("post-exit: flow=%d speed=%.2f hud=%d helpBar=%d rc=%d stop=%d", GameFlowState(), Var<float>(addr::GameSpeed),
        Var<int>(addr::DrawHud), Var<uint8_t>(addr::PCHelpBarUp), rc ? *rc : -1, Var<int>(addr::CameraStopUpdating));
}

void UpdateTags();
bool ChosenTagWanted();

// The footer follows the last input (user 2026-11-02). Key, mouse button, wheel, a real mouse move, or a pad button or a
// stick / trigger leaving centre; a stick held over a key press does not take the hint back. While closed only the
// open key and the pad are read: the pad's A on the pause menu's icon counts. Just after opening keys and the mouse do
// not count: the first full read shows every held key as pressed, and the cursor has just been parked.
void UpdateFooterHint() {
  constexpr float kStickHint = 0.3f;
  constexpr float kMouseHint = 8;  // pixels in a frame: a nudged desk does not count
  const Input& in = g->input;
  const PadState& p = in.Pad();
  const bool stick = std::fabs(p.lx) > kStickHint || std::fabs(p.ly) > kStickHint || std::fabs(p.rx) > kStickHint ||
                     std::fabs(p.ry) > kStickHint || p.lt > kStickHint || p.rt > kStickHint;
  const bool pad = in.PadAnyPressed() || (stick && !g->stickHint);
  g->stickHint = stick;
  const int key = in.FirstKeyPressed();
  const float mouse = std::fabs(in.MouseDX()) + std::fabs(in.MouseDY());
  const bool keys = g->hintSettle <= 0 && (key != 0 || in.Wheel() != 0 || mouse > kMouseHint);
  const bool hint = keys ? false : pad ? true : g->padHint;
  if (hint == g->padHint) return;
  g->padHint = hint;
  U2LOG("footer hint: %s (key %d wheel %d mouse %.0f)", hint ? "pad" : "keyboard", key, in.Wheel(), mouse);
  SyncFooter();
}

// ---- Test commands (Claude's test runs, user 2026-11-29: "record certain sequences to fasten things up") ------------
// With [Debug] TestCommands = 1, a file NFSU2PhotoMode.cmd next to the ASI is read once per frame, deleted, and its
// lines run in order (the driver writes it under another name and renames it, so it is never read half-written). Each
// line logs `cmd: <line> -> ok` or `-> error: <why>`. They call what the keys call (Activate = Enter on a row, Adjust =
// Left / Right, MenuBack = Esc), so a test still goes through the menu's own code; only aiming the camera and counting
// key presses are skipped. Commands:
//   open | close | back | state | mark <text>
//   enter <row label>                     Enter on that row of the current screen
//   row <row label> +N | -N | = <value>   Left / Right N times, or until the row shows <value>
//   camera <x> <y> <z> <yaw> <pitch>      Free camera there (degrees; pitch < 0 looks down)
//   orbit <yaw> <pitch> <dist> <height>
//   aim <x> <y> <z>                       turn the camera to look at that point
//   focal <mm>
//   teleport <x> <y> <z> <heading>        the player's car (centre of gravity), at rest
namespace testcmd {
std::string Lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}
std::string Trim(const std::string& s) {
  const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
// A row value as compared: lower case; letters, digits and . / - + only ("15\xB0 Left" matches "15 left").
std::string Key(const std::string& v) {
  std::string o;
  for (char c : Lower(v))
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '/' || c == '-' || c == '+') o += c;
  return o;
}
const char* ScreenName(MenuScreen s) {
  switch (s) {
    case MenuScreen::Main: return "Main";
    case MenuScreen::Composition: return "Composition";
    case MenuScreen::Move: return "Car";
    case MenuScreen::Guy: return "Person";
    case MenuScreen::Magazine: return "Magazine";
  }
  return "?";
}
// The row of the current screen whose label is `label` (any case), or -1.
int FindRow(const std::string& label) {
  for (int r : g->rows)
    if (Lower(RowLabel(r)) == Lower(label)) return r;
  return -1;
}
void LogState() {
  const CamPose c = RigPose();
  U2LOG("cmd state: state %d screen %s cursor \"%s\" placing %d camera %s eye (%.2f %.2f %.2f) yaw %.1f pitch %.1f "
        "focal %.0f",
        static_cast<int>(g->state), ScreenName(g->menuScreen), g->state != State::Off ? RowLabel(CursorRow()).c_str() : "",
        g->placing, g->rig.mode == RigMode::Orbit ? "Orbit" : "Free", c.eye.x, c.eye.y, c.eye.z, g->rig.yaw, g->rig.pitch,
        Focal());
  if (g->state != State::Off)
    for (int r : g->rows) U2LOG("cmd state:   row \"%s\" = \"%s\"", RowLabel(r).c_str(), RowValue(r).c_str());
  if (uint8_t* p = PlayerCar(); p && !InGarage()) {
    const Vec3 pos = CarPosition(p);
    U2LOG("cmd state: player car at (%.2f %.2f %.2f)", pos.x, pos.y, pos.z);
  }
  {
    // The player camera's car to hide (the bumper / hood views), the mirror (0x8707DC; the override 0x8707E4 wins
    // when non-zero), the menu hidden (H) and the racer tags (T).
    void* hid = HiddenCarSlot();
    U2LOG("cmd state: view hiddencar %s mirror %d override %d ui %s tags %s arrow %s driving %d paused %d",
          !hid ? "none" : hid == PlayerCar() ? "player" : "other", Var<int>(0x8707DC), Var<int>(addr::MirrorOverride),
          g->uiHidden ? "hidden" : "shown", g->racerTags ? "on" : "off", g->arrowShown ? "on" : "off",
          g->driving ? 1 : 0, IsGamePaused() ? 1 : 0);
  }
  for (int i = 0; i < composite::Count(); ++i) {
    const composite::Car* k = composite::Get(i);
    U2LOG("cmd state: car %d \"%s\" at (%.2f %.2f %.2f) heading %.1f speed %.0f steer %.1f drift %.0f travel %.1f%s",
          i + 1, CarLabel(k).c_str(), k->at.x, k->at.y, k->at.z, k->headingDeg, k->speedKmh, k->steerDeg, k->driftDeg,
          composite::WrapDeg(k->headingDeg - k->driftDeg), k->car ? "" : " (not loaded)");
  }
  {  // where the placed cars' game cars are now (a car record keeps its spot until it is synced)
    uint8_t* real[16];
    const int n = composite::RealCars(real, 16);
    for (int i = 0; i < n; ++i) {
      const Vec3 p = CarPosition(real[i]);
      U2LOG("cmd state: real car %d at (%.2f %.2f %.2f)", i + 1, p.x, p.y, p.z);
    }
  }
  for (int i = 0; i < crowd::Count(); ++i) {
    const Vec3 p = crowd::PosOf(i);
    U2LOG("cmd state: person %d \"%s\" at (%.2f %.2f %.2f) facing %.0f", i + 1, crowd::TypeName(crowd::TypeOf(i)).c_str(),
          p.x, p.y, p.z, crowd::FacingOf(i));
  }
}
// One command; "" = ok, else why not.
std::string Run(const std::string& line) {
  std::istringstream in(line);
  std::string verb;
  in >> verb;
  verb = Lower(verb);
  std::string rest;
  std::getline(in, rest);
  rest = Trim(rest);
  auto nums = [&](int n, float* out) {
    std::istringstream a(rest);
    for (int i = 0; i < n; ++i)
      if (!(a >> out[i])) return false;
    return true;
  };
  const bool open = g->state != State::Off;
  if (verb == "mark") {
    U2LOG("cmd mark: %s", rest.c_str());
    return "";
  }
  if (verb == "state") {
    LogState();
    return "";
  }
  if (verb == "open") {
    if (open) return "already open";
    const Scene s = DetectScene();
    if (!CanEnter(s)) return std::string("cannot open here (scene ") + SceneName(s) + ")";
    Enter(s);
    return "";
  }
  if (verb == "pause") {  // the game's pause menu, through the Esc key's own handler (pauseentry.cpp)
    if (open) return "photo mode is open";
    if (!IsInGame()) return "not in a race or free roam";
    return pause::PauseGame() ? "" : "the game refuses to pause now";
  }
  if (verb == "action") {  // an in-game action (0x7D camera view, 0x7E look back, ...) through the game's own handler
    const long id = std::strtol(rest.c_str(), nullptr, 0);
    if (id < 0x7D || id > 0xC2) return "action <0x7D..0xC2>";
    if (!IsInGame()) return "not in a race or free roam";
    return pause::PlayerAction(static_cast<uint32_t>(id)) ? "" : "no player 1";
  }
  if (verb == "teleport") {
    float v[4];
    if (!nums(4, v)) return "teleport <x> <y> <z> <heading>";
    uint8_t* p = PlayerCar();
    if (!p || InGarage()) return "no player car";
    realcar::TeleportRaw(p, {v[0], v[1], v[2]}, v[3]);
    if (open) RestartPreview();
    return "";
  }
  if (!open) return "photo mode is closed";
  if (g->state != State::Active) return "busy (capturing)";
  if (verb == "close") {
    Exit("test command", true);
    return "";
  }
  if (verb == "back") {
    MenuBack();
    return "";
  }
  if (verb == "enter" || verb == "row") {
    std::string label = rest, arg;
    if (verb == "row") {
      const size_t eq = rest.find('=');
      if (eq != std::string::npos) {  // "= value": everything after '=' (values may hold '-' or '+', e.g. "-0")
        label = Trim(rest.substr(0, eq));
        arg = "=" + Trim(rest.substr(eq + 1));
      } else {
        const size_t at = rest.find_last_of("+-");
        if (at == std::string::npos) return "row <label> +N | -N | = <value>";
        label = Trim(rest.substr(0, at));
        arg = Trim(rest.substr(at));
      }
    }
    const int r = FindRow(label);
    if (r < 0) return "no row \"" + label + "\" on the " + ScreenName(g->menuScreen) + " screen";
    if (verb == "enter") {
      Activate(r);
      return "";
    }
    if (arg[0] == '=') {
      const std::string want = Key(arg.substr(1));
      for (int dir : {1, -1}) {
        for (int i = 0; i < 400; ++i) {
          if (Key(RowValue(r)) == want) return "";
          const std::string before = RowValue(r);
          Adjust(r, dir);
          if (RowValue(r) == before) break;  // the end of a clamped row
        }
        if (Key(RowValue(r)) == want) return "";
      }
      return "\"" + label + "\" never showed \"" + want + "\" (now \"" + RowValue(r) + "\")";
    }
    const int n = std::atoi(arg.c_str() + 1);
    for (int i = 0; i < n; ++i) Adjust(r, arg[0] == '+' ? 1 : -1);
    return "";
  }
  if (verb == "camera") {
    float v[5];
    if (!nums(5, v)) return "camera <x> <y> <z> <yaw> <pitch>";
    g->rig.SetMode(RigMode::Free, g->anchor);
    g->rangeCar = nullptr;
    g->rig.eye = {v[0], v[1], v[2]};
    g->rig.yaw = v[3];
    g->rig.pitch = Clamp(v[4], -kMaxPitch, kMaxPitch);
    RestartPreview();
    return "";
  }
  if (verb == "orbit") {
    float v[4];
    if (!nums(4, v)) return "orbit <yaw> <pitch> <dist> <height>";
    g->rig.SetMode(RigMode::Orbit, g->anchor);
    g->rig.yaw = v[0];
    g->rig.pitch = Clamp(v[1], -kMaxPitch, kMaxPitch);
    g->rig.SetOrbitDist(v[2]);
    g->rig.orbitHeight = v[3];
    RestartPreview();
    return "";
  }
  if (verb == "aim") {
    float v[3];
    if (!nums(3, v)) return "aim <x> <y> <z>";
    g->rig.AimAt(Vec3{v[0], v[1], v[2]} - RigPose().eye);
    RestartPreview();
    return "";
  }
  if (verb == "focal") {
    float v[1];
    if (!nums(1, v)) return "focal <mm>";
    constexpr int n = static_cast<int>(sizeof lens::kFocals / sizeof lens::kFocals[0]);
    g->focalMm = Clamp(v[0], lens::kFocals[0], lens::kFocals[n - 1]);
    RestartPreview();
    return "";
  }
  return "unknown command";
}
}  // namespace testcmd

void RunTestCommands() {
  if (!g->cfg.testCommands) return;
  const std::string path = log::ModuleDir() + "NFSU2PhotoMode.cmd";
  std::ifstream f(path);
  if (!f) return;
  std::vector<std::string> lines;
  for (std::string l; std::getline(f, l);) {
    l = testcmd::Trim(l);
    if (!l.empty() && l[0] != '#') lines.push_back(l);
  }
  f.close();
  DeleteFileA(path.c_str());
  for (const std::string& l : lines) {
    const std::string why = testcmd::Run(l);
    if (why.empty()) U2LOG("cmd: %s -> ok", l.c_str());
    else U2LOG("cmd: %s -> error: %s", l.c_str(), why.c_str());
  }
}

void Tick() {
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  float dt = g->lastQpc.QuadPart ? static_cast<float>(now.QuadPart - g->lastQpc.QuadPart) / g->qpcFreq.QuadPart : 1 / 60.f;
  g->lastQpc = now;
  dt = Clamp(dt, 0.0f, 0.1f);

  if (g->rezeroNativeFx) {  // after a device reset (OnDeviceReset); the reset frame itself draws nothing
    g->rezeroNativeFx = false;
    if (g->state != State::Off) {
      ZeroNativeFx(false);
      ApplyRain();
    }
  }
  menu::Tick();
  RunTestCommands();
  if (g->state == State::Off) {
    // Closed: only the key that can open it, the pad only for the L3 + R3 combo; the full update polls all 255 keys
    // and the mouse every frame (2026-10-18 review).
    const int keys[1] = {g->cfg.hotkey};
    g->input.UpdateOnly(keys, 1, g->cfg.padCombo);
  } else {
    g->input.Update();
  }
  UpdateFooterHint();
  SyncFeSelectCancel();
  if (g->hintSettle > 0) g->hintSettle -= dt;
  if (g->toastTime > 0) g->toastTime -= dt;
  if (g->backGuard > 0) g->backGuard -= dt;
  if (std::string m = g->capture.TakeMessage(); !m.empty()) Toast(m, 4);

  if (g->postExitLog > 0) LogPostExit(dt);
  // Keep Cars: the game leaves free roam with photo mode closed (also caught by the World dtor hook)
  if (g->state == State::Off && composite::Count() && GameFlowState() != 6) {
    U2LOG("composite: left the world (flow %d) with %d kept cars; removed", GameFlowState(), composite::Count());
    composite::RemoveSpawned();
  }
  if (g->state == State::Off) {
    if (g->returnToPause > 0) {
      g->returnToPause -= dt;
      if (IsPauseMenuState()) {
        g->returnToPause = 0;
        freeze::Hold(false);
      } else if (!g->pauseAsked) {
        g->pauseAsked = IsInGame() && pause::ReopenPauseMenu();
      }
      if (g->returnToPause <= 0 && !IsPauseMenuState()) {
        g->returnToPause = 0;
        freeze::Hold(false);
        U2LOG("pause menu: did not come back (asked %d, flow=%d)", g->pauseAsked, GameFlowState());
      }
    }
    // The pause-menu icon resumes the race as Resume Race does (pauseentry.cpp); open once the game has unpaused.
    if (pause::TakeRequest()) g->pauseRequest = kPauseOpenWindowSec;
    if (g->pauseRequest > 0) {
      g->pauseRequest -= dt;
      if (const Scene s = DetectScene(); s == Scene::Race && CanEnter(s)) {
        g->pauseRequest = 0;
        Enter(s);
        g->fromPause = true;
        return;
      }
      if (g->pauseRequest <= 0)
        U2LOG("pause menu: photo mode not opened (flow=%d paused=%d)", GameFlowState(), IsGamePaused());
    }
    // L3 + R3 (Start would also open the game's pause menu).
    bool combo = g->cfg.padCombo && g->input.PadDown(PadLS) && g->input.PadDown(PadRS) &&
                 (g->input.PadPressed(PadLS) || g->input.PadPressed(PadRS));
    if (g->input.KeyPressed(g->cfg.hotkey) || combo) {
      const Scene s = DetectScene();
      auto rc = Var<int*>(addr::pRaceCoordinator);
      if (CanEnter(s)) Enter(s);
      else U2LOG("hotkey ignored: scene %s flow=%d race state=%d paused=%d network=%d device=%p", SceneName(s), GameFlowState(),
                 rc && IsInGame() ? *rc : -1, IsGamePaused(), IsNetworkSession(), Device());
    }
    return;
  }
  // Only the game's real pause state counts here (our own menu screen is up while photo mode is).
  if (InGarage()) {
    if (!garage::Present()) {
      Exit("left the garage");
      return;
    }
  } else if (!IsInGame() || IsPauseMenuState()) {
    Exit(IsInGame() ? "game paused" : "left gameplay");
    return;
  }
  UpdateAnchor();

  if (g->state == State::Capturing) {
    // An accumulator error mid-capture would otherwise plan the same sample forever.
    if (g->accum.Failed() || (g->capture.Params().supersample && g->bigAccum.Failed()))
      g->capture.Abort("no GPU accumulation");
    if (g->input.KeyPressed(VK_ESCAPE) || g->input.KeyPressed(g->cfg.hotkey) || g->input.PadPressed(PadB)) {
      g->capture.Abort("cancelled");
      // Esc / pad B also reach the FE as Back, possibly a frame later: don't let them exit too.
      g->backGuard = kBackGuardSec;
    }
    if (g->capture.Active() && g->frame.hold) {
      // The tile capture's first frame has not rendered yet (no 3D last frame): wait for it.
    } else if (g->capture.Active()) {
      const bool super = g->capture.Params().supersample;
      // A fresh 1x capture counts from 0 while the preview's mean is still on screen (resetBeforeSample).
      const int count = super ? g->bigAccum.Count() : g->resetBeforeSample ? 0 : g->accum.Count();
      CaptureFrame cf = g->capture.BeginFrame(count, g->lastDt);
      // Composite mode: sample k of N is drawn k / N of the shutter in (the world steps shutter / N between samples).
      {
        const CaptureParams& cp = g->capture.Params();
        g->compositeT = cf.sample && cp.shutterSec > 0 && cp.sample.samples > 0
                            ? cp.shutterSec * count / cp.sample.samples : 0;
      }
      const bool tiles = g->capture.Params().sample.tiles > 1 && !super;
      if (cf.newTile) g->accum.Reset();
      g->frame.sample = cf.sample;
      g->frame.adj = cf.adj;
      g->frame.resolve = cf.resolve;
      g->frame.region = cf.region;
      g->frame.warm = cf.warm;
      // The screen shows the developing mean (1x, 2x) or the held frame (tiles), never the jittered
      // or zoomed samples; the menu with its progress stays live on top. Resolve frames too: the photo is drawn off
      // screen (ResolvePhoto).
      g->frame.show = !tiles;
      g->frame.showHold = tiles;
      // The world stays still on resolve frames: no need to wait for the 1/60 limiter (review 2026-10-22).
      SetUncapped(((cf.sample || cf.warm) && g->capture.Params().shutterSec == 0) || cf.resolve);
      // Shutter samples advance the world by a small, non-zero time step through the normal
      // (unpaused) loop path; otherwise the world stays on the game's own pause path.
      freeze::Hold(cf.nextGameSpeed <= 0);
      Var<float>(addr::GameSpeed) = cf.nextGameSpeed > 0 ? cf.nextGameSpeed : g->saved.gameSpeed;
    } else {
      EndCapture();
    }
    ApplyCamera(g->lastDt);
  } else {
    g->compositeT = 0;
    HandleControls(dt);
    if (g->state == State::Off) return;
    if (g->driving) {
      int fin = PlayerFinishTick();
      if (fin != 0 && fin != g->finishAtDrive) {
        Exit("race finished while driving");
        return;
      }
    }
    if (g->state == State::Active) {
      ApplyCamera(g->lastDt);
      if (g->focusMode == FocusMode::Aim) UpdateAim();
      if (g->driving) {  // the world moves: no accumulation (it would ghost), no uncapped frames
        g->accum.Reset();
        g->frame = {};
        SetUncapped(false);
      } else {
        UpdatePreview(dt);
        PlanProbe();
      }
    }
  }
  if (!InGarage()) {
    composite::Tick();  // spawned cars' loads
    // Drifting Composition cars get their smoke trail in the frozen scene (realcar.h), on the car's screen too, 0.5 s after
    // the last change (user 2026-11-22: see what the car's smoke is like while adjusting it; the replay no longer touches
    // other smoke); the preview starts again with it.
    if (g->state == State::Active && !g->driving && !g->placing && realcar::PreRoll()) RestartPreview();
    DropFailedCars();
  }
  composite::SetDrawState(g->state != State::Off && !InGarage(), g->compositeT);
  {
    // The travel arrow over the car being set up: only on its screen, never in a photo, a capture or the focus probe; the
    // preview restarts when it appears or goes, so the mean never fades it in or out (StartCapture never continues from a
    // mean that holds it).
    // Only for a drifting car (user 2026-11-26): without drift the car points where it goes.
    composite::Car* arrow = g->state == State::Active && !g->driving && !g->placing && !g->frame.probe &&
                                    g->menuScreen == MenuScreen::Move && !InGarage()
                                ? ChosenCar()
                                : nullptr;
    if (arrow && arrow->driftDeg == 0) arrow = nullptr;
    composite::SetArrow(arrow);
    const bool shown = composite::ArrowShown();
    if (shown != g->arrowShown) RestartPreview();
    g->arrowShown = shown;
  }
  if (!menu::Open()) {
    // SwitchMenu closed it to rebuild the rows: the old package may take a frame or two to go.
    if (g->menuReopen > 0) {
      if (--g->menuReopen == 0) U2LOG("menu: did not reopen after a screen change");
      g->lastDt = dt > 0 ? dt : g->lastDt;
      return;
    }
    Exit("menu unavailable");
    return;
  }
  g->menuReopen = 0;
  const bool wasHidden = menu::IsHidden();
  menu::SetHidden((g->uiHidden && g->state == State::Active) || g->driving);
  if (wasHidden && !menu::IsHidden()) feng::RedrawAll();  // our menu's changes while hidden (FeRenderDetour)
  // Esc / pad B cancel a capture here (HandleFrame); reaching the menu as Back they also faded every row out for good
  // (user 2026-10-22: only the grey Focus row was left), so the menu takes no input meanwhile.
  menu::SetInputBlocked(g->state == State::Capturing || g->backGuard > 0);
  SyncFooter();
  menu::Update(TitleText(), StatusText());
  // The chosen car's tag shows without T (user 2026-11-08); the racers' tags only with it.
  g->tagsDrawn = !InGarage() && (g->racerTags || ChosenTagWanted());
  if (g->tagsDrawn) UpdateTags();
  g->lastDt = dt > 0 ? dt : g->lastDt;
}

// ---- racer tags -----------------------------------------------------------------------------
// A tag over each rival (tags.h), placed in the FE canvas: vertices go to clip space as x * [0x79AC10] - 1,
// -(y * [0x79AC14] - 1) around the canvas centre (fe-rendering.md), so canvas = ndc / those. The Focus Target's is green.
constexpr uintptr_t kFeScaleX = 0x79AC10, kFeScaleY = 0x79AC14;
// Composition: the selected spawned car carries its name while Select Car has the cursor and on its own screen.
bool ChosenTagWanted() {
  if (g->state == State::Off) return false;
  const composite::Car* c = ChosenCar();
  return c && c->car && (g->menuScreen == MenuScreen::Move ||
                         (g->menuScreen == MenuScreen::Composition && !g->placing && CursorRow() == RowSelectCar));
}

void UpdateTags() {
  if (!g->viewProjValid) return;
  tags::Begin();
  RacerCar cars[kMaxCars];
  const int n = g->racerTags ? RacerCars(cars, kMaxCars) : 0;
  for (int i = 0; i < n; ++i) {
    if (cars[i].racer <= 0) continue;  // rivals only
    const CarPose car = PoseOf(cars[i].car, CarPosition(cars[i].car));
    constexpr float kAboveRoof = 0.4f;
    const Vec3 p = car.pos + car.axis[2] * (car.boxMax.z + kAboveRoof);
    const Mat4& m = g->viewProj;  // row vectors, as AdjustView / AdjustProj
    const float cw = p.x * m.m[0][3] + p.y * m.m[1][3] + p.z * m.m[2][3] + m.m[3][3];
    if (cw <= 0.01f) continue;  // behind the camera
    const float cx = (p.x * m.m[0][0] + p.y * m.m[1][0] + p.z * m.m[2][0] + m.m[3][0]) / cw;
    const float cy = (p.x * m.m[0][1] + p.y * m.m[1][1] + p.z * m.m[2][1] + m.m[3][1]) / cw;
    tags::Show(RacerName(cars[i]).c_str(), cx / Var<float>(kFeScaleX), -cy / Var<float>(kFeScaleY), cars[i].car == g->target);
  }
  // Composition: the chosen car's name while Select Car has the cursor and in move mode (user 2026-11-07), green as a
  // chosen tag. Its menu car exists once loaded (null before).
  // Composition's cars (user 2026-11-08): every spawned car with T, like the racers; the selected one also without T
  // while Select Car has the cursor and on its own screen, green as a chosen tag. A car exists once loaded (null before).
  const composite::Car* chosen = ChosenCar();
  const bool tagChosen = ChosenTagWanted();
  {  // when it shows and when not, once per change
    static int last = -1;
    const int now = tagChosen ? 1 : 0;
    if (now != last) {
      last = now;
      U2LOG("tags: chosen car tag %s (car %p, screen %d, cursor row %d, placing %d)", now ? "on" : "off",
            chosen ? static_cast<const void*>(chosen->car) : nullptr, static_cast<int>(g->menuScreen), CursorRow(),
            g->placing);
    }
  }
  for (int k = 0; k < composite::Count(); ++k) {
    const composite::Car* c = composite::Get(k);
    if (c->kind != composite::Kind::Spawned || !c->car) continue;
    const bool isChosen = c == chosen && tagChosen;
    if (!isChosen && (!g->racerTags || c->ghost)) continue;
    const CarPose car = PoseOf(c->car, c->at);
    const Vec3 p = car.pos + car.axis[2] * (car.boxMax.z + 0.4f);
    const Mat4& m = g->viewProj;
    const float cw = p.x * m.m[0][3] + p.y * m.m[1][3] + p.z * m.m[2][3] + m.m[3][3];
    if (cw <= 0.01f) continue;
    const float cx = (p.x * m.m[0][0] + p.y * m.m[1][0] + p.z * m.m[2][0] + m.m[3][0]) / cw;
    const float cy = (p.x * m.m[0][1] + p.y * m.m[1][1] + p.z * m.m[2][1] + m.m[3][1]) / cw;
    tags::Show(CarLabel(c).c_str(), cx / Var<float>(kFeScaleX), -cy / Var<float>(kFeScaleY), isChosen);
  }
  tags::End();
}

// ---- hooks ----------------------------------------------------------------------------------
void __cdecl FrameDetour() {
  if (!g->firstFrameDone) {  // every ASI is loaded by now: the mod list, with load addresses, for testers' logs
    g->firstFrameDone = true;
    crash::LogModules();
  }
  Tick();
  oFrame();
}

// Magazine Background (user 2026-11-08), into the frame just rendered, before its sample is taken: the cover's
// background over the photo area wherever the stencil has no kCarMaskBit, so only the cars are left of the scene (the player's, the racers', Composition's; 2026-11-09)
// (composite.h SetMask drew them into the stencil after the car flush, with this frame's camera, jitter and time, so
// every sample, 2x, tile, motion blur and depth-of-field frame cuts out its own car). The target is the whole image at
// 2x, a tile of it with tiles, else the screen; its depth-stencil is RT0's (the 2x one while 2x renders).
void DrawBackdrop(IDirect3DDevice9* dev, bool super) {
  const bool capturing = g->state == State::Capturing;
  const int mag = capturing ? g->capture.Params().magazine : g->magazine;
  const int bg = capturing ? g->capture.Params().coverBg : (BackgroundAllowed() ? g->coverBg : 0);
  if (!mag || !bg) return;
  auto img = g->magazines.Background(mag, bg);
  auto* ds = Var<IDirect3DSurface9*>(addr::RT0Depth);
  IDirect3DSurface9* rt = nullptr;
  if (!img || !ds || FAILED(dev->GetRenderTarget(0, &rt)) || !rt) return;
  D3DSURFACE_DESC d;
  const bool ok = SUCCEEDED(rt->GetDesc(&d));
  rt->Release();
  if (!ok) return;
  int w = static_cast<int>(d.Width), h = static_cast<int>(d.Height), ox = 0, oy = 0;
  const int tiles = g->capture.Params().sample.tiles;
  if (capturing && tiles > 1 && !super) {
    const int t = g->capture.Tile();
    ox = (t % tiles) * w;
    oy = (t / tiles) * h;
    w *= tiles;
    h *= tiles;
  }
  int rw, rh;
  if (capturing) rw = g->capture.Params().ratioW, rh = g->capture.Params().ratioH;
  else PhotoShape(mag, 0, &rw, &rh);
  const frame::Rect area = frame::FitRatio(w, h, rw, rh);
  const watermark::Rect a{static_cast<float>(area.x), static_cast<float>(area.y), static_cast<float>(area.w),
                          static_cast<float>(area.h)};
  g->bgOverlay.DrawRect(dev, img.get(), a, ox, oy, ds, composite::kCarMaskBit);
}

// Into the current render target (the finished 3D frame under the menu, or a photo's resolve target), after the
// sample was taken and the mean drawn:
// - the Aspect Ratio bars (user 2026-10-21, solid black) and the watermark (user 2026-10-20) in the photo area. For a
//   photo (resolve) at 2x or with tiles the target is one quarter of the whole image, so they are placed in the whole
//   image and shifted by the quarter.
// - the grid, in the photo area on screen only: like the menu, it stays out of the photo.
//   The held tile frame and the samples were taken earlier in this hook, so they never have any of these.
void DrawOverlays(IDirect3DDevice9* dev, bool resolve = false) {
  D3DSURFACE_DESC d;
  if (g->state == State::Off || !d3d::BackBufferDesc(dev, &d)) return;
  // ReShade's effects on the scene, under everything drawn from here on (reshadelink.h); a no-op without ReShade.
  if (!resolve) reshadelink::ApplyToBackBuffer(dev);
  const int sw = static_cast<int>(d.Width), sh = static_cast<int>(d.Height);
  int w = sw, h = sh, ox = 0, oy = 0;
  const int tiles = g->capture.Params().sample.tiles;
  if (resolve && tiles > 1) {
    const int t = g->frame.region >= 0 ? g->frame.region : g->capture.Tile();  // quarter q at (q % 2, q / 2)
    ox = (t % tiles) * sw;
    oy = (t / tiles) * sh;
    w *= tiles;
    h *= tiles;
  }
  const int mag = g->state == State::Capturing ? g->capture.Params().magazine : g->magazine;
  const int model = g->state == State::Capturing ? g->capture.Params().coverModel : g->coverModel;
  int rw, rh;
  if (g->state == State::Capturing) rw = g->capture.Params().ratioW, rh = g->capture.Params().ratioH;
  else PhotoShape(mag, g->aspect, &rw, &rh);
  const frame::Rect area = frame::FitRatio(w, h, rw, rh);
  frame::Rect bars[4];
  grid::Line quads[4];
  const int nBars = frame::Bars(w, h, area, bars);
  for (int i = 0; i < nBars; ++i) quads[i] = {bars[i].x - ox, bars[i].y - oy, bars[i].w, bars[i].h};
  g->quadOverlay.Draw(dev, quads, nBars, 0xFF000000u);
  const watermark::Rect a{static_cast<float>(area.x), static_cast<float>(area.y), static_cast<float>(area.w),
                          static_cast<float>(area.h)};
  if (mag) {  // the cover over the whole photo area, which has its shape (frame::kMagazine)
    if (auto img = g->magazines.Image(mag, model)) g->magOverlay.DrawRect(dev, img.get(), a, ox, oy);
  } else if (g->watermark && EnsureWatermark(g->watermark)) {
    g->wmOverlay.Draw(dev, g->wm[g->watermark].mark, g->wmCorner, a, h, ox, oy);
  }
  if (g->grid && !resolve) {
    grid::Line lines[grid::kMaxLines];
    const int n = grid::Thirds(area.x, area.y, area.w, area.h, grid::Thickness(sh), lines);  // w == sw here
    g->quadOverlay.Draw(dev, lines, n, grid::kLineColour);
  }
}

// A resolve frame's photo piece, off screen: the mean 1:1 (one quarter at 2x) with the bars and the watermark, then
// WidescreenFix's gamma and the readback (Capture::ReadResolved). Before 2026-11-02 it was read from the screen at
// EndScene (FE hidden, frame not presented); with in-game FSAA WidescreenFix clears the screen's edge pixels there, which
// needed repair frames and left seams in 2x photos (tester, 2026-11-01).
void ResolvePhoto(IDirect3DDevice9* dev, Accum& acc) {
  IDirect3DSurface9* target = g->capture.ResolveTarget();
  IDirect3DSurface9* screen = nullptr;
  if (!target || acc.Count() == 0 || FAILED(dev->GetRenderTarget(0, &screen))) return;
  const int tiles = g->capture.Params().sample.tiles;
  bool viaReshade = false;
  if (tiles == 1 && reshadelink::Ready(dev)) {
    // 1x with ReShade (reshadelink.h): the mean goes to the back buffer, ReShade's effects run on it as at Present, and
    // the result is copied to the photo's target for the overlays. Same size, so a plain copy (a resolve with FSAA).
    // The back buffer keeps the result, so the screen shows it this frame too (reshadeOnScreen: no second Show).
    acc.Show(dev);
    viaReshade = reshadelink::ApplyToBackBuffer(dev) &&
                 SUCCEEDED(dev->StretchRect(screen, nullptr, target, nullptr, D3DTEXF_NONE));
    if (viaReshade) {
      g->reshadeOnScreen = true;
      dev->SetRenderTarget(0, target);
      if (!g->reshadeLogged) {
        U2LOG("reshade: photos go through ReShade's effects");
        g->reshadeLogged = true;
      }
    } else {
      // Nothing reached the target: the plain photo below (regression review 2026-11-10: it was left blank).
      U2LOG("reshade: the photo could not go through ReShade; taken without its effects");
    }
  }
  if (!viaReshade) {
    // 2x and tiled photos stay without ReShade (2026-11-10, user shots NFSU2_20261110_184521 / _191203):
    // - each screen-sized piece through ReShade on its own got the whole view's depth: MXAO / ADOF four times over;
    // - the whole 2x image through ReShade at its own size came out plain grey: ReShade shares an effect's named
    //   textures between its sizes ("permutations"; runtime.cpp 2035..2058, ReShade.log "another effect permutation
    //   already created a texture with the same name but different dimensions" for V__MXAO_*Tex, V__CommonTex0/1), so
    //   the 2x passes ran on the screen-sized intermediate textures.
    if (tiles != 1 && (g->frame.region == 0 || (g->frame.region < 0 && g->capture.Tile() == 0)) &&
        reshadelink::Wanted())
      U2LOG("reshade: %s photo taken without ReShade's effects (it applies them at screen size only)",
            g->frame.region >= 0 ? "2x" : "tiled");
    dev->SetRenderTarget(0, target);
    if (g->frame.region >= 0) acc.ShowRegion(dev, QuarterUv(g->frame.region));
    else acc.Show(dev);  // the same size: 1:1
  }
  DrawOverlays(dev, true);
  dev->SetRenderTarget(0, screen);  // the 2D pass sets its own viewport next (0x5CBF40)
  screen->Release();
  g->capture.ReadResolved(dev);
}

// Magazine Background (user 2026-11-10: "if Background is enabled in Magazine then disable car headlights, both my and
// spawned cars"): for the length of Render3D, the headlight byte Car+0x93D is 0 on the player's car and Composition's
// real cars, and put back after. Everything that draws a car's headlights reads that byte at draw time: the flares
// RenderFlaresOnCar (0x615604), the texture headlight pool (0x6155FE..0x615616) and the car's "Car Lights" spot, whose
// colour 0x60F550 sets to 0 when it is 0 (0x60F59F), updated in the car pass (0x6317DF / 0x631979) (verified-in-binary.md
// "The Car Lights pack per car"). The byte itself is rewritten by the car's update (0x5F6258 / 0x5F62A1), outside
// Render3D. Composition's stand-ins copy the player's byte in the same pass (composite.cpp UpdateLightOwner), so they
// follow.
class HeadlightsOffScope {
 public:
  explicit HeadlightsOffScope(bool on) {
    if (!on) return;
    uint8_t* cars[kMaxCars + 1];
    int n = composite::RealCars(cars, kMaxCars);
    if (uint8_t* player = PlayerCar()) cars[n++] = player;
    for (int i = 0; i < n; ++i) {
      car_[n_] = cars[i];
      was_[n_++] = cars[i][kHeadlightsByte];
      cars[i][kHeadlightsByte] = 0;
    }
  }
  ~HeadlightsOffScope() {
    for (int i = n_ - 1; i >= 0; --i) car_[i][kHeadlightsByte] = was_[i];
  }
  HeadlightsOffScope(const HeadlightsOffScope&) = delete;
  HeadlightsOffScope& operator=(const HeadlightsOffScope&) = delete;

 private:
  static constexpr size_t kHeadlightsByte = 0x93D;
  uint8_t* car_[kMaxCars + 1] = {};
  uint8_t was_[kMaxCars + 1] = {};
  int n_ = 0;
};

// Pre-FE point: the backbuffer holds the 3D scene + game post FX; the 2D pass 0x5CBF40(0) with the
// mirror, letterbox and FE comes next (0x5D2B5A..0x5D2B60). Skipped by the game on frames without 3D.
void __cdecl Render3DDetour() {
  WheelScope wheels;
  composite::Scope staged(g->state != State::Off && !InGarage(), g->compositeT);
  // 2x sample frame: the whole 3D pass renders into the 2W x 2H target (Begin/End always pair up
  // inside this call), and the sample is folded in while that target is still bound.
  const bool super = g->state == State::Capturing && g->capture.Params().supersample && g->super.Ready();
  IDirect3DDevice9* dev = Device();
  if (g->frame.probe && g->state == State::Active) {  // focus probe frame N+1 (PlanProbe)
    g->frame.probe = false;
    probe::Result r;
    bool ok = false;
    if (g->probe.Ensure(dev)) {
      g->probe.Begin(dev);
      oRender3D();
      g->probe.End(dev);
      const CarPose car = TargetCarPose();
      ok = g->probe.Read(dev, TargetCar() ? &car : nullptr, g->cfg.verbose, &r);
    } else {
      oRender3D();
    }
    OnProbe(ok, r);
    g->accum.ShowHold(dev);  // the frame held just before: the same view, so nothing blinks
    DrawOverlays(dev);
    return;
  }
  const bool noMsaa = g->state == State::Capturing && g->noMsaa && g->super.Ready();
  // A fresh 1x capture empties the preview's mean only at its first sample, so the screen keeps showing it until then
  // instead of one sharp frame (review 2026-10-22). Sample 1 ignores the old mean (accum.hlsl), Reset only counts.
  if (g->frame.sample && g->resetBeforeSample) {
    g->accum.Reset();
    g->resetBeforeSample = false;
  }
  // Background: the player's car into the stencil after the car flush (composite.h); none in the probe frame above.
  // Only with a background chosen (2026-11-08 investigation "magazine makes things brighter": it ran for every chosen
  // magazine, Background Off too, rendering the player's car a second time each frame, which also moves its light pack
  // to the tail of the dynamic light list 0x835850: Render unlinks / re-appends it at 0x620FC3 / 0x62105A).
  const bool backdrop = g->state == State::Capturing ? g->capture.Params().coverBg != 0
                                                     : BackgroundAllowed() && g->coverBg != 0;
  composite::SetMask(backdrop);
  struct MaskOff {
    ~MaskOff() { composite::SetMask(false); }
  } maskOff;
  HeadlightsOffScope lightsOff(backdrop);
  if ((super || noMsaa) && (g->frame.sample || g->frame.warm)) {
    g->super.Begin(dev);
    oRender3D();
    DrawBackdrop(dev, super);
    if (g->frame.sample) (super ? g->bigAccum : g->accum).AddSample(dev);
    const bool warm = g->frame.warm;
    g->frame.sample = g->frame.warm = false;
    g->super.End(dev);
    // Warm-up with no preview mean to show: put the 2x frame on screen (scaled down), or the
    // backbuffer would show its post-Present clear (0x5D2C39) under the menu.
    if (warm && g->accum.Count() == 0) g->super.Blit(dev);
  } else {
    oRender3D();
    DrawBackdrop(dev, false);
  }
  if (g->state == State::Off) return;
  if (!g->accum.Created() || !g->accum.Ensure(dev)) return DrawOverlays(dev);  // made by the preview or StartCapture
  Accum& acc = super ? g->bigAccum : g->accum;
  if (g->frame.sample) {
    acc.AddSample(dev);
    g->frame.sample = false;  // one sample per planned frame
  }
  g->reshadeOnScreen = false;
  if (g->state == State::Capturing && g->frame.resolve) ResolvePhoto(dev, acc);
  // After a ReShade resolve the back buffer already shows the mean with the effects, and ReShade renders once a frame:
  // showing the plain mean again would flash the screen without effects (user 2026-11-10).
  if (g->reshadeOnScreen) {
  } else if (g->frame.show && acc.Count() > 0) {
    acc.Show(dev);  // a 2x mean is box-filtered down to the screen
  } else if (super && g->frame.show && g->accum.Count() > 0) {
    g->accum.Show(dev);  // 2x capture before its first sample: keep the 1x preview on screen
  }
  if (g->frame.hold) {  // keep this (preview or live) frame for the tile capture, then start empty
    g->accum.Hold(dev);
    g->accum.Reset();
    g->frame.hold = false;
  }
  if (g->frame.showHold) g->accum.ShowHold(dev);
  if (g->frame.probeHold) {  // focus probe frame N: keep it for the next frame (PlanProbe)
    g->accum.Hold(dev);
    g->frame.probeHold = false;
    if (!g->accum.Failed()) g->probeStage = 1;
  }
  DrawOverlays(dev);
}

// Any other mover that still targets the player camera gets our matrix instead.
void __fastcall SetCameraMatrixDetour(CameraParams* cam, void* edx, bMatrix4* m, float dt) {
  if (g->state != State::Off && cam == PlayerCamera()) {
    *m = g->camMatrix;
    cam->FieldOfView = FocalToGameFov(Focal(), FovCal());
  }
  oSetCameraMatrix(cam, edx, m, dt);
}

void __fastcall CubicMoverUpdateDetour(void* mover, void* edx) {
  if (g->state != State::Off) return;  // frozen while photo mode is open (ExOpts "Freeze Camera")
  oCubicMoverUpdate(mover, edx);
}

void __fastcall ProjDetour(void* plat, void* edx, eView* view, float a, float b, int c) {
  oProj(plat, edx, view, a, b, c);
  if (g->state != State::Off && view && view->Id == 1 && plat) {
    g->viewProj = static_cast<Mat4*>(plat)[2];  // before the sample's jitter below
    g->viewProjValid = true;
  }
  const ProjAdjust* adj = g->state != State::Off && g->frame.sample ? &g->frame.adj : nullptr;
  if (!adj || !view || !IsSampledView(view->Id) || !plat) return;
  // The frustum planes (plat+0xC0, computed at 0x5C80C9 from the unadjusted ViewProj) stay the
  // full view's: a tile's frustum is inside it, so culling only keeps a little extra.
  auto m = static_cast<Mat4*>(plat);  // [0] view, [1] proj, [2] viewproj
  m[0] = AdjustView(m[0], *adj);
  m[1] = AdjustProj(m[1], *adj);
  m[2] = Mul(m[0], m[1]);
}

// While photo mode is up only our menu is drawn (HUD, minimap, messages hidden); H hides it too.
// A package is skipped by detaching its object list (pkg+0x4C) for the call. The FE still counts the frame as drawn
// (cFEng+0x5250, 0x5367B5) and forgets the skipped objects' changes (investigation 2026-11-03), so whatever is shown
// again is drawn anew (feng::RedrawAll in Exit and when our menu comes back from hiding).
// A capture's resolve frame (the one read back into the PNG) hides our menu here too. drawHud = 0 alone is not
// enough: the FE pass 0x5378C0 reads it through the pointer at 0x5378C1, which NFSU2_CameraToolkit repoints to its
// own "Draw HUD" flag (camtk dllmain.cpp:220), so with that mod the menu was drawn into photos (beta feedback
// 2026-10-20: "the photo mode ui visible in end screenshots").
void __fastcall FeRenderDetour(void* feng, void* edx) {
  if (g->state == State::Off) return oFeRender(feng, edx);
  bool hideMenu = menu::IsHidden();
  void* saved[64];
  feng::FEPackage* pkgs[64];
  int n = 0;
  for (auto p = feng::FirstActivePackage(); p && n < 64; p = feng::NextPackage(p)) {
    if (menu::IsMenuPackage(feng::PackageName(p)) && !hideMenu) continue;
    // Tags stay with the menu hidden (H), like the grid; never in a photo.
    if (tags::IsPackage(feng::PackageName(p)) && g->tagsDrawn) continue;
    pkgs[n] = p;
    saved[n] = feng::PackageObjects(p);
    feng::PackageObjects(p) = nullptr;
    ++n;
  }
  oFeRender(feng, edx);
  for (int i = 0; i < n; ++i) feng::PackageObjects(pkgs[i]) = saved[i];
}

// Long exposures (beta feedback 2026-10-31: smoke "accumulates in excess in slow motion", gone once the camera closes).
// The particle step 0x492E10 (thiscall, float dt; 0x60A181) ages particles by a whole number of 1/1024 s, truncated
// (0x492E23..0x492E33, subtracted at 0x49307C), while the float dt moves them. A shutter step is shutter / samples: at
// 128 samples anything up to 1/8 s is under one tick, so during the exposure no smoke aged, and repeated photos kept
// adding to it. While the shutter is open the step runs only every kParticleTicks and gets whole ticks; the total time
// is the same.
constexpr uintptr_t kParticleStep = 0x492E10;
constexpr int kParticleTicks = 4;  // about 4 ms, still several steps per normal 60 Hz frame
using ParticleStepFn = void(__fastcall*)(void*, void*, float);
ParticleStepFn oParticleStep;
void __fastcall ParticleStepDetour(void* mgr, void* edx, float dt) {
  // The garage steps its set's emitters with real time (garage.h): held with the rest of the set while open.
  if (g && g->state != State::Off && InGarage() && garage::IsSetEmitters(mgr)) return;
  if (!g || g->state != State::Capturing || g->capture.Params().shutterSec <= 0) return oParticleStep(mgr, edx, dt);
  g->particleCarry += dt;
  const int ticks = static_cast<int>(g->particleCarry * 1024);
  if (ticks < kParticleTicks) return;
  const float step = ticks / 1024.0f;
  g->particleCarry -= step;
  oParticleStep(mgr, edx, step);
}

// The player's commands are off while photo mode is open, Drive apart (user 2026-11-01: pad Y bound to reset car reset it).
// SetInputMode binds the driving events to thunk 0x605C50 (cdecl port, id, value, player; 0x606130), which runs them at
// once in the event dispatch: 0xA1 calls ResetCar 0x6009A0 (0x60345E), freeze or not; the game's real pause does not
// guard this either. Presses stop here; releases pass, so held states (look back) still end. The FE has its own callback
// 0x50C630, and pauseentry's call to 0x602BD0 is direct.
constexpr uintptr_t kPlayerEventThunk = 0x605C50;
using PlayerEventFn = void(__cdecl*)(int, int, int, void*);
PlayerEventFn oPlayerEvent;
void __cdecl PlayerEventDetour(int port, int id, int value, void* player) {
  if (g && g->state != State::Off && !g->driving && value != 0) return;
  oPlayerEvent(port, id, value, player);
}

void OnDeviceReset() {
  g->capture.Abort("device reset");
  g->accum.Free();  // DEFAULT-pool targets must be released before the game's Reset
  FreeProbeAndOverlays();
  FreeSupersample();
  g->frame = {};
  SetUncapped(false);
  // The game re-creates its render targets inside this reset (0x5D1C40 -> 0x5BA780 -> 0x5BB840),
  // gated by the effect flags: the blur RTs 0x86EB88/0x86EB0C need motion blur, DOF, bleach or rain
  // (0x5BB852..0x5BB87B); the streak buffers 0x86F2E4/0x86FF70 need streaks or overbright
  // (0x5BB899..0x5BB8A9, else nulled at 0x5BB9D8). With our zeros still in place they would be
  // skipped, and restoring the flags later crashes on the missing target (0x5C6223, 0x5C6BEF).
  // This listener runs before the game's handler (d3d.cpp), so put the player's values back now.
  RestoreCaptureEffects();
  if (g->state != State::Off) {
    Var<int>(addr::g_DepthOfFieldEnable) = g->saved.dofEnable;
    Var<int>(addr::g_MotionBlurEnable) = g->saved.mbEnable;
    Var<int>(addr::RainEnable) = g->saved.rainEnable;
    g->rezeroNativeFx = true;
  }
}
}  // namespace

bool Install() {
  g = new PhotoMode();
  g->cfg.Load();
  g->qualityIdx = ClampInt(g->cfg.defaultQuality, 0, lens::Count(lens::kQualitySamples) - 1);
  QueryPerformanceFrequency(&g->qpcFreq);
  // Park the cursor at the right edge, away from the menu bar on the left, so FE mouse hover can't
  // change the selected row while the mouse steers the camera.
  g->input.SetCapturePoint(0.94f, 0.5f);
  // Hooks first: a failure leaves the game untouched. Data patches only once all of them exist.
  if (!hook::Init()) return false;
  bool ok = true;
  ok &= hook::Create(addr::RenderFrame, &FrameDetour, &oFrame, "RenderFrame");
  ok &= hook::Create(addr::Camera_SetCameraMatrix, &SetCameraMatrixDetour, &oSetCameraMatrix, "Camera::SetCameraMatrix");
  ok &= hook::Create(addr::CubicCameraMover_Update, &CubicMoverUpdateDetour, &oCubicMoverUpdate, "CubicCameraMover::Update");
  ok &= hook::Create(addr::eViewPlatInfo_Update, &ProjDetour, &oProj, "eViewPlatInfo::Update");
  ok &= hook::Create(addr::cFEng_Render, &FeRenderDetour, &oFeRender, "cFEng::Render");
  ok &= hook::Create(addr::Render3D, &Render3DDetour, &oRender3D, "Render3D");
  ok &= d3d::InstallResetHook();
  // Optional: without it a quit with photo mode open can save DOF / motion blur as off (logged, not fatal).
  // Entry bytes from u2re: push ecx; push esi; mov esi, [0x783008].
  if (!hook::EntryIs(kSaveRegistry, "\x51\x56\x8B\x35\x08\x30\x78\x00", 8))
    U2LOG("SaveRegistrySettings 0x5BEEA0: entry bytes differ (another mod?); not hooked");
  else if (!hook::Create(kSaveRegistry, &SaveRegistryDetour, &oSaveRegistry, "SaveRegistrySettings"))
    U2LOG("registry-save hook failed: quitting with photo mode open may save DOF / motion blur as off");
  // Optional: without it 2x photos with Enhanced Contrast on are blurred, moved 1.5 px and wrap at the right and bottom
  // edges (supersample.cpp BleachQuadPassDetour). Entry bytes from u2re: push ebp; mov ebp, esp; and esp, -16;
  // sub esp, 0xC4.
  if (!hook::EntryIs(addr::BleachQuadPass, "\x55\x8B\xEC\x83\xE4\xF0\x81\xEC\xC4\x00\x00\x00", 12))
    U2LOG("BleachQuadPass 0x5C6520: entry bytes differ (another mod?); not hooked");
  else if (!Supersample::InstallBleachFix())
    U2LOG("bleach hook failed: 2x photos with Enhanced Contrast stay soft");
  // Optional: without it long exposures keep the smoke of every step (ParticleStepDetour).
  // Entry bytes from u2re: push ebp; mov ebp, esp; and esp, -16; sub esp, 0x64.
  if (!hook::EntryIs(kParticleStep, "\x55\x8B\xEC\x83\xE4\xF0\x83\xEC\x64", 9))
    U2LOG("particle step 0x492E10: entry bytes differ (another mod?); not hooked");
  else if (!hook::Create(kParticleStep, &ParticleStepDetour, &oParticleStep, "ParticleStep"))
    U2LOG("particle-step hook failed: long exposures may pile up smoke");
  // Optional: without it pad buttons bound to driving commands also act (PlayerEventDetour).
  // Entry bytes from u2re: mov eax, [esp + 0xC]; mov ecx, [esp + 8].
  if (!hook::EntryIs(kPlayerEventThunk, "\x8B\x44\x24\x0C\x8B\x4C\x24\x08", 8))
    U2LOG("player event thunk 0x605C50: entry bytes differ (another mod?); not hooked");
  else if (!hook::Create(kPlayerEventThunk, &PlayerEventDetour, &oPlayerEvent, "PlayerEvent"))
    U2LOG("player-event hook failed: pad buttons may also act on the car");
  // Composition: spawned cars are drawn in the car pass (hooks only; the byte patches come last, InstallPatches). The
  // car memory is grown only when a car is spawned (composite.cpp "more car memory"); the pool sizes stay the game's.
  composite::InstallDraw();
  crowd::Install();  // crowd spike: the people's shadows
  realcar::Install();  // Composition's cars as real game cars (without it they stay draw-only)
  realcar::SetBeforeWorldDies([] {  // Keep Cars: the race ends with photo mode closed
    if (!composite::Count()) return;
    U2LOG("composite: the world ends with %d kept cars; removed", composite::Count());
    if (g->target && composite::IsSpawned(g->target)) g->target = nullptr;
    if (g->rangeCar && composite::IsSpawned(g->rangeCar)) g->rangeCar = nullptr;
    composite::RemoveSpawned();
  });
  // Optional: without it photo mode still opens with its key.
  if (g->cfg.pauseMenuEntry && !pause::Install()) U2LOG("pause menu: no Photo Mode icon (see above)");
  if (!ok) {
    U2LOG("some hooks failed; photo mode disabled");
    return false;  // created hooks are never enabled
  }
  // Footer: user 2026-10-19, "H - Hide/Show UI" at the bottom of the bar; 2026-10-20 "Space - Take Picture" next to it.
  // Modal: on the results and in the garage the game's own screens stay up under ours and would also take its keys
  // (Enter would press Continue on the results, Esc leave the garage screen).
  g->rows = RowsFor(Scene::Race);
  menu::Callbacks cb{static_cast<int>(g->rows.size()), &MenuLabel, &MenuValue, &MenuAdjust, &MenuActivate, &MenuBack,
                     &MenuIsAction, &MenuIsEnabled, g->padHint ? kFooterPad : kFooterKeys};
  cb.modal = true;
  cb.dynamicRows = true;  // Composition's screens inside the open menu (SwitchMenu)
  if (!menu::Install(cb, g->cfg.menuLayout, g->cfg.verbose)) return false;
  if (!hook::EnableAll()) {
    hook::DisableAll();
    menu::Uninstall();
    U2LOG("enabling hooks failed; photo mode disabled");
    return false;
  }
  if (!freeze::Install()) {  // last: a failure leaves the game untouched
    hook::DisableAll();
    menu::Uninstall();
    U2LOG("world freeze unavailable; photo mode disabled");
    return false;
  }
  composite::InstallPatches();  // last: every step that can disable photo mode is behind us
  d3d::AddResetListener(&OnDeviceReset);
  return true;
}
}  // namespace photomode
