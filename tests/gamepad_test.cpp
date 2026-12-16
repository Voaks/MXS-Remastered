// gamepad_test.cpp
//   The controllers as Windows gives them, made up: a d-pad direction is bound by pressing it and is held only
//   while it's pressed - also with a second, empty joystick beside the pad (all zeros: a hat pushed up).
#include "../src/gamepad.cpp"

#include <cstdarg>

namespace mxcam {
void Log(const char*, ...) {}
}  // namespace mxcam

using namespace mxcam::gamepad;

namespace {
WORD  g_pad = 0;
DWORD g_hat = 0;
bool  g_padThere = true;
int   g_failed = 0;

DWORD WINAPI PadState(DWORD, XINPUT_STATE* s)
{
    *s = XINPUT_STATE{};
    s->Gamepad.wButtons = g_pad;
    return g_padThere ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
}
MMRESULT WINAPI JoyState(UINT, LPJOYINFOEX i)
{
    i->dwXpos = i->dwYpos = i->dwButtons = 0;
    i->dwPOV = g_hat;
    return JOYERR_NOERROR;
}
void Check(bool ok, const char* what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    g_failed += !ok;
}
// What's bound by going from nothing held to this (and whether it's still held once let go).
Control Bound(WORD pad, DWORD hat, WORD rest, DWORD restHat)
{
    g_pad = rest, g_hat = restHat;
    Poll();
    StartCapture();
    Poll();
    if (PollCapture() != kNone)
        return -1;
    g_pad = pad, g_hat = hat;
    Poll();
    const Control c = PollCapture();
    g_pad = rest, g_hat = restHat;
    Poll();
    return c != kNone && IsDown(c) ? -2 : c;
}
}  // namespace

int main()
{
    g_started = g_paddlesStarted = true;  // (no threads: the two read below)
    g_xinputGetState = PadState;
    g_joyGetPosEx = JoyState;
    g_xinputPad = 0;
    g_joystick = 0;
    const char* const names[4] = { "DPAD_UP", "DPAD_DOWN", "DPAD_LEFT", "DPAD_RIGHT" };
    for (int b = 0; b < 4; ++b) {
        char text[96];
        snprintf(text, sizeof text, "an Xbox pad with an empty joystick beside it: %s is bound by pressing it", names[b]);
        Check(Bound(WORD(1 << b), 0, 0, 0) == ParseControl(names[b]), text);
    }
    g_xinputPad = -1;
    g_joyAxesFor = -1;  // (another joystick, with a real hat)
    const DWORD angles[4] = { 0, 18000, 27000, 9000 };
    for (int b = 0; b < 4; ++b) {
        char text[96];
        snprintf(text, sizeof text, "another pad's hat: %s is bound by pressing it", names[b]);
        Check(Bound(0, angles[b], 0, JOY_POVCENTERED) == ParseControl(names[b]), text);
    }
    printf(g_failed ? "%d failed\n" : "all passed\n", g_failed);
    return g_failed != 0;
}
