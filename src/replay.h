// replay.h
//   Replays. The game films a replay from a fixed direction: the view rotation never changes
//   (facing -Z, 26.6 degrees down) while the camera follows the rider from about 5 m up and 10 m
//   back, so the rider swivels around in front of it. That steady rotation, at that angle, is how
//   a replay is recognised - no first-person camera holds it to a hundredth of a degree for a
//   third of a second.
//
//   While a replay is on, the helmet cam is skipped. The replay is shown the way the game films
//   it, or (Config::replayThirdLock) from a camera locked behind the rider, like the game's
//   third-person view when riding, or from a camera mounted on the rider's helmet (on top, or on
//   its left or right side) or chest, like a GoPro. The rider is found through its skinned mesh: 'u_bone_t' carries the bones' world-space
//   positions, and 'u_bone_r' their rotations, which give the head's.
#pragma once

#include <cstddef>

namespace mxcam {
namespace replay {

enum class Mode {
    Off,    // not a replay: the helmet cam takes the frame
    Game,   // a replay, shown untouched
    Chase,  // a replay, filmed from behind the rider
    Helmet, // a replay, filmed from the rider's helmet
};

// The modes that move the camera (and so need the frame corrected).
inline bool Corrects(Mode mode) { return mode == Mode::Chase || mode == Mode::Helmet; }

// Every 'u_bone_t' upload: count world-space positions (vec3) of one rider's bones.
void ObserveBones(const float* positions, int count);

// Every skinned draw with its whole skeleton (as uploaded: u_bone_c, u_bone_t and u_bone_r,
// column-major unless transposed): a rider whose helmet the helmet camera can sit on.
void ObserveSkeleton(const float* centres, const float* positions, const float* rotations, bool transposed, int bones);

// Every u_modelview upload of a skinned program while a replay is on (the game's View * Model):
// the first one after a rider's body is its head, a model of its own that turns on its own.
// For the helmet camera's own rider, out receives the modelview that draws the head where the
// camera put it, held still under the lens (true: upload out instead).
bool ObserveModelview(const float* modelview, float out[16]);

// The frame's raw camera view (the terrain's view matrix), before anything is drawn with it.
// With Chase or Helmet, correction and rotationOnly receive the eye-space correction to that
// view, like camera::Update() and camera::RotationCorrection().
Mode Update(const double view[16], double contentTime, double correction[16], double rotationOnly[16]);

// Once the frame is drawn: follows the rider seen in it and prepares the next frame's view.
// captured: the frame had a camera (no camera means the replay is over or the mod is off).
void EndFrame(double contentTime, bool captured);

// As of the last Update().
Mode Current();

// Once a frame, before Update(): whether you're watching (a saved replay or a race you're not in -
// gamertags::Watching). In the game's first person view then, the replay cameras' mounts film.
void SetWatching(bool watching);
// Once a frame too: the game's camera follows a rider other than you (postfx::FollowingOtherRider). The 3rd
// person lock takes only those - spectating in a race as well - never your own riding.
void SetFollowingOther(bool other);
// Whether watching, as last set (a replay the game plays that its chat can't tell included - NoteGameReset).
bool Watching();
// The game is playing a replay (it reset, its replay camera came up and its recording stays still): not riding,
// not a race watched live. Until the next reset, or its recording grows again.
bool PlayingDemo();
// The game's camera this frame (Update): its heading (radians, about the world's up: atan2 of its forward's x and
// z) and elevation (radians, up positive). False before it's been seen.
bool GameCameraAngles(double& yaw, double& pitch);
// The free look (replayui.h): the view turned to that heading, elevation (any: past straight up is upside down)
// and roll, from where the game's camera is - the correction for this frame (as the replay cameras'). False: not a
// camera.
bool FreeLook(const double view[16], double yaw, double pitch, double roll, double correction[16], double rotationOnly[16]);
// The game's own camera rolled about its view (keyframes played with a roll: replayui::KeyframeRoll).
bool RollView(const double view[16], double roll, double correction[16], double rotationOnly[16]);
// The replay controls' camera wheel (replayui.h): the 3rd person camera locked behind the rider (1: 3RD PERSON
// CHASE), left as the game's (0: 3RD PERSON), or as Config::replayThirdLock says (-1). Only for the replay played:
// the setting itself isn't changed.
void SetThirdLock(int wanted);
// The same for the GoPro cameras in the game's first person view (the wheel's GOPRO choices): -1 as the settings
// say (Config::replayCameras, replayMount), -2 none (the game's own 1ST PERSON), 0-3 on, on that mount (0 the
// helmet's top, 1 its left, 2 its right, 3 the chest).
void SetGoPro(int wanted);
bool GoProOn();   // as chosen, or as the setting says
int  Mount();
// Either chosen on the wheel (the frame corrected for them, whatever the settings say).
bool WheelCamera();
// The game's 3rd person replay camera up: the middle of the bones of the rider it follows (as ObserveBones
// has them: u_bone_t's space), where it should be this frame. False with none followed.
bool FollowedRider(double world[3]);
// The game reset (its log's "Resetting": a rejoin, a new race, a replay starting), and whether its live
// recording grows (once a frame): with its replay camera up soon after a reset and the recording still, the
// game is playing a replay - watched, the replay cameras on it - until the next reset or the recording grows.
void NoteGameReset();
void SetRecordingGrows(bool grows);
// Once a frame: whether the first person mod stands down for the game's 3rd person view while you ride (its
// camera can come to the replay camera's angle: that's no replay).
void SetStandingDown(bool down, double contentTime);

// Whether the riders' skeletons and heads are wanted (ObserveSkeleton, ObserveModelview): in a replay
// of the game's 3rd person camera, or watching with the replay cameras on.
bool Collecting();

// A GoPro mount filming the rider watched in the game's first person view: the game leaves that rider's
// torso and helmet out there (it draws only the arms and legs), so they're drawn for it (proc_hooks).
bool FilmingWatchedRider();
// ... from a helmet mount on the game's own first person camera (it sits in the rider's head): the helmet drawn
// for it is held on that camera too, or it slid about under the lens (it was placed from the torso).
bool FilmingFromGameEye();
// ... and that mount's lens from the game's camera, before the smoothing: lens view = out * the game's view.
bool LensFromGameCamera(double out[16]);
// The camera is on another rider as the replay cameras know it: the game's first person view of a rider being
// watched (the GoPro mounts on), or the game's spectator camera while watching or following someone else. Not
// only "the nearest rider in front of the camera isn't you" (riding close behind someone in 3rd person, that's
// them): nothing on screen is taken for your rider while it holds.
bool Spectating();

// With the first person mod off (Update() isn't called then): whether view, the frame's raw
// camera, is the game's replay camera, told the same way Update() tells it. Logs nothing and
// changes nothing Update() or Current() use. One call a frame.
bool LooksLikeReplay(const double view[16], double contentTime);

// For the sky, drawn before Update(): degrees between view's rotation and the replay camera's
// (-1 if view isn't a rotation), and the rotation-only correction this frame will get.
double AngleToCameraDeg(const double view[16]);
bool PreviewRotation(const double view[16], double out[16]);

// Short status for the settings panel, e.g. "REPLAY - 3RD PERSON CAMERA".
const char* StatusText();

// One line for the trace (no newline).
void Describe(char* text, size_t size);

}  // namespace replay
}  // namespace mxcam
