// replayfeed.cpp
//   See replayfeed.h. The recording's format (gamertags.cpp has it too): "MX06 <riders> ...\n<track>\n",
//   four lines a rider, then records - 4 bytes its length (xor the one before's), 4 its tick (128 a second),
//   1 its kind (1: riders' states, 44 bytes each: slot, tick, x and z as 24-bit shares of the track's width at
//   5 and 11; 2: a chat line), then the record.
#include "replayfeed.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <map>
#include <mutex>
#include <vector>

#include "log.h"
#include "paths.h"

namespace mxcam {
namespace replayfeed {
namespace {

constexpr double kTicks = 128.0;

// (One clock for all of it - the recording's reader's: whatever the callers' own clocks are.)
double Steady() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// ---- In, from the game's thread ------------------------------------------------------------------
struct Line {
    double      at;    // when it came (the steady clock)
    std::string text;  // what it says, its time and colour codes taken off
};
struct Inbox {
    std::mutex         lock;
    std::vector<Line>  lines;
    std::vector<float> drawn;  // x z pairs
    double             drawnAt = -1;
};
Inbox& TheInbox()
{
    static Inbox* inbox = new Inbox;  // (never freed: the reader's thread may still be going as the game closes)
    return *inbox;
}

// A chat line as the game logs it and as a recording has it, alike: no colour codes (ESC [ ... m), no
// ends' spaces.
std::string Plain(const std::string& text)
{
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == 0x1B || (c == '[' && i + 1 < text.size() && (std::isdigit(static_cast<unsigned char>(text[i + 1])) || text[i + 1] == ';' ||
                                                                text[i + 1] == 'm'))) {
            // (ESC [ digits ; m - or, the ESC lost, "[32;1m")
            size_t j = c == 0x1B ? i + 1 : i;
            if (j < text.size() && text[j] == '[') {
                size_t k = j + 1;
                while (k < text.size() && (std::isdigit(static_cast<unsigned char>(text[k])) || text[k] == ';'))
                    ++k;
                if (k < text.size() && text[k] == 'm') {
                    i = k;
                    continue;
                }
            }
            if (c == 0x1B)
                continue;
        }
        if (c >= 32)
            out += static_cast<char>(c);
    }
    const size_t a = out.find_first_not_of(' '), b = out.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : out.substr(a, b - a + 1);
}

// ---- The demos folder's replays: each one's chat (the thread's) ----------------------------------
struct Chat {
    uint32_t    tick;
    std::string text;
};
struct Demo {
    std::wstring       path;
    unsigned long long size = 0;
    long long          written = 0;
    std::string        track;
    int                riders = 0;
    std::vector<Chat>  chat;
};
std::map<std::wstring, Demo> g_demos;
double g_cataloguedAt = -1e9;

uint32_t Word(const unsigned char* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

// Its header: the riders and the track, and where its records start (0: not a recording).
size_t Header(std::ifstream& in, int& riders, std::string& track)
{
    std::string line;
    if (!std::getline(in, line) || line.compare(0, 2, "MX") != 0)
        return 0;
    riders = std::atoi(line.c_str() + line.find(' ') + 1);
    if (riders <= 0 || riders > 255 || !std::getline(in, track))
        return 0;
    for (int i = 0; i < 4 * riders; ++i)
        if (!std::getline(in, line))
            return 0;
    return static_cast<size_t>(in.tellg());
}

// Its chat lines and their ticks (records' heads read, the rest skipped).
void ReadChat(Demo& d)
{
    std::ifstream in(std::filesystem::path(d.path), std::ios::binary);  // (a path: GCC's library opens no wide string)
    d.chat.clear();
    if (!in || !Header(in, d.riders, d.track))
        return;
    uint32_t previous = 0;
    unsigned char head[9];
    while (in.read(reinterpret_cast<char*>(head), 9)) {
        const uint32_t length = Word(head) ^ previous;
        if (length > (1u << 20) || head[8] > 63)
            break;
        if (head[8] == 2 && length < 4096) {
            std::string text(length, '\0');
            if (!in.read(&text[0], length))
                break;
            const std::string plain = Plain(text);
            if (!plain.empty())
                d.chat.push_back(Chat{ Word(head + 4), plain });
        } else {
            in.seekg(length, std::ios::cur);
        }
        previous = length;
    }
}

// The demos folder looked through again (each file read only when it's new or changed).
void Catalogue(double now)
{
    if (now - g_cataloguedAt < 3.0)
        return;
    g_cataloguedAt = now;
    std::error_code error;
    const std::filesystem::path folder = std::filesystem::path(paths::PersonalFolder()) / L"demos";
    std::map<std::wstring, Demo> found;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        std::error_code e2;
        if (!entry.is_regular_file(e2) || entry.path().extension() != L".mxdemo")
            continue;
        const std::wstring path = entry.path().wstring();
        const unsigned long long size = entry.file_size(e2);
        const long long written = static_cast<long long>(entry.last_write_time(e2).time_since_epoch().count());
        const auto known = g_demos.find(path);
        if (known != g_demos.end() && known->second.size == size && known->second.written == written) {
            found[path] = std::move(known->second);
            continue;
        }
        Demo d;
        d.path = path;
        d.size = size;
        d.written = written;
        ReadChat(d);
        found[path] = std::move(d);
    }
    g_demos.swap(found);
}

// ---- The replay being watched (the thread's) ------------------------------------------------------
struct Record {
    unsigned long long end;  // the byte after it
    uint32_t           tick;
};
struct Where {
    uint32_t tick;
    float    x, z;  // shares of the track's width
};
struct Playing {
    bool                            on = false;
    std::wstring                    path;
    std::string                     name, track;
    std::vector<Record>             records;
    std::vector<std::vector<Where>> riders;  // by slot, in time
    uint32_t                        last = 0;  // its last tick
    // Where it is: a tick at a moment, and how fast it plays (1: as recorded; 0: paused).
    double                          anchorTick = 0, anchorAt = 0, rate = 1.0;
    double                          fixTick = -1, fixAt = -1;  // the last fix from the riders drawn
    double                          fedTick = 0;               // as far as it's been handed over
    double                          checkedAt = -1e9, searchedAt = -1e9, lostSince = -1;
    double                          cost = -1;                 // the last fix's (mean distance, game units)
    int                             fixes = 0;
};
Playing g_play;

bool Load(Playing& p, const std::wstring& path)
{
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    int riders = 0;
    std::string track;
    const size_t start = in ? Header(in, riders, track) : 0;
    if (!start)
        return false;
    p.records.clear();
    p.riders.assign(static_cast<size_t>(riders), {});
    p.track = track;
    uint32_t previous = 0;
    unsigned long long at = start;
    unsigned char head[9];
    std::vector<unsigned char> body;
    while (in.read(reinterpret_cast<char*>(head), 9)) {
        const uint32_t length = Word(head) ^ previous, tick = Word(head + 4);
        if (length > (1u << 20) || head[8] > 63)
            break;
        if (head[8] == 1) {
            body.resize(length);
            if (!in.read(reinterpret_cast<char*>(body.data()), length))
                break;
            for (uint32_t k = 0; k + 44 <= length; k += 44) {
                const unsigned char* q = body.data() + k;
                const unsigned slot = q[0];
                if (slot >= p.riders.size())
                    continue;
                const auto Share = [](const unsigned char* r) { return static_cast<float>((r[0] | r[1] << 8 | r[2] << 16) / 16777216.0); };
                std::vector<Where>& path = p.riders[slot];
                const uint32_t t = Word(q + 1);
                if (path.empty() || t > path.back().tick)
                    path.push_back(Where{ t, Share(q + 5), Share(q + 11) });
            }
        } else {
            in.seekg(length, std::ios::cur);
        }
        at += 9 + length;
        p.records.push_back(Record{ at, tick });
        p.last = std::max(p.last, tick);
        previous = length;
    }
    p.path = path;
    p.name = std::filesystem::path(path).filename().string();
    return !p.records.empty();
}

// How far the riders drawn are from where the recording has its riders at tick (mean of each one's nearest,
// game units, each counted 15 at most: one off the file - a rider who left - doesn't spoil it).
// Only the best placed of the riders drawn count, as many as the recording has riding then: riders drawn that
// aren't in it at all - a track's own figures (an SX track's flaggers, drawn as riders are) - don't spoil it.
// (A practice replay - one rider - with two flaggers drawn: every moment cost 10 or more, and it was never found.)
double Cost(const Playing& p, double tick, const std::vector<float>& drawn, double world)
{
    if (drawn.size() < 2)
        return 1e9;
    double nearest[32];
    int count = 0, riding = 0;
    for (const std::vector<Where>& path : p.riders)
        if (!path.empty() && path.front().tick <= tick + 64 && path.back().tick + 64 >= tick)
            ++riding;
    if (riding == 0)
        return 1e9;
    for (size_t i = 0; i + 1 < drawn.size() && count < 32; i += 2) {
        double n = 15.0;
        for (const std::vector<Where>& path : p.riders) {
            if (path.empty() || path.front().tick > tick + 64 || path.back().tick + 64 < tick)
                continue;
            const auto it = std::lower_bound(path.begin(), path.end(), tick, [](const Where& w, double t) { return w.tick < t; });
            const Where& w = it == path.end() ? path.back() : *it;
            const double dx = w.x * world - drawn[i], dz = w.z * world - drawn[i + 1];
            n = std::min(n, std::sqrt(dx * dx + dz * dz));
        }
        nearest[count++] = n;
    }
    const int used = std::min(count, riding);
    std::partial_sort(nearest, nearest + used, nearest + count);
    double sum = 0;
    for (int k = 0; k < used; ++k)
        sum += nearest[k];
    return sum / used;
}

// The tick (from..to, every step) whose riders are where the ones drawn are, and how near (its cost).
// (prefer: of moments about as good - a lone rider at the same place a lap apart - the one nearest it wins: a
// little added to each moment's cost for every second away from it. Negative: none.)
double Search(const Playing& p, double from, double to, double step, const std::vector<float>& drawn, double world, double& cost,
              double prefer = -1)
{
    double best = from, bestScore = 1e9;
    cost = 1e9;
    for (double t = std::max(0.0, from); t <= std::min<double>(to, p.last); t += step) {
        const double c = Cost(p, t, drawn, world);
        const double score = prefer >= 0 ? c + 0.02 * std::fabs(t - prefer) / kTicks : c;
        if (score < bestScore) {
            bestScore = score;
            cost = c;
            best = t;
        }
    }
    return best;
}

double Predicted(const Playing& p, double now)
{
    return std::min<double>(p.last, std::max(0.0, p.anchorTick + (now - p.anchorAt) * kTicks * p.rate));
}

// The game's own recording: growing (live: riding, or watching a race) - then no replay is watched.
double g_defaultSize = -1, g_defaultGrewAt = -1e9, g_defaultCheckedAt = -1e9;
bool DefaultGrowing(double now)
{
    if (now - g_defaultCheckedAt >= 0.5) {
        g_defaultCheckedAt = now;
        std::error_code error;
        const double size = static_cast<double>(
            std::filesystem::file_size(std::filesystem::path(paths::PersonalFolder()) / L"demos" / L"default.mxdemo", error));
        if (!error && g_defaultSize >= 0 && size != g_defaultSize)
            g_defaultGrewAt = now;
        if (!error)
            g_defaultSize = size;
    }
    return now - g_defaultGrewAt < 3.0;
}

std::vector<Line> g_recent;  // the log's lines lately (a minute; since the last track or reset)

// For the replay controls (replayui.h): asked for from the game's thread, published from the reader's.
std::atomic<bool> g_urgent{ false }, g_hint{ false };
struct Published {
    std::mutex  lock;
    bool        on = false;
    double      anchorTick = 0, anchorAt = 0, rate = 1.0, last = 0;
    int         fixes = 0;
    std::string name;
    struct Going { double x, z, vx, vz; };
    std::vector<Going> going;       // each rider at the last fix, and how fast (SpeedNear)
    double      goingAt = -1e9;
};
Published& ThePublished()
{
    static Published* p = new Published;  // (never freed: as the inbox)
    return *p;
}
// A rider's place (shares of the track) at tick. False: not riding then.
bool PlaceAt(const std::vector<Where>& path, double tick, double& x, double& z)
{
    const auto after = std::lower_bound(path.begin(), path.end(), tick, [](const Where& w, double t) { return w.tick < t; });
    if (after == path.end() || after == path.begin())
        return false;
    const Where &b = *after, &a = *(after - 1);
    const double span = double(b.tick) - a.tick;
    if (span <= 0 || span > kTicks)
        return false;  // (not riding between them)
    const double f = (tick - a.tick) / span;
    x = a.x + (b.x - a.x) * f;
    z = a.z + (b.z - a.z) * f;
    return true;
}

void Publish(const Playing& p, double world)
{
    Published& out = ThePublished();
    static int told = -1;        // (the reader's thread's)
    static std::vector<Published::Going> going;
    const bool fresh = p.on && p.fixes > 0 && p.fixes != told && world > 0;
    if (fresh) {
        told = p.fixes;
        going.clear();
        const double each = 0.08 * kTicks;  // (over 0.16 s of it)
        for (const std::vector<Where>& path : p.riders) {
            double x, z, x0, z0, x1, z1;
            if (PlaceAt(path, p.fixTick, x, z) && PlaceAt(path, p.fixTick - each, x0, z0) && PlaceAt(path, p.fixTick + each, x1, z1))
                going.push_back({ x * world, z * world, (x1 - x0) * world / 0.16, (z1 - z0) * world / 0.16 });
        }
    }
    const std::lock_guard<std::mutex> hold(out.lock);
    if (fresh) {
        out.going = going;
        out.goingAt = p.fixAt;
    }
    out.on = p.on;
    out.anchorTick = p.anchorTick;
    out.anchorAt = p.anchorAt;
    out.rate = p.rate;
    out.last = p.last;
    out.fixes = p.fixes;
    if (out.name != p.name)
        out.name = p.name;
}

// A replay its chat can't tell (a practice's, played from the game's menu) while the game is known to play
// one: the newest recordings, each tried by the riders drawn (anywhere in it) - every few seconds, each file
// read once (kept while it's unchanged).
double g_triedAt = -1e9;
bool FindByRiders(Playing& p, double now, const std::vector<float>& drawn, double world)
{
    if (now - g_triedAt < 3.0 || drawn.size() < 2 || world <= 0)
        return false;
    g_triedAt = now;
    Catalogue(now);
    std::vector<const Demo*> newest;
    for (const auto& entry : g_demos)
        newest.push_back(&entry.second);
    std::sort(newest.begin(), newest.end(), [](const Demo* a, const Demo* b) { return a->written > b->written; });
    if (newest.size() > 4)
        newest.resize(4);
    struct Kept {
        unsigned long long size = 0;
        long long          written = 0;
        Playing            play;
        bool               ok = false;
    };
    static std::map<std::wstring, Kept> kept;
    const std::vector<float> few(drawn.begin(), drawn.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(drawn.size(), 16)));
    for (const Demo* d : newest) {
        Kept& k = kept[d->path];
        if (k.size != d->size || k.written != d->written) {
            k = Kept{};
            k.size = d->size;
            k.written = d->written;
            k.ok = Load(k.play, d->path);
        }
        if (!k.ok)
            continue;
        double wide = 1e9, cost = 1e9;
        const double far = Search(k.play, 0, k.play.last, 32.0, few, world, wide, 0.0);  // (played from its start: the earliest)
        if (wide >= 6.0)
            continue;
        const double tick = Search(k.play, far - 32.0, far + 32.0, 2.0, drawn, world, cost);
        if (cost >= 6.0)
            continue;
        p = k.play;
        p.on = true;
        p.anchorTick = p.fixTick = tick;
        p.anchorAt = p.fixAt = now;
        p.fedTick = tick;
        p.cost = cost;
        p.fixes = 1;
        Log("replay: watching %s (%s, %d riders; %u ticks): found by its riders %.1f s in (no chat to tell it by)", p.name.c_str(),
            p.track.c_str(), static_cast<int>(p.riders.size()), p.last, tick / kTicks);
        return true;
    }
    return false;
}

}  // namespace

