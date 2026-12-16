// logexport.cpp - see logexport.h.
#include "logexport.h"

#include <windows.h>

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <queue>
#include <thread>

#include "hooks.h"
#include "log.h"
#include "paths.h"

namespace mxcam {
namespace logexport {
namespace {

constexpr wchar_t kZipName[] = L"MXS_REMASTERED_logs.zip";
constexpr double  kTraceSeconds = 1.0;   // (the 15 s before the button are what counts)
constexpr double  kLongestWait = 12.0;   // for the trace: no frames of it in some menu, the zip is made without
constexpr double  kStatusSeconds = 12.0;
constexpr double  kMostPixels = 2.3e6;   // in a picture

enum class Step { Idle, Writing, Packing };
Step              g_step = Step::Idle;
double            g_startedAt = 0, g_traceOverAt = 0, g_doneAt = -1e9;
int               g_framesSince = 0;     // the trace was over
std::atomic<int>  g_packed{ 0 };         // 0: not done, 1: made, -1: couldn't be
std::atomic<int>  g_files{ 0 };
std::atomic<bool> g_haveZip{ false };
char              g_status[160] = "";

std::filesystem::path ZipPath() { return std::filesystem::path(paths::DataFolder()) / kZipName; }

// ---- Deflate: matches found through chains of where each three bytes were seen before, a Huffman code of its own for
// every block. ----
struct Bits {
    std::string& out;
    uint64_t     held = 0;
    int          count = 0;
    void Put(uint32_t value, int bits)
    {
        held |= static_cast<uint64_t>(value) << count;
        for (count += bits; count >= 8; count -= 8, held >>= 8)
            out += static_cast<char>(held & 0xFF);
    }
    void Finish()
    {
        if (count > 0)
            out += static_cast<char>(held & 0xFF);
        held = 0;
        count = 0;
    }
};

struct Code {
    std::vector<uint8_t>  length;
    std::vector<uint16_t> bits;  // (reversed: deflate sends a code's first bit first)
};

Code CodeOf(std::vector<uint32_t> often, int longest)
{
    const int n = static_cast<int>(often.size());
    Code code;
    code.length.assign(n, 0);
    code.bits.assign(n, 0);
    for (;;) {
        struct Node { uint64_t often; int index; };
        const auto Later = [](const Node& a, const Node& b) { return a.often != b.often ? a.often > b.often : a.index > b.index; };
        std::priority_queue<Node, std::vector<Node>, decltype(Later)> queue(Later);
        std::vector<int> parent(n, -1);
        for (int i = 0; i < n; ++i)
            if (often[i])
                queue.push({ often[i], i });
        if (queue.empty())
            return code;
        if (queue.size() == 1) {
            code.length[queue.top().index] = 1;
            break;
        }
        while (queue.size() > 1) {
            const Node a = queue.top();
            queue.pop();
            const Node b = queue.top();
            queue.pop();
            const int both = static_cast<int>(parent.size());
            parent.push_back(-1);
            parent[a.index] = parent[b.index] = both;
            queue.push({ a.often + b.often, both });
        }
        int most = 0;
        for (int i = 0; i < n; ++i) {
            int length = 0;
            if (often[i])
                for (int at = i; parent[at] >= 0; at = parent[at])
                    ++length;
            code.length[i] = static_cast<uint8_t>(std::min(length, 255));
            most = std::max(most, length);
        }
        if (most <= longest)
            break;
        for (uint32_t& f : often)  // (too long a code: flatter counts, until none is)
            if (f)
                f = f / 2 + 1;
    }
    unsigned next = 0;
    for (int length = 1; length <= longest; ++length, next <<= 1)
        for (int i = 0; i < n; ++i)
            if (code.length[i] == length) {
                unsigned reversed = 0;
                for (int k = 0; k < length; ++k)
                    reversed |= ((next >> k) & 1) << (length - 1 - k);
                code.bits[i] = static_cast<uint16_t>(reversed);
                ++next;
            }
    return code;
}

constexpr int kLengthFrom[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
constexpr int kLengthExtra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
constexpr int kFarFrom[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                               8193, 12289, 16385, 24577 };
constexpr int kFarExtra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

template <int N>
int Slot(const int (&from)[N], int value) { return static_cast<int>(std::upper_bound(from, from + N, value) - from) - 1; }

struct Symbol { uint16_t length, back; };  // (a byte as it is: length 0, the byte in back)

void PutBlock(Bits& bits, const std::vector<Symbol>& symbols, bool last)
{
    std::vector<uint32_t> often(286, 0), oftenFar(30, 0);
    often[256] = 1;
    for (const Symbol& s : symbols) {
        if (s.length) {
            ++often[257 + Slot(kLengthFrom, s.length)];
            ++oftenFar[Slot(kFarFrom, s.back)];
        } else {
            ++often[s.back];
        }
    }
    if (std::all_of(oftenFar.begin(), oftenFar.end(), [](uint32_t f) { return f == 0; }))
        oftenFar[0] = 1;
    const Code code = CodeOf(often, 15), codeFar = CodeOf(oftenFar, 15);
    int count = 286, countFar = 30;
    while (count > 257 && !code.length[count - 1])
        --count;
    while (countFar > 1 && !codeFar.length[countFar - 1])
        --countFar;
    // The two codes' lengths, runs of them shortened (16: the last again, 17 / 18: zeros), under a code of their own.
    std::vector<uint8_t> lengths(code.length.begin(), code.length.begin() + count);
    lengths.insert(lengths.end(), codeFar.length.begin(), codeFar.length.begin() + countFar);
    struct Run { uint8_t symbol, extra, bits; };
    std::vector<Run> runs;
    for (size_t i = 0; i < lengths.size();) {
        size_t same = 1;
        while (i + same < lengths.size() && lengths[i + same] == lengths[i])
            ++same;
        size_t left = same;
        if (lengths[i] == 0) {
            while (left >= 3) {
                const size_t k = std::min<size_t>(left, 138);
                runs.push_back(k <= 10 ? Run{ 17, static_cast<uint8_t>(k - 3), 3 } : Run{ 18, static_cast<uint8_t>(k - 11), 7 });
                left -= k;
            }
        } else {
            runs.push_back({ lengths[i], 0, 0 });
            --left;
            while (left >= 3) {
                const size_t k = std::min<size_t>(left, 6);
                runs.push_back({ 16, static_cast<uint8_t>(k - 3), 2 });
                left -= k;
            }
        }
        for (; left > 0; --left)
            runs.push_back({ lengths[i], 0, 0 });
        i += same;
    }
    std::vector<uint32_t> oftenRun(19, 0);
    for (const Run& r : runs)
        ++oftenRun[r.symbol];
    const Code codeRun = CodeOf(oftenRun, 7);
    static const int kOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    int countRun = 19;
    while (countRun > 4 && !codeRun.length[kOrder[countRun - 1]])
        --countRun;
    bits.Put(last ? 1 : 0, 1);
    bits.Put(2, 2);
    bits.Put(count - 257, 5);
    bits.Put(countFar - 1, 5);
    bits.Put(countRun - 4, 4);
    for (int i = 0; i < countRun; ++i)
        bits.Put(codeRun.length[kOrder[i]], 3);
    for (const Run& r : runs) {
        bits.Put(codeRun.bits[r.symbol], codeRun.length[r.symbol]);
        if (r.bits)
            bits.Put(r.extra, r.bits);
    }
    for (const Symbol& s : symbols) {
        if (!s.length) {
            bits.Put(code.bits[s.back], code.length[s.back]);
            continue;
        }
        const int l = Slot(kLengthFrom, s.length), f = Slot(kFarFrom, s.back);
        bits.Put(code.bits[257 + l], code.length[257 + l]);
        bits.Put(s.length - kLengthFrom[l], kLengthExtra[l]);
        bits.Put(codeFar.bits[f], codeFar.length[f]);
        bits.Put(s.back - kFarFrom[f], kFarExtra[f]);
    }
    bits.Put(code.bits[256], code.length[256]);
}

std::string Deflated(const std::string& in)
{
    constexpr int kWindow = 32768, kHash = 1 << 15, kTries = 24, kGood = 64;
    const auto* p = reinterpret_cast<const unsigned char*>(in.data());
    const int64_t n = static_cast<int64_t>(in.size());
    std::string out;
    out.reserve(in.size() / 3 + 64);
    Bits bits{ out };
    std::vector<int64_t> head(kHash, -1), before(kWindow, -1);
    const auto HashAt = [&](int64_t i) { return static_cast<int>(((p[i] << 16 | p[i + 1] << 8 | p[i + 2]) * 2654435761u) >> 17); };
    const auto Note = [&](int64_t i) {
        if (i + 2 < n) {
            const int h = HashAt(i);
            before[i % kWindow] = head[h];
            head[h] = i;
        }
    };
    std::vector<Symbol> symbols;
    constexpr size_t kBlock = 60000;
    symbols.reserve(kBlock);
    for (int64_t i = 0; i < n;) {
        int best = 0, back = 0;
        if (i + 2 < n) {
            const int most = static_cast<int>(std::min<int64_t>(258, n - i));
            int64_t at = head[HashAt(i)];
            for (int tries = kTries; at >= 0 && i - at <= kWindow && tries > 0 && best < most; --tries) {
                if (best == 0 || p[at + best] == p[i + best]) {
                    int k = 0;
                    while (k < most && p[at + k] == p[i + k])
                        ++k;
                    if (k > best) {
                        best = k;
                        back = static_cast<int>(i - at);
                        if (best >= kGood)
                            break;
                    }
                }
                const int64_t then = before[at % kWindow];
                if (then >= at)
                    break;  // (its place in the ring taken since)
                at = then;
            }
        }
        if (best >= 4 || (best == 3 && back <= 4096)) {
            symbols.push_back({ static_cast<uint16_t>(best), static_cast<uint16_t>(back) });
            for (int k = 0; k < best; ++k)
                Note(i + k);
            i += best;
        } else {
            symbols.push_back({ 0, p[i] });
            Note(i++);
        }
        if (symbols.size() >= kBlock && i < n) {
            PutBlock(bits, symbols, false);
            symbols.clear();
        }
    }
    PutBlock(bits, symbols, true);
    bits.Finish();
    return out;
}

uint32_t Crc(const std::string& data, uint32_t crc = 0)
{
    static const std::array<uint32_t, 256> kTable = [] {
        std::array<uint32_t, 256> table{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        return table;
    }();
    crc = ~crc;
    for (const char c : data)
        crc = kTable[(crc ^ static_cast<unsigned char>(c)) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

void Little(std::string& out, uint32_t value, int bytes)
{
    for (int k = 0; k < bytes; ++k)
        out += static_cast<char>(value >> (8 * k));
}
void Big(std::string& out, uint32_t value)
{
    for (int k = 3; k >= 0; --k)
        out += static_cast<char>(value >> (8 * k));
}

bool ReadIn(const std::filesystem::path& path, Entry& entry)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    entry.data.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
#ifdef _WIN32
    struct _stat64 about {};
    if (_wstat64(path.c_str(), &about) == 0)
        entry.modified = about.st_mtime;
#else
    struct stat about {};
    if (stat(path.c_str(), &about) == 0)
        entry.modified = about.st_mtime;
#endif
    return true;
}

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

void Pack()
{
    int result = -1;
    try {
        const std::vector<Entry> entries = Collect(paths::DataFolder(), paths::PersonalFolder());
        g_files = static_cast<int>(entries.size());
        result = !entries.empty() && WriteZip(ZipPath().wstring(), entries) ? 1 : -1;
    } catch (const std::exception& e) {  // (no memory left, a folder gone)
        Log("logs: exporting them failed: %s", e.what());
    }
    g_packed = result;
}

}  // namespace

std::string PngOfBmp(const std::string& bmp)
{
    const auto* b = reinterpret_cast<const unsigned char*>(bmp.data());
    const auto Get = [&](size_t at) { return static_cast<uint32_t>(b[at] | b[at + 1] << 8 | b[at + 2] << 16) | static_cast<uint32_t>(b[at + 3]) << 24; };
    if (bmp.size() < 54 || b[0] != 'B' || b[1] != 'M' || Get(30) != 0)
        return "";
    const int32_t highAsIs = static_cast<int32_t>(Get(22));  // (below 0: its top row first)
    const uint32_t from = Get(10), wide = Get(18), high = static_cast<uint32_t>(std::abs(static_cast<long long>(highAsIs))), bytes = b[28] / 8;
    if ((bytes != 3 && bytes != 4) || wide == 0 || high == 0 || wide > 32768 || high > 32768)
        return "";
    const size_t stride = (static_cast<size_t>(wide) * bytes + 3) & ~static_cast<size_t>(3);
    if (from + stride * high > bmp.size())
        return "";
    const auto LineOf = [&](uint32_t y) { return b + from + stride * (highAsIs < 0 ? y : high - 1 - y); };
    // (Over 1920 x 1200 or so, made smaller: from a 1440p or 4K screen the zip would be too big to send.)
    const double shrink = std::max(1.0, std::sqrt(static_cast<double>(wide) * high / kMostPixels));
    const uint32_t w = std::max(1u, static_cast<uint32_t>(wide / shrink)), h = std::max(1u, static_cast<uint32_t>(high / shrink));
    const size_t row = static_cast<size_t>(w) * 3;
    // Every row as what's different from the pixels beside and above it, in whichever of PNG's ways leaves least.
    std::string rows;
    std::vector<double> sums;
    rows.reserve((row + 1) * h);
    std::vector<unsigned char> now(row + 3, 0), above(row + 3, 0), tried(row), best(row);  // (three zeros before the first)
    for (uint32_t y = 0; y < h; ++y) {
        if (shrink == 1.0) {
            const unsigned char* line = LineOf(y);
            for (uint32_t x = 0; x < w; ++x)
                for (int k = 0; k < 3; ++k)
                    now[3 + x * 3 + k] = line[x * bytes + 2 - k];
        } else {  // (each the mean of what it covers)
            const auto Span = [](uint32_t i, uint32_t n, uint32_t of, double& at, double& end) {
                at = static_cast<double>(i) * of / n;
                end = static_cast<double>(i + 1) * of / n;
            };
            double y0, y1;
            Span(y, h, high, y0, y1);
            sums.assign(row, 0.0);
            for (uint32_t sy = static_cast<uint32_t>(y0); sy < high && sy < y1; ++sy) {
                const double share = std::min<double>(sy + 1, y1) - std::max<double>(sy, y0);
                const unsigned char* line = LineOf(sy);
                for (uint32_t x = 0; x < w; ++x) {
                    double x0, x1;
                    Span(x, w, wide, x0, x1);
                    for (uint32_t sx = static_cast<uint32_t>(x0); sx < wide && sx < x1; ++sx) {
                        const double part = share * (std::min<double>(sx + 1, x1) - std::max<double>(sx, x0));
                        for (int k = 0; k < 3; ++k)
                            sums[x * 3 + k] += part * line[sx * bytes + 2 - k];
                    }
                }
            }
            const double covered = (static_cast<double>(wide) / w) * (static_cast<double>(high) / h);
            for (size_t i = 0; i < row; ++i)
                now[i + 3] = static_cast<unsigned char>(std::min(255.0, sums[i] / covered + 0.5));
        }
        long long least = -1;
        int way = 0;
        for (int f = 0; f < 5; ++f) {
            long long sum = 0;
            for (size_t i = 0; i < row; ++i) {
                const int left = now[i], up = above[i + 3], corner = above[i];
                int guess = 0;
                if (f == 1) {
                    guess = left;
                } else if (f == 2) {
                    guess = up;
                } else if (f == 3) {
                    guess = (left + up) / 2;
                } else if (f == 4) {
                    const int p = left + up - corner, a = std::abs(p - left), c = std::abs(p - up), d = std::abs(p - corner);
                    guess = a <= c && a <= d ? left : c <= d ? up : corner;
                }
                tried[i] = static_cast<unsigned char>(now[i + 3] - guess);
                sum += std::abs(static_cast<signed char>(tried[i]));
            }
            if (least < 0 || sum < least) {
                least = sum;
                way = f;
                best.swap(tried);
            }
        }
        rows += static_cast<char>(way);
        rows.append(reinterpret_cast<const char*>(best.data()), row);
        now.swap(above);
    }
    std::string png("\x89PNG\r\n\x1A\n", 8);
    const auto Chunk = [&](const char* kind, const std::string& data) {
        Big(png, static_cast<uint32_t>(data.size()));
        const std::string body = std::string(kind, 4) + data;
        png += body;
        Big(png, Crc(body));
    };
    std::string header;
    Big(header, w);
    Big(header, h);
    header += std::string("\x08\x02\x00\x00\x00", 5);
    Chunk("IHDR", header);
    uint32_t one = 1, two = 0;
    for (const char c : rows) {
        one = (one + static_cast<unsigned char>(c)) % 65521;
        two = (two + one) % 65521;
    }
    std::string data = "\x78\x9C" + Deflated(rows);
    Big(data, two << 16 | one);
    Chunk("IDAT", data);
    Chunk("IEND", "");
    return png;
}

std::string WithoutUserName(const std::string& text)
{
    const std::string lower = Lower(text);
    const auto Slash = [](char c) { return c == '\\' || c == '/'; };
    std::string out;
    size_t done = 0;
#ifdef _WIN32
    const std::string users = "users";
#else
    const std::string users = "home";
#endif
    for (size_t at = lower.find(users); at != std::string::npos; at = lower.find(users, at + 1)) {
        const size_t name = at + users.size() + 1;
        if (at < done || at < 1 || name >= text.size() || !Slash(text[at - 1]) || !Slash(text[name - 1]))
            continue;
#ifdef _WIN32
        if (at < 2 || text[at - 2] != ':')  // (C:\Users\, not some folder called that in a mod)
            continue;
#else
        if (at >= 2 && !strchr(" \"'=", text[at - 2]) && text[at - 2] != '\n')
            continue;
#endif
        const size_t end = std::min(text.find_first_of("\\/\"\r\n", name), text.size());
        if (end == name)
            continue;
        out.append(text, done, name - done);
        out += "user";
        done = end;
    }
    out.append(text, done, std::string::npos);
    return out;
}

std::vector<Entry> Collect(const std::wstring& dataFolder, const std::wstring& personalFolder)
{
    namespace fs = std::filesystem;
    std::vector<Entry> entries;
    std::error_code error;
    const auto Add = [&](const fs::path& path, std::string name) {
        Entry entry;
        if (!ReadIn(path, entry))
            return;
        if (EndsWith(Lower(name), ".bmp")) {
            std::string png = PngOfBmp(entry.data);
            if (!png.empty()) {
                entry.data.swap(png);
                name.replace(name.size() - 4, 4, ".png");
            }
        } else {
            entry.data = WithoutUserName(entry.data);
        }
        entry.name = name;
        entries.push_back(std::move(entry));
    };
    if (!dataFolder.empty()) {
        for (fs::directory_iterator at(fs::path(dataFolder), error), end; !error && at != end; at.increment(error)) {
            std::error_code not_one;
            const std::string name = at->path().filename().u8string(), lower = Lower(name);
            if (lower.rfind("mxs_remastered", 0) != 0 || lower.find("patch_notes") != std::string::npos || !at->is_regular_file(not_one))
                continue;
            for (const char* kind : { ".log", ".txt", ".csv", ".bmp", ".ini" })
                if (EndsWith(lower, kind))
                    Add(at->path(), name);
        }
        // (The game's shaders, where they're written out: [Other] DumpShaders.)
        std::error_code none;
        for (fs::directory_iterator at(fs::path(dataFolder) / L"MXS_REMASTERED_shaders", none), end; !none && at != end; at.increment(none))
            if (at->path().extension() == ".glsl")
                Add(at->path(), "MXS_REMASTERED_shaders/" + at->path().filename().u8string());
    }
    if (!personalFolder.empty())
        Add(fs::path(personalFolder) / L"lastlog.txt", "game_lastlog.txt");
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
    return entries;
}

bool WriteZip(const std::wstring& path, const std::vector<Entry>& entries)
{
    namespace fs = std::filesystem;
    std::string zip, list;
    for (const Entry& entry : entries) {
        const std::string packed = Deflated(entry.data);
        const bool smaller = packed.size() < entry.data.size();
        const std::string& data = smaller ? packed : entry.data;
        const time_t when = static_cast<time_t>(entry.modified);
        tm local{};
#ifdef _WIN32
        localtime_s(&local, &when);
#else
        localtime_r(&when, &local);
#endif
        const bool dated = local.tm_year >= 80;
        const uint32_t time = dated ? static_cast<uint32_t>(local.tm_hour << 11 | local.tm_min << 5 | local.tm_sec / 2) : 0;
        const uint32_t date = dated ? static_cast<uint32_t>((local.tm_year - 80) << 9 | (local.tm_mon + 1) << 5 | local.tm_mday) : 33;
        std::string about;  // (the same in the file's own header and in the list at the end)
        Little(about, 20, 2);
        Little(about, 0x0800, 2);  // (its name is UTF-8)
        Little(about, smaller ? 8 : 0, 2);
        Little(about, time, 2);
        Little(about, date, 2);
        Little(about, Crc(entry.data), 4);
        Little(about, static_cast<uint32_t>(data.size()), 4);
        Little(about, static_cast<uint32_t>(entry.data.size()), 4);
        Little(about, static_cast<uint32_t>(entry.name.size()), 2);
        Little(about, 0, 2);
        const uint32_t at = static_cast<uint32_t>(zip.size());
        zip += std::string("PK\x03\x04", 4) + about + entry.name + data;
        list += std::string("PK\x01\x02", 4);
        Little(list, 20, 2);
        list += about;
        Little(list, 0, 2);
        Little(list, 0, 2);
        Little(list, 0, 2);
        Little(list, 0, 4);
        Little(list, at, 4);
        list += entry.name;
    }
    const uint32_t listAt = static_cast<uint32_t>(zip.size());
    zip += list + std::string("PK\x05\x06", 4);
    Little(zip, 0, 4);
    Little(zip, static_cast<uint32_t>(entries.size()), 2);
    Little(zip, static_cast<uint32_t>(entries.size()), 2);
    Little(zip, static_cast<uint32_t>(list.size()), 4);
    Little(zip, listAt, 4);
    Little(zip, 0, 2);
    // Beside it first, and in its place once it's whole: never half a zip.
    const fs::path to(path);
    fs::path beside = to;
    beside += ".tmp";
    std::error_code error;
    {
        std::ofstream file(beside, std::ios::binary | std::ios::trunc);
        file.write(zip.data(), static_cast<std::streamsize>(zip.size()));
        file.close();
        if (!file) {
            fs::remove(beside, error);
            return false;
        }
    }
    fs::rename(beside, to, error);
    if (!error)
        return true;
    std::error_code ignored;
    fs::remove(beside, ignored);
    return false;
}

void Start(double now)
{
    if (g_step != Step::Idle)
        return;
    Log("logs: exporting them (the menu's button): a frame dump and a trace first");
    RequestFrameDump();
    StartTrace(kTraceSeconds);
    g_step = Step::Writing;
    g_startedAt = g_traceOverAt = now;
    g_framesSince = 0;
}

void Update(double now)
{
    static bool looked = false;
    if (!looked) {
        looked = true;
        std::error_code error;
        g_haveZip = std::filesystem::is_regular_file(ZipPath(), error);
    }
    if (g_step == Step::Writing) {
        const double waited = now - g_startedAt;
        if (TraceRunning()) {
            g_traceOverAt = now;
            g_framesSince = 0;
        } else {
            ++g_framesSince;
        }
        // (A moment more, and a few frames: the reports' last lines, the gamer tags' from their own thread.)
        if ((g_framesSince >= 10 && now - g_traceOverAt > 0.4) || waited > kLongestWait) {
            g_packed = 0;
            g_step = Step::Packing;
            std::thread(Pack).detach();
        }
    } else if (g_step == Step::Packing && g_packed != 0) {
        g_step = Step::Idle;
        g_doneAt = now;
        if (g_packed > 0) {
            g_haveZip = true;
            snprintf(g_status, sizeof g_status, "LOGS EXPORTED: SEND MXS_REMASTERED_LOGS.ZIP (%d FILES)", g_files.load());
            Log("logs: %d files exported to %ls", g_files.load(), ZipPath().wstring().c_str());
        } else {
            snprintf(g_status, sizeof g_status, "COULDN'T WRITE THE ZIP: CLOSE IT IF IT'S OPEN SOMEWHERE, THEN TRY AGAIN");
            Log("logs: the zip couldn't be written: %ls", ZipPath().wstring().c_str());
        }
    }
}

bool Busy() { return g_step != Step::Idle; }

const char* Status(double now)
{
    if (g_step != Step::Idle)
        return "EXPORTING THE LOGS...";
    return now - g_doneAt < kStatusSeconds ? g_status : "";
}

bool HaveZip() { return g_haveZip; }

void ShowInFolder()
{
#ifdef _WIN32
    std::wstring command = L"explorer.exe /select,\"" + ZipPath().make_preferred().wstring() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        Log("logs: couldn't open their folder (error %lu)", GetLastError());
        return;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
#endif
}

}  // namespace logexport
}  // namespace mxcam
