// replayui.cpp - see replayui.h.
//
//   Nothing here is the game's but what it's given as a keyboard would give it: its playback keys (its
//   settings say which: pause, step, rewind, skip), Tab (its view change), and commands typed into its
//   console - several in one go (it stays open after Enter), "/fov" last: it always answers ("Usage: fov
//   <degrees>"), so the console is known to have taken them all before Esc closes it. Esc only after an
//   answer: with none the console may never have opened, and Esc in a replay may leave it.
//     Where the replay is comes from replayfeed.h (its riders placed in the recording). A tap of the skip or
//   rewind key goes however far the game takes it: learnt from where the replay is placed after each - a
//   seek presses as many as the distance takes, one a frame, then looks again (a few rounds). Slow motion:
//   the game paused, then its step key tapped along - how far one step goes learnt the same way.
#include "replayui.h"

#ifdef _WIN32
#include <windows.h>
#include <share.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>

#include "config.h"
#include "gamelog.h"
#include "gamertags.h"
#include "log.h"
#include "paths.h"
#include "replay.h"
#include "replayfeed.h"
#include "setups.h"

namespace mxcam {
namespace replayui {
namespace {

constexpr double kTicks = 128.0;  // the game's ticks a second (its recordings')

void*  g_window = nullptr;
double g_now = 0, g_lastNow = 0;
bool   g_active = false;
double g_activeSince = -1, g_activeUntil = -1;
bool   g_shown = true;
bool   g_looking = false;  // (a replay looked for: Looking)
int    g_activeResets = 0;  // (the game's resets when they came up: another, and they go)

// ---- Playback ----
setups::GameKey g_pauseKey, g_stepKey, g_rewindKey, g_skipKey, g_prevKey, g_nextKey, g_consoleKey;
bool   g_pauseOk = false, g_stepOk = false, g_rewindOk = false, g_skipOk = false, g_prevOk = false, g_nextOk = false;
double g_keysReadAt = -1e9;

bool   g_userPaused = false;  // the bar's pause (what's wanted)
bool   g_gamePaused = false;  // the game's, as far as is known (its pause key's presses counted)
double g_speed = 1.0;
double g_lastPauseTap = -1e9;
double g_quietUntil = -1e9;  // (after a press of the mod's: where the replay is isn't trusted to tell how it plays)
int    g_wrongPaused = 0, g_wrongPlaying = 0, g_pauseFails = 0;

// Slow motion's steps.
double g_owed = 0;
double g_ticksPerStep = 1.0;
int    g_tapsSinceFix = 0;
bool   g_multiTap = false;  // (more than one step tap in a frame since the last fix: not learnt from)
int    g_stepStuck = 0;
bool   g_fast = false;      // (the forward button or key held: 4x, stepped)
double g_display = -1;      // (the time shown: eased, not jumping at each placing)
// Faster than recorded: skip taps, spaced.
double g_skipOwed = 0;

int    g_hold = 0;
double g_holdSince = 0, g_holdRepeat = 0;

// Where the replay was at the last fix of the feed's, and when one came.
int    g_lastFixes = -1;
int    g_seenFixes = -1;
double g_fixSeenAt = -1e9;
double g_fixAt = 0;

// A seek.
bool   g_seeking = false;
double g_seekTarget = 0;
int    g_seekRound = 0, g_seekDir = 0, g_seekTapsLeft = 0, g_seekTaps = 0, g_seekStuck = 0;
int    g_seekSteps = 0, g_seekStepsLeft = 0;  // (a round of steps: how many, how many still to tap)
bool   g_stepBroken = false;                  // (the step key found not to move it: seeks without it)
double g_seekFrom = 0, g_seekLastTap = 0, g_seekUrgedAt = -1;
int    g_seekWaitFixes = -1;
double g_jump[2] = { 1.1, 1.0 };  // (the user's game: about a second a press either way)  // seconds one tap goes: [0] rewind, [1] skip (learnt)

// ---- The camera ----
Camera              g_camera = Camera::Game;
std::vector<double> g_keyTimes;
bool                g_keycam = false;
double              g_fov = 85.0;
double              g_fovSent = -1;
bool                g_fovRead = false;

// ---- Green screen ----
bool g_green = false;

// ---- Status ----
std::string g_status;
double      g_statusAt = -1e9;

void Say(const std::string& text)
{
    g_status = text;
    g_statusAt = g_now;
}

std::string Upper(std::string text)
{
    for (char& c : text)
        c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
    return text;
}

// ---- The console ----
// A batch of commands, typed in one go; done when the game answers the last ("/fov": its usage) - or not in
// a few seconds.
struct Batch {
    std::vector<std::string> lines;
    std::string              what;  // for the log
    bool                     lists = false;  // has a /listkeys: the keyframes' times read from its answer
    int                      tag = 0;        // (its answer noted: g_answeredTag)
};
int       g_answeredTag = 0;    // the last batch answered (its tag), and on which of Frame's frames
long long g_answeredFrame = 0;
std::deque<Batch> g_queue;
enum class Step { Idle, Console, Type, Wait };
Step        g_step = Step::Idle;
Batch       g_batch;
size_t      g_line = 0;
bool        g_typed = false;  // (this line typed; Enter next)
long long   g_frame = 0, g_stepFrame = 0;
double      g_stepAt = 0;
long long   g_logFrom = -1;
bool        g_userConsole = false;  // the console opened by hand (its key pressed on the keyboard)
double      g_userConsoleAt = -1e9;

std::wstring LogPath() { return std::wstring(paths::PersonalFolder()) + L"lastlog.txt"; }

long long LogSize()
{
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!GetFileAttributesExW(LogPath().c_str(), GetFileExInfoStandard, &info))
        return -1;
    return static_cast<long long>(info.nFileSizeHigh) << 32 | info.nFileSizeLow;
#else
    return -1;
#endif
}

// The game's log's lines since from, its times left off.
std::vector<std::string> LogLinesSince(long long from)
{
    std::vector<std::string> lines;
#ifdef _WIN32
    FILE* f = _wfsopen(LogPath().c_str(), L"rb", _SH_DENYNO);
    if (!f)
        return lines;
    if (from > 0)
        fseek(f, static_cast<long>(from), SEEK_SET);
    std::string text;
    char buffer[4096];
    size_t got;
    while ((got = fread(buffer, 1, sizeof buffer, f)) > 0 && text.size() < 65536)
        text.append(buffer, got);
    fclose(f);
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        if (!line.empty() && line[0] == '[') {
            const size_t close = line.find("] ");
            if (close != std::string::npos)
                line.erase(0, close + 2);
        }
        if (!line.empty())
            lines.push_back(line);
    }
#else
    (void)from;
#endif
    return lines;
}

void Queue(std::vector<std::string> lines, const char* what, int tag = 0)
{
    if (!Active() || lines.empty())
        return;
    if (g_queue.size() >= 6) {
        Say("WAIT A MOMENT: THE GAME'S CONSOLE IS STILL BUSY");
        return;
    }
    Batch b;
    for (const std::string& l : lines)
        if (l == "/listkeys")
            b.lists = true;
    b.lines = std::move(lines);
    b.lines.push_back("/fov");  // (answers always: the batch's end)
    b.what = what;
    b.tag = tag;
    g_queue.push_back(std::move(b));
}

// What the game answered: its keyframes' times (if listed), and what it said for the bar.
void Answered(const std::vector<std::string>& lines)
{
    if (g_batch.lists)
        g_keyTimes.clear();
    std::string said;
    for (const std::string& line : lines) {
        const std::string upper = Upper(line);
        if (upper.rfind("USAGE: FOV", 0) == 0)
            continue;
        const size_t t = line.find("time = ");
        if (line.rfind("pos = ", 0) == 0 && t != std::string::npos) {
            if (g_batch.lists)
                g_keyTimes.push_back(std::atof(line.c_str() + t + 7));
            continue;
        }
        if (upper.find("KEYCAM") != std::string::npos) {
            g_keycam = upper.find("OFF") == std::string::npos;
            if (g_keycam)
                g_camera = Camera::Keyframes;
            else if (g_camera == Camera::Keyframes)
                g_camera = Camera::Free;
        }
        if (upper.find("KEYFRAME") != std::string::npos || upper.find("CAMERA") != std::string::npos ||
            upper.find("KEYCAM") != std::string::npos || upper.find("FOV SET") != std::string::npos ||
            upper.find("UNKNOWN") != std::string::npos || upper.find("ERROR") != std::string::npos ||
            upper.find("USAGE") != std::string::npos || upper.find("CAN'T") != std::string::npos)
            said = upper;
    }
    std::sort(g_keyTimes.begin(), g_keyTimes.end());
    if (g_batch.lists && said.empty())
        said = g_keyTimes.empty() ? "NO KEYFRAMES" : std::to_string(g_keyTimes.size()) + (g_keyTimes.size() == 1 ? " KEYFRAME" : " KEYFRAMES");
    if (!said.empty())
        Say(said);
}

void StepConsole(double now)
{
    ++g_frame;
    if (!g_window)
        return;
    const bool nextFrame = g_frame > g_stepFrame;
    const auto Took = [&]() { g_stepAt = now; g_stepFrame = g_frame; };
    switch (g_step) {
    case Step::Idle:
        // (Not while setups.h types its own, nor while the user has the console open, nor a key held.)
        if (g_queue.empty() || setups::Busy() || g_userConsole || g_hold != 0 || (g_seeking && g_seekTapsLeft > 0))
            return;
        g_batch = std::move(g_queue.front());
        g_queue.pop_front();
        g_line = 0;
        g_typed = false;
        g_logFrom = LogSize();
        g_consoleKey = setups::ConsoleGameKey();
        setups::PostKey(g_window, g_consoleKey, 0);
        g_step = Step::Console;
        Took();
        Log("replayui: typing %s into the game's console (%zu commands)", g_batch.what.c_str(), g_batch.lines.size());
        break;
    case Step::Console:
    case Step::Type:
        // A line a frame, its Enter the next.
        if (!nextFrame)
            return;
        if (g_line < g_batch.lines.size()) {
            if (!g_typed) {
                setups::PostText(g_window, g_batch.lines[g_line]);
                g_typed = true;
            } else {
                setups::GameKey enter;
                enter.vk = 0x0D;  // VK_RETURN
                setups::PostKey(g_window, enter, 0);
                g_typed = false;
                ++g_line;
            }
            g_step = Step::Type;
            Took();
            if (g_line >= g_batch.lines.size())
                g_step = Step::Wait;
        }
        break;
    case Step::Wait: {
        const std::vector<std::string> lines = LogLinesSince(g_logFrom);
        bool answered = false;
        for (const std::string& l : lines)
            if (Upper(l).rfind("USAGE: FOV", 0) == 0)
                answered = true;
        if (answered) {
            Answered(lines);
            g_answeredTag = g_batch.tag;
            g_answeredFrame = g_frame;
            setups::GameKey esc;
            esc.vk = 0x1B;  // VK_ESCAPE
            setups::PostKey(g_window, esc, 0);
            g_step = Step::Idle;
            Took();
        } else if (now - g_stepAt > 4.0) {
            Say("NO ANSWER FROM THE GAME'S CONSOLE");
            Log("replayui: no answer in the game's log for %s", g_batch.what.c_str());
            g_queue.clear();
            g_step = Step::Idle;
        }
        break;
    }
    }
}

bool CanPress() { return g_window && g_step == Step::Idle && !g_userConsole; }

void ReadKeys(double now)
{
    if (now - g_keysReadAt < 5.0)
        return;
    g_keysReadAt = now;
    g_pauseOk = setups::ReadGameKey("pause_key", g_pauseKey);
    g_stepOk = setups::ReadGameKey("step_key", g_stepKey);
    g_rewindOk = setups::ReadGameKey("rewind_key", g_rewindKey);
    g_skipOk = setups::ReadGameKey("skip_key", g_skipKey);
    g_prevOk = setups::ReadGameKey("prev_key", g_prevKey);
    g_nextOk = setups::ReadGameKey("next_key", g_nextKey);
    if (!g_fovRead) {
        g_fovRead = true;
#ifdef _WIN32
        const std::wstring path = std::wstring(paths::PersonalFolder()) + L"config";
        if (FILE* f = _wfsopen(path.c_str(), L"rb", _SH_DENYNO)) {
            char line[256];
            while (fgets(line, sizeof line, f))
                if (strncmp(line, "fov=", 4) == 0) {
                    const double v = std::atof(line + 4);
                    if (v >= 20 && v <= 160)
                        g_fov = v;
                }
            fclose(f);
        }
#endif
    }
}

void Tap(const setups::GameKey& key)
{
    setups::PostKey(g_window, key, 0);
}

// ---- The free look ----
// The game's free camera turned with the mouse (the right button held): the mod turns the view itself each frame
// (replay::FreeLook - smooth), then, once it's been still a moment, gives the game the same aim (/camangle) so its
// camera - and its keyframes - have it. How the game takes /camangle's numbers (degrees or radians, which way, from
// where) is learnt the first time: three aims tried (the view held where it is meanwhile: none of it seen).
constexpr double kPi = 3.14159265358979323846;
bool   g_look = false;
double g_lookYaw = 0, g_lookPitch = 0;   // wanted (radians: heading, elevation)
double g_viewYaw = 0, g_viewPitch = 0;   // shown (eased toward it)
double g_lookMovedAt = -1e9, g_calAt = 0;
bool   g_lookSent = false, g_lookAdd = false, g_lookTold = false;
int    g_cal = 0;                        // 0 not learnt, 1-3 its tries going, 4 learnt, -1 /camangle didn't turn it
double g_calH0 = 0, g_calE0 = 0;         // the aim of /camangle 0 0
double g_yawPer = 0, g_pitchPer = 0;     // radians a /camangle unit (signed)
enum { kTagCal1 = 101, kTagCal2, kTagCal3, kTagAim };

double Wrap(double a)
{
    while (a > kPi)
        a -= 2 * kPi;
    while (a < -kPi)
        a += 2 * kPi;
    return a;
}

std::string AimLine(double yaw, double pitch)
{
    char line[64];
    snprintf(line, sizeof line, "/camangle %.4f %.4f", Wrap(yaw - g_calH0) / g_yawPer, (pitch - g_calE0) / g_pitchPer);
    return line;
}

void CalFailed(const char* why)
{
    g_cal = -1;
    Say("COULDN'T AIM THE GAME'S CAMERA - KEYFRAMES KEEP ITS OWN AIM");
    Log("replayui: the free look can't give the game its aim: %s", why);
}

void StepLook(double now, double dt)
{
    if (g_look && g_camera != Camera::Free)
        g_look = false;
    if (!g_look) {
        if (g_lookAdd) {  // (a keyframe waiting on an aim that's gone)
            g_lookAdd = false;
            Queue({ "/addkey", "/listkeys" }, "a keyframe");
        }
        return;
    }
    const double k = 1.0 - std::exp(-dt / 0.09);  // (eased: a camera operator's hand, not the mouse's)
    g_viewYaw = Wrap(g_viewYaw + Wrap(g_lookYaw - g_viewYaw) * k);
    g_viewPitch += (g_lookPitch - g_viewPitch) * k;
    const bool settled = std::fabs(Wrap(g_lookYaw - g_viewYaw)) < 0.002 && std::fabs(g_lookPitch - g_viewPitch) < 0.002;
    const bool still = settled && now - g_lookMovedAt > 0.4;
    double h = 0, e = 0;
    // Learning /camangle.
    if (g_cal >= 1 && g_cal <= 3) {
        const int want = kTagCal1 + g_cal - 1;
        if (g_answeredTag == want && g_frame - g_answeredFrame >= 3 && replay::GameCameraAngles(h, e)) {
            g_answeredTag = 0;
            g_calAt = now;
            if (g_cal == 1) {
                g_calH0 = h;
                g_calE0 = e;
                g_cal = 2;
                Queue({ "/camangle 0.5 0" }, "a try of the camera's aim", kTagCal2);
            } else if (g_cal == 2) {
                const double dh = Wrap(h - g_calH0);
                if (std::fabs(dh) < 0.0005) {
                    CalFailed("/camangle didn't turn it");
                    return;
                }
                g_yawPer = (dh > 0 ? 1.0 : -1.0) * (std::fabs(dh) > 5.0 * kPi / 180.0 ? 1.0 : kPi / 180.0);
                g_cal = 3;
                Queue({ "/camangle 0 0.3" }, "a try of the camera's aim", kTagCal3);
            } else {
                const double de = e - g_calE0;
                if (std::fabs(de) < 0.0003) {
                    CalFailed("/camangle didn't tilt it");
                    return;
                }
                g_pitchPer = (de > 0 ? 1.0 : -1.0) * (std::fabs(de) > 4.0 * kPi / 180.0 ? 1.0 : kPi / 180.0);
                g_cal = 4;
                Log("replayui: the game's /camangle learnt: heading %.1f deg and elevation %.1f deg at 0 0; %s a unit (%s turns %s), "
                    "%s a unit (%s tilts %s)",
                    g_calH0 * 180 / kPi, g_calE0 * 180 / kPi, std::fabs(g_yawPer) > 0.5 ? "radians" : "degrees", "+",
                    g_yawPer > 0 ? "left" : "right", std::fabs(g_pitchPer) > 0.5 ? "radians" : "degrees", "+", g_pitchPer > 0 ? "up" : "down");
            }
        } else if (now - g_calAt > 6.0) {
            CalFailed("no answer");
        }
        return;
    }
    if (g_cal == 0 && (g_lookAdd || still) && !ConsoleBusy()) {
        g_cal = 1;
        g_calAt = now;
        Queue({ "/camangle 0 0" }, "a try of the camera's aim", kTagCal1);
        return;
    }
    if (g_cal == -1) {
        if (g_lookAdd) {
            g_lookAdd = false;
            Queue({ "/addkey", "/listkeys" }, "a keyframe");
        }
        return;
    }
    // The aim given the game once still (and before a keyframe: with it).
    if (g_cal == 4 && !g_lookSent && (g_lookAdd || still)) {
        std::vector<std::string> lines{ AimLine(g_lookYaw, g_lookPitch) };
        if (g_lookAdd) {
            lines.push_back("/addkey");
            lines.push_back("/listkeys");
            g_lookAdd = false;
        }
        Queue(lines, "the free camera's aim", kTagAim);
        g_lookSent = true;
        g_lookTold = false;
        return;
    }
    // The game took it: its own camera shows it now - the mod's turn let go.
    if (g_lookSent && g_answeredTag == kTagAim && g_frame - g_answeredFrame >= 3 && still && replay::GameCameraAngles(h, e)) {
        const double off = std::max(std::fabs(Wrap(h - g_lookYaw)), std::fabs(e - g_lookPitch));
        if (off < 0.004) {
            g_look = false;
            g_answeredTag = 0;
        } else if (!g_lookTold) {
            g_lookTold = true;
            Log("replayui: the game's camera is %.2f deg off the aim given it: the view stays turned by the mod", off * 180 / kPi);
        }
    }
}

void EndSeek(const replayfeed::Position& pos, const char* how)
{
    g_seeking = false;
    Log("replayui: seek to %.1f s %s: at %.1f s after %d round(s) (a rewind tap goes %.1f s, a skip %.1f s, a step %.2f ticks%s)",
        g_seekTarget, how, pos.at, g_seekRound, g_jump[0], g_jump[1], g_ticksPerStep, g_stepBroken ? ", steps not used" : "");
}

// A round of a seek: the game's skip or rewind key pressed as many times as the distance takes (short of it going
// on: the rest stepped); near enough on, its step key - paused - as many times as that takes (exact, where its
// skip and rewind jump several seconds a press); near enough back, one rewind past it and stepped on from there.
void StartSeekRound(const replayfeed::Position& pos)
{
    const double delta = g_seekTarget - pos.at;
    const int dir = delta < 0 ? 0 : 1;
    const bool canStep = g_stepOk && g_pauseOk && !g_stepBroken;
    const double close = canStep ? 0.3 : std::max(1.0, 0.6 * g_jump[dir]);
    if (std::fabs(delta) <= close) {
        EndSeek(pos, "done");
        return;
    }
    if (g_seekRound >= 10) {
        EndSeek(pos, "given up (10 rounds)");
        return;
    }
    ++g_seekRound;
    g_seekDir = dir;
    g_seekFrom = pos.at;
    g_seekWaitFixes = -1;
    g_seekUrgedAt = -1;
    g_seekTaps = g_seekTapsLeft = 0;
    g_seekSteps = g_seekStepsLeft = 0;
    if (canStep && dir == 1 && (delta < 12.0 && delta < std::max(1.5, 0.9 * g_jump[1]))) {
        g_seekSteps = g_seekStepsLeft = std::max(1, std::min(3000, static_cast<int>(std::lround(delta * kTicks / g_ticksPerStep))));
        return;
    }
    if ((dir == 0 && !g_rewindOk) || (dir == 1 && !g_skipOk)) {
        g_seeking = false;
        Say(dir == 0 ? "THE GAME'S REWIND KEY ISN'T A KEYBOARD KEY" : "THE GAME'S SKIP KEY ISN'T A KEYBOARD KEY");
        return;
    }
    const double presses = std::fabs(delta) / g_jump[dir];
    // (Stepping to finish: back past it, on short of it.)
    const int n = canStep ? (dir == 0 ? static_cast<int>(std::ceil(presses)) : static_cast<int>(std::floor(presses))) : static_cast<int>(std::lround(presses));
    g_seekTaps = g_seekTapsLeft = std::max(1, std::min(40, n));
}

void StepSeek(double now, const replayfeed::Position& pos)
{
    if (!g_seeking)
        return;
    if (g_seekStepsLeft > 0) {
        if (!CanPress())
            return;
        if (!g_gamePaused) {  // (steps go only paused)
            if (now - g_lastPauseTap > 0.3) {
                Log("replayui: the game's pause key pressed: pausing for a seek's last steps");
                Tap(g_pauseKey);
                g_gamePaused = true;
                g_lastPauseTap = now;
            }
            return;
        }
        if (now - g_lastPauseTap < 0.05)
            return;
        const int n = std::min(16, g_seekStepsLeft);
        for (int i = 0; i < n; ++i)
            Tap(g_stepKey);
        g_seekStepsLeft -= n;
        g_seekLastTap = now;
        g_quietUntil = now + 1.5;
        return;
    }
    if (g_seekTapsLeft > 0) {
        if (!CanPress())
            return;
        Tap(g_seekDir == 0 ? g_rewindKey : g_skipKey);
        --g_seekTapsLeft;
        g_seekLastTap = now;
        g_quietUntil = now + 1.5;
        return;
    }
    // The presses taken in: the riders drawn there looked for at once (a moment on: drawn there by then).
    if (g_seekUrgedAt < 0) {
        if (now - g_seekLastTap < 0.25)
            return;
        replayfeed::Urgent();
        g_seekUrgedAt = now;
        g_seekWaitFixes = pos.fixes;
        return;
    }
    const bool placed = pos.on && pos.fixes > g_seekWaitFixes;
    if (!placed && now - g_seekUrgedAt < 2.0)
        return;
    if (!placed) {  // (never placed again: the riders out of sight - it's as good as it gets)
        EndSeek(pos, "unplaced (no rider in view)");
        return;
    }
    const double moved = pos.at - g_seekFrom;
    if (g_seekSteps > 0) {
        // How far a step went (many taken: a good measure).
        const double est = moved * kTicks / g_seekSteps;
        if (est > 0.02 && est < 64.0) {
            // (A step is a tick in the user's game; a seek's measure, over a keycam toggle or a frame's
            // collapse, once said 0.18 - kept near.)
            g_ticksPerStep = std::min(2.0, std::max(0.5, 0.5 * g_ticksPerStep + 0.5 * est));
            g_seekStuck = 0;
        } else if (moved < 0.05 && ++g_seekStuck >= 2) {
            g_stepBroken = true;  // (the step key doesn't move it: seeks by skip and rewind alone)
            g_seekStuck = 0;
            Log("replayui: %d step taps didn't move the replay: seeks by the skip and rewind keys alone", g_seekSteps);
        }
    } else if ((g_seekDir == 1 && moved > 0.3) || (g_seekDir == 0 && moved < -0.3)) {
        // How far a press went.
        g_jump[g_seekDir] = std::min(120.0, std::max(0.2, std::fabs(moved) / g_seekTaps));
        g_seekStuck = 0;
    } else if (++g_seekStuck >= 2) {
        g_seeking = false;
        Say("THE REPLAY DIDN'T MOVE - THE GAME MAY NOT TAKE ITS REWIND / SKIP KEYS FROM THE MOD");
        Log("replayui: a seek's taps didn't move the replay (%.1f s -> %.1f s)", g_seekFrom, pos.at);
        return;
    }
    StartSeekRound(pos);
}
void OnFix(const replayfeed::Position& pos)
{
    // Slow motion: how far a step goes.
    if (g_gamePaused && g_tapsSinceFix >= 6 && g_now > g_quietUntil) {
        const double est = (pos.at - g_fixAt) * kTicks / g_tapsSinceFix;
        static int told = 0;
        if (told < 12) {
            ++told;
            Log("replayui: %d step taps (%s a frame) moved the replay %.2f s: %.2f ticks a step", g_tapsSinceFix,
                g_multiTap ? "several" : "one", pos.at - g_fixAt, est);
        }
        if (est > 0.05 && est < 64.0 && !g_multiTap)
            g_ticksPerStep = std::min(2.0, std::max(0.5, 0.5 * g_ticksPerStep + 0.5 * est));
        if (est < 0.05 && ++g_stepStuck >= 3 && g_speed != 1.0) {
            Say("THE REPLAY ISN'T MOVING WITH THE GAME'S STEP KEY - SLOW MOTION AND FAST FORWARD NEED IT");
            Log("replayui: the step key's taps don't move the replay");
            g_stepStuck = 0;
        } else if (est >= 0.05) {
            g_stepStuck = 0;
        }
    }
    g_tapsSinceFix = 0;
    g_multiTap = false;
    g_fixAt = pos.at;
    if (g_now < g_quietUntil || g_seeking || g_hold != 0 || pos.fixes < 2)
        return;
    // The game's pause as it really is.
    if (g_gamePaused && pos.rate > std::max(0.6, g_speed + 0.35)) {
        if (++g_wrongPaused >= 2) {
            g_wrongPaused = 0;
            g_gamePaused = false;
            if (++g_pauseFails >= 3) {
                g_userPaused = false;
                g_speed = 1.0;
                Say("THE GAME ISN'T TAKING ITS PAUSE KEY FROM THE MOD");
                Log("replayui: the replay plays on though its pause key was pressed (3 times): pause and slow motion stand down");
            }
        }
    } else {
        g_wrongPaused = 0;
    }
    // (Never "paused" from the riders standing still: a rider in the start gate or down after a crash stands
    // still too - the button showed paused while it played. Only the pause key's presses count.)
    if (g_gamePaused && pos.rate < 0.6)
        g_pauseFails = 0;
}

void Reset()
{
    g_hold = 0;
    g_fast = false;
    g_look = g_lookAdd = false;
    g_display = -1;
    g_seeking = false;
    g_userPaused = g_gamePaused = false;
    g_speed = 1.0;
    g_owed = g_skipOwed = 0;
    g_camera = Camera::Game;
    g_keycam = false;
    g_keyTimes.clear();
    g_queue.clear();
    g_lastFixes = -1;
    g_pauseFails = 0;
}

// (Below: the window procedure's key downs, taken in.)
std::mutex            g_keyLock;
std::vector<unsigned> g_keyDowns;
}  // namespace

