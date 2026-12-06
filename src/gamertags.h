// gamertags.h
//   Gamer tags (Config::gamerTags): the riders' names over their heads. Nothing read from the game but a
//   file: the replay it records as it plays (demos/default.mxdemo in its personal folder, with its own
//   "Record Demo" setting on) starts with every rider's name and number, and goes on with where each one
//   is. Who a drawn rider is: the one who has been everywhere that rider was seen over the last second
//   or so. The file is read and the riders told apart on a thread of its own, at the lowest priority; the
//   game's thread only follows the riders it draws from frame to frame (a few microseconds).
#pragma once

#include <array>
#include <vector>

#include <cstddef>
#include <string>

namespace mxcam {
namespace gamertags {

// The riders drawn this frame (each one's hips, in the world, game units), once a frame while the tags
// are on; on false lets the file go. now: seconds, any steady clock. skins: the texture each is drawn with
// (0 not known), own: which of them is yours (-1 not known): both only help.
void Frame(double now, bool on, const float (*riders)[3], const unsigned* skins, int count, int own);

// Tilled dirt (tilled.h) wants every rider's path from the recording: it's read while this is so, even with
// the tags off, and handed to tilled::Recorded. Once a frame.
void FeedPaths(bool want);

// The standings (standings.h) want everyone's states from the recording: read while this is so, even with
// the tags off. Once a frame.
void FeedStandings(bool want);

// The speedometer (overlay) wants the engine of the rider it shows: the file read for it while this is so,
// even with the tags off. Once a frame.
void FeedEngine(bool want);
// That engine from the recording - yours, or watching, the rider the camera follows: its states of the last
// 2 s (tick: the recording's, 128 a second; revs as recorded, the limiter ~24000 on a 450; gear 1.., 0
// neutral) and its bike's model ("fc450(2017)"). True, all filled, when they've changed since the caller's
// version (which is moved on); empty: none known (the game not recording, or nobody to show).
struct EngineState {
    unsigned tick;
    float    revs;
    int      gear;
};
bool Engine(std::vector<EngineState>& out, std::string& bike, unsigned& version);
// The track of the race the game is recording now (its folder's name, as the recording has it): true,
// name filled, when another than the caller's serial (which is moved on) has been told.
bool RecordedTrack(std::string& name, unsigned& serial);

// F11: MXS_REMASTERED_tags.txt - each rider drawn and who in the recording was near it (written by the
// thread, a moment later; only while the tags are on).
void Report();

// The loaded track's width (game units; 0 unknown): the file's positions are shares of it.
void SetWorldSize(double size);

// The rider drawn as riders[i] in the last Frame: its name ("" not known, or it's you), and how far its
// tag has faded in (0..1). lift: the caller's own, kept with the rider.
struct Tag {
    const char* name;
    float       fade;
    float*      lift;
    int         slot;  // which of the recording's riders (standings::Places), -1 not known
};
Tag Of(int i);
// Which of the recording's riders riders[i] in the last Frame is (-1 not known) - yours too.
int SlotOf(int i);

// Watching: a saved replay, or a race you came to watch (you're not in its recording) - the rider the camera
// follows is then "yours" to the standings and the lap timer (postfx.cpp picks it).
bool Watching();
// Of those, a saved replay; and you in the race being recorded (-1: not in it - joined late, watching -
// or not known yet).
bool WatchingSavedReplay();
// The riders of the race being recorded who are down - crashed: riding at speed a moment ago, all but stopped
// now (world x, z; game units). For the racing flags' yellow. Left as it was when the thread is busy.
void RidersDown(std::vector<std::array<float, 2>>& out);
int OwnSlot();
// Which rider you are is known: watching (none of them is), or in the race with your drawn rider seen where
// that rider is for a while - not only the recording's first word (a bot's, in a race against bots).
bool OwnSure();

// For tests: the recorded file's bytes as they're written, and the matching, without the thread.
void TestStart(double worldSize);
void TestFeed(const char* bytes, size_t count, double now);
void TestMatch(double now, double clock = 0.0, bool replay = false);  // (replay: as Match, a saved replay watched)
int  TestSlotOf(int i);  // the rider riders[i] is taken for (its place in the file's list), -1 none
int  TestOwnSlot();
unsigned TestTrackOf(int i);  // which rider followed from frame to frame it is (0 none)

}  // namespace gamertags
}  // namespace mxcam
