// replayfeed.h
//   The standings (and gamer tags) while you watch a saved replay. Live - riding or watching a race - the
//   game writes its recording (demos\default.mxdemo) as it goes, and gamertags.cpp reads it as it grows. A
//   saved replay is a whole file the game plays back: which one, and how far into it you are, is worked out
//   here, and the recording's reader is handed that file only as far as the replay has got (so the standings
//   build up, the race's timer runs and the finish comes as it plays - and start over when it's wound back).
//     Which file: the game writes a replay's chat into its own log as it plays ("... is ready", "450 Main
//   Event", each when its moment comes): the replay among the demos folder's files that has those lines, in
//   that order. How far in: from when each line came (its tick in the file), then - every second, with the
//   riders on screen - the moment in the file whose riders are where the ones drawn are (paused, slowed,
//   wound back or skipped: followed).
//     Nothing read from the game but its log and its files; the riders' places from what it draws.
#pragma once

#include <cstdio>
#include <string>

namespace mxcam {
namespace replayfeed {

// The game's log as it grows (gamelog.cpp; the game's thread): what came. (Times: its own steady clock -
// the one Step is given - whatever the second argument.)
void NoteLog(const std::string& text, double now);

// The riders drawn this frame (their hips, world units; the game's thread).
void NoteDrawn(const float (*riders)[3], int count, double now);

// What the recording's reader reads (its thread, now on the same clock; worldSize: the track's width, game
// units, the recording's positions are shares of): a saved replay being watched - its path, and how many
// of its bytes to read (as far as it has played: less than read so far when it was wound back) - or not
// (replay false: the game's own recording, live).
struct Source {
    bool               replay = false;
    std::wstring       path;
    unsigned long long limit = 0;
};
Source Step(double now, double worldSize);

// While a replay is watched (the reader's thread, after Step): where the replay's rider slot is at the moment
// that was steady (the same clock as Step's) - game units, the track width world - as the game draws it then
// (it plays the file: no network's delay to guess). False: not there then (not riding, gone) or no replay.
bool PositionAt(int slot, double steady, double world, double& x, double& z);

// How fast a rider of the replay watched goes where it stands now, by its recording: the one within 1.5 m of
// x, z (game units a second, across the ground, as recorded: not slowed or paused). Any thread. For one first seen
// with the replay paused, who hasn't been seen to move (panning blur). False: none there, or not placed lately.
bool SpeedNear(double x, double z, double unitsPerMetre, double& vx, double& vz);

// F11 (the gamer tags' report): which replay, where in it, how surely.
void Report(FILE* out);

// For the replay controls (replayui.h; the game's thread): the replay watched, where in it (seconds, now, as
// last placed and played on since) and how long it is. False: none known.
struct Position {
    bool        on = false;
    double      at = 0, length = 0;  // seconds
    double      rate = 1.0;          // as last measured (0: paused)
    int         fixes = 0;           // how many times its riders have placed it (one more: placed again)
    std::string name;
};
bool Now(Position& out);
// Placed again by its riders as soon as they're seen (a skip or a seek: not in a second's time).
void Urgent();
// The game plays a replay (replay::PlayingDemo): one its chat can't tell (a practice's) is looked for among the
// newest recordings by its riders alone.
void HintPlayback(bool playing);

}  // namespace replayfeed
}  // namespace mxcam