void HandleKeyDown(unsigned vk);

// (For tests: MXCAM_TEST_REPLAY_BAR - the controls up as if a replay played, 1:23.4 into 5:40, three keyframes;
// MXCAM_TEST_REPLAY_GREEN - green screen on.)
bool TestBar()
{
#ifdef _WIN32
    static const bool test = GetEnvironmentVariableA("MXCAM_TEST_REPLAY_BAR", nullptr, 0) > 0;
    return test;
#else
    return false;
#endif
}

bool Active()
{
#ifdef _WIN32
    return g_active || TestBar();
#else
    return false;
#endif
}

void Frame(void* window, double now)
{
#ifdef _WIN32
    g_window = window;
    g_now = now;
    const double dt = std::min(0.1, std::max(0.0, now - g_lastNow));
    g_lastNow = now;
    const Config& cfg = GetConfig();
    // The game plays a replay: its playback latched (replay.cpp) - or a saved replay the feed knows (by its chat or
    // its riders), while its riders keep placing it in the file (riding again, they don't) and the game isn't
    // recording. (Once up, the same keeps it up: a rewind of the game's can reset its playback's latch, and in
    // the free camera the replay camera it's latched by isn't seen again.)
    replayfeed::Position placed;
    const bool fed = replayfeed::Now(placed);
    if (fed && placed.fixes != g_seenFixes) {
        g_seenFixes = placed.fixes;
        g_fixSeenAt = now;
    }
    // Up: its playback latched, or the feed placing a saved replay by its riders lately. Then kept up till the game
    // records again, a track loads or the game resets (gamelog), or the feed lets the replay go (its riders not the
    // ones drawn for 20 s) - not only while its riders are seen: in the free camera, with no rider in view, the
    // controls went after a few seconds (the user's test).
    const bool fresh = gamertags::WatchingSavedReplay() && fed && now - g_fixSeenAt < 5.0 && !gamelog::RecordingGrows();
    const bool kept = g_active && fed && !gamelog::RecordingGrows() && gamelog::ResetCount() == g_activeResets;
    const bool playing = cfg.replayControls && (replay::PlayingDemo() || fresh || kept);
    // (A moment's grace: a rewind of the game's resets its playback's latch for a frame or two.)
    if (playing) {
        if (g_activeSince < 0)
            g_activeSince = now;
        if (now - g_activeSince > 1.0)
            g_activeUntil = now + 2.0;
    } else {
        g_activeSince = -1;
    }
    const bool active = playing || now < g_activeUntil;
    if (active != g_active) {
        Log("replayui: the replay controls %s", active ? "are up (a replay is playing)" : "stand down (no replay)");
        if (!active) {
            g_active = false;
            Reset();
        }
        g_active = active;
        g_activeResets = gamelog::ResetCount();
    }
    if (replay::PlayingDemo())
        g_activeResets = gamelog::ResetCount();  // (a reset the latch itself came after)
    // Looking for one: the game's replay camera up (or its playback latched) and the game not recording - the
    // feed then tries the newest recordings by the riders drawn. (The latch alone missed a replay whose camera
    // came more than 20 s after the track loaded, and the feed only looked once the controls were up: neither
    // ever came.)
    g_looking = cfg.replayControls && (active || ((replay::PlayingDemo() || replay::Current() != replay::Mode::Off) && !gamelog::RecordingGrows()));
    replayfeed::HintPlayback(g_looking);
    // (The window procedure's key downs: taken in always - only heeded in a replay.)
    {
        std::vector<unsigned> downs;
        {
            const std::lock_guard<std::mutex> hold(g_keyLock);
            downs.swap(g_keyDowns);
        }
        for (unsigned vk : downs)
            HandleKeyDown(vk);
    }
    if (!active)
        return;
    ReadKeys(now);
    if (g_userConsole && now - g_userConsoleAt > 60.0)
        g_userConsole = false;
    StepConsole(now);
    StepLook(now, dt);

    replayfeed::Position pos;
    replayfeed::Now(pos);
    if (pos.on && pos.fixes != g_lastFixes) {
        if (g_lastFixes >= 0)
            OnFix(pos);
        else
            g_fixAt = pos.at;
        g_lastFixes = pos.fixes;
    }
    StepSeek(now, pos);

    // Rewind held: the game's rewind key pressed again every quarter second (its own key held down went back
    // in bursts, too fast to follow).
    if (g_hold < 0 && CanPress() && now - g_holdRepeat >= 0.25) {
        Tap(g_rewindKey);
        g_holdRepeat = now;
        g_quietUntil = now + 1.5;
        replayfeed::Urgent();
    }

    // The time shown: on as it plays (as the mod has it playing), eased to where the feed places it - a jump of
    // more than a couple of seconds taken at once.
    {
        const double rate = g_seeking || g_hold < 0 ? 0.0 : g_userPaused && !g_fast ? 0.0 : g_fast ? 4.0 : g_speed;
        if (pos.on) {
            if (g_display < 0 || std::fabs(pos.at - g_display) > 2.5)
                g_display = pos.at;
            else
                g_display = std::min(pos.length, g_display + rate * dt + (pos.at - g_display) * std::min(1.0, dt / 0.6));
        }
    }

    if (g_seeking || g_hold < 0 || !CanPress())
        return;
    // The game paused as wanted: paused, or played at another speed (paused, and stepped along).
    const double speed = g_fast ? 4.0 : g_speed;
    const bool wantPaused = (g_userPaused && !g_fast) || speed != 1.0;
    if (wantPaused != g_gamePaused && g_pauseOk && now - g_lastPauseTap > 0.3) {
        Log("replayui: the game's pause key pressed: %s (the bar %s, speed %.2f%s)", wantPaused ? "pausing" : "playing on",
            g_userPaused ? "paused" : "playing", speed, g_fast ? ", fast forward held" : "");
        Tap(g_pauseKey);
        g_gamePaused = wantPaused;
        g_lastPauseTap = now;
        g_quietUntil = now + 1.5;
        g_owed = g_skipOwed = 0;
        return;
    }
    if (g_userPaused && !g_fast)
        return;
    // Slower or faster than recorded: the game's step key tapped along, as many a frame as the speed takes (how
    // far one goes learnt from where the replay is placed) - smooth, where skipping jumped.
    if (speed != 1.0 && g_gamePaused && g_stepOk) {
        g_owed = std::min(32.0, g_owed + dt * speed * kTicks / g_ticksPerStep);
        const int taps = std::min(24, static_cast<int>(g_owed));
        for (int i = 0; i < taps; ++i)
            Tap(g_stepKey);
        g_owed -= taps;
        g_tapsSinceFix += taps;
        if (taps > 1)
            g_multiTap = true;
    }
#else
    (void)window;
    (void)now;
#endif
}

