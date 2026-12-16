// replayfeed_test.cpp
//   The saved replay being watched (src/replayfeed.cpp), found and followed, offline:
//     replayfeed_test <personal folder> <the game's log, from watching a replay> <that replay's file name>
//   The log's lines handed over as the game writes them (its chat says which replay); then the riders "drawn"
//   at moments in that replay - straight on, paused, wound back, skipped - taken from the file itself, and
//   where it says the replay is checked against them each time.
//
//   Build: cl /EHsc /std:c++17 tests\replayfeed_test.cpp src\replayfeed.cpp
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "../src/replayfeed.h"

namespace mxcam {
void Log(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    printf("    log: ");
    vprintf(format, args);
    printf("\n");
    va_end(args);
}
namespace paths {
std::wstring g_personal;
const wchar_t* PersonalFolder() { return g_personal.c_str(); }
}  // namespace paths
}  // namespace mxcam

using namespace mxcam;

namespace {
int g_failed = 0;
void Check(bool ok, const char* what)
{
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    g_failed += ok ? 0 : 1;
}
double Steady() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Every rider's places in the replay (by slot, in time), its records' ends and ticks.
struct Where {
    uint32_t tick;
    float    x, z;
};
std::vector<std::vector<Where>> g_riders;
std::vector<std::pair<unsigned long long, uint32_t>> g_records;
uint32_t Word(const unsigned char* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
bool LoadReplay(const std::wstring& path)
{
    std::ifstream in(path, std::ios::binary);
    std::string line;
    if (!std::getline(in, line))
        return false;
    const int riders = std::atoi(line.c_str() + line.find(' ') + 1);
    std::getline(in, line);
    for (int i = 0; i < 4 * riders; ++i)
        std::getline(in, line);
    unsigned long long at = static_cast<unsigned long long>(in.tellg());
    g_riders.assign(static_cast<size_t>(riders), {});
    uint32_t previous = 0;
    unsigned char head[9];
    std::vector<unsigned char> body;
    while (in.read(reinterpret_cast<char*>(head), 9)) {
        const uint32_t length = Word(head) ^ previous;
        if (length > (1u << 20) || head[8] > 63)
            break;
        body.resize(length);
        if (!in.read(reinterpret_cast<char*>(body.data()), length))
            break;
        if (head[8] == 1)
            for (uint32_t k = 0; k + 44 <= length; k += 44) {
                const unsigned slot = body[k];
                const uint32_t t = Word(&body[k + 1]);
                const auto Share = [](const unsigned char* r) { return static_cast<float>((r[0] | r[1] << 8 | r[2] << 16) / 16777216.0); };
                if (slot < g_riders.size() && (g_riders[slot].empty() || t > g_riders[slot].back().tick))
                    g_riders[slot].push_back(Where{ t, Share(&body[k + 5]), Share(&body[k + 11]) });
            }
        at += 9 + length;
        g_records.push_back({ at, Word(head + 4) });
        previous = length;
    }
    return !g_records.empty();
}

// The riders where the replay has them at tick (world units: width w), as if drawn.
std::vector<float> DrawnAt(double tick, double w)
{
    std::vector<float> out;
    for (const auto& path : g_riders) {
        if (path.empty() || path.front().tick > tick || path.back().tick < tick)
            continue;
        size_t i = 0;
        while (i + 1 < path.size() && path[i + 1].tick <= tick)
            ++i;
        out.push_back(path[i].x * static_cast<float>(w));
        out.push_back(0.0f);
        out.push_back(path[i].z * static_cast<float>(w));
    }
    return out;
}

// The tick the replay's records were handed over to, from a byte limit.
double TickOf(unsigned long long limit)
{
    double tick = 0;
    for (const auto& r : g_records)
        if (r.first <= limit)
            tick = r.second;
    return tick;
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc < 4) {
        printf("usage: replayfeed_test <personal folder> <game log> <replay file name>\n");
        return 2;
    }
    paths::g_personal = std::filesystem::path(argv[1]).wstring() + L"\\";
    const std::wstring replay = paths::g_personal + L"demos\\" + std::filesystem::path(argv[3]).wstring();
    if (!LoadReplay(replay)) {
        printf("couldn't read the replay\n");
        return 2;
    }
    const double world = 593.4;  // (the track's width: Denver's, as the game had it)
    // The game's log: from the replay's track loading on, a few lines at a time as the game writes them.
    std::ifstream logFile(argv[2], std::ios::binary);
    std::stringstream all;
    all << logFile.rdbuf();
    std::string log = all.str();
    const size_t start = log.rfind("Loading track");
    log = log.substr(start == std::string::npos ? 0 : log.rfind('\n', start) + 1);
    replayfeed::Source source;
    size_t from = 0;
    int chunks = 0;
    while (from < log.size() && chunks < 400) {
        size_t end = from;
        for (int n = 0; n < 6 && end < log.size(); ++n) {
            const size_t nl = log.find('\n', end);
            end = nl == std::string::npos ? log.size() : nl + 1;
        }
        replayfeed::NoteLog(log.substr(from, end - from), 0.0);
        source = replayfeed::Step(Steady(), world);
        from = end;
        ++chunks;
    }
    const std::wstring found = source.path;
    Check(source.replay && found == replay, "the replay watched found among the demos folder's by its chat in the game's log");
    if (!source.replay)
        return 1;

    // The riders drawn, now at moments of it: on as recorded; paused; wound back; skipped ahead.
    const auto Show = [&](double tick, double seconds) {
        const double until = Steady() + seconds;
        while (Steady() < until) {
            const std::vector<float> drawn = DrawnAt(tick, world);
            replayfeed::NoteDrawn(reinterpret_cast<const float(*)[3]>(drawn.data()), static_cast<int>(drawn.size() / 3), 0.0);
            source = replayfeed::Step(Steady(), world);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return TickOf(source.limit);
    };
    // (Played on: the riders drawn move as recorded, 4 s from 300 s in.)
    double t0 = 300.0 * 128.0;
    double fed = 0;
    {
        const double began = Steady();
        while (Steady() - began < 4.0) {
            const double tick = t0 + (Steady() - began) * 128.0;
            const std::vector<float> drawn = DrawnAt(tick, world);
            replayfeed::NoteDrawn(reinterpret_cast<const float(*)[3]>(drawn.data()), static_cast<int>(drawn.size() / 3), 0.0);
            source = replayfeed::Step(Steady(), world);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        fed = TickOf(source.limit);
        printf("    played on from 300 s: handed over to %.1f s (the riders drawn at %.1f s)\n", fed / 128.0, (t0 + 4.0 * 128.0) / 128.0);
    }
    Check(std::fabs(fed - (t0 + 4.0 * 128.0)) < 1.5 * 128.0, "found where the riders drawn are, and followed as it plays");
    fed = Show(t0 + 4.0 * 128.0, 4.0);
    printf("    paused 4 s at 304 s: handed over to %.1f s\n", fed / 128.0);
    Check(std::fabs(fed - (t0 + 4.0 * 128.0)) < 2.0 * 128.0, "paused: it stays (no more than a little over)");
    {  // How fast each goes there, though nothing moves (panning blur).
        const double at = t0 + 4.0 * 128.0;
        const std::vector<float> now = DrawnAt(at, world), before = DrawnAt(at - 12.8, world), after = DrawnAt(at + 12.8, world);
        int asked = 0, right = 0;
        double fastest = 0;
        for (size_t i = 0; now.size() == before.size() && now.size() == after.size() && i + 2 < now.size(); i += 3) {
            const double wx = (after[i] - before[i]) / 0.2, wz = (after[i + 2] - before[i + 2]) / 0.2;
            double vx = 0, vz = 0;
            ++asked;
            fastest = std::fmax(fastest, std::hypot(wx, wz));
            right += replayfeed::SpeedNear(now[i], now[i + 2], 3.2808, vx, vz) && std::hypot(vx - wx, vz - wz) < 8.0 ? 1 : 0;
        }
        printf("    paused: %d of %d riders' speeds told (the fastest %.1f ft/s)\n", right, asked, fastest);
        Check(asked > 0 && fastest > 10.0 && right * 10 >= asked * 8, "paused: how fast they go there is known from the recording");
    }
    fed = Show(120.0 * 128.0, 5.0);
    printf("    wound back to 120 s: handed over to %.1f s\n", fed / 128.0);
    Check(std::fabs(fed - 120.0 * 128.0) < 2.0 * 128.0, "wound back: handed over from there again");
    fed = Show(900.0 * 128.0, 5.0);
    printf("    skipped to 900 s: handed over to %.1f s\n", fed / 128.0);
    Check(std::fabs(fed - 900.0 * 128.0) < 2.0 * 128.0, "skipped ahead: found there");
    printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}
