// postfx_test.cpp
//   End-to-end check of the shaders (postfx.cpp) and texture filtering (texfilter.cpp) on a real
//   GL context, through a built MXCam opengl32.dll. It draws a small scene the way MX Simulator
//   does - terrain patches from a program with u_heights / u_meshoffset / u_meshscale, a lit
//   object, then a scaled HUD element - and reads the frame back right after the HUD draw (the
//   effects run just before it).
//
//   The DLL is copied into a folder of its own (under %TEMP%) with an MXS_REMASTERED.ini written for the
//   mode, so the shipped settings are never touched:
//     off       Shaders=0: the picture must be exactly what was drawn
//     neutral   every effect at zero: the round trip through the pipeline must not change it
//     dirt      dirt detail only: the ground gets detail, the object and the sky don't
//     night     TimeOfDay=0: dark ground, a night sky, the HUD untouched, the sun turned
//     snow      WEATHER Snow=1, Snowfall=1: white ground (the object isn't), a grey sky, flakes falling
//     roost     your bike (game feet) speeding up across the view: it throws roost (dust and clods)
//     waterspray  the same in the rain with the roost off: it throws water (drops and spray)
//     rain      WEATHER Rain=1 at 100%: a dark grey sky, drops falling, the ground darker (wet), puddles that
//               reflect, and the object's shader carrying the wet shine (rainperf / snowperf0: timing)
//     lightning the rain with Lightning=1: a strike ahead 0.1 s in (MXCAM_TEST_LIGHTNING; another time
//               in that variable), its bolt white-hot against the sky and its flash lighting the clouds
//     shadows   screen-space sun shadows only: the object shades the ground beside it
//     shadowpass  a rider rides past a row of blocks: their shadows hold still in every frame, none blinks
//     shadowride  the camera rides between rows of blocks, looking from side to side, nobody near them: the same
//     offscreen shadow maps: a tower behind the camera shades the ground in view
//     superman  third person off a jump, the trick's button held all along: your rider's bones, as the driver has them
//               while each piece is drawn, go out behind the bike in the air and are the game's again before it lands
//               (MXCAM_TEST_TRICK_FIRST=1: the first person mod on, two seconds in your rider's head first, as a player
//               who switches: the bike the mod followed there mustn't keep you on the ground.)
//               (MXCAM_TEST_REPLAY_ANGLE=1 with it: the chase camera at the replay camera's angle: not taken for a replay.)
//     hilltilt  third person up a 30 degree climb, the chase camera's look fixed: Hill tilt turns it up (the
//               horizon lower; MXCAM_TEST_HILL=0 for the setting off, MXCAM_TEST_HILL_HORIZON its row to beat)
//               (MXCAM_TEST_HILL_GROUND=1: the mod given a heightmap with the slope in it - the tilt then starts as the hill
//               comes up, before the climb)
//     fewfar      crowdfar with only 16 of its people, all far off (a supercross track's flaggers and
//               cameramen): drawn again for their depth (a crowd's thousands aren't)
//     softhaze    treeghost with the block's picture soft all over (alpha a quarter): taken for haze
//     hazesheet   treebatch with the second block a sheet 300 units across standing behind (a supercross
//               stadium's haze): taken for haze, not drawn again for its depth
//     treebatch   treestream with a second block 400 units off in the same draw (a track's trees drawn many
//               to a draw, its box hundreds of metres across): still told apart (it was once taken for haze)
//     treestream  treeghost with the block's geometry written afresh every frame (a tree's billboards):
//               still told apart from the ground
//     decal     the same with flat see-through decals on the dirt, after the dust: the one in the
//               tower's shadow is shaded (a stadium floor's decals once lost every shadow)
//     decalstream  the same, the decals written afresh every frame and drawn before the dust (a stadium
//               floor's): none of them takes the see-through snapshot
//     stadium   the same under a roof 120 m across: the roof is left out, the ground stays sunny
//     stadiumswap  the roof made in a deleted box's place (another track loaded): still left out
//     hilltree  the offscreen scene with a box 18 m up (a tree on a hill above you): no stadium, so it
//               still casts (stadium / stadiumswap: the same box is left out, as the stands' are);
//               and a see-through puff before the tower whose depth writes come back by glPopAttrib,
//               and after it a draw whose uniform makes the shader discard (a lobby's faded rider)
//     cutout    night with the stadium lights (MXCAM_TEST_LAMPS): a cut-out person - a card clear round it,
//               drawn with depth - standing 5 m ahead (the light on the ground behind it, not a dark box)
//     headlight TimeOfDay=0 and the headlight: a lit pool ahead, the rest night
//     headlightup / headlightdown  the same aimed 15 degrees up / 20 down: it reaches further / not as far
//     tires     your bike rolling past on spinning wheels: a rut behind the rear one, mud on the tire
//     tireshidden  the same at 5 m/s for ~3.5 s, its wheels no longer drawn after 1.4 s (as the game
//               doesn't draw them out of view in first person): they must not be lost (MXS_REMASTERED.log)
//     panblur   a rider filmed going past: they stay sharp, the posts behind them streaked (MXCAM_TEST_PAN the setting,
//               MXCAM_TEST_PAN_STILL from one spot (MXCAM_TEST_PAN_FLY: flown past them), MXCAM_TEST_PAN_PAUSE paused, MXCAM_TEST_PAN_AWAY out of sight a while then, MXCAM_TEST_PAN_LOOP wound back again and again, MXCAM_TEST_PAN_WATCHING as a replay)
//     (superman, tearoff: MXCAM_TEST_PAN_WATCHING as in a replay - MXCAM_TEST_TRICK_FREECAM from a spot by the jump, flaggers about;
//               MXCAM_TEST_TRICK_PAUSE paused a second in the middle of it)
//     tearoff   the same rider riding along, a goggle tear-off pulled 1.2 s in, the goggles dirty: the left hand goes up
//               and comes back, the body goes with it (third person), the dirt's gone after it (MXCAM_TEST_TEAR_FIRST=1: in first person)
//     rivalstep the other bike alone, updated every 4th frame (network steps): its wheels are still learnt
//     rivalroost  the same, both bikes speeding up, roost on every bike: the other bike throws roost
//     rival     another bike and rider 1 m beside yours (nearer the camera) at your speed, your rear wheel not drawn after 1.5 s: no marks of yours on its track
//     bikedirtall  the same with Marks & dirt on every bike (the other bike's tires muddy, its body clean)
//     riderdirt  bikedirt with Rider dirt: a leg panel on your rider muddy low down, the other rider's clean
//     bikedirt  the same (real-sized tires), both bikes stopping mid-view, each with a light body panel drawn by the bike shader, Bike dirt
//               at 100%: mud on your bike's panel, none on the other bike's
//     wheeldrift  both wheels in view, learnt; the rear drawn 6 cm low after 1 s: what's learnt stays put
//     backshadow  the bike standing still mid-view, rear wheel never drawn: the back of the bike's
//               stand-in shapes, to look at in frame.bmp
//     gatebox   standing still beside a box (like the start gate) that then isn't drawn: it never casts as yours
//     longshadow  shadow distance 150 m at 8192: a tall tower 30 m behind still shades the ground in view
//     longsharp   150 m at 2048: a thin shadow near the camera still dark and sharp (cascades)
//     oldshadow   an old ini (ShadowDistance=60, ShadowMapSize=4096): read as 18 m at 4096, as before
//     headshadow  first person, no helmet drawn: your head still casts a shadow (a stand-in ball)
//     rearhidden  first person from the start: the rear wheel never drawn, a helmet drawn for 1.4 s
//               only: both still cast shadows (the rear wheel with the front one's model)
//     defaults  the shipped defaults (no ini): no GL errors, GL state left alone
//   Every mode checks that the HUD is drawn after the effects (untouched) and that the GL state
//   the scene had is restored. A .bmp of the frame is saved next to the DLL copy.
//
//   Build from a Developer Command Prompt matching the DLL's bitness:
//     cl /nologo /EHsc /std:c++17 tests\postfx_test.cpp user32.lib gdi32.lib
//   Run:
//     postfx_test.exe bin\x64\Release\opengl32.dll off|neutral|dirt|night|defaults

#include "rider_pose.h"
#include "hand_mesh.h"
#include "../src/hand_shape.h"

#include <windows.h>
#include <GL/gl.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <share.h>
#include <string>
#include <array>
#include <vector>

namespace {

// Where a test window opens: the top-left of a monitor other than the main one (the user works on the
// main one), else the main one's corner.
POINT TestWindowCorner()
{
    POINT at{ 0, 0 };
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
            MONITORINFO info{};
            info.cbSize = sizeof info;
            if (GetMonitorInfoA(monitor, &info) && !(info.dwFlags & MONITORINFOF_PRIMARY)) {
                POINT* p = reinterpret_cast<POINT*>(data);
                p->x = info.rcWork.left;
                p->y = info.rcWork.top;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&at));
    return at;
}

#define GL_FUNCTIONS(X) \
    X(wglCreateContext) X(wglMakeCurrent) X(wglDeleteContext) X(wglGetProcAddress) X(glGetError) \
    X(glGetIntegerv) X(glIsEnabled) X(glEnable) X(glDisable) X(glViewport) X(glClearColor)       \
    X(glClear) X(glReadPixels) X(glPixelStorei) X(glFinish) X(glDrawElements) X(glBlendFunc)     \
    X(glDepthMask) X(glColorMask) X(glPushAttrib) X(glPopAttrib)                                                 \
    X(glGenTextures) X(glBindTexture) X(glTexImage2D) X(glTexParameteri) X(glGetTexParameterfv)  \
    X(glReadBuffer)

#define DECLARE(name) decltype(&::name) p_##name = nullptr;
GL_FUNCTIONS(DECLARE)
#undef DECLARE
BOOL(WINAPI* p_wglSwapBuffers)(HDC) = nullptr;

int g_failures = 0;
void Check(bool ok, const char* what)
{
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        ++g_failures;
}

using PFN_CreateShader       = GLuint(APIENTRY*)(GLenum);
using PFN_ShaderSource       = void(APIENTRY*)(GLuint, GLsizei, const char* const*, const GLint*);
using PFN_CompileShader      = void(APIENTRY*)(GLuint);
using PFN_CreateProgram      = GLuint(APIENTRY*)();
using PFN_AttachShader       = void(APIENTRY*)(GLuint, GLuint);
using PFN_LinkProgram        = void(APIENTRY*)(GLuint);
using PFN_GetProgramiv       = void(APIENTRY*)(GLuint, GLenum, GLint*);
using PFN_UseProgram         = void(APIENTRY*)(GLuint);
using PFN_GetUniformLocation = GLint(APIENTRY*)(GLuint, const char*);
using PFN_UniformMatrix4fv   = void(APIENTRY*)(GLint, GLsizei, GLboolean, const GLfloat*);
using PFN_Uniform3fv         = void(APIENTRY*)(GLint, GLsizei, const GLfloat*);
using PFN_Uniform2fv         = void(APIENTRY*)(GLint, GLsizei, const GLfloat*);
using PFN_Uniform1f          = void(APIENTRY*)(GLint, GLfloat);
using PFN_Uniform1i          = void(APIENTRY*)(GLint, GLint);
using PFN_UniformMatrix3fv   = void(APIENTRY*)(GLint, GLsizei, GLboolean, const GLfloat*);
using PFN_BindAttribLocation = void(APIENTRY*)(GLuint, GLuint, const char*);
using PFN_GenObjects         = void(APIENTRY*)(GLsizei, GLuint*);
using PFN_DeleteObjects      = void(APIENTRY*)(GLsizei, const GLuint*);
using PFN_BindObject         = void(APIENTRY*)(GLuint);
using PFN_BindBuffer         = void(APIENTRY*)(GLenum, GLuint);
using PFN_BufferData         = void(APIENTRY*)(GLenum, ptrdiff_t, const void*, GLenum);
using PFN_VertexAttribPointer = void(APIENTRY*)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
using PFN_ActiveTexture      = void(APIENTRY*)(GLenum);

struct Api {
    PFN_CreateShader CreateShader; PFN_ShaderSource ShaderSource; PFN_CompileShader CompileShader;
    PFN_CreateProgram CreateProgram; PFN_AttachShader AttachShader; PFN_LinkProgram LinkProgram;
    PFN_GetProgramiv GetProgramiv; PFN_UseProgram UseProgram; PFN_GetUniformLocation GetUniformLocation;
    PFN_UniformMatrix4fv UniformMatrix4fv; PFN_Uniform3fv Uniform3fv; PFN_Uniform2fv Uniform2fv;
    PFN_Uniform1f Uniform1f; PFN_BindAttribLocation BindAttribLocation; PFN_GenObjects GenVertexArrays;
    PFN_BindObject BindVertexArray; PFN_GenObjects GenBuffers; PFN_BindBuffer BindBuffer;
    PFN_BufferData BufferData; PFN_VertexAttribPointer VertexAttribPointer;
    PFN_BindObject EnableVertexAttribArray; PFN_ActiveTexture ActiveTexture;
    PFN_Uniform1i Uniform1i; PFN_UniformMatrix3fv UniformMatrix3fv;
    PFN_DeleteObjects DeleteBuffers; PFN_DeleteObjects DeleteVertexArrays;
};
Api gl{};

// MX Simulator's bike shaders, cut down: the lines the mod changes them by (tire dirt) as the game has
// them, so the test goes through the same change.
const char* const kBikeVertex =
    "#version 300 es\n"
    "in vec3 vattr_position;\n"
    "in vec2 vattr_texcoord;\n"
    "uniform int u_nbones;\n"
    "uniform vec3 u_bone_c[32];\n"
    "uniform vec3 u_bone_t[32];\n"
    "uniform mat3 u_bone_r[32];\n"
    "uniform mat4 u_projection;\n"
    "uniform mat4 u_modelview;\n"
    "uniform float u_rest_scale;\n"  // (the test rider's rest pose is in metres, its bones in game units)
    "out vec3 interp_normal, interp_tangent, interp_viewer;\n"
    "out vec2 interp_texcoord;\n"
    "void main()\n"
    "{\n"
    "\tinterp_texcoord = vattr_texcoord;\n"
    "\tinterp_normal = vec3(0.0, 0.0, 1.0);\n"
    "\tinterp_tangent = vec3(1.0, 0.0, 0.0);\n"
    "\tvec3 tv_p = u_nbones > 1 ? u_bone_r[0] * (vattr_position - u_bone_c[0]) * u_rest_scale + u_bone_t[0] : vattr_position;\n"
    "\tinterp_viewer = (u_modelview * vec4(tv_p, 1.0)).xyz;\n"
    "\tgl_Position = u_projection * (u_modelview * vec4(tv_p, 1.0));\n"
    "}\n";
// Its skinning as the game has it, for a piece with its own points, weights and bones (tearoff: your rider's glove).
const char* const kSkinVertex =
    "#version 300 es\n"
    "in vec3 vattr_position;\n"
    "in vec3 vattr_normal;\n"
    "in vec2 vattr_texcoord;\n"
    "in vec3 vattr_tangent;\n"
    "in vec4 vattr_weights;\n"
    "in vec4 vattr_bones;\n"
    "uniform int u_nbones;\n"
    "uniform vec3 u_bone_c[32];\n"
    "uniform vec3 u_bone_t[32];\n"
    "uniform mat3 u_bone_r[32];\n"
    "uniform mat4 u_projection;\n"
    "uniform mat4 u_modelview;\n"
    "out vec3 interp_normal, interp_tangent, interp_viewer;\n"
    "out vec2 interp_texcoord;\n"
    "void main()\n"
    "{\n"
    "\tinterp_texcoord = vattr_texcoord;\n"
    "\tmat3 mvrot = mat3(u_modelview);\n"
    "\tvec3 sum_v = vec3(0.0), sum_n = vec3(0.0), sum_t = vec3(0.0);\n"
    "\tfor (int i = 0; i < 4; i++) {\n"
    "\t\tint b = int(vattr_bones[i]);\n"
    "\t\tfloat w = vattr_weights[i];\n"
    "\t\tsum_v += (u_bone_r[b] * (vattr_position - u_bone_c[b]) + u_bone_t[b]) * w;\n"
    "\t\tsum_n += (u_bone_r[b] * vattr_normal) * w;\n"
    "\t\tsum_t += (u_bone_r[b] * vattr_tangent) * w;\n"
    "\t}\n"
    "\tif (u_nbones == 0)\n"
    "\t\tsum_v = vattr_position;\n"
    "\tinterp_viewer = vec3(u_modelview * vec4(sum_v, 1.0));\n"
    "\tinterp_normal = normalize(mvrot * sum_n);\n"
    "\tinterp_tangent = normalize(mvrot * sum_t);\n"
    "\tgl_Position = u_projection * (u_modelview * vec4(sum_v, 1.0));\n"
    "}\n";
const char* const kBikeFragment =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec3 interp_normal, interp_tangent, interp_viewer;\n"
    "in vec2 interp_texcoord;\n"
    "uniform sampler2D u_tex, u_nmap, u_smap;\n"
    "uniform vec3 u_light_position;\n"
    "uniform vec4 u_ambient;\n"
    "uniform vec3 u_diffuse;\n"
    "uniform float u_shininess;\n"
    "uniform vec3 u_specular_color;\n"
    "out vec4 f_fragcolor;\n"
    "void main()\n"
    "{\n"
    "\tvec4 color, s;\n"
    "\tvec3 n, light;\n"
    "\tfloat ndl, z;\n"
    "\tlight = u_light_position;\n"
    "\tcolor = u_ambient;\n"
    "\tn = normalize(interp_normal);\n"
    "\tndl = dot(n, light);\n"
    "\tif (ndl < 0.0)\n"
    "\t\tndl = 0.0;\n"
    "\tcolor.rgb += u_diffuse.rgb * ndl;\n"
    "\tcolor *= texture(u_tex, interp_texcoord);\n"
    "\ts = texture(u_smap, interp_texcoord);\n"
    "\ts.rgb *= u_specular_color;\n"
    "\ts.a = s.a * 128.0 + 0.125;\n"
    "\tif (s.a >= 127.875)\n"
    "\t\ts.a = u_shininess;\n"
    "\tcolor.rgb += s.rgb * pow(max(dot(reflect(normalize(interp_viewer), n), light), 1e-4), max(s.a, 1.0));\n"
    "\tz = gl_FragCoord.z / gl_FragCoord.w;\n"
    "\tf_fragcolor = color;\n"
    "}\n";

GLuint Build(const char* vertex, const char* fragment, const char* attribute)
{
    // (MXCAM_TEST_GLSL150: the bike shaders as "#version 150", which the game turns its own into on AMD.)
    std::string vertex150, fragment150;
    if (getenv("MXCAM_TEST_GLSL150") && strncmp(vertex, "#version 300 es", 15) == 0 && strncmp(fragment, "#version 300 es", 15) == 0) {
        vertex150 = std::string("#version 150") + (vertex + 15);
        fragment150 = std::string("#version 150") + (fragment + 15);
        vertex = vertex150.c_str();
        fragment = fragment150.c_str();
    }
    const GLuint vs = gl.CreateShader(0x8B31), fs = gl.CreateShader(0x8B30);
    gl.ShaderSource(vs, 1, &vertex, nullptr);
    gl.ShaderSource(fs, 1, &fragment, nullptr);
    gl.CompileShader(vs);
    gl.CompileShader(fs);
    const GLuint program = gl.CreateProgram();
    gl.AttachShader(program, vs);
    gl.AttachShader(program, fs);
    gl.BindAttribLocation(program, 0, attribute);
    if (strstr(vertex, "in vec4 vattr_weights")) {
        const char* const others[5] = { "vattr_normal", "vattr_texcoord", "vattr_tangent", "vattr_weights", "vattr_bones" };
        for (GLuint i = 0; i < 5; ++i)
            gl.BindAttribLocation(program, i + 1, others[i]);
    }
    gl.LinkProgram(program);
    GLint linked = 0;
    gl.GetProgramiv(program, 0x8B82, &linked);
    return linked ? program : 0;
}

// Column-major helpers.
void Mul(const float a[16], const float b[16], float out[16])
{
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            double s = 0;
            for (int k = 0; k < 4; ++k)
                s += double(a[k * 4 + r]) * b[c * 4 + k];
            out[c * 4 + r] = float(s);
        }
}

// Camera at eye, looking along -z turned by yawDeg (+ = left), pitched down by pitchDeg.
void MakeView(float eyeX, float eyeY, float eyeZ, float pitchDeg, float yawDeg, float out[16])
{
    const float p = pitchDeg * 3.14159265f / 180.0f, c = std::cos(p), s = std::sin(p);
    const float y = yawDeg * 3.14159265f / 180.0f, cy = std::cos(y), sy = std::sin(y);
    // World -> camera: Rx(+pitch) Ry(-yaw) (the camera itself is turned by Ry(yaw) Rx(-pitch):
    // looking down), after translating by -eye.
    const float r[16] = { 1, 0, 0, 0, 0, c, s, 0, 0, -s, c, 0, 0, 0, 0, 1 };
    const float ry[16] = { cy, 0, sy, 0, 0, 1, 0, 0, -sy, 0, cy, 0, 0, 0, 0, 1 };
    const float t[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -eyeX, -eyeY, -eyeZ, 1 };
    float turned[16];
    Mul(r, ry, turned);
    Mul(turned, t, out);
}

struct Pixel { int r, g, b; };

bool WriteBmp(const std::wstring& path, const std::vector<unsigned char>& rgb, int w, int h)
{
    const int stride = (w * 3 + 3) & ~3;
    std::vector<unsigned char> rows(static_cast<size_t>(stride) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int k = 0; k < 3; ++k)
                rows[static_cast<size_t>(y) * stride + x * 3 + k] = rgb[(static_cast<size_t>(y) * w + x) * 3 + 2 - k];
    BITMAPFILEHEADER file = {};
    BITMAPINFOHEADER info = {};
    info.biSize = sizeof info;
    info.biWidth = w;
    info.biHeight = h;
    info.biPlanes = 1;
    info.biBitCount = 24;
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof file + sizeof info;
    file.bfSize = file.bfOffBits + static_cast<DWORD>(rows.size());
    FILE* out = nullptr;
    if (_wfopen_s(&out, path.c_str(), L"wb") != 0 || !out)
        return false;
    fwrite(&file, sizeof file, 1, out);
    fwrite(&info, sizeof info, 1, out);
    fwrite(rows.data(), 1, rows.size(), out);
    fclose(out);
    return true;
}

}  // namespace

// A PNG of an RGBA picture, its pixels stored uncompressed (hudcustom: a custom pit board in the game's folder).
static void WritePng(const std::wstring& path, int w, int h, const std::vector<unsigned char>& rgba)
{
    static unsigned crcTable[256];
    if (!crcTable[1])
        for (unsigned n = 0; n < 256; ++n) {
            unsigned c = n;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crcTable[n] = c;
        }
    std::vector<unsigned char> out = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    const auto Be = [](std::vector<unsigned char>& v, unsigned x) {
        for (int k = 3; k >= 0; --k)
            v.push_back(static_cast<unsigned char>(x >> (8 * k)));
    };
    const auto Chunk = [&](const char* type, const std::vector<unsigned char>& data) {
        Be(out, static_cast<unsigned>(data.size()));
        std::vector<unsigned char> body(type, type + 4);
        body.insert(body.end(), data.begin(), data.end());
        unsigned c = 0xFFFFFFFFu;
        for (unsigned char b : body)
            c = crcTable[(c ^ b) & 0xFF] ^ (c >> 8);
        out.insert(out.end(), body.begin(), body.end());
        Be(out, c ^ 0xFFFFFFFFu);
    };
    std::vector<unsigned char> header;
    Be(header, static_cast<unsigned>(w));
    Be(header, static_cast<unsigned>(h));
    header.insert(header.end(), { 8, 6, 0, 0, 0 });
    Chunk("IHDR", header);
    std::vector<unsigned char> raw;
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba.begin() + static_cast<size_t>(y) * w * 4, rgba.begin() + static_cast<size_t>(y + 1) * w * 4);
    }
    std::vector<unsigned char> z = { 0x78, 0x01 };
    unsigned a = 1, b = 0;
    for (unsigned char x : raw) {
        a = (a + x) % 65521;
        b = (b + a) % 65521;
    }
    for (size_t at = 0; at < raw.size(); at += 65535) {
        const size_t n = std::min<size_t>(65535, raw.size() - at);
        z.push_back(at + n == raw.size() ? 1 : 0);
        z.push_back(static_cast<unsigned char>(n & 0xFF));
        z.push_back(static_cast<unsigned char>(n >> 8));
        z.push_back(static_cast<unsigned char>(~n & 0xFF));
        z.push_back(static_cast<unsigned char>((~n >> 8) & 0xFF));
        z.insert(z.end(), raw.begin() + at, raw.begin() + at + n);
    }
    Be(z, (b << 16) | a);
    Chunk("IDAT", z);
    Chunk("IEND", {});
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (f) {
        fwrite(out.data(), 1, out.size(), f);
        fclose(f);
    }
}

// The custom pit board's alpha (hudcustom): a ring with a solid middle, nothing like the game's own pictures.
static unsigned char CustomPitAlpha(int x, int y, int size)
{
    const float u = (x + 0.5f) / size - 0.5f, v = (y + 0.5f) / size - 0.5f, r = std::sqrt(u * u + v * v);
    return r < 0.15f || (r > 0.3f && r < 0.42f) ? 255 : u > 0.2f && v < -0.3f ? 180 : 0;
}