bool Shown() { return g_shown; }
void ToggleShown() { g_shown = !g_shown; }

bool Paused() { return g_userPaused; }
void TogglePause()
{
    g_userPaused = !g_userPaused;
    Log("replayui: %s on the bar", g_userPaused ? "paused" : "played");
    if (!g_pauseOk)
        Say("THE GAME'S PAUSE KEY ISN'T A KEYBOARD KEY");
}

void JumpBack()
{
    if (!g_rewindOk || !CanPress())
        return;
    g_seeking = false;
    Tap(g_rewindKey);
    g_quietUntil = g_now + 1.5;
    replayfeed::Urgent();
}

void JumpForward()
{
    if (!g_skipOk || !CanPress())
        return;
    g_seeking = false;
    Tap(g_skipKey);
    g_quietUntil = g_now + 1.5;
    replayfeed::Urgent();
}

// Back held: the game's rewind key tapped every quarter second (Frame) - the first at once. On held: played at 4x
// (paused and stepped: smooth); let go within a moment, it was a click - the game's skip key, once.
void Hold(int direction)
{
    direction = direction < 0 ? -1 : direction > 0 ? 1 : 0;
    if (direction == g_hold || !g_window)
        return;
    if (g_hold > 0) {
        g_fast = false;
        g_owed = 0;
        if (g_now - g_holdSince < 0.3 && g_skipOk && CanPress()) {
            Tap(g_skipKey);
            g_quietUntil = g_now + 1.5;
        }
        replayfeed::Urgent();
    } else if (g_hold < 0) {
        replayfeed::Urgent();
    }
    g_hold = 0;
    if (direction != 0 && CanPress() && (direction < 0 ? g_rewindOk : g_stepOk || g_skipOk)) {
        g_seeking = false;
        g_hold = direction;
        g_holdSince = g_now;
        if (direction < 0) {
            Tap(g_rewindKey);
            g_holdRepeat = g_now;
        } else {
            g_fast = g_stepOk;
        }
    }
    g_quietUntil = g_now + 1.5;
}
int Holding() { return g_hold; }