bool Now(Position& out)
{
    out = Position{};
    Published& p = ThePublished();
    const std::lock_guard<std::mutex> hold(p.lock);
    if (!p.on)
        return false;
    out.on = true;
    out.length = p.last / kTicks;
    out.at = std::min(p.last, std::max(0.0, p.anchorTick + (Steady() - p.anchorAt) * kTicks * p.rate)) / kTicks;
    out.rate = p.rate;
    out.fixes = p.fixes;
    out.name = p.name;
    return true;
}

void Urgent() { g_urgent = true; }
void HintPlayback(bool playing) { g_hint = playing; }

void NoteLog(const std::string& text, double)
{
    const double now = Steady();
    // Its lines, each "[h:mm:ss.cc] what": when each came, by the log's own times back from the last.
    std::vector<std::pair<double, std::string>> lines;
    size_t from = 0;
    while (from < text.size()) {
        size_t end = text.find('\n', from);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(from, end - from);
        from = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const size_t close = line.find("] ");
        if (line.size() < 4 || line[0] != '[' || close == std::string::npos)
            continue;
        // ("[h:mm:ss.cc]")
        char* after = nullptr;
        const long h = std::strtol(line.c_str() + 1, &after, 10);
        if (!after || *after != ':')
            continue;
        const long m = std::strtol(after + 1, &after, 10);
        if (!after || *after != ':')
            continue;
        const double s = std::strtod(after + 1, &after);
        if (!after || *after != ']')
            continue;
        lines.push_back({ h * 3600.0 + m * 60.0 + s, line.substr(close + 2) });
    }
    if (lines.empty())
        return;
    Inbox& in = TheInbox();
    const std::lock_guard<std::mutex> hold(in.lock);
    const double last = lines.back().first;
    for (const auto& l : lines)
        if (in.lines.size() < 4096)
            in.lines.push_back(Line{ now - std::max(0.0, std::min(30.0, last - l.first)), l.second });
}

