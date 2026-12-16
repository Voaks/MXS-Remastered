// overlay.cpp
//   In-game settings panel ("MXS Remastered"). Config::menuKey (E by default) opens and closes it.
//   Black and red: the tabs down the left (with a search box over them that finds a setting on
//   any tab), the logo and the presets along the top, the current tab's settings in one scrolling
//   list in a box, and the buttons along the bottom.
//
//   Rendering: the panel is drawn into the game's back buffer right before each swap, as one
//   batch of textured triangles through a tiny shader of our own (GLSL 1.50, 1.30 or 1.20,
//   whichever the context accepts). The texture is an atlas built once with GDI: Segoe UI and
//   Arial glyphs, an anti-aliased disc (slider knobs, rounded corners), a solid white block
//   (plain rectangles) and the logo (logo_png.h, decoded with WIC). The settings list is clipped
//   to its box with the scissor test. Every piece of GL state touched is saved and restored, and
//   all GL calls go straight to the driver, never through our own hooks.
//
//   Input: keys and the mouse are polled each frame. While the panel is open the game window is
//   subclassed so clicks and key presses stop reaching the game (releases still pass, so nothing
//   gets stuck), and the system cursor is replaced by a drawn one.

#include <windows.h>
#ifdef _WIN32
#include <wincodec.h>
#else
#include "linux/platform_linux.h"
#include "linux/third_party/stb_image.h"
#include "linux/third_party/stb_truetype.h"
#endif
#include <GL/gl.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "bike.h"
#include "camera.h"
#include "config.h"
#include "dab.h"
#include "gamepad.h"
#include "hooks.h"
#include "log.h"
#include "logexport.h"
#include "gamelog.h"
#include "gamertags.h"
#include "laptimer.h"
#include "standings.h"
#include "standings_logo_png.h"
#include "standings_logo_totm_png.h"
#include "maker_logos_png.h"
#include "oswald_ttf.h"
#include "logo_png.h"
#include "mathlib.h"
#include "overlay.h"
#include "paths.h"
#include "setups.h"
#include "skins.h"
#include "postfx.h"
#include "replay.h"
#include "replayfeed.h"
#include "replayui.h"
#include "sound_packs.h"
#include "texfilter.h"

#ifdef _WIN32
#pragma comment(lib, "windowscodecs.lib")  // (the logo's PNG: WIC)
#pragma comment(lib, "ole32.lib")
#endif

#ifndef _WIN32
// The patch notes' file, built in (BuiltInNotes; on Windows src/patch_notes.rc has it). (The assembler takes it in, from the folder build_linux.sh builds in.)
extern "C" __attribute__((visibility("hidden"))) const char mxcam_notes_begin[];
extern "C" __attribute__((visibility("hidden"))) const char mxcam_notes_end[];
asm(".pushsection .rodata\n"
    ".global mxcam_notes_begin\n.hidden mxcam_notes_begin\nmxcam_notes_begin:\n"
    ".incbin \"MXS_REMASTERED_patch_notes.txt\"\n"
    ".global mxcam_notes_end\n.hidden mxcam_notes_end\nmxcam_notes_end:\n"
    ".byte 0\n"
    ".popsection\n");
#endif

namespace mxcam {
namespace {

// ===========================================================================
// OpenGL entry points (the driver's own) and constants past OpenGL 1.1
// ===========================================================================
constexpr GLenum kArrayBuffer             = 0x8892;
constexpr GLenum kArrayBufferBinding      = 0x8894;
constexpr GLenum kStreamDraw              = 0x88E0;
constexpr GLenum kVertexShader            = 0x8B31;
constexpr GLenum kFragmentShader          = 0x8B30;
constexpr GLenum kCompileStatus           = 0x8B81;
constexpr GLenum kLinkStatus              = 0x8B82;
constexpr GLenum kCurrentProgram          = 0x8B8D;
constexpr GLenum kTexture0                = 0x84C0;
constexpr GLenum kTexture1                = 0x84C1;
constexpr GLenum kActiveTexture           = 0x84E0;
constexpr GLenum kVertexArrayBinding      = 0x85B5;
constexpr GLenum kDrawFramebuffer         = 0x8CA9;
constexpr GLenum kDrawFramebufferBinding  = 0x8CA6;
constexpr GLenum kSamplerBinding          = 0x8919;
constexpr GLenum kBlendDstRgb             = 0x80C8;
constexpr GLenum kBlendSrcRgb             = 0x80C9;
constexpr GLenum kBlendDstAlpha           = 0x80CA;
constexpr GLenum kBlendSrcAlpha           = 0x80CB;
constexpr GLenum kBlendEquationRgb        = 0x8009;
constexpr GLenum kBlendEquationAlpha      = 0x883D;
constexpr GLenum kFuncAdd                 = 0x8006;
constexpr GLenum kClampToEdge             = 0x812F;
constexpr GLenum kPixelUnpackBuffer       = 0x88EC;
constexpr GLenum kPixelUnpackBufferBinding = 0x88EF;
constexpr GLenum kFramebufferSrgb         = 0x8DB9;
constexpr GLenum kReadFramebuffer         = 0x8CA8;
constexpr GLenum kReadFramebufferBinding  = 0x8CAA;

struct GLApi {
    decltype(&::glGetIntegerv)        GetIntegerv;
    decltype(&::glGetBooleanv)        GetBooleanv;
    decltype(&::glIsEnabled)          IsEnabled;
    decltype(&::glEnable)             Enable;
    decltype(&::glDisable)            Disable;
    decltype(&::glViewport)           Viewport;
    decltype(&::glScissor)            Scissor;
    decltype(&::glColorMask)          ColorMask;
    decltype(&::glDepthMask)          DepthMask;
    decltype(&::glDepthFunc)          DepthFunc;
    decltype(&::glGenTextures)        GenTextures;
    decltype(&::glDeleteTextures)     DeleteTextures;
    decltype(&::glBindTexture)        BindTexture;
    decltype(&::glTexParameteri)      TexParameteri;
    decltype(&::glTexImage2D)         TexImage2D;
    decltype(&::glPixelStorei)        PixelStorei;
    decltype(&::glDrawArrays)         DrawArrays;
    decltype(&::glCopyTexSubImage2D)  CopyTexSubImage2D;  // optional (the menu's opacity)
    decltype(&::wglGetCurrentContext) GetCurrentContext;
    GLuint (APIENTRY* CreateShader)(GLenum);
    void   (APIENTRY* ShaderSource)(GLuint, GLsizei, const char* const*, const GLint*);
    void   (APIENTRY* CompileShader)(GLuint);
    void   (APIENTRY* GetShaderiv)(GLuint, GLenum, GLint*);
    void   (APIENTRY* DeleteShader)(GLuint);
    GLuint (APIENTRY* CreateProgram)();
    void   (APIENTRY* DeleteProgram)(GLuint);
    void   (APIENTRY* AttachShader)(GLuint, GLuint);
    void   (APIENTRY* BindAttribLocation)(GLuint, GLuint, const char*);
    void   (APIENTRY* LinkProgram)(GLuint);
    void   (APIENTRY* GetProgramiv)(GLuint, GLenum, GLint*);
    void   (APIENTRY* UseProgram)(GLuint);
    GLint  (APIENTRY* GetUniformLocation)(GLuint, const char*);
    void   (APIENTRY* Uniform2f)(GLint, GLfloat, GLfloat);
    void   (APIENTRY* Uniform1i)(GLint, GLint);
    void   (APIENTRY* GenBuffers)(GLsizei, GLuint*);
    void   (APIENTRY* BindBuffer)(GLenum, GLuint);
    void   (APIENTRY* BufferData)(GLenum, ptrdiff_t, const void*, GLenum);
    void   (APIENTRY* VertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
    void   (APIENTRY* EnableVertexAttribArray)(GLuint);
    void   (APIENTRY* ActiveTexture)(GLenum);
    void   (APIENTRY* BlendFuncSeparate)(GLenum, GLenum, GLenum, GLenum);
    void   (APIENTRY* BlendEquation)(GLenum);
    void   (APIENTRY* BlendEquationSeparate)(GLenum, GLenum);
    void   (APIENTRY* GenVertexArrays)(GLsizei, GLuint*);
    void   (APIENTRY* BindVertexArray)(GLuint);
    void   (APIENTRY* BindFramebuffer)(GLenum, GLuint);  // optional (GL 3.0)
    void   (APIENTRY* BindSampler)(GLuint, GLuint);      // optional (GL 3.3)
};

GLApi g_gl{};
bool  g_glLoaded    = false;
bool  g_glAvailable = false;

template <class T>
bool LoadFunction(T& slot, const char* name)
{
    slot = reinterpret_cast<T>(GetRealGLFunction(name));
    return slot != nullptr;
}

bool LoadGL()
{
    bool ok = true;
    ok = LoadFunction(g_gl.GetIntegerv, "glGetIntegerv") && ok;
    ok = LoadFunction(g_gl.GetBooleanv, "glGetBooleanv") && ok;
    ok = LoadFunction(g_gl.IsEnabled, "glIsEnabled") && ok;
    ok = LoadFunction(g_gl.Enable, "glEnable") && ok;
    ok = LoadFunction(g_gl.Disable, "glDisable") && ok;
    ok = LoadFunction(g_gl.Viewport, "glViewport") && ok;
    ok = LoadFunction(g_gl.Scissor, "glScissor") && ok;
    ok = LoadFunction(g_gl.ColorMask, "glColorMask") && ok;
    ok = LoadFunction(g_gl.DepthMask, "glDepthMask") && ok;
    ok = LoadFunction(g_gl.DepthFunc, "glDepthFunc") && ok;
    ok = LoadFunction(g_gl.GenTextures, "glGenTextures") && ok;
    ok = LoadFunction(g_gl.DeleteTextures, "glDeleteTextures") && ok;
    ok = LoadFunction(g_gl.BindTexture, "glBindTexture") && ok;
    ok = LoadFunction(g_gl.TexParameteri, "glTexParameteri") && ok;
    ok = LoadFunction(g_gl.TexImage2D, "glTexImage2D") && ok;
    ok = LoadFunction(g_gl.PixelStorei, "glPixelStorei") && ok;
    ok = LoadFunction(g_gl.DrawArrays, "glDrawArrays") && ok;
    ok = LoadFunction(g_gl.GetCurrentContext, "wglGetCurrentContext") && ok;
    ok = LoadFunction(g_gl.CreateShader, "glCreateShader") && ok;
    ok = LoadFunction(g_gl.ShaderSource, "glShaderSource") && ok;
    ok = LoadFunction(g_gl.CompileShader, "glCompileShader") && ok;
    ok = LoadFunction(g_gl.GetShaderiv, "glGetShaderiv") && ok;
    ok = LoadFunction(g_gl.DeleteShader, "glDeleteShader") && ok;
    ok = LoadFunction(g_gl.CreateProgram, "glCreateProgram") && ok;
    ok = LoadFunction(g_gl.DeleteProgram, "glDeleteProgram") && ok;
    ok = LoadFunction(g_gl.AttachShader, "glAttachShader") && ok;
    ok = LoadFunction(g_gl.BindAttribLocation, "glBindAttribLocation") && ok;
    ok = LoadFunction(g_gl.LinkProgram, "glLinkProgram") && ok;
    ok = LoadFunction(g_gl.GetProgramiv, "glGetProgramiv") && ok;
    ok = LoadFunction(g_gl.UseProgram, "glUseProgram") && ok;
    ok = LoadFunction(g_gl.GetUniformLocation, "glGetUniformLocation") && ok;
    ok = LoadFunction(g_gl.Uniform2f, "glUniform2f") && ok;
    ok = LoadFunction(g_gl.Uniform1i, "glUniform1i") && ok;
    ok = LoadFunction(g_gl.GenBuffers, "glGenBuffers") && ok;
    ok = LoadFunction(g_gl.BindBuffer, "glBindBuffer") && ok;
    ok = LoadFunction(g_gl.BufferData, "glBufferData") && ok;
    ok = LoadFunction(g_gl.VertexAttribPointer, "glVertexAttribPointer") && ok;
    ok = LoadFunction(g_gl.EnableVertexAttribArray, "glEnableVertexAttribArray") && ok;
    ok = LoadFunction(g_gl.ActiveTexture, "glActiveTexture") && ok;
    ok = LoadFunction(g_gl.BlendFuncSeparate, "glBlendFuncSeparate") && ok;
    ok = LoadFunction(g_gl.BlendEquation, "glBlendEquation") && ok;
    ok = LoadFunction(g_gl.BlendEquationSeparate, "glBlendEquationSeparate") && ok;
    ok = LoadFunction(g_gl.GenVertexArrays, "glGenVertexArrays") && ok;
    ok = LoadFunction(g_gl.BindVertexArray, "glBindVertexArray") && ok;
    LoadFunction(g_gl.BindFramebuffer, "glBindFramebuffer");
    LoadFunction(g_gl.CopyTexSubImage2D, "glCopyTexSubImage2D");
    LoadFunction(g_gl.BindSampler, "glBindSampler");
    return ok;
}

// ===========================================================================
// Saved GL state
// ===========================================================================
struct SavedState {
    GLint     program = 0, vao = 0, arrayBuffer = 0, activeTexture = 0, texture = 0, sampler = 0, drawFramebuffer = 0;
    GLint     viewport[4] = {}, scissorBox[4] = {};
    GLint     blendSrcRgb = 0, blendDstRgb = 0, blendSrcAlpha = 0, blendDstAlpha = 0, blendEqRgb = 0, blendEqAlpha = 0;
    GLboolean colorMask[4] = {};
    bool      blend = false, depthTest = false, cullFace = false, scissorTest = false, stencilTest = false, srgb = false;
};

void SaveState(SavedState& s)
{
    g_gl.GetIntegerv(kCurrentProgram, &s.program);
    g_gl.GetIntegerv(kVertexArrayBinding, &s.vao);
    g_gl.GetIntegerv(kArrayBufferBinding, &s.arrayBuffer);
    g_gl.GetIntegerv(kActiveTexture, &s.activeTexture);
    g_gl.ActiveTexture(kTexture0);
    g_gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &s.texture);
    if (g_gl.BindSampler)
        g_gl.GetIntegerv(kSamplerBinding, &s.sampler);
    if (g_gl.BindFramebuffer)
        g_gl.GetIntegerv(kDrawFramebufferBinding, &s.drawFramebuffer);
    g_gl.GetIntegerv(GL_VIEWPORT, s.viewport);
    g_gl.GetIntegerv(GL_SCISSOR_BOX, s.scissorBox);
    g_gl.GetIntegerv(kBlendSrcRgb, &s.blendSrcRgb);
    g_gl.GetIntegerv(kBlendDstRgb, &s.blendDstRgb);
    g_gl.GetIntegerv(kBlendSrcAlpha, &s.blendSrcAlpha);
    g_gl.GetIntegerv(kBlendDstAlpha, &s.blendDstAlpha);
    g_gl.GetIntegerv(kBlendEquationRgb, &s.blendEqRgb);
    g_gl.GetIntegerv(kBlendEquationAlpha, &s.blendEqAlpha);
    g_gl.GetBooleanv(GL_COLOR_WRITEMASK, s.colorMask);
    s.blend       = g_gl.IsEnabled(GL_BLEND) != GL_FALSE;
    s.depthTest   = g_gl.IsEnabled(GL_DEPTH_TEST) != GL_FALSE;
    s.cullFace    = g_gl.IsEnabled(GL_CULL_FACE) != GL_FALSE;
    s.scissorTest = g_gl.IsEnabled(GL_SCISSOR_TEST) != GL_FALSE;
    s.stencilTest = g_gl.IsEnabled(GL_STENCIL_TEST) != GL_FALSE;
    s.srgb        = g_gl.BindFramebuffer && g_gl.IsEnabled(kFramebufferSrgb) != GL_FALSE;  // GL 3.0+
}

void SetCapability(GLenum capability, bool enabled)
{
    if (enabled)
        g_gl.Enable(capability);
    else
        g_gl.Disable(capability);
}

void RestoreState(const SavedState& s)
{
    g_gl.BindVertexArray(s.vao);
    g_gl.BindBuffer(kArrayBuffer, s.arrayBuffer);
    g_gl.UseProgram(s.program);
    g_gl.BindTexture(GL_TEXTURE_2D, s.texture);  // texture unit 0 is still active here
    if (g_gl.BindSampler)
        g_gl.BindSampler(0, s.sampler);
    g_gl.ActiveTexture(s.activeTexture);
    if (g_gl.BindFramebuffer)
        g_gl.BindFramebuffer(kDrawFramebuffer, s.drawFramebuffer);
    g_gl.Viewport(s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]);
    g_gl.Scissor(s.scissorBox[0], s.scissorBox[1], s.scissorBox[2], s.scissorBox[3]);
    g_gl.BlendFuncSeparate(s.blendSrcRgb, s.blendDstRgb, s.blendSrcAlpha, s.blendDstAlpha);
    g_gl.BlendEquationSeparate(s.blendEqRgb, s.blendEqAlpha);
    g_gl.ColorMask(s.colorMask[0], s.colorMask[1], s.colorMask[2], s.colorMask[3]);
    SetCapability(GL_BLEND, s.blend);
    SetCapability(GL_DEPTH_TEST, s.depthTest);
    SetCapability(GL_CULL_FACE, s.cullFace);
    SetCapability(GL_SCISSOR_TEST, s.scissorTest);
    SetCapability(GL_STENCIL_TEST, s.stencilTest);
    if (g_gl.BindFramebuffer)
        SetCapability(kFramebufferSrgb, s.srgb);
}

// ===========================================================================
// Atlas: solid block + anti-aliased disc + glyphs + the logo
// ===========================================================================
constexpr int kAtlasSize = 2048;
constexpr int kDiscX = 64, kDiscY = 64, kDiscSize = 64;  // (well apart from the rest: its smaller copies stay clean)
constexpr int kGlyphTop = kDiscY + kDiscSize + 64;

// kFontTab: the tabs down the left. kFontButton: the buttons. kFontSection: a section's heading.
// kFontLabel: a setting's name. kFontValue: its value (and the search box). kFontBody: the help.
enum FontId { kFontTitle, kFontBody, kFontValue, kFontSmall, kFontTab, kFontButton, kFontSection, kFontLabel, kFontTimer, kFontBoard, kFontCount };

// The menu's two colours (OTHER tab: Config::menuColor, menuDark), as the theme below uses them - and
// the atlas, whose logo is drawn in them.
struct ThemeRgb { int r, g, b; };
ThemeRgb RgbOfHex(int rgb) { return { (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF }; }
// The main colour; the second colour as picked (the gradients' far end: the tabs', the logo's); and the
// panels' base, the second colour kept dark enough under white text.
ThemeRgb g_themeMain{ 206, 18, 26 }, g_themeEnd{ 14, 14, 16 }, g_themeDark{ 14, 14, 16 };

int ClampByte(double v) { return static_cast<int>(Clamp(v, 0.0, 255.0) + 0.5); }

// The logo in the atlas, at the size it's drawn (kLogoHeight at the atlas's scale).
struct AtlasImage {
    bool  valid = false;
    float w = 0, h = 0, u0 = 0, v0 = 0, u1 = 0, v1 = 0;
};
AtlasImage g_logo;
constexpr float kLogoHeight = 64.0f;  // (the flag and "MXS" over "Remastered": taller than the menu's top row, centred on it)
// The logo's "Remastered" as a white silhouette (the logo's alpha where it's light grey, under the red),
// beside the logo in the atlas: what the light sweeping across it lights (LogoSweep). Its rows in the
// logo: g_logoShineY0..Y1 (pixels from the logo's top).
AtlasImage g_logoShine;
float g_logoShineY0 = 0, g_logoShineY1 = 0;
// The flag and "MXS" (the logo's red), as two masks under those, drawn tinted (DrawLogo): all of it in the
// second colour, then the main colour over it as strong as the red was bright - the red's own gradient
// (bright at the top, dark at the bottom) between the menu's two colours. Left out of g_logo itself.
AtlasImage g_logoRedAll, g_logoRedLit;
// The reset icon (svgrepo's "reset", flipped left to right), white, drawn into the atlas at the size it's
// shown (kResetIconSize at the atlas's scale), smooth-edged: beside the logo, at the atlas's right edge.
AtlasImage g_resetIcon;
constexpr float kResetIconSize = 24.0f;

// Its strokes in its 21-unit box: a circle of radius 8 about (10.5, 10.5) from 30 degrees round over the
// top, the left and the bottom back to the right (anticlockwise, y up), and a chevron at the gap - its
// corner on the circle's start, its arms 4 units left and 4 up. Each pixel is covered as far as its 4 x 4
// samples lie within half a stroke of them (round ends and joins, as the SVG's).
void DrawResetIcon(std::vector<uint8_t>& atlas, int x, int y, int n)
{
    std::vector<float> pts;  // the polylines' points (x, y), a NaN pair between the two
    constexpr int kArc = 64;
    const float from = 0.5254f, to = 6.2832f;
    for (int k = 0; k <= kArc; ++k) {
        const float a = from + (to - from) * k / kArc;
        pts.push_back(10.5f + 8.0f * std::cos(a));
        pts.push_back(10.5f - 8.0f * std::sin(a));
    }
    const float nan = std::nanf("");
    pts.insert(pts.end(), { nan, nan, 13.5f, 6.5f, 17.5f, 6.5f, 17.5f, 2.5f });
    const float unit = n / 21.0f;                                  // pixels per unit
    const float half = std::fmax(1.0f, unit) * 0.5f / unit * 1.25f;  // half a stroke, in units (at least ~1.25 px wide)
    for (int py = 0; py < n; ++py)
        for (int px = 0; px < n; ++px) {
            int inside = 0;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx) {
                    const float X = (px + (sx + 0.5f) / 4.0f) / unit, Y = (py + (sy + 0.5f) / 4.0f) / unit;
                    float best = 1e9f;
                    for (size_t i = 0; i + 3 < pts.size(); i += 2) {
                        const float ax = pts[i], ay = pts[i + 1], bx = pts[i + 2], by = pts[i + 3];
                        if (std::isnan(ax) || std::isnan(bx))
                            continue;
                        const float dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
                        const float k = len2 > 0 ? Clamp(((X - ax) * dx + (Y - ay) * dy) / len2, 0.0f, 1.0f) : 0.0f;
                        const float ex = X - (ax + dx * k), ey = Y - (ay + dy * k);
                        best = std::fmin(best, ex * ex + ey * ey);
                    }
                    inside += best <= half * half ? 1 : 0;
                }
            uint8_t* out = &atlas[(static_cast<size_t>(y + py) * kAtlasSize + x + px) * 4];
            out[0] = out[1] = out[2] = 255;
            out[3] = static_cast<uint8_t>((inside * 255 + 8) / 16);
        }
}

// The logo's PNG (logo_png.h), decoded once: RGBA, straight alpha.
struct DecodedImage {
    bool tried = false;
    int  w = 0, h = 0;
    std::vector<uint8_t> rgba;
};
DecodedImage g_logoImage;

template <class T>
void ReleaseCom(T*& p)
{
    if (p) {
        p->Release();
        p = nullptr;
    }
}

#ifdef _WIN32
bool DecodePng(const unsigned char* png, size_t size, DecodedImage& img, const char* what = nullptr)
{
    if (img.tried)
        return !img.rgba.empty();
    img.tried = true;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);  // (RPC_E_CHANGED_MODE: COM is already up)
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr))
        hr = factory->CreateStream(&stream);
    if (SUCCEEDED(hr))
        hr = stream->InitializeFromMemory(const_cast<BYTE*>(png), static_cast<DWORD>(size));
    if (SUCCEEDED(hr))
        hr = factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
    if (SUCCEEDED(hr))
        hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr))
        hr = factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr))
        hr = converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom);
    UINT w = 0, h = 0;
    if (SUCCEEDED(hr))
        hr = converter->GetSize(&w, &h);
    if (SUCCEEDED(hr) && w > 0 && h > 0 && w <= 4096 && h <= 4096) {
        img.rgba.resize(static_cast<size_t>(w) * h * 4);
        hr = converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(img.rgba.size()), img.rgba.data());
        if (FAILED(hr))
            img.rgba.clear();
        img.w = static_cast<int>(w);
        img.h = static_cast<int>(h);
    }
    ReleaseCom(converter);
    ReleaseCom(frame);
    ReleaseCom(decoder);
    ReleaseCom(stream);
    ReleaseCom(factory);
    if (init == S_OK || init == S_FALSE)
        CoUninitialize();
    if (img.rgba.empty() && what)
        Log("hud: could not decode %s (0x%08lX)", what, static_cast<unsigned long>(hr));
    else if (img.rgba.empty())
        Log("overlay: could not decode the logo (0x%08lX): the title is drawn as text", static_cast<unsigned long>(hr));
    return !img.rgba.empty();
}
#else
bool DecodePng(const unsigned char* png, size_t size, DecodedImage& img, const char* what = nullptr)
{
    if (img.tried)
        return !img.rgba.empty();
    img.tried = true;
    int w = 0, h = 0, channels = 0;
    unsigned char* pixels = stbi_load_from_memory(png, static_cast<int>(size), &w, &h, &channels, 4);
    if (pixels && w > 0 && h > 0 && w <= 4096 && h <= 4096) {
        img.rgba.assign(pixels, pixels + static_cast<size_t>(w) * h * 4);
        img.w = w;
        img.h = h;
    }
    stbi_image_free(pixels);
    if (img.rgba.empty() && what)
        Log("hud: could not decode %s (%s)", what, stbi_failure_reason());
    else if (img.rgba.empty())
        Log("overlay: could not decode the logo (%s): the title is drawn as text", stbi_failure_reason());
    return !img.rgba.empty();
}
#endif

// The logo shrunk to w x h (area-averaged, through premultiplied alpha so its edges stay clean),
// written into the atlas's RGBA at (x, y).
bool DecodeLogo() { return DecodePng(kLogoPng, sizeof kLogoPng, g_logoImage); }

// ---- The game's HUD pictures as installed (InstalledHudPictures) ---------------------------------
// The game loads !@pitboard.png, !@tach.png and !@shifter.png: a loose file of that name in its folder
// over its own (zzzz.saf), and a .saf can carry one too (custom pit boards and shift numbers). Every copy
// found is taken: which one the game took doesn't matter, the texture matches one of them.
}  // namespace

void HudAlphaCells(const unsigned char* rgba, int w, int h, unsigned char cells[256])
{
    for (int cy = 0; cy < 16; ++cy)
        for (int cx = 0; cx < 16; ++cx) {
            int sum = 0;
            for (int j = 0; j < 8; ++j) {
                const int y = static_cast<int>((static_cast<long long>(cy * 16 + 2 * j) * h) / 256);
                for (int i = 0; i < 8; ++i) {
                    const int x = static_cast<int>((static_cast<long long>(cx * 16 + 2 * i) * w) / 256);
                    sum += rgba[(static_cast<size_t>(y) * w + x) * 4 + 3];
                }
            }
            cells[cy * 16 + cx] = static_cast<unsigned char>(sum / 64);
        }
}

namespace {
std::mutex                   g_hudPicturesMutex;
std::vector<HudPictureCells> g_hudPicturesFound;
std::atomic<bool>            g_hudPicturesDone{ false };
bool                         g_hudPicturesStarted = false;

int HudPictureKind(std::string name)
{
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name == "pitboard.png" ? 1 : name == "tach.png" ? 2 : name == "shifter.png" ? 3 : 0;
}

void TakeHudPicture(int kind, const std::string& png, const std::string& from, std::vector<HudPictureCells>& out)
{
    if (png.size() < 8 || png.size() > (16u << 20))
        return;
    DecodedImage img;
    if (!DecodePng(reinterpret_cast<const unsigned char*>(png.data()), png.size(), img, from.c_str()) || img.w < 16 || img.h < 16)
        return;
    HudPictureCells c;
    c.kind = kind;
    HudAlphaCells(img.rgba.data(), img.w, img.h, c.cells);
    out.push_back(c);
    static const char* const names[4] = { "", "pit board", "speedometer's dial", "gear numbers" };
    Log("hud: the game's %s picture found in %s (%d x %d)", names[kind], from.c_str(), img.w, img.h);
}

// The pictures in a .saf: lines "<size> <path>" up to a line "-", then the files one after another.
void HudPicturesInArchive(const std::filesystem::path& path, std::vector<HudPictureCells>& out)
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
            end = at + 3;
        else if (header.rfind("-\n", 0) == 0)
            end = 2;
    }
    if (end == std::string::npos)
        return;
    unsigned long long offset = end;
    size_t pos = 0;
    while (pos + 2 < end) {
        const size_t nl = header.find('\n', pos);
        if (nl == std::string::npos || nl >= end)
            break;
        const std::string line = header.substr(pos, nl - pos);
        pos = nl + 1;
        char* after = nullptr;
        const unsigned long long size = std::strtoull(line.c_str(), &after, 10);
        if (!after || *after != ' ')
            break;
        const int kind = HudPictureKind(after + 1);
        if (kind && size < (16u << 20)) {
            std::ifstream data(path, std::ios::binary);
            data.seekg(static_cast<std::streamoff>(offset));
            std::string png(static_cast<size_t>(size), '\0');
            data.read(&png[0], static_cast<std::streamsize>(size));
            if (data.gcount() == static_cast<std::streamsize>(size))
                TakeHudPicture(kind, png, path.filename().string() + "/" + (after + 1), out);
        }
        offset += size;
    }
}

void HudPicturesInFolder(const wchar_t* folder, std::vector<HudPictureCells>& out)
{
    if (!folder || !folder[0])
        return;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(folder), error)) {
        std::error_code e2;
        if (!entry.is_regular_file(e2))
            continue;
        const std::string name = entry.path().filename().string();
        std::string ext = entry.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (ext == ".saf") {
            HudPicturesInArchive(entry.path(), out);
        } else if (const int kind = HudPictureKind(name)) {
            std::ifstream file(entry.path(), std::ios::binary);
            std::string png((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            TakeHudPicture(kind, png, name, out);
        }
    }
}
}  // namespace

bool InstalledHudPictures(std::vector<HudPictureCells>& out)
{
    if (!g_hudPicturesStarted) {
        g_hudPicturesStarted = true;
        std::thread([] {
            std::vector<HudPictureCells> found;
            HudPicturesInFolder(paths::GameFolder(), found);
            const std::wstring personal = paths::PersonalFolder();
            if (!personal.empty() && personal != paths::GameFolder())
                HudPicturesInFolder(personal.c_str(), found);
            {
                std::lock_guard<std::mutex> lock(g_hudPicturesMutex);
                g_hudPicturesFound = std::move(found);
            }
            g_hudPicturesDone = true;
        }).detach();
    }
    if (!g_hudPicturesDone.load())
        return false;
    std::lock_guard<std::mutex> lock(g_hudPicturesMutex);
    out = g_hudPicturesFound;
    return true;
}

namespace {

// The standings' logo (standings_logo_png.h), packed under the menu's.
DecodedImage g_standingsLogoImage;
AtlasImage   g_standingsLogo;
constexpr float kStandingsLogoHeight = 84.0f;  // (drawn up to 54 x the board's size: kept sharp, as Top of the Moto's)
// The Top of the Moto Media skin's (standings_logo_totm_png.h), under it: drawn bigger, centred over the board.
DecodedImage g_standingsLogoTotmImage;
AtlasImage   g_standingsLogoTotm;
constexpr float kStandingsLogoTotmHeight = 84.0f;
// The bike makers' logos (maker_logos_png.h: a 3 x 5 grid, each on a rounded box of its own colour), by
// standings::Maker (1 KTM .. 14 Stark), drawn beside a rider's number in the Top of the Moto skin.
DecodedImage g_makerLogosImage;
AtlasImage   g_makerLogo[standings::kMakerCount];
constexpr float kMakerLogoHeight = 26.0f;  // (a box's height in the atlas: drawn 17 x the board's size, kept sharp bigger)
AtlasImage   g_makerLogoBig[standings::kMakerCount];           // (the popups' copy: drawn 29 x their size - from the small one, blurred)
constexpr float kMakerLogoBigHeight = 72.0f;
// The standings' FINAL LAP (FinalLapWords): its letters' fill and, apart, the outline round them - drawn
// separately, so the fill can flash while the outline stays. Made large from the board's own face (Oswald),
// so it's sharp at the card's size. (Not made: the card draws the board's glyphs instead, flashing whole.)
AtlasImage g_finalLapFill, g_finalLapRing;
float      g_finalLapInk = 0;  // (its capitals' height there, texels)
constexpr float kFinalLapInk = 84.0f;  // (its capitals' height in the atlas)

// A word's mask, inkH texels tall (its capitals' ink), padded round by its outline: fill (0..255) and the ring
// round it (ring texels wide, soft edged - the fill grown by it, less the fill). False: not made here.
bool MakeWordMasks(const char* text, int inkH, int ring, std::vector<uint8_t>& fill, std::vector<uint8_t>& edge, int& W, int& H)
{
#ifdef _WIN32
    if (inkH < 8)
        return false;
    // Drawn by GDI 4 times over its size (the em a little over the capitals' height), white on black.
    const int em = inkH * 4 * 7 / 5;
    std::wstring wide;
    for (const char* c = text; *c; ++c)
        wide += static_cast<wchar_t>(static_cast<unsigned char>(*c));
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return false;
    HFONT font = CreateFontW(-em, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                             ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Oswald");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SIZE size = {};
    GetTextExtentPoint32W(dc, wide.c_str(), static_cast<int>(wide.size()), &size);
    const int bw = size.cx + em / 2, bh = size.cy + em / 4;
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = bw;
    info.bmiHeader.biHeight = -bh;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = bw > 0 && bh > 0 ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    bool made = false;
    if (bitmap && bits) {
        HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
        memset(bits, 0, static_cast<size_t>(bw) * bh * 4);
        SetTextColor(dc, RGB(255, 255, 255));
        SetBkMode(dc, TRANSPARENT);
        TextOutW(dc, em / 4, em / 8, wide.c_str(), static_cast<int>(wide.size()));
        GdiFlush();
        const uint8_t* px = static_cast<const uint8_t*>(bits);
        const auto At = [&](int sx, int sy) { return px[(static_cast<size_t>(sy) * bw + sx) * 4 + 2]; };
        int x0 = bw, x1 = -1, y0 = bh, y1 = -1;
        for (int sy = 0; sy < bh; ++sy)
            for (int sx = 0; sx < bw; ++sx)
                if (At(sx, sy) > 64) {
                    x0 = std::min(x0, sx);
                    x1 = std::max(x1, sx);
                    y0 = std::min(y0, sy);
                    y1 = std::max(y1, sy);
                }
        if (x1 > x0 && y1 > y0) {
            // Shrunk to inkH tall, each texel the average of what it covers.
            const double f = static_cast<double>(y1 - y0 + 1) / inkH;
            const int iw = static_cast<int>(std::ceil((x1 - x0 + 1) / f));
            const int pad = ring + 2;
            W = iw + 2 * pad;
            H = inkH + 2 * pad;
            fill.assign(static_cast<size_t>(W) * H, 0);
            for (int oy = 0; oy < inkH; ++oy) {
                const int sy0 = y0 + static_cast<int>(oy * f), sy1 = std::min(bh, y0 + static_cast<int>(std::ceil((oy + 1) * f)));
                for (int ox = 0; ox < iw; ++ox) {
                    const int sx0 = x0 + static_cast<int>(ox * f), sx1 = std::min(bw, x0 + static_cast<int>(std::ceil((ox + 1) * f)));
                    int sum = 0, n = 0;
                    for (int sy = sy0; sy < sy1; ++sy)
                        for (int sx = sx0; sx < sx1; ++sx) {
                            sum += At(sx, sy);
                            ++n;
                        }
                    fill[static_cast<size_t>(oy + pad) * W + ox + pad] = static_cast<uint8_t>(n ? (sum + n / 2) / n : 0);
                }
            }
            // The ring: the fill grown by ring texels (a soft-edged disc), less the fill itself.
            edge.assign(fill.size(), 0);
            const int R = ring + 1;
            for (int yy = 0; yy < H; ++yy)
                for (int xx = 0; xx < W; ++xx) {
                    float best = 0.0f;
                    for (int dy = -R; dy <= R; ++dy) {
                        const int sy = yy + dy;
                        if (sy < 0 || sy >= H)
                            continue;
                        for (int dx = -R; dx <= R; ++dx) {
                            const int sx = xx + dx;
                            if (sx < 0 || sx >= W)
                                continue;
                            const float wgt = Clamp(ring + 0.5f - std::sqrt(static_cast<float>(dx * dx + dy * dy)), 0.0f, 1.0f);
                            best = std::max(best, wgt * fill[static_cast<size_t>(sy) * W + sx]);
                        }
                    }
                    const float own = fill[static_cast<size_t>(yy) * W + xx];
                    edge[static_cast<size_t>(yy) * W + xx] = static_cast<uint8_t>(Clamp(best - own, 0.0f, 255.0f) + 0.5f);
                }
            made = true;
        }
        SelectObject(dc, oldBitmap);
    }
    if (bitmap)
        DeleteObject(bitmap);
    SelectObject(dc, oldFont);
    DeleteObject(font);
    DeleteDC(dc);
    return made;
#else
    (void)text; (void)inkH; (void)ring; (void)fill; (void)edge; (void)W; (void)H;
    return false;
#endif
}

void PlaceImage(const DecodedImage& img, std::vector<uint8_t>& atlas, int x, int y, int w, int h)
{
    const double sx = static_cast<double>(img.w) / w, sy = static_cast<double>(img.h) / h;
    for (int ty = 0; ty < h; ++ty) {
        const double y0 = ty * sy, y1 = (ty + 1) * sy;
        for (int tx = 0; tx < w; ++tx) {
            const double x0 = tx * sx, x1 = (tx + 1) * sx;
            double sum[4] = {}, area = 0;
            for (int py = static_cast<int>(y0); py < static_cast<int>(std::ceil(y1)) && py < img.h; ++py) {
                const double wy = std::fmin(y1, py + 1.0) - std::fmax(y0, static_cast<double>(py));
                for (int px = static_cast<int>(x0); px < static_cast<int>(std::ceil(x1)) && px < img.w; ++px) {
                    const double wx = std::fmin(x1, px + 1.0) - std::fmax(x0, static_cast<double>(px));
                    const double weight = wx * wy;
                    const uint8_t* p = &img.rgba[(static_cast<size_t>(py) * img.w + px) * 4];
                    const double a = p[3] / 255.0;
                    sum[0] += p[0] * a * weight;
                    sum[1] += p[1] * a * weight;
                    sum[2] += p[2] * a * weight;
                    sum[3] += a * weight;
                    area += weight;
                }
            }
            uint8_t* out = &atlas[(static_cast<size_t>(y + ty) * kAtlasSize + x + tx) * 4];
            const double alpha = area > 0 ? sum[3] / area : 0.0;
            for (int c = 0; c < 3; ++c)
                out[c] = static_cast<uint8_t>(sum[3] > 1e-6 ? Clamp(sum[c] / sum[3], 0.0, 255.0) + 0.5 : 0.0);
            out[3] = static_cast<uint8_t>(Clamp(alpha, 0.0, 1.0) * 255.0 + 0.5);
        }
    }
}

struct Glyph {
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
    float width = 0, height = 0, bearing = 0, advance = 0;
    bool  valid = false;
};

struct Font {
    Glyph glyphs[256];
    float lineHeight = 0;
};

Font  g_fonts[kFontCount];
float g_atlasScale = 0;

// What each font is: its size at scale 1 (the em, in pixels), its weight and its face.
#ifdef _WIN32
struct FontSpec { int pixels; int weight; const wchar_t* face; };
const FontSpec kFontSpecs[kFontCount] = {
    { 26, FW_BOLD,     L"Segoe UI" },  // kFontTitle
    { 16, FW_NORMAL,   L"Segoe UI" },  // kFontBody
    { 16, FW_BOLD,     L"Arial" },     // kFontValue
    { 13, FW_SEMIBOLD, L"Segoe UI" },  // kFontSmall
    { 28, FW_BOLD,     L"Arial" },     // kFontTab
    { 22, FW_BOLD,     L"Arial" },     // kFontButton
    { 17, FW_BOLD,     L"Arial" },     // kFontSection
    { 18, FW_NORMAL,   L"Arial" },     // kFontLabel
    { 30, FW_BOLD,     L"Consolas" },  // kFontTimer (the lap timer: every digit as wide, scaled to its panel)
    { 26, FW_BOLD,     L"Oswald" },    // kFontBoard (the standings: a broadcast's tall condensed face, embedded)
};
#else
// (The same faces from the system's fonts: fontconfig picks the file, Arial is Liberation Sans or the
// like, Segoe UI the system's sans-serif.)
struct FontSpec { int pixels; int weight; const char* face; };
const FontSpec kFontSpecs[kFontCount] = {
    { 26, 700, "Segoe UI" },  // kFontTitle
    { 16, 400, "Segoe UI" },  // kFontBody
    { 16, 700, "Arial" },     // kFontValue
    { 13, 600, "Segoe UI" },  // kFontSmall
    { 28, 700, "Arial" },     // kFontTab
    { 22, 700, "Arial" },     // kFontButton
    { 17, 700, "Arial" },     // kFontSection
    { 18, 400, "Arial" },     // kFontLabel
    { 30, 700, "monospace" }, // kFontTimer
    { 26, 700, "Oswald" },    // kFontBoard (embedded: oswald_ttf.h)
};
#endif

// The panels' fonts again, much bigger (kBigFontScale times their size at scale 1, whatever the menu's
// scale): text on a panel made big is drawn from these, sharp, instead of from the menu's glyphs
// stretched (blurry). In a texture of their own (the atlas has no room left at bigger menu scales),
// on texture unit 1: their glyphs' u are 2 on (kBigU), which the panel shader takes as that texture.
constexpr float kBigFontScale = 3.2f;
constexpr float kBigU = 2.0f;
Font g_bigFonts[kFontCount];  // (lineHeight 0: none)
bool g_bigUsed = false;       // the batch has some of them (DrawBatch binds their texture)
bool HasBigFont(int f) { return f == kFontTimer || f == kFontSection || f == kFontBoard; }

// Font f's glyphs (printable ASCII, the degree sign and the middle dot) drawn at em pixels, each at super
// times its size and shrunk (averaged), into coverage (kAtlasSize wide) from row penY down, pad texels
// round each: out gets where each went, penY ends under them. False if they'd go past row limit.
bool BakeGlyphs(int f, float em, int super, int pad, std::vector<uint8_t>& coverage, int& penY, int limit, Font& out)
{
    const int kSuper = super;
    int penX = 0, rowHeight = 0;
    bool fits = true;
#ifdef _WIN32
    // (Oswald comes with the mod - oswald_ttf.h - for this process only.)
    static const bool oswaldAdded = [] {
        DWORD faces = 0;
        return AddFontMemResourceEx(const_cast<unsigned char*>(kOswaldTtf), static_cast<DWORD>(sizeof kOswaldTtf), nullptr, &faces) != nullptr;
    }();
    (void)oswaldAdded;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return false;
    SetTextColor(dc, RGB(255, 255, 255));
    SetBkMode(dc, TRANSPARENT);
    {
        HFONT font = CreateFontW(-static_cast<int>(std::lround(em * kSuper)), 0, 0, 0, kFontSpecs[f].weight,
                                 FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, kFontSpecs[f].face);
        HGDIOBJ previousFont = SelectObject(dc, font);
        TEXTMETRICW metrics = {};
        GetTextMetricsW(dc, &metrics);
        out = Font{};
        // Drawn this far down the scratch bitmap that the baseline falls on a texel's edge: the letters'
        // feet stay sharp (not smeared over two texels).
        const int lift = (kSuper - metrics.tmAscent % kSuper) % kSuper;
        const int cellHeight = (metrics.tmHeight + lift + kSuper - 1) / kSuper;
        out.lineHeight = static_cast<float>(cellHeight);

        // A scratch bitmap a glyph big (at kSuper times), top-down.
        const int scratchW = 2 * metrics.tmMaxCharWidth + 4 * pad * kSuper, scratchH = cellHeight * kSuper;
        BITMAPINFO info = {};
        info.bmiHeader.biSize        = sizeof info.bmiHeader;
        info.bmiHeader.biWidth       = scratchW;
        info.bmiHeader.biHeight      = -scratchH;
        info.bmiHeader.biPlanes      = 1;
        info.bmiHeader.biBitCount    = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap || !bits) {
            if (bitmap)
                DeleteObject(bitmap);
            SelectObject(dc, previousFont);
            DeleteObject(font);
            DeleteDC(dc);
            return false;
        }
        HGDIOBJ previousBitmap = SelectObject(dc, bitmap);
        const uint8_t* pixels = static_cast<const uint8_t*>(bits);

        // Printable ASCII plus the degree sign and middle dot.
        for (int code = 32; code <= 0xB7 && fits; ++code) {
            if (code > 126 && code != 0xB0 && code != 0xB7)
                continue;
            const wchar_t ch = static_cast<wchar_t>(code);
            ABC abc = {};
            if (!GetCharABCWidthsW(dc, ch, ch, &abc)) {
                SIZE size = {};
                GetTextExtentPoint32W(dc, &ch, 1, &size);
                abc.abcA = 0;
                abc.abcB = static_cast<UINT>(size.cx);
                abc.abcC = 0;
            }
            const int ink = static_cast<int>(abc.abcB > 0 ? abc.abcB : 1);
            const int cellWidth = (ink + kSuper - 1) / kSuper + 2 * pad;
            if (penX + cellWidth > kAtlasSize) {
                penX = 0;
                penY += rowHeight + pad;
                rowHeight = 0;
            }
            if (penY + cellHeight > limit) {
                fits = false;
                break;
            }
            memset(bits, 0, static_cast<size_t>(scratchW) * scratchH * 4);
            TextOutW(dc, pad * kSuper - abc.abcA, lift, &ch, 1);  // its ink from pad texels in
            GdiFlush();
            const int readW = cellWidth * kSuper < scratchW ? cellWidth * kSuper : scratchW;
            for (int ty = 0; ty < cellHeight; ++ty) {
                for (int tx = 0; tx < cellWidth; ++tx) {
                    int sum = 0;
                    for (int sy = ty * kSuper; sy < (ty + 1) * kSuper; ++sy)
                        for (int sx = tx * kSuper; sx < (tx + 1) * kSuper && sx < readW; ++sx)
                            sum += pixels[(static_cast<size_t>(sy) * scratchW + sx) * 4 + 2];  // (grey: any channel)
                    coverage[static_cast<size_t>(penY + ty) * kAtlasSize + penX + tx] =
                        static_cast<uint8_t>((sum + kSuper * kSuper / 2) / (kSuper * kSuper));
                }
            }

            Glyph& g  = out.glyphs[code];
            g.u0      = static_cast<float>(penX) / kAtlasSize;
            g.v0      = static_cast<float>(penY) / kAtlasSize;
            g.u1      = static_cast<float>(penX + cellWidth) / kAtlasSize;
            g.v1      = static_cast<float>(penY + cellHeight) / kAtlasSize;
            g.width   = static_cast<float>(cellWidth);
            g.height  = static_cast<float>(cellHeight);
            g.bearing = static_cast<float>(abc.abcA) / kSuper - pad;
            g.advance = static_cast<float>(abc.abcA + static_cast<int>(abc.abcB) + abc.abcC) / kSuper;
            g.valid   = true;

            penX += cellWidth + pad;
            rowHeight = rowHeight > cellHeight ? rowHeight : cellHeight;
        }
        penY += rowHeight + pad;
        SelectObject(dc, previousBitmap);
        DeleteObject(bitmap);
        SelectObject(dc, previousFont);
        DeleteObject(font);
    }
    DeleteDC(dc);
#else
    static const std::vector<unsigned char> oswald(kOswaldTtf, kOswaldTtf + sizeof kOswaldTtf);
    {
        const std::vector<unsigned char>& file = f == kFontBoard ? oswald : platform::FontFile(kFontSpecs[f].face, kFontSpecs[f].weight);
        stbtt_fontinfo info;
        if (file.empty() || !stbtt_InitFont(&info, file.data(), stbtt_GetFontOffsetForIndex(file.data(), 0))) {
            Log("overlay: no usable font for %s (install fontconfig and a TrueType sans-serif font)", kFontSpecs[f].face);
            return false;
        }
        // (GDI's negative height is the em: the same here.)
        const float k = stbtt_ScaleForMappingEmToPixels(&info, std::round(em * kSuper));
        int ascent = 0, descent = 0, lineGap = 0;
        stbtt_GetFontVMetrics(&info, &ascent, &descent, &lineGap);
        const int tmAscent = static_cast<int>(std::lround(ascent * k));
        const int tmHeight = static_cast<int>(std::lround((ascent - descent) * k));
        out = Font{};
        const int lift = (kSuper - tmAscent % kSuper) % kSuper;
        const int cellHeight = (tmHeight + lift + kSuper - 1) / kSuper;
        out.lineHeight = static_cast<float>(cellHeight);

        for (int code = 32; code <= 0xB7 && fits; ++code) {
            if (code > 126 && code != 0xB0 && code != 0xB7)
                continue;
            int advanceUnits = 0, lsb = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            stbtt_GetCodepointHMetrics(&info, code, &advanceUnits, &lsb);
            stbtt_GetCodepointBitmapBox(&info, code, k, k, &x0, &y0, &x1, &y1);
            const int abcA = x0, abcB = x1 > x0 ? x1 - x0 : 0;
            const int advance = static_cast<int>(std::lround(advanceUnits * k));
            const int ink = abcB > 0 ? abcB : 1;
            const int cellWidth = (ink + kSuper - 1) / kSuper + 2 * pad;
            if (penX + cellWidth > kAtlasSize) {
                penX = 0;
                penY += rowHeight + pad;
                rowHeight = 0;
            }
            if (penY + cellHeight > limit) {
                fits = false;
                break;
            }
            // The glyph at kSuper times, its ink pad texels in and its baseline tmAscent below lift.
            const int scratchW = cellWidth * kSuper, scratchH = cellHeight * kSuper;
            std::vector<uint8_t> scratch(static_cast<size_t>(scratchW) * scratchH, 0);
            int gw = 0, gh = 0, gx0 = 0, gy0 = 0;
            unsigned char* glyph = abcB > 0 ? stbtt_GetCodepointBitmap(&info, k, k, code, &gw, &gh, &gx0, &gy0) : nullptr;
            if (glyph) {
                const int ox = pad * kSuper, oy = lift + tmAscent + gy0;
                for (int gy = 0; gy < gh; ++gy) {
                    const int sy = oy + gy;
                    if (sy < 0 || sy >= scratchH)
                        continue;
                    for (int gx = 0; gx < gw; ++gx) {
                        const int sx = ox + gx;
                        if (sx >= 0 && sx < scratchW)
                            scratch[static_cast<size_t>(sy) * scratchW + sx] = glyph[gy * gw + gx];
                    }
                }
                stbtt_FreeBitmap(glyph, nullptr);
            }
            for (int ty = 0; ty < cellHeight; ++ty) {
                for (int tx = 0; tx < cellWidth; ++tx) {
                    int sum = 0;
                    for (int sy = ty * kSuper; sy < (ty + 1) * kSuper; ++sy)
                        for (int sx = tx * kSuper; sx < (tx + 1) * kSuper; ++sx)
                            sum += scratch[static_cast<size_t>(sy) * scratchW + sx];
                    coverage[static_cast<size_t>(penY + ty) * kAtlasSize + penX + tx] =
                        static_cast<uint8_t>((sum + kSuper * kSuper / 2) / (kSuper * kSuper));
                }
            }

            Glyph& g  = out.glyphs[code];
            g.u0      = static_cast<float>(penX) / kAtlasSize;
            g.v0      = static_cast<float>(penY) / kAtlasSize;
            g.u1      = static_cast<float>(penX + cellWidth) / kAtlasSize;
            g.v1      = static_cast<float>(penY + cellHeight) / kAtlasSize;
            g.width   = static_cast<float>(cellWidth);
            g.height  = static_cast<float>(cellHeight);
            g.bearing = static_cast<float>(abcA) / kSuper - pad;
            g.advance = static_cast<float>(advance) / kSuper;
            g.valid   = true;

            penX += cellWidth + pad;
            rowHeight = rowHeight > cellHeight ? rowHeight : cellHeight;
        }
        penY += rowHeight + pad;
    }
#endif
    return fits;
}

bool BuildAtlas(GLuint texture, float scale)
{
    std::vector<uint8_t> coverage(kAtlasSize * kAtlasSize, 0);

    // Solid block for plain rectangles (sampled at its centre, away from the edges).
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
            coverage[y * kAtlasSize + x] = 255;

    // Anti-aliased disc: knobs, the toggle and rounded corners are cut from it.
    const float radius = kDiscSize * 0.5f - 1.0f;
    for (int y = 0; y < kDiscSize; ++y) {
        for (int x = 0; x < kDiscSize; ++x) {
            const float dx = x + 0.5f - kDiscSize * 0.5f, dy = y + 0.5f - kDiscSize * 0.5f;
            const float alpha = Clamp(radius - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.0f, 1.0f);
            coverage[(kDiscY + y) * kAtlasSize + kDiscX + x] = static_cast<uint8_t>(alpha * 255.0f + 0.5f);
        }
    }

    // Glyphs: each drawn at 4 times its size and shrunk into the atlas (averaged), so they're smooth at
    // any size. (Drawn at their own size, GDI turns smoothing off for Arial at the small sizes the menu
    // uses - the font asks it to - and the text came out jagged.)
    int penY = kGlyphTop;
    bool fits = true;
    for (int f = 0; f < kFontCount && fits; ++f)
        fits = BakeGlyphs(f, kFontSpecs[f].pixels * scale, 4, 2, coverage, penY, kAtlasSize, g_fonts[f]);
    const int logoTop = penY + 2;  // (under the glyphs)
    if (!fits)
        return false;

    // RGBA, white everywhere: the shader multiplies the vertex colour by the alpha.
    std::vector<uint8_t> rgba(kAtlasSize * kAtlasSize * 4, 255);
    for (int i = 0; i < kAtlasSize * kAtlasSize; ++i)
        rgba[i * 4 + 3] = coverage[i];
    // The logo, in colour (the only texels that aren't white).
    g_logo = AtlasImage{};
    if (DecodeLogo()) {
        const int h = static_cast<int>(std::lround(kLogoHeight * scale));
        const int w = static_cast<int>(std::lround(static_cast<double>(h) * g_logoImage.w / g_logoImage.h));
        if (h > 4 && w + 2 <= kAtlasSize && logoTop + h + 2 <= kAtlasSize) {
            PlaceImage(g_logoImage, rgba, 1, logoTop, w, h);
            g_logo.valid = true;
            g_logo.w = static_cast<float>(w);
            g_logo.h = static_cast<float>(h);
            g_logo.u0 = 1.0f / kAtlasSize;
            g_logo.v0 = static_cast<float>(logoTop) / kAtlasSize;
            g_logo.u1 = static_cast<float>(1 + w) / kAtlasSize;
            g_logo.v1 = static_cast<float>(logoTop + h) / kAtlasSize;
            // "Remastered" is under the last red (the flag and "MXS" are red, it's light grey; the dark
            // shadow under "MXS" is neither). Its silhouette goes right of the logo, in the same rows.
            g_logoShine = AtlasImage{};
            const int shineX = 1 + w + 2;
            if (shineX + w + 2 <= kAtlasSize) {
                int lastRed = -1;
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x) {
                        const uint8_t* t = &rgba[(static_cast<size_t>(logoTop + y) * kAtlasSize + 1 + x) * 4];
                        if (t[3] > 96 && t[0] > 110 && t[0] > t[1] + 60)
                            lastRed = y;
                    }
                int y0 = h, y1 = -1;
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x) {
                        const uint8_t* t = &rgba[(static_cast<size_t>(logoTop + y) * kAtlasSize + 1 + x) * 4];
                        uint8_t* o = &rgba[(static_cast<size_t>(logoTop + y) * kAtlasSize + shineX + x) * 4];
                        const bool grey = y > lastRed && std::min(t[0], std::min(t[1], t[2])) > 140;
                        o[0] = o[1] = o[2] = 255;
                        o[3] = grey ? t[3] : 0;
                        if (grey && t[3] > 24) {
                            y0 = std::min(y0, y);
                            y1 = std::max(y1, y);
                        }
                    }
                g_logoShine.valid = lastRed >= 0 && y1 > y0;
                g_logoShineY0 = static_cast<float>(std::max(0, y0 - 1));
                g_logoShineY1 = static_cast<float>(std::min(h, y1 + 2));
                g_logoShine.w = static_cast<float>(w);
                g_logoShine.h = static_cast<float>(h);
                g_logoShine.u0 = static_cast<float>(shineX) / kAtlasSize;
                g_logoShine.v0 = static_cast<float>(logoTop) / kAtlasSize;
                g_logoShine.u1 = static_cast<float>(shineX + w) / kAtlasSize;
                g_logoShine.v1 = static_cast<float>(logoTop + h) / kAtlasSize;
            }
            // The flag and "MXS" as masks (g_logoRedAll, g_logoRedLit), under the logo and its shine.
            // The reset icon, at the right edge in the logo's rows (nothing else there).
            g_resetIcon = AtlasImage{};
            {
                const int n = static_cast<int>(std::lround(kResetIconSize * scale));
                const int ix = kAtlasSize - n - 1;
                if (n >= 8 && n <= h && ix > shineX + w + 4) {
                    DrawResetIcon(rgba, ix, logoTop, n);
                    g_resetIcon.valid = true;
                    g_resetIcon.w = g_resetIcon.h = static_cast<float>(n);
                    g_resetIcon.u0 = static_cast<float>(ix) / kAtlasSize;
                    g_resetIcon.v0 = static_cast<float>(logoTop) / kAtlasSize;
                    g_resetIcon.u1 = static_cast<float>(ix + n) / kAtlasSize;
                    g_resetIcon.v1 = static_cast<float>(logoTop + n) / kAtlasSize;
                }
            }
            g_logoRedAll = g_logoRedLit = AtlasImage{};
            // (Side by side, in the rows under the logo.)
            const int maskTop = logoTop + h + 2, allX = 1, litX = 1 + w + 2;
            if (maskTop + h + 2 <= kAtlasSize && litX + w + 2 <= kAtlasSize) {
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x) {
                        uint8_t* p = &rgba[(static_cast<size_t>(logoTop + y) * kAtlasSize + 1 + x) * 4];
                        uint8_t* all = &rgba[(static_cast<size_t>(maskTop + y) * kAtlasSize + allX + x) * 4];
                        uint8_t* lit = &rgba[(static_cast<size_t>(maskTop + y) * kAtlasSize + litX + x) * 4];
                        all[0] = all[1] = all[2] = lit[0] = lit[1] = lit[2] = 255;
                        all[3] = lit[3] = 0;
                        const int white = std::min(p[1], p[2]), red = p[0] - white;
                        if (red < 24 || p[3] == 0)
                            continue;
                        all[3] = p[3];
                        lit[3] = static_cast<uint8_t>(ClampByte(p[3] * std::min(1.0, red / 206.0)));
                        p[3] = 0;  // (not in the logo itself)
                    }
                for (AtlasImage* m : { &g_logoRedAll, &g_logoRedLit }) {
                    const int left = m == &g_logoRedAll ? allX : litX;
                    m->valid = true;
                    m->w = static_cast<float>(w);
                    m->h = static_cast<float>(h);
                    m->u0 = static_cast<float>(left) / kAtlasSize;
                    m->v0 = static_cast<float>(maskTop) / kAtlasSize;
                    m->u1 = static_cast<float>(left + w) / kAtlasSize;
                    m->v1 = static_cast<float>(maskTop + h) / kAtlasSize;
                }
            }
        }
    }

    // The standings' logo, under those.
    g_standingsLogo = AtlasImage{};
    {
        int top = logoTop;
        if (g_logo.valid)
            top = static_cast<int>(std::lround((g_logoRedLit.valid ? g_logoRedLit.v1 : g_logoShine.valid ? g_logoShine.v1 : g_logo.v1) * kAtlasSize)) + 2;
        if (DecodePng(kStandingsLogoPng, sizeof kStandingsLogoPng, g_standingsLogoImage)) {
            const int h = static_cast<int>(std::lround(kStandingsLogoHeight * scale));
            const int w = static_cast<int>(std::lround(static_cast<double>(h) * g_standingsLogoImage.w / g_standingsLogoImage.h));
            if (h > 4 && w + 2 <= kAtlasSize && top + h + 2 <= kAtlasSize) {
                PlaceImage(g_standingsLogoImage, rgba, 1, top, w, h);
                g_standingsLogo.valid = true;
                g_standingsLogo.w = static_cast<float>(w);
                g_standingsLogo.h = static_cast<float>(h);
                g_standingsLogo.u0 = 1.0f / kAtlasSize;
                g_standingsLogo.v0 = static_cast<float>(top) / kAtlasSize;
                g_standingsLogo.u1 = static_cast<float>(1 + w) / kAtlasSize;
                g_standingsLogo.v1 = static_cast<float>(top + h) / kAtlasSize;
            }
        }
    }
    g_standingsLogoTotm = AtlasImage{};
    {
        int top = logoTop;
        if (g_standingsLogo.valid)
            top = static_cast<int>(std::lround(g_standingsLogo.v1 * kAtlasSize)) + 2;
        else if (g_logo.valid)
            top = static_cast<int>(std::lround((g_logoRedLit.valid ? g_logoRedLit.v1 : g_logoShine.valid ? g_logoShine.v1 : g_logo.v1) * kAtlasSize)) + 2;
        if (DecodePng(kStandingsLogoTotmPng, sizeof kStandingsLogoTotmPng, g_standingsLogoTotmImage)) {
            const int h = static_cast<int>(std::lround(kStandingsLogoTotmHeight * scale));
            const int w = static_cast<int>(std::lround(static_cast<double>(h) * g_standingsLogoTotmImage.w / g_standingsLogoTotmImage.h));
            if (h > 4 && w + 2 <= kAtlasSize && top + h + 2 <= kAtlasSize) {
                PlaceImage(g_standingsLogoTotmImage, rgba, 1, top, w, h);
                g_standingsLogoTotm.valid = true;
                g_standingsLogoTotm.w = static_cast<float>(w);
                g_standingsLogoTotm.h = static_cast<float>(h);
                g_standingsLogoTotm.u0 = 1.0f / kAtlasSize;
                g_standingsLogoTotm.v0 = static_cast<float>(top) / kAtlasSize;
                g_standingsLogoTotm.u1 = static_cast<float>(1 + w) / kAtlasSize;
                g_standingsLogoTotm.v1 = static_cast<float>(top + h) / kAtlasSize;
            }
        }
    }
    for (AtlasImage& logo : g_makerLogo)
        logo = AtlasImage{};
    for (AtlasImage& logo : g_makerLogoBig)
        logo = AtlasImage{};
    {
        int top = logoTop;
        for (const AtlasImage* above : { &g_logo, &g_logoShine, &g_logoRedLit, &g_standingsLogo, &g_standingsLogoTotm })
            if (above->valid)
                top = std::max(top, static_cast<int>(std::lround(above->v1 * kAtlasSize)) + 2);
        if (DecodePng(kMakerLogosPng, sizeof kMakerLogosPng, g_makerLogosImage) && g_makerLogosImage.w == 3 * 168 &&
            g_makerLogosImage.h == (standings::kMakerCount + 1) / 3 * 88) {
            const double k = kMakerLogoHeight * scale / 80.0;  // (the grid shrunk so a box is that tall)
            const int w = static_cast<int>(std::lround(g_makerLogosImage.w * k)), h = static_cast<int>(std::lround(g_makerLogosImage.h * k));
            if (h > 8 && w + 2 <= kAtlasSize && top + h + 2 <= kAtlasSize) {
                PlaceImage(g_makerLogosImage, rgba, 1, top, w, h);
                for (int m = 1; m < standings::kMakerCount; ++m) {
                    const int col = (m - 1) % 3, row = (m - 1) / 3;
                    AtlasImage& logo = g_makerLogo[m];
                    logo.valid = true;
                    logo.w = static_cast<float>(160 * k);
                    logo.h = static_cast<float>(80 * k);
                    logo.u0 = static_cast<float>(1 + (col * 168 + 4) * k) / kAtlasSize;
                    logo.u1 = static_cast<float>(1 + (col * 168 + 164) * k) / kAtlasSize;
                    logo.v0 = static_cast<float>(top + (row * 88 + 4) * k) / kAtlasSize;
                    logo.v1 = static_cast<float>(top + (row * 88 + 84) * k) / kAtlasSize;
                }
                // The popups' bigger copy, beside it (none where there's no room: they make do with the small).
                const double kb = kMakerLogoBigHeight * scale / 80.0;
                const int left = 1 + w + 4;
                const int wb = static_cast<int>(std::lround(g_makerLogosImage.w * kb)), hb = static_cast<int>(std::lround(g_makerLogosImage.h * kb));
                if (left + wb + 2 <= kAtlasSize && top + hb + 2 <= kAtlasSize) {
                    PlaceImage(g_makerLogosImage, rgba, left, top, wb, hb);
                    for (int m = 1; m < standings::kMakerCount; ++m) {
                        const int col = (m - 1) % 3, row = (m - 1) / 3;
                        AtlasImage& logo = g_makerLogoBig[m];
                        logo.valid = true;
                        logo.w = static_cast<float>(160 * kb);
                        logo.h = static_cast<float>(80 * kb);
                        logo.u0 = static_cast<float>(left + (col * 168 + 4) * kb) / kAtlasSize;
                        logo.u1 = static_cast<float>(left + (col * 168 + 164) * kb) / kAtlasSize;
                        logo.v0 = static_cast<float>(top + (row * 88 + 4) * kb) / kAtlasSize;
                        logo.v1 = static_cast<float>(top + (row * 88 + 84) * kb) / kAtlasSize;
                    }
                } else {
                    Log("overlay: no room in the atlas for the popups' bigger bike logos (%d x %d at %d, %d)", wb, hb, left, top);
                }
            }
        }
    }

    // FINAL LAP's fill and its outline, side by side under the rest.
    g_finalLapFill = g_finalLapRing = AtlasImage{};
    g_finalLapInk = 0;
    {
        int top = logoTop;
        for (const AtlasImage* above : { &g_logo, &g_logoShine, &g_logoRedLit, &g_standingsLogo, &g_standingsLogoTotm, &g_makerLogo[12],
                                         &g_makerLogoBig[12] })
            if (above->valid)
                top = std::max(top, static_cast<int>(std::lround(above->v1 * kAtlasSize)) + 8);
        const int inkH = static_cast<int>(std::lround(kFinalLapInk * scale));
        std::vector<uint8_t> fill, ring;
        int W = 0, H = 0;
        if (MakeWordMasks("FINAL LAP", inkH, std::max(2, static_cast<int>(std::lround(inkH * 0.075))), fill, ring, W, H)) {
            const int left = 1, ringLeft = 1 + W + 4;
            if (ringLeft + W + 1 <= kAtlasSize && top + H + 1 <= kAtlasSize) {
                for (int yy = 0; yy < H; ++yy)
                    for (int xx = 0; xx < W; ++xx) {
                        uint8_t* a = &rgba[(static_cast<size_t>(top + yy) * kAtlasSize + left + xx) * 4];
                        uint8_t* b = &rgba[(static_cast<size_t>(top + yy) * kAtlasSize + ringLeft + xx) * 4];
                        a[0] = a[1] = a[2] = b[0] = b[1] = b[2] = 255;
                        a[3] = fill[static_cast<size_t>(yy) * W + xx];
                        b[3] = ring[static_cast<size_t>(yy) * W + xx];
                    }
                for (AtlasImage* m : { &g_finalLapFill, &g_finalLapRing }) {
                    const int l = m == &g_finalLapFill ? left : ringLeft;
                    m->valid = true;
                    m->w = static_cast<float>(W);
                    m->h = static_cast<float>(H);
                    m->u0 = static_cast<float>(l) / kAtlasSize;
                    m->v0 = static_cast<float>(top) / kAtlasSize;
                    m->u1 = static_cast<float>(l + W) / kAtlasSize;
                    m->v1 = static_cast<float>(top + H) / kAtlasSize;
                }
                g_finalLapInk = static_cast<float>(inkH);
            } else {
                Log("overlay: no room in the atlas for FINAL LAP (%d x %d at %d)", W, H, top);
            }
        }
    }

    GLint alignment = 4, rowLength = 0, unpackBuffer = 0;
    g_gl.GetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    g_gl.GetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength);
    g_gl.GetIntegerv(kPixelUnpackBufferBinding, &unpackBuffer);
    g_gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    g_gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    g_gl.BindBuffer(kPixelUnpackBuffer, 0);

    // With its smaller copies (mipmaps): the disc drawn small (a slider's knob, a checkbox's corners, a
    // line's round ends) is cut from a copy its own size, its edge smooth. (Shrunk from the full-size
    // disc instead, the edge came out jagged.) Text and the logo are drawn at their own size: the
    // full-size atlas.
    g_gl.BindTexture(GL_TEXTURE_2D, texture);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, kClampToEdge);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, kClampToEdge);
    g_gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kAtlasSize, kAtlasSize, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    {
        std::vector<uint8_t> level = rgba, smaller;
        int size = kAtlasSize;
        for (int mip = 1; size > 1; ++mip) {
            const int half = size / 2;
            smaller.assign(static_cast<size_t>(half) * half * 4, 0);
            for (int y = 0; y < half; ++y)
                for (int x = 0; x < half; ++x)
                    for (int c = 0; c < 4; ++c) {
                        const size_t i0 = (static_cast<size_t>(2 * y) * size + 2 * x) * 4 + c, row = static_cast<size_t>(size) * 4;
                        smaller[(static_cast<size_t>(y) * half + x) * 4 + c] =
                            static_cast<uint8_t>((level[i0] + level[i0 + 4] + level[i0 + row] + level[i0 + row + 4] + 2) / 4);
                    }
            g_gl.TexImage2D(GL_TEXTURE_2D, mip, GL_RGBA8, half, half, 0, GL_RGBA, GL_UNSIGNED_BYTE, smaller.data());
            level.swap(smaller);
            size = half;
        }
    }

    g_gl.BindBuffer(kPixelUnpackBuffer, unpackBuffer);
    g_gl.PixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
    g_gl.PixelStorei(GL_UNPACK_ALIGNMENT, alignment);
    g_atlasScale = scale;
    Log("overlay: font atlas built at scale %.2f (%d of %d rows used%s)", scale,
        static_cast<int>(std::lround((g_logoRedLit.valid ? g_logoRedLit.v1 : g_logo.valid ? g_logo.v1 : static_cast<float>(logoTop) / kAtlasSize) * kAtlasSize)),
        kAtlasSize, g_logo.valid ? ", logo included" : ", no logo");
    return true;
}

// The panels' big fonts (g_bigFonts) into texture, with its smaller copies: baked the first time only
// (the same for every context), uploaded once a context.
bool BuildBigFonts(GLuint texture)
{
    static bool baked = false, bakedOk = false;
    static int bakedH = 0;
    static std::vector<uint8_t> bakedCoverage;
    static Font bakedFonts[kFontCount];
    if (!baked) {
        baked = true;
        bakedCoverage.assign(static_cast<size_t>(kAtlasSize) * kAtlasSize, 0);
        int rows = 0;
        bakedOk = true;
        for (int f = 0; f < kFontCount && bakedOk; ++f)
            if (HasBigFont(f))  // (at 2 times: smooth enough that big)
                bakedOk = BakeGlyphs(f, kFontSpecs[f].pixels * kBigFontScale, 2, 4, bakedCoverage, rows, kAtlasSize, bakedFonts[f]);
        bakedH = 1;
        while (bakedH < rows)
            bakedH *= 2;
        bakedCoverage.resize(static_cast<size_t>(bakedH) * kAtlasSize);
        // (Their v were of a kAtlasSize-tall texture; u moved on to say which texture.)
        const float kv = static_cast<float>(kAtlasSize) / bakedH;
        for (int f = 0; f < kFontCount; ++f)
            for (Glyph& g : bakedFonts[f].glyphs)
                if (g.valid) {
                    g.u0 += kBigU;
                    g.u1 += kBigU;
                    g.v0 *= kv;
                    g.v1 *= kv;
                }
        Log("overlay: panels' big fonts %s (%d rows)", bakedOk ? "baked" : "could not be baked", rows);
    }
    if (!bakedOk)
        return false;

    GLint alignment = 4, rowLength = 0, unpackBuffer = 0, bound = 0;
    g_gl.GetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    g_gl.GetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength);
    g_gl.GetIntegerv(kPixelUnpackBufferBinding, &unpackBuffer);
    g_gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    g_gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    g_gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    g_gl.BindBuffer(kPixelUnpackBuffer, 0);
    g_gl.BindTexture(GL_TEXTURE_2D, texture);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, kClampToEdge);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, kClampToEdge);
    // White, the coverage in alpha (as the atlas), and each smaller copy averaged from the one before.
    int w = kAtlasSize, h = bakedH;
    std::vector<uint8_t> level(static_cast<size_t>(w) * h * 4, 255), smaller;
    for (size_t i = 0; i < bakedCoverage.size(); ++i)
        level[i * 4 + 3] = bakedCoverage[i];
    for (int mip = 0;; ++mip) {
        g_gl.TexImage2D(GL_TEXTURE_2D, mip, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, level.data());
        if (w == 1 && h == 1)
            break;
        const int hw = std::max(1, w / 2), hh = std::max(1, h / 2);
        smaller.assign(static_cast<size_t>(hw) * hh * 4, 0);
        for (int y = 0; y < hh; ++y)
            for (int x = 0; x < hw; ++x)
                for (int c = 0; c < 4; ++c) {
                    const int x0 = std::min(2 * x, w - 1), x1 = std::min(2 * x + 1, w - 1);
                    const int y0 = std::min(2 * y, h - 1), y1 = std::min(2 * y + 1, h - 1);
                    const auto At = [&](int xx, int yy) { return static_cast<int>(level[(static_cast<size_t>(yy) * w + xx) * 4 + c]); };
                    smaller[(static_cast<size_t>(y) * hw + x) * 4 + c] = static_cast<uint8_t>((At(x0, y0) + At(x1, y0) + At(x0, y1) + At(x1, y1) + 2) / 4);
                }
        level.swap(smaller);
        w = hw;
        h = hh;
    }
    g_gl.BindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
    g_gl.BindBuffer(kPixelUnpackBuffer, unpackBuffer);
    g_gl.PixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
    g_gl.PixelStorei(GL_UNPACK_ALIGNMENT, alignment);
    for (int f = 0; f < kFontCount; ++f)
        g_bigFonts[f] = bakedFonts[f];
    return true;
}

// ===========================================================================
// GPU resources (per GL context)
// ===========================================================================
const char* const kVertexBody =
    "IN vec2 a_pos;\n"
    "IN vec2 a_uv;\n"
    "IN vec4 a_color;\n"
    "OUT vec2 v_uv;\n"
    "OUT vec4 v_color;\n"
    "uniform vec2 u_screen;\n"
    "void main() {\n"
    "    v_uv = a_uv;\n"
    "    v_color = a_color;\n"
    "    gl_Position = vec4(a_pos.x / u_screen.x * 2.0 - 1.0, 1.0 - a_pos.y / u_screen.y * 2.0, 0.0, 1.0);\n"
    "}\n";

// The gamer tags': as that, with a depth of its own.
const char* const kTagVertexBody =
    "IN vec3 a_pos;\n"
    "IN vec2 a_uv;\n"
    "IN vec4 a_color;\n"
    "OUT vec2 v_uv;\n"
    "OUT vec4 v_color;\n"
    "uniform vec2 u_screen;\n"
    "void main() {\n"
    "    v_uv = a_uv;\n"
    "    v_color = a_color;\n"
    "    gl_Position = vec4(a_pos.x / u_screen.x * 2.0 - 1.0, 1.0 - a_pos.y / u_screen.y * 2.0, a_pos.z, 1.0);\n"
    "}\n";

const char* const kFragmentBody =
    "IN vec2 v_uv;\n"
    "IN vec4 v_color;\n"
    "uniform sampler2D u_atlas;\n"
    "void main() { FRAG_COLOR = v_color * TEX(u_atlas, v_uv); }\n";  // (the atlas is white but for the logo)

// The panels' and the menu's: as that, but where u is kBigU on, the big fonts' texture (both read
// every time, the right one kept: the smaller copies are picked the same either way). With none of
// them in the batch u_big is the atlas's unit too.
const char* const kPanelFragmentBody =
    "IN vec2 v_uv;\n"
    "IN vec4 v_color;\n"
    "uniform sampler2D u_atlas;\n"
    "uniform sampler2D u_big;\n"
    "void main() {\n"
    "    vec4 a = TEX(u_atlas, v_uv);\n"
    "    vec4 b = TEX(u_big, v_uv - vec2(2.0, 0.0));\n"
    "    FRAG_COLOR = v_color * mix(a, b, step(1.5, v_uv.x));\n"
    "}\n";

// The same shader in the three GLSL dialects a game context might accept (core 3.2+, 3.0/3.1,
// and 2.x compatibility); the first one that compiles wins.
struct ShaderDialect {
    const char* vertexHeader;
    const char* fragmentHeader;
};
const ShaderDialect kDialects[] = {
    { "#version 150\n#define IN in\n#define OUT out\n",
      "#version 150\n#define IN in\n#define TEX texture\nout vec4 o_color;\n#define FRAG_COLOR o_color\n" },
    { "#version 130\n#define IN in\n#define OUT out\n",
      "#version 130\n#define IN in\n#define TEX texture\nout vec4 o_color;\n#define FRAG_COLOR o_color\n" },
    { "#version 120\n#define IN attribute\n#define OUT varying\n",
      "#version 120\n#define IN varying\n#define TEX texture2D\n#define FRAG_COLOR gl_FragColor\n" },
};

struct Vertex {
    float    x, y, u, v;
    uint32_t color;  // RGBA bytes
};

struct GpuResources {
    HGLRC  context = nullptr;
    bool   failed  = false;
    GLuint program = 0, vao = 0, vbo = 0, texture = 0;
    GLint  screenUniform = -1, atlasUniform = -1, bigUniform = -1;
    GLuint bigTexture = 0;               // the panels' big fonts (BuildBigFonts)
    bool   bigTried = false;
    GLuint backdrop = 0;                // the game's picture under the menu (Config::menuOpacity)
    int    backdropW = 0, backdropH = 0;
    bool   tagsFailed = false;           // the gamer tags' own (EnsureTagResources)
    GLuint tagProgram = 0, tagVao = 0, tagVbo = 0;
    GLint  tagScreen = -1, tagAtlas = -1;
};
GpuResources g_gpu;

bool Compiled(GLuint shader)
{
    GLint status = 0;
    g_gl.GetShaderiv(shader, kCompileStatus, &status);
    return status != 0;
}

GLuint CompileProgram(const char* vertexBody = kVertexBody, const char* what = "ready", const char* fragmentBody = kFragmentBody)
{
    for (const ShaderDialect& dialect : kDialects) {
        const char* vertexSource[] = { dialect.vertexHeader, vertexBody };
        const char* fragmentSource[] = { dialect.fragmentHeader, fragmentBody };
        const GLuint vs = g_gl.CreateShader(kVertexShader);
        const GLuint fs = g_gl.CreateShader(kFragmentShader);
        g_gl.ShaderSource(vs, 2, vertexSource, nullptr);
        g_gl.ShaderSource(fs, 2, fragmentSource, nullptr);
        g_gl.CompileShader(vs);
        g_gl.CompileShader(fs);

        GLuint program = 0;
        if (Compiled(vs) && Compiled(fs)) {
            program = g_gl.CreateProgram();
            g_gl.AttachShader(program, vs);
            g_gl.AttachShader(program, fs);
            g_gl.BindAttribLocation(program, 0, "a_pos");
            g_gl.BindAttribLocation(program, 1, "a_uv");
            g_gl.BindAttribLocation(program, 2, "a_color");
            g_gl.LinkProgram(program);
            GLint linked = 0;
            g_gl.GetProgramiv(program, kLinkStatus, &linked);
            if (!linked) {
                g_gl.DeleteProgram(program);
                program = 0;
            }
        }
        g_gl.DeleteShader(vs);  // freed together with the program
        g_gl.DeleteShader(fs);
        if (program) {
            Log("overlay: %s (GLSL %.11s)", what, dialect.vertexHeader + 1);
            return program;
        }
    }
    return 0;
}

// Creates (or recreates, after a context change) everything the panel draws with.
bool EnsureResources(float scale)
{
    const HGLRC context = g_gl.GetCurrentContext();
    if (context != g_gpu.context) {
        // New context: the old objects belonged to the old one.
        g_gpu = GpuResources{};
        g_gpu.context = context;
        g_atlasScale = 0;
        for (Font& f : g_bigFonts)  // (their texture was the old context's)
            f = Font{};
    }
    if (g_gpu.failed)
        return false;

    if (!g_gpu.program) {
        // (Without the big fonts' texture where that won't compile: their text stretched, as before.)
        g_gpu.program = CompileProgram(kVertexBody, "ready", kPanelFragmentBody);
        if (!g_gpu.program)
            g_gpu.program = CompileProgram();
        if (!g_gpu.program) {
            Log("overlay: could not compile the panel shader; settings panel disabled");
            g_gpu.failed = true;
            return false;
        }
        g_gpu.screenUniform = g_gl.GetUniformLocation(g_gpu.program, "u_screen");
        g_gpu.atlasUniform  = g_gl.GetUniformLocation(g_gpu.program, "u_atlas");
        g_gpu.bigUniform    = g_gl.GetUniformLocation(g_gpu.program, "u_big");
    }
    if (!g_gpu.vao) {
        g_gl.GenVertexArrays(1, &g_gpu.vao);
        g_gl.GenBuffers(1, &g_gpu.vbo);
        g_gl.BindVertexArray(g_gpu.vao);
        g_gl.BindBuffer(kArrayBuffer, g_gpu.vbo);
        g_gl.VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<const void*>(offsetof(Vertex, x)));
        g_gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<const void*>(offsetof(Vertex, u)));
        g_gl.VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), reinterpret_cast<const void*>(offsetof(Vertex, color)));
        g_gl.EnableVertexAttribArray(0);
        g_gl.EnableVertexAttribArray(1);
        g_gl.EnableVertexAttribArray(2);
    }
    if (!g_gpu.texture)
        g_gl.GenTextures(1, &g_gpu.texture);
    if (std::fabs(scale - g_atlasScale) > 0.01f && !BuildAtlas(g_gpu.texture, scale)) {
        Log("overlay: could not build the font atlas; settings panel disabled");
        g_gpu.failed = true;
        return false;
    }
    if (!g_gpu.bigTried) {
        g_gpu.bigTried = true;
        if (g_gpu.bigUniform >= 0 && g_gl.ActiveTexture) {
            g_gl.GenTextures(1, &g_gpu.bigTexture);
            if (!BuildBigFonts(g_gpu.bigTexture))
                for (Font& f : g_bigFonts)
                    f = Font{};
        }
    }
    return true;
}

// ===========================================================================
// Drawing primitives (pixel coordinates, top-left origin)
// ===========================================================================
std::vector<Vertex> g_batch;

uint32_t Rgba(int r, int g, int b, float a)
{
    const uint32_t alpha = static_cast<uint32_t>(Clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
    return static_cast<uint32_t>(r) | static_cast<uint32_t>(g) << 8 | static_cast<uint32_t>(b) << 16 | alpha << 24;
}
uint32_t White(float a) { return Rgba(255, 255, 255, a); }
uint32_t Gray(int level, float a = 1.0f) { return Rgba(level, level, level, a); }
// Colour theme: by default black and red. Near-black panels with a red glow rising from the bottom left
// and a red outline, red for whatever is on or selected, white text. The red and the black are the
// menu's two colours (OTHER tab: Config::menuColor, menuDark): every red of the menu is drawn as that
// red in the main colour (Accent), every near black as that black in the dark colour (Dark).
// One of the default theme's reds (r well over g and b), in the main colour: as bright (r against the
// theme's red, 206) and as washed toward white (g over the red's 18).
uint32_t Accent(int r, int g, int b, float a)
{
    (void)b;
    const double s = r / 206.0, w = Clamp((g - 18) / 237.0, 0.0, 1.0);
    const auto C = [&](int m) { const double v = m * s; return ClampByte(v + (255.0 - v) * w); };
    return Rgba(C(g_themeMain.r), C(g_themeMain.g), C(g_themeMain.b), a);
}
int AccentC(int r, int g, int b, int channel)
{
    const uint32_t c = Accent(r, g, b, 1.0f);
    return static_cast<int>((c >> (8 * channel)) & 0xFF);
}
// One of the default theme's near blacks and dark greys, in the dark colour: shifted as black is.
uint32_t Dark(int r, int g, int b, float a)
{
    return Rgba(ClampByte(r + g_themeDark.r - 14), ClampByte(g + g_themeDark.g - 14), ClampByte(b + g_themeDark.b - 16), a);
}
uint32_t kPanelColor, kPanelSolid, kBoxColor, kBoxSolid, kAccent, kAccentHot, kAccentDeep, kBorder, kTrack, kSection;
const uint32_t kLine       = Rgba(255, 255, 255, 0.10f); // separators
const uint32_t kOutline    = Rgba(118, 118, 124, 1.0f);  // idle outlines: value boxes, checkboxes
const uint32_t kLabel      = Rgba(232, 232, 234, 1.0f);
const uint32_t kDim        = Rgba(116, 116, 122, 1.0f);
const uint32_t kInfo       = Rgba(150, 150, 156, 1.0f);  // the readout under the settings
// The theme's colours from the settings, once a frame.
void ApplyTheme(const Config& cfg)
{
    g_themeMain = RgbOfHex(cfg.menuColor);
    g_themeEnd = RgbOfHex(cfg.menuDark);
    // (A light second colour still makes dark panels: scaled down to at most 48.)
    const int most = std::max(g_themeEnd.r, std::max(g_themeEnd.g, g_themeEnd.b));
    const double k = most > 48 ? 48.0 / most : 1.0;
    g_themeDark = { ClampByte(g_themeEnd.r * k), ClampByte(g_themeEnd.g * k), ClampByte(g_themeEnd.b * k) };
    kPanelColor = Dark(14, 14, 16, 0.97f);
    kPanelSolid = Dark(14, 14, 16, 1.0f);
    kBoxColor   = Dark(8, 8, 10, 0.95f);   // the settings' box
    kBoxSolid   = Dark(8, 8, 10, 1.0f);
    kAccent     = Accent(206, 18, 26, 1.0f);  // on, selected, primary
    kAccentHot  = Accent(236, 44, 50, 1.0f);
    // The far end of a gradient: the main colour most of the way to the dark one (red to near black).
    kAccentDeep = Rgba(ClampByte(g_themeMain.r * 0.45 + g_themeEnd.r * 0.55), ClampByte(g_themeMain.g * 0.45 + g_themeEnd.g * 0.55),
                       ClampByte(g_themeMain.b * 0.45 + g_themeEnd.b * 0.55), 1.0f);
    kBorder     = Accent(200, 16, 24, 0.95f);  // panel outline
    kTrack      = Accent(168, 16, 24, 1.0f);   // slider track
    kSection    = Accent(236, 38, 44, 1.0f);   // section headings
}
const bool g_themeReady = (ApplyTheme(Config{}), true);

void Quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t color)
{
    const Vertex a{ x0, y0, u0, v0, color }, b{ x1, y0, u1, v0, color };
    const Vertex c{ x1, y1, u1, v1, color }, d{ x0, y1, u0, v1, color };
    g_batch.insert(g_batch.end(), { a, b, c, a, c, d });
}

// The menu's logo at (x, y), its flag and "MXS" in the menu's two colours (g_logoRedAll / Lit).
void DrawLogo(float x, float y, float alpha)
{
    const auto Draw = [&](const AtlasImage& m, uint32_t color) {
        if (m.valid)
            Quad(x, y, x + m.w, y + m.h, m.u0, m.v0, m.u1, m.v1, color);
    };
    Draw(g_logo, White(alpha));
    Draw(g_logoRedAll, Rgba(g_themeEnd.r, g_themeEnd.g, g_themeEnd.b, alpha));
    Draw(g_logoRedLit, Rgba(g_themeMain.r, g_themeMain.g, g_themeMain.b, alpha));
}

// The same, leant over (italic): the top edge slant x its height further right than the bottom edge,
// about the middle at mid (a line's middle: the text keeps its place).
void SlantedQuad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t color, float slant, float mid)
{
    const float top = slant * (mid - y0), bottom = slant * (mid - y1);
    const Vertex a{ x0 + top, y0, u0, v0, color }, b{ x1 + top, y0, u1, v0, color };
    const Vertex c{ x1 + bottom, y1, u1, v1, color }, d{ x0 + bottom, y1, u0, v1, color };
    g_batch.insert(g_batch.end(), { a, b, c, a, c, d });
}

// A quad with a colour at each corner (top left, top right, bottom right, bottom left), all from the
// atlas's solid block.
void ShadedQuad(float x0, float y0, float x1, float y1, uint32_t c00, uint32_t c10, uint32_t c11, uint32_t c01)
{
    const float u = 4.0f / kAtlasSize;
    const Vertex a{ x0, y0, u, u, c00 }, b{ x1, y0, u, u, c10 };
    const Vertex c{ x1, y1, u, u, c11 }, d{ x0, y1, u, u, c01 };
    g_batch.insert(g_batch.end(), { a, b, c, a, c, d });
}

void GradientH(float x, float y, float w, float h, uint32_t left, uint32_t right)
{
    if (w > 0 && h > 0)
        ShadedQuad(std::round(x), std::round(y), std::round(x + w), std::round(y + h), left, right, right, left);
}

void GradientV(float x, float y, float w, float h, uint32_t top, uint32_t bottom)
{
    if (w > 0 && h > 0)
        ShadedQuad(std::round(x), std::round(y), std::round(x + w), std::round(y + h), top, top, bottom, bottom);
}

// A soft glow of (r, g, b): maxAlpha at (cx, cy), fading out over the radii.
struct GlowSpec {
    float cx, cy, rx, ry;
    int   r, g, b;
    float maxAlpha;
    uint32_t At(float px, float py) const
    {
        const float dx = (px - cx) / rx, dy = (py - cy) / ry;
        const float t = Clamp(1.0f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f);
        return Rgba(r, g, b, maxAlpha * t * t * (3.0f - 2.0f * t));
    }
};

// The glow over a rectangle.
void Glow(float x, float y, float w, float h, const GlowSpec& glow)
{
    if (w <= 0 || h <= 0)
        return;
    const int nx = static_cast<int>(Clamp(w / 40.0f, 2.0f, 48.0f)), ny = static_cast<int>(Clamp(h / 40.0f, 1.0f, 32.0f));
    const auto At = [&](float px, float py) { return glow.At(px, py); };
    for (int j = 0; j < ny; ++j) {
        const float y0 = y + h * j / ny, y1 = y + h * (j + 1) / ny;
        for (int i = 0; i < nx; ++i) {
            const float x0 = x + w * i / nx, x1 = x + w * (i + 1) / nx;
            ShadedQuad(x0, y0, x1, y1, At(x0, y0), At(x1, y0), At(x1, y1), At(x0, y1));
        }
    }
}

// Parts of the batch drawn only inside a rectangle (the scrolled settings list): [begin, end).
struct ClipRange {
    size_t begin, end;
    float  x, y, w, h;
};
std::vector<ClipRange> g_clips;

// A light sweeping across the logo's "Remastered" (drawn over the logo at x, y): a soft, slanted
// band of white through its silhouette, left to right, now and then. Only while the menu is drawn:
// a few triangles, nothing else.
constexpr double kSweepEvery   = 6.0;  // s from one sweep to the next
constexpr double kSweepLasts   = 1.3;  // s it takes to cross
constexpr double kSweepFirstAt = 0.8;  // s after the menu opens
// (scale: the logo drawn that much of its atlas size - the standings' credit draws it smaller.)
void LogoSweep(float x, float y, double sinceOpen, float scale = 1.0f)
{
    const AtlasImage& m = g_logoShine;
    // (For automated tests: held this far across, 0..1.)
    static const double testAt = [] {
        char text[16] = "";
        return GetEnvironmentVariableA("MXCAM_TEST_LOGO_SWEEP", text, sizeof text) > 0 ? atof(text) : -1.0;
    }();
    if (!m.valid || (testAt < 0 && sinceOpen < kSweepFirstAt))
        return;
    const double t = std::fmod(sinceOpen - kSweepFirstAt, kSweepEvery);
    if (testAt < 0 && t >= kSweepLasts)
        return;
    double p = testAt >= 0 ? testAt : t / kSweepLasts;
    p = p * p * (3.0 - 2.0 * p);  // eased in and out
    const float w = m.w * scale, h = m.h * scale;
    // Only over the rows of "Remastered" (under "MXS"): the band sized to them.
    const float top = y + g_logoShineY0 * scale, bottom = y + g_logoShineY1 * scale, rows = bottom - top;
    const float slant = rows * 0.75f;  // the band leans forward: its top ahead of its bottom
    const float half = rows * 1.15f;   // half its width, the soft edges included
    // From wholly left of "Remastered" to wholly right of it.
    const float from = x - half - slant, to = x + w + half;
    const float centre = from + static_cast<float>(p) * (to - from);
    // (Each corner's texel is where it is on the logo: the silhouette lines up with the logo's.)
    const auto Corner = [&](float sx, float sy, float alpha) {
        const float u = m.u0 + (sx - x) / w * (m.u1 - m.u0), v = m.v0 + (sy - y) / h * (m.v1 - m.v0);
        return Vertex{ sx, sy, u, v, White(alpha) };
    };
    const auto Piece = [&](float left, float right, float alphaLeft, float alphaRight) {
        const Vertex bl = Corner(left, bottom, alphaLeft), br = Corner(right, bottom, alphaRight);
        const Vertex tr = Corner(right + slant, top, alphaRight), tl = Corner(left + slant, top, alphaLeft);
        g_batch.insert(g_batch.end(), { tl, tr, br, tl, br, bl });
    };
    const size_t begin = g_batch.size();
    const float peak = 0.95f, core = half * 0.22f;
    Piece(centre - half, centre - core, 0.0f, peak);
    Piece(centre - core, centre + core, peak, peak);
    Piece(centre + core, centre + half, peak, 0.0f);
    g_clips.push_back({ begin, g_batch.size(), x, top, w, rows });  // (nothing past the logo's edges)
}

void Segment(float x0, float y0, float x1, float y1, float w, uint32_t color);  // (with the dab indicator, below)

// A chevron (an arrow head) centred at (x, y): dir 0 left, 1 right, 2 up, 3 down.
void Chevron(float x, float y, float size, int dir, float width, uint32_t color)
{
    const float a = size;  // (the arrow is size wide, twice that tall)
    switch (dir) {
    case 0:
        Segment(x + a * 0.5f, y - size, x - a * 0.5f, y, width, color);
        Segment(x - a * 0.5f, y, x + a * 0.5f, y + size, width, color);
        break;
    case 1:
        Segment(x - a * 0.5f, y - size, x + a * 0.5f, y, width, color);
        Segment(x + a * 0.5f, y, x - a * 0.5f, y + size, width, color);
        break;
    case 2:
        Segment(x - size, y + a * 0.5f, x, y - a * 0.5f, width, color);
        Segment(x, y - a * 0.5f, x + size, y + a * 0.5f, width, color);
        break;
    default:
        Segment(x - size, y - a * 0.5f, x, y + a * 0.5f, width, color);
        Segment(x, y + a * 0.5f, x + size, y - a * 0.5f, width, color);
        break;
    }
}

void Rect(float x, float y, float w, float h, uint32_t color)
{
    if (w <= 0 || h <= 0)
        return;
    const float u = 4.0f / kAtlasSize;  // middle of the solid block
    Quad(std::round(x), std::round(y), std::round(x + w), std::round(y + h), u, u, u, u, color);
}

constexpr float kDiscU0 = static_cast<float>(kDiscX) / kAtlasSize;
constexpr float kDiscV0 = static_cast<float>(kDiscY) / kAtlasSize;
constexpr float kDiscU1 = static_cast<float>(kDiscX + kDiscSize) / kAtlasSize;
constexpr float kDiscV1 = static_cast<float>(kDiscY + kDiscSize) / kAtlasSize;
constexpr float kDiscUM = (kDiscU0 + kDiscU1) * 0.5f;
constexpr float kDiscVM = (kDiscV0 + kDiscV1) * 0.5f;

void Disc(float cx, float cy, float r, uint32_t color)
{
    Quad(cx - r, cy - r, cx + r, cy + r, kDiscU0, kDiscV0, kDiscU1, kDiscV1, color);
}

// Rectangle with anti-aliased rounded corners cut from the disc.
void RoundedRect(float x, float y, float w, float h, float r, uint32_t color)
{
    r = std::floor(std::fmin(r, std::fmin(w, h) * 0.5f));
    Quad(x, y, x + r, y + r, kDiscU0, kDiscV0, kDiscUM, kDiscVM, color);
    Quad(x + w - r, y, x + w, y + r, kDiscUM, kDiscV0, kDiscU1, kDiscVM, color);
    Quad(x, y + h - r, x + r, y + h, kDiscU0, kDiscVM, kDiscUM, kDiscV1, color);
    Quad(x + w - r, y + h - r, x + w, y + h, kDiscUM, kDiscVM, kDiscU1, kDiscV1, color);
    Rect(x + r, y, w - 2 * r, h, color);
    Rect(x, y + r, r, h - 2 * r, color);
    Rect(x + w - r, y + r, r, h - 2 * r, color);
}

// The glow over a rounded rectangle's inside (its rounded corners cut from the disc, as RoundedRect's).
void GlowRounded(float x, float y, float w, float h, float r, const GlowSpec& glow)
{
    r = std::floor(std::fmin(r, std::fmin(w, h) * 0.5f));
    Glow(x + r, y, w - 2 * r, h, glow);
    Glow(x, y + r, r, h - 2 * r, glow);
    Glow(x + w - r, y + r, r, h - 2 * r, glow);
    const auto Corner = [&](float x0, float y0, float u0, float v0, float u1, float v1) {
        const float x1 = x0 + r, y1 = y0 + r;
        const Vertex a{ x0, y0, u0, v0, glow.At(x0, y0) }, b{ x1, y0, u1, v0, glow.At(x1, y0) };
        const Vertex c{ x1, y1, u1, v1, glow.At(x1, y1) }, d{ x0, y1, u0, v1, glow.At(x0, y1) };
        g_batch.insert(g_batch.end(), { a, b, c, a, c, d });
    };
    Corner(x, y, kDiscU0, kDiscV0, kDiscUM, kDiscVM);
    Corner(x + w - r, y, kDiscUM, kDiscV0, kDiscU1, kDiscVM);
    Corner(x, y + h - r, kDiscU0, kDiscVM, kDiscUM, kDiscV1);
    Corner(x + w - r, y + h - r, kDiscUM, kDiscVM, kDiscU1, kDiscV1);
}

// A rounded rectangle shaded top to bottom (its corners cut from the disc, as RoundedRect's). The
// buttons' fill: drawn square inside their rounded border, its corners showed past the border's curve -
// each corner looked cut off.
void GradientRounded(float x, float y, float w, float h, float r, uint32_t top, uint32_t bottom)
{
    if (w <= 0 || h <= 0)
        return;
    r = std::floor(std::fmin(r, std::fmin(w, h) * 0.5f));
    const auto At = [&](float py) {
        const float t = Clamp((py - y) / h, 0.0f, 1.0f);
        uint32_t out = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            const float a = static_cast<float>((top >> shift) & 0xFF), b = static_cast<float>((bottom >> shift) & 0xFF);
            out |= static_cast<uint32_t>(a + (b - a) * t + 0.5f) << shift;
        }
        return out;
    };
    GradientV(x + r, y, w - 2 * r, h, top, bottom);
    GradientV(x, y + r, r, h - 2 * r, At(y + r), At(y + h - r));
    GradientV(x + w - r, y + r, r, h - 2 * r, At(y + r), At(y + h - r));
    const auto Corner = [&](float x0, float y0, float u0, float v0, float u1, float v1) {
        const float x1 = x0 + r, y1 = y0 + r;
        const Vertex a{ x0, y0, u0, v0, At(y0) }, b{ x1, y0, u1, v0, At(y0) };
        const Vertex c{ x1, y1, u1, v1, At(y1) }, d{ x0, y1, u0, v1, At(y1) };
        g_batch.insert(g_batch.end(), { a, b, c, a, c, d });
    };
    if (r <= 0)
        return;
    Corner(x, y, kDiscU0, kDiscV0, kDiscUM, kDiscVM);
    Corner(x + w - r, y, kDiscUM, kDiscV0, kDiscU1, kDiscVM);
    Corner(x, y + h - r, kDiscU0, kDiscVM, kDiscUM, kDiscV1);
    Corner(x + w - r, y + h - r, kDiscUM, kDiscVM, kDiscU1, kDiscV1);
}

float LineHeight(FontId font) { return g_fonts[font].lineHeight; }

float TextWidth(FontId font, const char* text, float tracking)
{
    float width = 0;
    int count = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p, ++count)
        width += g_fonts[font].glyphs[*p].advance;
    return count ? width + tracking * (count - 1) : 0;
}

constexpr int kMaxWrapLines = 6;
constexpr int kWrapLineSize = 160;

// Splits text into lines no wider than width, breaking at spaces. Returns the line count.
int WrapText(FontId font, const char* text, float width, char (&lines)[kMaxWrapLines][kWrapLineSize])
{
    int count = 0;
    while (*text && count < kMaxWrapLines) {
        char* line = lines[count++];
        size_t length = 0;
        while (*text) {
            const char* end = text;
            while (*end && *end != ' ')
                ++end;
            const size_t word = static_cast<size_t>(end - text);
            const size_t joined = length + (length ? 1 : 0) + word;
            if (joined >= kWrapLineSize)
                break;
            char candidate[kWrapLineSize];
            snprintf(candidate, sizeof candidate, "%.*s%s%.*s", static_cast<int>(length), line, length ? " " : "",
                     static_cast<int>(word), text);
            if (length && TextWidth(font, candidate, 0) > width)
                break;  // the word starts the next line
            memcpy(line, candidate, joined + 1);
            length = joined;
            text = *end ? end + 1 : end;
        }
        line[length] = '\0';
    }
    return count;
}

void Text(FontId font, float x, float y, const char* text, uint32_t color, float tracking)
{
    float pen = x;
    y = std::round(y);
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        const Glyph& g = g_fonts[font].glyphs[*p];
        if (g.valid && *p != ' ') {
            const float gx = std::round(pen + g.bearing);
            Quad(gx, y, gx + g.width, y + g.height, g.u0, g.v0, g.u1, g.v1, color);
        }
        pen += g.advance + tracking;
    }
}

// ===========================================================================
// Panel state, input and window subclass
// ===========================================================================
enum class RowKind { Slider, Toggle, Choice, Key, Pad, Colors };

struct RowDef {
    int              tab;
    const char*      section;   // starts a new section when set
    const char*      label;
    RowKind          kind;
    double Config::* number;    // Slider
    bool Config::*   flag;      // Toggle / Choice of two
    double           min, max, step;
    double           display;   // multiplier for the shown value (e.g. fraction -> %)
    int              decimals;
    const char*      unit;
    const char*      zeroText;  // shown instead of the minimum, e.g. "Off"
    const char*      offText;   // Choice: the first two options
    const char*      onText;
    bool             customOnly;  // only does something with the custom camera
    int Config::*    key = nullptr;  // Key: a virtual-key code, picked by pressing the key
    const char*      help = nullptr; // shown beside the panel while the row is selected / under the mouse
    bool             locked = false; // work in progress: drawn dimmed and can't be changed
    const char*      badge = nullptr; // a small tag after the label ("COMING SOON")
    int Config::*    option = nullptr;     // Choice of three or four: 0 / 1 / 2 (/ 3), instead of flag
    const char*      thirdText = nullptr;  // its third option
    const char*      fourthText = nullptr; // and fourth, if it has one
    const char*      fifthText = nullptr;  // and fifth
    const char* const* names = nullptr;    // or a whole list (ChoiceList: a dropdown), nameCount long
    int              nameCount = 0;
    int Config::*    color = nullptr;      // Colors: two colours (0xRRGGBB), a gradient between them
    int Config::*    color2 = nullptr;
    double Config::* sideNumber = nullptr; // Slider: what it sets instead with the helmet camera on a side mount
    double Config::* chestNumber = nullptr; // and on the chest mount
    bool             clock = false;          // Slider: hours, shown as a time of day (HH:MM)
    int              column = -1;            // starts this column of its tab (later rows follow it)
    int Config::*    pad = nullptr;          // Pad: a gamepad::Control, picked by pressing it
    bool             dropdown = false;       // Choice: shown as a dropdown list (picked from it) instead of < VALUE >
    bool             child = false;          // a setting of the row above it: its label set in, a faint line down to it

    RowDef Col(int index) const
    {
        RowDef def = *this;
        def.column = index;
        return def;
    }
    RowDef Side(double Config::* field) const
    {
        RowDef def = *this;
        def.sideNumber = field;
        return def;
    }
    RowDef Chest(double Config::* field) const
    {
        RowDef def = *this;
        def.chestNumber = field;
        return def;
    }

    RowDef Help(const char* text) const
    {
        RowDef def = *this;
        def.help = text;
        return def;
    }
    RowDef Dropdown() const
    {
        RowDef def = *this;
        def.dropdown = true;
        return def;
    }
    RowDef Child() const
    {
        RowDef def = *this;
        def.child = true;
        return def;
    }
    RowDef Locked() const
    {
        RowDef def = *this;
        def.locked = true;
        return def;
    }
    RowDef Badge(const char* text) const
    {
        RowDef def = *this;
        def.badge = text;
        return def;
    }
    RowDef Clock() const
    {
        RowDef def = *this;
        def.clock = true;
        return def;
    }
};

RowDef Slider(int tab, const char* section, const char* label, double Config::* field, double min, double max,
              double step, double display, int decimals, const char* unit, const char* zeroText = nullptr,
              bool customOnly = false)
{
    return { tab, section, label, RowKind::Slider, field, nullptr, min, max, step, display, decimals, unit,
             zeroText, nullptr, nullptr, customOnly };
}

RowDef Toggle(int tab, const char* section, const char* label, bool Config::* flag, bool customOnly = false)
{
    return { tab, section, label, RowKind::Toggle, nullptr, flag, 0, 1, 1, 1, 0, "", nullptr, nullptr, nullptr, customOnly };
}

RowDef Choice(int tab, const char* section, const char* label, bool Config::* flag, const char* offText, const char* onText)
{
    return { tab, section, label, RowKind::Choice, nullptr, flag, 0, 1, 1, 1, 0, "", nullptr, offText, onText, false };
}

RowDef Choice3(int tab, const char* section, const char* label, int Config::* option, const char* first,
               const char* second, const char* third)
{
    RowDef def = Choice(tab, section, label, nullptr, first, second);
    def.option = option;
    def.thirdText = third;
    return def;
}

RowDef Choice2(int tab, const char* section, const char* label, int Config::* option, const char* first, const char* second)
{
    RowDef def = Choice(tab, section, label, nullptr, first, second);
    def.option = option;
    return def;
}

RowDef Choice4(int tab, const char* section, const char* label, int Config::* option, const char* first,
               const char* second, const char* third, const char* fourth)
{
    RowDef def = Choice3(tab, section, label, option, first, second, third);
    def.fourthText = fourth;
    return def;
}

// Colours: hue (0..1), saturation, value <-> 0xRRGGBB.
int HsvToHex(double h, double s, double v)
{
    h = (h - std::floor(h)) * 6.0;
    const int i = static_cast<int>(h) % 6;
    const double f = h - std::floor(h), p = v * (1 - s), q = v * (1 - s * f), u = v * (1 - s * (1 - f));
    double r = v, g = u, b = p;
    switch (i) {
    case 1: r = q; g = v; b = p; break;
    case 2: r = p; g = v; b = u; break;
    case 3: r = p; g = q; b = v; break;
    case 4: r = u; g = p; b = v; break;
    case 5: r = v; g = p; b = q; break;
    default: break;
    }
    const auto B = [](double c) { return static_cast<int>(std::lround(Clamp(c, 0.0, 1.0) * 255.0)); };
    return B(r) << 16 | B(g) << 8 | B(b);
}
void HexToHsv(int rgb, double& h, double& s, double& v)
{
    const double r = ((rgb >> 16) & 0xFF) / 255.0, g = ((rgb >> 8) & 0xFF) / 255.0, b = (rgb & 0xFF) / 255.0;
    const double most = std::max(r, std::max(g, b)), least = std::min(r, std::min(g, b)), d = most - least;
    v = most;
    s = most > 0 ? d / most : 0;
    if (d <= 0)
        return;  // (grey: the hue as it was)
    h = most == r ? (g - b) / d : most == g ? 2 + (b - r) / d : 4 + (r - g) / d;
    h /= 6.0;
    if (h < 0)
        h += 1.0;
}
uint32_t RgbaOfHex(int rgb, float a = 1.0f) { return Rgba((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, a); }

// Two colours (0xRRGGBB), shown as a gradient between two swatches; a click on one picks it (ColorPicker).
RowDef ColorsRow(int tab, const char* section, const char* label, int Config::* first, int Config::* second)
{
    RowDef def = Choice(tab, section, label, nullptr, "", "");
    def.kind = RowKind::Colors;
    def.color = first;
    def.color2 = second;
    return def;
}

// A choice from a list, in a dropdown.
RowDef ChoiceList(int tab, const char* section, const char* label, int Config::* option, const char* const* names, int count)
{
    RowDef def = Choice(tab, section, label, nullptr, names[0], names[1]);
    def.option = option;
    def.names = names;
    def.nameCount = count;
    def.dropdown = true;
    return def;
}

// A choice's options, by name.
std::vector<const char*> OptionNames(const RowDef& d)
{
    if (d.names)
        return std::vector<const char*>(d.names, d.names + d.nameCount);
    std::vector<const char*> names{ d.offText, d.onText };
    if (d.option) {
        for (const char* more : { d.thirdText, d.fourthText, d.fifthText }) {
            if (!more)
                break;
            names.push_back(more);
        }
    }
    return names;
}

RowDef Choice5(int tab, const char* section, const char* label, int Config::* option, const char* first,
               const char* second, const char* third, const char* fourth, const char* fifth)
{
    RowDef def = Choice4(tab, section, label, option, first, second, third, fourth);
    def.fifthText = fifth;
    return def;
}

// The field a slider sets: per helmet camera mount where it has them.
double Config::* SliderField(const RowDef& def, const Config& cfg)
{
    if (def.chestNumber && cfg.replayMount == 3)
        return def.chestNumber;
    if (def.sideNumber && (cfg.replayMount == 1 || cfg.replayMount == 2))
        return def.sideNumber;
    return def.number;
}

RowDef KeyRow(int tab, const char* section, const char* label, int Config::* key)
{
    return { tab, section, label, RowKind::Key, nullptr, nullptr, 0, 1, 1, 1, 0, "", nullptr, nullptr, nullptr, false, key };
}

RowDef PadRow(int tab, const char* section, const char* label, int Config::* control)
{
    RowDef def = KeyRow(tab, section, label, nullptr);
    def.kind = RowKind::Pad;
    def.pad = control;
    return def;
}

const char* const kTabs[] = { "GAMEPLAY", "CAMERA", "GRAPHICS", "WEATHER", "REPLAY", "KEYBINDS", "SOUNDS", "OTHER", "SETUPS", "EXPERIMENTAL" };
constexpr int kTabGameplay = 0, kTabFirstPerson = 1, kTabGraphics = 2, kTabWeather = 3, kTabReplay = 4, kTabKeybinds = 5,
              kTabSounds = 6, kTabOther = 7, kTabSetups = 8,  // (SETUPS: no rows of its own - the game's setups, setups.h)
              kTabExperimental = 9;
constexpr int kTabCount = static_cast<int>(sizeof kTabs / sizeof kTabs[0]);
// Preset codes (config.cpp) number their tab themselves - 0 the first person camera's, 1 the
// graphics' - as they always have (codes already shared keep loading), whatever order the menu's
// tabs are in.
int CodeOfTab(int tab) { return tab == kTabFirstPerson ? 0 : tab == kTabGraphics ? 1 : -1; }
int TabOfCode(int code) { return code == 0 ? kTabFirstPerson : code == 1 ? kTabGraphics : -1; }

// Each tab's rows, column by column (.Col starts the next one).
const RowDef kRows[] = {
    // ======== CAMERA (third person, then the first person mod) ========
    Slider(kTabFirstPerson, "THIRD PERSON",    "Hill tilt",            &Config::hillTilt,         0.0,   1.0,  0.01, 100.0, 0, "%", "Off")
        .Help("Tilts the game's third-person camera up when you ride up a steep hill, so you see up the slope "
              "instead of into it. It eases in once you've been climbing a moment (not on a jump's face) and "
              "levels out again over the top. More tilts further (at 100% about as much as the hill climbs, "
              "up to 25\xB0), never so far that your rider drops off the bottom of the screen. Works with the "
              "first person mod on or off. Off: the game's camera as it is.")
        .Col(0),
    Toggle(kTabFirstPerson, "FIRST PERSON",    "First person mod",     &Config::enabled)
        .Help("The first-person camera mod (its key is on the KEYBINDS tab). Off gives you the game's own "
              "cameras and replays untouched, and only the shaders stay on (and Controller look, if it's "
              "on: it still turns the game's camera)."),
    Choice(kTabFirstPerson, nullptr,           "Camera",               &Config::customCamera, "GAME", "CUSTOM")
        .Help("GAME adjusts the game's own first-person camera (and its 1st Person Angle). CUSTOM builds "
              "the view from your bike instead. The first time, ride a few metres so it can find your bike; "
              "after that it knows it as soon as you spawn."),
    Slider(kTabFirstPerson, nullptr,           "Look-down angle",      &Config::cameraAngleDeg,   -10.0, 30.0, 0.5,  1.0,   1, "\xB0", nullptr, true)
        .Help("Custom camera: how far the view tilts down. Negative tilts it up. (The GAME camera uses "
              "the game's own 1st Person Angle.)"),
    Slider(kTabFirstPerson, "STABILIZATION",   "Horizon lock",         &Config::horizonLock,      0.0,   1.0,  0.01, 100.0, 0, "%", "Off")
        .Help("How much of the bike's lean is removed from the view. 0% leans with the bike, 100% keeps "
              "the horizon level."),
    Slider(kTabFirstPerson, nullptr,           "Pitch lock",           &Config::pitchLock,        0.0,   1.0,  0.01, 100.0, 0, "%", "Off")
        .Help("How much of the bike's nose up / down tilt (wheelies, jump faces) is removed. 0% tilts "
              "with the bike, 100% keeps the view steady."),
    Slider(kTabFirstPerson, nullptr,           "Steadiness",           &Config::steadiness,       0.0,   2.0,  0.01, 100.0, 0, "%", "Off")
        .Help("Keeps the view calm: the quick jolts of the bike (bumps, landings, the suspension diving "
              "under braking) don't reach it. It still eases into a corner's lean or a wheelie, as far as "
              "the locks above let it. Off follows every jolt."),
    Slider(kTabFirstPerson, nullptr,           "Lean limiter",         &Config::leanLimiter,      0.0,   1.0,  0.01, 100.0, 0, "%", "Off")
        .Help("Tones down how much the view swings as you lean forward and back: the camera's move along the "
              "bike and its tilt on it are cut by this much (100%: held where it usually sits). The bike's own "
              "pitching is Pitch lock's, the bumps Steadiness's. Off: as the game moves it."),
    Slider(kTabFirstPerson, nullptr,           "Keep bike in view",    &Config::keepFrontInView,  0.0,   1.0,  0.01, 100.0, 0, "%", "Off")
        .Help("Keeps the front end of your bike on screen, so over jumps and through whips you can see what the "
              "bike is doing. When the front would drop out of the view (landing nose down, a whip, a steep face), "
              "the head tilts down and turns toward it, smoothly; looking ahead as usual otherwise. 50%: the front "
              "fender kept just inside the edge. Higher: kept further into the picture - at 100% in the air the "
              "fender sits half way down the screen, the whole front end in view. Lower: it may drop further out. "
              "Lets go in a crash, and while you look left, right or back."),
    Choice2(kTabFirstPerson, nullptr,          "Keep it in view by",   &Config::keepViewMethod,   "TURNING HEAD", "MOVING CAMERA").Child()
        .Help("How Keep bike in view keeps the front end on screen. Moving camera: your eyes move smoothly back "
              "(up to 60 cm) just as far as the front needs, and forward again after - the field of view stays the "
              "game's, and the head only tilts for what that can't keep (a hard landing nose down). Turning head: "
              "the head tilts down and turns toward it."),
    Slider(kTabFirstPerson, "HEAD POSITION",   "Head forward / back",  &Config::headForward,      -3.0,  3.0,  0.01, 1.0,   2, " m")
        .Help("Moves your eyes forward (+) or back (-) along the bike."),
    Slider(kTabFirstPerson, nullptr,           "Head height",          &Config::headHeight,       -3.0,  3.0,  0.01, 1.0,   2, " m")
        .Help("Moves your eyes up (+) or down (-)."),
    Slider(kTabFirstPerson, nullptr,           "Arm fade",             &Config::armFade,          0.0,   1.0,  0.01,   100.0, 0, "%", "Off")
        .Help("Fades your arms out from the shoulders down, in first person, so with a high FOV your "
              "shoulders and arms don't get in the way. More fades further down the arm: at 100% the "
              "upper arm is gone and the fade runs down the forearm to just before the wrist. Your hands "
              "stay, and so does your shadow."),
    Toggle(kTabFirstPerson, nullptr,           "Hide torso & head",    &Config::hideOwnBody)
        .Help("Hides your own rider's torso and head (helmet included), so a high FOV doesn't show "
              "them from the inside. Arms and legs stay, and your shadow keeps them all. Only yours: "
              "other riders keep theirs."),
    Slider(kTabFirstPerson, "CORNERS",         "Look to apex",         &Config::apexLook,         0.0,   1.0,  0.01, 100.0, 0, "%", "Off")
        .Help("In corners the head turns toward the apex, the way the bike is turning: more the "
              "tighter the corner. Higher looks further into the turn (100% looks about a second "
              "down your line, at most 45\xB0). Off at walking pace and in the air.")
        .Col(1),
    Slider(kTabFirstPerson, nullptr,           "Apex turn speed",      &Config::apexSpeed,        0.5,   5.0,  0.5, 1.0,   1, "")
        .Help("How quickly the head turns toward the apex and back to straight ahead after the "
              "corner. It eases in and out gently either way; lower is more gradual: 2.5 takes "
              "about a second to settle, 1 about three. Too low and it lags behind short corners."),
    Slider(kTabFirstPerson, nullptr,           "Anticipation",         &Config::apexAnticipation, 0.0,   0.5,  0.05, 1.0,  2, " s",
           "Work in progress")
        .Help("Work in progress, off for now. It will set how early the head turns: reading where the "
              "corner is going, so it turns in sooner as a corner tightens and comes back to straight "
              "ahead sooner as it opens up on the exit.")
        .Locked(),
    Slider(kTabFirstPerson, "IN THE AIR",      "Looseness",            &Config::airLooseness,     0.0,   1.0,  0.01, 100.0, 0, "%", "Off")
        .Help("In the air only: the view keeps pointing forward while the bike swings left / right "
              "(scrubs, whips), by up to 15\xB0 x this. Off follows the bike tightly.")
        .Col(2),
    Slider(kTabFirstPerson, nullptr,           "Whip lock",            &Config::whipLock,         0.0,   1.0,  0.01, 100.0, 0, "%", "Off")
        .Help("In the air only: holds the view on your direction of travel, horizon level, at your "
              "normal look-down angle, while the bike swings, leans and tilts under it. 100% keeps "
              "it completely straight; it eases back onto the bike after landing."),
    Slider(kTabFirstPerson, "SMOOTHING",       "Rotation response",    &Config::rotationResponse, 0.0,   40.0,  0.5,    1.0,    1, " /s", "Off")
        .Help("How fast the view's rotation catches up to the bike. Higher is sharper, lower is "
              "floatier. Works on the ground and in the air."),
    Slider(kTabFirstPerson, nullptr,           "Max lag",              &Config::maxLagDeg,        0.0,   90.0,  0.5,    1.0,    1, "\xB0")
        .Help("The furthest the smoothed view can fall behind the bike. Past this it turns with the "
              "bike instead of trailing further."),
    Slider(kTabFirstPerson, "NECK & IMPACTS",  "Landing compression",  &Config::compressionPerG,  0.0,   0.05,  0.0005, 1000.0, 1, " mm/g", "Off")
        .Help("How much your head sinks on landings and big hits (and lifts in the air)."),
    Slider(kTabFirstPerson, nullptr,           "Max compression",      &Config::maxCompression,   0.0,   0.2,   0.001,  1000.0, 0, " mm")
        .Help("The most your head can sink on a landing."),
    Slider(kTabFirstPerson, nullptr,           "Neck stiffness",       &Config::springHz,         0.5,   10.0,  0.1,    1.0,    1, " Hz")
        .Help("How quickly your head springs back after a hit. Higher is a tighter neck."),
    Slider(kTabFirstPerson, nullptr,           "Neck damping",         &Config::dampingRatio,     0.05,  2.0,   0.05,   1.0,    2, "")
        .Help("How much your head bounces after a hit. Lower is bouncier, 1.00 settles with no bounce."),
    Slider(kTabFirstPerson, nullptr,           "Head nod",             &Config::nodDegPerMeter,   0.0,   150.0, 1.0,    1.0,    0, "\xB0" "/m", "Off")
        .Help("How far your head nods forward as your neck compresses on a landing."),
    Slider(kTabFirstPerson, nullptr,           "Height smoothing",     &Config::verticalResponse, 0.0,   60.0,  1.0,    1.0,    0, " /s", "Off")
        .Help("Smooths small up / down head jitter. Higher follows the bike's height more closely."),
    // ======== GRAPHICS ========
    Toggle(kTabGraphics, "SHADERS",         "Shaders",              &Config::shaders)
        .Help("Turns every effect on this tab on or off (its key is on the KEYBINDS tab). Off is the game "
              "exactly as it looks without the mod (the fullscreen window stays as it is)."),
    Toggle(kTabGraphics, nullptr,           "Fullscreen window",            &Config::fullscreenWindow)
        .Help("With the game in windowed mode, makes its window cover the whole screen with no border "
              "(borderless fullscreen): Alt+Tab stays instant. Off puts the window back as it was. "
              "Shared by all the presets, and on with the shaders off too."),
    Slider(kTabGraphics, "LIGHTING",     "Time of day",          &Config::timeOfDay,        -1.0,  24.0,  0.25,   1.0,    0, "", "Game")
        .Clock()
        .Help("Sets the hour: the sun moves across the sky, sunsets turn the light orange, and at "
              "night the sky fills with stars and a moon lights the track. Game keeps the game's "
              "own lighting."),
    Toggle(kTabGraphics, nullptr,           "Move the sun",         &Config::moveSun)
        .Help("The time of day also moves the game's sun, so lighting and shading on bikes and "
              "objects follow it. Off only changes the colours and the sky."),
    Slider(kTabGraphics, nullptr,           "Night brightness",     &Config::nightBrightness,  0.0,   2.0,   0.05,   100.0,  0, "%")
        .Help("How much the moon lights the track at night. Lower is darker (the headlight stands "
              "out more), 0% is pitch black."),
    Slider(kTabGraphics, nullptr,            "Sun rays",             &Config::sunRays,          0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Light shafts from the sun when it's on screen."),
    Slider(kTabGraphics, nullptr,           "Bloom",                &Config::bloom,            0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("A soft glow around bright parts of the picture: the sky, the sun, white plastics."),
    Toggle(kTabGraphics, nullptr,           "Hide game flare",      &Config::hideGameFlare)
        .Help("With a time of day set, hides the game's own lens flare: it stays where the game's "
              "sun is, so at night it would glare out of the dark sky."),
    Toggle(kTabGraphics, nullptr,           "Stadium lights",       &Config::stadiumLights)
        .Help("Lights up a track's light towers and stadium roof lights: each lamp glows bright, and lights the "
              "track, the bikes and the riders around it. Only on tracks that have them (night tracks' light "
              "poles, supercross stadiums' roofs - the lamps' glow pictures the track places), found when the "
              "track loads; anywhere else it does nothing."),
    Slider(kTabGraphics, nullptr,           "Light glow",           &Config::lightsGlow,       0.0,   2.0,   0.05,   100.0,  0, "%", "Off").Child()
        .Help("How bright each lamp glows (and how much it blooms)."),
    Slider(kTabGraphics, nullptr,           "Glow size",            &Config::lightsGlowSize,   0.25,  3.0,   0.05,   100.0,  0, "%").Child()
        .Help("How big each lamp's glow is."),
    Slider(kTabGraphics, nullptr,           "Light on the track",   &Config::lightsGround,     0.0,   2.0,   0.05,   100.0,  0, "%", "Off").Child()
        .Help("How strongly the lights light the track, the bikes and the riders under them: bright pools under "
              "each light tower, a stadium's floor lit from above. Off keeps only the glow."),
    Slider(kTabGraphics, nullptr,           "Light reach",          &Config::lightsReach,      15.0,  200.0, 1.0,    1.0,    0, " m").Child()
        .Help("How far the light carries from each lamp: shorter makes tighter pools of light with darker "
              "ground between them, longer lights the whole track more evenly."),
    Choice3(kTabGraphics, nullptr,          "Light color",          &Config::lightsColor, "TRACK", "WARM", "COOL").Child()
        .Help("The lights' colour. TRACK: as the track made them (white, or red warning lights red). WARM: the "
              "yellowish white of older floodlights. COOL: the blue-white of LED stadium lights. Coloured "
              "lamps stay their own colour."),
    Slider(kTabGraphics, "HEADLIGHT",       "Headlight",            &Config::headlight,        0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("A headlight on your bike's front plate that lights the track ahead when the time of "
              "day makes it dark. It turns with the bike, not your head."),
    Choice3(kTabGraphics, nullptr,          "Color",                &Config::headlightColor, "WHITE", "AMBER", "RAINBOW")
        .Help("The headlight's colour: white, amber like an off-road light or a rally lamp, or rainbow - "
              "slowly going round every colour, like an RGB light. Every bike's headlight is the same."),
    Slider(kTabGraphics, nullptr,           "Beam width",           &Config::headlightBeamDeg, 10.0,  90.0,  1.0,    2.0,    0, "\xB0")
        .Help("How far the headlight's beam spreads to the sides. It always lights the ground from "
              "just in front of the plate out, narrower only makes it skinnier."),
    Slider(kTabGraphics, nullptr,           "Beam aim",             &Config::headlightAimDeg,  -20.0, 15.0,  0.5,    1.0,    1, "\xB0")
        .Help("Where the headlight is aimed. Up shows more of what's ahead (the light reaches further "
              "and lights up jump faces), down keeps it close in front of the bike. 0 is level."),
    Toggle(kTabGraphics, nullptr,           "Every bike's headlight", &Config::headlightEveryBike)
        .Help("A headlight on every bike around you too, not just yours: any model, found by its "
              "wheels once it has ridden a moment. The nearest bikes' are drawn."),
    Slider(kTabGraphics, "SHADOWS",         "Shadows",              &Config::shadows,          0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Real-time sun shadows from bikes, riders, trees and track objects. Fades out at night "
              "(the moon casts faint ones)."),
    Toggle(kTabGraphics, nullptr,           "Detailed shadows",     &Config::shadowMap)
        .Help("Draws bikes, riders and objects again from the sun for full, sharp shadows, even from "
              "things off screen. Off uses cheaper screen-space shadows only."),
    Slider(kTabGraphics, nullptr,           "Shadow distance",      &Config::shadowDistance,   5.0,   200.0, 1.0,    1.0,    0, " m")
        .Help("Detailed shadows: how far around you they reach. Shadows near you stay sharp at any "
              "distance; the far ones get softer the further it goes. Further costs some speed."),
    Choice3(kTabGraphics, nullptr,          "Shadow resolution",    &Config::shadowResolution, "2048", "4096", "8192")
        .Help("Detailed shadows: how sharp they are, near and far. Higher is sharper, at the cost of "
              "graphics memory and speed (8192 is for high-end graphics cards)."),
    Slider(kTabGraphics, nullptr,           "Shadow softness",      &Config::shadowSoftness,   0.0,   1.0,   0.01,   100.0,  0, "%", "Crisp")
        .Help("Detailed shadows: how soft their edges are. Lower is crisper; higher smooths the steps a "
              "low sun can leave along shadows on berms and slopes. No cost either way."),
    Toggle(kTabGraphics, nullptr,           "Bike & rider shadows", &Config::shadowBikes)
        .Help("Detailed shadows: bikes and riders cast them - yours and everyone else's."),
    Toggle(kTabGraphics, nullptr,           "Object shadows",       &Config::shadowObjects)
        .Help("Detailed shadows: everything else solid casts them - track objects like tuff blocks, trees, "
              "stands, fences. The biggest cost of detailed shadows on busy tracks: off is faster."),
    Toggle(kTabGraphics, nullptr,           "Ground shading",       &Config::shadowGround)
        .Help("Detailed shadows: the ground turned away from the sun (berm faces, the back of jumps) is "
              "shaded. No cost either way."),
    Slider(kTabGraphics, nullptr,           "Contact shadows",      &Config::shadowLength,     1.0,   20.0,  0.5,    1.0,    1, " m")
        .Help("Screen-space shadows: how far they reach from what casts them. They add shadows from "
              "the ground's own shape (ruts, jumps)."),
    Slider(kTabGraphics, nullptr,           "Ambient occlusion",    &Config::ambientOcclusion, 0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Soft contact shadows in ruts, corners and under the bikes, where light can't reach."),
    Choice4(kTabGraphics, "GROUND & DIRT", "Dirt texture",         &Config::dirtTexture, "DEFAULT", "HARDPACK", "MULCHY", "ROCKY")
        .Help("The ground's texture. DEFAULT: Dirt detail's own (below). HARDPACK: firm, crumbly dirt with "
              "pebbles and small clods. MULCHY: a dark mulch mat of shredded bark fibres, with bright reddish "
              "slivers through it. ROCKY: gritty brown soil with small stones scattered well apart. Hardpack, "
              "Mulchy and Rocky also reach five times further out, catch the sun more strongly, and lay patches "
              "of lighter, drier and darker, damper ground across the track. All build on Dirt detail; Hardpack "
              "costs about what Dirt detail alone always did, Mulchy and Rocky a little more."),
    Slider(kTabGraphics, nullptr,           "Dirt detail",          &Config::dirtDetail,       0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Adds fine high-resolution grain, pebbles and clods to the track surface up close, "
              "lit by the sun. Only on the ground, never on bikes or riders."),
    Slider(kTabGraphics, nullptr,           "Detail size",          &Config::dirtScale,        0.5,   2.0,   0.05,   1.0,    2, "x")
        .Help("How big the dirt detail's grains and pebbles are."),
    Slider(kTabGraphics, nullptr,           "Dirt brightness",      &Config::groundBrightness, 1.0,   3.0,   0.05,   100.0,  0, "%", "Normal")
        .Help("Brightens only the ground, its dark places the most: berm faces and ruts in deep shade. Sand gets less, so it doesn't go white. Bikes, "
              "riders, objects and the sky stay as they are."),
    Slider(kTabGraphics, nullptr,           "Dirt vibrance",        &Config::dirtColor,        0.0,   2.0,   0.05,   100.0,  0, "%", nullptr)
        .Help("How strong the dirt's color is. 100% is how the track has it; higher is richer and browner, "
              "lower is grayer. Only the dirt: sand, grass, snow, bikes, riders, objects and the sky stay as they are."),
    Choice3(kTabGraphics, nullptr,          "Dirt shade",           &Config::dirtShade,        "DEFAULT", "BROWN", "RED CLAY")
        .Help("The dirt's color. DEFAULT is how the track has it; BROWN is a rich dark brown, RED CLAY a red "
              "clay track. Each keeps the dirt's own light and shade. Only the dirt: sand, grass, snow, bikes, "
              "riders, objects and the sky stay as they are. No cost either way."),
    Toggle(kTabGraphics, nullptr,           "Tilled dirt",          &Config::tilledDirt)
        .Help("The dirt freshly worked into rows that follow the track, with loose clumps. The rows are learnt "
              "from riding: your own, and everyone else's when the game's Record Demo setting is on. They fill "
              "in as the track is ridden (a lap or so); dirt nobody has ridden yet is just churned. Sand and grass "
              "stay as they are."),
    Slider(kTabGraphics, "TIRE MARKS & ROOST",           "Tire marks",           &Config::tireMarks,        0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Your tires dig ruts in the dirt behind you: packed, darker dirt with the knobs' "
              "imprint and loose clods along the edges. They stay on the track for about 160 m "
              "around you, and come back exactly as you made them whenever you return to a spot "
              "you'd ridden (see the mark cache below for how far back that reaches)."),
    Slider(kTabGraphics, nullptr,           "Mark depth",           &Config::markDepth,        0.0,   1.0,   0.01,   100.0,  0, "%", "Flat")
        .Help("How dug-in the ruts look: the groove's floor is read where your eye actually sees "
              "it through the groove, so at low angles the near lip covers the floor and the far "
              "wall shows, and the floors lose light near the lips. 0 keeps the marks flat on the ground."),
    Slider(kTabGraphics, nullptr,           "Mark cache",           &Config::markCacheSegs,    10000.0, 1000000.0, 25000.0, 1.0, 0, "", nullptr)
        .Help("How far back along your ride the tire marks are remembered. "
              "A cache of 40 000 is ~11 minutes of riding at 60fps"
              "The cache size doesn't effect FPS, it only changes how much memory is used"),
    Slider(kTabGraphics, nullptr,           "Roost",                &Config::roost,            0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("The dirt your rear tire throws: dark clods flying back in arcs and a sheet of dust "
              "behind you, most when you're on the gas and sliding through turns, thrown out of the "
              "turn. The dust takes the colour of the track around you (and the sun and shade on it); "
              "mud in the rain, snow in the snow."),
    Slider(kTabGraphics, nullptr,           "Roost dust",           &Config::roostDust,        0.0,   1.0,   0.01,   100.0,  0, "%", "None")
        .Help("How much fine dust is in the roost: the cloud that hangs in the air behind you, spreads "
              "and settles. None leaves only the clods; toward 100% it grows into a thick, dense cloud."),
    Toggle(kTabGraphics, nullptr,           "Roost on every bike",  &Config::roostEveryBike)
        .Help("Roost from every bike around you in a lobby or a replay, not just yours: any model, found "
              "by its wheels, kicking up the most when it's on the gas or sliding through a turn. Out to "
              "about 120 m."),
    Toggle(kTabGraphics, nullptr,           "Marks & dirt on every bike", &Config::marksEveryBike)
        .Help("Tire marks and tire dirt on every bike around you in a lobby or a replay, not just yours: "
              "any model, found by its wheels turning. Their ruts are pressed where the ground under "
              "them is on screen, out to about 100 m."),
    Slider(kTabGraphics, "MUD",           "Tire dirt",            &Config::tireDirt,         0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Mud caked on your tires, in clumps that turn with the wheels, lit by the sun."),
    Slider(kTabGraphics, nullptr,           "Bike dirt",            &Config::bikeDirt,         0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Mud and dust on your own bike: a dusty film and splatter at first, then caked mud on the "
              "lower half - the engine, swingarm, fork legs, the fenders' undersides - thickest where the "
              "wheels throw it, and at 100% most of the bike covered. Only your bike, never anyone else's. "
              "Your tires have their own setting (Tire dirt)."),
    Slider(kTabGraphics, nullptr,           "Rider dirt",           &Config::riderDirt,        0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Mud and dust on your own rider's gear: caked on the boots and shins, splatter up the "
              "knees and the front of the pants, a dusting on the jersey and gloves - more of all of it "
              "as it goes up. Only your rider, never anyone else's."),
    Slider(kTabGraphics, "COLOR",           "Brightness",           &Config::exposure,         -2.0,  2.0,   0.05,   1.0,    2, " EV")
        .Help("Overall exposure. +1 EV is twice as bright, -1 EV half."),
    Slider(kTabGraphics, nullptr,           "Contrast",             &Config::contrast,         -0.5,  0.5,   0.01,   100.0,  0, "%")
        .Help("More (+) or less (-) difference between dark and bright."),
    Slider(kTabGraphics, nullptr,           "Saturation",           &Config::saturation,       -1.0,  1.0,   0.01,   100.0,  0, "%")
        .Help("More (+) or less (-) colourful. -100% is black and white."),
    Slider(kTabGraphics, nullptr,           "Vignette",             &Config::vignette,         0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Darkens the corners of the picture, like a camera lens."),
    Slider(kTabGraphics, "CAMERA EFFECTS",  "Motion blur",          &Config::motionBlur,       0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Blurs the picture with the camera's movement for a sense of speed. Your own bike "
              "stays sharp."),
    Slider(kTabGraphics, nullptr,           "Depth of field",       &Config::depthOfField,     0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Blurs what's out of focus: the bars and the far distance when focused down the "
              "track."),
    Slider(kTabGraphics, nullptr,           "Focus distance",       &Config::dofFocus,         0.0,   100.0, 0.5,    1.0,    1, " m", "Auto")
        .Help("Where depth of field focuses. Auto keeps your rider sharp in third person and blurs "
              "what's behind; in first person it focuses on the middle of the screen, easing "
              "between distances like an eye."),
    Choice3(kTabGraphics, "IMAGE QUALITY",   "Anti-aliasing",        &Config::antiAliasing, "OFF", "FXAA", "HIGH")
        .Help("Smooths jagged edges (FXAA). HIGH follows long edges further for cleaner lines at "
              "a slightly higher cost."),
    Slider(kTabGraphics, nullptr,           "Sharpen",              &Config::sharpen,          0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Brings back fine detail, more where the picture is soft. Pairs well with anti-aliasing."),
    Slider(kTabGraphics, nullptr,        "Anisotropic filter",   &Config::anisotropy,       1.0,   16.0,  1.0,    1.0,    0, "x", "Off")
        .Help("Keeps textures sharp when you look along them at a low angle: the track ahead, "
              "the ruts in the distance. 16x is the sharpest."),
    Toggle(kTabGraphics, nullptr,           "Trilinear filtering",  &Config::trilinear)
        .Help("Blends between texture detail levels, so there are no visible lines where the "
              "ground's texture changes sharpness."),
    Slider(kTabGraphics, nullptr,           "Texture LOD bias",     &Config::textureLodBias,   -2.0,  0.0,   0.05,   1.0,    2, "")
        .Help("Below 0 uses sharper texture detail further away. Too low shimmers in motion; "
              "-0.5 is a good start with 16x anisotropic."),
    Slider(kTabExperimental, "DIRT",       "Realistic dirt",  &Config::realDirt,         0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Experimental. Real grit, pebbles and small stones in the dirt up close, each lit by the sun and "
              "casting its own tiny shadow, with darker gaps between them. Only the dirt: sand and grass stay "
              "as they are. Costs a little on the graphics card; off costs nothing."),
    Slider(kTabExperimental, nullptr,           "Dirt depth",           &Config::dirtDepth,        0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Experimental. How deep Realistic dirt's relief reads: the pebbles stand up out of the ground "
              "and hide what's behind them as you look across it (parallax). The most costly of these; off "
              "costs nothing."),
    Slider(kTabExperimental, nullptr,           "Loose dirt on slopes", &Config::looseDirt,        0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Experimental. Loose clumps of dirt piled over steep faces - berms, the faces of jumps - lit "
              "by the sun, with dark gaps between them. Flat ground stays as it is."),
    Toggle(kTabExperimental, nullptr,       "Tread prints in ruts", &Config::treadPrints)
        .Help("Experimental. The tire knobs' prints pressed into the floor of the ruts: rows of blocks along "
              "the rut, seen up close. Needs Tire marks."),
    Slider(kTabExperimental, "RIDERS & BIKES", "Rider & bike detail",  &Config::modelDetail,      0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Experimental. Every bike and rider drawn sharper: crisper textures, deeper stitching, folds and "
              "bolts from their own bump maps, and darker seams and panel edges."),
    Slider(kTabExperimental, nullptr,           "Realistic sun lighting", &Config::sunLight,       0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Experimental. Light more like a sunny day: bikes and riders lit by the blue sky from above and "
              "the warm dirt from below, a stronger sun, and everywhere the sun reaches warmer while the shade "
              "turns cooler and deeper. Fades out at night."),
    Slider(kTabExperimental, nullptr,           "Helmet & plastic reflections", &Config::modelReflections, 0.0, 1.0, 0.01, 100.0, 0, "%", "Off")
        .Help("Experimental. Shiny parts - helmets, bike plastics, paint - reflect the sky and the ground around "
              "them, strongest at a glance, with a sharp glint of the sun. Cloth stays matte."),
    Slider(kTabExperimental, nullptr,           "Sharper bikes at a distance", &Config::modelSharpness, 0.0, 1.0, 0.01, 100.0, 0, "%", "Off")
        .Help("Experimental. Bikes and riders keep their sharp textures further away - the plastics and decals "
              "seen from the 3rd person camera - read several times a pixel so they don't shimmer. Costs a "
              "little on the graphics card, on bikes and riders only."),
    Slider(kTabExperimental, nullptr,           "Jersey flow", &Config::jerseyFlow, 0.0, 1.0, 0.01, 100.0, 0, "%", "Off")
        .Help("Experimental. Your own rider's jersey moves in the wind as you ride: the back billows out and "
              "the sleeves flutter, with ripples running back along it - more the faster you go, still when "
              "you stop. Only your rider."),
    Choice3(kTabExperimental, nullptr,          "Untucked jersey", &Config::jerseyUntuck, "OFF", "UNTUCKED", "WORKS LOOSE")
        .Help("Experimental. Your own rider's jersey hangs out over the pants instead of tucked in. WORKS "
              "LOOSE: it starts tucked and comes out bit by bit as you throw your body forward and back "
              "(whips, wheelies, hard landings), tucked in again on a rejoin or a new race. With Jersey flow "
              "on, the loose hem flaps in the wind. Only your rider."),
    Slider(kTabExperimental, nullptr,           "Time to work loose", &Config::jerseyLooseMinutes, 1.0, 30.0, 1.0, 1.0, 0, " min").Child()
        .Help("WORKS LOOSE: about how long you ride before the jersey is all the way out. Riding works it out "
              "slowly by itself, and throwing your body around - whips, wheelies, hard landings - gets it "
              "there sooner; just cruising takes up to twice as long."),
    Choice2(kTabExperimental, nullptr,          "Jersey fit", &Config::jerseyFit, "BAGGY", "FITTED").Child()
        .Help("How Jersey flow moves an untucked jersey. BAGGY: the whole jersey moves in the wind. FITTED: the "
              "jersey is tight to your body and only moves a little, while the loose hem hanging out over the "
              "pants flaps more. With WORKS LOOSE, the hem flaps more as it comes out."),
    Toggle(kTabExperimental, nullptr,           "Superman trick", &Config::supermanTrick)
        .Help("Experimental. Hold the trick's button in the air and your rider grabs the back of the seat and "
              "swings out behind the bike; let go and it comes back. It comes back by itself before you land, and only starts "
              "with enough air for it. Only a picture: the bike rides just the same, and only you see it. In "
              "3rd person, with the First person mod off. In a replay the rider being filmed does it, in the free "
              "camera and keyframes too (not on the GoPro cameras). Pick the button below."),
    PadRow(kTabExperimental, nullptr,           "Superman button", &Config::trickControl).Child()
        .Help("Hold it in the air for the superman. Click it, then press any button, trigger or paddle on your "
              "controller, or push a stick the way you want. Backspace clears it, Esc cancels. Pick one the game "
              "doesn't use: the game still gets it too."),
    KeyRow(kTabExperimental, nullptr,           "Superman key", &Config::trickKey).Child()
        .Help("The same on the keyboard: hold it in the air. Click it, then press the new key. Backspace clears "
              "it, Esc cancels. Pick one the game doesn't use."),
    Toggle(kTabExperimental, nullptr,           "Nac-nac trick", &Config::nacTrick)
        .Help("Experimental. Hold the nac-nac's button in the air and your rider swings a leg over the back of the bike, hangs "
              "off the side, the chest open and the head turned out to the side; let go and it swings back. Whipping left it's the right leg, whipping "
              "right the left one; going straight, one and then the other. It comes back by itself before you land, and only starts with enough air for it. Only a picture: the "
              "bike rides just the same, and only you see it. In 3rd person, with the First person mod off. In a replay the rider being filmed does it, "
              "in the free camera and keyframes too (not on the GoPro cameras). Pick the button below."),
    PadRow(kTabExperimental, nullptr,           "Nac-nac button", &Config::nacControl).Child()
        .Help("Hold it in the air for the nac-nac. Click it, then press any button, trigger or paddle on your "
              "controller, or push a stick the way you want. Backspace clears it, Esc cancels. Pick one the game "
              "doesn't use: the game still gets it too."),
    KeyRow(kTabExperimental, nullptr,           "Nac-nac key", &Config::nacKey).Child()
        .Help("The same on the keyboard: hold it in the air. Click it, then press the new key. Backspace clears "
              "it, Esc cancels. Pick one the game doesn't use."),
    Toggle(kTabExperimental, nullptr,           "Goggle tear-off", &Config::tearOff)
        .Help("Experimental. Press the tear-off button and your rider reaches up with the left hand, pulls a "
              "tear-off off the goggles and throws it away. On the ground or in the air, in 1st and 3rd person. "
              "Only a picture: the bike rides just the same, and only you see it. In a replay the rider being "
              "filmed does it, seen from outside (not on the GoPro cameras). Pick the button below."),
    PadRow(kTabExperimental, nullptr,           "Tear-off button", &Config::tearOffControl).Child()
        .Help("Press it once for a tear-off. Click it, then press any button, trigger or paddle on your "
              "controller, or push a stick the way you want. Backspace clears it, Esc cancels. Pick one the game "
              "doesn't use: the game still gets it too."),
    KeyRow(kTabExperimental, nullptr,           "Tear-off key", &Config::tearOffKey).Child()
        .Help("The same on the keyboard: press it once. Click it, then press the new key. Backspace clears it, "
              "Esc cancels. Pick one the game doesn't use."),
    Slider(kTabExperimental, nullptr,           "Dirt on your goggles", &Config::goggleDirt, 0.0, 1.0, 0.01, 100.0, 0, "%", "Off").Child()
        .Help("Dirt builds up on the screen as you ride, spot by spot, until you pull a tear-off: it comes off "
              "with it. How much of the screen it covers when it's as dirty as it gets. A rejoin or a new race "
              "starts clean. Needs the shaders on."),
    Slider(kTabExperimental, nullptr,           "Time to get dirty", &Config::goggleDirtMinutes, 0.5, 10.0, 0.5, 1.0, 1, " min").Child()
        .Help("About how long you ride before your goggles are as dirty as they get. Faster when you ride fast, "
              "in the rain, or (with Roost on every bike) right behind another bike throwing dirt at you; "
              "standing still, nothing lands on them."),
    // ======== REPLAY ========
    Toggle(kTabReplay, "REPLAY CONTROLS",  "Replay controls",      &Config::replayControls)
        .Help("A control bar over replays you watch (a saved replay, or one played from the game's menu) - never "
              "while you ride or spectate a race. Scrub the timeline, play / pause, slow motion and faster, hold "
              "the arrows to rewind or fast forward, the game's free camera with keyframes, its field of view, "
              "and a green screen that leaves only the bikes and riders. It works the game's own playback keys "
              "and console for you; the game's own keys keep working. Its keys are on the KEYBINDS tab (VIEW "
              "CONTROLS on the bar).")
        .Col(0),
    Toggle(kTabReplay, "GOPRO CAMERAS",    "GoPro cameras",        &Config::replayCameras)
        .Help("In replays and races you watch, with the game's camera in first person: a GoPro on the "
              "rider's helmet or chest. Its own setting: the first person mod doesn't have to be on - "
              "and can't be: turn it off first."),
    Choice4(kTabReplay, nullptr,           "Mount",                &Config::replayMount, "HELMET TOP", "HELMET LEFT",
            "HELMET RIGHT", "CHEST")
        .Help("HELMET TOP, LEFT and RIGHT: a GoPro on top of the helmet or on its side. CHEST: on the "
              "rider's chest (it turns with the body, not the head). Each mount keeps its own height, "
              "forward and tilt."),
    Slider(kTabReplay, nullptr,           "Mount height",         &Config::helmetHeight,     -1.5,  2.0,   0.01,   1.0,    2, " m")
        .Side(&Config::sideHeight).Chest(&Config::chestHeight)
        .Help("How far above the rider's eyes the camera sits (chest mount: above the middle of the "
              "shoulders, negative is below them)."),
    Slider(kTabReplay, nullptr,           "Mount forward",        &Config::helmetForward,    -1.5,  1.5,   0.01,   1.0,    2, " m")
        .Side(&Config::sideForward).Chest(&Config::chestForward)
        .Help("Moves the camera forward (+) or back (-) along the helmet (chest mount: how far in "
              "front of the shoulders it sits)."),
    Slider(kTabReplay, nullptr,           "Mount out",            &Config::sideOut,          0.0,   1.5,   0.01,   1.0,    2, " m")
        .Help("Side mounts: how far out to the side of the head the camera sits. Raise it if the "
              "camera ends up inside the helmet."),
    Slider(kTabReplay, nullptr,           "Tilt",                 &Config::helmetTiltDeg,    -30.0, 60.0,  0.5,    1.0,    1, "\xB0")
        .Side(&Config::sideTiltDeg).Chest(&Config::chestTiltDeg)
        .Help("How far the camera is angled down from where the helmet faces (below 0, up). More "
              "shows more of the bars and the bike, less shows more of the track ahead."),
    Slider(kTabReplay, nullptr,           "Stabilization",        &Config::helmetSmoothing,  0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Smooths the camera's rotation, like a GoPro's stabilization. Off shakes with every "
              "jolt of the rider's head."),
    Slider(kTabReplay, nullptr,           "Horizon lock",         &Config::helmetLevel,      0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("How much of the rider's lean is taken out of the view. 0% leans with the head, 100% "
              "keeps the horizon level."),
    Toggle(kTabReplay, "3RD PERSON LOCK",  "3rd person lock",      &Config::replayThirdLock)
        .Help("In replays and races you watch, with the game's camera in 3rd person: it faces one way "
              "while the rider swivels in front of it - this locks it behind the rider instead, like "
              "the 3rd person view when riding. Its own setting.")
        .Col(1),
    Slider(kTabReplay, nullptr,           "Distance behind",      &Config::replayDistance,   0.5,   12.0,  0.1,    1.0,    1, " m")
        .Help("How far behind the rider the camera sits. Lower moves it forward, closer to the rider."),
    Slider(kTabReplay, nullptr,           "Height",               &Config::replayHeight,     -0.5,  5.0,   0.05,   1.0,    2, " m")
        .Help("How high above the rider the camera sits."),
    Slider(kTabReplay, nullptr,           "Pitch",                &Config::replayPitchDeg,   -10.0, 45.0,  0.5,    1.0,    1, "\xB0")
        .Help("How far the camera looks down. Negative looks up."),
    Slider(kTabReplay, "PANNING SHOT",     "Panning blur",         &Config::panBlur,          0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("A photographer's panning shot: a slow shutter that follows the rider. The rider and bike stay "
              "sharp while everything behind them streaks past, more the faster they go. In replays and races "
              "you watch, best from the side (the free camera). It follows the rider nearest the middle of the "
              "screen. Not in first person or on the GoPro cameras. Needs the shaders on."),
    Toggle(kTabReplay, nullptr,            "Also while riding",    &Config::panBlurRiding)
        .Help("Panning blur on your own rider too while you ride in third person, not just in replays and races "
              "you watch."),
    // ======== GAMEPLAY ========
    Toggle(kTabGameplay, "HUD",           "Hide pit board",            &Config::hidePitBoard)
        .Help("Hides the game's pit board (the board the hand holds out, and what's written on it) "
              "while you ride, spectate or watch a replay. The rest of the HUD stays. Open the "
              "game's menu (Esc) and it's there as usual. Never hidden in the game's menus."),
    Toggle(kTabGameplay, nullptr,          "Hide game speedometer",     &Config::hideGameSpeedo)
        .Help("Hides the game's own speedometer (its tach and gear) while you ride, spectate or "
              "watch a replay - handy with this mod's speedometer on. The rest of the HUD stays. "
              "Open the game's menu (Esc) and it's there as usual."),
    Toggle(kTabGameplay, nullptr,          "Hide cursor",               &Config::hideCursor)
        .Help("Hides the game's mouse cursor while you ride or watch a replay. It comes back as soon "
              "as you move the mouse, and is never hidden in the game's menus."),
    Toggle(kTabGameplay, nullptr,          "Dab indicator",             &Config::dabIndicator)
        .Help("Shows at the bottom right, next to the speedometer, whether your rider is standing or "
              "sitting: a red rider standing on the bike, or a green one sitting with a foot down while "
              "you hold the game's Sit/Dab key. Follows the game's own settings: your Sit/Dab key or "
              "button and Dab When Stopped. Turning it on asks whether the game's Sticky Sit/Dab is on "
              "(turn it off and on again to change your answer)."),
    Toggle(kTabGameplay, "RACE",          "Lap timer",                 &Config::lapTimer)
        .Help("A lap timer, timed by the mod from the track's own timing gates: the lap, the timing gate "
              "you've passed (G 7/38), this lap's time, and beside it the live gap to your best lap at that "
              "gate (green ahead, red behind). PACE is the time this lap is heading for (your best plus the "
              "gap), BEST your best this session. The first lap runs from leaving the start gate. Laps that "
              "miss a gate don't count as a best (the G turns amber). Move the mouse over it: drag it to "
              "move it, drag its corner to resize it, and click the pin beside it to pin it where it is "
              "(click again to unpin)."),
    Toggle(kTabGameplay, nullptr,          "Speedometer",               &Config::speedometer)
        .Help("Your speed, the gear you're in and a row of shift lights for the revs, green to yellow to red. The "
              "lights all flash red on the rev limiter. The revs and gear come from the replay the game records while you play - so the "
              "game's Record Demo setting has to be on for them (the speed shows either way). Watching a race, "
              "it shows the rider the camera follows. Move the mouse over it: drag it to move it, drag its "
              "corner to resize it, the pin beside it pins it."),
    Choice2(kTabGameplay, nullptr,         "Speed units",               &Config::speedoUnits, "MPH", "KM/H").Child()
        .Help("The speedometer's speed in miles or kilometres an hour."),
    Choice3(kTabGameplay, nullptr,         "Standings",                 &Config::standingsMenu, "OFF", "DEFAULT", "RELATIVE")
        .Help("DEFAULT: the race's top ten, as on TV (Standings pages: everyone, 10 at a time): each rider's place, number, name and how many seconds behind the "
              "leader (at the last timing gate both have passed; a lapped rider shows the laps down), with the "
              "leader's lap. Counted by the mod from the track's own timing gates and the replay the game "
              "records while you play - so the game's Record Demo setting has to be on, and it starts once the "
              "track is known (riding through a few of its timing gates, or sitting in its start gate). Move "
              "the mouse over it: drag it to move it, drag its bottom right corner to resize it, the pin "
              "beside it pins it. RELATIVE: the riders round you - up to 3 ahead and 3 behind, by their places in "
              "the race - each one's gap to you (+ ahead of you, - behind you; laps when a lap or more apart). Spectating or "
              "watching a replay: round the rider the camera follows."),
    Choice3(kTabGameplay, nullptr,         "Standings skin",            &Config::standingsSkin, "DEFAULT", "MONSTER SX", "TOP OF THE MOTO").Dropdown().Child()
        .Help("How the standings look. DEFAULT: see-through, no logos - just the riders over the race. MONSTER "
              "SX: the Monster Energy Supercross broadcast's look, with its logo - for streaming races. TOP OF "
              "THE MOTO: black and red, the Top of the Moto Media logo over it."),
    Toggle(kTabGameplay, nullptr,          "Standings pages",           &Config::standingsPages).Child()
        .Help("With more than 10 riders, the standings swipe to the next 10 every 10 seconds (11-20, 21-30, ...), "
              "then back to the first 10 and round again. Off: always the top 10."),
    Toggle(kTabGameplay, nullptr,          "Standings popups",          &Config::standingsPopups).Child()
        .Help("TV-style popups under the standings: the HOLESHOT (the first rider through the first timing gate) and "
              "each new FASTEST LAP of the race, with the rider's bike logo, number, name and the lap time, in the "
              "standings skin's look. Placed when turned on; after that, move the mouse to see where they go: drag "
              "them to move them, drag the bottom right corner to resize them, the pin beside them pins them."),
    Toggle(kTabGameplay, nullptr,          "Racing flags",              &Config::racingFlags)
        .Help("A yellow, white or checkered card at the left of the screen (the game shows only the blue flag): the "
              "white as the leader starts the last lap, the checkered as the leader finishes, the yellow while a rider "
              "is down within 15 m ahead of you. One at a time, the newest, for 10 seconds. From the race itself - the "
              "game's Record Demo setting on, as the standings - on every track, and from a track's 3D flaggers too "
              "when it has them. No cost to speak of."),
    Toggle(kTabGameplay, "GAMER TAGS",     "Gamer tags",                &Config::gamerTags)
        .Help("The other riders' names over their heads, online and off. They come from the replay the game "
              "records while you play, so the game's own Record Demo setting has to be on. Hidden behind "
              "hills and objects like anything else. A rider's name shows once the race has loaded everyone."),
    Slider(kTabGameplay, nullptr,          "Tag distance",              &Config::gamerTagDistance, 10.0,  150.0, 5.0,    1.0,  0, " m")
        .Help("How far away riders' names still show."),
    Slider(kTabGameplay, nullptr,          "Tag size",                  &Config::gamerTagSize,     0.5,   2.0,   0.05,   100.0,  0, "%")
        .Help("How big the names are. They get smaller with distance."),
    Toggle(kTabGameplay, nullptr,          "Race position",             &Config::gamerTagPlace)
        .Help("Each rider's place in the race in front of their name, counted from the track's timing gates "
              "as the standings are (it shows once the track is known and the riders have crossed a gate)."),
    Toggle(kTabGameplay,    "LOOKING AROUND",  "Controller look",      &Config::controllerLook)
        .Help("Look around with a controller: the d-pad's left / right to look sideways and down to "
              "look behind, unless you bind other buttons, paddles or stick directions on the KEYBINDS "
              "tab. Release to look ahead again. It works with the First person mod off too: then it "
              "only turns the game's own camera (not in replays)."),
    Slider(kTabGameplay,    nullptr,           "Side look angle",      &Config::lookSideDeg,      30.0,   90.0, 1.0, 1.0,   0, "\xB0")
        .Help("How far the head turns when looking left / right with the controller."),
    Slider(kTabGameplay,    nullptr,           "Turn speed",           &Config::lookTurnSpeed,    2.0,   40.0, 1.0, 1.0,   0, "")
        .Help("How quickly the head turns to look left / right / back and ahead again. Higher is "
              "faster: 12 turns 90\xB0 in about a quarter of a second, 40 is nearly instant."),
    Slider(kTabGameplay,    nullptr,           "Sideways: forward",    &Config::lookSideForward,  -1.0,  1.0,  0.01, 1.0,   2, " m", nullptr, true)
        .Help("Custom camera: moves your eyes forward (+) or back (-) while looking left / right."),
    Slider(kTabGameplay,    nullptr,           "Sideways: height",     &Config::lookSideHeight,   -1.0,  1.0,  0.01, 1.0,   2, " m", nullptr, true)
        .Help("Custom camera: moves your eyes up (+) or down (-) while looking left / right."),
    Slider(kTabGameplay,    nullptr,           "Back: forward",        &Config::lookBackForward,  -1.0,  1.0,  0.01, 1.0,   2, " m", nullptr, true)
        .Help("Custom camera: moves your eyes forward (+) or back (-) while looking back."),
    Slider(kTabGameplay,    nullptr,           "Back: height",         &Config::lookBackHeight,   -1.0,  1.0,  0.01, 1.0,   2, " m", nullptr, true)
        .Help("Custom camera: moves your eyes up (+) or down (-) while looking back."),
    // ======== KEYBINDS ========
    KeyRow(kTabKeybinds, "GENERAL",        "Open / close this menu",    &Config::menuKey)
        .Help("Opens and closes this menu. Click the key, then press the new one. Esc cancels."),
    KeyRow(kTabKeybinds, nullptr,          "First person mod on / off", &Config::toggleKey)
        .Help("Turns the first-person camera mod on and off in game (the CAMERA tab's First "
              "person mod switch). Click the key, then press the new one. Esc cancels."),
    KeyRow(kTabKeybinds, nullptr,          "Shaders on / off",          &Config::shaderToggleKey)
        .Help("Turns all the shaders on and off in game, for before / after comparisons (the GRAPHICS "
              "tab's Shaders switch). Click the key, then press the new one. Esc cancels."),
    PadRow(kTabKeybinds, "CONTROLLER",     "Look left",                 &Config::lookLeftControl)
        .Help("Hold to look left (LOOK tab: Controller look, Side look angle). Click it, then "
              "press any button, trigger or paddle on your controller, or push a stick the way you want. "
              "Backspace clears it, Esc cancels."),
    PadRow(kTabKeybinds, nullptr,          "Look right",                &Config::lookRightControl)
        .Help("Hold to look right. Click it, then press any button, trigger or paddle on your controller, "
              "or push a stick the way you want. Backspace clears it, Esc cancels."),
    PadRow(kTabKeybinds, nullptr,          "Look back",                 &Config::lookBackControl)
        .Help("Hold to look behind you (it wins over left and right). Click it, then press any button, "
              "trigger or paddle on your controller, or push a stick the way you want. Backspace clears "
              "it, Esc cancels. Paddles: an Xbox Elite controller's paddles work when they aren't mapped "
              "to another button in the Xbox Accessories app; other controllers' paddles work when they "
              "show up as buttons of their own."),
    KeyRow(kTabKeybinds, "REPLAY",         "Show / hide the replay bar", &Config::replayHideKey)
        .Help("In a replay: shows or hides the replay controls' bar (its keys work either way). Click the key, "
              "then press the new one. Esc cancels."),
    KeyRow(kTabKeybinds, nullptr,          "Play / pause",              &Config::replayPlayKey)
        .Help("In a replay: plays or pauses it (the game's own pause key works too). Click the key, then press "
              "the new one. Esc cancels."),
    KeyRow(kTabKeybinds, nullptr,          "Back a few seconds",        &Config::replayBackKey)
        .Help("In a replay: back a few seconds - hold it to keep rewinding (the game's own rewind key works "
              "too). Click the key, then press the new one. Esc cancels."),
    KeyRow(kTabKeybinds, nullptr,          "On a few seconds",          &Config::replayForwardKey)
        .Help("In a replay: on a few seconds - hold it to keep fast forwarding (the game's own skip key works "
              "too). Click the key, then press the new one. Esc cancels."),
    KeyRow(kTabKeybinds, nullptr,          "Slower",                    &Config::replaySlowerKey)
        .Help("In a replay: plays it slower (100%, 75%, 50%, 25%, 10%). Click the key, then press the new one. "
              "Esc cancels."),
    KeyRow(kTabKeybinds, nullptr,          "Faster",                    &Config::replayFasterKey)
        .Help("In a replay: plays it faster (back up to 100%, then 2x, 4x, 8x). Click the key, then press the "
              "new one. Esc cancels."),
    KeyRow(kTabKeybinds, nullptr,          "Free camera",               &Config::replayFreeCamKey)
        .Help("In a replay: the game's free (floating) camera - fly it with the game's own free camera "
              "controls; pressed again, back to the camera before it. Click the key, then press the new one. Esc cancels."),
    KeyRow(kTabKeybinds, nullptr,          "Add keyframe",              &Config::replayAddKeyKey)
        .Help("In a replay: a camera keyframe where the free camera is now, at this moment of the replay. "
              "Click the key, then press the new one. Esc cancels."),
    KeyRow(kTabKeybinds, nullptr,          "Play keyframes",            &Config::replayPlayKeysKey)
        .Help("In a replay: the camera flies along your keyframes (again: back to the free camera). Click the "
              "key, then press the new one. Esc cancels."),
    KeyRow(kTabKeybinds, nullptr,          "Green screen",              &Config::replayGreenKey)
        .Help("In a replay: green screen on or off - only the bikes and riders, on pure green, to film over "
              "something else. Click the key, then press the new one. Esc cancels."),
    // ======== OTHER ========
    Toggle(kTabOther, "THIS MENU",      "Fade while adjusting",      &Config::fadeMenu)
        .Help("While you drag a GRAPHICS slider (or step it with the arrow keys) the menu fades out, "
              "all but that slider, so you can see the whole picture change."),
    Slider(kTabOther, nullptr,          "Menu opacity",              &Config::menuOpacity,      0.2,   1.0,   0.01,   100.0,  0, "%")
        .Help("How solid this menu is: all of it, the panel, its text and the help. Lower lets the game "
              "show through. Drag the corner at the menu's bottom right to make it bigger or smaller, "
              "and its top edge to move it."),
    ColorsRow(kTabOther, nullptr,       "Menu colors",               &Config::menuColor, &Config::menuDark)
        .Help("This menu's two colours, red and black to start with: click one to pick it (drag in the square "
              "and along the rainbow, or type its hex code). The first is what's on or selected, the outlines "
              "and the tabs' gradient; the second the panel (kept dark) and the gradients' far end. The logo's "
              "flag and MXS go from one to the other. Shared by all the presets."),
    Toggle(kTabSounds, "SOUND MODS",     "125 two-stroke",            &Config::soundPack125)
        .Help("A fuller engine sound for every bike that uses the game's stock 125 two-stroke engine. "
              "The stock sounds repeat one recorded engine cycle over and over; this one plays 16 "
              "cycles in a random order, each firing a little differently, like a real engine. "
              "Heard from the next time the game starts.")
        .Col(1),
    Toggle(kTabSounds, nullptr,          "250 two-stroke",            &Config::soundPack250)
        .Help("A fuller engine sound for every bike that uses the game's stock 250 two-stroke engine "
              "(16 varied cycles instead of one repeated). Heard from the next time the game starts."),
    Toggle(kTabSounds, nullptr,          "250 four-stroke",           &Config::soundPack250f)
        .Help("A fuller engine sound for every bike that uses the game's stock 250 four-stroke engine "
              "(16 varied cycles instead of one repeated). Heard from the next time the game starts."),
    Toggle(kTabSounds, nullptr,          "450 four-stroke",           &Config::soundPack450f)
        .Help("A fuller engine sound for every bike that uses the game's stock 450 four-stroke engine "
              "(16 varied cycles instead of one repeated). Heard from the next time the game starts. "
              "Bikes with their own custom sounds keep them."),
    Toggle(kTabSounds, nullptr,          "450 four-stroke (clear)",   &Config::soundPack450fClear)
        .Help("The same 450 four-stroke sound, less muffled: everything but the rev limiter brighter, the "
              "limiter very slightly more muffled. One 450 sound or the other: turning this on turns the "
              "other off. Heard from the next time the game starts."),
    Slider(kTabSounds, "BRAKES",       "Brake squeal",              &Config::brakeSqueal,      0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Your brakes squeal when you brake hard: the game's own brake controls pressed most of "
              "the way while you're moving and slowing down. Its loudness; heard right away, with "
              "any bike."),
    Slider(kTabSounds, nullptr,        "Dirt slide",                &Config::dirtSlide,        0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Your tires sliding on the dirt as you brake hard: the game's own brake controls held while "
              "you're moving and slowing down, on the ground. Each slide starts with the dirt's crunch and "
              "goes on as long as you brake, never the same twice; louder the harder you brake. Its "
              "loudness; heard right away. Not in the snow (it has its own tire sound)."),
    Slider(kTabSounds, "WIND",         "Wind",                      &Config::windSound,        0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("The wind rushing past your helmet as you ride: silent standing still, louder and higher the "
              "faster you go, all of it by about 108 km/h, in gusts so it never settles into a flat hiss. "
              "It follows your speed in the air too. Its loudness; heard right away, with any bike."),

    // ======== WEATHER ========
    Choice4(kTabWeather, "WEATHER",       "Weather",                   &Config::weather, "NONE", "RAIN", "SNOW", "AUTUMN")
        .Help("The weather, one at a time. RAIN: drops falling all around you and splashing on the "
              "ground under a dark, overcast sky, the dirt soaked and darker, puddles that reflect the sky "
              "and the bikes, and a wet shine on every bike and rider. SNOW: the ground turns white "
              "(thinner on steep slopes, your ruts dig through it to the dirt) under a grey, overcast sky. "
              "AUTUMN: leaves of every autumn color falling and tumbling around you, lying on the ground "
              "(fewer where the ruts are), and your tire throwing leaves and sticks with the dirt. "
              "Each shows its own settings below. Needs the shaders on (GRAPHICS)."),
    Slider(kTabWeather, "RAIN",           "Rainfall",                  &Config::rainfall,         0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("How hard it rains: the drops falling around you (they streak past as you ride) and "
              "splashing where they land, the ripples they make in the puddles and the haze in the "
              "distance. Off keeps everything wet with nothing falling."),
    Slider(kTabWeather, nullptr,          "Wind",                      &Config::rainWind,         0.0,   1.0,   0.01,   100.0,  0, "%", "Calm")
        .Help("How hard the wind blows the rain sideways."),
    Slider(kTabWeather, nullptr,          "Wetness",                   &Config::wetness,          0.0,   1.0,   0.01,   100.0,  0, "%", "Dry")
        .Help("How wet everything looks: the dirt darker and soaked, with a sheen toward the distance, "
              "and the bikes, riders and gear wet and shiny, beaded with water."),
    Slider(kTabWeather, nullptr,          "Puddles",                   &Config::puddles,          0.0,   1.0,   0.01,   100.0,  0, "%", "None")
        .Help("How much standing water there is: puddles on the flat parts of the track, and water "
              "in the deepest ruts."),
    Slider(kTabWeather, nullptr,          "Reflections",               &Config::rainReflections,  0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("How strongly the puddles and the wet ground reflect: the sky and what stands around them "
              "(bikes, riders, trees, banners). Lower costs a little less."),
    Slider(kTabWeather, nullptr,          "Water spray",               &Config::waterSpray,       0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("The water your rear tire throws off the wet track: muddy drops and spray fanning up and out "
              "behind you, most when you're fast, on the gas or sliding through a turn, and more the wetter "
              "the track (Wetness, Puddles). From every bike with Roost on every bike. Higher: a bigger, "
              "thicker spray."),
    Slider(kTabWeather, nullptr,          "Rain sound",                &Config::rainSound,        0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("How loud the rain sounds: steady rain all around you, louder the harder it rains (silent "
              "with Rainfall off). Played beside the game's own sound, and quiet while the game is in the "
              "background."),
    Slider(kTabWeather, nullptr,          "Screen drops",              &Config::screenDrops,      0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("Water on the screen, as on a visor or a camera lens in the rain: blurry drops that bead up "
              "where the rain hits and run down it, leaving a trail. Higher: more of them."),
    Slider(kTabWeather, nullptr,          "Lightning",                 &Config::lightning,        0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("A thunderstorm: how often lightning strikes. A bolt comes down out of the clouds somewhere "
              "around you, flickering, and its flash lights up the clouds, the track and the rain. Low: "
              "a strike now and then; high: every few seconds."),
    Slider(kTabWeather, nullptr,          "Lightning sound",           &Config::lightningSound,   0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("How loud each lightning strike sounds: the crack and the boom of the bolt. It comes as late "
              "as the strike was far (about 3 seconds a kilometre); close by it's sharper and louder, far "
              "off deeper and softer. Played beside the game's own sound."),
    Slider(kTabWeather, "SNOW",           "Snow amount",               &Config::snowAmount,       0.0,   1.0,   0.01,   100.0,  0, "%", "Bare")
        .Help("How much of the ground the snow covers, all over alike. Lower, it breaks up into patches "
              "of snow with the dirt between them (the steep faces bare first); at 75% nearly everything "
              "is white, at 100% the steep faces too. At 0% the track is bare dirt."),
    Slider(kTabWeather, nullptr,          "Snow depth",                &Config::snowDepth,        0.0,   1.0,   0.01,   100.0,  0, "%", "Dusting")
        .Help("How deep the snow lies. Low: a thin layer with soft edges, the ruts showing dirt quickly. "
              "High: deep snow with crisp edges - the ruts are dug deeper, dark dirt at the bottom between "
              "walls of snow."),
    Slider(kTabWeather, nullptr,          "Snowfall",                  &Config::snowfall,         0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("How heavily it snows: flakes falling all around you (they fly past as you ride), and "
              "the haze they make in the distance. Off keeps the snow on the ground and nothing falling."),
    Slider(kTabWeather, nullptr,          "Wind",                      &Config::snowWind,         0.0,   1.0,   0.01,   100.0,  0, "%", "Calm")
        .Help("How hard the wind blows the falling snow sideways."),
    Slider(kTabWeather, nullptr,          "Snow sound",                &Config::snowSound,        0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("How loud the snowstorm sounds: a blizzard's wind all around you, gusting, louder the "
              "harder it snows and the harder the wind blows (silent with both off). Played beside the "
              "game's own sound, and quiet while the game is in the background."),
    Slider(kTabWeather, nullptr,          "Tire sound",                &Config::snowTires,        0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("How loud your tires sound in the snow: a soft hush, like brushing soft snow, as they roll through it, "
              "a little louder and brighter at speed, silent standing still and in the air. Played "
              "beside the game's own sound, and quiet while the game is in the background."),
    Slider(kTabWeather, "AUTUMN",         "Leaves on ground",          &Config::leafAmount,       0.0,   1.0,   0.01,   100.0,  0, "%", "None")
        .Help("How many fallen leaves lie on the ground: reds, oranges, yellows and browns, scattered over "
              "the dirt and the grass, fewer where the ruts are. At 0% the ground is bare."),
    Slider(kTabWeather, nullptr,          "Leaf fall",                 &Config::leafFall,         0.0,   1.0,   0.01,   100.0,  0, "%", "Off")
        .Help("How many leaves fall around you, tumbling and fluttering down (they drift past as you ride). "
              "Off keeps the leaves on the ground and nothing falling."),
    Slider(kTabWeather, nullptr,          "Wind",                      &Config::leafWind,         0.0,   1.0,   0.01,   100.0,  0, "%", "Calm")
        .Help("How hard the wind blows the falling leaves sideways."),
    Slider(kTabWeather, nullptr,          "Leaf roost",                &Config::leafRoost,        0.0,   1.0,   0.01,   100.0,  0, "%", "Dirt")
        .Help("How much of what your tire throws is leaves and sticks rather than dirt clods: leaves "
              "fluttering down slowly, sticks tumbling. Needs Roost on (GRAPHICS)."),
};
constexpr int kRowCount = static_cast<int>(sizeof kRows / sizeof kRows[0]);

// Keyboard focus order: the tab bar, the on/off switch, the current tab's rows, then the buttons.
constexpr int kTabBarItem = 0;
constexpr int kFirstRowItem = 1;

struct PanelState {
    bool   open         = false;
    int    dropRow      = -1;         // the row whose dropdown list is open (-1 none), and where its list is
    float  dropX = 0, dropY = 0, dropW = 0, dropItemH = 0;
    int    dropCount    = 0;
    float  offsetX = 0, offsetY = 0;  // where it's been dragged to, from its usual place (kept while the game runs)
    bool   moving       = false;      // being dragged by its top edge or its logo
    float  grabX = 0, grabY = 0;      // the mouse against the offset when the drag began
    float  zoom         = 1.0f;       // its size against the usual (its bottom right corner dragged; kept while the game runs)
    bool   resizing     = false;      // its corner being dragged
    bool   notes        = false;      // the patch notes shown in the box instead of the settings
    int    notesPage    = 0;          // which version's (0: the newest)
    std::string setupName;            // SETUPS: the new setup's name being typed
    bool   setupNameFocus = false;    // (typing it)
    std::string setupConfirm;         // SETUPS: a setup to overwrite, its SAVE clicked once (again within 3 s: done)
    double setupConfirmAt = -10;
    std::string setupDelete;          // SETUPS: a setup to delete, its DELETE clicked once (again within 3 s: done)
    double setupDeleteAt = -10;
    std::string setupRenaming;        // SETUPS: the setup being renamed ("" none), and its new name so far
    std::string setupRenameDraft;
    bool   skinsOpen = false;         // EXPERIMENTAL: the skin & gear selector open in the box
    int    skinKind = 0;              // (which: skins::Kind)
    std::string skinFilter;           // (its filter, typed)
    bool   skinFilterFocus = false;
    float  resizeScale = 1, resizeW = 0, resizeH = 0, resizeX = 0, resizeY = 0;  // when that began: the size, the mouse
    float  baseScale    = 1.0f;       // this window's usual scale, and the biggest the whole panel fits at
    float  fitScale     = 1.0f;
    int    tab          = 0;
    int    selected     = kTabBarItem;  // (the tabs: their marker shows from the first time the menu opens)
    int    dragging     = -1;  // index into kRows of the slider being dragged with the mouse
    int    pressedItem  = -1;  // button the mouse went down on
    int    listening    = -1;  // index into kRows of the key row waiting for a key press
    double listenEnded  = -1;  // when it last stopped waiting (its key may still be held)
    bool   helpForMouse = false;  // the help box follows the mouse (true) or the selection
    float  mouseX = -1, mouseY = -1;
    bool   dirty        = false;
    bool   closeRequest = false;
    char   status[96]   = "";
    double statusUntil  = 0;
    // Fading while a GRAPHICS slider is adjusted (Config::fadeMenu): all but that slider.
    float  opacity      = 1.0f;
    double lastFrame    = 0;
    int    adjustRow    = -1;   // index into kRows of the slider last adjusted
    double adjustedAt   = -1;   // when (by the keys; dragging counts for as long as it lasts)
    // The dab indicator was just turned on: asking whether the game's Sticky Sit/Dab is on (the
    // game's settings file can't be trusted for it: see Config::dabSticky). 0 OFF, 1 ON highlighted.
    bool   askSticky    = false;
    int    askChoice    = 0;
    // DEFAULTS was pressed: asking first (0 CANCEL, 1 RESET highlighted). Too many lost their
    // settings to one click.
    bool   askDefaults  = false;
    // COPY PRESET was pressed: asking which code (0 CANCEL, 1 FIRST PERSON, 2 GRAPHICS highlighted).
    bool   askCopy      = false;
    double openedAt     = 0;  // when the menu last opened (the logo's light sweep counts from it)
    // Something just changed that only takes effect once the game restarts (the sound mods): saying
    // so, with an OK. restartText: what changed.
    bool   askRestart   = false;
    // The replay cameras were turned on with the first person mod on: said so in the middle of the
    // screen, with an OK (they can't be on together).
    bool   askReplayWarn = false;
    bool   warnModOn     = false;  // (which: the first person mod asked for, else the replay cameras)
    // A colour being picked (a Colors row's swatch clicked): which row and which of its two, its hue,
    // saturation and value (kept apart so the hue stays at grey), where its swatch is, what's being dragged
    // (0 nothing, 1 the square, 2 the hue), and its hex code being typed.
    int    pickRow      = -1;
    int    pickWhich    = 0;
    double pickHue = 0, pickSat = 0, pickVal = 0;
    float  pickAnchorX = 0, pickBelow = 0, pickAbove = 0;
    float  pickX = 0, pickY = 0, pickW = 0, pickH = 0;  // (as last drawn)
    int    pickDrag     = 0;
    bool   pickToggled  = false;
    bool   hexFocus     = false;
    std::string hexDraft;
    char   restartText[128] = "";
    // A preset being renamed (its index, -1: none): what's typed so far, and when typing started
    // (the caret blinks from then).
    int    renaming     = -1;
    std::string nameDraft;
    double renameStarted = 0;
    // The search box: what's typed (query: the same, trimmed), whether keys type into it, and when
    // typing started (the caret blinks from then).
    std::string search, query;
    bool   searchFocus  = false;
    double searchStarted = 0;
    // The settings list's scroll (pixels at the current scale), eased toward scrollTarget; the
    // scrollbar's thumb while it's dragged; and what the list showed (a new tab or search: back to the top).
    float  scroll       = 0;
    float  scrollTarget = 0;
    bool   scrollDrag   = false;
    float  scrollGrab   = 0;
    double scrollTime   = 0;
    int    listTab      = -1;
    std::string listQuery;
    // The red bar behind the current tab, sliding to a tab when it's chosen (in tabs, from the top).
    float  tabBar       = -1;
    double tabBarTime   = 0;
};
PanelState g_panel;

// Parts of the batch the fade leaves alone (the slider being adjusted, the cursor): [begin, end).
struct KeepRange { size_t begin, end; };
std::vector<KeepRange> g_keepRanges;
// The menu's own part of the batch (g_batch[g_menuBegin, g_menuEnd): not the vignette under it, nor
// the cursor or a question over it), drawn see-through as one (Config::menuOpacity; DrawBatch).
size_t g_menuBegin = 0, g_menuEnd = 0, g_menuCursor = SIZE_MAX;
constexpr float  kFadedOpacity = 0.06f;
constexpr double kAdjustHold   = 0.6;  // s the menu stays faded after the last arrow key step

// ---- The game's HUD parts and cursor while riding (Config::hidePitBoard / hideGameSpeedo / hideCursor)
// The cursor: activity is the mouse moving or a button / Esc going down; it shows it for a few
// seconds. The HUD: hidden all the while you ride, shown with the game's menu (GameMenuOverScene),
// which Esc opens: Esc presses to the game are counted for it (TakeGameEscapes).
constexpr ULONGLONG kRevealMs = 3000;
std::atomic<ULONGLONG> g_lastMouseActivity{ 0 };
std::atomic<int>       g_gameEscapes{ 0 };       // Esc presses that reached the game
// The game's pause key (its settings' pause_key, for the lap timer): its virtual key (0: none known), its
// scan code where two keys share the virtual key (0: any), whether it's an extended key; and its presses
// that reached the game.
std::atomic<unsigned>  g_pauseVk{ 0 }, g_pauseScan{ 0 };
std::atomic<bool>      g_pauseExtended{ false };
std::atomic<int>       g_pausePresses{ 0 };
bool IsPauseKey(unsigned vk, unsigned scan, bool extended)
{
    const unsigned want = g_pauseVk.load(std::memory_order_relaxed), wantScan = g_pauseScan.load(std::memory_order_relaxed);
    return want != 0 && vk == want && (wantScan == 0 || (scan == wantScan && extended == g_pauseExtended.load(std::memory_order_relaxed)));
}
std::atomic<bool>      g_keyMessages{ false };   // the game gets its keys as window messages
std::atomic<long long> g_lastMousePos{ 0 };   // (x << 32) | y, screen pixels
std::atomic<HWND>      g_gameWindow{ nullptr };

// ---- Sound mods (Config::soundPack*) ----------------------------------------------------------
// A switch turned in the panel installs or removes its pack right away (see sound_packs.h).
void SetStatus(const char* text, double now);
void StartFlagsPlacing();  // (the racing flags turned on: placed first - RacingFlagsFrame)
void StartPopupsPlacing();  // (the standings popups turned on: placed first - PopupsFrame)

void UpdateSoundPacks(double now)
{
    Config& cfg = EditConfig();
    bool* const switches[soundpacks::kCount] = { &cfg.soundPack125, &cfg.soundPack250, &cfg.soundPack250f, &cfg.soundPack450f,
                                                 &cfg.soundPack450fClear };
    // The two 450 packs replace the same stock engine: turning one on turns the other off (removed
    // first below, then the new one installed: its line is the one shown).
    if (cfg.soundPack450f && cfg.soundPack450fClear) {
        if (soundpacks::Installed(3))
            cfg.soundPack450f = false;       // (the clear one was just turned on)
        else
            cfg.soundPack450fClear = false;  // (the plain one was)
    }
    for (int i = 0; i < soundpacks::kCount; ++i) {
        if (*switches[i] == soundpacks::Installed(i))
            continue;
        const char* status = soundpacks::Set(i, *switches[i]);
        SetStatus(status, now);
        // (Installed or taken out: heard only once the game starts again. Not when it failed.)
        if (g_panel.open && (strstr(status, "RESTART") || strstr(status, "NEXT TIME") || strstr(status, "CLOSE THE GAME"))) {
            snprintf(g_panel.restartText, sizeof g_panel.restartText, "%s", status);
            g_panel.askRestart = true;
            g_panel.askChoice = 0;
        }
        *switches[i] = soundpacks::Installed(i);  // (back off if it couldn't be installed)
    }
}

#ifdef _WIN32
// ---- Fullscreen window (Config::fullscreenWindow) --------------------------------------------
// The game's window in windowed mode made borderless and stretched over its monitor; what it was
// (style, extended style, placement) is kept to put it back when the option is turned off. A
// window already bare and covering its monitor (the game's own fullscreen) is left alone.
struct FullscreenWindow {
    HWND            window = nullptr;   // the window made fullscreen (null: none)
    LONG_PTR        style = 0, exStyle = 0;
    WINDOWPLACEMENT placement{};
    ULONGLONG       lastTry = 0;
};
FullscreenWindow g_fullscreen;

constexpr LONG_PTR kFrameStyles   = WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
constexpr LONG_PTR kFrameExStyles = WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE;

void UpdateFullscreenWindow(HWND window, bool wanted)
{
    FullscreenWindow& f = g_fullscreen;
    if (!window || (GetWindowLongPtrW(window, GWL_STYLE) & WS_CHILD))
        return;  // drawn into a window inside another: not one to stretch
    if (f.window && (f.window != window || !IsWindow(f.window)))
        f.window = nullptr;  // the game made a new window: the old one's state is gone with it
    if (!wanted) {
        if (!f.window)
            return;
        // Back as it was: its frame, then its place and size.
        SetWindowLongPtrW(window, GWL_STYLE, f.style);
        SetWindowLongPtrW(window, GWL_EXSTYLE, f.exStyle);
        SetWindowPlacement(window, &f.placement);
        SetWindowPos(window, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_ASYNCWINDOWPOS);
        f.window = nullptr;
        Log("window: back to a normal window");
        return;
    }
    if (IsIconic(window))
        return;  // minimised: nothing to fill
    MONITORINFO monitor{};
    monitor.cbSize = sizeof monitor;
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor))
        return;
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    RECT rect;
    if (!GetWindowRect(window, &rect))
        return;
    // One pixel taller than the screen (the extra row is off its bottom edge): a window exactly the
    // size of the screen is taken for real fullscreen and no longer synced to the screen by Windows,
    // which tears the picture into bands whenever the game runs without vsync. The taskbar still
    // goes behind it.
    const RECT& m = monitor.rcMonitor;
    const RECT target = { m.left, m.top, m.right, m.bottom + 1 };
    const bool bare = !(style & (WS_CAPTION | WS_THICKFRAME));
    if (bare && (EqualRect(&rect, &target) || EqualRect(&rect, &m)))
        return;  // already fullscreen (ours, or the game's own)
    // At most once a second, so a window that won't take it isn't fought every frame.
    const ULONGLONG now = GetTickCount64();
    if (now - f.lastTry < 1000)
        return;
    f.lastTry = now;
    if (!f.window) {
        f.window = window;
        f.style = style;
        f.exStyle = GetWindowLongPtrW(window, GWL_EXSTYLE);
        f.placement.length = sizeof f.placement;
        GetWindowPlacement(window, &f.placement);
        Log("window: fullscreen window (%ldx%ld, borderless, one pixel taller than the screen so it stays in sync with it)",
            monitor.rcMonitor.right - monitor.rcMonitor.left,
            monitor.rcMonitor.bottom - monitor.rcMonitor.top);
    }
    if (IsZoomed(window))
        ShowWindow(window, SW_RESTORE);  // a maximised window keeps its own size
    SetWindowLongPtrW(window, GWL_STYLE, style & ~kFrameStyles);
    SetWindowLongPtrW(window, GWL_EXSTYLE, GetWindowLongPtrW(window, GWL_EXSTYLE) & ~kFrameExStyles);
    SetWindowPos(window, nullptr, target.left, target.top, target.right - target.left, target.bottom - target.top,
                 SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_ASYNCWINDOWPOS);
}

#else
void UpdateFullscreenWindow(HWND, bool) {}  // (the window manager's own fullscreen)
#endif

void NoteMouseActivity()
{
    // For automated tests: the real mouse (whoever is at the desk) doesn't count.
    static const bool testIdle = GetEnvironmentVariableA("MXCAM_TEST_MOUSE_IDLE", nullptr, 0) > 0;
    if (testIdle)
        return;
    POINT p;
    if (!GetCursorPos(&p))
        return;
    const long long packed = (static_cast<long long>(p.x) << 32) | static_cast<unsigned int>(p.y);
    const bool moved = g_lastMousePos.exchange(packed) != packed;
    const bool pressed = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) || (GetAsyncKeyState(VK_RBUTTON) & 0x8000) ||
                         (GetAsyncKeyState(VK_MBUTTON) & 0x8000) || (GetAsyncKeyState(VK_ESCAPE) & 0x8000);
    if (moved || pressed)
        g_lastMouseActivity = GetTickCount64();
}

struct Input {
    float mx = -1, my = -1;
    bool  inside = false, down = false, pressed = false, released = false;
    int   nav = 0;   // -1 up, +1 down
    int   step = 0;  // -1 left, +1 right
    bool  activate = false, coarse = false;
    bool  rename = false;  // F2: rename the preset in use (with the presets focused)
    float wheel = 0;       // mouse wheel notches since the last frame (+ away from you: up the list)

    bool Inside(float x, float y, float w, float h) const
    {
        return inside && mx >= x && mx < x + w && my >= y && my < y + h;
    }
};

struct KeyState {
    bool   down = false;
    double nextRepeat = 0;
};
struct Keys {
    KeyState menu, escape, up, downArrow, left, right, enter, space, mouse, f2;
};
Keys g_keys;

// Edge-triggered key poll; with repeat, a held key fires again after 0.35 s, then every 45 ms.
bool PollKey(KeyState& key, int vk, bool repeat, double now)
{
    const bool down = vk > 0 && (GetAsyncKeyState(vk) & 0x8000) != 0;
    bool fire = false;
    if (down && !key.down) {
        fire = true;
        key.nextRepeat = now + 0.35;
    } else if (down && repeat && now >= key.nextRepeat) {
        fire = true;
        key.nextRepeat = now + 0.045;
    }
    key.down = down;
    return fire;
}

double Seconds()
{
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return static_cast<double>(now.QuadPart) / static_cast<double>(frequency.QuadPart);
}

std::atomic<bool> g_menuOpen{ false };  // read by the window procedure (the window's thread)
bool g_openReplayKeys = false;      // VIEW CONTROLS clicked on the replay bar: the menu opens on the replay keys
bool g_scrollToReplayKeys = false;  // (and its list is scrolled to them)
std::atomic<int> g_replayHot[4] = { 0, 0, 0, 0 };  // the replay bar: clicks there go to it, not the game
std::atomic<bool> g_replayAiming{ false };          // the replay's free camera: the right button aims it, not the game's
std::atomic<int>  g_replayWheel{ 0 };               // the wheel turned with the right button held there: it rolls it
extern std::atomic<int> g_timerHot[4];      // (the lap timer's, below)
extern std::atomic<int> g_standingsHot[4];  // (the standings', below)
extern std::atomic<int> g_flagsHot[4];      // (the racing flags', below)
extern std::atomic<int> g_popupsHot[4];     // (the standings popups', below)
extern std::atomic<int> g_speedoHot[4];      // (the speedometer's, below)
void SetTimerHot(float x, float y, float w, float h);
std::atomic<int>  g_wheelDelta{ 0 };    // the mouse wheel while the menu is open (WHEEL_DELTA a notch)
#ifdef _WIN32
HWND    g_hookedWindow   = nullptr;
WNDPROC g_previousProc   = nullptr;
bool    g_windowUnicode  = true;
#endif

#ifdef _WIN32
LRESULT CALLBACK PanelWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    // (The mod's own typing into the game's console - a setup loaded or saved - goes straight on,
    // first: its Esc that closes the console isn't counted as the game's menu opening.)
    if ((message == WM_KEYDOWN || message == WM_KEYUP || message == WM_CHAR) && setups::Injected(static_cast<long long>(lParam)))
        return g_windowUnicode ? CallWindowProcW(g_previousProc, window, message, wParam, lParam)
                               : CallWindowProcA(g_previousProc, window, message, wParam, lParam);
    // Esc going down for the game (not held, not to this panel, which keeps presses to itself): the
    // game's menu opens or closes (the hidden HUD parts show with it).
    if (message == WM_KEYDOWN) {
        g_keyMessages = true;
        if (wParam == VK_ESCAPE && !(lParam & (1 << 30)) && !g_menuOpen.load(std::memory_order_relaxed))
            ++g_gameEscapes;
        if (!(lParam & (1 << 30)) && !g_menuOpen.load(std::memory_order_relaxed) &&
            IsPauseKey(static_cast<unsigned>(wParam), static_cast<unsigned>((lParam >> 16) & 0xFF), ((lParam >> 24) & 1) != 0))
            ++g_pausePresses;
    }
    // The game's cursor while riding (Config::hideCursor), if it's the system's: none over the
    // game while the mouse is left alone. A move sends this first, and shows the game's again.
    if (message == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT && !g_menuOpen.load(std::memory_order_relaxed)) {
        NoteMouseActivity();
        if (HideGameOverlayNow(true)) {
            SetCursor(nullptr);
            return TRUE;
        }
    }
    // The replay controls: the game's playback keys pressed by hand followed; a press on the bar goes to it only.
    if (message == WM_KEYDOWN && !(lParam & (1 << 30)) && !g_menuOpen.load(std::memory_order_relaxed))
        replayui::NoteKeyDown(static_cast<unsigned>(wParam));
    if ((message == WM_RBUTTONDOWN || message == WM_RBUTTONUP || message == WM_RBUTTONDBLCLK) &&
        !g_menuOpen.load(std::memory_order_relaxed) && g_replayAiming.load(std::memory_order_relaxed))
        return 0;
    if (message == WM_MOUSEWHEEL && !g_menuOpen.load(std::memory_order_relaxed) && g_replayAiming.load(std::memory_order_relaxed) &&
        (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0) {
        g_replayWheel += GET_WHEEL_DELTA_WPARAM(wParam);
        return 0;
    }
    if ((message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK || message == WM_RBUTTONDOWN) &&
        !g_menuOpen.load(std::memory_order_relaxed) && g_replayHot[2].load() > 0) {
        const int x = static_cast<short>(LOWORD(lParam)), y = static_cast<short>(HIWORD(lParam));
        if (x >= g_replayHot[0].load() && y >= g_replayHot[1].load() && x < g_replayHot[0].load() + g_replayHot[2].load() &&
            y < g_replayHot[1].load() + g_replayHot[3].load())
            return 0;
    }
    // The lap timer: a press on it (unpinned) or its pin goes to it only.
    if ((message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) && !g_menuOpen.load(std::memory_order_relaxed) &&
        g_timerHot[2].load() > 0) {
        const int x = static_cast<short>(LOWORD(lParam)), y = static_cast<short>(HIWORD(lParam));
        if (x >= g_timerHot[0].load() && y >= g_timerHot[1].load() && x < g_timerHot[0].load() + g_timerHot[2].load() &&
            y < g_timerHot[1].load() + g_timerHot[3].load())
            return 0;
    }
    if ((message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) && !g_menuOpen.load(std::memory_order_relaxed) &&
        g_flagsHot[2].load() > 0) {
        const int x = static_cast<short>(LOWORD(lParam)), y = static_cast<short>(HIWORD(lParam));
        if (x >= g_flagsHot[0].load() && y >= g_flagsHot[1].load() && x < g_flagsHot[0].load() + g_flagsHot[2].load() &&
            y < g_flagsHot[1].load() + g_flagsHot[3].load())
            return 0;
    }
    if ((message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) && !g_menuOpen.load(std::memory_order_relaxed) &&
        g_popupsHot[2].load() > 0) {
        const int x = static_cast<short>(LOWORD(lParam)), y = static_cast<short>(HIWORD(lParam));
        if (x >= g_popupsHot[0].load() && y >= g_popupsHot[1].load() && x < g_popupsHot[0].load() + g_popupsHot[2].load() &&
            y < g_popupsHot[1].load() + g_popupsHot[3].load())
            return 0;
    }
    if ((message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) && !g_menuOpen.load(std::memory_order_relaxed) &&
        g_speedoHot[2].load() > 0) {
        const int x = static_cast<short>(LOWORD(lParam)), y = static_cast<short>(HIWORD(lParam));
        if (x >= g_speedoHot[0].load() && y >= g_speedoHot[1].load() && x < g_speedoHot[0].load() + g_speedoHot[2].load() &&
            y < g_speedoHot[1].load() + g_speedoHot[3].load())
            return 0;
    }
    if ((message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) && !g_menuOpen.load(std::memory_order_relaxed) &&
        g_standingsHot[2].load() > 0) {
        const int x = static_cast<short>(LOWORD(lParam)), y = static_cast<short>(HIWORD(lParam));
        if (x >= g_standingsHot[0].load() && y >= g_standingsHot[1].load() && x < g_standingsHot[0].load() + g_standingsHot[2].load() &&
            y < g_standingsHot[1].load() + g_standingsHot[3].load())
            return 0;
    }
    if (g_menuOpen.load(std::memory_order_relaxed)) {
        if (message == WM_MOUSEWHEEL)
            g_wheelDelta += GET_WHEEL_DELTA_WPARAM(wParam);
        switch (message) {
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                SetCursor(nullptr);  // the panel draws its own cursor
                return TRUE;
            }
            break;
        // Presses go to the panel only. Releases (WM_KEYUP, WM_*BUTTONUP) still reach the game so
        // nothing it saw go down can get stuck; Alt combinations (WM_SYSKEYDOWN) pass too.
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONDBLCLK:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        case WM_KEYDOWN:
        case WM_CHAR:
            return 0;
        default:
            break;
        }
    }
    return g_windowUnicode ? CallWindowProcW(g_previousProc, window, message, wParam, lParam)
                           : CallWindowProcA(g_previousProc, window, message, wParam, lParam);
}

void SubclassWindow(HWND window)
{
    if (window == g_hookedWindow)
        return;
    // A recreated window (e.g. a fullscreen switch): give the old one its procedure back.
    if (g_hookedWindow && IsWindow(g_hookedWindow) &&
        GetWindowLongPtrW(g_hookedWindow, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(&PanelWindowProc)) {
        SetWindowLongPtrW(g_hookedWindow, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_previousProc));
    }
    g_windowUnicode = IsWindowUnicode(window) != FALSE;
    // Read the old procedure first so a message arriving mid-swap can always be forwarded.
    g_previousProc = reinterpret_cast<WNDPROC>(g_windowUnicode ? GetWindowLongPtrW(window, GWLP_WNDPROC)
                                                               : GetWindowLongPtrA(window, GWLP_WNDPROC));
    if (g_windowUnicode)
        SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&PanelWindowProc));
    else
        SetWindowLongPtrA(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&PanelWindowProc));
    g_hookedWindow = window;
}

#else
// (Linux: the game's X11 events pass linux/input_linux.cpp, which asks the panel with
// OverlayTakesInput and gives it the wheel with OverlayWheel.)
void SubclassWindow(HWND) {}
#endif

void OpenPanel(HWND window)
{
    SetTimerHot(0, 0, 0, 0);  // (the lap timer: not moved while the menu's open)
    SubclassWindow(window);
    g_panel.open = true;
    g_panel.dragging = -1;
    g_panel.pressedItem = -1;
    g_panel.listening = -1;
    g_panel.closeRequest = false;
    g_panel.openedAt = Seconds();
    g_menuOpen = true;
    Log("panel: opened");
}

void FinishRename(bool keep, double now);
void ClearSearch();

// A setup's rename (SETUPS, RENAME): the name typed kept (its file renamed), or not.
void FinishSetupRename(bool keep, double now)
{
    if (g_panel.setupRenaming.empty())
        return;
    const std::string from = g_panel.setupRenaming, to = g_panel.setupRenameDraft;
    g_panel.setupRenaming.clear();
    if (!keep || to == from)
        return;
    const char* why = setups::Rename(from, to);
    char text[160];
    snprintf(text, sizeof text, "%s", why ? why : ("RENAMED " + from + " TO " + to).c_str());
    SetStatus(text, now);
}

void ClosePanel()
{
    if (g_panel.renaming >= 0)
        FinishRename(true, Seconds());
    FinishSetupRename(true, Seconds());
    ClearSearch();
    g_panel.scrollDrag = false;
    g_panel.askDefaults = false;
    g_panel.askCopy = false;
    g_panel.askRestart = false;
    g_panel.askReplayWarn = false;
    g_panel.pickRow = -1;
    g_panel.hexFocus = false;
    g_panel.open = false;
    g_panel.dragging = -1;
    g_panel.listening = -1;
    g_menuOpen = false;
    Log("panel: closed%s", g_panel.dirty ? " (unsaved changes kept for this session)" : "");
}

Input ReadInput(HWND window, bool focus, int width, int height, double now)
{
    Input in;
    const bool up    = PollKey(g_keys.up, VK_UP, true, now);
    const bool down  = PollKey(g_keys.downArrow, VK_DOWN, true, now);
    const bool left  = PollKey(g_keys.left, VK_LEFT, true, now);
    const bool right = PollKey(g_keys.right, VK_RIGHT, true, now);
    const bool enter = PollKey(g_keys.enter, VK_RETURN, false, now);
    const bool space = PollKey(g_keys.space, VK_SPACE, false, now);
    const bool f2    = PollKey(g_keys.f2, VK_F2, false, now);
    const bool wasDown = g_keys.mouse.down;
    PollKey(g_keys.mouse, VK_LBUTTON, false, now);
    if (!focus) {
        g_wheelDelta = 0;
        return in;
    }

    POINT cursor;
    if (GetCursorPos(&cursor) && ScreenToClient(window, &cursor)) {
        in.mx = static_cast<float>(cursor.x);
        in.my = static_cast<float>(cursor.y);
        in.inside = cursor.x >= 0 && cursor.y >= 0 && cursor.x < width && cursor.y < height;
    }
    in.down     = g_keys.mouse.down;
    in.pressed  = in.down && !wasDown && in.inside;
    in.released = !in.down && wasDown;
    in.nav      = (down ? 1 : 0) - (up ? 1 : 0);
    in.step     = (right ? 1 : 0) - (left ? 1 : 0);
    in.activate = enter || space;
    in.rename   = f2;
    in.wheel    = static_cast<float>(g_wheelDelta.exchange(0)) / WHEEL_DELTA;
    in.coarse   = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    return in;
}

const char* KeyName(int vk)
{
    if (vk <= 0)
        return "NONE";
    static char name[32];
    const UINT scanCode = MapVirtualKeyA(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
    if (!scanCode || GetKeyNameTextA(static_cast<LONG>(scanCode << 16), name, sizeof name) <= 0)
        snprintf(name, sizeof name, "KEY %02X", vk);
    for (char* c = name; *c; ++c)
        *c = static_cast<char>(toupper(static_cast<unsigned char>(*c)));
    return name;
}

void SetStatus(const char* text, double now)
{
    snprintf(g_panel.status, sizeof g_panel.status, "%s", text);
    g_panel.statusUntil = now + 2.5;
}

// The first keyboard key to go down since the last call, or 0. Mouse buttons don't count.
int PollNewKey()
{
    static bool wasDown[256];
    int pressed = 0;
    for (int vk = VK_BACK; vk < 0xFF; ++vk) {
        if (vk >= VK_LSHIFT && vk <= VK_RMENU)  // reported as plain Shift / Ctrl / Alt as well
            continue;
        const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        if (down && !wasDown[vk] && !pressed)
            pressed = vk;
        wasDown[vk] = down;
    }
    return pressed;
}

// ---- Typing: a preset's name, the search -------------------------------------------------------
// Typed straight from the keyboard (the game's window may never be sent key messages), each key
// made its character by the keyboard layout, with Shift, Caps Lock and AltGr. Renaming: Enter keeps
// the name, Esc (OverlayFrame) leaves it as it was, and clicking anywhere else keeps it. Search:
// Enter stops typing (the results stay), Esc clears it.
constexpr int kSearchMax = 32;
struct Typing {
    bool   down[256] = {};
    double repeatAt[256] = {};
};
Typing g_typing;

bool TypingKey(int vk)
{
    return vk != VK_SHIFT && vk != VK_CONTROL && vk != VK_MENU && vk != VK_CAPITAL && !(vk >= VK_LSHIFT && vk <= VK_RMENU);
}

void PrimeTyping()
{
    for (int vk = VK_BACK; vk < 0xFF; ++vk)  // keys already held (the F2 that got here) aren't typed
        g_typing.down[vk] = TypingKey(vk) && (GetAsyncKeyState(vk) & 0x8000) != 0;
}

void StartRename(int preset, double now)
{
    g_panel.searchFocus = false;
    g_panel.renaming = preset;
    g_panel.nameDraft = PresetName(preset);
    g_panel.renameStarted = now;
    g_panel.listening = -1;
    PrimeTyping();
    Log("panel: renaming preset %d", preset + 1);
}

void FinishRename(bool keep, double now)
{
    const int preset = g_panel.renaming;
    g_panel.renaming = -1;
    if (preset < 0 || !keep || g_panel.nameDraft == PresetName(preset))
        return;
    SetPresetName(preset, g_panel.nameDraft);
    g_panel.dirty = true;
    char text[96];
    snprintf(text, sizeof text, "PRESET %d IS NOW \"%s\" - SAVE TO KEEP IT", preset + 1, PresetLabel(preset).c_str());
    SetStatus(text, now);
}

void UpdateQuery()
{
    const std::string& s = g_panel.search;
    const size_t a = s.find_first_not_of(' ');
    g_panel.query = a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(' ') - a + 1);
}

void StartSearch(double now)
{
    if (g_panel.renaming >= 0)
        FinishRename(true, now);
    g_panel.searchFocus = true;
    g_panel.notes = false;
    g_panel.searchStarted = now;
    g_panel.listening = -1;
    PrimeTyping();
}

void ClearSearch()
{
    g_panel.search.clear();
    g_panel.searchFocus = false;
    UpdateQuery();
}

// The keys typed since the last call, into text (printable ASCII, at most maxLength characters):
// true if Enter was pressed.
bool TypeInto(std::string& text, int maxLength, double now)
{
    bool entered = false;
    BYTE state[256] = {};
    const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0, alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000)
        state[VK_SHIFT] = 0x80;
    if (ctrl)
        state[VK_CONTROL] = 0x80;
    if (alt)
        state[VK_MENU] = 0x80;
    if (GetKeyState(VK_CAPITAL) & 1)
        state[VK_CAPITAL] = 0x01;
    for (int vk = VK_BACK; vk < 0xFF; ++vk) {
        if (!TypingKey(vk))
            continue;
        const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        bool fire = false;
        if (down && !g_typing.down[vk]) {
            fire = true;
            g_typing.repeatAt[vk] = now + 0.4;
        } else if (down && now >= g_typing.repeatAt[vk]) {
            fire = true;
            g_typing.repeatAt[vk] = now + 0.05;
        }
        g_typing.down[vk] = down;
        if (!fire || entered || vk == VK_ESCAPE)
            continue;
        std::string& draft = text;
        if (vk == VK_RETURN) {
            entered = true;
            continue;
        }
        if (vk == VK_BACK) {
            if (ctrl)
                draft.clear();
            else if (!draft.empty())
                draft.pop_back();
            continue;
        }
        if (vk == VK_DELETE) {
            draft.clear();
            continue;
        }
        if (ctrl && !alt)
            continue;  // (Ctrl + a letter isn't one; Ctrl + Alt is AltGr)
        wchar_t out[4];
        const int n = ToUnicode(static_cast<UINT>(vk), MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC), state, out, 4,
                                0x4 /* leave the keyboard's dead-key state alone */);
        if (n == 1 && out[0] >= 32 && out[0] <= 126 && static_cast<int>(draft.size()) < maxLength)
            draft += static_cast<char>(out[0]);
    }
    return entered;
}

// Is row i in the list now: the current tab's rows, or with a search typed, every row on any tab
// whose name, section or tab has it (any case).
std::string UpperText(std::string text)
{
    for (char& c : text)
        c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
    return text;
}

std::string LowerText(std::string text)
{
    for (char& c : text)
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return text;
}

bool Contains(const char* text, const std::string& query)
{
    if (!text || query.empty())
        return false;
    const size_t n = strlen(text), m = query.size();
    for (size_t i = 0; i + m <= n; ++i) {
        size_t k = 0;
        while (k < m && tolower(static_cast<unsigned char>(text[i + k])) == tolower(static_cast<unsigned char>(query[k])))
            ++k;
        if (k == m)
            return true;
    }
    return false;
}

// A row's section: its own, or the last one above it on its tab.
const char* RowSection(int i)
{
    for (int r = i; r >= 0 && kRows[r].tab == kRows[i].tab; --r)
        if (kRows[r].section)
            return kRows[r].section;
    return "";
}

// A weather's own settings: only with that weather chosen.
bool WeatherRowHidden(const RowDef& def, const Config& cfg)
{
    const bool rainRow = def.number == &Config::rainfall || def.number == &Config::rainWind || def.number == &Config::wetness ||
                         def.number == &Config::puddles || def.number == &Config::rainReflections ||
                         def.number == &Config::lightning || def.number == &Config::lightningSound ||
                         def.number == &Config::rainSound || def.number == &Config::screenDrops ||
                         def.number == &Config::waterSpray;
    const bool snowRow = def.number == &Config::snowAmount || def.number == &Config::snowDepth || def.number == &Config::snowfall || def.number == &Config::snowWind || def.number == &Config::snowSound ||
                         def.number == &Config::snowTires;
    const bool autumnRow = def.number == &Config::leafAmount || def.number == &Config::leafFall ||
                           def.number == &Config::leafWind || def.number == &Config::leafRoost;
    const bool lightsRow = def.number == &Config::lightsGlow || def.number == &Config::lightsGlowSize ||
                           def.number == &Config::lightsGround || def.number == &Config::lightsReach ||
                           def.option == &Config::lightsColor;
    // (The GoPro's "Mount out" only on a side mount.)
    if (def.number == &Config::sideOut && cfg.replayMount != 1 && cfg.replayMount != 2)
        return true;
    return (rainRow && cfg.weather != kWeatherRain) || (snowRow && cfg.weather != kWeatherSnow) ||
           (autumnRow && cfg.weather != kWeatherAutumn) || ((def.option == &Config::standingsSkin || def.flag == &Config::standingsPages || def.flag == &Config::standingsPopups) && !cfg.standings) ||
           (def.flag == &Config::standingsPages && cfg.standingsView == 1) ||
           (def.option == &Config::speedoUnits && !cfg.speedometer) ||
           (def.number == &Config::jerseyLooseMinutes && cfg.jerseyUntuck != 2) ||
           (def.option == &Config::jerseyFit && cfg.jerseyUntuck == 0) ||
           ((def.pad == &Config::trickControl || def.key == &Config::trickKey) && !cfg.supermanTrick) ||
           ((def.pad == &Config::nacControl || def.key == &Config::nacKey) && !cfg.nacTrick) ||
           ((def.pad == &Config::tearOffControl || def.key == &Config::tearOffKey || def.number == &Config::goggleDirt) && !cfg.tearOff) ||
           (def.number == &Config::goggleDirtMinutes && (!cfg.tearOff || cfg.goggleDirt <= 0.0)) ||
           (lightsRow && !cfg.stadiumLights);
}

bool RowShown(int i)
{
    if (i < 0 || i >= kRowCount || g_panel.notes)
        return false;
    const RowDef& def = kRows[i];
    if (WeatherRowHidden(def, EditConfig()))
        return false;
    if (g_panel.skinsOpen && g_panel.tab == kTabExperimental && g_panel.query.empty())
        return false;  // (the skin & gear selector has the box)
    if (g_panel.query.empty())
        return def.tab == g_panel.tab;
    return Contains(def.label, g_panel.query) || Contains(RowSection(i), g_panel.query) || Contains(kTabs[def.tab], g_panel.query);
}

void StartListening(int row)
{
    g_panel.listening = row;
    PollNewKey();  // keys already held (the Enter that got here) don't count as the answer
    if (kRows[row].kind == RowKind::Pad)
        gamepad::StartCapture();  // nor do controls already held
}


void Upper(const char* text, char* out, size_t size)
{
    size_t i = 0;
    for (; text[i] && i + 1 < size; ++i)
        out[i] = static_cast<char>(toupper(static_cast<unsigned char>(text[i])));
    out[i] = '\0';
}

// Keys the panel steers with, or that another hotkey already has, can't be taken.
const char* KeyConflict(int vk, int Config::* field, const Config& cfg)
{
    switch (vk) {
    case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT: case VK_RETURN: case VK_SPACE: case VK_SHIFT:
        return "USED BY THE MENU";
    default:
        break;
    }
    const struct { int Config::* key; const char* what; } bound[] = {
        { &Config::menuKey,         "THE MENU KEY" },
        { &Config::toggleKey,       "THE FIRST PERSON MOD KEY" },
        { &Config::shaderToggleKey, "THE SHADERS KEY" },
        { &Config::reloadKey,       "THE RELOAD KEY (MXCAM.INI)" },
        { &Config::dumpKey,         "THE FRAME DUMP KEY (MXCAM.INI)" },
        { &Config::traceKey,        "THE TRACE KEY (MXCAM.INI)" },
        { &Config::trickKey,        "THE SUPERMAN KEY" },
        { &Config::nacKey,          "THE NAC-NAC KEY" },
        { &Config::tearOffKey,      "THE TEAR-OFF KEY" },
    };
    for (const auto& b : bound)
        if (b.key != field && cfg.*b.key == vk)
            return b.what;
    return nullptr;
}

// A controller row is waiting: a control pressed on the controller is taken (unless another look
// has it); on the keyboard, Backspace / Delete clears the bind and Esc cancels.
void ListenForPad(double now)
{
    const RowDef& def = kRows[g_panel.listening];
    const int vk = PollNewKey();
    gamepad::Control control = gamepad::PollCapture();
    if (!vk && control == gamepad::kNone)
        return;
    if (vk && vk != VK_BACK && vk != VK_DELETE && vk != VK_ESCAPE && control == gamepad::kNone)
        return;  // other keys: still waiting for the controller
    g_panel.listening = -1;
    g_panel.listenEnded = now;
    if (vk == VK_ESCAPE)
        return;
    if (vk == VK_BACK || vk == VK_DELETE)
        control = gamepad::kNone;

    Config& cfg = EditConfig();
    char text[128], label[64];
    Upper(def.label, label, sizeof label);
    const struct { int Config::* field; const char* what; } looks[] = {
        { &Config::lookLeftControl,  "LOOK LEFT" },
        { &Config::lookRightControl, "LOOK RIGHT" },
        { &Config::lookBackControl,  "LOOK BACK" },
        { &Config::trickControl,     "THE SUPERMAN BUTTON" },
        { &Config::nacControl,       "THE NAC-NAC BUTTON" },
        { &Config::tearOffControl,   "THE TEAR-OFF BUTTON" },
    };
    for (const auto& l : looks) {
        if (control != gamepad::kNone && l.field != def.pad && cfg.*l.field == control) {
            snprintf(text, sizeof text, "%s IS ALREADY %s", gamepad::ControlName(control), l.what);
            SetStatus(text, now);
            return;
        }
    }
    int& bound = cfg.*def.pad;
    if (bound != control) {
        bound = control;
        g_panel.dirty = true;
    }
    snprintf(text, sizeof text, "%s: %s - NOT SAVED YET", label, gamepad::ControlName(control));
    SetStatus(text, now);
}

// A key row is waiting: Esc cancels, any other key is taken (unless it clashes).
void ListenForKey(double now)
{
    if (!RowShown(g_panel.listening)) {  // switched tabs (or searched) with the mouse
        g_panel.listening = -1;
        return;
    }
    if (kRows[g_panel.listening].kind == RowKind::Pad) {
        ListenForPad(now);
        return;
    }
    int vk = PollNewKey();
    if (!vk)
        return;
    const RowDef& def = kRows[g_panel.listening];
    g_panel.listening = -1;
    g_panel.listenEnded = now;
    if (vk == VK_ESCAPE)
        return;

    Config& cfg = EditConfig();
    char text[128], label[64];
    Upper(def.label, label, sizeof label);
    if ((def.key == &Config::trickKey || def.key == &Config::nacKey || def.key == &Config::tearOffKey) && (vk == VK_BACK || vk == VK_DELETE))
        vk = 0;  // (the keys that can be left unbound)
    if (const char* conflict = KeyConflict(vk, def.key, cfg)) {
        snprintf(text, sizeof text, "%s IS ALREADY %s", KeyName(vk), conflict);
        SetStatus(text, now);
        return;
    }
    int& key = cfg.*def.key;
    if (key != vk) {
        key = vk;
        g_panel.dirty = true;
    }
    g_keys.menu.down = true;  // the press that picked the key must not also close the panel
    snprintf(text, sizeof text, "%s: %s - NOT SAVED YET", label, KeyName(vk));
    SetStatus(text, now);
}

// ===========================================================================
// The panel (immediate mode: layout, input and drawing in one pass)
// ===========================================================================
void FormatValue(const RowDef& def, double value, char* out, size_t size)
{
    if (def.number == &Config::markCacheSegs) {
        // The mark cache: the count it keeps, and the memory it costs (both wheels, kMarkSegBytes
        // a segment), so the size can be weighed before it's set.
        // (With every bike's marks on, theirs as well: a cache of their own, four times one of yours.)
        const double bytes = value * (GetConfig().marksEveryBike ? 6.0 : 2.0) * static_cast<double>(kMarkSegBytes);
        snprintf(out, size, "%.0f segs: %.1f MB", value, bytes / (1024.0 * 1024.0));
        return;
    }
    if (def.zeroText && value <= def.min + def.step * 0.5) {
        snprintf(out, size, "%s", def.zeroText);
    } else if (def.clock) {
        const int minutes = static_cast<int>(std::lround(value * 60.0)) % (24 * 60);
        snprintf(out, size, "%02d:%02d", minutes / 60, minutes % 60);
    } else if (def.min < 0)
        snprintf(out, size, "%+.*f%s", def.decimals, value * def.display, def.unit);
    else
        snprintf(out, size, "%.*f%s", def.decimals, value * def.display, def.unit);
}

void SetSlider(const RowDef& def, double& value, double wanted)
{
    const double snapped = def.min + std::round((wanted - def.min) / def.step) * def.step;
    const double clamped = Clamp(snapped, def.min, def.max);
    if (clamped != value) {
        value = clamped;
        g_panel.dirty = true;
    }
}

void SetFlag(bool& flag, bool wanted)
{
    if (flag != wanted) {
        flag = wanted;
        g_panel.dirty = true;
    }
}

void SetOption(int& option, int wanted)
{
    if (option != wanted) {
        option = wanted;
        g_panel.dirty = true;
    }
}

// Rows that currently have no effect are drawn dimmed (they can still be adjusted).
bool RowInactive(const RowDef& def, const Config& cfg)
{
    if (def.locked || (def.customOnly && !cfg.customCamera))
        return true;
    // (Controller look and its angle and speed work with the mod off too.)
    const bool lookRow = def.flag == &Config::controllerLook || def.number == &Config::lookSideDeg ||
                         def.number == &Config::lookTurnSpeed;
    // (The custom camera's look offsets, on the GAMEPLAY tab now, are the first person mod's too.)
    const bool lookOffset = def.number == &Config::lookSideForward || def.number == &Config::lookSideHeight ||
                            def.number == &Config::lookBackForward || def.number == &Config::lookBackHeight;
    if ((def.tab == kTabFirstPerson || lookOffset) && !cfg.enabled && def.flag != &Config::enabled && !lookRow &&
        def.number != &Config::hillTilt)  // (the third person hill tilt works with the mod off)
        return true;  // the first person mod is off
    if (def.number == &Config::panBlur)
        return !cfg.shaders;
    if (def.flag == &Config::panBlurRiding)
        return !cfg.shaders || cfg.panBlur <= 0.0;
    if (def.tab == kTabReplay && (def.number || def.option)) {  // a replay camera's settings, while it's off
        const bool chase = def.number == &Config::replayDistance || def.number == &Config::replayHeight ||
                           def.number == &Config::replayPitchDeg;
        return chase ? !cfg.replayThirdLock : !cfg.replayCameras;
    }
    if (def.number == &Config::gamerTagDistance || def.number == &Config::gamerTagSize || def.flag == &Config::gamerTagPlace)
        return !cfg.gamerTags;
    if (def.tab == kTabGraphics || def.tab == kTabExperimental) {  // the shaders' rows: off with the master switch, or what they refine
        if (def.flag == &Config::shaders || def.flag == &Config::fullscreenWindow)
            return false;
        if (!cfg.shaders)
            return true;
        if (def.flag == &Config::moveSun || def.flag == &Config::hideGameFlare || def.number == &Config::nightBrightness)
            return cfg.timeOfDay < 0;
        if (def.option == &Config::dirtTexture)  // (it builds on the dirt detail)
            return cfg.dirtDetail <= 0;
        if (def.number == &Config::shadowLength)  // (screen-space: only without the shadow map)
            return cfg.shadows <= 0 || cfg.shadowMap;
        if (def.flag == &Config::shadowMap)
            return cfg.shadows <= 0;
        if (def.number == &Config::shadowDistance || def.option == &Config::shadowResolution)
            return cfg.shadows <= 0 || !cfg.shadowMap;
        if (def.number == &Config::headlight)
            return cfg.timeOfDay < 0;
        if (def.number == &Config::headlightBeamDeg || def.number == &Config::headlightAimDeg ||
            def.flag == &Config::headlightEveryBike || def.option == &Config::headlightColor)
            return cfg.timeOfDay < 0 || cfg.headlight <= 0;
        if (def.number == &Config::roostDust || def.flag == &Config::roostEveryBike)
            return cfg.roost <= 0.0;
        if (def.number == &Config::rainWind || def.number == &Config::rainSound || def.number == &Config::screenDrops)
            return cfg.rainfall <= 0.0;
        if (def.number == &Config::rainReflections || def.number == &Config::waterSpray)
            return cfg.wetness <= 0.0 && cfg.puddles <= 0.0;
        if (def.number == &Config::lightningSound)
            return cfg.lightning <= 0.0;
        if (def.number == &Config::snowWind)
            return cfg.snowfall <= 0.0;
        if (def.number == &Config::snowSound)
            return cfg.snowfall <= 0.0 && cfg.snowWind <= 0.0;
        if (def.number == &Config::dirtScale)
            return cfg.dirtDetail <= 0;
        if (def.number == &Config::markCacheSegs || def.flag == &Config::treadPrints)
            return cfg.tireMarks <= 0;
        if (def.number == &Config::dirtDepth)  // (the depth of Realistic dirt's own relief)
            return cfg.realDirt <= 0;
        if (def.number == &Config::dofFocus)
            return cfg.depthOfField <= 0;
    }
    return false;
}

// The panel's size at scale 1 (pixels at 1080p); the window's scale fits it, with a margin.
constexpr float kPanelW = 1400.0f, kPanelH = 800.0f;

float PanelHeightAtScale1() { return kPanelH + 2.0f * 16.0f; }

#ifdef _WIN32
// The Windows clipboard, for preset codes (shared as text: Discord and the like).
bool CopyToClipboard(const std::string& text)
{
    HWND owner = g_hookedWindow ? g_hookedWindow : g_gameWindow.load();
    if (!OpenClipboard(owner))
        return false;
    bool ok = false;
    EmptyClipboard();
    const int wide = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (HGLOBAL memory = wide > 0 ? GlobalAlloc(GMEM_MOVEABLE, static_cast<size_t>(wide) * sizeof(wchar_t)) : nullptr) {
        if (wchar_t* to = static_cast<wchar_t*>(GlobalLock(memory))) {
            MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, to, wide);
            GlobalUnlock(memory);
            ok = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        }
        if (!ok)
            GlobalFree(memory);
    }
    CloseClipboard();
    return ok;
}

std::string ClipboardText()
{
    std::string text;
    HWND owner = g_hookedWindow ? g_hookedWindow : g_gameWindow.load();
    if (!OpenClipboard(owner))
        return text;
    if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* from = static_cast<const wchar_t*>(GlobalLock(data))) {
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, from, -1, nullptr, 0, nullptr, nullptr);
            if (bytes > 1 && bytes < (1 << 20)) {
                text.resize(static_cast<size_t>(bytes));
                WideCharToMultiByte(CP_UTF8, 0, from, -1, &text[0], bytes, nullptr, nullptr);
                text.resize(static_cast<size_t>(bytes) - 1);
            }
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return text;
}

#else
// The clipboard (X11 or Wayland), for preset codes.
bool CopyToClipboard(const std::string& text) { return platform::ClipboardSet(text); }
std::string ClipboardText() { return platform::ClipboardGet(); }
#endif

// ===========================================================================
// Patch notes (MXS_REMASTERED_patch_notes.txt, built into the DLL: nothing to ship with it): every
// version's notes, newest first, shown in the menu's box ("WHAT'S NEW" under the tabs, or the startup
// card's link). The file is the author's own, written as posted: "# v1.4 | 2026-11-12" starts a version, "## " a section heading,
// "- " a bullet, any other line a headline; **text** is bold. Read once.
// ===========================================================================
struct NoteSpan { std::string text; bool bold = false; };
struct NoteLine {
    enum Kind { Version, Headline, Heading, Bullet, Blank } kind = Blank;
    std::string version, date;  // a Version line's
    std::vector<NoteSpan> spans;
};
std::vector<NoteLine> g_notes;
std::vector<size_t> g_notePages;  // where each version's notes start in g_notes (newest first)
std::string g_notesNewest;  // the newest version ("v1.4"), for the startup card's link ("" with no notes)
bool g_notesRead = false;

// "2026-11-12" -> "NOV 12, 2026" (anything else as it is).
std::string NoteDate(const std::string& iso)
{
    static const char* const kMonths[] = { "JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };
    int y = 0, m = 0, d = 0;
    if (sscanf_s(iso.c_str(), "%d-%d-%d", &y, &m, &d) != 3 || m < 1 || m > 12)
        return iso;
    char text[32];
    snprintf(text, sizeof text, "%s %d, %d", kMonths[m - 1], d, y);
    return text;
}

// Its words, bold where it has **...** (the marks themselves left out).
std::vector<NoteSpan> NoteSpans(const std::string& text)
{
    std::vector<NoteSpan> spans;
    bool bold = false;
    size_t at = 0;
    while (at <= text.size()) {
        const size_t mark = text.find("**", at);
        const std::string part = text.substr(at, mark == std::string::npos ? std::string::npos : mark - at);
        if (!part.empty())
            spans.push_back(NoteSpan{ part, bold });
        if (mark == std::string::npos)
            break;
        bold = !bold;
        at = mark + 2;
    }
    return spans;
}

// The file's own text, as it was when the DLL was built (src/patch_notes.rc).
#ifdef _WIN32
std::string BuiltInNotes()
{
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&BuiltInNotes), &self))
        return std::string();
    const HRSRC found = FindResourceW(self, L"PATCH_NOTES", reinterpret_cast<LPCWSTR>(RT_RCDATA));
    const HGLOBAL loaded = found ? LoadResource(self, found) : nullptr;
    const void* text = loaded ? LockResource(loaded) : nullptr;
    return text ? std::string(static_cast<const char*>(text), SizeofResource(self, found)) : std::string();
}
#else
std::string BuiltInNotes() { return std::string(mxcam_notes_begin, mxcam_notes_end); }
#endif

void ReadNotes()
{
    if (g_notesRead)
        return;
    g_notesRead = true;
    std::string text = BuiltInNotes();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF)
        text.erase(0, 3);  // (a UTF-8 mark at its start)
    // The font holds Latin-1: a few of UTF-8's common marks as their nearest, anything else left out.
    std::string clean;
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            clean += static_cast<char>(c);
        } else if (c == 0xE2 && i + 2 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0x80) {
            const unsigned char k = static_cast<unsigned char>(text[i + 2]);
            clean += k == 0x98 || k == 0x99 ? "'" : k == 0x9C || k == 0x9D ? "\"" : k == 0x93 || k == 0x94 ? "-" : k == 0xA2 ? "\xB7" : "";
            i += 2;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < text.size()) {
            const unsigned v = (c & 0x1Fu) << 6 | (static_cast<unsigned char>(text[i + 1]) & 0x3Fu);
            if (v < 0x100)
                clean += static_cast<char>(v);
            ++i;
        }
    }
    size_t at = 0;
    while (at < clean.size()) {
        size_t end = clean.find('\n', at);
        if (end == std::string::npos)
            end = clean.size();
        std::string line = clean.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        NoteLine n;
        if (line.rfind("# ", 0) == 0) {
            n.kind = NoteLine::Version;
            const std::string rest = line.substr(2);
            const size_t bar = rest.find('|');
            n.version = rest.substr(0, bar);
            while (!n.version.empty() && n.version.back() == ' ')
                n.version.pop_back();
            if (bar != std::string::npos) {
                size_t d = bar + 1;
                while (d < rest.size() && rest[d] == ' ')
                    ++d;
                n.date = NoteDate(rest.substr(d));
            }
            if (g_notesNewest.empty())
                g_notesNewest = n.version;
            g_notePages.push_back(g_notes.size());
        } else if (line.rfind("## ", 0) == 0) {
            n.kind = NoteLine::Heading;
            n.spans = NoteSpans(line.substr(3));
        } else if (line.rfind("- ", 0) == 0) {
            n.kind = NoteLine::Bullet;
            n.spans = NoteSpans(line.substr(2));
        } else if (!line.empty()) {
            n.kind = NoteLine::Headline;
            n.spans = NoteSpans(line);
        }
        g_notes.push_back(n);
    }
    Log("panel: patch notes: %d line(s), newest %s", static_cast<int>(g_notes.size()),
        g_notesNewest.empty() ? "(none)" : g_notesNewest.c_str());
}

// Lays one version's notes (page: 0 the newest) out cw wide from (x, y) - drawing them when draw - and
// returns how tall they are. Bold words in white, the rest a softer grey; each word wraps whole onto
// the next line.
float LayoutNotes(int page, float x, float y, float cw, bool draw, float s, float clipTop, float clipBottom)
{
    const auto S = [s](float v) { return std::round(v * s); };
    const float top = y;
    const uint32_t soft = Rgba(196, 196, 202, 1.0f);
    const auto Words = [&](const std::vector<NoteSpan>& spans, FontId font, float left, float width, float lineH,
                           uint32_t plain, uint32_t bold, float tracking) {
        float px = left;
        const float space = TextWidth(font, " ", tracking);
        bool lineStart = true;
        for (const NoteSpan& span : spans) {
            size_t at = 0;
            while (at < span.text.size()) {
                size_t end = span.text.find(' ', at);
                if (end == std::string::npos)
                    end = span.text.size();
                const std::string word = span.text.substr(at, end - at);
                at = end + 1;
                if (word.empty()) {
                    if (!lineStart)
                        px += space;
                    continue;
                }
                const float ww = TextWidth(font, word.c_str(), tracking);
                if (!lineStart && px + ww > left + width) {
                    y += lineH;
                    px = left;
                    lineStart = true;
                }
                if (draw && y + lineH >= clipTop && y <= clipBottom)
                    Text(font, px, y, word.c_str(), span.bold ? bold : plain, tracking);
                px += ww + space;
                lineStart = false;
            }
            // (a span ending mid-word, the next starting right after it: no space between them)
            if (!span.text.empty() && span.text.back() != ' ' && !lineStart)
                px -= space;
        }
        y += lineH;
    };
    const size_t first = page >= 0 && page < static_cast<int>(g_notePages.size()) ? g_notePages[static_cast<size_t>(page)] : 0;
    const size_t last = page + 1 < static_cast<int>(g_notePages.size()) ? g_notePages[static_cast<size_t>(page) + 1] : g_notes.size();
    for (size_t i = first; i < last; ++i) {
        const NoteLine& n = g_notes[i];
        switch (n.kind) {
        case NoteLine::Version: {
            const float vh = LineHeight(kFontTab);
            if (draw && y + vh >= clipTop && y <= clipBottom) {
                Text(kFontTab, x, y, n.version.c_str(), kAccentHot, 0);
                if (!n.date.empty()) {
                    const float vw = TextWidth(kFontTab, n.version.c_str(), 0);
                    Text(kFontSmall, x + vw + S(16), y + std::round((vh - LineHeight(kFontSmall)) * 0.5f) + S(2), n.date.c_str(), kDim, S(1));
                }
            }
            y += vh + S(12);
            break;
        }
        case NoteLine::Headline:
            Words(n.spans, kFontLabel, x, cw, LineHeight(kFontLabel) + S(6), White(1.0f), White(1.0f), 0);
            break;
        case NoteLine::Heading:
            y += S(12);
            Words(n.spans, kFontSection, x, cw, LineHeight(kFontSection) + S(4), kSection, kSection, 0);
            if (draw)
                Rect(x, y + S(2), cw, std::fmax(1.0f, S(1)), kLine);
            y += S(12);
            break;
        case NoteLine::Bullet: {
            const float lh = LineHeight(kFontBody) + S(6);
            if (draw && y + lh >= clipTop && y <= clipBottom)
                Disc(x + S(8), y + std::round(LineHeight(kFontBody) * 0.55f), std::fmax(1.5f, S(2.5f)), kSection);
            Words(n.spans, kFontBody, x + S(24), cw - S(24), lh, soft, White(1.0f), 0);
            break;
        }
        case NoteLine::Blank:
            y += S(8);
            break;
        }
    }
    if (g_notes.empty()) {
        if (draw)
            Text(kFontLabel, x, y, "No patch notes in this build.", kDim, 0);
        y += LineHeight(kFontLabel);
    }
    return y - top;
}

// Where the panel is on screen (at the atlas's scale): its left, top, width and height.
struct PanelPlace { float x = 0, y = 0, w = 0, h = 0; };
int g_screenWidth = 0;  // this frame's (the panel is kept on it wherever it's dragged)

PanelPlace PanelOnScreen(int screenHeight)
{
    const float s = g_atlasScale;
    const auto S = [s](float v) { return std::round(v * s); };
    PanelPlace p;
    p.w = S(kPanelW);
    p.h = S(kPanelH);
    p.x = S(32);
    p.y = std::fmax(S(16), std::round((screenHeight - p.h) * 0.5f));
    // Where it's been dragged (g_panel.offset*), all of it kept on screen (as much as fits).
    p.x = std::round(p.x + g_panel.offsetX);
    p.y = std::round(p.y + g_panel.offsetY);
    if (g_screenWidth > 0)
        p.x = std::fmax(0.0f, std::fmin(p.x, static_cast<float>(g_screenWidth) - p.w));
    p.y = std::fmax(0.0f, std::fmin(p.y, std::fmax(0.0f, static_cast<float>(screenHeight) - p.h)));
    return p;
}

void BuildPanel(int screenWidth, int screenHeight, const Input& in, double now)
{
    Config& cfg = EditConfig();
    const float s = g_atlasScale;
    const auto S = [s](float v) { return std::round(v * s); };
    const float thin = std::fmax(1.0f, S(1)), stroke = std::fmax(1.5f, S(2));
    const bool searching = !g_panel.query.empty();

    int rowsShown = 0;
    for (int i = 0; i < kRowCount; ++i)
        rowsShown += RowShown(i) ? 1 : 0;
    const int presetItem = kFirstRowItem + rowsShown;
    const int saveItem = presetItem + 1, defaultsItem = saveItem + 1, closeItem = saveItem + 2;
    const int copyCodeItem = closeItem + 1, pasteCodeItem = closeItem + 2;
    const int cancelItem = pasteCodeItem + 1;  // (only while there are unsaved changes)
    const int itemCount = cancelItem + 1;
    if (g_panel.selected >= itemCount)
        g_panel.selected = itemCount - 1;
    if (in.nav)
        g_panel.selected = (g_panel.selected + in.nav + itemCount) % itemCount;
    if (!g_panel.dirty && g_panel.selected == cancelItem)
        g_panel.selected = in.nav < 0 ? cancelItem - 1 : 0;  // (not shown: stepped over)
    const bool reveal = in.nav != 0;  // moved with the keys: the row it's on scrolls into view

    // Help follows whichever was used last: the mouse (what's under it) or the keys (the selection).
    if (in.inside && (in.mx != g_panel.mouseX || in.my != g_panel.mouseY || in.pressed))
        g_panel.helpForMouse = true;
    if (in.nav || in.step || in.activate)
        g_panel.helpForMouse = false;
    g_panel.mouseX = in.mx;
    g_panel.mouseY = in.my;
    // Where the help box goes: beside the panel, level with the row (or under it, when the screen
    // is too narrow for the box beside the panel).
    struct HelpSpot { const char* text = nullptr; float top = 0, bottom = 0, left = 0, width = 0; };
    HelpSpot hoveredHelp, selectedHelp;
    const auto OfferHelp = [&](const char* text, float top, float bottom, float left, float width, bool hot, bool selected) {
        if (hot)
            hoveredHelp = { text, top, bottom, left, width };
        if (selected)
            selectedHelp = { text, top, bottom, left, width };
    };

    // ---- Layout: the tabs down the left (search over them), the logo and the presets along the
    // top, the settings in a box, the buttons along the bottom ----
    const PanelPlace place = PanelOnScreen(screenHeight);
    const float panelW = place.w, panelH = place.h;
    const float px = place.x;
    const float py = place.y;
    const float pad = S(34);
    const float sideX = px + pad, sideW = S(262);
    const float topY = py + pad, topH = S(48);
    const float boxX = sideX + sideW + S(44), boxR = px + panelW - pad - S(36), boxW = boxR - boxX;
    const float boxY = topY + topH + S(24);
    const float buttonH = S(48), buttonsY = py + panelH - pad - buttonH;
    const float boxB = buttonsY - S(46), boxH = boxB - boxY;
    // Dragged around by its top edge (the strip above the search and the logo) or by the logo itself:
    // nothing there answers a click. Kept where it's left, on screen, until the game closes.
    const float logoGrabW = g_logo.valid ? g_logo.w : S(220);
    const bool onGrip = in.Inside(px, py, panelW, pad) ||
                        in.Inside(boxR - logoGrabW, topY, logoGrabW, topH);
    if (in.pressed && onGrip && !g_panel.moving) {
        g_panel.moving = true;
        g_panel.grabX = in.mx - g_panel.offsetX;
        g_panel.grabY = in.my - g_panel.offsetY;
    }
    if (g_panel.moving) {
        if (in.down && in.inside) {
            // (Held to where it can still be seen: an offset past the screen's edge would only be clamped.)
            const PanelPlace home = [&] { const float ox = g_panel.offsetX, oy = g_panel.offsetY;
                                          g_panel.offsetX = g_panel.offsetY = 0;
                                          const PanelPlace h = PanelOnScreen(screenHeight);
                                          g_panel.offsetX = ox; g_panel.offsetY = oy; return h; }();
            g_panel.offsetX = Clamp(in.mx - g_panel.grabX, -home.x, std::fmax(0.0f, screenWidth - home.w - home.x));
            g_panel.offsetY = Clamp(in.my - g_panel.grabY, -home.y, std::fmax(0.0f, screenHeight - home.h - home.y));
        } else {
            g_panel.moving = false;
        }
    }
    // Made bigger or smaller by its bottom right corner (the empty space under the buttons there).
    const float cornerS = pad;
    const bool onCorner = !g_panel.moving && in.Inside(px + panelW - cornerS, py + panelH - cornerS, cornerS, cornerS);
    if (in.pressed && onCorner && !g_panel.resizing) {
        g_panel.resizing = true;
        g_panel.resizeScale = g_atlasScale;
        g_panel.resizeW = panelW;
        g_panel.resizeH = panelH;
        g_panel.resizeX = in.mx;
        g_panel.resizeY = in.my;
    }
    if (g_panel.resizing) {
        if (in.down && in.inside) {
            // (By how far the corner went, across and down alike.)
            const float ratio = 0.5f * ((g_panel.resizeW + in.mx - g_panel.resizeX) / g_panel.resizeW +
                                        (g_panel.resizeH + in.my - g_panel.resizeY) / g_panel.resizeH);
            // (Never a size that would only be clamped: from about half the usual to as big as fits.)
            g_panel.zoom = Clamp(g_panel.resizeScale * ratio, 0.45f, g_panel.fitScale) / std::fmax(g_panel.baseScale, 0.01f);
            if (std::fabs(g_panel.zoom - 1.0f) < 0.025f)
                g_panel.zoom = 1.0f;  // (back at its usual size: snapped to it)
        } else {
            g_panel.resizing = false;
            WriteMenuSize(g_panel.zoom);  // (kept for next time)
        }
    }

    // Keyboard-focus marker: a short red bar just left of the focused item.
    const auto Marker = [&](float left, float top, float height) { Rect(left, top, S(3), height, kAccentHot); };
    const auto PanelFill = [&](float bx, float by, float bw, float bh, float r) {
        RoundedRect(bx - S(2), by - S(2), bw + S(4), bh + S(4), r + S(2), kBorder);
        RoundedRect(bx, by, bw, bh, r, kPanelColor);
    };

    // ---- The panel: near black, a red glow rising from its bottom left, a red outline ----
    PanelFill(px, py, panelW, panelH, S(8));
    GlowRounded(px, py, panelW, panelH, S(8),
                { px - panelW * 0.02f, py + panelH * 1.08f, panelW * 0.62f, panelH * 0.85f, AccentC(150, 10, 18, 0), AccentC(150, 10, 18, 1), AccentC(150, 10, 18, 2), 0.30f });

    // ---- Search (top left): type to find a setting on any tab ----
    {
        const float sh = S(36), sy = topY + std::round((topH - sh) * 0.5f);
        const bool hot = in.Inside(sideX, sy, sideW, sh);
        const float xcx = sideX + sideW - S(17), xcy = sy + std::round(sh * 0.5f);
        const bool canClear = !g_panel.search.empty();
        const bool xHot = canClear && in.Inside(xcx - S(13), sy, S(26), sh);
        if (in.pressed) {
            if (xHot)
                ClearSearch();
            else if (hot && !g_panel.searchFocus)
                StartSearch(now);
            else if (!hot && g_panel.searchFocus)
                g_panel.searchFocus = false;  // a click anywhere else: done typing, the results stay
        }
        const uint32_t fill = Dark(30, 30, 33, 1.0f);
        RoundedRect(sideX - thin, sy - thin, sideW + 2 * thin, sh + 2 * thin, S(5) + thin,
                    g_panel.searchFocus ? kAccent : (hot ? kOutline : Dark(66, 66, 72, 1.0f)));
        RoundedRect(sideX, sy, sideW, sh, S(5), fill);
        // A magnifying glass.
        const float mcx = sideX + S(18), mcy = sy + std::round(sh * 0.5f) - S(1);
        Disc(mcx, mcy, S(7), White(0.92f));
        Disc(mcx, mcy, S(7) - stroke, fill);
        Segment(mcx + S(5), mcy + S(5), mcx + S(9), mcy + S(9), stroke, White(0.92f));
        const float tx = sideX + S(34), ty = sy + std::round((sh - LineHeight(kFontValue)) * 0.5f);
        float textRight = sideX + sideW - S(12);
        if (!g_panel.search.empty()) {  // an x that clears it
            const float k = S(5);
            const uint32_t xColor = xHot ? White(1.0f) : kDim;
            Segment(xcx - k, xcy - k, xcx + k, xcy + k, stroke, xColor);
            Segment(xcx - k, xcy + k, xcx + k, xcy - k, stroke, xColor);
            textRight = xcx - S(14);
        }
        if (g_panel.search.empty() && !g_panel.searchFocus) {
            Text(kFontValue, tx, ty, "Search", Rgba(196, 196, 200, 1.0f), 0);
        } else {
            std::string shown = g_panel.search;  // (its end, if it's longer than the box)
            while (!shown.empty() && tx + TextWidth(kFontValue, shown.c_str(), 0) > textRight)
                shown.erase(0, 1);
            Text(kFontValue, tx, ty, shown.c_str(), White(1.0f), 0);
            if (g_panel.searchFocus && std::fmod(now - g_panel.searchStarted, 1.0) < 0.6)
                Rect(tx + TextWidth(kFontValue, shown.c_str(), 0) + S(2), ty, std::fmax(1.0f, S(2)), LineHeight(kFontValue),
                     White(1.0f));
        }
        OfferHelp("Type to find a setting on any tab: by its name, its section or its tab. Enter keeps the results "
                  "and lets the arrow keys move through them; Esc or the x clears it.",
                  sy, sy + sh, sideX, sideW, hot, false);
    }

    // ---- The grip along its top edge: six dots, brighter under the mouse or while it's dragged ----
    {
        const uint32_t dot = g_panel.moving ? kAccentHot : (onGrip ? kLabel : Rgba(90, 90, 96, 1.0f));
        const float d = std::fmax(2.0f, S(3)), gx = std::round(px + panelW * 0.5f), gy = std::round(py + pad * 0.5f);
        for (int row = 0; row < 2; ++row)
            for (int col = -1; col <= 1; ++col)
                Disc(gx + col * S(9), gy + (row - 0.5f) * S(8), d * 0.5f + 0.5f, dot);
    }
    // ---- The corner it's resized by (bottom right): three short diagonal lines ----
    {
        const uint32_t line = g_panel.resizing ? kAccentHot : (onCorner ? kLabel : Rgba(90, 90, 96, 1.0f));
        const float w = std::fmax(1.5f, S(2)), cx = px + panelW - S(9), cy = py + panelH - S(9);
        for (int k = 1; k <= 3; ++k) {
            const float len = S(5) * k;
            Segment(cx - len, cy, cx, cy - len, w, line);
        }
    }
    // ---- The logo (top right, over the settings) ----
    float logoLeft = boxR;
    if (g_logo.valid) {
        const float lx = boxR - g_logo.w, ly = topY + std::round((topH - g_logo.h) * 0.5f);
        DrawLogo(lx, ly, 1.0f);
        LogoSweep(lx, ly, now - g_panel.openedAt);
        logoLeft = lx;
    } else {
        const char* title = "MXS Remastered";
        const float tw = TextWidth(kFontTitle, title, S(1));
        Text(kFontTitle, boxR - tw, topY + std::round((topH - LineHeight(kFontTitle)) * 0.5f), title, White(1.0f), S(1));
        logoLeft = boxR - tw;
    }

    // ---- Presets (top, left of the logo): PRESET  1 | 2 | 3 | 4 | 5, each its name ----
    {
        const char* label = "PRESET";
        const float labelW = TextWidth(kFontSmall, label, S(2));
        const float segH = S(34), segY = topY + std::round((topH - segH) * 0.5f);
        const float minW = S(46), padW = S(28), editW = S(150);
        const float pencilW = S(22);  // the preset in use: room for its pencil (click to rename)
        const float lx = boxX, sx0 = lx + labelW + S(14);
        const float room = std::fmax(kPresetCount * minW, logoLeft - S(28) - sx0);
        // Each segment fits its name; when they don't all fit, the one being renamed keeps its room
        // and the rest share what's left (their names cut short).
        std::string names[kPresetCount];
        float w[kPresetCount], total = 0;
        const int inUse = ActivePreset();
        for (int p = 0; p < kPresetCount; ++p) {
            names[p] = p == g_panel.renaming ? g_panel.nameDraft : PresetLabel(p);
            w[p] = std::fmax(minW, TextWidth(kFontSmall, names[p].c_str(), S(2)) + padW);
            if (p == inUse && p != g_panel.renaming)
                w[p] += pencilW;
            if (p == g_panel.renaming)
                w[p] = std::fmax(w[p] + S(6), editW);
            total += w[p];
        }
        if (total > room) {
            // The longest names are cut to one width, as wide as leaves them all fitting (the short
            // ones keep theirs).
            const int editing = g_panel.renaming;
            if (editing >= 0)
                w[editing] = std::fmin(w[editing], room - (kPresetCount - 1) * minW);
            const float budget = room - (editing >= 0 ? w[editing] : 0.0f);
            float lo = minW, hi = budget;
            for (int step = 0; step < 24; ++step) {
                const float cap = 0.5f * (lo + hi);
                float sum = 0;
                for (int p = 0; p < kPresetCount; ++p)
                    sum += p == editing ? 0.0f : std::fmin(w[p], cap);
                (sum > budget ? hi : lo) = cap;
            }
            total = 0;
            for (int p = 0; p < kPresetCount; ++p) {
                if (p != editing && w[p] > lo)
                    w[p] = std::floor(lo);
                total += w[p];
            }
        }
        const bool focused = g_panel.selected == presetItem;
        const bool areaHot = in.Inside(lx, segY, sx0 + total - lx, segH);
        OfferHelp("Five presets, each with its own copy of every setting (not the keybinds). Click one to switch "
                  "to it: your changes stay with the preset you made them in. To rename the one in use, click it (its "
                  "pencil) or press F2: type the name, Enter keeps it, Esc leaves it as it was. A pasted code never "
                  "changes a name. SAVE writes them all to MXS_REMASTERED.ini, and the game starts with the one in use.",
                  segY, segY + segH, lx, sx0 + total - lx, areaHot, focused);
        if (focused)
            Marker(lx - S(12), segY, segH);
        Text(kFontSmall, lx, segY + std::round((segH - LineHeight(kFontSmall)) * 0.5f), label, focused ? kLabel : kDim, S(2));
        const int current = ActivePreset();
        int wanted = current;
        bool renameNow = false;
        RoundedRect(sx0 - thin, segY - thin, total + 2 * thin, segH + 2 * thin, S(5) + thin, Dark(66, 66, 72, 1.0f));
        RoundedRect(sx0, segY, total, segH, S(5), Dark(24, 24, 27, 1.0f));
        float sx = sx0;
        for (int p = 0; p < kPresetCount; ++p) {
            const bool hot = in.Inside(sx, segY, w[p], segH);
            const bool editing = p == g_panel.renaming;
            if (hot && in.pressed && !editing) {
                g_panel.selected = presetItem;
                if (p == current)
                    renameNow = true;
                else
                    wanted = p;
            }
            if (editing) {
                RoundedRect(sx, segY, w[p], segH, S(5), kAccentHot);
                RoundedRect(sx + stroke, segY + stroke, w[p] - 2 * stroke, segH - 2 * stroke, S(4), kBoxSolid);
            } else if (p == current) {
                RoundedRect(sx, segY, w[p], segH, S(5), hot ? kAccentHot : kAccent);
            } else if (hot) {
                RoundedRect(sx, segY, w[p], segH, S(5), White(0.06f));
            }
            // The name, cut short with ".." if its segment is too narrow (while typing, its end shows).
            const bool pencil = p == current && !editing;
            std::string shown = names[p];
            const float fit = w[p] - padW - (pencil ? pencilW : 0.0f);
            if (editing) {
                while (!shown.empty() && TextWidth(kFontSmall, shown.c_str(), S(2)) > fit - S(6))
                    shown.erase(0, 1);
            } else if (TextWidth(kFontSmall, shown.c_str(), S(2)) > fit) {
                while (shown.size() > 1 && TextWidth(kFontSmall, (shown + "..").c_str(), S(2)) > fit)
                    shown.pop_back();
                shown += "..";
            }
            const float textW = TextWidth(kFontSmall, shown.c_str(), S(2));
            const float ty = segY + std::round((segH - LineHeight(kFontSmall)) * 0.5f);
            const float tx = std::round(sx + (w[p] - textW - (editing ? S(6) : 0.0f) - (pencil ? pencilW : 0.0f)) * 0.5f);
            Text(kFontSmall, tx, ty, shown.c_str(), editing || p == current ? White(1.0f) : (hot ? kLabel : kDim), S(2));
            if (pencil) {
                // A pencil after the name: this one can be renamed (click it, or anywhere on the preset).
                const float cx = std::round(tx + textW + pencilW * 0.5f + S(4)), cy = std::round(segY + segH * 0.5f);
                const uint32_t ink = White(hot ? 1.0f : 0.72f);
                const float k = s;  // (the icon's size follows the menu's scale)
                Segment(cx - 3.5f * k, cy + 3.5f * k, cx + 3.0f * k, cy - 3.0f * k, std::fmax(2.0f, 3.0f * k), ink);  // its body
                Segment(cx - 3.5f * k, cy + 3.5f * k, cx - 5.0f * k, cy + 5.0f * k, std::fmax(1.0f, 1.4f * k), ink);  // the tip
                Segment(cx + 4.2f * k, cy - 4.2f * k, cx + 5.2f * k, cy - 5.2f * k, std::fmax(2.0f, 3.0f * k), ink);  // the eraser
            }
            if (editing && std::fmod(now - g_panel.renameStarted, 1.0) < 0.6)  // the caret
                Rect(tx + textW + S(2), ty, S(2), LineHeight(kFontSmall), White(1.0f));
            sx += w[p];
        }
        // A click anywhere but the name being typed keeps it (and does what it was for).
        if (g_panel.renaming >= 0 && in.pressed) {
            float ex = sx0;
            for (int p = 0; p < g_panel.renaming; ++p)
                ex += w[p];
            if (!in.Inside(ex, segY, w[g_panel.renaming], segH))
                FinishRename(true, now);
            renameNow = false;
        }
        if (g_panel.renaming < 0) {
            if (focused && in.step)
                wanted = Clamp(current + (in.step > 0 ? 1 : -1), 0, kPresetCount - 1);
            if (focused && in.activate)
                wanted = (current + 1) % kPresetCount;
            if (focused && in.rename)
                renameNow = true;
        }
        if (wanted != current) {
            SwitchPreset(wanted);
            camera::Reset();
            g_panel.dirty = true;
            char text[64];
            snprintf(text, sizeof text, "PRESET %s IN USE - SAVE TO KEEP IT", PresetLabel(wanted).c_str());
            SetStatus(text, now);
        } else if (renameNow && g_panel.renaming < 0) {
            StartRename(current, now);
        }
    }

    // ---- Tabs (down the left) ----
    {
        if (g_panel.notes && in.step && !g_notePages.empty())  // (the notes up: the arrows go through the versions)
            g_panel.notesPage = Clamp(g_panel.notesPage + (in.step > 0 ? 1 : -1), 0, static_cast<int>(g_notePages.size()) - 1);
        else if (g_panel.selected == kTabBarItem && in.step) {
            g_panel.tab = (g_panel.tab + in.step + kTabCount) % kTabCount;
            ClearSearch();
        }
        // (Ten tabs: each as tall as fits above the patch notes' button, at most as before.)
        const float logsH = S(34), creditGap = S(14) + logsH + S(12);  // (EXPORT LOGS between CLOSE and the credit)
        const float notesTop = buttonsY - creditGap - LineHeight(kFontSmall) - S(16) - 2 * LineHeight(kFontSmall) - S(4) - S(22) - S(34);
        const float top = boxY + S(4);
        const float itemH = std::fmin(S(48), std::floor((notesTop - S(8) - top) / kTabCount)), barH = itemH - S(5);
        {
            const double dt = g_panel.tabBarTime > 0 ? Clamp(now - g_panel.tabBarTime, 0.0, 0.1) : 0.0;
            g_panel.tabBarTime = now;
            const float wanted = static_cast<float>(g_panel.tab);
            if (g_panel.tabBar < 0)
                g_panel.tabBar = wanted;
            g_panel.tabBar += (wanted - g_panel.tabBar) * static_cast<float>(1.0 - std::exp(-dt / 0.06));
            if (std::fabs(wanted - g_panel.tabBar) < 0.002f)
                g_panel.tabBar = wanted;
            if (g_panel.search.empty() && !g_panel.notes)
                GradientH(sideX, std::round(top + g_panel.tabBar * itemH), sideW, barH, kAccent, kAccentDeep);
        }
        for (int tab = 0; tab < kTabCount; ++tab) {
            const float iy = top + tab * itemH;
            const bool hot = in.Inside(sideX, iy, sideW, barH);
            if (hot && in.pressed) {
                g_panel.tab = tab;
                g_panel.selected = kTabBarItem;
                g_panel.notes = false;
                ClearSearch();
            }
            const bool current = !g_panel.search.size() && !g_panel.notes && tab == g_panel.tab;
            if (hot && !current)
                GradientH(sideX, iy, sideW, barH, White(0.08f), White(0.0f));
            Text(kFontTab, sideX + S(24), iy + std::round((barH - LineHeight(kFontTab)) * 0.5f), kTabs[tab],
                 current || hot ? White(1.0f) : Rgba(204, 204, 208, 1.0f), 0);
        }
        if (g_panel.selected == kTabBarItem)
            Marker(sideX - S(12), std::round(top + g_panel.tabBar * itemH), barH);
        // Under the tabs, at the bottom: the patch notes' button, the keys, and the credit.
        const float lh = LineHeight(kFontSmall);
        const float creditY = buttonsY - creditGap - lh;
        {
            const char* label = "WHAT'S NEW";
            const float bh = S(34), bw = sideW, bx = sideX, by = creditY - S(16) - 2 * lh - S(4) - S(22) - bh;
            const bool hot = in.Inside(bx, by, bw, bh);
            if (hot && in.pressed) {
                ReadNotes();
                ClearSearch();
                g_panel.notes = !g_panel.notes;
                g_panel.notesPage = 0;
            }
            RoundedRect(bx - thin, by - thin, bw + 2 * thin, bh + 2 * thin, S(5) + thin,
                        g_panel.notes ? kAccent : (hot ? kOutline : Dark(66, 66, 72, 1.0f)));
            RoundedRect(bx, by, bw, bh, S(5), g_panel.notes ? Accent(60, 10, 14, 1.0f) : Dark(30, 30, 33, 1.0f));
            const float tw = TextWidth(kFontSmall, label, S(2));
            Text(kFontSmall, bx + std::round((bw - tw) * 0.5f), by + std::round((bh - lh) * 0.5f), label,
                 g_panel.notes || hot ? White(1.0f) : kLabel, S(2));
            OfferHelp("Every update's patch notes, newest first. Click a tab to go back to the settings.", by, by + bh, bx, bw,
                      hot, false);
        }
        // EXPORT LOGS (logexport.h), right over CLOSE; once there's a zip, FOLDER beside it.
        {
            const float by = buttonsY - S(14) - logsH;
            const auto SideButton = [&](float bx, float bw, const char* label, bool lit, const char* help) {
                const bool hot = in.Inside(bx, by, bw, logsH);
                RoundedRect(bx - thin, by - thin, bw + 2 * thin, logsH + 2 * thin, S(5) + thin,
                            lit ? kAccent : (hot ? kOutline : Dark(66, 66, 72, 1.0f)));
                RoundedRect(bx, by, bw, logsH, S(5), lit ? Accent(60, 10, 14, 1.0f) : Dark(30, 30, 33, 1.0f));
                Text(kFontSmall, bx + std::round((bw - TextWidth(kFontSmall, label, S(2))) * 0.5f), by + std::round((logsH - lh) * 0.5f),
                     label, lit || hot ? White(1.0f) : kLabel, S(2));
                OfferHelp(help, by, by + logsH, bx, bw, hot, false);
                return hot && in.pressed;
            };
            const bool busy = logexport::Busy();
#ifdef _WIN32
            const bool folder = logexport::HaveZip();
#else
            const bool folder = false;
#endif
            const float folderW = folder ? S(94) : 0.0f, exportW = folder ? sideW - folderW - S(8) : sideW;
            if (SideButton(sideX, exportW, busy ? "EXPORTING..." : "EXPORT LOGS", busy,
                           "Something wrong? Click this right after it happens, then send the zip. It puts every log and report "
                           "of the mod, your settings, pictures of the game as it is now and the game's own log into "
                           "MXS_REMASTERED_logs.zip. There's always just the one zip: click again and it's updated. No need "
                           "to press F10 or F11 first."))
                logexport::Start(now);  // (at it already: nothing more)
            if (folder && SideButton(sideX + sideW - folderW, folderW, "FOLDER", false,
                                     "Opens the folder with the exported logs, MXS_REMASTERED_logs.zip selected."))
                logexport::ShowInFolder();
        }
        char hint[64];
        snprintf(hint, sizeof hint, "%s TO CLOSE", KeyName(cfg.menuKey));
        Text(kFontSmall, sideX + S(4), creditY - S(16) - 2 * lh - S(4), hint, kDim, S(1));
        Text(kFontSmall, sideX + S(4), creditY - S(16) - lh, "ARROW KEYS ADJUST", kDim, S(1));
        Text(kFontSmall, sideX + S(4), creditY, "By: Voaks", kDim, S(1));
    }

    // ---- The settings: one list in the box, scrolled ----
    RoundedRect(boxX - S(2), boxY - S(2), boxW + S(4), boxH + S(4), S(6), kBorder);
    RoundedRect(boxX, boxY, boxW, boxH, S(4), kBoxColor);
    const float sectionH = S(60), rowH = S(46), inX = S(34), topPad = S(4), bottomPad = S(22);
    const float cx = boxX + inX, cw = boxW - 2 * inX, right = cx + cw;
    // How tall the list is: a heading wherever the section (or, searching, the tab) changes.
    float listH = topPad + bottomPad;
    {
        int lastTab = -1;
        const char* lastSection = nullptr;
        for (int i = 0; i < kRowCount; ++i) {
            if (!RowShown(i))
                continue;
            const char* section = RowSection(i);
            if (kRows[i].tab != lastTab || section != lastSection)
                listH += sectionH;
            lastTab = kRows[i].tab;
            lastSection = section;
            listH += rowH;
        }
    }
    // The patch notes: a row of the versions along the top of the box (one page each), the chosen one's
    // notes under it, scrolled.
    const float notesBarH = S(64);
    // SETUPS: a strip along the top for a new one (its name, SAVE AS NEW), the game's setups under it.
    const bool setupsPage = g_panel.tab == kTabSetups && !g_panel.notes && !searching;
    static const std::vector<setups::Setup> kNoSetups;
    const std::vector<setups::Setup>& setupList = setupsPage ? setups::List(now) : kNoSetups;  // (read only on its tab)
    if (setupsPage)
        listH = notesBarH + S(14) + std::max<size_t>(setupList.size(), 1) * rowH + S(30);
    // EXPERIMENTAL: a strip at the top of its settings opens the skin & gear selector; open, it has the box (a
    // strip along the top - what kind, a filter, BACK - and the installed ones under it).
    const bool expTab = g_panel.tab == kTabExperimental && !g_panel.notes && !searching;
    if (!expTab && g_panel.tab != kTabExperimental)
        g_panel.skinsOpen = false;  // (another tab: closed, its settings shown next time)
    const bool skinsPage = expTab && g_panel.skinsOpen;
    const float skinStripH = expTab && !skinsPage ? S(78) : 0.0f;
    listH += skinStripH;
    const skins::Kind skinKind = static_cast<skins::Kind>(Clamp(g_panel.skinKind, 0, skins::kKinds - 1));
    std::vector<const skins::Skin*> skinList;  // (the selector's, filtered)
    if (skinsPage) {
        for (const skins::Skin& skin : skins::List(skinKind))
            if (g_panel.skinFilter.empty() || Contains(skin.name.c_str(), g_panel.skinFilter) || Contains(skin.from.c_str(), g_panel.skinFilter))
                skinList.push_back(&skin);
        listH = notesBarH + S(14) + std::max<size_t>(skinList.size(), 1) * rowH + S(30);
    }
    if (g_panel.notes) {
        ReadNotes();
        g_panel.notesPage = Clamp(g_panel.notesPage, 0, std::max(0, static_cast<int>(g_notePages.size()) - 1));
        listH = notesBarH + S(14) + LayoutNotes(g_panel.notesPage, cx, 0, cw, false, s, 0, 0) + S(30);
    }
    const float maxScroll = std::fmax(0.0f, listH - boxH);
    {
        static bool listNotes = false;
        static int listPage = -1;
        if (g_panel.listTab != g_panel.tab || g_panel.listQuery != g_panel.query || listNotes != g_panel.notes ||
            (g_panel.notes && listPage != g_panel.notesPage)) {  // a new list (or another version's notes): from its top
            g_panel.listTab = g_panel.tab;
            g_panel.listQuery = g_panel.query;
            listNotes = g_panel.notes;
            listPage = g_panel.notesPage;
            g_panel.scroll = g_panel.scrollTarget = 0;
        }
        if (in.wheel != 0 && in.Inside(boxX, boxY, boxR + S(36) - boxX, boxH))
            g_panel.scrollTarget -= in.wheel * rowH * 3;
        g_panel.scrollTarget = Clamp(g_panel.scrollTarget, 0.0f, maxScroll);
        const double dt = g_panel.scrollTime > 0 ? Clamp(now - g_panel.scrollTime, 0.0, 0.1) : 0.0;
        g_panel.scrollTime = now;
        g_panel.scroll += (g_panel.scrollTarget - g_panel.scroll) * static_cast<float>(1.0 - std::exp(-dt / 0.05));
        if (std::fabs(g_panel.scrollTarget - g_panel.scroll) < 0.5f || g_panel.scrollDrag)
            g_panel.scroll = g_panel.scrollTarget;
        g_panel.scroll = Clamp(g_panel.scroll, 0.0f, maxScroll);
    }

    const size_t clipBegin = g_batch.size();
    const bool mouseInBox = in.Inside(boxX, boxY, boxW, boxH);
    // An open dropdown's list lies over the rows below it: they don't take the mouse while it's over it.
    if (g_panel.dropRow >= 0 && (g_panel.dropRow >= kRowCount || !RowShown(g_panel.dropRow)))
        g_panel.dropRow = -1;
    const int dropBefore = g_panel.dropRow;
    // (The same under an open colour picker, where it was last drawn.)
    if (g_panel.pickRow >= 0 && (g_panel.pickRow >= kRowCount || !RowShown(g_panel.pickRow)))
        g_panel.pickRow = -1;
    const bool overPick = g_panel.pickRow >= 0 && in.Inside(g_panel.pickX, g_panel.pickY, g_panel.pickW, g_panel.pickH);
    g_panel.pickToggled = false;
    const bool overDrop = (dropBefore >= 0 && in.Inside(g_panel.dropX, g_panel.dropY, g_panel.dropW, g_panel.dropItemH * g_panel.dropCount)) ||
                          overPick;
    bool dropToggled = false;
    float y = boxY + topPad - g_panel.scroll;
    if (skinStripH > 0.0f) {
        // The selector's strip: what it is, and OPEN.
        const float sh = skinStripH - S(14), sy = y + S(4);
        RoundedRect(cx - S(14), sy, cw + S(28), sh, S(6), Dark(26, 26, 30, 1.0f));
        Text(kFontSection, cx, sy + S(12), "SKIN & GEAR SELECTOR", kSection, 0);
        Text(kFontSmall, cx, sy + S(40), "YOUR BIKE SKIN, GEAR, HELMET AND WHEELS FROM THOSE INSTALLED", kDim, S(1));
        const float bw = S(150), bh = S(36), bx = right - bw, by = sy + std::round((sh - bh) * 0.5f);
        const bool hot = in.Inside(bx, by, bw, bh) && in.Inside(boxX, boxY, boxW, boxH);
        RoundedRect(bx, by, bw, bh, S(5), hot ? kAccentHot : kAccent);
        Text(kFontSmall, bx + std::round((bw - TextWidth(kFontSmall, "OPEN", S(2))) * 0.5f),
             by + std::round((bh - LineHeight(kFontSmall)) * 0.5f), "OPEN", White(1.0f), S(2));
        OfferHelp("Choose your bike skin, gear, helmet and wheels from the ones installed in the game's folder, and put "
                  "one on: as the game's own menu does it, it shows once you rejoin. Works on a track (it uses the game's "
                  "console, as the SETUPS tab does).",
                  sy, sy + sh, cx, cw, in.Inside(cx, sy, cw, sh) && in.Inside(boxX, boxY, boxW, boxH), false);
        if (hot && in.pressed) {
            g_panel.skinsOpen = true;
            g_panel.scroll = g_panel.scrollTarget = 0;
        }
        y += skinStripH;
    }
    int item = kFirstRowItem, lastTab = -1;
    const char* lastSection = nullptr;
    for (int i = 0; i < kRowCount; ++i) {
        if (!RowShown(i))
            continue;
        const RowDef& def = kRows[i];
        const int thisItem = item++;
        const char* section = RowSection(i);
        float headingTop = -1;
        if (def.tab != lastTab || section != lastSection) {
            headingTop = y;
            // (VIEW CONTROLS on the replay bar: the list scrolled to its keys.)
            if (g_scrollToReplayKeys && def.tab == kTabKeybinds && section && strcmp(section, "REPLAY") == 0) {
                g_scrollToReplayKeys = false;
                g_panel.scrollTarget = Clamp(g_panel.scroll + (headingTop - (boxY + topPad)), 0.0f, maxScroll);
            }
            char heading[96];
            if (searching)
                snprintf(heading, sizeof heading, "%s  \xB7  %s", kTabs[def.tab], section);
            else
                snprintf(heading, sizeof heading, "%s", section);
            Text(kFontSection, cx, y + S(24), heading, kSection, 0);
            Rect(cx, y + S(50), cw, thin, kLine);
            y += sectionH;
        }
        lastTab = def.tab;
        lastSection = section;

        const bool focused = g_panel.selected == thisItem;
        if (focused && reveal) {  // the keys moved here: into view
            const float top = (headingTop >= 0 ? headingTop : y) - S(4), bottom = y + rowH + S(4);
            if (top < boxY)
                g_panel.scrollTarget -= boxY - top;
            else if (bottom > boxB)
                g_panel.scrollTarget += bottom - boxB;
        }
        const bool visible = y + rowH > boxY && y < boxB;
        const bool inactive = RowInactive(def, cfg);
        const uint32_t labelColor = inactive ? kDim : kLabel;
        const uint32_t valueColor = inactive ? kDim : White(1.0f);
        const float hx = boxX + S(6), hw = boxW - S(12);  // the row's hover area: the box's width
        const bool hot = visible && mouseInBox && !overDrop && in.Inside(hx, y, hw, rowH);
        if (hot && in.pressed)
            g_panel.selected = thisItem;
        const bool active = g_panel.dragging == i;
        // The slider being adjusted while the menu fades: kept, on a backdrop of its own.
        const bool kept = i == g_panel.adjustRow && g_panel.opacity < 0.999f;
        const size_t keptBegin = g_batch.size();
        if (kept)
            RoundedRect(hx, y - S(2), hw, rowH + S(4), S(6), Dark(8, 8, 10, 0.92f * (1.0f - g_panel.opacity)));
        if (hot || active)
            Rect(hx, y, hw, rowH, White(0.04f));
        if (focused)
            Marker(boxX + S(14), y + S(10), rowH - S(20));
        OfferHelp(def.help, std::fmax(y, boxY), std::fmin(y + rowH, boxB), hx, hw, hot, focused);
        const float midY = std::round(y + rowH * 0.5f);
        float labelX = cx;
        if (def.child) {
            // Set in under the row above, a faint line from under that one's label down and round to this one's.
            labelX = cx + S(34);
            // One unbroken stroke - down, round a quarter circle, along - its edges feathered over a pixel and
            // its centre on a pixel's middle, so it's even all the way (no joins, no round ends piled up).
            const uint32_t faint = Rgba(255, 255, 255, 0.24f);
            const float w = std::fmax(1.25f, S(2.0f)), r = std::round(S(10));
            const float lineX = std::floor(cx + S(10)) + 0.5f, endY = midY + 0.5f;
            const float top = y - std::round((rowH - LineHeight(kFontLabel)) * 0.5f) + S(4);  // (just under the label above)
            const float endX = labelX - S(8);
            constexpr int kBend = 24;
            float pts[(kBend + 3) * 2];
            int n = 0;
            const auto Add = [&](float x, float yy) { pts[n * 2] = x; pts[n * 2 + 1] = yy; ++n; };
            Add(lineX, top);
            for (int k = 0; k <= kBend; ++k) {
                const float a = 1.5707963f * k / kBend;
                Add(lineX + r - r * std::cos(a), endY - r + r * std::sin(a));
            }
            Add(endX, endY);
            const float core = std::fmax(w - 1.0f, 0.0f) * 0.5f, outer = core + 1.0f, uv = 4.0f / kAtlasSize;
            const uint32_t clear = faint & 0x00FFFFFFu;
            for (int k = 0; k + 1 < n; ++k) {
                // (Across the stroke at each end of this piece: square to the way it runs there.)
                float nx[2], ny[2];
                for (int j = 0; j < 2; ++j) {
                    const int at = k + j, from = at > 0 ? at - 1 : at, to = at + 1 < n ? at + 1 : at;
                    const float dx = pts[to * 2] - pts[from * 2], dy = pts[to * 2 + 1] - pts[from * 2 + 1];
                    const float len = std::fmax(1e-4f, std::sqrt(dx * dx + dy * dy));
                    nx[j] = -dy / len;
                    ny[j] = dx / len;
                }
                const float x0 = pts[k * 2], y0 = pts[k * 2 + 1], x1 = pts[k * 2 + 2], y1 = pts[k * 2 + 3];
                const auto Band = [&](float from, float to, uint32_t c0, uint32_t c1) {
                    const Vertex a{ x0 + nx[0] * from, y0 + ny[0] * from, uv, uv, c0 }, b{ x1 + nx[1] * from, y1 + ny[1] * from, uv, uv, c0 };
                    const Vertex c{ x1 + nx[1] * to, y1 + ny[1] * to, uv, uv, c1 }, d{ x0 + nx[0] * to, y0 + ny[0] * to, uv, uv, c1 };
                    g_batch.insert(g_batch.end(), { a, b, c, a, c, d });
                };
                if (core > 0)
                    Band(-core, core, faint, faint);
                Band(core, outer, faint, clear);
                Band(-core, -outer, faint, clear);
            }
        }
        Text(kFontLabel, labelX, y + std::round((rowH - LineHeight(kFontLabel)) * 0.5f), def.label, labelColor, 0);
        if (def.badge) {
            // A small red-outlined tag right after the label.
            const float tagX = cx + TextWidth(kFontLabel, def.label, 0) + S(14);
            const float tagW = TextWidth(kFontSmall, def.badge, S(2)) + S(16), tagH = S(22);
            const float tagY = std::round(y + (rowH - tagH) * 0.5f);
            RoundedRect(tagX, tagY, tagW, tagH, S(4), kAccent);
            RoundedRect(tagX + 1, tagY + 1, tagW - 2, tagH - 2, std::fmax(0.0f, S(4) - 1), kBoxSolid);
            Text(kFontSmall, tagX + S(8), tagY + std::round((tagH - LineHeight(kFontSmall)) * 0.5f), def.badge,
                 Accent(236, 38, 44, 1.0f), S(2));
        }

        if (def.kind == RowKind::Slider) {
            // A white bar on a thin red track, the value at the right.
            double& value = cfg.*SliderField(def, cfg);
            char text[32];
            FormatValue(def, value, text, sizeof text);
            const float valueW = std::fmax(S(96), TextWidth(kFontValue, text, 0) + S(24));
            const float trackW = S(290), tx0 = right - valueW - trackW;
            const bool trackHot = hot && in.mx >= tx0 - S(16) && in.mx <= tx0 + trackW + S(16);
            if (trackHot && in.pressed && !def.locked)
                g_panel.dragging = i;
            if (active && in.down) {
                SetSlider(def, value, def.min + Clamp((in.mx - tx0) / trackW, 0.0f, 1.0f) * (def.max - def.min));
                g_panel.adjustRow = i;
            }
            if (focused && in.step && !def.locked) {
                SetSlider(def, value, value + in.step * def.step * (in.coarse ? 10 : 1));
                g_panel.adjustRow = i;
                g_panel.adjustedAt = now;
            }
            FormatValue(def, value, text, sizeof text);
            Text(kFontValue, right - TextWidth(kFontValue, text, 0), y + std::round((rowH - LineHeight(kFontValue)) * 0.5f), text,
                 valueColor, 0);
            const float t = static_cast<float>((value - def.min) / (def.max - def.min));
            const float knobX = std::round(tx0 + t * trackW);
            const float lineH = std::fmax(1.0f, S(2)), barH = std::fmax(3.0f, S(5));
            Rect(tx0, midY - std::round(lineH * 0.5f), trackW, lineH, inactive ? Rgba(74, 74, 80, 1.0f) : kTrack);
            float from = tx0;
            if (def.min < 0 && !def.clock) {  // signed values fill from the zero
                from = std::round(tx0 + static_cast<float>(-def.min / (def.max - def.min)) * trackW);
                Rect(from, midY - S(6), thin, S(12), kDim);
            }
            const float fillX = std::fmin(from, knobX), fillW = std::fabs(knobX - from);
            if (fillW >= 1.0f)
                RoundedRect(fillX, midY - std::round(barH * 0.5f), fillW, barH, barH * 0.5f, inactive ? kDim : White(0.96f));
            if (active || trackHot)
                Disc(knobX, midY, S(11), Accent(206, 18, 26, 0.4f));
            Disc(knobX, midY, active ? S(7) : (trackHot ? S(6) : S(5)), inactive ? kDim : White(1.0f));
        } else if (def.kind == RowKind::Colors) {
            // A bar of the gradient between the two colours, a swatch at each end; a click on one opens its picker.
            const int colors[2] = { cfg.*def.color, cfg.*def.color2 };
            const uint32_t c0 = RgbaOfHex(colors[0]), c1 = RgbaOfHex(colors[1]);
            const float bw = S(210), bh = S(36), bx = right - bw, by = std::round(midY - bh * 0.5f), r = S(9);
            RoundedRect(bx, by, r * 2 + S(2), bh, r, c0);
            RoundedRect(bx + bw - r * 2 - S(2), by, r * 2 + S(2), bh, r, c1);
            GradientH(bx + r, by, bw - 2 * r, bh, c0, c1);
            // (On whole pixels, the ring too: at small menu sizes a ring on fractions of a pixel came apart.)
            const float sw = std::round(bh - S(10)), ring = std::fmax(1.0f, std::round(S(2)));
            const float swR = std::round(std::fmax(S(6), 3.0f));
            for (int k = 0; k < 2; ++k) {
                const float sx = std::round(k == 0 ? bx + S(5) : bx + bw - S(5) - sw), sy = std::round(midY - sw * 0.5f);
                const bool swHot = hot && !inactive && in.Inside(sx - S(4), sy - S(4), sw + S(8), sw + S(8));
                const bool open = g_panel.pickRow == i && g_panel.pickWhich == k;
                RoundedRect(sx, sy, sw, sw, swR, open || swHot ? White(1.0f) : White(0.85f));
                RoundedRect(sx + ring, sy + ring, sw - 2 * ring, sw - 2 * ring, std::fmax(1.0f, swR - ring), k == 0 ? c0 : c1);
                if (open) {
                    g_panel.pickAnchorX = sx + sw * 0.5f;
                    g_panel.pickBelow = by + bh + S(8);
                    g_panel.pickAbove = by - S(8);
                }
                if ((swHot && in.pressed) || (focused && in.activate && k == 0 && g_panel.pickRow != i)) {
                    g_panel.pickToggled = true;
                    g_panel.hexFocus = false;
                    if (open) {
                        g_panel.pickRow = -1;
                    } else {
                        g_panel.pickRow = i;
                        g_panel.pickWhich = k;
                        HexToHsv(colors[k], g_panel.pickHue, g_panel.pickSat, g_panel.pickVal);
                        g_panel.pickAnchorX = sx + sw * 0.5f;
                        g_panel.pickBelow = by + bh + S(8);
                        g_panel.pickAbove = by - S(8);
                    }
                }
            }
            // Changed from the defaults: a reset icon left of the bar (a circling arrow) puts both back.
            static const Config kDefaults{};
            if (colors[0] != kDefaults.*def.color || colors[1] != kDefaults.*def.color2) {
                const float rc = S(9), rx = bx - S(24), ry = midY;
                const bool resetHot = hot && !inactive && in.Inside(rx - rc - S(6), ry - rc - S(6), 2 * rc + S(12), 2 * rc + S(12));
                const uint32_t ink = resetHot ? White(1.0f) : Rgba(190, 190, 196, 1.0f);
                // The reset icon (svgrepo's "reset", flipped left to right: DrawResetIcon), from the atlas.
                if (g_resetIcon.valid) {
                    const float n = g_resetIcon.w, ix = std::round(rx - n * 0.5f), iy = std::round(ry - n * 0.5f);
                    Quad(ix, iy, ix + n, iy + n, g_resetIcon.u0, g_resetIcon.v0, g_resetIcon.u1, g_resetIcon.v1, ink);
                }
                if (resetHot && in.pressed) {
                    cfg.*def.color = kDefaults.*def.color;
                    cfg.*def.color2 = kDefaults.*def.color2;
                    g_panel.pickRow = -1;
                    g_panel.hexFocus = false;
                    g_panel.dirty = true;
                }
            }
        } else if (def.kind == RowKind::Toggle) {
            // A checkbox: red with a white tick when on.
            bool& flag = cfg.*def.flag;
            if (!def.locked && ((hot && in.pressed) || (focused && (in.step || in.activate)))) {
                // (The replay cameras not with the first person mod: it has to be turned off first.)
                if (def.flag == &Config::replayCameras && !flag && cfg.enabled)
                    OverlayWarnReplays(false);
                else if (def.flag == &Config::enabled && !flag && cfg.replayCameras)
                    OverlayWarnReplays(true);
                else
                    SetFlag(flag, !flag);
                if (def.flag == &Config::enabled)
                    camera::Reset();
                if (def.flag == &Config::racingFlags && flag) {  // turned on: where they go, first
                    StartFlagsPlacing();
                    SetStatus("CLOSE THE MENU AND DRAG THE FLAGS WHERE YOU WANT THEM - CLICK THEIR PIN WHEN DONE", now);
                }
                if (def.flag == &Config::standingsPopups && flag) {  // turned on: where they go, first
                    StartPopupsPlacing();
                    SetStatus("CLOSE THE MENU AND DRAG THE POPUPS WHERE YOU WANT THEM - CLICK THEIR PIN WHEN DONE", now);
                }
                if (def.flag == &Config::dabIndicator && flag) {  // turned on: is the game's Sticky Sit/Dab on?
                    g_panel.askSticky = true;
                    g_panel.askChoice = cfg.dabSticky == 2 ? 1 : 0;
                }
            }
            const float bs = S(20), bx = right - bs, by = std::round(midY - bs * 0.5f);
            if (flag) {
                RoundedRect(bx, by, bs, bs, S(3), inactive ? kDim : (hot ? kAccentHot : kAccent));
                const float tw = std::fmax(1.5f, S(2.5f));
                Segment(bx + bs * 0.25f, by + bs * 0.52f, bx + bs * 0.43f, by + bs * 0.70f, tw, White(1.0f));
                Segment(bx + bs * 0.43f, by + bs * 0.70f, bx + bs * 0.76f, by + bs * 0.31f, tw, White(1.0f));
            } else {
                RoundedRect(bx, by, bs, bs, S(3), hot ? Rgba(196, 196, 202, 1.0f) : kOutline);
                RoundedRect(bx + stroke, by + stroke, bs - 2 * stroke, bs - 2 * stroke, std::fmax(0.0f, S(3) - stroke), kBoxSolid);
            }
        } else if (def.kind == RowKind::Key || def.kind == RowKind::Pad) {
            // The key's (control's) name in a box; click it, then press one.
            const bool listening = g_panel.listening == i;
            if (listening && in.pressed)  // a second click, here or anywhere else, cancels
                g_panel.listening = -1;
            else if ((hot && in.pressed) || (focused && in.activate))
                StartListening(i);
            const bool waiting = g_panel.listening == i;
            const char* text = def.kind == RowKind::Pad
                ? (waiting ? "PRESS OR PUSH" : gamepad::ControlName(cfg.*def.pad))
                : (waiting ? "PRESS A KEY" : KeyName(cfg.*def.key));
            const float vh = S(32), textW = TextWidth(kFontValue, text, 0);
            const float vw = std::fmax(textW + S(36), S(170)), vx = right - vw, vy = std::round(midY - vh * 0.5f);
            if (waiting) {
                RoundedRect(vx, vy, vw, vh, S(3), kAccent);
            } else {
                RoundedRect(vx, vy, vw, vh, S(3), hot ? Rgba(196, 196, 202, 1.0f) : kOutline);
                RoundedRect(vx + thin, vy + thin, vw - 2 * thin, vh - 2 * thin, S(2), Dark(18, 18, 20, 1.0f));
            }
            Text(kFontValue, std::round(vx + (vw - textW) * 0.5f), vy + std::round((vh - LineHeight(kFontValue)) * 0.5f), text,
                 waiting ? White(1.0f) : valueColor, 0);
        } else {
            // A choice of two to four: < VALUE > with a bar under it, a segment per option.
            const std::vector<const char*> options = OptionNames(def);
            const int count = static_cast<int>(options.size());
            // (Standings: OFF / DEFAULT / RELATIVE - the switch and the view in one row.)
            const bool standingsRow = def.option == &Config::standingsMenu;
            const auto Current = [&]() {
                return standingsRow ? (cfg.standings ? 1 + cfg.standingsView : 0)
                                    : def.option ? cfg.*def.option : (cfg.*def.flag ? 1 : 0);
            };
            const auto Pick = [&](int o) {
                if (standingsRow) {
                    SetFlag(cfg.standings, o > 0);
                    if (o > 0)
                        SetOption(cfg.standingsView, o - 1);
                } else if (def.option)
                    SetOption(cfg.*def.option, o);
                else
                    SetFlag(cfg.*def.flag, o == 1);
            };
            float widest = 0;
            for (int o = 0; o < count; ++o)
                widest = std::fmax(widest, TextWidth(kFontValue, options[o], 0));
            if (def.dropdown) {
                // A box with the choice in it and an arrow; clicked, its list opens under it (drawn after the
                // rows, over them). The arrow keys still step through it.
                const float dw = std::fmax(S(200), widest + S(60)), dh = S(32);
                const float dx = right - dw, dy = std::round(midY - dh * 0.5f);
                const bool boxHot = hot && in.mx >= dx && in.mx < dx + dw;
                const int now0 = Current();
                if ((boxHot && in.pressed) || (focused && in.activate)) {
                    g_panel.dropRow = g_panel.dropRow == i ? -1 : i;
                    dropToggled = true;
                }
                if (focused && in.step)
                    Pick(Clamp(now0 + (in.step > 0 ? 1 : -1), 0, count - 1));
                const bool open = g_panel.dropRow == i;
                RoundedRect(dx, dy, dw, dh, S(3), open ? kAccent : (boxHot ? Rgba(196, 196, 202, 1.0f) : kOutline));
                RoundedRect(dx + thin, dy + thin, dw - 2 * thin, dh - 2 * thin, std::fmax(0.0f, S(3) - thin), Dark(14, 14, 16, 1.0f));
                const char* shownText = options[Clamp(Current(), 0, count - 1)];
                Text(kFontValue, dx + S(14), dy + std::round((dh - LineHeight(kFontValue)) * 0.5f), shownText, valueColor, 0);
                Chevron(dx + dw - S(18), dy + dh * 0.5f, S(5), open ? 2 : 3, stroke, open ? kAccentHot : White(0.9f));
                if (open) {
                    g_panel.dropX = dx;
                    g_panel.dropY = dy + dh + S(2);
                    g_panel.dropW = dw;
                    g_panel.dropItemH = dh;
                    g_panel.dropCount = count;
                }
                if (kept)
                    g_keepRanges.push_back({ keptBegin, g_batch.size() });
                y += rowH;
                continue;
            }
            const float vw = std::fmax(S(160), widest + S(40)), vh = S(30), arrowW = S(26);
            const float vx = right - arrowW - vw, vy = std::round(midY - vh * 0.5f) - S(3);
            const bool leftHot = hot && in.mx >= vx - arrowW && in.mx < vx;
            const bool rightHot = hot && in.mx >= vx + vw && in.mx < vx + vw + arrowW;
            const bool valueHot = hot && in.mx >= vx && in.mx < vx + vw;
            int current = Current();
            if (in.pressed) {
                if (leftHot && current > 0)
                    Pick(current - 1);
                else if (rightHot && current < count - 1)
                    Pick(current + 1);
                else if (valueHot)
                    Pick((current + 1) % count);
            }
            if (focused && in.step)
                Pick(Clamp(current + (in.step > 0 ? 1 : -1), 0, count - 1));
            if (focused && in.activate)
                Pick((current + 1) % count);
            current = Current();
            const uint32_t arrowOn = inactive ? kDim : White(0.95f), arrowOff = Dark(70, 70, 76, 1.0f);
            const float ak = S(7);
            Chevron(vx - arrowW * 0.5f, vy + vh * 0.5f, ak, 0, stroke,
                    current > 0 ? (leftHot ? kAccentHot : arrowOn) : arrowOff);
            Chevron(vx + vw + arrowW * 0.5f, vy + vh * 0.5f, ak, 1, stroke,
                    current < count - 1 ? (rightHot ? kAccentHot : arrowOn) : arrowOff);
            RoundedRect(vx, vy, vw, vh, S(2), valueHot ? Rgba(214, 214, 220, 1.0f) : Rgba(150, 150, 156, 1.0f));
            RoundedRect(vx + thin, vy + thin, vw - 2 * thin, vh - 2 * thin, S(2), Dark(10, 10, 12, 1.0f));
            const char* shown = options[Clamp(current, 0, count - 1)];
            Text(kFontValue, std::round(vx + (vw - TextWidth(kFontValue, shown, 0)) * 0.5f),
                 vy + std::round((vh - LineHeight(kFontValue)) * 0.5f), shown, valueColor, 0);
            const float gap = S(3), barY = vy + vh + S(4), barH = std::fmax(2.0f, S(3));
            const float segW = (vw - (count - 1) * gap) / count;
            for (int o = 0; o < count; ++o)
                Rect(vx + o * (segW + gap), barY, segW, barH,
                     o == current ? (inactive ? kDim : White(0.95f)) : Dark(64, 64, 70, 1.0f));
        }
        if (kept)
            g_keepRanges.push_back({ keptBegin, g_batch.size() });
        y += rowH;
    }
    // The open dropdown's list, over the rows: a click on an item picks it; anywhere else closes it.
    if (g_panel.dropRow >= 0) {
        const RowDef& d = kRows[g_panel.dropRow];
        const std::vector<const char*> options = OptionNames(d);
        const int count = std::min(g_panel.dropCount, static_cast<int>(options.size()));
        const int current = d.option ? cfg.*d.option : 0;
        const float lx = g_panel.dropX, ly = g_panel.dropY, lw = g_panel.dropW, ih = g_panel.dropItemH;
        RoundedRect(lx - thin, ly - thin, lw + 2 * thin, ih * count + 2 * thin, S(3), kOutline);
        for (int o = 0; o < count; ++o) {
            const float iy = ly + ih * o;
            const bool itemHot = in.Inside(lx, iy, lw, ih);
            Rect(lx, iy, lw, ih, o == current ? kAccent : (itemHot ? Dark(46, 46, 52, 1.0f) : Dark(16, 16, 18, 1.0f)));
            Text(kFontValue, lx + S(14), iy + std::round((ih - LineHeight(kFontValue)) * 0.5f), options[o] ? options[o] : "", White(0.95f), 0);
            if (itemHot && in.pressed && d.option && dropBefore >= 0) {
                SetOption(cfg.*d.option, o);
                g_panel.dropRow = -1;
            }
        }
    }
    if (in.pressed && dropBefore >= 0 && !dropToggled && !overDrop)
        g_panel.dropRow = -1;
    // The colour picker: a square of the hue's colours (white to it across, black down), the hues along a
    // bar under it, and the colour's hex code to type. Over the rows; a click anywhere else closes it.
    if (g_panel.pickRow >= 0) {
        const RowDef& d = kRows[g_panel.pickRow];
        int& target = g_panel.pickWhich == 0 ? cfg.*d.color : cfg.*d.color2;
        const float cardPad = S(14), cardW = S(252), svW = cardW - 2 * cardPad, svH = S(150), hueH = S(14), hexH = S(38);
        const float cardH = cardPad + svH + S(18) + hueH + S(18) + hexH + cardPad;
        const float cardX = std::round(Clamp(g_panel.pickAnchorX - cardW * 0.5f, boxX + S(4), boxX + boxW - cardW - S(4)));
        const float cardY = std::round(g_panel.pickBelow + cardH <= boxB ? g_panel.pickBelow : g_panel.pickAbove - cardH);
        g_panel.pickX = cardX;
        g_panel.pickY = cardY;
        g_panel.pickW = cardW;
        g_panel.pickH = cardH;
        const float svX = cardX + cardPad, svY = cardY + cardPad, hueY = svY + svH + S(18), hexY = hueY + hueH + S(18);
        // The mouse: dragging in the square or along the hues; a click in the hex box types in it.
        if (in.pressed && !g_panel.pickToggled) {
            if (in.Inside(svX - S(6), svY - S(6), svW + S(12), svH + S(12)))
                g_panel.pickDrag = 1;
            else if (in.Inside(svX - S(8), hueY - S(8), svW + S(16), hueH + S(16)))
                g_panel.pickDrag = 2;
            else if (in.Inside(svX, hexY, svW, hexH)) {
                g_panel.hexFocus = true;
                char hex[8];
                snprintf(hex, sizeof hex, "%06x", target & 0xFFFFFF);
                g_panel.hexDraft = hex;
            } else if (!in.Inside(cardX, cardY, cardW, cardH)) {
                g_panel.pickRow = -1;
                g_panel.hexFocus = false;
            }
        }
        if (!in.down)
            g_panel.pickDrag = 0;
        if (g_panel.pickRow >= 0 && g_panel.pickDrag) {
            if (g_panel.pickDrag == 1) {
                g_panel.pickSat = Clamp((in.mx - svX) / svW, 0.0f, 1.0f);
                g_panel.pickVal = 1.0 - Clamp((in.my - svY) / svH, 0.0f, 1.0f);
            } else {
                g_panel.pickHue = Clamp((in.mx - svX) / svW, 0.0f, 0.9999f);
            }
            const int picked = HsvToHex(g_panel.pickHue, g_panel.pickSat, g_panel.pickVal);
            if (picked != target) {
                target = picked;
                g_panel.dirty = true;
            }
            g_panel.hexFocus = false;
        }
        if (g_panel.pickRow >= 0) {
            // The card.
            RoundedRect(cardX - S(1), cardY - S(1), cardW + S(2), cardH + S(2), S(10), Rgba(70, 70, 78, 1.0f));
            RoundedRect(cardX, cardY, cardW, cardH, S(10), Rgba(28, 24, 26, 1.0f));
            // The square: white to the hue across, then black over it downward.
            const uint32_t hueColor = RgbaOfHex(HsvToHex(g_panel.pickHue, 1.0, 1.0));
            GradientH(svX, svY, svW, svH, White(1.0f), hueColor);
            GradientV(svX, svY, svW, svH, Rgba(0, 0, 0, 0.0f), Rgba(0, 0, 0, 1.0f));
            const float kx = svX + static_cast<float>(g_panel.pickSat) * svW, ky = svY + static_cast<float>(1.0 - g_panel.pickVal) * svH;
            Disc(kx, ky, S(6), White(1.0f));
            Disc(kx, ky, S(4), RgbaOfHex(target));
            // The hues: red, yellow, green, cyan, blue, magenta and red again.
            static const int kHues[7] = { 0xFF0000, 0xFFFF00, 0x00FF00, 0x00FFFF, 0x0000FF, 0xFF00FF, 0xFF0000 };
            RoundedRect(svX, hueY, S(8), hueH, S(4), RgbaOfHex(kHues[0]));
            RoundedRect(svX + svW - S(8), hueY, S(8), hueH, S(4), RgbaOfHex(kHues[6]));
            for (int k = 0; k < 6; ++k) {
                const float x0 = svX + S(4) + (svW - S(8)) * k / 6.0f, x1 = svX + S(4) + (svW - S(8)) * (k + 1) / 6.0f;
                GradientH(x0, hueY, x1 - x0 + 0.5f, hueH, RgbaOfHex(kHues[k]), RgbaOfHex(kHues[k + 1]));
            }
            const float hx = svX + static_cast<float>(g_panel.pickHue) * svW;
            RoundedRect(std::round(hx - S(6)), hueY - S(5), S(12), hueH + S(10), S(4), White(1.0f));
            // The hex code (typed: as typed, a caret blinking).
            const bool typing = g_panel.hexFocus;
            RoundedRect(svX, hexY, svW, hexH, S(8), typing ? Rgba(110, 110, 230, 1.0f) : Rgba(90, 90, 98, 1.0f));
            RoundedRect(svX + thin * 2, hexY + thin * 2, svW - thin * 4, hexH - thin * 4, std::fmax(0.0f, S(8) - thin * 2), Rgba(20, 18, 20, 1.0f));
            char shown[16];
            if (typing)
                snprintf(shown, sizeof shown, "%s", g_panel.hexDraft.c_str());
            else
                snprintf(shown, sizeof shown, "%06x", target & 0xFFFFFF);
            const float ty = hexY + std::round((hexH - LineHeight(kFontValue)) * 0.5f);
            Text(kFontValue, svX + S(12), ty, "#", kDim, 0);
            const float tx = svX + S(12) + TextWidth(kFontValue, "# ", 0);
            Text(kFontValue, tx, ty, shown, White(1.0f), 0);
            if (typing && std::fmod(now, 1.0) < 0.55)
                Rect(tx + TextWidth(kFontValue, shown, 0) + S(1), ty + S(2), std::fmax(1.0f, S(2)), LineHeight(kFontValue) - S(4), White(1.0f));
        }
    }
    if (g_panel.notes) {
        LayoutNotes(g_panel.notesPage, cx, boxY + notesBarH + S(14) - g_panel.scroll, cw, true, s, boxY + notesBarH - S(60),
                    boxB + S(10));
        // The versions, one button each (the chosen one red), over a solid strip the notes scroll under.
        Rect(boxX, boxY, boxW, notesBarH, Dark(8, 8, 10, 1.0f));
        Rect(cx, boxY + notesBarH - S(1), cw, std::fmax(1.0f, S(1)), kLine);
        const float bh = S(34), by = boxY + std::round((notesBarH - bh) * 0.5f), gapX = S(8);
        float bx = cx;
        for (size_t v = 0; v < g_notePages.size(); ++v) {
            const char* name = g_notes[g_notePages[v]].version.c_str();
            const float bw = std::fmax(S(64), TextWidth(kFontLabel, name, 0) + S(28));
            if (bx + bw > cx + cw)
                break;
            const bool chosen = static_cast<int>(v) == g_panel.notesPage;
            const bool hot = in.Inside(bx, by, bw, bh);
            if (hot && in.pressed)
                g_panel.notesPage = static_cast<int>(v);
            RoundedRect(bx, by, bw, bh, S(5),
                        chosen ? kAccent : (hot ? Dark(54, 54, 60, 1.0f) : Dark(30, 30, 33, 1.0f)));
            Text(kFontLabel, bx + std::round((bw - TextWidth(kFontLabel, name, 0)) * 0.5f),
                 by + std::round((bh - LineHeight(kFontLabel)) * 0.5f), name, chosen || hot ? White(1.0f) : kLabel, 0);
            bx += bw + gapX;
        }
    } else if (setupsPage) {
        float ly = boxY + notesBarH + S(14) - g_panel.scroll;
        // (Off a track - in the game's menus - its console isn't there to take the commands: the buttons wait.)
        const bool busy = setups::Busy() || !OnTrack();
        const auto Button = [&](float bx, float by, float bw, float bh, const char* label, bool primary, bool enabled) {
            const bool hot = enabled && in.Inside(bx, by, bw, bh) && in.Inside(boxX, boxY + notesBarH, boxW, boxH - notesBarH);
            RoundedRect(bx, by, bw, bh, S(5),
                        !enabled ? Dark(26, 26, 29, 1.0f) : primary ? (hot ? kAccentHot : kAccent) : (hot ? Dark(58, 58, 64, 1.0f) : Dark(34, 34, 38, 1.0f)));
            const float tw = TextWidth(kFontSmall, label, S(2));
            Text(kFontSmall, bx + std::round((bw - tw) * 0.5f), by + std::round((bh - LineHeight(kFontSmall)) * 0.5f), label,
                 !enabled ? kDim : White(1.0f), S(2));
            return hot && in.pressed;
        };
        for (const setups::Setup& setup : setupList) {
            if (ly + rowH >= boxY + notesBarH && ly <= boxB) {
                const bool current = setup.name == setups::Current();
                if (current)
                    GradientH(boxX, ly, std::round(boxW * 0.6f), rowH, Accent(206, 18, 26, 0.22f), Accent(206, 18, 26, 0.0f));
                const float ty = ly + std::round((rowH - LineHeight(kFontLabel)) * 0.5f);
                // (Six buttons from the right: SAVE, LOAD, COPY, EDIT, RENAME, DELETE.)
                const float bh = S(32), by = ly + std::round((rowH - bh) * 0.5f), bw = S(78), bgap = S(8);
                const auto BX = [&](int k) { return right - (k + 1) * bw - k * bgap; };  // (k: 0 the rightmost)
                const bool renaming = g_panel.setupRenaming == setup.name;
                if (renaming) {
                    // Its new name, typed in a box where the name was (Enter or OK keeps it, Esc or CANCEL doesn't).
                    const float fx = cx - S(8), fw = BX(5) - S(12) - fx, fh = S(34), fy = ly + std::round((rowH - fh) * 0.5f);
                    RoundedRect(fx - thin, fy - thin, fw + 2 * thin, fh + 2 * thin, S(5) + thin, kAccent);
                    RoundedRect(fx, fy, fw, fh, S(5), Dark(30, 30, 33, 1.0f));
                    const float tx = fx + S(8), tty = fy + std::round((fh - LineHeight(kFontLabel)) * 0.5f);
                    Text(kFontLabel, tx, tty, g_panel.setupRenameDraft.c_str(), White(1.0f), 0);
                    if (std::fmod(now, 1.0) < 0.6)
                        Rect(tx + TextWidth(kFontLabel, g_panel.setupRenameDraft.c_str(), 0) + S(2), tty, std::fmax(1.0f, S(2)),
                             LineHeight(kFontLabel), White(1.0f));
                } else {
                    Text(kFontLabel, cx, ty, setup.name.c_str(), White(1.0f), 0);
                    if (!setup.bike.empty())
                        Text(kFontSmall, cx + std::fmax(S(220), TextWidth(kFontLabel, setup.name.c_str(), 0) + S(24)),
                             ly + std::round((rowH - LineHeight(kFontSmall)) * 0.5f), setup.bike.c_str(), kDim, S(1));
                }
                // RENAME (OK while renaming) and DELETE (CANCEL while renaming; clicked twice: SURE?).
                if (Button(BX(4), by, bw, bh, renaming ? "OK" : "RENAME", renaming, true)) {
                    if (renaming) {
                        FinishSetupRename(true, now);
                    } else {
                        g_panel.setupRenaming = setup.name;
                        g_panel.setupRenameDraft = setup.name;
                        g_panel.setupNameFocus = false;
                        g_panel.setupDelete.clear();
                        ClearSearch();
                        PrimeTyping();
                    }
                }
                const bool deleting = !renaming && g_panel.setupDelete == setup.name && now - g_panel.setupDeleteAt < 3.0;
                if (Button(BX(5), by, bw, bh, renaming ? "CANCEL" : deleting ? "SURE?" : "DELETE", deleting, true)) {
                    if (renaming) {
                        FinishSetupRename(false, now);
                    } else if (deleting) {
                        g_panel.setupDelete.clear();
                        const char* why = setups::Delete(setup.name);
                        char text[128];
                        snprintf(text, sizeof text, "%s", why ? why : ("DELETED " + setup.name).c_str());
                        SetStatus(text, now);
                    } else {
                        g_panel.setupDelete = setup.name;
                        g_panel.setupDeleteAt = now;
                    }
                }
                const bool confirming = g_panel.setupConfirm == setup.name && now - g_panel.setupConfirmAt < 3.0;
                if (Button(BX(0), by, bw, bh, confirming ? "SURE?" : "SAVE", confirming, !busy)) {
                    if (confirming) {
                        setups::Save(setup.name, now);
                        g_panel.setupConfirm.clear();
                    } else {
                        g_panel.setupConfirm = setup.name;
                        g_panel.setupConfirmAt = now;
                    }
                }
                if (Button(BX(1), by, bw, bh, "LOAD", true, !busy))
                    setups::Load(setup.name, now);
                // COPY: its code, to share (anywhere: no console needed).
                if (Button(BX(2), by, bw, bh, "COPY", false, true)) {
                    const std::string code = setups::SetupCode(setup.name);
                    char text[160];
                    if (code.empty()) {
                        SetStatus("COULD NOT READ THAT SETUP", now);
                    } else if (CopyToClipboard(code)) {
                        std::string bike = setup.bike;
                        for (char& c : bike)
                            c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
                        snprintf(text, sizeof text, "%s SETUP CODE COPIED (%s, %d CHARACTERS) - PASTE IT TO SHARE",
                                 bike.empty() ? "THE" : bike.c_str(), setup.name.c_str(), static_cast<int>(code.size()));
                        SetStatus(text, now);
                        Log("setups: \"%s\" copied as a code: %s", setup.name.c_str(), code.c_str());
                    } else {
                        SetStatus("COULD NOT COPY TO THE CLIPBOARD", now);
                    }
                }
                // EDIT: its file opened in Notepad, for values the game's sliders can't give (decimals); no console needed.
                if (Button(BX(3), by, bw, bh, "EDIT", false, true)) {
                    const char* why = setups::Edit(setup.name);
                    char text[160];
                    snprintf(text, sizeof text, "%s", why ? why : ("OPENED " + setup.name + " IN NOTEPAD - SAVE IT THERE, THEN PRESS LOAD").c_str());
                    SetStatus(text, now);
                }
                OfferHelp("LOAD puts this setup on your bike (the game's /readsetup). SAVE writes the setup you're riding with "
                          "over it (the game's /writesetup) - click it twice: the second time it says SURE?. COPY copies it as "
                          "a code to share: its bike and tuning, never your name, number, gear or controls. EDIT opens its file in "
                          "Notepad, where values can take decimals the game's sliders can't - save it there, then press LOAD. RENAME gives it "
                          "another name (Enter keeps it, Esc doesn't); DELETE removes it - click it twice.",
                          ly, ly + rowH, cx, cw, in.Inside(cx, ly, cw, rowH) && in.Inside(boxX, boxY + notesBarH, boxW, boxH - notesBarH),
                          false);
            }
            Rect(cx, ly + rowH - std::fmax(1.0f, S(1)), cw, std::fmax(1.0f, S(1)), kLine);
            ly += rowH;
        }
        if (setupList.empty())
            Text(kFontLabel, cx, ly + std::round((rowH - LineHeight(kFontLabel)) * 0.5f),
                 "No setups yet: type a name above and SAVE AS NEW to keep the one you're riding with.", kDim, 0);
        // The strip along the top (the list scrolls under it): the new setup's name, and SAVE AS NEW.
        Rect(boxX, boxY, boxW, notesBarH, Dark(8, 8, 10, 1.0f));
        Rect(cx, boxY + notesBarH - S(1), cw, std::fmax(1.0f, S(1)), kLine);
        const float fh = S(36), fy = boxY + std::round((notesBarH - fh) * 0.5f);
        const char* label = "NEW SETUP";
        const float labelW = TextWidth(kFontSmall, label, S(2));
        Text(kFontSmall, cx, fy + std::round((fh - LineHeight(kFontSmall)) * 0.5f), label, kSection, S(2));
        const float saveW = S(170), pasteW = S(170);
        const float fx = cx + labelW + S(16), fw = right - saveW - pasteW - 2 * S(12) - fx;
        const bool fieldHot = in.Inside(fx, fy, fw, fh);
        if (in.pressed) {
            if (fieldHot && !g_panel.setupNameFocus) {
                FinishSetupRename(true, now);  // (a rename going: kept, then this typed into)
                g_panel.setupNameFocus = true;
                ClearSearch();
                PrimeTyping();
            } else if (!fieldHot && g_panel.setupNameFocus) {
                g_panel.setupNameFocus = false;
            }
        }
        const bool valid = setups::ValidName(g_panel.setupName);
        RoundedRect(fx - thin, fy - thin, fw + 2 * thin, fh + 2 * thin, S(5) + thin,
                    g_panel.setupNameFocus ? kAccent : (fieldHot ? kOutline : Dark(66, 66, 72, 1.0f)));
        RoundedRect(fx, fy, fw, fh, S(5), Dark(30, 30, 33, 1.0f));
        const float tx = fx + S(12), tty = fy + std::round((fh - LineHeight(kFontValue)) * 0.5f);
        if (g_panel.setupName.empty() && !g_panel.setupNameFocus)
            Text(kFontValue, tx, tty, "Name it (letters, numbers, - _)", Rgba(120, 120, 126, 1.0f), 0);
        else
            Text(kFontValue, tx, tty, g_panel.setupName.c_str(), White(1.0f), 0);
        if (g_panel.setupNameFocus && std::fmod(now, 1.0) < 0.6)
            Rect(tx + TextWidth(kFontValue, g_panel.setupName.c_str(), 0) + S(2), tty, std::fmax(1.0f, S(2)), LineHeight(kFontValue),
                 White(1.0f));
        bool exists = false;
        for (const setups::Setup& setup : setupList)
            exists = exists || setup.name == g_panel.setupName;
        const float sx = right - saveW;
        const bool saveHot = valid && !busy && in.Inside(sx, fy, saveW, fh);
        RoundedRect(sx, fy, saveW, fh, S(5), !valid || busy ? Dark(26, 26, 29, 1.0f) : saveHot ? kAccentHot : kAccent);
        const char* saveLabel = exists ? "SAVE OVER IT" : "SAVE AS NEW";
        Text(kFontSmall, sx + std::round((saveW - TextWidth(kFontSmall, saveLabel, S(2))) * 0.5f),
             fy + std::round((fh - LineHeight(kFontSmall)) * 0.5f), saveLabel, !valid || busy ? kDim : White(1.0f), S(2));
        if (saveHot && in.pressed && setups::Save(g_panel.setupName, now)) {
            g_panel.setupNameFocus = false;
            g_panel.setupName.clear();
        }
        OfferHelp("Saves the setup you're riding with under this name (the game's /writesetup), in your setups folder "
                  "(made for you the first time). Enter saves it too.",
                  fy, fy + fh, fx, right - fx, fieldHot || saveHot, false);
        // PASTE SETUP: a shared setup's code (on the clipboard) saved as a new setup - under the name typed,
        // else "shared" - with your own name, number, gear and controls in it. No console needed.
        {
            // (On a track, as LOAD and SAVE: your own settings are read from your bike - the game's console
            // writes them out - so the paste can't change them.)
            const float px2 = sx - S(12) - pasteW;
            const bool pasteHot = !busy && in.Inside(px2, fy, pasteW, fh);
            RoundedRect(px2, fy, pasteW, fh, S(5), busy ? Dark(26, 26, 29, 1.0f) : pasteHot ? Dark(58, 58, 64, 1.0f) : Dark(34, 34, 38, 1.0f));
            const char* pasteLabel = "PASTE SETUP";
            Text(kFontSmall, px2 + std::round((pasteW - TextWidth(kFontSmall, pasteLabel, S(2))) * 0.5f),
                 fy + std::round((fh - LineHeight(kFontSmall)) * 0.5f), pasteLabel, busy ? kDim : White(1.0f), S(2));
            OfferHelp("Copy someone's setup code first (from Discord or anywhere: the whole message is fine), then press this "
                      "on a track: it's saved as a new setup - under the name typed here, else the name it had - and LOAD puts it on "
                      "your bike. Only the bike and its tuning are theirs: your name, number, gear, controls, stability, auto "
                      "clutch, brakes and dab speed are read from your bike as it is. None of your setups is ever written over.",
                      fy, fy + fh, px2, pasteW, in.Inside(px2, fy, pasteW, fh), false);
            if (pasteHot && in.pressed) {
                const setups::PastedSetup r = setups::PasteSetupCode(ClipboardText().c_str(), g_panel.setupName, now);
                char text[176];
                std::string bike = r.bike;
                for (char& c : bike)
                    c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
                switch (r.status) {
                case setups::PastedSetup::NotFound:
                    SetStatus("NO SETUP CODE ON THE CLIPBOARD - COPY ONE FIRST (IT STARTS WITH MXS-REMASTERED-SET-)", now);
                    break;
                case setups::PastedSetup::Damaged:
                    SetStatus("THAT SETUP CODE IS INCOMPLETE OR MISTYPED - COPY ALL OF IT", now);
                    break;
                case setups::PastedSetup::Newer:
                    SetStatus("THAT SETUP CODE IS FROM A NEWER MXS REMASTERED - UPDATE TO LOAD IT", now);
                    break;
                case setups::PastedSetup::NoOwnSetup:
                    SetStatus("COULDN'T READ YOUR OWN SETTINGS FROM YOUR BIKE", now);
                    break;
                case setups::PastedSetup::Failed:
                    SetStatus("COULDN'T START THE PASTE - TRY AGAIN ON A TRACK", now);
                    break;
                case setups::PastedSetup::Reading:  // (the result follows in the readout: setups::Status)
                    g_panel.statusUntil = 0;
                    g_panel.setupName.clear();
                    g_panel.setupNameFocus = false;
                    break;
                case setups::PastedSetup::Saved:
                    snprintf(text, sizeof text, "%s SETUP SAVED AS \"%s\" - LOAD IT ON A TRACK", bike.c_str(), r.name.c_str());
                    SetStatus(text, now);
                    g_panel.setupName.clear();
                    g_panel.setupNameFocus = false;
                    break;
                }
            }
        }
    } else if (skinsPage) {
        float ly = boxY + notesBarH + S(14) - g_panel.scroll;
        const bool busy = setups::Busy() || !OnTrack();
        const std::string current = skins::Current(skinKind);
        const bool listHot = in.Inside(boxX, boxY + notesBarH, boxW, boxH - notesBarH);
        const float bw = S(120), bh = S(32);
        const float fromRight = right - bw - S(20);
        for (const skins::Skin* skin : skinList) {
            if (ly + rowH >= boxY + notesBarH && ly <= boxB) {
                const bool wearing = LowerText(skin->name) == LowerText(current);
                if (wearing)
                    GradientH(boxX, ly, std::round(boxW * 0.6f), rowH, Accent(206, 18, 26, 0.22f), Accent(206, 18, 26, 0.0f));
                const float ty = ly + std::round((rowH - LineHeight(kFontLabel)) * 0.5f);
                // (Its pack on the right, before the button; the name cut short to fit before it.)
                std::string from = skin->from;
                while (from.size() > 4 && TextWidth(kFontSmall, from.c_str(), S(1)) > S(260))
                    from = from.substr(0, from.size() - 4) + "...";
                const float fromW = TextWidth(kFontSmall, from.c_str(), S(1));
                Text(kFontSmall, fromRight - fromW, ly + std::round((rowH - LineHeight(kFontSmall)) * 0.5f), from.c_str(), kDim, S(1));
                std::string name = skin->name;
                const float nameMax = fromRight - fromW - S(24) - cx;
                while (name.size() > 4 && TextWidth(kFontLabel, name.c_str(), 0) > nameMax)
                    name = name.substr(0, name.size() - 4) + "...";
                Text(kFontLabel, cx, ty, name.c_str(), White(1.0f), 0);
                const float bx = right - bw, by = ly + std::round((rowH - bh) * 0.5f);
                const bool enabled = !busy && !wearing;
                const bool hot = enabled && listHot && in.Inside(bx, by, bw, bh);
                RoundedRect(bx, by, bw, bh, S(5), wearing ? Dark(44, 20, 22, 1.0f) : !enabled ? Dark(26, 26, 29, 1.0f) : hot ? kAccentHot : kAccent);
                const char* label = wearing ? "WEARING" : "PUT ON";
                Text(kFontSmall, bx + std::round((bw - TextWidth(kFontSmall, label, S(2))) * 0.5f),
                     by + std::round((bh - LineHeight(kFontSmall)) * 0.5f), label, enabled || wearing ? White(1.0f) : kDim, S(2));
                if (hot && in.pressed && !skins::PutOn(skinKind, skin->name, now))
                    SetStatus("COULDN'T START - TRY AGAIN ON A TRACK", now);
            }
            Rect(cx, ly + rowH - std::fmax(1.0f, S(1)), cw, std::fmax(1.0f, S(1)), kLine);
            ly += rowH;
        }
        if (skinList.empty()) {
            char none[160];
            if (skins::Scanning())
                snprintf(none, sizeof none, "Looking for the installed skins...");
            else if (!g_panel.skinFilter.empty())
                snprintf(none, sizeof none, "Nothing matches \"%s\"", g_panel.skinFilter.c_str());
            else
                snprintf(none, sizeof none, "No %s found in the game's folder", skinKind == skins::kBike ? "skins for your bike" : "skins of this kind");
            Text(kFontLabel, cx, ly + std::round((rowH - LineHeight(kFontLabel)) * 0.5f), none, kDim, 0);
        }
        // The strip along the top (the list scrolls under it): the kinds, the filter, BACK.
        Rect(boxX, boxY, boxW, notesBarH, Dark(8, 8, 10, 1.0f));
        Rect(cx, boxY + notesBarH - S(1), cw, std::fmax(1.0f, S(1)), kLine);
        const float fh = S(36), fy = boxY + std::round((notesBarH - fh) * 0.5f);
        static const char* const kKindLabels[skins::kKinds] = { "BIKE", "GEAR", "HELMET", "WHEELS" };
        float kx = cx;
        for (int k = 0; k < skins::kKinds; ++k) {
            const float kw = S(96);
            const bool chosen = k == skinKind;
            const bool hot = in.Inside(kx, fy, kw, fh);
            RoundedRect(kx, fy, kw, fh, S(5), chosen ? kAccent : hot ? Dark(54, 54, 60, 1.0f) : Dark(30, 30, 33, 1.0f));
            Text(kFontSmall, kx + std::round((kw - TextWidth(kFontSmall, kKindLabels[k], S(2))) * 0.5f),
                 fy + std::round((fh - LineHeight(kFontSmall)) * 0.5f), kKindLabels[k], chosen || hot ? White(1.0f) : kLabel, S(2));
            if (hot && in.pressed && !chosen) {
                g_panel.skinKind = k;
                g_panel.scroll = g_panel.scrollTarget = 0;
            }
            kx += kw + S(8);
        }
        const float backW = S(110), backX = right - backW;
        const bool backHot = in.Inside(backX, fy, backW, fh);
        RoundedRect(backX, fy, backW, fh, S(5), backHot ? Dark(58, 58, 64, 1.0f) : Dark(34, 34, 38, 1.0f));
        Text(kFontSmall, backX + std::round((backW - TextWidth(kFontSmall, "BACK", S(2))) * 0.5f),
             fy + std::round((fh - LineHeight(kFontSmall)) * 0.5f), "BACK", White(1.0f), S(2));
        if (backHot && in.pressed) {
            g_panel.skinsOpen = false;
            g_panel.skinFilterFocus = false;
            g_panel.scroll = g_panel.scrollTarget = 0;
        }
        const float fx = kx + S(8), fw = backX - S(12) - fx;
        const bool fieldHot = in.Inside(fx, fy, fw, fh);
        if (in.pressed) {
            if (fieldHot && !g_panel.skinFilterFocus) {
                g_panel.skinFilterFocus = true;
                ClearSearch();
                PrimeTyping();
            } else if (!fieldHot && g_panel.skinFilterFocus) {
                g_panel.skinFilterFocus = false;
            }
        }
        RoundedRect(fx - thin, fy - thin, fw + 2 * thin, fh + 2 * thin, S(5) + thin,
                    g_panel.skinFilterFocus ? kAccent : (fieldHot ? kOutline : Dark(66, 66, 72, 1.0f)));
        RoundedRect(fx, fy, fw, fh, S(5), Dark(30, 30, 33, 1.0f));
        const float tx = fx + S(12), tty = fy + std::round((fh - LineHeight(kFontValue)) * 0.5f);
        if (g_panel.skinFilter.empty() && !g_panel.skinFilterFocus)
            Text(kFontValue, tx, tty, "Filter (name or pack)", Rgba(120, 120, 126, 1.0f), 0);
        else
            Text(kFontValue, tx, tty, g_panel.skinFilter.c_str(), White(1.0f), 0);
        if (g_panel.skinFilterFocus && std::fmod(now, 1.0) < 0.6)
            Rect(tx + TextWidth(kFontValue, g_panel.skinFilter.c_str(), 0) + S(2), tty, std::fmax(1.0f, S(2)), LineHeight(kFontValue),
                 White(1.0f));
    } else if (rowsShown == 0 && searching) {
        char none[96];
        snprintf(none, sizeof none, "Nothing matches \"%s\"", g_panel.query.c_str());
        Text(kFontLabel, cx, boxY + S(30), none, kDim, 0);
    }
    g_clips.push_back({ clipBegin, g_batch.size(), boxX, boxY, boxW, boxH });

    // ---- Scrollbar (right of the box): arrows at either end, the thumb between ----
    {
        const float sbW = S(6), sbX = boxR + S(17), mid = sbX + sbW * 0.5f;
        const float trackTop = boxY + S(26), trackLen = boxB - S(26) - trackTop;
        const bool scrollable = maxScroll > 0.5f;
        const bool upHot = scrollable && in.Inside(sbX - S(12), boxY - S(6), sbW + S(24), S(28));
        const bool downHot = scrollable && in.Inside(sbX - S(12), boxB - S(22), sbW + S(24), S(28));
        const uint32_t idle = Rgba(170, 170, 176, 1.0f), off = Dark(70, 70, 76, 1.0f);
        Chevron(mid, boxY + S(8), S(7), 2, stroke, scrollable ? (upHot ? White(1.0f) : idle) : off);
        Chevron(mid, boxB - S(8), S(7), 3, stroke, scrollable ? (downHot ? White(1.0f) : idle) : off);
        RoundedRect(sbX, trackTop, sbW, trackLen, sbW * 0.5f, Dark(36, 36, 40, 1.0f));
        const float thumbLen = scrollable ? std::fmax(S(36), trackLen * boxH / listH) : trackLen;
        const float thumbY = trackTop + (scrollable ? (trackLen - thumbLen) * (g_panel.scroll / maxScroll) : 0.0f);
        const bool thumbHot = scrollable && in.Inside(sbX - S(8), thumbY, sbW + S(16), thumbLen);
        if (in.pressed && scrollable) {
            if (upHot)
                g_panel.scrollTarget -= rowH * 3;
            else if (downHot)
                g_panel.scrollTarget += rowH * 3;
            else if (thumbHot) {
                g_panel.scrollDrag = true;
                g_panel.scrollGrab = in.my - thumbY;
            } else if (in.Inside(sbX - S(8), trackTop, sbW + S(16), trackLen)) {
                g_panel.scrollTarget += (in.my < thumbY ? -1.0f : 1.0f) * boxH * 0.9f;
            }
        }
        if (g_panel.scrollDrag) {
            if (!in.down || !scrollable) {
                g_panel.scrollDrag = false;
            } else {
                const float t = Clamp((in.my - g_panel.scrollGrab - trackTop) / std::fmax(1.0f, trackLen - thumbLen), 0.0f, 1.0f);
                g_panel.scrollTarget = g_panel.scroll = t * maxScroll;
            }
        }
        RoundedRect(sbX, thumbY, sbW, thumbLen, sbW * 0.5f,
                    !scrollable ? Dark(60, 60, 66, 1.0f) : (thumbHot || g_panel.scrollDrag ? Rgba(214, 214, 220, 1.0f) : Rgba(150, 150, 156, 1.0f)));
        g_panel.scrollTarget = Clamp(g_panel.scrollTarget, 0.0f, maxScroll);
    }

    // ---- Under the box: what's going on (the tab's live readout; a message, while there is one) ----
    {
        char readout[256];
        const camera::Telemetry& t = camera::LastTelemetry();
        if (setupsPage) {
            const char* status = setups::Status();
            if (!OnTrack() && !setups::Busy())
                snprintf(readout, sizeof readout, "SETUPS LOAD AND SAVE ON A TRACK: THE GAME'S CONSOLE ISN'T THERE IN ITS MENUS");
            else
                snprintf(readout, sizeof readout, "%s", status[0] ? status
                         : "LOAD PUTS A SETUP ON YOUR BIKE   \xB7   SAVE WRITES THE ONE YOU'RE RIDING WITH");
        } else if (g_panel.notes) {
            snprintf(readout, sizeof readout, "PATCH NOTES   \xB7   ARROW KEYS OR CLICK A VERSION   \xB7   CLICK A TAB TO GO BACK TO THE SETTINGS");
        } else if (searching) {
            snprintf(readout, sizeof readout, "%d SETTING%s FOUND   \xB7   ESC CLEARS THE SEARCH", rowsShown, rowsShown == 1 ? "" : "S");
        } else if (g_panel.tab == kTabGraphics) {
            const char* tires = postfx::TireStatusText();
            snprintf(readout, sizeof readout, "%s   \xB7   %s", postfx::StatusText(), tires[0] ? tires : texfilter::StatusText());
        } else if (g_panel.tab == kTabKeybinds) {
            snprintf(readout, sizeof readout, "CLICK A KEY, THEN PRESS THE NEW ONE   \xB7   ESC CANCELS   \xB7   SAVE TO KEEP THEM");
        } else if (g_panel.tab == kTabWeather) {
            if (!cfg.shaders)
                snprintf(readout, sizeof readout, "WEATHER NEEDS THE SHADERS ON (GRAPHICS TAB)");
            else if (cfg.weather == kWeatherNone)
                snprintf(readout, sizeof readout, "NO WEATHER   \xB7   CHOOSE RAIN, SNOW OR AUTUMN");
            else if (cfg.weather == kWeatherRain)
                snprintf(readout, sizeof readout, cfg.lightning > 0.0
                             ? "RAIN ON   \xB7   RAINFALL %.0f%%   \xB7   WETNESS %.0f%%   \xB7   LIGHTNING %.0f%%"
                             : "RAIN ON   \xB7   RAINFALL %.0f%%   \xB7   WETNESS %.0f%%   \xB7   PUDDLES %.0f%%",
                         cfg.rainfall * 100.0, cfg.wetness * 100.0,
                         cfg.lightning > 0.0 ? cfg.lightning * 100.0 : cfg.puddles * 100.0);
            else if (cfg.weather == kWeatherAutumn)
                snprintf(readout, sizeof readout, "AUTUMN ON   \xB7   LEAVES %.0f%%   \xB7   LEAF FALL %.0f%%", cfg.leafAmount * 100.0,
                         cfg.leafFall * 100.0);
            else
                snprintf(readout, sizeof readout, "SNOW ON   \xB7   SNOWFALL %.0f%%   \xB7   WIND %.0f%%", cfg.snowfall * 100.0,
                         cfg.snowWind * 100.0);
        } else if (g_panel.tab == kTabSounds) {
            snprintf(readout, sizeof readout, "ENGINE SOUNDS ARE HEARD FROM THE NEXT TIME THE GAME STARTS   \xB7   "
                     "THE BRAKE AND WIND SOUNDS RIGHT AWAY");
        } else if (skinsPage) {
            const char* status = setups::Status();
            const std::string& bike = skins::Bike();
            if (!OnTrack() && !setups::Busy())
                snprintf(readout, sizeof readout, "SKINS GO ON ON A TRACK: THE GAME'S CONSOLE ISN'T THERE IN ITS MENUS");
            else if (status[0] && (setups::Busy() || strstr(status, "PUT ON") || strstr(status, "PUTTING") || strstr(status, "FOR ")))
                snprintf(readout, sizeof readout, "%s", status);
            else if (skinKind == skins::kBike && !bike.empty())
                snprintf(readout, sizeof readout, "SKINS FOR YOUR %s   \xB7   PUT ONE ON: IT SHOWS ONCE YOU REJOIN", UpperText(bike).c_str());
            else
                snprintf(readout, sizeof readout, "PUT ONE ON: IT SHOWS ONCE YOU REJOIN");
        } else if (g_panel.tab == kTabExperimental) {
            snprintf(readout, sizeof readout, "%s", cfg.shaders ? "STILL BEING WORKED ON   \xB7   OFF COSTS NOTHING"
                                                                : "THESE NEED THE SHADERS ON (GRAPHICS TAB)");
        } else if (g_panel.tab == kTabOther) {
            snprintf(readout, sizeof readout, "DRAG THE MENU'S TOP EDGE TO MOVE IT, ITS BOTTOM RIGHT CORNER TO RESIZE IT");
        } else if (g_panel.tab == kTabGameplay) {
            // (The HUD's state, and the controller's for looking around.)
            const char* status = GameOverlayStatusText();
            snprintf(readout, sizeof readout, "%s   \xB7   %s", status[0] ? status : "ESC SHOWS A HIDDEN PIT BOARD OR SPEEDOMETER, THE MOUSE A HIDDEN CURSOR",
                     cfg.controllerLook ? gamepad::StatusText() : "CONTROLLER LOOK OFF");
        } else if (g_panel.tab == kTabReplay) {
            // (Replays are looked for only while something would change them.)
            snprintf(readout, sizeof readout, "%s", cfg.replayCameras || cfg.replayThirdLock || cfg.enabled
                                                        ? replay::StatusText() : "REPLAYS USE THE GAME'S OWN CAMERA");
        } else if (!cfg.enabled) {
            snprintf(readout, sizeof readout, "FIRST PERSON MOD IS OFF");
        } else if (g_panel.tab == kTabFirstPerson) {
            char view[96];
            if (cfg.customCamera && !t.bikeTracked)
                snprintf(view, sizeof view, "%s - RIDE A FEW METRES", bike::StatusText());
            else
                snprintf(view, sizeof view, "%s   PITCH %+.0f\xB0   LEAN %.0f\xB0",
                         t.customActive ? "CUSTOM CAM" : (t.bikeTracked ? "BIKE FOUND" : "GAME CAM"),
                         t.pitchExcessDeg, std::fabs(t.rawRollDeg));
            snprintf(readout, sizeof readout, "%s   \xB7   %s   LOOK %+.0f\xB0   %s   \xB7   LAG %.1f\xB0   %.1f G   NECK %+.0f MM",
                     view, t.airborne > 0.5 ? "AIR" : "GROUND", t.lookYawDeg,
                     cfg.controllerLook ? gamepad::StatusText() : "LOOK OFF", t.lagDeg, 1.0 + t.verticalAccelG,
                     t.neckOffset * 1000.0);
        } else {
            snprintf(readout, sizeof readout, "%s", replay::StatusText());
        }
        const float ry = boxB + std::round((S(46) - LineHeight(kFontSmall)) * 0.5f);
        if (g_panel.listening >= 0) {
            char label[64], hint[160];
            Upper(kRows[g_panel.listening].label, label, sizeof label);
            if (kRows[g_panel.listening].kind == RowKind::Pad)
                snprintf(hint, sizeof hint, "PRESS A BUTTON OR PUSH A STICK FOR %s   \xB7   BACKSPACE CLEARS   \xB7   ESC CANCELS", label);
            else
                snprintf(hint, sizeof hint, "PRESS THE NEW KEY FOR %s   \xB7   ESC CANCELS", label);
            Text(kFontSmall, boxX, ry, hint, White(1.0f), S(1));
        } else if (now < g_panel.statusUntil) {
            Text(kFontSmall, boxX, ry, g_panel.status, White(1.0f), S(1));
        } else if (const char* logs = logexport::Status(now); logs[0]) {
            Text(kFontSmall, boxX, ry, logs, White(1.0f), S(1));
        } else {
            Text(kFontSmall, boxX, ry, readout, kInfo, S(1));
        }
    }

    // ---- Buttons: CLOSE (under the tabs), the codes (under the box), DEFAULTS and SAVE (right) ----
    const auto Button = [&](int buttonItem, float bx, float bw, const char* label, bool primary, const char* help) {
        const float by = buttonsY;
        const bool hot = in.Inside(bx, by, bw, buttonH);
        OfferHelp(help, by, by + buttonH, bx, bw, hot, g_panel.selected == buttonItem);
        if (hot && in.pressed) {
            g_panel.pressedItem = buttonItem;
            g_panel.selected = buttonItem;
        }
        const bool clicked = (hot && in.released && g_panel.pressedItem == buttonItem) ||
                             (g_panel.selected == buttonItem && in.activate);
        const bool focused = hot || g_panel.selected == buttonItem;
        const bool held = hot && in.down && g_panel.pressedItem == buttonItem;
        // (Its fill rounded to fit inside the border: drawn square, its corners showed past the border's
        // curve - every button's corners looked cut off.)
        const float r = std::floor(std::fmax(S(4), 2.0f)), b = std::fmax(1.0f, S(2)), ri = std::fmax(r - b, 1.0f);
        if (primary) {
            RoundedRect(bx, by, bw, buttonH, r, focused ? Accent(255, 96, 100, 1.0f) : Accent(232, 52, 58, 1.0f));
            GradientRounded(bx + b, by + b, bw - 2 * b, buttonH - 2 * b, ri,
                            held ? kAccent : (focused ? Accent(236, 38, 44, 1.0f) : Accent(214, 22, 30, 1.0f)),
                            held ? kAccentDeep : Accent(140, 8, 14, 1.0f));
        } else {
            RoundedRect(bx, by, bw, buttonH, r, focused ? Rgba(176, 176, 182, 1.0f) : Rgba(88, 88, 94, 1.0f));
            GradientRounded(bx + b, by + b, bw - 2 * b, buttonH - 2 * b, ri,
                            held ? Dark(30, 30, 33, 1.0f) : (focused ? Dark(54, 54, 58, 1.0f) : Dark(42, 42, 46, 1.0f)),
                            Dark(18, 18, 20, 1.0f));
        }
        const float labelW = TextWidth(kFontButton, label, 0);
        Text(kFontButton, std::round(bx + (bw - labelW) * 0.5f), by + std::round((buttonH - LineHeight(kFontButton)) * 0.5f), label,
             White(1.0f), 0);
        return clicked;
    };

    // The row under the box, laid out together: COPY PRESET and PASTE PRESET from the left, SAVE,
    // DEFAULTS and (while something is changed) CANCEL from the right. Each at its usual width if they
    // all fit; else all narrowed alike toward just their labels' (CANCEL, at a fixed place, lay over
    // PASTE on a narrow menu).
    const float gap = S(16), codeGap = S(12);
    const auto Fit = [&](const char* label) { return std::round(TextWidth(kFontButton, label, 0) + S(28)); };
    const float codeFit = std::fmax(Fit("COPY PRESET"), Fit("PASTE PRESET"));
    const float bigFit = std::fmax(Fit("DEFAULTS"), Fit("SAVED")), cancelFit = Fit("CANCEL");
    const float codePref = std::fmax(S(170), codeFit + S(12)), bigPref = std::fmax(S(210), bigFit), cancelPref = std::fmax(S(150), cancelFit);
    const bool showCancel = g_panel.dirty;
    const float fixedGaps = codeGap + gap + gap + (showCancel ? gap : 0.0f);
    const float prefTotal = 2 * codePref + 2 * bigPref + (showCancel ? cancelPref : 0.0f) + fixedGaps;
    const float minTotal = 2 * codeFit + 2 * bigFit + (showCancel ? cancelFit : 0.0f) + fixedGaps;
    const float avail = boxR - boxX;
    const float k = prefTotal <= avail ? 1.0f : Clamp((avail - minTotal) / std::fmax(prefTotal - minTotal, 1.0f), 0.0f, 1.0f);
    const auto Width = [&](float fit, float pref) { return std::round(fit + (pref - fit) * k); };
    const float codeW = Width(codeFit, codePref), bigW = Width(bigFit, bigPref), cancelW = Width(cancelFit, cancelPref);
    if (Button(saveItem, boxR - bigW, bigW, g_panel.dirty ? "SAVE" : "SAVED", g_panel.dirty,
               "Writes your settings and keybinds to MXS_REMASTERED.ini so they load next time.")) {
        if (SaveConfig()) {
            g_panel.dirty = false;
            SetStatus("SAVED TO MXS_REMASTERED.INI", now);
        } else {
            SetStatus("COULD NOT WRITE MXS_REMASTERED.INI", now);
        }
    }
    if (Button(defaultsItem, boxR - 2 * bigW - gap, bigW, "DEFAULTS", false,
               "Puts every first person, replay, graphics and other setting of this preset back to its "
               "default (not the keybinds). It asks first; press SAVE afterwards to keep it, CANCEL to undo it.")) {
        g_panel.askDefaults = true;
        g_panel.askChoice = 0;  // (CANCEL highlighted: Enter by mistake changes nothing)
    }
    // CANCEL: only while something is changed - every change since the last SAVE undone.
    if (showCancel) {
        if (Button(cancelItem, boxR - 2 * bigW - 2 * gap - cancelW, cancelW, "CANCEL", false,
                   "Undoes every change since you last pressed SAVE: all your settings, presets and keybinds go "
                   "back to what's in MXS_REMASTERED.ini.")) {
            ReloadConfig();
            camera::Reset();
            g_panel.dirty = false;
            SetStatus("CHANGES CANCELLED - BACK TO YOUR SAVED SETTINGS", now);
            Log("panel: unsaved changes cancelled (settings read again from the ini)");
        }
    }
    if (Button(closeItem, sideX, sideW, "CLOSE", false, "Closes the menu. Unsaved changes stay until you quit the game."))
        g_panel.closeRequest = true;

    // Preset codes: COPY PRESET (always there: it asks which code - first person or graphics) and
    // PASTE PRESET. (COPY CODE was there only on the first person and graphics tabs, copying that tab's:
    // confusing.)
    {
        const float cwBtn = codeW;
        if (Button(copyCodeItem, boxX, cwBtn, "COPY PRESET", false,
                   "Copies your first person camera or graphics settings (this preset's, you choose which) as a code, "
                   "one line of text to share: paste it in Discord or anywhere. Whoever loads it with PASTE PRESET gets "
                   "those settings and keeps the rest of theirs.")) {
            g_panel.askCopy = true;
            // (Highlighted to start with: this tab's code, else first person.)
            g_panel.askChoice = CodeOfTab(g_panel.tab) == 1 ? 2 : 1;
        }
        const float pasteX = boxX + cwBtn + codeGap;
        if (Button(pasteCodeItem, pasteX, cwBtn, "PASTE PRESET", false,
                   "Copy someone's code first (from Discord or anywhere: the whole message is fine), then press "
                   "this to load it into the preset in use. A first person code sets the first person settings, a "
                   "graphics code the graphics: everything else stays yours, the preset's name too. Press SAVE to keep "
                   "it: quit without saving and the preset is as you last saved it.")) {
            const PresetCodeResult r = LoadPresetCode(ClipboardText().c_str());
            char text[128];
            switch (r.status) {
            case PresetCodeResult::NotFound:
                SetStatus("NO CODE ON THE CLIPBOARD - COPY ONE FIRST (IT STARTS WITH MXS-REMASTERED-)", now);
                break;
            case PresetCodeResult::Damaged:
                SetStatus("THAT CODE IS INCOMPLETE OR MISTYPED - COPY ALL OF IT", now);
                break;
            case PresetCodeResult::Newer:
                SetStatus("THAT CODE IS FROM A NEWER MXS REMASTERED - UPDATE TO LOAD IT", now);
                break;
            case PresetCodeResult::Loaded:
                camera::Reset();
                g_panel.dirty = true;
                snprintf(text, sizeof text, "%s CODE LOADED INTO PRESET %s%s - SAVE TO KEEP IT",
                         TabOfCode(r.tab) >= 0 ? kTabs[TabOfCode(r.tab)] : "",
                         PresetLabel(ActivePreset()).c_str(), r.unknown ? " (SOME NEWER SETTINGS LEFT OUT)" : "");
                SetStatus(text, now);
                break;
            }
        }
    }

    if (in.released || !in.down) {
        g_panel.dragging = -1;
        if (in.released)
            g_panel.pressedItem = -1;
    }

    // ---- Help box: beside the panel, level with its row; on a screen too narrow for that, just
    // under (or over) the row ----
    const HelpSpot& help = g_panel.helpForMouse ? hoveredHelp : selectedHelp;
    if (help.text) {
        const float padX = S(16), padY = S(12), lineH = LineHeight(kFontBody), margin = S(8);
        const bool beside = px + panelW + S(14) + S(340) <= screenWidth - margin;
        const float boxWidth = beside ? S(340) : std::fmax(help.width, S(300));
        char lines[kMaxWrapLines][kWrapLineSize];
        const int count = WrapText(kFontBody, help.text, boxWidth - 2 * padX, lines);
        const float boxHeight = 2 * padY + count * lineH;
        float bx, by;
        if (beside) {
            bx = px + panelW + S(14);
            by = std::fmax(S(16), std::fmin(help.top, screenHeight - boxHeight - S(16)));
        } else {
            bx = std::fmax(margin, std::fmin(help.left, screenWidth - boxWidth - margin));
            by = help.bottom + S(6);
            if (by + boxHeight > screenHeight - margin)
                by = std::fmax(margin, help.top - boxHeight - S(6));
        }
        PanelFill(bx, by, boxWidth, boxHeight, S(6));
        for (int i = 0; i < count; ++i)
            Text(kFontBody, bx + padX, by + padY + i * lineH, lines[i], kLabel, 0);
    }

    // Our own cursor (the system one is hidden over the game window while the panel is open).
    if (in.inside) {
        const size_t cursorBegin = g_batch.size();
        g_menuCursor = cursorBegin;
        Disc(in.mx, in.my, S(6) + 1.5f, Dark(0, 0, 0, 0.55f));
        Disc(in.mx, in.my, S(5), White(1.0f));
        g_keepRanges.push_back({ cursorBegin, g_batch.size() });
    }
}

// The fade (Config::fadeMenu): toward nearly see-through while a GRAPHICS slider is being dragged
// or stepped, back when it's let go; quick out, a little slower back in.
void UpdateFade(double now)
{
    const Config& cfg = GetConfig();
    const double dt = g_panel.lastFrame > 0 ? Clamp(now - g_panel.lastFrame, 0.0, 0.1) : 0.0;
    g_panel.lastFrame = now;
    // For automated tests: as if the GRAPHICS tab's first slider were being stepped.
    static const bool testFade = GetEnvironmentVariableA("MXCAM_TEST_MENU_FADE", nullptr, 0) > 0;
    if (testFade) {
        for (int i = 0; i < kRowCount; ++i)
            if (kRows[i].tab == kTabGraphics && kRows[i].kind == RowKind::Slider) {
                g_panel.adjustRow = i;
                g_panel.adjustedAt = now;
                break;
            }
    }
    const int row = g_panel.adjustRow;
    const bool graphicsSlider = row >= 0 && row < kRowCount && RowShown(row) && kRows[row].kind == RowKind::Slider &&
                                (kRows[row].tab == kTabGraphics || kRows[row].tab == kTabWeather);
    const bool adjusting = cfg.fadeMenu && graphicsSlider &&
                           (g_panel.dragging == row || (g_panel.adjustedAt >= 0 && now - g_panel.adjustedAt < kAdjustHold));
    const float target = adjusting ? kFadedOpacity : 1.0f;
    const double tau = target < g_panel.opacity ? 0.08 : 0.2;
    g_panel.opacity = target + (g_panel.opacity - target) * static_cast<float>(std::exp(-dt / tau));
    if (std::fabs(g_panel.opacity - target) < 0.002f)
        g_panel.opacity = target;
    if (!adjusting && g_panel.opacity >= 1.0f && g_panel.dragging != row)
        g_panel.adjustRow = -1;
}

// Everything drawn this frame but the kept parts, at the fade's opacity.
void ApplyFade()
{
    const float opacity = g_panel.opacity;
    if (opacity >= 1.0f)
        return;
    size_t next = 0;  // the kept ranges are in batch order
    for (size_t v = 0; v < g_batch.size(); ++v) {
        while (next < g_keepRanges.size() && v >= g_keepRanges[next].end)
            ++next;
        if (next < g_keepRanges.size() && v >= g_keepRanges[next].begin)
            continue;
        uint32_t& color = g_batch[v].color;
        const uint32_t alpha = static_cast<uint32_t>((color >> 24) * opacity + 0.5f);
        color = (color & 0x00FFFFFFu) | (alpha << 24);
    }
}

void DrawBatch(int width, int height)
{
    if (g_batch.empty())
        return;
    // The menu's opacity: the game's picture under it copied first, the menu drawn solid, then that
    // picture laid back over it at what's left (1 - opacity). So the whole menu fades as one: faded
    // layer by layer, what's under its fills (the red of its edges) showed through them.
    const float opacity = static_cast<float>(Clamp(EditConfig().menuOpacity, 0.2, 1.0));
    const bool seeThrough = opacity < 0.999f && g_gl.CopyTexSubImage2D && g_menuEnd > g_menuBegin && g_menuEnd <= g_batch.size();
    const size_t backdropAt = g_batch.size();
    if (seeThrough) {
        const uint32_t c = White(1.0f - opacity);
        const float w = static_cast<float>(width), h = static_cast<float>(height);
        // (The copy's rows run bottom up.)
        const Vertex quad[6] = { { 0, 0, 0, 1, c }, { w, 0, 1, 1, c }, { w, h, 1, 0, c },
                                 { 0, 0, 0, 1, c }, { w, h, 1, 0, c }, { 0, h, 0, 0, c } };
        g_batch.insert(g_batch.end(), quad, quad + 6);
    }
    if (g_gl.BindFramebuffer)
        g_gl.BindFramebuffer(kDrawFramebuffer, 0);
    g_gl.Viewport(0, 0, width, height);
    g_gl.Disable(GL_DEPTH_TEST);
    g_gl.Disable(GL_CULL_FACE);
    g_gl.Disable(GL_SCISSOR_TEST);
    g_gl.Disable(GL_STENCIL_TEST);
    if (g_gl.BindFramebuffer)
        g_gl.Disable(kFramebufferSrgb);
    g_gl.Enable(GL_BLEND);
    g_gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    g_gl.BlendEquation(kFuncAdd);
    g_gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    g_gl.UseProgram(g_gpu.program);
    g_gl.Uniform2f(g_gpu.screenUniform, static_cast<GLfloat>(width), static_cast<GLfloat>(height));
    g_gl.Uniform1i(g_gpu.atlasUniform, 0);
    g_gl.BindTexture(GL_TEXTURE_2D, g_gpu.texture);  // unit 0 (made active by SaveState)
    if (g_gl.BindSampler)
        g_gl.BindSampler(0, 0);
    // The big fonts' texture on unit 1, the game's there put back after - only with some of them in the
    // batch: otherwise u_big reads the atlas (unit 0) and unit 1 isn't touched.
    const bool big = g_bigUsed && g_gpu.bigTexture && g_gpu.bigUniform >= 0;
    g_bigUsed = false;
    GLint unit1Texture = 0, unit1Sampler = 0;
    if (g_gpu.bigUniform >= 0)
        g_gl.Uniform1i(g_gpu.bigUniform, big ? 1 : 0);
    if (big) {
        g_gl.ActiveTexture(kTexture1);
        g_gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &unit1Texture);
        g_gl.BindTexture(GL_TEXTURE_2D, g_gpu.bigTexture);
        if (g_gl.BindSampler) {
            g_gl.GetIntegerv(kSamplerBinding, &unit1Sampler);
            g_gl.BindSampler(1, 0);
        }
        g_gl.ActiveTexture(kTexture0);
    }
    const auto PutBackUnit1 = [&] {
        if (!big)
            return;
        g_gl.ActiveTexture(kTexture1);
        g_gl.BindTexture(GL_TEXTURE_2D, static_cast<GLuint>(unit1Texture));
        if (g_gl.BindSampler)
            g_gl.BindSampler(1, static_cast<GLuint>(unit1Sampler));
        g_gl.ActiveTexture(kTexture0);
    };

    g_gl.BindVertexArray(g_gpu.vao);
    g_gl.BindBuffer(kArrayBuffer, g_gpu.vbo);
    g_gl.BufferData(kArrayBuffer, static_cast<ptrdiff_t>(g_batch.size() * sizeof(Vertex)), g_batch.data(), kStreamDraw);
    // In order: what's outside the clip ranges as it is, each clip range inside its rectangle.
    const auto Draw = [](size_t from, size_t to) {
        if (to > from)
            g_gl.DrawArrays(GL_TRIANGLES, static_cast<GLint>(from), static_cast<GLsizei>(to - from));
    };
    const auto DrawRange = [&](size_t from, size_t to) {
        size_t at = from;
        for (const ClipRange& clip : g_clips) {
            const size_t begin = std::max(clip.begin, from), end = std::min(clip.end, to);
            if (end <= begin)
                continue;
            Draw(at, begin);
            g_gl.Enable(GL_SCISSOR_TEST);
            const int x0 = static_cast<int>(std::floor(clip.x)), x1 = static_cast<int>(std::ceil(clip.x + clip.w));
            const int y0 = static_cast<int>(std::floor(clip.y)), y1 = static_cast<int>(std::ceil(clip.y + clip.h));
            g_gl.Scissor(x0, height - y1, x1 - x0 > 0 ? x1 - x0 : 0, y1 - y0 > 0 ? y1 - y0 : 0);
            Draw(begin, end);
            g_gl.Disable(GL_SCISSOR_TEST);
            at = end;
        }
        Draw(at, to);
    };
    if (!seeThrough) {
        DrawRange(0, g_batch.size());
    } else {
        DrawRange(0, g_menuBegin);
        // The picture under the menu (the game's, and the vignette's), copied.
        if (!g_gpu.backdrop)
            g_gl.GenTextures(1, &g_gpu.backdrop);
        g_gl.BindTexture(GL_TEXTURE_2D, g_gpu.backdrop);
        if (g_gpu.backdropW != width || g_gpu.backdropH != height) {
            g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, kClampToEdge);
            g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, kClampToEdge);
            g_gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            g_gpu.backdropW = width;
            g_gpu.backdropH = height;
        }
        GLint readFramebuffer = 0;
        if (g_gl.BindFramebuffer) {
            g_gl.GetIntegerv(kReadFramebufferBinding, &readFramebuffer);
            g_gl.BindFramebuffer(kReadFramebuffer, 0);
        }
        g_gl.CopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, width, height);
        if (g_gl.BindFramebuffer)
            g_gl.BindFramebuffer(kReadFramebuffer, static_cast<GLuint>(readFramebuffer));
        g_gl.BindTexture(GL_TEXTURE_2D, g_gpu.texture);
        DrawRange(g_menuBegin, g_menuEnd);
        // That picture back over it, at what's left of the opacity.
        g_gl.BindTexture(GL_TEXTURE_2D, g_gpu.backdrop);
        Draw(backdropAt, backdropAt + 6);
        g_gl.BindTexture(GL_TEXTURE_2D, g_gpu.texture);
        DrawRange(g_menuEnd, backdropAt);
        g_batch.resize(backdropAt);
    }
    PutBackUnit1();
    g_menuBegin = g_menuEnd = 0;
}

// ===========================================================================
// The startup hint: every time the game starts, which key opens this menu (players kept asking).
// A card in the middle of the screen with the screen's edges darkened round it (a vignette), shown
// kHintHold seconds from the first frame - or until a click, or the menu opening - then gone: both
// fade out (kHintLeave). The key is the menu key as it is
// now, so a rebind shows on it at once.
// ===========================================================================
constexpr double kHintHold  = 5.0;
constexpr double kHintLeave = 0.8;   // s the card and its vignette take to fade out
double g_hintStart   = -1;
double g_hintLeaveAt = -1;           // when it began to go (-1: not yet)
bool   g_hintDone    = false;

float smoothstep01(float t)
{
    t = Clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// How far the hint has gone (0: still up .. 1: gone).
float HintLeaving(double now)
{
    return g_hintLeaveAt < 0 ? 0.0f : static_cast<float>(Clamp((now - g_hintLeaveAt) / kHintLeave, 0.0, 1.0));
}

// The hint's vignette: the screen's edges darkened, most in the corners (a fine ring of quads round the
// middle, each corner its own shade). It fades in with the card, and out as the hint goes.
void HintVignette(int width, int height, double now)
{
    const float leave = HintLeaving(now);
    if (leave >= 1.0f)
        return;
    const float in = static_cast<float>(Clamp((now - g_hintStart) / 0.5, 0.0, 1.0));
    const float out = 1.0f - smoothstep01(leave);
    const float cx = width * 0.5f, cy = height * 0.5f, reach = std::sqrt(cx * cx + cy * cy);
    constexpr int kAround = 96, kOut = 24;
    const auto Dark = [&](int k) {
        float v = smoothstep01((static_cast<float>(k) / kOut - 0.3f) / 0.75f);
        return Rgba(0, 0, 0, v * v * 0.78f * in * out);  // (the screen around the card: always black)
    };
    const auto At = [&](int i, int k, float& x, float& y) {
        const float a = 6.2831853f * static_cast<float>(i) / kAround, r = reach * static_cast<float>(k) / kOut;
        x = cx + std::cos(a) * r;
        y = cy + std::sin(a) * r;
    };
    const float u = 4.0f / kAtlasSize;
    for (int k = 0; k < kOut; ++k) {
        const uint32_t inner = Dark(k), outer = Dark(k + 1);
        if (((inner | outer) >> 24) == 0)
            continue;  // (nothing darkened this near the middle)
        for (int i = 0; i < kAround; ++i) {
            float x0, y0, x1, y1, x2, y2, x3, y3;
            At(i, k, x0, y0);
            At(i + 1, k, x1, y1);
            At(i + 1, k + 1, x2, y2);
            At(i, k + 1, x3, y3);
            const Vertex a{ x0, y0, u, u, inner }, b{ x1, y1, u, u, inner }, c{ x2, y2, u, u, outer }, d{ x3, y3, u, u, outer };
            g_batch.insert(g_batch.end(), { a, b, c, a, c, d });
        }
    }
}

uint32_t Faded(uint32_t color, float a)
{
    const uint32_t alpha = static_cast<uint32_t>((color >> 24) * Clamp(a, 0.0f, 1.0f) + 0.5f);
    return (color & 0x00FFFFFFu) | (alpha << 24);
}

// A card in the middle of the screen: the logo (the light sweeping across it once, as in the menu),
// a thin red line fading out to both sides, and "Press [key] to open the menu" with the key drawn as a
// key cap. Near-black, a little lighter at the top, a faint red glow rising from its bottom, a thin
// red outline and a soft shadow round it. It rises a little into place as it fades in.
// The startup card's link to the patch notes ("v1.4 - View patch notes"), where it was drawn (screen
// pixels; w 0: none), and whether the mouse is on it.
struct { float x = 0, y = 0, w = 0, h = 0; bool hot = false; } g_hintLink;
bool g_openNotes = false;  // the link clicked: the menu opens on the notes

void BuildStartupHint(int width, int height, double now)
{
    const float s = g_atlasScale;
    const auto S = [s](float v) { return std::round(v * s); };
    const double t = now - g_hintStart;
    const float in = static_cast<float>(Clamp(t / 0.4, 0.0, 1.0));
    const float ease = 1.0f - (1.0f - in) * (1.0f - in) * (1.0f - in);
    const float a = std::fmax(0.0f, 1.0f - HintLeaving(now) * 2.5f) * ease;  // (going: the card fades first)
    if (a <= 0.0f)
        return;
    const char* before = "Press";
    const char* after = "to open the menu";
    const char* key = KeyName(GetConfig().menuKey);
    // What's in it, and how big.
    const float logoW = g_logo.valid ? g_logo.w : TextWidth(kFontTitle, "MXS Remastered", S(1));
    const float logoH = g_logo.valid ? g_logo.h : LineHeight(kFontTitle);
    const float textH = LineHeight(kFontLabel), keyTextH = LineHeight(kFontValue);
    const float keyH = std::round(std::fmax(textH, keyTextH) + S(12));
    const float keyW = std::round(TextWidth(kFontValue, key, S(1)) + S(24));
    const float gap = S(10);
    const float beforeW = TextWidth(kFontLabel, before, 0), afterW = TextWidth(kFontLabel, after, 0);
    const float lineW = beforeW + gap + keyW + gap + afterW;
    const float padX = S(40), padTop = S(28), padBottom = S(26), divGap = S(18);
    // Under it: the newest version's patch notes, a link.
    ReadNotes();
    char link[64] = "";
    if (!g_notesNewest.empty())
        snprintf(link, sizeof link, "%s - View patch notes", g_notesNewest.c_str());
    const float linkH = link[0] ? LineHeight(kFontLabel) : 0.0f, linkGap = link[0] ? S(16) : 0.0f;
    const float linkW = link[0] ? TextWidth(kFontLabel, link, 0) : 0.0f;
    const float w = std::round(std::fmax(std::fmax(logoW, lineW), linkW) + padX * 2);
    const float h = std::round(padTop + logoH + divGap + 1 + divGap + keyH + linkGap + linkH + padBottom);
    const float rise = std::round((1.0f - ease) * S(16));
    const float x = std::round((width - w) * 0.5f), y = std::round((height - h) * 0.5f) + rise, r = S(16);
    // Its shadow: soft, a little below it.
    for (int i = 5; i >= 1; --i) {
        const float e = S(3.0f * i);
        RoundedRect(x - e, y - e + S(8), w + 2 * e, h + 2 * e, r + e, Dark(0, 0, 0, 0.09f * a));
    }
    // The card: its outline, its body, darker toward the bottom with a faint red glow rising there, and a
    // thin light along its top edge.
    RoundedRect(x - 1, y - 1, w + 2, h + 2, r + 1, Faded(Accent(210, 24, 32, 0.9f), a));
    RoundedRect(x, y, w, h, r, Faded(Dark(26, 26, 30, 0.98f), a));
    GlowRounded(x, y, w, h, r, GlowSpec{ x + w * 0.5f, y + h * 1.25f, w * 0.95f, h * 1.15f, 0, 0, 0, 0.55f * a });
    GlowRounded(x, y, w, h, r, GlowSpec{ x + w * 0.5f, y + h + S(6), w * 0.5f, h * 0.75f, AccentC(200, 16, 24, 0), AccentC(200, 16, 24, 1), AccentC(200, 16, 24, 2), 0.24f * a });
    Rect(x + r, y + 1, w - 2 * r, 1, White(0.08f * a));
    // The logo.
    const float lx = std::round(x + (w - logoW) * 0.5f), ly = y + padTop;
    if (g_logo.valid) {
        DrawLogo(lx, ly, a);
        if (a > 0.99f)
            LogoSweep(lx, ly, t < 3.0 ? t : t - 2.5);  // (the menu's own sweep, twice while it's up: at 0.8 s and 3.3 s)
    } else {
        Text(kFontTitle, lx, ly, "MXS Remastered", Faded(kAccentHot, a), S(1));
    }
    // The red line under it, fading out to both sides.
    const float dy = ly + logoH + divGap, dx = x + padX, dw = w - 2 * padX;
    GradientH(dx, dy, std::round(dw * 0.5f), 1, Accent(210, 24, 32, 0.0f), Accent(230, 40, 48, 0.85f * a));
    GradientH(dx + std::round(dw * 0.5f), dy, dw - std::round(dw * 0.5f), 1, Accent(230, 40, 48, 0.85f * a), Accent(210, 24, 32, 0.0f));
    // "Press [key] to open the menu", the key a key cap.
    const float rowY = dy + 1 + divGap;
    float px = std::round(x + (w - lineW) * 0.5f);
    const float ty = rowY + std::round((keyH - textH) * 0.5f);
    Text(kFontLabel, px, ty, before, Faded(kLabel, a), 0);
    px += beforeW + gap;
    RoundedRect(px, rowY + S(3), keyW, keyH, S(7), Dark(0, 0, 0, 0.55f * a));  // (its depth: the side below it)
    RoundedRect(px, rowY, keyW, keyH, S(7), Faded(Rgba(150, 150, 158, 0.9f), a));
    RoundedRect(px + 1, rowY + 1, keyW - 2, keyH - 2, S(7) - 1, Faded(Dark(44, 44, 50, 1.0f), a));
    GradientV(px + S(4), rowY + 1, keyW - S(8), std::round(keyH * 0.45f), White(0.07f * a), White(0.0f));
    Text(kFontValue, px + std::round((keyW - TextWidth(kFontValue, key, S(1))) * 0.5f),
         rowY + std::round((keyH - keyTextH) * 0.5f), key, White(a), S(1));
    px += keyW + gap;
    Text(kFontLabel, px, ty, after, Faded(kLabel, a), 0);
    // The link: brighter, underlined, under the mouse.
    g_hintLink.w = 0;
    if (link[0]) {
        const float lx2 = std::round(x + (w - linkW) * 0.5f), ly2 = rowY + keyH + linkGap;
        const uint32_t colour = g_hintLink.hot ? Accent(255, 90, 96, 1.0f) : kAccentHot;
        Text(kFontLabel, lx2, ly2, link, Faded(colour, a), 0);
        if (g_hintLink.hot)
            Rect(lx2, ly2 + linkH + S(1), linkW, std::fmax(1.0f, S(1)), Faded(colour, a));
        g_hintLink.x = lx2 - S(6);
        g_hintLink.y = ly2 - S(4);
        g_hintLink.w = linkW + S(12);
        g_hintLink.h = linkH + S(8);
    }
}

// Draws the startup hint over this frame (the menu closed), while it lasts.
void StartupHintFrame(HWND window, double now)
{
    // (For automated tests: held this many seconds in, for a screenshot.)
    static const double testAt = [] {
        char text[16] = "";
        return GetEnvironmentVariableA("MXCAM_TEST_HINT_AT", text, sizeof text) > 0 ? atof(text) : -1.0;
    }();
    static const double testLeave = [] {  // (and this far through going, 0..1)
        char text[16] = "";
        return GetEnvironmentVariableA("MXCAM_TEST_HINT_LEAVE", text, sizeof text) > 0 ? atof(text) : -1.0;
    }();
    if (testAt >= 0)
        g_hintStart = now - testAt;
    if (testLeave >= 0)
        g_hintLeaveAt = now - testLeave * kHintLeave;
    if (g_hintDone)
        return;
    if (g_hintStart < 0)
        g_hintStart = now;
    // The mouse on the patch notes' link (its place as last drawn).
    g_hintLink.hot = false;
    if (g_hintLink.w > 0 && g_hintLeaveAt < 0) {
        POINT cursor;
        if (GetCursorPos(&cursor) && ScreenToClient(window, &cursor))
            g_hintLink.hot = cursor.x >= g_hintLink.x && cursor.x < g_hintLink.x + g_hintLink.w && cursor.y >= g_hintLink.y &&
                             cursor.y < g_hintLink.y + g_hintLink.h;
    }
    if (g_hintLeaveAt < 0 && testAt < 0) {
        // Its time up (not while the mouse is on the link), or a click (in the game's window, after its
        // first moment): going. A click on the link opens the menu on the patch notes.
        const bool clicked = window == GetForegroundWindow() &&
                             ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000) != 0;
        if (clicked && now - g_hintStart > 0.3 && g_hintLink.hot)
            g_openNotes = true;
        if ((now - g_hintStart >= kHintHold && !g_hintLink.hot) || (clicked && now - g_hintStart > 0.3))
            g_hintLeaveAt = now;
    }
    if (HintLeaving(now) >= 1.0f) {
        g_hintDone = true;
        return;
    }
    RECT client;
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
        return;
    const int width = client.right, height = client.bottom;
    const float scale = std::round(Clamp(std::fmin(height / 1080.0f, width / 1440.0f), 0.6f, 2.0f) * 20.0f) / 20.0f;  // (as the menu's)
    SavedState saved;
    SaveState(saved);
    if (EnsureResources(scale)) {
        g_batch.clear();
        g_keepRanges.clear();
        g_clips.clear();
        HintVignette(width, height, now);
        BuildStartupHint(width, height, now);
        DrawBatch(width, height);
    }
    RestoreState(saved);
}

// ===========================================================================
// A question over the menu, centred on it (the rest of the screen dimmed): a title, the question,
// two lines under it and its buttons at the bottom right, "ESC CANCELS" at the left when Esc does.
// The buttons answer to the mouse, the arrow keys and Enter (g_panel.askChoice is the one lit).
// Returns the button chosen this frame, or -1.
int BuildQuestion(int screenWidth, int screenHeight, const Input& in, const char* title, const char* question,
                  const char* line1, const char* line2, const char* const* labels, int buttons, bool escCancels)
{
    const float s = g_atlasScale;
    const auto S = [s](float v) { return std::round(v * s); };
    Rect(0, 0, static_cast<float>(screenWidth), static_cast<float>(screenHeight), Dark(0, 0, 0, 0.55f));
    const PanelPlace panel = PanelOnScreen(screenHeight);
    const float boxW = S(640), boxH = S(260);
    const float bx = std::round(panel.x + (panel.w - boxW) * 0.5f), by = std::round(panel.y + (panel.h - boxH) * 0.5f);
    RoundedRect(bx - 1, by - 1, boxW + 2, boxH + 2, S(10) + 1, kBorder);
    RoundedRect(bx, by, boxW, boxH, S(10), kPanelSolid);
    const float pad = S(28);
    float y = by + pad;
    Text(kFontSmall, bx + pad, y, title, kSection, S(2));
    y += LineHeight(kFontSmall) + S(14);
    Text(kFontBody, bx + pad, y, question, kLabel, 0);
    y += LineHeight(kFontBody) + S(10);
    if (line1 && *line1)
        Text(kFontSmall, bx + pad, y, line1, kDim, S(1));
    y += LineHeight(kFontSmall) + S(4);
    if (line2 && *line2)
        Text(kFontSmall, bx + pad, y, line2, kDim, S(1));

    const float buttonW = S(150), buttonH = S(42), gap = S(16);
    const float buttonsY = by + boxH - pad - buttonH;
    const float firstX = bx + boxW - pad - buttons * buttonW - (buttons - 1) * gap;
    if (in.step)
        g_panel.askChoice = Clamp(g_panel.askChoice + (in.step > 0 ? 1 : -1), 0, buttons - 1);
    g_panel.askChoice = Clamp(g_panel.askChoice, 0, buttons - 1);
    int chosen = -1;
    for (int b = 0; b < buttons; ++b) {
        const float x = firstX + b * (buttonW + gap);
        const bool hot = in.Inside(x, buttonsY, buttonW, buttonH);
        if (hot)
            g_panel.askChoice = b;
        if (hot && in.pressed)
            chosen = b;
        const bool lit = g_panel.askChoice == b;
        RoundedRect(x - 1, buttonsY - 1, buttonW + 2, buttonH + 2, S(6) + 1, lit ? kAccentHot : kBorder);
        RoundedRect(x, buttonsY, buttonW, buttonH, S(6), lit ? kAccent : kPanelSolid);
        Text(kFontSmall, std::round(x + (buttonW - TextWidth(kFontSmall, labels[b], S(2))) * 0.5f),
             buttonsY + std::round((buttonH - LineHeight(kFontSmall)) * 0.5f), labels[b], White(lit ? 1.0f : 0.88f), S(2));
    }
    // (Only where it fits left of the buttons: three of them reach over it.)
    if (escCancels && bx + pad + TextWidth(kFontSmall, "ESC CANCELS", S(1)) + S(16) <= firstX)
        Text(kFontSmall, bx + pad, buttonsY + std::round((buttonH - LineHeight(kFontSmall)) * 0.5f), "ESC CANCELS", kDim, S(1));
    if (in.activate)
        chosen = g_panel.askChoice;
    // The menu's own cursor, over the question (the menu behind it was drawn without the mouse).
    if (in.inside) {
        Disc(in.mx, in.my, S(6) + 1.5f, Dark(0, 0, 0, 0.55f));
        Disc(in.mx, in.my, S(5), White(1.0f));
    }
    return chosen;
}

// Turning the dab indicator on asks whether the game's Sticky Sit/Dab is on (Config::dabSticky): its
// settings file can say the old setting for a long while after it's changed (the game writes it only
// now and then), so the answer is asked, not read. Esc never minds (the indicator goes back off).
void BuildStickyQuestion(int screenWidth, int screenHeight, const Input& in, double now)
{
    static const char* const kLabels[2] = { "OFF", "ON" };
    const int chosen = BuildQuestion(screenWidth, screenHeight, in, "DAB INDICATOR",
                                     "Is Sticky Sit/Dab on in MX Simulator's settings?",
                                     "OFF: you sit while you hold the Sit/Dab button.",
                                     "ON: one press sits you, the next stands you up.", kLabels, 2, true);
    if (chosen >= 0) {
        EditConfig().dabSticky = chosen ? 2 : 1;
        g_panel.dirty = true;
        g_panel.askSticky = false;
        SetStatus(chosen ? "DAB INDICATOR ON (STICKY SIT/DAB ON) - SAVE TO KEEP IT"
                         : "DAB INDICATOR ON (STICKY SIT/DAB OFF) - SAVE TO KEEP IT", now);
    }
}

// DEFAULTS asks first (CANCEL lit to start with: Enter by mistake changes nothing); Esc never minds.
void BuildDefaultsQuestion(int screenWidth, int screenHeight, const Input& in, double now)
{
    static const char* const kLabels[2] = { "CANCEL", "RESET" };
    char question[96];
    snprintf(question, sizeof question, "Reset preset %s to its default settings?", PresetLabel(ActivePreset()).c_str());
    const int chosen = BuildQuestion(screenWidth, screenHeight, in, "DEFAULTS", question,
                                     "Every first person, replay, graphics and other setting goes back.",
                                     "Your keybinds stay. Nothing is saved until you press SAVE.", kLabels, 2, true);
    if (chosen == 1) {
        ResetTunables();
        camera::Reset();
        g_panel.dirty = true;
        SetStatus("DEFAULTS RESTORED - SAVE TO KEEP THEM, CANCEL TO UNDO", now);
        Log("panel: preset %d reset to its defaults (not saved yet)", ActivePreset() + 1);
    }
    if (chosen >= 0)
        g_panel.askDefaults = false;
}

// COPY PRESET asks which code: the first person camera's or the graphics' (this preset's); Esc never minds.
void BuildCopyQuestion(int screenWidth, int screenHeight, const Input& in, double now)
{
    static const char* const kLabels[3] = { "CANCEL", "CAMERA", "GRAPHICS" };
    char question[96];
    snprintf(question, sizeof question, "Copy which code of preset %s?", PresetLabel(ActivePreset()).c_str());
    const int chosen = BuildQuestion(screenWidth, screenHeight, in, "COPY PRESET", question,
                                     "CAMERA: your camera settings. GRAPHICS: your graphics.",
                                     "Paste it anywhere to share; PASTE PRESET loads it.", kLabels, 3, true);
    if (chosen < 0)
        return;
    g_panel.askCopy = false;
    if (chosen == 0)
        return;
    const int codeTab = chosen == 1 ? 0 : 1;
    const std::string code = HasPresetCode(codeTab) ? PresetCode(codeTab) : std::string();
    char text[112];
    if (code.empty()) {
        SetStatus("COULD NOT MAKE THAT CODE", now);
    } else if (CopyToClipboard(code)) {
        snprintf(text, sizeof text, "%s CODE COPIED (PRESET %s, %d CHARACTERS) - PASTE IT TO SHARE", kTabs[TabOfCode(codeTab)],
                 PresetLabel(ActivePreset()).c_str(), static_cast<int>(code.size()));
        SetStatus(text, now);
        Log("overlay: preset %d's %s code copied: %s", ActivePreset() + 1, kTabs[TabOfCode(codeTab)], code.c_str());
    } else {
        SetStatus("COULD NOT COPY TO THE CLIPBOARD", now);
    }
}

// A change that only takes effect once the game restarts (the sound mods): said so, with an OK
// (Esc and Enter close it too).
void BuildRestartNotice(int screenWidth, int screenHeight, const Input& in, double)
{
    static const char* const kLabels[1] = { "OK" };
    const int chosen = BuildQuestion(screenWidth, screenHeight, in, "RESTART NEEDED",
                                     "Restart MX Simulator for this to take effect.", g_panel.restartText,
                                     "Press SAVE first, so the change is still there after the restart.", kLabels, 1, false);
    if (chosen >= 0)
        g_panel.askRestart = false;
}

// The replay cameras turned on with the first person mod on: they can't be on together (OK, Esc and
// Enter close it; nothing changes).
void BuildReplayWarning(int screenWidth, int screenHeight, const Input& in, double)
{
    static const char* const kLabels[1] = { "OK" };
    const bool mod = g_panel.warnModOn;
    const int chosen = BuildQuestion(screenWidth, screenHeight, in, mod ? "FIRST PERSON MOD" : "GOPRO CAMERAS",
                                     mod ? "Turn off the GoPro cameras first." : "Turn off the first person mod first.",
                                     "The GoPro cameras can't be on together with the first person mod.",
                                     mod ? "They're at the top of the REPLAY tab." : "It's on the CAMERA tab, under FIRST PERSON.",
                                     kLabels, 1, false);
    if (chosen >= 0)
        g_panel.askReplayWarn = false;
}

// The same with the menu closed (the hotkey): a card in the middle of the screen for a few seconds.
struct ClosedWarning {
    double shownAt = -10;
    bool   modOn = true;
};
ClosedWarning g_closedWarning;
constexpr double kWarnHold = 3.5, kWarnFade = 0.35;

void BuildClosedWarning(int width, int height, double now)
{
    const float s = g_atlasScale;
    const auto S = [s](float v) { return std::round(v * s); };
    const double t = now - g_closedWarning.shownAt;
    const float a = static_cast<float>(Clamp(std::fmin(t / 0.15, (kWarnHold - t) / kWarnFade), 0.0, 1.0));
    if (a <= 0.0f)
        return;
    const bool mod = g_closedWarning.modOn;
    const char* title = mod ? "TURN OFF THE GOPRO CAMERAS FIRST" : "TURN OFF THE FIRST PERSON MOD FIRST";
    const char* line1 = "The GoPro cameras can't be on together with the first person mod.";
    const char* line2 = mod ? "They're at the top of the menu's REPLAY tab." : "It's on the menu's CAMERA tab, under FIRST PERSON.";
    const float titleW = TextWidth(kFontLabel, title, S(2)), w1 = TextWidth(kFontSmall, line1, S(1)),
                w2 = TextWidth(kFontSmall, line2, S(1));
    const float padX = S(36), padY = S(24), gap = S(12);
    const float w = std::round(std::fmax(titleW, std::fmax(w1, w2)) + padX * 2);
    const float h = std::round(padY * 2 + LineHeight(kFontLabel) + gap + LineHeight(kFontSmall) * 2 + S(4));
    const float x = std::round((width - w) * 0.5f), y = std::round((height - h) * 0.5f), r = S(14);
    for (int i = 5; i >= 1; --i) {
        const float e = S(3.0f * i);
        RoundedRect(x - e, y - e + S(8), w + 2 * e, h + 2 * e, r + e, Dark(0, 0, 0, 0.1f * a));
    }
    RoundedRect(x - S(2), y - S(2), w + S(4), h + S(4), r + S(2), Faded(Accent(220, 26, 34, 1.0f), a));
    RoundedRect(x, y, w, h, r, Faded(Dark(22, 22, 26, 0.98f), a));
    float ty = y + padY;
    Text(kFontLabel, std::round(x + (w - titleW) * 0.5f), ty, title, Faded(Accent(255, 70, 76, 1.0f), a), S(2));
    ty += LineHeight(kFontLabel) + gap;
    Text(kFontSmall, std::round(x + (w - w1) * 0.5f), ty, line1, White(0.92f * a), S(1));
    ty += LineHeight(kFontSmall) + S(4);
    Text(kFontSmall, std::round(x + (w - w2) * 0.5f), ty, line2, White(0.7f * a), S(1));
}

void ClosedWarningFrame(HWND window, double now)
{
    if (now - g_closedWarning.shownAt >= kWarnHold || !window)
        return;
    RECT client;
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
        return;
    const int width = client.right, height = client.bottom;
    const float scale = std::round(Clamp(std::fmin(height / 1080.0f, width / 1440.0f), 0.6f, 2.0f) * 20.0f) / 20.0f;  // (as the menu's)
    SavedState saved;
    SaveState(saved);
    if (EnsureResources(scale)) {
        g_batch.clear();
        g_keepRanges.clear();
        g_clips.clear();
        BuildClosedWarning(width, height, now);
        DrawBatch(width, height);
    }
    RestoreState(saved);
}

// The dab indicator (Config::dabIndicator): bottom right, by the game's speedometer, whether your
// rider stands on the pegs (red, a rider standing on the bike) or sits or dabs (green, a rider sitting
// with a foot down), from the game's dab key and settings (dab.cpp).
// ===========================================================================
// A line of width w with round ends.
// Its sides feathered over a pixel (fading to clear), so it's smooth at any angle, and its ends round.
void Segment(float x0, float y0, float x1, float y1, float w, uint32_t color)
{
    const float dx = x1 - x0, dy = y1 - y0, length = std::sqrt(dx * dx + dy * dy);
    if (length > 1e-3f) {
        const float ax = -dy / length, ay = dx / length;  // across the line
        const float core = std::fmax(w - 1.0f, 0.0f) * 0.5f, outer = core + 1.0f;
        const uint32_t clear = color & 0x00FFFFFFu;
        const float u = 4.0f / kAtlasSize;  // the solid block
        const auto Strip = [&](float from, float to, uint32_t c0, uint32_t c1) {
            const Vertex a{ x0 + ax * from, y0 + ay * from, u, u, c0 }, b{ x1 + ax * from, y1 + ay * from, u, u, c0 };
            const Vertex c{ x1 + ax * to, y1 + ay * to, u, u, c1 }, d{ x0 + ax * to, y0 + ay * to, u, u, c1 };
            g_batch.insert(g_batch.end(), { a, b, c, a, c, d });
        };
        if (core > 0)
            Strip(-core, core, color, color);
        Strip(core, outer, color, clear);
        Strip(-core, -outer, color, clear);
    }
    Disc(x0, y0, w * 0.5f, color);
    Disc(x1, y1, w * 0.5f, color);
}

// The icon, in units of a 64 x 56 box (the bike facing right, its wheels on the ground at the bottom).
struct IconLine { float x0, y0, x1, y1, w; };
const IconLine kDabBike[] = {
    { 4, 27, 10, 30, 3.0f },    // rear fender
    { 10, 30, 30, 30, 3.8f },   // seat
    { 30, 30, 42, 25, 3.8f },   // tank
    { 13, 44, 29, 40, 3.2f },   // swingarm
    { 29, 40, 41, 28, 3.2f },   // frame and engine
    { 51, 44, 43, 22, 3.2f },   // fork
    { 43, 22, 40, 18, 3.0f },   // bars
    { 46, 31, 56, 29, 3.0f },   // front fender
};
const float kDabWheels[2][2] = { { 13, 44 }, { 51, 44 } };
constexpr float kDabWheelRadius = 8.5f;
struct IconRider {
    IconLine lines[5];
    float    headX, headY;
};
const IconRider kDabStanding = {
    { { 29, 40, 36, 31, 3.4f }, { 36, 31, 28, 20, 3.4f },   // shin from the peg, thigh
      { 28, 20, 35, 9, 3.4f },                              // torso
      { 35, 9, 42, 13, 3.4f }, { 42, 13, 40, 18, 3.4f } },  // arm to the bars
    38, 4.5f,
};
const IconRider kDabSitting = {
    { { 20, 27, 32, 27, 3.4f }, { 32, 27, 38, 51, 3.4f },   // thigh along the seat, the dabbed leg to the ground
      { 20, 27, 25, 13, 3.4f },                             // torso
      { 25, 13, 33, 16, 3.4f }, { 33, 16, 40, 18, 3.4f } }, // arm to the bars
    27.5f, 8,
};
constexpr float kDabHeadRadius = 4.3f;

void BuildDabIndicator(int width, int height, bool sitting)
{
    const float s = g_atlasScale;
    const auto S = [s](float v) { return std::round(v * s); };
    const uint32_t color = sitting ? Rgba(46, 204, 96, 1.0f) : Rgba(226, 58, 58, 1.0f);
    const uint32_t back = Rgba(13, 17, 26, 1.0f);
    const float unit = 1.15f * s, pad = S(10);
    const float w = std::round(64 * unit) + 2 * pad, h = std::round(56 * unit) + 2 * pad;
    // Bottom right, left of where the game draws its speedometer.
    const float x = std::round(width - S(285) - w), y = std::round(height - S(20) - h);
    RoundedRect(x - S(2), y - S(2), w + S(4), h + S(4), S(8), color);
    RoundedRect(x, y, w, h, S(6), Rgba(13, 17, 26, 0.88f));
    const auto X = [&](float u) { return x + pad + u * unit; };
    const auto Y = [&](float v) { return y + pad + v * unit; };
    for (const auto& wheel : kDabWheels) {
        const int n = 20;
        for (int i = 0; i < n; ++i) {
            const float a0 = 6.2831853f * i / n, a1 = 6.2831853f * (i + 1) / n;
            Segment(X(wheel[0] + kDabWheelRadius * std::cos(a0)), Y(wheel[1] + kDabWheelRadius * std::sin(a0)),
                    X(wheel[0] + kDabWheelRadius * std::cos(a1)), Y(wheel[1] + kDabWheelRadius * std::sin(a1)), 3.0f * unit,
                    color);
        }
    }
    for (const IconLine& l : kDabBike)
        Segment(X(l.x0), Y(l.y0), X(l.x1), Y(l.y1), l.w * unit, color);
    // The rider over the bike, with an outline in the box's colour so it stands apart from it.
    const IconRider& rider = sitting ? kDabSitting : kDabStanding;
    for (int pass = 0; pass < 2; ++pass) {
        const float extra = pass == 0 ? 2.4f : 0.0f;
        const uint32_t c = pass == 0 ? back : color;
        for (const IconLine& l : rider.lines)
            Segment(X(l.x0), Y(l.y0), X(l.x1), Y(l.y1), (l.w + extra) * unit, c);
        Disc(X(rider.headX), Y(rider.headY), (kDabHeadRadius + extra * 0.5f) * unit, c);
    }
}

// Draws the dab indicator over this frame (the menu closed), while you ride or watch.
void DabIndicatorFrame(HWND window)
{
    if (!GetConfig().dabIndicator)
        return;
    double speed = 0;
    const bool haveSpeed = postfx::RiderSpeed(speed);
    dab::Update(haveSpeed, speed);
    const bool sitting = dab::Sitting();
    if (!SceneOnScreen() || GameMenuOverScene())
        return;
    RECT client;
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
        return;
    const int width = client.right, height = client.bottom;
    const float scale = std::round(Clamp(std::fmin(height / 1080.0f, width / 1440.0f), 0.6f, 2.0f) * 20.0f) / 20.0f;  // (as the menu's)
    SavedState saved;
    SaveState(saved);
    if (EnsureResources(scale)) {
        g_batch.clear();
        g_keepRanges.clear();
        g_clips.clear();
        BuildDabIndicator(width, height, sitting);
        DrawBatch(width, height);
    }
    RestoreState(saved);
}

// ---- Gamer tags (OverlayNameTags) ----------------------------------------------------------------
struct TagVertex {
    float    x, y, z, u, v;
    uint32_t color;
};
std::vector<TagVertex> g_tagBatch;

bool EnsureTagResources(float scale)
{
    // (The font as it is, whatever size the menu has it at: asked for at another, the whole atlas was
    // built again twice a frame while the menu was open - 15 fps.)
    if (g_atlasScale > 0.0f && g_gpu.context == g_gl.GetCurrentContext())
        scale = g_atlasScale;
    if (!EnsureResources(scale) || g_gpu.tagsFailed)
        return false;
    if (!g_gpu.tagProgram) {
        g_gpu.tagProgram = CompileProgram(kTagVertexBody, "gamer tags ready");
        if (!g_gpu.tagProgram) {
            Log("overlay: could not compile the gamer tags' shader: no tags");
            g_gpu.tagsFailed = true;
            return false;
        }
        g_gpu.tagScreen = g_gl.GetUniformLocation(g_gpu.tagProgram, "u_screen");
        g_gpu.tagAtlas = g_gl.GetUniformLocation(g_gpu.tagProgram, "u_atlas");
        g_gl.GenVertexArrays(1, &g_gpu.tagVao);
        g_gl.GenBuffers(1, &g_gpu.tagVbo);
        g_gl.BindVertexArray(g_gpu.tagVao);
        g_gl.BindBuffer(kArrayBuffer, g_gpu.tagVbo);
        g_gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(TagVertex), reinterpret_cast<const void*>(offsetof(TagVertex, x)));
        g_gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(TagVertex), reinterpret_cast<const void*>(offsetof(TagVertex, u)));
        g_gl.VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(TagVertex), reinterpret_cast<const void*>(offsetof(TagVertex, color)));
        g_gl.EnableVertexAttribArray(0);
        g_gl.EnableVertexAttribArray(1);
        g_gl.EnableVertexAttribArray(2);
    }
    return true;
}

// (Not on whole pixels: a tag glides along with its rider.)
float TagText(const char* text, float x, float y, float z, float k, uint32_t color)
{
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        const Glyph& g = g_fonts[kFontTab].glyphs[*p];
        if (g.valid && *p != ' ') {
            const float x0 = x + g.bearing * k, x1 = x0 + g.width * k, y1 = y + g.height * k;
            const TagVertex a{ x0, y, z, g.u0, g.v0, color }, b{ x1, y, z, g.u1, g.v0, color };
            const TagVertex c{ x1, y1, z, g.u1, g.v1, color }, d{ x0, y1, z, g.u0, g.v1, color };
            g_tagBatch.insert(g_tagBatch.end(), { a, b, c, a, c, d });
        }
        x += g.advance * k;
    }
    return x;
}

// ---- The lap timer (Config::lapTimer, laptimer.h) ---------------------------------------------
// Its panel, in the menu's own look (a dark card, a red edge down its left):
//     LAP 3                  G 7/38      the lap; the timing gate passed, of the lap's
//     1:02.34               [-0.54]      this lap so far; the live gap to your best at that gate
//     PACE 1:01.80     BEST 1:01.26      where this lap is heading (best + gap); your best
// Move the mouse over it (the menu closed): unpinned, drag it to move it, drag its bottom right corner
// to resize it; the pin beside its top right corner pins it (and unpins it).
LapTimerPlace g_timerPlace;
bool          g_timerPlaceLoaded = false;
struct TimerDrag {
    bool  dragging = false, resizing = false;
    float grabX = 0, grabY = 0, grabFromLeft = 1, startSize = 1;
};
TimerDrag g_timerDrag;
KeyState  g_timerMouse;

struct TimerLayout {
    float x = 0, y = 0, w = 0, h = 0;  // the card
    float u = 1;                       // a unit: a pixel at the usual size on a 1080 screen
    float pinX = 0, pinY = 0, pin = 0; // the pin's button, beside its top right corner
};

TimerLayout LayOutTimer(int width, int height)
{
    TimerLayout l;
    const float ui = Clamp(height / 1080.0f, 0.6f, 2.0f);
    l.u = ui * static_cast<float>(g_timerPlace.size);
    l.w = std::round(252.0f * l.u);  // (its sides lean: kWidgetLean)
    l.h = std::round(82.0f * l.u);
    l.pin = std::round(std::fmax(14.0f * ui, 20.0f * l.u));
    // Kept on the screen (its pin too).
    const float maxX = std::fmax(0.0f, width - l.w - l.pin - 4.0f * ui), maxY = std::fmax(0.0f, height - l.h);
    l.x = std::round(Clamp(static_cast<float>(g_timerPlace.x) * width, 0.0f, maxX));
    l.y = std::round(Clamp(static_cast<float>(g_timerPlace.y) * height, 0.0f, maxY));
    l.pinX = l.x + l.w + std::round(4.0f * ui);
    l.pinY = l.y;
    return l;
}

// The glyphs to draw font at k times its size from: its big copy (g_bigFonts) where the menu's would be
// stretched, k then made the big one's.
const Font& FontAt(FontId font, float& k)
{
    const Font& big = g_bigFonts[font];
    if (k > 1.1f && big.lineHeight > 0 && g_fonts[font].lineHeight > 0) {
        k *= g_fonts[font].lineHeight / big.lineHeight;
        g_bigUsed = true;
        return big;
    }
    return g_fonts[font];
}

// The width of text k times its size, as TextScaled / TextSlanted draw it.
float TextWidthAt(FontId font, const char* text, float k)
{
    const Font& f = FontAt(font, k);
    float width = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p)
        width += f.glyphs[*p].advance;
    return width * k;
}

// Text drawn k times its size in the atlas (the panel is resized freely; the font isn't rebuilt).
void TextScaled(FontId font, float x, float y, const char* text, uint32_t color, float k)
{
    float pen = x;
    y = std::round(y);
    const Font& f = FontAt(font, k);
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        const Glyph& g = f.glyphs[*p];
        if (g.valid && *p != ' ') {
            const float gx = std::round(pen + g.bearing * k);
            Quad(gx, y, gx + g.width * k, y + g.height * k, g.u0, g.v0, g.u1, g.v1, color);
        }
        pen += g.advance * k;
    }
}

// Text k times its size, italic (slant: how far right per pixel up; 0.2 ~ 11 degrees).
void TextSlanted(FontId font, float x, float y, const char* text, uint32_t color, float k, float slant)
{
    float pen = x;
    y = std::round(y);
    const float mid = y + 0.5f * g_fonts[font].lineHeight * k;
    const Font& f = FontAt(font, k);
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        const Glyph& g = f.glyphs[*p];
        if (g.valid && *p != ' ') {
            const float gx = pen + g.bearing * k;
            SlantedQuad(gx, y, gx + g.width * k, y + g.height * k, g.u0, g.v0, g.u1, g.v1, color, slant, mid);
        }
        pen += g.advance * k;
    }
}

// ---- The lap timer's and the speedometer's look ---------------------------------------------------
// A card leaning forward (its sides kWidgetLean right per pixel up, as the standings' popups' plates),
// sharp-cornered, the menu's colour in a bar down its front edge; its text italic (kWidgetSlant) in the
// standings' face, the numbers' digits all as wide (a changing time doesn't jiggle).
constexpr float kWidgetLean = 0.25f, kWidgetSlant = 0.2f;

// A parallelogram: its bottom edge from xb, w wide, its top lean x h further right; cTop at the top,
// cBottom at the bottom; its slanted sides smoothed (a pixel's fringe fading out along each: drawn as
// they are, they stepped).
void LeanRect(float xb, float top, float w, float h, float lean, uint32_t cTop, uint32_t cBottom)
{
    if (w <= 0.0f || h <= 0.0f)
        return;
    const float uv = 4.0f / kAtlasSize;
    const float k = lean * h, f = std::fmin(1.0f, w * 0.5f);
    const uint32_t clearTop = cTop & 0x00FFFFFFu, clearBottom = cBottom & 0x00FFFFFFu;
    const Vertex bl{ xb, top + h, uv, uv, cBottom }, br{ xb + w, top + h, uv, uv, cBottom };
    const Vertex tr{ xb + w + k, top, uv, uv, cTop }, tl{ xb + k, top, uv, uv, cTop };
    const Vertex blOut{ xb - f, top + h, uv, uv, clearBottom }, tlOut{ xb - f + k, top, uv, uv, clearTop };
    const Vertex brOut{ xb + w + f, top + h, uv, uv, clearBottom }, trOut{ xb + w + f + k, top, uv, uv, clearTop };
    g_batch.insert(g_batch.end(), { bl, br, tr, bl, tr, tl, blOut, bl, tl, blOut, tl, tlOut, br, brOut, trOut, br, trOut, tr });
}

// The widest digit's advance in f (the cell every digit gets).
float DigitCell(const Font& f)
{
    float cell = 0;
    for (int c = '0'; c <= '9'; ++c)
        cell = std::fmax(cell, f.glyphs[c].advance);
    return cell;
}

// Text px tall (its line), italic, its digits each in a cell as wide as the widest digit.
float WidgetTextWidth(FontId font, const char* text, float px)
{
    float k = g_fonts[font].lineHeight > 0 ? px / g_fonts[font].lineHeight : 1.0f;
    const Font& f = FontAt(font, k);
    const float cell = DigitCell(f);
    float width = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p)
        width += *p >= '0' && *p <= '9' ? cell : f.glyphs[*p].advance;
    return width * k;
}
void WidgetText(FontId font, float x, float y, const char* text, uint32_t color, float px)
{
    float k = g_fonts[font].lineHeight > 0 ? px / g_fonts[font].lineHeight : 1.0f;
    y = std::round(y);
    const float mid = y + 0.5f * px;
    const Font& f = FontAt(font, k);
    const float cell = DigitCell(f);
    float pen = x;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        const Glyph& g = f.glyphs[*p];
        const bool digit = *p >= '0' && *p <= '9';
        const float advance = digit ? cell : g.advance;
        if (g.valid && *p != ' ') {
            const float gx = pen + ((advance - g.advance) * 0.5f + g.bearing) * k;
            SlantedQuad(gx, y, gx + g.width * k, y + g.height * k, g.u0, g.v0, g.u1, g.v1, color, kWidgetSlant, mid);
        }
        pen += advance * k;
    }
}

// The card l, at the unit u: its body (lighter at the top), the bar in the menu's colour down its front
// edge and a streak of it along the bottom; while it can be moved (movable), an outline and the resizing
// corner's lines (grip big, in its box's bottom right corner).
void WidgetCard(const TimerLayout& l, float u, bool movable, float scale, float grip)
{
    const auto U = [u](float v) { return std::round(v * u); };
    const float k = kWidgetLean * l.h, w = l.w - k, bar = U(7);
    LeanRect(l.x, l.y, w, l.h, kWidgetLean, Rgba(30, 31, 38, 0.90f), Rgba(8, 9, 12, 0.90f));
    LeanRect(l.x, l.y, bar, l.h, kWidgetLean, kAccentHot, kAccent);
    const float streak = std::fmax(1.0f, U(2.5f));
    GradientH(l.x + bar - kWidgetLean * streak, l.y + l.h - streak, std::round(w * 0.6f), streak, kAccent, kAccent & 0x00FFFFFFu);
    if (!movable)
        return;
    const float t = std::fmax(1.0f, std::round(scale));
    const uint32_t edge = Rgba(255, 255, 255, 0.30f);
    Rect(l.x + k, l.y, w, t, edge);
    Rect(l.x, l.y + l.h - t, w, t, edge);
    LeanRect(l.x, l.y, t, l.h, kWidgetLean, edge, edge);
    LeanRect(l.x + w - t, l.y, t, l.h, kWidgetLean, edge, edge);
    const float gx = l.x + l.w, gy = l.y + l.h;
    for (int i = 1; i <= 3; ++i) {
        const float o = grip * (0.28f * i);
        Segment(gx - o, gy - std::round(2 * t), gx - std::round(2 * t), gy - o, std::fmax(1.2f, t), Rgba(255, 255, 255, 0.5f));
    }
}

// A time as m:ss.cc (hundredths, cut not rounded, as a lap timer counts), or blanks.
void FormatLapTime(double seconds, char* out, size_t size)
{
    if (seconds < 0) {
        snprintf(out, size, "-:--.--");
        return;
    }
    const long long cs = static_cast<long long>(std::floor(seconds * 100.0 + 1e-6));
    snprintf(out, size, "%lld:%02lld.%02lld", cs / 6000, (cs / 100) % 60, cs % 100);
}

// The pin: upright when pinned, leaning over when not.
void PinIcon(float x, float y, float b, bool pinned, uint32_t color)
{
    const float cx = x + 0.5f * b, cy = y + 0.5f * b;
    const float lean = pinned ? 0.0f : 0.7854f;
    const float c = std::cos(lean), s = std::sin(lean);
    const auto P = [&](float u, float v, float& px, float& py) {  // (u across, v down the pin, about its middle)
        px = cx + u * c - v * s;
        py = cy + u * s + v * c;
    };
    float ax, ay, bx, by;
    P(0, -0.12f * b, ax, ay);
    P(0, 0.36f * b, bx, by);
    Segment(ax, ay, bx, by, std::fmax(1.5f, 0.09f * b), color);  // the needle
    P(-0.2f * b, -0.08f * b, ax, ay);
    P(0.2f * b, -0.08f * b, bx, by);
    Segment(ax, ay, bx, by, std::fmax(2.0f, 0.13f * b), color);  // its collar
    P(0, -0.24f * b, ax, ay);
    Disc(ax, ay, 0.17f * b, color);                                // its head
}

// Where clicks go to the panel and not the game (read by the window procedure; 0 wide: none).
std::atomic<int> g_timerHot[4] = { 0, 0, 0, 0 };

void SetTimerHot(float x, float y, float w, float h)
{
    g_timerHot[0] = static_cast<int>(x);
    g_timerHot[1] = static_cast<int>(y);
    g_timerHot[2] = static_cast<int>(w);
    g_timerHot[3] = static_cast<int>(h);
}

// Each frame (menu open or not): your bike's place to the timer.
void LapTimerUpdate(double now)
{
    // The standings (the board, or the places on the gamer tags): the recording read for them, and the
    // track's gates handed on once it's told.
    const Config& boardCfg = GetConfig();
    // (And for the lap timer: your place in the race on it.)
    // (And the replay cameras: whether you're watching - a saved replay or a race you're not in.)
    const bool board = boardCfg.standings || (boardCfg.gamerTags && boardCfg.gamerTagPlace) || boardCfg.lapTimer ||
                       boardCfg.replayCameras || boardCfg.replayThirdLock || boardCfg.racingFlags || replayui::Looking();
    gamertags::FeedStandings(board);
    // The track the game's recording names: the lap timer takes it (it can't tell a stadium's tracks
    // apart by their start gate).
    {
        static unsigned trackSerial = 0;
        std::string name;
        if (gamertags::RecordedTrack(name, trackSerial))
            laptimer::SetTrackName(name);
    }
    if (board) {
        static unsigned sent = 0;
        const unsigned id = laptimer::CourseId();
        if (id != 0 && id != sent) {
            std::vector<double> gates;
            std::vector<int> first, normal;
            if (laptimer::CourseOf(gates, first, normal))
                standings::SetCourse(id, gates, first, normal);
            sent = id;
        }
    }
    if (!GetConfig().lapTimer && !board) {
        g_pausePresses = 0;
        return;
    }
    // The game's pause key, from its settings (read again every few seconds: cheap, and the game rewrites
    // them when it quits).
    static double keyReadAt = -1e9;
    if (now - keyReadAt > 5.0) {
        keyReadAt = now;
        setups::GameKey key;
        const bool known = setups::ReadGameKey("pause_key", key);
        static std::string told = "\x01";
        if (key.name != told) {
            told = key.name;
            if (known)
                Log("lap timer: the game's pause key: \"%s\" (the clock stops while the game's paused)", key.name.c_str());
            else
                Log("lap timer: the game's pause key \"%s\" isn't a keyboard key: pausing isn't seen", key.name.c_str());
        }
        g_pauseVk = known ? key.vk : 0u;
        g_pauseScan = known ? key.scan : 0u;
        g_pauseExtended = known && key.extended;
    }
    double position[3] = {};
    const bool have = SceneOnScreen() && postfx::OwnPosition(position);
    for (int presses = g_pausePresses.exchange(0); presses > 0; --presses)
        laptimer::PauseKey(now);
    laptimer::Update(now, have, position);
}

// Draws the lap timer over this frame (the menu closed), and moves it as it's dragged.
void LapTimerFrame(HWND window, double now)
{
    // Hidden off the race (the game's menus, no 3D scene) and while the game's own menu is seen over it
    // - only once that has lasted a quarter of a second: a frame or a few of either (a chance match of
    // the menu's draws, a frame with no 3D view) had it flicker out and in.
    static double hiddenSince = -1.0;
    const bool hide = !SceneOnScreen() || GameMenuPageShown();
    if (!hide)
        hiddenSince = -1.0;
    else if (hiddenSince < 0.0)
        hiddenSince = now;
    if (!GetConfig().lapTimer || (hide && now - hiddenSince >= 0.25)) {
        SetTimerHot(0, 0, 0, 0);
        g_timerDrag = TimerDrag{};
        return;
    }
    RECT client;
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
        return;
    const int width = client.right, height = client.bottom;
    const float scale = std::round(Clamp(std::fmin(height / 1080.0f, width / 1440.0f), 0.6f, 2.0f) * 20.0f) / 20.0f;  // (as the menu's)
    if (!g_timerPlaceLoaded) {
        g_timerPlace = ReadLapTimerPlace();
        g_timerPlaceLoaded = true;
    }
    SubclassWindow(window);  // (clicks on it kept from the game)
    SavedState saved;
    SaveState(saved);
    if (!EnsureResources(scale)) {
        RestoreState(saved);
        return;
    }
    // The mouse: dragging, resizing, the pin.
    TimerLayout l = LayOutTimer(width, height);
    float mx = -1, my = -1;
    const bool cursor = GameHasFocus() && GameCursorPos(mx, my) && mx >= 0 && my >= 0 && mx < width && my < height;
    const bool wasDown = g_timerMouse.down;
    PollKey(g_timerMouse, VK_LBUTTON, false, now);
    const bool down = g_timerMouse.down, pressed = down && !wasDown, released = !down && wasDown;
    const auto Inside = [&](float x, float y, float w, float h) { return cursor && mx >= x && mx < x + w && my >= y && my < y + h; };
    const float grip = std::round(0.8f * l.pin);
    const bool onPin = Inside(l.pinX, l.pinY, l.pin, l.pin);
    const bool onPanel = Inside(l.x, l.y, l.w, l.h);
    const bool onGrip = Inside(l.x + l.w - grip, l.y + l.h - grip, grip, grip);
    if (pressed && onPin) {
        g_timerPlace.pinned = !g_timerPlace.pinned;
        WriteLapTimerPlace(g_timerPlace);
        Log("lap timer: %s", g_timerPlace.pinned ? "pinned" : "unpinned");
    } else if (pressed && !g_timerPlace.pinned && onGrip) {
        g_timerDrag.resizing = true;
        g_timerDrag.grabFromLeft = std::fmax(8.0f, mx - l.x);
        g_timerDrag.startSize = static_cast<float>(g_timerPlace.size);
    } else if (pressed && !g_timerPlace.pinned && onPanel) {
        g_timerDrag.dragging = true;
        g_timerDrag.grabX = mx - l.x;
        g_timerDrag.grabY = my - l.y;
    }
    if (down && cursor && g_timerDrag.dragging) {
        g_timerPlace.x = Clamp((mx - g_timerDrag.grabX) / width, 0.0f, 1.0f);
        g_timerPlace.y = Clamp((my - g_timerDrag.grabY) / height, 0.0f, 1.0f);
    } else if (down && cursor && g_timerDrag.resizing) {
        // (From its top left, which stays put: the corner follows the mouse across.)
        g_timerPlace.size = Clamp(g_timerDrag.startSize * std::fmax(8.0f, mx - l.x) / g_timerDrag.grabFromLeft, 0.4f, 4.0f);
    }
    if (released || !down) {
        if (g_timerDrag.dragging || g_timerDrag.resizing)
            WriteLapTimerPlace(g_timerPlace);
        g_timerDrag = TimerDrag{};
    }
    l = LayOutTimer(width, height);
    const bool busy = g_timerDrag.dragging || g_timerDrag.resizing;
    const bool hover = busy || Inside(l.x, l.y, l.w, l.h) || Inside(l.pinX, l.pinY, l.pin, l.pin);
    // Clicks kept from the game: on the panel while it can be moved, on its pin always (while shown).
    if (g_timerPlace.pinned)
        SetTimerHot(l.pinX, l.pinY, hover ? l.pin : 0, l.pin);
    else
        SetTimerHot(l.x, l.y, l.pinX + l.pin - l.x, l.h);

    // What it says.
    laptimer::Display d = laptimer::Current(now);
    // Watching (a saved replay, a race you're not in): the laps of the rider the camera follows, as the
    // standings counted them from the recording - its lap, this lap so far, its gate, its best, how it's
    // doing against it - not your bike's (there's none: the lap timer had taken another rider's for it).
    if (gamertags::Watching() && standings::Watched() >= 0) {
        standings::RiderLap r;
        if (standings::LapOf(standings::Watched(), r)) {
            laptimer::Display w;
            w.track = d.track;
            w.trackName = d.trackName;
            w.lap = r.lap;
            w.current = r.current;
            w.split = r.split;
            w.gates = r.gates;
            w.best = r.best;
            w.haveGap = r.haveGap;
            w.gap = r.gap;
            w.predicted = r.best >= 0 && r.haveGap ? r.best + r.gap : -1.0;
            w.finished = r.justEnded;
            w.valid = true;
            d = w;
        }
    }
    // (For tests: MXCAM_TEST_LAP_SHOW=missed|invalid - the panel showing lap 4 with a gate missed, running
    // or just ended over the finish line, whatever is timed.)
    static const int testShow = [] {
        char text[16] = "";
        if (GetEnvironmentVariableA("MXCAM_TEST_LAP_SHOW", text, sizeof text) <= 0)
            return 0;
        return strcmp(text, "invalid") == 0 ? 2 : strcmp(text, "paused") == 0 ? 3 : 1;
    }();
    if (testShow) {
        d = laptimer::Display{};
        d.track = true;
        d.lap = 4;
        d.gates = 5;
        d.split = testShow == 2 ? 4 : 1;
        d.current = 21.0;
        d.best = 32.0;
        d.finished = testShow == 2;
        d.valid = testShow == 3;
        d.paused = testShow == 3;
    }
    char lapNumber[8], cur[16], pace[16], best[16], gate[16], gap[16];
    if (d.lap > 0)
        snprintf(lapNumber, sizeof lapNumber, "%d", d.lap);
    else
        snprintf(lapNumber, sizeof lapNumber, "-");
    FormatLapTime(d.current, cur, sizeof cur);
    FormatLapTime(d.predicted, pace, sizeof pace);
    FormatLapTime(d.best, best, sizeof best);
    if (d.lap > 0 && d.gates > 0)
        snprintf(gate, sizeof gate, "%d/%d", d.split, d.gates);
    else
        snprintf(gate, sizeof gate, "-");
    if (d.paused && d.lap > 0 && !d.finished)
        snprintf(gap, sizeof gap, "PAUSED");  // (the game paused: the clock stopped)
    else if (d.haveGap)
        snprintf(gap, sizeof gap, "%+.2f", d.gap);
    else
        snprintf(gap, sizeof gap, "--.--");

    g_batch.clear();
    g_keepRanges.clear();
    g_clips.clear();
    const float u = l.u;
    const auto U = [u](float v) { return std::round(v * u); };
    const uint32_t text = Rgba(236, 236, 240, 1.0f);
    const uint32_t label = Rgba(140, 142, 150, 1.0f);
    const uint32_t blank = Rgba(110, 112, 120, 1.0f);
    // (Text by the height of its line, in pixels, italic; its width likewise.)
    const auto Draw = [](float x, float top, const char* str, uint32_t color, float px) { WidgetText(kFontBoard, x, top, str, color, px); };
    const auto Wide = [](const char* str, float px) { return WidgetTextWidth(kFontBoard, str, px); };
    // The card (leaning forward), its front edge in the menu's colour.
    WidgetCard(l, u, hover && !g_timerPlace.pinned, scale, grip);
    // Where its leaning sides are at a height (text set in from them, following the lean).
    const auto LeftAt = [&](float y) { return l.x + kWidgetLean * (l.y + l.h - y); };
    const auto RightAt = [&](float y) { return l.x + l.w - kWidgetLean * (y - l.y); };
    const float inset = U(18), insetRight = U(12);
    const float smallPx = U(19), bigPx = U(40), tagPx = U(22);
    // Row 1: LAP 3 ... GATE 7/38 (GATE red; amber when this lap missed one).
    const float row1 = l.y + U(5);
    const float left1 = LeftAt(row1 + smallPx * 0.5f) + inset, right1 = RightAt(row1 + smallPx * 0.5f) - insetRight;
    const uint32_t amber = Rgba(255, 176, 64, 1.0f);
    Draw(left1, row1, "LAP", label, smallPx);
    Draw(left1 + Wide("LAP ", smallPx), row1, lapNumber, d.lap > 0 ? text : blank, smallPx);
    // Your place in the race (as the standings count it), after the lap: P15.
    {
        int place = 0, of = 0;
        if (standings::OwnPlace(place, of)) {
            char where[8];
            snprintf(where, sizeof where, "P%d", place);
            const float px = left1 + Wide("LAP ", smallPx) + Wide(lapNumber, smallPx) + U(14);
            Draw(px, row1, where, place <= 3 ? Rgba(255, 196, 64, 1.0f) : text, smallPx);
        }
    }
    {
        const float gw = Wide(gate, smallPx), gx = right1 - gw;
        const uint32_t gColor = d.lap > 0 && !d.valid ? amber : kAccentHot;
        Draw(gx - Wide("GATE ", smallPx), row1, "GATE", gColor, smallPx);
        Draw(gx, row1, gate, d.lap > 0 ? text : blank, smallPx);
    }
    // Row 2: this lap's time, bigPx (gold for a moment when one ends; grey if it missed a gate), and
    // the live gap in a leaning tag (green ahead, red behind). A lap that ended over the finish line with
    // a gate missed: INVALID LAP TIME in amber for that moment, instead.
    const float row2 = l.y + U(22);
    const float mid2 = row2 + bigPx * 0.5f;
    const float left2 = LeftAt(mid2) + inset, right2 = RightAt(mid2) - insetRight;
    if (d.finished && !d.valid) {
        Draw(left2, std::round(row2 + (bigPx - tagPx * 1.2f) * 0.5f), "INVALID LAP TIME", amber, tagPx * 1.2f);
    } else {
        uint32_t curColor = d.current < 0 ? blank : text;
        if (d.finished)
            curColor = Rgba(255, 210, 90, 1.0f);
        else if (!d.valid)
            curColor = label;
        Draw(left2, row2, cur, curColor, bigPx);
        const bool pausedTag = d.paused && d.lap > 0 && !d.finished;
        const float tw = Wide(gap, tagPx), pad = U(8);
        const float bh = std::round(tagPx * 0.95f), bw = tw + 2 * pad;
        const float by = std::round(mid2 - bh * 0.5f), bx = std::round(right2 - bw + kWidgetLean * bh * 0.5f);
        uint32_t back = Rgba(255, 255, 255, 0.08f), fore = blank;
        if (pausedTag) {
            fore = text;
        } else if (d.haveGap && d.gap < 0) {
            back = Rgba(60, 200, 110, 0.28f);
            fore = Rgba(120, 240, 160, 1.0f);
        } else if (d.haveGap && d.gap > 0) {
            back = Rgba(230, 60, 60, 0.28f);
            fore = Rgba(255, 130, 130, 1.0f);
        } else if (d.haveGap) {
            fore = text;
        }
        LeanRect(bx - kWidgetLean * bh * 0.5f, by, bw, bh, kWidgetLean, back, back);
        Draw(bx + pad, std::round(mid2 - tagPx * 0.5f), gap, fore, tagPx);
    }
    // Row 3: PACE 1:01.80 ... BEST 1:01.26.
    const float row3 = l.y + U(57);
    const float left3 = LeftAt(row3 + smallPx * 0.5f) + inset, right3 = RightAt(row3 + smallPx * 0.5f) - insetRight;
    Draw(left3, row3, "PACE", label, smallPx);
    Draw(left3 + Wide("PACE ", smallPx), row3, pace, d.predicted < 0 ? blank : text, smallPx);
    {
        const float bw = Wide(best, smallPx), bx = right3 - bw;
        Draw(bx - Wide("BEST ", smallPx), row3, "BEST", label, smallPx);
        Draw(bx, row3, best, d.best < 0 ? blank : text, smallPx);
    }
    // The pin, while the mouse is over it (or it's being dragged).
    if (hover) {
        RoundedRect(l.pinX, l.pinY, l.pin, l.pin, std::round(0.2f * l.pin), Rgba(10, 12, 16, 0.72f));
        const bool pinHot = Inside(l.pinX, l.pinY, l.pin, l.pin);
        const uint32_t pinColor = g_timerPlace.pinned ? Rgba(255, 196, 64, 1.0f) : (pinHot ? Rgba(255, 255, 255, 1.0f) : Rgba(200, 202, 210, 1.0f));
        PinIcon(l.pinX, l.pinY, l.pin, g_timerPlace.pinned, pinColor);
    }
    DrawBatch(width, height);
    RestoreState(saved);
}

// ---- The speedometer (Config::speedometer) -------------------------------------------------------
// A card in the lap timer's look, in the menu's colours:
//     GEAR  |   MPH
//      3    |    39
//     [|||||||||||.........]     the revs, lit in the menu's colour; flashing red on the rev limiter
// The speed is your rider's as it moves (postfx::RiderSpeed); the revs and gear the game's recording's
// (gamertags::Engine) - written about every 0.125 s, so played back a moment behind on a clock of their
// own, smoothly. Watching a race: the followed rider's. Moved, resized and pinned as the lap timer is.
LapTimerPlace    g_speedoPlace;
bool             g_speedoPlaceLoaded = false;
TimerDrag        g_speedoDrag;
KeyState         g_speedoMouse;
std::atomic<int> g_speedoHot[4] = { 0, 0, 0, 0 };

struct SpeedoEngine {
    std::vector<gamertags::EngineState> states;
    std::string bike;
    unsigned    version = 0;
    double      gotAt = -1e9;   // when new states last came in
    std::deque<std::pair<double, double>> behind;  // (when, how far the newest state was behind the clock, ticks): the last 3 s
    double      play = -1;      // the recording's tick shown
    double      frameAt = -1;
    unsigned    seenTick = 0;   // (the states looked at for the limiter so far)
    // The rev limiter, learnt: where the revs sit flat (six states or more within 0.4%), twice or more.
    std::string limiterBike;
    std::map<int, int> flats;   // revs / 100 -> how often they sat flat there
    double      runFrom = 0;
    int         runLength = 0;
    double      limiter = 0;
    float       speed = 0;      // shown (eased)
    // The game's gear picture as it's drawn (GameShifterKey): which gear each of its keys shows, learnt
    // against the recording's gear while both hold still; once sure, the gear is shown from the picture at
    // once (the recording's is ~0.1 s behind: the game writes it in bunches).
    struct GearPicture { int gear = -1, agree = 0, disagree = 0; };
    std::map<unsigned long long, GearPicture> pictures;
    std::deque<std::pair<double, unsigned long long>> keys;  // (when, the picture's key; 0 not drawn): the last 1.5 s
    int         toldPicture = 0;
};
SpeedoEngine g_speedo;
constexpr int kGearPictureSure = 20;  // (frames of agreement before a picture's gear is believed)

// Learns which gear the game's gear picture shows (see SpeedoEngine::pictures), and the gear it shows now
// (-1: not drawn, or not learnt yet).
int SpeedoPictureGear(double now)
{
    SpeedoEngine& e = g_speedo;
    unsigned long long key = 0;
    if (!GameShifterKey(key))
        key = 0;
    e.keys.emplace_back(now, key);
    while (!e.keys.empty() && now - e.keys.front().first > 1.5)
        e.keys.pop_front();
    // The recording's newest gear, the same for its last 0.4 s, and the picture the same over the last 0.8 s
    // (the newest state is from up to ~0.3 s ago): the picture shows that gear.
    if (key != 0 && !e.states.empty() && now - e.gotAt < 0.5 && e.keys.front().first < now - 0.8) {
        const int gear = e.states.back().gear;
        bool still = true;
        for (auto it = e.states.rbegin(); it != e.states.rend() && it->tick + 51u >= e.states.back().tick; ++it)
            still = still && it->gear == gear;
        double last = now;
        for (auto it = e.keys.rbegin(); it != e.keys.rend() && still && it->first >= now - 0.8; ++it) {
            still = it->second == key && last - it->first < 0.1;
            last = it->first;
        }
        if (still && e.states.front().tick + 51u <= e.states.back().tick) {
            if (e.pictures.size() > 64)
                e.pictures.clear();  // (keys that never repeat: something in the picture's draw that keeps changing)
            SpeedoEngine::GearPicture& p = e.pictures[key];
            if (p.agree == 0 || p.gear == gear) {
                p.gear = gear;
                ++p.agree;
                if (p.agree == kGearPictureSure && p.disagree == 0 && e.toldPicture < 6) {
                    ++e.toldPicture;
                    Log("speedometer: the game's gear picture learnt for gear %d (%zu learnt or learning)", gear, e.pictures.size());
                }
            } else if (++p.disagree >= 5) {
                p = SpeedoEngine::GearPicture{};  // (not one gear's after all: learnt again)
            }
        }
    }
    if (key == 0)
        return -1;
    // (Believed only once two of its keys are known to show two gears: a picture whose key doesn't change with
    // the gear would show the old gear after a shift.)
    const auto Sure = [](const SpeedoEngine::GearPicture& p) { return p.agree >= kGearPictureSure && p.disagree == 0; };
    const auto found = e.pictures.find(key);
    if (found == e.pictures.end() || !Sure(found->second))
        return -1;
    for (const auto& other : e.pictures)
        if (other.first != key && Sure(other.second) && other.second.gear != found->second.gear)
            return found->second.gear;
    return -1;
}

// The revs' top before a bike's own is seen: a 450's 24000, the rest 28000 (a 250F's).
double DefaultLimiter(const std::string& bike)
{
    return bike.find("450") != std::string::npos ? 24000.0 : 28000.0;
}

void SpeedoLearn(double revs)
{
    SpeedoEngine& e = g_speedo;
    if (e.runLength > 0 && std::fabs(revs - e.runFrom) <= 0.004 * e.runFrom) {
        ++e.runLength;
        return;
    }
    if (e.runLength >= 6 && e.runFrom > 8000.0) {
        const int at = static_cast<int>(std::lround(e.runFrom / 100.0));
        int& n = e.flats[at];
        ++n;
        // (The highest place it sat flat twice: the limiter - a cruise at even revs is never so exact again.)
        if (n >= 2 && at * 100.0 > e.limiter * 0.99 - 1.0) {
            if (std::fabs(at * 100.0 - e.limiter) > 150.0)
                Log("speedometer: the rev limiter of %s learnt at %d (it sat there %d times)", e.limiterBike.c_str(), at * 100, n);
            e.limiter = at * 100.0;
        }
    }
    e.runFrom = revs;
    e.runLength = 1;
}

// The revs (as recorded) and gear (0 neutral, -1 not known) to show now; false: none known.
bool SpeedoEngineNow(double now, double& revs, int& gear)
{
    SpeedoEngine& e = g_speedo;
    std::vector<gamertags::EngineState> fresh;
    std::string bike;
    const double tickNow = now * 128.0;
    if (gamertags::Engine(fresh, bike, e.version)) {
        if (!fresh.empty()) {
            e.gotAt = now;
            e.behind.emplace_back(now, tickNow - fresh.back().tick);
        }
        if (bike != e.limiterBike) {
            e.limiterBike = bike;
            e.flats.clear();
            e.runLength = 0;
            e.limiter = DefaultLimiter(bike);
            e.play = -1;
        }
        for (const gamertags::EngineState& s : fresh)
            if (s.tick > e.seenTick || e.seenTick > s.tick + 1280u) {
                e.seenTick = s.tick;
                SpeedoLearn(s.revs);
            }
        e.states.swap(fresh);
    }
    while (!e.behind.empty() && now - e.behind.front().first > 3.0)
        e.behind.pop_front();
    const double dt = e.frameAt < 0 ? 0.0 : Clamp(now - e.frameAt, 0.0, 0.1);
    e.frameAt = now;
    if (e.states.empty() || now - e.gotAt > 3.0 || e.behind.empty())
        return false;
    // The clock: as far behind as the file has been at least, lately, and a little more - steady, while the
    // states come in bunches. (Eased to it; past what's there, held at the newest.)
    double least = 1e18;
    for (const auto& b : e.behind)
        least = std::min(least, b.second);
    const double target = tickNow - least - 0.04 * 128.0;
    if (e.play < 0 || std::fabs(target - e.play) > 96.0)
        e.play = target;
    else
        e.play += dt * 128.0 + (target - e.play - dt * 128.0) * std::min(1.0, dt * 3.0);
    const double at = Clamp(e.play, static_cast<double>(e.states.front().tick), static_cast<double>(e.states.back().tick));
    size_t k = 0;
    while (k + 1 < e.states.size() && e.states[k + 1].tick <= at)
        ++k;
    const gamertags::EngineState& a = e.states[k];
    const gamertags::EngineState& b = e.states[std::min(k + 1, e.states.size() - 1)];
    const double f = b.tick > a.tick ? Clamp((at - a.tick) / static_cast<double>(b.tick - a.tick), 0.0, 1.0) : 0.0;
    revs = a.revs + (b.revs - a.revs) * f;
    // The gear: the game's picture of it as drawn, once learnt; else the newest the recording has (not played
    // back behind it as the revs are: a gear change shows as soon as it's known).
    const int pictured = SpeedoPictureGear(now);
    gear = pictured >= 0 ? pictured : e.states.back().gear;
    return true;
}

TimerLayout LayOutSpeedo(int width, int height)
{
    TimerLayout l;
    const float ui = Clamp(height / 1080.0f, 0.6f, 2.0f);
    l.u = ui * static_cast<float>(g_speedoPlace.size);
    l.w = std::round(212.0f * l.u);  // (its sides lean: kWidgetLean)
    l.h = std::round(92.0f * l.u);
    l.pin = std::round(std::fmax(14.0f * ui, 20.0f * l.u));
    const float maxX = std::fmax(0.0f, width - l.w - l.pin - 4.0f * ui), maxY = std::fmax(0.0f, height - l.h);
    l.x = std::round(Clamp(static_cast<float>(g_speedoPlace.x) * width, 0.0f, maxX));
    l.y = std::round(Clamp(static_cast<float>(g_speedoPlace.y) * height, 0.0f, maxY));
    l.pinX = l.x + l.w + std::round(4.0f * ui);
    l.pinY = l.y;
    return l;
}

void SpeedometerFrame(HWND window, double now)
{
    const Config& cfg = GetConfig();
    gamertags::FeedEngine(cfg.speedometer);
    const auto NotHot = [] {
        for (auto& v : g_speedoHot)
            v = 0;
    };
    static double hiddenSince = -1.0;
    const bool hide = !SceneOnScreen() || GameMenuPageShown();
    if (!hide)
        hiddenSince = -1.0;
    else if (hiddenSince < 0.0)
        hiddenSince = now;
    if (!cfg.speedometer || (hide && now - hiddenSince >= 0.25)) {
        NotHot();
        g_speedoDrag = TimerDrag{};
        return;
    }
    RECT client;
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
        return;
    const int width = client.right, height = client.bottom;
    const float scale = std::round(Clamp(std::fmin(height / 1080.0f, width / 1440.0f), 0.6f, 2.0f) * 20.0f) / 20.0f;  // (as the menu's)
    if (!g_speedoPlaceLoaded) {
        g_speedoPlace = ReadSpeedometerPlace();
        g_speedoPlaceLoaded = true;
    }
    SubclassWindow(window);
    SavedState saved;
    SaveState(saved);
    if (!EnsureResources(scale)) {
        RestoreState(saved);
        return;
    }
    // The mouse: dragging, resizing, the pin (as the lap timer's).
    TimerLayout l = LayOutSpeedo(width, height);
    float mx = -1, my = -1;
    const bool cursor = GameHasFocus() && GameCursorPos(mx, my) && mx >= 0 && my >= 0 && mx < width && my < height;
    const bool wasDown = g_speedoMouse.down;
    PollKey(g_speedoMouse, VK_LBUTTON, false, now);
    const bool down = g_speedoMouse.down, pressed = down && !wasDown, released = !down && wasDown;
    const auto Inside = [&](float x, float y, float w, float h) { return cursor && mx >= x && mx < x + w && my >= y && my < y + h; };
    const float grip = std::round(0.8f * l.pin);
    if (pressed && Inside(l.pinX, l.pinY, l.pin, l.pin)) {
        g_speedoPlace.pinned = !g_speedoPlace.pinned;
        WriteSpeedometerPlace(g_speedoPlace);
        Log("speedometer: %s", g_speedoPlace.pinned ? "pinned" : "unpinned");
    } else if (pressed && !g_speedoPlace.pinned && Inside(l.x + l.w - grip, l.y + l.h - grip, grip, grip)) {
        g_speedoDrag.resizing = true;
        g_speedoDrag.grabFromLeft = std::fmax(8.0f, mx - l.x);
        g_speedoDrag.startSize = static_cast<float>(g_speedoPlace.size);
    } else if (pressed && !g_speedoPlace.pinned && Inside(l.x, l.y, l.w, l.h)) {
        g_speedoDrag.dragging = true;
        g_speedoDrag.grabX = mx - l.x;
        g_speedoDrag.grabY = my - l.y;
    }
    if (down && cursor && g_speedoDrag.dragging) {
        g_speedoPlace.x = Clamp((mx - g_speedoDrag.grabX) / width, 0.0f, 1.0f);
        g_speedoPlace.y = Clamp((my - g_speedoDrag.grabY) / height, 0.0f, 1.0f);
    } else if (down && cursor && g_speedoDrag.resizing) {
        g_speedoPlace.size = Clamp(g_speedoDrag.startSize * std::fmax(8.0f, mx - l.x) / g_speedoDrag.grabFromLeft, 0.4f, 4.0f);
    }
    if (released || !down) {
        if (g_speedoDrag.dragging || g_speedoDrag.resizing)
            WriteSpeedometerPlace(g_speedoPlace);
        g_speedoDrag = TimerDrag{};
    }
    l = LayOutSpeedo(width, height);
    const bool busy = g_speedoDrag.dragging || g_speedoDrag.resizing;
    const bool hover = busy || Inside(l.x, l.y, l.w, l.h) || Inside(l.pinX, l.pinY, l.pin, l.pin);
    g_speedoHot[0] = static_cast<int>(g_speedoPlace.pinned ? l.pinX : l.x);
    g_speedoHot[1] = static_cast<int>(g_speedoPlace.pinned ? l.pinY : l.y);
    g_speedoHot[2] = static_cast<int>(g_speedoPlace.pinned ? (hover ? l.pin : 0) : l.pinX + l.pin - l.x);
    g_speedoHot[3] = static_cast<int>(g_speedoPlace.pinned ? l.pin : l.h);

    // What it says: the speed (eased a touch: your rider's movement, frame to frame), the gear, the revs.
    double mps = 0;
    const bool haveSpeed = postfx::RiderSpeed(mps);
    double revs = 0;
    int gear = -1;
    const bool haveEngine = SpeedoEngineNow(now, revs, gear);
    double limiter = g_speedo.limiter > 0 ? g_speedo.limiter : 24000.0;
    // (For tests: MXCAM_TEST_SPEEDO=speed m/s,gear,revs as a share of the limiter.)
    static const std::string test = [] {
        char text[48] = "";
        return GetEnvironmentVariableA("MXCAM_TEST_SPEEDO", text, sizeof text) > 0 ? std::string(text) : std::string();
    }();
    bool engineShown = haveEngine;
    if (!test.empty()) {
        double share = 0;
        char* next = nullptr;
        mps = std::strtod(test.c_str(), &next);
        if (next && *next == ',')
            gear = static_cast<int>(std::strtol(next + 1, &next, 10));
        if (next && *next == ',')
            share = std::strtod(next + 1, nullptr);
        limiter = 24000.0;
        revs = share * limiter;
        engineShown = true;
        g_speedo.speed = static_cast<float>(mps);
    }
    {
        static double easedAt = -1;
        const double dt = easedAt < 0 ? 0.0 : Clamp(now - easedAt, 0.0, 0.1);
        easedAt = now;
        const double target = haveSpeed || !test.empty() ? mps : 0.0;
        g_speedo.speed += static_cast<float>((target - g_speedo.speed) * std::min(1.0, dt * 12.0));
    }
    const double shown = g_speedo.speed * (cfg.speedoUnits == 1 ? 3.6 : 2.236936);
    char speedText[8], gearText[4];
    snprintf(speedText, sizeof speedText, "%d", static_cast<int>(std::lround(std::max(0.0, shown))));
    if (!engineShown || gear < 0)
        snprintf(gearText, sizeof gearText, "-");
    else if (gear == 0)
        snprintf(gearText, sizeof gearText, "N");
    else
        snprintf(gearText, sizeof gearText, "%d", gear);

    g_batch.clear();
    g_keepRanges.clear();
    g_clips.clear();
    const float u = l.u;
    const auto U = [u](float v) { return std::round(v * u); };
    const uint32_t text = Rgba(236, 236, 240, 1.0f), label = Rgba(140, 142, 150, 1.0f), blank = Rgba(110, 112, 120, 1.0f);
    const auto Draw = [](float x, float top, const char* str, uint32_t color, float px) { WidgetText(kFontBoard, x, top, str, color, px); };
    const auto Wide = [](const char* str, float px) { return WidgetTextWidth(kFontBoard, str, px); };
    // The card (leaning forward, as the lap timer's), its front edge in the menu's colour.
    WidgetCard(l, u, hover && !g_speedoPlace.pinned, scale, grip);
    const auto LeftAt = [&](float y) { return l.x + kWidgetLean * (l.y + l.h - y); };
    const auto RightAt = [&](float y) { return l.x + l.w - kWidgetLean * (y - l.y); };
    const float inset = U(16), insetRight = U(13);
    const float smallPx = U(18), bigPx = U(54);
    // On the rev limiter: the gear red (steady), the shift lights all flashing red.
    const bool limit = engineShown && revs >= limiter * 0.985;
    const uint32_t limitRed = Rgba(255, 36, 36, 1.0f);
    // The gear, GEAR over it, at the left (a column leaning with the card); the units over the speed, big,
    // at the right.
    {
        const float colTop = l.y + U(8), colBottom = colTop + U(56), colW = U(50);
        const float xb = LeftAt(colBottom) + inset;
        const auto MidAt = [&](float y) { return xb + kWidgetLean * (colBottom - y) + colW * 0.5f; };
        // (As big as the units and the speed, on their lines.)
        const float labelY = l.y + U(5), gearY = l.y + U(13);
        Draw(std::round(MidAt(labelY + smallPx * 0.5f) - Wide("GEAR", smallPx) * 0.5f), labelY, "GEAR", label, smallPx);
        Draw(std::round(MidAt(gearY + bigPx * 0.5f) - Wide(gearText, bigPx) * 0.5f), gearY, gearText,
             !(engineShown && gear >= 0) ? blank : limit ? limitRed : text, bigPx);
    }
    {
        const char* units = cfg.speedoUnits == 1 ? "KM/H" : "MPH";
        const float unitsY = l.y + U(5), speedY = l.y + U(13);
        const float r1 = RightAt(unitsY + smallPx * 0.5f) - insetRight, r2 = RightAt(speedY + bigPx * 0.5f) - insetRight;
        Draw(std::round(r1 - Wide(units, smallPx)), unitsY, units, kAccentHot, smallPx);
        Draw(std::round(r2 - Wide(speedText, bigPx)), speedY, speedText, haveSpeed || !test.empty() ? text : blank, bigPx);
    }
    // The revs: a row of leaning shift lights lit as far as they go, green to yellow to red along the row
    // (their own colours, not the menu's); all of them flashing red, fast, on the limiter. (The last lit
    // one lit as far as its share.)
    {
        const auto ShiftLight = [](float t) {
            const auto Mix = [](int a, int b, float s) { return static_cast<int>(std::lround(a + (b - a) * s)); };
            if (t < 0.5f) {  // green to yellow
                const float s = t / 0.5f;
                return Rgba(Mix(40, 255, s), Mix(214, 210, s), Mix(72, 40, s), 1.0f);
            }
            const float s = (t - 0.5f) / 0.5f;  // yellow to red
            return Rgba(255, Mix(210, 34, s), Mix(40, 34, s), 1.0f);
        };
        constexpr int kBlocks = 18;
        const float barH = U(10), barY = l.y + l.h - U(8) - barH, gap = std::fmax(1.0f, U(3));
        const float left = LeftAt(barY + barH) + inset, right = RightAt(barY + barH) - insetRight - kWidgetLean * barH;
        const float blockW = (right - left - gap * (kBlocks - 1)) / kBlocks;
        const double share = engineShown ? Clamp(revs / limiter, 0.0, 1.0) : 0.0;
        const bool flashOn = std::fmod(now * 14.0, 1.0) < 0.5;  // (7 times a second)
        const uint32_t unlit = Rgba(255, 255, 255, 0.10f);
        for (int i = 0; i < kBlocks; ++i) {
            const float bx = left + i * (blockW + gap);
            const float lit = static_cast<float>(Clamp(share * kBlocks - i, 0.0, 1.0));
            LeanRect(bx, barY, blockW, barH, kWidgetLean, unlit, unlit);
            if (lit <= 0.0f)
                continue;
            uint32_t color;
            if (limit)
                color = flashOn ? limitRed : Rgba(255, 36, 36, 0.18f);
            else
                color = ShiftLight(static_cast<float>(i) / (kBlocks - 1));
            color = (color & 0x00FFFFFFu) | static_cast<uint32_t>(((color >> 24) & 0xFF) * lit + 0.5f) << 24;
            LeanRect(bx, barY, blockW, barH, kWidgetLean, color, color);
        }
    }
    if (hover) {
        RoundedRect(l.pinX, l.pinY, l.pin, l.pin, std::round(0.2f * l.pin), Rgba(10, 12, 16, 0.72f));
        const bool pinHot = Inside(l.pinX, l.pinY, l.pin, l.pin);
        const uint32_t pinColor = g_speedoPlace.pinned ? Rgba(255, 196, 64, 1.0f) : (pinHot ? Rgba(255, 255, 255, 1.0f) : Rgba(200, 202, 210, 1.0f));
        PinIcon(l.pinX, l.pinY, l.pin, g_speedoPlace.pinned, pinColor);
    }
    DrawBatch(width, height);
    RestoreState(saved);
}

// ---- The standings (Config::standings, standings.h) ---------------------------------------------
// Three skins (Config::standingsSkin): see-through, Monster Energy Supercross, Top of the Moto. The two
// broadcast ones share a layout: the logo (now and then this mod's credit), LIVE: and the race's clock,
// the columns (BEHIND LEADER, INTERVAL / BEST LAP), then the rows - the place, the number on a tag with
// its maker's strip, the maker's logo, the name, the gap. Moved, resized and pinned as the lap timer is.
LapTimerPlace g_boardPlace;
bool          g_boardPlaceLoaded = false;
TimerDrag     g_boardDrag;
KeyState      g_boardMouse;
std::atomic<int> g_standingsHot[4] = { 0, 0, 0, 0 };

// A bike maker's colour (standings::Maker), for its rider's arrow.
uint32_t MakerColour(int maker)
{
    static const uint32_t kColours[] = {
        Rgba(150, 152, 160, 1.0f),  // not known
        Rgba(255, 106, 0, 1.0f),    // KTM
        Rgba(230, 0, 18, 1.0f),     // Honda (pure red)
        Rgba(24, 84, 220, 1.0f),    // Yamaha
        Rgba(82, 200, 34, 1.0f),    // Kawasaki
        Rgba(255, 214, 0, 1.0f),    // Suzuki
        Rgba(236, 238, 244, 1.0f),  // Husqvarna
        Rgba(204, 0, 34, 1.0f),     // GasGas
        Rgba(0, 166, 226, 1.0f),    // TM
        Rgba(232, 36, 44, 1.0f),    // Beta
        Rgba(0, 88, 176, 1.0f),     // Sherco
        Rgba(196, 198, 206, 1.0f),  // Triumph
        Rgba(250, 42, 85, 1.0f),    // Ducati (#FA2A55, red-pink: told apart from Honda's)
        Rgba(217, 39, 29, 1.0f),    // Fantic (its logo's red)
        Rgba(214, 160, 76, 1.0f),   // Stark (its logo's gold)
    };
    return maker >= 0 && maker < static_cast<int>(sizeof kColours / sizeof kColours[0]) ? kColours[maker] : kColours[0];
}

// A rider's bike maker's arrow beside its number's tag (x: the tag's right edge plus the gap; top, height:
// the tag's own, as drawn): pointing right, its point on the tag's exact middle and 60% of its height - the
// user: centred on the box (taller, nearly the box's height and off the box's middle by the rounding, it
// read as lined up with the box's top).
void MakerArrow(float x, float top, float height, uint32_t colour)
{
    const float middle = top + height * 0.5f, half = std::round(height * 0.3f), across = std::round(height * 0.38f);
    const float uv = 4.0f / kAtlasSize;  // (the atlas's solid block)
    const Vertex a{ x, middle - half, uv, uv, colour }, b{ x + across, middle, uv, uv, colour }, c{ x, middle + half, uv, uv, colour };
    g_batch.insert(g_batch.end(), { a, b, c });
}

// ---- Racing flags (Config::racingFlags) -----------------------------------------------------------------
// The card for the flag waved (RacingFlagsWaving): yellow, white or checkered. Moved, resized and pinned as
// the lap timer is - all of them at once. With no flag up there's nothing to take hold of, so while the mouse
// is moving a faint outline shows where it goes (FLAGS), to drag.
LapTimerPlace g_flagsPlace;
bool          g_flagsPlaceLoaded = false;
bool          g_flagsPlacing = false;  // (just turned on: shown, to be dragged into place, till its pin is clicked)

void StartFlagsPlacing()
{
    if (!g_flagsPlaceLoaded) {
        g_flagsPlace = ReadFlagsPlace();
        g_flagsPlaceLoaded = true;
    }
    g_flagsPlacing = true;
    g_flagsPlace.pinned = false;
    Log("racing flags: turned on - to be placed (dragged, then the pin clicked)");
}
TimerDrag     g_flagsDrag;
KeyState      g_flagsMouse;
std::atomic<int> g_flagsHot[4] = { 0, 0, 0, 0 };

void BuildRacingFlag(float x, float y, float w, float h, float edge, unsigned bit)
{
    Rect(x - edge, y - edge, w + 2 * edge, h + 2 * edge, Rgba(18, 18, 20, 0.95f));
    if (bit == kFlagCheckered) {
        constexpr int kAcross = 6, kDown = 4;
        for (int j = 0; j < kDown; ++j)
            for (int i = 0; i < kAcross; ++i) {
                const float x0 = std::round(x + w * i / kAcross), x1 = std::round(x + w * (i + 1) / kAcross);
                const float y0 = std::round(y + h * j / kDown), y1 = std::round(y + h * (j + 1) / kDown);
                Rect(x0, y0, x1 - x0, y1 - y0, (i + j) % 2 ? Rgba(16, 16, 18, 1.0f) : Rgba(245, 245, 245, 1.0f));
            }
    } else {
        Rect(x, y, w, h, bit == kFlagWhite ? Rgba(245, 245, 245, 1.0f) : Rgba(252, 212, 0, 1.0f));
    }
}

void RacingFlagsFrame(HWND window, double now)
{
    const unsigned flags = RacingFlagsWaving();
    const auto NotHot = [] {
        for (auto& v : g_flagsHot)
            v = 0;
    };
    if (!GetConfig().racingFlags || !SceneOnScreen() || GameMenuOverScene()) {
        NotHot();
        g_flagsDrag = TimerDrag{};
        return;
    }
    RECT client;
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
        return;
    const int width = client.right, height = client.bottom;
    if (!g_flagsPlaceLoaded) {
        g_flagsPlace = ReadFlagsPlace();
        g_flagsPlaceLoaded = true;
    }
    // Its place: the card (54 x 81 at 1080 high, times its size), its pin beside it.
    const float ui = Clamp(height / 1080.0f, 0.6f, 2.0f);
    float x = 0, y = 0, w = 0, h = 0, pin = 0, pinX = 0, pinY = 0, edge = 0;
    const auto Lay = [&] {
        const float u = height / 1080.0f * static_cast<float>(g_flagsPlace.size);
        h = std::round(54 * u);
        w = std::round(h * 1.5f);
        edge = std::fmax(1.0f, std::round(3 * u));
        pin = std::round(std::fmax(14.0f * ui, 20.0f * u));
        const float maxX = std::fmax(0.0f, width - w - pin - 4.0f * ui), maxY = std::fmax(0.0f, height - h);
        x = std::round(Clamp(static_cast<float>(g_flagsPlace.x) * width, 0.0f, maxX));
        y = std::round(Clamp(static_cast<float>(g_flagsPlace.y) * height, 0.0f, maxY));
        pinX = x + w + std::round(4.0f * ui);
        pinY = y;
    };
    Lay();
    // The mouse: dragging the card (or the outline), its corner to resize, the pin.
    float mx = -1, my = -1;
    const bool cursor = GameHasFocus() && GameCursorPos(mx, my) && mx >= 0 && my >= 0 && mx < width && my < height;
    static float lastMx = -1, lastMy = -1;
    static double movedAt = -1e9;
    if (cursor && (mx != lastMx || my != lastMy)) {
        movedAt = now;
        lastMx = mx;
        lastMy = my;
    }
    const bool busy0 = g_flagsDrag.dragging || g_flagsDrag.resizing;
    const bool ghost = !flags && (g_flagsPlacing || busy0 || (cursor && now - movedAt < 3.0 && !HideGameOverlayNow(true)));  // (nothing up: where it goes)
    const bool shown = flags || ghost;
    const auto Inside = [&](float ax, float ay, float aw, float ah) { return cursor && mx >= ax && mx < ax + aw && my >= ay && my < ay + ah; };
    const bool wasDown = g_flagsMouse.down;
    PollKey(g_flagsMouse, VK_LBUTTON, false, now);
    const bool down = g_flagsMouse.down, pressed = down && !wasDown, released = !down && wasDown;
    const float grip = std::round(0.8f * pin);
    if (shown) {
        if (pressed && Inside(pinX, pinY, pin, pin)) {
            g_flagsPlace.pinned = !g_flagsPlace.pinned;
            WriteFlagsPlace(g_flagsPlace);
            Log("racing flags: %s", g_flagsPlace.pinned ? "pinned" : "unpinned");
            if (g_flagsPlace.pinned && g_flagsPlacing) {
                g_flagsPlacing = false;
                Log("racing flags: placed at %.3f %.3f (size %.2f)", g_flagsPlace.x, g_flagsPlace.y, g_flagsPlace.size);
            }
        } else if (pressed && !g_flagsPlace.pinned && Inside(x + w - grip, y + h - grip, grip, grip)) {
            g_flagsDrag.resizing = true;
            g_flagsDrag.grabFromLeft = std::fmax(8.0f, mx - x);
            g_flagsDrag.startSize = static_cast<float>(g_flagsPlace.size);
        } else if (pressed && !g_flagsPlace.pinned && Inside(x, y, w, h)) {
            g_flagsDrag.dragging = true;
            g_flagsDrag.grabX = mx - x;
            g_flagsDrag.grabY = my - y;
        }
    }
    if (down && cursor && g_flagsDrag.dragging) {
        g_flagsPlace.x = Clamp((mx - g_flagsDrag.grabX) / width, 0.0f, 1.0f);
        g_flagsPlace.y = Clamp((my - g_flagsDrag.grabY) / height, 0.0f, 1.0f);
    } else if (down && cursor && g_flagsDrag.resizing) {
        g_flagsPlace.size = Clamp(g_flagsDrag.startSize * std::fmax(8.0f, mx - x) / g_flagsDrag.grabFromLeft, 0.4f, 4.0f);
    }
    if (released || !down) {
        if (g_flagsDrag.dragging || g_flagsDrag.resizing)
            WriteFlagsPlace(g_flagsPlace);
        g_flagsDrag = TimerDrag{};
    }
    Lay();
    const bool busy = g_flagsDrag.dragging || g_flagsDrag.resizing;
    const bool hover = shown && (busy || Inside(x, y, w, h) || Inside(pinX, pinY, pin, pin));
    // (Its presses kept from the game: the card's area and its pin - pinned, the pin alone.)
    if (!shown) {
        NotHot();
    } else {
        g_flagsHot[0] = static_cast<int>(g_flagsPlace.pinned ? pinX : x);
        g_flagsHot[1] = static_cast<int>(g_flagsPlace.pinned ? pinY : y);
        g_flagsHot[2] = static_cast<int>(g_flagsPlace.pinned ? (hover ? pin : 0) : pinX + pin - x);
        g_flagsHot[3] = static_cast<int>(g_flagsPlace.pinned ? pin : h);
    }
    if (!shown)
        return;
    const float scale = std::round(Clamp(std::fmin(height / 1080.0f, width / 1440.0f), 0.6f, 2.0f) * 20.0f) / 20.0f;  // (as the menu's)
    SubclassWindow(window);
    SavedState saved;
    SaveState(saved);
    if (EnsureResources(scale)) {
        g_batch.clear();
        g_keepRanges.clear();
        g_clips.clear();
        if (flags) {
            for (unsigned bit : { kFlagCheckered, kFlagWhite, kFlagYellow })
                if (flags & bit) {
                    BuildRacingFlag(x, y, w, h, edge, bit);
                    break;  // (one at a time: the newest)
                }
        } else {
            // Where it goes: a faint card, FLAGS on it (being placed: DRAG ME, and what to do under it).
            RoundedRect(x, y, w, h, std::round(0.08f * h), Rgba(12, 13, 17, g_flagsPlacing ? 0.7f : 0.45f));
            const char* label = g_flagsPlacing ? "DRAG ME" : "FLAGS";
            if (g_flagsPlacing) {
                const char* hint = "Drag the flags where you want them, then click the pin";
                const float hk = g_fonts[kFontSection].lineHeight > 0 ? std::round(15.0f * ui) / g_fonts[kFontSection].lineHeight : 1.0f;
                const float hw = TextWidthAt(kFontSection, hint, hk), pad = std::round(6.0f * ui);
                const float hx = std::round(Clamp(x, 0.0f, std::fmax(0.0f, width - hw - 2 * pad)));
                const float hy = std::round(y + h + 8.0f * ui);
                RoundedRect(hx, hy, hw + 2 * pad, std::round(15.0f * ui) + 2 * pad, std::round(4.0f * ui), Rgba(12, 13, 17, 0.8f));
                TextScaled(kFontSection, hx + pad, hy + pad, hint, Rgba(255, 255, 255, 0.95f), hk);
            }
            const float k = g_fonts[kFontSection].lineHeight > 0 ? std::round(0.26f * h) / g_fonts[kFontSection].lineHeight : 1.0f;
            const float tw = TextWidthAt(kFontSection, label, k);
            TextScaled(kFontSection, std::round(x + (w - tw) * 0.5f), std::round(y + (h - 0.26f * h) * 0.5f), label,
                       Rgba(255, 255, 255, 0.65f), k);
        }
        if (hover || ghost) {
            const float t = std::fmax(1.0f, std::round(scale));
            const uint32_t line = Rgba(255, 255, 255, hover ? 0.45f : 0.25f);
            Rect(x, y, w, t, line);
            Rect(x, y + h - t, w, t, line);
            Rect(x, y, t, h, line);
            Rect(x + w - t, y, t, h, line);
            if (!g_flagsPlace.pinned) {  // (the resizing corner)
                const float gx = x + w, gy = y + h;
                for (int i = 1; i <= 3; ++i) {
                    const float o = grip * (0.28f * i);
                    Segment(gx - o, gy - std::round(2 * t), gx - std::round(2 * t), gy - o, std::fmax(1.2f, t), Rgba(255, 255, 255, 0.5f));
                }
            }
            RoundedRect(pinX, pinY, pin, pin, std::round(0.2f * pin), Rgba(10, 12, 16, 0.72f));
            const bool pinHot = Inside(pinX, pinY, pin, pin);
            const uint32_t pinColor = g_flagsPlace.pinned ? Rgba(255, 196, 64, 1.0f) : (pinHot ? Rgba(255, 255, 255, 1.0f) : Rgba(200, 202, 210, 1.0f));
            PinIcon(pinX, pinY, pin, g_flagsPlace.pinned, pinColor);
        }
        DrawBatch(width, height);
    }
    RestoreState(saved);
}

// ---- Standings popups (Config::standingsPopups) ------------------------------------------------------------
// A TV card for the HOLESHOT and each new FASTEST LAP of the race (queued by StandingsFrame from the board,
// drawn by PopupsFrame) in the standings skin's look: one at a time, 6 s each. Moved, resized and pinned as
// the racing flags are - placed first when turned on.
struct StandingsPopup {
    bool        holeshot = false;
    int         maker = 0;
    std::string number, name;
    double      lap = 0, queuedAt = 0, shownAt = -1;
};
std::vector<StandingsPopup> g_popups;
LapTimerPlace g_popupsPlace;
bool          g_popupsPlaceLoaded = false;
bool          g_popupsPlacing = false;  // (just turned on: shown, to be dragged into place, till its pin is clicked)
TimerDrag     g_popupsDrag;
KeyState      g_popupsMouse;
std::atomic<int> g_popupsHot[4] = { 0, 0, 0, 0 };

void StartPopupsPlacing()
{
    if (!g_popupsPlaceLoaded) {
        g_popupsPlace = ReadPopupsPlace();
        g_popupsPlaceLoaded = true;
    }
    g_popupsPlacing = true;
    g_popupsPlace.pinned = false;
    Log("standings popups: turned on - to be placed (dragged, then the pin clicked)");
}

// (For tests: MXCAM_TEST_STANDINGS=holeshot|fastest|final[:seconds] - a made-up race on the board, its popup
// (final: the board's FINAL LAP) held that far into its show; "board" alone, no popup.)
const std::string& TestStandings()
{
    static const std::string text = [] {
        char value[32] = "";
        return GetEnvironmentVariableA("MXCAM_TEST_STANDINGS", value, sizeof value) > 0 ? std::string(value) : std::string();
    }();
    return text;
}

// FINAL LAP on the standings: in the board's head for kFinalLapLasts once the leader starts the last lap
// (Config::standingsPopups) - in place of the broadcast skins' logo, the default's title. A band of the
// skin's colour wipes across, the words behind it; their fill lands white then turns the skin's colour,
// flashes off and on 4 times (the white outline round the letters staying), holds; the band wipes across
// again and the logo comes back behind it.
double g_finalLapAt = -1e9;
constexpr double kFinalLapLasts = 4.6;

// The words, their capitals inkPx tall on the line mid: centred on x, or starting there. t: into the show.
void FinalLapWords(float x, bool centred, float mid, float inkPx, float t, int skin)
{
    const bool sx = skin == 1, totm = skin == 2;
    const int fr = sx ? 70 : totm ? 240 : 255, fg = sx ? 140 : totm ? 30 : 196, fb = sx ? 225 : totm ? 30 : 90;
    const auto Mix = [](int a, int b, float k) { return static_cast<int>(a + (b - a) * Clamp(k, 0.0f, 1.0f) + 0.5f); };
    const float land = Clamp((t - 0.35f) / 0.35f, 0.0f, 1.0f);
    // (Off for the first half of each flash, a quick fade each way.)
    float fillA = 1.0f;
    const float phase = (t - 0.95f) / 0.42f;
    if (phase >= 0.0f && phase < 4.0f) {
        const float f = phase - std::floor(phase);
        fillA = f < 0.5f ? Clamp((std::fabs(f - 0.25f) - 0.19f) / 0.06f, 0.0f, 1.0f) : 1.0f;
    }
    const int r = Mix(255, fr, land), g = Mix(255, fg, land), b = Mix(255, fb, land);
    if (g_finalLapFill.valid && g_finalLapRing.valid && g_finalLapInk > 0) {
        const float k = inkPx / g_finalLapInk, w = std::round(g_finalLapFill.w * k), hh = std::round(g_finalLapFill.h * k);
        const float pad = (hh - inkPx) * 0.5f;  // (the outline's room round the ink, the same all round)
        const float x0 = std::round(centred ? x - w * 0.5f : x - pad), y0 = std::round(mid - hh * 0.5f);
        const auto Word = [&](const AtlasImage& m, float d, uint32_t c) {
            SlantedQuad(x0 + d, y0 + d, x0 + d + w, y0 + d + hh, m.u0, m.v0, m.u1, m.v1, c, 0.2f, mid + d);
        };
        const float d = std::fmax(1.0f, std::round(inkPx * 0.06f));
        Word(g_finalLapRing, d, Rgba(0, 0, 0, 0.5f));  // (a shadow under it)
        Word(g_finalLapFill, d, Rgba(0, 0, 0, 0.5f * fillA));
        Word(g_finalLapFill, 0, Rgba(r, g, b, fillA));
        Word(g_finalLapRing, 0, White(1.0f));
    } else {  // (Not made - the board's glyphs, flashing whole.)
        const float size = inkPx * 1.35f, k = g_fonts[kFontBoard].lineHeight > 0 ? size / g_fonts[kFontBoard].lineHeight : 1.0f;
        const float w = TextWidthAt(kFontBoard, "FINAL LAP", k);
        TextSlanted(kFontBoard, std::round(centred ? x - w * 0.5f : x), std::round(mid - size * 0.5f), "FINAL LAP",
                    Rgba(r, g, b, 0.35f + 0.65f * fillA), k, 0.2f);
    }
}

// The head's area (ax, ay, aw, ah) t seconds into FINAL LAP: what's normally there (old) and the words (words)
// either side of the band wiping across - outside the show, old alone.
template <class Old, class Words>
void FinalLapSwap(float t, float ax, float ay, float aw, float ah, float u, uint32_t accent, uint32_t accentDark, Old old, Words words)
{
    if (!(t >= 0.0f && t < static_cast<float>(kFinalLapLasts))) {
        old();
        return;
    }
    const auto Smooth = [](float a) { a = Clamp(a, 0.0f, 1.0f); return a * a * (3.0f - 2.0f * a); };
    constexpr float kSlant = 0.3f;
    const float lean = kSlant * ah, bandW = std::round(24.0f * u), outFor = 0.55f;
    const bool going = t >= static_cast<float>(kFinalLapLasts) - outFor;
    const float p = going ? Smooth((t - (static_cast<float>(kFinalLapLasts) - outFor)) / outFor) : Smooth(t / 0.45f);
    const float from = ax - bandW - lean, to = ax + aw;  // (the band's bottom left: wholly off to the left, to wholly off to the right)
    const float bl = from + (to - from) * p;
    const float seam = bl + (lean + bandW) * 0.5f;      // (inside the band at every height)
    const float pad = std::round(8.0f * u), L = ax - pad, R = ax + aw + pad;
    const auto Clipped = [&](auto draw, float x0, float x1, float y0, float h) {
        if (x1 <= x0)
            return;
        const size_t begin = g_batch.size();
        draw();
        if (g_batch.size() > begin)
            g_clips.push_back({ begin, g_batch.size(), x0, y0, x1 - x0, h });
    };
    const float cy = ay - pad, ch = ah + 2 * pad;
    if (!going) {
        Clipped(words, L, std::fmin(seam, R), cy, ch);
        if (p < 1.0f)
            Clipped(old, std::fmax(seam, L), R, cy, ch);
    } else {
        Clipped(old, L, std::fmin(seam, R), cy, ch);
        Clipped(words, std::fmax(seam, L), R, cy, ch);
    }
    // The band: a fading trail, the skin's colour, a white front edge; kept inside the area.
    if (p > 0.0f && p < 1.0f) {
        Clipped([&] {
            const float uv = 4.0f / kAtlasSize, top = ay, bottom = ay + ah;
            const auto Strip = [&](float x0, float x1, uint32_t c0, uint32_t c1) {
                const Vertex a{ x0, bottom, uv, uv, c0 }, b{ x1, bottom, uv, uv, c1 }, c{ x1 + lean, top, uv, uv, c1 }, d{ x0 + lean, top, uv, uv, c0 };
                g_batch.insert(g_batch.end(), { a, b, c, a, c, d });
            };
            const float trail = std::round(40.0f * u), edge = std::round(5.0f * u);
            Strip(bl - trail, bl, accent & 0x00FFFFFFu, (accent & 0x00FFFFFFu) | 0x80000000u);
            Strip(bl, bl + bandW - edge, accentDark, accent);
            Strip(bl + bandW - edge, bl + bandW, White(0.95f), White(0.95f));
        }, ax, ax + aw, ay, ah);
    }
}

void StandingsFrame(HWND window, double now)
{
    static double hiddenSince = -1.0;
    const bool hide = !SceneOnScreen() || GameMenuPageShown();
    if (!hide)
        hiddenSince = -1.0;
    else if (hiddenSince < 0.0)
        hiddenSince = now;
    const auto NotHot = [] {
        for (auto& v : g_standingsHot)
            v = 0;
    };
    // (Logged when what it shows changes: why it's gone, or how many riders it has.)
    static int lastState = -1;
    const auto Note = [](int state, const char* text, int riders) {
        if (state == lastState)
            return;
        lastState = state;
        Log(riders >= 0 ? "standings: %s (%d riders)" : "standings: %s", text, riders);
    };
    if (!GetConfig().standings || (hide && now - hiddenSince >= 0.25)) {
        if (!GetConfig().standings)
            Note(0, "off", -1);
        else
            Note(1, !SceneOnScreen() ? "hidden: the race isn't on the screen" : "hidden: a game menu is open", -1);
        NotHot();
        g_boardDrag = TimerDrag{};
        return;
    }
    // What it says (the board copied only when it has changed).
    static standings::Board board;
    static unsigned version = 0;
    bool have = standings::Current(board, version) && !board.rows.empty();
    const std::string& testBoard = TestStandings();  // (for tests: a made-up race on the board)
    if (!testBoard.empty()) {
        if (testBoard.compare(0, 5, "final") == 0) {
            const size_t colon = testBoard.find(':');
            g_finalLapAt = now - (colon != std::string::npos ? atof(testBoard.c_str() + colon + 1) : 2.0);
        }
        static const char* const kNames[] = { "Jordan Wells", "Max Carver", "Tyler Brooks", "Sam Reyes", "Cole Hartman" };
        static const char* const kNumbers[] = { "32", "7", "94", "51", "128" };
        static const int kMakers[] = { standings::kYamaha, standings::kHonda, standings::kKtm, standings::kKawasaki, standings::kGasGas };
        board = standings::Board{};
        board.lap = 3;
        board.laps = 8;
        board.clock = 95.0;
        board.phase = standings::kRunning;
        // ("many" in it: 14 riders, you 9th, the last one a lap down - for the pages and the relative view.)
        const bool many = testBoard.find("many") != std::string::npos;
        // ("makers" in it: one rider on each maker's bike, KTM first - every logo and colour.)
        const bool makers = testBoard.find("makers") != std::string::npos;
        const int riders = makers ? standings::kMakerCount - 1 : many ? 14 : 5;
        for (int i = 0; i < riders; ++i) {
            standings::Row r;
            r.name = kNames[i % 5];
            r.number = many && i >= 5 ? std::to_string(200 + i) : kNumbers[i % 5];
            r.maker = makers ? standings::kMakerCount - 1 - i : kMakers[i % 5];  // (Fantic first)
            r.slot = i;
            r.gap = i * 1.734;
            r.best = 61.2 + i * 0.4;
            r.you = i == (many ? 8 : 2);
            r.lapsDown = many && i == riders - 1 ? 1 : 0;
            board.rows.push_back(r);
        }
        have = true;
    }
    Note(have ? 3 : 2, have ? "shown" : "waiting for the race (no board)", have ? static_cast<int>(board.rows.size()) : -1);
    // Places gained or lost (the Monster and Top of the Moto skins show them: the row flashes green or red, and a green up
    // / red down arrow with how many takes the maker arrow's place for a moment). By rider slot; added up
    // while one is still showing. Not when riders came or went (everyone below would move) or most of the
    // order changed at once (a new race, a replay rewound).
    static int    lastPlace[256];
    static double moveAt[256];
    static int    moveBy[256];
    static unsigned seenVersion = ~0u;
    static size_t seenRiders = 0;
    static const bool movesCleared = [] {
        for (int s = 0; s < 256; ++s) {
            lastPlace[s] = -1;
            moveAt[s] = -100.0;
            moveBy[s] = 0;
        }
        return true;
    }();
    (void)movesCleared;
    if (!have) {
        for (int& p : lastPlace)
            p = -1;
        seenRiders = 0;
    } else if (version != seenVersion) {
        seenVersion = version;
        int changed = 0;
        for (size_t k = 0; k < board.rows.size(); ++k) {
            const int s = board.rows[k].slot;
            changed += s >= 0 && s < 256 && lastPlace[s] >= 0 && lastPlace[s] != static_cast<int>(k);
        }
        const bool moves = board.rows.size() == seenRiders && changed * 2 <= static_cast<int>(board.rows.size());
        for (size_t k = 0; k < board.rows.size(); ++k) {
            const int s = board.rows[k].slot;
            if (s < 0 || s >= 256)
                continue;
            const int was = lastPlace[s], place = static_cast<int>(k);
            if (moves && was >= 0 && was != place) {
                const int by = was - place;  // (up: more than 0)
                moveBy[s] = now - moveAt[s] < 3.5 && (moveBy[s] > 0) == (by > 0) ? moveBy[s] + by : by;
                moveAt[s] = now;
            }
            lastPlace[s] = place;
        }
        seenRiders = board.rows.size();
    }
    RECT client;
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
        return;
    const int width = client.right, height = client.bottom;
    const float scale = std::round(Clamp(std::fmin(height / 1080.0f, width / 1440.0f), 0.6f, 2.0f) * 20.0f) / 20.0f;
    if (!g_boardPlaceLoaded) {
        g_boardPlace = ReadStandingsPlace();
        g_boardPlaceLoaded = true;
    }
    SubclassWindow(window);
    SavedState saved;
    SaveState(saved);
    if (!EnsureResources(scale)) {
        RestoreState(saved);
        return;
    }
    // 10 riders at a time. Standings pages on and more than 10: the next 10 swipe in from the right every
    // 10 s (11-20, 21-30, ...), then the first 10 again, round and round.
    // RELATIVE (Config::standingsView): no pages - the riders round you (the rider watched, watching), up to
    // kAround ahead and behind; fewer ahead near the front, more behind then (and the other way at the back).
    constexpr int kPerPage = 10, kAround = 3;
    constexpr double kPageSeconds = 10.0, kSwipeSeconds = 0.45;
    const int total = have ? static_cast<int>(board.rows.size()) : 0;
    const bool relative = GetConfig().standingsView == 1;
    int youAt = -1;
    for (int k = 0; k < total && youAt < 0; ++k)
        if (board.rows[static_cast<size_t>(k)].you)
            youAt = k;
    const int perPage = relative ? 2 * kAround + 1 : kPerPage;
    const int pages = !relative && GetConfig().standingsPages ? std::max(1, (total + kPerPage - 1) / kPerPage) : 1;
    static int page = 0, lastPage = -1;
    static double pageSince = -1.0;
    if (pages <= 1 || pageSince < 0.0 || now < pageSince) {
        page = 0;
        lastPage = -1;
        pageSince = now;
    } else if (page >= pages) {  // (riders gone: back to the first)
        lastPage = -1;
        page = 0;
        pageSince = now;
    } else if (now - pageSince >= kPageSeconds) {
        lastPage = page;
        page = (page + 1) % pages;
        pageSince = now;
    }
    const float swipeRaw = static_cast<float>(Clamp((now - pageSince) / kSwipeSeconds, 0.0, 1.0));
    const float swipe = swipeRaw * swipeRaw * (3.0f - 2.0f * swipeRaw);  // (eased)
    const bool swiping = lastPage >= 0 && lastPage != page && lastPage < pages && swipeRaw < 1.0f;
    const int firstShown = relative ? (youAt < 0 ? 0 : Clamp(youAt - kAround, 0, std::max(0, total - perPage))) : page * kPerPage;
    const int rows = have ? std::min(total, perPage) : 1;
    const int skin = GetConfig().standingsSkin;
    // (Title bar and column strip; Top of the Moto: its logo over those; the default: its title alone.)
    const float headU = skin == 1 || skin == 2 ? 109.0f : 28.0f;  // (Monster and Top of the Moto: the logo big over the bar and the columns)
    const float ui = Clamp(height / 1080.0f, 0.6f, 2.0f);
    const auto Lay = [&](float& x, float& y, float& w, float& h, float& u, float& pin, float& pinX, float& pinY) {
        u = ui * static_cast<float>(g_boardPlace.size);
        w = std::round(270.0f * u);
        h = std::round((headU + 23.0f * rows) * u);
        pin = std::round(std::fmax(14.0f * ui, 20.0f * u));
        const float maxX = std::fmax(0.0f, width - w - pin - 4.0f * ui), maxY = std::fmax(0.0f, height - h);
        x = std::round(Clamp(static_cast<float>(g_boardPlace.x) * width, 0.0f, maxX));
        y = std::round(Clamp(static_cast<float>(g_boardPlace.y) * height, 0.0f, maxY));
        pinX = x + w + std::round(4.0f * ui);
        pinY = y;
    };
    float px, py, pw, ph, u, pin, pinX, pinY;
    Lay(px, py, pw, ph, u, pin, pinX, pinY);
    float mx = -1, my = -1;
    const bool cursor = GameHasFocus() && GameCursorPos(mx, my) && mx >= 0 && my >= 0 && mx < width && my < height;
    const bool wasDown = g_boardMouse.down;
    PollKey(g_boardMouse, VK_LBUTTON, false, now);
    const bool down = g_boardMouse.down, pressed = down && !wasDown, released = !down && wasDown;
    const auto Inside = [&](float x, float y, float w, float h) { return cursor && mx >= x && mx < x + w && my >= y && my < y + h; };
    const float grip = std::round(0.8f * pin);
    if (pressed && Inside(pinX, pinY, pin, pin)) {
        g_boardPlace.pinned = !g_boardPlace.pinned;
        WriteStandingsPlace(g_boardPlace);
    } else if (pressed && !g_boardPlace.pinned && Inside(px + pw - grip, py + ph - grip, grip, grip)) {
        g_boardDrag.resizing = true;
        g_boardDrag.grabFromLeft = std::fmax(8.0f, mx - px);
        g_boardDrag.startSize = static_cast<float>(g_boardPlace.size);
    } else if (pressed && !g_boardPlace.pinned && Inside(px, py, pw, ph)) {
        g_boardDrag.dragging = true;
        g_boardDrag.grabX = mx - px;
        g_boardDrag.grabY = my - py;
    }
    if (down && cursor && g_boardDrag.dragging) {
        g_boardPlace.x = Clamp((mx - g_boardDrag.grabX) / width, 0.0f, 1.0f);
        g_boardPlace.y = Clamp((my - g_boardDrag.grabY) / height, 0.0f, 1.0f);
    } else if (down && cursor && g_boardDrag.resizing) {
        g_boardPlace.size = Clamp(g_boardDrag.startSize * std::fmax(8.0f, mx - px) / g_boardDrag.grabFromLeft, 0.4f, 4.0f);
    }
    if (released || !down) {
        if (g_boardDrag.dragging || g_boardDrag.resizing)
            WriteStandingsPlace(g_boardPlace);
        g_boardDrag = TimerDrag{};
    }
    Lay(px, py, pw, ph, u, pin, pinX, pinY);
    const bool busy = g_boardDrag.dragging || g_boardDrag.resizing;
    const bool hover = busy || Inside(px, py, pw, ph) || Inside(pinX, pinY, pin, pin);
    g_standingsHot[0] = static_cast<int>(g_boardPlace.pinned ? pinX : px);
    g_standingsHot[1] = static_cast<int>(g_boardPlace.pinned ? pinY : py);
    g_standingsHot[2] = static_cast<int>(g_boardPlace.pinned ? (hover ? pin : 0) : pinX + pin - px);
    g_standingsHot[3] = static_cast<int>(g_boardPlace.pinned ? pin : ph);

    g_batch.clear();
    g_keepRanges.clear();
    g_clips.clear();
    const auto U = [u](float v) { return std::round(v * u); };
    // (All of it italic, as the broadcast's.)
    const auto Draw = [](FontId font, float x, float top, const char* str, uint32_t color, float size) {
        const float k = g_fonts[font].lineHeight > 0 ? size / g_fonts[font].lineHeight : 1.0f;
        TextSlanted(font, x, top, str, color, k, 0.2f);
    };
    const auto Wide = [](FontId font, const char* str, float size) {
        const float k = g_fonts[font].lineHeight > 0 ? size / g_fonts[font].lineHeight : 1.0f;
        return TextWidthAt(font, str, k);
    };
    // The places and their stripes stay put; each rider's line floats to its new place when the order
    // changes (eased, ~0.3 s), as a TV board's. A rider new to the top ten comes up from the last place.
    static float floatAt[256];
    static bool  floatKnown[256] = {};
    static double floatClock = -1.0;
    const double floatDt = floatClock < 0 ? 0.0 : Clamp(now - floatClock, 0.0, 0.1);
    floatClock = now;
    const float follow = static_cast<float>(1.0 - std::exp(-12.0 * floatDt));
    bool onBoard[256] = {};
    static int floatPage = -1;
    if (floatPage != page) {  // (a new page: its riders in their places straight away)
        floatPage = page;
        for (bool& k : floatKnown)
            k = false;
    }
    bool anyKnown = false;
    for (bool k : floatKnown)
        anyKnown = anyKnown || k;
    const int pageRows = have ? std::max(0, std::min(perPage, total - firstShown)) : 0;
    for (int i = 0; i < pageRows; ++i) {
        const int s = board.rows[static_cast<size_t>(firstShown + i)].slot;
        if (s < 0 || s >= 256)
            continue;
        onBoard[s] = true;
        if (!floatKnown[s]) {
            floatKnown[s] = true;
            floatAt[s] = anyKnown ? static_cast<float>(rows - 1) : static_cast<float>(i);
        }
        floatAt[s] += (static_cast<float>(i) - floatAt[s]) * follow;
        if (std::fabs(floatAt[s] - static_cast<float>(i)) < 0.002f)
            floatAt[s] = static_cast<float>(i);
    }
    for (int s = 0; s < 256; ++s)
        floatKnown[s] = floatKnown[s] && onBoard[s];
    // A page's rows, drawn by Rows(first, dx, floating) - while swiping, the old page out to the left and
    // the new one in from the right, kept inside the rows' box.
    // Motion blur while swiping: the page drawn a few times along its motion (a ~25 ms shutter), copy n at
    // 1/n of its alpha - stacked that way they average out evenly. Only for the swipe's 0.45 s, just more
    // quads in the same draw (no extra pass).
    const float swipeSpeed = 6.0f * swipeRaw * (1.0f - swipeRaw) / static_cast<float>(kSwipeSeconds);  // (board widths a second)
    const float blur = std::round(pw * swipeSpeed * 0.025f);
    const auto Smeared = [&](const auto& Rows, int from, float dx, bool floating) {
        const int copies = blur >= 2.0f ? 6 : 1;
        for (int n = 0; n < copies; ++n) {
            const float off = copies > 1 ? blur * (static_cast<float>(n) / (copies - 1) - 0.5f) : 0.0f;
            const size_t begin = g_batch.size();
            Rows(from, dx + std::round(off), floating);
            if (n == 0)
                continue;
            for (size_t v = begin; v < g_batch.size(); ++v) {
                uint32_t& c = g_batch[v].color;
                const uint32_t a = static_cast<uint32_t>((c >> 24) / static_cast<float>(n + 1) + 0.5f);
                c = (c & 0x00FFFFFFu) | a << 24;
            }
        }
    };
    const auto Paged = [&](float rowsY, float rowsH, const auto& Rows) {
        const size_t clipBegin = g_batch.size();
        if (swiping) {
            Smeared(Rows, lastPage * kPerPage, -std::round(pw * swipe), false);
            Smeared(Rows, firstShown, std::round(pw * (1.0f - swipe)), true);
            g_clips.push_back({ clipBegin, g_batch.size(), px, rowsY, pw, rowsH });
        } else {
            Rows(firstShown, 0.0f, true);
        }
    };
    const auto RowAt = [&](int k, int from, bool floating) {  // (a row's place on the board, floated)
        const int s = board.rows[static_cast<size_t>(k)].slot;
        return floating && s >= 0 && s < 256 ? floatAt[s] : static_cast<float>(k - from);
    };
    // A row's gap. DEFAULT: behind the leader ("-1.734", "-1 LAP"; the leader's none - the broadcast skins say
    // LEADER). RELATIVE: to you ("+0.912" ahead of you, "-1.734" behind, "+1 LAP" / "-2 LAPS" a lap or more
    // apart; yours none - the broadcast skins say YOU). Not known yet: none. (Ahead or behind by the order:
    // the gaps are each rider's at its own last timing gate, a hair off from one another.)
    const auto GapText = [&](int k, char* out, size_t n, bool broadcast) {
        out[0] = 0;
        const standings::Row& r = board.rows[static_cast<size_t>(k)];
        if (relative && youAt >= 0) {
            if (k == youAt) {
                if (broadcast)
                    snprintf(out, n, "YOU");
                return;
            }
            const standings::Row& me = board.rows[static_cast<size_t>(youAt)];
            const char sign = k < youAt ? '+' : '-';
            const int laps = std::abs(r.lapsDown - me.lapsDown);
            if (laps > 0)
                snprintf(out, n, "%c%d LAP%s", sign, laps, laps > 1 ? "S" : "");
            else if (r.gap >= 0 && me.gap >= 0)
                snprintf(out, n, "%c%.3f", sign, std::fabs(r.gap - me.gap));
            return;
        }
        if (k == 0) {
            if (broadcast)
                snprintf(out, n, "LEADER");
            return;
        }
        if (r.lapsDown > 0)
            snprintf(out, n, "-%d LAP%s", r.lapsDown, r.lapsDown > 1 ? "S" : "");
        else if (r.gap >= 0)
            snprintf(out, n, "-%.3f", r.gap);
    };
    // (The row whose gap is in the skin's colour: the leader's LEADER, or in RELATIVE your YOU.)
    const auto Marked = [&](int k) { return relative && youAt >= 0 ? k == youAt : k == 0; };
    // The default skin: see-through - the title, then the riders straight over the race, their text
    // shadowed to read on anything; yours on a yellow band.
    if (skin != 1 && skin != 2) {
        const uint32_t white = Rgba(255, 255, 255, 1.0f), shade = Rgba(0, 0, 0, 0.65f), gold = Rgba(255, 196, 90, 1.0f);
        const auto Shadowed = [&](FontId font, float x, float top, const char* str, uint32_t color, float size, float slant) {
            const float k = g_fonts[font].lineHeight > 0 ? size / g_fonts[font].lineHeight : 1.0f;
            const float o = std::fmax(1.0f, U(1.5f));
            TextSlanted(font, x + o, top + o, str, shade, k, slant);
            TextSlanted(font, x, top, str, color, k, slant);
        };
        const auto Width = [](FontId font, const char* str, float size) {
            const float k = g_fonts[font].lineHeight > 0 ? size / g_fonts[font].lineHeight : 1.0f;
            return TextWidthAt(font, str, k);
        };
        // (FINAL LAP over the title, in its gold.)
        FinalLapSwap(static_cast<float>(now - g_finalLapAt), px, py, std::round(pw * 0.6f), U(28), u, gold, Rgba(160, 112, 40, 1.0f),
                     [&] { Shadowed(kFontSection, px + U(6), py + U(2), "Standings", white, U(22), 0.2f); },
                     [&] { FinalLapWords(px + U(8), false, py + U(14), U(17), static_cast<float>(now - g_finalLapAt), skin); });
        {
            char status[32];
            standings::StatusText(board, status, sizeof status);
            const float statusPx = U(15);
            Shadowed(kFontSection, px + pw - U(8) - Width(kFontSection, status, statusPx), py + U(7), status, gold, statusPx, 0.2f);
        }
        const float rowH = U(23), textPx = U(16), numPx = U(14);
        const float firstRowY = py + U(28);
        if (!have)
            Shadowed(kFontSection, px + U(8), std::round(firstRowY + (rowH - U(12)) * 0.5f), "WAITING FOR THE RACE", Rgba(220, 222, 228, 1.0f), U(12), 0.0f);
        if (have) Paged(firstRowY, rowH * rows, [&](int from, float dx, bool floating) {
        const int to = std::min(total, from + perPage);
        const float bx = px + dx;
        // (The places stay put.)
        for (int k = from; k < to; ++k) {
            char place[8];
            snprintf(place, sizeof place, "%d", k + 1);
            const float ry = firstRowY + rowH * (k - from);
            Shadowed(kFontSection, bx + U(22) - Width(kFontSection, place, textPx), std::round(ry + (rowH - textPx) * 0.5f), place, gold, textPx, 0.0f);
        }
        for (int k = from; k < to; ++k) {
            const int i = k;  // (its place in the race: the leader shows no gap)
            const standings::Row& r = board.rows[static_cast<size_t>(k)];
            const float ry = std::round(firstRowY + rowH * RowAt(k, from, floating));
            const float mid = ry + rowH * 0.5f;
            if (r.you)
                Rect(bx, ry + U(1), pw, rowH - U(2), Rgba(255, 200, 40, 0.55f));
            // The number on a light tag, then its bike maker's arrow.
            const float tagX = bx + U(30), tagW = U(34), tagH = U(18);
            const float tagY = std::round(mid - tagH * 0.5f);
            Rect(tagX, tagY, tagW, tagH, Rgba(236, 236, 240, 0.95f));
            const char* number = r.number.empty() ? "-" : r.number.c_str();
            {
                const float ks = g_fonts[kFontSection].lineHeight > 0 ? numPx / g_fonts[kFontSection].lineHeight : 1.0f;
                TextSlanted(kFontSection, std::round(tagX + (tagW - Width(kFontSection, number, numPx)) * 0.5f), std::round(mid - numPx * 0.5f), number,
                            Rgba(24, 24, 30, 1.0f), ks, 0.15f);
            }
            MakerArrow(tagX + tagW + U(3), tagY, tagH, MakerColour(r.maker));
            char gap[24];
            GapText(i, gap, sizeof gap, false);
            const float gapW = Width(kFontSection, gap, textPx);
            if (gap[0])
                Shadowed(kFontSection, bx + pw - U(8) - gapW, std::round(mid - textPx * 0.5f), gap, white, textPx, 0.0f);
            std::string name = r.name.empty() ? std::string("Rider") : r.name;
            const float nameX = tagX + tagW + U(14), room = bx + pw - U(14) - std::fmax(gapW, U(56)) - nameX;
            if (Width(kFontSection, name.c_str(), textPx) > room) {
                while (name.size() > 1 && Width(kFontSection, (name + "..").c_str(), textPx) > room)
                    name.pop_back();
                name += "..";
            }
            Shadowed(kFontSection, nameX, std::round(mid - textPx * 0.5f), name.c_str(), white, textPx, 0.0f);
        }
        });
    } else {
        // The two broadcast skins, one layout in their own colours: Top of the Moto Media (black, its red and
        // white, yellow for you) and Monster Energy Supercross (a charcoal card, Supercross blue, Monster
        // green for you). Each one's logo centred over the board.
        const bool sx = skin == 1;
        const uint32_t card = sx ? Rgba(20, 20, 22, 0.94f) : Rgba(4, 4, 4, 0.95f);
        const uint32_t barBack = sx ? Rgba(12, 12, 14, 0.96f) : Rgba(14, 14, 14, 0.96f);
        const uint32_t rowA = sx ? Rgba(30, 30, 33, 0.94f) : Rgba(16, 16, 16, 0.95f);
        const uint32_t rowB = sx ? Rgba(25, 25, 28, 0.94f) : Rgba(9, 9, 9, 0.95f);
        const uint32_t divider = sx ? Rgba(66, 66, 72, 0.9f) : Rgba(74, 26, 26, 0.9f);
        const uint32_t white = Rgba(255, 255, 255, 1.0f), grey = sx ? Rgba(150, 152, 160, 1.0f) : Rgba(150, 150, 150, 1.0f);
        const uint32_t rule = sx ? Rgba(52, 116, 196, 1.0f) : Rgba(232, 20, 20, 1.0f);           // (blue / red)
        const uint32_t statusText = sx ? Rgba(84, 146, 226, 1.0f) : Rgba(255, 46, 40, 1.0f);
        const int hr = sx ? 128 : 255, hg = sx ? 196 : 200, hb = sx ? 60 : 40;                  // (you, and LEADER: green / yellow)
        const uint32_t yours = Rgba(hr, hg, hb, 0.26f), yoursBar = Rgba(hr, hg, hb, 1.0f);
        const AtlasImage& brand = sx ? g_standingsLogo : g_standingsLogoTotm;
        RoundedRect(px, py, pw, ph, U(4), card);
        const float logoH = U(62);
        // Every 40 s: the skin's logo for 30 s, then "LIVE TIMING BY" over this mod's logo for 10 s,
        // crossfaded (0.6 s).
        static double creditClock = -1.0;
        if (creditClock < 0.0 || now < creditClock)
            creditClock = now;
        const double cycle = std::fmod(now - creditClock, 40.0);
        // (FINAL LAP takes the logo's place a while: the credit not shown then - the logo comes back.)
        const float finalT = static_cast<float>(now - g_finalLapAt);
        const bool finalOn = finalT >= 0.0f && finalT < static_cast<float>(kFinalLapLasts);
        const float creditIn = finalOn ? 0.0f : static_cast<float>(Clamp((cycle - 30.0) / 0.6, 0.0, 1.0) * Clamp((40.0 - cycle) / 0.6, 0.0, 1.0));
        const float credit = creditIn * creditIn * (3.0f - 2.0f * creditIn);
        FinalLapSwap(finalT, px, py, pw, logoH, u, rule, sx ? Rgba(26, 64, 120, 1.0f) : Rgba(120, 8, 8, 1.0f),
                     [&] {
                         if (brand.valid && credit < 1.0f) {
                             const float lh = U(54), lw = std::round(lh * brand.w / brand.h);
                             const float lx = std::round(px + (pw - lw) * 0.5f), ly = std::round(py + (logoH - lh) * 0.5f);
                             Quad(lx, ly, lx + lw, ly + lh, brand.u0, brand.v0, brand.u1, brand.v1, White(1.0f - credit));
                         }
                     },
                     [&] { FinalLapWords(px + pw * 0.5f, true, py + logoH * 0.5f, U(34), finalT, skin); });
        if (g_logo.valid && credit > 0.0f) {
            // (The logo in its own red, whatever the menu's colours are set to.)
            const float textPx = U(15), gapPx = U(3), lh = U(40);
            const float k = lh / g_logo.h, lw = std::round(g_logo.w * k);
            const float top = std::round(py + (logoH - textPx - gapPx - lh) * 0.5f);
            const char* line = "LIVE TIMING BY";
            Draw(kFontBoard, std::round(px + (pw - Wide(kFontBoard, line, textPx)) * 0.5f), top, line, Rgba(255, 255, 255, credit), textPx);
            const float lx = std::round(px + (pw - lw) * 0.5f), ly = top + textPx + gapPx;
            const Config plain;
            const auto Part = [&](const AtlasImage& m, uint32_t color) {
                if (m.valid)
                    Quad(lx, ly, lx + std::round(m.w * k), ly + std::round(m.h * k), m.u0, m.v0, m.u1, m.v1, color);
            };
            Part(g_logo, White(credit));
            Part(g_logoRedAll, RgbaOfHex(plain.menuDark, credit));
            Part(g_logoRedLit, RgbaOfHex(plain.menuColor, credit));
            // The menu's own light sweep across "Remastered", once, 2 s after the credit has faded in.
            const double sweepAt = cycle - 32.6;
            if (sweepAt >= 0.0 && sweepAt < kSweepLasts)
                LogoSweep(lx, ly, kSweepFirstAt + sweepAt, k);
        }
        // Under it: the race's clock and laps.
        const float barY = py + logoH, barH = U(26);
        Rect(px, barY, pw, barH, barBack);
        // (The race: its timer from the gate dropping - its time left counting down, or a race of laps
        // its lap and time - then the laps to go and FINISHED; before the gate, how long it is.)
        char lapText[32];
        standings::StatusText(board, lapText, sizeof lapText);
        // ("LIVE:" and the race's clock and laps beside it, in the skin's colour, the same size and line - the
        // user. In capitals: "Live:" was the same size already, but its small letters looked smaller.)
        const float titlePx = U(19), titleTop = std::round(barY + (barH - titlePx) * 0.5f);
        Draw(kFontBoard, px + U(12), titleTop, "LIVE:", white, titlePx);
        Draw(kFontBoard, px + U(12) + Wide(kFontBoard, "LIVE:", titlePx) + U(7), titleTop, lapText, statusText, titlePx);
        // The columns, under the skin's rule. The right one: INTERVAL (behind the leader) for 45 s, then
        // everyone's BEST LAP for 15 s, crossfaded (0.4 s).
        static double columnClock = -1.0;
        if (columnClock < 0.0 || now < columnClock)
            columnClock = now;
        const double columnAt = std::fmod(now - columnClock, 60.0);
        const float bestIn = static_cast<float>(Clamp((columnAt - 45.0) / 0.4, 0.0, 1.0) * Clamp((60.0 - columnAt) / 0.4, 0.0, 1.0));
        const float intervalIn = 1.0f - bestIn;
        const float stripY = barY + barH, stripH = U(21), smallPx = U(15), ruleH = std::fmax(1.0f, U(2));  // (bigger: the user)
        Rect(px, stripY, pw, ruleH, rule);
        if (sx)
            Rect(px, stripY + ruleH, pw, stripH - ruleH, barBack);
        const float stripText = std::round(stripY + U(1) + (stripH - smallPx) * 0.5f);
        if (intervalIn > 0.0f)
            Draw(kFontBoard, px + U(12), stripText, relative ? "GAP TO YOU" : "BEHIND LEADER", White(intervalIn), smallPx);
        // (Its name up in the bar, at the right, as big as LIVE: - the user.)
        if (intervalIn > 0.0f)
            Draw(kFontBoard, px + pw - U(12) - Wide(kFontBoard, "INTERVAL", titlePx), titleTop, "INTERVAL", White(intervalIn), titlePx);
        if (bestIn > 0.0f)
            Draw(kFontBoard, px + pw - U(12) - Wide(kFontBoard, "BEST LAP", titlePx), titleTop, "BEST LAP", White(bestIn), titlePx);
        // The rows.
        const float rowH = U(23), textPx = U(18), numPx = U(15);
        const float firstRowY = stripY + stripH;
        if (!have) {
            Rect(px, firstRowY, pw, rowH, rowA);
            Draw(kFontBoard, px + U(12), std::round(firstRowY + (rowH - smallPx) * 0.5f), "WAITING FOR THE RACE", grey, smallPx);
        }
        for (int i = 0; have && i < rows; ++i) {
            const float ry = firstRowY + rowH * i;
            Rect(px, ry, pw, rowH, i % 2 ? rowB : rowA);
            if (i > 0)
                Rect(px + U(8), ry, pw - U(16), std::fmax(1.0f, U(1)), divider);
        }
        if (have) Paged(firstRowY, rowH * rows, [&](int from, float dx, bool floating) {
        const int to = std::min(total, from + perPage);
        const float bx = px + dx;
        for (int k = from; k < to; ++k) {
            const float ry = firstRowY + rowH * (k - from);
            char place[8];
            snprintf(place, sizeof place, "%d.", k + 1);
            Draw(kFontBoard, bx + U(30) - Wide(kFontBoard, place, textPx), std::round(ry + rowH * 0.5f - textPx * 0.5f), place, white, textPx);
        }
        for (int k = from; k < to; ++k) {
            const int i = k;  // (its place in the race: the leader shows no gap)
            const standings::Row& r = board.rows[static_cast<size_t>(k)];
            const float ry = std::round(firstRowY + rowH * RowAt(k, from, floating));
            if (r.you) {
                Rect(bx, ry, pw, rowH, yours);
                Rect(bx, ry, U(3), rowH, yoursBar);
            }
            // A place gained or lost: the row fills green or red from the left (0.3 s, a bright edge in
            // front), then fades away (1.7 s).
            const bool moved = r.slot >= 0 && r.slot < 256 && moveBy[r.slot] != 0;
            const float since = moved ? static_cast<float>(now - moveAt[r.slot]) : 100.0f;
            const bool up = moved && moveBy[r.slot] > 0;
            const int mr = up ? 40 : 230, mg = up ? 200 : 32, mb = up ? 80 : 32;
            if (since < 2.0f) {
                const float grow = Clamp(since / 0.3f, 0.0f, 1.0f), eased = grow * grow * (3.0f - 2.0f * grow);
                const float fill = since < 0.3f ? 0.5f : 0.5f * (1.0f - (since - 0.3f) / 1.7f);
                const float reach = std::round(pw * eased);
                Rect(bx, ry, reach, rowH, Rgba(mr, mg, mb, fill));
                if (grow < 1.0f) {
                    const float glow = U(18);
                    ShadedQuad(bx + reach - glow, ry, bx + reach, ry + rowH, Rgba(mr, mg, mb, 0.0f), Rgba(255, 255, 255, 0.7f),
                               Rgba(255, 255, 255, 0.7f), Rgba(mr, mg, mb, 0.0f));
                }
            }
            const float mid = ry + rowH * 0.5f;
            // The number on its tag (Top of the Moto: black on white; Monster: white on its grey), a strip down
            // the tag's left edge in its bike maker's colour (the user's broadcast picture), then the maker's
            // logo - for 3 s after a move, a green up / red down arrow with how many places instead, faded back.
            // (Both skins' the same size: Monster's bigger number and box were too big beside the logos - the user.)
            const float tagX = bx + U(36), tagW = U(30), tagH = U(17), strip = std::fmax(2.0f, U(4));
            const uint32_t tagBack = sx ? Rgba(78, 80, 88, 1.0f) : white;
            const float tagY = std::round(mid - tagH * 0.5f);
            RoundedRect(tagX, tagY, tagW, tagH, U(2), MakerColour(r.maker));
            RoundedRect(tagX + strip, tagY, tagW - strip, tagH, U(2), tagBack);
            Rect(tagX + strip, tagY, U(2), tagH, tagBack);  // (square against the strip)
            const float badge = since < 0.15f ? since / 0.15f : since < 3.0f ? 1.0f : Clamp(1.0f - (since - 3.0f) / 0.5f, 0.0f, 1.0f);
            // (The maker's logo on its box, 2:1 as the boxes are drawn; not known: its arrow.)
            const float badgeW = U(34), badgeX = tagX + tagW + U(3);
            if (badge < 1.0f) {
                const AtlasImage* logo = r.maker >= 1 && r.maker < standings::kMakerCount && g_makerLogo[r.maker].valid ? &g_makerLogo[r.maker] : nullptr;
                if (logo) {
                    Quad(badgeX, tagY, badgeX + badgeW, tagY + tagH, logo->u0, logo->v0, logo->u1, logo->v1, White(1.0f - badge));
                } else {
                    const uint32_t maker = MakerColour(r.maker);
                    const uint32_t makerAlpha = static_cast<uint32_t>((maker >> 24) * (1.0f - badge) + 0.5f);
                    MakerArrow(tagX + tagW + U(2), tagY, tagH, (maker & 0x00FFFFFFu) | makerAlpha << 24);
                }
            }
            if (badge > 0.0f) {
                // (Fading away, it slides off to the right.)
                const float out = since >= 3.0f ? 1.0f - badge : 0.0f;
                const float slideX = std::round(badgeX + U(24) * out * out);
                RoundedRect(slideX, tagY, badgeW, tagH, U(2), Rgba(mr, mg, mb, badge));
                const float ax = slideX + U(4), aw = U(9), ah = U(7), ay = std::round(mid - ah * 0.5f), uv = 4.0f / kAtlasSize;
                const uint32_t arrow = White(badge);
                const Vertex tip{ ax + aw * 0.5f, up ? ay : ay + ah, uv, uv, arrow };
                const Vertex left{ ax, up ? ay + ah : ay, uv, uv, arrow }, right{ ax + aw, up ? ay + ah : ay, uv, uv, arrow };
                g_batch.insert(g_batch.end(), { tip, left, right });
                char by[8];
                snprintf(by, sizeof by, "%d", std::abs(moveBy[r.slot]));
                const float byPx = U(14);
                Draw(kFontBoard, std::round(slideX + U(15) + (badgeW - U(17) - Wide(kFontBoard, by, byPx)) * 0.5f), std::round(mid - byPx * 0.5f), by, White(badge), byPx);
            }
            const float nameShift = badgeW + U(6) - U(11);  // (the name after the logo's box)
            const char* number = r.number.empty() ? "-" : r.number.c_str();
            Draw(kFontBoard, std::round(tagX + strip + (tagW - strip - Wide(kFontBoard, number, numPx)) * 0.5f), std::round(mid - numPx * 0.5f), number,
                 sx ? white : Rgba(10, 10, 10, 1.0f), numPx);
            char gap[24];
            GapText(i, gap, sizeof gap, true);
            // Or its best lap (1:02.345 / 58.123; none yet: -), crossfaded with the gap.
            char lapBest[24] = "-";
            if (r.best > 0) {
                const int whole = static_cast<int>(r.best / 60.0);
                if (whole > 0)
                    snprintf(lapBest, sizeof lapBest, "%d:%06.3f", whole, r.best - whole * 60.0);
                else
                    snprintf(lapBest, sizeof lapBest, "%.3f", r.best);
            }
            const float gapW = std::fmax(intervalIn > 0.0f ? Wide(kFontBoard, gap, textPx) : 0.0f, bestIn > 0.0f ? Wide(kFontBoard, lapBest, textPx) : 0.0f);
            if (gap[0] && intervalIn > 0.0f)
                Draw(kFontBoard, bx + pw - U(10) - Wide(kFontBoard, gap, textPx), std::round(mid - textPx * 0.5f), gap,
                     Marked(i) ? Rgba(hr, hg, hb, intervalIn) : White(intervalIn), textPx);  // (LEADER / YOU in the skin's colour for you)
            if (bestIn > 0.0f)
                Draw(kFontBoard, bx + pw - U(10) - Wide(kFontBoard, lapBest, textPx), std::round(mid - textPx * 0.5f), lapBest, White(bestIn), textPx);
            std::string name = r.name.empty() ? std::string("RIDER") : r.name;
            for (char& c : name)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            const float nameX = tagX + tagW + U(11) + nameShift, room = bx + pw - U(16) - std::fmax(gapW, U(56)) - nameX;
            if (Wide(kFontBoard, name.c_str(), textPx) > room) {
                while (name.size() > 1 && Wide(kFontBoard, (name + "..").c_str(), textPx) > room)
                    name.pop_back();
                name += "..";
            }
            Draw(kFontBoard, nameX, std::round(mid - textPx * 0.5f), name.c_str(), white, textPx);
        }
        });
    }
    // Popups (Config::standingsPopups, PopupsFrame draws them): the HOLESHOT and each new FASTEST LAP of the
    // race, queued as they happen - within 8 s of it on the race's clock (not joining a race, nor turning it
    // on, nor a recount: old news). A fastest lap still waiting gives way to a newer one.
    {
        static int seenHole = -1, seenFast = -1;
        static double seenHoleAt = -1, seenFastLap = -1;
        constexpr double kFresh = 8.0;
        const bool want = GetConfig().standingsPopups;
        const auto Queue = [&](bool holeshot, int slot, double lap) {
            for (const standings::Row& r : board.rows) {
                if (r.slot != slot)
                    continue;
                StandingsPopup p;
                p.holeshot = holeshot;
                p.maker = r.maker;
                p.number = r.number.empty() ? "-" : r.number;
                p.name = r.name.empty() ? "Rider" : r.name;
                p.lap = lap;
                p.queuedAt = now;
                if (!holeshot)
                    for (size_t q = g_popups.size(); q-- > 0;)
                        if (!g_popups[q].holeshot && g_popups[q].shownAt < 0)
                            g_popups.erase(g_popups.begin() + static_cast<std::ptrdiff_t>(q));
                if (g_popups.size() < 4)
                    g_popups.push_back(p);
                Log("standings: popup %s #%s %s (%.3f s)", holeshot ? "HOLESHOT" : "FASTEST LAP", p.number.c_str(), p.name.c_str(), lap);
                return;
            }
        };
        const int hole = have ? board.holeshot : -1, fast = have ? board.fastest : -1;
        const double holeAt = have ? board.holeshotAt : -1, fastLap = have ? board.fastestLap : -1;
        if (hole != seenHole || std::fabs(holeAt - seenHoleAt) > 1e-3) {
            if (want && hole >= 0 && board.clock >= 0 && board.clock - holeAt < kFresh)
                Queue(true, hole, 0.0);
            seenHole = hole;
            seenHoleAt = holeAt;
        }
        if (fast != seenFast || std::fabs(fastLap - seenFastLap) > 1e-4) {
            if (want && fast >= 0 && board.clock >= 0 && board.clock - board.fastestAt < kFresh)
                Queue(false, fast, fastLap);
            seenFast = fast;
            seenFastLap = fastLap;
        }
        // FINAL LAP (drawn in the board's head, next frame on): as the leader starts the last lap (as the
        // racing flags' white flag), seen going from more laps to go to one - not joining on the last lap,
        // nor a recount.
        static int seenToGo = -1;
        const bool finished = have && (board.phase == standings::kFinished || board.rows.front().finished);
        const int toGo = have && !finished && board.clock > 0 ? board.toGo : -1;
        if (toGo != seenToGo) {
            if (want && toGo == 1 && seenToGo > 1) {
                g_finalLapAt = now;
                Log("standings: FINAL LAP over the board's logo (%.0f s in)", board.clock);
            }
            if (toGo >= 0 || !have)
                seenToGo = toGo;
        }
    }
    if (hover && !g_boardPlace.pinned) {
        const float t = std::fmax(1.0f, std::round(scale));
        const uint32_t edge = Rgba(255, 255, 255, 0.45f);
        Rect(px, py, pw, t, edge);
        Rect(px, py + ph - t, pw, t, edge);
        Rect(px, py, t, ph, edge);
        Rect(px + pw - t, py, t, ph, edge);
        const float gx = px + pw, gy = py + ph;
        for (int i = 1; i <= 3; ++i) {
            const float o = grip * (0.28f * i);
            Segment(gx - o, gy - std::round(2 * t), gx - std::round(2 * t), gy - o, std::fmax(1.2f, t), Rgba(255, 255, 255, 0.5f));
        }
    }
    if (hover) {
        RoundedRect(pinX, pinY, pin, pin, std::round(0.2f * pin), Rgba(10, 12, 16, 0.72f));
        const bool pinHot = Inside(pinX, pinY, pin, pin);
        const uint32_t pinColor = g_boardPlace.pinned ? Rgba(255, 196, 64, 1.0f) : (pinHot ? Rgba(255, 255, 255, 1.0f) : Rgba(200, 202, 210, 1.0f));
        PinIcon(pinX, pinY, pin, g_boardPlace.pinned, pinColor);
    }
    DrawBatch(width, height);
    RestoreState(saved);
}

// The popups' card (PopupsFrame): one StandingsPopup t seconds into its show (sample: held, as it's being
// placed), at x, y, u its scale (1: 300 x 56 at 1080 high), in skin's look. Slanted, as a broadcast's: the
// skin's plate with the bike's logo standing taller than the dark body beside it, two stripes off its end.
// In: the plate slides in, the logo pops, the body runs out from behind the plate (a bright edge in front),
// the name slides in, the bar grows and a light runs along it. Out: the body back behind the plate, then
// the plate away to the left, fading.
void BuildStandingsPopup(const StandingsPopup& p, float t, double show, float x, float y, float u, int skin)
{
    const auto U = [u](float v) { return std::round(v * u); };
    const auto Draw = [](FontId font, float px, float top, const char* str, uint32_t color, float size) {
        const float k = g_fonts[font].lineHeight > 0 ? size / g_fonts[font].lineHeight : 1.0f;
        TextSlanted(font, px, top, str, color, k, 0.2f);
    };
    const auto Wide = [](FontId font, const char* str, float size) {
        const float k = g_fonts[font].lineHeight > 0 ? size / g_fonts[font].lineHeight : 1.0f;
        return TextWidthAt(font, str, k);
    };
    const auto Ease = [](float a) { a = Clamp(a, 0.0f, 1.0f); return 1.0f - (1.0f - a) * (1.0f - a) * (1.0f - a); };
    const auto Back = [](float a) {  // (past 1 and back: a pop)
        a = Clamp(a, 0.0f, 1.0f);
        const float c = 1.9f, b = a - 1.0f;
        return 1.0f + (c + 1.0f) * b * b * b + c * b * b;
    };
    const auto Alpha = [](uint32_t c, float a) { return (c & 0x00FFFFFFu) | static_cast<uint32_t>((c >> 24) * Clamp(a, 0.0f, 1.0f) + 0.5f) << 24; };
    // The skin's look: Monster charcoal and Supercross blue, Top of the Moto black and red, the default
    // see-through with its gold.
    const bool sx = skin == 1, totm = skin == 2, plain = !sx && !totm;
    const uint32_t bodyTop = sx ? Rgba(40, 40, 45, 0.96f) : totm ? Rgba(28, 28, 28, 0.96f) : Rgba(0, 0, 0, 0.58f);
    const uint32_t bodyBottom = sx ? Rgba(14, 14, 16, 0.96f) : totm ? Rgba(3, 3, 3, 0.96f) : Rgba(0, 0, 0, 0.32f);
    const int ar = sx ? 52 : totm ? 232 : 255, ag = sx ? 116 : totm ? 20 : 196, ab = sx ? 196 : totm ? 20 : 90;
    const uint32_t accent = Rgba(ar, ag, ab, 1.0f), accentDark = Rgba(ar * 3 / 5, ag * 3 / 5, ab * 3 / 5, 1.0f);
    const uint32_t callText = plain ? Rgba(24, 18, 6, 1.0f) : White(1.0f);
    // The shape: everything leans as the type does. A place on the card by where it would be on the card's
    // bottom line (ref, in units of u), at height yb from its top: that line's x there.
    constexpr float kSlant = 0.3f, kH = 56.0f;
    const auto X = [&](float ref, float yb) { return x + (ref + kSlant * (kH - yb)) * u; };
    const float uv = 4.0f / kAtlasSize;
    // (Its slanted sides smoothed: a pixel's fringe fading out along each - drawn as it is, they stepped.
    // The top and bottom lie on whole pixels.)
    const auto Slant = [&](float xb, float top, float w, float h, uint32_t cTop, uint32_t cBottom) {
        if (w <= 0.0f || h <= 0.0f)
            return;
        const float k = kSlant * h, f = std::fmin(1.0f, w * 0.5f);
        const uint32_t clearTop = cTop & 0x00FFFFFFu, clearBottom = cBottom & 0x00FFFFFFu;
        const Vertex bl{ xb, top + h, uv, uv, cBottom }, br{ xb + w, top + h, uv, uv, cBottom };
        const Vertex tr{ xb + w + k, top, uv, uv, cTop }, tl{ xb + k, top, uv, uv, cTop };
        const Vertex blOut{ xb - f, top + h, uv, uv, clearBottom }, tlOut{ xb - f + k, top, uv, uv, clearTop };
        const Vertex brOut{ xb + w + f, top + h, uv, uv, clearBottom }, trOut{ xb + w + f + k, top, uv, uv, clearTop };
        g_batch.insert(g_batch.end(), { bl, br, tr, bl, tr, tl, blOut, bl, tl, blOut, tl, tlOut, br, brOut, trOut, br, trOut, tr });
    };
    // The timeline.
    const float closing = Clamp((t - static_cast<float>(show - 0.6)) / 0.6f, 0.0f, 1.0f);
    const float plateIn = Ease(t / 0.3f), plateOut = Ease((closing - 0.45f) / 0.55f);
    const float plateDx = std::round(-U(28) * (1.0f - plateIn) - U(36) * plateOut);
    const float fade = Clamp(t / 0.12f, 0.0f, 1.0f) * (1.0f - plateOut);
    const float reveal = Ease((t - 0.18f) / 0.4f) * (1.0f - Ease(closing / 0.5f));
    const size_t begin = g_batch.size();
    const float H = U(kH);
    const float bodyTopY = y + U(7), bodyH = U(42);
    // The body, run out from behind the plate as far as reveal has it (its slanted end leading; what's on
    // it clipped there).
    if (reveal > 0.002f) {
        const float edgeRef = 78.0f + (300.0f - 78.0f) * reveal;  // (its end, on the card's bottom line: shut, its shadow too under the plate)
        const auto Upto = [&](float from, float w) { return Clamp(edgeRef - from, 0.0f, w) * u; };
        const float shadow = std::fmax(1.0f, U(3)), bodyW = Upto(74, 186);
        Slant(X(74, 49) + shadow, bodyTopY + shadow, bodyW, bodyH, Rgba(0, 0, 0, plain ? 0.0f : 0.35f), Rgba(0, 0, 0, plain ? 0.0f : 0.35f));
        Slant(X(74, 49), bodyTopY, bodyW, bodyH, bodyTop, bodyBottom);
        Slant(X(74, 8), bodyTopY, bodyW, std::fmax(1.0f, U(1)), White(plain ? 0.0f : 0.12f), White(plain ? 0.0f : 0.12f));  // (a light along its top)
        // Two stripes off its end.
        Slant(X(264, 49), bodyTopY, Upto(264, 7), bodyH, accent, accentDark);
        Slant(X(276, 49), bodyTopY, Upto(276, 4), bodyH, Alpha(accent, 0.6f), Alpha(accentDark, 0.6f));
        // The bright edge on its end as it runs out (not as it goes back in).
        if (reveal < 0.999f && closing <= 0.0f && bodyW > 0.0f) {
            const float glow = U(20), k = kSlant * bodyH, eb = X(74, 49) + bodyW;
            const Vertex a{ eb - glow, bodyTopY + bodyH, uv, uv, Rgba(ar, ag, ab, 0.0f) }, b{ eb, bodyTopY + bodyH, uv, uv, White(0.85f) };
            const Vertex c{ eb + k, bodyTopY, uv, uv, White(0.85f) }, d{ eb - glow + k, bodyTopY, uv, uv, Rgba(ar, ag, ab, 0.0f) };
            g_batch.insert(g_batch.end(), { a, b, c, a, c, d });
        }
        const size_t bodyBegin = g_batch.size();
        // The number on its tag (as the board's: the maker's strip down its left), the name beside it.
        const float slide = Ease((t - 0.35f) / 0.35f), nameA = Clamp((t - 0.35f) / 0.25f, 0.0f, 1.0f);
        if (nameA > 0.0f) {
            const float off = std::round(-U(14) * (1.0f - slide));
            const float tagTop = y + U(12), tagH = U(17), tagW = U(30), strip = std::fmax(2.0f, U(4));
            const float tagXb = X(94, 29) + off;
            const uint32_t tagBack = sx ? Rgba(78, 80, 88, 1.0f) : plain ? Rgba(236, 236, 240, 0.95f) : White(1.0f);
            Slant(tagXb, tagTop, strip, tagH, Alpha(MakerColour(p.maker), nameA), Alpha(MakerColour(p.maker), nameA));
            Slant(tagXb + strip, tagTop, tagW - strip, tagH, Alpha(tagBack, nameA), Alpha(tagBack, nameA));
            const float numPx = U(15), mid = kSlant * tagH * 0.5f;
            Draw(kFontBoard, std::round(tagXb + mid + strip + (tagW - strip - Wide(kFontBoard, p.number.c_str(), numPx)) * 0.5f),
                 std::round(tagTop + (tagH - numPx) * 0.5f), p.number.c_str(), Alpha(sx ? White(1.0f) : Rgba(10, 10, 10, 1.0f), nameA), numPx);
            // (The broadcast skins' names in capitals, the default's as they are - as their rows.)
            const FontId font = plain ? kFontSection : kFontBoard;
            const float textPx = U(20), nameX = std::round(tagXb + mid + tagW + U(9));
            const float room = X(250, 21) - nameX;
            std::string name = p.name;
            if (!plain)
                for (char& c : name)
                    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            if (Wide(font, name.c_str(), textPx) > room) {
                while (name.size() > 1 && Wide(font, (name + "..").c_str(), textPx) > room)
                    name.pop_back();
                name += "..";
            }
            const float nameY = std::round(tagTop + (tagH - textPx) * 0.5f);
            if (plain)  // (the default skin's text shadowed, as its rows)
                Draw(font, nameX + std::fmax(1.0f, U(1.5f)), nameY + std::fmax(1.0f, U(1.5f)), name.c_str(), Rgba(0, 0, 0, 0.65f * nameA), textPx);
            Draw(font, nameX, nameY, name.c_str(), White(nameA), textPx);
        }
        // The call on the skin's bar - HOLESHOT, or FASTEST LAP and the time - spaced out, growing from the left.
        const float grow = Ease((t - 0.45f) / 0.3f);
        if (grow > 0.0f) {
            const float barTop = y + U(32), barH = U(16), barXb = X(94, 48), barW = U(156) * grow;  // (taller, its text bigger: the user)
            Slant(barXb, barTop, barW, barH, accent, accentDark);
            char call[40];
            if (p.holeshot) {
                snprintf(call, sizeof call, "HOLESHOT");
            } else {
                const int whole = static_cast<int>(p.lap / 60.0);
                if (whole > 0)
                    snprintf(call, sizeof call, "FASTEST LAP   %d:%06.3f", whole, p.lap - whole * 60.0);
                else
                    snprintf(call, sizeof call, "FASTEST LAP   %.3f", p.lap);
            }
            const float callPx = U(14.5f), spacing = U(2.2f);
            float callW = 0;
            for (const char* c = call; *c; ++c) {
                const char one[2] = { *c, 0 };
                callW += Wide(kFontBoard, one, callPx) + (c[1] ? spacing : 0.0f);
            }
            const float callA = Clamp((t - 0.6f) / 0.2f, 0.0f, 1.0f);
            if (callA > 0.0f) {
                float cx = std::round(barXb + kSlant * barH * 0.5f + (U(156) - callW) * 0.5f);
                const size_t callBegin = g_batch.size();
                for (const char* c = call; *c; ++c) {
                    const char one[2] = { *c, 0 };
                    Draw(kFontBoard, std::round(cx), std::round(barTop + (barH - callPx) * 0.5f), one, Alpha(callText, callA), callPx);
                    cx += Wide(kFontBoard, one, callPx) + spacing;
                }
                g_clips.push_back({ callBegin, g_batch.size(), barXb, barTop, barW + kSlant * barH, barH });
            }
            // (A light along the bar once it's there: a band of the bar's own slant, kept inside it.)
            const float run = (t - 0.8f) / 0.55f;
            if (run > 0.0f && run < 1.0f) {
                const float band = U(26), at = barXb + (U(156) - band) * run, glow = 0.5f * std::sin(3.14159f * run);
                const float k = kSlant * barH, half = band * 0.5f;
                const Vertex a{ at, barTop + barH, uv, uv, White(0.0f) }, b{ at + half, barTop + barH, uv, uv, White(glow) };
                const Vertex c{ at + half + k, barTop, uv, uv, White(glow) }, d{ at + k, barTop, uv, uv, White(0.0f) };
                const Vertex e{ at + band, barTop + barH, uv, uv, White(0.0f) }, f{ at + band + k, barTop, uv, uv, White(0.0f) };
                g_batch.insert(g_batch.end(), { a, b, c, a, c, d, b, e, f, b, f, c });
            }
        }
        const float edge = X(74, 49) + bodyW;  // (what's on it: up to its end at the bottom)
        // What's on it inside its run so far (clip ranges don't nest: the run's put round the pieces between
        // the ones already there, and theirs narrowed to it too).
        const float clipW = edge - x;
        size_t at = bodyBegin;
        std::vector<ClipRange> inner;
        while (!g_clips.empty() && g_clips.back().begin >= bodyBegin) {
            inner.insert(inner.begin(), g_clips.back());
            g_clips.pop_back();
        }
        const auto Cut = [&](size_t from, size_t to) {
            if (to > from)
                g_clips.push_back({ from, to, x, y, clipW, H + U(4) });
        };
        for (ClipRange c : inner) {
            Cut(at, c.begin);
            const float x0 = std::fmax(c.x, x), x1 = std::fmin(c.x + c.w, x + clipW);
            c.x = x0;
            c.w = std::fmax(0.0f, x1 - x0);
            g_clips.push_back(c);
            at = c.end;
        }
        Cut(at, g_batch.size());
    }
    // The plate over the body's start: the skin's colour, a light down its cut edge, the bike's logo on its
    // box (not known: its maker's colour) popping in.
    {
        const float shadow = std::fmax(1.0f, U(3));
        Slant(X(0, 56) + plateDx + shadow, y + shadow, U(82), H, Rgba(0, 0, 0, plain ? 0.2f : 0.35f), Rgba(0, 0, 0, plain ? 0.2f : 0.35f));
        Slant(X(0, 56) + plateDx, y, U(82), H, accent, accentDark);
        Slant(X(80, 56) + plateDx, y, std::fmax(1.0f, U(2)), H, White(0.4f), White(0.1f));
        const float pop = Back((t - 0.08f) / 0.4f);
        if (pop > 0.01f) {
            const float w = U(58) * pop, h = U(29) * pop;
            const float cx = X(41, 28) + plateDx, cy = y + U(28);
            const float x0 = std::round(cx - w * 0.5f), y0 = std::round(cy - h * 0.5f);
            const AtlasImage* logo = p.maker >= 1 && p.maker < standings::kMakerCount && g_makerLogoBig[p.maker].valid ? &g_makerLogoBig[p.maker]
                                     : p.maker >= 1 && p.maker < standings::kMakerCount && g_makerLogo[p.maker].valid  ? &g_makerLogo[p.maker] : nullptr;
            if (logo)
                Quad(x0, y0, x0 + std::round(w), y0 + std::round(h), logo->u0, logo->v0, logo->u1, logo->v1, White(Clamp(pop, 0.0f, 1.0f)));
            else
                RoundedRect(x0, y0, std::round(w), std::round(h), U(3), MakerColour(p.maker));
        }
    }
    // Faded in at the start and out as the plate goes.
    for (size_t v = begin; v < g_batch.size(); ++v)
        g_batch[v].color = Alpha(g_batch[v].color, fade);
}

void PopupsFrame(HWND window, double now)
{
    const Config& cfg = GetConfig();
    const auto NotHot = [] {
        for (auto& v : g_popupsHot)
            v = 0;
    };
    constexpr double kShow = 6.0;
    if (!cfg.standings || !cfg.standingsPopups) {
        g_popups.clear();
        g_popupsPlacing = false;
    }
    if (!cfg.standings || !cfg.standingsPopups || !SceneOnScreen() || GameMenuPageShown()) {
        NotHot();
        g_popupsDrag = TimerDrag{};
        return;
    }
    // The queue: waiting too long (hidden a while) dropped; the one up gone after its 6 s; the next one up.
    while (!g_popups.empty() && g_popups.front().shownAt < 0 && now - g_popups.front().queuedAt > 20.0)
        g_popups.erase(g_popups.begin());
    if (!g_popups.empty() && g_popups.front().shownAt >= 0 && now - g_popups.front().shownAt >= kShow)
        g_popups.erase(g_popups.begin());
    if (!g_popups.empty() && g_popups.front().shownAt < 0)
        g_popups.front().shownAt = now;
    const std::string& test = TestStandings();
    if (!test.empty() && test != "board" && test.compare(0, 5, "final") != 0) {  // (the test's popup, held)
        const size_t colon = test.find(':');
        StandingsPopup p;
        p.holeshot = test.compare(0, 8, "holeshot") == 0;
        p.maker = test.find("makers") != std::string::npos ? standings::kFantic : standings::kYamaha;
        p.number = "32";
        p.name = "Jordan Wells";
        p.lap = 61.2;
        p.shownAt = now - (colon != std::string::npos ? atof(test.c_str() + colon + 1) : 3.0);
        g_popups.assign(1, p);
    }
    RECT client;
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
        return;
    const int width = client.right, height = client.bottom;
    if (!g_popupsPlaceLoaded) {
        g_popupsPlace = ReadPopupsPlace();
        g_popupsPlaceLoaded = true;
    }
    // Its place: the card (300 x 56 at 1080 high, times its size), its pin beside it.
    const float ui = Clamp(height / 1080.0f, 0.6f, 2.0f);
    float x = 0, y = 0, w = 0, h = 0, u = 1, pin = 0, pinX = 0, pinY = 0;
    const auto Lay = [&] {
        u = height / 1080.0f * static_cast<float>(g_popupsPlace.size);
        w = std::round(300.0f * u);
        h = std::round(56.0f * u);
        pin = std::round(std::fmax(14.0f * ui, 20.0f * u));
        const float maxX = std::fmax(0.0f, width - w - pin - 4.0f * ui), maxY = std::fmax(0.0f, height - h);
        x = std::round(Clamp(static_cast<float>(g_popupsPlace.x) * width, 0.0f, maxX));
        y = std::round(Clamp(static_cast<float>(g_popupsPlace.y) * height, 0.0f, maxY));
        pinX = x + w + std::round(4.0f * ui);
        pinY = y;
    };
    Lay();
    // The mouse: dragging the card (or its outline), its corner to resize, the pin.
    float mx = -1, my = -1;
    const bool cursor = GameHasFocus() && GameCursorPos(mx, my) && mx >= 0 && my >= 0 && mx < width && my < height;
    static float lastMx = -1, lastMy = -1;
    static double movedAt = -1e9;
    if (cursor && (mx != lastMx || my != lastMy)) {
        movedAt = now;
        lastMx = mx;
        lastMy = my;
    }
    const bool up = !g_popups.empty() && g_popups.front().shownAt >= 0;
    const bool busy0 = g_popupsDrag.dragging || g_popupsDrag.resizing;
    const bool ghost = !up && !g_popupsPlacing && (busy0 || (cursor && now - movedAt < 3.0 && !HideGameOverlayNow(true)));
    const bool shown = up || g_popupsPlacing || ghost;
    const auto Inside = [&](float ax, float ay, float aw, float ah) { return cursor && mx >= ax && mx < ax + aw && my >= ay && my < ay + ah; };
    const bool wasDown = g_popupsMouse.down;
    PollKey(g_popupsMouse, VK_LBUTTON, false, now);
    const bool down = g_popupsMouse.down, pressed = down && !wasDown, released = !down && wasDown;
    const float grip = std::round(0.8f * pin);
    if (shown) {
        if (pressed && Inside(pinX, pinY, pin, pin)) {
            g_popupsPlace.pinned = !g_popupsPlace.pinned;
            WritePopupsPlace(g_popupsPlace);
            Log("standings popups: %s", g_popupsPlace.pinned ? "pinned" : "unpinned");
            if (g_popupsPlace.pinned && g_popupsPlacing) {
                g_popupsPlacing = false;
                Log("standings popups: placed at %.3f %.3f (size %.2f)", g_popupsPlace.x, g_popupsPlace.y, g_popupsPlace.size);
            }
        } else if (pressed && !g_popupsPlace.pinned && Inside(x + w - grip, y + h - grip, grip, grip)) {
            g_popupsDrag.resizing = true;
            g_popupsDrag.grabFromLeft = std::fmax(8.0f, mx - x);
            g_popupsDrag.startSize = static_cast<float>(g_popupsPlace.size);
        } else if (pressed && !g_popupsPlace.pinned && Inside(x, y, w, h)) {
            g_popupsDrag.dragging = true;
            g_popupsDrag.grabX = mx - x;
            g_popupsDrag.grabY = my - y;
        }
    }
    if (down && cursor && g_popupsDrag.dragging) {
        g_popupsPlace.x = Clamp((mx - g_popupsDrag.grabX) / width, 0.0f, 1.0f);
        g_popupsPlace.y = Clamp((my - g_popupsDrag.grabY) / height, 0.0f, 1.0f);
    } else if (down && cursor && g_popupsDrag.resizing) {
        g_popupsPlace.size = Clamp(g_popupsDrag.startSize * std::fmax(8.0f, mx - x) / g_popupsDrag.grabFromLeft, 0.4f, 4.0f);
    }
    if (released || !down) {
        if (g_popupsDrag.dragging || g_popupsDrag.resizing)
            WritePopupsPlace(g_popupsPlace);
        g_popupsDrag = TimerDrag{};
    }
    Lay();
    const bool busy = g_popupsDrag.dragging || g_popupsDrag.resizing;
    const bool hover = shown && (busy || Inside(x, y, w, h) || Inside(pinX, pinY, pin, pin));
    // (Its presses kept from the game: the card and its pin - pinned, the pin alone.)
    if (!shown) {
        NotHot();
        return;
    }
    g_popupsHot[0] = static_cast<int>(g_popupsPlace.pinned ? pinX : x);
    g_popupsHot[1] = static_cast<int>(g_popupsPlace.pinned ? pinY : y);
    g_popupsHot[2] = static_cast<int>(g_popupsPlace.pinned ? (hover ? pin : 0) : pinX + pin - x);
    g_popupsHot[3] = static_cast<int>(g_popupsPlace.pinned ? pin : h);
    const float scale = std::round(Clamp(std::fmin(height / 1080.0f, width / 1440.0f), 0.6f, 2.0f) * 20.0f) / 20.0f;  // (as the menu's)
    SubclassWindow(window);
    SavedState saved;
    SaveState(saved);
    if (EnsureResources(scale)) {
        g_batch.clear();
        g_keepRanges.clear();
        g_clips.clear();
        const int skin = cfg.standingsSkin;
        if (up) {
            const StandingsPopup& p = g_popups.front();
            BuildStandingsPopup(p, static_cast<float>(now - p.shownAt), kShow, x, y, u, skin);
        } else if (g_popupsPlacing) {
            // Being placed: a sample, held, and what to do under it.
            StandingsPopup sample;
            sample.holeshot = true;
            sample.maker = standings::kYamaha;
            sample.number = "1";
            sample.name = "Rider Name";
            BuildStandingsPopup(sample, 3.0f, 1e9, x, y, u, skin);
            const char* hint = "Drag the popups where you want them, then click the pin";
            const float hk = g_fonts[kFontSection].lineHeight > 0 ? std::round(15.0f * ui) / g_fonts[kFontSection].lineHeight : 1.0f;
            const float hw = TextWidthAt(kFontSection, hint, hk), pad = std::round(6.0f * ui);
            const float hx = std::round(Clamp(x, 0.0f, std::fmax(0.0f, width - hw - 2 * pad)));
            const float hy = y + h + std::round(8.0f * ui) + std::round(15.0f * ui) + 2 * pad <= height ? std::round(y + h + 8.0f * ui)
                                                                                                    : std::round(y - 8.0f * ui - 15.0f * ui - 2 * pad);
            RoundedRect(hx, hy, hw + 2 * pad, std::round(15.0f * ui) + 2 * pad, std::round(4.0f * ui), Rgba(12, 13, 17, 0.8f));
            TextScaled(kFontSection, hx + pad, hy + pad, hint, Rgba(255, 255, 255, 0.95f), hk);
        } else {
            // Where they go: a faint card, POPUPS on it.
            RoundedRect(x, y, w, h, std::round(0.12f * h), Rgba(12, 13, 17, 0.45f));
            const float k = g_fonts[kFontSection].lineHeight > 0 ? std::round(0.3f * h) / g_fonts[kFontSection].lineHeight : 1.0f;
            const float tw = TextWidthAt(kFontSection, "POPUPS", k);
            TextScaled(kFontSection, std::round(x + (w - tw) * 0.5f), std::round(y + (h - 0.3f * h) * 0.5f), "POPUPS", Rgba(255, 255, 255, 0.65f), k);
        }
        if (hover || ghost || g_popupsPlacing) {
            const float t = std::fmax(1.0f, std::round(scale));
            const uint32_t line = Rgba(255, 255, 255, hover ? 0.45f : 0.25f);
            Rect(x, y, w, t, line);
            Rect(x, y + h - t, w, t, line);
            Rect(x, y, t, h, line);
            Rect(x + w - t, y, t, h, line);
            if (!g_popupsPlace.pinned) {  // (the resizing corner)
                const float gx = x + w, gy = y + h;
                for (int i = 1; i <= 3; ++i) {
                    const float o = grip * (0.28f * i);
                    Segment(gx - o, gy - std::round(2 * t), gx - std::round(2 * t), gy - o, std::fmax(1.2f, t), Rgba(255, 255, 255, 0.5f));
                }
            }
            RoundedRect(pinX, pinY, pin, pin, std::round(0.2f * pin), Rgba(10, 12, 16, 0.72f));
            const bool pinHot = Inside(pinX, pinY, pin, pin);
            const uint32_t pinColor = g_popupsPlace.pinned ? Rgba(255, 196, 64, 1.0f) : (pinHot ? Rgba(255, 255, 255, 1.0f) : Rgba(200, 202, 210, 1.0f));
            PinIcon(pinX, pinY, pin, g_popupsPlace.pinned, pinColor);
        }
        DrawBatch(width, height);
    }
    RestoreState(saved);
}

}  // namespace

bool OverlayListeningForKey()
{
    // And a moment after: the key that answered may still be held. (Typing a preset's name too.)
    return g_panel.listening >= 0 || g_panel.renaming >= 0 || g_panel.searchFocus || (g_panel.listenEnded >= 0 && Seconds() - g_panel.listenEnded < 0.5);
}

void OverlayWarnReplays(bool modTurnedOn)
{
    if (g_panel.open) {
        g_panel.askReplayWarn = true;
        g_panel.warnModOn = modTurnedOn;
        g_panel.askChoice = 0;
    } else {
        g_closedWarning.shownAt = Seconds();
        g_closedWarning.modOn = modTurnedOn;
    }
}

bool OverlayPanelOpen() { return g_panel.open; }

void OverlayNameTags(NameTag* tags, int count, int width, int height, float dt, bool stateSaved, int depthFunc, bool report)
{
    if (!g_glLoaded || !g_glAvailable || count <= 0 || width <= 0 || height <= 0)
        return;
    const float ui = std::round(Clamp(std::fmin(height / 1080.0f, width / 1440.0f), 0.6f, 2.0f) * 20.0f) / 20.0f;  // (as the menu's)
    SavedState saved;
    GLboolean depthMask = GL_TRUE;
    if (!stateSaved) {
        SaveState(saved);
        g_gl.GetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
    }
    if (!EnsureTagResources(ui)) {
        if (!stateSaved)
            RestoreState(saved);
        return;
    }
    // The nearest first: they keep their place, one behind that would cover it moves up out of the way,
    // two lines at most - then it's left out (a full gate seen from its end).
    std::sort(tags, tags + count, [](const NameTag& a, const NameTag& b) { return a.distance < b.distance; });
    struct Box { float x0, y0, x1, y1; };
    static std::vector<Box> placed;
    placed.clear();
    g_tagBatch.clear();
    const float line = std::fmax(1.0f, g_fonts[kFontTab].lineHeight);
    for (int i = 0; i < count; ++i) {
        const NameTag& t = tags[i];
        const float k = t.height / line;
        const float padX = 0.36f * t.height, padY = 0.10f * t.height;
        // (Its place in the race in front, on a gold block of its own.)
        char placeText[8] = "";
        if (t.place > 0)
            snprintf(placeText, sizeof placeText, "%d", t.place);
        const float placeW = placeText[0] ? std::fmax(TextWidthAt(kFontTab, placeText, k) + 1.3f * padX, t.height + 2.0f * padY) : 0.0f;
        const float w = placeW + TextWidthAt(kFontTab, t.name, k) + 2.0f * padX, h = t.height + 2.0f * padY, gap = 0.08f * h;
        const float x = t.x - 0.5f * w;
        float wanted = 0;
        bool fits = false;
        for (int tries = 0; tries < 3 && !fits; ++tries) {
            fits = true;
            const float bottom = t.y - wanted;
            for (const Box& b : placed) {
                if (x < b.x1 && x + w > b.x0 && bottom > b.y0 + 0.5f && bottom - h < b.y1 - 0.5f) {
                    wanted = t.y - b.y0 + gap;  // (right over that one)
                    fits = false;
                    break;
                }
            }
        }
        if (!fits || wanted > 2.6f * h) {
            if (report)
                Log("gamer tags: F11: %s's tag crowded out (nearer riders' tags over its place, two lines up)", t.name);
            continue;
        }
        float lift = wanted;
        if (t.lift) {
            *t.lift += (wanted - *t.lift) * (1.0f - std::exp(-12.0f * dt));
            lift = *t.lift;
        }
        const float y = t.y - lift - h;
        placed.push_back(Box{ x, t.y - wanted - h, x + w, t.y - wanted });
        // A see-through plate, the name on it.
        const uint32_t plate = Rgba(58, 64, 74, 0.46f * t.alpha);
        const float u = 4.0f / kAtlasSize;
        const TagVertex a{ x, y, t.z, u, u, plate }, b{ x + w, y, t.z, u, u, plate };
        const TagVertex c{ x + w, y + h, t.z, u, u, plate }, d{ x, y + h, t.z, u, u, plate };
        g_tagBatch.insert(g_tagBatch.end(), { a, b, c, a, c, d });
        if (placeText[0]) {
            // (The podium: 1st gold, 2nd silver, 3rd bronze, a dark number on them; the rest dark grey, a white one.)
            const bool podium = t.place <= 3;
            const uint32_t block = t.place == 1 ? Rgba(255, 196, 64, 0.94f * t.alpha)
                                 : t.place == 2 ? Rgba(200, 204, 212, 0.94f * t.alpha)
                                 : t.place == 3 ? Rgba(205, 127, 50, 0.94f * t.alpha)
                                                : Rgba(40, 42, 48, 0.88f * t.alpha);
            const TagVertex pa{ x, y, t.z, u, u, block }, pb{ x + placeW, y, t.z, u, u, block };
            const TagVertex pc{ x + placeW, y + h, t.z, u, u, block }, pd{ x, y + h, t.z, u, u, block };
            g_tagBatch.insert(g_tagBatch.end(), { pa, pb, pc, pa, pc, pd });
            TagText(placeText, std::round(x + 0.5f * (placeW - TextWidthAt(kFontTab, placeText, k))), y + padY, t.z, k,
                    podium ? Rgba(20, 20, 24, 0.96f * t.alpha) : Rgba(255, 255, 255, 0.94f * t.alpha));
        }
        TagText(t.name, x + placeW + padX, y + padY, t.z, k, Rgba(255, 255, 255, 0.94f * t.alpha));
    }
    if (!g_tagBatch.empty()) {
        if (!depthFunc)
            g_gl.GetIntegerv(GL_DEPTH_FUNC, &depthFunc);
        if (g_gl.BindFramebuffer)
            g_gl.BindFramebuffer(kDrawFramebuffer, 0);
        g_gl.Viewport(0, 0, width, height);
        g_gl.Enable(GL_DEPTH_TEST);
        g_gl.DepthFunc(GL_LEQUAL);
        g_gl.DepthMask(GL_FALSE);
        g_gl.Disable(GL_CULL_FACE);
        g_gl.Disable(GL_SCISSOR_TEST);
        g_gl.Disable(GL_STENCIL_TEST);
        if (g_gl.BindFramebuffer)
            g_gl.Disable(kFramebufferSrgb);
        g_gl.Enable(GL_BLEND);
        g_gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        g_gl.BlendEquation(kFuncAdd);
        g_gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        g_gl.UseProgram(g_gpu.tagProgram);
        g_gl.Uniform2f(g_gpu.tagScreen, static_cast<GLfloat>(width), static_cast<GLfloat>(height));
        g_gl.Uniform1i(g_gpu.tagAtlas, 0);
        g_gl.ActiveTexture(kTexture0);
        g_gl.BindTexture(GL_TEXTURE_2D, g_gpu.texture);
        if (g_gl.BindSampler)
            g_gl.BindSampler(0, 0);
        g_gl.BindVertexArray(g_gpu.tagVao);
        g_gl.BindBuffer(kArrayBuffer, g_gpu.tagVbo);
        g_gl.BufferData(kArrayBuffer, static_cast<ptrdiff_t>(g_tagBatch.size() * sizeof(TagVertex)), g_tagBatch.data(), kStreamDraw);
        g_gl.DrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(g_tagBatch.size()));
        g_gl.DepthFunc(static_cast<GLenum>(depthFunc));
        static bool told = false;
        if (!told) {
            told = true;
            Log("gamer tags: drawn (%d in view, %s the effects)", count, stateSaved ? "with" : "without");
        }
    }
    if (!stateSaved) {
        g_gl.DepthMask(depthMask);
        RestoreState(saved);
    }
}

// The game's input events as they reach it (Linux: linux/input_linux.cpp; Windows has the window
// procedure above for the same).
bool OverlayTakesInput() { return g_menuOpen.load(std::memory_order_relaxed); }
void OverlayWheel(int notches) { g_wheelDelta += notches * 120; }
void OverlayGameKeyDown(int vk, bool repeat)
{
    g_keyMessages = true;
    if (vk == VK_ESCAPE && !repeat && !g_menuOpen.load(std::memory_order_relaxed))
        ++g_gameEscapes;
    // (No scan codes here: Left and Right Shift or Ctrl alike.)
    if (!repeat && !g_menuOpen.load(std::memory_order_relaxed) && g_pauseVk.load(std::memory_order_relaxed) != 0 &&
        static_cast<unsigned>(vk) == g_pauseVk.load(std::memory_order_relaxed))
        ++g_pausePresses;
}

bool HideGameOverlayNow(bool cursor)
{
    const Config& cfg = GetConfig();
    if (!(cursor ? cfg.hideCursor : cfg.hidePitBoard || cfg.hideGameSpeedo) || !SceneOnScreen() || GameMenuOverScene())
        return false;
    // The HUD: all the while you ride or watch (this panel open too: turned on, it goes at once).
    if (!cursor)
        return true;
    if (g_menuOpen.load(std::memory_order_relaxed))
        return false;
    return GetTickCount64() - g_lastMouseActivity.load(std::memory_order_relaxed) > kRevealMs;
}

int TakeGameEscapes()
{
    return g_gameEscapes.exchange(0);
}

bool GameCursorPos(float& x, float& y)
{
    const HWND window = g_gameWindow.load(std::memory_order_relaxed);
    POINT p;
    if (!window || !GetCursorPos(&p) || !ScreenToClient(window, &p))
        return false;
    x = static_cast<float>(p.x);
    y = static_cast<float>(p.y);
    return true;
}

// ---- The replay controls (replayui.h) ------------------------------------------------------------
// A bar along the bottom over a replay the game plays (never riding or spectating), in the menu's colours:
//     REPLAY  NAME                       status                              1:23.4 / 5:40.0
//     [=================o-------------|-------|-------------------------------------------]  the timeline
//     [<<] [>||] [>>]   [-] 100% [+]                         CAMERA [VIEW] [FREE] [CHASE] [HELMET]
//     KEYFRAMES [ADD] [DELETE] [CLEAR] [PLAY]   FOV ---o--- 85     [GREEN SCREEN] [VIEW CONTROLS] [HIDE]
// It fades away once the mouse has been still a few seconds (moved: back), and hides with the game's menu.
KeyState g_replayMouse;
struct ReplayKeys {
    KeyState hide, play, back, forward, slower, faster, freeCam, addKey, playKeys, green;
};
ReplayKeys g_replayKeys;
struct ReplayBar {
    bool   dragTime = false, dragFov = false, dragRoll = false;
    bool   wheelOpen = false;   // (the camera wheel up: CHANGE CAMERA)
    double wheelAt = -1;
    double dragAt = 0;
    double previewAt = -1, previewSent = -1;  // (the timeline dragged: the last moment sent, and when)
    int    holdButton = 0;  // (◀◀ / ▶▶ held with the mouse: -1 / 1)
    int    holdKey = 0;     // (their keys held)
    float  lastMx = -1, lastMy = -1;
    double movedAt = -1e9;
    double hiddenSince = -1;
    float  alpha = 0;
    double alphaAt = -1;
    bool   aiming = false;   // (the right button held in the free camera: the mouse aims it)
    POINT  aimAt{};          // (where the cursor is held meanwhile, on the screen)
} g_replayBar;

void SetReplayHot(float x, float y, float w, float h)
{
    g_replayHot[0] = static_cast<int>(x);
    g_replayHot[1] = static_cast<int>(y);
    g_replayHot[2] = static_cast<int>(w);
    g_replayHot[3] = static_cast<int>(h);
}

void FormatReplayTime(double seconds, char* out, size_t size)
{
    seconds = std::max(0.0, seconds);
    const int tenths = static_cast<int>(seconds * 10.0);
    snprintf(out, size, "%d:%02d.%d", tenths / 600, (tenths / 10) % 60, tenths % 10);
}

// The keys (KEYBINDS > REPLAY), polled while a replay plays and the menu's closed.
void ReplayHotkeys(double now, bool focus)
{
    const Config& cfg = GetConfig();
    ReplayKeys& k = g_replayKeys;
    const bool can = focus && !replayui::TypingInConsole();
    const auto Poll = [&](KeyState& key, int vk) { return PollKey(key, can ? vk : 0, false, now); };
    if (Poll(k.hide, cfg.replayHideKey))
        replayui::ToggleShown();
    if (Poll(k.play, cfg.replayPlayKey))
        replayui::TogglePause();
    if (Poll(k.slower, cfg.replaySlowerKey))
        replayui::Slower();
    if (Poll(k.faster, cfg.replayFasterKey))
        replayui::Faster();
    if (Poll(k.freeCam, cfg.replayFreeCamKey))
        replayui::ToggleFreeCam();
    if (Poll(k.addKey, cfg.replayAddKeyKey))
        replayui::AddKeyframe();
    if (Poll(k.playKeys, cfg.replayPlayKeysKey))
        replayui::PlayKeyframes();
    if (Poll(k.green, cfg.replayGreenKey))
        replayui::SetGreenScreen(!replayui::GreenScreen());
    // Back / on: pressed once, a few seconds; held, the game's rewind / skip key held down.
    Poll(k.back, cfg.replayBackKey);
    Poll(k.forward, cfg.replayForwardKey);
    const int want = k.back.down ? -1 : k.forward.down ? 1 : 0;
    if (want != g_replayBar.holdKey) {
        g_replayBar.holdKey = want;
        if (g_replayBar.holdButton == 0)
            replayui::Hold(want);
    }
}

void ReplayBarFrame(HWND window, double now)
{
    ReplayBar& bar = g_replayBar;
    if (!replayui::BarUp()) {
        SetReplayHot(0, 0, 0, 0);
        g_replayAiming = false;
        if (bar.holdButton != 0 || bar.holdKey != 0)
            replayui::Hold(0);
        bar = ReplayBar{};
        return;
    }
    SubclassWindow(window);  // (the game's own keys followed; clicks on the bar kept from the game)
    const bool focus = GameHasFocus();
    const bool real = replayui::Active();  // (a replay the game plays: not the test picture - then nothing is taken)
    if (real)
        ReplayHotkeys(now, focus);
    // Hidden off the race and with the game's own menu over it (a quarter of a second of either).
    const bool menuOver = !SceneOnScreen() || GameMenuPageShown();
    if (!menuOver)
        bar.hiddenSince = -1;
    else if (bar.hiddenSince < 0)
        bar.hiddenSince = now;
    RECT client;
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
        return;
    const int width = client.right, height = client.bottom;
    float mx = -1, my = -1;
    const bool cursor = focus && GameCursorPos(mx, my) && mx >= 0 && my >= 0 && mx < width && my < height;
    // The free camera aimed: the right button held and the mouse moved (the cursor held where it was pressed).
    const bool freeCam = replayui::CameraMode() == replayui::Camera::Free && !replayui::KeyframesPlaying();
    g_replayAiming = freeCam && real;
    {
        const bool right = focus && freeCam && real && (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        if (right && !bar.aiming) {
            const bool onBar = g_replayHot[2].load() > 0 && mx >= g_replayHot[0].load() && my >= g_replayHot[1].load() &&
                               mx < g_replayHot[0].load() + g_replayHot[2].load() && my < g_replayHot[1].load() + g_replayHot[3].load();
            if (cursor && !onBar && GetCursorPos(&bar.aimAt))
                bar.aiming = true;
        } else if (!right) {
            bar.aiming = false;
        }
        POINT p;
        if (bar.aiming && GetCursorPos(&p)) {
            const int dx = p.x - bar.aimAt.x, dy = p.y - bar.aimAt.y;
            if (dx != 0 || dy != 0) {
                replayui::Look(dx, dy);
                if (!SetCursorPos(bar.aimAt.x, bar.aimAt.y))
                    bar.aimAt = p;  // (the pointer can't be held: the next move from here)
            }
        }
    }
    {
        // (The wheel with the right button held: the free camera rolled, 5 deg a notch.)
        const int wheel = g_replayWheel.exchange(0);
        if (wheel != 0 && freeCam && real)
            replayui::Roll(wheel / 120.0 * 0.08726646);
    }
    if (bar.aiming) {  // (aiming isn't the mouse wanting the bar)
        bar.lastMx = mx;
        bar.lastMy = my;
    }
    if (cursor && (std::fabs(mx - bar.lastMx) > 1.5f || std::fabs(my - bar.lastMy) > 1.5f)) {
        if (bar.lastMx >= 0)
            bar.movedAt = now;
        bar.lastMx = mx;
        bar.lastMy = my;
    }
    const float scale = std::round(Clamp(std::fmin(height / 1080.0f, width / 1440.0f), 0.6f, 2.0f) * 20.0f) / 20.0f;  // (as the menu's)
    SavedState saved;
    SaveState(saved);
    if (!EnsureResources(scale)) {
        RestoreState(saved);
        return;
    }
    const float s = g_atlasScale;
    const auto S = [s](float v) { return std::round(v * s); };

    // Where it goes.
    const float pad = S(18), headerH = S(24), lineH = S(38), rowH = S(36), rowGap = S(12);
    const float barW = std::round(std::fmin(static_cast<float>(width) - S(48), S(1180)));
    const float barH = pad + headerH + lineH + rowH + rowGap + rowH + pad;
    const float bx = std::round((width - barW) * 0.5f), by = std::round(height - S(26) - barH);
    const auto Inside = [&](float x, float y, float w, float h) { return cursor && mx >= x && mx < x + w && my >= y && my < y + h; };
    const bool overBar = Inside(bx, by, barW, barH);

    // Shown: wanted, not under the game's menu, and the mouse moved lately (or on it, or busy with it).
    static const bool testBar = GetEnvironmentVariableA("MXCAM_TEST_REPLAY_BAR", nullptr, 0) > 0;  // (tests: always up)
    const bool busy = bar.dragTime || bar.dragFov || bar.dragRoll || bar.wheelOpen || bar.holdButton != 0;
    const bool wanted = replayui::Shown() && (testBar || !(menuOver && now - bar.hiddenSince >= 0.25));
    const bool awake = testBar || busy || overBar || now - bar.movedAt < 3.0;
    const double dt = bar.alphaAt >= 0 ? Clamp(now - bar.alphaAt, 0.0, 0.1) : 0.0;
    bar.alphaAt = now;
    const float target = wanted && awake ? 1.0f : 0.0f;
    bar.alpha += (target - bar.alpha) * static_cast<float>(Clamp(dt / (target > bar.alpha ? 0.12 : 0.4), 0.0, 1.0));
    if (target == 0.0f && bar.alpha < 0.02f)
        bar.alpha = 0.0f;
    if (bar.alpha <= 0.0f || !wanted) {
        SetReplayHot(0, 0, 0, 0);
        if (bar.holdButton != 0) {
            bar.holdButton = 0;
            replayui::Hold(bar.holdKey);
        }
        if (bar.dragFov)
            replayui::CommitFov();
        bar.dragTime = bar.dragFov = bar.dragRoll = bar.wheelOpen = false;
        RestoreState(saved);
        return;
    }
    const bool live = bar.alpha > 0.5f && real;  // (taking the mouse)
    SetReplayHot(bx, by, live ? barW : 0, barH);
    const bool wasDown = g_replayMouse.down;
    PollKey(g_replayMouse, VK_LBUTTON, false, now);
    const bool down = g_replayMouse.down, pressed = live && down && !wasDown, released = !down && wasDown;

    g_batch.clear();
    g_keepRanges.clear();
    g_clips.clear();
    const float thin = std::fmax(1.0f, S(1));
    const float uv = 4.0f / kAtlasSize;
    const auto Tri = [&](float x0, float y0, float x1, float y1, float x2, float y2, uint32_t c) {
        const Vertex a{ x0, y0, uv, uv, c }, b{ x1, y1, uv, uv, c }, d{ x2, y2, uv, uv, c };
        g_batch.insert(g_batch.end(), { a, b, d });
    };
    const uint32_t gold = Rgba(255, 200, 70, 1.0f), amber = Rgba(255, 176, 64, 1.0f);
    const uint32_t green = Rgba(40, 200, 90, 1.0f);
    const uint32_t groupName = Rgba(146, 146, 154, 1.0f);  // (the groups' names: quiet, so the controls stand out)
    const uint32_t ink = White(0.95f);
    const auto Diamond = [&](float cx, float cy, float r, uint32_t c) {
        Tri(cx, cy - r, cx + r, cy, cx, cy + r, c);
        Tri(cx, cy - r, cx, cy + r, cx - r, cy, c);
    };

    // The panel (as the menu's cards): a soft shadow under it, a faint outline, dark glass shaded top to
    // bottom with a red glow rising from its bottom, a light along its top, the menu's colour across the
    // middle of its top edge.
    const float pr = S(14);
    for (int i = 4; i >= 1; --i) {
        const float e = S(3.0f * i);
        RoundedRect(bx - e, by - e + S(6), barW + 2 * e, barH + 2 * e, pr + e, Dark(0, 0, 0, 0.07f));
    }
    RoundedRect(bx - thin, by - thin, barW + 2 * thin, barH + 2 * thin, pr + thin, White(0.11f));
    GradientRounded(bx, by, barW, barH, pr, Dark(30, 30, 34, 0.94f), Dark(11, 11, 13, 0.94f));
    GlowRounded(bx, by, barW, barH, pr,
                GlowSpec{ bx + barW * 0.5f, by + barH + S(12), barW * 0.6f, barH * 0.85f, AccentC(200, 16, 24, 0),
                          AccentC(200, 16, 24, 1), AccentC(200, 16, 24, 2), 0.14f });
    Rect(bx + pr, by + thin, barW - 2 * pr, thin, White(0.07f));
    {
        const float lw = std::fmax(1.0f, S(2)), half = std::round(barW * 0.32f);
        GradientH(bx + barW * 0.5f - half, by - thin, half, lw, Faded(kAccent, 0.0f), kAccentHot);
        GradientH(bx + barW * 0.5f, by - thin, half, lw, kAccentHot, Faded(kAccent, 0.0f));
    }

    // ---- The header: REPLAY on a red tag, the replay's name; what's going on; the time ----
    double at = 0, length = 0;
    const bool placed = replayui::Where(at, length);
    const float hx = bx + pad, hy = by + pad;
    const float headMid = hy + headerH * 0.5f;
    const float smallY = std::round(headMid - LineHeight(kFontSmall) * 0.5f);
    float headLeft = hx;
    {
        const float tagW = std::round(TextWidth(kFontSmall, "REPLAY", S(2)) + S(18)), tagH = S(22);
        const float tagY = std::round(headMid - tagH * 0.5f);
        GradientRounded(hx, tagY, tagW, tagH, S(5), kAccentHot, kAccentDeep);
        Rect(hx + S(5), tagY + thin, tagW - S(10), thin, White(0.25f));
        Text(kFontSmall, hx + S(9), smallY, "REPLAY", White(1.0f), S(2));
        headLeft = hx + tagW + S(12);
        replayfeed::Position pos;
        if (replayfeed::Now(pos) && !pos.name.empty()) {
            std::string name = pos.name;
            for (char& c : name)
                c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
            while (name.size() > 4 && TextWidth(kFontSmall, name.c_str(), S(1)) > barW * 0.3f)
                name.erase(name.size() - 4);
            Text(kFontSmall, headLeft, smallY, name.c_str(), Rgba(190, 190, 196, 1.0f), S(1));
            headLeft += TextWidth(kFontSmall, name.c_str(), S(1)) + S(12);
        }
    }
    float headRight = bx + barW - pad;
    {
        // (Where it is, bright; " / " and how long it is, dimmer.)
        char a1[16], a2[24];
        if (placed) {
            FormatReplayTime(bar.dragTime ? bar.dragAt : at, a1, sizeof a1);
            char total[16];
            FormatReplayTime(length, total, sizeof total);
            snprintf(a2, sizeof a2, " / %s", total);
        } else {
            snprintf(a1, sizeof a1, "-:--.-");
            snprintf(a2, sizeof a2, " / -:--.-");
        }
        const float w2 = TextWidth(kFontValue, a2, 0), w1 = TextWidth(kFontValue, a1, 0);
        const float vy = std::round(headMid - LineHeight(kFontValue) * 0.5f);
        Text(kFontValue, headRight - w2, vy, a2, Rgba(128, 128, 136, 1.0f), 0);
        Text(kFontValue, headRight - w2 - w1, vy, a1, placed ? White(1.0f) : kDim, 0);
        headRight -= w1 + w2 + S(12);
    }
    {
        // (In the middle, on a chip: what the game said last, a seek going on, a key the mod can't press, the
        // green screen; in free cam with nothing else, how to look around.)
        const char* missing = nullptr;
        char said[160] = "";
        uint32_t tone = ink;
        bool pulse = false;
        const char* status = replayui::Status(now);
        if (status[0]) {
            snprintf(said, sizeof said, "%s", status);
        } else if (replayui::Seeking()) {
            snprintf(said, sizeof said, "GOING THERE...");
            pulse = true;
        } else if (!replayui::KeysUsable(missing)) {
            snprintf(said, sizeof said, "THE GAME'S %s KEY IS A CONTROLLER BUTTON - SET A KEYBOARD KEY FOR IT IN THE GAME", missing);
            tone = amber;
        } else if (replayui::GreenScreen()) {
            snprintf(said, sizeof said, "GREEN SCREEN");
            tone = green;
        } else if (freeCam) {
            snprintf(said, sizeof said, bar.aiming ? "LOOKING AROUND - SCROLL TO ROLL" : "HOLD THE RIGHT MOUSE BUTTON: DRAG TO LOOK AROUND, SCROLL TO ROLL");
            tone = groupName;
        }
        if (said[0]) {
            const float sw = TextWidth(kFontSmall, said, S(1));
            const float cw = std::round(sw + S(32)), ch = S(22);
            const float room = headRight - headLeft;
            float cx0 = std::round(bx + (barW - cw) * 0.5f);
            if (cw <= room)
                cx0 = Clamp(cx0, headLeft, headRight - cw);  // (kept clear of the name and the time)
            const float cy0 = std::round(headMid - ch * 0.5f);
            RoundedRect(cx0, cy0, cw, ch, ch * 0.5f, Faded(tone, 0.13f));
            const float dot = pulse ? 0.45f + 0.55f * static_cast<float>(0.5 + 0.5 * std::sin(now * 7.0)) : 1.0f;
            Disc(cx0 + S(12), headMid, S(3), Faded(tone, dot));
            Text(kFontSmall, cx0 + S(21), smallY, said, tone, S(1));
        }
    }

    // ---- The timeline ----
    const float tx = bx + pad, tw = barW - 2 * pad;
    const float ty = by + pad + headerH + std::round(lineH * 0.5f);
    const bool onTrack = live && Inside(tx - S(6), ty - S(14), tw + S(12), S(28));
    const bool trackHot = onTrack || bar.dragTime;
    const float trackH = trackHot ? S(8) : S(6);
    const auto TimeAtX = [&](float x) { return length * Clamp((x - tx) / tw, 0.0f, 1.0f); };
    const auto XAtTime = [&](double t) { return tx + tw * static_cast<float>(length > 0 ? Clamp(t / length, 0.0, 1.0) : 0.0); };
    RoundedRect(tx, ty - trackH * 0.5f, tw, trackH, trackH * 0.5f, White(0.11f));
    if (placed && length > 0) {
        // A keyframe under the mouse (the nearest to it, over its diamond): edged white, in front of the others (and
        // the knob), its number and time on the tag; pressed: the replay taken to it.
        int hotKey = -1;
        double hotKeyAt = 0;
        {
            const std::vector<double>& keys = replayui::KeyframeTimes();
            float nearest = 1e9f;
            if (live && cursor && !bar.dragTime && std::fabs(my - ty) <= S(12))
                for (size_t i = 0; i < keys.size(); ++i) {
                    if (keys[i] < 0 || keys[i] > length)
                        continue;
                    const float dist = std::fabs(mx - std::round(XAtTime(keys[i])));
                    if (dist <= S(10) && dist < nearest) {
                        nearest = dist;
                        hotKey = static_cast<int>(i);
                    }
                }
            static const int testHot = [] {  // (tests: MXCAM_TEST_REPLAY_KEYHOVER=n - that one shown hovered)
                char text[8] = "";
                return GetEnvironmentVariableA("MXCAM_TEST_REPLAY_KEYHOVER", text, sizeof text) > 0 ? atoi(text) : -1;
            }();
            if (testHot >= 0 && !real && testHot < static_cast<int>(keys.size()))
                hotKey = testHot;
            if (hotKey >= 0)
                hotKeyAt = keys[static_cast<size_t>(hotKey)];
        }
        if (pressed && hotKey >= 0) {
            replayui::SeekTo(hotKeyAt);
        } else if (pressed && onTrack) {
            bar.dragTime = true;
            bar.dragAt = TimeAtX(mx);
        }
        if (bar.dragTime && cursor)
            bar.dragAt = TimeAtX(mx);
        // (Dragged: the replay sent there as it goes - a few times a second, as fast as the game's skip and
        // rewind keys get there - so what's at the mouse shows; let go: there.)
        if (bar.dragTime && !released && std::fabs(bar.dragAt - bar.previewAt) > 0.5 && now - bar.previewSent > 0.12) {
            bar.previewAt = bar.dragAt;
            bar.previewSent = now;
            replayui::SeekPreview(bar.dragAt);
        }
        if (bar.dragTime && released) {
            bar.dragTime = false;
            bar.previewAt = -1;
            replayui::SeekPreview(bar.dragAt);
        }
        const double shown = bar.dragTime ? bar.dragAt : at;
        const float px = XAtTime(shown);
        // (The mouse over it: a lighter band up to the mouse, as a video player's.)
        if (onTrack && !bar.dragTime) {
            const float hxm = Clamp(mx, tx, tx + tw);
            if (hxm > tx + trackH)
                RoundedRect(tx, ty - trackH * 0.5f, hxm - tx, trackH, trackH * 0.5f, White(0.10f));
        }
        if (px > tx + 1)
            ShadedQuad(tx + trackH * 0.5f, ty - trackH * 0.5f, px, ty + trackH * 0.5f, kAccentDeep, kAccentHot, kAccentHot, kAccentDeep);
        if (px > tx)
            Disc(tx + trackH * 0.5f, ty, trackH * 0.5f, kAccentDeep);
        // The keyframes: gold diamonds on the track.
        const std::vector<double>& keyTimes = replayui::KeyframeTimes();
        for (size_t i = 0; i < keyTimes.size(); ++i) {
            const double k = keyTimes[i];
            if (k < 0 || k > length || static_cast<int>(i) == hotKey)
                continue;
            const float kx = std::round(XAtTime(k)), d = trackHot ? S(7) : S(6);
            Diamond(kx, ty, d + std::fmax(1.0f, S(1.5f)), Dark(8, 8, 10, 1.0f));
            Diamond(kx, ty, d, gold);
        }
        // The knob: a glow of the menu's colour round it while it's taken, a shadow, white with a red middle.
        const float knob = trackHot ? S(9) : S(7);
        if (trackHot) {
            Disc(px, ty, knob * 2.1f, Faded(kAccent, 0.12f));
            Disc(px, ty, knob * 1.55f, Faded(kAccent, 0.18f));
        }
        Disc(px, ty + S(1), knob + thin * 1.5f, Dark(0, 0, 0, 0.6f));
        Disc(px, ty, knob, White(1.0f));
        Disc(px, ty, std::round(knob * 0.45f), kAccent);
        // The keyframe under the mouse, last: over everything on the track.
        const float hotKeyX = hotKey >= 0 ? std::round(XAtTime(hotKeyAt)) : 0.0f;
        if (hotKey >= 0) {
            const float d = S(8), edge = std::fmax(2.0f, S(2.5f));
            Diamond(hotKeyX, ty + S(1), d + edge + thin * 1.5f, Dark(0, 0, 0, 0.6f));
            Diamond(hotKeyX, ty, d + edge, White(1.0f));
            Diamond(hotKeyX, ty, d, gold);
        }
        // The time under the mouse (or the keyframe's number and time), on a tag pointing at it.
        if (trackHot || hotKey >= 0) {
            char hoverText[40];
            if (hotKey >= 0) {
                char when[16];
                FormatReplayTime(hotKeyAt, when, sizeof when);
                snprintf(hoverText, sizeof hoverText, "KEYFRAME %d  %s", hotKey + 1, when);
            } else {
                FormatReplayTime(bar.dragTime ? bar.dragAt : TimeAtX(mx), hoverText, sizeof hoverText);
            }
            const float hw = std::round(TextWidth(kFontSmall, hoverText, S(1)) + S(16)), hh = std::round(LineHeight(kFontSmall) + S(8));
            const float hxc = hotKey >= 0 ? hotKeyX : bar.dragTime ? px : Clamp(mx, tx, tx + tw);
            const float bx2 = std::round(Clamp(hxc - hw * 0.5f, bx + S(4), bx + barW - hw - S(4))), by2 = std::round(ty - S(18) - hh);
            const uint32_t tagColor = Dark(40, 40, 46, 0.97f);
            RoundedRect(bx2 - thin, by2 - thin, hw + 2 * thin, hh + 2 * thin, S(5) + thin, White(0.14f));
            RoundedRect(bx2, by2, hw, hh, S(5), tagColor);
            const float tipX = Clamp(hxc, bx2 + S(8), bx2 + hw - S(8));
            Tri(tipX - S(5), by2 + hh, tipX + S(5), by2 + hh, tipX, by2 + hh + S(5), tagColor);
            Text(kFontSmall, bx2 + S(8), by2 + S(4), hoverText, White(1.0f), S(1));
        }
    } else {
        const char* wait = "FINDING WHERE THE REPLAY IS...";
        const float ww = TextWidth(kFontSmall, wait, S(1));
        Text(kFontSmall, std::round(tx + (tw - ww) * 0.5f), std::round(ty + S(8)), wait, kDim, S(1));
        bar.dragTime = false;
    }

    // ---- Buttons: dark plates with a fine outline; on = the menu's colour (green screen: green) ----
    const float bh = rowH - S(4);
    const float br = S(6), ri = std::fmax(br - thin, 1.0f);
    struct Shade { uint32_t top, bottom; };
    const auto ShadeOf = [&](bool on, bool hot, bool held, bool isGreen) -> Shade {
        if (on && isGreen)
            return { hot ? Rgba(76, 228, 128, 1.0f) : Rgba(52, 208, 104, 1.0f), Rgba(20, 126, 58, 1.0f) };
        if (on)
            return { hot ? Accent(252, 76, 82, 1.0f) : Accent(232, 44, 52, 1.0f), kAccentDeep };
        if (held)
            return { Dark(22, 22, 25, 1.0f), Dark(30, 30, 34, 1.0f) };
        if (hot)
            return { Dark(64, 64, 71, 1.0f), Dark(40, 40, 45, 1.0f) };
        return { Dark(44, 44, 50, 1.0f), Dark(27, 27, 31, 1.0f) };
    };
    const auto EdgeOf = [&](bool on, bool hot, bool isGreen) {
        if (on)
            return isGreen ? Rgba(110, 240, 156, 1.0f) : Accent(255, 100, 106, 1.0f);
        return hot ? Rgba(128, 128, 136, 1.0f) : Rgba(66, 66, 73, 1.0f);
    };
    // (A plate's fill, x0 to x0 + w: rounded only at its group's ends.)
    const auto Fill = [&](float x0, float y0, float w, float h, bool first, bool last, const Shade& sh, bool shine) {
        GradientRounded(x0, y0, w, h, ri, sh.top, sh.bottom);
        if (!first)
            GradientV(x0, y0, ri, h, sh.top, sh.bottom);
        if (!last)
            GradientV(x0 + w - ri, y0, ri, h, sh.top, sh.bottom);
        Rect(x0 + (first ? ri : 0), y0, w - (first ? ri : 0) - (last ? ri : 0), thin, White(shine ? 0.24f : 0.07f));
    };
    const auto Caption = [&](float x0, float y0, float w, const char* label, bool enabled) {
        if (!label || !label[0])
            return;
        const float lw = TextWidth(kFontSmall, label, S(2));
        Text(kFontSmall, std::round(x0 + (w - lw) * 0.5f), std::round(y0 + (bh - LineHeight(kFontSmall)) * 0.5f), label,
             enabled ? ink : kDim, S(2));
    };
    const auto Button = [&](float x0, float y0, float w, const char* label, bool on, bool enabled, bool isGreen = false) {
        const bool hot = live && enabled && Inside(x0, y0, w, bh);
        RoundedRect(x0, y0, w, bh, br, EdgeOf(on, hot, isGreen));
        Fill(x0 + thin, y0 + thin, w - 2 * thin, bh - 2 * thin, true, true, ShadeOf(on, hot, hot && down, isGreen), on);
        Caption(x0, y0, w, label, enabled);
        return hot && pressed;
    };
    // Joined buttons: one outline, a hairline between them; which was pressed (-1: none).
    const auto Segments = [&](float x0, float y0, int n, const char* const* labels, const float* widths, const bool* on,
                              const bool* enabled) {
        float total = 0;
        bool anyHot = false;
        for (int i = 0; i < n; ++i) {
            anyHot = anyHot || (live && enabled[i] && Inside(x0 + total, y0, widths[i], bh));
            total += widths[i];
        }
        RoundedRect(x0, y0, total, bh, br, EdgeOf(false, anyHot, false));
        int clicked = -1;
        float sx = x0;
        for (int i = 0; i < n; ++i) {
            const bool hot = live && enabled[i] && Inside(sx, y0, widths[i], bh);
            const bool last = i == n - 1;
            Fill(sx + thin, y0 + thin, widths[i] - thin - (last ? thin : 0), bh - 2 * thin, i == 0, last,
                 ShadeOf(on[i], hot, hot && down, false), on[i]);
            Caption(sx, y0, widths[i], labels[i], enabled[i]);
            if (hot && pressed)
                clicked = i;
            sx += widths[i];
        }
        return clicked;
    };
    const auto Fit = [&](const char* label) { return std::round(TextWidth(kFontSmall, label, S(2)) + S(28)); };
    const auto Label = [&](float x0, float y0, const char* text) {
        Text(kFontSmall, x0, std::round(y0 + (bh - LineHeight(kFontSmall)) * 0.5f), text, groupName, S(2));
        return x0 + TextWidth(kFontSmall, text, S(2)) + S(10);
    };
    const auto Divider = [&](float x0, float y0) { Rect(std::round(x0), y0 + S(7), thin, bh - S(14), White(0.10f)); };
    const uint32_t iconColor = White(1.0f);

    // Row 1: playback; the speed; the camera.
    const float r1 = by + pad + headerH + lineH + S(2);
    float x = bx + pad;
    {
        // ◀◀ (held: the game's rewind key held), ▶ / ❚❚ (lit: the main button), ▶▶ (held: fast forward).
        const float iw = S(48), pw = S(62);
        const char* const labels[] = { "", "", "" };
        const float widths[] = { iw, pw, iw };
        const bool on[] = { replayui::Holding() < 0, true, replayui::Holding() > 0 };
        const bool enabled[] = { true, true, true };
        const int hit = Segments(x, r1, 3, labels, widths, on, enabled);
        if (hit == 0) {
            bar.holdButton = -1;
            replayui::Hold(-1);
        } else if (hit == 1) {
            replayui::TogglePause();
        } else if (hit == 2) {
            bar.holdButton = 1;
            replayui::Hold(1);
        }
        const float cy = r1 + bh * 0.5f, a = S(7);
        {
            const float cx = x + iw * 0.5f;
            Tri(cx, cy - a, cx, cy + a, cx - a * 1.1f, cy, iconColor);
            Tri(cx + a * 1.1f, cy - a, cx + a * 1.1f, cy + a, cx, cy, iconColor);
        }
        {
            const float cx = x + iw + pw * 0.5f, b = S(8);
            if (replayui::Paused()) {
                Tri(cx - b * 0.65f, cy - b, cx - b * 0.65f, cy + b, cx + b, cy, iconColor);
            } else {
                Rect(cx - b * 0.75f, cy - b, b * 0.55f, 2 * b, iconColor);
                Rect(cx + b * 0.2f, cy - b, b * 0.55f, 2 * b, iconColor);
            }
        }
        {
            const float cx = x + iw + pw + iw * 0.5f;
            Tri(cx - a * 1.1f, cy - a, cx - a * 1.1f, cy + a, cx, cy, iconColor);
            Tri(cx, cy - a, cx, cy + a, cx + a * 1.1f, cy, iconColor);
        }
        x += iw + pw + iw + S(18);
        if (bar.holdButton != 0 && (released || !down)) {
            bar.holdButton = 0;
            replayui::Hold(bar.holdKey);
        }
        Divider(x, r1);
        x += S(18);
        // Speed: [ - | 100% | + ]
        x = Label(x, r1, "SPEED");
        char speed[16];
        const double sp = replayui::Speed();
        if (sp >= 1.0 && std::fabs(sp - std::round(sp)) < 0.01 && sp > 1.0)
            snprintf(speed, sizeof speed, "%dx", static_cast<int>(std::lround(sp)));
        else
            snprintf(speed, sizeof speed, "%d%%", static_cast<int>(std::lround(sp * 100)));
        const float sb = S(34), spw = std::fmax(S(66), TextWidth(kFontValue, speed, 0) + S(20));
        const char* const labels2[] = { "", "", "" };
        const float widths2[] = { sb, spw, sb };
        const bool on2[] = { false, false, false };
        const bool enabled2[] = { sp > 0.11, false, sp < 7.9 };
        const int hit2 = Segments(x, r1, 3, labels2, widths2, on2, enabled2);
        if (hit2 == 0)
            replayui::Slower();
        else if (hit2 == 2)
            replayui::Faster();
        const float my2 = r1 + bh * 0.5f, arm = S(5), w2 = std::fmax(2.0f, S(2));
        Rect(std::round(x + sb * 0.5f - arm), std::round(my2 - w2 * 0.5f), 2 * arm, w2, enabled2[0] ? iconColor : kDim);
        const float px2 = x + sb + spw + sb * 0.5f;
        Rect(std::round(px2 - arm), std::round(my2 - w2 * 0.5f), 2 * arm, w2, enabled2[2] ? iconColor : kDim);
        Rect(std::round(px2 - w2 * 0.5f), std::round(my2 - arm), w2, 2 * arm, enabled2[2] ? iconColor : kDim);
        Text(kFontValue, std::round(x + sb + (spw - TextWidth(kFontValue, speed, 0)) * 0.5f), std::round(r1 + (bh - LineHeight(kFontValue)) * 0.5f),
             speed, sp != 1.0 ? kAccentHot : White(1.0f), 0);
        x += sb + spw + sb;
    }
    const float speedRight = x;
    float camLeft = bx + barW - pad;
    float changeX = 0, changeY = 0, changeW2 = 0;  // (CHANGE CAMERA: where the wheel opens from)
    bool wheelToggled = false;
    {
        // The camera, from the right: which it is, CHANGE CAMERA (the wheel to pick another: free cam, 1st person,
        // 3rd person, 3rd person chase), then the rider before / after (when the game's keys for them are keyboard keys).
        const bool riders = replayui::RiderKeysUsable();
        const char* camName = replayui::CameraName(replayui::CameraMode());
        const float changeW = Fit("CHANGE CAMERA") + S(18), riderW = S(36);
        const float nameW = TextWidth(kFontSmall, camName, S(2));
        float total = TextWidth(kFontSmall, "CAMERA", S(2)) + S(10) + nameW + S(14) + changeW;
        if (riders)
            total += S(18) + TextWidth(kFontSmall, "RIDER", S(2)) + S(10) + 2 * riderW;
        camLeft = bx + barW - pad - total;
        float cx = Label(camLeft, r1, "CAMERA");
        Text(kFontSmall, cx, std::round(r1 + (bh - LineHeight(kFontSmall)) * 0.5f), camName, ink, S(2));
        cx += nameW + S(14);
        changeX = cx;
        changeY = r1;
        changeW2 = changeW;
        if (Button(cx, r1, changeW, "", bar.wheelOpen, true)) {
            bar.wheelOpen = !bar.wheelOpen;
            bar.wheelAt = now;
            wheelToggled = true;
        }
        {
            // (A small wheel before its word: four quarters.)
            const float lw = TextWidth(kFontSmall, "CHANGE CAMERA", S(2)), ic = S(6);
            const float gx = std::round(cx + (changeW - lw - 2 * ic - S(8)) * 0.5f), cy = r1 + bh * 0.5f;
            const float gap = std::fmax(1.0f, S(1));
            Rect(gx, cy - ic, ic - gap, ic - gap, iconColor);
            Rect(gx + ic + gap, cy - ic, ic - gap, ic - gap, iconColor);
            Rect(gx, cy + gap, ic - gap, ic - gap, iconColor);
            Rect(gx + ic + gap, cy + gap, ic - gap, ic - gap, iconColor);
            Text(kFontSmall, gx + 2 * ic + S(8), std::round(r1 + (bh - LineHeight(kFontSmall)) * 0.5f), "CHANGE CAMERA", ink, S(2));
        }
        cx += changeW;
        if (riders) {
            cx += S(18);
            cx = Label(cx, r1, "RIDER");
            const char* const rl[] = { "", "" };
            const float rw[] = { riderW, riderW };
            const bool ron[] = { false, false }, ren[] = { true, true };
            const int rh = Segments(cx, r1, 2, rl, rw, ron, ren);
            if (rh == 0)
                replayui::PreviousRider();
            else if (rh == 1)
                replayui::NextRider();
            const float cy = r1 + bh * 0.5f, cs = S(5), cwid = std::fmax(1.5f, S(2));
            Chevron(cx + riderW * 0.5f, cy, cs, 0, cwid, iconColor);
            Chevron(cx + riderW * 1.5f, cy, cs, 1, cwid, iconColor);
        }
    }

    // In the free camera, between the speed and the camera: ROLL  ----|--o--  25° (-180 to 180, level in the
    // middle; near level snaps level; its value clicked: level again).
    if (freeCam) {
        float lx = speedRight + S(18);
        Divider(lx, r1);
        lx = Label(lx + S(18), r1, "ROLL");
        const float valueW = TextWidth(kFontValue, "-180\xB0", 0) + S(8);
        const float sw = std::fmin(S(170), camLeft - S(24) - lx - valueW - S(12));
        if (sw > S(50)) {
            const float sy = r1 + bh * 0.5f, th = S(5);
            const bool hot = live && Inside(lx - S(6), r1, sw + S(12), bh);
            if (pressed && hot)
                bar.dragRoll = true;
            if (bar.dragRoll && cursor) {
                double deg = (Clamp((mx - lx) / sw, 0.0f, 1.0f) * 2.0 - 1.0) * 180.0;
                if (std::fabs(deg) < 4.0)
                    deg = 0.0;
                replayui::SetRoll(deg * 0.017453293);
            }
            if (bar.dragRoll && (released || !down))
                bar.dragRoll = false;
            const double deg = replayui::RollNow() * 57.29578;
            const float f = static_cast<float>(Clamp(deg / 360.0 + 0.5, 0.0, 1.0));
            const float mid = lx + sw * 0.5f, kx = lx + sw * f;
            RoundedRect(lx, sy - th * 0.5f, sw, th, th * 0.5f, White(0.11f));
            if (std::fabs(kx - mid) > 1.0f)
                ShadedQuad(std::fmin(mid, kx), sy - th * 0.5f, std::fmax(mid, kx), sy + th * 0.5f, kAccentDeep, kAccentHot, kAccentHot, kAccentDeep);
            Rect(std::round(mid - thin * 0.5f), sy - S(7), thin, S(14), White(0.35f));  // (level)
            const float knob = (hot || bar.dragRoll) ? S(9) : S(7);
            if (hot || bar.dragRoll)
                Disc(kx, sy, knob * 1.6f, Faded(kAccent, 0.16f));
            Disc(kx, sy + S(1), knob + thin * 1.5f, Dark(0, 0, 0, 0.6f));
            Disc(kx, sy, knob, White(1.0f));
            char rollText[16];
            snprintf(rollText, sizeof rollText, "%d\xB0", static_cast<int>(std::lround(deg)));
            const float vx = lx + sw + S(14), vw = TextWidth(kFontValue, rollText, 0);
            const bool valueHot = live && std::lround(deg) != 0 && Inside(vx - S(4), r1, vw + S(8), bh);
            if (valueHot && pressed)
                replayui::SetRoll(0.0);
            Text(kFontValue, vx, std::round(r1 + (bh - LineHeight(kFontValue)) * 0.5f), rollText, valueHot ? kAccentHot : White(1.0f), 0);
        }
    } else {
        bar.dragRoll = false;
    }

    // Row 2: keyframes; the field of view; green screen, view controls, hide.
    const float r2 = r1 + rowH + rowGap;
    x = Label(bx + pad, r2, "KEYFRAMES");
    {
        const bool any = !replayui::KeyframeTimes().empty();
        const char* const kl[] = { "ADD", "DELETE", "CLEAR" };
        const float kw[] = { Fit("ADD"), Fit("DELETE"), Fit("CLEAR") };
        const bool kon[] = { false, false, false }, ken[] = { true, any, any };
        const int hit = Segments(x, r2, 3, kl, kw, kon, ken);
        if (hit == 0)
            replayui::AddKeyframe();
        else if (hit == 1)
            replayui::DeleteKeyframe();
        else if (hit == 2)
            replayui::ClearKeyframes();
        x += kw[0] + kw[1] + kw[2] + S(6);
        const bool playing = replayui::KeyframesPlaying();
        const char* playLabel = playing ? "STOP" : "PLAY";
        const float pw = Fit(playLabel) + S(14);
        if (Button(x, r2, pw, "", playing, true))
            replayui::PlayKeyframes();
        {
            // (Its icon before its word: ▶ to play, ■ to stop.)
            const float lw = TextWidth(kFontSmall, playLabel, S(2)), ic = S(5);
            const float gx = std::round(x + (pw - lw - ic * 2 - S(8)) * 0.5f), cy = r2 + bh * 0.5f;
            if (playing)
                Rect(gx, std::round(cy - ic), 2 * ic, 2 * ic, iconColor);
            else
                Tri(gx, cy - ic * 1.15f, gx, cy + ic * 1.15f, gx + ic * 2, cy, iconColor);
            Text(kFontSmall, gx + ic * 2 + S(8), std::round(r2 + (bh - LineHeight(kFontSmall)) * 0.5f), playLabel, ink, S(2));
        }
        x += pw + S(12);
        // How many: a gold diamond and the count.
        char count[16];
        snprintf(count, sizeof count, "%zu", replayui::KeyframeTimes().size());
        const float cy = r2 + bh * 0.5f;
        Diamond(x + S(5), cy, S(5), any ? gold : kDim);
        Text(kFontValue, x + S(15), std::round(r2 + (bh - LineHeight(kFontValue)) * 0.5f), count, any ? White(1.0f) : kDim, 0);
        x += S(15) + TextWidth(kFontValue, count, 0) + S(18);
        Divider(x, r2);
        x += S(18);
    }
    // The right end first (the FOV slider takes what's between).
    float rx = bx + barW - pad;
    {
        const float hw = Fit("HIDE");
        rx -= hw;
        if (Button(rx, r2, hw, "HIDE", false, true))
            replayui::ToggleShown();
        const float vw = Fit("VIEW CONTROLS");
        rx -= vw + S(6);
        if (Button(rx, r2, vw, "VIEW CONTROLS", false, true))
            g_openReplayKeys = true;
        // GREEN SCREEN with a light: green while it's on.
        const bool gs = replayui::GreenScreen();
        const float gw = Fit("GREEN SCREEN") + S(14);
        rx -= gw + S(6);
        if (Button(rx, r2, gw, "", gs, true, true))
            replayui::SetGreenScreen(!gs);
        {
            const float lw = TextWidth(kFontSmall, "GREEN SCREEN", S(2));
            const float gx = std::round(rx + (gw - lw - S(14)) * 0.5f), cy = r2 + bh * 0.5f;
            Disc(gx + S(3), cy, S(4), gs ? White(1.0f) : Rgba(40, 200, 90, 0.85f));
            Text(kFontSmall, gx + S(14), std::round(r2 + (bh - LineHeight(kFontSmall)) * 0.5f), "GREEN SCREEN", ink, S(2));
        }
        rx -= S(18);
    }
    {
        // FOV  ----o----  85°
        x = Label(x, r2, "FOV");
        char fov[16];
        snprintf(fov, sizeof fov, "%d\xB0", static_cast<int>(std::lround(replayui::Fov())));
        const float valueW = TextWidth(kFontValue, "150\xB0", 0) + S(8);
        const float sw = std::fmin(S(220), rx - x - valueW - S(12));
        if (sw > S(60)) {
            const float sy = r2 + bh * 0.5f;
            const bool hot = live && Inside(x - S(6), r2, sw + S(12), bh);
            if (pressed && hot)
                bar.dragFov = true;
            const double lo = 20.0, hi = 150.0;
            if (bar.dragFov && cursor)
                replayui::SetFov(lo + (hi - lo) * Clamp((mx - x) / sw, 0.0f, 1.0f));
            if (bar.dragFov && (released || !down)) {
                bar.dragFov = false;
                replayui::CommitFov();
            }
            const float f = static_cast<float>(Clamp((replayui::Fov() - lo) / (hi - lo), 0.0, 1.0));
            const float th = S(5);
            RoundedRect(x, sy - th * 0.5f, sw, th, th * 0.5f, White(0.11f));
            if (sw * f > th) {
                Disc(x + th * 0.5f, sy, th * 0.5f, kAccentDeep);
                ShadedQuad(x + th * 0.5f, sy - th * 0.5f, x + sw * f, sy + th * 0.5f, kAccentDeep, kAccentHot, kAccentHot, kAccentDeep);
            }
            const float knob = (hot || bar.dragFov) ? S(9) : S(7);
            if (hot || bar.dragFov)
                Disc(x + sw * f, sy, knob * 1.6f, Faded(kAccent, 0.16f));
            Disc(x + sw * f, sy + S(1), knob + thin * 1.5f, Dark(0, 0, 0, 0.6f));
            Disc(x + sw * f, sy, knob, White(1.0f));
            Text(kFontValue, x + sw + S(14), std::round(r2 + (bh - LineHeight(kFontValue)) * 0.5f), fov, White(1.0f), 0);
        }
    }

    // ---- The camera wheel (CHANGE CAMERA): eight slices round the middle of the screen, clockwise from the top -
    // FREE CAM, 1ST PERSON, the four GoPro mounts (helmet top, left, right, chest), 3RD PERSON, 3RD PERSON CHASE. The
    // one under the mouse lit, the one in use edged in the menu's colour; a press on one picks it, a press anywhere
    // else puts the wheel away. ----
    static const int testWheel = [] {  // (tests: MXCAM_TEST_REPLAY_WHEEL=n - the wheel up, slice n under the mouse)
        char text[8] = "";
        return GetEnvironmentVariableA("MXCAM_TEST_REPLAY_WHEEL", text, sizeof text) > 0 ? atoi(text) : -1;
    }();
    if (testWheel >= 0 && !real && !bar.wheelOpen) {
        bar.wheelOpen = true;
        bar.wheelAt = now - 1.0;
    }
    if (bar.wheelOpen && !real && testWheel < 0)
        bar.wheelOpen = false;
    if (bar.wheelOpen) {
        SetReplayHot(0, 0, static_cast<float>(width), static_cast<float>(height));  // (every press to the wheel while it's up)
        const float t = static_cast<float>(Clamp((now - bar.wheelAt) / 0.16, 0.0, 1.0));
        const float e = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);  // (eased out: it opens quickly, settles)
        const float wx = std::round(width * 0.5f), wy = std::round(height * 0.46f);
        const float grow = 0.86f + 0.14f * e;
        const float R1 = S(236) * grow, R0 = S(84) * grow, gap = std::fmax(2.0f, S(6)), aa = 1.2f;
        struct Option { replayui::Camera camera; const char* title; const char* sub; };
        constexpr int kSlices = 8;
        const Option options[kSlices] = { { replayui::Camera::Free, "FREE CAM", "FLY AND AIM" },
                                          { replayui::Camera::Helmet, "1ST PERSON", "GAME" },
                                          { replayui::Camera::GoProTop, "GOPRO", "HELMET TOP" },
                                          { replayui::Camera::GoProLeft, "GOPRO", "HELMET LEFT" },
                                          { replayui::Camera::GoProRight, "GOPRO", "HELMET RIGHT" },
                                          { replayui::Camera::GoProChest, "GOPRO", "CHEST" },
                                          { replayui::Camera::Third, "3RD PERSON", "GAME" },
                                          { replayui::Camera::Chase, "3RD PERSON", "CHASE" } };
        const float slice = 6.2831853f / kSlices;
        const auto Centre = [&](int i) { return -1.5707963f + slice * i; };  // (slice i's middle: 0 straight up)
        // (Each slice set off along its middle so the gaps between them are straight and even: half the gap from
        // each edge.)
        const float shift = gap * 0.5f / std::sin(slice * 0.5f);
        int hover = -1;
        if (cursor) {
            const float dx = mx - wx, dy = my - wy, dist = std::sqrt(dx * dx + dy * dy);
            if (dist >= R0 * 0.7f && dist <= R1 * 1.25f) {
                const float a = std::atan2(dy, dx) + 1.5707963f;
                hover = static_cast<int>(std::lround(a / slice)) % kSlices;
                if (hover < 0)
                    hover += kSlices;
            }
        }
        if (testWheel >= 0 && !real)
            hover = testWheel % kSlices;
        if (pressed && !wheelToggled) {
            if (hover >= 0)
                replayui::SetCamera(options[hover].camera);
            bar.wheelOpen = false;
        }
        // A soft shade behind it, so it reads over anything.
        {
            const float rr = R1 * 1.6f;
            Glow(wx - rr, wy - rr, 2 * rr, 2 * rr, GlowSpec{ wx, wy, rr, rr, 0, 0, 0, 0.55f * e });
        }
        // (A slice of the ring, r0 to r1, shaded inner to outer, its curved edges feathered.)
        const auto Slice = [&](int i, float r0, float r1, uint32_t inner, uint32_t outer) {
            const float c = Centre(i), ox = std::cos(c) * shift, oy = std::sin(c) * shift;
            const float a0 = c - slice * 0.5f;
            const int steps = 16;
            const float uvs = 4.0f / kAtlasSize;
            const auto P = [&](float a, float r, uint32_t col) { return Vertex{ wx + ox + std::cos(a) * r, wy + oy + std::sin(a) * r, uvs, uvs, col }; };
            const uint32_t innerClear = Faded(inner, 0.0f), outerClear = Faded(outer, 0.0f);
            for (int k = 0; k < steps; ++k) {
                const float a = a0 + slice * k / steps, b = a0 + slice * (k + 1) / steps;
                const auto Band = [&](float ra, float rb, uint32_t ca, uint32_t cb) {
                    const Vertex v0 = P(a, ra, ca), v1 = P(b, ra, ca), v2 = P(b, rb, cb), v3 = P(a, rb, cb);
                    g_batch.insert(g_batch.end(), { v0, v1, v2, v0, v2, v3 });
                };
                Band(r0, r1, inner, outer);
                Band(r1, r1 + aa, outer, outerClear);
                if (r0 > aa)
                    Band(r0 - aa, r0, innerClear, inner);
            }
        };
        // (Text set by its capitals, not its line box: the line box's room for the descenders sat the words low -
        // the top slices' nearer the middle than the bottom ones'. The capitals' middle is a little above the box's.)
        const auto CapsMid = [](FontId font) { return LineHeight(font) * 0.44f; };
        const replayui::Camera inUseNow = replayui::CameraMode();
        for (int i = 0; i < kSlices; ++i) {
            const bool hot = i == hover, inUse = inUseNow == options[i].camera;
            const uint32_t inner = hot ? Faded(kAccentDeep, e) : Dark(44, 44, 50, 0.95f * e);
            const uint32_t outer = hot ? Faded(kAccentHot, e) : Dark(24, 24, 28, 0.95f * e);
            Slice(i, R0, R1, inner, outer);
            if (inUse)  // (in use: a band of the menu's colour round its outside)
                Slice(i, R1 - S(5), R1, Faded(hot ? White(0.9f) : kAccentHot, e), Faded(hot ? White(0.9f) : kAccentHot, e));
            // Its words: both lines centred on the middle of the slice (halfway out, on its middle line).
            const float c = Centre(i), mid = (R0 + R1) * 0.5f + shift;
            const float tcx = wx + std::cos(c) * mid, tcy = wy + std::sin(c) * mid;
            const float lineGap = S(7);
            const float titleY = tcy - lineGap * 0.5f - S(6);   // (the title's capitals' middle)
            const float subY = tcy + lineGap * 0.5f + S(6);     // (the second line's)
            const float tw1 = TextWidth(kFontValue, options[i].title, 0), tw2 = TextWidth(kFontSmall, options[i].sub, S(1));
            Text(kFontValue, std::round(tcx - tw1 * 0.5f), std::round(titleY - CapsMid(kFontValue)), options[i].title, White(e), 0);
            Text(kFontSmall, std::round(tcx - tw2 * 0.5f), std::round(subY - CapsMid(kFontSmall)), options[i].sub,
                 Faded(hot ? White(0.92f) : groupName, e), S(1));
        }
        // The middle: what it's for.
        Disc(wx, wy, R0 - gap, Dark(14, 14, 17, 0.96f * e));
        {
            const char* l1 = "CAMERA";
            const float w1 = TextWidth(kFontSmall, l1, S(2));
            Text(kFontSmall, std::round(wx - w1 * 0.5f), std::round(wy - CapsMid(kFontSmall)), l1, Faded(groupName, e), S(2));
        }
    }

    // Faded in and out as a whole.
    if (bar.alpha < 1.0f)
        for (Vertex& v : g_batch)
            v.color = Faded(v.color, bar.alpha);
    DrawBatch(width, height);
    RestoreState(saved);
}

void OverlayFrame(HDC dc)
{
    if (!g_glLoaded) {
        g_glLoaded = true;
        g_glAvailable = LoadGL();
        if (!g_glAvailable)
            Log("overlay: required OpenGL functions are missing; settings panel disabled");
    }

    const double now = Seconds();
    const Config& cfg = GetConfig();
    ApplyTheme(cfg);  // (the menu's colours: OTHER tab)
    const bool focus = GameHasFocus();
    const HWND window = WindowFromDC(dc);
    g_gameWindow = window;
    NoteMouseActivity();
    setups::Update(window, now);  // (a setup being loaded or saved: its command typed along)
    replayui::Frame(window, now);  // (the replay controls: the game's keys and console worked along, in a replay)
    logexport::Update(now);        // (the menu's EXPORT: its zip made once the dump and the trace are written)
    gamelog::Poll(now);            // (the game's own log: a track reloaded, a rejoin - see gamelog.h)
    LapTimerUpdate(now);           // (timed with the menu open too)
    UpdateFullscreenWindow(window, cfg.fullscreenWindow);
    UpdateSoundPacks(now);
    // The game's cursor while riding (Config::hideCursor): if it's the system's, the window
    // procedure keeps it hidden; it's put away here the moment hiding starts.
    if (cfg.hideCursor && window && g_glAvailable) {
        SubclassWindow(window);
        static bool wasHidden = false;
        const bool hidden = HideGameOverlayNow(true);
        float mx = 0, my = 0;
        RECT area;
        if (hidden && !wasHidden && focus && GameCursorPos(mx, my) && GetClientRect(window, &area) && mx >= 0 &&
            my >= 0 && mx < area.right && my < area.bottom)
            SetCursor(nullptr);
        wasHidden = hidden;
    }

    // Polled every frame, even while closed, so a key held during the toggle doesn't re-fire.
    const bool menuKey = PollKey(g_keys.menu, cfg.menuKey, false, now);
    const bool escape  = PollKey(g_keys.escape, VK_ESCAPE, false, now);
    // The game's menu (the hidden HUD parts show with it): Esc presses are counted by the window procedure;
    // if the game's window never gets key messages (input read some other way), from the key itself.
    if ((cfg.hidePitBoard || cfg.hideGameSpeedo) && window && g_glAvailable)
        SubclassWindow(window);
    if (escape && focus && !g_panel.open && !g_keyMessages.load(std::memory_order_relaxed))
        ++g_gameEscapes;

    // For automated tests: open the panel without a key press.
    static bool testOpenChecked = false;
    bool testOpen = false;
    if (!testOpenChecked) {
        testOpenChecked = true;
        testOpen = GetEnvironmentVariableA("MXCAM_TEST_OPEN_MENU", nullptr, 0) > 0;
        char tab[8] = "";
        if (GetEnvironmentVariableA("MXCAM_TEST_MENU_TAB", tab, sizeof tab) > 0)
            g_panel.tab = Clamp(atoi(tab), 0, kTabCount - 1);
        char skinsKind[8] = "";  // (the skin & gear selector open, on this kind)
        if (GetEnvironmentVariableA("MXCAM_TEST_SKINS", skinsKind, sizeof skinsKind) > 0) {
            g_panel.skinsOpen = true;
            g_panel.skinKind = Clamp(atoi(skinsKind), 0, skins::kKinds - 1);
        }
        char search[64] = "";
        if (GetEnvironmentVariableA("MXCAM_TEST_MENU_SEARCH", search, sizeof search) > 0)
            g_panel.search = search;
        // (Shown with a change made - its CANCEL button - or with the DEFAULTS question up.)
        if (GetEnvironmentVariableA("MXCAM_TEST_MENU_DIRTY", nullptr, 0) > 0)
            g_panel.dirty = true;
        if (GetEnvironmentVariableA("MXCAM_TEST_EXPORT_LOGS", nullptr, 0) > 0)  // (EXPORT pressed at once)
            logexport::Start(now);
        if (GetEnvironmentVariableA("MXCAM_TEST_MENU_ASK_DEFAULTS", nullptr, 0) > 0)
            g_panel.askDefaults = true;
        if (GetEnvironmentVariableA("MXCAM_TEST_MENU_ASK_COPY", nullptr, 0) > 0) {
            g_panel.askCopy = true;
            g_panel.askChoice = 1;
        }
        // (And a colour picker open: MXCAM_TEST_MENU_PICK = 0 the first colour, 1 the second.)
        char pick[8] = "";
        if (GetEnvironmentVariableA("MXCAM_TEST_MENU_PICK", pick, sizeof pick) > 0) {
            for (int i = 0; i < kRowCount; ++i)
                if (kRows[i].kind == RowKind::Colors) {
                    g_panel.pickRow = i;
                    g_panel.pickWhich = Clamp(atoi(pick), 0, 1);
                    HexToHsv(g_panel.pickWhich ? cfg.*kRows[i].color2 : cfg.*kRows[i].color, g_panel.pickHue, g_panel.pickSat,
                             g_panel.pickVal);
                }
        }
        if (GetEnvironmentVariableA("MXCAM_TEST_MENU_ASK_RESTART", nullptr, 0) > 0) {
            snprintf(g_panel.restartText, sizeof g_panel.restartText, "250F SOUND ON - RESTART THE GAME TO HEAR IT");
            g_panel.askRestart = true;
        }
    }
    // (And scrolled this far down the list, pixels.)
    static const float testScroll = [] {
        char text[16] = "";
        return GetEnvironmentVariableA("MXCAM_TEST_MENU_SCROLL", text, sizeof text) > 0 ? static_cast<float>(atof(text)) : -1.0f;
    }();
    if (testScroll >= 0 && g_panel.open)
        g_panel.scroll = g_panel.scrollTarget = testScroll;
    // (For automated tests: the menu as if dragged this far, "x,y" pixels.)
    static const bool testOffset = [] {
        char text[32] = "";
        if (GetEnvironmentVariableA("MXCAM_TEST_MENU_OFFSET", text, sizeof text) <= 0)
            return false;
        char* comma = nullptr;
        g_panel.offsetX = strtof(text, &comma);
        g_panel.offsetY = comma && *comma == ',' ? strtof(comma + 1, nullptr) : 0.0f;
        return true;
    }();
    (void)testOffset;
    // Its size dragged last time (saved when a drag ends), once.
    static const bool sizeLoaded = [] {
        g_panel.zoom = static_cast<float>(ReadMenuSize());
        return true;
    }();
    (void)sizeLoaded;
    // (And resized to this much of its usual size.)
    static const bool testZoom = [] {
        char text[16] = "";
        if (GetEnvironmentVariableA("MXCAM_TEST_MENU_ZOOM", text, sizeof text) <= 0)
            return false;
        g_panel.zoom = strtof(text, nullptr);
        return true;
    }();
    (void)testZoom;

    if (!g_panel.open) {
        if (!window || !g_glAvailable)
            return;
        // (For automated tests: opened on the patch notes.)
        static const bool testNotes = GetEnvironmentVariableA("MXCAM_TEST_MENU_NOTES", nullptr, 0) > 0;
        if (testNotes && testOpen)
            g_openNotes = true;
        if (!((menuKey && focus) || testOpen || g_openNotes || g_openReplayKeys)) {
            DabIndicatorFrame(window);
            RacingFlagsFrame(window, now);
            LapTimerFrame(window, now);
            SpeedometerFrame(window, now);
            StandingsFrame(window, now);
            PopupsFrame(window, now);
            ReplayBarFrame(window, now);  // (the replay controls, in a replay the game plays)
            StartupHintFrame(window, now);  // (which key opens the menu, for a few seconds after the start)
            ClosedWarningFrame(window, now);  // (the first person mod's hotkey with the replay cameras on)
            return;
        }
        // (They've found it: the hint goes - its vignette fading under the menu as it opens.)
        if (!g_hintDone && g_hintStart >= 0 && g_hintLeaveAt < 0)
            g_hintLeaveAt = now;
        else if (g_hintStart < 0)
            g_hintDone = true;
        OpenPanel(window);
        if (g_openNotes) {
            g_openNotes = false;
            ReadNotes();
            ClearSearch();
            g_panel.notes = true;
            g_panel.notesPage = 0;
        }
        if (g_openReplayKeys) {
            g_openReplayKeys = false;
            ClearSearch();
            g_panel.notes = false;
            g_panel.skinsOpen = false;
            g_panel.tab = kTabKeybinds;
            g_scrollToReplayKeys = true;
        }
    } else if (g_panel.askRestart && focus && escape) {
        g_panel.askRestart = false;  // Esc on the notice: read, the menu stays open
    } else if (g_panel.pickRow >= 0 && focus && escape) {
        g_panel.pickRow = -1;  // Esc on the colour picker: closed, the menu stays open
        g_panel.hexFocus = false;
    } else if (g_panel.askReplayWarn && focus && escape) {
        g_panel.askReplayWarn = false;  // (the same)
    } else if (g_panel.askDefaults && focus && escape) {
        g_panel.askDefaults = false;  // Esc on the question: nothing reset, the menu stays open
    } else if (g_panel.askCopy && focus && escape) {
        g_panel.askCopy = false;  // Esc on the question: nothing copied, the menu stays open
    } else if (g_panel.askSticky && focus && escape) {
        // Esc on the question: never mind (the indicator goes back off), the menu stays open.
        EditConfig().dabIndicator = false;
        g_panel.askSticky = false;
    } else if (g_panel.renaming >= 0 && focus && escape) {
        FinishRename(false, now);  // Esc while renaming: the name stays as it was, the menu open
    } else if (focus && escape && g_panel.listening < 0 && (g_panel.searchFocus || !g_panel.search.empty())) {
        ClearSearch();  // Esc with a search: the search goes, the menu stays
    } else if (focus && escape && !g_panel.setupRenaming.empty()) {
        FinishSetupRename(false, now);  // Esc while renaming a setup: its name stays, the menu stays
    } else if (focus && escape && g_panel.setupNameFocus) {
        g_panel.setupNameFocus = false;  // Esc while naming a setup: done typing, the menu stays
    } else if (focus && escape && g_panel.skinFilterFocus) {
        g_panel.skinFilterFocus = false;  // Esc in the skins' filter: done typing, the menu stays
    } else if (g_panel.closeRequest || (focus && g_panel.listening < 0 && g_panel.renaming < 0 && !g_panel.searchFocus &&
                                        !g_panel.setupNameFocus && g_panel.setupRenaming.empty() && !g_panel.skinFilterFocus &&
                                        !g_panel.askSticky && !g_panel.askDefaults && !g_panel.askRestart && !g_panel.askCopy &&
                                        !g_panel.askReplayWarn && !g_panel.hexFocus && (menuKey || escape))) {
        g_panel.askSticky = false;
        ClosePanel();
        return;
    }
    if (!window)
        return;

    RECT client;
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
        return;
    const int width = client.right, height = client.bottom;
    g_screenWidth = width;
    Input in = ReadInput(window, focus, width, height, now);
    UpdateQuery();
    if (g_panel.listening >= 0) {
        // The next key press is the answer, not navigation.
        if (focus)
            ListenForKey(now);
        else
            g_panel.listening = -1;
        in.nav = in.step = 0;
        in.activate = false;
    }
    if (g_panel.renaming >= 0 || g_panel.searchFocus || g_panel.setupNameFocus || !g_panel.setupRenaming.empty() ||
        g_panel.hexFocus || g_panel.skinFilterFocus) {
        // Keys type the name (or the search): none of them move around the menu.
        if (g_panel.hexFocus) {
            // (A colour's hex code: six hex digits; taken as soon as there are six.)
            const bool entered = TypeInto(g_panel.hexDraft, 7, now);
            std::string clean;
            for (char c : g_panel.hexDraft)
                if (isxdigit(static_cast<unsigned char>(c)) && clean.size() < 6)
                    clean += static_cast<char>(tolower(static_cast<unsigned char>(c)));
            g_panel.hexDraft = clean;
            if (g_panel.pickRow < 0 || g_panel.pickRow >= kRowCount || !focus) {
                g_panel.hexFocus = false;
            } else if (clean.size() == 6) {
                const RowDef& d = kRows[g_panel.pickRow];
                int& target = g_panel.pickWhich == 0 ? EditConfig().*d.color : EditConfig().*d.color2;
                const int picked = static_cast<int>(std::strtol(clean.c_str(), nullptr, 16));
                if (picked != target) {
                    target = picked;
                    HexToHsv(picked, g_panel.pickHue, g_panel.pickSat, g_panel.pickVal);
                    g_panel.dirty = true;
                }
            }
            if (entered)
                g_panel.hexFocus = false;
        } else if (!g_panel.setupRenaming.empty()) {
            // (A setup's new name: as a new one's - no spaces: those become '_'. Off its tab: never mind.)
            const bool entered = TypeInto(g_panel.setupRenameDraft, 40, now);
            std::string clean;
            for (char c : g_panel.setupRenameDraft)
                if (isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || c == ' ')
                    clean += c == ' ' ? '_' : c;
            g_panel.setupRenameDraft = clean;
            if (g_panel.tab != kTabSetups || g_panel.notes)
                FinishSetupRename(false, now);
            else if (!focus || entered)
                FinishSetupRename(true, now);
        } else if (g_panel.skinFilterFocus) {
            // (The skins' filter: any text; Enter is done typing. Off its page: never mind.)
            if (!focus || TypeInto(g_panel.skinFilter, 40, now) || !g_panel.skinsOpen || g_panel.tab != kTabExperimental)
                g_panel.skinFilterFocus = false;
        } else if (g_panel.setupNameFocus) {
            // (A setup's name: what the game's command takes - no spaces: those become '_'.)
            const bool entered = TypeInto(g_panel.setupName, 40, now);
            std::string clean;
            for (char c : g_panel.setupName)
                if (isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || c == ' ')
                    clean += c == ' ' ? '_' : c;
            g_panel.setupName = clean;
            if (!focus)
                g_panel.setupNameFocus = false;
            else if (entered && OnTrack() && setups::ValidName(g_panel.setupName) && setups::Save(g_panel.setupName, now)) {
                g_panel.setupNameFocus = false;
                g_panel.setupName.clear();
            }
        } else if (g_panel.renaming >= 0) {
            if (!focus || TypeInto(g_panel.nameDraft, kPresetNameMax, now))
                FinishRename(true, now);
        } else if (!focus || TypeInto(g_panel.search, kSearchMax, now)) {
            g_panel.searchFocus = false;  // Enter: done typing, the results stay
        }
        UpdateQuery();
        in.nav = in.step = 0;
        in.activate = in.rename = false;
    }

    // UI scale follows the window height (1080p = 1.0), held down on narrow windows so the panel
    // still fits across, in 5% steps so the atlas isn't rebuilt for every pixel of a resize. And
    // held down so the whole panel fits top to bottom: the tallest tab grew past what 1080 holds at
    // 1.0 (a window 1074 high cut the buttons off), and rounding to a step never takes it back over.
    const float panelHeight = PanelHeightAtScale1();
    const float baseScale = Clamp(std::fmin(height / std::fmax(1080.0f, panelHeight), width / 1440.0f), 0.6f, 2.0f);
    // Its size dragged bigger or smaller (g_panel.zoom): from about half the usual up to as big as fits.
    const float fitScale = std::fmax(0.45f, std::fmin(2.0f, std::fmin(height / panelHeight, width / 1440.0f)));
    g_panel.baseScale = baseScale;
    g_panel.fitScale = fitScale;
    const float wanted = g_panel.zoom == 1.0f ? baseScale : Clamp(baseScale * g_panel.zoom, 0.45f, fitScale);
    float scale = std::round(wanted * 20.0f) / 20.0f;
    while (scale > (g_panel.zoom == 1.0f ? 0.6f : 0.45f) && scale * panelHeight > height)
        scale -= 0.05f;
    // For automated tests: drawn at this scale whatever the window (to see that a 4K screen's fits).
    static const float testScale = [] {
        char text[16] = "";
        return GetEnvironmentVariableA("MXCAM_TEST_MENU_SCALE", text, sizeof text) > 0 ? static_cast<float>(atof(text)) : 0.0f;
    }();
    if (testScale > 0)
        scale = testScale;

    SavedState saved;
    SaveState(saved);
    // (Resized from its bottom right corner: its top left stays where it is.)
    const float scaleBefore = g_atlasScale;
    const PanelPlace placeBefore = PanelOnScreen(height);
    if (EnsureResources(scale)) {
        if (g_panel.resizing && g_atlasScale != scaleBefore) {
            const PanelPlace placeAfter = PanelOnScreen(height);
            g_panel.offsetX += placeBefore.x - placeAfter.x;
            g_panel.offsetY += placeBefore.y - placeAfter.y;
        }
        g_batch.clear();
        g_keepRanges.clear();
        g_clips.clear();
        UpdateFade(now);
        // The startup hint's vignette, while it fades (under the menu; not faded with the menu's own fade).
        if (!g_hintDone) {
            const size_t begin = g_batch.size();
            HintVignette(width, height, now);
            if (g_batch.size() > begin)
                g_keepRanges.push_back({ begin, g_batch.size() });
            if (HintLeaving(now) >= 1.0f)
                g_hintDone = true;
        }
        g_menuBegin = g_batch.size();
        g_menuCursor = SIZE_MAX;
        if (g_panel.askSticky || g_panel.askDefaults || g_panel.askRestart || g_panel.askCopy || g_panel.askReplayWarn) {
            // The question takes every click and key; the menu behind it is shown, untouched.
            Input none;
            none.mx = none.my = -1;
            BuildPanel(width, height, none, now);
            g_menuEnd = std::min(g_batch.size(), g_menuCursor);
            ApplyFade();
            if (g_panel.askReplayWarn)
                BuildReplayWarning(width, height, in, now);
            else if (g_panel.askRestart)
                BuildRestartNotice(width, height, in, now);
            else if (g_panel.askDefaults)
                BuildDefaultsQuestion(width, height, in, now);
            else if (g_panel.askCopy)
                BuildCopyQuestion(width, height, in, now);
            else
                BuildStickyQuestion(width, height, in, now);
        } else {
            BuildPanel(width, height, in, now);
            g_menuEnd = std::min(g_batch.size(), g_menuCursor);
            ApplyFade();
        }
        DrawBatch(width, height);
    }
    RestoreState(saved);
}

}  // namespace mxcam