double Speed() { return g_speed; }
void SetSpeed(double speed)
{
    g_speed = std::min(8.0, std::max(0.1, speed));
    if (std::fabs(g_speed - 1.0) < 0.01)
        g_speed = 1.0;
    if (g_speed < 1.0 && !g_stepOk)
        Say("THE GAME'S STEP KEY ISN'T A KEYBOARD KEY - NO SLOW MOTION");
    g_owed = g_skipOwed = 0;
}

namespace {
const double kSpeeds[] = { 0.1, 0.25, 0.5, 0.75, 1.0, 2.0, 4.0, 8.0 };
}
void Slower()
{
    for (int i = static_cast<int>(sizeof kSpeeds / sizeof kSpeeds[0]) - 1; i >= 0; --i)
        if (kSpeeds[i] < g_speed - 0.01) {
            SetSpeed(kSpeeds[i]);
            return;
        }
}
void Faster()
{
    for (double s : kSpeeds)
        if (s > g_speed + 0.01) {
            SetSpeed(s);
            return;
        }
}

bool Where(double& at, double& length)
{
    if (TestBar()) {
        at = 83.4;
        length = 340.0;
        return true;
    }
    replayfeed::Position pos;
    if (!replayfeed::Now(pos) || pos.length <= 0)
        return false;
    // (A seek going: where it's headed - the knob doesn't wander with each round. Else the eased time.)
    at = g_seeking ? g_seekTarget : g_display >= 0 ? g_display : pos.at;
    length = pos.length;
    return true;
}

