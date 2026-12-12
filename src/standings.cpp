// standings.cpp
//   See standings.h. A rider's progress is how many checkpoints it has crossed in the race's order: the
//   first lap's (from the start gate), then a later lap's again and again. Only the next three in that
//   order are looked for (one or two missed - a rider off the track for a moment - are let go, as passed
//   when the one after them is). Crossing a gate: the step from one state to the next crosses its line
//   the way through it, within its width and 10 units (the lap timer's own test, laptimer.cpp Crossing).
//   Every rider's states are kept, a tenth of a second apart, the whole race: from before the track's
//   gates are known (the lap timer tells the track a few checkpoints in), and after - when another track
//   is told (the lap timer had guessed wrong: a stadium's tracks share a start gate) the race is counted
//   over from its start, not from then (counted from then, everyone's laps were lost: one or two names
//   showed, in the wrong order).
//   Joined (or watching) a race already going: the recording starts mid-race, nobody crosses the first
//   lap's gates out of the start (a supercross first lap takes its own way), and nobody was counted. A
//   rider not counted from the start is taken up where it is - two of a later lap's checkpoints crossed in
//   order (one alone can be a lane beside it) - and how many laps it had done by then is worked out once a
//   lap's time is known: from the race's clock, less the first lap and the way round this lap so far.
//   The race's clock, start and end, as MX Simulator runs a race (read off its own recordings - a 20 minute
//   + 1 lap main event, a full gate test): the gate drops ~13.9 s into the recording (1776 ticks: everyone
//   moves off within a few ticks of it); with a time, once it's up the leader finishes the lap it's on, then
//   the laps after (the leader of that main event crossed the line 3.8 s before time was up, then twice
//   more, and stopped); everyone else finishes the next time over the line after the leader. A rider that
//   has finished keeps its place (riding on - the cool-down lap, back to the pits - crossed more checkpoints
//   and changed the order after the race).
#include "standings.h"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace mxcam {
namespace standings {
namespace {

struct Gate {
    double cx = 0, cz = 0, dx = 0, dz = 0;
    bool   either = false;  // ridden through backwards somewhere in the laps: crossed either way (as the lap timer's)
};

struct Rider {
    bool                have = false;
    float               x = 0, z = 0;
    double              t = 0;
    double              keptAt = -1e9;  // (the last state kept, for a recount)
    std::vector<double> times;          // when each checkpoint from base on was passed
    size_t              base = 0;       // the race's place of times[0] (progress: base + times.size())
    // Taken up mid-race (not counted from the start): its first checkpoint's place in a later lap (0..l-1)
    // and how many laps before that (worked out once a lap's time is known; till then 0, and laps unsure).
    bool                mid = false;
    size_t              midAt = 0;
    int                 midLaps = -1;   // -1 not worked out yet (kept once it is)
    int                 givenLaps = -1; // the count shown till then (-1 none)
    bool                givenOwn = false;  // (from its own pace, not the field's)
    long long           pending = -1;   // a checkpoint crossed, to be taken up at if the next one follows
    double              firstSeen = -1; // the race's clock at its first state (later than the start: mid-race)
    double              pendingAt = 0;
    double              finishedAt = -1;   // over the line at the end (from there it isn't counted)
    int                 afterTime = 0;     // laps it finished once the race's time was up
    size_t Progress() const { return base + times.size(); }
};

// Where each rider first was and when it first moved off it (from the start: the gate dropping).
struct Start {
    bool   have = false;
    float  x = 0, z = 0;
    double t = 0, moved = -1;
};
constexpr double kHoleshotAfter = 15.0;  // (the holeshot: who leads this long after the gate drops)
constexpr double kGateDrop = 1776.0 / 128.0;  // (joined mid-race, the gate not seen: where it always is)

constexpr size_t kMaxKept = 600000;  // states kept (~14 MB at most: 20 riders for 50 minutes)

struct Data {
    std::mutex               lock;
    std::atomic<bool>        want{ false };
    unsigned                 serial = 0;
    bool                     race = false;
    std::vector<std::string> numbers, names;
    std::vector<int>         makers;
    int                      own = -1, laps = 0;
    unsigned                 courseId = 0;
    std::vector<Gate>        gates;
    std::vector<int>         first, lap;  // (lap: a later lap's checkpoints after the finish line)
    std::vector<Rider>       riders;
    std::vector<Sample>      kept;        // the race's states so far, a tenth of a second apart (a recount)
    Board                    board;
    std::vector<int>         places;      // by slot: its place (1 the leader), 0 none
    std::atomic<bool>        haveBoard{ false };
    unsigned                 version = 1;
    bool                     recount = false;  // another track told: counted over (on the recording's thread)
    double                   firstLength = 0, lapLength = 0;  // gate to gate, the first lap's way and a later lap's
    double                   seconds = 0;     // the race's time (0: laps only)
    double                   dropAt = -1;     // the race's clock when the gate dropped (-1 not yet)
    double                   finishAt = -1;   // when the leader finished (-1 not yet)
    double                   clock = -1;      // the race's clock at the newest state
    std::vector<Start>       starts;
};
// (Never freed: the recording's thread may still be going as the game closes.)
Data& D()
{
    static Data* d = new Data;
    return *d;
}

double Crossing(double ax, double az, double bx, double bz, const Gate& g)
{
    const double rx = bx - ax, rz = bz - az;
    const double lr = std::sqrt(rx * rx + rz * rz), lg = std::sqrt(g.dx * g.dx + g.dz * g.dz);
    if (lr <= 0 || lg <= 0 || (!g.either && rx * g.dx + rz * g.dz < -0.5 * lr * lg))
        return -1;
    const double da = ((ax - g.cx) * g.dx + (az - g.cz) * g.dz) / lg;
    const double db = ((bx - g.cx) * g.dx + (bz - g.cz) * g.dz) / lg;
    if ((da < 0) == (db < 0))
        return -1;
    const double s = da / (da - db);
    const double cx = ax + rx * s - g.cx, cz = az + rz * s - g.cz;
    if (std::fabs((cx * -g.dz + cz * g.dx) / lg) > lg + 10.0)
        return -1;
    return std::max(s, 1e-9);
}

// The gate at a place in the race's order (-1: none).
int GateAt(const Data& d, size_t place)
{
    const size_t f = d.first.size(), l = d.lap.size();
    if (place < f)
        return d.first[place];
    if (l == 0)
        return -1;
    return d.lap[(place - f) % l];
}

// A lap done by r at place idx in the race's order (its finish line), at: the race's end as MX Simulator
// runs it (see the top).
void LapDone(Data& d, Rider& r, size_t idx, double at)
{
    const size_t f = d.first.size(), l = d.lap.size();
    if (r.finishedAt >= 0 || f == 0)
        return;
    if (d.finishAt >= 0 && at > d.finishAt) {
        r.finishedAt = at;
        return;
    }
    if (d.finishAt >= 0)
        return;
    const double expiry = d.seconds > 0 && d.dropAt >= 0 ? d.dropAt + d.seconds : -1;
    const int laps = idx < f ? 1 : 1 + static_cast<int>((idx - (f - 1)) / std::max<size_t>(l, 1));
    // (Only the leader - furthest round - ends the race: a lapped rider just ahead of it on the track
    // crossed the line twice once time was up before the leader did, and was taken for the winner.)
    if (expiry >= 0 && at > expiry)
        ++r.afterTime;
    for (const Rider& o : d.riders)
        if (&o != &r && o.Progress() > r.Progress())
            return;
    if (d.seconds > 0) {
        if (expiry >= 0 && at > expiry && r.afterTime >= d.laps + 1) {
            d.finishAt = at;
            r.finishedAt = at;
        }
    } else if (d.laps > 0 && laps >= d.laps) {
        d.finishAt = at;
        r.finishedAt = at;
    }
}

// The checkpoints r just passed, from place from to its progress now: any of them its finish line.
void Passed(Data& d, Rider& r, size_t from, double at)
{
    const size_t f = d.first.size(), l = d.lap.size();
    for (size_t idx = from; idx < r.Progress(); ++idx)
        if (f > 0 && (idx == f - 1 || (l > 0 && idx >= f && (idx - (f - 1)) % l == 0)))
            LapDone(d, r, idx, at);
}

void Step(Data& d, Rider& r, float x, float z, double t)
{
    if (!r.have) {
        r.have = true;
        if (r.firstSeen < 0)
            r.firstSeen = t;
        r.x = x;
        r.z = z;
        r.t = t;
        return;
    }
    const double dx = x - r.x, dz = z - r.z, dt = t - r.t;
    // (A jump - a reset after a crash, a respawn - crosses nothing on the way: 40 units, and 100 a second.)
    const bool jump = dx * dx + dz * dz > (40.0 + 100.0 * std::max(dt, 0.0)) * (40.0 + 100.0 * std::max(dt, 0.0));
    if (!jump && !d.gates.empty() && r.finishedAt < 0) {
        bool counted = false;
        // (Seen first well into the race, it isn't counted from the start: the start's checkpoints can be
        // on a later lap's way too.)
        const bool fromStart = !r.times.empty() || r.firstSeen < 20.0;
        for (int k = 0; fromStart && k < 3; ++k) {
            const int g = GateAt(d, r.Progress() + static_cast<size_t>(k));
            if (g < 0 || static_cast<size_t>(g) >= d.gates.size())
                break;
            const double s = Crossing(r.x, r.z, x, z, d.gates[static_cast<size_t>(g)]);
            if (s < 0)
                continue;
            const double at = r.t + s * dt;
            const size_t from = r.Progress();
            for (int j = 0; j <= k; ++j)
                r.times.push_back(at);
            Passed(d, r, from, at);
            counted = true;
            break;
        }
        // Not counted yet and not at the start's checkpoints: taken up mid-race, at a later lap's
        // checkpoint crossed with the next one (or one after it) crossed next.
        const size_t f = d.first.size(), l = d.lap.size();
        if (!counted && r.times.empty() && l > 0) {
            for (size_t j = 0; j < l; ++j) {
                const int g = d.lap[j];
                if (g < 0 || static_cast<size_t>(g) >= d.gates.size())
                    continue;
                const double s = Crossing(r.x, r.z, x, z, d.gates[static_cast<size_t>(g)]);
                if (s < 0)
                    continue;
                const double at = r.t + s * dt;
                const size_t place = f + j;
                // (The one pending followed by this one: 1 to 3 places on, round the lap.)
                const size_t was = r.pending >= 0 ? static_cast<size_t>(r.pending) - f : 0;
                const size_t ahead = r.pending >= 0 ? (j + l - was) % l : 0;
                if (r.pending >= 0 && ahead >= 1 && ahead <= 3) {
                    r.mid = true;
                    r.midAt = was;
                    r.midLaps = -1;
                    r.base = static_cast<size_t>(r.pending);
                    r.times.push_back(r.pendingAt);
                    for (size_t k = 0; k < ahead; ++k)
                        r.times.push_back(at);
                    Passed(d, r, r.base, at);
                    r.pending = -1;
                } else {
                    r.pending = static_cast<long long>(place);
                    r.pendingAt = at;
                }
                break;
            }
        }
    }
    r.x = x;
    r.z = z;
    r.t = t;
}

// A lap's time (the middle of the riders' last whole laps; 0 none yet) and the first lap's (the quickest
// counted from the start, else from a lap's time by the two ways' lengths), for those taken up mid-race.
void LapTimes(const Data& d, double& lap, double& firstLap)
{
    const size_t f = d.first.size(), l = d.lap.size();
    lap = firstLap = 0;
    if (l == 0)
        return;
    std::vector<double> laps;
    double quickest = 0;
    for (const Rider& r : d.riders) {
        if (r.times.size() > l)
            laps.push_back(r.times.back() - r.times[r.times.size() - 1 - l]);
        if (!r.mid && r.base == 0 && r.times.size() >= f && f > 0 && (quickest <= 0 || r.times[f - 1] < quickest))
            quickest = r.times[f - 1];
    }
    if (laps.size() < 2)
        return;
    std::sort(laps.begin(), laps.end());
    lap = laps[laps.size() / 2];
    firstLap = quickest > 0 ? quickest : (d.lapLength > 0 ? lap * d.firstLength / d.lapLength : lap);
}

// You in the race: as the gamer tags' matcher has it (your drawn rider - SetOwn), else the recording's word.
std::atomic<int> g_ownOverride{ -1 };
// A rider's best whole lap so far (after the first: a start isn't a lap - as the lap timer's best and
// LapOf's), -1 none yet; endedAt: when that lap ended (the race's clock).
double BestLap(const Data& d, const Rider& r, double* endedAt = nullptr)
{
    const size_t f = d.first.size(), l = d.lap.size();
    if (f == 0 || l == 0 || d.dropAt < 0)
        return -1.0;
    const auto At = [&](size_t place) {
        return place >= r.base && place - r.base < r.times.size() ? r.times[place - r.base] : -1.0;
    };
    const auto End = [&](int lap) { return f - 1 + static_cast<size_t>(lap - 1) * l; };
    const size_t progress = r.Progress();
    const int lap = progress < f ? 1 : 2 + static_cast<int>((progress - f) / l);
    double best = -1.0;
    for (int k = 2; k < lap; ++k) {
        const double a = At(End(k - 1)), b = At(End(k));
        if (a >= 0 && b >= 0 && (best < 0 || b - a < best)) {
            best = b - a;
            if (endedAt)
                *endedAt = b;
        }
    }
    return best;
}

int OwnOf(const int recorded)
{
    const int voted = g_ownOverride.load();
    return voted >= 0 ? voted : recorded;
}

void MakeBoard(Data& d)
{
    const size_t f = d.first.size(), l = d.lap.size();
    // Those taken up mid-race: how many laps they'd done. Crossing a later lap's place j for the (k+1)th
    // time after the first lap: at about first lap + k laps + the way to j - at its own pace: its quickest
    // lap since (a crash only ever makes a lap slower: one lap with a crash in it took a lap off a fast
    // rider); till it has done one, the field's (the middle lap time). Kept once it has done three; till
    // then a count once given only changes when the reckoning is well past it (riders joined early in a
    // race all sit within a lap, near halfway between two counts: they flipped from second to lapped).
    // (Rounded: a lap's time off by a few seconds keeps the same count.)
    bool unsure = false;
    {
        double lapTime = 0, firstLap = 0;
        bool looked = false;
        for (Rider& r : d.riders) {
            if (!r.mid || r.midLaps >= 0)
                continue;
            const bool own = r.times.size() > l;
            double pace = 0.0;
            size_t ownLaps = 0;
            if (own) {
                for (size_t i = r.times.size() - 1; i >= l; i -= l, ++ownLaps) {
                    const double lapTook = r.times[i] - r.times[i - l];
                    if (pace <= 0 || lapTook < pace)
                        pace = lapTook;
                }
            } else {
                if (!looked) {
                    looked = true;
                    LapTimes(d, lapTime, firstLap);
                }
                pace = lapTime;
            }
            if (ownLaps < 3)
                unsure = true;
            if (pace <= 0) {
                if (r.givenLaps < 0)
                    r.base = f + r.midAt;
                continue;
            }
            // (Its first lap: as long, against its lap, as the first lap's way against a lap's.)
            const double first = d.lapLength > 0 ? pace * d.firstLength / d.lapLength : pace;
            const double into = pace * static_cast<double>(r.midAt + 1) / static_cast<double>(l);
            const double reckoned = (r.times.front() - first - into) / pace;
            // (A count from the field's pace gives way at once to one from its own.)
            if (r.givenLaps < 0 || (own && !r.givenOwn) || std::fabs(reckoned - r.givenLaps) > 0.8) {
                r.givenLaps = std::max(0, static_cast<int>(std::lround(reckoned)));
                r.givenOwn = own;
            }
            r.base = f + static_cast<size_t>(r.givenLaps) * l + r.midAt;
            if (ownLaps >= 3)
                r.midLaps = r.givenLaps;
        }
    }
    // (A rider gone - left the server: nothing of it recorded for 10 s while others go on - leaves the board.)
    double newest = -1e9;
    for (const Rider& r : d.riders)
        if (r.have)
            newest = std::max(newest, r.t);
    std::vector<int> order;
    for (size_t i = 0; i < d.riders.size(); ++i)
        // (Not once it has finished, nor anyone once the race is over: the results stay - riders park, or
        // leave the server, after the flag.)
        if (!d.riders[i].times.empty() && (d.riders[i].t > newest - 10.0 || d.riders[i].finishedAt >= 0 || d.finishAt >= 0))
            order.push_back(static_cast<int>(i));
    Board b;
    b.laps = d.laps;
    d.places.assign(d.riders.size(), 0);
    if (!order.empty()) {
        std::sort(order.begin(), order.end(), [&](int a, int c) {
            const Rider& ra = d.riders[static_cast<size_t>(a)];
            const Rider& rc = d.riders[static_cast<size_t>(c)];
            if (ra.Progress() != rc.Progress())
                return ra.Progress() > rc.Progress();
            return ra.times.back() < rc.times.back();
        });
        for (size_t k = 0; k < order.size(); ++k)
            d.places[static_cast<size_t>(order[k])] = static_cast<int>(k) + 1;
        const Rider& leader = d.riders[static_cast<size_t>(order[0])];
        const size_t lp = leader.Progress();
        b.lap = lp < f || l == 0 ? 1 : 2 + static_cast<int>((lp - f) / l);
        if (b.laps > 0 && d.seconds <= 0)
            b.lap = std::min(b.lap, b.laps);
        const int done = lp < f ? 0 : 1 + static_cast<int>((lp - f) / std::max<size_t>(l, 1));
        if (d.seconds > 0)
            b.toGo = std::max(0, d.laps + 1 - leader.afterTime);
        else if (d.laps > 0 && !unsure)
            b.toGo = std::max(0, d.laps - done);
        if (unsure)
            b.lap = 0;  // (taken up mid-race, laps not worked out yet: the board says RACE)
        for (size_t k = 0; k < order.size() && k < 256; ++k) {  // (all of them: the board shows 10 at a time, Config::standingsPages)
            const int slot = order[k];
            const Rider& r = d.riders[static_cast<size_t>(slot)];
            Row row;
            row.number = static_cast<size_t>(slot) < d.numbers.size() ? d.numbers[static_cast<size_t>(slot)] : std::string();
            row.name = static_cast<size_t>(slot) < d.names.size() ? d.names[static_cast<size_t>(slot)] : std::string();
            row.you = slot == (Watched() >= 0 ? Watched() : OwnOf(d.own));
            row.slot = slot;
            row.maker = static_cast<size_t>(slot) < d.makers.size() ? d.makers[static_cast<size_t>(slot)] : 0;
            // The gap at its last checkpoint: when the leader passed it (in the leader's own count; else,
            // the leader taken up later, a lap after less a lap's time; else not known: -1).
            const size_t p = r.Progress();
            const size_t at = p - 1;
            row.gap = -1;
            if (at >= leader.base && at - leader.base < leader.times.size()) {
                row.gap = std::max(0.0, r.times.back() - leader.times[at - leader.base]);
            } else if (l > 0 && at + l >= leader.base && at + l - leader.base < leader.times.size()) {
                double lapTime = 0, firstLap = 0;
                LapTimes(d, lapTime, firstLap);
                if (lapTime > 0)
                    row.gap = std::max(0.0, r.times.back() - (leader.times[at + l - leader.base] - lapTime));
            }
            if (slot == order[0])
                row.gap = 0;
            row.finished = r.finishedAt >= 0;
            row.best = BestLap(d, r);
            if (l > 0 && lp >= p + l)
                row.lapsDown = static_cast<int>((lp - p) / l);
            b.rows.push_back(row);
        }
    }
    // The holeshot: of those counted from the start (seen before the gate was long down, not taken up
    // mid-race), the one leading 15 s after the gate dropped - the most checkpoints passed by then, the
    // first to the last of them on a tie (the first gate alone was right by the start on some tracks:
    // whoever got there first, not who came out of the first turns in front). Nobody past one by then:
    // the leader at the first crossing.
    if (f > 0 && d.dropAt >= 0 && d.clock >= d.dropAt + kHoleshotAfter) {
        const auto Counted = [&](const Rider& r) { return !r.mid && r.base == 0 && !r.times.empty() && r.firstSeen >= 0 && r.firstSeen < 20.0; };
        double at = d.dropAt + kHoleshotAfter;
        double firstCross = 1e18;
        for (const Rider& r : d.riders)
            if (Counted(r))
                firstCross = std::min(firstCross, r.times[0]);
        if (firstCross > at)
            at = firstCross;
        size_t bestN = 0;
        double bestT = 0;
        for (size_t i = 0; i < d.riders.size(); ++i) {
            const Rider& r = d.riders[i];
            if (!Counted(r))
                continue;
            const size_t n = static_cast<size_t>(std::upper_bound(r.times.begin(), r.times.end(), at) - r.times.begin());
            if (n == 0)
                continue;
            const double last = r.times[n - 1];
            if (b.holeshot < 0 || n > bestN || (n == bestN && last < bestT)) {
                b.holeshot = static_cast<int>(i);
                bestN = n;
                bestT = last;
            }
        }
        if (b.holeshot >= 0)
            b.holeshotAt = at - d.dropAt;
    }
    // The race's fastest lap: the quickest of everyone's best (the first to set it, on a tie).
    for (const int slot : order) {
        double ended = -1;
        const double best = BestLap(d, d.riders[static_cast<size_t>(slot)], &ended);
        if (best > 0 && (b.fastest < 0 || best < b.fastestLap - 1e-6 || (best < b.fastestLap + 1e-6 && ended < b.fastestAt + d.dropAt))) {
            b.fastest = slot;
            b.fastestLap = best;
            b.fastestAt = ended - d.dropAt;
        }
    }
    b.seconds = d.seconds;
    b.clock = d.dropAt >= 0 && d.clock >= d.dropAt ? d.clock - d.dropAt : -1;
    b.phase = d.finishAt >= 0 ? kFinished : b.clock < 0 ? kBeforeStart : d.seconds > 0 && b.clock >= d.seconds ? kTimeUp : kRunning;
    if (b.phase == kFinished)
        b.clock = d.finishAt - d.dropAt;  // (the race's time, kept)
    d.board = b;
    d.haveBoard = !b.rows.empty() || b.phase != kBeforeStart;
    ++d.version;
}

void Recount(Data& d)
{
    d.recount = false;
    d.finishAt = -1;
    for (Rider& r : d.riders) {
        const double keptAt = r.keptAt;
        r = Rider{};
        r.keptAt = keptAt;
    }
    for (const Sample& s : d.kept)
        if (s.slot >= 0 && static_cast<size_t>(s.slot) < d.riders.size())
            Step(d, d.riders[static_cast<size_t>(s.slot)], s.x, s.z, s.t);
}

}  // namespace

void Want(bool on) { D().want = on; }
bool Wanted() { return D().want; }

namespace {
// The maker a name says, and where in it (npos: none). Long names anywhere in it ("DrDewRacingKTM"); the
// short ones and nicknames only as words of their own ("tm" is in a lot of words). Beta not as in "beta
// version"/"beta test"; TM only as "TM Racing", "TM Moto" or a model ("TM 250", "tm450") - not "TM
// Designs". With two named, the first.
Maker NamedIn(const std::string& text, size_t& at)
{
    struct Name { const char* word; Maker maker; bool whole; };
    static const Name kNames[] = {
        { "ktm", kKtm, false },           { "honda", kHonda, false },        { "yamaha", kYamaha, false },
        { "kawasaki", kKawasaki, false }, { "suzuki", kSuzuki, false },      { "husqvarna", kHusqvarna, false },
        { "husky", kHusqvarna, true },    { "husq", kHusqvarna, false },     { "gasgas", kGasGas, false },
        { "gas gas", kGasGas, false },    { "sherco", kSherco, false },      { "triumph", kTriumph, false },
        { "ducati", kDucati, false },     { "dewcati", kDucati, false },     { "fantic", kFantic, false },
        { "stark", kStark, true },        { "varg", kStark, true },
        { "kawi", kKawasaki, true },
        { "yammie", kYamaha, true },      { "zook", kSuzuki, true },         { "tm racing", kTm, false },
        { "tm moto", kTm, false },        { "racing tm", kTm, true },        { "tm", kTm, true },
        { "beta", kBeta, true },
    };
    const auto Letter = [&](size_t i) { return i < text.size() && std::isalnum(static_cast<unsigned char>(text[i])); };
    const auto Then = [&](size_t i, const char* word) { return text.compare(i, std::strlen(word), word) == 0; };
    Maker best = kMakerUnknown;
    at = std::string::npos;
    for (const Name& n : kNames) {
        const size_t len = std::strlen(n.word);
        for (size_t p = text.find(n.word); p != std::string::npos && p < at; p = text.find(n.word, p + 1)) {
            // ("tm" alone: a model's number after it, or the end of the name or of a part of it - "Dew
            // Racing TM - Blank", the folder "@Dew Racing TM" - never a word after it: "TM Designs".)
            const bool model = n.maker == kTm && n.whole && len == 2;
            size_t after = p + len;
            while (after < text.size() && text[after] == ' ')
                ++after;
            const bool ends = after >= text.size() || std::strchr("-_./|()#", text[after]) != nullptr;
            if (model ? (p > 0 && Letter(p - 1)) || !(std::isdigit(static_cast<unsigned char>(after < text.size() ? text[after] : 'x')) || ends)
                      : n.whole && ((p > 0 && Letter(p - 1)) || Letter(p + len)))
                continue;
            if (n.maker == kBeta && (Then(p + len, " version") || Then(p + len, " test") || Then(p + len, " build") ||
                                     Then(p + len, " release")))
                continue;
            at = p;
            best = n.maker;
            break;
        }
    }
    // The models' own names, as words of their own ("2026 GPF YZ250F", "KX450 replica", "Platinum SX-F"):
    // the ones only a bike can be anywhere - yz, crf, kx, rmz, sxf, exc - and the short ones that are also
    // other things (CR: Covenant Racing; FC, MC, TC, TE, EX, RM) only with an engine size on them ("cr250",
    // "FC 450"). Never "SX" alone: that's supercross. The smaller makers' too: TM's Fi and EN ("250 Fi",
    // "EN 300" - not MX 250, any maker's class), Beta's RX/RXF/RR and Xtrainer, Sherco's SE/SEF/SHX,
    // Triumph's TF ("TF 250-X"), Ducati's Desmo ("Desmo450 MX", "Desmo250 EDX") and EDX/EDS, Fantic's
    // XX/XXF/XE/XEF/XMF, Stark's Varg ("Varg MX", "VargEX") - each but Xtrainer, Desmo and Varg with a size
    // before or after it.
    const auto Size = [](const std::string& digits) {
        static const char* kSizes[] = { "50", "65", "85", "105", "112", "125", "144", "150", "200", "250", "300",
                                        "310", "350", "390", "400", "430", "450", "480", "500", "501", "505" };
        for (const char* k : kSizes)
            if (digits == k)
                return true;
        return false;
    };
    // (Each word: its letters and digits; the next word, for "CR 250" and "SX-F".)
    std::vector<std::pair<size_t, std::string>> words;
    for (size_t i = 0; i < text.size();) {
        if (!std::isalnum(static_cast<unsigned char>(text[i]))) {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < text.size() && std::isalnum(static_cast<unsigned char>(text[j])))
            ++j;
        words.push_back({ i, text.substr(i, j - i) });
        i = j;
    }
    for (size_t w = 0; w < words.size() && words[w].first < at; ++w) {
        std::string word = words[w].second;
        const std::string next = w + 1 < words.size() ? words[w + 1].second : std::string();
        const size_t lead = word.find_first_not_of("0123456789");
        if (lead == std::string::npos)
            continue;
        const bool sizedBefore = lead > 0 && Size(word.substr(0, lead));  // ("250sxf", "450exc")
        word.erase(0, lead);
        const size_t letters = word.find_first_of("0123456789");
        const std::string code = word.substr(0, letters);
        std::string digits = letters == std::string::npos ? std::string() : word.substr(letters);
        while (!digits.empty() && !std::isdigit(static_cast<unsigned char>(digits.back())))
            digits.pop_back();  // ("yz450f", "kx250f": the size, then a letter)
        const std::string nextSize = next.substr(0, next.find_first_not_of("0123456789"));  // ("MC 250F")
        const bool sized = sizedBefore || Size(digits) || (letters == std::string::npos && Size(nextSize));
        const bool sizedPrev = w > 0 && words[w - 1].second.find_first_not_of("0123456789") == std::string::npos &&
                               Size(words[w - 1].second);  // ("250 Fi", "450 RXF")
        const bool sizedAny = sized || sizedPrev;
        Maker m = kMakerUnknown;
        if (code == "yz" || code == "yzf" || code == "yzfx" || code == "yzx")
            m = kYamaha;
        else if (code == "crf" || code == "crfx" || (code == "cr" && sized))
            m = kHonda;
        else if (code == "kx" || code == "kxf")
            m = kKawasaki;
        else if (code == "rmz" || code == "rmx" || (code == "rm" && (sized || next == "z")))
            m = kSuzuki;
        else if (code == "sxf" || (code == "sx" && next == "f") || code == "exc" || code == "excf" || (code == "sx" && sizedBefore))
            m = kKtm;
        else if ((code == "fc" || code == "tc" || code == "te" || code == "fe" || code == "fx") && sized)
            m = kHusqvarna;
        else if ((code == "mc" || code == "ex" || code == "mcf") && sized)
            m = kGasGas;
        else if ((code == "fi" || code == "en") && sizedAny)
            m = kTm;
        else if (((code == "rx" || code == "rxf" || code == "rr") && sizedAny) || code == "xtrainer" ||
                 (code == "x" && next == "trainer"))
            m = kBeta;
        else if ((code == "se" || code == "sef" || code == "shx") && sizedAny)
            m = kSherco;
        else if (code == "tf" && sizedAny)
            m = kTriumph;
        else if (code == "desmo" || ((code == "edx" || code == "eds") && sizedAny))
            m = kDucati;
        else if (code.compare(0, 4, "varg") == 0)  // ("Varg", "VargMX")
            m = kStark;
        else if ((code == "xx" || code == "xxf" || code == "xe" || code == "xef" || code == "xmf") && sizedAny)
            m = kFantic;
        if (m) {
            at = words[w].first;
            best = m;
            break;
        }
    }
    return best;
}
}  // namespace

Maker MakerOf(const std::string& bike)
{
    std::string line = bike;
    for (char& c : line)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    // The line: the model, then the skins - gear, bike, wheels, helmet ("@folder/file.png" each, empty
    // for the stock one).
    std::vector<std::string> fields;
    for (size_t from = 0;;) {
        const size_t bar = line.find('|', from);
        fields.push_back(line.substr(from, bar == std::string::npos ? std::string::npos : bar - from));
        if (bar == std::string::npos)
            break;
        from = bar + 1;
    }
    const std::string& model = fields[0];
    size_t at;
    // 1. The bike skin's name (only that one: a "Honda" wheel set or a team's gear says nothing of the
    // bike): its file's name first (what the skin is), then its folder's (a pack's name can be anyone's).
    for (size_t i = 1; i < fields.size(); ++i) {
        const std::string& f = fields[i];
        const size_t slash = f.rfind('/');
        std::string file = slash == std::string::npos ? f : f.substr(slash + 1);
        const std::string folder = slash == std::string::npos ? std::string() : f.substr(0, slash);
        if (!file.empty() && file[0] == '@')
            file.erase(0, 1);
        if (file.empty() || file.compare(0, 10, "rider_body") == 0 || file.compare(0, 10, "rider_head") == 0 ||
            file.compare(0, 6, "wheels") == 0)
            continue;
        // (The file's name starts with the model's own: "250sxfv2016-..." - that's no maker's name.)
        const size_t dash = file.find('-');
        const std::string named = dash == std::string::npos ? file : file.substr(dash + 1);
        if (const Maker m = NamedIn(named, at))
            return m;
        if (const Maker m = NamedIn(folder, at))
            return m;
        break;
    }
    // 2. The model: a maker's name in it, then the models' own names (crf250, yz450f, kx250f, rmz450,
    // fc250, mc450f, 250sxf, 125sx, 300exc...).
    if (const Maker m = NamedIn(model, at))
        return m;
    const auto Starts = [](const std::string& text, const char* word) { return text.compare(0, std::strlen(word), word) == 0; };
    const auto Has = [](const std::string& text, const char* word) { return text.find(word) != std::string::npos; };
    const size_t from = model.find_first_not_of(" 0123456789");
    const std::string m = from == std::string::npos ? model : model.substr(from);
    if (Starts(m, "cr")) return kHonda;
    if (Starts(m, "yz")) return kYamaha;
    if (Starts(m, "kx")) return kKawasaki;
    if (Starts(m, "rm")) return kSuzuki;
    if (Starts(m, "fc") || Starts(m, "tc") || Starts(m, "fx") || Starts(m, "te")) return kHusqvarna;
    if (Starts(m, "mc") || Starts(m, "ex ")) return kGasGas;
    if (Starts(m, "tm")) return kTm;
    if (Starts(m, "sx") || Starts(m, "exc") || Has(model, "sxf") || Has(model, "sx-f")) return kKtm;
    return kMakerUnknown;
}

void NewRace(unsigned serial, const std::vector<std::string>& numbers, const std::vector<std::string>& names,
             const std::vector<std::string>& bikes, int own, int laps, double seconds)
{
    Data& d = D();
    const std::lock_guard<std::mutex> hold(d.lock);
    d.makers.clear();
    for (const std::string& b : bikes)
        d.makers.push_back(MakerOf(b));
    d.serial = serial;
    d.race = true;
    d.numbers = numbers;
    d.names = names;
    d.own = own;
    d.laps = laps;
    d.riders.assign(names.size(), Rider{});
    d.kept.clear();
    d.recount = false;
    d.seconds = std::max(0.0, seconds);
    d.dropAt = d.finishAt = d.clock = -1;
    d.starts.assign(names.size(), Start{});
    MakeBoard(d);
}

void Feed(unsigned serial, const std::vector<Sample>& samples)
{
    Data& d = D();
    const std::lock_guard<std::mutex> hold(d.lock);
    if (!d.race || serial != d.serial)
        return;
    const bool recounted = d.recount;
    if (recounted)
        Recount(d);
    const bool known = !d.gates.empty();
    for (const Sample& s : samples) {
        if (s.slot < 0 || static_cast<size_t>(s.slot) >= d.riders.size())
            continue;
        Rider& r = d.riders[static_cast<size_t>(s.slot)];
        d.clock = std::max(d.clock, s.t);
        // The gate dropping: the second rider to move off where it was at the start (one alone can be
        // a glitch; alone in the race, the first). Joined mid-race (nobody seen at the start): where it
        // always is.
        if (d.dropAt < 0 && static_cast<size_t>(s.slot) < d.starts.size()) {
            Start& st = d.starts[static_cast<size_t>(s.slot)];
            if (!st.have) {
                st.have = true;
                st.x = s.x;
                st.z = s.z;
                st.t = s.t;
            } else if (st.moved < 0 && st.t < 5.0 && std::fabs(s.x - st.x) + std::fabs(s.z - st.z) > 2.0) {
                st.moved = s.t;
                int atStart = 0;
                std::vector<double> moved;
                for (const Start& o : d.starts) {
                    atStart += o.have && o.t < 5.0 ? 1 : 0;
                    if (o.moved >= 0)
                        moved.push_back(o.moved);
                }
                std::sort(moved.begin(), moved.end());
                if (moved.size() >= std::min<size_t>(2, static_cast<size_t>(atStart)))
                    d.dropAt = moved[std::min<size_t>(1, moved.size() - 1)];
            }
            if (d.dropAt < 0 && s.t > kGateDrop + 5.0) {
                bool any = false;
                for (const Start& o : d.starts)
                    any = any || (o.have && o.t < 5.0);
                if (!any)
                    d.dropAt = kGateDrop;
            }
        }
        if (s.t - r.keptAt >= 0.1 && d.kept.size() < kMaxKept) {
            r.keptAt = s.t;
            d.kept.push_back(s);
        }
        if (known)
            Step(d, r, s.x, s.z, s.t);
    }
    if (known && (!samples.empty() || recounted))
        MakeBoard(d);
}

void SetCourse(unsigned id, const std::vector<double>& gates, const std::vector<int>& first, const std::vector<int>& normal)
{
    Data& d = D();
    const std::lock_guard<std::mutex> hold(d.lock);
    if (id == 0 || id == d.courseId)
        return;
    d.courseId = id;
    d.gates.clear();
    for (size_t i = 0; i + 3 < gates.size(); i += 4)
        d.gates.push_back(Gate{ gates[i], gates[i + 1], gates[i + 2], gates[i + 3] });
    d.first = first;
    // (A later lap starts at the finish line: when its list starts with it - where the first lap ends -
    // that one is already counted.)
    d.lap = normal;
    if (!d.lap.empty() && !d.first.empty() && d.lap.front() == d.first.back())
        d.lap.erase(d.lap.begin());
    // A gate ridden through backwards somewhere in the laps (the way from the checkpoint before it to the one
    // after against the way it faces): crossed either way. (Arlington's laps ride back over the start
    // straight's first gate - it faces the way out of the start - so it was never crossed after the first
    // lap: every lap "missed G4", invalid. The game counts it.)
    const auto MarkEither = [&](const std::vector<int>& seq, bool round) {
        const int n = static_cast<int>(seq.size());
        const auto Valid = [&](int g) { return g >= 0 && static_cast<size_t>(g) < d.gates.size(); };
        for (int i = 0; i < n; ++i) {
            const int at = seq[static_cast<size_t>(i)];
            const int before = i > 0 ? seq[static_cast<size_t>(i - 1)] : round ? seq[static_cast<size_t>(n - 1)] : at;
            const int after = i + 1 < n ? seq[static_cast<size_t>(i + 1)] : round ? seq[0] : at;
            if (before == after || !Valid(at) || !Valid(before) || !Valid(after))
                continue;
            Gate& g = d.gates[static_cast<size_t>(at)];
            const Gate& a = d.gates[static_cast<size_t>(before)];
            const Gate& b = d.gates[static_cast<size_t>(after)];
            if ((b.cx - a.cx) * g.dx + (b.cz - a.cz) * g.dz < 0)
                g.either = true;
        }
    };
    MarkEither(d.first, false);
    MarkEither(d.lap, true);
    const auto Apart = [&](int a, int b) {
        if (a < 0 || b < 0 || static_cast<size_t>(a) >= d.gates.size() || static_cast<size_t>(b) >= d.gates.size())
            return 0.0;
        const Gate& ga = d.gates[static_cast<size_t>(a)];
        const Gate& gb = d.gates[static_cast<size_t>(b)];
        return std::sqrt((ga.cx - gb.cx) * (ga.cx - gb.cx) + (ga.cz - gb.cz) * (ga.cz - gb.cz));
    };
    d.firstLength = d.lapLength = 0;
    for (size_t i = 0; i + 1 < d.first.size(); ++i)
        d.firstLength += Apart(d.first[i], d.first[i + 1]);
    for (size_t i = 0; i < d.lap.size(); ++i)
        d.lapLength += Apart(d.lap[i], d.lap[(i + 1) % d.lap.size()]);
    // Counted over from the race's start - what was kept (kept on: another track told later counts it
    // all over again), then on as it comes - on the recording's thread, with its next states (Feed): a
    // long race is a lot of states, not for the game's thread.
    d.recount = true;
}


bool Places(std::vector<int>& out, unsigned& version)
{
    Data& d = D();
    // (The game's thread: never kept waiting - busy counting, the copy it has is shown a frame longer.)
    std::unique_lock<std::mutex> hold(d.lock, std::try_to_lock);
    if (!hold.owns_lock())
        return d.haveBoard.load();
    if (!d.haveBoard)
        return false;
    if (version != d.version) {
        out = d.places;
        version = d.version;
    }
    return true;
}

namespace {
std::atomic<int> g_watched{ -1 };
}  // namespace

void SetWatched(int slot) { g_watched = slot; }
void SetOwn(int slot) { g_ownOverride = slot; }
int  Watched() { return g_watched.load(); }

bool LapOf(int slot, RiderLap& out)
{
    Data& d = D();
    std::unique_lock<std::mutex> hold(d.lock, std::try_to_lock);
    static RiderLap held;  // (busy counting: the last one)
    static int heldSlot = -1;
    if (!hold.owns_lock()) {
        out = held;
        return heldSlot == slot && held.lap > 0;
    }
    out = RiderLap{};
    heldSlot = slot;
    held = out;
    const size_t f = d.first.size(), l = d.lap.size();
    if (slot < 0 || static_cast<size_t>(slot) >= d.riders.size() || f == 0 || l == 0 || d.dropAt < 0)
        return false;
    const Rider& r = d.riders[static_cast<size_t>(slot)];
    // (The time at a place in the race's order: -1 not counted - before it was taken up, or not yet.)
    const auto At = [&](size_t place) {
        return place >= r.base && place - r.base < r.times.size() ? r.times[place - r.base] : -1.0;
    };
    // Where each lap ends (its finish line) and starts: lap 1 from the gate's drop, to place f - 1; lap k + 2
    // to f - 1 + (k + 1) l.
    const auto End = [&](int lap) { return f - 1 + static_cast<size_t>(lap - 1) * l; };
    const auto Start = [&](int lap) { return lap == 1 ? d.dropAt : At(End(lap - 1)); };
    const size_t progress = r.Progress();
    const int lap = progress < f ? 1 : 2 + static_cast<int>((progress - f) / l);
    const size_t lapFrom = lap == 1 ? 0 : End(lap - 1) + 1;
    out.lap = lap;
    out.gates = static_cast<int>(lap == 1 ? f : l);
    out.split = static_cast<int>(progress - lapFrom);
    out.finished = r.finishedAt >= 0;
    // Its whole laps' times (after the first: a start isn't a lap - as the lap timer's best), the best of them.
    int bestLap = 0;
    for (int k = 2; k < lap; ++k) {
        const double a = Start(k), b = At(End(k));
        if (a >= 0 && b >= 0 && (out.best < 0 || b - a < out.best)) {
            out.best = b - a;
            bestLap = k;
        }
    }
    const double start = Start(lap);
    if (start >= 0) {
        out.current = (out.finished ? r.finishedAt : d.clock) - start;
        // The lap just ended (its time, for 3 s) - or, over the line at the end, the last for good.
        const double ended = lap >= 2 ? At(End(lap - 1)) : -1.0;
        const double endedFrom = lap >= 2 ? Start(lap - 1) : -1.0;
        if (ended >= 0 && endedFrom >= 0 && (d.clock - ended < 3.0 || out.finished)) {
            out.current = ended - endedFrom;
            out.justEnded = true;
            out.lap = lap - 1;
        }
        // Against the best lap at the same gate of it.
        if (bestLap > 0 && out.split > 0 && !out.justEnded) {
            const size_t bestFrom = End(bestLap - 1) + 1;
            const double mine = At(lapFrom + static_cast<size_t>(out.split) - 1), theirs = At(bestFrom + static_cast<size_t>(out.split) - 1);
            if (mine >= 0 && theirs >= 0) {
                out.haveGap = true;
                out.gap = (mine - start) - (theirs - Start(bestLap));
            }
        }
    }
    held = out;
    return true;
}

bool OwnPlace(int& place, int& of)
{
    Data& d = D();
    std::unique_lock<std::mutex> hold(d.lock, std::try_to_lock);
    static int heldPlace = 0, heldOf = 0;  // (busy counting: the last one)
    if (hold.owns_lock()) {
        heldPlace = heldOf = 0;
        const int who = Watched() >= 0 ? Watched() : OwnOf(d.own);
        if (d.haveBoard && who >= 0 && static_cast<size_t>(who) < d.places.size()) {
            heldPlace = d.places[static_cast<size_t>(who)];
            for (int p : d.places)
                heldOf += p > 0 ? 1 : 0;
        }
    }
    place = heldPlace;
    of = heldOf;
    return place > 0;
}

void StatusText(const Board& b, char* out, size_t size)
{
    if (!out || size == 0)
        return;
    const auto Clock = [](double s, char* text, size_t n) {
        const int whole = std::max(0, static_cast<int>(s));
        snprintf(text, n, "%d:%02d", whole / 60, whole % 60);
    };
    char clock[16];
    const char* lapWord = b.laps == 1 ? "LAP" : "LAPS";
    switch (b.phase) {
    case kFinished:
        snprintf(out, size, "FINISHED");
        return;
    case kTimeUp:
        if (b.toGo >= 2)
            snprintf(out, size, "%d LAPS TO GO", b.toGo);
        else
            snprintf(out, size, b.toGo == 1 ? "LAST LAP" : "FINISH");
        return;
    case kRunning:
        if (b.seconds > 0) {
            Clock(std::ceil(b.seconds - b.clock), clock, sizeof clock);  // (counting down)
            snprintf(out, size, "%s + %d %s", clock, b.laps, lapWord);
        } else {
            Clock(b.clock, clock, sizeof clock);
            if (b.toGo == 1)
                snprintf(out, size, "LAST LAP  %s", clock);
            else if (b.laps > 0 && b.lap > 0)
                snprintf(out, size, "LAP %d/%d  %s", b.lap, b.laps, clock);
            else
                snprintf(out, size, "%s", clock);
        }
        return;
    default:
        if (b.seconds > 0) {
            Clock(b.seconds, clock, sizeof clock);
            snprintf(out, size, "%s + %d %s", clock, b.laps, lapWord);
        } else if (b.laps > 0) {
            snprintf(out, size, "%d %s", b.laps, lapWord);
        } else {
            snprintf(out, size, "RACE");
        }
    }
}

bool Current(Board& out, unsigned& version)
{
    Data& d = D();
    std::unique_lock<std::mutex> hold(d.lock, std::try_to_lock);
    if (!hold.owns_lock())
        return d.haveBoard.load() && version != 0;
    // (Copied even with nothing to show: a new race's board in place of the last one's, its FINISHED gone.)
    if (version != d.version) {
        out = d.board;
        version = d.version;
    }
    return d.haveBoard;
}

void TestReset()
{
    Data& d = D();
    const std::lock_guard<std::mutex> hold(d.lock);
    d.serial = 0;
    d.race = false;
    d.numbers.clear();
    d.names.clear();
    d.own = -1;
    d.laps = 0;
    d.courseId = 0;
    d.gates.clear();
    d.first.clear();
    d.lap.clear();
    d.riders.clear();
    d.kept.clear();
    d.board = Board{};
    d.places.clear();
    d.seconds = 0;
    d.dropAt = d.finishAt = d.clock = -1;
    d.starts.clear();
    d.haveBoard = false;
    ++d.version;
}

}  // namespace standings
}  // namespace mxcam
