// standings.h
//   The race standings (Config::standings): the top ten, as a TV broadcast shows them - each rider's
//   place, number, name and how far behind the leader. Nothing read from the game but files: the riders,
//   their numbers and where each one is come from the replay the game records as it plays (gamertags.h
//   reads it, on its own thread, and hands everyone's states on here); the track's timing gates from the
//   lap timer (laptimer.h), which tells which track it is. Each rider's checkpoints are counted in the
//   race's order as they're crossed; the order is by checkpoints passed, then by who passed the last one
//   first; the gap is the time between the leader and the rider at the rider's last checkpoint.
//   All of it on the recording's thread; the game's thread takes the finished board (a copy, under a lock,
//   only when it has changed).
#pragma once

#include <string>
#include <vector>

namespace mxcam {
namespace standings {

// Whether the standings are wanted (the game's thread, each frame): the recording is read while so.
void Want(bool on);
bool Wanted();

// Another race in the recording (its serial: another each time it starts over): the riders' numbers and
// names in its list, which of them is you (-1: watching), how long the race is: its time (seconds; 0: a
// race of laps only) and its laps (with a time: the laps after it, "20 minutes + 1 lap"; 0: not known).
// bikes: each rider's bike line from the header (its model, then its skins: "250sxf(2018)|...").
void NewRace(unsigned serial, const std::vector<std::string>& numbers, const std::vector<std::string>& names,
             const std::vector<std::string>& bikes, int own, int laps, double seconds = 0.0);

// The makers the board colours a rider's arrow by: the one its bike skin's name says (most ride the same
// model - a KTM 250, a Husqvarna 450 - with another maker's skin), else the bike's model's.
enum Maker { kMakerUnknown, kKtm, kHonda, kYamaha, kKawasaki, kSuzuki, kHusqvarna, kGasGas, kTm, kBeta, kSherco, kTriumph, kDucati,
             kFantic, kStark, kMakerCount };
Maker MakerOf(const std::string& bike);

// Riders' states as read from the recording, in order: its place in the list, where (game units), when
// (seconds on the race's clock).
struct Sample {
    int    slot;
    float  x, z;
    double t;
};
void Feed(unsigned serial, const std::vector<Sample>& samples);

// The track's timing gates, as the lap timer has them (the game's thread): an id (another when another
// track is told; 0 none known - what's counted is kept), each gate's middle and its way through (cx cz dx
// dz), the first lap's checkpoints in order and a later lap's.
void SetCourse(unsigned id, const std::vector<double>& gates, const std::vector<int>& first, const std::vector<int>& normal);

struct Row {
    std::string number, name;
    double      gap = 0;       // seconds behind the leader at this rider's last checkpoint (the leader: 0; -1 not known yet)
    int         lapsDown = 0;  // laps behind the leader (shown instead of the gap)
    bool        you = false;
    int         slot = -1;     // which rider (its place in the recording's list): the same rider from board to board
    int         maker = 0;     // Maker: its bike's
    bool        finished = false;  // over the line at the end: its place kept from there
    double      best = -1;     // its best whole lap so far (seconds; -1 none yet)
};
// Where the race is (its clock from the gate dropping, as MX Simulator runs a race - from its own
// recordings: the gate drops ~13.9 s into a race's recording; when its time is up the leader finishes the
// lap it's on, then the laps after; everyone else finishes the next time over the line after the leader).
enum Phase { kBeforeStart, kRunning, kTimeUp, kFinished };
struct Board {
    int              lap = 0;   // the leader's lap (1 the first), 0 not started
    int              laps = 0;  // the race's (0 not known): with a time, the laps after it
    double           seconds = 0;   // the race's time (0: laps only)
    double           clock = -1;    // seconds since the gate dropped (-1: not yet)
    int              phase = kBeforeStart;
    int              toGo = -1;     // the leader's laps to go, its own included (time up, or a race of laps; -1 not known)
    std::vector<Row> rows;      // the top ten (fewer when fewer have started)
    // The holeshot: the rider leading 15 s after the gate dropped (its slot; -1 none - not yet, or the race
    // not seen from its start) and when it was taken (seconds since the gate dropped).
    int              holeshot = -1;
    double           holeshotAt = -1;
    // The race's fastest whole lap so far: whose (its slot; -1 none yet), how long (seconds) and when it ended
    // (seconds since the gate dropped).
    int              fastest = -1;
    double           fastestLap = -1, fastestAt = -1;
};
// The board as it stands; false when there's nothing to show (no race counted). version: the caller's
// copy's, changed when a new one is taken (out is left alone when it's the same).
bool Current(Board& out, unsigned& version);
// Every rider's place (by its slot: 1 the leader, 0 not counted yet), as Current.
bool Places(std::vector<int>& out, unsigned& version);

// Watching (a race you're not in, or a saved replay): the rider the camera follows (its slot; -1: riding -
// yourself). The board marks it as yours would be, and the lap timer shows its laps (LapOf).
void SetWatched(int slot);
int  Watched();

// Your place in the race (1 the leader) and of how many on the board's count - the rider watched's, while
// watching; false when not known (not counted yet).
bool OwnPlace(int& place, int& of);

// You in the race, as the gamer tags' matcher has it (your drawn rider; -1 not known: the recording's word).
// In a race against bots the recording's first rider can be a bot's.
void SetOwn(int slot);

// A rider's laps as the board has counted them (for the lap timer, while watching): the lap it's on (1 the
// first), this lap so far (seconds; -1 not known - taken up mid-race), its gates passed this lap and the
// lap's gates, its best whole lap (-1 none), how far behind (+) or ahead of that best it was at its last
// gate, and - for a few seconds after a lap ends - that lap's time. False: nothing counted for it.
struct RiderLap {
    int    lap = 0;
    double current = -1;
    int    split = 0, gates = 0;
    double best = -1;
    bool   haveGap = false;
    double gap = 0;
    bool   justEnded = false;  // current is the lap just ended
    bool   finished = false;   // over the line at the race's end
};
bool LapOf(int slot, RiderLap& out);

// What the board's header says of the race: "14:32 + 1 LAP" (its time left, counting down), "2 LAPS TO GO",
// "LAST LAP", "LAP 3/8  4:12", "FINISHED"; before the gate drops, the race's length ("20:00 + 1 LAP").
void StatusText(const Board& board, char* out, size_t size);

// For tests: everything forgotten.
void TestReset();

}  // namespace standings
}  // namespace mxcam