void SeekTo(double seconds)
{
    replayfeed::Position pos;
    if (!replayfeed::Now(pos) || !CanPress())
        return;
    g_seekTarget = std::min(pos.length, std::max(0.0, seconds));
    g_seeking = true;
    g_seekRound = 0;
    g_seekStuck = 0;
    StartSeekRound(pos);
}
bool Seeking() { return g_seeking; }
void SeekPreview(double seconds)
{
    // (A seek going: only its target moved - the next round goes there.)
    if (g_seeking) {
        replayfeed::Position pos;
        if (replayfeed::Now(pos))
            g_seekTarget = std::min(pos.length, std::max(0.0, seconds));
        return;
    }
    SeekTo(seconds);
}

bool KeysUsable(const char*& missing)
{
    missing = !g_pauseOk ? "PAUSE" : !g_rewindOk ? "REWIND" : !g_skipOk ? "SKIP" : !g_stepOk ? "STEP" : nullptr;
    return missing == nullptr;
}

Camera CameraMode() { return g_camera; }
void ChangeView()
{
    if (!CanPress())
        return;
    setups::GameKey tab;
    tab.vk = 0x09;  // VK_TAB
    Tap(tab);
    if (g_camera != Camera::Keyframes)
        g_camera = Camera::Game;
}
void PreviousRider()
{
    if (g_prevOk && CanPress())
        Tap(g_prevKey);
}
void NextRider()
{
    if (g_nextOk && CanPress())
        Tap(g_nextKey);
}
bool RiderKeysUsable() { return g_prevOk && g_nextOk; }

