// logexport.h
//   EXPORT LOGS (the menu's button over CLOSE): what F10 and F11 write, and every log, report and picture there is, in one
//   zip to send along with a problem: MXS_REMASTERED_logs.zip, next to them. Always the same zip: pressed again, what's
//   in it is brought up to date.
#pragma once

#include <string>
#include <vector>

namespace mxcam {
namespace logexport {

// The button pressed: the frame dump (F10) and the trace with its pictures (F11) asked for; once they're written,
// the zip is made on a thread of its own (Update). Pressed while it's at it: nothing more.
void Start(double now);
// Once a frame.
void Update(double now);
bool Busy();

// What it's doing, or how it went ("" a while after that), for the line under the menu's box.
const char* Status(double now);

// Whether there's a zip, and the folder it's in opened with it selected (Windows).
bool HaveZip();
void ShowInFolder();

// ---- The zip itself (tests/logexport_test.cpp) ----
struct Entry {
    std::string   name;      // in the zip (UTF-8, '/' between folders)
    std::string   data;
    long long     modified = 0;  // seconds since 1970, as the file has it
};
// The files that go in: the mod's logs, reports, pictures (as PNG: a tenth of the size to send) and settings in
// dataFolder, and the game's own log from personalFolder. The name of the Windows user taken out of their paths.
std::vector<Entry> Collect(const std::wstring& dataFolder, const std::wstring& personalFolder);
// All of them in a zip at path, the one there replaced once the new one is whole. False: it couldn't be (open in
// another program).
bool WriteZip(const std::wstring& path, const std::vector<Entry>& entries);

// A 24 or 32 bit BMP as a PNG ("": not one it reads).
std::string PngOfBmp(const std::string& bmp);
// Paths in a log without the user's name: C:\Users\<name>\ becomes C:\Users\user\.
std::string WithoutUserName(const std::string& text);

}  // namespace logexport
}  // namespace mxcam
