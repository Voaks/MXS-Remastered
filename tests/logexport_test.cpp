// logexport_test.cpp - the EXPORT LOGS zip (src/logexport.cpp), without the game.
//   logexport_test <folder of logs> <game's personal folder> <zip to write>: what would be exported from them, in
//   a zip there, to be opened with something else (python -m zipfile -t). Then written again over itself.
// Build: cl /DNOMINMAX /EHsc /std:c++17 logexport_test.cpp ..\src\logexport.cpp user32.lib
#include "../src/logexport.h"

#include <chrono>
#include <cstdio>
#include <filesystem>

#include "../src/hooks.h"
#include "../src/log.h"
#include "../src/paths.h"

namespace mxcam {  // (what it asks of the rest of the mod)
void Log(const char*, ...) {}
void RequestFrameDump() {}
void StartTrace(double) {}
bool TraceRunning() { return false; }
namespace paths {
const wchar_t* DataFolder() { return L""; }
const wchar_t* PersonalFolder() { return L""; }
}  // namespace paths
}  // namespace mxcam

static int g_failed = 0;
static void Check(bool ok, const char* what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    g_failed += !ok;
}

int wmain(int argc, wchar_t** argv)
{
    using namespace mxcam::logexport;
    Check(WithoutUserName("[1] \"C:/Users/some one/AppData/x\" C:\\Users\\bob\\y\r\nc:\\users\\bob") ==
              "[1] \"C:/Users/user/AppData/x\" C:\\Users\\user\\y\r\nc:\\users\\user", "the user's name is out of every path");
    Check(WithoutUserName("V:\\mods\\users\\a users/b C:\\Users\\") == "V:\\mods\\users\\a users/b C:\\Users\\", "and nothing else is touched");
    Check(PngOfBmp("BM").empty() && PngOfBmp("").empty(), "no picture, no PNG");
    {  // (a 4K picture: made smaller, still all of it)
        std::string big(54 + 3840 * 3 * 2160, '\0');
        const auto Put = [&](int at, unsigned v) { for (int k = 0; k < 4; ++k) big[at + k] = static_cast<char>(v >> (8 * k)); };
        big[0] = 'B', big[1] = 'M', big[28] = 24;
        Put(10, 54), Put(18, 3840), Put(22, 2160);
        for (int y = 0; y < 2160; ++y)
            for (int x = 0; x < 3840; ++x)
                big[54 + (y * 3840 + x) * 3 + 2] = static_cast<char>(x * 255 / 3839), big[54 + (y * 3840 + x) * 3] = static_cast<char>(y * 255 / 2159);
        const std::string png = PngOfBmp(big);
        const auto At = [&](size_t at) { return (static_cast<unsigned char>(png[at]) << 8) + static_cast<unsigned char>(png[at + 1]); };
        Check(png.size() > 100 && At(18) < 2100 && At(18) > 1900 && At(22) < 1200 && At(22) > 1050, "a 4K picture goes in smaller");
        if (argc > 4)
            if (FILE* f = _wfsopen(argv[4], L"wb", 0x20)) {
                fwrite(png.data(), 1, png.size(), f);
                fclose(f);
            }
    }
    if (argc > 3) {
        const auto began = std::chrono::steady_clock::now();
        std::vector<Entry> entries = Collect(argv[1], argv[2]);
        std::string hard;  // (nothing in it, one byte, all the same, noise: each kind of block)
        entries.push_back({ "test/empty.txt", "", 0 });
        entries.push_back({ "test/one.txt", "x", 1765000000 });
        entries.push_back({ "test/same.txt", std::string(300000, 'a'), 1765000000 });
        unsigned seed = 1;
        for (int i = 0; i < 200000; ++i)
            hard += static_cast<char>((seed = seed * 1664525u + 1013904223u) >> 24);
        entries.push_back({ "test/noise.bin", hard, 1765000000 });
        Check(WriteZip(argv[3], entries) && WriteZip(argv[3], entries), "written, and written again over it");
        Check(!std::filesystem::exists(std::wstring(argv[3]) + L".tmp"), "nothing left beside it");
        FILE* held = _wfsopen(argv[3], L"rb", 0x10);  // (open in another program, nobody else let at it)
        Check(held && !WriteZip(argv[3], entries) && !std::filesystem::exists(std::wstring(argv[3]) + L".tmp"), "open somewhere: it says so, the zip stays");
        if (held)
            fclose(held);
        printf("%zu files, %.1f MB, %.1f s\n", entries.size(), std::filesystem::file_size(argv[3]) / 1e6,
               std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
    }
    printf(g_failed ? "%d FAILED\n" : "All checks passed\n", g_failed);
    return g_failed;
}