void NoteDrawn(const float (*riders)[3], int count, double)
{
    const double now = Steady();
    Inbox& in = TheInbox();
    std::unique_lock<std::mutex> hold(in.lock, std::try_to_lock);
    if (!hold.owns_lock() || now - in.drawnAt < 0.2)
        return;
    in.drawn.clear();
    for (int i = 0; i < count && i < 64; ++i) {
        in.drawn.push_back(riders[i][0]);
        in.drawn.push_back(riders[i][2]);
    }
    in.drawnAt = now;
}

Source StepInner(double now, double world);
Source Step(double now, double world)
{
    const Source out = StepInner(now, world);
    Publish(g_play, world);
    return out;
}

Source StepInner(double now, double world)
{
    Playing& p = g_play;
    std::vector<Line> lines;
    std::vector<float> drawn;
    double drawnAt = -1;
    {
        Inbox& in = TheInbox();
        const std::lock_guard<std::mutex> hold(in.lock);
        lines.swap(in.lines);
        drawn = in.drawn;
        drawnAt = in.drawnAt;
    }
    const bool live = DefaultGrowing(now);
    if (live && p.on) {
        Log("replay: the game is recording again (riding, or watching a race): the standings go by its recording");
        p = Playing{};
    }
    // The log's lines: a track loaded or the game reset - another replay, or back to riding - starts over.
    for (Line& l : lines) {
        if (l.text.rfind("Resetting", 0) == 0 || l.text.rfind("Loading terrain", 0) == 0 || l.text.rfind("Loading track", 0) == 0)
            g_recent.clear();
        else
            g_recent.push_back(Line{ l.at, Plain(l.text) });
    }
    g_recent.erase(std::remove_if(g_recent.begin(), g_recent.end(), [&](const Line& l) { return now - l.at > 90.0; }), g_recent.end());
    if (g_recent.size() > 600)
        g_recent.erase(g_recent.begin(), g_recent.end() - 600);

    // Which replay: the one whose chat has the most of the log's lines, in order (at least two).
    if (!live && !lines.empty() && !g_recent.empty()) {
        Catalogue(now);
        const Demo* best = nullptr;
        int bestCount = 0;
        Chat bestLast{};
        double bestAt = 0;
        for (const auto& entry : g_demos) {
            const Demo& d = entry.second;
            int count = 0;
            size_t j = 0;
            Chat last{};
            double lastAt = 0;
            for (const Line& l : g_recent) {
                for (size_t k = j; k < d.chat.size() && k < j + 400; ++k)
                    if (d.chat[k].text == l.text) {
                        ++count;
                        last = d.chat[k];
                        lastAt = l.at;
                        j = k + 1;
                        break;
                    }
            }
            if (count > bestCount || (count == bestCount && best && d.written > best->written)) {
                best = &d;
                bestCount = count;
                bestLast = last;
                bestAt = lastAt;
            }
        }
        if (best && bestCount >= 2) {
            if (!p.on || p.path != best->path) {
                Playing fresh;
                if (Load(fresh, best->path)) {
                    p = std::move(fresh);
                    p.on = true;
                    p.anchorTick = bestLast.tick;
                    p.anchorAt = bestAt;
                    p.fedTick = Predicted(p, now);
                    Log("replay: watching %s (%s, %d riders; %u ticks): %d of the game's log's lines are its chat - the last at "
                        "%.1f s in",
                        p.name.c_str(), p.track.c_str(), static_cast<int>(p.riders.size()), p.last, bestCount, bestLast.tick / kTicks);
                }
            } else if (p.fixes == 0 || now - p.fixAt > 3.0) {
                // (Its chat says where it is: unless the riders drawn have said lately, more closely.)
                p.anchorTick = bestLast.tick;
                p.anchorAt = bestAt;
            }
        }
    }
    // (None its chat tells, the game known to play one: the newest recordings, by the riders drawn.)
    if (!live && !p.on && g_hint && now - drawnAt < 0.5)
        FindByRiders(p, now, drawn, world);
    if (!p.on || live)
        return Source{};

    // Where it is, from the riders drawn (once a second, while they're fresh): near where it should be by
    // now; else anywhere in it (wound back, skipped) - every few seconds.
    // (Sooner while the replay controls are up - every half second - and at once after a skip or a seek of theirs.)
    const bool urgent = g_urgent.load();
    if (world > 0 && drawn.size() >= 2 && now - drawnAt < 0.5 && now - p.checkedAt >= (urgent ? 0.0 : g_hint ? 0.5 : 1.0)) {
        p.checkedAt = now;
        g_urgent = false;
        const double guess = Predicted(p, now - (now - drawnAt));
        double cost = 1e9;
        double tick = Search(p, guess - 6.0 * kTicks, guess + 6.0 * kTicks, 4.0, drawn, world, cost);
        bool jumped = false;
        if (cost > 6.0 && (urgent || now - p.searchedAt >= 3.0)) {
            p.searchedAt = now;
            double wide = 1e9;
            const std::vector<float> few(drawn.begin(), drawn.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(drawn.size(), 16)));
            const double far = Search(p, 0, p.last, 32.0, few, world, wide, std::max(0.0, guess));
            if (wide < 6.0) {
                tick = Search(p, far - 32.0, far + 32.0, 2.0, drawn, world, cost);
                jumped = true;
                Log("replay: %s found %.1f s in by its riders (it was %.1f s in: skipped or wound back)", p.name.c_str(), tick / kTicks,
                    guess / kTicks);
            }
        }
        if (cost < 6.0) {
            // How fast it plays: from the last fix (paused: 0; as recorded: 1) - not across a skip (it took
            // the jump for a fast replay and ran on ahead), after which it's as recorded till the next.
            if (jumped) {
                p.rate = 1.0;
            } else if (p.fixAt > 0 && drawnAt - p.fixAt > 0.5) {
                const double rate = (tick - p.fixTick) / ((drawnAt - p.fixAt) * kTicks);
                p.rate = std::fabs(rate - 1.0) < 0.15 ? 1.0 : std::min(8.0, std::max(0.0, rate));
            }
            p.fixTick = tick;
            p.fixAt = drawnAt;
            p.anchorTick = tick;
            p.anchorAt = drawnAt;
            p.cost = cost;
            ++p.fixes;
            p.lostSince = -1;
        } else if (p.lostSince < 0) {
            p.lostSince = now;
        } else if (now - p.lostSince > 20.0 && p.fixes > 0) {
            Log("replay: the riders drawn aren't %s's for 20 s: not watching it any more", p.name.c_str());
            p = Playing{};
            return Source{};
        }
    }
    // As far as it has played: handed over as it goes; wound back (5 s and more): from there, over again.
    const double want = Predicted(p, now);
    if (want < p.fedTick - 5.0 * kTicks)
        p.fedTick = want;
    else
        p.fedTick = std::max(p.fedTick, want);
    const auto it = std::upper_bound(p.records.begin(), p.records.end(), p.fedTick, [](double t, const Record& r) { return t < r.tick; });
    Source out;
    out.replay = true;
    out.path = p.path;
    out.limit = it == p.records.begin() ? 0 : std::prev(it)->end;
    return out;
}

