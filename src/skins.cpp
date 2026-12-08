// skins.cpp
//   See skins.h.

#include "skins.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#include "log.h"
#include "paths.h"
#include "setups.h"

namespace mxcam {
namespace skins {
namespace {

std::string Lower(std::string text)
{
    for (char& c : text)
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return text;
}

bool EndsWith(const std::string& text, const char* end)
{
    const size_t n = strlen(end);
    return text.size() >= n && text.compare(text.size() - n, n, end) == 0;
}

// A file found: a skin's (kind, and for a bike the model it's for), or a bike model's (its frame).
struct Found {
    int         kind = -1;     // Kind, or -1 not a skin
    std::string model;         // a bike skin's model; or a model's own name (kind -1, from its frame)
    std::string name;
    bool        scrambled = false;
};

// What a file's name (its path's last part) makes it.
Found Classify(std::string base)
{
    Found f;
    const std::string low = Lower(base);
    // (A bike model's own frame: "<model>_frame.jm", "<model>_frame.jm.gz", "<model>_frame-<parts>.jm".)
    const size_t frame = low.find("_frame");
    if (frame != std::string::npos && frame > 0 && (EndsWith(low, ".jm") || EndsWith(low, ".jm.gz")) &&
        (low.compare(frame, 9, "_frame.jm") == 0 || low.compare(frame, 7, "_frame-") == 0)) {
        f.model = base.substr(0, frame);
        return f;
    }
    size_t cut = 0;
    if (EndsWith(low, ".png.scram")) {
        f.scrambled = true;
        cut = 10;
    } else if (EndsWith(low, ".png")) {
        cut = 4;
    } else {
        return f;
    }
    const std::string stem = base.substr(0, base.size() - cut), lowStem = low.substr(0, low.size() - cut);
    // (A skin's own normal and specular maps: not skins.)
    if (EndsWith(lowStem, "_norm") || EndsWith(lowStem, "_spec") || EndsWith(lowStem, "_nrm"))
        return f;
    const size_t dash = stem.find('-');
    if (dash == std::string::npos || dash == 0 || dash + 1 >= stem.size())
        return f;
    const std::string prefix = lowStem.substr(0, dash);
    f.name = stem.substr(dash + 1);
    if (prefix == "rider_body")
        f.kind = kGear;
    else if (prefix == "rider_head")
        f.kind = kHelmet;
    else if (prefix == "wheels")
        f.kind = kWheels;
    else {
        f.kind = kBike;  // (kept only if prefix turns out to be a bike model)
        f.model = stem.substr(0, dash);
    }
    return f;
}

struct Entry {
    Found       found;
    std::string from;
};

// The names in a .saf: lines "<size> <path>" up to a line "-".
void ReadPack(const std::filesystem::path& path, std::vector<Entry>& out)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return;
    std::string header;
    char buffer[65536];
    size_t end = std::string::npos;
    while (end == std::string::npos && header.size() < (16u << 20)) {
        file.read(buffer, sizeof buffer);
        const std::streamsize got = file.gcount();
        if (got <= 0)
            break;
        header.append(buffer, static_cast<size_t>(got));
        const size_t at = header.find("\n-\n");
        if (at != std::string::npos)
            end = at + 1;
        else if (header.rfind("-\n", 0) == 0)
            end = 0;
    }
    if (end == std::string::npos)
        return;
    const std::string from = path.filename().u8string();
    size_t pos = 0;
    while (pos < end) {
        size_t nl = header.find('\n', pos);
        if (nl == std::string::npos || nl > end)
            nl = end;
        std::string line = header.substr(pos, nl - pos);
        pos = nl + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const size_t space = line.find(' ');
        if (space == std::string::npos)
            continue;
        std::string name = line.substr(space + 1);
        const size_t slash = name.find_last_of("/\\");
        if (slash != std::string::npos)
            name.erase(0, slash + 1);
        Found f = Classify(name);
        if (f.kind >= 0 || !f.model.empty())
            out.push_back(Entry{ std::move(f), from });
    }
}

// A folder: its packs, and the files in it and in its folders (a few deep).
void ReadFolder(const std::wstring& folder, std::vector<Entry>& out)
{
    if (folder.empty())
        return;
    std::error_code error;
    const std::filesystem::path root(folder);
    for (const auto& entry : std::filesystem::directory_iterator(root, error)) {
        std::error_code e2;
        const std::string name = entry.path().filename().u8string();
        if (entry.is_regular_file(e2)) {
            if (Lower(entry.path().extension().u8string()) == ".saf")
                ReadPack(entry.path(), out);
            else {
                Found f = Classify(name);
                if (f.kind >= 0 || !f.model.empty())
                    out.push_back(Entry{ std::move(f), "game folder" });
            }
        } else if (entry.is_directory(e2) && name.rfind("MXS_REMASTERED", 0) != 0) {
            // (A skin's folder - or a track's: its files' names are read, most aren't skins.)
            std::filesystem::recursive_directory_iterator it(entry.path(), std::filesystem::directory_options::skip_permission_denied, e2);
            int files = 0;
            for (; !e2 && it != std::filesystem::recursive_directory_iterator(); it.increment(e2)) {
                if (it.depth() > 3) {
                    it.disable_recursion_pending();
                    continue;
                }
                std::error_code e3;
                if (!it->is_regular_file(e3) || ++files > 20000)
                    continue;
                Found f = Classify(it->path().filename().u8string());
                if (f.kind >= 0 || !f.model.empty())
                    out.push_back(Entry{ std::move(f), name });
            }
        }
    }
}

// key=value lines of the game's settings file or a setup's.
std::map<std::string, std::string> ReadSettings(const std::filesystem::path& path)
{
    std::map<std::string, std::string> values;
    std::ifstream in(path, std::ios::binary);
    std::string line;
    while (in && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const size_t eq = line.find('=');
        if (eq != std::string::npos && eq > 0)
            values[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return values;
}

constexpr const char* kSettings[kKinds] = { "bike_texture", "rider_texture", "head_texture", "wheel_texture" };
constexpr const char* kNames[kKinds] = { "BIKE SKIN", "GEAR", "HELMET", "WHEELS" };

struct Scan {
    std::vector<Skin> lists[kKinds];
    std::string       bike, model;
    std::string       current[kKinds];
};

std::mutex        g_lock;
Scan              g_scanned;            // (the thread's result, under g_lock)
bool              g_scanDone = false;   // (under g_lock)
std::atomic<bool> g_scanning{ false };
bool              g_started = false;
Scan              g_now;                // what the menu shows
std::string       g_putOn[kKinds];      // put on here this session (over the game's settings, which it writes when it quits)
int               g_pendingKind = -1;   // the one being put on now (yours once the game has read it back)
std::string       g_pendingName;
int               g_pendingDone = 0;    // setups::ChangedLines() when it was asked for

// How alike two names start (letters and digits only): "fc450(2017)" and "fc450v2016" share "fc450".
size_t CommonStart(const std::string& a, const std::string& b)
{
    std::string x, y;
    for (char c : a)
        if (isalnum(static_cast<unsigned char>(c)))
            x += static_cast<char>(tolower(static_cast<unsigned char>(c)));
    for (char c : b)
        if (isalnum(static_cast<unsigned char>(c)))
            y += static_cast<char>(tolower(static_cast<unsigned char>(c)));
    size_t n = 0;
    while (n < x.size() && n < y.size() && x[n] == y[n])
        ++n;
    return n;
}

void RunScan()
{
    Scan scan;
    std::vector<Entry> entries;
    try {
        ReadFolder(paths::GameFolder(), entries);
        const std::wstring personal = paths::PersonalFolder();
        if (!personal.empty() && personal != paths::GameFolder())
            ReadFolder(personal, entries);
    } catch (...) {
        // (A name the file system calls couldn't take: what was read so far stands.)
    }
    // The bike models (their frames), case kept as the first found.
    std::map<std::string, std::string> models;  // lower -> as named
    for (const Entry& e : entries)
        if (e.found.kind < 0 && !e.found.model.empty())
            models.emplace(Lower(e.found.model), e.found.model);
    // The game's settings: your bike and what you ride with; your setups: which bike rode which skin.
    const std::filesystem::path personal(paths::PersonalFolder());
    const auto settings = ReadSettings(personal / "config");
    std::vector<std::pair<std::string, std::string>> rode;  // (bike, bike_texture)
    const auto Take = [&rode](const std::map<std::string, std::string>& v) {
        const auto b = v.find("bike"), t = v.find("bike_texture");
        if (b != v.end() && t != v.end() && !b->second.empty() && !t->second.empty())
            rode.emplace_back(b->second, t->second);
    };
    Take(settings);
    {
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator(personal / "setups", error)) {
            std::error_code e2;
            if (entry.is_regular_file(e2))
                Take(ReadSettings(entry.path()));
        }
    }
    if (const auto b = settings.find("bike"); b != settings.end())
        scan.bike = b->second;
    for (int k = 0; k < kKinds; ++k)
        if (const auto c = settings.find(kSettings[k]); c != settings.end())
            scan.current[k] = c->second;
    // Your bike's model: the one its skins were found for (in your settings and setups), else the model
    // named most like the bike.
    if (!scan.bike.empty()) {
        std::map<std::string, int> votes;
        for (const auto& [bike, texture] : rode) {
            if (bike != scan.bike)
                continue;
            const std::string want = Lower(texture);
            for (const Entry& e : entries)
                if (e.found.kind == kBike && models.count(Lower(e.found.model)) && Lower(e.found.name) == want)
                    ++votes[Lower(e.found.model)];
        }
        std::string best;
        long long bestScore = -1;
        for (const auto& [low, named] : models) {
            const long long score = static_cast<long long>(votes[low]) * 1000 + static_cast<long long>(CommonStart(scan.bike, named));
            if (score > bestScore && (votes[low] > 0 || CommonStart(scan.bike, named) >= 3)) {
                bestScore = score;
                best = named;
            }
        }
        scan.model = best;
    }
    // The lists: each skin once (a plain copy over a scrambled one), by name.
    std::map<std::string, Skin> byName[kKinds];
    const std::string model = Lower(scan.model);
    for (const Entry& e : entries) {
        const int k = e.found.kind;
        if (k < 0)
            continue;
        if (k == kBike && (!models.count(Lower(e.found.model)) || (!model.empty() && Lower(e.found.model) != model)))
            continue;
        const std::string key = Lower(e.found.name);
        auto at = byName[k].find(key);
        if (at == byName[k].end())
            byName[k].emplace(key, Skin{ e.found.name, e.from, e.found.scrambled });
        else if (at->second.scrambled && !e.found.scrambled)
            at->second = Skin{ e.found.name, e.from, false };
    }
    size_t counts[kKinds];
    for (int k = 0; k < kKinds; ++k) {
        for (auto& [key, skin] : byName[k])
            scan.lists[k].push_back(std::move(skin));
        counts[k] = scan.lists[k].size();
    }
    Log("skins: %zu bike skins for %s (model %s), %zu gear, %zu helmets, %zu wheels (%zu bike models known)", counts[kBike],
        scan.bike.empty() ? "your bike" : scan.bike.c_str(), scan.model.empty() ? "not known: all listed" : scan.model.c_str(),
        counts[kGear], counts[kHelmet], counts[kWheels], models.size());
    {
        std::lock_guard<std::mutex> hold(g_lock);
        g_scanned = std::move(scan);
        g_scanDone = true;
    }
    g_scanning = false;
}

void Take()
{
    std::lock_guard<std::mutex> hold(g_lock);
    if (g_scanDone) {
        g_now = std::move(g_scanned);
        g_scanned = Scan{};
        g_scanDone = false;
    }
}

}  // namespace

void Rescan()
{
    if (g_scanning.load())
        return;
    g_started = true;
    g_scanning = true;
    try {
        std::thread(RunScan).detach();
    } catch (...) {
        g_scanning = false;
    }
}

const std::vector<Skin>& List(Kind kind)
{
    if (!g_started)
        Rescan();
    Take();
    return g_now.lists[kind < 0 || kind >= kKinds ? 0 : kind];
}

bool Scanning() { return g_scanning.load(); }

const std::string& Bike()
{
    Take();
    return g_now.bike;
}

const std::string& Model()
{
    Take();
    return g_now.model;
}

std::string Current(Kind kind)
{
    Take();
    if (g_pendingKind >= 0 && setups::ChangedLines() > g_pendingDone) {
        g_putOn[g_pendingKind] = g_pendingName;
        g_pendingKind = -1;
    }
    const int k = kind < 0 || kind >= kKinds ? 0 : kind;
    return !g_putOn[k].empty() ? g_putOn[k] : g_now.current[k];
}

bool PutOn(Kind kind, const std::string& name, double now)
{
    if (kind < 0 || kind >= kKinds || name.empty())
        return false;
    if (!setups::ChangeOwnLines({ { kSettings[kind], name } }, std::string(kNames[kind]) + " " + name, now))
        return false;
    g_pendingKind = kind;  // (yours once the game has read it back; its answer in setups::Status)
    g_pendingName = name;
    g_pendingDone = setups::ChangedLines();
    return true;
}

const char* Setting(Kind kind) { return kind >= 0 && kind < kKinds ? kSettings[kind] : ""; }
const char* KindName(Kind kind) { return kind >= 0 && kind < kKinds ? kNames[kind] : ""; }

}  // namespace skins
}  // namespace mxcam