void SetCamera(Camera camera)
{
    switch (camera) {
    case Camera::Free:
        Queue({ "/mode float" }, "the free camera");
        Say("FREE CAMERA - HOLD THE RIGHT MOUSE BUTTON AND DRAG TO AIM");
        break;
    case Camera::Chase:
        Queue({ "/mode third" }, "the chase camera");
        Say("CHASE CAMERA");
        break;
    case Camera::Helmet:
        Queue({ "/mode first" }, "the helmet camera");
        Say("HELMET CAMERA");
        break;
    case Camera::Keyframes:
        PlayKeyframes();
        return;
    case Camera::Game:
        ChangeView();
        return;
    }
    g_camera = camera;
}

void AddKeyframe()
{
    // (The view turned by the mod: the game given that aim first, the keyframe with it.)
    if (g_look && g_camera == Camera::Free && g_cal != -1) {
        g_lookAdd = true;
        g_lookSent = false;
        return;
    }
    if (g_camera != Camera::Free && g_camera != Camera::Keyframes) {
        Queue({ "/mode float" }, "the free camera");
        g_camera = Camera::Free;
    }
    Queue({ "/addkey", "/listkeys" }, "a keyframe");
}
void DeleteKeyframe() { Queue({ "/deletekey", "/listkeys" }, "a keyframe deleted"); }
void ClearKeyframes() { Queue({ "/clearkeys", "/listkeys" }, "the keyframes cleared"); }
void PlayKeyframes()
{
    g_look = false;
    if (!g_keycam && g_camera != Camera::Free)
        Queue({ "/mode float" }, "the free camera");
    Queue({ "/togglekeycam" }, "the keyframes played");
    // (Turned on: from the first, to see them all - and playing: paused, the keycam stood still.)
    if (!g_keycam) {
        g_userPaused = false;
        g_fast = false;
    }
    if (!g_keycam && !g_keyTimes.empty()) {
        g_keycam = true;
        g_camera = Camera::Keyframes;
        SeekTo(std::max(0.0, g_keyTimes.front() - 0.5));
    } else {
        g_keycam = !g_keycam;
        g_camera = g_keycam ? Camera::Keyframes : Camera::Free;
    }
}
bool KeyframesPlaying() { return g_keycam; }
const std::vector<double>& KeyframeTimes()
{
    if (TestBar() && g_keyTimes.empty())
        g_keyTimes = { 30.0, 95.0, 140.0 };
    return g_keyTimes;
}