bool PositionAt(int slot, double steady, double world, double& x, double& z)
{
    const Playing& p = g_play;
    if (!p.on || slot < 0 || static_cast<size_t>(slot) >= p.riders.size() || world <= 0)
        return false;
    const std::vector<Where>& path = p.riders[static_cast<size_t>(slot)];
    if (!PlaceAt(path, Predicted(p, steady), x, z))
        return false;
    x *= world;
    z *= world;
    return true;
}

bool SpeedNear(double x, double z, double unitsPerMetre, double& vx, double& vz)
{
    Published& p = ThePublished();
    const std::lock_guard<std::mutex> hold(p.lock);
    if (!p.on || Steady() - p.goingAt > 2.5)
        return false;
    double nearest = 1.5 * unitsPerMetre;
    bool found = false;
    for (const Published::Going& g : p.going) {
        const double d = std::sqrt((g.x - x) * (g.x - x) + (g.z - z) * (g.z - z));
        if (d < nearest) {
            nearest = d;
            vx = g.vx;
            vz = g.vz;
            found = true;
        }
    }
    return found;
}

void Report(FILE* out)
{
    const Playing& p = g_play;
    if (!p.on) {
        fprintf(out, "replay: none being watched (%zu replays in the demos folder known)\n", g_demos.size());
        return;
    }
    fprintf(out, "replay: watching %s (%s), %.1f s of %.1f s in, playing at x%.2f; last placed by its riders %d times, "
                 "%.1f units off on average\n",
            p.name.c_str(), p.track.c_str(), p.fedTick / kTicks, p.last / kTicks, p.rate, p.fixes, p.cost);
}

}  // namespace replayfeed
}  // namespace mxcam