int main(int argc, char** argv)
{
    if (argc < 3) {
        printf("usage: postfx_test <opengl32.dll> off|neutral|dirt|night|defaults\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string mode = argv[2];
    // tireslate: the tires scene with the tire dirt off, turned on while riding (frame 6): it must come.
    const bool tiresLate = mode == "tireslate";
    // stadium: the offscreen scene under a roof 120 m across, 3.7 m up (a stadium's stands and roof):
    // left out of the shadow map, the track stays sunny and the tower still casts.
    // stadiumswap: another track loaded mid-run. A small box is drawn first, then its arrays and
    // buffers are deleted and the roof made in their place (the names are given out again): the
    // roof must still be measured as the roof and left out.
    const bool stadiumSwap = mode == "stadiumswap";
    const bool stadium = mode == "stadium" || stadiumSwap;
    const bool hillTree = mode == "hilltree";
    // decal: the offscreen scene with flat see-through decals on the dirt (a track's painted patches, drawn
    // without depth after the first see-through draw): the one in the tower's shadow keeps it.
    // decalstream: the same, the decals' geometry written afresh every frame (as the game streams a track's
    // decals) and drawn before the dust: none of them may take the see-through snapshot.
    const bool decalStream = mode == "decalstream";
    const bool decal = mode == "decal" || decalStream;

    // A folder of our own with the DLL and an ini for the mode.
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    std::wstring dir = std::wstring(temp) + L"mxcam_postfx_test_" + std::wstring(mode.begin(), mode.end()) + L"\\";
    CreateDirectoryW(dir.c_str(), nullptr);
    wchar_t source[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, source, MAX_PATH);
    const std::wstring dll = dir + L"opengl32.dll";
    if (!CopyFileW(source, dll.c_str(), FALSE)) {
        printf("could not copy %s\n", argv[1]);
        return 1;
    }
    const std::wstring ini = dir + L"MXS_REMASTERED.ini";
    DeleteFileW(ini.c_str());
    // hudcustom: a custom pit board (512 x 512) in the game's folder, the game's own pit board's place taken by it.
    DeleteFileW((dir + L"pitboard.png").c_str());
    if (mode == "hudcustom") {
        std::vector<unsigned char> custom(512 * 512 * 4, 255);
        for (int y = 0; y < 512; ++y)
            for (int x = 0; x < 512; ++x)
                custom[(static_cast<size_t>(y) * 512 + x) * 4 + 3] = CustomPitAlpha(x, y, 512);
        WritePng(dir + L"pitboard.png", 512, 512, custom);
    }
    const char* neutral =
        "[Graphics]\nShaders=1\nTimeOfDay=-1\nShadows=0\nAmbientOcclusion=0\nSunRays=0\nBloom=0\nExposure=0\n"
        "Contrast=0\nSaturation=0\nVignette=0\nAntiAliasing=0\nSharpen=0\nDirtDetail=0\nMotionBlur=0\nDepthOfField=0\n"
        "Headlight=0\nTireMarks=0\nTireDirt=0\nRoost=0\n";
    std::string settings, base = neutral;
    if (mode == "off")
        settings = "[Graphics]\nShaders=0\n";
    else if (mode == "neutral")
        settings = base;
    else if (mode == "aoedge")  // ambient occlusion alone: the screen's edges no darker than just inside them
        settings = base.replace(base.find("AmbientOcclusion=0"), 18, "AmbientOcclusion=1");
    else if (mode == "dirt" || mode == "dirtperf")
        settings = base.replace(base.find("DirtDetail=0"), 12, "DirtDetail=1");
    else if (mode == "dirtultra" || mode == "ultraperf")  // the same, with Ultra graphics
        settings = base.replace(base.find("DirtDetail=0"), 12, "DirtDetail=1\nUltraGraphics=1");
    else if (mode == "night")
        settings = base.replace(base.find("TimeOfDay=-1"), 12, "TimeOfDay=0");
    else if (mode == "cutout")  // night, the stadium lights on: a cut-out person (clear round it, drawn with depth)
        settings = base.replace(base.find("TimeOfDay=-1"), 12, "TimeOfDay=0\nStadiumLights=1");
    else if (mode == "picture")  // a cut-out person drawn blended (clear all round it) under a faint haze: no box round it
        settings = base.replace(base.find("DirtDetail=0"), 12, "DirtDetail=1\nUltraGraphics=1")
                       .replace(base.find("Shadows=0") + 4, 9, "Shadows=1\nShadowMap=1");
    else if (mode == "treeghost" || mode == "treestream" || mode == "treebatch" || mode == "hazesheet" || mode == "softhaze")  // a grey "trunk" drawn without depth on the dirt: no dirt, AO or shadow through it
        settings = base.replace(base.find("DirtDetail=0"), 12, "DirtDetail=1\nUltraGraphics=1")
                       .replace(base.find("Shadows=0") + 4, 9, "Shadows=1\nShadowMap=1");
    else if (mode == "treefog")  // rain: a tall grey "tree" drawn without depth, in front of the near ground, the far
        // ground and the sky - fogged alike all the way up (as far off as it is, not as what's behind it)
        settings = base + "[Weather]\nRain=1\nRainfall=1\nRainWind=0\nWetness=0\nPuddles=0\nRainSound=0\n";
    else if (mode == "skyghost")  // dusk, a green "tree" drawn over the sky without depth: it keeps its colour
        settings = base.replace(base.find("TimeOfDay=-1"), 12, "TimeOfDay=17.6");
    else if (mode == "snow" || mode == "snowperf")
        settings = base + "[Weather]\nSnow=1\nSnowfall=1\nWind=0.3\n";
    else if (mode == "snowground")  // the snow on the ground alone, nothing falling (frames to compare: MXCAM_TEST_CAM_X)
        settings = base + "[Weather]\nSnow=1\nSnowfall=0\nWind=0\nSnowSound=0\nSnowTires=0\n" +
                   (getenv("MXCAM_TEST_SNOW_AMOUNT") ? "SnowAmount=" + std::string(getenv("MXCAM_TEST_SNOW_AMOUNT")) + "\n"
                                                     : std::string()) +
                   (getenv("MXCAM_TEST_SNOW_DEPTH") ? "SnowDepth=" + std::string(getenv("MXCAM_TEST_SNOW_DEPTH")) + "\n"
                                                    : std::string());
    else if (mode == "crowd" || mode == "crowdstream" || mode == "crowdperf" || mode == "crowdtex" || mode == "crowdtexperf" || mode == "crowdfar" ||
             mode == "fewfar")  // a crowd at dusk (its haze goes by its own distance)
        settings = base.replace(base.find("TimeOfDay=-1"), 12, "TimeOfDay=17.6");
    else if (mode == "rain" || mode == "rainperf" || mode == "treefogperf")
        settings = base + "[Weather]\nRain=1\nRainfall=1\nRainWind=0.3\nWetness=0.8\nPuddles=" +
                   std::string(getenv("MXCAM_TEST_PUDDLES") ? getenv("MXCAM_TEST_PUDDLES") : "0.8") + "\nReflections=1\n";
    else if (mode == "lightning")
        settings = base + "[Weather]\nRain=1\nRainfall=0.6\nWetness=0.8\nPuddles=0.5\nLightning=1\nLightningSound=0\n";
    else if (mode == "screendrops")
        settings = base + "[Weather]\nRain=1\nRainfall=0.8\nWetness=0.8\nPuddles=0.5\nRainSound=0\nScreenDrops=1\n";
    else if (mode == "rainnight") {  // the rain at night in your headlight: only the drops in its beam seen
        base.replace(base.find("TimeOfDay=-1"), 12, "TimeOfDay=0");
        settings = base.replace(base.find("Headlight=0"), 11, "Headlight=1\nHeadlightBeamDeg=22") +
                   "[Weather]\nRain=1\nRainfall=1\nWetness=0.8\nPuddles=0.5\nRainSound=0\n";
    }
    else if (mode == "snowperf0")  // timing: the same scene without the weather
        settings = base;
    else if (mode == "shadows")  // screen-space shadows alone
        settings = base.replace(base.find("Shadows=0"), 9, "Shadows=1\nShadowMap=0");
    else if (mode == "shadowpass" || mode == "shadowride")  // a rider past a row of blocks / the camera between rows of them, shadow maps
        settings = std::string("[General]\nEnabled=0\n") +
                   base.replace(base.find("Shadows=0"), 9, "Shadows=1\nShadowMap=1\nShadowDistanceM=70\nShadowResolution=1");
    else if (mode == "offscreen" || stadium || hillTree || decal)  // shadow maps alone (the screen-space ones as short as they go)
        settings = base.replace(base.find("Shadows=0"), 9, "Shadows=1\nShadowMap=1\nShadowLength=1");
    else if (mode == "headlight" || mode == "narrowbeam" || mode == "thirdperson" || mode == "headlightup" ||
             mode == "headlightdown" || mode == "headlightamber" || mode == "headlightrainbow") {
        base.replace(base.find("TimeOfDay=-1"), 12, "TimeOfDay=0");
        settings = base.replace(base.find("Headlight=0"), 11,
                                mode == "narrowbeam"      ? "Headlight=1\nHeadlightBeamDeg=8"
                                : mode == "headlightup"   ? "Headlight=1\nHeadlightBeamDeg=22\nHeadlightAimDeg=15"
                                : mode == "headlightdown" ? "Headlight=1\nHeadlightBeamDeg=22\nHeadlightAimDeg=-20"
                                : mode == "headlightamber" ? "Headlight=1\nHeadlightBeamDeg=22\nHeadlightColor=1"
                                : mode == "headlightrainbow" ? "Headlight=1\nHeadlightBeamDeg=22\nHeadlightColor=2"
                                                          : "Headlight=1\nHeadlightBeamDeg=22");
    }
    else if (mode == "gamertags")
        settings = std::string(base) + (getenv("MXCAM_TEST_TAGS_OFF") ? "[Other]\nGamerTags=0\n" : "[Other]\nGamerTags=1\n");
    else if (mode == "shadowperf" || mode == "shadowperf0" || mode == "shadowfar")  // timing: 800 objects cast shadow-map shadows
        settings = base.replace(base.find("Shadows=0"), 9, mode != "shadowperf0" ? "Shadows=1\nShadowMap=1\nShadowBatch=1"
                                                                                : "Shadows=1\nShadowMap=1\nShadowBatch=0");
    else if (mode == "tires" || tiresLate || mode == "tiresfeet" || mode == "tiresair" || mode == "tireshidden" || mode == "rearhidden" ||
             mode == "gatebox" || mode == "backshadow" || mode == "wheeldrift" || mode == "rival" || mode == "rivalroost" ||
             mode == "rivalstep" || mode == "riderfar" || mode == "bikedirt" || mode == "bikedirtall" || mode == "riderdirt")  // your bike on spinning wheels (metres, feet, in the air, wheels not drawn)
        // (tires: the dirt at 0.75, a player's setting: patchy mud, not a tire covered in it)
        settings = base.replace(base.find("TireMarks=0\nTireDirt=0"), 22, mode == "tires" ? "TireMarks=1\nTireDirt=0.75" : tiresLate ? "TireMarks=1\nTireDirt=0"
                                                                         : mode == "bikedirt" ? "TireMarks=1\nTireDirt=1\nBikeDirt=1" : mode == "riderdirt" ? std::string("TireMarks=1\nTireDirt=1\nBikeDirt=1\nRiderDirt=") + (getenv("MXCAM_TEST_RIDER_DIRT") ? getenv("MXCAM_TEST_RIDER_DIRT") : "1") : mode == "bikedirtall" ? "TireMarks=1\nTireDirt=1\nBikeDirt=1\nMarksEveryBike=1" : "TireMarks=1\nTireDirt=1");
    else if (mode == "roost")  // your bike speeding up: roost (and its marks and dirt)
        settings = base.replace(base.find("TireMarks=0\nTireDirt=0"), 22, "TireMarks=1\nTireDirt=1\nRoost=1\nRoostDust=1");
    else if (mode == "waterspray")  // the same in the rain, the roost off: only the water the rear tire throws
        settings = base.replace(base.find("TireMarks=0\nTireDirt=0"), 22, "TireMarks=1\nTireDirt=1\nRoost=0") +
                   "[Weather]\nRain=1\nRainfall=0\nWetness=0.8\nPuddles=0.5\nRainSound=0\nWaterSpray=1\n";
    else if (mode == "snowroll")  // the same in the snow, with the tires' sound: never taken off the ground on the flat
        settings = base.replace(base.find("TireMarks=0\nTireDirt=0"), 22, "TireMarks=1\nTireDirt=1\nRoost=1\nRoostDust=1") +
                   "[Weather]\nSnow=1\nSnowfall=0.5\nSnowSound=0\nSnowTires=1\n";
    else if (mode == "longshadow")  // shadow distance far out (150 m, 8192): a tall tower far behind still casts
        settings = base.replace(base.find("Shadows=0"), 9, "Shadows=1\nShadowMap=1\nShadowDistanceM=150\nShadowResolution=2");
    else if (mode == "longsharp")  // 150 m at the lowest resolution: near you the shadows must stay sharp (cascades)
        settings = base.replace(base.find("Shadows=0"), 9, "Shadows=1\nShadowMap=1\nShadowDistanceM=150\nShadowResolution=0");
    else if (mode == "oldshadow")  // an ini from before: ShadowDistance in feet (said m), ShadowMapSize
        settings = base.replace(base.find("Shadows=0"), 9, "Shadows=1\nShadowMap=1\nShadowDistance=60\nShadowMapSize=4096");
    else if (mode == "headshadow" || mode == "bodyshadow")  // first person: your helmet isn't drawn, a ball stands in for it in the shadow map
        settings = base.replace(base.find("Shadows=0"), 9, "Shadows=1\nShadowMap=1");
    else if (mode == "hidehud" || mode == "hudesc" || mode == "hudlong" || mode == "hudcustom")  // the HUD hidden while riding at once, shown with the game's menu (Esc)
        settings = base + "[Other]\nHidePitBoard=1\n";
    else if (mode == "dof")
        settings = base.replace(base.find("DepthOfField=0"), 14, "DepthOfField=1\nDofFocus=60");
    else if (mode == "superman") {  // a trick off a jump
        settings = std::string(getenv("MXCAM_TEST_TRICK_FIRST") ? "[General]\nEnabled=1\n" : "[General]\nEnabled=0\n") +
                   base.replace(base.find("Shadows=0"), 9, "Shadows=1\nShadowMap=1\nTireMarks=1\nSupermanTrick=1").replace(base.find("TireMarks=0"), 11, "");
        SetEnvironmentVariableA("MXCAM_TEST_HILL_GROUND", "2");
        SetEnvironmentVariableA("MXCAM_TEST_TRICK_HELD", getenv("MXCAM_TEST_BAD_BONES") ? "1.25" : "0.2");  // (bad bones: pressed after them)
        if (getenv("MXCAM_TEST_NAC")) {  // (the nac-nac instead, on two jumps: a leg each)
            settings.replace(settings.find("SupermanTrick=1"), 15, "NacNacTrick=1");
            SetEnvironmentVariableA("MXCAM_TEST_TRICK_LETGO", "2.85");
        }
        if (getenv("MXCAM_TEST_TEAR_AT"))  // (a tear-off asked for as well, so many seconds in: in the middle of the trick there's none)
            settings.replace(settings.find("SupermanTrick=1"), 15, "SupermanTrick=1\nTearOff=1");
    } else if (mode == "tearoff") {
        settings = std::string(getenv("MXCAM_TEST_TEAR_FIRST") ? "[General]\nEnabled=1\n" : "[General]\nEnabled=0\n") +
                   base.replace(base.find("Shadows=0"), 9, "Shadows=1\nShadowMap=1\nTearOff=1\nGoggleDirt=1\nGoggleDirtMinutes=10");
        SetEnvironmentVariableA("MXCAM_TEST_HILL_GROUND", "2");
        SetEnvironmentVariableA("MXCAM_TEST_TEAR_AT", "1.2");
        if (!getenv("MXCAM_TEST_GOGGLES"))
            SetEnvironmentVariableA("MXCAM_TEST_GOGGLES", "0.8");
    } else if (mode == "panblur") {  // a rider going past from the side, filmed along with them (MXCAM_TEST_PAN_STILL: turned after them from one spot)
        settings = "[General]\nEnabled=0\n" + base.replace(base.find("MotionBlur=0"), 12, std::string("MotionBlur=0\nPanningBlurRiding=1\nPanningBlur=") +
                                                                                              (getenv("MXCAM_TEST_PAN") ? getenv("MXCAM_TEST_PAN") : "0.5"));
        SetEnvironmentVariableA("MXCAM_TEST_HILL_GROUND", "2");
    } else if (mode == "hilltilt")  // third person up a 30 degree climb: the chase camera tilted up (MXCAM_TEST_HILL: the setting)
        settings = base + "[Camera]\nHillTilt=" + (getenv("MXCAM_TEST_HILL") ? getenv("MXCAM_TEST_HILL") : "1") + "\n";
    else if (mode == "motion")  // the helmet cam off: its smoothing would take most of the turning out
        settings = "[General]\nEnabled=0\n" + base.replace(base.find("MotionBlur=0"), 12, "MotionBlur=1");
    else if (mode != "defaults") {
        printf("unknown mode %s\n", mode.c_str());
        return 2;
    }
    if (mode == "tireshidden") {  // and shadow maps: the wheels the game stops drawing still cast
        settings = settings.replace(settings.find("Shadows=0"), 9, "Shadows=1\nShadowMap=1");
        // A rear wheel learnt at a bad moment (a real one: a metre off to the side): thrown away.
        settings += "[Learned]\nRearWheelOnBike=4.200,-1.950,-6.730\n";
    }
    if (mode == "rearhidden" || mode == "gatebox" || mode == "backshadow" || mode == "wheeldrift" || mode == "rival" || mode == "rivalroost" ||
        mode == "rivalstep" || mode == "riderfar" || mode == "bikedirt" || mode == "bikedirtall" || mode == "riderdirt") {  // first person from the start: the wheels learnt in an earlier session
        if (mode != "rival" && mode != "rivalroost" && mode != "rivalstep" && mode != "bikedirt" && mode != "bikedirtall" && mode != "riderdirt")  // (rival: no shadows, they'd darken the other bike's track like ruts)
            settings = settings.replace(settings.find("Shadows=0"), 9, "Shadows=1\nShadowMap=1");
        settings += "[Learned]\nRearWheelOnBike=0.000,6.102,-0.820\nFrontWheelOnBike=0.000,6.102,-5.676\n"
                    "BikeRider=0.000,7.874,-2.789\n";  // where your rider sits on the test bike
    }
    if (mode == "rivalroost")  // (the rival test, both bikes speeding up, with roost from every bike)
        settings.replace(settings.find("Roost=0"), 7, "Roost=1\nRoostEveryBike=1");
    // MXCAM_TEST_EXTRA_INI: more settings for any mode, to look at it another way (a scene with
    // "[Weather]|Snow=1": '|' for a new line). Not for the checks: they're the mode's own.
    if (const char* extra = getenv("MXCAM_TEST_EXTRA_INI")) {
        std::string more = extra;
        for (char& ch : more)
            if (ch == '|')
                ch = '\n';
        settings += "\n" + more + "\n";
    }
    // MXCAM_TEST_GRAPHICS: more [Graphics] settings for any mode ("ShadowObjects=0|ShadowGround=0"), put into
    // the mode's own [Graphics] section (a second one isn't read). Not for the checks: they're the mode's own.
    if (const char* graphics = getenv("MXCAM_TEST_GRAPHICS")) {
        std::string more = graphics;
        for (char& ch : more)
            if (ch == '|')
                ch = '\n';
        const size_t at = settings.find("[Graphics]\n");
        if (at != std::string::npos && !more.empty())
            settings.insert(at + 11, more + "\n");
    }
    // MXCAM_TEST_INI_FILE: these settings instead of the mode's (a player's own ini, to see their picture).
    if (const char* file = getenv("MXCAM_TEST_INI_FILE")) {
        if (FILE* in = fopen(file, "rb")) {
            settings.clear();
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                settings.append(buffer, got);
            fclose(in);
        }
    }
    if (!settings.empty()) {
        FILE* out = nullptr;
        if (_wfopen_s(&out, ini.c_str(), L"wb") == 0 && out) {
            fputs(settings.c_str(), out);
            fclose(out);
        }
    }

    if (mode == "gamertags") {
        char temp[MAX_PATH] = "";
        GetTempPathA(sizeof temp, temp);
        const std::string home = std::string(temp) + "mxcam_test_home";
        CreateDirectoryA(home.c_str(), nullptr);
        CreateDirectoryA((home + "\\demos").c_str(), nullptr);
        DeleteFileA((home + "\\demos\\default.mxdemo").c_str());
        SetEnvironmentVariableA("MX_HOME", home.c_str());
        SetEnvironmentVariableA("MXCAM_TEST_TAG_WORLD", "2048");
    }
    // Whoever is at the desk moving the mouse mustn't count as using the game's menus.
    SetEnvironmentVariableA("MXCAM_TEST_MOUSE_IDLE", "1");
    if (tiresLate)
        SetEnvironmentVariableA("MXCAM_TEST_RELOAD_FRAME", "6");
    if (mode == "lightning" && !getenv("MXCAM_TEST_LIGHTNING"))
        SetEnvironmentVariableA("MXCAM_TEST_LIGHTNING", "0.1");  // the ini read again then (changed at frame 3)
    HMODULE proxy = LoadLibraryW(dll.c_str());
    if (!proxy) {
        printf("could not load the DLL (error %lu)\n", GetLastError());
        return 1;
    }
#define LOAD(name) p_##name = reinterpret_cast<decltype(p_##name)>(GetProcAddress(proxy, #name)); \
    if (!p_##name) { printf("missing export %s\n", #name); return 1; }
    GL_FUNCTIONS(LOAD)
    LOAD(wglSwapBuffers)
#undef LOAD

    // (MXCAM_TEST_SIZE="w,h": another window size, to look at a full-screen one's picture.)
    const auto TestSize = [](int index, int fallback) {
        char text[32] = "";
        if (GetEnvironmentVariableA("MXCAM_TEST_SIZE", text, sizeof text) <= 0)
            return fallback;
        char* comma = nullptr;
        const long w = strtol(text, &comma, 10);
        const long h = comma && *comma == ',' ? strtol(comma + 1, nullptr, 10) : 0;
        const long v = index == 0 ? w : h;
        return v >= 64 && v <= 8192 ? static_cast<int>(v) : fallback;
    };
    const int W = TestSize(0, 960), H = TestSize(1, 540);
    WNDCLASSA wc = {};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "MXCamPostfxTest";
    RegisterClassA(&wc);
    RECT frame = { 0, 0, W, H };
    AdjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, FALSE);
    const POINT corner = TestWindowCorner();  // (on the second monitor, when there is one)
    HWND window = CreateWindowA(wc.lpszClassName, "MXCam postfx test", WS_OVERLAPPEDWINDOW, corner.x, corner.y, frame.right - frame.left,
                                frame.bottom - frame.top, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd = { sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 };
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    SetPixelFormat(dc, ChoosePixelFormat(dc, &pfd), &pfd);
    HGLRC rc = p_wglCreateContext(dc);
    if (!rc || !p_wglMakeCurrent(dc, rc)) {
        printf("no GL context\n");
        return 1;
    }
    // Timing: not held to the screen's refresh (every frame took exactly 1 / refresh otherwise).
    if (mode == "shadowperf" || mode == "shadowperf0" || mode == "snowperf" || mode == "snowperf0" || mode == "dirtperf" ||
        mode == "ultraperf" || mode == "rainperf" || mode == "treefogperf" || mode == "crowdperf" || mode == "crowdtexperf") {
        using PFN_SwapInterval = BOOL(WINAPI*)(int);
        if (const auto swapInterval = reinterpret_cast<PFN_SwapInterval>(p_wglGetProcAddress("wglSwapIntervalEXT")))
            swapInterval(0);
    }
#define PROC(field, name) gl.field = reinterpret_cast<decltype(gl.field)>(p_wglGetProcAddress(name)); \
    if (!gl.field) { printf("missing %s\n", name); return 1; }
    PROC(CreateShader, "glCreateShader") PROC(ShaderSource, "glShaderSource") PROC(CompileShader, "glCompileShader")
    PROC(CreateProgram, "glCreateProgram") PROC(AttachShader, "glAttachShader") PROC(LinkProgram, "glLinkProgram")
    PROC(GetProgramiv, "glGetProgramiv") PROC(UseProgram, "glUseProgram") PROC(GetUniformLocation, "glGetUniformLocation")
    PROC(UniformMatrix4fv, "glUniformMatrix4fv") PROC(Uniform3fv, "glUniform3fv") PROC(Uniform2fv, "glUniform2fv")
    PROC(Uniform1f, "glUniform1f") PROC(BindAttribLocation, "glBindAttribLocation")
    PROC(Uniform1i, "glUniform1i") PROC(UniformMatrix3fv, "glUniformMatrix3fv")
    PROC(GenVertexArrays, "glGenVertexArrays") PROC(BindVertexArray, "glBindVertexArray") PROC(GenBuffers, "glGenBuffers")
    PROC(BindBuffer, "glBindBuffer") PROC(BufferData, "glBufferData") PROC(VertexAttribPointer, "glVertexAttribPointer")
    PROC(EnableVertexAttribArray, "glEnableVertexAttribArray") PROC(ActiveTexture, "glActiveTexture")
    PROC(DeleteBuffers, "glDeleteBuffers") PROC(DeleteVertexArrays, "glDeleteVertexArrays")
#undef PROC
    // (Timed modes: the frame's time on the graphics card too - two timestamps, start and end of the frame's
    // drawing, before the swap: the window may sit on a monitor another graphics adapter drives, and the
    // copy over to it made the frame's wall-clock time noisy.)
    using PFN_GenQueries = void(APIENTRY*)(GLsizei, GLuint*);
    using PFN_QueryCounter = void(APIENTRY*)(GLuint, GLenum);
    using PFN_GetQueryObjectui64v = void(APIENTRY*)(GLuint, GLenum, unsigned long long*);
    const auto genQueries = reinterpret_cast<PFN_GenQueries>(p_wglGetProcAddress("glGenQueries"));
    const auto queryCounter = reinterpret_cast<PFN_QueryCounter>(p_wglGetProcAddress("glQueryCounter"));
    const auto getQuery64 = reinterpret_cast<PFN_GetQueryObjectui64v>(p_wglGetProcAddress("glGetQueryObjectui64v"));
    GLuint stamps[2] = {};
    const bool gpuTimed = genQueries && queryCounter && getQuery64;
    if (gpuTimed)
        genQueries(2, stamps);
    double gpuMs = 0;

    printf("postfx test, mode '%s'\n", mode.c_str());
    // The terrain: like MX Simulator's, patches of one unit mesh placed by u_meshoffset / u_meshscale.
    // (MXCAM_TEST_TRACK=1: a dirt track down the view - a darker racing line, grass either side - over a
    // jump ahead, drawn in small patches so it has its shape. To look at the snow on.)
    static const bool testTrack = getenv("MXCAM_TEST_TRACK") != nullptr;
    static const char* const kTrackVertex =
        "attribute vec2 a_corner;\n"
        "uniform mat4 u_modelview; uniform mat4 u_projection; uniform float u_heights;\n"
        "uniform vec2 u_meshoffset; uniform float u_meshscale;\n"
        "varying vec2 v_p;\n"
        "void main() {\n"
        "    vec2 p = u_meshoffset + a_corner * u_meshscale;\n"
        "    float up = smoothstep(-22.0, -40.0, p.y), down = smoothstep(-48.0, -66.0, p.y);\n"
        "    float h = 7.0 * (up - down) * (1.0 - smoothstep(18.0, 30.0, abs(p.x))) + 4.0 * smoothstep(8.0, 12.0, p.x) * (1.0 - up);\n"
        "    v_p = p;\n"
        "    gl_Position = u_projection * u_modelview * vec4(p.x, u_heights + h, p.y, 1.0);\n"
        "}\n";
    const GLuint terrain = Build(testTrack ? kTrackVertex :
        "attribute vec2 a_corner;\n"
        "uniform mat4 u_modelview; uniform mat4 u_projection; uniform float u_heights;\n"
        "uniform vec2 u_meshoffset; uniform float u_meshscale;\n"
        "void main() {\n"
        "    vec2 p = u_meshoffset + a_corner * u_meshscale;\n"
        "    gl_Position = u_projection * u_modelview * vec4(p.x, u_heights, p.y, 1.0);\n"
        "}",
        // (MXCAM_TEST_GROUND="r,g,b" 0-255: the ground another colour, a real track's dirt or sand.)
        [] {
            static std::string source = "void main() { gl_FragColor = vec4(0.45, 0.36, 0.27, 1.0); }";
            if (testTrack)
                source =
                         "varying vec2 v_p;\n"
                         "float H(vec2 q) { return fract(sin(dot(q, vec2(12.9898, 78.233))) * 43758.5453); }\n"
                         "float N(vec2 q) { vec2 i = floor(q), f = fract(q); f = f * f * (3.0 - 2.0 * f);\n"
                         "  return mix(mix(H(i), H(i + vec2(1.0, 0.0)), f.x), mix(H(i + vec2(0.0, 1.0)), H(i + vec2(1.0, 1.0)), f.x), f.y); }\n"
                         "void main() {\n"
                         "  float x = v_p.x + 3.0 * sin(v_p.y * 0.05);\n"
                         "  float blot = N(v_p * 0.35) * 0.6 + N(v_p * 1.3) * 0.4;\n"
                         "  vec3 dirt = vec3(0.47, 0.37, 0.27) * (0.85 + 0.3 * blot);\n"
                         "  float line = 1.0 - smoothstep(2.0, 5.0, abs(x - 1.5 + 2.0 * N(v_p * 0.08)));\n"
                         "  dirt = mix(dirt, vec3(0.30, 0.22, 0.15) * (0.8 + 0.4 * blot), line * 0.85);\n"
                         "  vec3 grass = vec3(0.24, 0.31, 0.13) * (0.8 + 0.4 * blot);\n"
                         "  gl_FragColor = vec4(mix(dirt, grass, smoothstep(13.0, 16.0, abs(x))), 1.0);\n"
                         "}\n";
            if (const char* ground = getenv("MXCAM_TEST_GROUND")) {
                float rgb[3] = { 115, 92, 69 };
                char* at = const_cast<char*>(ground);
                for (int i = 0; i < 3 && *at; ++i) {
                    rgb[i] = strtof(at, &at);
                    if (*at == ',')
                        ++at;
                }
                char text[160];
                snprintf(text, sizeof text, "void main() { gl_FragColor = vec4(%.4f, %.4f, %.4f, 1.0); }", rgb[0] / 255.0f,
                         rgb[1] / 255.0f, rgb[2] / 255.0f);
                source = text;
            }
            // (MXCAM_TEST_AMBIENT=0.08: lit as the game lights it - the left half in the sun too, the right by the
            // ambient light alone, as ground turned away from the sun.)
            if (getenv("MXCAM_TEST_AMBIENT"))
                source = "uniform vec4 u_ambient; uniform vec3 u_diffuse, u_light_position; uniform vec3 u_testup; void main() { "
                         "gl_FragColor = vec4(vec3(0.65, 0.52, 0.39) * (u_ambient.rgb + u_diffuse * "
                         "(gl_FragCoord.x < 480.0 ? max(dot(u_testup, u_light_position), 0.0) : 0.0)), 1.0); }";
            // (MXCAM_TEST_GROUND_BLOTCHES=1: dark and light blotches on it, as a track's dirt texture.)
            if (getenv("MXCAM_TEST_GROUND_BLOTCHES")) {
                const size_t at = source.find("gl_FragColor = vec4(");
                source.replace(at, 20, "gl_FragColor = (0.55 + 0.9 * step(0.5, fract(gl_FragCoord.x / 23.0 + 0.5 * "
                                       "step(0.5, fract(gl_FragCoord.y / 17.0))))) * vec4(");
            }
            return source.c_str();
        }(), "a_corner");
    // Objects (and the HUD): a flat colour, lit by u_light_position so the sun is known.
    const GLuint object = Build(
        "attribute vec3 a_pos;\n"
        "uniform mat4 u_modelview; uniform mat4 u_projection; uniform vec3 u_light_position;\n"
        "varying float v_light;\n"
        "void main() { v_light = u_light_position.x * 0.0001; gl_Position = u_projection * u_modelview * vec4(a_pos, 1.0); }",
        // (A negative colour throws the object away: how a shader can hide a faded rider - hilltree.)
        "uniform vec3 u_color; varying float v_light; void main() { if (u_color.r < 0.0) discard; "
        "gl_FragColor = vec4(u_color + v_light, 1.0); }",
        "a_pos");
    Check(terrain && object, "test shaders compile and link");
    if (!terrain || !object)
        return 1;
    const GLint tMv = gl.GetUniformLocation(terrain, "u_modelview");
    const GLint tProj = gl.GetUniformLocation(terrain, "u_projection");
    gl.GetUniformLocation(terrain, "u_heights");
    const GLint tOffset = gl.GetUniformLocation(terrain, "u_meshoffset");
    const GLint tScale = gl.GetUniformLocation(terrain, "u_meshscale");
    // Skinned meshes, like the game's riders and bikes: v = u_bone_r (p - u_bone_c) + u_bone_t.
    // Only their uniforms matter here (nothing is drawn on screen).
    const GLuint rider = Build(
        "attribute vec3 a_pos; uniform mat4 u_modelview; uniform mat4 u_projection; uniform int u_nbones; uniform float u_solid;\n"
        "uniform vec3 u_bone_c[10]; uniform vec3 u_bone_t[10]; uniform mat3 u_bone_r[10];\n"
        "void main() {\n"
        "  vec3 p = u_bone_r[9] * (a_pos - u_bone_c[9]) + u_bone_t[9] + u_bone_r[0] * u_bone_c[0] + u_bone_t[0];\n"
        "  gl_Position = u_nbones < 0 ? u_projection * u_modelview * vec4(p, 1.0)\n"
        "              : u_nbones == 0 && u_solid > 0.5 ? u_projection * u_modelview * vec4(a_pos, 1.0) : vec4(2.0, 2.0, 2.0, 1.0); }",
        "void main() { gl_FragColor = vec4(1.0); }", "a_pos");
    const GLint rMv = rider ? gl.GetUniformLocation(rider, "u_modelview") : -1;
    const GLint rProj = rider ? gl.GetUniformLocation(rider, "u_projection") : -1;
    const GLint rCount = rider ? gl.GetUniformLocation(rider, "u_nbones") : -1;
    const GLint rCentres = rider ? gl.GetUniformLocation(rider, "u_bone_c") : -1;
    const GLint rBones = rider ? gl.GetUniformLocation(rider, "u_bone_t") : -1;
    const GLint rRotations = rider ? gl.GetUniformLocation(rider, "u_bone_r") : -1;
    const GLint rSolid = rider ? gl.GetUniformLocation(rider, "u_solid") : -1;
    // Your bike's wheels (and the brake disc): drawn by the game's bike shader, which carries the tire dirt.
    // (MXCAM_TEST_BIKE_FS=<file>: the bike's fragment shader from a file instead - the game's own, as
    // dumped - to see the mod's changes to it compile.)
    std::string bikeFragment = kBikeFragment;
    if (const char* file = getenv("MXCAM_TEST_BIKE_FS")) {
        FILE* in = nullptr;
        if (fopen_s(&in, file, "rb") == 0 && in) {
            std::string text;
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                text.append(buffer, got);
            fclose(in);
            bikeFragment = text;
            printf("    the bike's fragment shader from %s (%zu bytes)\n", file, text.size());
        }
    }
    // (MXCAM_TEST_BIKE_VS=<file>: its vertex shader from a file too - the game's, with the skinning the jersey flow
    // goes in; only to see it compile and link: the scene's draws don't feed its bones.)
    std::string bikeVertex = kBikeVertex;
    if (const char* file = getenv("MXCAM_TEST_BIKE_VS")) {
        FILE* in = nullptr;
        if (fopen_s(&in, file, "rb") == 0 && in) {
            std::string text;
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                text.append(buffer, got);
            fclose(in);
            bikeVertex = text;
            printf("    the bike's vertex shader from %s (%zu bytes)\n", file, text.size());
        }
    }
    const GLuint bike = Build(bikeVertex.c_str(), bikeFragment.c_str(), "vattr_position");
    Check(bike != 0, "the bike shader (with the tire dirt the mod puts in it) compiles and links");
    const GLint bMv = bike ? gl.GetUniformLocation(bike, "u_modelview") : -1;
    const GLint bProj = bike ? gl.GetUniformLocation(bike, "u_projection") : -1;
    const GLint bCount = bike ? gl.GetUniformLocation(bike, "u_nbones") : -1;
    if (bike) {  // (looked up like the game does: the mod knows its programs by them)
        gl.GetUniformLocation(bike, "u_bone_c");
        gl.GetUniformLocation(bike, "u_bone_t");
        gl.GetUniformLocation(bike, "u_bone_r");
    }
    const GLint bRestScale = bike ? gl.GetUniformLocation(bike, "u_rest_scale") : -1;
    const GLint bCentres = bike ? gl.GetUniformLocation(bike, "u_bone_c") : -1;
    const GLint bBones = bike ? gl.GetUniformLocation(bike, "u_bone_t") : -1;
    const GLint bRotations = bike ? gl.GetUniformLocation(bike, "u_bone_r") : -1;
    const GLint bAmbient = bike ? gl.GetUniformLocation(bike, "u_ambient") : -1;
    const GLint bDiffuse = bike ? gl.GetUniformLocation(bike, "u_diffuse") : -1;
    const GLint bTex = bike ? gl.GetUniformLocation(bike, "u_tex") : -1;
    // A picture drawn blended by its texture's alpha (picture: a supercross track's cut-out people).
    const GLuint picture = Build(
        "attribute vec3 a_pos;\nuniform mat4 u_modelview; uniform mat4 u_projection;\nvarying vec2 v_uv;\n"
        "void main() { v_uv = vec2(a_pos.x + 0.5, a_pos.y); gl_Position = u_projection * u_modelview * vec4(a_pos, 1.0); }",
        "uniform sampler2D u_tex; varying vec2 v_uv; void main() { gl_FragColor = texture2D(u_tex, v_uv); }",
        "a_pos");
    const GLint oMv = gl.GetUniformLocation(object, "u_modelview");
    const GLint oProj = gl.GetUniformLocation(object, "u_projection");
    const GLint oLight = gl.GetUniformLocation(object, "u_light_position");
    const GLint oColor = gl.GetUniformLocation(object, "u_color");

    // Meshes: the unit patch (indices in a buffer, like the game's) and a 1 m cube, and a quad.
    GLuint arrays[18] = {};
    gl.GenVertexArrays(18, arrays);
    const auto mesh = [&](GLuint array, const float* vertices, size_t vertexBytes, int components,
                          const unsigned short* indices, size_t indexBytes, GLuint* made = nullptr) {
        GLuint local[2] = {};
        GLuint* buffers = made ? made : local;
        gl.BindVertexArray(array);
        gl.GenBuffers(2, buffers);
        gl.BindBuffer(0x8892, buffers[0]);
        gl.BufferData(0x8892, static_cast<ptrdiff_t>(vertexBytes), vertices, 0x88E4);
        gl.BindBuffer(0x8893, buffers[1]);
        gl.BufferData(0x8893, static_cast<ptrdiff_t>(indexBytes), indices, 0x88E4);
        gl.VertexAttribPointer(0, components, GL_FLOAT, GL_FALSE, 0, nullptr);
        gl.EnableVertexAttribArray(0);
    };
    const float patch[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };
    const unsigned short patchIndices[6] = { 0, 1, 2, 2, 1, 3 };
    mesh(arrays[0], patch, sizeof patch, 2, patchIndices, sizeof patchIndices);
    const float cube[24] = { -0.5f, 0, -0.5f,  0.5f, 0, -0.5f,  -0.5f, 1, -0.5f,  0.5f, 1, -0.5f,
                             -0.5f, 0, 0.5f,   0.5f, 0, 0.5f,   -0.5f, 1, 0.5f,   0.5f, 1, 0.5f };
    const unsigned short cubeIndices[36] = { 0, 2, 1, 1, 2, 3,  4, 5, 6, 5, 7, 6,  0, 4, 2, 4, 6, 2,
                                             1, 3, 5, 5, 3, 7,  2, 6, 3, 3, 6, 7,  0, 1, 4, 4, 1, 5 };
    GLuint cubeBuffers[2] = {};
    mesh(arrays[1], cube, sizeof cube, 3, cubeIndices, sizeof cubeIndices, cubeBuffers);
    // (treebatch: the cube and another 400 units off - behind the camera - in one draw, as a track's trees.)
    float batch[48];
    unsigned short batchIndices[72];
    for (int i = 0; i < 24; ++i) {
        batch[i] = cube[i];
        batch[24 + i] = cube[i] + (i % 3 == 1 ? 0.0f : 283.0f);
    }
    for (int i = 0; i < 36; ++i) {
        batchIndices[i] = cubeIndices[i];
        batchIndices[36 + i] = static_cast<unsigned short>(cubeIndices[i] + 8);
    }
    if (mode == "hazesheet")  // (the second block a sheet 300 across, 60 up, 1 deep - far behind the first)
        for (int i = 0; i < 24; ++i)
            batch[24 + i] = cube[i] * (i % 3 == 0 ? 300.0f : i % 3 == 1 ? 60.0f : 1.0f) + (i % 3 == 2 ? -150.0f : 0.0f);
    GLuint batchArray = 0, batchBuffers[2] = {};
    gl.GenVertexArrays(1, &batchArray);
    mesh(batchArray, batch, sizeof batch, 3, batchIndices, sizeof batchIndices, batchBuffers);
    // (shadowfar: 2400 cubes in one world-space buffer, out to 300 units ahead and 150 to either side.)
    constexpr int kFarBoxes = 2400;
    GLuint farArray = 0;
    if (mode == "shadowfar") {
        std::vector<float> farVertices;
        std::vector<unsigned short> farIndices;
        // (MXCAM_TEST_FOREST: a forest's canopy instead, as the sun sees one - 400 trees around the camera, each
        // 6 flat layers 7 across stacked 2 apart: the shadow map's cascades covered many deep, as at Pine Lake.)
        const bool forest = getenv("MXCAM_TEST_FOREST") != nullptr;
        for (int k = 0; k < kFarBoxes; ++k) {
            float bx = -150.0f + (k % 60) * 5.0f, bz = -5.0f - (k / 60) * 7.5f, by = 0.0f, sx = 1.0f, sy = 1.0f;
            if (forest) {
                const int tree = k / 6, layer = k % 6;
                bx = -60.0f + (tree % 20) * 6.0f;
                bz = 30.0f - (tree / 20) * 6.0f;
                by = 3.0f + layer * 2.0f;
                sx = 7.0f;
                sy = 0.2f;
            }
            for (int v = 0; v < 8; ++v) {
                farVertices.push_back(cube[v * 3] * sx + bx);
                farVertices.push_back(cube[v * 3 + 1] * sy + by);
                farVertices.push_back(cube[v * 3 + 2] * sx + bz);
            }
            for (int i = 0; i < 36; ++i)
                farIndices.push_back(static_cast<unsigned short>(cubeIndices[i] + k * 8));
        }
        gl.GenVertexArrays(1, &farArray);
        mesh(farArray, farVertices.data(), farVertices.size() * sizeof(float), 3, farIndices.data(), farIndices.size() * 2);
    }
    // crowd / crowdstream / crowdperf: 1200 people (thin upright boxes, 1.8 high) in one world-space buffer,
    // 20 to 60 units ahead, drawn one at a time without depth - all with the same state, each its own range
    // of the indices, as the game draws a track's crowd. (crowdstream, crowdperf: the buffer written afresh
    // before every 300 of them, as the game streams its crowd: the mod draws them again for their depth in
    // goes.) The mod's own depth of them must come out the same however it draws them again.
    constexpr int kCrowd = 1200;
    GLuint crowdArray = 0, crowdBuffers[2] = {};
    std::vector<float> crowdVertices;
    // (crowdtex: as crowdstream, each person with a texture of its own - one of three, in turn - as the game's
    // crowd is, and every 7th one thrown away by its colour uniform, as a faded rider is: drawn again one by
    // one, with only what changed sent again.)
    // (crowdfar: as crowdtex, its rows spread out to ~250 units off - most of it beyond 50 m in the game's
    // feet, where small see-through things aren't drawn again for their depth.)
    const bool crowdTex = mode == "crowdtex" || mode == "crowdtexperf" || mode == "crowdfar" || mode == "fewfar";
    const bool crowdScene = mode == "crowd" || mode == "crowdstream" || mode == "crowdperf" || crowdTex;
    GLuint crowdTextures[3] = {};
    if (crowdScene) {
        std::vector<unsigned short> crowdIndices;
        for (int k = 0; k < kCrowd; ++k) {
            const float bx = -24.0f + (k % 60) * 0.8f + (k / 60 % 2) * 0.4f,
                        bz = -20.0f - (k / 60) * (mode == "crowdfar" || mode == "fewfar" ? 12.0f : 2.0f);
            for (int v = 0; v < 8; ++v) {
                crowdVertices.push_back(cube[v * 3] * 0.5f + bx);
                crowdVertices.push_back(cube[v * 3 + 1] * 1.8f);
                crowdVertices.push_back(cube[v * 3 + 2] * 0.3f + bz);
            }
            for (int i = 0; i < 36; ++i)
                crowdIndices.push_back(static_cast<unsigned short>(cubeIndices[i] + (k % 2000) * 8));
        }
        if (crowdTex) {
            p_glGenTextures(3, crowdTextures);
            for (int t = 0; t < 3; ++t) {
                const unsigned char texel[4] = { static_cast<unsigned char>(80 * t), 120, 200, 255 };
                p_glBindTexture(GL_TEXTURE_2D, crowdTextures[t]);
                p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
            }
            p_glBindTexture(GL_TEXTURE_2D, 0);
        }
        gl.GenVertexArrays(1, &crowdArray);
        mesh(crowdArray, crowdVertices.data(), crowdVertices.size() * sizeof(float), 3, crowdIndices.data(), crowdIndices.size() * 2,
             crowdBuffers);
    }
    // A roof (stadium): the cube made 400 units across in its own vertices (a big model, not a
    // scaled matrix: that's how the HUD is told apart).
    float roofVertices[24];
    for (int k = 0; k < 24; ++k)
        roofVertices[k] = (k % 3 == 1) ? cube[k] : cube[k] * 400.0f;
    GLuint roofBuffers[2] = {};
    if (stadiumSwap)  // (the small box first: the roof takes its place at frame 10)
        mesh(arrays[7], cube, sizeof cube, 3, cubeIndices, sizeof cubeIndices, roofBuffers);
    else
        mesh(arrays[7], roofVertices, sizeof roofVertices, 3, cubeIndices, sizeof cubeIndices, roofBuffers);
    const float quad[12] = { -1, -1, 0, 1, -1, 0, -1, 1, 0, 1, 1, 0 };
    mesh(arrays[2], quad, sizeof quad, 3, patchIndices, sizeof patchIndices);
    // A decal: a flat 1.2 m square lying 2 cm over the ground (decal mode).
    const float decalQuad[12] = { -0.6f, 0.02f, -0.6f,  0.6f, 0.02f, -0.6f,  -0.6f, 0.02f, 0.6f,  0.6f, 0.02f, 0.6f };
    GLuint decalBuffers[2] = {};
    mesh(arrays[9], decalQuad, sizeof decalQuad, 3, patchIndices, sizeof patchIndices, decalBuffers);
    // A wheel: a 2 m square across its axle (its own x), standing in for the rim and tire.
    const float wheelQuad[12] = { 0, -1, -1,  0, 1, -1,  0, -1, 1,  0, 1, 1 };
    mesh(arrays[3], wheelQuad, sizeof wheelQuad, 3, patchIndices, sizeof patchIndices);
    // The same square, 1.5 m off its model's origin (MX Simulator's wheel models have their origin
    // far from the axle: it circles the axle as the wheel turns).
    const float wheelQuadOff[12] = { 0, 0.5f, -1,  0, 2.5f, -1,  0, 0.5f, 1,  0, 2.5f, 1 };
    mesh(arrays[4], wheelQuadOff, sizeof wheelQuadOff, 3, patchIndices, sizeof patchIndices);
    // The same in feet (MX Simulator's unit): 3.28 times as big.
    const float ft = 3.2808f;
    const float wheelQuadFeet[12] = { 0, 0.5f * ft, -ft,  0, 2.5f * ft, -ft,  0, 0.5f * ft, ft,  0, 2.5f * ft, ft };
    mesh(arrays[5], wheelQuadFeet, sizeof wheelQuadFeet, 3, patchIndices, sizeof patchIndices);
    // A tire the size of a real one (0.33 m across its axle), in feet, its model's origin 1.5 m off the
    // axle like the others: what the bikes found by their wheels are told by (rivalroost, rivalstep).
    const float tireQuadFeet[12] = { 0, 1.17f * ft, -0.33f * ft,  0, 1.83f * ft, -0.33f * ft,  0, 1.17f * ft, 0.33f * ft,
                                     0, 1.83f * ft, 0.33f * ft };
    mesh(arrays[8], tireQuadFeet, sizeof tireQuadFeet, 3, patchIndices, sizeof patchIndices);
    // A brake disc: a small square on the wheel's axle (12 cm each way), 8 cm to its side, its model
    // like the wheel's (origin 1.5 m off the axle).
    const float discQuad[12] = { 0.08f, 1.38f, -0.12f,  0.08f, 1.62f, -0.12f,  0.08f, 1.38f, 0.12f,  0.08f, 1.62f, 0.12f };
    mesh(arrays[6], discQuad, sizeof discQuad, 3, patchIndices, sizeof patchIndices);
    // A body panel (bikedirt), in the bike model's own space (feet): standing along the bike 15 cm to its
    // side, over the back half of the wheelbase, from 5 cm under the axles to 25 cm over them.
    const float panelQuad[12] = { 0.15f * ft, 1.81f * ft, -0.1f * ft,  0.15f * ft, 1.81f * ft, -1.0f * ft,
                                  0.15f * ft, 2.11f * ft, -0.1f * ft,  0.15f * ft, 2.11f * ft, -1.0f * ft };
    mesh(arrays[10], panelQuad, sizeof panelQuad, 3, patchIndices, sizeof patchIndices);
    // (bikedirt: a part of another bike, of another model - a mesh never on yours: a square 30 cm each
    // way, standing along the bike, its middle at its model's origin.)
    const float otherQuad[12] = { 0, -0.15f * ft, 0.15f * ft,  0, -0.15f * ft, -0.15f * ft,
                                  0, 0.15f * ft, 0.15f * ft,   0, 0.15f * ft, -0.15f * ft };
    mesh(arrays[11], otherQuad, sizeof otherQuad, 3, patchIndices, sizeof patchIndices);
    // (bikedirt: your bike's frame - a mesh of its own, drawn once: on a real bike the frame and the
    // engine are; what your bike is followed by while it isn't found. Behind your panel, on the far side.)
    const float frameQuad[12] = { -0.2f * ft, 1.86f * ft, -1.1f * ft,  -0.2f * ft, 1.86f * ft, -1.7f * ft,
                                  -0.2f * ft, 2.06f * ft, -1.1f * ft,  -0.2f * ft, 2.06f * ft, -1.7f * ft };
    mesh(arrays[12], frameQuad, sizeof frameQuad, 3, patchIndices, sizeof patchIndices);
    // (bikedirt: a start gate's grate under your bike - flat, at the ground, 1 m across, 2 m along - riding
    // along with it, the worst case: it never moves against your bike. Never dirt on it.)
    const float grateQuad[12] = { -0.5f * ft, 1.55f * ft, 0.2f * ft,   0.5f * ft, 1.55f * ft, 0.2f * ft,
                                  -0.5f * ft, 1.55f * ft, -2.2f * ft,  0.5f * ft, 1.55f * ft, -2.2f * ft };
    const unsigned short grateIndices[12] = { 0, 1, 2, 2, 1, 3,  0, 2, 1, 2, 3, 1 };  // (both faces: 12, its own count, for the log)
    mesh(arrays[13], grateQuad, sizeof grateQuad, 3, grateIndices, sizeof grateIndices);
    // (riderdirt: a panel of a rider's gear, in the rider's rest pose: the outer side of its right leg, from
    // its feet to its waist - yours ahead of the rider's middle, the other rider's behind its middle, so
    // the two don't overlap on screen.)
    const float gearQuad[12] = { 0.2f, 0.1f, -0.6f,  0.2f, 0.1f, -0.1f,  0.2f, 1.05f, -0.6f,  0.2f, 1.05f, -0.1f };
    mesh(arrays[14], gearQuad, sizeof gearQuad, 3, patchIndices, sizeof patchIndices);
    const float gearQuadBack[12] = { 0.2f, 0.1f, 0.35f,  0.2f, 0.1f, 0.85f,  0.2f, 1.05f, 0.35f,  0.2f, 1.05f, 0.85f };
    mesh(arrays[15], gearQuadBack, sizeof gearQuadBack, 3, patchIndices, sizeof patchIndices);
    // (riderdirt: a helmet - a rigid draw of its own, 30 cm across, facing the camera, its middle at its
    // model's origin: yours drawn both sides (12 indices, to tell them apart in the log), the other rider's
    // one side.)
    const float helmetQuad[12] = { -0.15f * ft, -0.15f * ft, 0,  0.15f * ft, -0.15f * ft, 0,  -0.15f * ft, 0.15f * ft, 0,
                                   0.15f * ft, 0.15f * ft, 0 };
    mesh(arrays[16], helmetQuad, sizeof helmetQuad, 3, grateIndices, sizeof grateIndices);
    GLuint helmetBuffers[2] = {};
    mesh(arrays[17], helmetQuad, sizeof helmetQuad, 3, patchIndices, sizeof patchIndices, helmetBuffers);
    gl.BindVertexArray(0);

    // A texture the game would filter smoothly (for texture filtering), bound on unit 2 as
    // "game state" that the effects must leave alone.
    GLuint gameTexture = 0;
    p_glGenTextures(1, &gameTexture);
    p_glBindTexture(GL_TEXTURE_2D, gameTexture);
    const unsigned char texel[4] = { 255, 255, 255, 255 };
    p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
    // (hidehud: the game's pit board and speedometer dial pictures - their alpha as the game's own, 16 x 16
    // cells - for the HUD draws: the pit board hidden, the dial not.)
    GLuint pitTex = 0, tachTex = 0;
    {
        static const unsigned char kPit[256] = {
            0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
            0,0,0,4,77,96,96,96,96,96,96,96,96,96,54,0, 63,98,162,211,220,235,255,255,255,255,255,255,255,203,169,109,
            255,255,255,255,235,230,255,255,255,255,255,255,255,141,31,233, 155,144,203,216,127,255,255,255,255,255,255,255,255,210,0,218,
            0,0,64,184,156,255,255,255,255,255,255,255,255,255,117,226, 0,0,64,255,255,255,255,255,255,255,255,255,255,255,255,255,
            0,0,64,255,255,255,255,255,255,255,255,255,255,255,255,255, 0,0,64,255,255,255,255,255,255,255,255,255,255,255,255,254,
            0,0,24,250,255,255,255,255,255,255,255,255,255,255,255,201, 0,0,0,90,234,255,255,255,255,255,255,255,255,255,210,42,
            0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 };
        static const unsigned char kTach[256] = {
            0,0,0,0,15,97,62,96,96,60,100,15,0,0,0,0, 0,0,0,111,50,45,21,30,37,19,46,52,114,0,0,0,
            0,7,57,36,69,0,0,28,34,0,30,59,39,58,9,0, 0,48,124,0,60,0,0,0,0,0,37,60,9,121,49,0,
            28,44,0,0,0,0,0,0,0,0,0,0,0,0,47,31, 54,91,92,0,0,0,0,0,0,0,0,0,12,73,112,54,
            49,0,8,0,0,0,0,0,0,0,0,0,10,30,10,53, 161,14,0,0,0,0,0,0,0,0,0,0,0,0,7,162,
            35,10,18,0,0,0,0,0,0,0,0,0,0,22,20,32, 162,48,34,0,0,0,0,0,0,0,0,0,0,70,76,167,
            33,0,0,0,0,0,0,0,0,0,0,0,0,0,0,34, 16,173,0,0,0,0,0,0,0,0,0,0,0,0,169,20,
            0,38,20,1,0,0,0,0,0,0,0,0,0,22,39,0, 0,0,142,27,0,0,0,0,0,0,0,0,20,152,0,0,
            0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 };
        std::vector<unsigned char> picture(256 * 256 * 4, 255);
        const bool customPit = mode == "hudcustom";
        for (int t = 0; t < 2; ++t) {
            if (t == 0 && customPit) {  // (the custom pit board, as the game would load it: 512 x 512)
                std::vector<unsigned char> custom(512 * 512 * 4, 255);
                for (int y = 0; y < 512; ++y)
                    for (int x = 0; x < 512; ++x)
                        custom[(static_cast<size_t>(y) * 512 + x) * 4 + 3] = CustomPitAlpha(x, y, 512);
                p_glGenTextures(1, &pitTex);
                p_glBindTexture(GL_TEXTURE_2D, pitTex);
                p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 512, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, custom.data());
                p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                continue;
            }
            const unsigned char* cells = t == 0 ? kPit : kTach;
            for (int y = 0; y < 256; ++y)
                for (int x = 0; x < 256; ++x)
                    picture[(static_cast<size_t>(y) * 256 + x) * 4 + 3] = cells[(y / 16) * 16 + x / 16];
            GLuint& tex = t == 0 ? pitTex : tachTex;
            p_glGenTextures(1, &tex);
            p_glBindTexture(GL_TEXTURE_2D, tex);
            p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, picture.data());
            p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        }
        p_glBindTexture(GL_TEXTURE_2D, gameTexture);
    }
    // The tire's dark rubber and the disc's steel (as the bike shader samples them).
    GLuint rubberTex = 0, steelTex = 0;
    for (GLuint* tex : { &rubberTex, &steelTex }) {
        p_glGenTextures(1, tex);
        p_glBindTexture(GL_TEXTURE_2D, *tex);
        const unsigned char rubber[4] = { 77, 77, 77, 255 }, steel[4] = { 200, 200, 206, 255 };
        p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex == &rubberTex ? rubber : steel);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }

    // 60 degrees vertical field of view, near 0.1, far 1000.
    const float n = 0.1f, f = 1000.0f, cot = 1.0f / std::tan(30.0f * 3.14159265f / 180.0f);
    const float projection[16] = { cot * H / W, 0, 0, 0, 0, cot, 0, 0, 0, 0, (f + n) / (n - f), -1, 0, 0, 2 * f * n / (n - f), 0 };
    float view[16];
    if (mode == "backshadow")  // looking down at the bike from above, to see its shadow
        MakeView(0, 26.0f, 0, 58.0f, 0.0f, view);
    else  // (MXCAM_TEST_CAM_X moves it sideways: the ground's patterns must stay where the world has them)
        // (MXCAM_TEST_CAM_Y / MXCAM_TEST_CAM_PITCH: higher and looking further down, over a wide stretch
        // of ground: to see whether its detail repeats.)
        MakeView(getenv("MXCAM_TEST_CAM_X") ? static_cast<float>(atof(getenv("MXCAM_TEST_CAM_X"))) : 0.0f,
                 getenv("MXCAM_TEST_CAM_Y") ? static_cast<float>(atof(getenv("MXCAM_TEST_CAM_Y"))) : 1.6f,
                 getenv("MXCAM_TEST_CAM_Z") ? static_cast<float>(atof(getenv("MXCAM_TEST_CAM_Z"))) : 0.0f,
                 getenv("MXCAM_TEST_CAM_PITCH") ? static_cast<float>(atof(getenv("MXCAM_TEST_CAM_PITCH")))
                 : mode == "treefog"            ? 2.0f
                                                : 12.0f,
                 0.0f, view);
    // What the game sends (eye space, toward the sun). For the shadow check: from the right, so
    // the box's shadow falls on the ground to its left.
    // For the shadow map check: low, from behind, so a tower behind the camera (never on screen)
    // throws its shadow forward onto the visible ground.
    // bodyshadow: as headshadow, with a torso piece of your rider
    // drawn for the first 15 frames only (in first person the game leaves it out): cast after that
    // along with the piece the game still draws.
    const bool bodyShadow = mode == "bodyshadow";
    const bool headShadow = mode == "headshadow" || bodyShadow;
    const bool farTower = mode == "longshadow" || mode == "oldshadow" || mode == "longsharp";
    const bool passSun = mode == "shadowpass" || mode == "shadowride";
    const float sunEye[3] = { passSun ? 0.0f : mode == "shadows" ? 0.8f : mode == "backshadow" ? 0.25f : (mode == "offscreen" || stadium || hillTree || decal) || farTower ? 0.0f : headShadow ? -0.5f : 0.3f,
                              passSun ? 0.75f : mode == "shadows" ? 0.6f : mode == "backshadow" ? 0.95f : (mode == "offscreen" || stadium || hillTree || decal) || farTower ? 0.15f : headShadow ? 0.17f : 0.8f,
                              passSun ? -0.66f : mode == "shadows" ? 0.0f : (mode == "offscreen" || stadium || hillTree || decal) || farTower ? 0.99f : headShadow ? 0.83f : 0.5f };
    const float hud[16] = { 0.05f, 0, 0, 0, 0, 0.05f, 0, 0, 0, 0, 0.05f, 0, 0, 0.3f, -1, 1 };  // scaled: the HUD
    const float flare[16] = { 0.05f, 0, 0, 0, 0, 0.05f, 0, 0, 0, 0, 0.05f, 0, -0.3f, 0.3f, -1, 1 };  // the game's lens flare
    // (hidehud: the game's speedometer dial, left of the flare - not hidden with only the pit board hidden.)
    const float tachMv[16] = { 0.05f, 0, 0, 0, 0, 0.05f, 0, 0, 0, 0, 0.05f, 0, -0.5f, 0.3f, -1, 1 };
    const int tachX = static_cast<int>((1.0f - projection[0] * 0.5f) * 0.5f * W);
    const int flareX = static_cast<int>((1.0f - projection[0] * 0.3f) * 0.5f * W);

    std::vector<unsigned char> rgb(static_cast<size_t>(W) * H * 3);
    std::vector<unsigned char> rgbOverlay(static_cast<size_t>(W) * H * 3);  // (MXCAM_TEST_OVERLAY_SHOT)
    bool haveOverlay = false;
    std::vector<unsigned char> rgbBefore(static_cast<size_t>(W) * H * 3);  // tires: the frame before, for flicker
    std::vector<unsigned char> rgbEach(static_cast<size_t>(W) * H * 3);    // tires: every frame, for the mud's coverage
    double tireCover[16] = {};                                                // tires: muddy share of the rear tire, frames 3-11
    GLint programAfter = 0, activeAfter = 0, unit2After = 0, drawFbAfter = -1, viewportAfter[4] = {};
    bool depthAfter = true, blendAfter = false, cullAfter = true;
    GLenum errorAfter = GL_NO_ERROR;
    // A skinned draw: n bones (centres, positions, rotations) drawn with modelview.
    // Ready to draw with the bike shader: no bones, lit flat (its colour is its texture's), texture on unit 0.
    const auto UseBike = [&](GLuint tex) {
        gl.UseProgram(bike);
        gl.UniformMatrix4fv(bProj, 1, GL_FALSE, projection);
        gl.Uniform1i(bCount, 0);
        const float ambient[4] = { 1, 1, 1, 1 };
        p_wglGetProcAddress ? (void)0 : (void)0;
        using PFN_Uniform4fv = void(APIENTRY*)(GLint, GLsizei, const GLfloat*);
        static const auto uniform4 = reinterpret_cast<PFN_Uniform4fv>(p_wglGetProcAddress("glUniform4fv"));
        if (uniform4)
            uniform4(bAmbient, 1, ambient);
        const float none[3] = { 0, 0, 0 };
        gl.Uniform3fv(bDiffuse, 1, none);
        gl.Uniform1i(bTex, 0);
        gl.ActiveTexture(0x84C0);
        p_glBindTexture(GL_TEXTURE_2D, tex);
    };
    int lastBones = -1;
    float lastBone0[3] = {};
    const auto Skinned = [&](const float* modelview, int n, const float* centres, const float* positions,
                             const float* rotations, int indexCount = 6) {
        lastBones = n;
        if (n > 0)
            std::copy(positions, positions + 3, lastBone0);
        gl.UseProgram(rider);
        gl.UniformMatrix4fv(rProj, 1, GL_FALSE, projection);
        gl.UniformMatrix4fv(rMv, 1, GL_FALSE, modelview);
        gl.Uniform1i(rCount, n);
        gl.Uniform3fv(rCentres, n, centres);
        gl.Uniform3fv(rBones, n, positions);
        gl.UniformMatrix3fv(rRotations, n, GL_FALSE, rotations);
        gl.BindVertexArray(arrays[2]);
        p_glDrawElements(GL_TRIANGLES, indexCount, GL_UNSIGNED_SHORT, nullptr);
    };
    // A rider with 10 bones (torso and hips on the midline, arms and legs out to the sides),
    // facing along rotation's -Z, the middle of its bones at (x, y, z). Drawn with the bare view:
    // its bones are world positions.
    const auto Rider = [&](const float rotation[9], float x, float y, float z, float scale = 1.0f, bool torsoPiece = false) {
        const float centres[30] = { 0, 1.3f, 0,  0, 0.95f, 0,  0.25f, 1.2f, -0.1f,  -0.25f, 1.2f, -0.1f,
                                    0.3f, 1.0f, -0.35f,  -0.3f, 1.0f, -0.35f,  0.15f, 0.8f, -0.25f,  -0.15f, 0.8f, -0.25f,
                                    0.18f, 0.45f, -0.3f,  -0.18f, 0.45f, -0.3f };
        float mean[3] = {};
        for (int b = 0; b < 10; ++b)
            for (int k = 0; k < 3; ++k)
                mean[k] += centres[b * 3 + k] / 10.0f;
        float positions[30], rotations[90];
        for (int b = 0; b < 10; ++b) {
            const float c[3] = { (centres[b * 3] - mean[0]) * scale, (centres[b * 3 + 1] - mean[1]) * scale,
                                 (centres[b * 3 + 2] - mean[2]) * scale };
            for (int k = 0; k < 3; ++k)  // rotation (column-major) * c + the middle
                positions[b * 3 + k] = rotation[k] * c[0] + rotation[3 + k] * c[1] + rotation[6 + k] * c[2] +
                                       (k == 0 ? x : k == 1 ? y : z);
            for (int k = 0; k < 9; ++k)
                rotations[b * 9 + k] = rotation[k];
        }
        Skinned(view, 10, centres, positions, rotations);
        // torsoPiece: a second piece of the rider (its torso), with bones of its own in its own order
        // (an arm, the torso, the other arm), drawn with a draw call of its own.
        if (torsoPiece) {
            const int pick[3] = { 2, 0, 3 };
            float c3[9], p3[9], r3[27];
            for (int i = 0; i < 3; ++i) {
                for (int k = 0; k < 3; ++k) {
                    c3[i * 3 + k] = centres[pick[i] * 3 + k];
                    p3[i * 3 + k] = positions[pick[i] * 3 + k];
                }
                for (int k = 0; k < 9; ++k)
                    r3[i * 9 + k] = rotations[pick[i] * 9 + k];
            }
            Skinned(view, 3, c3, p3, r3, 3);
        }
    };

    const bool riderDirtTest = mode == "riderdirt";
    // (riderdirt: a piece of a rider's gear, drawn by the bike shader as the game's riders are, with the
    // rider's own skeleton: the same rider as Rider(rotation, x, y, z, scale) - its model the rest pose
    // turned, scaled and put where Rider puts it, its bones at rest in it.)
    const auto Gear = [&](const float rotation[9], float x, float y, float z, float scale, GLuint array) {
        const float centres[30] = { 0, 1.3f, 0,  0, 0.95f, 0,  0.25f, 1.2f, -0.1f,  -0.25f, 1.2f, -0.1f,
                                    0.3f, 1.0f, -0.35f,  -0.3f, 1.0f, -0.35f,  0.15f, 0.8f, -0.25f,  -0.15f, 0.8f, -0.25f,
                                    0.18f, 0.45f, -0.3f,  -0.18f, 0.45f, -0.3f };
        float mean[3] = {};
        for (int b = 0; b < 10; ++b)
            for (int k = 0; k < 3; ++k)
                mean[k] += centres[b * 3 + k] / 10.0f;
        float positions[30], rotations[90];
        for (int b = 0; b < 10; ++b) {  // (as Rider: its bones in the world, the view bare)
            const float c[3] = { (centres[b * 3] - mean[0]) * scale, (centres[b * 3 + 1] - mean[1]) * scale,
                                 (centres[b * 3 + 2] - mean[2]) * scale };
            for (int k = 0; k < 3; ++k)
                positions[b * 3 + k] = rotation[k] * c[0] + rotation[3 + k] * c[1] + rotation[6 + k] * c[2] +
                                       (k == 0 ? x : k == 1 ? y : z);
            for (int k = 0; k < 9; ++k)
                rotations[b * 9 + k] = rotation[k];
        }
        UseBike(steelTex);
        gl.UniformMatrix4fv(bMv, 1, GL_FALSE, view);
        gl.Uniform1f(bRestScale, scale);
        gl.Uniform1i(bCount, 10);
        gl.Uniform3fv(bCentres, 10, centres);
        gl.Uniform3fv(bBones, 10, positions);
        gl.UniformMatrix3fv(bRotations, 10, GL_FALSE, rotations);
        gl.BindVertexArray(array);
        p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
        gl.Uniform1i(bCount, 0);
    };

    // (riderdirt: a rider's helmet, drawn by the bike shader with no bones, at the head of the rider Rider
    // puts at (x, y, z) facing world +X: 60% of the way from its hips to its shoulders on over them.)
    const auto Helmet = [&](float x, float y, float z, float scale, GLuint array, int indices) {
        const float model[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  x - 0.19f * scale, y + 0.525f * scale, z, 1 };
        float mv[16];
        Mul(view, model, mv);
        UseBike(steelTex);
        gl.UniformMatrix4fv(bMv, 1, GL_FALSE, mv);
        gl.BindVertexArray(array);
        p_glDrawElements(GL_TRIANGLES, indices, GL_UNSIGNED_SHORT, nullptr);
    };

    const bool snowTiming = mode == "snowperf" || mode == "snowperf0" ||  // timing: snow at 100% / off,
                            mode == "dirtperf" || mode == "ultraperf" ||  // the dirt detail, without and with Ultra,
                            mode == "rainperf" ||                         // rain at 100%,
                            mode == "treefogperf" ||                      // and with 800 see-through draws,
                            mode == "crowdperf" || mode == "crowdtexperf"; // and a crowd of 1200 (see crowd below)
    // shadowfar: as shadowperf, plus 2400 boxes placed in world space (their vertices where they stand,
    // drawn with the bare view, as the game draws much of a track's scenery), nearly all far outside the
    // shadow distance: none of those may cost the shadow map anything.
    const bool shadowFar = mode == "shadowfar";
    // (MXCAM_TEST_TIME: any mode timed the same way - every frame finished, the mean after 40 frames.)
    const bool timing = mode == "shadowperf" || mode == "shadowperf0" || shadowFar || snowTiming || getenv("MXCAM_TEST_TIME");
    const bool hiddenWheels = mode == "tireshidden";
    // gatebox: the same bike, standing still for 3.4 s beside a box the game then stops drawing (like
    // the start gate): the box must not be taken for part of your bike.
    const bool gateBox = mode == "gatebox";
    // backshadow: the same bike standing still in the middle of the view, its rear wheel never drawn,
    // the sun from the side: the shapes standing in for the back of the bike, for a look at them.
    const bool backShadow = mode == "backshadow";
    const bool rearHidden = mode == "rearhidden" || gateBox || backShadow;
    // wheeldrift: both wheels in view, where they sit already learnt; after 1 s the rear one is drawn
    // 6 cm lower for good (a long bad moment). What's learnt must not creep after it.
    const bool wheelDrift = mode == "wheeldrift";
    // riderfar: shadows on, your rider, and another 8 m behind yours: its body (skinned) is held back
    // with its bones and cast in the batch - its shadow must be there as when cast one at a time.
    const bool riderFar = mode == "riderfar";
    const bool gamerTags = mode == "gamertags";  // riders and the game's recording of them: their names over their heads
    const float ghostAt[3] = { -3.0f, 4.8f, -24.0f };  // skyghost: the green block's middle (world)
    // rival: your bike (where its wheels sit learnt) with another bike 1 m beside it at your speed,
    // its wheels spinning too; after 1.5 s your rear wheel isn't drawn (as in first person). Your
    // tire marks must stay yours: none in the other bike's track.
    const bool rivalRoost = mode == "rivalroost";  // rival, both bikes speeding up: the other one throws roost
    // rivalstep: the other bike alone (your wheels never drawn), its place and its wheels' turn updated
    // only every 4th frame, the way another rider's come in network steps: its wheels must still be learnt.
    const bool rivalStep = mode == "rivalstep";
    const bool bikeDirtTest = mode == "bikedirt" || mode == "bikedirtall" || mode == "riderdirt";  // (all: Marks & dirt on every bike on too)  // rival, both bikes stopping mid-view: mud on your bike's body only
    const bool rival = mode == "rival" || rivalRoost || rivalStep || bikeDirtTest;
    const bool snowRoll = mode == "snowroll";
    const bool waterSpray = mode == "waterspray";
    const bool roostRun = mode == "roost" || snowRoll || waterSpray;
    // hudesc: Esc with no menu coming up (in a replay, for its controls), then flat draws new to the screen
    // staying from frame 160 on (the replay's own texts): never learnt as the menu - the HUD stays hidden.
    const bool hudEsc = mode == "hudesc";
    // hudlong: the HUD (12 draws) drawn all along; Esc opens the menu at frame 100 and it's left open 700
    // frames (past kHudRecentFrames; another page of it from 600, 7 of its 10 draws), Esc closes it at 800: the HUD under it was never the menu's - hidden
    // after (it was once learnt as a page, the menu then "open" whenever the HUD was drawn).
    const bool hudLong = mode == "hudlong";
    // hudcustom: hidehud with a custom pit board (pitboard.png in the game's folder, 512 x 512): hidden all the same
    // (from frame 40: the pictures installed are looked for on a thread at first).
    const bool hudCustom = mode == "hudcustom";
    const bool hideHud = mode == "hidehud" || hudEsc || hudLong || hudCustom;
    int frames = gamerTags ? 100000 : roostRun ? 2000 : rivalStep ? 700 : rivalRoost ? 320 : timing ? 160 : gateBox || wheelDrift || rival || riderFar ? 260 : hiddenWheels || rearHidden ? 200 : hudLong ? 900 : hideHud ? 330 : headShadow ? 40 : stadiumSwap ? 40 : 12;
    // hidehud: the game's menu over the race, a draw of its own (another texture) right of the HUD.
    // Esc opens it (frames 100-199), Esc closes it; then it's opened and closed without Esc (frames
    // 230-299: a click in it). The HUD and the menu are sampled on the frames below. At frame 315 the
    // menu's draws flash for one frame alone (flat draws matching its page by chance): never the menu.
    int hudFrames[6] = { 3, 180, 220, 290, 318, 325 };
    bool hudShownAt[6] = { false, !hudEsc, false, !hudEsc, false, false };
    if (hudCustom)
        hudFrames[0] = 40;
    if (hudLong) {
        const int f[6] = { 3, 400, 760, 880, -1, -1 };
        const bool shown[6] = { false, true, true, false, false, false };
        std::copy(f, f + 6, hudFrames);
        std::copy(shown, shown + 6, hudShownAt);
    }
    GLuint hudTextures[11] = {};  // (hudlong: the HUD's other draws)
    if (hudLong)
        p_glGenTextures(11, hudTextures);
    Pixel hudAt[6] = {}, menuAt[6] = {}, tachAt[6] = {};
    GLuint menuTextures[10] = {};  // the menu: ten draws of its own (a panel, its texts, buttons; the game's pages have 10 to 21)
    if (hideHud)
        p_glGenTextures(10, menuTextures);
    const int menuX = static_cast<int>((1.0f + projection[0] * 0.3f) * 0.5f * W);
    LARGE_INTEGER frequency, frameStart, frameEnd, runStart;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&runStart);
    double timedMs = 0;
    int timedFrames = 0;
    float lastX0 = 0.0f;  // (bikedirt: where your bike stood at the end)
    bool sawIntruder = false;  // (bikedirt: another bike's part against yours was drawn)
    // superman: how far your rider's hips are from where the game has them, frame by frame.
    struct TrickSample { float t, height, hips, hands, helmetBack, right, fingers, fingersLeft, over, stays; };
    GLuint skinned = 0, gloveArray = 0;  // (tearoff: your rider's left glove, MXCAM_TEST_GLOVE its pose)
    const bool tearOff = mode == "tearoff", panScene = mode == "panblur", trickScene = mode == "superman" || tearOff || panScene, inHead = tearOff && getenv("MXCAM_TEST_TEAR_FIRST");
    std::vector<std::pair<float, int>> skySpots;  // (tearoff: when, and how much of the sky is dirtied)
    std::vector<TrickSample> trickSamples;
    GLuint limbArrays[11] = {}, postArray = 0;  // (panblur: its posts)
    const float kUpFeet = 23.0f, kGravityFeet = 32.185f, kTakeOff = tearOff ? 1.6f : getenv("MXCAM_TEST_TRICK_FIRST") ? 3.4f : 1.2f, kAir = 2.0f * kUpFeet / kGravityFeet;
    // (MXCAM_TEST_NAC: a second jump, right after the first.)
    const bool nacScene = mode == "superman" && getenv("MXCAM_TEST_NAC");
    const float kJumps = nacScene ? 2.0f : 1.0f, kJumpEvery = kAir + 0.5f;
    const auto InAir = [&](float t) { return t - kTakeOff - (nacScene && t - kTakeOff >= kJumpEvery ? kJumpEvery : 0.0f); };
    if (trickScene) {
        frames = 100000;
        gl.GenVertexArrays(11, limbArrays);
        // (Each bone's limb at rest: a box. The tenth the helmet's, round its own middle; the eleventh the bike's.)
        const float box[11][6] = { { -2.65f, 0.72f, -0.14f, -1.45f, 1.02f, 0.16f }, { 1.45f, 0.72f, -0.14f, 2.65f, 1.02f, 0.16f },
                                   { -1.46f, 0.70f, -0.16f, -0.5f, 1.05f, 0.18f }, { 0.5f, 0.70f, -0.16f, 1.46f, 1.05f, 0.18f },
                                   { -0.45f, -3.9f, -0.3f, -0.1f, -2.2f, 0.2f }, { 0.1f, -3.9f, -0.3f, 0.45f, -2.2f, 0.2f },
                                   { -0.5f, -2.2f, -0.25f, -0.05f, -0.8f, 0.25f }, { 0.05f, -2.2f, -0.25f, 0.5f, -0.8f, 0.25f },
                                   { -0.6f, -0.9f, -0.35f, 0.6f, 1.2f, 0.35f }, { -0.4f, -0.45f, -0.55f, 0.4f, 0.45f, 0.45f },
                                   { -0.35f, -0.9f, -2.3f, 0.35f, 1.3f, 2.3f } };
        for (int b = 0; b < 11; ++b) {
            float v[24];
            for (int i = 0; i < 8; ++i)
                for (int c = 0; c < 3; ++c)
                    v[i * 3 + c] = box[b][cube[i * 3 + c] > 0.25f ? 3 + c : c];
            if (b == 0 && tearOff)  // (the hand's the glove's)
                for (int i = 0; i < 8; ++i)
                    v[i * 3] = (std::max)(v[i * 3], -2.36f);
            mesh(limbArrays[b], v, sizeof v, 3, cubeIndices, sizeof cubeIndices);
        }
        if (panScene) {
            float v[24];
            const float size[3] = { 0.35f, 4.0f, 0.8f };
            for (int i = 0; i < 24; ++i)
                v[i] = cube[i] > 0.25f ? size[i % 3] : -size[i % 3];
            gl.GenVertexArrays(1, &postArray);
            mesh(postArray, v, sizeof v, 3, cubeIndices, sizeof cubeIndices);
        }
        if (tearOff) {
            skinned = Build(kSkinVertex, bikeFragment.c_str(), "vattr_position");
            Check(skinned != 0, "tearoff: the riders' shader, with the fingers the mod puts in it, compiles and links");
            namespace hand = mxcam::fingers;
            const int shape = getenv("MXCAM_TEST_GLOVE") ? atoi(getenv("MXCAM_TEST_GLOVE")) : 0;
            std::vector<float> points(hand::kPoints * 19, 0.0f);
            for (int i = 0; i < hand::kPoints; ++i) {
                for (int c = 0; c < 3; ++c)
                    points[i * 19 + c] = hand::kShape[shape][i][c] * 1e-4f;
                points[i * 19 + 8] = points[i * 19 + 11] = 1.0f;  // (all of it the forearm's, bone 0)
            }
            for (const auto& t : kHandTriangles) {
                const float* a = &points[t[0] * 19], *b = &points[t[1] * 19], *c = &points[t[2] * 19];
                const riderpose::V n = riderpose::Cross(riderpose::V{ b[0] - a[0], b[1] - a[1], b[2] - a[2] }, riderpose::V{ c[0] - a[0], c[1] - a[1], c[2] - a[2] });
                for (const unsigned short i : t) {
                    points[i * 19 + 3] += float(n.x);
                    points[i * 19 + 4] += float(n.y);
                    points[i * 19 + 5] += float(n.z);
                }
            }
            GLuint buffers[2];
            gl.GenVertexArrays(1, &gloveArray);
            mesh(gloveArray, points.data(), points.size() * 4, 3, &kHandTriangles[0][0], sizeof kHandTriangles, buffers);
            const int sizes[6] = { 3, 3, 2, 3, 4, 4 };
            for (int i = 0, at = 0; i < 6; at += sizes[i++] * 4) {
                gl.VertexAttribPointer(static_cast<GLuint>(i), sizes[i], GL_FLOAT, GL_FALSE, 76, reinterpret_cast<const void*>(static_cast<size_t>(at)));
                gl.EnableVertexAttribArray(static_cast<GLuint>(i));
            }
        }
        gl.BindVertexArray(0);
    }
    // shadowpass: how bright the ground is in each block's shadow, frame by frame.
    const bool shadowRide = mode == "shadowride", shadowPass = mode == "shadowpass" || shadowRide;
    constexpr int kPassBlocks = 60;
    const auto PassX = [&](int k) { return shadowRide ? (k % 3 - 1) * 14.0f : (k - 6) * 10.0f; };
    const auto PassZ = [&](int k) { return shadowRide ? -40.0f - (k / 3) * 15.0f : k < 13 ? -50.0f : 3000.0f; };
    std::vector<std::array<int, kPassBlocks>> passSamples;
    if (shadowPass) {
        frames = 260;
        MakeView(0, 22.0f, 0, 24.0f, 0.0f, view);
    }
    GLuint passArray = 0;
    if (shadowPass) {  // (4 units a side, in the mesh: a scaled modelview is the HUD's)
        float big[24];
        for (int i = 0; i < 24; ++i)
            big[i] = cube[i] * 4.0f;
        gl.GenVertexArrays(1, &passArray);
        mesh(passArray, big, sizeof big, 3, cubeIndices, sizeof cubeIndices);
        gl.BindVertexArray(0);
    }
    for (int frameIndex = 0; frameIndex < frames; ++frameIndex) {
        float trickTime = 0, shotTime = 0;
        bool panAway = false;
        if (trickScene) {
            LARGE_INTEGER count;
            QueryPerformanceCounter(&count);
            trickTime = static_cast<float>(double(count.QuadPart - runStart.QuadPart) / double(frequency.QuadPart));
            if (trickTime > kTakeOff + (kJumps - 1.0f) * kJumpEvery + kAir + 0.6f + (getenv("MXCAM_TEST_TRICK_PAUSE") ? 1.0f : 0.0f))
                frames = frameIndex + 1;
            shotTime = trickTime;
            // (MXCAM_TEST_TRICK_PAUSE, with MXCAM_TEST_PAN_WATCHING: a replay paused for a second, the first trick on.)
            if (!panScene && getenv("MXCAM_TEST_TRICK_PAUSE"))
                trickTime -= (std::min)(1.0f, (std::max)(0.0f, trickTime - kTakeOff - 0.6f));
            if (panScene && getenv("MXCAM_TEST_PAN_PAUSE"))  // (everything stands from 1.9 s on, as a replay paused)
                trickTime = (std::min)(trickTime, 1.9f);
            // (MXCAM_TEST_PAN_LOOP: the same stretch over and over, wound back each time - a replay's keyframes tried out. The
            // rider passes where each go ended.)
            if (panScene && getenv("MXCAM_TEST_PAN_LOOP")) {
                static const float ends[3] = { 0.5f, 0.6f, 0.9f };
                float at = trickTime;
                for (int go = 0; go < 3 && at > ends[go] - 0.2f; ++go)
                    at -= ends[go] - 0.2f;
                trickTime = 0.025f * std::floor((0.2f + at) * 40.0f);  // (in steps, as the game's)
            }
            if (panScene && getenv("MXCAM_TEST_PAN_AWAY")) {  // (or from 1.1 s on, the rider out of sight for half a second of that)
                trickTime = (std::min)(trickTime, 1.1f);
                panAway = shotTime > 1.15f && shotTime < 1.65f;
            }
            const float yaw = 0.9f, air = InAir(trickTime);
            const float high = !tearOff && !panScene && air > 0 && air < kAir ? kUpFeet * air - 0.5f * kGravityFeet * air * air : 0.0f;
            // (MXCAM_TEST_TRICK_FIRST: the first person mod on, in your rider's head to begin with.)
            static const bool first = getenv("MXCAM_TEST_TRICK_FIRST") != nullptr;
            if (panScene) {
                // (Filmed along with them, 14 ft to the side; or from one spot, 22 ft off the line they pass on.)
                static const bool still = getenv("MXCAM_TEST_PAN_STILL") != nullptr;
                // (MXCAM_TEST_PAN_FLY: and flying past them the other way, as keyframes played.)
                const float spot = -39.0f * 2.0f + (getenv("MXCAM_TEST_PAN_FLY") ? 45.0f * (trickTime - 2.0f) : 0.0f);
                if (still)
                    MakeView(22.0f, 5.5f, spot, 4.0f, std::atan2(22.0f, -(-39.0f * trickTime - spot)) * 57.29578f, view);
                else
                    MakeView(14.0f, 5.5f, -39.0f * trickTime, 4.0f, 90.0f, view);
            } else if (getenv("MXCAM_TEST_TRICK_FREECAM")) {  // (a replay's free camera: from one spot by the jump)
                const float spot = -39.0f * (kTakeOff + 0.5f * kAir), z = -39.0f * trickTime;
                MakeView(40.0f, 9.0f, spot, -4.0f, std::atan2(40.0f, -(z - spot)) * 57.29578f, view);
            } else if (inHead || (first && trickTime < 2.2f))
                MakeView(0.0f, 6.3f, -39.0f * trickTime - 0.9f, 12.0f, 0.0f, view);
            else
                // (MXCAM_TEST_REPLAY_ANGLE, with TRICK_FIRST: the chase camera at the replay camera's angle from just after
                // the takeoff: it's no replay, and the trick goes on.)
                MakeView(0.0f - 12.0f * -std::sin(yaw), 7.5f + high, -39.0f * trickTime + 12.0f * std::cos(yaw),
                         getenv("MXCAM_TEST_REPLAY_ANGLE") && trickTime > kTakeOff + 0.2f ? 26.565f : 12.0f, yaw * 57.29578f, view);
        }
        if (roostRun) {  // the last frame 1.3 s in: your bike still in view, its roost trailing behind it
            LARGE_INTEGER count;
            QueryPerformanceCounter(&count);
            if (double(count.QuadPart - runStart.QuadPart) / double(frequency.QuadPart) > 1.3)
                frames = frameIndex + 1;
        }
        if (gamerTags) {
            LARGE_INTEGER count;
            QueryPerformanceCounter(&count);
            if (double(count.QuadPart - runStart.QuadPart) / double(frequency.QuadPart) > (getenv("MXCAM_TEST_TAGS_SECONDS") ? atof(getenv("MXCAM_TEST_TAGS_SECONDS")) : 3.0))
                frames = frameIndex + 1;
        }
        // (MXCAM_TEST_SECONDS: any mode run this long, its last frame saved as rival's is.)
        if (const char* seconds = getenv("MXCAM_TEST_SECONDS")) {
            LARGE_INTEGER count;
            QueryPerformanceCounter(&count);
            frames = double(count.QuadPart - runStart.QuadPart) / double(frequency.QuadPart) > atof(seconds) ? frameIndex + 1
                                                                                                          : (std::max)(frames, frameIndex + 2);
        }
        if (stadiumSwap && frameIndex == 10) {  // another track: the box's arrays and buffers go, the roof comes
            const GLuint before[3] = { arrays[7], roofBuffers[0], roofBuffers[1] };
            gl.DeleteVertexArrays(1, &arrays[7]);
            gl.DeleteBuffers(2, roofBuffers);
            gl.GenVertexArrays(1, &arrays[7]);
            mesh(arrays[7], roofVertices, sizeof roofVertices, 3, cubeIndices, sizeof cubeIndices, roofBuffers);
            gl.BindVertexArray(0);
            printf("    the roof made in the box's place: arrays %u -> %u, buffers %u %u -> %u %u (%s)\n", before[0], arrays[7],
                   before[1], before[2], roofBuffers[0], roofBuffers[1],
                   before[0] == arrays[7] && before[1] == roofBuffers[0] ? "the same names" : "other names");
        }
        QueryPerformanceCounter(&frameStart);
        if (timing && gpuTimed)
            queryCounter(stamps[0], 0x8E28);  // GL_TIMESTAMP
        if (tiresLate && frameIndex == 3) {  // the tire dirt turned on in the menu (read again at frame 6)
            std::string on = settings;
            on.replace(on.find("TireDirt=0"), 10, "TireDirt=0.75");
            FILE* out = nullptr;
            if (_wfopen_s(&out, ini.c_str(), L"wb") == 0 && out) {
                fputs(on.c_str(), out);
                fclose(out);
            }
        }
        if (shadowRide)
            MakeView(0, 22.0f, -0.5f * frameIndex, 24.0f, 45.0f * std::sin(frameIndex * 0.04f), view);
        if (mode == "motion")  // the head turning quickly from side to side
            MakeView(0, 1.6f, 0, 12.0f, frameIndex % 2 ? 1.0f : -1.0f, view);
        // headshadow: for a while the game's camera sits 1.5 m behind your head (a replay, another
        // view), then comes back. Your head's shadow must stay on your shoulders.
        if (headShadow)
            MakeView(0, 1.6f, frameIndex >= 5 && frameIndex < 35 ? 1.5f : 0.0f, 12.0f, 0.0f, view);
        p_glViewport(0, 0, W, H);
        p_glClearColor(0.40f, 0.60f, 0.85f, 1.0f);
        p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        p_glEnable(GL_DEPTH_TEST);
        p_glDisable(GL_BLEND);
        p_glDisable(GL_CULL_FACE);

        // Terrain: an 8 x 8 grid of 25 m patches around the camera. Its first u_modelview is the camera.
        gl.UseProgram(terrain);
        if (const char* ambient = getenv("MXCAM_TEST_AMBIENT")) {  // (set every other frame: it must hold between)
            using PFN_Uniform4fv = void(APIENTRY*)(GLint, GLsizei, const GLfloat*);
            static const auto uniform4 = reinterpret_cast<PFN_Uniform4fv>(p_wglGetProcAddress("glUniform4fv"));
            static const GLint at = gl.GetUniformLocation(terrain, "u_ambient");
            const float a = static_cast<float>(atof(ambient)), light[4] = { a, a, a, 1.0f };
            static const GLint diffuseAt = gl.GetUniformLocation(terrain, "u_diffuse"), lightAt = gl.GetUniformLocation(terrain, "u_light_position"),
                               upAt = gl.GetUniformLocation(terrain, "u_testup");
            const float upEye[3] = { view[4], view[5], view[6] }, sun[3] = { 0.61f, 0.61f, 0.61f };
            gl.Uniform3fv(lightAt, 1, upEye);  // (a sun straight up: flat ground gets all of u_diffuse)
            gl.Uniform3fv(upAt, 1, upEye);
            if (frameIndex % 2 == 0) {
                uniform4(at, 1, light);
                gl.Uniform3fv(diffuseAt, 1, sun);
            }
        }
        gl.UniformMatrix4fv(tMv, 1, GL_FALSE, view);
        gl.UniformMatrix4fv(tProj, 1, GL_FALSE, projection);
        gl.BindVertexArray(arrays[0]);
        const int cells = testTrack ? 50 : 4;
        const float cell = testTrack ? 4.0f : 25.0f;
        for (int z = -cells; z < cells; ++z) {
            for (int x = -cells; x < cells; ++x) {
                const float offset[2] = { x * cell, z * cell };
                gl.Uniform2fv(tOffset, 1, offset);
                gl.Uniform1f(tScale, cell);
                p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
            }
        }

        // First person: your rider with the camera in its head (its torso bone 0.65 m under the eye).
        // Its body isn't drawn on screen here (only its bones matter), and no helmet is drawn at all.
        if (headShadow && rider) {
            const float facing[9] = { 1, 0, 0,  0, 1, 0,  0, 0, 1 };
            Rider(facing, 0.0f, 0.565f, -0.2f, 1.0f, bodyShadow && frameIndex < 15);
        }

        // gamertags: you (no tag), three riders in sight and one behind a wall (no tag either), as the game
        // draws them; and the game's recording of them, written along as it does.
        if (gamerTags && rider) {
            constexpr float u = 3.2808f;
            constexpr double world = 2048.0;
            struct R { float x, z, speed; const char* name; const char* number; };
            static std::vector<R> all = { { 0.0f, -7.0f * u, 0.0f, "Me", "7" }, { -16.0f, -11.0f * u, 1.0f, "Alpha | Team", "111" },
                                      { -60.0f, -26.0f * u, 3.0f, "Bravo", "22" }, { -4.0f, -38.0f * u, -2.0f, "Jos\xC3\xA9", "3" },
                                      { 30.0f, -30.0f * u, 0.0f, "Hidden", "404" } };
            static const bool gate = getenv("MXCAM_TEST_TAGS_GATE") != nullptr;  // (the cost: 40 riders more, side by side)
            static char gateNames[40][32];
            if (gate && all.size() == 5)
                for (int k = 0; k < 40; ++k) {
                    snprintf(gateNames[k], sizeof gateNames[k], "Rider Number %d | Team", k);
                    all.push_back(R{ -80.0f + 4.0f * k, -45.0f * u, 0.0f, gateNames[k], "1" });
                }
            LARGE_INTEGER count;
            QueryPerformanceCounter(&count);
            const double elapsed = double(count.QuadPart - runStart.QuadPart) / double(frequency.QuadPart);
            static FILE* record = nullptr;
            static unsigned previous = 0, ticked = 0;
            if (!record) {
                char home[MAX_PATH] = "";
                GetEnvironmentVariableA("MX_HOME", home, sizeof home);
                record = _fsopen((std::string(home) + "\\demos\\default.mxdemo").c_str(), "wb", _SH_DENYNO);
                if (record) {
                    fprintf(record, "MX06 %d 61440 1 1720\nTestTrack\n", static_cast<int>(all.size()));
                    for (const R& r : all)
                        fprintf(record, "fc450(2017)|a.png|b.png|c.png|d.png\n%s\n%s\n\n", r.number, r.name);
                }
            }
            while (record && (ticked + 1) * 4 <= elapsed * 128.0 + 4) {
                const unsigned tick = ticked++ * 4, length = 44 * (tick ? static_cast<unsigned>(all.size()) : 1u), coded = length ^ previous;
                previous = length;
                fwrite(&coded, 4, 1, record);
                fwrite(&tick, 4, 1, record);
                fputc(1, record);
                for (int k = 0; k < (tick ? static_cast<int>(all.size()) : 1); ++k) {
                    unsigned char state[44] = {};
                    state[0] = static_cast<unsigned char>(k);
                    memcpy(state + 1, &tick, 4);
                    const double at[3] = { all[k].x + all[k].speed * tick / 128.0, -512.0, all[k].z };
                    for (int c = 0; c < 3; ++c) {
                        const unsigned v = static_cast<unsigned>((at[c] + world / 2) / world * 16777216.0);
                        memcpy(state + 5 + 3 * c, &v, 3);
                    }
                    fwrite(state, 44, 1, record);
                }
                fflush(record);
            }
            const float facing[9] = { 1, 0, 0,  0, 1, 0,  0, 0, 1 };
            for (const R& r : all)
                Rider(facing, r.x + r.speed * static_cast<float>(elapsed), 0.9f * u, r.z, u);
            gl.UseProgram(object);
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            const float wall[16] = { 26.0f, 0, 0, 0,  0, 26.0f, 0, 0,  0, 0, 2.0f, 0,  21.0f, 4.0f, -20.0f * u, 1 };
            float wallView[16];
            Mul(view, wall, wallView);
            gl.UniformMatrix4fv(oMv, 1, GL_FALSE, wallView);
            const float brick[3] = { 0.5f, 0.2f, 0.15f };
            gl.Uniform3fv(oColor, 1, brick);
            gl.BindVertexArray(arrays[1]);
            p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
        }

        // shadowride: the rider far off to the side all along.
        // shadowpass: a rider along the far side of a row of blocks 10 units apart, right to the end and away
        // (a unit a frame: ~18 m/s at 60 frames a second), the blocks' shadows toward the camera.
        // (MXCAM_TEST_HITCH=ms: that long a hitch every 30 frames, before the scene's drawn.)
        if (shadowPass && getenv("MXCAM_TEST_HITCH") && frameIndex % 30 == 29)
            Sleep(static_cast<DWORD>(atoi(getenv("MXCAM_TEST_HITCH"))));
        if (shadowPass && rider) {
            const float facing[9] = { 0, 0, 1,  0, 1, 0,  -1, 0, 0 };
            Rider(facing, shadowRide ? -400.0f : -130.0f + frameIndex, 2.9f, -56.0f, 3.2808f);
            gl.UseProgram(object);
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            gl.Uniform3fv(oLight, 1, sunEye);
            gl.BindVertexArray(passArray);
            for (int k = 0; k < kPassBlocks; ++k) {
                const float block[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  PassX(k), 0, PassZ(k), 1 };
                float blockView[16];
                Mul(view, block, blockView);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, blockView);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
        }

        // superman: your bike and rider off a jump at 12 m/s, 1.4 s in the air.
        if (panScene && bike) {  // (posts behind the line they ride, light and dark, and one in front of it they go behind)
            UseBike(steelTex);
            gl.BindVertexArray(postArray);
            for (int k = 0; k < 40; ++k) {
                const bool front = k == 39;
                const float post[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  front ? 5.0f : k % 2 ? -18.0f : -45.0f, 3.0f, front ? -94.5f : 30.0f - 6.0f * k, 1 };
                float postView[16];
                Mul(view, post, postView);
                gl.UniformMatrix4fv(bMv, 1, GL_FALSE, postView);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
        }
        if ((panScene || getenv("MXCAM_TEST_TRICK_FREECAM")) && rider) {  // (flaggers by the track, drawn as riders are: they stand, and are nobody to follow)
            const float facing[9] = { 1, 0, 0,  0, 1, 0,  0, 0, 1 };
            for (int k = 0; k < 12; ++k)
                Rider(facing, k % 2 ? -8.0f : -14.0f, 3.0f, -8.0f * k, 3.2808f);
        }
        if (trickScene && bike && !panAway) {
            using namespace riderpose;
            using PFN_GetUniformfv = void(APIENTRY*)(GLuint, GLint, GLfloat*);
            static const auto getUniform = reinterpret_cast<PFN_GetUniformfv>(p_wglGetProcAddress("glGetUniformfv"));
            const float air = InAir(trickTime);
            const float high = !tearOff && !panScene && air > 0 && air < kAir ? kUpFeet * air - 0.5f * kGravityFeet * air * air : 0.0f;
            const V at{ 0.0, 1.8 + high, -39.0 * trickTime };
            // (MXCAM_TEST_WHIP: both jumps whipped, the nose to the left and the back wheel out to the right.)
            static const bool whipScene = nacScene && getenv("MXCAM_TEST_WHIP");
            const double along = (std::min)(1.0, (std::max)(0.0, double(air) / kAir)), whip = whipScene ? std::sin(3.14159265 * along) : 0.0;
            const M bikeTurn = Turn({ 0, 1, 0 }, 35.0 * whip * whip) * Turn({ 0, 0, 1 }, 35.0 * std::sin(3.14159265 * (std::min)(1.0, 1.3 * along)) * (whipScene ? 1.0 : 0.0));
            const Pose ride = Moved(Riding(42, { 0, 2.35, 1.15 }), bikeTurn, at);
            UseBike(steelTex);
            float model[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, float(at.y), float(at.z), 1 }, mv[16];
            Mul(view, model, mv);
            gl.UniformMatrix4fv(bMv, 1, GL_FALSE, mv);
            gl.BindVertexArray(limbArrays[10]);
            p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            TrickSample s{ trickTime, high, 0, 0, 0, 0, 0, 0, 0, 0 };
            float bootX[2] = {}, bootOff[2] = {};
            for (int b = 0; b < 9; ++b) {  // (a piece a bone, with all the bones in an order of its own, that one first)
                float c[27], p[27], r[81];
                for (int i = 0; i < 9; ++i) {
                    const int from = (i + b) % 9;
                    std::copy(kCentre + from * 3, kCentre + from * 3 + 3, c + i * 3);
                    std::copy(ride.p + from * 3, ride.p + from * 3 + 3, p + i * 3);
                    std::copy(ride.r + from * 9, ride.r + from * 9 + 9, r + i * 9);
                }
                // (MXCAM_TEST_BAD_BONES: one frame before the jump with a bone that isn't a number, as the game
                // now and then sends: your speed must not be lost for good - the trick was, till a restart.)
                static const bool badBones = getenv("MXCAM_TEST_BAD_BONES") != nullptr;
                static int badFrame = -1;
                if (badBones && badFrame < 0 && trickTime > 0.7f * kTakeOff)
                    badFrame = frameIndex;
                if (badFrame == frameIndex)
                    for (int i = 0; i < 9; ++i)
                        if ((i + b) % 9 == 1)
                            p[i * 3 + 1] = std::nanf("");
                UseBike(b == 8 ? rubberTex : steelTex);
                gl.UniformMatrix4fv(bMv, 1, GL_FALSE, view);
                gl.Uniform1f(bRestScale, 1.0f);
                gl.Uniform1i(bCount, 9);
                gl.Uniform3fv(bCentres, 9, c);
                gl.Uniform3fv(bBones, 9, p);
                gl.UniformMatrix3fv(bRotations, 9, GL_FALSE, r);
                gl.BindVertexArray(limbArrays[b]);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
                float t[3] = {}, m[9] = {};
                getUniform(bike, bBones, t);  // (what the driver drew it with)
                getUniform(bike, bRotations, m);
                const auto Apart = [&](V rest) {  // (a point of it, against where the game has it)
                    const V d = rest - C(b), was = Carry(ride, b, rest);
                    return Len(V{ m[0] * d.x + m[3] * d.y + m[6] * d.z + t[0], m[1] * d.x + m[4] * d.y + m[7] * d.z + t[1],
                                  m[2] * d.x + m[5] * d.y + m[8] * d.z + t[2] } - was);
                };
                if (b == 8)
                    s.hips = static_cast<float>(Apart(C(8)));
                if (b < 2)
                    s.hands = (std::max)(s.hands, static_cast<float>(Apart(C(b) + V{ b ? 1.18 : -1.18, 0, 0 })));
                if (b == 4 || b == 5) {  // (a boot: where it is across the bike)
                    const V d = V{ 0, -1.65, 0 };
                    bootX[b - 4] = static_cast<float>(Dot(V{ m[0] * d.x + m[3] * d.y + m[6] * d.z + t[0], m[1] * d.x + m[4] * d.y + m[7] * d.z + t[1],
                                                             m[2] * d.x + m[5] * d.y + m[8] * d.z + t[2] } - at, bikeTurn.x));
                    bootOff[b - 4] = static_cast<float>(Apart(C(b) + d));
                    if (b == 5) {
                        s.over = bootOff[0] > bootOff[1] ? bootX[0] : bootX[1];
                        s.stays = (std::min)(bootOff[0], bootOff[1]);
                    }
                }
                if (b == 1)
                    s.right = static_cast<float>(Apart(C(b) + V{ 1.18, 0, 0 }));
                gl.Uniform1i(bCount, 0);
            }
            if (skinned) {  // (your rider's left glove, lit from the side)
                static const GLint mvAt = gl.GetUniformLocation(skinned, "u_modelview"), projAt = gl.GetUniformLocation(skinned, "u_projection"),
                                   countAt = gl.GetUniformLocation(skinned, "u_nbones"), centresAt = gl.GetUniformLocation(skinned, "u_bone_c"),
                                   bonesAt = gl.GetUniformLocation(skinned, "u_bone_t"), turnsAt = gl.GetUniformLocation(skinned, "u_bone_r"),
                                   lightAt = gl.GetUniformLocation(skinned, "u_light_position"), diffuseAt = gl.GetUniformLocation(skinned, "u_diffuse"),
                                   ambientAt = gl.GetUniformLocation(skinned, "u_ambient"), bentAt = gl.GetUniformLocation(skinned, "u_mx_fgr"),
                                   onAt = gl.GetUniformLocation(skinned, "u_mx_fgn");
                using PFN_Uniform4fv = void(APIENTRY*)(GLint, GLsizei, const GLfloat*);
                static const auto uniform4 = reinterpret_cast<PFN_Uniform4fv>(p_wglGetProcAddress("glUniform4fv"));
                const float ambient[4] = { 0.35f, 0.35f, 0.35f, 1 }, diffuse[3] = { 0.8f, 0.8f, 0.8f }, light[3] = { -0.5f, 0.7f, 0.5f };
                gl.UseProgram(skinned);
                gl.ActiveTexture(0x84C0);
                p_glBindTexture(GL_TEXTURE_2D, steelTex);
                gl.UniformMatrix4fv(projAt, 1, GL_FALSE, projection);
                gl.UniformMatrix4fv(mvAt, 1, GL_FALSE, view);
                gl.Uniform3fv(lightAt, 1, light);
                gl.Uniform3fv(diffuseAt, 1, diffuse);
                uniform4(ambientAt, 1, ambient);
                gl.Uniform1i(countAt, 9);
                gl.Uniform3fv(centresAt, 9, kCentre);
                gl.Uniform3fv(bonesAt, 9, ride.p);
                gl.UniformMatrix3fv(turnsAt, 9, GL_FALSE, ride.r);
                gl.BindVertexArray(gloveArray);
                p_glDrawElements(GL_TRIANGLES, sizeof kHandTriangles / 2, GL_UNSIGNED_SHORT, nullptr);
                float bent[3] = {};
                if (bentAt >= 0)
                    getUniform(skinned, bentAt, bent);  // (the index finger's, as last drawn)
                if (onAt >= 0)
                    getUniform(skinned, onAt, &s.fingersLeft);  // (and off again after it)
                s.fingers = (std::max)({ std::fabs(bent[0]), std::fabs(bent[1]), std::fabs(bent[2]) });
            }
            // The helmet: no bones, its own modelview, looking ahead over the neck. (Not drawn in first person.)
            const V head = Carry(ride, 8, V{ 0, 1.94, -0.1 });
            if (!inHead) {
            const float helmet[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  float(head.x), float(head.y), float(head.z), 1 };
            Mul(view, helmet, mv);
            UseBike(rubberTex);
            gl.UniformMatrix4fv(bMv, 1, GL_FALSE, mv);
            gl.BindVertexArray(limbArrays[9]);
            p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            float after[16] = {};
            getUniform(bike, bMv, after);  // (the game's again once it's drawn)
            for (int i = 0; i < 16; ++i)
                s.helmetBack = (std::max)(s.helmetBack, std::fabs(after[i] - mv[i]));
            }
            trickSamples.push_back(s);
        }

        // hilltilt: your rider climbing a 30 degree slope away from the camera at 8 m/s (after a level
        // half second), the game's chase camera following 2.8 m behind at its own fixed downward look - as
        // MX Simulator's does. (The ground stays the flat grid: only the way your rider goes matters.)
        if (mode == "hilltilt" && rider) {
            LARGE_INTEGER nowCount;
            QueryPerformanceCounter(&nowCount);
            const float elapsed = static_cast<float>(double(nowCount.QuadPart - runStart.QuadPart) / double(frequency.QuadPart));
            const float level = 8.0f * (std::min)(elapsed, 0.5f), up = 8.0f * (std::max)(elapsed - 0.5f, 0.0f);
            const float along = level + up * 0.866f, high = up * 0.5f;
            MakeView(0, 1.6f + high, -along, 12.0f, 0.0f, view);
            const float facing[9] = { 1, 0, 0,  0, 1, 0,  0, 0, 1 };
            Rider(facing, 0.0f, 0.9f + high, -2.8f - along);
            // (A red block on the rider, to see where it is in the picture: the tilt pivots round it.)
            gl.UseProgram(object);
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            const float block[16] = { 0.4f, 0, 0, 0,  0, 0.4f, 0, 0,  0, 0, 0.4f, 0,  0.0f, 0.9f + high, -2.8f - along, 1 };
            float blockView[16];
            Mul(view, block, blockView);
            gl.UniformMatrix4fv(oMv, 1, GL_FALSE, blockView);
            const float red[3] = { 1.0f, 0.0f, 0.0f };
            gl.Uniform3fv(oColor, 1, red);
            gl.BindVertexArray(arrays[1]);
            p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
        }

        // Third person: your rider a few metres ahead of the camera, riding away from it.
        if (mode == "thirdperson" && rider) {
            // Like a respawn at the start gate: it drops onto the gate, then sits still. The drop
            // mustn't aim the light at the ground. It faces 30 degrees right, like its bike.
            const float drop = frameIndex < 6 ? (6 - frameIndex) * 0.3f : 0.0f;
            const float turned[9] = { 0.866f, 0, 0.5f,  0, 1, 0,  -0.5f, 0, 0.866f };
            Rider(turned, 0.0f, 0.9f + drop, -2.8f);
        }

        // Third person: your bike under the rider, turned 30 degrees to the right of the camera
        // (its origin sits below the ground, like MX Simulator's bikes, so it isn't seen).
        if (mode == "thirdperson") {
            gl.UseProgram(object);
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            const float bikeModel[16] = { 0.866f, 0, 0.5f, 0,  0, 1, 0, 0,  -0.5f, 0, 0.866f, 0,  -0.425f, -1.5f, -2.064f, 1 };
            float bikeView[16];
            Mul(view, bikeModel, bikeView);
            gl.UniformMatrix4fv(oMv, 1, GL_FALSE, bikeView);
            gl.BindVertexArray(arrays[1]);
            p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
        }

        // Tires: your bike crossing the view from left to right, 4.5 m ahead, on spinning wheels,
        // with your rider on it. The bike model faces its own -Z (here: world +X), its origin
        // sits below the ground and its wheels are models of their own, like MX Simulator's.
        if ((mode == "tires" || tiresLate || mode == "tiresfeet" || mode == "tiresair" || hiddenWheels || rearHidden || wheelDrift || rival ||
             roostRun) && rider) {
            const float u = mode == "tiresfeet" || rearHidden || wheelDrift || rival || roostRun ? 3.2808f : 1.0f;  // game units per metre
            const float lift = mode == "tiresair" ? 1.2f : 0.0f;    // in the air: no ruts
            // tireshidden: on the clock at 5 m/s; after 1.4 s the wheels aren't drawn any more (the
            // frame and your rider still are).
            LARGE_INTEGER nowCount;
            QueryPerformanceCounter(&nowCount);
            const float elapsed = static_cast<float>(double(nowCount.QuadPart - runStart.QuadPart) / double(frequency.QuadPart));
            const bool wheelsDrawn = !hiddenWheels || elapsed < 1.4f;
            const float travelled = roostRun ? 0.6f * elapsed + 3.0f * elapsed * elapsed : hiddenWheels ? 5.0f * elapsed : gateBox ? 0.0f : backShadow ? 4.5f : rivalRoost ? 1.0f * elapsed + 1.2f * elapsed * elapsed : bikeDirtTest ? (elapsed < 1.7333f ? 6.0f * elapsed - 5.2f : 5.2f) : rearHidden || wheelDrift || rival ? 3.0f * elapsed : frameIndex * 0.45f;
            // First, like a real track: lots of other skinned objects drawn further away (more than
            // the mod used to keep track of in a frame).
            for (int k = 0; k < 100; ++k) {
                const float place[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  -15.0f + k * 0.3f, 0, -30.0f * u, 1 };
                float placed[16];
                Mul(view, place, placed);
                const float none[9] = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
                Skinned(placed, 0, none, none, none);
            }
            const float x0 = ((roostRun ? -6.5f : -5.5f) + travelled) * u;
            lastX0 = x0;
            const float facingX[9] = { 0, 0, 1,  0, 1, 0,  -1, 0, 0 };  // its -Z along world +X
            // rearhidden: your rider moves about on the bike (as riding), and wears a helmet: a rigid
            // draw of the rider's program on its torso bone, drawn for the first 1.4 s only (in first
            // person the game doesn't draw it).
            const float bob = rearHidden ? 0.15f * u * std::sin(elapsed * 9.0f) : 0.0f;
            // (MXCAM_TEST_HIPS_OFF: hung 37 cm off the side while the wheels are found, then back on the bike: the
            // trail must come back under it - it ran beside the bike for good.)
            static const bool hipsOff = getenv("MXCAM_TEST_HIPS_OFF") != nullptr;
            Rider(facingX, x0 + 0.85f * u, 0.9f * u + lift + bob, (hipsOff && elapsed < 0.9f ? -4.13f : -4.5f) * u, u, rearHidden && elapsed < 1.4f);
            if (riderDirtTest) {  // (your helmet - drawn before your rider, as the game may - and your rider's leg)
                Helmet(x0 + 0.85f * u, 0.9f * u + lift + bob, -4.5f * u, u, arrays[16], 12);
                Gear(facingX, x0 + 0.85f * u, 0.9f * u + lift + bob, -4.5f * u, u, arrays[14]);
            }
            if (riderFar)  // (another rider, 8 m further from the camera, standing still)
                Rider(facingX, 1.0f * u, 0.9f * u, -12.5f * u, u);
            if (gateBox && elapsed < 3.4f) {  // the box: 0.6 m beside the bike, standing on the ground
                const float boxModel[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  x0, 0.0f, -4.5f * u + 0.6f * u, 1 };
                float boxView[16];
                Mul(view, boxModel, boxView);
                gl.UseProgram(rider);
                gl.Uniform1f(rSolid, 1.0f);
                gl.UniformMatrix4fv(rProj, 1, GL_FALSE, projection);
                gl.UniformMatrix4fv(rMv, 1, GL_FALSE, boxView);
                gl.Uniform1i(rCount, 0);
                gl.BindVertexArray(arrays[1]);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            if (rearHidden && !gateBox && !backShadow && elapsed < 1.4f) {
                // Someone alongside at your speed (off the start gate): a box riding next to your bike,
                // drawn by the riders' program. It must never be taken for part of your bike.
                const float alongside[16] = { 0, 0, 1, 0,  0, 1, 0, 0,  -1, 0, 0, 0,  x0 + 0.3f * u, 0.3f * u, -4.5f * u + 0.55f * u, 1 };
                float alongsideView[16];
                Mul(view, alongside, alongsideView);
                gl.UseProgram(rider);
                gl.Uniform1f(rSolid, 1.0f);
                gl.UniformMatrix4fv(rProj, 1, GL_FALSE, projection);
                gl.UniformMatrix4fv(rMv, 1, GL_FALSE, alongsideView);
                gl.Uniform1i(rCount, 0);
                gl.BindVertexArray(arrays[1]);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            if (rearHidden && elapsed < 1.4f) {
                // The torso bone (the rider's first): 0.37 m above the middle of its bones, turned with it.
                const float torsoX = x0 + 0.85f * u, torsoY = 0.9f * u + bob + 0.37f * u, torsoZ = -4.5f * u;
                const float helmet[16] = { 0, 0, 1, 0,  0, 1, 0, 0,  -1, 0, 0, 0,  // a unit cube (about 30 cm in feet)
                                           torsoX, torsoY + 0.45f * u, torsoZ, 1 };
                float helmetView[16];
                Mul(view, helmet, helmetView);
                gl.UseProgram(rider);
                gl.Uniform1f(rSolid, 1.0f);
                gl.UniformMatrix4fv(rProj, 1, GL_FALSE, projection);
                gl.UniformMatrix4fv(rMv, 1, GL_FALSE, helmetView);
                gl.Uniform1i(rCount, 0);
                gl.BindVertexArray(arrays[1]);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            const float angle = -travelled / 0.35f;
            const float c = std::cos(angle), sn = std::sin(angle);
            const float bikeModel[16] = { 0, 0, 1, 0,  0, 1, 0, 0,  -1, 0, 0, 0,  x0, -1.5f * u + lift, -4.5f * u, 1 };
            // The bike: a skinned mesh in a model of its own, its bones in it: the frame and the
            // two wheels (at the axles), which turn as it rolls.
            {
                float bikeView[16];
                Mul(view, bikeModel, bikeView);
                // The wheel bones' own centres sit 1.5 m below their axles and circle them.
                const float bikeCentres[9] = { 0, 1.9f * u, -1.0f * u,  0, 0.36f * u, -0.25f * u,  0, 0.36f * u, -1.73f * u };
                const float bikeBones[9] = { 0, 1.9f * u, -1.0f * u,  0, (1.86f - 1.5f * c) * u, (-0.25f - 1.5f * sn) * u,
                                             0, (1.86f - 1.5f * c) * u, (-1.73f - 1.5f * sn) * u };
                const float bikeRotations[27] = { 1, 0, 0, 0, 1, 0, 0, 0, 1,
                                                  1, 0, 0, 0, c, sn, 0, -sn, c,
                                                  1, 0, 0, 0, c, sn, 0, -sn, c };
                // tireshidden: only the frame is skinned; the wheels are rigid draws of their own, like the game's.
                Skinned(bikeView, wheelsDrawn && !hiddenWheels && !rearHidden && !wheelDrift && !rival ? 3 : 1, bikeCentres, bikeBones, bikeRotations);
            }
            gl.UseProgram(object);
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            float viewModel[16];
            // wheeldrift: another upright part of the bike, its origin 1.45 units along it (like the one
            // the bike was once measured from by mistake: every wheel then 44 cm off), and for three
            // frames the bike's own body not drawn (the moment that let it latch on).
            if (wheelDrift) {
                float partModel[16];
                std::copy(bikeModel, bikeModel + 16, partModel);
                partModel[12] += 1.45f;  // the bike faces world +X
                Mul(view, partModel, viewModel);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
                gl.BindVertexArray(arrays[1]);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            // MXCAM_TEST_BESIDE (backshadow, rearhidden): beside your rider a box upright, a leaning one that stays where
            // it is in the world (a tuff block: your rider comes up to it in rearhidden) and a leaning one that goes
            // with it (a bike's part), each a mesh of its own (30 indices or 24, from another place).
            if (rearHidden && !gateBox && getenv("MXCAM_TEST_BESIDE")) {
                const float turn = 0.35f, c = std::cos(turn), n = std::sin(turn);
                const float upright[16] = { c, 0, n, 0,  0, 1, 0, 0,  -n, 0, c, 0,  x0 - 0.9f * u, 0.0f, -4.5f * u + 1.1f * u, 1 };
                const float block[16] = { c, n, 0, 0,  -n, c, 0, 0,  0, 0, 1, 0,  (backShadow ? -0.1f : 3.6f) * u, 0.0f, -4.5f * u - 1.2f * u, 1 };
                const float part[16] = { c, n, 0, 0,  -n, c, 0, 0,  0, 0, 1, 0,  x0 + 2.3f * u, 0.0f, -4.5f * u + 1.1f * u, 1 };
                const float* const places[3] = { upright, block, part };
                gl.BindVertexArray(arrays[1]);
                for (int k = 0; k < 3; ++k) {
                    float beside[16];
                    Mul(view, places[k], beside);
                    gl.UniformMatrix4fv(oMv, 1, GL_FALSE, beside);
                    p_glDrawElements(GL_TRIANGLES, k == 2 ? 24 : 30, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(static_cast<uintptr_t>(k) * 12));
                }
            }
            const bool bodyGone = wheelDrift && frameIndex >= 60 && frameIndex < 63;
            Mul(view, bikeModel, viewModel);
            if (!bodyGone)
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
            gl.BindVertexArray(arrays[1]);
            if (!backShadow && !bodyGone)  // (backshadow: only its place is sent, so the ground under it stays in view)
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            // Something that creeps round now and then, off the centreline between the wheels (like
            // the chain or a brake disc): it must not be taken for a wheel. (Feet only: in metres
            // the test cube would be the size of the bike.)
            if (u > 1.5f) {
                const float creep = frameIndex * 0.03f, cc = std::cos(creep), cs = std::sin(creep);
                const float onBike[16] = { 1, 0, 0, 0,  0, cc, cs, 0,  0, -cs, cc, 0,  0.25f * u, 1.9f * u, -1.0f * u, 1 };
                float partModel[16];
                Mul(bikeModel, onBike, partModel);
                Mul(view, partModel, viewModel);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            const float grey[3] = { 0.3f, 0.3f, 0.3f };
            if ((mode == "tires" || tiresLate) && wheelsDrawn) {
                // tires: the rear wheel's brake disc, drawn first (so it's the part followed as the
                // wheel): the dirt must still go on the tire, not just on the disc.
                UseBike(steelTex);
                // (A model of its own, turned another way round the same axle: not the wheel's transform.)
                const float discC = std::cos(angle + 0.9f), discS = std::sin(angle + 0.9f);
                const float onBike[16] = { 1, 0, 0, 0,  0, discC, discS, 0,  0, -discS, discC, 0,  0, 1.86f - 1.5f * discC, -0.25f - 1.5f * discS, 1 };
                float discModel[16];
                Mul(bikeModel, onBike, discModel);
                Mul(view, discModel, viewModel);
                gl.UniformMatrix4fv(bMv, 1, GL_FALSE, viewModel);
                gl.BindVertexArray(arrays[6]);
                p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
                gl.UseProgram(object);
            }
            gl.Uniform3fv(oColor, 1, grey);
            // rearhidden: from 1.6 s, two other parts spinning on the bike 0.95 units apart (what once
            // passed for your wheels and made every size five times too small).
            if (rearHidden && !gateBox && !backShadow && elapsed > 1.6f) {
                for (int k = 0; k < 2; ++k) {
                    const float axleZ = -2.0f * u - k * 0.95f;
                    const float onBike[16] = { 1, 0, 0, 0,  0, c, sn, 0,  0, -sn, c, 0,  0, 1.86f * u - 0.3f * c, axleZ - 0.3f * sn, 1 };
                    float partModel[16];
                    Mul(bikeModel, onBike, partModel);
                    Mul(view, partModel, viewModel);
                    gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
                    gl.BindVertexArray(arrays[1]);
                    p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
                }
            }
            UseBike(rubberTex);
            for (int w = rearHidden || (rival && elapsed > 1.5f) ? 1 : 0; w < 2 && wheelsDrawn && !backShadow && !(rival && elapsed > 1.5f) &&
                                                                         !rivalStep; ++w) {
                // In the bike's space, like MX Simulator's: the rider between the wheels.
                const float axleZ = (w == 0 ? -0.25f : -1.73f) * u;
                // bike * translate(axle) * rotateX(angle) * translate(0, -1.5 m, 0): its origin circles the axle
                const float drop = wheelDrift && w == 0 && elapsed > 1.0f ? 0.06f * u : 0.0f;
                const float onBike[16] = { 1, 0, 0, 0,  0, c, sn, 0,  0, -sn, c, 0,  0, (1.86f - 1.5f * c) * u - drop, axleZ - 1.5f * sn * u, 1 };
                float wheelModel[16];
                Mul(bikeModel, onBike, wheelModel);
                Mul(view, wheelModel, viewModel);
                gl.UniformMatrix4fv(bMv, 1, GL_FALSE, viewModel);
                gl.BindVertexArray(arrays[bikeDirtTest ? 8 : u > 1.5f ? 5 : 4]);
                p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
            }
            if (bikeDirtTest) {  // your bike's body panel, over the front half of its wheelbase
                UseBike(steelTex);
                const float forward[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, -0.9f * u, 1 };
                float panelModel[16];
                Mul(bikeModel, forward, panelModel);
                Mul(view, panelModel, viewModel);
                gl.UniformMatrix4fv(bMv, 1, GL_FALSE, viewModel);
                gl.BindVertexArray(arrays[10]);
                p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
                // A grate under your bike, along with it.
                {
                    Mul(view, bikeModel, viewModel);
                    gl.UniformMatrix4fv(bMv, 1, GL_FALSE, viewModel);
                    gl.BindVertexArray(arrays[13]);
                    p_glDrawElements(GL_TRIANGLES, 12, GL_UNSIGNED_SHORT, nullptr);
                    gl.BindVertexArray(arrays[10]);
                }
                // Your bike's frame (its own mesh, drawn once).
                {
                    Mul(view, bikeModel, viewModel);
                    gl.UniformMatrix4fv(bMv, 1, GL_FALSE, viewModel);
                    gl.BindVertexArray(arrays[12]);
                    p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
                    gl.BindVertexArray(arrays[10]);
                }
                // The same mesh again, lower down and further out (one mesh drawn twice on a bike, as a left and a right
                // fork leg): both of them yours.
                {
                    const float lower[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0.25f * u, -0.3f * u, -0.9f * u, 1 };  // (39 cm from it)
                    float twinModel[16];
                    Mul(bikeModel, lower, twinModel);
                    Mul(view, twinModel, viewModel);
                    gl.UniformMatrix4fv(bMv, 1, GL_FALSE, viewModel);
                    p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
                }
                // Once both bikes have stopped: a part of another bike (of another model: a mesh never
                // on yours) stood against yours, inside your bike's box - 30 cm to its side, 35 to 65 cm
                // over its axles, over the front half (above your panel). Never dirt on it.
                if (elapsed > 1.9f) {
                    const float place[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0.3f * u, 2.36f * u, -1.45f * u, 1 };
                    float intruder[16];
                    Mul(bikeModel, place, intruder);
                    Mul(view, intruder, viewModel);
                    gl.UniformMatrix4fv(bMv, 1, GL_FALSE, viewModel);
                    gl.BindVertexArray(arrays[11]);
                    p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
                    sawIntruder = true;
                }
            }
            gl.UseProgram(object);
            if (rival) {  // the other bike: 1 m nearer the camera than yours (its rider the nearest to the
                          // camera: in third person that once made it "your" rider), the same wheels, spinning
                float rivalModel[16];
                std::copy(bikeModel, bikeModel + 16, rivalModel);
                rivalModel[14] += 1.0f * u;
                // (rivalstep: where the last "network update" put it, every 4th frame)
                static float heldModel[16], heldC = 1.0f, heldS = 0.0f;
                if (!rivalStep || frameIndex % 4 == 0) {
                    std::copy(rivalModel, rivalModel + 16, heldModel);
                    heldC = c;
                    heldS = sn;
                }
                std::copy(heldModel, heldModel + 16, rivalModel);
                const float rc = heldC, rs = heldS;
                Rider(facingX, x0 + 0.85f * u, 0.9f * u, -3.5f * u, u);
                if (riderDirtTest) {  // (the other rider's leg and helmet: the same gear - never dirt on them)
                    Gear(facingX, x0 + 0.85f * u, 0.9f * u, -3.5f * u, u, arrays[15]);
                    Helmet(x0 + 0.85f * u, 0.9f * u, -3.5f * u, u, arrays[17], 6);
                }
                UseBike(rubberTex);
                for (int w = 0; w < 2; ++w) {
                    const float axleZ = (w == 0 ? -0.25f : -1.73f) * u;
                    const float onBike[16] = { 1, 0, 0, 0,  0, rc, rs, 0,  0, -rs, rc, 0,  0, (1.86f - 1.5f * rc) * u, axleZ - 1.5f * rs * u, 1 };
                    float wheelModel[16];
                    Mul(rivalModel, onBike, wheelModel);
                    Mul(view, wheelModel, viewModel);
                    gl.UniformMatrix4fv(bMv, 1, GL_FALSE, viewModel);
                    gl.BindVertexArray(arrays[rivalStep || rivalRoost || bikeDirtTest ? 8 : 5]);
                    p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
                }
                if (bikeDirtTest) {  // its body panel, over the back half of its wheelbase (beside, not in front of, yours on screen)
                    UseBike(steelTex);
                    Mul(view, rivalModel, viewModel);
                    gl.UniformMatrix4fv(bMv, 1, GL_FALSE, viewModel);
                    gl.BindVertexArray(arrays[10]);
                    p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
                }
                gl.UseProgram(object);
            }
        }

        // Timing: a field of 800 small boxes around the camera, every one a shadow caster.
        if (timing && !snowTiming) {
            gl.UseProgram(object);
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            gl.Uniform3fv(oLight, 1, sunEye);
            gl.BindVertexArray(arrays[1]);
            for (int k = 0; k < 800; ++k) {
                const float bx = -30.0f + (k % 40) * 1.5f, bz = -3.0f - (k / 40) * 1.5f;
                const float box[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  bx, 0, bz, 1 };
                float boxView[16];
                Mul(view, box, boxView);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, boxView);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            if (shadowFar) {  // (world space: the bare view, each cube its own draw)
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, view);
                gl.BindVertexArray(farArray);
                for (int k = 0; k < kFarBoxes; ++k)
                    p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(static_cast<uintptr_t>(k) * 72));
            }
        }

        // An object 6 m ahead, 1 m cube, red.
        gl.UseProgram(object);
        // skyghost: a green block far off, above the horizon (against the sky), drawn without depth -
        // as a track's distant hills and trees are. First, so the sky's picture is taken before it.
        if (mode == "treefog") {  // (three 1 m grey blocks stacked 10 m ahead, no depth written)
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            gl.Uniform3fv(oLight, 1, sunEye);
            const float grey[3] = { 0.3f, 0.32f, 0.28f };
            gl.Uniform3fv(oColor, 1, grey);
            gl.BindVertexArray(arrays[1]);
            p_glDepthMask(GL_FALSE);
            for (int k = 0; k < 3; ++k) {
                const float blockModel[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -2.5f, static_cast<float>(k), -10.0f, 1 };
                float blockView[16];
                Mul(view, blockModel, blockView);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, blockView);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            p_glDepthMask(GL_TRUE);
        }
        if (mode == "treefogperf") {  // (800 grey blocks without depth, a "forest" from 15 to 215 m off)
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            gl.Uniform3fv(oLight, 1, sunEye);
            const float grey[3] = { 0.3f, 0.32f, 0.28f };
            gl.Uniform3fv(oColor, 1, grey);
            gl.BindVertexArray(arrays[1]);
            p_glDepthMask(GL_FALSE);
            for (int k = 0; k < 800; ++k) {
                const float blockModel[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, static_cast<float>(k % 40) * 2.0f - 40.0f, 0.0f,
                                               -15.0f - static_cast<float>(k / 40) * 10.0f, 1 };
                float blockView[16];
                Mul(view, blockModel, blockView);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, blockView);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            p_glDepthMask(GL_TRUE);
        }
        if (crowdScene) {
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            gl.Uniform3fv(oLight, 1, sunEye);
            const float shirt[3] = { 0.6f, 0.55f, 0.5f };
            gl.Uniform3fv(oColor, 1, shirt);
            gl.BindVertexArray(crowdArray);
            p_glDepthMask(GL_FALSE);
            for (int k = 0; k < kCrowd; ++k) {
                if (mode == "fewfar" && (k < 600 || k >= 616))
                    continue;  // (16 people, 120 units and more off)
                if (mode != "crowd" && (k % 300 == 0 || (mode == "fewfar" && k == 600))) {
                    gl.BindBuffer(0x8892, crowdBuffers[0]);
                    gl.BufferData(0x8892, static_cast<ptrdiff_t>(crowdVertices.size() * sizeof(float)), crowdVertices.data(), 0x88E0);
                }
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, view);  // (placed in the world: the bare view, set for each)
                if (crowdTex) {
                    p_glBindTexture(GL_TEXTURE_2D, crowdTextures[k % 3]);
                    const float gone[3] = { -1.0f, 0.0f, 0.0f };
                    gl.Uniform3fv(oColor, 1, k % 7 == 3 ? gone : shirt);
                }
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(static_cast<uintptr_t>(k) * 36 * 2));
            }
            if (crowdTex)
                p_glBindTexture(GL_TEXTURE_2D, 0);
            p_glDepthMask(GL_TRUE);
        }
        if (mode == "treeghost" || mode == "treestream" || mode == "treebatch" || mode == "hazesheet" || mode == "softhaze") {  // (a 1 m grey block on the dirt 5 m ahead, a little left, no depth written)
            if (mode == "treestream") {  // (its geometry written afresh every frame, as the game does its trees' billboards)
                gl.BindBuffer(0x8892, cubeBuffers[0]);
                gl.BufferData(0x8892, static_cast<ptrdiff_t>(sizeof cube), cube, 0x88E8);
            }
            if (mode == "treebatch" || mode == "hazesheet") {  // (the two blocks' geometry written afresh every frame)
                gl.BindBuffer(0x8892, batchBuffers[0]);
                gl.BufferData(0x8892, static_cast<ptrdiff_t>(sizeof batch), batch, 0x88E8);
            }
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            gl.Uniform3fv(oLight, 1, sunEye);
            const float trunkModel[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -1.6f, 0.0f, -5.0f, 1 };
            float trunkView[16];
            Mul(view, trunkModel, trunkView);
            gl.UniformMatrix4fv(oMv, 1, GL_FALSE, trunkView);
            const float grey[3] = { 0.42f, 0.4f, 0.38f };
            gl.Uniform3fv(oColor, 1, grey);
            const bool batched = mode == "treebatch" || mode == "hazesheet";
            static GLuint softPicture = 0;
            if (mode == "softhaze") {  // (a picture 16 across, a quarter see-through all over: haze, smoke)
                if (!softPicture) {
                    std::vector<unsigned char> texels(16 * 16 * 4);
                    for (size_t i = 0; i < texels.size(); i += 4) {
                        texels[i] = texels[i + 1] = texels[i + 2] = 200;
                        texels[i + 3] = 64;
                    }
                    p_glGenTextures(1, &softPicture);
                    p_glBindTexture(GL_TEXTURE_2D, softPicture);
                    p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
                }
                p_glBindTexture(GL_TEXTURE_2D, softPicture);
            }
            gl.BindVertexArray(batched ? batchArray : arrays[1]);
            p_glDepthMask(GL_FALSE);
            p_glDrawElements(GL_TRIANGLES, batched ? 72 : 36, GL_UNSIGNED_SHORT, nullptr);
            if (mode == "softhaze")
                p_glBindTexture(GL_TEXTURE_2D, 0);
            p_glDepthMask(GL_TRUE);
        }
        if (mode == "picture") {
            // A cut-out person 5 m ahead: a picture 1.2 m wide, 2 m tall, clear all round the person in its
            // middle, drawn blended without depth (as the game draws them); then a faint haze over the whole
            // view, soft all over (a stadium's). (MXCAM_TEST_NO_PERSON: the haze alone, to compare the ground
            // inside the picture's clear border with.)
            static GLuint person = 0, haze = 0;
            if (!person) {
                std::vector<unsigned char> texels(32 * 64 * 4, 0);
                for (int y = 0; y < 64; ++y)
                    for (int x = 0; x < 32; ++x) {
                        unsigned char* t = &texels[(static_cast<size_t>(y) * 32 + x) * 4];
                        const bool body = x >= 12 && x < 20 && y >= 4 && y < 56;
                        t[0] = body ? 30 : 255;
                        t[1] = body ? 40 : 255;
                        t[2] = body ? 90 : 255;
                        t[3] = body ? 255 : 0;
                    }
                p_glGenTextures(1, &person);
                p_glBindTexture(GL_TEXTURE_2D, person);
                p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 32, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
                p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                std::vector<unsigned char> soft(16 * 16 * 4);
                for (size_t i = 0; i < soft.size(); i += 4) {
                    soft[i] = soft[i + 1] = soft[i + 2] = 230;
                    soft[i + 3] = 24;
                }
                p_glGenTextures(1, &haze);
                p_glBindTexture(GL_TEXTURE_2D, haze);
                p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, soft.data());
                p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            }
            gl.UseProgram(picture);
            gl.UniformMatrix4fv(gl.GetUniformLocation(picture, "u_projection"), 1, GL_FALSE, projection);
            gl.Uniform1i(gl.GetUniformLocation(picture, "u_tex"), 0);
            gl.BindVertexArray(arrays[1]);
            p_glDepthMask(GL_FALSE);
            p_glEnable(GL_BLEND);
            p_glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            float at[16];
            if (!getenv("MXCAM_TEST_NO_PERSON")) {
                const float card[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1.2f, 0.0f, -5.0f, 1 };  // (unscaled: a scaled one is the HUD)
                Mul(view, card, at);
                gl.UniformMatrix4fv(gl.GetUniformLocation(picture, "u_modelview"), 1, GL_FALSE, at);
                p_glBindTexture(GL_TEXTURE_2D, person);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            p_glBindTexture(GL_TEXTURE_2D, haze);
            for (int k = 0; k < 9; ++k) {  // (a row of soft blocks across behind it: the haze)
                const float sheet[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -1.2f + 0.6f * k, 0.3f, -6.6f, 1 };
                Mul(view, sheet, at);
                gl.UniformMatrix4fv(gl.GetUniformLocation(picture, "u_modelview"), 1, GL_FALSE, at);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            p_glBindTexture(GL_TEXTURE_2D, 0);
            p_glDisable(GL_BLEND);
            p_glDepthMask(GL_TRUE);
            gl.UseProgram(object);
        }
        if (mode == "cutout") {
            // A grey block drawn without depth first (it takes the see-through snapshot, as the game's first
            // decal does), then a cut-out person: a 1 m picture standing 5 m ahead, clear all round its middle
            // - drawn with its depth, leaving the colour as it was (blended away) - and the person in it, dark.
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            gl.Uniform3fv(oLight, 1, sunEye);
            const float grey[3] = { 0.42f, 0.4f, 0.38f };
            gl.Uniform3fv(oColor, 1, grey);
            gl.BindVertexArray(arrays[1]);
            const float trunkModel[16] = { 0.3f, 0, 0, 0, 0, 0.3f, 0, 0, 0, 0, 0.3f, 0, -2.4f, 0.0f, -6.0f, 1 };
            float at[16];
            Mul(view, trunkModel, at);
            gl.UniformMatrix4fv(oMv, 1, GL_FALSE, at);
            p_glDepthMask(GL_FALSE);
            p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            p_glDepthMask(GL_TRUE);
            const float cardModel[16] = { 1.2f, 0, 0, 0, 0, 1.6f, 0, 0, 0, 0, 0.05f, 0, 0.6f, 0.0f, -5.0f, 1 };
            Mul(view, cardModel, at);
            gl.UniformMatrix4fv(oMv, 1, GL_FALSE, at);
            const bool clear = !getenv("MXCAM_TEST_CUT_OPAQUE");  // (set: the card drawn white, to see where it is)
            if (clear)
                p_glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            const float white[3] = { 1, 1, 1 };
            gl.Uniform3fv(oColor, 1, white);
            p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            if (clear)
                p_glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            const float dark[3] = { 0.08f, 0.08f, 0.1f };
            gl.Uniform3fv(oColor, 1, dark);
            const float personModel[16] = { 0.35f, 0, 0, 0, 0, 1.2f, 0, 0, 0, 0, 0.06f, 0, 1.0f, 0.0f, -5.02f, 1 };
            Mul(view, personModel, at);
            gl.UniformMatrix4fv(oMv, 1, GL_FALSE, at);
            p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
        }
        if (mode == "skyghost") {
            gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
            gl.Uniform3fv(oLight, 1, sunEye);
            const float ghostModel[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, ghostAt[0], ghostAt[1] - 0.5f, ghostAt[2], 1 };  // (unscaled: a scaled one is taken for the HUD)
            float ghostView[16];
            Mul(view, ghostModel, ghostView);
            gl.UniformMatrix4fv(oMv, 1, GL_FALSE, ghostView);
            const float green[3] = { 0.12f, 0.45f, 0.1f };
            gl.Uniform3fv(oColor, 1, green);
            gl.BindVertexArray(arrays[1]);
            p_glDepthMask(GL_FALSE);
            p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            p_glDepthMask(GL_TRUE);
        }
        gl.UniformMatrix4fv(oProj, 1, GL_FALSE, projection);
        gl.Uniform3fv(oLight, 1, sunEye);
        const float model[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.0f, 0, -6.0f, 1 };
        float viewModel[16];
        Mul(view, model, viewModel);
        gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
        const float red[3] = { 0.8f, 0.1f, 0.1f };
        gl.Uniform3fv(oColor, 1, red);
        gl.BindVertexArray(arrays[1]);
        p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
        if (farTower) {  // a 40-box tower 100 units behind the camera, 3 right: its shadow reaches far into view
            for (int level = 0; level < 40; ++level) {
                const float place[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 3.0f, static_cast<float>(level), 100.0f, 1 };
                Mul(view, place, viewModel);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
        }
        if (stadium) {  // the roof: one object 400 units across, 12 up
            const float roof[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.0f, 12.0f, 0.0f, 1 };
            Mul(view, roof, viewModel);
            gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
            gl.BindVertexArray(arrays[7]);
            // (stadiumswap: the box drawn as another draw call, 30 indices: the roof's is one never measured)
            p_glDrawElements(GL_TRIANGLES, stadiumSwap && frameIndex < 10 ? 30 : 36, GL_UNSIGNED_SHORT, nullptr);
            gl.BindVertexArray(arrays[1]);
        }
        if (stadium || hillTree) {  // a small box 60 units (18 m) up, 20 ahead: all of it well above the camera
            const float high[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.0f, 60.0f, -20.0f, 1 };
            Mul(view, high, viewModel);
            gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
            p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
        }
        if (mode == "offscreen" || stadium || hillTree || decal) {  // a 2 m tower of two boxes, 0.8 m behind the camera and 1 m right
            if (hillTree) {
                // First a see-through puff whose depth writes are put back by glPopAttrib, not
                // glDepthMask: the tower after it is solid and must still cast.
                p_glPushAttrib(GL_DEPTH_BUFFER_BIT);
                p_glDepthMask(GL_FALSE);
                const float puff[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -1.0f, 0.0f, 0.8f, 1 };
                Mul(view, puff, viewModel);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
                p_glPopAttrib();
            }
            // Drawn with blending on, as MX Simulator draws its solid objects: it must still cast.
            p_glEnable(GL_BLEND);
            p_glBlendFunc(GL_ONE, GL_ZERO);
            for (int level = 0; level < 2; ++level) {
                const float behind[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1.0f, static_cast<float>(level), 0.8f, 1 };
                Mul(view, behind, viewModel);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            if (decalStream) {  // (before the dust, written afresh: the see-through snapshot is taken at the dust)
                gl.BindBuffer(0x8892, decalBuffers[0]);
                gl.BufferData(0x8892, static_cast<ptrdiff_t>(sizeof decalQuad), decalQuad, 0x88E8);
                const float decalColor[3] = { 0.36f, 0.27f, 0.2f };
                gl.Uniform3fv(oColor, 1, decalColor);
                gl.BindVertexArray(arrays[9]);
                gl.BindBuffer(0x8893, decalBuffers[1]);  // (its indices bound again: the game's vertex array changes every frame)
                p_glEnable(GL_BLEND);
                p_glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                p_glDepthMask(GL_FALSE);
                for (int side = 0; side < 2; ++side) {
                    const float at[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, side ? -1.0f : 1.0f, 0.0f, -3.5f, 1 };
                    Mul(view, at, viewModel);
                    gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
                    p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
                }
                p_glDepthMask(GL_TRUE);
                // The buffer written again at once with something else (the game's next batch in the same
                // buffer): the decals' depth must be taken before.
                const float elsewhere[12] = { 500, 50, 500,  501, 50, 500,  500, 50, 501,  501, 50, 501 };
                gl.BindBuffer(0x8893, cubeBuffers[1]);  // (another batch's indices first, on the same vertex array)
                gl.BindBuffer(0x8892, decalBuffers[0]);
                gl.BufferData(0x8892, static_cast<ptrdiff_t>(sizeof elsewhere), elsewhere, 0x88E8);
                gl.BindVertexArray(arrays[1]);
                gl.Uniform3fv(oColor, 1, red);
                p_glDisable(GL_BLEND);
            }
            // Kicked-up dirt: a see-through cloud (blended, not writing depth) just as tall, on the
            // other side. It must not cast a solid shadow onto the sunny ground.
            p_glEnable(GL_BLEND);
            p_glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            p_glDepthMask(GL_FALSE);
            for (int level = 0; level < 2; ++level) {
                const float dust[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -1.0f, static_cast<float>(level), 0.8f, 1 };
                Mul(view, dust, viewModel);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
            p_glDepthMask(GL_TRUE);
            p_glDisable(GL_BLEND);
            if (decal && !decalStream) {  // (after the dust: the see-through snapshot is taken by then)
                const float decalColor[3] = { 0.36f, 0.27f, 0.2f };
                gl.Uniform3fv(oColor, 1, decalColor);
                gl.BindVertexArray(arrays[9]);
                p_glDepthMask(GL_FALSE);
                for (int side = 0; side < 2; ++side) {
                    const float at[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, side ? -1.0f : 1.0f, 0.0f, -3.5f, 1 };
                    Mul(view, at, viewModel);
                    gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
                    p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
                }
                p_glDepthMask(GL_TRUE);
                gl.BindVertexArray(arrays[1]);
            }
            if (hillTree) {
                // Last before the HUD, a lobby's faded rider: the same program, a uniform its shader
                // throws everything away with. The tower's held-back cast must still be drawn with
                // the uniforms it was drawn with, not these.
                const float ghostColor[3] = { -1.0f, 0.0f, 0.0f };
                gl.Uniform3fv(oColor, 1, ghostColor);
                const float ghost[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 3.0f, 0.0f, -8.0f, 1 };
                Mul(view, ghost, viewModel);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, viewModel);
                p_glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            }
        }

        // Game state the effects must not disturb.
        gl.ActiveTexture(0x84C0 + 2);
        p_glBindTexture(GL_TEXTURE_2D, gameTexture);
        p_glEnable(GL_BLEND);
        p_glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        p_glDisable(GL_DEPTH_TEST);

        // The HUD: a scaled u_modelview. The effects run right before this draw.
        gl.UniformMatrix4fv(oMv, 1, GL_FALSE, hud);
        const float white[3] = { 1, 1, 1 };
        if (!hillTree)  // (hilltree: the faded rider's uniform still set as the scene ends - its HUD isn't drawn)
            gl.Uniform3fv(oColor, 1, white);
        gl.BindVertexArray(arrays[2]);
        GLint unit0Was = 0;
        if (hideHud) {  // (the HUD's square: the game's pit board)
            gl.ActiveTexture(0x84C0);
            p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &unit0Was);
            p_glBindTexture(GL_TEXTURE_2D, pitTex);
            gl.ActiveTexture(0x84C0 + 2);
        }
        p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
        if (hideHud) {  // (and the game's speedometer dial, left of it: stays)
            gl.ActiveTexture(0x84C0);
            p_glBindTexture(GL_TEXTURE_2D, tachTex);
            gl.UniformMatrix4fv(oMv, 1, GL_FALSE, tachMv);
            p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
            p_glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(unit0Was));
            gl.ActiveTexture(0x84C0 + 2);
        }
        // The game's lens flare: a sprite added onto the picture, left of the HUD.
        p_glBlendFunc(GL_ONE, GL_ONE);
        gl.UniformMatrix4fv(oMv, 1, GL_FALSE, flare);
        const float purple[3] = { 0.35f, 0.2f, 0.5f };
        gl.Uniform3fv(oColor, 1, purple);
        p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
        p_glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (hideHud) {
            if (hudLong ? frameIndex == 100 || frameIndex == 800 : frameIndex == 100 || (frameIndex == 200 && !hudEsc))
                SendMessageA(window, WM_KEYDOWN, VK_ESCAPE, 1);
            if (hudLong) {
                GLint wasBound = 0;
                gl.ActiveTexture(0x84C0);
                p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &wasBound);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, hud);
                gl.Uniform3fv(oColor, 1, white);
                for (GLuint t : hudTextures) {
                    p_glBindTexture(GL_TEXTURE_2D, t);
                    p_glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr);
                }
                p_glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(wasBound));
                gl.ActiveTexture(0x84C0 + 2);
            }
            // A HUD text that changed while the menu was open (a timer, a position: a new draw then),
            // drawn again during the race after: it's learnt with the menu's page, but alone it must
            // not count as the menu being open (that once kept the HUD and cursor up all the time).
            if (hudLong || (frameIndex >= 100 && frameIndex < 230) || frameIndex >= 300) {
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, hud);
                gl.Uniform3fv(oColor, 1, white);
                p_glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr);
            }
            if (hudLong ? frameIndex >= 100 && frameIndex < 800 : hudEsc ? frameIndex >= 160 : (frameIndex >= 100 && frameIndex < 200) || (frameIndex >= 230 && frameIndex < 300) || frameIndex == 315) {
                const float menuMv[16] = { 0.05f, 0, 0, 0, 0, 0.05f, 0, 0, 0, 0, 0.05f, 0, 0.3f, 0.3f, -1, 1 };
                const float green[3] = { 0.1f, 0.9f, 0.1f };
                GLint wasBound = 0;
                gl.ActiveTexture(0x84C0);
                p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &wasBound);
                gl.UniformMatrix4fv(oMv, 1, GL_FALSE, menuMv);
                gl.Uniform3fv(oColor, 1, green);
                for (int m = 0; m < (hudLong && frameIndex >= 600 ? 7 : 10); ++m) {  // (hudlong: another page of it from 600, 7 of the 10 - the track list)
                    const GLuint t = menuTextures[m];
                    p_glBindTexture(GL_TEXTURE_2D, t);
                    p_glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
                }
                p_glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(wasBound));
                gl.ActiveTexture(0x84C0 + 2);
            }
            for (int k = 0; k < 6; ++k) {
                if (frameIndex != hudFrames[k])
                    continue;
                unsigned char px[3];
                p_glFinish();
                p_glReadBuffer(GL_BACK);
                p_glPixelStorei(GL_PACK_ALIGNMENT, 1);
                p_glReadPixels(W / 2, H - 1 - 130, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, px);
                hudAt[k] = Pixel{ px[0], px[1], px[2] };
                p_glReadPixels(menuX, H - 1 - 130, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, px);
                menuAt[k] = Pixel{ px[0], px[1], px[2] };
                p_glReadPixels(tachX, H - 1 - 130, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, px);
                tachAt[k] = Pixel{ px[0], px[1], px[2] };
            }
        }

        p_glGetIntegerv(0x8B8D, &programAfter);
        p_glGetIntegerv(0x84E0, &activeAfter);
        p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &unit2After);
        p_glGetIntegerv(0x8CA6, &drawFbAfter);
        p_glGetIntegerv(GL_VIEWPORT, viewportAfter);
        depthAfter = p_glIsEnabled(GL_DEPTH_TEST) != GL_FALSE;
        blendAfter = p_glIsEnabled(GL_BLEND) != GL_FALSE;
        cullAfter = p_glIsEnabled(GL_CULL_FACE) != GL_FALSE;
        errorAfter = p_glGetError();
        if (errorAfter != GL_NO_ERROR)
            printf("    GL error 0x%X on frame %d\n", errorAfter, frameIndex);

        if ((mode == "tires" || tiresLate) && frameIndex >= 3 && frameIndex <= 11) {
            // How much of the rear tire is muddy this frame (48 places round it, 29 cm from the axle).
            p_glFinish();
            p_glReadBuffer(GL_BACK);
            p_glPixelStorei(GL_PACK_ALIGNMENT, 1);
            p_glReadPixels(0, 0, W, H, GL_RGB, GL_UNSIGNED_BYTE, rgbEach.data());
            int muddy = 0, places = 0;
            for (int k = 0; k < 48; ++k) {
                const float a = k * (6.2831853f / 48.0f), axleX = -5.5f + frameIndex * 0.45f + 0.25f;
                const float world[4] = { axleX + 0.29f * std::cos(a), 0.36f + 0.29f * std::sin(a), -4.5f, 1 };
                float eye[4] = {}, clip[4] = {};
                for (int r = 0; r < 4; ++r)
                    for (int j = 0; j < 4; ++j)
                        eye[r] += view[j * 4 + r] * world[j];
                for (int r = 0; r < 4; ++r)
                    for (int j = 0; j < 4; ++j)
                        clip[r] += projection[j * 4 + r] * eye[j];
                const int x = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
                const int y = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
                if (x < 0 || x >= W || y < 0 || y >= H)
                    continue;
                const unsigned char* px = &rgbEach[(static_cast<size_t>(H - 1 - y) * W + x) * 3];
                muddy += px[0] > px[2] + 20 ? 1 : 0;
                ++places;
            }
            tireCover[frameIndex] = places ? double(muddy) / places : 0.0;
        }
        if (shadowPass) {
            p_glFinish();
            p_glReadBuffer(GL_BACK);
            p_glPixelStorei(GL_PACK_ALIGNMENT, 1);
            p_glReadPixels(0, 0, W, H, GL_RGB, GL_UNSIGNED_BYTE, rgbEach.data());
            std::array<int, kPassBlocks> at{};
            for (int k = 0; k < kPassBlocks; ++k) {  // (the ground 1 unit in front of the block)
                const float world[4] = { PassX(k), 0, PassZ(k) + 3.0f, 1 };
                float eye[4] = {}, clip[4] = {};
                for (int r = 0; r < 4; ++r)
                    for (int j = 0; j < 4; ++j)
                        eye[r] += view[j * 4 + r] * world[j];
                for (int r = 0; r < 4; ++r)
                    for (int j = 0; j < 4; ++j)
                        clip[r] += projection[j * 4 + r] * eye[j];
                const int x = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
                const int y = static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
                const bool inReach = clip[3] > 8.0f && (!shadowRide || clip[3] < 160.0f);  // (shadowride: well inside the shadow distance)
                at[k] = inReach && x >= 8 && x < W - 8 && y >= 8 && y < H - 8 ? rgbEach[(static_cast<size_t>(y) * W + x) * 3] : -1;
            }
            for (int& v : at)  // (the HUD squares in front of it: not the ground)
                v = v > 118 ? -1 : v;
            passSamples.push_back(at);
        }
        if (mode == "tires" && frameIndex == 10) {
            p_glFinish();
            p_glReadBuffer(GL_BACK);
            p_glPixelStorei(GL_PACK_ALIGNMENT, 1);
            p_glReadPixels(0, 0, W, H, GL_RGB, GL_UNSIGNED_BYTE, rgbBefore.data());
        }
        const bool captureFrame =
            frameIndex == (gamerTags || hideHud || headShadow || rival || stadiumSwap || roostRun || riderFar || (rearHidden && !gateBox) ||
                           getenv("MXCAM_TEST_SECONDS") ? frames - 1 : 11);
        if (tearOff && frameIndex % 8 == 0) {  // (how much of the sky, all one colour along a row, is something else)
            static std::vector<unsigned char> strip(static_cast<size_t>(W) * 60 * 3);
            p_glReadBuffer(GL_BACK);
            p_glPixelStorei(GL_PACK_ALIGNMENT, 1);
            p_glReadPixels(0, H - 60, W, 60, GL_RGB, GL_UNSIGNED_BYTE, strip.data());
            int spots = 0;
            for (int y = 0; y < 60; ++y) {
                int most[256] = {}, usual = 0;
                for (int x = 0; x < W; ++x)
                    ++most[strip[(static_cast<size_t>(y) * W + x) * 3 + 2]];
                for (int v = 1; v < 256; ++v)
                    usual = most[v] > most[usual] ? v : usual;
                for (int x = 0; x < W; ++x)
                    spots += std::abs(strip[(static_cast<size_t>(y) * W + x) * 3 + 2] - usual) > 40 ? 1 : 0;
            }
            skySpots.push_back({ trickTime, spots });
        }
        if (trickScene) {  // (pictures along the way: shot0..5.bmp)
            static const float jumpShots[6] = { 1.0f, 1.45f, 1.6f, 1.9f, 2.25f, 2.55f };
            static const float tearShots[6] = { 1.0f, 1.65f, 1.82f, 1.88f, 1.97f, 2.4f };
            const float* const shots = tearOff || panScene ? tearShots : jumpShots;
            static int shot = 0;
            if (shot < 6 && shotTime >= shots[shot] + (tearOff || panScene ? 0.0f : kTakeOff - 1.2f)) {
                std::vector<unsigned char> pixels(static_cast<size_t>(W) * H * 3);
                p_glFinish();
                p_glReadBuffer(GL_BACK);
                p_glPixelStorei(GL_PACK_ALIGNMENT, 1);
                p_glReadPixels(0, 0, W, H, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
                WriteBmp(dir + L"shot" + std::to_wstring(shot) + L".bmp", pixels, W, H);
                // The steepest step along the rows of the posts, left of the rider; and round the rider's helmet.
                if (panScene && shot >= 4) {
                    const auto Steepest = [&](int x0, int x1, int y0, int y1) {
                        int most = 0;
                        for (int y = y0; y < y1; ++y)
                            for (int x = x0; x < x1; ++x) {
                                const size_t i = (static_cast<size_t>(H - 1 - y) * W + x) * 3;
                                most = (std::max)(most, std::abs(int(pixels[i]) - int(pixels[i + 3])));
                            }
                        return most;
                    };
                    const int posts = Steepest(0, W * 3 / 10, 235, 250), helmet = Steepest(W * 45 / 100, W * 58 / 100, 195, 235);
                    const bool on = !getenv("MXCAM_TEST_PAN") || atof(getenv("MXCAM_TEST_PAN")) > 0.0;
                    printf("    panblur: at %.2f s the posts' edges step by %d, the rider's by %d\n", shotTime, posts, helmet);
                    Check(on ? posts < 25 : posts > 70, on ? "panblur: the background streaks" : "panblur: off, nothing streaks");
                    const int machine = Steepest(W * 38 / 100, W * 62 / 100, 325, 333);
                    printf("    panblur: the bike's edges step by %d\n", machine);
                    if (shot == 4)
                        Check(machine > 60, "panblur: the bike's sharp too");
                    if (shot == 4)  // (at the last the near post goes past right in front of them)
                        Check(helmet > 40, "panblur: the rider's sharp");
                }
                ++shot;
            }
        }
        if (captureFrame) {
            p_glFinish();
            p_glReadBuffer(GL_BACK);
            p_glPixelStorei(GL_PACK_ALIGNMENT, 1);
            p_glReadPixels(0, 0, W, H, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
        }
        gl.ActiveTexture(0x84C0);
        p_glDisable(GL_BLEND);
        if (timing && gpuTimed)
            queryCounter(stamps[1], 0x8E28);
        p_wglSwapBuffers(dc);
        // MXCAM_TEST_OVERLAY_SHOT: overlay.bmp, the frame as presented, with what the mod draws over
        // it at the swap (its HUD: the dab indicator, the lap timer). To look at; not for the checks.
        static const bool overlayShot = getenv("MXCAM_TEST_OVERLAY_SHOT") != nullptr;
        if (overlayShot && captureFrame) {
            p_glFinish();
            p_glReadBuffer(GL_FRONT);
            p_glPixelStorei(GL_PACK_ALIGNMENT, 1);
            p_glReadPixels(0, 0, W, H, GL_RGB, GL_UNSIGNED_BYTE, rgbOverlay.data());
            p_glReadBuffer(GL_BACK);
            haveOverlay = true;
        }
        if (timing) {
            p_glFinish();
            QueryPerformanceCounter(&frameEnd);
            if (frameIndex >= 40) {  // after warming up
                timedMs += 1000.0 * double(frameEnd.QuadPart - frameStart.QuadPart) / double(frequency.QuadPart);
                ++timedFrames;
                if (gpuTimed) {
                    unsigned long long a = 0, b = 0;
                    getQuery64(stamps[0], 0x8866, &a);  // GL_QUERY_RESULT
                    getQuery64(stamps[1], 0x8866, &b);
                    gpuMs += (b > a ? double(b - a) : 0.0) / 1.0e6;
                }
            }
        } else {
            Sleep(15);
        }
    }

    const auto At = [&](int x, int y) {  // y from the top
        const unsigned char* p = &rgb[(static_cast<size_t>(H - 1 - y) * W + x) * 3];
        return Pixel{ p[0], p[1], p[2] };
    };
    const auto Near = [](Pixel a, Pixel b, int tolerance) {
        return std::abs(a.r - b.r) <= tolerance && std::abs(a.g - b.g) <= tolerance && std::abs(a.b - b.b) <= tolerance;
    };
    const Pixel sky = At(W / 2, 20), ground = At(W / 2, H - 30), box = At(W / 2, 256), hudPixel = At(W / 2, 130);
    // The variation over a block of near ground: flat colour unless the dirt detail is on.
    double sum = 0, sumSq = 0;
    int count = 0;
    for (int y = H - 80; y < H - 20; ++y)
        for (int x = W / 2 - 200; x < W / 2 + 200; ++x) {
            const Pixel p = At(x, y);
            sum += p.r;
            sumSq += double(p.r) * p.r;
            ++count;
        }
    const double mean = sum / count, spread = std::sqrt(std::fmax(sumSq / count - mean * mean, 0.0));
    // And over ground further out (a band a little below the horizon): what Ultra graphics reaches.
    double farSum = 0, farSumSq = 0;
    int farCount = 0;
    for (int y = 188; y < 212; ++y)
        for (int x = 20; x < W / 2 - 80; ++x) {  // (left of the box)
            const Pixel q = At(x, y);
            farSum += q.r;
            farSumSq += double(q.r) * q.r;
            ++farCount;
        }
    const double farMean = farSum / farCount, farSpread = std::sqrt(std::fmax(farSumSq / farCount - farMean * farMean, 0.0));
    printf("    far ground red %.1f +- %.2f\n", farMean, farSpread);
    printf("    sky %d %d %d, ground %d %d %d, box %d %d %d, HUD %d %d %d; near ground red %.1f +- %.2f\n", sky.r, sky.g,
           sky.b, ground.r, ground.g, ground.b, box.r, box.g, box.b, hudPixel.r, hudPixel.g, hudPixel.b, mean, spread);

    const Pixel drawnSky{ 102, 153, 217 }, drawnGround{ 115, 92, 69 }, drawnBox{ 204, 26, 26 };
    if (hideHud) {
        Check(Near(hudPixel, drawnSky, 12), "the HUD is hidden while riding (the sky shows where it was)");
        static const char* const kWhenLong[6] = { "from the start", "with the game's menu open (Esc)", "with the menu open 660 frames",
                                                  "once Esc closed the menu left open long (the HUD never the menu's)", "", "" };
        static const char* const kWhenShort[6] = { "from the start", "with the game's menu open (Esc)", "once Esc closed the menu",
                                              "with the menu open again (no Esc)",
                                              "3 frames after the menu's draws flashed for one frame (not the menu: no flicker)",
                                              "once the menu closed (no Esc)" };
        const char* const* kWhen = hudLong ? kWhenLong : kWhenShort;
        for (int k = 0; k < 6; ++k) {
            if (hudFrames[k] < 0)
                continue;
            printf("    frame %d: HUD %d %d %d, menu %d %d %d\n", hudFrames[k], hudAt[k].r, hudAt[k].g, hudAt[k].b, menuAt[k].r,
                   menuAt[k].g, menuAt[k].b);
            const bool white = hudAt[k].r == 255 && hudAt[k].g == 255 && hudAt[k].b == 255;
            Check(hudShownAt[k] ? white : Near(hudAt[k], drawnSky, 12),
                  (std::string("the HUD is ") + (hudShownAt[k] ? "shown " : "hidden ") + kWhen[k]).c_str());
            if (hudShownAt[k])
                Check(menuAt[k].g > 200 && menuAt[k].r < 60, (std::string("the game's menu is drawn ") + kWhen[k]).c_str());
            Check(tachAt[k].r == 255 && tachAt[k].g == 255 && tachAt[k].b == 255,
                  (std::string("the game's speedometer stays (only the pit board hidden) ") + kWhen[k]).c_str());
        }
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        Check(log.find("hud: hiding the game's pit board while riding") != std::string::npos, "the log says the pit board is hidden");
        Check(log.find("is the game's pit board") != std::string::npos && log.find("is the game's speedometer's dial") != std::string::npos,
              "the pit board and the speedometer's dial are known by their pictures");
        if (hudEsc) {
            Check(log.find("isn't open after all (nothing of a menu came up") != std::string::npos, "the log says that Esc opened no menu");
            Check(log.find("learnt a page of the game's menu") == std::string::npos, "nothing learnt as the menu");
        }
        if (hudLong)
            Check(log.find("is open (a page of it is drawn)") == std::string::npos, "the HUD alone never taken for the menu");
    } else if (!hillTree) {  // (hilltree's HUD square is thrown away by the faded rider's uniform)
        Check(hudPixel.r == 255 && hudPixel.g == 255 && hudPixel.b == 255, "the HUD is drawn after the effects, untouched");
    }
    Check(static_cast<GLuint>(programAfter) == object, "the current program is the game's again");
    Check(activeAfter == 0x84C0 + 2 && static_cast<GLuint>(unit2After) == gameTexture, "texture unit and its texture restored");
    Check(drawFbAfter == 0 && viewportAfter[2] == W && viewportAfter[3] == H, "framebuffer and viewport restored");
    Check(!depthAfter && blendAfter && !cullAfter, "depth test / blend / culling restored");
    Check(errorAfter == GL_NO_ERROR, "no GL errors");
    {
        const Pixel flarePixel = At(flareX, 130), beside = At(flareX - 45, 130);
        const bool timeOfDay = mode == "night" || mode == "rainnight" || mode == "headlight" || mode == "narrowbeam" || mode == "thirdperson" ||
                               mode == "headlightup" || mode == "headlightdown" || mode == "headlightamber" ||
                               mode == "headlightrainbow" || mode == "skyghost" || mode == "crowd" || mode == "crowdstream" || mode == "crowdtex" || mode == "crowdfar" ||
                               mode == "fewfar" || mode == "cutout" ||
                               (getenv("MXCAM_TEST_GRAPHICS") && strstr(getenv("MXCAM_TEST_GRAPHICS"), "TimeOfDay=") != nullptr);
        printf("    lens flare %d %d %d, beside it %d %d %d\n", flarePixel.r, flarePixel.g, flarePixel.b, beside.r, beside.g, beside.b);
        if (timeOfDay)
            Check(Near(flarePixel, beside, 6), "the game's lens flare is hidden under a time of day of our own");
        else if (!roostRun)  // (the roost's dust cloud can drift in front of it there, dimming it)
            Check(flarePixel.r > beside.r + 40 || flarePixel.r == 255, "the game's lens flare is drawn as usual");
    }

    if (mode == "fewfar") {
        // (A few small see-through pictures far off - a supercross track's flaggers and cameramen - drawn
        // again for their depth: left out, as a crowd's thousands are, the ground's look went over them.)
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        int most = 0;
        for (size_t at = log.find("see-through draws drawn again"); at != std::string::npos; at = log.find("see-through draws drawn again", at + 1)) {
            const size_t start = log.rfind("postfx: ", at);
            int n = 0;
            if (start != std::string::npos && sscanf(log.c_str() + start, "postfx: %d", &n) == 1)
                most = n > most ? n : most;
        }
        printf("    far-off people drawn again for their depth: %d a frame\n", most);
        Check(most >= 16, "a few small see-through pictures far off (16, not a crowd) are drawn again for their depth");
    }

    if (mode == "off" || mode == "neutral") {
        const int tolerance = mode == "off" ? 1 : 2;
        Check(Near(sky, drawnSky, tolerance) && Near(ground, drawnGround, tolerance) && Near(box, drawnBox, tolerance) &&
              Near(At(20, 20), drawnSky, tolerance) && Near(At(W - 20, 20), drawnSky, tolerance) &&
              Near(At(20, H - 20), drawnGround, tolerance) && Near(At(W - 20, H - 20), drawnGround, tolerance),
              mode == "off" ? "shaders off: the picture is exactly what was drawn"
                            : "every effect at zero: the pipeline gives the picture back unchanged");
    } else if (mode == "dirt" || mode == "dirtultra") {
        Check(spread > 2.0, "the near ground has detail");
        if (mode == "dirtultra")
            Check(farSpread > 3.0, "Ultra graphics: the ground further out has detail too");
        Check(Near(box, drawnBox, 2), "the object is left alone (the ground mask works)");
        Check(Near(sky, drawnSky, 2), "the sky is left alone");
    } else if (mode == "snow") {
        printf("    ground %d %d %d (drawn %d %d %d), sky %d %d %d, box %d %d %d\n", ground.r, ground.g, ground.b,
               drawnGround.r, drawnGround.g, drawnGround.b, sky.r, sky.g, sky.b, box.r, box.g, box.b);
        Check(ground.r > drawnGround.r + 50 && std::abs(ground.r - ground.b) < 30, "the ground is white with snow");
        Check(box.r > box.g + 60, "the object isn't (the snow stays on the ground)");
        Check(std::abs(sky.b - sky.r) < std::abs(drawnSky.b - drawnSky.r) / 2, "the sky is overcast grey");
        // Flakes: across the sky, pixels clearly lighter than the sky around them.
        int flakes = 0;
        for (int y = 10; y < 110; ++y)
            for (int x = 0; x < W; x += 1) {
                const Pixel q = At(x, y), r = At(x, y > 60 ? y - 8 : y + 8);
                flakes += q.r > r.r + 18 && q.b > r.b + 18 ? 1 : 0;
            }
        printf("    %d snowflake pixels in the sky\n", flakes);
        Check(flakes > 30, "snow is falling (flakes against the sky)");
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        Check(log.find("postfx: snowfall ready") != std::string::npos && log.find("snowfall couldn't be built") == std::string::npos,
              "the snowfall's shaders compile");
        Check(log.find("shader failed") == std::string::npos, "every effect's shader compiles with the snow in it");
    } else if (roostRun) {
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        Check(log.find("postfx: roost ready") != std::string::npos && log.find("postfx: roost's dirt colour ready") != std::string::npos,
              "the roost's shaders compile");
        if (waterSpray)
            Check(log.find("roost: rear tires are throwing water") != std::string::npos, "speeding up in the rain, your rear tire throws water");
        else
            Check(log.find("roost: rear tires are throwing dirt") != std::string::npos, "speeding up, your rear tire throws roost");
        if (snowRoll) {
            size_t offs = 0, at = 0;
            while ((at = log.find("snow tires: OFF the ground", at)) != std::string::npos) {
                ++offs;
                ++at;
            }
            printf("    snow tires: taken off the ground %zu time(s)\n", offs);
            Check(offs == 0, "rolling on the flat, the snow tires' sound is never cut as if in the air");
        }
    } else if (mode == "lightning") {
        // The bolt: white-hot pixels against the sky; the flash: the sky lit round it.
        int bolt = 0, skySum = 0, skyCount = 0;
        for (int y = 5; y < 200; ++y)
            for (int x = 0; x < W; ++x) {
                const Pixel q = At(x, y);
                bolt += q.r > 235 && q.g > 235 && q.b > 235 ? 1 : 0;
                skySum += q.r + q.g + q.b;
                ++skyCount;
            }
        printf("    %d white-hot bolt pixels, the sky's average %d\n", bolt, skySum / skyCount);
        Check(bolt > 15, "a lightning bolt shows in the sky");
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        Check(log.find("postfx: lightning ready") != std::string::npos, "the lightning's shaders compile");
        Check(log.find("lightning: a strike") != std::string::npos, "lightning strikes");
        Check(log.find("shader failed") == std::string::npos, "every effect's shader compiles with the lightning in it");
    } else if (mode == "screendrops") {
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        Check(log.find("postfx: screen drops ready (GLSL 150)") != std::string::npos, "the screen drops' shader compiles (as GLSL 150)");
        Check(log.find("shader failed") == std::string::npos, "every effect's shader compiles with the screen drops in it");
    } else if (mode == "rain") {
        printf("    ground %d %d %d (drawn %d %d %d), sky %d %d %d, box %d %d %d\n", ground.r, ground.g, ground.b,
               drawnGround.r, drawnGround.g, drawnGround.b, sky.r, sky.g, sky.b, box.r, box.g, box.b);
        Check(std::abs(sky.b - sky.r) < std::abs(drawnSky.b - drawnSky.r) / 2, "the sky is overcast grey");
        Check(sky.r + sky.g + sky.b < drawnSky.r + drawnSky.g + drawnSky.b, "and darker than a clear one");
        // Drops: across the sky, pixels lighter than the sky a little above or below them.
        int drops = 0;
        for (int y = 10; y < 110; ++y)
            for (int x = 0; x < W; x += 1) {
                const Pixel q = At(x, y), r = At(x, y > 60 ? y - 12 : y + 12);
                drops += q.r > r.r + 6 && q.b > r.b + 6 ? 1 : 0;
            }
        printf("    %d raindrop pixels in the sky\n", drops);
        Check(drops > 30, "rain is falling (streaks against the sky)");
        // The ground: darker where it's soaked, and over the near ground a spread of lighter
        // (reflecting) puddles and darker wet dirt.
        int darker = 0, lighter = 0, count = 0;
        for (int y = 300; y < H - 10; y += 2)
            for (int x = 10; x < W - 10; x += 2) {
                if (x > W / 2 - 120 && x < W / 2 + 120 && y < 360)
                    continue;  // (the box)
                const Pixel q = At(x, y);
                ++count;
                darker += q.r + q.g + q.b < drawnGround.r + drawnGround.g + drawnGround.b - 40 ? 1 : 0;
                lighter += q.r + q.g + q.b > drawnGround.r + drawnGround.g + drawnGround.b - 10 ? 1 : 0;
            }
        printf("    near ground: %d%% darker (wet), %d%% about as light or lighter (puddles reflecting)\n",
               darker * 100 / count, lighter * 100 / count);
        Check(darker * 100 / count > 30, "the ground is darker: wet");
        Check(lighter > 50, "puddles reflect the sky");
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        Check(log.find("postfx: rainfall ready") != std::string::npos && log.find("rainfall couldn't be built") == std::string::npos,
              "the rainfall's shaders compile");
        Check(log.find("postfx: rain splashes ready") != std::string::npos && log.find("splashes couldn't be built") == std::string::npos,
              "the splashes' shaders compile");
        Check(log.find("carries the wet shine") != std::string::npos, "the bike shader carries the wet shine");
        Check(log.find("shader failed") == std::string::npos, "every effect's shader compiles with the rain in it");
    } else if (mode == "treefog") {
        // Up the blocks' middle, from just above their foot to just below their top: each row's brightness.
        const auto Screen = [&](float wx, float wy, float wz, int& sx, int& sy) {
            const float world[4] = { wx, wy, wz, 1 };
            float eye[4] = {}, clip[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 4; ++k)
                    eye[r] += view[k * 4 + r] * world[k];
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 4; ++k)
                    clip[r] += projection[k * 4 + r] * eye[k];
            sx = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
            sy = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
        };
        int tx, bottom, top, unused;
        Screen(-2.5f, 0.15f, -9.5f, tx, bottom);
        Screen(-2.5f, 2.85f, -9.5f, unused, top);
        // Each row's median across the block (the rain's streaks left out), and the top third's against the
        // bottom third's: over the sky and far ground against over the near ground.
        std::vector<double> rows;
        for (int y = (std::max)(top, 0); y <= (std::min)(bottom, H - 1); ++y) {
            std::vector<double> l;
            for (int x = tx - 12; x <= tx + 12; ++x) {
                const Pixel q = At(x, y);
                l.push_back(0.3 * q.r + 0.59 * q.g + 0.11 * q.b);
            }
            std::nth_element(l.begin(), l.begin() + l.size() / 2, l.end());
            rows.push_back(l[l.size() / 2]);
        }
        const size_t third = rows.size() / 3;
        double upper = 0, lower = 0;
        for (size_t i = 0; i < third; ++i) {
            upper += rows[i] / third;
            lower += rows[rows.size() - 1 - i] / third;
        }
        printf("    the blocks from row %d to %d: top third %.1f, bottom third %.1f (a step of %.1f)\n", top, bottom, upper, lower,
               std::fabs(upper - lower));
        Check(std::fabs(upper - lower) < 3.0, "what's drawn see-through is fogged as far off as it is, alike all the way up");
    } else if (mode == "treeghost" || mode == "treestream" || mode == "treebatch" || mode == "hazesheet" || mode == "softhaze") {
        // The block's middle on screen, and how much its pixels vary (the dirt's grain through it would).
        const float world[4] = { -1.6f, 0.5f, -5.0f, 1 };
        float eye[4] = {}, clip[4] = {};
        for (int r = 0; r < 4; ++r)
            for (int k = 0; k < 4; ++k)
                eye[r] += view[k * 4 + r] * world[k];
        for (int r = 0; r < 4; ++r)
            for (int k = 0; k < 4; ++k)
                clip[r] += projection[k * 4 + r] * eye[k];
        const int tx = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
        const int ty = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
        double sum = 0, sum2 = 0;
        int n = 0;
        for (int y = ty - 12; y <= ty + 12; y += 2)
            for (int x = tx - 12; x <= tx + 12; x += 2) {
                const Pixel q = At(x, y);
                const double l = 0.3 * q.r + 0.59 * q.g + 0.11 * q.b;
                sum += l;
                sum2 += l * l;
                ++n;
            }
        const double mean = sum / n, spread = std::sqrt(std::fmax(sum2 / n - mean * mean, 0.0));
        printf("    the block at (%d, %d): brightness %.1f, varying by %.2f\n", tx, ty, mean, spread);
        if (mode != "hazesheet" && mode != "softhaze")
            Check(spread < 2.0, "what's drawn see-through over the dirt keeps its own look (no grain, AO or shadow through it)");
        if (mode == "treebatch" || mode == "hazesheet" || mode == "softhaze") {
            // (Trees drawn many to a draw, its box hundreds of metres across: never taken for a stadium's haze -
            // taken for it, they weren't drawn again for their depth and the ground's look went over them.)
            std::string log;
            FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
            if (in) {
                char buffer[4096];
                size_t got;
                while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                    log.append(buffer, got);
                fclose(in);
            }
            if (mode == "softhaze")
                Check(log.find("soft all over") != std::string::npos,
                      "a see-through picture soft all over (a stadium's low fog, in pieces too small to tell by size) is taken for haze");
            else if (mode == "treebatch")
                Check(!log.empty() && log.find("haze or a glow") == std::string::npos && log.find("soft all over") == std::string::npos,
                      "trees drawn many to a draw (its box 400 units across, each one small) aren't taken for haze");
            else
                Check(log.find("haze or a glow") != std::string::npos,
                      "a see-through sheet 300 units across (a stadium's haze) is taken for haze: the ground behind keeps its look");
        }
    } else if (mode == "skyghost") {
        // Where the green block is on screen (its middle), and the sky beside it.
        float eye[4] = {}, clip[4] = {};
        const float world[4] = { ghostAt[0], ghostAt[1], ghostAt[2], 1 };
        for (int r = 0; r < 4; ++r)
            for (int k = 0; k < 4; ++k)
                eye[r] += view[k * 4 + r] * world[k];
        for (int r = 0; r < 4; ++r)
            for (int k = 0; k < 4; ++k)
                clip[r] += projection[k * 4 + r] * eye[k];
        const int gx = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
        const int gy = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
        const Pixel ghost = At(gx, gy), beside = At(gx + 160 < W - 5 ? gx + 160 : W - 5, gy);
        printf("    the green block at (%d, %d): %d %d %d; the sky beside it %d %d %d\n", gx, gy, ghost.r, ghost.g, ghost.b, beside.r,
               beside.g, beside.b);
        Check(ghost.g > ghost.r + 10 && ghost.g > ghost.b, "what's drawn over the sky without depth keeps its own colour (not painted as sky)");
        Check(beside.r > beside.g, "the sky itself still takes the dusk glow");
    } else if (mode == "night") {
        // Corners on both sides of the screen's diagonals: every pass must cover the whole window.
        const Pixel skyLeft = At(20, 20), skyRight = At(W - 20, 20), groundLeft = At(20, H - 20), groundRight = At(W - 20, H - 20);
        Check(ground.r < 45 && ground.r < drawnGround.r / 2, "the ground is dark");
        Check(sky.b > sky.r && sky.r < 40 && sky.b < 80, "the sky is a dark night blue");
        Check(skyLeft.r < 40 && skyRight.r < 40 && groundLeft.r < 45 && groundRight.r < 45 && box.r < 100,
              "the whole picture is graded, to every corner");
        // The game's sun was turned: what reached the shader isn't what the game sent.
        using PFN_GetUniformfv = void(APIENTRY*)(GLuint, GLint, GLfloat*);
        const auto getUniform = reinterpret_cast<PFN_GetUniformfv>(p_wglGetProcAddress("glGetUniformfv"));
        GLfloat light[4] = {};
        if (getUniform)
            getUniform(object, oLight, light);
        printf("    light sent (%.2f %.2f %.2f), the shader got (%.2f %.2f %.2f)\n", sunEye[0], sunEye[1], sunEye[2],
               light[0], light[1], light[2]);
        const float length = std::sqrt(light[0] * light[0] + light[1] * light[1] + light[2] * light[2]);
        Check(oLight >= 0 && length > 0.5f &&
                  std::fabs(light[0] - sunEye[0]) + std::fabs(light[1] - sunEye[1]) + std::fabs(light[2] - sunEye[2]) > 0.1f,
              "the time of day moved the game's sun");
    } else if (mode == "dof" || mode == "motion") {
        // Across the middle of the box: a sharp edge goes from ground to red in a pixel or two.
        int partial = 0;
        for (int x = W / 2 - 120; x < W / 2 + 120; ++x) {
            const Pixel p = At(x, 256);
            partial += p.r > 130 && p.r < 190 ? 1 : 0;
        }
        printf("    %d partly red pixels across the box's edges\n", partial);
        Check(partial >= 8, mode == "dof" ? "the box (out of focus) has soft edges" : "the box is smeared by the turning camera");
        Check(hudPixel.r == 255, "the HUD stays sharp");
    } else if (farTower) {
        // The tower's shadow on the ground ahead (3 right), against the same place on the left.
        int px[2] = {}, py[2] = {};
        for (int k = 0; k < 2; ++k) {
            const float world[4] = { k ? -3.0f : 3.0f, 0.0f, -5.0f, 1 };
            float eye[4] = {}, clip[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    eye[r] += view[j * 4 + r] * world[j];
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    clip[r] += projection[j * 4 + r] * eye[j];
            px[k] = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
            py[k] = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
        }
        const Pixel shaded = At(px[0], py[0]), sunny = At(px[1], py[1]);
        printf("    far tower's shadow: ground right %d %d %d, left %d %d %d\n", shaded.r, shaded.g, shaded.b, sunny.r, sunny.g, sunny.b);
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        const size_t at = log.find("objects cast shadow-map shadows (");
        printf("    log: %s\n", at == std::string::npos ? "-" : log.substr(at, log.find('\n', at) - at).c_str());
        if (mode == "longshadow") {
            Check(log.find("(150 m around the camera, 8192x8192)") != std::string::npos, "shadow distance 150 m at 8192");
            Check(shaded.r + 25 < sunny.r, "a tall tower far behind you throws its shadow into view");
        } else if (mode == "longsharp") {
            // Across the tower's 1-unit-wide shadow, 5 units ahead: dark in the middle and a narrow
            // edge (one map stretched over 300 m would smear it to a faint grey band).
            int darkest = 255, soft = 0;
            for (int k = 0; k <= 60; ++k) {
                const float world[4] = { 1.5f + k * 0.05f, 0.0f, -5.0f, 1 };
                float eye[4] = {}, clip[4] = {};
                for (int r = 0; r < 4; ++r)
                    for (int j = 0; j < 4; ++j)
                        eye[r] += view[j * 4 + r] * world[j];
                for (int r = 0; r < 4; ++r)
                    for (int j = 0; j < 4; ++j)
                        clip[r] += projection[j * 4 + r] * eye[j];
                const int x = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
                const int y = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
                const int red = At(x, y).r;
                darkest = red < darkest ? red : darkest;
                soft += red > 82 && red < 108 ? 1 : 0;  // neither in the shadow nor out of it
            }
            printf("    across the tower's shadow: darkest %d, %d of 61 places on its soft edge\n", darkest, soft);
            Check(log.find("(150 m around the camera, 2048x2048)") != std::string::npos, "shadow distance 150 m at 2048");
            Check(darkest <= 82, "a thin shadow near you is fully dark at 150 m (not smeared out)");
            Check(soft <= 12, "and its edge is sharp");
        } else {
            Check(log.find("(18 m around the camera, 4096x4096)") != std::string::npos,
                  "an old ini's ShadowDistance=60 (feet) and ShadowMapSize=4096 read as before: 18 m at 4096");
        }
    } else if (mode == "offscreen" || stadium || hillTree || decal) {
        std::string log;
        if (FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO)) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        const bool overheadOut = log.find("left out an object all overhead") != std::string::npos;
        if (hillTree) {
            Check(!overheadOut, "no stadium: something all above the camera (a tree up a hill) still casts");
            Check(log.find("has a stadium") == std::string::npos, "and the track isn't taken for a stadium");
        } else if (stadium) {
            Check(log.find("has a stadium") != std::string::npos, "the roof makes the track a stadium");
            Check(overheadOut, "where things all overhead are left out (the stands, the lights)");
        }
        // Ground 3.5 m ahead and 1 m right (in the tower's shadow) against 1 m left (in the sun).
        const Pixel shaded = At(604, 374), sunny = At(356, 374);
        printf("    ground right %d %d %d (tower's shadow), left %d %d %d\n", shaded.r, shaded.g, shaded.b, sunny.r, sunny.g, sunny.b);
        if (decal) {
            Check(shaded.r + 25 < sunny.r, "a decal lying on the ground in the tower's shadow is shaded (not taken for see-through)");
        } else {
            Check(shaded.r + 25 < sunny.r, "something off screen casts a shadow (shadow map)");
            Check(Near(sunny, drawnGround, 3), "ground in the sun stays as it was (see-through dust casts no block)");
        }
        Check(Near(box, drawnBox, 3), "the object in front isn't shadowed by itself");
    } else if (mode == "headlightup" || mode == "headlightdown") {
        // Up the middle of the picture, from the bottom: how far out the beam lights the ground. (Level,
        // the default: the ground at y 210 is ~28, at y 360 ~157, at y 480 ~120.)
        printf("    beam up the middle (aim %s):", mode == "headlightup" ? "+15" : "-20");
        for (int y = H - 10; y >= 200; y -= 10)
            printf(" %d", At(W / 2, y).r);
        printf("\n");
        if (mode == "headlightup") {
            Check(At(W / 2, 210).r > 60, "aimed up, the headlight lights the ground further ahead");
        } else {
            Check(At(W / 2, 360).r < 60, "aimed down, it doesn't reach as far");
            Check(At(W / 2, 480).r > 90, "and still lights the ground right in front of the bike");
        }
    } else if (mode == "headlight" || mode == "headlightamber" || mode == "headlightrainbow") {
        const Pixel pool = At(W / 2, 330), side = At(30, 330), corner = At(W - 20, H - 20);
        printf("    headlight pool %d %d %d, beside it %d %d %d, corner %d %d %d\n", pool.r, pool.g, pool.b, side.r, side.g,
               side.b, corner.r, corner.g, corner.b);
        // (The rainbow's colour depends on the moment: its brightest channel is what lights.)
        const int brightest = pool.r > pool.g ? (pool.r > pool.b ? pool.r : pool.b) : (pool.g > pool.b ? pool.g : pool.b);
        Check((mode == "headlightrainbow" ? brightest : pool.r) > 90 && pool.r + pool.g + pool.b > (side.r + side.g + side.b) * 2,
              "the headlight lights the ground ahead");
        Check(side.r < 45 && corner.r < 45, "outside the beam it stays night");
        Check(sky.r < 40, "the headlight doesn't light the sky");
        // (The ground's own colour is brownish: lit white it reads about 151 119 88.)
        if (mode == "headlightamber")
            Check(pool.b * 10 < pool.r * 3 && pool.g * 10 < pool.r * 7, "an amber headlight lights it amber (blue and green well under red)");
        else if (mode == "headlight")
            Check(pool.b * 2 > pool.r && pool.g * 10 > pool.r * 7, "a white one lights it as it is (not amber)");
    } else if (mode == "narrowbeam") {
        // A narrow beam is skinnier, but still lights the ground from the plate out.
        const Pixel ahead = At(W / 2, 330), closeBy = At(W / 2, H - 40), aside = At(W / 2 + 110, 330);
        printf("    narrow beam: ahead %d, near the bike %d, beside it %d\n", ahead.r, closeBy.r, aside.r);
        Check(ahead.r > 90 && closeBy.r > 90, "a narrow beam still lights the ground from the plate out");
        const Pixel underPlate = At(W / 2, H - 8);
        printf("    right in front of the plate %d\n", underPlate.r);
        Check(underPlate.r > 60, "the light starts right in front of the plate");
        Check(aside.r < 45, "a narrow beam is skinnier");
    }
    if (timing && gpuTimed && timedFrames > 0)
        printf("    gpu: %.3f ms per frame (start to end of its drawing, before the swap)\n", gpuMs / timedFrames);
    if (false) {
    } else if (snowTiming) {
        printf("    %s: %.3f ms per frame (%d frames)\n",
               mode == "snowperf" ? "snow at 100%, snowfall 100%" : mode == "snowperf0" ? "snow off"
               : mode == "dirtperf" ? "dirt detail" : mode == "rainperf" ? "rain at 100%, puddles 80%"
               : mode == "treefogperf" ? "rain, 800 see-through draws"
               : mode == "crowdperf" ? "dusk, a crowd of 1200 see-through draws (rewritten every 300)"
               : mode == "crowdtexperf" ? "dusk, a crowd of 1200 see-through draws, a texture each (rewritten every 300)"
               : "dirt detail with Ultra graphics",
               timedMs / timedFrames, timedFrames);
    } else if (timing) {
        printf("    %s: %.3f ms per frame with 800 shadow casters (%d frames)\n",
               mode != "shadowperf0" ? "drawn together" : "one at a time", timedMs / timedFrames, timedFrames);
    } else if (mode == "tires" || mode == "tiresfeet" || mode == "tiresair") {
        const float u = mode == "tiresfeet" ? 3.2808f : 1.0f;
        // Where world points land on the screen (y from the top).
        const auto ToPixel = [&](float x, float y, float z, int& px, int& py) {
            const float world[4] = { x, y, z, 1 };
            float eye[4] = {}, clip[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 4; ++k)
                    eye[r] += view[k * 4 + r] * world[k];
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 4; ++k)
                    clip[r] += projection[k * 4 + r] * eye[k];
            px = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
            py = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
        };
        int mx = 0, my = 0, bx = 0, by = 0, tx = 0, ty = 0, ox = 0, oy = 0;
        ToPixel(-1.5f * u, 0.0f, -4.5f * u, mx, my);   // on the rear wheel's track, behind the bike
        ToPixel(-1.5f * u, 0.0f, -3.9f * u, bx, by);   // the same, 60 cm closer: untouched ground
        const float rearX = (-5.5f + 11 * 0.45f + 0.25f) * u;
        ToPixel(rearX - 0.27f * u, 0.26f * u, -4.5f * u, tx, ty);  // the lower back of the rear tire
        ToPixel(rearX, (0.36f + 0.62f) * u, -4.5f * u, ox, oy);   // the wheel's square, well above the tire
        const Pixel mark = At(mx, my), beside = At(bx, by), tire = At(tx, ty), above = At(ox, oy);
        printf("    tire track %d %d %d, beside it %d %d %d; tire %d %d %d, above it %d %d %d\n", mark.r, mark.g, mark.b,
               beside.r, beside.g, beside.b, tire.r, tire.g, tire.b, above.r, above.g, above.b);
        if (mode == "tiresair") {  // the same ride 1.2 m up: the wheels turn, nothing presses into the ground
            Check(Near(mark, drawnGround, 3), "no ruts while the bike is in the air");
        } else {
            Check(mark.r + 20 < beside.r, "the rear tire leaves a groove behind it");
            Check(Near(beside, drawnGround, 3), "the ground beside the track is untouched");
            Check(tire.r > tire.b + 25, "the tire is caked with mud");
            // (The test wheel is a 2 m square: higher up it is still the wheel's own draw, which the
            // tire dirt now goes on. On a real bike the wheel model is the wheel.)
            (void)above;
            if (mode == "tires") {
                // The ground right next to the rear tire's contact (12 cm ahead, 6 cm towards the
                // camera) against the same place 1 m further ahead (as far from the front tire's rut,
                // away from the rear tire): ground both, not mud painted around the tire.
                int gx = 0, gy = 0, fx = 0, fy = 0;
                ToPixel(rearX + 0.12f, 0.0f, -4.5f + 0.06f, gx, gy);
                ToPixel(rearX + 1.12f, 0.0f, -4.5f + 0.06f, fx, fy);
                const Pixel next = At(gx, gy), ahead = At(fx, fy);
                printf("    ground next to the rear tire %d %d %d, the same 1 m ahead %d %d %d\n", next.r, next.g, next.b,
                       ahead.r, ahead.g, ahead.b);
                Check(Near(next, ahead, 5), "no square of mud on the ground under the tire");
            }
        }
        if (mode == "tires") {
            // Flicker: the mud on the rear tire at the same places on the wheel, frame 10 and 11 (at
            // 27 m/s it turns ~73 degrees a frame). A pattern that jumps changes there; blurred, not.
            double before = 0, after = 0;
            int samples = 0;
            for (int k = 0; k < 48; ++k) {
                const float a = k * (6.2831853f / 48.0f);
                int x[2], y[2];
                for (int fr = 0; fr < 2; ++fr) {
                    const float axleX = -5.5f + (10 + fr) * 0.45f + 0.25f;
                    ToPixel(axleX + 0.29f * std::cos(a), 0.36f + 0.29f * std::sin(a), -4.5f, x[fr], y[fr]);
                }
                if (x[0] < 0 || x[0] >= W || y[0] < 0 || y[0] >= H || x[1] < 0 || x[1] >= W || y[1] < 0 || y[1] >= H)
                    continue;
                before += rgbBefore[(static_cast<size_t>(H - 1 - y[0]) * W + x[0]) * 3];
                after += At(x[1], y[1]).r;
                ++samples;
            }
            // The mud turns with the tire now (it's on it, like its tread): how much of it there is
            // round the tire must hold steady from one frame to the next.
            const double diff = samples > 0 ? std::fabs(before - after) / samples : 99.0;
            printf("    tire dirt round the tire a frame apart: average red differs by %.1f (%d places)\n", diff, samples);
            Check(samples > 30 && diff < 4.0, "the mud on a fast-turning tire doesn't flicker from frame to frame");
            double low = 1.0, high = 0.0;
            printf("    muddy share of the rear tire, frames 4-11 (from when it's found):");
            for (int f3 = 4; f3 <= 11; ++f3) {
                printf(" %.2f", tireCover[f3]);
                low = std::fmin(low, tireCover[f3]);
                high = std::fmax(high, tireCover[f3]);
            }
            printf("\n");
            Check(low > 0.2 && high - low < 0.3, "the mud stays on the tire every frame (it doesn't come and go)");
        }
    } else if (tiresLate) {
        printf("    muddy share of the rear tire, frames 3-11 (turned on at frame 6):");
        for (int f3 = 3; f3 <= 11; ++f3)
            printf(" %.2f", tireCover[f3]);
        printf("\n");
        Check(tireCover[3] < 0.05 && tireCover[5] < 0.05, "with the tire dirt off, no mud on the tire");
        Check(std::fmin(tireCover[9], std::fmin(tireCover[10], tireCover[11])) > 0.2,
              "turned on while riding, the mud comes on the tire");
    } else if (hiddenWheels) {
        // What the log says about the wheels: found while drawn, and never lost after.
        std::string log;
        // The DLL still has it open for writing: share it.
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        size_t at = 0;
        while ((at = log.find("tire marks:", at)) != std::string::npos) {
            const size_t end = log.find('\n', at);
            printf("    log: %s\n", log.substr(at, end == std::string::npos ? std::string::npos : end - at).c_str());
            at = end;
        }
        for (size_t from = 0; (from = log.find("shadow map:", from)) != std::string::npos;) {
            const size_t end = log.find('\n', from);
            printf("    log: %s\n", log.substr(from, end == std::string::npos ? std::string::npos : end - from).c_str());
            from = end;
        }
        Check(log.find("can't be right; learning it again") != std::string::npos,
              "a wheel learnt off the bike's centreline is thrown away, not used");
        Check(log.find("tire marks: your wheels found") != std::string::npos, "the wheels are found while they're drawn");
        Check(log.find("tire marks: your wheels lost") == std::string::npos,
              "wheels the game stops drawing stay on your bike (not lost)");
        for (const char* wheel : { "rear", "front" }) {
            const std::string kept = std::string("shadow map: kept your ") + wheel + " wheel's draw call";
            const std::string cast = std::string("shadow map: your ") + wheel + " wheel isn't drawn by the game here: a tire and hub";
            Check(log.find(kept) != std::string::npos, (std::string("the ") + wheel + " wheel's draw call is kept while it's drawn").c_str());
            Check(log.find(cast) != std::string::npos, (std::string("the ") + wheel + " wheel still casts a shadow once it isn't drawn").c_str());
        }
    } else if (bodyShadow) {
        // (Its shadow's shape is the stand-ins' - learnt from this small torso piece - so only that
        // the piece left out after frame 15 was cast along with the one still drawn. Compare its
        // frame with MXCAM_TEST_OWN_RIDER_IMMEDIATE: the same, pixel for pixel.)
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        Check(log.find("piece(s) of your rider the game leaves out (your body)") != std::string::npos,
              "the torso piece left out is cast along with the piece still drawn");
    } else if (headShadow) {
        // Where the head's shadow lands: from the middle of the head (about the eye) along the sun
        // down to the ground, onto the screen; and the same spot mirrored to the left (in the sun).
        float sunWorld[3];
        for (int r = 0; r < 3; ++r)  // eye space -> world: the view's rotation, transposed
            sunWorld[r] = view[r * 4] * sunEye[0] + view[r * 4 + 1] * sunEye[1] + view[r * 4 + 2] * sunEye[2];
        const float t = 1.6f / sunWorld[1];
        const float spot[2][3] = { { -sunWorld[0] * t, 0.0f, -sunWorld[2] * t }, { sunWorld[0] * t, 0.0f, -sunWorld[2] * t } };
        int px[2] = {}, py[2] = {};
        for (int k = 0; k < 2; ++k) {
            const float world[4] = { spot[k][0], spot[k][1], spot[k][2], 1 };
            float eye[4] = {}, clip[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    eye[r] += view[j * 4 + r] * world[j];
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    clip[r] += projection[j * 4 + r] * eye[j];
            px[k] = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
            py[k] = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
        }
        const Pixel shade = At(px[0], py[0]), sunny = At(px[1], py[1]);
        printf("    head's shadow at (%.1f, %.1f) m: pixel %d,%d is %d %d %d; mirrored %d,%d is %d %d %d\n", spot[0][0],
               spot[0][2], px[0], py[0], shade.r, shade.g, shade.b, px[1], py[1], sunny.r, sunny.g, sunny.b);
        Check(shade.r + 20 < sunny.r, "your head casts a shadow in first person, with no helmet drawn");
        {
            // The torso's: from its upper part (1.05 m up, under the eye; lower down it falls off the
            // bottom of the picture), the same way.
            const float tt = 1.05f / sunWorld[1];
            const float torsoSpot[4] = { -sunWorld[0] * tt, 0.0f, -sunWorld[2] * tt, 1 };
            const float mirrored[4] = { sunWorld[0] * tt, 0.0f, -sunWorld[2] * tt, 1 };
            int tx[2] = {}, ty[2] = {};
            for (int k = 0; k < 2; ++k) {
                const float* world = k == 0 ? torsoSpot : mirrored;
                float eye[4] = {}, clip[4] = {};
                for (int r = 0; r < 4; ++r)
                    for (int j = 0; j < 4; ++j)
                        eye[r] += view[j * 4 + r] * world[j];
                for (int r = 0; r < 4; ++r)
                    for (int j = 0; j < 4; ++j)
                        clip[r] += projection[j * 4 + r] * eye[j];
                tx[k] = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
                ty[k] = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
            }
            const bool onScreen = tx[0] >= 0 && tx[0] < W && ty[0] >= 0 && ty[0] < H && tx[1] >= 0 && tx[1] < W && ty[1] >= 0 && ty[1] < H;
            const Pixel torsoShade = onScreen ? At(tx[0], ty[0]) : Pixel{}, torsoSunny = onScreen ? At(tx[1], ty[1]) : Pixel{};
            printf("    torso's shadow at (%.1f, %.1f) m: pixel %d,%d is %d; mirrored %d,%d is %d\n", torsoSpot[0], torsoSpot[2],
                   tx[0], ty[0], torsoShade.r, tx[1], ty[1], torsoSunny.r);
            Check(onScreen && torsoShade.r + 20 < torsoSunny.r, "your torso casts a shadow in first person");
            // From the head down to the torso, every 5 cm: shaded all the way (the head isn't apart).
            int gaps = 0, lightest = 0;
            for (float h = 1.6f; h >= 1.05f; h -= 0.05f) {
                const float th = h / sunWorld[1];
                const float world[4] = { -sunWorld[0] * th, 0.0f, -sunWorld[2] * th, 1 };
                float eye[4] = {}, clip[4] = {};
                for (int r = 0; r < 4; ++r)
                    for (int j = 0; j < 4; ++j)
                        eye[r] += view[j * 4 + r] * world[j];
                for (int r = 0; r < 4; ++r)
                    for (int j = 0; j < 4; ++j)
                        clip[r] += projection[j * 4 + r] * eye[j];
                const int x = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
                const int y = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
                if (x < 0 || x >= W || y < 0 || y >= H)
                    continue;
                const int r = At(x, y).r;
                lightest = r > lightest ? r : lightest;
                gaps += r + 20 < drawnGround.r ? 0 : 1;
            }
            printf("    head to torso: lightest %d (sunny ground %d), %d gap(s)\n", lightest, drawnGround.r, gaps);
            Check(gaps == 0, "the head's shadow joins the torso's (no gap at the neck)");
        }
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        Check(log.find("a helmet shape stands in for it") != std::string::npos, "the log says a helmet shape stands in");
        Check(log.find("a torso shape on your rider's shoulders and hips stands in for it") != std::string::npos,
              "the log says a torso shape on your rider's own shoulders and hips stands in for your torso");
        // Where the game's arms start, the shoulder joints (the rider's upper arm bones: 25 cm either
        // side, 0.85 m up, 10 cm ahead of the camera here): both in the shadow, so the arms join it.
        for (int k = 0; k < 2; ++k) {
            const float jx = k ? 0.25f : -0.25f, jy = 0.85f, jz = -0.1f;
            const float th = jy / sunWorld[1];
            const float world[4] = { jx - sunWorld[0] * th, 0.0f, jz - sunWorld[2] * th, 1 };
            float eye[4] = {}, clip[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    eye[r] += view[j * 4 + r] * world[j];
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    clip[r] += projection[j * 4 + r] * eye[j];
            const int x = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
            const int y = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
            const bool on = x >= 0 && x < W && y >= 0 && y < H;
            const int r = on ? At(x, y).r : -1;
            printf("    %s shoulder's shadow at pixel %d,%d: %d\n", k ? "right" : "left", x, y, r);
            Check(on && r + 20 < drawnGround.r, k ? "the right shoulder (where the arm starts) is in the shadow"
                                                   : "the left shoulder (where the arm starts) is in the shadow");
        }
    } else if (rivalRoost) {
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        const size_t at = log.find("throwing roost");
        int most = 0;
        for (size_t p = at; p != std::string::npos; p = log.find("throwing roost", p + 1)) {
            const size_t m = log.find("at most ", p);
            if (m != std::string::npos)
                most = atoi(log.c_str() + m + 8) > most ? atoi(log.c_str() + m + 8) : most;
        }
        printf("    other bikes throwing roost at once: at most %d\n", most);
        Check(most >= 1, "another bike speeding up throws roost (found by its wheels)");
    } else if (rivalStep) {
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        Check(log.find("is a wheel") != std::string::npos, "another bike's wheels updated in steps (as over the network) are learnt");
    } else if (bikeDirtTest) {
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        for (const char* topic : { "bike dirt:", "found your bike", "carries the tire dirt" })
            for (size_t from = 0; (from = log.find(topic, from)) != std::string::npos;) {
                const size_t end = log.find('\n', from);
                printf("    log: %s\n", log.substr(from, end == std::string::npos ? std::string::npos : end - from).c_str());
                from = end;
            }
        // Each panel's middle on screen (yours over the front half of its wheelbase; the other bike's,
        // 1 m nearer, over the back half of its): the average colour round it.
        const float u = 3.2808f;
        const auto Average = [&](float x, float y, float z, double out[3]) {
            const float world[4] = { x, y, z, 1 };
            float eye[4] = {}, clip[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    eye[r] += view[j * 4 + r] * world[j];
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    clip[r] += projection[j * 4 + r] * eye[j];
            const int px = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
            const int py = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
            int n = 0;
            out[0] = out[1] = out[2] = 0;
            for (int dy = -6; dy <= 6; ++dy)
                for (int dx = -10; dx <= 10; ++dx) {
                    const int qx = px + dx, qy = py + dy;
                    if (qx < 0 || qx >= W || qy < 0 || qy >= H)
                        continue;
                    const Pixel c = At(qx, qy);
                    out[0] += c.r;
                    out[1] += c.g;
                    out[2] += c.b;
                    ++n;
                }
            for (int k = 0; k < 3; ++k)
                out[k] /= n > 0 ? n : 1;
            printf("    at pixel (%d, %d)\n", px, py);
        };
        double mine[3], theirs[3];
        Average(lastX0 + 1.45f * u, 0.46f * u, -4.35f * u, mine);
        Average(lastX0 + 0.55f * u, 0.46f * u, -3.35f * u, theirs);
        printf("    your bike's panel: %.0f %.0f %.0f; the other bike's: %.0f %.0f %.0f\n", mine[0], mine[1], mine[2], theirs[0], theirs[1],
               theirs[2]);
        Check(log.find("bike dirt: on a part of your bike") != std::string::npos, "the log says the bike dirt went on a part of your bike");
        Check(mine[0] - mine[2] > 15.0 && mine[0] < 190.0, "your bike's light grey panel has mud on it (browner and darker)");
        // (The grate, flat at the ground, is seen edge on: the log says whether it had the dirt - its
        // mesh is the only one of 12 indices.)
        Check(log.find("on a part of your bike (program") != std::string::npos && log.find(" 12 indices, its middle") == std::string::npos,
              "a grate under your bike, along with it, never has the dirt");
        if (mode == "riderdirt") {
            for (size_t from = 0; (from = log.find("rider dirt:", from)) != std::string::npos;) {
                const size_t end = log.find('\n', from);
                printf("    log: %s\n", log.substr(from, end == std::string::npos ? std::string::npos : end - from).c_str());
                from = end;
            }
            // Your rider's leg panel (rest x 0.2, z -0.6..-0.1: world x0 + 0.75..1.25 m, 4.3 m off), low (its
            // shin) and high (its hip); the other rider's (rest z 0.35..0.85: x0 - 0.2..0.3 m, 3.3 m off).
            double shin[3], hip[3], theirLeg[3];
            Average(lastX0 + 1.12f * u, 0.17f * u, -4.3f * u, shin);  // (under the other bike's panel, nearer the camera)
            Average(lastX0 + 1.0f * u, 0.85f * u, -4.3f * u, hip);
            Average(lastX0 + 0.05f * u, 0.3f * u, -3.3f * u, theirLeg);
            printf("    your rider's leg: low %.0f %.0f %.0f, high %.0f %.0f %.0f; the other rider's: %.0f %.0f %.0f\n", shin[0], shin[1],
                   shin[2], hip[0], hip[1], hip[2], theirLeg[0], theirLeg[1], theirLeg[2]);
            Check(log.find("rider dirt: on your rider (program") != std::string::npos, "the log says the rider dirt went on your rider");
            Check(shin[0] - shin[2] > 25.0 && shin[0] < 170.0, "your rider's shin has mud on it (browner and darker)");
            Check(shin[0] - shin[2] > hip[0] - hip[2] + 10.0 && hip[0] > shin[0] + 20.0, "more on the boots than up at the hip - and even at 100% not one brown coat");
            Check(std::fabs(theirLeg[0] - theirLeg[2]) < 8.0 && theirLeg[0] > 180.0, "the other rider, 1 m beside yours, has none");
            // Helmets: yours (behind the other rider's on screen: the log says), the other rider's (on screen).
            double theirHelmet[3];
            Average(lastX0 + 0.66f * u, 1.425f * u, -3.5f * u, theirHelmet);
            printf("    the other rider's helmet: %.0f %.0f %.0f\n", theirHelmet[0], theirHelmet[1], theirHelmet[2]);
            Check(log.find("rider dirt: on your helmet (program") != std::string::npos && log.find(", 12 indices)") != std::string::npos,
                  "your helmet has the rider dirt");
            Check(log.find(", 6 indices)") == std::string::npos && std::fabs(theirHelmet[0] - theirHelmet[2]) < 8.0 && theirHelmet[0] > 180.0,
                  "the other rider's helmet, 1 m beside yours, has none");
        }
        double twin[3];
        Average(lastX0 + 1.45f * u, 0.16f * u, -4.1f * u, twin);
        printf("    the same panel drawn again lower on your bike: %.0f %.0f %.0f\n", twin[0], twin[1], twin[2]);
        Check(twin[0] - twin[2] > 15.0 && twin[0] < 190.0, "one mesh drawn twice on your bike: both have mud");
        Check(std::fabs(theirs[0] - theirs[2]) < 8.0 && theirs[0] > 180.0, "the other bike's panel, 1 m beside yours, has none");
        // Another bike's part (of another model) stood against yours, inside your bike's box, once
        // yours is learnt: its side towards the camera.
        double intruder[3];
        Average(lastX0 + 1.45f * u, 0.86f * u, -4.2f * u, intruder);
        printf("    another bike's part against yours: %.0f %.0f %.0f\n", intruder[0], intruder[1], intruder[2]);
        // (Learnt only from your bike as found, over 4 m: lost early - MXCAM_TEST_LOSE_BIKE under frame
        // 100 - it never is, and until it is, what's in your bike's box has the dirt.)
        const char* lose = getenv("MXCAM_TEST_LOSE_BIKE");
        if (!lose || atoi(lose) >= 100) {
            Check(log.find("bike dirt: learnt a part of your bike") != std::string::npos, "riding, your bike's own parts are learnt");
            Check(sawIntruder, "another bike's part was drawn against yours");
            Check(std::fabs(intruder[0] - intruder[2]) < 8.0 && intruder[0] > 150.0,
                  "another bike's part stood against yours (in your bike's box) has no dirt");
        }
        // The other bike's front tire (its axle 1.73 m ahead of its origin, clear of its panel): your
        // wheels' mud, found at your axles, never on it. (Yours aren't drawn by the end.) The mud is a
        // ring round the tread (the hub's clean): three places on it right of the middle, where the
        // tire square, turned, reaches 62 pixels out and the hub 40 (above it's sky, below ground).
        double theirTire[3] = {};
        {
            const float world[4] = { lastX0 + 1.73f * u, 0.36f * u, -3.5f * u, 1 };
            float eye[4] = {}, clip[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    eye[r] += view[j * 4 + r] * world[j];
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    clip[r] += projection[j * 4 + r] * eye[j];
            const int px = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
            const int py = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
            const int spots[3][2] = { { 48, 0 }, { 52, -6 }, { 52, 6 } };
            int n = 0;
            for (const auto& spot : spots)
                for (int dy = -2; dy <= 2; ++dy)
                    for (int dx = -2; dx <= 2; ++dx) {
                        const int qx = px + spot[0] + dx, qy = py + spot[1] + dy;
                        if (qx < 0 || qx >= W || qy < 0 || qy >= H)
                            continue;
                        const Pixel c = At(qx, qy);
                        theirTire[0] += c.r;
                        theirTire[1] += c.g;
                        theirTire[2] += c.b;
                        ++n;
                    }
            for (double& c : theirTire)
                c /= n > 0 ? n : 1;
        }
        printf("    the other bike's front tire, round its tread: %.0f %.0f %.0f\n", theirTire[0], theirTire[1], theirTire[2]);
        if (mode == "bikedirtall")  // (every bike's tires on: theirs too - never their bike's body)
            Check(theirTire[0] - theirTire[2] > 10.0, "with every bike's tire dirt on, the other bike's tire has mud");
        else
            Check(theirTire[0] - theirTire[2] < 10.0, "the other bike's tire, 1 m beside yours, has no mud");
        if (mode != "bikedirtall")  // (every bike's: yours are muddied as one of every bike's first)
            Check(log.find("tire dirt: mud on a wheel at your rear axle") != std::string::npos &&
                      log.find("tire dirt: mud on a wheel at your front axle") != std::string::npos,
                  "your tires get their mud from where they sit on your bike too (not only from the wheel tracker)");
        // (Run with MXCAM_TEST_LOSE_BIKE=<frame>: your bike not found from then on - the dirt stays,
        // following its biggest part.)
        if (getenv("MXCAM_TEST_LOSE_BIKE")) {
            Check(log.find("following its biggest part") != std::string::npos, "with your bike lost, the dirt is held, following its biggest part");
            Check(log.find("no dirt till it is") == std::string::npos, "and never lets go of it");
        }
        // (MXCAM_TEST_WHEELS_UNSEEN: your wheels never known to turn - their mud from their shape, at once.)
        if (getenv("MXCAM_TEST_WHEELS_UNSEEN") && mode == "bikedirtall")
            Check(log.find("a wheel of a bike's, from its shape") != std::string::npos,
                  "every bike's tires get their mud from their shape (a pair a wheelbase apart) before they're seen turning");
        else if (getenv("MXCAM_TEST_WHEELS_UNSEEN"))
            Check(log.find("by its shape, not seen turning yet") != std::string::npos, "your tires get their mud from their shape before they're seen turning");
    } else if (rival) {
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        for (const char* topic : { "tire marks:", "wheel on its own", "found your bike" })
            for (size_t from = 0; (from = log.find(topic, from)) != std::string::npos;) {
                const size_t end = log.find('\n', from);
                printf("    log: %s\n", log.substr(from, end == std::string::npos ? std::string::npos : end - from).c_str());
                from = end;
            }
        // The other bike's track (1 m further away) behind where it is at the end, against untouched
        // ground well off both tracks: no ruts of yours in it.
        const float u = 3.2808f;
        const auto Project = [&](float x, float z, int& px, int& py) {
            const float world[4] = { x, 0.0f, z, 1 };
            float eye[4] = {}, clip[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    eye[r] += view[j * 4 + r] * world[j];
            for (int r = 0; r < 4; ++r)
                for (int j = 0; j < 4; ++j)
                    clip[r] += projection[j * 4 + r] * eye[j];
            px = static_cast<int>((clip[0] / clip[3] * 0.5f + 0.5f) * W);
            py = H - 1 - static_cast<int>((clip[1] / clip[3] * 0.5f + 0.5f) * H);
        };
        // (At the end, both bikes gone past: their tracks in view.)
        int dark[2] = {}, places[2] = {};
        for (int track = 0; track < 2; ++track)
            for (int k = 0; k < 12; ++k) {
                int px = 0, py = 0;
                Project((0.2f + k * 0.3f) * u, (track ? -3.5f : -4.5f) * u, px, py);  // ridden after 1.5 s
                if (px < 0 || px >= W || py < 0 || py >= H)
                    continue;
                const Pixel g = At(px, py);
                dark[track] += g.r + 20 < drawnGround.r ? 1 : 0;
                ++places[track];
            }
        printf("    your track: %d of %d places pressed in; the other bike's: %d of %d\n", dark[0], places[0], dark[1], places[1]);
        Check(places[0] >= 6 && dark[0] >= places[0] / 2, "your tire marks are in your own track");
        Check(places[1] >= 6 && dark[1] == 0, "your tire marks stay yours: none in the other bike's track");
    } else if (wheelDrift) {
        std::string log, saved;
        for (int k = 0; k < 2; ++k) {
            FILE* in = _wfsopen((dir + (k ? L"MXS_REMASTERED.ini" : L"MXS_REMASTERED.log")).c_str(), L"rb", _SH_DENYNO);
            if (!in)
                continue;
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                (k ? saved : log).append(buffer, got);
            fclose(in);
        }
        for (const char* topic : { "tire marks:", "learnt where your", "wheel has been somewhere else" })
            for (size_t from = 0; (from = log.find(topic, from)) != std::string::npos;) {
                const size_t end = log.find('\n', from);
                printf("    log: %s\n", log.substr(from, end == std::string::npos ? std::string::npos : end - from).c_str());
                from = end;
            }
        const size_t at = saved.find("RearWheelOnBike=");
        double v[3] = { 0, 0, 0 };
        if (at != std::string::npos)
            sscanf_s(saved.c_str() + at + 16, "%lf,%lf,%lf", &v[0], &v[1], &v[2]);
        printf("    ini: RearWheelOnBike=%.3f,%.3f,%.3f (learnt: 0.000,6.102,-0.820)\n", v[0], v[1], v[2]);
        Check(log.find("tire marks: your wheels found") != std::string::npos, "the wheels are found");
        Check(std::fabs(v[1] - 6.102) < 0.02 && log.find("learnt where your rear wheel sits") == std::string::npos,
              "where the rear wheel sits doesn't creep after a long bad moment");
        Check(log.find("let go of a part taken for your") == std::string::npos,
              "your bike isn't measured from another part of it (your wheels stay where they sit)");
    } else if (backShadow) {
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        Check(log.find("a swingarm shape stands in for the back of your bike") != std::string::npos,
              "shapes stand in for the back of your bike (see frame.bmp)");
    } else if (gateBox) {
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        for (size_t from = 0; (from = log.find("shadow map:", from)) != std::string::npos;) {
            const size_t end = log.find('\n', from);
            printf("    log: %s\n", log.substr(from, end == std::string::npos ? std::string::npos : end - from).c_str());
            from = end;
        }
        Check(log.find("shadow map: a part of your bike") == std::string::npos &&
                  log.find("shadow map: a part of your rider") == std::string::npos,
              "a box standing beside you while you wait isn't taken for part of your bike");
    } else if (rearHidden) {
        std::string log;
        FILE* in = _wfsopen((dir + L"MXS_REMASTERED.log").c_str(), L"rb", _SH_DENYNO);
        if (in) {
            char buffer[4096];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, in)) > 0)
                log.append(buffer, got);
            fclose(in);
        }
        for (const char* topic : { "shadow map:", "wheel on its own", "tire marks:" })
            for (size_t from = 0; (from = log.find(topic, from)) != std::string::npos;) {
                const size_t end = log.find('\n', from);
                printf("    log: %s\n", log.substr(from, end == std::string::npos ? std::string::npos : end - from).c_str());
                from = end;
            }
        Check(log.find("found your bike's front wheel on its own") != std::string::npos,
              "the front wheel is found on its own (the rear one is never drawn)");
        Check(log.find("shadow map: kept your front wheel's draw call") == std::string::npos,
              "a wheel found on its own doesn't have its draw call kept (it could be the sprocket or a brake disc)");
        Check(log.find("your rear wheel isn't drawn by the game here: a tire and hub stand in for it") != std::string::npos,
              "the rear wheel, never drawn, has a tire and hub standing in for it in the shadow map");
        // (Kept parts on your torso aren't cast any more: in a lobby other bikes' wheels were learnt as
        // your helmet. Your head's shape stands in for it in first person - see headshadow.)
        Check(log.find("shadow map: a part of your rider (on the torso: the helmet)") == std::string::npos,
              "no part kept on your torso is cast (the head's shape stands in for the helmet)");
        Check(log.find("shadow map: a part of your bike") == std::string::npos,
              "something riding alongside at your speed isn't cast as part of your bike");
        Check(log.find("a swingarm shape stands in for the back of your bike") != std::string::npos,
              "a swingarm shape stands in for the back of your bike");
        // (The camera here is 4.5 m from the rider, not at its eyes: the game only leaves your body out
        // in first person. Counted by pieces alone, some riders' gear - drawn in two pieces in every
        // view - read as left out with the camera close behind, and copies of the body were cast into
        // the real one: jagged patches on the hoodie.)
        Check(log.find("a piece of your rider the game doesn't draw here casts its shadow anyway") == std::string::npos,
              "with the camera away from the rider's eyes, no kept body piece is cast in place of the real one");
        Check(log.find("uses bones the game doesn't send here") == std::string::npos, "its bones are all found");
        bool unitOk = true;
        for (size_t from = 0; (from = log.find("units to the metre", from)) != std::string::npos; from += 18) {
            const size_t colon = log.rfind(':', from);
            const double unit = colon != std::string::npos ? atof(log.c_str() + colon + 1) : 0.0;
            printf("    log: ...%.2f units to the metre\n", unit);
            unitOk = unitOk && unit > 2.5;
        }
        Check(unitOk, "two other parts spinning close together aren't taken for your wheels (sizes stay right)");
        using PFN_GetUniformiv = void(APIENTRY*)(GLuint, GLint, GLint*);
        using PFN_GetUniformfv = void(APIENTRY*)(GLuint, GLint, GLfloat*);
        const auto getInt = reinterpret_cast<PFN_GetUniformiv>(p_wglGetProcAddress("glGetUniformiv"));
        const auto getFloat = reinterpret_cast<PFN_GetUniformfv>(p_wglGetProcAddress("glGetUniformfv"));
        GLint bonesNow = -2;
        GLfloat bone0[3] = {};
        if (getInt && getFloat) {
            getInt(rider, rCount, &bonesNow);
            getFloat(rider, rBones, bone0);
        }
        printf("    rider program: %d bones, bone 0 at %.2f %.2f %.2f (the game last sent %d, %.2f %.2f %.2f)\n", bonesNow,
               bone0[0], bone0[1], bone0[2], lastBones, lastBone0[0], lastBone0[1], lastBone0[2]);
        Check(bonesNow == lastBones && std::fabs(bone0[0] - lastBone0[0]) + std::fabs(bone0[1] - lastBone0[1]) +
                  std::fabs(bone0[2] - lastBone0[2]) < 1e-4f,
              "the rider program's bones are the game's again");
    } else if (mode == "gamertags") {
        // Plates with white text: in sight over the three riders' heads; none over yours, none on or past the wall.
        int white = 0, onWall = 0;
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const Pixel p = At(x, y);
                const bool text = p.r > 200 && p.g > 200 && p.b > 200;
                const bool hud = x > W / 2 - 170 && x < W / 2 + 60 && y > 100 && y < 160 && !(x > W / 2 - 110 && x < W / 2 - 30);
                if (hud)
                    continue;
                white += text ? 1 : 0;
                onWall += text && x > W * 2 / 3 ? 1 : 0;
            }
        }
        printf("    gamer tags: %d white pixels, %d on the wall's side\n", white, onWall);
        const bool off = getenv("MXCAM_TEST_TAGS_OFF") != nullptr;
        Check(off ? white < 20 : white > 60, "the riders in sight have their names over them");
        Check(onWall == 0, "nothing shows through the wall");
    } else if (shadowPass) {
        // (From frame 20, all warmed up: how dark each one's ground is, the median of what's seen of it; brighter than four
        // frames before and after both is a blink.)
        int seen = 0, blinks = 0, blinked = 0, worst = 0, middle = 0;
        for (int k = 0; k < kPassBlocks; ++k) {
            std::vector<int> all;
            for (size_t i = 20; i < passSamples.size(); ++i)
                if (passSamples[i][k] >= 0)
                    all.push_back(passSamples[i][k]);
            if (all.size() < 10)
                continue;
            std::sort(all.begin(), all.end());
            const int dark = all[all.size() / 2];
            ++seen;
            middle = dark;
            int frames1 = 0;
            for (size_t i = 24; i + 4 < passSamples.size(); ++i) {
                if (passSamples[i][k] < 0 || passSamples[i - 4][k] < 0 || passSamples[i + 4][k] < 0)
                    continue;
                const int up = passSamples[i][k] - (std::max)(passSamples[i - 4][k], passSamples[i + 4][k]);
                worst = (std::max)(worst, up);
                if (up > 20) {  // (a shadow gone is 26 to 37; its soft edge moving by, up to 13)
                    ++frames1;
                    if (getenv("MXCAM_TEST_VERBOSE"))
                        printf("      block %d: %d -> %d on frame %zu\n", k, dark, passSamples[i][k], i);
                }
            }
            blinks += frames1;
            blinked += frames1 > 0 ? 1 : 0;
        }
        printf("    %s: %d blocks' shadows in sight (the last one's ground %d); %d of them blinked, %d frames in all (%d brighter at most)\n",
               mode.c_str(), seen, middle, blinked, blinks, worst);
        Check(seen >= 5, "shadowpass: blocks in sight");
        Check(blinks == 0, "shadowpass: no block's shadow blinks as a rider (or the camera) passes it");
    } else if (mode == "superman") {
        int n0Paused = 0;
        float ground = 0, most = 0, hands = 0, landing = 0, helmet = 0, jump = 0, first = -1, home = -1;
        for (size_t i = 0; i < trickSamples.size(); ++i) {
            const TrickSample& s = trickSamples[i];
            const float air = InAir(s.t);
            if (air < 0 || air > kAir)
                ground = (std::max)(ground, s.hips);
            if (air > kAir - 0.05f)
                landing = (std::max)(landing, (std::max)(s.hips, s.hands));
            if (s.hips > 0.01f && first < 0)
                first = air;
            if (s.hips > 0.01f)
                home = air;
            most = (std::max)(most, s.hips);
            hands = (std::max)(hands, s.hands);
            if (s.t > kTakeOff)  // (in first person before it the mod's own view is in there)
                helmet = (std::max)(helmet, s.helmetBack);
            if (i > 0)
                jump = (std::max)(jump, std::fabs(s.hips - trickSamples[i - 1].hips) / (std::max)(0.001f, s.t - trickSamples[i - 1].t));
        }
        if (getenv("MXCAM_TEST_TRICK_PAUSE")) {  // (stood still: their pose too, but for the first moments of it)
            float least = 1e9f, longest = 0;
            for (const TrickSample& s : trickSamples)
                if (std::fabs(s.t - kTakeOff - 0.6f) < 1e-4f && ++n0Paused > 5)
                    least = (std::min)(least, s.hips), longest = (std::max)(longest, s.hips);
            printf("    superman: paused, the hips %.4f to %.4f ft over %d frames\n", least, longest, n0Paused);
            Check(longest > 0.05f && longest - least < 1e-3f, "superman: paused, the trick stands still");
        }
        printf("    superman: %zu frames, %.2f s of air; the hips move up to %.2f ft (fastest %.1f ft/s), out from %.2f s, home at %.2f s; "
               "the hands %.3f ft\n", trickSamples.size(), kAir, most, jump, first, home, hands);
        Check(ground < 1e-3f, "superman: on the ground your rider is as the game has it, the button held or not");
        Check(most > (nacScene ? 0.2f : 1.5f), "superman: in the air your rider swings out");
        Check(landing < 1e-3f && home > 0, "superman: back on the bike before it lands");
        if (nacScene) {
            float reached[2] = {}, off = 0;  // (each jump's: the boot that went over, how far across the bike; and the other one, left on its peg)
            for (const TrickSample& s : trickSamples) {
                const int jumpNow = s.t - kTakeOff >= kJumpEvery ? 1 : 0;
                reached[jumpNow] = std::fabs(s.over) > std::fabs(reached[jumpNow]) ? s.over : reached[jumpNow];
                off = (std::max)(off, s.stays);
            }
            printf("    nac-nac: the boots' furthest across: %.2f ft on the first jump, %.2f on the second; the other boot %.4f\n", reached[0], reached[1], off);
            if (getenv("MXCAM_TEST_WHIP"))
                Check(reached[0] < -1.5f && reached[1] < -1.5f, "nac-nac: whipped to the left, the right leg both times");
            else
                Check(reached[0] < -1.5f && reached[1] > 1.5f, "nac-nac: the right leg over to the left, then the left leg over to the right");
            Check(off < 0.25f, "nac-nac: the other boot stays on its peg");
        }
        Check(nacScene ? hands < 0.03f : hands > 1.5f, nacScene ? "nac-nac: the hands stay on the bars" : "superman: the hands leave the bars for the seat");
        Check(helmet < 1e-4f, "superman: the helmet's modelview is the game's again after it");
    } else if (tearOff) {
        float before = 0, most = 0, after = 0, others = 0, helmet = 0, hips = 0;
        int dirty = 0, clean = 0, n0 = 0, n1 = 0;
        float late = 0, last = 0;  // (a frame moves the tear-off on by a tenth of a second at most: that much later it's over)
        for (const TrickSample& s : trickSamples) {
            if (last > 0 && s.t < 3.2f)
                late += (std::max)(0.0f, s.t - last - 0.1f);
            last = s.t;
        }
        const float over = 3.2f + late;
        for (const TrickSample& s : trickSamples) {
            if (s.t < 1.1f)
                before = (std::max)(before, s.hands);
            if (s.t > over)
                after = (std::max)(after, s.hands);
            most = (std::max)(most, s.hands);
            if (!inHead)  // (in first person the torso's hidden: moved to the eye)
                (s.t < 1.1f ? before : s.t > over ? after : hips) = (std::max)(s.t < 1.1f ? before : s.t > over ? after : hips, s.hips);
            others = (std::max)(others, s.right);
            helmet = (std::max)(helmet, s.helmetBack);
        }
        for (const auto& k : skySpots) {
            if (k.first > 0.3f && k.first < 1.5f) {
                dirty += k.second;
                ++n0;
            } else if (k.first > 2.1f + late) {
                clean += k.second;
                ++n1;
            }
        }
        dirty /= (std::max)(n0, 1);
        clean /= (std::max)(n1, 1);
        printf("    tearoff: %zu frames; the left hand moves up to %.2f ft, before it %.4f, after it %.4f; the hips %.3f; the right hand %.4f; "
               "the sky's dirty pixels %d before, %d after; %.2f s lost to slow frames\n", trickSamples.size(), most, before, after, hips, others, dirty, clean, late);
        Check(before < 1e-3f && after < 1e-3f, "tearoff: before and after it your rider is as the game has it");
        Check(most > 1.0f, "tearoff: the left hand goes up to the goggles");
        Check(others < 5e-3f, "tearoff: the right hand stays on its grip");
        Check(inHead || (hips > 0.03f && hips < 0.5f), "tearoff: the body goes with it");
        Check(helmet < 1e-4f || inHead, "tearoff: the helmet's modelview is the game's again after it");
        float bent = 0, left = 0;
        for (const TrickSample& s : trickSamples) {
            bent = (std::max)(bent, s.fingers);
            left = (std::max)(left, s.fingersLeft);
        }
        printf("    tearoff: the index finger's joints turned up to %.1f degrees\n", bent * 57.2958f);
        Check(bent > 0.2f, "tearoff: the glove's fingers move");
        Check(left == 0.0f, "tearoff: and only for that draw");
        if (getenv("MXCAM_TEST_PAN_WATCHING")) {
            Check(dirty < 50 && clean < 50, "tearoff: in a replay no dirt on the screen");
        } else {
            Check(dirty > 1500, "tearoff: the goggles are dirty before it");
            Check(clean < dirty / 10, "tearoff: and clean after it");
        }
    } else if (mode == "hilltilt") {
        // Looking up, the far edge of the ground (the horizon) sits lower in the picture: the first row down a
        // column clear of the HUD squares that isn't the sky's colour.
        int horizon = H;
        for (int y = 0; y < H && horizon == H; ++y) {
            const Pixel p = At(W * 3 / 4, y);
            if (std::abs(p.r - 102) > 12 || std::abs(p.g - 153) > 12 || std::abs(p.b - 217) > 12)
                horizon = y;
        }
        printf("    hill tilt: the horizon %d rows from the top (of %d)\n", horizon, H);
        // Where your rider is in the picture (the red block's middle row): the camera swings round it, so it
        // stays where the setting off has it.
        long rows = 0, count = 0;
        for (int y = 0; y < H; ++y)
            for (int x = W / 4; x < W * 3 / 4; ++x) {
                const Pixel p = At(x, y);
                if (p.r > p.g + 60 && p.r > p.b + 60) {
                    rows += y;
                    ++count;
                }
            }
        const int riderRow = count > 0 ? static_cast<int>(rows / count) : -1;
        printf("    hill tilt: your rider (the red block) at row %d (%ld pixels)\n", riderRow, count);
        if (const char* expect = getenv("MXCAM_TEST_HILL_RIDER_ROW"))
            Check(count > 0 && std::abs(riderRow - atoi(expect)) <= 6, "hill tilt: your rider stays where it was in the picture");
        if (const char* expect = getenv("MXCAM_TEST_HILL_HORIZON"))  // (the setting off's row: tilted up, it must be lower)
            Check(horizon > atoi(expect) + 20, "hill tilt: the chase camera looks further up the climb");
    } else if (mode == "thirdperson") {
        // The light starts at the rider's bike, not at the camera behind it.
        // (The bike is turned 30 degrees to the right, so its beam is right of the middle.)
        const Pixel underCamera = At(W / 2, H - 8), pool = At(W / 2 + 150, 330);
        printf("    third person: ground in front of the camera %d, ahead of the rider %d\n", underCamera.r, pool.r);
        Check(underCamera.r < 45, "third person: the camera itself doesn't carry the light");
        Check(pool.r > 60, "third person: the light shines ahead of your bike");
        const Pixel right = At(W / 2 + 150, 330), left = At(W / 2 - 150, 330);
        printf("    third person: right of the middle %d, left %d\n", right.r, left.r);
        Check(right.r > left.r + 30, "third person: the light turns with the bike, not the rider");
    } else if (mode == "shadows") {
        // Ground just left of the box's base (in its shadow) against the same distance to its right.
        int darker = 0;
        for (int dy = 0; dy < 8; ++dy) {
            const Pixel left = At(W / 2 - 60, 296 + dy), right = At(W / 2 + 60, 296 + dy);
            darker += left.r + 10 < right.r ? 1 : 0;
        }
        printf("    beside the box: left %d, right %d\n", At(W / 2 - 60, 300).r, At(W / 2 + 60, 300).r);
        Check(darker >= 6, "the box casts a shadow on the ground, away from the sun");
        Check(Near(At(W / 2 + 200, 400), drawnGround, 3), "open ground in the sun stays as it was");
    } else if (mode == "defaults") {
        Check(Near(box, drawnBox, 40), "the defaults keep the picture recognisable");
    }

    // Texture filtering: the game's bilinear mipmapped texture became trilinear (and anisotropic).
    if (mode == "defaults" || mode == "off") {
        p_glBindTexture(GL_TEXTURE_2D, gameTexture);
        GLfloat filter = 0, anisotropy = 0;
        p_glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &filter);
        p_glGetTexParameterfv(GL_TEXTURE_2D, 0x84FE, &anisotropy);
        p_glGetError();
        printf("    game texture: min filter 0x%X, anisotropy %.0f\n", static_cast<int>(filter), anisotropy);
        if (mode == "defaults")
            Check(filter == GL_LINEAR_MIPMAP_LINEAR && anisotropy >= 2.0f, "texture filtering: trilinear and anisotropic");
        else
            Check(filter == GL_LINEAR_MIPMAP_NEAREST && anisotropy <= 1.0f, "shaders off: the game's own filtering");
    }

    WriteBmp(dir + L"frame.bmp", rgb, W, H);
    wprintf(L"    frame saved to %sframe.bmp\n", dir.c_str());
    if (haveOverlay) {
        WriteBmp(dir + L"overlay.bmp", rgbOverlay, W, H);
        wprintf(L"    with the overlay: %soverlay.bmp\n", dir.c_str());
    }
    p_wglMakeCurrent(nullptr, nullptr);
    p_wglDeleteContext(rc);
    printf(g_failures ? "%d check(s) FAILED\n" : "All checks passed\n", g_failures);
    return g_failures ? 1 : 0;
}