namespace {
bool SafeName(const std::string& name)
{
    if (name.empty() || name.size() > 40)
        return false;
    for (char c : name)
        if (!isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_')
            return false;
    return true;
}
}  // namespace
void SaveKeyframes(const std::string& name)
{
    if (!SafeName(name)) {
        Say("A NAME IS 1 TO 40 LETTERS, NUMBERS, - OR _");
        return;
    }
    Queue({ "/writekeys " + name }, "the keyframes saved");
}
void LoadKeyframes(const std::string& name)
{
    if (!SafeName(name)) {
        Say("A NAME IS 1 TO 40 LETTERS, NUMBERS, - OR _");
        return;
    }
    Queue({ "/readkeys " + name, "/listkeys" }, "keyframes loaded");
}

double Fov() { return g_fov; }
void SetFov(double degrees) { g_fov = std::min(150.0, std::max(20.0, degrees)); }
void CommitFov()
{
    const double fov = std::round(g_fov);
    if (std::fabs(fov - g_fovSent) < 0.5)
        return;
    g_fovSent = fov;
    char line[32];
    snprintf(line, sizeof line, "/fov %d", static_cast<int>(fov));
    Queue({ line }, "the field of view");
}

void Look(double dx, double dy)
{
    if (!Active() || g_camera != Camera::Free || g_keycam)
        return;
    if (!g_look) {
        double h = 0, e = 0;
        if (!replay::GameCameraAngles(h, e))
            return;
        g_look = true;
        g_lookYaw = g_viewYaw = h;
        g_lookPitch = g_viewPitch = e;
    }
    constexpr double kPerPixel = 0.0022;  // radians (about 0.13 deg)
    g_lookYaw = Wrap(g_lookYaw - dx * kPerPixel);  // (right: the heading falls)
    g_lookPitch = std::min(1.5, std::max(-1.5, g_lookPitch - dy * kPerPixel));
    g_lookMovedAt = g_now;
    g_lookSent = false;
}
bool FreeLookOn() { return g_look && Active() && g_camera == Camera::Free; }
bool FreeLookAngles(double& yaw, double& pitch)
{
    if (!FreeLookOn())
        return false;
    yaw = g_viewYaw;
    pitch = g_viewPitch;
    return true;
}

bool GreenScreen() { return g_green; }
void SetGreenScreen(bool on)
{
    g_green = on;
    Log("replayui: green screen %s", on ? "on" : "off");
}
bool GreenScreenNow()
{
#ifdef _WIN32
    static const bool test = GetEnvironmentVariableA("MXCAM_TEST_REPLAY_GREEN", nullptr, 0) > 0;
    if (test)
        return true;
#endif
    return g_green && Active();
}

const char* Status(double now)
{
    return now - g_statusAt < 4.0 ? g_status.c_str() : "";
}

bool Looking() { return g_looking || TestBar(); }
bool ConsoleBusy() { return g_step != Step::Idle || !g_queue.empty(); }
bool TypingInConsole() { return g_userConsole; }

// (From the window procedure - maybe another thread: handed over, taken in by Frame.)
void NoteKeyDown(unsigned vk)
{
    if (vk == 0)
        return;
    const std::lock_guard<std::mutex> hold(g_keyLock);
    if (g_keyDowns.size() < 32)
        g_keyDowns.push_back(vk);
}

void HandleKeyDown(unsigned vk)
{
    if (!g_active || vk == 0)
        return;
    if (g_consoleKey.vk == 0)
        g_consoleKey = setups::ConsoleGameKey();
    if (vk == g_consoleKey.vk && !g_userConsole) {
        g_userConsole = true;
        g_userConsoleAt = g_now;
        return;
    }
    if (g_userConsole) {
        g_userConsoleAt = g_now;
        if (vk == 0x1B)  // (Esc: the console closed)
            g_userConsole = false;
        return;
    }
    if (g_pauseOk && vk == g_pauseKey.vk) {
        g_gamePaused = !g_gamePaused;
        Log("replayui: the game's pause key pressed by hand: %s", g_gamePaused ? "paused" : "playing");
        g_userPaused = g_gamePaused;
        if (!g_gamePaused && g_speed < 1.0)
            g_speed = 1.0;
        if (g_gamePaused && g_speed > 1.0)
            g_speed = 1.0;
        g_quietUntil = g_now + 1.5;
    } else if ((g_rewindOk && vk == g_rewindKey.vk) || (g_skipOk && vk == g_skipKey.vk)) {
        g_seeking = false;
        g_quietUntil = g_now + 1.5;
        replayfeed::Urgent();
    }
}

}  // namespace replayui
}  // namespace mxcam
