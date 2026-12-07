// overlay.h
//   In-game settings panel (Config::menuKey, E by default).
#pragma once

#include <vector>

#include <windows.h>

namespace mxcam {

// Polls the menu key and, while the panel is open, handles its input and draws it into the
// current back buffer. Called by the swap hook right before the real buffer swap.
void OverlayFrame(HDC dc);

// True while a KEYBINDS row waits for its new key (the hotkeys stay quiet meanwhile).
bool OverlayListeningForKey();

// True while the settings panel is open (the controller is read then, for binding its looks).
bool OverlayPanelOpen();

// The first person mod and the replay cameras can't be on together: says which to turn off first,
// in the middle of the screen (a notice with an OK over the menu while it's open, else a card for a
// few seconds). modTurnedOn: the first person mod was asked for (the hotkey), else the replay cameras.
void OverlayWarnReplays(bool modTurnedOn);

// Gamer tags (postfx.cpp, GamerTagsNow): names onto the window, each at a place on it (pixels from its top
// left, the middle of its bottom edge) and a depth (normalized device z): hidden by what's in front.
// stateSaved: the caller puts the game's GL state back (but for the depth test's function, depthFunc: put back here; 0: not known, asked).
struct NameTag {
    float       x = 0, y = 0, z = 0;
    float       distance = 0;  // from the camera (the nearest ones keep their place, the others make way)
    float       height = 16, alpha = 1;  // its text's, pixels
    const char* name = "";
    int         place = 0;     // the rider's place in the race (1 the leader), shown in front; 0 none
    float*      lift = nullptr;  // kept with the rider: how far it has moved up, out of another's way
};
void OverlayNameTags(NameTag* tags, int count, int width, int height, float dt, bool stateSaved, int depthFunc, bool report = false);

// Hiding the game's pit board, its speedometer and cursor while riding (GAMEPLAY tab:
// Config::hidePitBoard / hideGameSpeedo / hideCursor).
// They're hidden while the 3D scene is on screen (riding, spectating, a replay; never the game's
// menus) and the game's menu isn't open over it (GameMenuOverScene). The HUD goes at once; the
// cursor once the mouse is left alone (moving or clicking it shows it for a few seconds).
// cursor: asks about the cursor, else the HUD parts.
bool HideGameOverlayNow(bool cursor);

// The game's HUD pictures as installed - pitboard.png (kind 1), tach.png (2), shifter.png (3), loose in the
// game's or personal folder or in a .saf there, custom ones included - each copy's alpha as 16 x 16 cells
// (HudAlphaCells). Looked for on a thread of its own the first time asked: false till it's done.
struct HudPictureCells {
    int           kind = 0;
    unsigned char cells[256] = {};
};
bool InstalledHudPictures(std::vector<HudPictureCells>& out);

// A picture's alpha (RGBA, top row first) as 16 x 16 cells' averages: 8 x 8 points a cell, spread over it
// in proportion (any size: a 256 x 256 picture's every other texel).
void HudAlphaCells(const unsigned char* rgba, int w, int h, unsigned char cells[256]);

// Esc presses that went to the game since last asked (it opens and closes the game's menu).
int TakeGameEscapes();

// The mouse in the game window's client area (pixels from its top left), false if unknown.
bool GameCursorPos(float& x, float& y);

// The game's input as it arrives (Linux, from its X11 events): whether the menu keeps presses to
// itself (true while it's open), the mouse wheel (notches, + away from you), and a key going down
// for the game (Esc: the game's menu; see HideGameOverlayNow).
bool OverlayTakesInput();
void OverlayWheel(int notches);
void OverlayGameKeyDown(int vk, bool repeat);

}  // namespace mxcam
