// replayui.h
//   The replay controls: a bar over a replay the game plays (a saved one, or one from its menu) - never while
//   riding or watching a race live. Everything it does is the game's own: its playback keys (pause, step,
//   rewind, skip - from its settings, pressed as the keyboard would) and its console commands for its camera
//   (/mode float, the free camera; /addkey, /deletekey, /clearkeys, /listkeys, /togglekeycam, /writekeys,
//   /readkeys - its camera keyframes; /fov), typed as setups.h types its commands. Nothing of the game's is
//   read but its settings, its log and its recordings (where the replay is: replayfeed.h).
//     Slow motion: the game paused and stepped along (its step key), as fast as the speed wants - how far one
//   step goes is learnt from where the replay is placed. A seek: its skip or rewind key pressed as many times
//   as the distance takes (how far one goes is learnt the same way), placed again after each round.
//     Green screen: only the bikes and the riders drawn, on pure green (proc_hooks.cpp leaves the rest out;
//   the effects stand aside) - to film them over something else.
#pragma once

#include <string>
#include <vector>

namespace mxcam {
namespace replayui {

// Once a frame, from the overlay (the game's thread, the menu open or not): the game's keys pressed along,
// the console's commands typed, a seek or slow motion carried on.
void Frame(void* window, double now);
// The controls are up: the setting on (Config::replayControls) and the game playing a replay. Nothing is sent to
// the game (keys, console) unless this is true.
bool Active();
// The bar drawn: Active(), or the test picture (MXCAM_TEST_REPLAY_BAR - drawn only, never sends or takes input).
bool BarUp();
// A replay looked for (the controls up, or the game's replay camera seen while it isn't recording): the riders
// drawn and the recordings read for it (the feed's thread on).
bool Looking();

// Shown or hidden (its key); hidden, its keys still work.
bool Shown();
void ToggleShown();

// ---- Playback ----
bool Paused();
void TogglePause();
// Back or on a few seconds: the game's rewind or skip key pressed once.
void JumpBack();
void JumpForward();
// Its rewind (-1) or skip (+1) key held down (fast backward / forward) - 0 let go.
void Hold(int direction);
int  Holding();
// How fast it plays: 1 as recorded; under 1 slow motion (0.1 the slowest).
double Speed();
void   SetSpeed(double speed);
void   Slower();
void   Faster();
// Where it is and how long it is (seconds). False: the replay isn't placed (the timeline waits).
bool Where(double& at, double& length);
// To that moment (seconds): pressed along to it - within a second or so.
void SeekTo(double seconds);
// The same while the timeline is dragged: a seek going is only sent on to the new moment (seen as it goes).
void SeekPreview(double seconds);
bool Seeking();
// The game's playback keys this needs, as its settings have them: false if one is a controller's button
// (the mod can't press those). what: which, for the bar.
bool KeysUsable(const char*& missing);

// ---- The camera (the game's own) ----
// (Chosen on the bar's camera wheel: Free - the free camera, Helmet - the game's own 1st person, GoPro* - its 1st
// person filmed from a GoPro on that mount (replay::SetGoPro), Third - the game's 3rd person, Chase - 3rd person
// locked behind the rider (replay::SetThirdLock). Game: the game's own view key pressed.)
enum class Camera { Game, Chase, Helmet, Free, Keyframes, Third, GoProTop, GoProLeft, GoProRight, GoProChest };
Camera CameraMode();
const char* CameraName(Camera camera);  // as the bar shows it ("3RD PERSON CHASE")
void   ToggleFreeCam();   // the free camera, or back to the camera before it
void   ChangeView();      // the game's own view change (Tab)
void   PreviousRider();   // the game's prev / next bike keys (if they're keyboard keys)
void   NextRider();
bool   RiderKeysUsable();
void   SetCamera(Camera camera);
// Its keyframes: added where the free camera is now (at this moment of the replay), the one at or before
// now deleted, all cleared, played (the game's keycam - wind back to see it from the start).
// The free camera aimed with the mouse (its right button held, dragged: pixels): the view turned by the mod at
// once, smoothly; the game given the aim (/camangle) once it's still - keyframes take it. Only in the free camera.
// All the way round: over the top (upside down) and rolled (Roll: the wheel with the right button held, the bar's
// ROLL slider). The game's camera takes a heading and an elevation within +-90 deg only: the rest - the roll, and
// half a turn of it over the top - the mod keeps turning the view by, and keeps with each keyframe added.
void Look(double dx, double dy);
void Roll(double radians);       // by this much (+: the picture turns clockwise)
void SetRoll(double radians);
double RollNow();                // the free look's roll (radians, -pi..pi; 0 not turned)
bool FreeLookOn();
// For the camera (proc_hooks.cpp, each frame): the heading, elevation and roll to show (radians; replay::FreeLook).
bool FreeLookAngles(double& yaw, double& pitch, double& roll);
// Keyframes played: the roll at this moment of the replay, eased from keyframe to keyframe (radians; false: none -
// none of them rolled).
bool KeyframeRoll(double& roll);
// The view turned by the replay controls this frame (the free look or a keyframe's roll).
bool TurnsView();
void AddKeyframe();
void DeleteKeyframe();
void ClearKeyframes();
void PlayKeyframes();
bool KeyframesPlaying();
const std::vector<double>& KeyframeTimes();  // seconds into the replay, as the game lists them
void SaveKeyframes(const std::string& name);
void LoadKeyframes(const std::string& name);
// The camera's field of view (degrees): the game's /fov, sent once it's let go (Commit).
double Fov();
void   SetFov(double degrees);
void   CommitFov();

// ---- Green screen ----
bool GreenScreen();
void SetGreenScreen(bool on);
// Drawn now: the controls up and green screen on (proc_hooks.cpp, postfx.cpp).
bool GreenScreenNow();

// What the game answered last (upper case) - "" once a few seconds have gone.
const char* Status(double now);

// The mod typing into the game's console for the replay controls (setups.h waits for it).
bool ConsoleBusy();
// The console opened by hand (its key pressed, no Esc yet): the controls' own keys stand aside meanwhile.
bool TypingInConsole();
// A key of the game's own going down on the keyboard (the window procedure; not the mod's own): its pause,
// rewind and skip keys pressed by hand are followed.
void NoteKeyDown(unsigned vk);

}  // namespace replayui
}  // namespace mxcam
