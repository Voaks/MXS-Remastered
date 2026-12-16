// proc_hooks.cpp
//   Wrappers for OpenGL 2.0+ functions. Games don't import these from opengl32.dll; they fetch
//   them at startup through wglGetProcAddress, which hooks.cpp routes through WrapProc().
//
//   This is the path MX Simulator actually renders through. Every object is drawn with a shader
//   whose 'u_modelview' uniform (Config::modelviewUniform) receives View * Model, computed on the
//   CPU and uploaded with glUniformMatrix4fv. Per frame:
//     - the terrain shader (the program that has Config::cameraProgramUniform, 'u_heights') is
//       drawn with Model = identity, so its first u_modelview upload is the camera view matrix;
//       it feeds camera::Update(), which yields the eye-space correction C;
//     - every rigid u_modelview upload is replaced with C * M - this covers the world and the
//       rider's own bike;
//     - the sky is drawn before the terrain with a rotation-only view. That rotation is enough
//       to preview this frame's view orientation (camera::PreviewRotation), and the sky gets
//       only the rotation part of C, so eye offsets never move it. Other rotation-only draws
//       can come first (tens of degrees off the camera), so the one closest to the last camera
//       rotation is taken as the sky; a preview never changes the filter state;
//     - uploads that aren't rigid (HUD elements are scaled down or flattened) or are exactly
//       identity (2D screens) are left alone.
//     - lighting is computed in eye space, so the light direction ('u_light_position',
//       Config::lightUniform) arrives already turned by the game's view. It gets the rotation
//       part of C too, or turning the view would turn the lighting with it;
//     - reflections look up an environment map through 'u_envmat' (eye -> world rotation, the
//       transpose of the view's), which becomes u_envmat * C^T so reflections stay put.
//   - replays are recognised by replay.cpp and skip all of the above: they are passed through
//     untouched, or corrected to its chase or helmet camera (the rider is found through
//     'u_bone_t', its head through the whole skeleton). The game culls the terrain patches
//     behind its own replay camera, so with those cameras the missing ones are drawn when the
//     game is done with the terrain program (terrain.h).
//   - the shaders (postfx.h) are told this frame's camera, the projection, the game's sun and
//     when the terrain pass ends, all independently of the helmet cam being on; and where the
//     HUD starts: the first draw after the 3D scene whose u_modelview is scaled (HUD elements)
//     or that draws without depth testing (2D), so the effects run on the scene alone;
//   - the sun can be turned by the time of day, before the eye-space correction above;
//   - texture filtering (texfilter.h) also covers sampler objects.
//   TraceKey (F11) records a per-frame trace (MXS_REMASTERED_trace.csv) for diagnosing jerks.
//   Uniform names are logged as the game looks them up, and every upload goes into the F10 dump.

#include <windows.h>
#include <GL/gl.h>
#include <algorithm>
#include <chrono>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <new>
#include <share.h>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "bike.h"
#include "camera.h"
#include "config.h"
#include "brake.h"
#include "thunder.h"
#include "dab.h"
#include "gamepad.h"
#include "hooks.h"
#include "laptimer.h"
#include "gamelog.h"
#include "gamertags.h"
#include "standings.h"
#include "lobby_wheels.h"
#include "log.h"
#include "overlay.h"
#include "postfx.h"
#include "replay.h"
#include "replayui.h"
#include "terrain.h"
#include "texfilter.h"
#include "tilled.h"
#include "tricks.h"
#include "fingers.h"
#include "stadiumlights.h"

namespace mxcam {
namespace {

using GLchar = char;
using PFN_UseProgram              = void (APIENTRY*)(GLuint program);
using PFN_GetUniformLocation      = GLint (APIENTRY*)(GLuint program, const GLchar* name);
using PFN_UniformMatrix4fv        = void (APIENTRY*)(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value);
using PFN_ProgramUniformMatrix4fv = void (APIENTRY*)(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat* value);
using PFN_Uniform4fv              = void (APIENTRY*)(GLint location, GLsizei count, const GLfloat* value);
using PFN_Uniform3fv              = PFN_Uniform4fv;
using PFN_UniformMatrix3fv        = PFN_UniformMatrix4fv;
using PFN_Uniform2fv              = PFN_Uniform4fv;
using PFN_Uniform1f               = void (APIENTRY*)(GLint location, GLfloat v0);
using PFN_Uniform1i               = void (APIENTRY*)(GLint location, GLint v0);
using PFN_DrawRangeElements       = void (APIENTRY*)(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void* indices);
using PFN_BindVertexArray         = void (APIENTRY*)(GLuint array);
using PFN_BindBuffer              = void (APIENTRY*)(GLenum target, GLuint buffer);
using PFN_DrawElements            = void (APIENTRY*)(GLenum mode, GLsizei count, GLenum type, const void* indices);
using PFN_DrawArrays              = void (APIENTRY*)(GLenum mode, GLint first, GLsizei count);
using PFN_SamplerParameteri       = void (APIENTRY*)(GLuint sampler, GLenum pname, GLint param);
using PFN_SamplerParameterf       = void (APIENTRY*)(GLuint sampler, GLenum pname, GLfloat param);
using PFN_DeleteSamplers          = void (APIENTRY*)(GLsizei count, const GLuint* samplers);
using PFN_ShaderSource            = void (APIENTRY*)(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths);
using PFN_IsEnabled               = GLboolean (APIENTRY*)(GLenum capability);

// Real driver functions, filled in by WrapProc() when the game first asks for them.
// The ARB variants have the same signatures (GLhandleARB is an unsigned int on Windows).
PFN_UseProgram              real_glUseProgram              = nullptr;
PFN_UseProgram              real_glUseProgramObjectARB     = nullptr;
PFN_GetUniformLocation      real_glGetUniformLocation      = nullptr;
PFN_GetUniformLocation      real_glGetUniformLocationARB   = nullptr;
PFN_UniformMatrix4fv        real_glUniformMatrix4fv        = nullptr;
PFN_UniformMatrix4fv        real_glUniformMatrix4fvARB     = nullptr;
PFN_ProgramUniformMatrix4fv real_glProgramUniformMatrix4fv = nullptr;
PFN_Uniform4fv              real_glUniform4fv              = nullptr;
PFN_Uniform4fv              real_glUniform4fvARB           = nullptr;
PFN_Uniform3fv              real_glUniform3fv              = nullptr;
PFN_Uniform3fv              real_glUniform3fvARB           = nullptr;
PFN_UniformMatrix3fv        real_glUniformMatrix3fv        = nullptr;
PFN_UniformMatrix3fv        real_glUniformMatrix3fvARB     = nullptr;
PFN_Uniform2fv              real_glUniform2fv              = nullptr;
PFN_Uniform1f               real_glUniform1f               = nullptr;
PFN_Uniform1i               real_glUniform1i               = nullptr;
PFN_DrawRangeElements       real_glDrawRangeElements       = nullptr;
PFN_BindVertexArray         real_glBindVertexArray         = nullptr;
PFN_BindBuffer              real_glBindBuffer              = nullptr;
PFN_DrawElements            real_glDrawElements            = nullptr;  // OpenGL 1.1 exports, for replaying
PFN_DrawArrays              real_glDrawArrays              = nullptr;  // the terrain's draw calls
PFN_SamplerParameteri       real_glSamplerParameteri       = nullptr;
PFN_SamplerParameterf       real_glSamplerParameterf       = nullptr;
PFN_DeleteSamplers          real_glDeleteSamplers          = nullptr;
PFN_ShaderSource            real_glShaderSource            = nullptr;
PFN_IsEnabled               real_glIsEnabled               = nullptr;  // OpenGL 1.1 export, for the HUD check
using PFN_ActiveTexture         = void (APIENTRY*)(GLenum texture);
using PFN_BufferData            = void (APIENTRY*)(GLenum target, ptrdiff_t size, const void* data, GLenum usage);
using PFN_BufferSubData         = void (APIENTRY*)(GLenum target, ptrdiff_t offset, ptrdiff_t size, const void* data);
using PFN_VertexAttribPointer   = void (APIENTRY*)(GLuint index, GLint size, GLenum type, GLboolean normalized,
                                                   GLsizei stride, const void* pointer);
using PFN_EnableDisable         = void (APIENTRY*)(GLenum capability);
using PFN_BindTexture           = void (APIENTRY*)(GLenum target, GLuint texture);
PFN_ActiveTexture           real_glActiveTexture           = nullptr;
PFN_BufferData              real_glBufferData              = nullptr;
PFN_BufferSubData           real_glBufferSubData           = nullptr;
PFN_VertexAttribPointer     real_glVertexAttribPointer     = nullptr;
using PFN_VertexAttrib4f        = void (APIENTRY*)(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w);
PFN_VertexAttrib4f          real_glVertexAttrib4f          = nullptr;
// The game's constant vertex attributes (glVertexAttrib4f: the value an attribute holds while its array
// is off). They're not part of a vertex array: whatever the game set last holds for every draw after.
// A draw repeated later into the shadow map (held back, FlushShadowCasters) is given the ones it was
// drawn with: repeated with whatever was set last, every bike's parts and every rider's kept pieces
// came out nowhere - the shadows that vanished in a lobby as soon as you rode off.
constexpr int kConstAttribs = 16;
GLfloat  g_constAttrib[kConstAttribs][4] = {};
unsigned g_constAttribSet = 0;  // bit i: attribute i was given a constant value
using PFN_DeleteObjects         = void (APIENTRY*)(GLsizei count, const GLuint* names);
PFN_DeleteObjects           real_glDeleteBuffers           = nullptr;
PFN_DeleteObjects           real_glDeleteVertexArrays      = nullptr;
using PFN_GetIntegerv           = void (APIENTRY*)(GLenum pname, GLint* data);
using PFN_GetFloatv             = void (APIENTRY*)(GLenum pname, GLfloat* data);
PFN_GetIntegerv             real_glGetIntegerv             = nullptr;  // OpenGL 1.1 export, for the lens flare check

// What each program's u_modelview last held this frame, to tell the 3D scene from the HUD.
enum class ModelviewKind { Scene, Identity, Scaled };
struct ProgramModelview {
    unsigned      frame = 0;
    ModelviewKind kind  = ModelviewKind::Scene;
    GLint         location = -1;     // its u_modelview, and what was last sent to the driver for it
    GLfloat       uploaded[16] = {};
    GLfloat       raw[16] = {};      // what the game sent (before any correction of ours)
    bool          transposed = false;
};
std::unordered_map<GLuint, ProgramModelview> g_programModelview;  // render thread only
// Each program's projection uniform (whatever its name: the one perspective matrices go to) and
// its value, for drawing objects again from the sun (shadow maps) and putting it back.
struct ProgramProjection {
    GLint   location = -1;
    GLfloat value[16] = {};
};
std::unordered_map<GLuint, ProgramProjection> g_programProjection;  // render thread only
// Flat projections (the HUD's), which the perspective-only record above leaves out: where the
// HUD's draws land on screen, for finding the game's cursor (Config::hideCursor).
std::unordered_map<GLuint, ProgramProjection> g_flatProjection;     // render thread only
// The HUD's other matrices (a texture matrix), set while the HUD is drawn: (program << 32 | location) -> a
// hash of the matrix, for telling the game's gear picture's draws apart (ShifterKey; Config::speedometer).
std::unordered_map<unsigned long long, unsigned long long> g_hudMatrices;  // render thread only
unsigned g_hudBeganFrame = 0;  // the frame whose HUD is being drawn (its first flat draw on screen seen)
unsigned g_frameNumber   = 1;
bool     g_shaderViewSet = false;  // postfx has this frame's camera

constexpr int kMaxLookupsLogged = 500;

// The rider's skinned mesh: world-space bone positions (vec3 array). Replays find the rider by it.
constexpr char kBoneUniform[] = "u_bone_t";

SRWLOCK g_lock = SRWLOCK_INIT;
std::unordered_set<std::string> g_fetched;                       // names already logged
std::unordered_map<unsigned long long, std::string> g_uniforms;  // (program << 32 | location) -> name
std::unordered_set<unsigned long long> g_modelviewUniforms;      // (program, location) of each u_modelview
std::unordered_set<unsigned long long> g_lightUniforms;          // (program, location) of each light direction
std::unordered_set<unsigned long long> g_envUniforms;            // (program, location) of each environment-map matrix
std::unordered_set<unsigned long long> g_boneUniforms;           // (program, location) of each skinned mesh's bone positions
std::unordered_set<GLuint> g_cameraPrograms;                     // programs that draw the terrain
int     g_lookupsLogged = 0;
GLuint  g_program = 0;                                           // program bound by glUseProgram

// Hiding your own torso and head (Config::hideOwnBody). Riders are skinned meshes: per bone,
// v = u_bone_r * (position - u_bone_c) + u_bone_t, blended by weight. The rider has 9 bones
// (forearms, upper arms, shins, thighs) and one on the body's midline that carries the torso,
// the head and the helmet. That bone is shrunk to a speck at the eye: what it alone moves ends up
// behind the near plane, and a vertex it shares with an arm or a leg lands on the line from the
// eye to where the arm or leg puts it, so on screen it stays exactly there and nothing stretches.
// Only your own rider: the one whose torso has the game's eye in its head. Other riders, and
// anything drawn from another viewpoint (3rd person views), keep their bodies.
constexpr char    kBoneCentreUniform[]   = "u_bone_c";
constexpr char    kBoneRotationUniform[] = "u_bone_r";
constexpr char    kBoneCountUniform[]    = "u_nbones";
constexpr int     kMaxBones = 32;
constexpr GLfloat kHiddenBoneScale = 1e-3f;

struct SkinnedProgram {
    GLint   centreLoc = -1, positionLoc = -1, rotationLoc = -1, countLoc = -1, modelviewLoc = -1;
    int     bones = 0;                              // the last u_nbones (0: a rigid draw)
    GLfloat centre[kMaxBones * 3]   = {};           // the game's uploads, as sent
    GLfloat position[kMaxBones * 3] = {};
    GLfloat rotation[kMaxBones * 9] = {};
    int     centres = 0, positions = 0, rotations = 0;
    bool    transposed = false;
    bool    positionArb = false, rotationArb = false;
    GLfloat rawView[16]  = {};                      // the game's last u_modelview
    GLfloat usedView[16] = {};                      // what was uploaded for it (ours, corrected)
    bool    haveView = false;
    bool    positionEdited = false, rotationEdited = false;  // the program holds our arrays, not the game's
    GLfloat hiddenPosition[kMaxBones * 3] = {};     // our arrays (the torso and head hidden), while edited
    GLfloat hiddenRotation[kMaxBones * 9] = {};
};
std::unordered_map<GLuint, SkinnedProgram> g_skinned;
std::atomic<unsigned> g_skinnedVersion{ 0 };  // bumped whenever g_skinned may have gained a program (FindSkinned's cache)

// ---- What the shadow casters' batch needs to know without asking the driver -----------------
constexpr GLenum kArrayBufferTarget = 0x8892;
constexpr GLenum kTexture0Unit      = 0x84C0;
constexpr int    kTrackedUnits      = 4;     // texture units a caster's textures are kept for
GLuint g_arrayBuffer = 0;                    // GL_ARRAY_BUFFER binding
int    g_activeUnit = 0;                     // glActiveTexture - GL_TEXTURE0
GLuint g_boundTextures[16] = {};             // GL_TEXTURE_2D binding per unit
bool   g_depthWrites = true;                 // glDepthMask, as the game left it
bool   g_blending = false;                   // GL_BLEND, as the game left it
bool   g_adding = false;                     // glBlendFunc's destination GL_ONE, as the game left it (glows)
// The see-through haze's pieces once taken for haze, by texture, program and index count (see
// kHugeSeeMetres): those keep being taken for it down to half the size.
std::unordered_set<unsigned long long> g_hazeTextures;
// The see-through draws' pictures read once (SoftPicture): 1 soft all over (haze, smoke), 2 with solid parts.
std::unordered_map<GLuint, int> g_pictureKinds;
// The flat draws' pictures read once (HudPictureOf): which of the game's HUD pictures each is (HudPicture).
std::unordered_map<GLuint, int> g_hudPictures;
unsigned long long HazeKey(GLuint program, GLuint texture, int count)
{
    return static_cast<unsigned long long>(texture) << 32 | (static_cast<unsigned long long>(program) & 0xFFFFu) << 16 |
           (static_cast<unsigned long long>(count) & 0xFFFFu);
}
std::unordered_map<GLuint, std::vector<GLuint>> g_vaoArrayBuffers;  // vertex arrays -> their buffers
struct BufferUpdates { unsigned lastFrame = 0; int frames = 0; };
struct AttribPointer { GLuint buffer = 0; GLint size = 0; GLenum type = 0; GLsizei stride = 0; uintptr_t offset = 0; };
std::unordered_map<unsigned long long, AttribPointer> g_vaoAttribs;  // (vertex array << 4 | index) -> its pointer
int g_loggedBigCasters = 0;  // objects left out of the shadow map logged (this track)
bool g_stadiumTrack = false;  // this track has drawn something far bigger than a track's props
                              // (a stadium's roof or stands): things all overhead are left out too
std::unordered_map<GLuint, BufferUpdates> g_bufferUpdates;          // buffers rewritten while running
void BeforeVertexArrayChange();  // (see g_seeThroughPending)
// What CachedBounds' quick answers rest on (see g_quickBounds): counted up whenever something one of
// them was worked out from may have changed. Buffers: given contents while not yet rewritten every
// frame (a buffer that is, is "streamed" for good and its draws aren't measured whatever it holds), or
// deleted. Vertex arrays, each its own count: re-pointed, given another element buffer or another
// buffer, or deleted - every bike's parts are re-pointed as they're drawn, and that leaves the
// scenery's answers be.
unsigned g_bufferEpoch = 0;
std::unordered_map<GLuint, unsigned> g_vaoEpoch;

// A piece of scenery (one draw at one place in the world: KeptPieceOf) and which of the kept map's cascades
// hold it: those it was in when they were last drawn anew. One that a rider's just left isn't in any yet
// (it was drawn as moving, MayMove) - it's drawn into every frame's map until it is. (Before, it was left
// to the kept map at once: its shadow was gone for up to three frames, behind every rider on the track - the
// ground by the tuff blocks and banners flickered.)
struct KeptPiece {
    unsigned last = 0;        // the last frame it was drawn as scenery, at this place
    bool     still = false;   // as it was the frame before, too (a block tumbling on isn't: not kept)
    unsigned in[4] = {};      // for each cascade, the frame it was last drawn into the kept map (g_keptDrawn)
    unsigned long long key = 0;
    KeptPiece* next = nullptr;  // the one drawn after it the last time: the game draws in the same order, mostly
};
std::unordered_map<unsigned long long, KeptPiece> g_keptPieces;
KeptPiece* g_keptBefore = nullptr;  // the one last drawn
unsigned g_keptDrawn[4] = {};  // the frame each of the kept map's cascades was last drawn anew

struct DeferredCaster {
    GLuint   program = 0, vao = 0, elementBuffer = 0;
    DrawCall draw;
    GLuint   textures[kTrackedUnits] = {};
    GLint    modelviewLoc = -1, projectionLoc = -1;
    GLint    boneCountLoc = -1;  // a skinned program's u_nbones, set to 0 for this rigid draw
    float    lightModelview[16] = {};
    unsigned cascades = 0;       // which of the shadow map's cascades it reaches (bit i: cascade i)
    int      bones = -1;         // >= 0: a skinned draw, its bones in g_casterBones[bones] (else rigid)
    unsigned vaoGen = 0;         // its vertex array's g_vaoGeneration when kept (for the trace)
    unsigned attribSet = 0;      // the constant vertex attributes it was drawn with (see g_constAttrib)
    GLfloat  attrib[kConstAttribs][4] = {};
    int      uniforms = -1;      // its program's other uniforms as it was drawn: g_uniformSnaps[uniforms]
    bool     moving = true;      // drawn into every frame's map; false: scenery, kept (postfx ShadowCache)
    KeptPiece* kept = nullptr;   // (scenery: which of the kept map's cascades have it; good until the casters are drawn)
};
std::vector<DeferredCaster> g_deferredCasters;
// A see-through draw (a tree, after the first one: postfx::WantsSeeThroughDepth) held back as drawn -
// with the camera's matrices it had - to be drawn again, depth only, for its own distance
// (FlushSeeThroughDepth).
struct SeeThroughDraw {
    DeferredCaster c;
    GLfloat        modelview[16] = {}, projection[16] = {};
};
std::vector<SeeThroughDraw> g_seeThroughDraws;
int g_seeThroughSkipped = 0;  // this frame's that couldn't be (their buffers rewritten as they go: dust)
std::atomic<bool> g_onTrack{ false };  // out on a track: the game's 3D camera seen in the last half second (OnTrack)

// ---- The uniforms a held-back caster was drawn with ------------------------------------------
// A held-back caster is drawn again at the end of the scene, with its program as the game last
// left it. Its matrices, textures, bones and constant attributes were put back; its program's other
// uniforms weren't. In a lobby the last draw before then left one the shader throws everything
// away with: not one of ~900 held-back casters wrote a depth sample (single player: 4.9 million),
// and every shadow but those cast as drawn (within 4 m of you) was gone. So each program's
// single-value uniforms are followed as the game uploads them, each caster keeps a copy of its
// program's, and the replay uploads the ones that differ (the game's are put back after).
struct UniformSlot {
    unsigned char kind = 0;  // 0 none, 1 glUniform1i, 2 glUniform1f, 3 2fv, 4 3fv, 5 4fv
    GLfloat       v[4] = {};
    GLint         i = 0;
    bool          listed = false;  // (in ProgramUniforms::used; not part of the value)
    bool operator==(const UniformSlot& o) const
    {
        return kind == o.kind && i == o.i && v[0] == o.v[0] && v[1] == o.v[1] && v[2] == o.v[2] && v[3] == o.v[3];
    }
    bool operator!=(const UniformSlot& o) const { return !(*this == o); }
};
struct ProgramUniforms {
    std::vector<UniformSlot> now;   // as the game uploaded them, by location
    std::vector<GLint>       used;  // locations that hold one
    unsigned version = 1;           // bumped on every upload
    unsigned snapGeneration = 0, snapVersion = 0;
    int      snapIndex = -1;
};
constexpr GLint kMaxTrackedLocation = 1024;
std::unordered_map<GLuint, ProgramUniforms> g_programUniforms;
ProgramUniforms* g_currentUniforms = nullptr;  // g_program's
struct UniformSnap {
    GLuint program = 0;
    std::vector<std::pair<GLint, UniformSlot>> slots;
};
std::vector<UniformSnap> g_uniformSnaps;  // this frame's (DeferredCaster::uniforms)
unsigned g_snapGeneration = 1;             // bumped whenever they're let go

void ClearUniformSnaps()
{
    g_uniformSnaps.clear();
    ++g_snapGeneration;
}

void NoteUniformProgram(GLuint program)
{
    g_currentUniforms = program ? &g_programUniforms[program] : nullptr;
}

// An upload of the game's (the value as it went to GL). Arrays aren't followed: a location given
// several at once (bones, lights) is forgotten, so it's never put back from a single value.
void NoteUniformValue(GLint location, GLsizei count, int kind, const GLfloat* f, GLint i)
{
    if (!g_currentUniforms || location < 0 || location >= kMaxTrackedLocation)
        return;
    ProgramUniforms& u = *g_currentUniforms;
    if (u.now.size() <= static_cast<size_t>(location))
        u.now.resize(static_cast<size_t>(location) + 1);
    UniformSlot& slot = u.now[static_cast<size_t>(location)];
    if (!slot.listed) {
        slot.listed = true;
        u.used.push_back(location);
    }
    if (count != 1 || (!f && kind != 1)) {
        slot.kind = 0;
    } else {
        slot.kind = static_cast<unsigned char>(kind);
        slot.i = i;
        const int n = kind == 3 ? 2 : kind == 4 ? 3 : kind == 5 ? 4 : kind == 2 ? 1 : 0;
        for (int k = 0; k < 4; ++k)
            slot.v[k] = k < n ? f[k] : 0.0f;
    }
    ++u.version;
}

// g_program's uniforms as they stand: the index of a copy (shared by every caster drawn while they
// stay the same), or -1.
int SnapshotUniforms()
{
    if (!g_currentUniforms)
        return -1;
    ProgramUniforms& u = *g_currentUniforms;
    if (u.snapGeneration == g_snapGeneration && u.snapVersion == u.version && u.snapIndex >= 0)
        return u.snapIndex;
    UniformSnap snap;
    snap.program = g_program;
    snap.slots.reserve(u.used.size());
    for (GLint location : u.used)
        if (u.now[static_cast<size_t>(location)].kind != 0)
            snap.slots.emplace_back(location, u.now[static_cast<size_t>(location)]);
    g_uniformSnaps.push_back(std::move(snap));
    u.snapGeneration = g_snapGeneration;
    u.snapVersion = u.version;
    u.snapIndex = static_cast<int>(g_uniformSnaps.size()) - 1;
    return u.snapIndex;
}
struct CasterBones {
    int     count = 0;
    bool    transposed = false;
    GLfloat centre[kMaxBones * 3] = {}, position[kMaxBones * 3] = {}, rotation[kMaxBones * 9] = {};
};
std::vector<CasterBones> g_casterBones;  // this frame's, for the skinned held-back casters

// Your rider in the shadow map. In first person the game draws fewer pieces of your rider (a capture:
// 3 skinned draws against 8 in third person; the torso among those left out). Each skinned draw of
// your rider is kept while the game makes it; one it leaves out is cast with your rider's bones this
// frame, found by their rest positions (u_bone_c: the same bone has the same one in every piece).
struct RiderDraw {
    DeferredCaster caster;
    CasterBones    bones;
    GLfloat        raw[16];  // its u_modelview as the game sent it
};
std::vector<RiderDraw> g_riderDraws;  // this frame's skinned draws near the camera
constexpr size_t kMaxRiderDraws = 64;
struct KeptRiderPiece {
    bool                used = false, loggedCast = false, loggedUnmatched = false;
    DeferredCaster      caster;
    std::vector<GLuint> buffers;
    int                 count = 0;                  // its bones' rest positions, in its own order
    GLfloat             centre[kMaxBones * 3] = {};
    unsigned            drawnFrame = 0;
    bool                leftOut = false;            // the game left it out last frame (DrawRealBodyAlong)
};
std::vector<KeptRiderPiece> g_riderPieces;
constexpr size_t kMaxRiderPieces = 24;
// Your bike's wheels in the shadow map (postfx::OwnWheelCast): this frame's rigid draws near the
// camera (with the game's own u_modelview, to find a wheel's among them), and each wheel's draw call
// kept from when the game last drew it, cast in its place on your bike when the game doesn't.
struct NearDraw {
    DeferredCaster caster;
    GLfloat        raw[16];
    GLfloat        uploaded[16];    // its u_modelview and projection as drawn (the tire dirt's mask
    GLfloat        projection[16];  // draws it again exactly so)
};
std::vector<NearDraw> g_nearDraws;
double g_lobbyView[16] = {};   // this frame's raw camera view, for the lobby wheels (lobby_wheels.h)
bool   g_haveLobbyView = false;
constexpr size_t kMaxNearDraws = 512;
constexpr float  kNearDrawRange = 60.0f;  // game units from the camera (~18 m in feet; the chase camera sits ~12 m back)
struct KeptWheel {
    bool                valid = false;
    DeferredCaster      caster;
    std::vector<GLuint> buffers;            // its vertex array's buffers (dropped if one is deleted)
    bool                loggedKept = false, loggedCast = false;
};
KeptWheel g_keptWheels[2];  // 0 rear, 1 front
struct RiddenPart {
    bool                used = false, learnt = false, loggedCast = false;
    DeferredCaster      caster;                  // its draw call, as last drawn
    std::vector<GLuint> buffers;                 // its vertex array's buffers (dropped if one is deleted)
    double              rel[2][16] = {};         // on your bike (0) / on your torso (1), as last drawn
    double              mean[2][16] = {};        // its average place there (over about half a second)
    double              wobble[2] = { 0, 0 };    // how far it strays from that (mean square, units^2)
    bool                haveRel[2] = { false, false };
    double              seen = 0;                // seconds drawn near your rider
    double              travel = 0;              // how far it has moved through the world meanwhile (units)
    double              lastWorld[3] = {};
    int                 anchor = -1;
    unsigned            drawnFrame = 0;
};
constexpr size_t kMaxRiddenParts = 48;
std::vector<RiddenPart> g_riddenParts;
unsigned g_riddenFrame = 0;
double   g_riddenTime = -1.0;
int      g_riddenLogs = 0;
int  g_castAtOnce = 0;          // this frame's shadow casters drawn straight away (skinned, streamed)
bool g_loggedShadowBatch = false;  // by program; nodes stay put, so pointers last
bool g_hidingLogged = false;

struct ShaderCamera {
    bool   haveCorrection    = false;  // the camera was found (this frame, or last frame until it is)
    double correction[16]    = {};     // full eye-space correction, for everything with a position
    double rotationOnly[16]  = {};     // its rotation alone, for the sky (this frame's preview once there is one)
    bool   capturedThisFrame = false;
    bool   havePreview       = false;  // rotationOnly is this frame's preview
    double skyAngle          = 0;      // how far the chosen sky is from the last camera rotation
    int    previews          = 0;      // rotation-only draws taken as the sky this frame
    int    otherRotations    = 0;      // rotation-only draws that were not the camera
    int    correctedThisFrame = 0;
};
ShaderCamera g_camera;

// Rotation-only draws further than this from the last camera rotation are not the sky.
constexpr double kMaxSkyAngleDeg = 45.0;

// The terrain, drawn in patches (see terrain.h). In 3rd person replays the cells the game culled
// are drawn after its own patches, with the same draw calls and the patch uniforms changed.
constexpr char  kMeshOffsetUniform[]   = "u_meshoffset";
constexpr char  kMeshScaleUniform[]    = "u_meshscale";
constexpr char  kTexOffsetUniform[]    = "u_texoffset";
constexpr char  kTexScaleUniform[]     = "u_texscale";
constexpr char  kSpacingUniform[]      = "u_spacing";          // set when a track's heightmap loads
constexpr char  kHeightsDimUniform[]   = "u_heights_dim_inv";
constexpr GLenum kElementArrayBuffer   = 0x8893;               // GL_ELEMENT_ARRAY_BUFFER
constexpr int   kMaxPatchDraws         = 4;                    // draw calls per patch that can be replayed
constexpr int   kMaxFilledPatches      = 1024;

struct TerrainUniforms {
    GLint offset = -1, scale = -1, texOffset = -1, texScale = -1, spacing = -1, heightsDim = -1;
};
struct TerrainUniformName {
    const char* name;
    GLint TerrainUniforms::*field;
};
const TerrainUniformName kTerrainUniformNames[] = {
    { kMeshOffsetUniform, &TerrainUniforms::offset },  { kMeshScaleUniform, &TerrainUniforms::scale },
    { kTexOffsetUniform, &TerrainUniforms::texOffset }, { kTexScaleUniform, &TerrainUniforms::texScale },
    { kSpacingUniform, &TerrainUniforms::spacing },     { kHeightsDimUniform, &TerrainUniforms::heightsDim },
};
std::unordered_map<GLuint, TerrainUniforms> g_terrainUniforms;  // program -> its patch uniforms

struct GamePatch {
    terrain::Patch patch;
    DrawCall       draws[kMaxPatchDraws];
    int            drawCount = 0;
    GLuint         vao = 0;                // the vertex array it was drawn with
    bool           replayable = true;      // indices from a buffer, few enough draw calls
};

struct TerrainPass {
    TerrainUniforms uniforms;              // the bound program's patch uniforms (-1: it has none)
    bool   isTerrain     = false;          // the bound program draws the terrain in patches
    terrain::Patch current;                // the patch uniforms as last uploaded
    std::vector<GamePatch> patches;        // the game's patches so far this pass
    bool   haveEye       = false;          // the corrected camera this frame, for the fill
    bool   lookingAway   = false;          // helmet cam turned far from where the game looks
    double eye[3]        = {};
    double forward[3]    = {};
};
TerrainPass g_terrain;

// What the ground passes did this frame, for the trace and the log.
struct GroundStats {
    double      awayDeg  = -1;  // helmet cam vs the game camera, horizontally (-1: not measured)
    int         passes   = 0;   // terrain passes finished
    int         game     = 0;   // patches the game drew
    int         filled   = 0;   // cells the fill drew
    int         open     = 0;   // patches of a pass still open at the end of the frame (not filled)
    const char* note     = "";  // how the last pass's fill went, or why it didn't run
};
GroundStats g_ground;
bool        g_groundLogged = false;  // this look away has been logged
GLuint g_mapProgram = 0;                                 // the terrain program the map was learnt from
float  g_heightmapUpload[2][2] = {};                     // u_spacing, u_heights_dim_inv as last uploaded
GLuint g_vao = 0;                                        // bound by glBindVertexArray
std::unordered_map<GLuint, GLuint> g_elementBuffers;     // vertex array -> its element buffer
std::unordered_map<GLuint, unsigned> g_vaoChangedFrame;   // vertex array -> the last frame it was re-pointed (or given other indices)
terrain::Patch g_filled[kMaxFilledPatches];
// The game's draw calls per vertex array variant (see terrain.h), kept until the next heightmap.
std::unordered_map<GLuint, GamePatch> g_variants;

// Per-frame trace (TraceKey). Every frame goes into a ring buffer, so the key saves the seconds
// *before* it was pressed (the moment something looked wrong) and then keeps recording a while.
constexpr int    kTraceRing    = 4096;  // frames; covers kTraceHistory at up to ~270 fps
constexpr double kTraceHistory = 15.0;  // seconds kept before the key press
struct TraceLine {
    double time = 0;
    char   text[1024];
};
TraceLine* g_traceRing   = nullptr;     // allocated on first use
int    g_traceHead       = 0;
int    g_traceCount      = 0;
FILE*  g_trace           = nullptr;
int    g_traceFrames     = 0;
double g_traceStart      = -1;          // content time of the key press (-1: at the next frame)
double g_traceEnd        = 0;

unsigned long long UniformKey(GLuint program, GLint location)
{
    return (static_cast<unsigned long long>(program) << 32) | static_cast<unsigned int>(location);
}

// Whether the bound program draws the terrain in patches, and through which uniforms.
void RefreshTerrainProgram()
{
    AcquireSRWLockShared(&g_lock);
    const auto found = g_terrainUniforms.find(g_program);
    g_terrain.uniforms = found != g_terrainUniforms.end() ? found->second : TerrainUniforms{};
    const bool camera = g_cameraPrograms.count(g_program) != 0;
    ReleaseSRWLockShared(&g_lock);
    g_terrain.isTerrain = camera && g_terrain.uniforms.offset >= 0 && g_terrain.uniforms.scale >= 0;
}

void FinishTerrainPass();

void NoteUseProgram(GLuint program)
{
    if (program != g_program)
        FinishTerrainPass();  // before the switch: the fill draws with the terrain program
    g_program = program;
    RefreshTerrainProgram();
}

void NoteUniformLocation(GLuint program, const GLchar* name, GLint location)
{
    if (!name || location < 0)
        return;
    const Config& cfg = GetConfig();
    const unsigned long long key = UniformKey(program, location);

    AcquireSRWLockExclusive(&g_lock);
    const bool added = g_uniforms.emplace(key, name).second;
    if (strcmp(name, cfg.modelviewUniform) == 0)
        g_modelviewUniforms.insert(key);
    if (strcmp(name, cfg.lightUniform) == 0)
        g_lightUniforms.insert(key);
    if (strcmp(name, cfg.envUniform) == 0)
        g_envUniforms.insert(key);
    if (strcmp(name, kBoneUniform) == 0)
        g_boneUniforms.insert(key);
    g_skinnedVersion.fetch_add(1);  // (a program may be added to g_skinned below: FindSkinned asks again)
    if (strcmp(name, kBoneCentreUniform) == 0)
        g_skinned[program].centreLoc = location;
    if (strcmp(name, kBoneUniform) == 0)
        g_skinned[program].positionLoc = location;
    if (strcmp(name, kBoneRotationUniform) == 0)
        g_skinned[program].rotationLoc = location;
    if (strcmp(name, kBoneCountUniform) == 0)
        g_skinned[program].countLoc = location;
    if (strcmp(name, cfg.modelviewUniform) == 0)
        g_skinned[program].modelviewLoc = location;
    if (strcmp(name, cfg.cameraProgramUniform) == 0)
        g_cameraPrograms.insert(program);
    for (const TerrainUniformName& terrainUniform : kTerrainUniformNames) {
        if (strcmp(name, terrainUniform.name) == 0)
            g_terrainUniforms[program].*terrainUniform.field = location;
    }
    const bool log = added && g_lookupsLogged < kMaxLookupsLogged;
    if (log)
        ++g_lookupsLogged;
    ReleaseSRWLockExclusive(&g_lock);
    if (program == g_program)
        RefreshTerrainProgram();

    if (log)
        Log("uniform: program %u '%s' = location %d", program, name, location);
}

std::string UniformName(GLuint program, GLint location)
{
    AcquireSRWLockShared(&g_lock);
    const auto found = g_uniforms.find(UniformKey(program, location));
    std::string name = found != g_uniforms.end() ? found->second : "?";
    ReleaseSRWLockShared(&g_lock);
    return name;
}

// Logs the first few vec4s / the first matrix of an upload, as stored in memory
// (column-major unless transpose is set).
void DumpUniform(const char* call, GLuint program, GLint location, GLsizei count, int transpose,
                 const GLfloat* value, int floatsPerElement)
{
    if (!IsDumping() || !value || count <= 0)
        return;
    const int floats = count * floatsPerElement < 16 ? count * floatsPerElement : 16;
    char numbers[256] = "";
    int length = 0;
    for (int i = 0; i < floats && length < static_cast<int>(sizeof numbers) - 16; ++i)
        length += snprintf(numbers + length, sizeof numbers - length, "%s% .3f", i && i % (floatsPerElement % 3 == 0 ? 3 : 4) == 0 ? " |" : "", value[i]);
    DumpCall("%s prog=%u loc=%d '%s' count=%d%s [%s]", call, program, location,
             UniformName(program, location).c_str(), count, transpose ? " TRANSPOSED" : "", numbers);
}

// ---- Camera correction on u_modelview uploads -----------------------------------------------

// A rotation + translation with unit scale: world objects, the bike, the sky. HUD elements are
// scaled to fractions of a unit (or flattened), so they fail this test and stay screen-fixed.
bool IsRigid(const GLfloat* m)
{
    if (std::fabs(m[3]) > 1e-4f || std::fabs(m[7]) > 1e-4f || std::fabs(m[11]) > 1e-4f || std::fabs(m[15] - 1.0f) > 1e-4f)
        return false;
    for (int a = 0; a < 3; ++a) {
        for (int b = a; b < 3; ++b) {
            const float dot = m[a * 4] * m[b * 4] + m[a * 4 + 1] * m[b * 4 + 1] + m[a * 4 + 2] * m[b * 4 + 2];
            if (std::fabs(dot - (a == b ? 1.0f : 0.0f)) > 0.02f)
                return false;
        }
    }
    return true;
}

bool IsIdentity(const GLfloat* m)
{
    for (int i = 0; i < 16; ++i) {
        if (m[i] != ((i % 5 == 0) ? 1.0f : 0.0f))
            return false;
    }
    return true;
}

bool HasTranslation(const GLfloat* m)
{
    return std::fabs(m[12]) + std::fabs(m[13]) + std::fabs(m[14]) > 1e-3f;
}

// The first person mod off with Controller look on: the look keys still turn the game's own
// camera (camera::LookOnlyUpdate), and nothing else of the mod touches it.
// The first person mod on, the game's camera switched to third person (riding: not a replay - the replay
// camera has its own): the mod stands down - the game's chase camera untouched, as with the mod off (the
// look keys still turn it) - and takes over again back in first person. (The user: "automatically disable
// the first person mod ... when you switch to 3rd person".)
bool StandsDown(const Config& cfg)
{
    // (Asked for every draw: worked out once a frame.)
    static unsigned frame = ~0u;
    static bool down = false;
    if (frame != g_frameNumber) {
        frame = g_frameNumber;
        down = cfg.enabled && replay::Current() == replay::Mode::Off && postfx::ThirdPersonCamera();
    }
    static bool was = false;
    if (down != was) {
        was = down;
        Log(down ? "camera: the game's camera is third person: the first person mod stands down (the game's camera as it is)"
                 : "camera: first person again: the first person mod takes over");
    }
    return down;
}
bool LookOnly(const Config& cfg) { return (!cfg.enabled || StandsDown(cfg)) && cfg.controllerLook; }
bool HillTiltOn(const Config& cfg);
void PitchViewUp(double m[16], double deg);
bool InverseAffine(const double m[16], double out[16]);
bool HillTiltAlone();
double HillTiltNow();
// Whether the frame's view may be corrected at all (the mod, the look keys alone, or the replay cameras -
// their own setting, the first person mod off).
bool Correcting(const Config& cfg)
{
    return (cfg.enabled && !StandsDown(cfg)) || LookOnly(cfg) || cfg.replayCameras || cfg.replayThirdLock || replayui::TurnsView() ||
           replay::WheelCamera() || HillTiltOn(cfg);
}

// A rotation-only view drawn before the camera is known this frame: if it is the closest yet to
// the last camera rotation (the sky), preview this frame's orientation from it. Anything further
// off - clouds, a sun billboard, a reflection pass - takes whatever correction is current.
void ConsiderSkyRotation(const double view[16])
{
    if (g_camera.capturedThisFrame || !g_camera.haveCorrection)
        return;
    if (HillTiltAlone())
        return;  // (the hill tilt alone: the same look up whichever way the view turns - last frame's holds)
    const bool replay = replay::Corrects(replay::Current()) || replayui::TurnsView();
    const bool lookOnly = !replay && LookOnly(GetConfig());
    const double angle = replay ? replay::AngleToCameraDeg(view)
                       : lookOnly ? camera::LookOnlyAngleToLastDeg(view) : camera::AngleToLastCameraDeg(view);
    if (g_camera.havePreview && std::fabs(angle - g_camera.skyAngle) < 0.01)
        return;  // the same rotation again (u_envmat, then the sky): already previewed
    if (angle < 0 || angle > kMaxSkyAngleDeg || (g_camera.havePreview && angle >= g_camera.skyAngle)) {
        ++g_camera.otherRotations;
        DumpCall("^ rotation only, %.1f deg from the camera: not taken as the sky", angle);
        return;
    }
    const bool previewed = replay ? replay::PreviewRotation(view, g_camera.rotationOnly)
                         : lookOnly ? camera::LookOnlyPreview(view, g_camera.rotationOnly)
                         : camera::PreviewRotation(view, g_camera.rotationOnly);
    if (previewed) {
        if (lookOnly && HillTiltNow() > 0.0)
            PitchViewUp(g_camera.rotationOnly, HillTiltNow());  // (the look keys' preview, tilted up as last frame was)
        g_camera.havePreview = true;
        g_camera.skyAngle = angle;
        ++g_camera.previews;
        DumpCall("^ SKY (%.2f deg from last frame's camera): orientation previewed for this frame", angle);
    }
}

// Where the corrected camera is this frame, for the terrain fill: its view is C * the raw view.
void NoteCorrectedCamera(const double view[16])
{
    double m[16];
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            double sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += g_camera.correction[k * 4 + r] * view[c * 4 + k];
            m[c * 4 + r] = sum;
        }
    }
    for (int c = 0; c < 3; ++c) {
        g_terrain.eye[c] = -(m[c * 4] * m[12] + m[c * 4 + 1] * m[13] + m[c * 4 + 2] * m[14]);  // -R^T t
        g_terrain.forward[c] = -m[c * 4 + 2];                                                  // -(row 2)
    }
    g_terrain.haveEye = true;
}

// The game culls the ground behind its own camera, so a helmet cam turned well away from it
// (the d-pad looks) needs the terrain fill, as a replay does. A few degrees of whip lock or
// air looseness stay well inside what the game draws.
constexpr double kLookAwayFillDeg = 30.0;
// The horizontal angle between the corrected camera and the game's (-1 when either looks
// straight down).
double LookAwayDeg(const double view[16])
{
    const double rawX = -view[2], rawZ = -view[10];  // the game camera's forward, horizontal
    const double ourX = g_terrain.forward[0], ourZ = g_terrain.forward[2];
    const double rawLength = std::sqrt(rawX * rawX + rawZ * rawZ), ourLength = std::sqrt(ourX * ourX + ourZ * ourZ);
    if (rawLength < 1e-3 || ourLength < 1e-3)
        return -1;
    const double cosine = (rawX * ourX + rawZ * ourZ) / (rawLength * ourLength);
    return std::acos(std::fmax(-1.0, std::fmin(1.0, cosine))) * 180.0 / 3.14159265358979;
}

// Third person: the look keys swing the camera round your rider (camera::OrbitLook), so you stay
// in view: looking back, the camera is out in front of you, facing you.
void OrbitOwnRider(const double view[16], double correction[16])
{
    double rider[3];
    if (camera::LookTurn() != 0 && postfx::OwnRiderForLook(rider))
        camera::OrbitLook(view, rider, correction);
}

// ---- Hill tilt (Config::hillTilt): third person, riding ----------------------------------------------
// The game's chase camera keeps its own downward look whatever the ground does, so up a steep hill it
// stares into the slope. This tilts it up by the hill ahead: the track's own heightmap (read once a track
// while the setting is on) along the way the camera looks, from 3 m behind your rider to 12 m ahead of it,
// its slope fitted - so the view starts lifting as the hill comes up and levels out over the crest, in step
// with the ground rather than after you've climbed it. A jump's face is too short to count for much in that
// stretch, and in the air (well over the ground) it lets go. Less a few degrees (a gentle rise isn't a
// hill), times the setting, at most 25 degrees, and never so far that your rider drops into the bottom 15%
// of the screen. (No heightmap to be had: your rider's own climb, as it goes.) Off: nothing of this runs.
struct HillTiltState {
    double deg = 0;          // the tilt now (degrees, up)
    double target = 0;       // what it's easing toward
    double slope = 0;        // the ground's slope ahead (degrees; the climb's, without a heightmap)
    double applied = 0;      // the tilt put on the view this frame (less than deg where the camera would touch the ground)
    double lastAt = -1;      // when it was last stepped
    double climbFor = 0;     // (no heightmap) seconds climbing steeply
    bool   alone = false;    // this frame's correction is the tilt alone (no look keys): the sky keeps it
    bool   logged = false;
} g_hillTilt;
constexpr double kHillTiltMaxDeg = 25.0, kHillTiltFromDeg = 6.0;
constexpr double kHillBehindM = 3.0, kHillAheadM = 12.0, kHillAirM = 2.5;
bool HillTiltAlone() { return g_hillTilt.alone; }
double HillTiltNow() { return GetConfig().hillTilt > 0.0 ? g_hillTilt.applied : 0.0; }

// The loaded track's heightmap (the game's u_heights, read with tilled dirt's: ReadHeightsForTilled): world
// x = column x spacing, z = row x spacing, its values the ground's height (game units).
struct HillField {
    std::vector<float> heights;
    int    w = 0, h = 0;
    double spacing = 0;
    double originX = 0, originZ = 0;  // where its corner is (0 but in tests)
    bool   tried = false;  // read (or found unreadable) for this track
} g_hillField;
// (For tests: MXCAM_TEST_HILL_GROUND=1 - postfx_test's hilltilt ground: level for z > -6.8, then rising at 30
// degrees toward -z; 1 unit a texel over x -100..100, z -200..50.)
void TestHillField()
{
    static const bool test = GetEnvironmentVariableA("MXCAM_TEST_HILL_GROUND", nullptr, 0) > 0;
    if (!test || g_hillField.w > 0)
        return;
    char kind[8] = "";
    GetEnvironmentVariableA("MXCAM_TEST_HILL_GROUND", kind, sizeof kind);
    if (kind[0] == '2') {  // (superman's: level everywhere)
        g_hillField.w = g_hillField.h = 301;
        g_hillField.spacing = 10.0;
        g_hillField.originX = g_hillField.originZ = -1500.0;
        g_hillField.tried = true;
        g_hillField.heights.assign(301 * 301, 0.0f);
        return;
    }
    HillField& f = g_hillField;
    f.w = 201;
    f.h = 251;
    f.spacing = 1.0;
    f.originX = -100.0;
    f.originZ = -200.0;
    f.tried = true;
    f.heights.resize(static_cast<size_t>(f.w) * f.h);
    for (int j = 0; j < f.h; ++j)
        for (int i = 0; i < f.w; ++i) {
            const double z = f.originZ + j;
            f.heights[static_cast<size_t>(j) * f.w + i] = static_cast<float>(z < -6.8 ? (-6.8 - z) * 0.57735 : 0.0);
        }
}
bool HillTiltWantsHeights() { return (GetConfig().hillTilt > 0.0 || GetConfig().AirTricks() || GetConfig().tearOff) && !g_hillField.tried; }  // (and the tricks')
void HillTiltNewTrack() { g_hillField = HillField{}; }
bool HillGroundAt(double x, double z, double& y)
{
    const HillField& f = g_hillField;
    if (f.w < 2 || f.h < 2 || f.spacing <= 0)
        return false;
    const double fx = (x - f.originX) / f.spacing, fz = (z - f.originZ) / f.spacing;
    if (!(fx >= 0 && fz >= 0 && fx < f.w - 1 && fz < f.h - 1))
        return false;
    const int i = static_cast<int>(fx), j = static_cast<int>(fz);
    const double tx = fx - i, tz = fz - j;
    const auto H = [&](int a, int b) { return static_cast<double>(f.heights[static_cast<size_t>(b) * f.w + a]); };
    y = (H(i, j) * (1 - tx) + H(i + 1, j) * tx) * (1 - tz) + (H(i, j + 1) * (1 - tx) + H(i + 1, j + 1) * tx) * tz;
    return true;
}

bool HillTiltOn(const Config& cfg)
{
    // (Asked for every draw while on: worked out once a frame.)
    static unsigned frame = ~0u;
    static bool on = false;
    if (frame != g_frameNumber) {
        frame = g_frameNumber;
        on = cfg.hillTilt > 0.0 && !(cfg.enabled && !StandsDown(cfg)) && replay::Current() == replay::Mode::Off &&
             postfx::ThirdPersonCamera() && !gamertags::Watching();
    }
    return cfg.hillTilt > 0.0 && on;
}

// The ground's slope ahead (degrees up) along the camera's level heading: a line fitted to the heightmap from
// kHillBehindM behind your rider to kHillAheadM ahead. False without a heightmap, or your rider off it.
bool HillSlopeAhead(const double view[16], const double rider[3], double perMetre, double& slopeDeg, bool& inAir)
{
    // The camera's forward in the world (its view's third row, negated), level.
    double fx = -view[2], fz = -view[10];
    const double length = std::sqrt(fx * fx + fz * fz);
    if (length < 1e-6)
        return false;
    fx /= length;
    fz /= length;
    double ground = 0;
    if (!HillGroundAt(rider[0], rider[2], ground))
        return false;
    inAir = rider[1] - ground > kHillAirM * perMetre;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    int n = 0;
    for (double d = -kHillBehindM; d <= kHillAheadM + 1e-9; d += 1.0) {
        double y = 0;
        if (!HillGroundAt(rider[0] + fx * d * perMetre, rider[2] + fz * d * perMetre, y))
            continue;
        const double x = d * perMetre;
        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
        ++n;
    }
    const double denominator = n * sxx - sx * sx;
    if (n < 8 || std::fabs(denominator) < 1e-12)
        return false;
    slopeDeg = std::atan((n * sxy - sx * sy) / denominator) * 180.0 / 3.14159265358979;
    return true;
}

// The tilt this frame (degrees), stepped once a frame while the setting is on.
double StepHillTilt(const Config& cfg, bool on, const double view[16])
{
    HillTiltState& h = g_hillTilt;
    const double now = camera::ContentTime();
    const double dt = h.lastAt > 0 ? now - h.lastAt : 0.0;
    h.lastAt = now;
    if (dt <= 0.0 || dt > 0.25) {  // paused, loading, a menu: start level
        const bool logged = h.logged;
        h = HillTiltState{};
        h.lastAt = now;
        h.logged = logged;
        return 0.0;
    }
    double target = 0.0, rider[3], velocity[3];
    const double perMetre = postfx::GameUnitsPerMetre() > 0 ? postfx::GameUnitsPerMetre() : 3.2808;
    h.slope = 0.0;
    TestHillField();
    if (on && postfx::OwnRiderWorld(rider)) {
        bool inAir = false;
        double slope = 0;
        if (HillSlopeAhead(view, rider, perMetre, slope, inAir)) {
            h.slope = slope;
            h.climbFor = 0.0;
            if (!inAir)
                target = (slope - kHillTiltFromDeg) * cfg.hillTilt;
        } else if (postfx::OwnRiderVelocity(velocity)) {
            // (No heightmap: the way your rider goes, once it has climbed steeply a moment.)
            const double vUp = velocity[1];
            const double level = std::sqrt(velocity[0] * velocity[0] + velocity[2] * velocity[2]);
            const double climb = std::atan2(vUp, level) * 180.0 / 3.14159265358979;
            h.slope = climb;
            h.climbFor = level > 2.0 * perMetre && climb > kHillTiltFromDeg ? h.climbFor + dt : 0.0;
            if (h.climbFor >= 0.25)
                target = (climb - kHillTiltFromDeg) * cfg.hillTilt;
        }
    }
    target = std::fmax(0.0, std::fmin(target, kHillTiltMaxDeg));
    h.target = target;
    // Eased only enough to take the heightmap's texel steps out (about a fifth of a second): the slope ahead
    // already rises and falls ahead of you.
    h.deg += (target - h.deg) * (1.0 - std::exp(-dt * 6.0));
    if (h.deg < 0.01 && target <= 0.0)
        h.deg = 0.0;
    if (!h.logged && h.deg > 3.0) {
        h.logged = true;
        Log("hill tilt: the chase camera tilted up on a climb (%.0f deg, the ground ahead %.0f deg%s; setting %.0f%%)", h.deg,
            h.slope, g_hillField.w > 0 ? "" : ", from your rider's climb: no heightmap", cfg.hillTilt * 100.0);
    }
    return h.deg;
}

// m = (a look up by deg, about the eye) * m.
void PitchViewUp(double m[16], double deg)
{
    const double a = deg * 3.14159265358979 / 180.0, c = std::cos(a), s = std::sin(a);
    for (int col = 0; col < 4; ++col) {
        const double y = m[col * 4 + 1], z = m[col * 4 + 2];
        m[col * 4 + 1] = c * y + s * z;
        m[col * 4 + 2] = -s * y + c * z;
    }
}

// m = (the same look up, the camera swung round pivot - a point in m's eye space, your rider - so it stays
// where it was in the picture) * m: the chase camera pivots about your rider, down behind it as it looks up.
void PitchViewAbout(double m[16], double deg, const double pivot[3])
{
    for (int r = 0; r < 3; ++r)
        m[12 + r] -= pivot[r];
    PitchViewUp(m, deg);
    for (int r = 0; r < 3; ++r)
        m[12 + r] += pivot[r];
}

// The most of tilt the camera can swing down round pivot and stay kHillCameraClearM over the ground (the
// heightmap's; none known: all of it). before: the correction it goes on top of; view: the game's.
constexpr double kHillCameraClearM = 0.6;
double HillTiltClear(const double view[16], const double before[16], const double pivot[3], double tilt)
{
    double toRaw[16], toWorld[16];
    if (g_hillField.w < 2 || !InverseAffine(before, toRaw) || !InverseAffine(view, toWorld))
        return tilt;
    const double perMetre = postfx::GameUnitsPerMetre() > 0 ? postfx::GameUnitsPerMetre() : 3.2808;
    const auto Clear = [&](double deg) {
        // Where the eye goes (in before's eye space): pivot + R^-1 (-pivot).
        const double a = deg * 3.14159265358979 / 180.0, c = std::cos(a), s = std::sin(a);
        const double e[3] = { 0.0, pivot[1] + (c * -pivot[1] - s * -pivot[2]), pivot[2] + (s * -pivot[1] + c * -pivot[2]) };
        double raw[3], world[3];
        for (int r = 0; r < 3; ++r)
            raw[r] = toRaw[r] * e[0] + toRaw[4 + r] * e[1] + toRaw[8 + r] * e[2] + toRaw[12 + r];
        for (int r = 0; r < 3; ++r)
            world[r] = toWorld[r] * raw[0] + toWorld[4 + r] * raw[1] + toWorld[8 + r] * raw[2] + toWorld[12 + r];
        double ground = 0;
        return !HillGroundAt(world[0], world[2], ground) || world[1] - ground >= kHillCameraClearM * perMetre;
    };
    if (Clear(tilt))
        return tilt;
    double low = 0.0, high = tilt;  // (as far as it goes and stays clear)
    for (int i = 0; i < 8; ++i) {
        const double mid = 0.5 * (low + high);
        (Clear(mid) ? low : high) = mid;
    }
    return low;
}

// Returns the matrix to actually upload: value itself, or scratch holding C * value.
const GLfloat* CorrectModelview(GLuint program, GLint location, GLsizei count, GLboolean transpose,
                                const GLfloat* value, GLfloat* scratch)
{
    const Config& cfg = GetConfig();
    if (!Correcting(cfg) || !value || count != 1 || transpose)
        return value;
    const bool lookOnly = LookOnly(cfg);
    // The mod off and the look keys not turning the view: once the camera has been seen this frame
    // there's nothing more to do (the sky only matters before it, the bike tracker is off) - skipped
    // before the lookups, as this runs for every draw.
    // (Nor with the first person mod off - the replay cameras on, not in a replay: nothing to do.)
    if ((lookOnly || !cfg.enabled) && g_camera.capturedThisFrame && !g_camera.haveCorrection)
        return value;

    AcquireSRWLockShared(&g_lock);
    const bool isModelview = g_modelviewUniforms.count(UniformKey(program, location)) != 0;
    const bool knownCamera = !g_cameraPrograms.empty();
    const bool isCamera    = g_cameraPrograms.count(program) != 0;
    ReleaseSRWLockShared(&g_lock);

    if (!isModelview || !IsRigid(value) || IsIdentity(value))
        return value;

    // The terrain program's first upload is the bare view matrix. If the configured terrain
    // uniform was never seen, fall back to the first rigid upload that has a translation.
    if (!g_camera.capturedThisFrame && (knownCamera ? isCamera : HasTranslation(value))) {
        double view[16];
        for (int i = 0; i < 16; ++i)
            view[i] = value[i];
        g_camera.capturedThisFrame = true;
        // A replay (or a race watched) first: the replay cameras' (their own setting) - or, the first person
        // mod on, the game's own replay camera left as it is (it sits replays out). Then the look keys alone,
        // then the first person mod.
        replay::Mode replayMode = replay::Mode::Off;
        const replay::Mode replayBefore = replay::Current();
        // (Tests: MXCAM_TEST_WATCHING - watching, without a recording to tell it by.)
        static const bool testWatching = GetEnvironmentVariableA("MXCAM_TEST_WATCHING", nullptr, 0) > 0;
        replay::SetRecordingGrows(gamelog::RecordingGrows());  // (a replay the game plays: it writes no recording)
        replay::SetStandingDown(StandsDown(cfg), camera::ContentTime());
        replay::SetWatching(testWatching || gamertags::Watching());
        replay::SetFollowingOther(testWatching || postfx::FollowingOtherRider());
        if (cfg.replayCameras || cfg.replayThirdLock || cfg.enabled || cfg.replayControls)
            replayMode = replay::Update(view, camera::ContentTime(), g_camera.correction, g_camera.rotationOnly);
        double lookYaw = 0, lookPitch = 0, lookRoll = 0, keyRoll = 0;
        bool replayView = false;  // (the replay's free camera or keyframes: the hill tilt sits it out)
        if (replayui::FreeLookAngles(lookYaw, lookPitch, lookRoll)) {
            replayView = true;
            // The replay's free camera aimed with the mouse (replayui): the view turned to that aim.
            g_camera.haveCorrection = replay::FreeLook(view, lookYaw, lookPitch, lookRoll, g_camera.correction, g_camera.rotationOnly);
            if (g_camera.haveCorrection) {
                NoteCorrectedCamera(view);
                g_ground.awayDeg = LookAwayDeg(view);
                g_terrain.lookingAway = g_ground.awayDeg > kLookAwayFillDeg;
            }
            DumpCall("^ CAMERA  replay free look: heading %.1f, elevation %.1f, roll %.1f deg", lookYaw * 57.29578, lookPitch * 57.29578,
                     lookRoll * 57.29578);
        } else if (replayui::KeyframeRoll(keyRoll)) {
            replayView = true;
            // Keyframes played: the game's camera on its path, rolled as the keyframes were (it can't roll itself).
            g_camera.haveCorrection = replay::RollView(view, keyRoll, g_camera.correction, g_camera.rotationOnly);
            if (g_camera.haveCorrection) {
                NoteCorrectedCamera(view);
                g_ground.awayDeg = LookAwayDeg(view);
                g_terrain.lookingAway = g_ground.awayDeg > kLookAwayFillDeg;
            }
            DumpCall("^ CAMERA  replay keyframes rolled %.1f deg", keyRoll * 57.29578);
        } else if (replayMode != replay::Mode::Off) {
            // A replay: the helmet cam and the bike tracker sit it out.
            if (replayBefore == replay::Mode::Off)
                bike::Reset();
            g_camera.haveCorrection = replay::Corrects(replayMode);
            if (g_camera.haveCorrection)
                NoteCorrectedCamera(view);
            char text[256];
            replay::Describe(text, sizeof text);
            DumpCall("^ CAMERA  %s", text);
        } else if (lookOnly) {
            // The mod off: the look keys alone turn the game's camera (never a replay's).
            // (Not a replay's - only while watching: riding, the game's own 3rd person camera can hold the replay
            // camera's look a moment, and the look keys stopped working for a second.)
            const bool replayCamera = replay::LooksLikeReplay(view, camera::ContentTime()) && gamertags::Watching();
            {
                static bool told = false;
                if (replayCamera != told) {
                    told = replayCamera;
                    Log("look: %s", replayCamera ? "the game's replay camera while watching - the look keys leave it alone"
                                                 : "the look keys turn the game's camera again");
                }
            }
            g_camera.haveCorrection = !replayCamera && camera::LookOnlyUpdate(view, g_camera.correction);
            if (g_camera.haveCorrection) {
                std::copy(g_camera.correction, g_camera.correction + 16, g_camera.rotationOnly);
                OrbitOwnRider(view, g_camera.correction);  // (third person; the rotation-only copy stays put)
                NoteCorrectedCamera(view);
                g_ground.awayDeg = LookAwayDeg(view);
                g_terrain.lookingAway = g_ground.awayDeg > kLookAwayFillDeg;
                DumpCall("^ CAMERA  look only (first person mod off): %.0f deg from the game camera", g_ground.awayDeg);
            } else {
                DumpCall("^ CAMERA  look only (first person mod off): looking ahead, untouched");
            }
        } else if (cfg.enabled && !StandsDown(cfg)) {
            bike::BeginFrame(view);
            g_camera.haveCorrection = camera::Update(view, g_camera.correction) &&
                                      camera::RotationCorrection(g_camera.rotationOnly);
            if (g_camera.haveCorrection) {
                OrbitOwnRider(view, g_camera.correction);  // (third person)
                NoteCorrectedCamera(view);
                g_ground.awayDeg = LookAwayDeg(view);
                g_terrain.lookingAway = g_ground.awayDeg > kLookAwayFillDeg;
                const camera::Telemetry& t = camera::LastTelemetry();
                DumpCall("^ CAMERA  dt=%.1fms lag=%.2fdeg roll=%.2fdeg rollCorr=%.2fdeg pitchExcess=%.1fdeg "
                         "viewPitch=%.1fdeg lookYaw=%.0fdeg airYaw=%.1fdeg air=%.2f bike=%s %s accelUp=%.2fg "
                         "neck=%.1fmm eyeHeight%+.1fmm",
                         t.dtMs, t.lagDeg, t.rawRollDeg, t.rollCorrectionDeg, t.pitchExcessDeg, t.viewPitchDeg,
                         t.lookYawDeg, t.airYawDeg, t.airborne, t.bikeTracked ? "yes" : "no",
                         t.customActive ? "CUSTOM" : "GAME", t.verticalAccelG, t.neckOffset * 1000.0,
                         t.verticalOffset * 1000.0);
            } else {
                DumpCall("^ CAMERA rejected (not a rigid view matrix)");
            }
        }
        // Third person: the hill tilt, on top of the look keys' turn or alone (stepped every frame while it's
        // on, so it eases back out).
        g_hillTilt.alone = false;
        g_hillTilt.applied = 0.0;
        if (cfg.hillTilt > 0.0) {
            const bool tiltOn = !replayView && replayMode == replay::Mode::Off && HillTiltOn(cfg);
            const double tilt = StepHillTilt(cfg, tiltOn, view);
            if (tiltOn && !lookOnly)
                g_camera.haveCorrection = false;  // (nothing else turns the view: last frame's tilt isn't kept)
            if (tiltOn && tilt > 0.0) {
                if (!g_camera.haveCorrection) {
                    for (int i = 0; i < 16; ++i)
                        g_camera.correction[i] = g_camera.rotationOnly[i] = (i % 5 == 0) ? 1.0 : 0.0;
                    g_hillTilt.alone = true;
                }
                // Swung round your rider (where the look keys' turn, if any, put it), kept off the ground.
                double rider[3], pivot[3];
                if (postfx::OwnRiderForLook(rider)) {
                    const double* C = g_camera.correction;
                    for (int r = 0; r < 3; ++r)
                        pivot[r] = C[r] * rider[0] + C[4 + r] * rider[1] + C[8 + r] * rider[2] + C[12 + r];
                    const double clear = HillTiltClear(view, g_camera.correction, pivot, tilt);
                    g_hillTilt.applied = clear;
                    PitchViewAbout(g_camera.correction, clear, pivot);
                    PitchViewUp(g_camera.rotationOnly, clear);
                } else {
                    g_hillTilt.applied = tilt;
                    PitchViewUp(g_camera.correction, tilt);
                    PitchViewUp(g_camera.rotationOnly, tilt);
                }
                g_camera.haveCorrection = true;
                NoteCorrectedCamera(view);
                g_ground.awayDeg = LookAwayDeg(view);
                g_terrain.lookingAway = g_ground.awayDeg > kLookAwayFillDeg || tilt > 3.0;
                DumpCall("^ CAMERA  hill tilt: %.1f deg up%s", g_hillTilt.applied, g_hillTilt.alone ? "" : " (with the look keys)");
            }
        }
    } else if (!HasTranslation(value)) {
        // The sky: a rotation-only view, drawn before the terrain. Its rotation is this frame's
        // raw camera rotation, which is all the orientation half of the camera pipeline needs,
        // so the sky turns in step with this frame's world instead of last frame's. Only the
        // rotation is applied: the sky is infinitely far away, so eye offsets (neck, head
        // position) must not move it.
        double view[16];
        for (int i = 0; i < 16; ++i)
            view[i] = value[i];
        ConsiderSkyRotation(view);
    } else if (g_camera.capturedThisFrame && !lookOnly && replay::Current() == replay::Mode::Off) {
        bike::Observe(program, value);  // raw View * Model: one of the candidates for the bike
    }
    if (!g_camera.haveCorrection)
        return value;

    // scratch = C * value, accumulated in double precision.
    const double* correction = HasTranslation(value) ? g_camera.correction : g_camera.rotationOnly;
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            double sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += correction[k * 4 + r] * value[c * 4 + k];
            scratch[c * 4 + r] = static_cast<GLfloat>(sum);
        }
    }
    ++g_camera.correctedThisFrame;
    return scratch;
}

// ---- What the shaders need to know (postfx.h) ----------------------------------------------
bool IsPerspectiveMatrix(const GLfloat* m)
{
    return std::fabs(m[15]) < 1e-6f && std::fabs(m[11]) > 1e-6f && std::fabs(m[3]) < 1e-6f && std::fabs(m[7]) < 1e-6f;
}

// Every mat4 upload: perspective projections, and per program whether its u_modelview holds a
// 3D object, an identity (2D screens) or something scaled (HUD elements). The terrain's first
// upload of the frame is the camera; uploaded is what actually went to the driver for it.
void NoteSceneMatrix(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat* value,
                     const GLfloat* uploaded)
{
    if (!value || count != 1 || location < 0)
        return;
    GLfloat transposed[16];
    const GLfloat* m = value;
    if (transpose) {
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                transposed[c * 4 + r] = value[r * 4 + c];
        m = transposed;
    }
    AcquireSRWLockShared(&g_lock);
    const bool isModelview = g_modelviewUniforms.count(UniformKey(program, location)) != 0;
    const bool knownCamera = !g_cameraPrograms.empty();
    const bool isCamera    = g_cameraPrograms.count(program) != 0;
    ReleaseSRWLockShared(&g_lock);

    if (IsPerspectiveMatrix(m)) {
        postfx::NoteProjection(m, isCamera);
        ProgramProjection& projection = g_programProjection[program];
        projection.location = location;
        std::copy(m, m + 16, projection.value);
        return;
    }
    if (!isModelview) {
        // Set while the HUD is drawn, with the speedometer on (ShifterKey).
        if (g_hudBeganFrame == g_frameNumber && GetConfig().speedometer) {
            unsigned long long h = 1469598103934665603ull;
            for (int k = 0; k < 16; ++k)
                h = (h ^ static_cast<unsigned long long>(std::llround(m[k] * 1024.0f))) * 1099511628211ull;
            if (g_hudMatrices.size() < 256)
                g_hudMatrices[static_cast<unsigned long long>(program) << 32 | static_cast<unsigned>(location)] = h;
        }
        // A flat projection (the HUD's): where its draws land on screen (LeaveOutGameOverlay).
        if (GetConfig().hideCursor || GetConfig().hidePitBoard || GetConfig().hideGameSpeedo) {
            AcquireSRWLockShared(&g_lock);
            const auto name = g_uniforms.find(UniformKey(program, location));
            const bool projection = name != g_uniforms.end() && name->second.find("proj") != std::string::npos;
            ReleaseSRWLockShared(&g_lock);
            if (projection) {
                ProgramProjection& flat = g_flatProjection[program];
                flat.location = location;
                std::copy(m, m + 16, flat.value);
            }
        }
        return;
    }
    const bool identity = IsIdentity(m);
    const bool scene = !identity && IsRigid(m);
    ProgramModelview& kind = g_programModelview[program];
    kind.frame = g_frameNumber;
    kind.kind = scene ? ModelviewKind::Scene : identity ? ModelviewKind::Identity : ModelviewKind::Scaled;
    kind.location = location;
    kind.transposed = transpose != GL_FALSE;
    std::copy(uploaded, uploaded + 16, kind.uploaded);
    std::copy(m, m + 16, kind.raw);
    if (!identity && g_shaderViewSet && HasTranslation(m))
        postfx::NoteObject(program, m);  // one of them is your bike, others its wheels  // one of them is your bike (the headlight rides on it)
    if (!g_shaderViewSet && scene && (knownCamera ? isCamera : HasTranslation(m))) {
        g_shaderViewSet = true;
        double raw[16], rendered[16];
        for (int i = 0; i < 16; ++i) {
            raw[i] = m[i];
            rendered[i] = transpose ? m[i] : uploaded[i];  // transposed uploads are never corrected
        }
        std::copy(raw, raw + 16, g_lobbyView);  // (lobby wheels: postfx's is gone by the frame's end)
        g_haveLobbyView = true;
        postfx::NoteView(raw, rendered);
    }
}

// Whether the bound program's next draw is flat, drawn over the 3D scene (the HUD, the game's
// menus): why, or null for part of the 3D scene.
const char* FlatDrawReason()
{
    const auto found = g_programModelview.find(g_program);
    const bool fresh = found != g_programModelview.end() && found->second.frame == g_frameNumber;
    if (fresh && found->second.kind == ModelviewKind::Scene)
        return nullptr;
    if (fresh && found->second.kind == ModelviewKind::Scaled)
        return "a scaled u_modelview";
    if (!real_glIsEnabled)
        real_glIsEnabled = reinterpret_cast<PFN_IsEnabled>(GetRealGLFunction("glIsEnabled"));
    if (real_glIsEnabled && !real_glIsEnabled(GL_DEPTH_TEST))
        return fresh ? "an identity u_modelview without depth testing" : "drawn without depth testing";
    return nullptr;
}

// Before a draw call, while the shaders wait for the HUD: is this draw the start of it?
void CheckSceneEnd()
{
    if (const char* why = FlatDrawReason())
        postfx::SceneEnd(g_program, why);
}

// The game's lens flare: its sprites are added onto the picture (additive blending) after the
// 3D scene, as 2D draws (a scaled or identity u_modelview, or none), and its sun is a billboard
// that turns with the camera but doesn't move with it. With a time of day set they would still
// sit at the game's own sun (at night: a glare in the dark sky and ghosts on the ground).
std::unordered_set<GLuint> g_loggedFlare;  // render thread only

bool IsGameFlare()
{
    if (!real_glIsEnabled)
        real_glIsEnabled = reinterpret_cast<PFN_IsEnabled>(GetRealGLFunction("glIsEnabled"));
    if (!real_glGetIntegerv)
        real_glGetIntegerv = reinterpret_cast<PFN_GetIntegerv>(GetRealGLFunction("glGetIntegerv"));
    if (!real_glIsEnabled || !real_glGetIntegerv || !real_glIsEnabled(GL_BLEND))
        return false;
    constexpr GLenum kBlendDstRgb = 0x80C8;
    GLint dst = 0;
    real_glGetIntegerv(kBlendDstRgb, &dst);
    if (dst != GL_ONE)
        return false;  // not added onto the picture
    const auto found = g_programModelview.find(g_program);
    const bool fresh = found != g_programModelview.end() && found->second.frame == g_frameNumber;
    if (!fresh && real_glIsEnabled(GL_DEPTH_TEST))
        return false;  // no u_modelview of its own this frame, and depth tested: part of the world
    const bool flat = !fresh || found->second.kind != ModelviewKind::Scene;
    if (!flat && HasTranslation(found->second.uploaded))
        return false;  // something in the world (dust, lights): keep it
    if (g_loggedFlare.insert(g_program).second)
        Log("postfx: hiding the game's lens flare while a time of day is set (program %u, %s)", g_program,
            flat ? "added onto the picture in 2D" : "a billboard in the sky");
    return true;
}

// ---- The game's HUD parts and cursor while riding (Config::hidePitBoard / hideGameSpeedo / hideCursor)
// The HUD is what's drawn flat over this frame's 3D scene (FlatDrawReason), on screen, up to the
// swap; frames with no 3D scene are the game's menus and are never touched. Its pit board and its
// speedometer are told apart from the rest of it by their pictures (GameHudPart). The game's cursor,
// if it draws one of its own, is the flat draw whose place on screen follows the mouse: learnt
// while the mouse moves (in the menus too), by its program, texture, size and vertex count. When
// and for how long they're hidden is overlay.cpp's (HideGameOverlayNow).
std::atomic<bool> g_sceneOnScreen{ false };
int  g_hudSkipped = 0, g_cursorSkipped = 0;  // this frame

struct CursorTrack {
    unsigned long long signature = 0;
    unsigned frame = 0, prevFrame = 0;     // the frames it was last drawn in
    float    x = 0, y = 0, prevX = 0, prevY = 0;  // where on screen (client pixels from the top left)
    bool     twice = false;                // drawn more than once this frame: which one moved?
    int      hits = 0;                     // frames in a row it moved with the mouse
};
std::vector<CursorTrack> g_cursorTracks;
constexpr size_t kMaxCursorTracks = 128;
constexpr int    kCursorHits = 4;
unsigned long long g_cursorSignature = 0;  // the game's cursor (0: not found)
float g_mouseX = 0, g_mouseY = 0;
float g_mouseMoveX[2] = {}, g_mouseMoveY[2] = {};  // the mouse's move over this frame and the one before
bool  g_haveMouse = false;
GLint g_viewport[4] = {};
unsigned g_viewportFrame = 0;

// Blended additively onto the picture (the lens flare): not the HUD.
bool AddedOntoPicture()
{
    if (!real_glIsEnabled)
        real_glIsEnabled = reinterpret_cast<PFN_IsEnabled>(GetRealGLFunction("glIsEnabled"));
    if (!real_glGetIntegerv)
        real_glGetIntegerv = reinterpret_cast<PFN_GetIntegerv>(GetRealGLFunction("glGetIntegerv"));
    if (!real_glIsEnabled || !real_glGetIntegerv || !real_glIsEnabled(GL_BLEND))
        return false;
    constexpr GLenum kBlendDstRgb = 0x80C8;
    GLint dst = 0;
    real_glGetIntegerv(kBlendDstRgb, &dst);
    return dst == GL_ONE;
}

bool DrawingToScreen()
{
    if (!real_glGetIntegerv)
        real_glGetIntegerv = reinterpret_cast<PFN_GetIntegerv>(GetRealGLFunction("glGetIntegerv"));
    if (!real_glGetIntegerv)
        return false;
    constexpr GLenum kDrawFramebufferBinding = 0x8CA6;
    GLint fb = 0;
    real_glGetIntegerv(kDrawFramebufferBinding, &fb);
    return fb == 0;
}

// A flat draw with a modelview of its own: where its origin lands on screen, and what it is.
bool FlatDrawPlace(const DrawCall& draw, float& x, float& y, unsigned long long& signature)
{
    const auto mv = g_programModelview.find(g_program);
    if (mv == g_programModelview.end() || mv->second.frame != g_frameNumber || mv->second.kind != ModelviewKind::Scaled ||
        mv->second.transposed)
        return false;
    const GLfloat* m = mv->second.raw;
    float clip[4] = { m[12], m[13], m[14], 1.0f };
    const auto flat = g_flatProjection.find(g_program);
    if (flat != g_flatProjection.end()) {
        const GLfloat* p = flat->second.value;
        for (int i = 0; i < 4; ++i)
            clip[i] = p[i] * m[12] + p[4 + i] * m[13] + p[8 + i] * m[14] + p[12 + i];
    }
    if (std::fabs(clip[3]) < 1e-6f)
        return false;
    if (g_viewportFrame != g_frameNumber) {
        g_viewportFrame = g_frameNumber;
        if (real_glGetIntegerv)
            real_glGetIntegerv(GL_VIEWPORT, g_viewport);
    }
    if (g_viewport[2] <= 0 || g_viewport[3] <= 0)
        return false;
    x = (clip[0] / clip[3] * 0.5f + 0.5f) * g_viewport[2] + g_viewport[0];
    y = (0.5f - clip[1] / clip[3] * 0.5f) * g_viewport[3];
    const unsigned long long scaleX = static_cast<unsigned long long>(std::lround(std::fabs(m[0]) * 4096.0f));
    const unsigned long long scaleY = static_cast<unsigned long long>(std::lround(std::fabs(m[5]) * 4096.0f));
    signature = (static_cast<unsigned long long>(g_program) * 0x9E3779B97F4A7C15ull) ^
                (static_cast<unsigned long long>(g_boundTextures[0]) * 0xC2B2AE3D27D4EB4Full) ^
                (static_cast<unsigned long long>(draw.count) * 0x165667B19E3779F9ull) ^ (scaleX << 20) ^ (scaleY << 40);
    return signature != 0;
}

// Notes where a flat draw is this frame, for finding the cursor among them.
void TrackFlatDraw(unsigned long long signature, float x, float y)
{
    CursorTrack* track = nullptr;
    for (CursorTrack& t : g_cursorTracks)
        if (t.signature == signature) {
            track = &t;
            break;
        }
    if (!track) {
        if (g_cursorTracks.size() >= kMaxCursorTracks)
            return;
        g_cursorTracks.push_back(CursorTrack{});
        track = &g_cursorTracks.back();
        track->signature = signature;
    }
    if (track->frame == g_frameNumber) {
        track->twice = true;
        return;
    }
    track->prevFrame = track->frame;
    track->prevX = track->x;
    track->prevY = track->y;
    track->frame = g_frameNumber;
    track->x = x;
    track->y = y;
    track->twice = false;
}

// At the end of a frame: the flat draw that moved with the mouse, a few frames running, is the
// game's cursor. (The game may draw it where the mouse was a frame ago: either move counts.)
void LearnCursor()
{
    float mx = 0, my = 0;
    const bool have = GameCursorPos(mx, my);
    g_mouseMoveX[1] = g_mouseMoveX[0];
    g_mouseMoveY[1] = g_mouseMoveY[0];
    g_mouseMoveX[0] = have && g_haveMouse ? mx - g_mouseX : 0.0f;
    g_mouseMoveY[0] = have && g_haveMouse ? my - g_mouseY : 0.0f;
    g_haveMouse = have;
    g_mouseX = mx;
    g_mouseY = my;
    if (!have)
        return;
    const bool mouseMoved = std::fabs(g_mouseMoveX[0]) + std::fabs(g_mouseMoveY[0]) >= 4.0f ||
                            std::fabs(g_mouseMoveX[1]) + std::fabs(g_mouseMoveY[1]) >= 4.0f;
    for (size_t i = 0; i < g_cursorTracks.size();) {
        CursorTrack& t = g_cursorTracks[i];
        if (g_frameNumber - t.frame > 600) {  // not drawn for a while
            g_cursorTracks[i] = g_cursorTracks.back();
            g_cursorTracks.pop_back();
            continue;
        }
        ++i;
        if (t.frame != g_frameNumber || t.prevFrame + 1 != g_frameNumber || t.twice)
            continue;
        const float dx = t.x - t.prevX, dy = t.y - t.prevY;
        const bool itMoved = std::fabs(dx) + std::fabs(dy) > 0.5f;
        if (!mouseMoved && !itMoved)
            continue;
        bool withMouse = false;
        for (int k = 0; k < 2 && !withMouse; ++k) {
            const float mdx = g_mouseMoveX[k], mdy = g_mouseMoveY[k];
            const float size = std::fabs(mdx) + std::fabs(mdy);
            withMouse = size >= 4.0f && std::fabs(dx - mdx) + std::fabs(dy - mdy) < 3.0f + 0.05f * size;
        }
        withMouse = withMouse && std::fabs(t.x - mx) + std::fabs(t.y - my) < 160.0f;
        t.hits = withMouse ? t.hits + 1 : 0;
        if (t.hits >= kCursorHits && g_cursorSignature != t.signature) {
            g_cursorSignature = t.signature;
            Log("hud: found the game's own mouse cursor (it follows the mouse on screen); hidden while riding");
        }
    }
}

// The game's own menu over the race (Esc): it's drawn flat over the 3D scene like the HUD, so it's
// told apart by what it draws that the HUD doesn't. Esc opens it; while it's open, the flat draws
// the HUD hasn't drawn lately that keep being drawn are the menu's, learnt for the session. From
// then on the menu is open while those are drawn (however it was opened or closed), and Esc
// toggles it in between. Each page of it is learnt as a whole, and it's open only while most of one
// page is drawn: a page learnt as any two draws once had a couple of HUD texts that changed while it
// was open (a timer, a position) taken for it, and the HUD and cursor then never went.
struct GameMenuWatch {
    std::unordered_map<unsigned long long, unsigned> hudSeen;  // flat draw -> last frame drawn with the menu closed
    std::unordered_map<unsigned long long, int> candidates;     // while open: frames each one was drawn
    std::vector<std::unordered_set<unsigned long long>> pages;  // learnt: the menu's pages, each its draws
    std::vector<unsigned long long> frameDraws;                 // this frame's flat draws
    int  logs = 0;          // (its opening and closing logged, the first few times)
    bool open = false;
    bool sawMenu = false;   // its draws seen since it opened
    int  window = 0;        // frames learnt over so far (in windows of kMenuLearnFrames)
    int  absent = 0;        // frames in a row its draws weren't seen, after they were
    int  unseenOpen = 0;    // frames open without its draws seen (once they're known)
    int  pageFrames = 0;    // frames in a row a learnt page was drawn (3 to open it by that alone)
    bool firstWindow = false;  // the first window of frames since Esc opened it (its page shows at once)
    bool loggedOpen = false, loggedLearnt = false;
};
GameMenuWatch g_gameMenu;
constexpr int      kMenuLearnFrames = 45;
constexpr size_t   kMenuPageDraws = 6;  // (a page's draws at least)
constexpr unsigned kHudRecentFrames = 600;  // ~10 s: a HUD draw that recent isn't the menu's

unsigned long long FlatDrawKey(const DrawCall& draw)
{
    return (static_cast<unsigned long long>(g_program) * 0x9E3779B97F4A7C15ull) ^
           (static_cast<unsigned long long>(g_boundTextures[0]) * 0xC2B2AE3D27D4EB4Full) ^
           (static_cast<unsigned long long>(static_cast<unsigned>(draw.count)) * 0x165667B19E3779F9ull) ^
           (static_cast<unsigned long long>(draw.mode) << 56) ^ (static_cast<unsigned long long>(draw.kind) << 60);
}

// Whether most of one of the menu's pages is drawn this frame (60% of it, and two draws at least).
bool MenuPageDrawn()
{
    const std::unordered_set<unsigned long long> drawn(g_gameMenu.frameDraws.begin(), g_gameMenu.frameDraws.end());
    for (const auto& page : g_gameMenu.pages) {
        size_t present = 0;
        for (unsigned long long key : page)
            present += drawn.count(key);
        if (present >= 2 && present * 10 >= page.size() * 6)
            return true;
    }
    return false;
}

void LogGameMenu(const char* what)
{
    if (g_gameMenu.logs < 30) {
        ++g_gameMenu.logs;
        Log("hud: the game's menu %s", what);
    }
}

// At the end of a frame with the HUD or cursor hidden: is the game's menu open?
void UpdateGameMenu()
{
    GameMenuWatch& m = g_gameMenu;
    const int escapes = TakeGameEscapes();
    if (!g_shaderViewSet) {  // no race on screen: the game's own menu screens, left alone anyway
        m.open = m.sawMenu = false;
        m.candidates.clear();
        m.window = m.absent = 0;
        m.frameDraws.clear();
        return;
    }
    for (int k = 0; k < escapes; ++k) {
        m.open = !m.open;
        m.sawMenu = false;
        m.absent = m.unseenOpen = 0;
        m.candidates.clear();
        m.window = 0;
        m.firstWindow = m.open;
        LogGameMenu(m.open ? "opened (Esc): the HUD and the menu are shown while it's open" : "closed (Esc): the HUD hidden again");
        if (m.open && !m.loggedOpen)
            m.loggedOpen = true;
    }
    const bool learnt = !m.pages.empty();
    // (A page drawn on its own opens it only on 3 frames in a row: one frame's flat draws matching one by
    // chance - a HUD message - opened it for 6 frames every few seconds, and the hidden HUD and the lap
    // timer flickered with it. Once it's open, a frame of its page keeps it so.)
    const bool pageDrawn = learnt && MenuPageDrawn();
    m.pageFrames = pageDrawn ? m.pageFrames + 1 : 0;
    if (pageDrawn && (m.open || m.pageFrames >= 3)) {
        if (!m.open)
            LogGameMenu("is open (a page of it is drawn)");
        m.open = true;
        m.sawMenu = true;
        m.absent = m.unseenOpen = 0;
    } else if (m.open && m.sawMenu && ++m.absent >= 6) {
        m.open = m.sawMenu = false;  // closed without Esc (a click in it)
        m.candidates.clear();
        m.window = 0;
        LogGameMenu("closed (its pages aren't drawn any more): the HUD hidden again");
    } else if (m.open && !m.sawMenu && learnt && ++m.unseenOpen >= 2 * kMenuLearnFrames) {
        // Esc, but none of the menu's pages (nor one learnt meanwhile, a page of it not seen yet): it
        // was for something else (the chat) and the menu isn't open.
        m.open = false;
        m.candidates.clear();
        m.window = m.unseenOpen = 0;
        LogGameMenu("isn't open after all (that Esc was for something else): the HUD hidden again");
    }
    if (m.open) {
        // Learning: the draws the HUD hasn't drawn lately, kept for most of a window of frames: a page
        // (unless it's mostly one already known).
        // (The HUD's own draws, still drawn under it, stay the HUD's while they are: once they'd gone
        // unseen-closed for kHudRecentFrames, a menu left open ~5 s learnt the HUD as a page, and it then
        // showed as "open" whenever the HUD was drawn - the standings hidden after a track change.)
        std::unordered_set<unsigned long long> counted;
        for (unsigned long long key : m.frameDraws) {
            const auto hud = m.hudSeen.find(key);
            if (hud != m.hudSeen.end() && g_frameNumber - hud->second < kHudRecentFrames) {
                hud->second = g_frameNumber;
                continue;
            }
            if (!counted.insert(key).second)
                continue;
            ++m.candidates[key];
        }
        if (++m.window >= kMenuLearnFrames) {
            std::unordered_set<unsigned long long> page;
            for (const auto& c : m.candidates)
                if (c.second * 10 >= m.window * 8)
                    page.insert(c.first);
            // (A page is 6 draws at least: the game's are 10 to 21. Two once learnt in a replay - its own
            // texts - hid the standings, lap timer and tags whenever they were on the screen.)
            bool known = page.size() < kMenuPageDraws;
            for (const auto& old : m.pages) {
                size_t shared = 0;
                for (unsigned long long key : page)
                    shared += old.count(key);
                known = known || shared * 10 >= page.size() * 8;
            }
            const bool first = m.firstWindow;
            m.firstWindow = false;
            if (first && !m.sawMenu && page.size() < kMenuPageDraws) {
                // The menu shows the moment Esc opens it: nothing new on the screen over the first window
                // after it, so that Esc was for something else (in a replay, its controls) and the menu
                // isn't open - or whatever came up later (the replay's own texts) would be learnt as it.
                m.open = false;
                m.candidates.clear();
                m.window = m.unseenOpen = 0;
                LogGameMenu("isn't open after all (nothing of a menu came up after that Esc): the HUD hidden again");
                m.frameDraws.clear();
                return;
            }
            if (!known && m.pages.size() < 32) {
                m.pages.push_back(page);
                if (!m.loggedLearnt || m.logs < 30) {
                    m.loggedLearnt = true;
                    Log("hud: learnt a page of the game's menu (%zu draws of its own, %zu page(s) known): shown whenever it's open",
                        page.size(), m.pages.size());
                }
            }
            m.candidates.clear();
            m.window = 0;
        }
    } else {
        for (unsigned long long key : m.frameDraws)
            m.hudSeen[key] = g_frameNumber;
        if (m.hudSeen.size() > 4096)
            for (auto it = m.hudSeen.begin(); it != m.hudSeen.end();)
                it = g_frameNumber - it->second > kHudRecentFrames ? m.hudSeen.erase(it) : std::next(it);
    }
    m.frameDraws.clear();
}

// Which part of the game's HUD this flat draw is: 1 its pit board, 2 its speedometer, 0 neither.
int GameHudPart(const DrawCall& draw);
bool GameHudPartSeen(int part);
const char* const kHudPartNames[3] = { "", "pit board", "speedometer" };
bool g_loggedPartHidden[3] = {};

// Whether to leave this draw out: a part of the HUD or the game's cursor, while riding with them hidden.
bool LeaveOutGameOverlay(const DrawCall& draw)
{
    const Config& cfg = GetConfig();
    // (The speedometer: the game's gear picture read as it's drawn - GameShifterKey.)
    const bool parts = cfg.hidePitBoard || cfg.hideGameSpeedo || cfg.speedometer;
    if (!parts && !cfg.hideCursor)
        return false;
    const char* flat = FlatDrawReason();
    if (!flat)
        return false;
    float x = 0, y = 0;
    unsigned long long signature = 0;
    const bool placed = cfg.hideCursor && FlatDrawPlace(draw, x, y, signature);
    if (placed)
        TrackFlatDraw(signature, x, y);
    if (!g_shaderViewSet || !DrawingToScreen() || AddedOntoPicture())
        return false;  // the game's menus (no 3D scene), into a texture of its own, or the lens flare
    if (g_gameMenu.frameDraws.size() < 4096)
        g_gameMenu.frameDraws.push_back(FlatDrawKey(draw));
    if (g_hudBeganFrame != g_frameNumber) {
        g_hudBeganFrame = g_frameNumber;
        g_hudMatrices.clear();
    }
    const int part = parts ? GameHudPart(draw) : 0;
    if (part && (part == 1 ? cfg.hidePitBoard : cfg.hideGameSpeedo) && HideGameOverlayNow(false)) {
        ++g_hudSkipped;
        if (!g_loggedPartHidden[part]) {
            g_loggedPartHidden[part] = true;
            Log("hud: hiding the game's %s while riding (first draw: program %u, texture %u)", kHudPartNames[part], g_program,
                g_boundTextures[0]);
        }
        DumpCall("^ SKIPPED  the game's %s (%s)", kHudPartNames[part], flat);
        return true;
    }
    if (placed && g_cursorSignature && signature == g_cursorSignature && HideGameOverlayNow(true)) {
        ++g_cursorSkipped;
        DumpCall("^ SKIPPED  the game's mouse cursor");
        return true;
    }
    return false;
}

// ---- Your own torso and head (see SkinnedProgram) -----------------------------------------
SkinnedProgram* FindSkinned(GLuint program)
{
    // (Asked ~10 times for every draw the game makes - with the lock, ~0.5 ms a frame on a busy track.
    // The last answer kept per thread: programs are only ever added to g_skinned, never removed, and
    // an entry stays where it is, so it holds until another program is asked about or one is added.)
    thread_local GLuint lastProgram = 0;
    thread_local SkinnedProgram* lastSkin = nullptr;
    thread_local unsigned lastVersion = ~0u;
    static const bool noCache = GetEnvironmentVariableA("MXCAM_TEST_NO_DRAW_CACHE", nullptr, 0) > 0;  // (tests: as before)
    const unsigned version = g_skinnedVersion.load(std::memory_order_acquire);
    if (program == lastProgram && version == lastVersion && !noCache)
        return lastSkin;
    AcquireSRWLockShared(&g_lock);
    const auto found = g_skinned.find(program);
    SkinnedProgram* skin = found != g_skinned.end() ? &found->second : nullptr;
    ReleaseSRWLockShared(&g_lock);
    lastProgram = program;
    lastSkin = skin;
    lastVersion = version;
    return skin;
}

// Returns what to upload: uploaded, or scratch holding the helmet camera's own helmet.
const GLfloat* NoteSkinnedView(GLuint program, GLint location, GLsizei count, GLboolean transpose,
                               const GLfloat* value, const GLfloat* uploaded, GLfloat* scratch)
{
    SkinnedProgram* skin = value ? FindSkinned(program) : nullptr;
    if (!skin || location != skin->modelviewLoc || location < 0 || count != 1 || transpose)
        return uploaded;
    if (replay::Collecting() && replay::ObserveModelview(value, scratch)) {
        uploaded = scratch;
        DumpCall("^ HELMET  the followed rider's head, held still under the helmet camera");
    }
    std::copy(value, value + 16, skin->rawView);
    std::copy(uploaded, uploaded + 16, skin->usedView);
    skin->haveView = true;
    return uploaded;
}

void NoteSkinnedCount(GLint location, GLint value)
{
    SkinnedProgram* skin = FindSkinned(g_program);
    if (skin && location == skin->countLoc && location >= 0)
        skin->bones = value;
}

// Bone centres and positions (vec3 arrays).
void NoteSkinnedVectors(GLint location, GLsizei count, const GLfloat* value, bool arb)
{
    SkinnedProgram* skin = value ? FindSkinned(g_program) : nullptr;
    if (!skin || location < 0 || count <= 0)
        return;
    const int n = std::min<int>(count, kMaxBones);
    if (location == skin->centreLoc) {
        std::copy(value, value + n * 3, skin->centre);
        skin->centres = n;
    } else if (location == skin->positionLoc) {
        std::copy(value, value + n * 3, skin->position);
        skin->positions = n;
        skin->positionArb = arb;
        skin->positionEdited = false;
    }
}

void NoteSkinnedRotations(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value, bool arb)
{
    SkinnedProgram* skin = value ? FindSkinned(g_program) : nullptr;
    if (!skin || location != skin->rotationLoc || location < 0 || count <= 0)
        return;
    const int n = std::min<int>(count, kMaxBones);
    std::copy(value, value + n * 9, skin->rotation);
    skin->rotations = n;
    skin->transposed = transpose != GL_FALSE;
    skin->rotationArb = arb;
    skin->rotationEdited = false;
}

// The eye of a rigid modelview, in the space it maps from (column-major: -R^T t).
void EyeOf(const GLfloat* m, double eye[3])
{
    for (int i = 0; i < 3; ++i)
        eye[i] = -(double(m[i * 4]) * m[12] + double(m[i * 4 + 1]) * m[13] + double(m[i * 4 + 2]) * m[14]);
}

// Picks the bones on the body's midline (the torso and head) and says whether this is your own
// rider: the game's eye, taken back into the torso bone's rest pose, has to sit in its head
// (a capture had it at +0.04 +2.19 -0.82, half-span 1.46: centred, above the shoulders, forward).
// Sizes are in units of the skeleton's half-span (the outermost arm bone), so scale doesn't matter.
bool OwnTorso(const SkinnedProgram& skin, int bones, bool hidden[kMaxBones], double rest[3], double* size)
{
    double halfSpan = 0;
    for (int b = 0; b < bones; ++b)
        halfSpan = std::max(halfSpan, std::fabs(double(skin.centre[b * 3])));
    *size = halfSpan;
    if (halfSpan < 1e-3)
        return false;
    int torso = -1, midline = 0;
    for (int b = 0; b < bones; ++b) {
        hidden[b] = std::fabs(skin.centre[b * 3]) <= 0.05 * halfSpan;
        if (!hidden[b])
            continue;
        ++midline;
        if (torso < 0 || skin.centre[b * 3 + 1] > skin.centre[torso * 3 + 1])
            torso = b;  // the highest one carries the head
    }
    if (torso < 0 || midline == bones)
        return false;

    double eye[3];
    EyeOf(skin.rawView, eye);
    const GLfloat* r = skin.rotation + torso * 9;
    double offset[3];
    for (int i = 0; i < 3; ++i)
        offset[i] = eye[i] - skin.position[torso * 3 + i];
    for (int i = 0; i < 3; ++i) {  // R^T (eye - t): the eye relative to the bone's centre, at rest
        double sum = 0;
        for (int k = 0; k < 3; ++k)
            sum += (skin.transposed ? r[k * 3 + i] : r[i * 3 + k]) * offset[k];
        rest[i] = sum;
    }
    return std::fabs(rest[0]) < 0.45 * halfSpan && std::fabs(rest[2]) < 1.2 * halfSpan &&
           rest[1] > 0.6 * halfSpan && rest[1] < 2.5 * halfSpan;
}

void UploadSkinnedVectors(GLint location, GLsizei count, const GLfloat* value, bool arb)
{
    PFN_Uniform3fv upload = arb && real_glUniform3fvARB ? real_glUniform3fvARB : real_glUniform3fv;
    if (!upload)
        upload = real_glUniform3fvARB;
    if (upload)
        upload(location, count, value);
}

void UploadSkinnedRotations(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value, bool arb)
{
    PFN_UniformMatrix3fv upload = arb && real_glUniformMatrix3fvARB ? real_glUniformMatrix3fvARB : real_glUniformMatrix3fv;
    if (!upload)
        upload = real_glUniformMatrix3fvARB;
    if (upload)
        upload(location, count, transpose, value);
}

// Your rider's shoulders and elbows at rest (arm: left shoulder, elbow, right shoulder, elbow), from its
// bones' rest centres: of the bones off the body's midline, four each side; of a side's four, the two
// highest at rest are the arm - the one nearer the midline turns at the shoulder, the other (the
// forearm) at the elbow. As postfx FindJoints.
bool ArmsAtRest(const SkinnedProgram& skin, int bones, const bool hidden[kMaxBones], GLfloat arm[12])
{
    double halfSpan = 0;
    for (int b = 0; b < bones; ++b)
        halfSpan = std::max(halfSpan, std::fabs(double(skin.centre[b * 3])));
    if (halfSpan < 1e-3)
        return false;
    for (int side = 0; side < 2; ++side) {
        int limb[kMaxBones], count = 0;
        for (int b = 0; b < bones; ++b) {
            const float x = skin.centre[b * 3];
            if (!hidden[b] && (side ? x > 0.05 * halfSpan : x < -0.05 * halfSpan))
                limb[count++] = b;
        }
        if (count != 4)
            return false;
        std::sort(limb, limb + 4, [&](int x, int y) { return skin.centre[x * 3 + 1] > skin.centre[y * 3 + 1]; });
        const bool firstIn = std::fabs(skin.centre[limb[0] * 3]) <= std::fabs(skin.centre[limb[1] * 3]);
        const int shoulder = firstIn ? limb[0] : limb[1], elbow = firstIn ? limb[1] : limb[0];
        for (int i = 0; i < 3; ++i) {
            arm[side * 6 + i] = skin.centre[shoulder * 3 + i];
            arm[side * 6 + 3 + i] = skin.centre[elbow * 3 + i];
        }
    }
    return true;
}

// Arm fade (Config::armFade, kArmFragmentApply): on for a draw of your own rider in first person (the
// game's eye in its head, as Hide torso & head), off for every other draw of the program - a bike, the
// scenery, another rider (left on, their own model's points near where your arms rest would be cut).
struct ArmProgram {
    bool    looked = false;
    GLint   fade = -1, arm = -1;
    float   set = 0.0f;
    GLfloat armSet[12] = {};
};
std::unordered_map<GLuint, ArmProgram> g_armPrograms;

void SetArmFade(const SkinnedProgram& skin, bool complete)
{
    ArmProgram& p = g_armPrograms[g_program];
    if (!p.looked) {
        p.looked = true;
        if (real_glGetUniformLocation) {
            p.fade = real_glGetUniformLocation(g_program, "u_mx_armfade");
            p.arm = p.fade >= 0 ? real_glGetUniformLocation(g_program, "u_mx_arm") : -1;
            if (p.arm < 0)
                p.arm = p.fade >= 0 ? real_glGetUniformLocation(g_program, "u_mx_arm[0]") : -1;
        }
    }
    if (p.fade < 0 || p.arm < 0 || !real_glUniform1f || !real_glUniform3fv)
        return;
    const Config& cfg = GetConfig();
    float want = 0.0f;
    // (Not tied to Shaders: the model shader carries the fade whatever the effects are set to - a
    // first person setting, as Hide torso & head. With Shaders off it did nothing.)
    if (complete && cfg.enabled && cfg.armFade > 0.0) {
        bool hidden[kMaxBones] = {};
        double rest[3] = {}, size = 0;
        GLfloat arm[12];
        if (OwnTorso(skin, skin.bones, hidden, rest, &size) && ArmsAtRest(skin, skin.bones, hidden, arm)) {
            if (std::memcmp(arm, p.armSet, sizeof arm) != 0) {
                real_glUniform3fv(p.arm, 4, arm);
                std::memcpy(p.armSet, arm, sizeof arm);
            }
            want = static_cast<float>(cfg.armFade);
            static bool logged = false;
            if (!logged) {
                logged = true;
                Log("rider: fading your upper arms (shoulders %.2f %.2f %.2f / %.2f %.2f %.2f, elbows %.2f %.2f %.2f / %.2f %.2f %.2f at rest)",
                    arm[0], arm[1], arm[2], arm[6], arm[7], arm[8], arm[3], arm[4], arm[5], arm[9], arm[10], arm[11]);
            }
        }
    }
    if (want != p.set) {
        real_glUniform1f(p.fade, want);
        p.set = want;
    }
}

// ---- The rider watched from a GoPro mount, in the game's first person view ------------------------
// There the game draws only the watched rider's arms and legs: its torso pieces and its helmet are
// left out (as yours in first person), and a camera on the helmet or the chest would look down at
// nothing. So every skinned draw call of any rider is kept (WatchPiece: its vertex array and draw, its
// bones' rest positions, and which others it's drawn with - a whole rider's pieces share one set of
// bones), and each rider's helmet (the rigid draw right after its body, above its torso) with where it
// sits on the torso. The watched rider's pieces left out are drawn with its own bones (matched by rest
// position, as DrawRealBodyAlong), and a helmet learnt from a rider in the same gear on its torso.
// Only then: never while you ride (the first person mod's "Hide torso & head" is untouched).
struct WatchPiece {
    DeferredCaster     caster;
    int                count = 0;
    GLfloat            centre[kMaxBones * 3] = {};
    unsigned long long mates = 0;     // the pieces drawn with it (the same bones), as bits
    GLuint             gear[8] = {}, texture[8] = {};  // its texture on unit 0 for each gear seen (the group's first piece's)
    int                gears = 0;
};
std::vector<WatchPiece> g_watchPieces;
constexpr size_t kMaxWatchPieces = 64;
// A rider's helmet: every rigid draw right after a rider's body at its head (the shell, the visor, the
// goggles...), each with its place on the torso bone (bone -> part) summed over samples.
struct HelmetPart {
    DeferredCaster caster;
    double         sum[16] = {};
    int            samples = 0;
};
struct WatchHelmet {
    GLuint                  gear = 0;
    std::vector<HelmetPart> parts;
    int                     seen = 0;  // (how often learnt from: the fallback's the most seen)
};
constexpr size_t kMaxHelmetParts = 8;
constexpr int    kMinRiderIndices = 5000;  // a rider drawn whole is tens of thousands (the crowd's figures: a few hundred)
std::vector<WatchHelmet> g_watchHelmets;
constexpr size_t kMaxWatchHelmets = 32;
constexpr int    kHelmetSamples = 120;  // averaged over (riders look about: the average looks ahead)
constexpr int    kHelmetLensSamples = 1200;  // the GoPro's own helmet: frames the rider moved in, averaged (then a slow running average)
struct WatchGroup {
    bool               open = false;
    unsigned           frame = 0;
    GLuint             program = 0;
    GLfloat            sig[3] = {};      // its first bone's place: the same for all its pieces
    unsigned long long pieces = 0;
    GLuint             gear = 0;
    bool               watched = false;  // the camera in its head: the rider watched
    bool               helmetLooked = false;  // (its head parts all seen: the draw after them wasn't one)
    int                indices = 0;           // its pieces' indices so far (a rider: thousands)
    double             torso[16] = {};   // its torso bone (rotation, place)
    double             halfSpan = 0;
};
WatchGroup         g_watchGroup;
unsigned           g_watchFrame = 0;
unsigned long long g_watchedLast = 0, g_watchedNow = 0;  // the watched rider's pieces drawn last frame, this frame
unsigned           g_watchFilled = 0;                     // the frame they were last drawn along
bool               g_watchLogged = false;

DeferredCaster MakeCaster(const DrawCall& draw, GLint modelviewLoc, GLint projectionLoc);
void Replay(const DrawCall& draw);
bool StaticBuffers(const DrawCall& draw);

// glBindTexture as the driver has it (ours follows the game's bindings: g_boundTextures).
void BindTextureReal(GLuint texture)
{
    using PFN_BindTexture2 = void(APIENTRY*)(GLenum, GLuint);
    static PFN_BindTexture2 bind = reinterpret_cast<PFN_BindTexture2>(GetRealGLFunction("glBindTexture"));
    if (bind)
        bind(GL_TEXTURE_2D, texture);
}

// Column-major 4 x 4: out = a b; and an affine (rotation + place) matrix's inverse.
void WatchMul(const double a[16], const double b[16], double out[16])
{
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            double sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += a[k * 4 + r] * b[c * 4 + k];
            out[c * 4 + r] = sum;
        }
}
bool WatchInverse(const double m[16], double out[16])
{
    const double det = m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) + m[8] * (m[1] * m[6] - m[5] * m[2]);
    if (std::fabs(det) < 1e-12)
        return false;
    const double inv = 1.0 / det;
    out[0] = (m[5] * m[10] - m[9] * m[6]) * inv;
    out[4] = -(m[4] * m[10] - m[8] * m[6]) * inv;
    out[8] = (m[4] * m[9] - m[8] * m[5]) * inv;
    out[1] = -(m[1] * m[10] - m[9] * m[2]) * inv;
    out[5] = (m[0] * m[10] - m[8] * m[2]) * inv;
    out[9] = -(m[0] * m[9] - m[8] * m[1]) * inv;
    out[2] = (m[1] * m[6] - m[5] * m[2]) * inv;
    out[6] = -(m[0] * m[6] - m[4] * m[2]) * inv;
    out[10] = (m[0] * m[5] - m[4] * m[1]) * inv;
    for (int r = 0; r < 3; ++r)
        out[12 + r] = -(out[r] * m[12] + out[4 + r] * m[13] + out[8 + r] * m[14]);
    out[3] = out[7] = out[11] = 0;
    out[15] = 1;
    return true;
}

// glActiveTexture as the driver has it (loaded here if the game hasn't called it yet).
void ActiveTextureReal(int unit)
{
    if (!real_glActiveTexture)
        real_glActiveTexture = reinterpret_cast<PFN_ActiveTexture>(GetRealGLFunction("glActiveTexture"));
    if (real_glActiveTexture)
        real_glActiveTexture(kTexture0Unit + static_cast<GLenum>(unit));
}

int Bits(unsigned long long v)
{
    int n = 0;
    for (; v; v &= v - 1)
        ++n;
    return n;
}

void CloseWatchGroup()
{
    WatchGroup& g = g_watchGroup;
    if (!g.open)
        return;
    g.open = false;
    for (size_t i = 0; i < g_watchPieces.size(); ++i)
        if (g.pieces & (1ull << i))
            g_watchPieces[i].mates |= g.pieces;
}

// The torso bone (the highest on the body's midline) as a frame: bone -> world. False if none.
bool TorsoFrame(const SkinnedProgram& skin, int bones, double out[16], double* halfSpan)
{
    double span = 0;
    for (int b = 0; b < bones; ++b)
        span = std::max(span, std::fabs(double(skin.centre[b * 3])));
    int torso = -1;
    for (int b = 0; b < bones; ++b)
        if (std::fabs(skin.centre[b * 3]) <= 0.05 * span && (torso < 0 || skin.centre[b * 3 + 1] > skin.centre[torso * 3 + 1]))
            torso = b;
    if (span < 1e-3 || torso < 0)
        return false;
    const GLfloat* r = skin.rotation + torso * 9;
    for (int c = 0; c < 3; ++c)
        for (int k = 0; k < 3; ++k)
            out[c * 4 + k] = skin.transposed ? r[k * 3 + c] : r[c * 3 + k];
    out[3] = out[7] = out[11] = 0;
    for (int k = 0; k < 3; ++k)
        out[12 + k] = skin.position[torso * 3 + k];
    out[15] = 1;
    *halfSpan = span;
    return true;
}

// Re-squares an averaged rotation (columns 0-2 of m): x, then y against it, z from both.
void Orthonormalize(double m[16])
{
    double* x = m;
    double* y = m + 4;
    double* z = m + 8;
    const auto Norm = [](double* v) {
        const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l > 1e-9)
            for (int k = 0; k < 3; ++k)
                v[k] /= l;
    };
    Norm(x);
    const double d = x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
    for (int k = 0; k < 3; ++k)
        y[k] -= d * x[k];
    Norm(y);
    z[0] = x[1] * y[2] - x[2] * y[1];
    z[1] = x[2] * y[0] - x[0] * y[2];
    z[2] = x[0] * y[1] - x[1] * y[0];
}

// The watched rider's left-out pieces and its helmet, drawn right before its first piece this frame.
void NoDirtOnRedraw();  // (with the rider dirt, below)

void DrawWatchedRest(SkinnedProgram& skin, int current)
{
    if (!real_glBindVertexArray || !real_glUniform1i)
        return;
    // (No dirt on what's drawn here: the shader's dirt was left as the game's last draw had it - your own
    // rider's body, its helmet - and the watched rider's helmet came out caked solid, as a body's patch.)
    NoDirtOnRedraw();
    // (The draw calls as the driver has them: loaded by the terrain's and the shadows' code, maybe not yet.)
    if (!real_glDrawElements)
        real_glDrawElements = reinterpret_cast<PFN_DrawElements>(GetRealGLFunction("glDrawElements"));
    if (!real_glDrawArrays)
        real_glDrawArrays = reinterpret_cast<PFN_DrawArrays>(GetRealGLFunction("glDrawArrays"));
    unsigned long long want = 0;
    const unsigned long long drawn = g_watchedLast ? g_watchedLast : (1ull << current);
    for (size_t i = 0; i < g_watchPieces.size(); ++i)
        if (drawn & (1ull << i))
            want |= g_watchPieces[i].mates;
    want &= ~drawn;
    const double same = 1e-3 * 3.2808;
    const GLuint gear = g_watchGroup.gear;
    int pieces = 0;
    GLfloat centre[kMaxBones * 3], position[kMaxBones * 3], rotation[kMaxBones * 9];
    for (size_t i = 0; i < g_watchPieces.size(); ++i) {
        if (!(want & (1ull << i)))
            continue;
        const WatchPiece& piece = g_watchPieces[i];
        if (piece.count <= 0 || piece.count > kMaxBones)
            continue;
        const auto element = g_elementBuffers.find(piece.caster.vao);
        if (piece.caster.program != g_program || (piece.caster.draw.kind != DrawCall::Arrays &&
            (element == g_elementBuffers.end() || element->second != piece.caster.elementBuffer)))
            continue;  // (another shader, or its vertex array was given other indices since)
        bool all = true;
        for (int b = 0; b < piece.count && all; ++b) {
            const GLfloat* c = piece.centre + b * 3;
            bool found = false;
            for (int k = 0; k < skin.bones && !found; ++k) {
                const GLfloat* o = skin.centre + k * 3;
                if (std::fabs(o[0] - c[0]) + std::fabs(o[1] - c[1]) + std::fabs(o[2] - c[2]) > same)
                    continue;
                found = true;
                std::copy(o, o + 3, centre + b * 3);
                std::copy(skin.position + k * 3, skin.position + k * 3 + 3, position + b * 3);
                std::copy(skin.rotation + k * 9, skin.rotation + k * 9 + 9, rotation + b * 9);
            }
            all = found;
        }
        if (!all)
            continue;
        // Its texture in this rider's gear, if it was seen in it; else this piece's (the same gear).
        GLuint texture = g_boundTextures[0];
        for (int k = 0; k < piece.gears; ++k)
            if (piece.gear[k] == gear)
                texture = piece.texture[k];
        if (texture != g_boundTextures[0]) {
            ActiveTextureReal(0);
            BindTextureReal(texture);
        }
        UploadSkinnedVectors(skin.centreLoc, piece.count, centre, skin.positionArb);
        UploadSkinnedVectors(skin.positionLoc, piece.count, position, skin.positionArb);
        UploadSkinnedRotations(skin.rotationLoc, piece.count, skin.transposed, rotation, skin.rotationArb);
        real_glUniform1i(skin.countLoc, piece.count);
        real_glBindVertexArray(piece.caster.vao);
        Replay(piece.caster.draw);
        if (texture != g_boundTextures[0]) {
            BindTextureReal(g_boundTextures[0]);
            ActiveTextureReal(g_activeUnit);
        }
        ++pieces;
    }

    // The helmet: the one learnt in this rider's gear (else the rider's most seen), every part of it, on its torso.
    const WatchHelmet* helmet = nullptr;
    for (const WatchHelmet& h : g_watchHelmets)
        if (h.gear == gear && !h.parts.empty())
            helmet = &h;
    if (!helmet)
        for (const WatchHelmet& h : g_watchHelmets)
            if (!h.parts.empty() && (!helmet || h.seen > helmet->seen))
                helmet = &h;
    int helmetDrawn = 0;
    const PFN_UniformMatrix4fv upload = real_glUniformMatrix4fv ? real_glUniformMatrix4fv : real_glUniformMatrix4fvARB;
    // Where the helmet sits: on the torso (as learnt from riders drawn whole) - or, the GoPro on the game's own
    // first person camera (in the rider's head), held on that camera: the torso turns and leans apart from the
    // head, and the helmet slid about under the lens (the user: "not locking on to the helmet"). The torso's
    // place under the camera averaged (from the first frames watched: the head looks ahead on average), and
    // the helmet put there each frame - still under the lens, as a helmet mount sees its own helmet.
    // (Learnt under the game's own camera, not the lens: that's the same for every mount, so switching mounts
    // keeps it - relearnt each switch, from a paused replay or a moment the head was turned, the helmet sat
    // crooked (the user). Only frames the rider moved in count, and it keeps averaging over a long while.)
    static double   s_torsoInCamera[16] = {};
    static double   s_lastSample[16] = {};
    static int      s_cameraSamples = 0;
    static unsigned s_cameraFrame = 0;
    double torso[16];
    std::copy(g_watchGroup.torso, g_watchGroup.torso + 16, torso);
    double lensFromGame[16];
    if (replay::LensFromGameCamera(lensFromGame)) {
        if (g_frameNumber - s_cameraFrame > 30)  // (another watch: learnt anew)
            s_cameraSamples = 0;
        s_cameraFrame = g_frameNumber;
        double game[16], sample[16];
        for (int k = 0; k < 16; ++k)
            game[k] = skin.rawView[k];
        WatchMul(game, g_watchGroup.torso, sample);  // the torso under the game's camera (in the rider's head)
        double moved = 0.0;
        for (int k = 0; k < 16; ++k)
            moved = std::fmax(moved, std::fabs(sample[k] - s_lastSample[k]));
        if (s_cameraSamples == 0 || moved > 1e-5) {  // (paused: the same frame over and over - not counted)
            std::copy(sample, sample + 16, s_lastSample);
            s_cameraSamples = s_cameraSamples < kHelmetLensSamples ? s_cameraSamples + 1 : kHelmetLensSamples;
            for (int k = 0; k < 16; ++k)
                s_torsoInCamera[k] += (sample[k] - s_torsoInCamera[k]) / s_cameraSamples;
        }
        // The helmet held under the lens as the mount (unsmoothed) sees it: torso = used view^-1 * lens-from-game * average.
        double used[16], usedInverse[16];
        for (int k = 0; k < 16; ++k)
            used[k] = skin.usedView[k];
        if (WatchInverse(used, usedInverse)) {
            double avg[16], inLens[16];
            std::copy(s_torsoInCamera, s_torsoInCamera + 16, avg);
            Orthonormalize(avg);
            avg[3] = avg[7] = avg[11] = 0;
            avg[15] = 1;
            WatchMul(lensFromGame, avg, inLens);
            WatchMul(usedInverse, inLens, torso);
        }
    }
    if (helmet && upload && skin.modelviewLoc >= 0) {
        for (const HelmetPart& part : helmet->parts) {
            if (part.samples < 10)
                continue;
            const auto element = g_elementBuffers.find(part.caster.vao);
            if (part.caster.program != g_program || (part.caster.draw.kind != DrawCall::Arrays &&
                (element == g_elementBuffers.end() || element->second != part.caster.elementBuffer)))
                continue;
            double rel[16], model[16], view[16], modelview[16];
            for (int k = 0; k < 16; ++k)
                rel[k] = part.sum[k] / part.samples;
            Orthonormalize(rel);
            rel[3] = rel[7] = rel[11] = 0;
            rel[15] = 1;
            WatchMul(torso, rel, model);
            for (int k = 0; k < 16; ++k)
                view[k] = skin.usedView[k];
            WatchMul(view, model, modelview);
            GLfloat mv[16];
            for (int k = 0; k < 16; ++k)
                mv[k] = static_cast<GLfloat>(modelview[k]);
            real_glUniform1i(skin.countLoc, 0);
            upload(skin.modelviewLoc, 1, GL_FALSE, mv);
            real_glBindVertexArray(part.caster.vao);
            bool switched = false;
            for (int u = 0; u < kTrackedUnits; ++u)
                if (part.caster.textures[u] != g_boundTextures[u]) {
                    ActiveTextureReal(u);
                    BindTextureReal(part.caster.textures[u]);
                    switched = true;
                }
            Replay(part.caster.draw);
            for (int u = 0; u < kTrackedUnits; ++u)
                if (part.caster.textures[u] != g_boundTextures[u]) {
                    ActiveTextureReal(u);
                    BindTextureReal(g_boundTextures[u]);
                }
            if (switched)
                ActiveTextureReal(g_activeUnit);
            ++helmetDrawn;
        }
        if (helmetDrawn)
            upload(skin.modelviewLoc, 1, GL_FALSE, skin.usedView);
    }
    if (pieces || helmetDrawn) {
        // The game's own again: its vertex array, its bones and their count for this draw.
        real_glBindVertexArray(g_vao);
        UploadSkinnedVectors(skin.centreLoc, skin.centres, skin.centre, skin.positionArb);
        UploadSkinnedVectors(skin.positionLoc, skin.positions, skin.position, skin.positionArb);
        UploadSkinnedRotations(skin.rotationLoc, skin.rotations, skin.transposed, skin.rotation, skin.rotationArb);
        real_glUniform1i(skin.countLoc, skin.bones);
    }
    if (!g_watchLogged) {
        g_watchLogged = true;
        Log("replay: the watched rider in the game's first person view: %d piece(s) of its body drawn in (it drew %d), %d helmet "
            "part(s)%s (%zu pieces and %zu riders' helmets learnt from riders drawn whole)",
            pieces, Bits(drawn), helmetDrawn, helmet && helmet->gear == gear ? " in its own gear" : helmet ? " of another rider's" : "",
            g_watchPieces.size(), g_watchHelmets.size());
    }
    DumpCall("^ WATCHED RIDER  %d left-out piece(s) drawn in, %d helmet part(s)", pieces, helmetDrawn);
}

// Every draw of a skinned program while a GoPro mount may film the game's first person view: a rider's
// piece (complete: its bones) kept and grouped, or the rigid draw after a rider (its helmet) learnt.
void WatchNoteDraw(SkinnedProgram& skin, bool complete, const DrawCall& draw)
{
    if (g_watchFrame != g_frameNumber) {
        CloseWatchGroup();
        g_watchFrame = g_frameNumber;
        g_watchedLast = g_watchedNow;
        g_watchedNow = 0;
    }
    WatchGroup& g = g_watchGroup;
    const int bones = skin.bones;
    if (complete) {
        const GLfloat* sig = skin.position;
        if (!g.open || g.program != g_program || sig[0] != g.sig[0] || sig[1] != g.sig[1] || sig[2] != g.sig[2]) {
            CloseWatchGroup();
            g = WatchGroup{};
            g.open = true;
            g.frame = g_frameNumber;
            g.program = g_program;
            std::copy(sig, sig + 3, g.sig);
            g.gear = g_boundTextures[0];
            bool hidden[kMaxBones];
            double rest[3], size = 0;
            g.watched = OwnTorso(skin, bones, hidden, rest, &size);
            if (!TorsoFrame(skin, bones, g.torso, &g.halfSpan))
                g.open = false;
        }
        if (!g.open)
            return;
        // The piece, kept (once).
        int index = -1;
        const auto element = g_elementBuffers.find(g_vao);
        const GLuint elements = element != g_elementBuffers.end() ? element->second : 0;
        for (size_t i = 0; i < g_watchPieces.size() && index < 0; ++i) {
            const DeferredCaster& c = g_watchPieces[i].caster;
            if (c.program == g_program && c.vao == g_vao && c.elementBuffer == elements && c.draw.kind == draw.kind &&
                c.draw.mode == draw.mode && c.draw.count == draw.count && c.draw.type == draw.type &&
                c.draw.indices == draw.indices && c.draw.first == draw.first)
                index = static_cast<int>(i);
        }
        if (index < 0 && g_watchPieces.size() < kMaxWatchPieces && StaticBuffers(draw)) {
            g_watchPieces.emplace_back();
            WatchPiece& piece = g_watchPieces.back();
            piece.caster = MakeCaster(draw, skin.modelviewLoc, -1);
            piece.count = bones;
            std::copy(skin.centre, skin.centre + bones * 3, piece.centre);
            index = static_cast<int>(g_watchPieces.size()) - 1;
        }
        if (index < 0)
            return;
        WatchPiece& piece = g_watchPieces[static_cast<size_t>(index)];
        if (!g.watched) {  // (its texture in this gear: from riders drawn whole)
            int k = 0;
            while (k < piece.gears && piece.gear[k] != g.gear)
                ++k;
            if (k == piece.gears && piece.gears < 8)
                ++piece.gears;
            if (k < 8) {
                piece.gear[k] = g.gear;
                piece.texture[k] = g_boundTextures[0];
            }
        }
        g.pieces |= 1ull << index;
        g.indices += draw.count;
        if (g.watched && replay::FilmingWatchedRider()) {
            if (g_watchFilled != g_frameNumber) {
                g_watchFilled = g_frameNumber;
                DrawWatchedRest(skin, index);
            }
            g_watchedNow |= 1ull << index;
        }
        return;
    }
    // Rigid draws right after a rider's body, at its head: its helmet's parts (the first that isn't one ends them).
    // Only a rider's: drawn whole, thousands of indices (not a crowd's figure of a few hundred).
    static const bool testRiders = GetEnvironmentVariableA("MXCAM_TEST_WATCHING", nullptr, 0) > 0;  // (tests: riders of a few triangles)
    if (bones != 0 || !skin.haveView || !g.open || g.helmetLooked || g.program != g_program || g.watched || !g_haveLobbyView ||
        (g.indices < kMinRiderIndices && !testRiders))
        return;
    double raw[16], inverseView[16], model[16];
    for (int k = 0; k < 16; ++k)
        raw[k] = skin.rawView[k];
    if (!WatchInverse(g_lobbyView, inverseView))
        return;
    WatchMul(inverseView, raw, model);
    // Above the torso bone (bike parts sit below it) and near it, turned as it is (side to side).
    const double* t = g.torso;
    const double d[3] = { model[12] - t[12], model[13] - t[13], model[14] - t[14] };
    const double up = d[0] * t[4] + d[1] * t[5] + d[2] * t[6];
    const double away = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    const double align = model[0] * t[0] + model[1] * t[1] + model[2] * t[2];
    if (up < 0.5 * g.halfSpan || away > 2.5 * g.halfSpan || align < 0.4) {
        g.helmetLooked = true;
        return;
    }
    WatchHelmet* helmet = nullptr;
    for (WatchHelmet& h : g_watchHelmets)
        if (h.gear == g.gear)
            helmet = &h;
    if (!helmet) {
        if (g_watchHelmets.size() >= kMaxWatchHelmets)
            return;
        g_watchHelmets.emplace_back();
        helmet = &g_watchHelmets.back();
        helmet->gear = g.gear;
    }
    const auto element = g_elementBuffers.find(g_vao);
    const GLuint elements = element != g_elementBuffers.end() ? element->second : 0;
    HelmetPart* part = nullptr;
    for (HelmetPart& p : helmet->parts)
        if (p.caster.vao == g_vao && p.caster.elementBuffer == elements && p.caster.draw.count == draw.count &&
            p.caster.draw.indices == draw.indices && p.caster.draw.first == draw.first)
            part = &p;
    if (!part) {
        if (helmet->parts.size() >= kMaxHelmetParts || !StaticBuffers(draw))
            return;
        helmet->parts.emplace_back();
        part = &helmet->parts.back();
        part->caster = MakeCaster(draw, skin.modelviewLoc, -1);
        Log("replay: learnt a part of a rider's helmet (%d indices, %.2f half-spans above its torso bone; %zu part(s) of that rider's) "
            "for the watched rider's view", draw.count, up / g.halfSpan, helmet->parts.size());
    }
    ++helmet->seen;
    if (part->samples >= kHelmetSamples)
        return;
    double inverseTorso[16], rel[16];
    if (!WatchInverse(g.torso, inverseTorso))
        return;
    WatchMul(inverseTorso, model, rel);
    for (int k = 0; k < 16; ++k)
        part->sum[k] += rel[k];
    ++part->samples;
}

// ---- Racing flags (Config::racingFlags) ----------------------------------------------------------------
// The tracks' 3D flaggers (frills.js: statues posed by the track's script) hold flags: a small mesh of 2
// bones, one texture per colour (flaggreen, flagwhite, flagchecker, the yellow flaggers' own). The finisher's
// are always drawn: which one is shown is its pose - waving, idle, crossed, or on the ground. So: each such
// draw's texture sorted by its colours (read back once), and the flag's cloth (its two bones apart) seen
// sweeping about over the last second - the wave - or not. Per draw: a lookup and a few numbers.
enum FlagColour { kFlagNotYet = -1, kFlagOther = 0, kFlagIsYellow, kFlagIsWhite, kFlagIsCheckered, kFlagIsGreen };
std::unordered_map<GLuint, int> g_flagColours;  // texture -> FlagColour
struct WavedFlag {
    GLuint   texture = 0;
    float    at[3] = {};      // where it's drawn (its model's origin, the world): which flag it is
    float    rest = 1;        // its two bones apart at rest
    float    samples[48][3] = {};
    double   times[48] = {};
    int      count = 0, next = 0;
    double   lastSeen = -1, wavedAt = -1e9;
    bool     waving = false, logged = false;
};
std::vector<WavedFlag> g_wavedFlags;
int ClassifyFlagTexture(GLuint texture);
double FlagClock()
{
    static LARGE_INTEGER frequency{};
    if (!frequency.QuadPart)
        QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) / static_cast<double>(frequency.QuadPart);
}

void NoteFlagDraw(const SkinnedProgram& skin, const DrawCall& draw)
{
    if (skin.bones != 2 || draw.count > 2000 || skin.positions < 2 || skin.centres < 2 || !g_haveLobbyView)
        return;
    const GLuint texture = g_boundTextures[0];
    auto known = g_flagColours.find(texture);
    if (known == g_flagColours.end())
        known = g_flagColours.emplace(texture, ClassifyFlagTexture(texture)).first;
    const int colour = known->second;
    if (colour != kFlagIsYellow && colour != kFlagIsWhite && colour != kFlagIsCheckered)
        return;
    // Where it's drawn: its model's origin in the world (its bones are its model's own).
    double inverse[16], raw[16], model[16];
    for (int k = 0; k < 16; ++k)
        raw[k] = skin.rawView[k];
    if (!WatchInverse(g_lobbyView, inverse))
        return;
    WatchMul(inverse, raw, model);
    const float at[3] = { static_cast<float>(model[12]), static_cast<float>(model[13]), static_cast<float>(model[14]) };
    WavedFlag* flag = nullptr;
    for (WavedFlag& f : g_wavedFlags)
        if (f.texture == texture && std::fabs(f.at[0] - at[0]) + std::fabs(f.at[1] - at[1]) + std::fabs(f.at[2] - at[2]) < 3.0f)
            flag = &f;
    const double now = FlagClock();
    if (!flag) {
        if (g_wavedFlags.size() >= 32) {
            // (The one seen longest ago makes way.)
            size_t oldest = 0;
            for (size_t i = 1; i < g_wavedFlags.size(); ++i)
                if (g_wavedFlags[i].lastSeen < g_wavedFlags[oldest].lastSeen)
                    oldest = i;
            g_wavedFlags.erase(g_wavedFlags.begin() + static_cast<long>(oldest));
        }
        g_wavedFlags.emplace_back();
        flag = &g_wavedFlags.back();
        flag->texture = texture;
        std::copy(at, at + 3, flag->at);
        const float* c = skin.centre;
        flag->rest = std::fmax(0.1f, std::sqrt((c[0] - c[3]) * (c[0] - c[3]) + (c[1] - c[4]) * (c[1] - c[4]) + (c[2] - c[5]) * (c[2] - c[5])));
    }
    if (now - flag->lastSeen < 0.004)
        return;  // (drawn twice this frame: the shadow's, a second pass)
    flag->lastSeen = now;
    // Its cloth: the one bone from the other, kept for a second.
    const float* b = skin.position;
    const float v[3] = { b[0] - b[3], b[1] - b[4], b[2] - b[5] };
    std::copy(v, v + 3, flag->samples[flag->next]);
    flag->times[flag->next] = now;
    flag->next = (flag->next + 1) % 48;
    flag->count = std::min(flag->count + 1, 48);
    float spread = 0;
    for (int i = 0; i < flag->count; ++i) {
        if (now - flag->times[i] > 1.0)
            continue;
        const float dx = flag->samples[i][0] - v[0], dy = flag->samples[i][1] - v[1], dz = flag->samples[i][2] - v[2];
        spread = std::fmax(spread, std::sqrt(dx * dx + dy * dy + dz * dz));
    }
    // Waved: swept about by most of its length within the second (on the ground, crossed: still; idle sways -
    // up to ~0.7 of its length in the user's log, read as waved again and again: the wave went past 1.2).
    const bool waving = spread > 0.9f * flag->rest;
    if (waving)
        flag->wavedAt = now;
    if (waving != flag->waving || !flag->logged) {
        static int logs = 0;
        if (logs < 40) {
            ++logs;
            static const char* const kNames[] = { "other", "yellow", "white", "checkered", "green" };
            Log("racing flags: the %s flag at %.0f %.0f %.0f %s (swept %.2f of its length in the last second)", kNames[colour],
                at[0], at[1], at[2], waving ? "waving" : "not waving", spread / flag->rest);
        }
        flag->logged = true;
    }
    flag->waving = waving;
}

void SetJerseyFlow(const SkinnedProgram& skin, bool complete, const DrawCall& draw);
bool TrickRider(SkinnedProgram& skin);             // (tricks: below, after the rider dirt's)
void TrickHelmet(const SkinnedProgram& skin, const DrawCall& draw);
void TrickFrame(const Config& cfg);                // (once a frame, at its end)
void TrickDrawDone();
void SetFingers(const SkinnedProgram& skin, const DrawCall& draw);  // (the tear-off's: after TrickRider posed the piece)
bool g_fingersOn = false;                          // the draw about to be made has them: off again after it (DrawDone)
double TrickAmount();                              // (for the trace)
double TrickAirLeft();
double TrickHeight();
double TearSeconds();
double GoggleDirt();
// The draw about to be made: 0 as the game has it, 1 your rider's with the trick's bones (hiddenPosition and
// hiddenRotation hold them), 2 your helmet, moved with the trick (g_trickHelmet), 3 your rider's as 1 with the torso
// and head hidden as well (first person: the whole pose, for its shadow, is in g_trickCast). Until DrawDone.
int  g_trickDraw = 0;
bool g_drawBothSides = false;  // the draw about to be made: the untucked jersey's piece (SetJerseyFlow), drawn both sides
bool g_cullFace = false;       // GL_CULL_FACE, as the game set it
bool g_cullRestore = false;    // culling turned off for this draw alone: back on after it (DrawDone)
bool g_untuckUnitRestore = false;  // the untucked jersey's table bound for this draw alone: the game's put back after it

// Right before each draw: for your own rider, swap in the hidden torso; otherwise make sure the
// program holds the game's own bones again.
void PrepareSkinnedDraw(const DrawCall& draw)
{
    SkinnedProgram* skin = FindSkinned(g_program);
    if (!skin || skin->centreLoc < 0 || skin->positionLoc < 0 || skin->rotationLoc < 0)
        return;
    const int bones = skin->bones;
    bool complete = bones > 0 && bones <= kMaxBones && skin->centres >= bones &&
                    skin->positions >= bones && skin->rotations >= bones && skin->haveView;
    // (Now and then the game sends a bone that isn't a number, for a frame: nothing's learnt from that draw.)
    if (complete) {
        float sum = 0;  // (one that isn't makes all of it not one)
        for (int i = 0; i < bones * 3; ++i)
            sum += skin->position[i] * 0.0f;
        for (int i = 0; i < bones * 9; ++i)
            sum += skin->rotation[i] * 0.0f;
        for (int i = 0; i < 16; ++i)
            sum += static_cast<float>(skin->rawView[i]) * 0.0f;
        if (!(sum == 0.0f)) {
            complete = false;
            postfx::NoteBadBones();
            static int told = 0;
            if (told < 10) {
                ++told;
                Log("riders: the game sent bones that aren't numbers (program %u, %d bones, the first at %.1f %.1f %.1f): that draw left alone",
                    g_program, bones, skin->position[0], skin->position[1], skin->position[2]);
            }
        }
    }
    SetArmFade(*skin, complete);
    SetJerseyFlow(*skin, complete, draw);
    if (bones == 0 && skin->haveView) {  // a rigid draw: one bone at its origin (the headlight, tire marks)
        static const GLfloat zero[3] = { 0, 0, 0 }, identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
        postfx::NoteSkeleton(g_program, zero, zero, identity, false, 1, skin->rawView);
    }
    if (bones == 0 && skin->haveView && (GetConfig().AirTricks() || GetConfig().tearOff))
        TrickHelmet(*skin, draw);
    if (complete && bones == 2 && GetConfig().racingFlags)  // (a flagger's flag?)
        NoteFlagDraw(*skin, draw);
    // (A GoPro mount watching the game's first person view: the watched rider's left-out pieces.)
    if (replay::Collecting())
        WatchNoteDraw(*skin, complete, draw);
    if (!complete && !skin->positionEdited && !skin->rotationEdited)
        return;
    if (complete && replay::Collecting())  // the helmet camera rides on the skeleton
        replay::ObserveSkeleton(skin->centre, skin->position, skin->rotation, skin->transposed, bones);
    if (complete)  // your rider (the headlight) and your bike's wheels (tire marks, tire dirt)
        postfx::NoteSkeleton(g_program, skin->centre, skin->position, skin->rotation, skin->transposed, bones,
                             skin->rawView, g_boundTextures[0]);

    const Config& cfg = GetConfig();
    if (complete && (cfg.AirTricks() || cfg.tearOff) && TrickRider(*skin)) {
        SetFingers(*skin, draw);
        return;
    }  // (your rider, in the middle of a trick: drawn with the trick's bones)
    bool hidden[kMaxBones] = {};
    double rest[3] = {}, size = 0;
    const bool own = complete && OwnTorso(*skin, bones, hidden, rest, &size);
    const bool hide = own && cfg.enabled && cfg.hideOwnBody;
    if (complete && IsDumping())
        DumpCall("^ RIDER prog=%u bones=%d: eye in the torso's rest frame %+.2f %+.2f %+.2f (half-span %.2f): %s",
                 g_program, bones, rest[0], rest[1], rest[2], size,
                 own ? (hide ? "yours, torso and head hidden" : "yours") : "someone else's / another view");

    if (hide) {
        double eye[3];
        EyeOf(skin->usedView, eye);  // the eye the frame is actually drawn from
        GLfloat position[kMaxBones * 3], rotation[kMaxBones * 9];
        std::copy(skin->position, skin->position + skin->positions * 3, position);
        std::copy(skin->rotation, skin->rotation + skin->rotations * 9, rotation);
        for (int b = 0; b < bones; ++b) {
            if (!hidden[b])
                continue;
            for (int i = 0; i < 3; ++i)
                position[b * 3 + i] = static_cast<GLfloat>(eye[i]);
            for (int i = 0; i < 9; ++i)
                rotation[b * 9 + i] *= kHiddenBoneScale;
        }
        UploadSkinnedVectors(skin->positionLoc, skin->positions, position, skin->positionArb);
        UploadSkinnedRotations(skin->rotationLoc, skin->rotations, skin->transposed, rotation, skin->rotationArb);
        std::copy(position, position + skin->positions * 3, skin->hiddenPosition);
        std::copy(rotation, rotation + skin->rotations * 9, skin->hiddenRotation);
        skin->positionEdited = skin->rotationEdited = true;
        if (!g_hidingLogged) {
            g_hidingLogged = true;
            int count = 0;
            for (int b = 0; b < bones; ++b)
                count += hidden[b] ? 1 : 0;
            Log("rider: hiding your torso and head (%d of %d bones; the eye sits %+.2f %+.2f %+.2f from the torso bone)",
                count, bones, rest[0], rest[1], rest[2]);
        }
        return;
    }
    if (skin->positionEdited)
        UploadSkinnedVectors(skin->positionLoc, skin->positions, skin->position, skin->positionArb);
    if (skin->rotationEdited)
        UploadSkinnedRotations(skin->rotationLoc, skin->rotations, skin->transposed, skin->rotation, skin->rotationArb);
    skin->positionEdited = skin->rotationEdited = false;
}

// ---- Wrappers ----------------------------------------------------------------------------
void APIENTRY Wrap_glUseProgram(GLuint program)
{
    NoteUseProgram(program);
    NoteUniformProgram(program);
    DumpCall("glUseProgram(%u)", program);
    real_glUseProgram(program);
}

void APIENTRY Wrap_glUseProgramObjectARB(GLuint program)
{
    NoteUseProgram(program);
    NoteUniformProgram(program);
    DumpCall("glUseProgramObjectARB(%u)", program);
    real_glUseProgramObjectARB(program);
}

GLint APIENTRY Wrap_glGetUniformLocation(GLuint program, const GLchar* name)
{
    const GLint location = real_glGetUniformLocation(program, name);
    NoteUniformLocation(program, name, location);
    return location;
}

GLint APIENTRY Wrap_glGetUniformLocationARB(GLuint program, const GLchar* name)
{
    const GLint location = real_glGetUniformLocationARB(program, name);
    NoteUniformLocation(program, name, location);
    return location;
}

// Keep bike in view, widening the view (camera::ViewZoom): every perspective the game sends - the camera's, the
// sky's - zoomed out by its x and y scale (its depth left alone), before anything notes it, so the effects, the
// shadows and everything the mod places on screen go by the view as drawn. The game's own field of view noted
// first (Keep bike in view measures against it). value itself when nothing changes.
// But the HUD and the menus: the game draws them with the sky's program and the very same perspective, sent
// again after a small scaled u_modelview at a depth of -1 - widened, the whole menu shrank toward the middle.
// So per program: the projection as the game sent it, the zoom in the driver now, and whether its last
// u_modelview was a HUD one (KeepProjectionFitting). noteIt false: the HUD's copy, kept from the effects' notes.
struct WidenedProjection {
    GLint location = -1;
    GLboolean transpose = GL_FALSE;
    GLfloat original[16] = {};
    double sent = 1.0;  // the zoom the driver has
    bool hud = false;   // its last u_modelview was the HUD's
};
std::unordered_map<GLuint, WidenedProjection> g_widenedProjection;  // render thread only; empty until widened

void ZoomProjection(const GLfloat* value, double zoom, GLfloat* out)
{
    std::copy(value, value + 16, out);
    out[0] = static_cast<GLfloat>(value[0] * zoom);  // (the diagonal: the same place transposed or not)
    out[5] = static_cast<GLfloat>(value[5] * zoom);
}

const GLfloat* WidenProjection(GLuint program, GLint location, GLsizei count, GLboolean transpose,
                               const GLfloat* value, GLfloat* widened, bool& noteIt)
{
    noteIt = true;
    if (!value || count != 1)
        return value;
    GLfloat columns[16];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            columns[c * 4 + r] = transpose ? value[r * 4 + c] : value[c * 4 + r];
    if (!IsPerspectiveMatrix(columns))
        return value;
    double zoom = camera::ViewZoom();
    if (zoom >= 0.9999 && g_widenedProjection.empty())
        return value;
    WidenedProjection& w = g_widenedProjection[program];
    w.location = location;
    w.transpose = transpose;
    std::copy(value, value + 16, w.original);
    if (w.hud) {
        noteIt = false;  // (the same matrix as the world's: nothing new for the effects)
        zoom = 1.0;
    } else {
        postfx::NoteGameFieldOfView(std::fabs(value[5]), std::fabs(value[0]));
    }
    w.sent = zoom >= 0.9999 ? 1.0 : zoom;
    if (w.sent == 1.0)
        return value;
    ZoomProjection(value, zoom, widened);
    return widened;
}

// After each u_modelview upload while widening: whether it is the HUD's (scaled or flat, at a depth of -1), and
// the program's projection sent again when it should change - unwidened for the HUD, widened back for the world.
void KeepProjectionFitting(GLuint program, GLint location, GLboolean transpose, const GLfloat* value)
{
    if (g_widenedProjection.empty() || !value || location < 0)
        return;
    const auto found = g_widenedProjection.find(program);
    if (found == g_widenedProjection.end() || found->second.location == location)
        return;
    AcquireSRWLockShared(&g_lock);
    const bool isModelview = g_modelviewUniforms.count(UniformKey(program, location)) != 0;
    ReleaseSRWLockShared(&g_lock);
    if (!isModelview)
        return;
    GLfloat m[16];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            m[c * 4 + r] = transpose ? value[r * 4 + c] : value[c * 4 + r];
    WidenedProjection& w = found->second;
    w.hud = IsIdentity(m) || (!IsRigid(m) && std::fabs(m[14] + 1.0f) < 1e-3f);
    double wanted = w.hud ? 1.0 : camera::ViewZoom();
    if (wanted >= 0.9999)
        wanted = 1.0;
    const PFN_UniformMatrix4fv upload = real_glUniformMatrix4fv ? real_glUniformMatrix4fv : real_glUniformMatrix4fvARB;
    if (std::fabs(wanted - w.sent) < 1e-5 || program != g_program || w.location < 0 || !upload)
        return;
    GLfloat sent[16];
    ZoomProjection(w.original, wanted, sent);
    upload(w.location, 1, w.transpose, sent);
    w.sent = wanted;
}

void APIENTRY Wrap_glUniformMatrix4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value)
{
    DumpUniform("glUniformMatrix4fv", g_program, location, count, transpose, value, 16);
    GLfloat widened[16];
    bool noteIt = true;
    value = WidenProjection(g_program, location, count, transpose, value, widened, noteIt);
    GLfloat scratch[16];
    const GLfloat* uploaded = CorrectModelview(g_program, location, count, transpose, value, scratch);
    uploaded = NoteSkinnedView(g_program, location, count, transpose, value, uploaded, scratch);
    if (noteIt)
        NoteSceneMatrix(g_program, location, count, transpose, value, uploaded);
    real_glUniformMatrix4fv(location, count, transpose, uploaded);
    if (count == 1)
        KeepProjectionFitting(g_program, location, transpose, value);
}

void APIENTRY Wrap_glUniformMatrix4fvARB(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value)
{
    DumpUniform("glUniformMatrix4fvARB", g_program, location, count, transpose, value, 16);
    GLfloat widened[16];
    bool noteIt = true;
    value = WidenProjection(g_program, location, count, transpose, value, widened, noteIt);
    GLfloat scratch[16];
    const GLfloat* uploaded = CorrectModelview(g_program, location, count, transpose, value, scratch);
    uploaded = NoteSkinnedView(g_program, location, count, transpose, value, uploaded, scratch);
    if (noteIt)
        NoteSceneMatrix(g_program, location, count, transpose, value, uploaded);
    real_glUniformMatrix4fvARB(location, count, transpose, uploaded);
    if (count == 1)
        KeepProjectionFitting(g_program, location, transpose, value);
}

void APIENTRY Wrap_glProgramUniformMatrix4fv(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat* value)
{
    DumpUniform("glProgramUniformMatrix4fv", program, location, count, transpose, value, 16);
    GLfloat widened[16];
    bool noteIt = true;
    value = WidenProjection(program, location, count, transpose, value, widened, noteIt);
    GLfloat scratch[16];
    const GLfloat* uploaded = CorrectModelview(program, location, count, transpose, value, scratch);
    uploaded = NoteSkinnedView(program, location, count, transpose, value, uploaded, scratch);
    if (noteIt)
        NoteSceneMatrix(program, location, count, transpose, value, uploaded);
    real_glProgramUniformMatrix4fv(program, location, count, transpose, uploaded);
    if (count == 1)
        KeepProjectionFitting(program, location, transpose, value);
}

// Light directions (and positions) arrive in the game's eye space; returns them turned into
// ours, in scratch, or value itself if this isn't a light uniform. Directions (vec3, or vec4 with
// w = 0) get the rotation only; a vec4 position with w != 0 gets the full correction.
constexpr GLsizei kMaxLights = 16;
// The time of day (postfx.h) can turn the sun first: the game's value is replaced, in the game's
// eye space, before the correction.
const GLfloat* CorrectLight(GLint location, GLsizei count, const GLfloat* value, int components, GLfloat* scratch)
{
    if (!value || count <= 0 || count > kMaxLights)
        return value;
    AcquireSRWLockShared(&g_lock);
    const bool isLight = g_lightUniforms.count(UniformKey(g_program, location)) != 0;
    ReleaseSRWLockShared(&g_lock);
    if (!isLight)
        return value;

    postfx::NoteGameLight(value, components);
    GLfloat timed[kMaxLights * 4];
    if (postfx::OverrideLight(value, count, components, timed))
        value = timed;
    if (!Correcting(GetConfig()) || !g_camera.haveCorrection) {
        if (value != timed)
            return value;
        std::copy(timed, timed + count * components, scratch);
        return scratch;
    }

    for (GLsizei i = 0; i < count; ++i) {
        const GLfloat* v = value + i * components;
        GLfloat* out = scratch + i * components;
        const double w = components == 4 ? v[3] : 0.0;
        const double* m = w != 0 ? g_camera.correction : g_camera.rotationOnly;
        for (int r = 0; r < 3; ++r)
            out[r] = static_cast<GLfloat>(m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * w);
        if (components == 4)
            out[3] = v[3];
    }
    return scratch;
}

// The environment-map matrix turns eye-space reflection vectors into world space: it is the
// transpose of the view rotation. It's uploaded before the sky, so it can also supply this
// frame's camera rotation. Ours: (C R)^T = R^T C^T = u_envmat * C^T.
const GLfloat* CorrectEnvMatrix(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value, GLfloat* scratch)
{
    if (!value || count != 1 || transpose)
        return value;
    AcquireSRWLockShared(&g_lock);
    const bool isEnv = g_envUniforms.count(UniformKey(g_program, location)) != 0;
    ReleaseSRWLockShared(&g_lock);
    if (!isEnv)
        return value;

    double view[16] = {};  // R = u_envmat^T as a rotation-only view: R(r, c) = value[r * 3 + c]
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r)
            view[c * 4 + r] = value[r * 3 + c];
    view[15] = 1;
    // (The game's camera this frame, as it turns - sent before its sun, which the time of day turns from
    // the game's eye space: see postfx::OverrideLight. With the first person mod on or off.)
    postfx::NoteFrameRotation(view);
    if (!Correcting(GetConfig()))
        return value;
    ConsiderSkyRotation(view);
    if (!g_camera.haveCorrection)
        return value;
    const double* m = g_camera.capturedThisFrame ? g_camera.correction : g_camera.rotationOnly;
    for (int c = 0; c < 3; ++c) {
        for (int r = 0; r < 3; ++r) {
            double sum = 0;  // (E C^T)(r, c) = sum_k E(r, k) C(c, k)
            for (int k = 0; k < 3; ++k)
                sum += value[k * 3 + r] * m[k * 4 + c];
            scratch[c * 3 + r] = static_cast<GLfloat>(sum);
        }
    }
    return scratch;
}

// Some engines upload matrices as arrays of vec4.
// The ground's ambient light (Config::groundBrightness): the terrain program's u_ambient, as RaiseGroundAmbient
// has it.
struct GroundAmbient {
    GLuint   program = 0;
    GLint    location = -1, diffuse = -1, light = -1;
    bool     fresh = false;   // the game gave its own since
    bool     raised = false;  // ours is in the program
    unsigned frame = 0;
    double   brightness = 1.0;
    bool     told = false;
};
GroundAmbient g_groundAmbient;

void APIENTRY Wrap_glUniform4fv(GLint location, GLsizei count, const GLfloat* value)
{
    DumpUniform("glUniform4fv", g_program, location, count, 0, value, 4);
    GLfloat scratch[kMaxLights * 4];
    const GLfloat* up = CorrectLight(location, count, value, 4, scratch);
    NoteUniformValue(location, count, 5, up, 0);
    real_glUniform4fv(location, count, up);
    if (location == g_groundAmbient.location && g_program == g_groundAmbient.program)
        g_groundAmbient.fresh = true;  // (the game's own again: see RaiseGroundAmbient)
}

void APIENTRY Wrap_glUniform4fvARB(GLint location, GLsizei count, const GLfloat* value)
{
    DumpUniform("glUniform4fvARB", g_program, location, count, 0, value, 4);
    GLfloat scratch[kMaxLights * 4];
    real_glUniform4fvARB(location, count, CorrectLight(location, count, value, 4, scratch));
}

// Bone positions: for the headlight (your own rider, in any camera) and the chase camera in
// replays (only looked at during one).
void ObserveBones(GLint location, GLsizei count, const GLfloat* value)
{
    if (!value)
        return;
    AcquireSRWLockShared(&g_lock);
    const bool isBones = g_boneUniforms.count(UniformKey(g_program, location)) != 0;
    ReleaseSRWLockShared(&g_lock);
    if (isBones && replay::Current() != replay::Mode::Off)
        replay::ObserveBones(value, count);
}

void APIENTRY Wrap_glUniform3fv(GLint location, GLsizei count, const GLfloat* value)
{
    DumpUniform("glUniform3fv", g_program, location, count, 0, value, 3);
    ObserveBones(location, count, value);
    NoteSkinnedVectors(location, count, value, false);
    GLfloat scratch[kMaxLights * 3];
    const GLfloat* up = CorrectLight(location, count, value, 3, scratch);
    NoteUniformValue(location, count, 4, up, 0);
    real_glUniform3fv(location, count, up);
    if (location == g_groundAmbient.diffuse && g_program == g_groundAmbient.program)
        g_groundAmbient.fresh = true;  // (the game's own again: see RaiseGroundAmbient)
}

void APIENTRY Wrap_glUniform3fvARB(GLint location, GLsizei count, const GLfloat* value)
{
    DumpUniform("glUniform3fvARB", g_program, location, count, 0, value, 3);
    ObserveBones(location, count, value);
    NoteSkinnedVectors(location, count, value, true);
    GLfloat scratch[kMaxLights * 3];
    real_glUniform3fvARB(location, count, CorrectLight(location, count, value, 3, scratch));
}

void APIENTRY Wrap_glUniformMatrix3fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value)
{
    DumpUniform("glUniformMatrix3fv", g_program, location, count, transpose, value, 9);
    NoteSkinnedRotations(location, count, transpose, value, false);
    GLfloat scratch[9];
    real_glUniformMatrix3fv(location, count, transpose, CorrectEnvMatrix(location, count, transpose, value, scratch));
}

void APIENTRY Wrap_glUniformMatrix3fvARB(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value)
{
    DumpUniform("glUniformMatrix3fvARB", g_program, location, count, transpose, value, 9);
    NoteSkinnedRotations(location, count, transpose, value, true);
    GLfloat scratch[9];
    real_glUniformMatrix3fvARB(location, count, transpose, CorrectEnvMatrix(location, count, transpose, value, scratch));
}

// ---- Terrain patches (see terrain.h) -----------------------------------------------------

// The terrain program's patch uniforms (and the heightmap's, uploaded when a track loads).
void NoteTerrainUniform(GLint location, GLsizei count, const GLfloat* value, int components)
{
    const TerrainUniforms& u = g_terrain.uniforms;
    if (!value || count != 1 || location < 0)
        return;
    if (location == u.spacing || location == u.heightsDim) {
        float (&last)[2] = g_heightmapUpload[location == u.spacing ? 0 : 1];
        const float second = components > 1 ? value[1] : 0.0f;
        if (last[0] != value[0] || last[1] != second) {
            last[0] = value[0];
            last[1] = second;
            terrain::ResetMap();
            postfx::MarksNewTrack();  // the ground of the marks is another track's as well
            laptimer::NewTrack();     // (and the laps timed: the old track's)
            tilled::NewTrack();       // (and the tilled rows learnt on it)
            stadiumlights::NewTrack(); // (and its lamps)
            HillTiltNewTrack();        // (and the hill tilt's heightmap)
            laptimer::SetTerrain(g_heightmapUpload[0][0]);  // (its spacing: which tracks it can be)
            g_variants.clear();
            g_loggedBigCasters = 0;  // (another track: log what's left out of it too)
            g_stadiumTrack = false;
            Log("terrain: %s = %g %g (a new heightmap)", location == u.spacing ? kSpacingUniform : kHeightsDimUniform,
                value[0], second);
            // The patches are whole numbers of samples; samples apart / 1 over samples across: the
            // map's width.
            terrain::SetGridUnit(g_heightmapUpload[0][0]);
            if (g_heightmapUpload[0][0] > 0 && g_heightmapUpload[1][0] > 0)
                terrain::SetMapSize(g_heightmapUpload[0][0] / g_heightmapUpload[1][0]);
            if (g_heightmapUpload[0][0] > 0 && g_heightmapUpload[1][0] > 0) {
                gamertags::SetWorldSize(g_heightmapUpload[0][0] / g_heightmapUpload[1][0]);
                tilled::SetWorldSize(g_heightmapUpload[0][0] / g_heightmapUpload[1][0]);
            }
        }
        return;
    }
    if (components == 2 && location == u.offset) {
        g_terrain.current.offset[0] = value[0];
        g_terrain.current.offset[1] = value[1];
    } else if (components == 2 && location == u.texOffset) {
        g_terrain.current.texOffset[0] = value[0];
        g_terrain.current.texOffset[1] = value[1];
    } else if (components == 1 && location == u.scale) {
        g_terrain.current.scale = value[0];
    } else if (components == 1 && location == u.texScale) {
        g_terrain.current.texScale = value[0];
    }
}

bool SamePatch(const terrain::Patch& a, const terrain::Patch& b)
{
    return a.offset[0] == b.offset[0] && a.offset[1] == b.offset[1] && a.scale == b.scale &&
           a.texOffset[0] == b.texOffset[0] && a.texOffset[1] == b.texOffset[1] && a.texScale == b.texScale;
}

// The vertex array most of this pass's patches were drawn with: for filled cells whose
// stitching has no known variant yet.
GLuint CommonVariant()
{
    std::unordered_map<GLuint, int> uses;
    GLuint best = 0;
    int bestUses = 0;
    for (const GamePatch& patch : g_terrain.patches) {
        if (!patch.replayable || patch.drawCount == 0)
            continue;
        const int n = ++uses[patch.vao];
        if (n > bestUses) {
            bestUses = n;
            best = patch.vao;
        }
    }
    return best;
}

void UploadPatch(const terrain::Patch& patch)
{
    const TerrainUniforms& u = g_terrain.uniforms;
    real_glUniform2fv(u.offset, 1, patch.offset);
    real_glUniform1f(u.scale, patch.scale);
    if (u.texOffset >= 0)
        real_glUniform2fv(u.texOffset, 1, patch.texOffset);
    if (u.texScale >= 0)
        real_glUniform1f(u.texScale, patch.texScale);
}

void Replay(const DrawCall& draw)
{
    switch (draw.kind) {
    case DrawCall::Elements:
        if (real_glDrawElements)
            real_glDrawElements(draw.mode, draw.count, draw.type, draw.indices);
        break;
    case DrawCall::Arrays:
        if (real_glDrawArrays)
            real_glDrawArrays(draw.mode, draw.first, draw.count);
        break;
    case DrawCall::RangeElements:
        if (real_glDrawRangeElements)
            real_glDrawRangeElements(draw.mode, draw.start, draw.end, draw.count, draw.type, draw.indices);
        break;
    }
}

// Draws the cells the game culled, after its own patches and with the same draw calls, each
// with the vertex array variant stitched to its neighbours.
void FillTerrain()
{
    if (!real_glDrawElements)
        real_glDrawElements = reinterpret_cast<PFN_DrawElements>(GetRealGLFunction("glDrawElements"));
    if (!real_glDrawArrays)
        real_glDrawArrays = reinterpret_cast<PFN_DrawArrays>(GetRealGLFunction("glDrawArrays"));
    if (!real_glUniform2fv || !real_glUniform1f)
        return;

    const int filled = terrain::Fill(g_terrain.eye, g_terrain.forward, g_filled, kMaxFilledPatches);
    g_ground.note = terrain::LastFillNote();
    std::sort(g_filled, g_filled + filled,
              [](const terrain::Patch& a, const terrain::Patch& b) { return a.variant < b.variant; });
    const GLuint common = CommonVariant();
    GLuint bound = g_vao;
    int drawn = 0, stitched = 0;
    for (int i = 0; i < filled; ++i) {
        const terrain::Patch& cell = g_filled[i];
        auto found = g_variants.find(cell.variant >= 0 ? static_cast<GLuint>(cell.variant) : common);
        if (found == g_variants.end())
            found = g_variants.find(common);
        if (found == g_variants.end())
            continue;
        const GamePatch& variant = found->second;
        if (variant.vao != bound) {
            if (!real_glBindVertexArray)
                continue;
            real_glBindVertexArray(variant.vao);
            bound = variant.vao;
        }
        UploadPatch(cell);
        for (int d = 0; d < variant.drawCount; ++d)
            Replay(variant.draws[d]);
        ++drawn;
        stitched += cell.edges != 0 && cell.variant >= 0 ? 1 : 0;
    }
    g_ground.filled += drawn;
    if (drawn > 0)
        UploadPatch(g_terrain.current);
    if (bound != g_vao)
        real_glBindVertexArray(g_vao);
    DumpCall("^ TERRAIN  %d patches drawn by the game, %d filled in behind its camera (%d stitched to bigger neighbours); "
             "%d vertex array(s) seen, %d edge combination(s) learnt",
             static_cast<int>(g_terrain.patches.size()), drawn, stitched, static_cast<int>(g_variants.size()),
             terrain::LearntEdgeMasks());
}

// Tilled dirt and the stadium lights: which track is loaded (tilled.h, stadiumlights.h) - its heightmap's
// width and lowest and highest point, and the heights themselves, read once a track from the game's own
// heightmap texture (the terrain program's u_heights, still bound as its pass ends), only when one of them
// asks. (Some milliseconds, once, as a track first shows.)
void ReadHeightsForTilled()
{
    const bool tilledWants = tilled::WantsHeights(), lightsWant = stadiumlights::WantsHeights(), hillWants = HillTiltWantsHeights();
    if ((!tilledWants && !lightsWant && !hillWants) || !real_glGetUniformLocation || !real_glActiveTexture)
        return;
    if (hillWants)
        g_hillField.tried = true;  // (once a track, whatever comes of it)
    const auto None = [&] {
        if (tilledWants)
            tilled::SetHeights(0, 0, 0);
        if (lightsWant)
            stadiumlights::SetHeights({}, 0, 0, 0, 0, 0);
    };
    using PFN_GetUniformiv = void(APIENTRY*)(GLuint, GLint, GLint*);
    using PFN_GetTexLevelParameteriv = void(APIENTRY*)(GLenum, GLint, GLenum, GLint*);
    using PFN_GetTexImage = void(APIENTRY*)(GLenum, GLint, GLenum, GLenum, void*);
    static const auto getUniformiv = reinterpret_cast<PFN_GetUniformiv>(GetRealGLFunction("glGetUniformiv"));
    static const auto getLevel = reinterpret_cast<PFN_GetTexLevelParameteriv>(GetRealGLFunction("glGetTexLevelParameteriv"));
    static const auto getImage = reinterpret_cast<PFN_GetTexImage>(GetRealGLFunction("glGetTexImage"));
    const GLint location = real_glGetUniformLocation(g_program, "u_heights");
    GLint unit = -1;
    if (getUniformiv && location >= 0)
        getUniformiv(g_program, location, &unit);
    if (!getLevel || !getImage || unit < 0 || unit >= 16 || !g_boundTextures[unit]) {
        None();
        Log("tilled dirt / stadium lights: the game's heightmap couldn't be read (unit %d)", static_cast<int>(unit));
        return;
    }
    real_glActiveTexture(kTexture0Unit + unit);
    GLint width = 0, height = 0;
    getLevel(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
    getLevel(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
    if (width <= 0 || height <= 0 || static_cast<long long>(width) * height > 4097ll * 4097ll) {
        real_glActiveTexture(kTexture0Unit + g_activeUnit);
        None();
        Log("tilled dirt / stadium lights: the game's heightmap is %d x %d: not read", static_cast<int>(width), static_cast<int>(height));
        return;
    }
    std::vector<float> heights(static_cast<size_t>(width) * height);
    getImage(GL_TEXTURE_2D, 0, GL_RED, GL_FLOAT, heights.data());
    real_glActiveTexture(kTexture0Unit + g_activeUnit);
    const auto range = std::minmax_element(heights.begin(), heights.end());
    const float low = *range.first, high = *range.second;
    if (hillWants && g_heightmapUpload[0][0] > 0) {  // (the hill tilt's own copy: the ground ahead of you)
        g_hillField.heights = heights;
        g_hillField.w = static_cast<int>(width);
        g_hillField.h = static_cast<int>(height);
        g_hillField.spacing = g_heightmapUpload[0][0];
        Log("hill tilt: the track's heightmap for the ground ahead (%d x %d, %.2f units a texel)", static_cast<int>(width),
            static_cast<int>(height), g_hillField.spacing);
    }
    if (lightsWant) {
        const double world = g_heightmapUpload[0][0] > 0 && g_heightmapUpload[1][0] > 0 ? g_heightmapUpload[0][0] / g_heightmapUpload[1][0] : 0.0;
        stadiumlights::SetHeights(tilledWants ? heights : std::move(heights), static_cast<int>(width), static_cast<int>(height), low, high, world);
    }
    if (tilledWants) {
        tilled::SetHeightField(std::move(heights), static_cast<int>(width), static_cast<int>(height));
        tilled::SetHeights(width, low, high);
    }
    Log("tilled dirt / stadium lights: the game's heightmap: %d x %d, %.4f..%.4f", static_cast<int>(width), static_cast<int>(height),
        static_cast<double>(low), static_cast<double>(high));
}

// The game is done with the terrain program: the map learns from its patches, and in a 3rd
// person replay or a d-pad look the cells it culled are drawn.
void FinishTerrainPass()
{
    if (g_terrain.patches.empty())
        return;
    if (g_program != g_mapProgram) {
        terrain::ResetMap();
        // The whole terrain was built again by another program: the ground is not the one the marks
        // were pressed in, however equal its heightmap's numbers came in (a track whose spacing and
        // width match the one before is otherwise missed).
        postfx::MarksNewTrack();
        laptimer::NewTrack();  // (the lap timer's track and laps too)
        tilled::NewTrack();    // (and the tilled rows)
        stadiumlights::NewTrack();  // (and its lamps)
        HillTiltNewTrack();         // (and the hill tilt's heightmap)
        laptimer::SetTerrain(g_heightmapUpload[0][0]);
        g_variants.clear();
        g_mapProgram = g_program;
    }
    ReadHeightsForTilled();
    terrain::BeginPass();
    for (const GamePatch& game : g_terrain.patches) {
        terrain::Patch patch = game.patch;
        if (game.replayable && game.drawCount > 0) {
            patch.variant = static_cast<int>(game.vao);
            g_variants[game.vao] = game;
        }
        terrain::AddGamePatch(patch);
    }

    ++g_ground.passes;
    g_ground.game += static_cast<int>(g_terrain.patches.size());
    const bool wanted = replay::Corrects(replay::Current()) || g_terrain.lookingAway;
    if (g_variants.empty()) {
        g_ground.note = "no-variants";
        DumpCall("^ TERRAIN  can't be filled in (indices from client memory, or too many draw calls per patch)");
    } else if (!Correcting(GetConfig()) || !g_camera.haveCorrection) {
        g_ground.note = "off";
    } else if (!g_terrain.haveEye) {
        g_ground.note = "no-eye";
    } else if (!wanted) {
        g_ground.note = "ahead";
    } else {
        FillTerrain();
    }
    g_terrain.patches.clear();
    postfx::TerrainPassDone();  // the depth buffer holds the ground (and the sky) only
}

// Patch uploads are logged in the F10 dump.
void APIENTRY Wrap_glUniform2fv(GLint location, GLsizei count, const GLfloat* value)
{
    DumpUniform("glUniform2fv", g_program, location, count, 0, value, 2);
    NoteTerrainUniform(location, count, value, 2);
    NoteUniformValue(location, count, 3, value, 0);
    real_glUniform2fv(location, count, value);
}

void APIENTRY Wrap_glUniform1f(GLint location, GLfloat v0)
{
    if (IsDumping())
        DumpCall("glUniform1f prog=%u loc=%d '%s' [%.3f]", g_program, location, UniformName(g_program, location).c_str(), v0);
    NoteTerrainUniform(location, 1, &v0, 1);
    NoteUniformValue(location, 1, 2, &v0, 0);
    real_glUniform1f(location, v0);
}

void APIENTRY Wrap_glUniform1i(GLint location, GLint v0)
{
    if (IsDumping())
        DumpCall("glUniform1i prog=%u loc=%d '%s' [%d]", g_program, location, UniformName(g_program, location).c_str(), v0);
    NoteSkinnedCount(location, v0);
    NoteUniformValue(location, 1, 1, nullptr, v0);
    real_glUniform1i(location, v0);
}

void APIENTRY Wrap_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void* indices)
{
    if (IsDumping() && !g_terrain.isTerrain)
        DumpCall("glDrawRangeElements prog=%u mode=0x%X range=%u..%u count=%d", g_program, mode, start, end, count);
    DrawCall draw;
    draw.kind = DrawCall::RangeElements;
    draw.mode = mode;
    draw.start = start;
    draw.end = end;
    draw.count = count;
    draw.type = type;
    draw.indices = indices;
    if (NoteDraw(draw)) {
        real_glDrawRangeElements(mode, start, end, count, type, indices);
        DrawDone();
    }
}

void APIENTRY Wrap_glBindVertexArray(GLuint array)
{
    g_vao = array;
    real_glBindVertexArray(array);
}

// The element buffer belongs to the bound vertex array: a terrain draw can only be replayed
// if its indices come from one.
void APIENTRY Wrap_glBindBuffer(GLenum target, GLuint buffer)
{
    if (target == kElementArrayBuffer) {
        if (g_elementBuffers[g_vao] != buffer)
            BeforeVertexArrayChange();
        GLuint& was = g_elementBuffers[g_vao];
        if (was != buffer) {
            g_vaoChangedFrame[g_vao] = g_frameNumber;
            ++g_vaoEpoch[g_vao];
        }
        was = buffer;
    }
    else if (target == kArrayBufferTarget)
        g_arrayBuffer = buffer;
    real_glBindBuffer(target, buffer);
}

// Sampler objects override their textures' filtering: texture filtering covers them too.
void APIENTRY Wrap_glSamplerParameteri(GLuint sampler, GLenum pname, GLint param)
{
    if (texfilter::Watches(pname))
        param = static_cast<GLint>(texfilter::SamplerParameter(sampler, pname, static_cast<float>(param)));
    real_glSamplerParameteri(sampler, pname, param);
}

void APIENTRY Wrap_glSamplerParameterf(GLuint sampler, GLenum pname, GLfloat param)
{
    if (texfilter::Watches(pname))
        param = texfilter::SamplerParameter(sampler, pname, param);
    real_glSamplerParameterf(sampler, pname, param);
}

void APIENTRY Wrap_glDeleteSamplers(GLsizei count, const GLuint* samplers)
{
    texfilter::SamplersDeleted(count, samplers);
    real_glDeleteSamplers(count, samplers);
}

// DumpShaders=1: every shader source the game compiles goes to MXS_REMASTERED_shaders\shader_<id>.glsl.
// ---- Tire dirt in the game's own drawing of your tires -----------------------------------------
// The mud goes into the bike shader itself: its vertex shader passes each point's place in its own
// model on (a wheel's turns with it), and its fragment shader mixes mud onto the dark rubber of the
// tire's own texture (a dusting on metal) when u_mx_mud is set, which it is only while your wheels
// are drawn (see PaintTireDirt). Nothing on screen is guessed: it can't land on the ground, the
// disc or another bike. A shader that doesn't compile changed is handed over unchanged.
constexpr char kMudVertexDecl[] =
    "out vec3 mx_pos;\n"
    "out highp vec3 mx_flw;\n"            // jersey flow here: how much (0: none), its place along the wind (m), a place across it
    "out highp vec3 mx_flwv;\n"           // the wind's way, in the view
    "uniform highp vec4 u_mx_fl;\n"       // jersey flow: amount (0: off), cloth time (s), speed (0..1.3), the model's units a metre
    "uniform highp vec4 u_mx_flb;\n"      // your rider at rest: its hips' and shoulders' height, its shoulders' reach out; its torso bone
    "uniform highp vec3 u_mx_flwind;\n"   // the wind over your rider (unit; its model, as posed)
    "uniform highp vec3 u_mx_flarm[4];\n" // at rest: the left shoulder, elbow, the right shoulder, elbow
    "uniform highp float u_mx_flh;\n"     // 1: the torso bone is hidden (Hide torso & head)
    "uniform highp float u_mx_flf;\n"     // 1: the jersey fitted (Jersey fit, untucked): tight but for its loose hem; 0 baggy
    "uniform highp vec4 u_mx_flu;\n"      // untucked jersey: how far out (0: tucked; only on the jersey's piece), its hem at rest, the band that hangs, the units a metre
    "uniform highp vec4 u_mx_flr;\n"      // the jersey on the gear's texture: its box (u, v low; u, v high) - the pants and the rest outside it
    "uniform highp vec4 u_mx_flk;\n"      // untucked jersey: the thighs' bones (left hip, knee, right hip, knee: their joints, posed, are u_bone_t)
    "uniform highp vec4 u_mx_flq;\n"
    "uniform highp float u_mx_fgn;\n"     // the tear-off's fingers (kFingerVertexApply): the left forearm's bone + 1 (0: off)
    "uniform highp vec3 u_mx_fgj[15];\n"  // at rest: each finger's three joints
    "uniform highp vec3 u_mx_fga[5];\n"   // and what they turn round
    "uniform highp vec3 u_mx_fgr[5];\n"   // how far each joint's turned (radians)
    "uniform highp sampler2D u_mx_fgt;\n" // each point's finger (-1: none) and its share of the joints' turns
    "uniform highp sampler2D u_mx_flwt;\n";  // untucked jersey: each point's bones (texel 2i) and weights (2i + 1), as the pants under it (u_mx_flq.y 1: there)     // untucked jersey: the thighs' reach out from their bones (model units; 0: none known), the pants' weights given (1), -, -
// THE FINGERS of your rider's left glove, in a tear-off (SetFingers; fingers.h Bend, the same sums): each point of one
// turned about its finger's joints - the last joint first, each where it is at rest - and then carried by the forearm's
// bone, as the game has all of the glove.
constexpr char kFingerVertexApply[] =
    "\tif (u_mx_fgn > 0.5) {\n"
    "\t\tint mx_fb = int(u_mx_fgn - 0.5);\n"
    "\t\thighp vec4 mx_ft = texelFetch(u_mx_fgt, ivec2(gl_VertexID % 256, gl_VertexID / 256), 0);\n"
    "\t\tif (mx_ft.x > -0.5) {\n"
    "\t\t\tint mx_fi = int(mx_ft.x + 0.5);\n"
    "\t\t\thighp vec3 mx_fp = vattr_position, mx_fm = vattr_normal, mx_fq = vattr_tangent, mx_fx = u_mx_fga[mx_fi];\n"
    "\t\t\tfor (int mx_fj = 2; mx_fj >= 0; mx_fj--) {\n"
    "\t\t\t\thighp float mx_fa = u_mx_fgr[mx_fi][mx_fj] * mx_ft[mx_fj + 1];\n"
    "\t\t\t\thighp float mx_fc = cos(mx_fa), mx_fs = sin(mx_fa);\n"
    "\t\t\t\thighp vec3 mx_fo = u_mx_fgj[mx_fi * 3 + mx_fj];\n"
    "\t\t\t\tmx_fp -= mx_fo;\n"
    "\t\t\t\tmx_fp = mx_fo + mx_fp * mx_fc + cross(mx_fx, mx_fp) * mx_fs + mx_fx * (dot(mx_fx, mx_fp) * (1.0 - mx_fc));\n"
    "\t\t\t\tmx_fm = mx_fm * mx_fc + cross(mx_fx, mx_fm) * mx_fs + mx_fx * (dot(mx_fx, mx_fm) * (1.0 - mx_fc));\n"
    "\t\t\t\tmx_fq = mx_fq * mx_fc + cross(mx_fx, mx_fq) * mx_fs + mx_fx * (dot(mx_fx, mx_fq) * (1.0 - mx_fc));\n"
    "\t\t\t}\n"
    "\t\t\tsum_v += u_bone_r[mx_fb] * (mx_fp - vattr_position);\n"
    "\t\t\tsum_n = u_bone_r[mx_fb] * mx_fm;\n"
    "\t\t\tsum_t = u_bone_r[mx_fb] * mx_fq;\n"
    "\t\t}\n"
    "\t}\n";
// UNTUCKED JERSEY (Config::jerseyUntuck; your rider's jersey piece only, SetJerseyFlow): the band above the
// jersey's hem (its bottom edge at rest, tucked into the pants) let down and out over them - on the torso
// bone's turn, so it hangs from the body as posed - unevenly (a little lower at the back, wavy round the
// body). Only the jersey's points: its part of the gear's texture (u_mx_flr, JerseyPiece) - the jersey and the
// pants are one mesh, but parts of it not joined, each on its own part of the texture: the pants stay as they are.
constexpr char kUntuckVertexApply[] =
    "\tfloat mx_hem = 0.0, mx_inj = 0.0;\n"
    "\tif (u_mx_flu.x > 0.0) {\n"
    "\t\tint mx_tb = int(u_mx_flb.w + 0.5);\n"
    "\t\tmx_inj = step(u_mx_flr.x, vattr_texcoord.x) * step(vattr_texcoord.x, u_mx_flr.z) * step(u_mx_flr.y, vattr_texcoord.y) * step(vattr_texcoord.y, u_mx_flr.w);\n"
    // (Each point's row in the table (u_mx_flwt): a layer under the jersey's outside - a shirt worn under it, on the same
    // part of the texture - marked (bone -1): left as the game has it, tucked in under the one let out over it.)
    "\t\thighp vec4 mx_ab = vec4(0.0), mx_aw = vec4(0.0);\n"
    "\t\tif (mx_inj > 0.0 && u_mx_flq.y > 0.5) {\n"
    "\t\t\tmx_ab = texelFetch(u_mx_flwt, ivec2((gl_VertexID % 128) * 2, gl_VertexID / 128), 0);\n"
    "\t\t\tmx_aw = texelFetch(u_mx_flwt, ivec2((gl_VertexID % 128) * 2 + 1, gl_VertexID / 128), 0);\n"
    "\t\t\tif (mx_ab.x < -0.5)\n"
    "\t\t\t\tmx_inj = 0.0;\n"
    "\t\t}\n"
    "\t\tmx_hem = mx_inj * (1.0 - smoothstep(u_mx_flu.y, u_mx_flu.y + u_mx_flu.z, vattr_position.y));\n"
    // (The drop eased in over a taller band than the rest: the same 10 cm down at the hem, the cloth above it drawn
    // down less and less - over the band alone the texture there went to twice its length; the user: "the texture
    // is being stretched a lot")
    "\t\tfloat mx_drop = mx_inj * (1.0 - smoothstep(u_mx_flu.y, u_mx_flu.y + 2.2 * u_mx_flu.z, vattr_position.y));\n"
    "\t\tif (mx_drop > 0.0) {\n"
    "\t\t\thighp vec3 mx_c = vattr_position - u_bone_c[mx_tb];\n"
    "\t\t\thighp vec2 mx_rd = vec2(mx_c.x, mx_c.z);\n"
    "\t\t\tmx_rd = dot(mx_rd, mx_rd) > 1e-8 ? normalize(mx_rd) : vec2(0.0);\n"
    "\t\t\tfloat mx_uneven = 0.8 + 0.2 * sin(mx_rd.x * 4.0 + mx_rd.y * 2.5 + 0.7) + 0.25 * max(mx_rd.y, 0.0);\n"
    // (out 5 cm at the hem front and back: dropped 10 cm it hangs over the pants' hips, which reach ~4 cm further
    // out than its waist. At the sides half that, and dropped less, so it stays over the hips without flaring
    // out like a skirt - the user: "flared out a bit too much on the sides")
    "\t\t\tfloat mx_side = mx_rd.x * mx_rd.x;\n"
    "\t\t\thighp vec3 mx_off = vec3(mx_rd.x, 0.0, mx_rd.y) * (0.05 * (1.0 - 0.5 * mx_side) * mx_hem * mx_hem)\n"
    "\t\t\t                  - vec3(0.0, 0.10 * (1.0 - 0.3 * mx_side) * mx_drop * mx_uneven, 0.0);\n"
    "\t\t\tmx_off *= u_mx_flu.x * u_mx_flu.w;\n"
    "\t\t\thighp vec3 mx_torsoq = sum_v + u_bone_r[mx_tb] * mx_off;\n"
    // (The band let down, carried by the bones the pants under it go by (their weights there: u_mx_flwt, made
    // once from the gear - JerseyPiece): seated, the hips and the tops of the thighs bend between the torso and
    // the legs, and a band carried by the torso alone went into them. The user: "glitching through the legs".)
    "\t\t\tfloat mx_ws = mx_aw.x + mx_aw.y + mx_aw.z + mx_aw.w;\n"
    "\t\t\tif (mx_ws > 0.5 && mx_hem > 0.0) {\n"
    "\t\t\t\thighp vec3 mx_q = vattr_position + mx_off, mx_pq = vec3(0.0), mx_pn = vec3(0.0);\n"
    "\t\t\t\tfor (int mx_j = 0; mx_j < 4; mx_j++) {\n"
    "\t\t\t\t\tint mx_b = int(mx_ab[mx_j] + 0.5);\n"
    "\t\t\t\t\tmx_pq += (u_bone_r[mx_b] * (mx_q - u_bone_c[mx_b]) + u_bone_t[mx_b]) * mx_aw[mx_j];\n"
    "\t\t\t\t\tmx_pn += (u_bone_r[mx_b] * vattr_normal) * mx_aw[mx_j];\n"
    "\t\t\t\t}\n"
    // (as far as it's out: WORKS LOOSE part way out is carried part way as the pants - at once in full, it
    // looked all the way out seconds in, the user: "still untucking after a few seconds")
    "\t\t\t\tfloat mx_carry = mx_hem * min(u_mx_flu.x, 1.0);\n"
    "\t\t\t\tsum_v = mix(mx_torsoq, mx_pq / mx_ws, mx_carry);\n"
    "\t\t\t\tsum_n = mix(sum_n, mx_pn, mx_carry);\n"
    "\t\t\t} else {\n"
    "\t\t\t\tsum_v = mx_torsoq;\n"
    "\t\t\t}\n"
    "\t\t}\n"
    "\t}\n";
// JERSEY FLOW (Config::jerseyFlow; your rider only, SetJerseyFlow): the jersey moved in the wind of your
// speed, in the game's own skinning - after the bones put each point, before it's drawn. Which points:
// by the rider at rest (vattr_position; it stands in a T): the torso from just over the hips (tucked in)
// to the shoulders, and the sleeves from the shoulder to just short of the glove (the upper sleeve the
// loosest). Never what Hide torso & head shrank to your eye (the torso bone's share of a point). How:
// only ever out from the body (never into it): the back and sides - away from the wind - billow, and
// ripples run back along the jersey (crests across the wind, travelling with it), faster and bigger
// the faster you go, still when you stop. The surface's slope through the ripple tilts the normal, and
// the fragment shader adds finer creases (kFlowFragmentApply).
constexpr char kFlowVertexApply[] =
    "\tif (u_mx_fl.x > 0.0) {\n"
    "\t\thighp float mx_u = u_mx_fl.w;\n"
    "\t\thighp vec3 mx_r = vattr_position;\n"
    "\t\tfloat mx_hid = 0.0;\n"
    "\t\tfor (int mx_i = 0; mx_i < 4; mx_i++)\n"
    "\t\t\tmx_hid += abs(vattr_bones[mx_i] - u_mx_flb.w) < 0.5 ? vattr_weights[mx_i] : 0.0;\n"
    "\t\tfloat mx_keep = 1.0 - u_mx_flh * clamp(mx_hid, 0.0, 1.0);\n"
    "\t\tmx_keep *= mx_keep;\n"
    // (untucked: the jersey's piece is loose all the way down to its hem - as far as it's out)
    "\t\tfloat mx_tor = max(smoothstep(u_mx_flb.x + 0.02 * mx_u, u_mx_flb.x + 0.2 * mx_u, mx_r.y),\n"
    "\t\t                   mx_inj * step(u_mx_flu.y - 0.01 * mx_u, mx_r.y) * min(u_mx_flu.x, 1.0))\n"
    "\t\t             * (1.0 - smoothstep(u_mx_flb.y, u_mx_flb.y + 0.08 * mx_u, mx_r.y))\n"
    "\t\t             * (1.0 - smoothstep(0.9 * u_mx_flb.z, 1.1 * u_mx_flb.z, abs(mx_r.x)));\n"
    "\t\tfloat mx_slv = 0.0, mx_st = 0.0;\n"
    "\t\tfor (int mx_s = 0; mx_s < 2; mx_s++) {\n"
    "\t\t\thighp vec3 mx_a = u_mx_flarm[mx_s * 2], mx_ax = u_mx_flarm[mx_s * 2 + 1] - mx_a;\n"
    "\t\t\thighp float mx_l2 = max(dot(mx_ax, mx_ax), 1e-6);\n"
    "\t\t\thighp float mx_t = dot(mx_r - mx_a, mx_ax) / mx_l2;\n"
    "\t\t\thighp float mx_side = length(mx_r - mx_a - mx_ax * mx_t) / sqrt(mx_l2);\n"
    "\t\t\tfloat mx_on = (1.0 - smoothstep(0.45, 0.65, mx_side)) * smoothstep(-0.1, 0.25, mx_t) * (1.0 - smoothstep(1.55, 1.8, mx_t));\n"
    "\t\t\tif (mx_on > mx_slv) { mx_slv = mx_on; mx_st = mx_t; }\n"
    "\t\t}\n"
    "\t\tfloat mx_sleeve = mx_slv * mix(1.0, 0.55, smoothstep(0.8, 1.6, mx_st));\n"
    "\t\tfloat mx_amt = u_mx_fl.x * u_mx_fl.z * max(mx_tor, mx_sleeve) * mx_keep * (1.0 + 1.2 * u_mx_flu.x * mx_hem);\n"
    // (FITTED: the jersey tight to the body moves a third as much, the hem hanging out over the pants half as much
    // again - the part let out, and as far as it's out (WORKS LOOSE). BAGGY: as it was.)
    "\t\tif (u_mx_flf > 0.0) {\n"
    "\t\t\tfloat mx_loose = mx_inj * min(u_mx_flu.x, 1.0) * (1.0 - smoothstep(u_mx_flu.y + 0.6 * u_mx_flu.z, u_mx_flu.y + 1.6 * u_mx_flu.z, mx_r.y));\n"
    "\t\t\tmx_amt *= mix(1.0, mix(0.35, 1.5, mx_loose), u_mx_flf);\n"
    "\t\t}\n"
    "\t\tif (mx_amt > 0.0) {\n"
    "\t\t\thighp vec3 mx_n = normalize(sum_n);\n"
    "\t\t\thighp vec3 mx_w = u_mx_flwind;\n"
    "\t\t\thighp vec3 mx_rm = mx_r / mx_u;\n"
    "\t\t\thighp float mx_al = dot((sum_v - u_bone_t[int(u_mx_flb.w + 0.5)]) / mx_u, mx_w);\n"
    "\t\t\tfloat mx_isl = step(mx_tor, mx_sleeve);\n"
    "\t\t\tfloat mx_lam = mix(0.35, 0.22, mx_isl);\n"
    // (three ripples at their own angles and speeds - along the wind, and two diagonals across the cloth -
    // a slow swell that rises and falls across the jersey at its own pace, and a sideways sway: the user
    // found one quick ripple straight along the wind too regular, "forward and backward really fast")
    "\t\t\thighp float mx_k = 6.2832 / mx_lam;\n"
    "\t\t\thighp float mx_cr = dot(mx_rm, vec3(0.8, 0.3, -0.5));\n"
    "\t\t\thighp float mx_tau = u_mx_fl.y;\n"
    "\t\t\thighp float mx_ph = mx_al * mx_k - mx_tau * 20.1 + 2.0 * sin(mx_rm.x * 7.0 + mx_rm.y * 5.0 + mx_rm.z * 6.0);\n"
    "\t\t\thighp float mx_ph2 = (mx_al * 0.6 + mx_cr * 0.8) * mx_k * 1.25 - mx_tau * 29.5 + 1.5 * sin(mx_rm.y * 9.0 + mx_rm.z * 4.0);\n"
    "\t\t\thighp float mx_ph3 = (mx_al * 0.5 - mx_cr * 0.87) * mx_k * 0.77 - mx_tau * 11.9;\n"
    "\t\t\tfloat mx_gust = 0.45 + 0.55 * (0.5 + 0.5 * sin(mx_tau * 2.32 + mx_rm.y * 3.0)) * (0.5 + 0.5 * sin(mx_tau * 1.45 + mx_rm.x * 4.0 + mx_rm.z * 2.0 + 1.3));\n"
    "\t\t\tfloat mx_wave = 0.5 + 0.5 * (0.5 * sin(mx_ph) + 0.3 * sin(mx_ph2) + 0.2 * sin(mx_ph3));\n"
    "\t\t\tfloat mx_lee = smoothstep(-0.3, 0.7, dot(mx_n, mx_w));\n"
    "\t\t\tfloat mx_bil = mix(0.012, 0.006, mx_isl);\n"
    "\t\t\tfloat mx_flt = mix(0.010, 0.013, mx_isl);\n"
    "\t\t\thighp vec3 mx_sd = cross(mx_n, mx_w);\n"
    "\t\t\tmx_sd = dot(mx_sd, mx_sd) > 1e-8 ? normalize(mx_sd) : vec3(0.0);\n"
    // (the stronger it's set, the flutter, ripples and sway grow on, the billow and the pull back at a third
    // of the rate past 1.4: thrashing harder in heavy wind, not blown up into a balloon)
    "\t\t\tfloat mx_puff = mx_amt <= 1.4 ? mx_amt : 1.4 + 0.35 * (mx_amt - 1.4);\n"
    "\t\t\tsum_v += (mx_n * (mx_bil * mx_lee * (0.85 + 0.15 * mx_gust) * mx_puff + mx_flt * mx_wave * mx_gust * (0.4 + 0.6 * mx_lee) * mx_amt)\n"
    "\t\t\t        + mx_w * (0.003 * mx_lee * (0.6 + 0.4 * sin(mx_ph3)) * mx_puff)\n"
    "\t\t\t        + mx_sd * (0.005 * mx_gust * sin(mx_tau * 6.9 + mx_rm.y * 5.0 + mx_rm.x * 3.0) * mx_amt)) * mx_u;\n"
    "\t\t\thighp vec3 mx_wt = mx_w - mx_n * dot(mx_n, mx_w);\n"
    "\t\t\tfloat mx_slope = mx_flt * mx_amt * mx_gust * 0.5 * mx_k * (0.5 * cos(mx_ph) + 0.225 * cos(mx_ph2) + 0.077 * cos(mx_ph3));\n"
    "\t\t\tsum_n = mx_n - mx_wt * mx_slope;\n"
    "\t\t\tmx_flw = vec3(mx_amt, mx_al, dot(mx_rm, vec3(0.37, 0.81, 0.45)));\n"
    "\t\t\tmx_flwv = mvrot * mx_w;\n"
    "\t\t}\n"
    "\t}\n";
// (finer creases than the model's points can carry: across the wind, running back with it; in the
// normal before the game lights it, so its own light, shine and the mod's look all follow them)
constexpr char kFlowFragmentApply[] =
    "\n\tif (mx_flw.x > 0.001) {\n"
    "\t\tvec3 mx_fwv = normalize(mx_flwv);\n"
    "\t\tvec3 mx_fwt = mx_fwv - n * dot(n, mx_fwv);\n"
    "\t\thighp float mx_fp = mx_flw.y * 69.8 - u_mx_fl.y * 28.3 + 2.5 * sin(mx_flw.z * 23.0);\n"
    "\t\thighp float mx_fp2 = (mx_flw.y * 0.8 + mx_flw.z * 0.6) * 125.7 - u_mx_fl.y * 40.8;\n"
    "\t\thighp float mx_fp3 = (mx_flw.y * 0.5 - mx_flw.z * 0.87) * 90.0 - u_mx_fl.y * 17.6;\n"
    "\t\tfloat mx_fsw = 0.6 + 0.4 * sin(u_mx_fl.y * 1.9 + mx_flw.z * 6.0);\n"
    "\t\tfloat mx_fs = (0.5 * cos(mx_fp) + 0.3 * cos(mx_fp2) + 0.2 * cos(mx_fp3)) * 0.35 * mx_fsw * min(mx_flw.x, 2.2);\n"
    "\t\tn = normalize(n - mx_fwt * mx_fs);\n"
    "\t}\n"
    // (The untucked jersey's piece is drawn both sides (SetJerseyFlow, NoteDraw): seen from below, its hem's
    // inside - and the pants' open waist - instead of through the body. The inside lit as the inside, dimmer.)
    "\tif (u_mx_flu.x > 0.0 && !gl_FrontFacing) {\n"
    "\t\tn = -n;\n"
    "\t\tcolor.rgb *= 0.2;\n"  // (in the shade of the jersey hanging over it: the user, darker)
    "\t}";
// (Seated, your thighs come up and forward into the band let down (moved by the torso alone): the jersey's lower
// points kept outside each thigh - a round bar from the hip joint (a little down it: not the hip itself, the
// jersey's waist sits round there) to the knee, as wide as the pants' thigh (u_mx_flq.x) - pushed
// straight out from it. The user: the jersey "going through the legs".)
constexpr char kUntuckThighApply[] =
    "\tif (u_mx_flu.x > 0.0 && mx_inj > 0.0 && u_mx_flq.x > 0.0) {\n"
    "\t\tfloat mx_low = (1.0 - smoothstep(u_mx_flu.y + u_mx_flu.z, u_mx_flu.y + 3.0 * u_mx_flu.z, vattr_position.y)) * min(u_mx_flu.x, 1.0);\n"
    "\t\tif (mx_low > 0.0) {\n"
    "\t\t\tfor (int mx_s = 0; mx_s < 2; mx_s++) {\n"
    "\t\t\t\thighp vec3 mx_ha = u_bone_t[int((mx_s == 0 ? u_mx_flk.x : u_mx_flk.z) + 0.5)];\n"
    "\t\t\t\thighp vec3 mx_hb = u_bone_t[int((mx_s == 0 ? u_mx_flk.y : u_mx_flk.w) + 0.5)];\n"
    "\t\t\t\thighp vec3 mx_hx = mx_hb - mx_ha;\n"
    "\t\t\t\thighp float mx_ht = clamp(dot(sum_v - mx_ha, mx_hx) / max(dot(mx_hx, mx_hx), 1e-6), 0.15, 1.0);\n"
    "\t\t\t\thighp vec3 mx_hd = sum_v - (mx_ha + mx_hx * mx_ht);\n"
    "\t\t\t\thighp float mx_hl = length(mx_hd);\n"
    "\t\t\t\tif (mx_hl < u_mx_flq.x && mx_hl > 1e-5)\n"
    "\t\t\t\t\tsum_v += mx_hd * ((u_mx_flq.x - mx_hl) / mx_hl * mx_low);\n"
    "\t\t\t}\n"
    "\t\t}\n"
    "\t}\n";
constexpr char kMudFragmentDecl[] =
    "in vec3 mx_pos;\n"
    "in highp vec3 mx_flw;\n"
    "in highp vec3 mx_flwv;\n"
    "uniform highp vec4 u_mx_fl;\n"
    "uniform highp vec4 u_mx_flu;\n"  // untucked jersey (as the vertex shader's): its piece drawn both sides
    "uniform float u_mx_mud;\n"
    "uniform float u_mx_metre;\n"
    "uniform float u_mx_snow;\n"
    "uniform highp vec4 u_mx_hub;\n"    // the wheel mesh's middle (on its axle) in its own model, its tire's radius (w; 0: not known)
    "uniform highp vec3 u_mx_axle;\n"   // its axle (unit, its own model)
    "uniform float u_mx_body;\n"        // the body dirt on a part of your bike (0: off; see PaintBikeDirt)
    "uniform highp mat4 u_mx_tobike;\n" // the part's model -> your bike, metres (x across, y up from the axles, z forward from between them)
    "uniform mat3 u_mx_bikeview;\n"     // directions in the view -> your bike
    "uniform vec4 u_mx_bodyp;\n"        // half the wheelbase (m), how wet (0..1), snow (0/1), your rider (1: rider dirt)
    "uniform vec4 u_mx_rleg;\n"         // your rider at rest: its feet's, knees', hips' height, -
    "uniform vec4 u_mx_rarm;\n"         // your rider at rest: its shoulders' and elbows' reach out, its shoulders' height, -
    "uniform float u_mx_armfade;\n"     // your upper arms faded (0: off; see SetArmFade)
    "uniform highp vec3 u_mx_arm[4];\n" // at rest: the left shoulder, elbow, the right shoulder, elbow
    "highp float mx_hash(highp vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }\n"
    "highp float mx_noise(highp vec3 x) {\n"
    "    highp vec3 i = floor(x); highp vec3 f = fract(x); f = f * f * (3.0 - 2.0 * f);\n"
    "    return mix(mix(mix(mx_hash(i), mx_hash(i + vec3(1.0, 0.0, 0.0)), f.x),\n"
    "                   mix(mx_hash(i + vec3(0.0, 1.0, 0.0)), mx_hash(i + vec3(1.0, 1.0, 0.0)), f.x), f.y),\n"
    "               mix(mix(mx_hash(i + vec3(0.0, 0.0, 1.0)), mx_hash(i + vec3(1.0, 0.0, 1.0)), f.x),\n"
    "                   mix(mx_hash(i + vec3(0.0, 1.0, 1.0)), mx_hash(i + vec3(1.0, 1.0, 1.0)), f.x), f.y), f.z);\n"
    "}\n"
    // A scuff in some cells of a grid (p in cells; the chance dens): a straight scratch in the surface's
    // plane (t1, t2), one to three rubbed side by side, its way from a slow field (sc: the field's scale
    // in cells) so neighbours run alike, as scuffs from one rub do; broken and uneven along its length,
    // most faint, a few deep; under a pixel (fw: a pixel in cells) thinned to its share of it. x: a dark
    // one (dirt in it), y: a light one (the finish scraped).
    "vec2 mx_scuff(highp vec3 p, highp vec3 t1, highp vec3 t2, float fw, float dens, float sc) {\n"
    "    highp vec3 c = floor(p);\n"
    "    highp float h = mx_hash(c + 0.37);\n"
    "    if (h >= dens) return vec2(0.0);\n"
    "    highp vec3 ctr = c + 0.3 + 0.4 * vec3(mx_hash(c + 1.7), mx_hash(c + 4.3), mx_hash(c + 9.1));\n"
    "    highp float a = mx_noise(ctr * sc + 19.0) * 9.42 + (mx_hash(c + 2.1) - 0.5) * 1.2;\n"
    "    highp vec3 d = p - ctr;\n"
    "    highp float along = dot(d, t1 * cos(a) + t2 * sin(a)), s = dot(d, t2 * cos(a) - t1 * sin(a));\n"
    "    highp float t = abs(along) / (0.12 + 0.33 * mx_hash(c + 3.3));\n"
    "    if (t >= 1.0) return vec2(0.0);\n"
    "    float nb = floor(fract(h * 3.97) * 3.0);\n"
    "    float acr = abs(s);\n"
    "    if (nb >= 1.0) acr = min(acr, abs(s - 0.03));\n"
    "    if (nb >= 2.0) acr = min(acr, abs(s + 0.022));\n"
    "    float w = (0.004 + 0.009 * fract(h * 13.7)) * (1.0 - 0.6 * smoothstep(0.75, 1.0, t));\n"
    "    float ww = max(w, fw);\n"
    "    float br = mx_noise(vec3(along * 9.0 + h * 50.0, s * 3.0, h * 20.0));\n"
    "    float g = fract(h * 31.3);\n"
    "    float line = (1.0 - smoothstep(0.5 * ww, ww, acr)) * (w / ww) * smoothstep(0.3, 0.5, br) * (0.55 + 0.45 * br) * (0.35 + 0.65 * g * g);\n"
    "    return fract(h * 5.71) > 0.72 ? vec2(0.0, line) : vec2(line, 0.0);\n"
    "}\n";
// BIKE DIRT: mud and dust on your bike's body (photos of muddy bikes: a film of dust over all of it;
// flecks and splatter flung off the wheels; caked mud low down and where the tires throw it - under
// the fenders, the swingarm, the engine, the fork legs, the frame behind the front wheel). Where it
// reaches comes from the place on your bike (mx_b) and which way the surface faces there (mx_bn):
// low, near a wheel (behind the front one, ahead of and over the rear), facing down; less on top. How
// thick it is there, in patches and lumps on the part's own model (the mud stays on it as the fork
// and swingarm move): a film (see-through), a smear, caked (its own lumpy bump, darker and a little
// shiny where it's still moist, lighter where it dried), with grime in its creases and scuffs. In the snow, slush.
// Arm fade (Config::armFade): your own rider's arms, from the shoulder down past the elbow, dropped
// pixel by pixel in a fine pattern - more of them nearer the shoulder - which reads as a smooth fade
// (no sorting, as see-through drawing would need). Where on the arm: the point at rest (mx_pos) along
// shoulder -> elbow and on (0 at the shoulder, 1 at the elbow; the rider rests in a T, the forearm
// carrying the line on: the wrist about 2), within half the upper arm's length of that line (the
// sleeve, the shoulder's cap a little past the joint). At 100% the upper arm is gone and the fade runs
// down the forearm to just before the wrist (the end 1.8, the fade 0.9 long); less, from nearer the
// shoulder. (Only to the elbow, as first made, it barely showed: in first person the upper arm is
// mostly off the screen - what's seen is the forearm.) Only in the view itself: the shadow map's
// projection is flat (its w exactly 1), and your shadow keeps whole arms.
constexpr char kArmFragmentApply[] =
    "\tif (u_mx_armfade > 0.0 && abs(gl_FragCoord.w - 1.0) > 1e-6) {\n"
    "\t\tfloat mx_keep = 1.0;\n"
    "\t\tfor (int mx_s = 0; mx_s < 2; ++mx_s) {\n"
    "\t\t\thighp vec3 mx_sh = u_mx_arm[mx_s * 2], mx_ax = u_mx_arm[mx_s * 2 + 1] - mx_sh;\n"
    "\t\t\thighp float mx_l2 = max(dot(mx_ax, mx_ax), 1e-6);\n"
    "\t\t\thighp float mx_t = dot(mx_pos - mx_sh, mx_ax) / mx_l2;\n"
    "\t\t\thighp float mx_side = length(mx_pos - mx_sh - mx_ax * mx_t) / sqrt(mx_l2);\n"
    "\t\t\tfloat mx_end = 0.3 + 1.5 * u_mx_armfade;\n"
    "\t\t\tfloat mx_on = (1.0 - smoothstep(0.45, 0.65, mx_side)) * smoothstep(-0.6, -0.35, mx_t);\n"
    "\t\t\tmx_keep = min(mx_keep, mix(1.0, smoothstep(mx_end - 0.9, mx_end, mx_t), mx_on));\n"
    "\t\t}\n"
    "\t\tif (mx_keep < 1.0 && mx_keep <= fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))))\n"
    "\t\t\tdiscard;\n"
    "\t}\n";

// RIDER DIRT (u_mx_bodyp.w: 1 your rider's body, 2 your helmet; see OwnRiderDraw): the same mud, growing
// all over the rider together (the user: not from the feet up) - in patches on the gear's own rest pose
// (mx_pos: it stays on the gear as it moves) - more on the boots and shins (at rest, under the knees:
// u_mx_rleg), less on the helmet, a little more on what faces forward (the rider stands in a T at rest,
// facing its -z) and down, a little less on what faces up. Its own amount curve: gentler, and patchier,
// so even at 100% it's caked patches, smears and cleaner gaps - never one brown coat (the user). Past the
// old most (u_mx_body over 1: the slider over 60%, see kRiderDirtOldMost) it grows slower and its patches
// spread wider, so more of it cakes but gaps stay (the curve carried straight on caked the hips solid). Which
// way the surface faces at rest: from the triangle's own slope in mx_pos, turned outwards as the view's
// own slope says. The helmet (2): its patches 3.5 times smaller, its cake a third, its film lighter - a
// helmet is about 30 cm, inside one of the body's patches: it came out all clean or all caked (the user:
// "my helmet got completely covered in dirt"); now spots and smears with clean helmet between.
constexpr char kBodyFragmentApply[] =
    "\tif (u_mx_body > 0.0) {\n"
    "\t\thighp vec3 mx_q = mx_pos * (1.0 / u_mx_metre);\n"
    "\t\tfloat mx_reach, mx_up, mx_base = 0.55, mx_gain = 1.3, mx_cube = 0.4, mx_spread = 0.8, mx_filmk = 1.0, mx_amt = u_mx_body;\n"
    "\t\thighp vec3 mx_sq = mx_q;\n"
    "\t\tfloat mx_sole = 0.0;\n"
    "\t\tif (u_mx_bodyp.w > 0.5) {\n"
    "\t\t\thighp vec3 mx_rn = cross(dFdx(mx_pos), dFdy(mx_pos));\n"
    "\t\t\thighp vec3 mx_vn = cross(dFdx(interp_viewer), dFdy(interp_viewer));\n"
    "\t\t\tmx_rn = dot(mx_rn, mx_rn) > 0.0 ? normalize(mx_rn) * (dot(mx_vn, interp_normal) < 0.0 ? -1.0 : 1.0) : vec3(0.0);\n"
    "\t\t\tfloat mx_front = smoothstep(0.05, 0.7, -mx_rn.z);\n"
    "\t\t\tmx_up = smoothstep(0.35, 0.9, mx_rn.y);\n"
    "\t\t\tfloat mx_s = (mx_pos.y - u_mx_rleg.x) / max(u_mx_rleg.z - u_mx_rleg.x, 1e-3);\n"
    "\t\t\tfloat mx_boot = u_mx_bodyp.w > 1.5 ? 0.0 : 1.0 - smoothstep(0.32, 0.6, mx_s);\n"
    // (the boots' soles and the toe's bottom edge: a band of grime, its top ragged)
    "\t\t\tmx_sole = u_mx_bodyp.w > 1.5 ? 0.0 : 1.0 - smoothstep(0.0, 0.09, mx_s + 0.06 * (mx_noise(mx_q * 30.0 + 5.0) - 0.5));\n"
    "\t\t\tmx_reach = (u_mx_bodyp.w > 1.5 ? 0.36 : 0.48 + 0.4 * mx_boot) + 0.08 * mx_front + 0.08 * smoothstep(0.2, 0.8, -mx_rn.y) - 0.06 * mx_up;\n"
    "\t\t\tmx_reach = clamp(mx_reach, 0.0, 1.0);\n"
    "\t\t\tmx_base = 0.15;\n"
    "\t\t\tmx_gain = 0.85;\n"
    "\t\t\tmx_cube = 0.1;\n"
    "\t\t\tfloat mx_over = max(u_mx_body - 1.0, 0.0);\n"
    "\t\t\tmx_spread = 1.05 + 1.5 * mx_over;\n"
    "\t\t\tmx_filmk = 0.6;\n"
    "\t\t\tmx_amt = pow(min(u_mx_body, 1.0), 0.75) + 0.5 * mx_over;\n"
    "\t\t\tif (u_mx_bodyp.w > 1.5)\n"
    "\t\t\t\tmx_filmk = 0.35;\n"
    "\t\t} else {\n"
    "\t\thighp vec3 mx_b = (u_mx_tobike * vec4(mx_pos, 1.0)).xyz;\n"
    "\t\tvec3 mx_bn = normalize(u_mx_bikeview * normalize(interp_normal));\n"
    "\t\tfloat mx_hw = u_mx_bodyp.x;\n"
    "\t\tfloat mx_low = 1.0 - smoothstep(-0.05, 0.8, mx_b.y);\n"
    "\t\tfloat mx_df = length(vec2(mx_b.y, mx_b.z - mx_hw));\n"
    "\t\tfloat mx_dr = length(vec2(mx_b.y, mx_b.z + mx_hw));\n"
    "\t\tfloat mx_sprf = (1.0 - smoothstep(0.36, 0.95, mx_df)) * (mx_b.z < mx_hw ? 1.0 : 0.55);\n"
    "\t\tfloat mx_sprr = (1.0 - smoothstep(0.36, 0.85, mx_dr)) * (mx_b.z > -mx_hw ? 1.0 : 0.6);\n"
    "\t\tfloat mx_inner = 1.0 - smoothstep(0.08, 0.3, abs(mx_b.x));\n"
    "\t\tfloat mx_under = smoothstep(0.1, 0.7, -mx_bn.y);\n"
    "\t\tmx_up = smoothstep(0.35, 0.9, mx_bn.y);\n"
    "\t\tfloat mx_ahead = smoothstep(0.3, 0.9, mx_bn.z);\n"
    "\t\tmx_reach = clamp(0.55 * mx_low + 0.55 * max(mx_sprf, mx_sprr) + 0.15 * mx_inner * mx_low, 0.0, 1.0);\n"
    "\t\tmx_reach = clamp(mx_reach * (1.0 + 0.45 * mx_under + 0.15 * mx_ahead - 0.3 * mx_up), 0.0, 1.0);\n"
    "\t\tmx_sq = mx_q * vec3(1.0, 1.0, 0.65);\n"
    "\t\t}\n"
    "\t\thighp vec3 mx_pq = u_mx_bodyp.w > 1.5 ? mx_q * 3.5 : mx_q;\n"
    "\t\tfloat mx_patch = mx_noise(mx_pq * 4.0 + 5.0) * 0.6 + mx_noise(mx_pq * 9.0 + 17.0) * 0.4;\n"
    "\t\tfloat mx_clump = mx_noise(mx_q * 22.0 + 3.0) * 0.55 + mx_noise(mx_q * 51.0 + 9.0) * 0.3 + mx_noise(mx_q * 120.0 + 21.0) * 0.15;\n"
    "\t\tfloat mx_streak = mx_noise(mx_q * vec3(14.0, 1.6, 14.0) + 61.0);\n"
    "\t\tfloat mx_t = mx_amt * mx_gain * (0.25 + mx_reach) + mx_cube * mx_amt * mx_amt * mx_amt - 0.48 + (mx_patch - 0.5) * mx_spread +\n"
    "\t\t             (mx_clump - 0.5) * 0.35;\n"
    "\t\tfloat mx_thick = smoothstep(0.42, 0.6, mx_t) * (u_mx_bodyp.w > 1.5 ? 0.35 : 1.0);\n"
    "\t\tfloat mx_smear = smoothstep(0.16, 0.42, mx_t) * (1.0 - mx_thick);\n"
    "\t\tfloat mx_film = clamp(mx_amt * mx_filmk * (mx_base + 0.7 * mx_reach + 0.25 * mx_up) * (0.6 + 0.8 * mx_streak), 0.0, 1.0);\n"
    // (wear, in place of the round drops of mud there were - the user: those read as polka dots over
    // clean gear; wanted a worn, scuffed boot (photos of a white Fox boot): grime packed into the
    // creases and seams - where the part's normal map turns away from its own blurred self (mip 3) - a
    // mottled dirty wash (soft blotches of a few cm broken by a mm grain), a network of fine scuffs in
    // three sizes (1.3 to 4.5 cm cells; mx_scuff, tuned offline against the photo), and on your boots a
    // band of grime along the sole and the toe's bottom edge. Most where the dirt reaches most; none
    // under the cake.)
    "\t\tfloat mx_gamt = clamp(mx_amt * (0.35 + 0.65 * mx_reach), 0.0, 1.0);\n"
    "\t\tvec3 mx_nf = texture(u_nmap, interp_texcoord).rgb * 2.0 - 1.0;\n"
    "\t\tvec3 mx_nw = texture(u_nmap, interp_texcoord, 3.0).rgb * 2.0 - 1.0;\n"
    "\t\tfloat mx_crease = smoothstep(0.015, 0.12, 1.0 - dot(normalize(mx_nf), normalize(mx_nw)));\n"
    "\t\thighp vec3 mx_fn = cross(dFdx(mx_q), dFdy(mx_q));\n"
    "\t\tmx_fn = dot(mx_fn, mx_fn) > 0.0 ? normalize(mx_fn) : vec3(0.0, 0.0, 1.0);\n"
    "\t\thighp vec3 mx_t1 = normalize(cross(mx_fn, abs(mx_fn.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0)));\n"
    "\t\thighp vec3 mx_t2 = cross(mx_fn, mx_t1);\n"
    "\t\tfloat mx_qfw = length(fwidth(mx_q));\n"
    "\t\tfloat mx_sdens = mx_gamt * (0.35 + 0.6 * smoothstep(0.3, 0.7, mx_noise(mx_q * 6.0 + 11.0)));\n"
    "\t\tvec2 mx_sc = max(max(mx_scuff(mx_q * 22.0, mx_t1, mx_t2, 19.8 * mx_qfw, mx_sdens, 8.0 / 22.0),\n"
    "\t\t                     mx_scuff(mx_q * 40.0 + 17.0, mx_t1, mx_t2, 36.0 * mx_qfw, mx_sdens, 8.0 / 40.0)),\n"
    "\t\t                 mx_scuff(mx_q * 75.0 + 41.0, mx_t1, mx_t2, 67.5 * mx_qfw, mx_sdens, 8.0 / 75.0));\n"
    "\t\tfloat mx_blot = mx_noise(mx_q * 14.0 + 3.0) * 0.6 + mx_noise(mx_q * 33.0 + 8.0) * 0.4;\n"
    "\t\tfloat mx_grain = mx_noise(mx_q * 260.0 + 5.0) * 0.5 + mx_noise(mx_q * 610.0 + 9.0) * 0.5;\n"
    "\t\tmx_grain = 0.5 + (mx_grain - 0.5) * (1.0 - smoothstep(0.3, 0.9, 610.0 * mx_qfw));\n"
    "\t\tfloat mx_mott = clamp(smoothstep(0.35, 0.8, mx_blot) * (0.55 + 0.9 * mx_grain), 0.0, 1.0);\n"
    "\t\tfloat mx_grime = clamp(mx_gamt * max(max(0.75 * mx_crease, 0.85 * mx_sole), 0.2 * mx_mott), 0.0, 0.9) * (1.0 - mx_thick);\n"
    "\t\tfloat mx_wet = clamp(smoothstep(0.45, 0.8, mx_noise(mx_q * 3.0 + 13.0)) * (0.3 + 0.7 * smoothstep(0.6, 0.9, mx_t)) + u_mx_bodyp.y, 0.0, 1.0);\n"
    "\t\tvec3 mx_dust = vec3(0.60, 0.52, 0.41);\n"
    "\t\tvec3 mx_cake = mix(vec3(0.53, 0.43, 0.32), vec3(0.38, 0.29, 0.20), mx_wet * mx_thick);\n"
    "\t\tvec3 mx_spat = mix(vec3(0.50, 0.40, 0.29), vec3(0.34, 0.26, 0.18), max(mx_wet * 0.6, u_mx_bodyp.y));\n"
    "\t\tif (u_mx_bodyp.z > 0.5) {\n"
    "\t\t\tmx_dust = vec3(0.72, 0.73, 0.76);\n"
    "\t\t\tmx_cake = vec3(0.62, 0.64, 0.68);\n"
    "\t\t\tmx_spat = vec3(0.56, 0.57, 0.60);\n"
    "\t\t\tmx_wet *= 0.3;\n"
    "\t\t}\n"
    // (the cake lighter at its edges, where it dried first)
    "\t\tmx_cake = mix(mx_cake * 1.12, mx_cake, smoothstep(0.42, 0.56, mx_t));\n"
    "\t\tvec3 mx_col = mx_dust;\n"
    "\t\tfloat mx_cov = mx_film * 0.62;\n"
    "\t\tmx_col = mix(mx_col, mix(mx_dust, mx_cake, 0.55), mx_smear);\n"
    "\t\tmx_cov = max(mx_cov, 0.8 * mx_smear);\n"
    "\t\tmx_col = mix(mx_col, mx_cake, mx_thick);\n"
    "\t\tmx_cov = max(mx_cov, mx_thick);\n"
    "\t\tmx_col = mix(mx_col, mix(mx_spat, vec3(0.42, 0.39, 0.35), 0.35), mx_grime);\n"
    "\t\tmx_cov = max(mx_cov, mx_grime);\n"
    "\t\tmx_col *= 0.9 + 0.2 * mx_noise(mx_q * 2.0 + 71.0);\n"
    "\t\thighp vec3 mx_gq = mx_q * 340.0 + 41.0;\n"
    "\t\tfloat mx_g = mx_noise(mx_gq);\n"
    "\t\tfloat mx_gfade = (1.0 - smoothstep(0.3, 0.9, length(fwidth(mx_gq)))) * max(max(mx_thick, mx_smear), mx_grime);\n"
    "\t\tmx_col *= 1.0 + mx_gfade * (0.15 * smoothstep(0.72, 0.88, mx_g) - 0.12 * (1.0 - smoothstep(0.12, 0.28, mx_g)));\n"
    // (caked: lumps of about 5 mm over the part's own shape, softened under it, and darker down between them)
    "\t\tvec3 mx_flat = normalize(interp_normal);\n"
    "\t\tvec3 mx_nb = normalize(mix(n, mx_flat, mx_thick * 0.8));\n"
    "\t\thighp float mx_h = (mx_clump * 0.7 + mx_patch * 0.3) * mx_thick * 0.005 * u_mx_metre;\n"
    "\t\thighp vec3 mx_px = dFdx(interp_viewer), mx_py = dFdy(interp_viewer);\n"
    "\t\thighp vec3 mx_r1 = cross(mx_py, mx_nb), mx_r2 = cross(mx_nb, mx_px);\n"
    "\t\thighp float mx_det = dot(mx_px, mx_r1);\n"
    "\t\tfloat mx_bfade = 1.0 - smoothstep(0.25, 0.6, length(fwidth(mx_q * 51.0)));\n"
    "\t\thighp vec3 mx_grad = sign(mx_det) * (dFdx(mx_h) * mx_r1 + dFdy(mx_h) * mx_r2) * mx_bfade;\n"
    "\t\thighp vec3 mx_bumped = abs(mx_det) * mx_nb - mx_grad;\n"
    "\t\tvec3 mx_nm = dot(mx_bumped, mx_bumped) > 0.0 ? normalize(mx_bumped) : mx_nb;\n"
    "\t\tfloat mx_ao = mix(1.0, mix(0.72, 1.0, smoothstep(0.2, 0.8, mx_clump)), mx_thick);\n"
    "\t\tvec3 mx_lit = u_ambient.rgb * mx_ao + u_diffuse.rgb * max(dot(mx_nm, light), 0.0);\n"
    "\t\tvec3 mx_spec = u_diffuse.rgb * (pow(max(dot(reflect(normalize(interp_viewer), mx_nm), light), 0.0), 18.0) * 0.2 * mx_wet * mx_thick);\n"
    "\t\tcolor.rgb = mix(color.rgb, mx_col * mx_lit + mx_spec, mx_cov);\n"
    // (the scuffs over it all but the cake: dark ones with dirt in them, light ones scraped pale)
    "\t\tfloat mx_sk = mx_gamt * (1.0 - mx_thick);\n"
    "\t\tcolor.rgb *= 1.0 - 0.55 * mx_sc.x * mx_sk;\n"
    "\t\tcolor.rgb = mix(color.rgb, mx_lit * vec3(0.86, 0.84, 0.80), 0.45 * mx_sc.y * mx_sk);\n"
    "\t}\n";
// (The game's colours are not linear: mud in its terms.)
constexpr char kMudFragmentApply[] =
    "\tif (u_mx_mud > 0.0) {\n"
    "\t\tvec4 mx_albedo = texture(u_tex, interp_texcoord);\n"
    "\t\tfloat mx_rubber = 1.0 - smoothstep(0.35, 0.55, dot(mx_albedo.rgb, vec3(0.2126, 0.7152, 0.0722)));\n"
    "\t\thighp vec3 mx_q = mx_pos * (13.0 / u_mx_metre);\n"
    "\t\tfloat mx_n = mx_noise(mx_q) * 0.6 + mx_noise(mx_q * 2.4 + 7.0) * 0.4;\n"
    "\t\tfloat mx_edge = 0.75 - 0.6 * u_mx_mud;\n"
    "\t\tfloat mx_cover = mx_rubber * smoothstep(mx_edge, mx_edge + 0.1, mx_n);\n"
    "\t\tmx_cover = max(mx_cover, (1.0 - mx_rubber) * 0.3 * u_mx_mud * smoothstep(0.5, 0.75, mx_n));\n"
    "\t\tvec3 mx_mud = mix(vec3(0.24, 0.18, 0.13), vec3(0.37, 0.29, 0.21), mx_noise(mx_q * 0.45 + 3.0));\n"
    "\t\tvec3 mx_lit = u_ambient.rgb + u_diffuse.rgb * ndl;\n"
    "\t\tvec3 mx_spec = vec3(0.0);\n"
    "\t\tif (u_mx_snow <= 0.0) {\n"
    // Mud as on a real tire (photos: dry dust, caked mud, wet clay). Where on the tire comes first:
    //  - the knobs: lighter than the rubber around them in the tire's own texture (the area around
    //    read 4 mip levels down), the grooves between them darker; the knobs' sides and edges where its
    //    normal map turns away from the tire's own surface;
    //  - with the wheel's shape known (u_mx_hub, lobby_wheels), the sidewall (facing along the axle,
    //    from the facet's own normal in the model) and how far out from the axle (mx_rr: 1 at the tread).
    // Then how thick the mud is there (mx_t): patchy at the size of a hand and in clumps of a few cm,
    // packed into the grooves, thinner on the knob tops, scraped off the knob edges (dark rubber
    // outlining the knobs). On the sidewall a dusting, heaviest by the tread, in streaks out from the axle.
    // Where it's thick: caked mud, the tread's shape under it softened, lumpy (its own bump), darker
    // where it's still moist (a little sheen there) and lighter where it dried; where it's thin, a
    // pale, translucent film of dust over the rubber. A fine grain of grit over all of it, faded out
    // where it would be smaller than a pixel.
    "\t\t\tfloat mx_wide = dot(texture(u_tex, interp_texcoord, 4.0).rgb, vec3(0.2126, 0.7152, 0.0722));\n"
    "\t\t\tfloat mx_lum = dot(mx_albedo.rgb, vec3(0.2126, 0.7152, 0.0722));\n"
    "\t\t\tfloat mx_tire = 1.0 - smoothstep(0.38, 0.58, min(mx_lum, mx_wide + 0.04));\n"
    "\t\t\tfloat mx_top = smoothstep(0.04, 0.16, mx_lum - mx_wide);\n"
    "\t\t\tfloat mx_groove = smoothstep(0.01, 0.08, mx_wide - mx_lum);\n"
    "\t\t\tvec3 mx_flat = normalize(interp_normal);\n"
    "\t\t\tfloat mx_kedge = smoothstep(0.04, 0.25, 1.0 - clamp(dot(n, mx_flat), 0.0, 1.0));\n"
    "\t\t\thighp vec3 mx_d = mx_pos - u_mx_hub.xyz;\n"
    "\t\t\thighp vec3 mx_rad = mx_d - u_mx_axle * dot(mx_d, u_mx_axle);\n"
    "\t\t\thighp float mx_radl = length(mx_rad);\n"
    "\t\t\thighp vec3 mx_fn = cross(dFdx(mx_pos), dFdy(mx_pos));\n"
    "\t\t\tfloat mx_known = u_mx_hub.w > 0.0 ? 1.0 : 0.0;\n"
    "\t\t\tfloat mx_rr = mx_known > 0.5 ? mx_radl / u_mx_hub.w : 1.0;\n"
    "\t\t\tfloat mx_side = mx_known * smoothstep(0.55, 0.85, abs(dot(mx_fn, u_mx_axle)) / (length(mx_fn) + 1e-20));\n"
    "\t\t\thighp vec3 mx_dir = mx_rad / (mx_radl + 1e-6);\n"
    "\t\t\tfloat mx_streak = mx_noise(mx_dir * 22.0 + u_mx_axle * (mx_rr * 3.0)) * 0.65 + mx_noise(mx_dir * 55.0 + u_mx_axle * (mx_rr * 7.0) + 11.0) * 0.35;\n"
    "\t\t\tfloat mx_clump = mx_noise(mx_q * 1.7 + 3.0) * 0.55 + mx_noise(mx_q * 4.3 + 9.0) * 0.3 + mx_noise(mx_q * 11.0 + 21.0) * 0.15;\n"
    "\t\t\tfloat mx_t = u_mx_mud * 1.15 - 0.25 + (mx_n - 0.5) * 0.75 + (mx_clump - 0.5) * 0.55 + 0.3 * mx_groove - 0.25 * mx_kedge;\n"
    "\t\t\tfloat mx_sidet = u_mx_mud * smoothstep(0.66, 0.97, mx_rr) * (0.2 + 0.9 * mx_streak) - 0.12 + (mx_clump - 0.5) * 0.3;\n"
    "\t\t\tmx_t = mix(mx_t, mx_sidet, mx_side);\n"
    "\t\t\tfloat mx_thick = smoothstep(0.42, 0.62, mx_t - 0.15 * mx_top);\n"
    "\t\t\tfloat mx_film = smoothstep(0.0, 0.42, mx_t + 0.1 * mx_top);\n"
    "\t\t\tmx_cover = mx_tire * max(mx_thick, mx_film * 0.6);\n"
    // (the wheel's metal: a light dusting, as before)
    "\t\t\tmx_cover = max(mx_cover, (1.0 - mx_rubber) * 0.3 * u_mx_mud * smoothstep(0.5, 0.75, mx_n));\n"
    "\t\t\tfloat mx_wet = clamp(smoothstep(0.45, 0.8, mx_noise(mx_q * 0.6 + 13.0)) * (0.4 + 0.6 * smoothstep(0.6, 0.9, mx_t)) * (1.0 - 0.7 * mx_top)\n"
    "\t\t\t                     + 0.4 * mx_groove, 0.0, 1.0) * mx_thick;\n"
    "\t\t\tvec3 mx_dust = vec3(0.62, 0.53, 0.42);\n"
    "\t\t\tvec3 mx_cake = mix(vec3(0.53, 0.43, 0.32), vec3(0.40, 0.30, 0.20), mx_wet);\n"
    "\t\t\tmx_mud = mix(mx_dust, mx_cake, mx_thick);\n"
    "\t\t\tfloat mx_tone = mx_noise(mx_q * 0.45 + 3.0);\n"
    "\t\t\tmx_mud *= 0.86 + 0.28 * mx_tone;\n"
    "\t\t\tmx_mud += vec3(0.025, 0.0, -0.02) * (mx_noise(mx_q * 0.3 + 31.0) - 0.5);\n"
    "\t\t\thighp vec3 mx_gq = mx_q * 26.0 + 41.0;\n"
    "\t\t\tfloat mx_g = mx_noise(mx_gq);\n"
    "\t\t\tfloat mx_gfade = 1.0 - smoothstep(0.3, 0.9, length(fwidth(mx_gq)));\n"
    "\t\t\tmx_mud *= 1.0 + mx_gfade * (0.15 * smoothstep(0.72, 0.88, mx_g) - 0.12 * (1.0 - smoothstep(0.12, 0.28, mx_g)));\n"
    "\t\t\tmx_mud *= 1.0 + 0.06 * (mx_noise(mx_q * 11.0 + 51.0) - 0.5) * (1.0 - smoothstep(0.4, 1.0, length(fwidth(mx_q * 11.0))));\n"
    // The caked mud's own shape: lumps (mx_h, about 6 mm, in the view's units) over the tread, its
    // knobs' normal-mapped shape softened under it; a bump from the lumps' slope across the picture
    // (faded out where the lumps are smaller than a few pixels), shaded darker down between them.
    "\t\t\tvec3 mx_nb = normalize(mix(n, mx_flat, mx_thick * 0.75));\n"
    "\t\t\thighp float mx_h = (mx_clump * 0.7 + mx_n * 0.3) * mx_thick * 0.006 * u_mx_metre;\n"
    "\t\t\thighp vec3 mx_px = dFdx(interp_viewer), mx_py = dFdy(interp_viewer);\n"
    "\t\t\thighp vec3 mx_r1 = cross(mx_py, mx_nb), mx_r2 = cross(mx_nb, mx_px);\n"
    "\t\t\thighp float mx_det = dot(mx_px, mx_r1);\n"
    "\t\t\tfloat mx_bfade = 1.0 - smoothstep(0.25, 0.6, length(fwidth(mx_q * 4.3)));\n"
    "\t\t\thighp vec3 mx_grad = sign(mx_det) * (dFdx(mx_h) * mx_r1 + dFdy(mx_h) * mx_r2) * mx_bfade;\n"
    "\t\t\thighp vec3 mx_bumped = abs(mx_det) * mx_nb - mx_grad;\n"
    "\t\t\tvec3 mx_nm = dot(mx_bumped, mx_bumped) > 0.0 ? normalize(mx_bumped) : mx_nb;\n"
    "\t\t\tfloat mx_ao = mix(1.0, mix(0.75, 1.0, smoothstep(0.2, 0.8, mx_clump)) * (1.0 - 0.2 * mx_groove), mx_thick);\n"
    "\t\t\tmx_lit = u_ambient.rgb * mx_ao + u_diffuse.rgb * max(dot(mx_nm, light), 0.0);\n"
    "\t\t\tmx_spec = u_diffuse.rgb * (pow(max(dot(reflect(normalize(interp_viewer), mx_nm), light), 0.0), 18.0) * 0.18 * mx_wet);\n"
    "\t\t}\n"
    "\t\tif (u_mx_snow > 0.0) {\n"
    // Snow: packed into the tread, a grey-white crust - thicker in places, thinner in others, with a
    // fine grain of its own. The tire's own shape keeps it from being one flat coat: the knobs' sides
    // and edges (where its normal map turns the surface away from the tire's own) shed it and show
    // the dark rubber, outlining each knob; and the knobs' shading comes through it (lit by the
    // normal-mapped light, as the rubber was). A dusting on the rim and spokes. No flecks.
    "\t\t\tfloat mx_relief = 1.0 - clamp(dot(n, normalize(interp_normal)), 0.0, 1.0);\n"
    "\t\t\tfloat mx_grain = mx_noise(mx_q * 4.0 + 17.0) * 0.6 + mx_noise(mx_q * 9.0 + 29.0) * 0.4;\n"
    "\t\t\tfloat mx_thick = smoothstep(0.25, 0.75, mx_noise(mx_q * 0.8 + 5.0) * 0.6 + mx_n * 0.4);\n"
    "\t\t\tfloat mx_tex = clamp(dot(mx_albedo.rgb, vec3(0.2126, 0.7152, 0.0722)) * 2.5, 0.0, 1.0);\n"
    "\t\t\tmx_mud = vec3(0.60, 0.62, 0.66) * (0.7 + 0.15 * mx_thick + 0.25 * mx_grain + 0.15 * mx_tex);\n"
    "\t\t\tmx_cover = mx_rubber * (0.4 + 0.42 * mx_thick) * (0.75 + 0.25 * mx_grain) * (1.0 - smoothstep(0.03, 0.2, mx_relief));\n"
    "\t\t\tmx_cover = max(mx_cover, (1.0 - mx_rubber) * 0.25 * smoothstep(0.45, 0.75, mx_n));\n"
    "\t\t}\n"
    "\t\tcolor.rgb = mix(color.rgb, mx_mud * mx_lit + mx_spec, mx_cover);\n"
    "\t}\n";
// WEATHER: the rain's wet shine, in the same shader (after the mud: mud gets wet too), on whatever it
// draws - bikes, riders, their gear - while u_mx_wet is set (PaintWet: while it rains). Darker, cloth
// most of all; a coat of water over it reflecting the overcast sky above and the ground below,
// strongest at a glance (Fresnel), more on the glossy parts (the game's own shininess there: plastic,
// paint, metal) than on cloth; a soft highlight where the sky is brightest; and beads of water over
// the surface, on its own model (they stay put as it moves), faded out where they'd be under a pixel.
constexpr char kWetFragmentDecl[] =
    "uniform float u_mx_wet;\n"
    "uniform float u_mx_shine;\n"
    "uniform vec3 u_mx_sky;\n"
    "uniform vec3 u_mx_ground;\n"
    "uniform vec3 u_mx_up;\n";
constexpr char kWetFragmentApply[] =
    "\tif (u_mx_wet > 0.0) {\n"
    "\t\tvec3 mx_v = normalize(interp_viewer);\n"
    "\t\tvec3 mx_r = reflect(mx_v, n);\n"
    "\t\tfloat mx_gloss = smoothstep(6.0, 40.0, s.a);\n"
    "\t\tfloat mx_f = 0.04 + 0.96 * pow(1.0 - clamp(dot(-mx_v, n), 0.0, 1.0), 5.0);\n"
    "\t\thighp vec3 mx_b = mx_pos * (55.0 / u_mx_metre);\n"
    "\t\tfloat mx_fade = 1.0 - smoothstep(0.35, 0.9, length(fwidth(mx_b)));\n"
    "\t\tfloat mx_bead = smoothstep(0.72, 0.8, mx_noise(mx_b)) * mx_fade;\n"
    "\t\tvec3 mx_env = mix(u_mx_ground, u_mx_sky, smoothstep(-0.35, 0.45, dot(mx_r, u_mx_up)));\n"
    "\t\tcolor.rgb *= 1.0 - u_mx_wet * mix(0.32, 0.12, mx_gloss);\n"
    "\t\tfloat mx_coat = u_mx_wet * u_mx_shine * mix(0.12, 1.0, mx_gloss);\n"
    "\t\tcolor.rgb += mx_env * (mx_f * mx_coat);\n"
    "\t\tcolor.rgb += u_mx_sky * (pow(max(dot(mx_r, light), 0.0), 48.0) * 0.5 * mx_coat);\n"
    "\t\tcolor.rgb += u_mx_sky * (mx_bead * 0.35 * u_mx_wet * u_mx_shine * (0.5 + 0.5 * max(dot(n, u_mx_up), 0.0)));\n"
    "\t}\n";
// EXPERIMENTAL (GRAPHICS > EXPERIMENTAL SETTINGS): the bikes' and riders' own look, in the same shader,
// before the dirt (which goes over it). u_mx_look: x Rider & bike detail, y Realistic sun lighting, z Helmet
// & plastic reflections, w 1 + Sharper bikes at a distance on a bike's part or a rider (PaintModelLook; 0
// everywhere else: the game's own colour untouched). The game's lighting done again, as it does it (in its
// gamma colours), with:
//  - sharper at a distance: its texture read from a sharper mip than the game's (down to 1.5 levels), four
//    times a pixel spread over it (a rotated grid) and averaged, so the extra detail doesn't shimmer - from
//    the 3rd person camera a bike's plastics are small on screen, and their decals went soft;
//  - detail: its texture sharpened against a blurrier mip of itself, its normal map's bumps stronger, and
//    seams, panel edges and folds (where the normal map bends away from its surroundings) shaded darker;
//  - sun: the ambient light shaped - the sky's from above, the sun's bounce off the dirt (warm, dimmer) from
//    below - and the sun a little stronger, its highlights too (the composite warms the sunlit parts and
//    cools the shade, SunLook);
//  - reflections: on glossy parts only (the game's own shininess and specular there: plastic, paint, a
//    helmet's shell - not cloth), the sky and the ground around reflected, strongest at a glance (Fresnel),
//    and a sharp glint of the sun. The sky's colour from the game's own fog (its horizon), the view's up
//    from u_mx_lup.
constexpr char kLookFragmentDecl[] =
    "uniform vec4 u_mx_look;\n"
    "uniform vec3 u_mx_lup;\n";
constexpr char kLookFragmentApply[] =
    "\tif (u_mx_look.w > 0.5) {\n"
    "\t\tvec3 mx_v = normalize(interp_viewer);\n"
    "\t\tfloat mx_lod = -1.5 * (u_mx_look.w - 1.0);\n"
    "\t\tvec3 mx_alb;\n"
    "\t\tif (mx_lod < 0.0) {\n"
    "\t\t\tvec2 mx_px = dFdx(interp_texcoord), mx_py = dFdy(interp_texcoord);\n"
    "\t\t\tmx_alb = 0.25 * (texture(u_tex, interp_texcoord + mx_px * 0.125 + mx_py * 0.375, mx_lod).rgb +\n"
    "\t\t\t                 texture(u_tex, interp_texcoord - mx_px * 0.375 + mx_py * 0.125, mx_lod).rgb +\n"
    "\t\t\t                 texture(u_tex, interp_texcoord + mx_px * 0.375 - mx_py * 0.125, mx_lod).rgb +\n"
    "\t\t\t                 texture(u_tex, interp_texcoord - mx_px * 0.125 - mx_py * 0.375, mx_lod).rgb);\n"
    "\t\t} else {\n"
    "\t\t\tmx_alb = texture(u_tex, interp_texcoord).rgb;\n"
    "\t\t}\n"
    "\t\tvec3 mx_n = n;\n"
    "\t\tfloat mx_cav = 1.0;\n"
    "\t\tif (u_mx_look.x > 0.0) {\n"
    "\t\t\tvec3 mx_soft = texture(u_tex, interp_texcoord, 1.5 + mx_lod).rgb;\n"
    "\t\t\tmx_alb = clamp(mx_alb + (mx_alb - mx_soft) * (0.8 * u_mx_look.x), 0.0, 1.0);\n"
    "\t\t\tvec3 mx_nt = texture(u_nmap, interp_texcoord, mx_lod).rgb * 2.0 - 1.0;\n"
    "\t\t\tvec3 mx_nw = texture(u_nmap, interp_texcoord, 3.0).rgb * 2.0 - 1.0;\n"
    "\t\t\tvec3 mx_nb = normalize(m * vec3(mx_nt.xy * (1.0 + 1.2 * u_mx_look.x), mx_nt.z));\n"
    "\t\t\tmx_n = dot(mx_nb, mx_nb) > 0.0 ? mx_nb : n;\n"
    "\t\t\tfloat mx_bend = 1.0 - clamp(dot(normalize(mx_nt), normalize(mx_nw)), 0.0, 1.0);\n"
    "\t\t\tmx_cav = 1.0 - u_mx_look.x * 0.35 * smoothstep(0.01, 0.2, mx_bend);\n"
    "\t\t}\n"
    "\t\tfloat mx_dl = dot(mx_n, light);\n"
    "\t\tfloat mx_ndl = max(mx_dl, 0.0);\n"
    "\t\tvec3 mx_amb = u_ambient.rgb;\n"
    "\t\tfloat mx_day = clamp(dot(u_ambient.rgb + u_diffuse.rgb, vec3(0.3333)), 0.03, 1.0);\n"
    "\t\tvec3 mx_horiz = mix(vec3(0.70, 0.78, 0.88) * mx_day, u_fog_color, 0.5);\n"
    "\t\tvec3 mx_zen = mx_horiz * vec3(0.78, 0.88, 1.1);\n"
    "\t\tvec3 mx_gnd = (u_ambient.rgb + u_diffuse.rgb * 0.5) * vec3(0.55, 0.45, 0.35);\n"
    "\t\tif (u_mx_look.y > 0.0) {\n"
    "\t\t\tvec3 mx_skyt = mix(vec3(1.0), mx_zen / max(dot(mx_zen, vec3(0.3333)), 0.02), 0.5);\n"
    "\t\t\tvec3 mx_hemi = mix(vec3(1.15, 0.95, 0.75) * 0.6, mx_skyt * 1.12, smoothstep(-0.8, 0.9, dot(mx_n, u_mx_lup)));\n"
    "\t\t\tmx_amb = mix(mx_amb, u_ambient.rgb * mx_hemi * 0.85, u_mx_look.y);\n"
    "\t\t\tmx_ndl *= 1.0 + 0.15 * u_mx_look.y;\n"
    "\t\t}\n"
    "\t\tvec3 mx_r = reflect(mx_v, mx_n);\n"
    "\t\tfloat mx_rdl = mx_dl > 0.0 ? max(dot(mx_r, light), 0.0) : 0.0;\n"
    "\t\tvec3 mx_col = mx_alb * (mx_amb * mx_cav + u_diffuse.rgb * mx_ndl * mix(1.0, mx_cav, 0.4)) +\n"
    "\t\t              s.rgb * pow(mx_rdl, s.a) * (1.0 + 0.5 * u_mx_look.y);\n"
    "\t\tif (u_mx_look.z > 0.0) {\n"
    "\t\t\tfloat mx_gloss = smoothstep(6.0, 40.0, s.a) * smoothstep(0.03, 0.3, max(s.r, max(s.g, s.b)));\n"
    "\t\t\tfloat mx_ry = dot(mx_r, u_mx_lup);\n"
    "\t\t\tvec3 mx_env = mix(mx_gnd, mix(mx_horiz * 1.1, mx_zen, smoothstep(0.0, 0.7, mx_ry)), smoothstep(-0.05, 0.05, mx_ry));\n"
    "\t\t\tfloat mx_fr = 0.05 + 0.95 * pow(1.0 - clamp(dot(-mx_v, mx_n), 0.0, 1.0), 5.0);\n"
    "\t\t\tfloat mx_k = u_mx_look.z * mx_gloss;\n"
    "\t\t\tmx_col = mix(mx_col, mx_env, clamp(mx_fr * mx_k * 1.4, 0.0, 0.85));\n"
    "\t\t\tmx_col += u_diffuse.rgb * ((pow(mx_rdl, 600.0) * 3.0 + pow(mx_rdl, 60.0) * 0.25) * mx_k);\n"
    "\t\t}\n"
    "\t\tcolor.rgb = mx_col;\n"
    "\t\tn = mx_n;\n"
    "\t}\n";
bool g_loggedMudShader[2] = { false, false };
bool g_loggedWetShader = false;
bool g_loggedLookShader = false;
bool g_loggedShadowShortcut = false;

// Whether the changed source compiles (on a shader of our own; the game's is untouched until then).
bool CompilesAs(GLenum type, const std::string& source)
{
    using PFN_CreateShader = GLuint(APIENTRY*)(GLenum);
    using PFN_CompileShader = void(APIENTRY*)(GLuint);
    using PFN_GetShaderiv = void(APIENTRY*)(GLuint, GLenum, GLint*);
    using PFN_DeleteShader = void(APIENTRY*)(GLuint);
    static const auto create = reinterpret_cast<PFN_CreateShader>(GetRealGLFunction("glCreateShader"));
    static const auto compile = reinterpret_cast<PFN_CompileShader>(GetRealGLFunction("glCompileShader"));
    static const auto get = reinterpret_cast<PFN_GetShaderiv>(GetRealGLFunction("glGetShaderiv"));
    static const auto remove = reinterpret_cast<PFN_DeleteShader>(GetRealGLFunction("glDeleteShader"));
    if (!create || !compile || !get || !remove || !real_glShaderSource)
        return false;
    const GLuint test = create(type);
    if (!test)
        return false;
    const GLchar* text = source.c_str();
    real_glShaderSource(test, 1, &text, nullptr);
    compile(test);
    GLint ok = 0;
    get(test, 0x8B81 /* GL_COMPILE_STATUS */, &ok);
    // (why not, in the log: the first few)
    static int told = 0;
    if (!ok && told < 6) {
        using PFN_GetShaderInfoLog = void(APIENTRY*)(GLuint, GLsizei, GLsizei*, GLchar*);
        static const auto info = reinterpret_cast<PFN_GetShaderInfoLog>(GetRealGLFunction("glGetShaderInfoLog"));
        if (info) {
            ++told;
            char text[1024] = {};
            info(test, sizeof text - 1, nullptr, text);
            Log("shader change didn't compile: %.900s", text);
        }
    }
    remove(test);
    return ok != 0;
}

// The bike shaders, changed for the tire dirt (empty: not one of them, or it didn't compile).
std::string MudShader(GLuint shader, const std::string& source)
{
    const bool vertex = source.find("u_bone_t") != std::string::npos && source.find("vattr_position") != std::string::npos &&
                        source.find("interp_texcoord = vattr_texcoord;") != std::string::npos &&
                        source.find("out vec2 interp_texcoord;") != std::string::npos;
    const bool fragment = source.find("uniform sampler2D u_tex, u_nmap, u_smap;") != std::string::npos &&
                          source.find("z = gl_FragCoord.z / gl_FragCoord.w;") != std::string::npos &&
                          source.find("out vec4 f_fragcolor;") != std::string::npos &&
                          source.find("ndl = dot(n, light);") != std::string::npos;
    if (!vertex && !fragment)
        return std::string();
    std::string changed = source;
    if (vertex) {
        changed.insert(changed.find("out vec2 interp_texcoord;") + strlen("out vec2 interp_texcoord;") + 1, kMudVertexDecl);
        const size_t at = changed.find("interp_texcoord = vattr_texcoord;");
        changed.insert(at + strlen("interp_texcoord = vattr_texcoord;"), "\n\tmx_pos = vattr_position;\n\tmx_flw = vec3(0.0);\n\tmx_flwv = vec3(0.0, 0.0, 1.0);");
        // (the jersey flow in the skinning, when the shader has the game's: else its outputs stay none)
        const size_t skinned = changed.find("\tinterp_viewer = vec3(u_modelview * vec4(sum_v, 1.0));");
        if (skinned != std::string::npos && changed.find("vattr_bones") != std::string::npos &&
            changed.find("vattr_weights") != std::string::npos && changed.find("mvrot") != std::string::npos) {
            std::string flowed = changed;
            flowed.insert(skinned, std::string(kUntuckVertexApply) + kFlowVertexApply + kUntuckThighApply);
            const bool flowOk = CompilesAs(0x8B31 /* GL_VERTEX_SHADER */, flowed);
            static bool loggedFlow = false;
            if (!loggedFlow) {
                loggedFlow = true;
                Log("experimental: the riders' vertex shader %s", flowOk ? "carries the jersey flow" : "didn't compile with the jersey flow: left out");
            }
            if (flowOk)
                changed.swap(flowed);
            // (The fingers: tried on their own, or a driver that didn't like them would lose the jersey as well.)
            std::string fingered = changed;
            fingered.insert(fingered.find("\tinterp_viewer = vec3(u_modelview * vec4(sum_v, 1.0));"), kFingerVertexApply);
            const bool fingersOk = fingered.find("vattr_tangent") != std::string::npos && fingered.find("sum_t") != std::string::npos &&
                                   CompilesAs(0x8B31 /* GL_VERTEX_SHADER */, fingered);
            static bool loggedFingers = false;
            if (!loggedFingers) {
                loggedFingers = true;
                Log("tear-off: the riders' vertex shader %s", fingersOk ? "carries the fingers" : "didn't compile with the fingers: left out");
            }
            if (fingersOk)
                changed.swap(fingered);
        }
    } else {
        changed.insert(changed.find("out vec4 f_fragcolor;") + strlen("out vec4 f_fragcolor;") + 1, kMudFragmentDecl);
        const size_t normalAt = changed.find("\tn = normalize(m * n);");
        if (normalAt != std::string::npos)
            changed.insert(normalAt + strlen("\tn = normalize(m * n);"), kFlowFragmentApply);
        changed.insert(changed.find("\tz = gl_FragCoord.z / gl_FragCoord.w;"), std::string(kArmFragmentApply) + kBodyFragmentApply + kMudFragmentApply);
        // Drawn into the shadow map (u_mx_shadow: 1 only while the mod draws it there, ShadowPassFlag -
        // not gl_FragCoord.w == 1, the sun's projection's, which a sliver of the view a foot from the
        // camera has too: your bars, your arms), only its depth and its cut-out count: the game's own test, then nothing more. The rest - the
        // normal map, the lighting, the mud, the wet shine - ran for every texel of the shadow map that
        // every bike, rider and piece of scenery drawn with this shader covered: up to ~3-4 ms of the
        // GPU's frame at a gate, for nothing (the shadow map has no colour). The cut-out the same: the
        // game's color.a is u_ambient.a times the texture's alpha by then.
        // (Tests: MXCAM_TEST_FULL_SHADOW_SHADER - the whole shader in the shadow map again, to compare.)
        static const bool fullShadow = GetEnvironmentVariableA("MXCAM_TEST_FULL_SHADOW_SHADER", nullptr, 0) > 0;
        const size_t lightAt = changed.find("\tlight = u_light_position;");
        if (!fullShadow && lightAt != std::string::npos) {
            // (Its lines end either way, \n or \r\n: the alpha test is "if (color.a < 0.75)", then only
            // spaces and line ends, then "discard;".)
            bool alphaTest = false;
            const size_t test = source.find("if (color.a < 0.75)");
            if (test != std::string::npos) {
                const size_t next = source.find_first_not_of(" \t\r\n", test + strlen("if (color.a < 0.75)"));
                alphaTest = next != std::string::npos && source.compare(next, strlen("discard;"), "discard;") == 0;
            }
            const bool cutOut = source.find("\tcolor = u_ambient;") != std::string::npos &&
                                source.find("\tcolor *= texture(u_tex, interp_texcoord);") != std::string::npos && alphaTest &&
                                source.find("discard", source.find("discard") + 1) == std::string::npos;  // (that one alone)
            const bool plain = source.find("discard") == std::string::npos;
            if (cutOut || plain) {
                changed.insert(lightAt, cutOut ? "\tif (u_mx_shadow > 0.5) {\n"
                                                 "\t\tif (u_ambient.a * texture(u_tex, interp_texcoord).a < 0.75)\n"
                                                 "\t\t\tdiscard;\n"
                                                 "\t\treturn;\n"
                                                 "\t}\n"
                                               : "\tif (u_mx_shadow > 0.5)\n\t\treturn;\n");
                changed.insert(changed.find("out vec4 f_fragcolor;") + strlen("out vec4 f_fragcolor;") + 1,
                               "uniform float u_mx_shadow;\n");  // (1 only while the mod draws it into the shadow map)
                if (!g_loggedShadowShortcut) {
                    g_loggedShadowShortcut = true;
                    Log("postfx: shadow map: the bike shader stops after its cut-out test in the shadow map (%s)",
                        cutOut ? "the game's alpha test kept" : "no alpha test in it");
                }
            }
        }
    }
    using PFN_GetShaderiv = void(APIENTRY*)(GLuint, GLenum, GLint*);
    static const auto get = reinterpret_cast<PFN_GetShaderiv>(GetRealGLFunction("glGetShaderiv"));
    GLint type = vertex ? 0x8B31 : 0x8B30;  // GL_VERTEX_SHADER / GL_FRAGMENT_SHADER
    if (get)
        get(shader, 0x8B4F /* GL_SHADER_TYPE */, &type);
    // The rain's wet shine too, in a fragment shader with what it needs (the viewer, the game's
    // shininess): tried first; if that doesn't compile, the mud alone.
    if (!vertex && source.find("in vec3 interp_normal, interp_tangent, interp_viewer;") != std::string::npos &&
        source.find("s.a = s.a * 128.0 + 0.125;") != std::string::npos) {
        std::string wet = changed;
        wet.insert(wet.find("out vec4 f_fragcolor;") + strlen("out vec4 f_fragcolor;") + 1, kWetFragmentDecl);
        wet.insert(wet.find("\tz = gl_FragCoord.z / gl_FragCoord.w;"), kWetFragmentApply);
        // (The experimental look too, before the dirt: tried first; if that doesn't compile, without it.)
        if (source.find("uniform vec3 u_fog_color;") != std::string::npos && source.find("\tm[2] = n;") != std::string::npos &&
            wet.find("\tif (u_mx_armfade > 0.0") != std::string::npos) {
            std::string look = wet;
            look.insert(look.find("out vec4 f_fragcolor;") + strlen("out vec4 f_fragcolor;") + 1, kLookFragmentDecl);
            look.insert(look.find("\tif (u_mx_armfade > 0.0"), kLookFragmentApply);
            const bool lookOk = CompilesAs(static_cast<GLenum>(type), look);
            if (!g_loggedLookShader) {
                g_loggedLookShader = true;
                Log("experimental: the bike's fragment shader %s", lookOk ? "carries the rider & bike look (detail, sun, reflections)"
                                                                          : "didn't compile with the rider & bike look: left without it");
            }
            if (lookOk)
                wet.swap(look);
        }
        const bool wetOk = CompilesAs(static_cast<GLenum>(type), wet);
        if (!g_loggedWetShader) {
            g_loggedWetShader = true;
            Log("rain: the bike's fragment shader %s", wetOk ? "carries the wet shine (bikes, riders and gear in the rain)"
                                                             : "didn't compile with the wet shine: the mud alone, no wet shine");
        }
        if (wetOk) {
            if (!g_loggedMudShader[1]) {
                g_loggedMudShader[1] = true;
                Log("tire dirt: the bike's fragment shader carries the tire dirt and the bike dirt (drawn on your tires and bike themselves)");
            }
            return wet;
        }
    }
    const bool ok = CompilesAs(static_cast<GLenum>(type), changed);
    bool& logged = g_loggedMudShader[vertex ? 0 : 1];
    if (!logged) {
        logged = true;
        Log("tire dirt: the bike's %s shader %s", vertex ? "vertex" : "fragment",
            ok ? "carries the tire dirt and the bike dirt (drawn on your tires and bike themselves)"
               : "didn't compile changed: left as it was, no tire dirt or bike dirt");
    }
    return ok ? changed : std::string();
}

void APIENTRY Wrap_glShaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths)
{
    if (strings && count > 0) {
        std::string source;
        for (GLsizei i = 0; i < count; ++i)
            if (strings[i])
                source.append(strings[i], lengths && lengths[i] >= 0 ? static_cast<size_t>(lengths[i]) : strlen(strings[i]));
        const std::string changed = MudShader(shader, source);
        if (!changed.empty()) {
            const GLchar* text = changed.c_str();
            real_glShaderSource(shader, 1, &text, nullptr);
            return;
        }
    }
    if (GetConfig().dumpShaders && strings && count > 0) {
        wchar_t path[1024];
        swprintf_s(path, L"%sMXS_REMASTERED_shaders", LogDirectory());
        CreateDirectoryW(path, nullptr);
        swprintf_s(path, L"%sMXS_REMASTERED_shaders\\shader_%u.glsl", LogDirectory(), shader);
        if (FILE* file = _wfsopen(path, L"wb", _SH_DENYWR)) {
            for (GLsizei i = 0; i < count; ++i) {
                if (!strings[i])
                    continue;
                const size_t length = lengths && lengths[i] >= 0 ? static_cast<size_t>(lengths[i]) : strlen(strings[i]);
                fwrite(strings[i], 1, length, file);
            }
            fclose(file);
            Log("shaders: wrote shader %u's source to MXS_REMASTERED_shaders", shader);
        }
    }
    real_glShaderSource(shader, count, strings, lengths);
}

// ---- Tracking for the shadow casters' batch ---------------------------------------------------
void APIENTRY Wrap_glActiveTexture(GLenum texture)
{
    g_activeUnit = static_cast<int>(texture - kTexture0Unit);
    real_glActiveTexture(texture);
}

// A buffer rewritten in two or more frames holds streamed geometry: what it held at a draw call may
// be gone by the end of the frame, so its draws are cast at once, not held back.
void NoteBufferUpdate(GLenum target)
{
    GLuint buffer = 0;
    if (target == kArrayBufferTarget) {
        buffer = g_arrayBuffer;
    } else if (target == kElementArrayBuffer) {
        const auto found = g_elementBuffers.find(g_vao);
        buffer = found != g_elementBuffers.end() ? found->second : 0;
    }
    if (!buffer)
        return;
    BufferUpdates& u = g_bufferUpdates[buffer];
    if (u.frames < 2)
        ++g_bufferEpoch;  // (not streamed until now: what was measured from it, or whether it is, may change)
    if (u.lastFrame != g_frameNumber) {
        u.lastFrame = g_frameNumber;
        ++u.frames;
    }
}

std::unordered_map<GLuint, unsigned> g_bufferGeneration;  // buffer -> times its contents were given (or it was deleted)
std::unordered_map<GLuint, unsigned> g_vaoGeneration;     // vertex array -> times it was deleted or re-pointed

void NoteBufferContents(GLenum target)
{
    GLuint buffer = 0;
    if (target == kArrayBufferTarget) {
        buffer = g_arrayBuffer;
    } else if (target == kElementArrayBuffer) {
        const auto found = g_elementBuffers.find(g_vao);
        buffer = found != g_elementBuffers.end() ? found->second : 0;
    }
    if (buffer)
        ++g_bufferGeneration[buffer];
}

bool Streamed(GLuint buffer);
// The buffers held-back see-through draws of streamed geometry read from (KeepSeeThrough): before the
// game writes one of them afresh, those draws are drawn for their depth (FlushSeeThroughDepth) while
// their geometry is still there.
std::vector<GLuint> g_seeThroughPending;
std::vector<GLuint> g_seeThroughPendingArrays;  // (and their vertex arrays: flushed before one is changed too)
void BeforeVertexArrayChange()
{
    if (!g_seeThroughPendingArrays.empty() &&
        std::find(g_seeThroughPendingArrays.begin(), g_seeThroughPendingArrays.end(), g_vao) != g_seeThroughPendingArrays.end())
        FlushSeeThroughDepth();
}
void BeforeBufferWrite(GLenum target)
{
    if (g_seeThroughPending.empty())
        return;
    GLuint buffer = 0;
    if (target == kArrayBufferTarget) {
        buffer = g_arrayBuffer;
    } else if (target == kElementArrayBuffer) {
        const auto found = g_elementBuffers.find(g_vao);
        buffer = found != g_elementBuffers.end() ? found->second : 0;
    }
    if (buffer && std::find(g_seeThroughPending.begin(), g_seeThroughPending.end(), buffer) != g_seeThroughPending.end())
        FlushSeeThroughDepth();
}

// (F10 dump: an array buffer's upload, with its first values - a streamed one each frame is
// particles, text or the like, and its first values show its layout.)
void DumpBufferUpload(const char* call, GLenum target, ptrdiff_t offset, ptrdiff_t size, const void* data, GLenum usage)
{
    if (!IsDumping() || target != kArrayBufferTarget)
        return;
    char values[256] = "";
    if (data && size >= 4) {
        const float* f = static_cast<const float*>(data);
        const int n = static_cast<int>(std::min<ptrdiff_t>(size / 4, 12));
        int used = 0;
        for (int k = 0; k < n && used < static_cast<int>(sizeof values) - 16; ++k)
            used += snprintf(values + used, sizeof values - used, "%s%.3f", k ? " " : "", f[k]);
    }
    DumpCall("%s buffer=%u offset=%td size=%td usage=0x%X [%s]", call, g_arrayBuffer, offset, size, usage, values);
}

// ---- What the game streams, as it gave it ------------------------------------------------------
// A buffer the game writes afresh every frame (Streamed: a track's crowd, its trees' billboards) can't
// be read back from the driver without waiting for it. What the game hands over is kept here instead,
// as it hands it over (bytes it never gave - a buffer made empty, then filled in part - aren't known):
// see-through draws of it are measured from this (FarAndShortSeeThrough).
struct StreamCopy {
    std::vector<unsigned char> bytes;
    size_t known[2] = { 0, 0 };  // the bytes known to be as given: [known[0], known[1])
};
std::unordered_map<GLuint, StreamCopy> g_streamCopies;
unsigned g_streamCopiesEpoch = 0;  // (counted up whenever one is let go: FarAndShortSeeThrough keeps pointers to them)
GLuint TargetBuffer(GLenum target)
{
    if (target == kArrayBufferTarget)
        return g_arrayBuffer;
    if (target == kElementArrayBuffer) {
        const auto found = g_elementBuffers.find(g_vao);
        return found != g_elementBuffers.end() ? found->second : 0;
    }
    return 0;
}
bool Streamed(GLuint buffer);
void KeepStreamCopy(GLenum target, ptrdiff_t offset, ptrdiff_t size, const void* data, bool whole)
{
    const GLuint buffer = TargetBuffer(target);
    if (!buffer || size < 0 || offset < 0)
        return;
    if (!Streamed(buffer)) {
        if (g_streamCopies.erase(buffer))  // (not rewritten every frame (yet): read back once when needed instead)
            ++g_streamCopiesEpoch;
        return;
    }
    const auto [entry, made] = g_streamCopies.try_emplace(buffer);
    if (made)
        ++g_streamCopiesEpoch;  // (a new one: FarAndShortSeeThrough looks again)
    StreamCopy& copy = entry->second;
    const size_t at = static_cast<size_t>(offset), n = static_cast<size_t>(size);
    if (whole) {
        copy.bytes.resize(n);
        copy.known[0] = copy.known[1] = 0;
    }
    if (!data || at + n > copy.bytes.size() || n == 0)
        return;
    std::memcpy(copy.bytes.data() + at, data, n);
    if (copy.known[0] == copy.known[1] || at > copy.known[1] || at + n < copy.known[0]) {
        copy.known[0] = at;  // (not touching what was known: only this piece is)
        copy.known[1] = at + n;
    } else {
        copy.known[0] = std::min(copy.known[0], at);
        copy.known[1] = std::max(copy.known[1], at + n);
    }
}

void APIENTRY Wrap_glBufferData(GLenum target, ptrdiff_t size, const void* data, GLenum usage)
{
    DumpBufferUpload("glBufferData", target, 0, size, data, usage);
    NoteBufferUpdate(target);
    NoteBufferContents(target);
    BeforeBufferWrite(target);
    KeepStreamCopy(target, 0, size, data, true);
    real_glBufferData(target, size, data, usage);
}

void APIENTRY Wrap_glVertexAttrib4f(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    if (index < static_cast<GLuint>(kConstAttribs)) {
        GLfloat* a = g_constAttrib[index];
        a[0] = x;
        a[1] = y;
        a[2] = z;
        a[3] = w;
        if (!(g_constAttribSet & (1u << index))) {
            g_constAttribSet |= 1u << index;
            Log("proc: the game gives vertex attribute %u a constant value (%.3f %.3f %.3f %.3f): kept with each "
                "shadow caster held back", index, x, y, z, w);
        }
    }
    real_glVertexAttrib4f(index, x, y, z, w);
}

void APIENTRY Wrap_glBufferSubData(GLenum target, ptrdiff_t offset, ptrdiff_t size, const void* data)
{
    DumpBufferUpload("glBufferSubData", target, offset, size, data, 0);
    NoteBufferUpdate(target);
    NoteBufferContents(target);
    BeforeBufferWrite(target);
    KeepStreamCopy(target, offset, size, data, false);
    real_glBufferSubData(target, offset, size, data);
}

void APIENTRY Wrap_glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride,
                                         const void* pointer)
{
    if (IsDumping())
        DumpCall("glVertexAttribPointer index=%u size=%d type=0x%X normalized=%d stride=%d offset=%p buffer=%u vertexArray=%u",
                 index, size, type, normalized, stride, pointer, g_arrayBuffer, g_vao);
    if (g_vao) {
        std::vector<GLuint>& buffers = g_vaoArrayBuffers[g_vao];
        if (std::find(buffers.begin(), buffers.end(), g_arrayBuffer) == buffers.end()) {
            buffers.push_back(g_arrayBuffer);
            ++g_vaoEpoch[g_vao];
        }
        if (index < 16) {
            AttribPointer& a = g_vaoAttribs[static_cast<unsigned long long>(g_vao) << 4 | index];
            if (a.buffer != g_arrayBuffer || a.offset != reinterpret_cast<uintptr_t>(pointer) || a.stride != stride || a.size != size)
                BeforeVertexArrayChange();
            if (a.buffer != g_arrayBuffer || a.offset != reinterpret_cast<uintptr_t>(pointer) || a.stride != stride || a.size != size ||
                a.type != type)
                ++g_vaoEpoch[g_vao];
            if (a.buffer != g_arrayBuffer || a.offset != reinterpret_cast<uintptr_t>(pointer)) {
                ++g_vaoGeneration[g_vao];
                g_vaoChangedFrame[g_vao] = g_frameNumber;
            }
            a.buffer = g_arrayBuffer;
            a.size = size;
            a.type = type;
            a.stride = stride;
            a.offset = reinterpret_cast<uintptr_t>(pointer);
        }
    }
    real_glVertexAttribPointer(index, size, type, normalized, stride, pointer);
}

// A kept wheel's draw call (KeepOrCastWheels) can't outlive its vertex array or buffers.
void DropKeptWheels(GLsizei count, const GLuint* names, bool vertexArrays)
{
    if (count <= 0 || !names)
        return;
    for (KeptWheel& kept : g_keptWheels) {
        if (!kept.valid)
            continue;
        for (GLsizei n = 0; n < count && kept.valid; ++n) {
            if (names[n] == 0)
                continue;
            if (vertexArrays ? names[n] == kept.caster.vao
                             : std::find(kept.buffers.begin(), kept.buffers.end(), names[n]) != kept.buffers.end())
                kept.valid = false;
        }
    }
    for (KeptRiderPiece& piece : g_riderPieces) {
        for (GLsizei n = 0; n < count && piece.used; ++n) {
            if (names[n] == 0)
                continue;
            if (vertexArrays ? names[n] == piece.caster.vao
                             : std::find(piece.buffers.begin(), piece.buffers.end(), names[n]) != piece.buffers.end())
                piece.used = false;
        }
    }
    for (RiddenPart& part : g_riddenParts) {
        for (GLsizei n = 0; n < count && part.used; ++n) {
            if (names[n] == 0)
                continue;
            if (vertexArrays ? names[n] == part.caster.vao
                             : std::find(part.buffers.begin(), part.buffers.end(), names[n]) != part.buffers.end())
                part.used = false;
        }
    }
}

void APIENTRY Wrap_glDeleteBuffers(GLsizei count, const GLuint* names)
{
    DropKeptWheels(count, names, false);
    for (GLsizei n = 0; names && n < count; ++n) {
        ++g_bufferGeneration[names[n]];  // (its name may be given out again: what was read back from it is old)
        g_bufferUpdates.erase(names[n]);  // (and filled once more then: not something rewritten while running)
        if (g_streamCopies.erase(names[n]))
            ++g_streamCopiesEpoch;
    }
    ++g_bufferEpoch;
    real_glDeleteBuffers(count, names);
}

void APIENTRY Wrap_glDeleteVertexArrays(GLsizei count, const GLuint* names)
{
    DropKeptWheels(count, names, true);
    for (GLsizei n = 0; names && n < count; ++n) {
        ++g_vaoGeneration[names[n]];
        ++g_vaoEpoch[names[n]];
        g_vaoArrayBuffers.erase(names[n]);
        for (unsigned index = 0; index < 16; ++index)
            g_vaoAttribs.erase(static_cast<unsigned long long>(names[n]) << 4 | index);
    }
    real_glDeleteVertexArrays(count, names);
}

struct ProcWrapper {
    const char* name;
    void*       wrapper;
    void**      realSlot;
};

#define MXCAM_WRAP(fn) { #fn, reinterpret_cast<void*>(&Wrap_##fn), reinterpret_cast<void**>(&real_##fn) }

const ProcWrapper kWrappers[] = {
    MXCAM_WRAP(glUseProgram),              MXCAM_WRAP(glUseProgramObjectARB),
    MXCAM_WRAP(glGetUniformLocation),      MXCAM_WRAP(glGetUniformLocationARB),
    MXCAM_WRAP(glUniformMatrix4fv),        MXCAM_WRAP(glUniformMatrix4fvARB),
    MXCAM_WRAP(glProgramUniformMatrix4fv),
    MXCAM_WRAP(glUniform4fv),              MXCAM_WRAP(glUniform4fvARB),
    MXCAM_WRAP(glUniform3fv),              MXCAM_WRAP(glUniform3fvARB),
    MXCAM_WRAP(glUniformMatrix3fv),        MXCAM_WRAP(glUniformMatrix3fvARB),
    MXCAM_WRAP(glUniform2fv),              MXCAM_WRAP(glUniform1f),
    MXCAM_WRAP(glUniform1i),
    MXCAM_WRAP(glDrawRangeElements),
    MXCAM_WRAP(glBindVertexArray),         MXCAM_WRAP(glBindBuffer),
    MXCAM_WRAP(glSamplerParameteri),       MXCAM_WRAP(glSamplerParameterf),
    MXCAM_WRAP(glDeleteSamplers),          MXCAM_WRAP(glShaderSource),
    MXCAM_WRAP(glActiveTexture),           MXCAM_WRAP(glBufferData),
    MXCAM_WRAP(glBufferSubData),           MXCAM_WRAP(glVertexAttribPointer),
    MXCAM_WRAP(glVertexAttrib4f),
    MXCAM_WRAP(glDeleteBuffers),           MXCAM_WRAP(glDeleteVertexArrays),
};

}  // namespace

void* WrapProc(const char* name, void* real)
{
    // wglGetProcAddress only takes names, but guard against an ordinal-style pointer anyway.
    if (reinterpret_cast<ULONG_PTR>(name) <= 0xFFFF)
        return real;

    const ProcWrapper* match = nullptr;
    for (const ProcWrapper& w : kWrappers) {
        if (strcmp(w.name, name) == 0) {
            match = &w;
            break;
        }
    }

    AcquireSRWLockExclusive(&g_lock);
    const bool firstTime = g_fetched.insert(name).second;
    ReleaseSRWLockExclusive(&g_lock);
    if (firstTime)
        Log("proc: %s%s", name, !real ? " (not available)" : match ? " (wrapped)" : "");

    if (!match || !real)
        return real;
    *match->realSlot = real;
    return match->wrapper;
}

// ---- F11: what's drawn around the figures with bones (the flaggers and their flags) -----------------
// For the racing flags: on the frame after F11, every draw near a figure drawn with bones - its own
// pieces (by their bones) and anything else within reach of it - with its textures, and each texture's
// colours read back once at the frame's end: MXS_REMASTERED_flags.txt. Nothing at all on other frames.
struct FlagReportDraw {
    GLuint program = 0, vao = 0, tex0 = 0, tex1 = 0;
    int    count = 0, bones = 0;
    bool   skinned = false;
    double pos[3] = {};   // world: the bones' middle (skinned), else the model's origin
    float  sig[3] = {};   // (skinned: its first bone's place, the same for a figure's every piece)
};
std::vector<FlagReportDraw> g_flagReportDraws;
unsigned g_flagReportFrame = 0;  // the frame to look at (0: none)

void NoteFlagReportDraw()
{
    if (g_flagReportFrame != g_frameNumber || g_flagReportDraws.size() >= 8192)
        return;
    FlagReportDraw d;
    d.program = g_program;
    d.vao = g_vao;
    d.tex0 = g_boundTextures[0];
    d.tex1 = g_boundTextures[1];
    const SkinnedProgram* skin = FindSkinned(g_program);
    if (skin && skin->bones > 0 && skin->positions >= skin->bones) {
        d.skinned = true;
        d.bones = skin->bones;
        for (int b = 0; b < skin->bones; ++b)
            for (int k = 0; k < 3; ++k)
                d.pos[k] += skin->position[b * 3 + k] / skin->bones;
        std::copy(skin->position, skin->position + 3, d.sig);
    } else {
        const auto mv = g_programModelview.find(g_program);
        if (mv == g_programModelview.end() || mv->second.frame != g_frameNumber || mv->second.kind != ModelviewKind::Scene ||
            !g_haveLobbyView)
            return;
        double inverse[16], raw[16], model[16];
        for (int k = 0; k < 16; ++k)
            raw[k] = mv->second.raw[k];
        if (!WatchInverse(g_lobbyView, inverse))
            return;
        WatchMul(inverse, raw, model);
        for (int k = 0; k < 3; ++k)
            d.pos[k] = model[12 + k];
    }
    g_flagReportDraws.push_back(d);
}

void NoteFlagReportCount(int count)
{
    if (g_flagReportFrame == g_frameNumber && !g_flagReportDraws.empty())
        g_flagReportDraws.back().count = count;
}

// A texture's colours (its smallest level of at most 64 across, else its full size): the average, and the
// shares of yellow, white, black, blue, red, green and orange texels.
std::string TextureColours(GLuint texture)
{
    using PFN_GetInt = void(APIENTRY*)(GLenum, GLint*);
    using PFN_LevelInt = void(APIENTRY*)(GLenum, GLint, GLenum, GLint*);
    using PFN_GetTexImage = void(APIENTRY*)(GLenum, GLint, GLenum, GLenum, void*);
    static const auto getInt = reinterpret_cast<PFN_GetInt>(GetRealGLFunction("glGetIntegerv"));
    static const auto levelInt = reinterpret_cast<PFN_LevelInt>(GetRealGLFunction("glGetTexLevelParameteriv"));
    static const auto getImage = reinterpret_cast<PFN_GetTexImage>(GetRealGLFunction("glGetTexImage"));
    if (!texture || !getInt || !levelInt || !getImage)
        return "(none)";
    GLint before = 0;
    getInt(0x8069 /* GL_TEXTURE_BINDING_2D */, &before);
    BindTextureReal(texture);
    GLint w = 0, h = 0, level = 0;
    levelInt(GL_TEXTURE_2D, 0, 0x1000 /* GL_TEXTURE_WIDTH */, &w);
    levelInt(GL_TEXTURE_2D, 0, 0x1001 /* GL_TEXTURE_HEIGHT */, &h);
    const GLint fullW = w, fullH = h;
    while ((w > 64 || h > 64) && level < 12) {
        GLint lw = 0, lh = 0;
        levelInt(GL_TEXTURE_2D, level + 1, 0x1000, &lw);
        levelInt(GL_TEXTURE_2D, level + 1, 0x1001, &lh);
        if (lw <= 0 || lh <= 0)
            break;  // (no smaller level: this one)
        ++level;
        w = lw;
        h = lh;
    }
    char text[256];
    if (w <= 0 || h <= 0 || static_cast<long long>(w) * h > 4096LL * 4096LL) {
        BindTextureReal(static_cast<GLuint>(before));
        snprintf(text, sizeof text, "%dx%d (not read)", fullW, fullH);
        return text;
    }
    std::vector<unsigned char> px(static_cast<size_t>(w) * h * 4);
    getImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    BindTextureReal(static_cast<GLuint>(before));
    double sum[3] = {};
    int yellow = 0, white = 0, black = 0, blue = 0, red = 0, green = 0, orange = 0, n = 0;
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
        if (px[i + 3] < 64)
            continue;  // (cut out)
        const int r = px[i], g = px[i + 1], b = px[i + 2];
        sum[0] += r;
        sum[1] += g;
        sum[2] += b;
        ++n;
        yellow += r > 150 && g > 130 && b < 100;
        white += r > 190 && g > 190 && b > 190;
        black += r < 50 && g < 50 && b < 50;
        blue += b > 130 && r < 100 && g < 160;
        red += r > 150 && g < 80 && b < 80;
        green += g > 130 && r < 110 && b < 110;
        orange += r > 190 && g > 80 && g < 160 && b < 70;
    }
    if (n == 0) {
        snprintf(text, sizeof text, "%dx%d all cut out", fullW, fullH);
        return text;
    }
    snprintf(text, sizeof text, "%dx%d (read at %dx%d): average %3.0f %3.0f %3.0f  yellow %3.0f%% white %3.0f%% black %3.0f%% blue %3.0f%% "
             "red %3.0f%% green %3.0f%% orange %3.0f%%",
             fullW, fullH, w, h, sum[0] / n, sum[1] / n, sum[2] / n, 100.0 * yellow / n, 100.0 * white / n, 100.0 * black / n,
             100.0 * blue / n, 100.0 * red / n, 100.0 * green / n, 100.0 * orange / n);
    return text;
}

namespace {

// A flag's texture by its colours (at its level of at most 256 across, read back once): yellow, white,
// checkered (dark and light squares), green, or something else.
int ClassifyFlagTexture(GLuint texture)
{
    using PFN_GetInt = void(APIENTRY*)(GLenum, GLint*);
    using PFN_LevelInt = void(APIENTRY*)(GLenum, GLint, GLenum, GLint*);
    using PFN_GetTexImage = void(APIENTRY*)(GLenum, GLint, GLenum, GLenum, void*);
    static const auto getInt = reinterpret_cast<PFN_GetInt>(GetRealGLFunction("glGetIntegerv"));
    static const auto levelInt = reinterpret_cast<PFN_LevelInt>(GetRealGLFunction("glGetTexLevelParameteriv"));
    static const auto getImage = reinterpret_cast<PFN_GetTexImage>(GetRealGLFunction("glGetTexImage"));
    if (!texture || !getInt || !levelInt || !getImage)
        return kFlagOther;
    GLint before = 0, active = 0;
    getInt(0x84E0 /* GL_ACTIVE_TEXTURE */, &active);
    ActiveTextureReal(0);
    getInt(0x8069 /* GL_TEXTURE_BINDING_2D */, &before);
    BindTextureReal(texture);
    GLint w = 0, h = 0, level = 0;
    levelInt(GL_TEXTURE_2D, 0, 0x1000, &w);
    levelInt(GL_TEXTURE_2D, 0, 0x1001, &h);
    while ((w > 256 || h > 256) && level < 12) {
        GLint lw = 0, lh = 0;
        levelInt(GL_TEXTURE_2D, level + 1, 0x1000, &lw);
        levelInt(GL_TEXTURE_2D, level + 1, 0x1001, &lh);
        if (lw <= 0 || lh <= 0)
            break;
        ++level;
        w = lw;
        h = lh;
    }
    int result = kFlagOther;
    if (w > 0 && h > 0 && static_cast<long long>(w) * h <= 1024LL * 1024LL) {
        std::vector<unsigned char> px(static_cast<size_t>(w) * h * 4);
        getImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        int n = 0, yellow = 0, green = 0, light = 0, dark = 0;
        for (size_t i = 0; i + 3 < px.size(); i += 4) {
            if (px[i + 3] < 64)
                continue;
            const int r = px[i], g = px[i + 1], b = px[i + 2], lum = (r * 3 + g * 6 + b) / 10;
            ++n;
            yellow += r > 150 && g > 130 && b < 100;
            green += g > 120 && r < 120 && b < 120;
            light += lum > 160 && std::abs(r - b) < 60;
            dark += lum < 90;
        }
        if (n > 0) {
            const double Y = double(yellow) / n, G = double(green) / n, L = double(light) / n, D = double(dark) / n;
            result = Y > 0.35 ? kFlagIsYellow : G > 0.35 ? kFlagIsGreen : (L > 0.2 && D > 0.2) ? kFlagIsCheckered
                   : L > 0.45 ? kFlagIsWhite : kFlagOther;
            static int logs = 0;
            if (logs < 24) {
                ++logs;
                static const char* const kNames[] = { "other", "yellow", "white", "checkered", "green" };
                Log("racing flags: a flag's texture %u (%dx%d): yellow %.0f%%, green %.0f%%, light %.0f%%, dark %.0f%% - %s", texture, w, h,
                    100 * Y, 100 * G, 100 * L, 100 * D, kNames[result]);
            }
        }
    }
    BindTextureReal(static_cast<GLuint>(before));
    ActiveTextureReal(active - 0x84C0);
    return result;
}

}  // namespace

// The flag to show: one at a time, the newest - each shown for 10 s from when it first appeared (a flag waved
// on and on isn't shown again till it has stopped for 10 s; the user: "the flags should disappear like 10
// seconds after first appearing", and not stack).
unsigned RacingFlagsWaving()
{
    if (!GetConfig().racingFlags)
        return 0;
    const double now = FlagClock();
    static const unsigned kBits[3] = { kFlagYellow, kFlagWhite, kFlagCheckered };
    static double startedAt[3] = { -1e9, -1e9, -1e9 }, lastWaved[3] = { -1e9, -1e9, -1e9 };
    // The race itself, for every track (not all have flaggers): the white as the leader starts the last lap,
    // the checkered as the leader finishes (the standings' count); the yellow while a rider is down within
    // 15 m ahead of you - within 60 degrees of the way you're riding (riding at speed, then all but stopped:
    // gamertags::RidersDown).
    static standings::Board board;
    static unsigned boardVersion = 0;
    const bool haveBoard = standings::Current(board, boardVersion);
    const bool finished = haveBoard && (board.phase == standings::kFinished || (!board.rows.empty() && board.rows.front().finished));
    const bool lastLap = haveBoard && !finished && board.clock > 0 && board.toGo == 1;
    // The way you're riding: from where your rider has been (kept while you're all but stopped).
    static double lastAt[3] = {}, heading[2] = { 0, 0 }, lastTime = -1;
    double me[3];
    const bool haveMe = postfx::OwnPosition(me);
    if (haveMe) {
        const double dt = lastTime >= 0 ? now - lastTime : 0.0;
        const double dx = me[0] - lastAt[0], dz = me[2] - lastAt[2], moved = std::sqrt(dx * dx + dz * dz);
        const double u = postfx::GameUnitsPerMetre();
        if (dt > 0.05 && dt < 1.0 && moved > 0.5 * u * dt && moved < 60.0 * u * dt) {  // (riding: over 0.5 m/s)
            heading[0] = dx / moved;
            heading[1] = dz / moved;
        }
        if (dt > 0.05 || lastTime < 0) {
            std::copy(me, me + 3, lastAt);
            lastTime = now;
        }
    }
    bool riderDown = false;
    double downAhead = 0;
    if (haveBoard && !finished && board.clock > 0 && haveMe && (heading[0] != 0 || heading[1] != 0)) {
        static std::vector<std::array<float, 2>> down;
        gamertags::RidersDown(down);
        const double reach = 15.0 * postfx::GameUnitsPerMetre(), self = 2.0 * postfx::GameUnitsPerMetre();  // (15 m: the user)
        for (const auto& d : down) {
            const double dx = d[0] - me[0], dz = d[1] - me[2], apart = std::sqrt(dx * dx + dz * dz);
            const bool ahead = apart > 1e-6 && (dx * heading[0] + dz * heading[1]) / apart > 0.5;  // (within 60 degrees)
            if (apart < reach && apart > self && ahead) {  // (not yourself, down)
                riderDown = true;
                downAhead = apart / postfx::GameUnitsPerMetre();
            }
        }
    }
    // (Told in the log as each starts - and why the race can't tell yet - for an F11 to show.)
    {
        static bool wasDown = false, wasLast = false, wasFinished = false;
        static int knew = -1;
        const int knows = !haveBoard ? 0 : board.clock <= 0 ? 1 : 2;
        if (knows != knew) {
            knew = knows;
            Log("racing flags: from the race: %s", knows == 0 ? "no race counted yet (the standings need the game's Record Demo on and "
                                                                "the track's timing gates known)"
                                                  : knows == 1 ? "the race counted, its gate not dropped yet"
                                                               : "the race running");
        }
        if (riderDown && !wasDown)
            Log("racing flags: yellow - a rider down %.0f m ahead of you", downAhead);
        if (lastLap && !wasLast)
            Log("racing flags: white - the leader's last lap (lap %d, %d to go, %.0f s in)", board.lap, board.toGo, board.clock);
        if (finished && !wasFinished)
            Log("racing flags: checkered - the leader has finished (lap %d, %.0f s in)", board.lap, board.clock);
        wasDown = riderDown;
        wasLast = lastLap;
        wasFinished = finished;
    }
    const bool fromRace[3] = { riderDown, lastLap, finished };
    // (The race counted: its white and checkered alone - a flagger's idle sway once read as its white waved,
    // before the last lap; and before its gate's known to have dropped too - St. Louis's start flagger waved
    // its white with the race counted but its start not yet seen. The yellow only ever from a rider down
    // ahead of you - never a flagger's: the user.)
    const bool raceKnown = haveBoard;
    for (int c = 0; c < 3; ++c) {
        bool waving = fromRace[c];  // (and any flag of this colour seen waving in the last 1.5 s)
        for (const WavedFlag& f : g_wavedFlags) {
            if ((raceKnown && c != 0) || c == 0)
                break;
            const auto colour = g_flagColours.find(f.texture);
            if (colour != g_flagColours.end() && colour->second == kFlagIsYellow + c && now - f.wavedAt <= 1.5)
                waving = true;
        }
        if (waving) {
            if (now - lastWaved[c] > 10.0)
                startedAt[c] = now;  // (a new one: not waved for 10 s before)
            lastWaved[c] = now;
        }
    }
    int newest = -1;
    for (int c = 0; c < 3; ++c)
        if (now - startedAt[c] < 10.0 && (newest < 0 || startedAt[c] > startedAt[newest]))
            newest = c;
    return newest >= 0 ? kBits[newest] : 0u;
}

void WriteFlagReport()
{
    g_flagReportFrame = 0;
    wchar_t path[1024];
    swprintf_s(path, L"%sMXS_REMASTERED_flags.txt", LogDirectory());
    FILE* out = _wfsopen(path, L"w", _SH_DENYWR);
    if (!out) {
        g_flagReportDraws.clear();
        return;
    }
    double eye[3] = {};
    if (g_haveLobbyView) {
        double inverse[16];
        if (WatchInverse(g_lobbyView, inverse))
            for (int k = 0; k < 3; ++k)
                eye[k] = inverse[12 + k];
    }
    fprintf(out, "MXS Remastered: what was drawn around the figures with bones (the flaggers, the riders), the frame after F11\n");
    fprintf(out, "camera at %.1f %.1f %.1f; %zu draws looked at\n\n", eye[0], eye[1], eye[2], g_flagReportDraws.size());
    // The figures: one per set of bones (its pieces share it).
    struct Figure { float sig[3]; double pos[3]; std::vector<size_t> pieces; };
    std::vector<Figure> figures;
    for (size_t i = 0; i < g_flagReportDraws.size(); ++i) {
        const FlagReportDraw& d = g_flagReportDraws[i];
        if (!d.skinned)
            continue;
        Figure* f = nullptr;
        for (Figure& g : figures)
            if (g.sig[0] == d.sig[0] && g.sig[1] == d.sig[1] && g.sig[2] == d.sig[2])
                f = &g;
        if (!f) {
            figures.push_back(Figure{ { d.sig[0], d.sig[1], d.sig[2] }, { d.pos[0], d.pos[1], d.pos[2] }, {} });
            f = &figures.back();
        }
        f->pieces.push_back(i);
    }
    std::vector<std::pair<GLuint, std::string>> colours;  // (each texture read once)
    const auto Colours = [&](GLuint tex) -> const std::string& {
        for (const auto& c : colours)
            if (c.first == tex)
                return c.second;
        colours.emplace_back(tex, TextureColours(tex));
        return colours.back().second;
    };
    const auto Line = [&](const char* what, size_t i, double from) {
        const FlagReportDraw& d = g_flagReportDraws[i];
        fprintf(out, "    %s #%zu: program %u, vertex array %u, %d indices, %d bones, %.1f units off; texture %u: %s", what, i, d.program,
                d.vao, d.count, d.bones, from, d.tex0, Colours(d.tex0).c_str());
        if (d.tex1)
            fprintf(out, "; unit 1 texture %u", d.tex1);
        fprintf(out, "\n");
    };
    for (size_t f = 0; f < figures.size(); ++f) {
        const Figure& fig = figures[f];
        const double dx = fig.pos[0] - eye[0], dy = fig.pos[1] - eye[1], dz = fig.pos[2] - eye[2];
        fprintf(out, "figure %zu at %.1f %.1f %.1f (%.0f units from the camera), %zu piece(s):\n", f, fig.pos[0], fig.pos[1],
                fig.pos[2], std::sqrt(dx * dx + dy * dy + dz * dz), fig.pieces.size());
        for (size_t i : fig.pieces)
            Line("piece", i, 0.0);
        // Anything else drawn within 12 units (about 3.7 m) of it.
        for (size_t i = 0; i < g_flagReportDraws.size(); ++i) {
            const FlagReportDraw& d = g_flagReportDraws[i];
            if (d.skinned)
                continue;
            const double ex = d.pos[0] - fig.pos[0], ey = d.pos[1] - fig.pos[1], ez = d.pos[2] - fig.pos[2];
            const double off = std::sqrt(ex * ex + ey * ey + ez * ez);
            if (off < 12.0)
                Line("near", i, off);
        }
        fprintf(out, "\n");
    }
    fclose(out);
    Log("flags: F11 report written to MXS_REMASTERED_flags.txt (%zu figures, %zu textures read)", figures.size(), colours.size());
    g_flagReportDraws.clear();
}

bool g_logHeavyCasters = false;  // (F11: the heaviest held-back shadow casters of the next frame, logged)
bool TraceRunning() { return g_trace != nullptr; }
void StartTrace(double seconds)
{
    g_flagReportFrame = g_frameNumber + 1;  // (and what's drawn around the flaggers, the next whole frame)
    if (g_trace)
        return;
    g_logHeavyCasters = true;
    wchar_t path[1024];
    swprintf_s(path, L"%sMXS_REMASTERED_trace.csv", LogDirectory());
    postfx::RequestMarksDump();  // (and a picture of the tire marks map around you)
    gamertags::Report();         // (and who the gamer tags took each rider for)
    postfx::RequestTagsReport(); // (and each one's tag drawn, or why not)
    tilled::Report();            // (and the tilled dirt's rows learnt)
    stadiumlights::Report();     // (and the stadium lights found)
    g_trace = _wfsopen(path, L"w", _SH_DENYWR);
    if (!g_trace) {
        Log("trace: could not create %ls", path);
        return;
    }
    fprintf(g_trace, "time_ms,interval_ms,step_ms,sky_previews,other_rotations,cut,reset,bike,bike_fresh,custom,"
                     "raw_yaw,raw_pitch,raw_roll,bike_yaw,bike_pitch,bike_roll,view_yaw,view_pitch,view_roll,"
                     "lag_deg,look_yaw,air_yaw,apex_deg,air,fall_g,accel_up_g,neck_mm,"
                     "cam_x,cam_y,cam_z,eye_dx,eye_dy,eye_dz,bike_x,bike_y,bike_z,"
                     "away_deg,ground_passes,ground_game,ground_filled,ground_open,ground_note,"
                     "rear_on,rear_seen,rear_far,rear_x,rear_y,rear_z,front_on,front_seen,front_far,front_x,front_y,front_z,"
                     "tire_stretch,bike_found,rear_grounded,front_grounded,lobby_segs,lobby_yours,lobby_clear,lobby_step,"
                     "lobby_outside,lobby_pressed,lobby_near_rear_m,lobby_near_front_m,"
                     "hl_mode,third_person,bike_pass,bike_object,objects,bike_carry_m,hl_ahead_m,hl_up_m,hl_across_m,"
                     "dab_key,dab_sitting,speed_ms,sh_pieces_drawn,sh_real_body,sh_real_helmet,sh_shapes,sh_late_3d,sh_riders_dropped,"
                     "sh_near_seen/cast_now/big/range/seethrough/held_back,"
                     "sh_all_seen/cast_now/big/range/seethrough/held_back/not3d/depth_back_on,"
                     "sh_seen_m_0-50/50-100/100-200/200+,sh_flush_samples,"
                     "sh_replay_skinned_drawn/indices_changed/repointed/no_bones,sh_replay_rigid_drawn/indices_changed/repointed/no_bones,"
                     "sh_real_body_along,marks_repressed,marks_repress_waiting,marks_others_cached,marks_ms,marks_window_still,"
                     "gpu_shadow_flush_ms,gpu_effects_ms,cpu_shadow_flush_ms,cpu_effects_ms,cpu_cast_now_ms,cpu_wheel_watch_ms,"
                     "sh_boxed_out/in,cpu_draw_hooks_ms,draws_hooked,sh_flush_kindices_c0/c1/c2/c3,draw_parts_ms_snapshots/checks/bones/wheels/shadow/dirt/wet,"
                     "see_redrawn,see_calls,see_flushes,cpu_see_redraw_ms,cpu_see_ready_ms,see_far_left_out,whip,game_step_ms,bike_rest,camera_rest,lean_along,lean_pitch_deg,lean_shift,keep_tilt_deg,keep_turn_deg,keep_below_deg,keep_edge_deg,keep_pull_m,flip,hill_tilt_deg,hill_target_deg,hill_slope_deg,trick,trick_air_left_s,trick_height_m,tear_s,goggle_dirt\n");
    // Times are relative to the key press: the history before it is negative.
    const double now = camera::ContentTime();
    g_traceFrames = 0;
    for (int i = g_traceCount; i > 0; --i) {
        const TraceLine& line = g_traceRing[(g_traceHead - i + kTraceRing) % kTraceRing];
        if (now - line.time > kTraceHistory)
            continue;
        fprintf(g_trace, "%.1f,%s", (line.time - now) * 1000.0, line.text);
        ++g_traceFrames;
    }
    g_traceStart = now;
    g_traceEnd   = seconds;
    Log("trace: saved the last %.0f s, recording %.0f s more to %ls", kTraceHistory, seconds, path);
}

namespace {

// One line per frame into the ring buffer, and into the file while a trace is recording.
void TraceFrame(bool captured)
{
    if (!g_traceRing) {
        g_traceRing = new (std::nothrow) TraceLine[kTraceRing];
        if (!g_traceRing)
            return;
    }
    const double now = camera::ContentTime();
    TraceLine& line = g_traceRing[g_traceHead];
    line.time = now;
    g_traceHead = (g_traceHead + 1) % kTraceRing;
    if (g_traceCount < kTraceRing)
        ++g_traceCount;

    const camera::Telemetry& t = camera::LastTelemetry();
    const bike::Pose& pose = bike::Current();
    if (!captured) {  // (the camera mod off or no camera: the wheels still, for the tire marks and dirt)
        snprintf(line.text, sizeof line.text, "no camera,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,%s\n", postfx::WheelTraceText());
    } else if (replay::Current() != replay::Mode::Off) {
        replay::Describe(line.text, sizeof line.text - 1);
        // (Then the wheels' and the marks' columns, as on a riding row's end: after "|wheels,".)
        const size_t used = strlen(line.text);
        snprintf(line.text + used, sizeof line.text - used, "|wheels,%s\n", postfx::WheelTraceText());
    } else {
        snprintf(line.text, sizeof line.text,
            "%.2f,%.2f,%d,%d,%d,%d,%d,%d,%.2f,"
            "%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,"
            "%.3f,%.1f,%.2f,%.2f,%.2f,%.2f,%.2f,%.1f,"
            "%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,"
            "%.1f,%d,%d,%d,%d,%s,%s,%.3f,%.2f,%.2f,%.2f,%.4f,%.2f,%.4f,%.2f,%.2f,%.2f,%.2f,%.3f,%.3f,%.2f,%.2f,%.2f,%.3f,%.2f,%.2f,%.2f,%.3f\n",
            t.rawIntervalMs, t.dtMs, g_camera.previews, g_camera.otherRotations,
            t.cut ? 1 : 0, t.reset ? 1 : 0, t.bikeTracked ? 1 : 0, t.bikeFresh ? 1 : 0, t.customWeight,
            t.rawYaw, t.rawPitch, t.rawRoll, t.bikeYaw, t.bikePitch, t.bikeRoll, t.outYaw, t.outPitch, t.outRoll,
            t.lagDeg, t.lookYawDeg, t.airYawDeg, t.apexDeg, t.airborne, t.fallG, t.verticalAccelG, t.neckOffset * 1000.0,
            t.rawPos[0], t.rawPos[1], t.rawPos[2], t.eyeOffset[0], t.eyeOffset[1], t.eyeOffset[2],
            pose.worldPosition[0], pose.worldPosition[1], pose.worldPosition[2],
            g_ground.awayDeg, g_ground.passes, g_ground.game, g_ground.filled, g_ground.open,
            g_ground.note[0] ? g_ground.note : "-", postfx::WheelTraceText(), t.whip, camera::LastStep() * 1000.0,
            t.bikeRestDeg, t.cameraRestDeg, t.leanAlong, t.leanPitchDeg, t.leanShift, t.keepTiltDeg, t.keepTurnDeg,
            t.keepBelowDeg, t.keepEdgeDeg, t.keepPullM, t.flip, g_hillTilt.applied, g_hillTilt.target, g_hillTilt.slope,
            TrickAmount(), TrickAirLeft(), TrickHeight(), TearSeconds(), GoggleDirt());
    }

    if (!g_trace)
        return;
    if (now - g_traceStart > g_traceEnd) {
        fclose(g_trace);
        g_trace = nullptr;
        Log("trace: %d frames written to MXS_REMASTERED_trace.csv", g_traceFrames);
        return;
    }
    fprintf(g_trace, "%.1f,%s", (now - g_traceStart) * 1000.0, line.text);
    ++g_traceFrames;
}

}  // namespace

namespace {

// Shadow maps (postfx.h): an object's draw call, repeated from the sun right before the game's
// own, with only u_modelview and the projection swapped (and put back after). Everything else
// the draw needs - its vertex arrays, textures, bones - is already set up by the game.
bool Streamed(GLuint buffer)
{
    const auto found = g_bufferUpdates.find(buffer);
    return found != g_bufferUpdates.end() && found->second.frames >= 2;
}

// Whether this draw can be repeated later in the frame (or a later frame) exactly as it is now:
// rigid, its geometry in buffers nothing rewrites while running.
bool StaticBuffers(const DrawCall& draw);

bool StaticDraw(const DrawCall& draw)
{
    // A skinned mesh's bones change from draw to draw; the same programs' rigid draws (no bones)
    // are fine: they're repeated with no bones again.
    const SkinnedProgram* skin = FindSkinned(g_program);
    if (skin && skin->positionLoc >= 0 && skin->bones != 0)
        return false;
    return StaticBuffers(draw);
}

// Its geometry in buffers nothing rewrites while running, so the same draw call draws it later.
// (Asked 4-5 times for each draw the game makes: the answer kept for the draw it was asked about -
// g_drawSerial, counted by NoteDraw - as nothing it looks at changes during one.)
unsigned long long g_drawSerial = 0;
bool StaticBuffersNow(const DrawCall& draw);
bool StaticBuffers(const DrawCall& draw)
{
    static unsigned long long serial = ~0ull;
    static GLuint vao = 0;
    static DrawCall asked;
    static bool answer = false;
    static const bool noCache = GetEnvironmentVariableA("MXCAM_TEST_NO_DRAW_CACHE", nullptr, 0) > 0;  // (tests: as before)
    if (!noCache && serial == g_drawSerial && vao == g_vao && asked.kind == draw.kind && asked.count == draw.count &&
        asked.first == draw.first && asked.indices == draw.indices && asked.mode == draw.mode)
        return answer;
    answer = StaticBuffersNow(draw);
    serial = g_drawSerial;
    vao = g_vao;
    asked = draw;
    return answer;
}
bool StaticBuffersNow(const DrawCall& draw)
{
    if (g_vao == 0 || g_activeUnit < 0 || g_activeUnit >= 16)
        return false;
    const auto buffers = g_vaoArrayBuffers.find(g_vao);
    if (buffers == g_vaoArrayBuffers.end() || buffers->second.empty())
        return false;
    for (GLuint buffer : buffers->second)
        if (buffer == 0 || Streamed(buffer))
            return false;
    if (draw.kind != DrawCall::Arrays) {
        const auto element = g_elementBuffers.find(g_vao);
        if (element == g_elementBuffers.end() || element->second == 0 || Streamed(element->second))
            return false;  // indices from memory, or from a streamed buffer
    }
    return true;
}

// Only a draw whose vertex array stays as it is (scenery: set up once) is held back to be repeated
// later. One the game re-points from draw to draw (or no vertex array of its own) would be repeated
// with whatever it points at by then: every bike's parts, held back, cast nothing (ShadowBatch=0, cast
// straight away, they did). Those are cast straight away.
bool VertexArraySteady()
{
    if (!g_vao)
        return false;
    const auto changed = g_vaoChangedFrame.find(g_vao);
    return changed == g_vaoChangedFrame.end() || changed->second + 2 <= g_frameNumber;
}

// Nor what's with a rider (within kWithRiderMetres of one: their bike, their helmet). Held back,
// every bike's parts cast nothing (in a lobby, your bike's shadow gone as soon as you rode off); with
// ShadowBatch=0 - each cast straight away, as the game drew it - they did. (Resetting the program's
// bones for the repeat, and holding back only steady vertex arrays, didn't bring them back.) The
// riders' program draws the scenery too, so it can't be told by its program: by where it is. A few
// dozen draws per rider, next to the hundreds of scenery that stay together.
constexpr double kWithRiderMetres = 4.0;
bool CanHoldBack(const DrawCall& draw, const GLfloat uploaded[16])
{
    if (!GetConfig().shadowBatch || !StaticDraw(draw) || !VertexArraySteady())
        return false;
    // (Every rider's, as this was, cast a few hundred draws one by one at a full start gate: each
    // switches to the shadow map and back, ~17 us, and the frame rate fell by a quarter. Now that a
    // held-back draw gets the constant attributes it was drawn with, every bike's parts are held back -
    // your own too: cast as drawn, a part at a time, a bike of many parts (the Screamin Zuki's 25, a
    // KTM's) stuttered where one of few (the YZ's 15) didn't. Your rider's own pieces are skinned: never
    // here (StaticDraw), cast as drawn with what the game leaves out of you.)
    // (Tests: MXCAM_TEST_OWN_IMMEDIATE - your bike cast as drawn again, as it was, to compare.)
    static const bool ownImmediate = GetEnvironmentVariableA("MXCAM_TEST_OWN_IMMEDIATE", nullptr, 0) > 0;
    if (!ownImmediate)
        return true;
    const float at[3] = { uploaded[12], uploaded[13], uploaded[14] };
    float you[3];
    if (!postfx::OwnRiderEye(you))
        return true;
    const float dx = at[0] - you[0], dy = at[1] - you[1], dz = at[2] - you[2];
    const float reach = static_cast<float>(kWithRiderMetres * 3.2808);
    return dx * dx + dy * dy + dz * dz >= reach * reach;
}

DeferredCaster MakeCaster(const DrawCall& draw, GLint modelviewLoc, GLint projectionLoc);

// The bike shader's u_mx_shadow (MudShader): 1 while the mod draws with the program into the shadow
// map - only its cut-out test runs then - and 0 again before the game draws with it. The program
// must be the current one. (Its location asked once per program: asking GL waits for the driver.)
std::unordered_map<GLuint, GLint> g_shadowFlagAt;
void ShadowPassFlag(GLuint program, bool on)
{
    if (!program || !real_glUniform1f)
        return;
    auto found = g_shadowFlagAt.find(program);
    if (found == g_shadowFlagAt.end())
        found = g_shadowFlagAt.emplace(program, real_glGetUniformLocation ? real_glGetUniformLocation(program, "u_mx_shadow") : -1).first;
    if (found->second >= 0)
        real_glUniform1f(found->second, on ? 1.0f : 0.0f);
}

// Your rider's pieces the game leaves out, held back along with one of yours it draws (see
// DrawRealBodyAlong, defined below). Returns how many.
unsigned g_realBodyFrame = 0;
int HoldBackRealBody(const SkinnedProgram* skin, const DeferredCaster& drawn);

// A rider's skinned draw, held back with a copy of its bones (CastShadow). anchorEye: where its
// first bone is, in eye space. False: cast it as drawn.
bool HoldBackRider(const DrawCall& draw, const float* anchorEye, const float lightModelview[16], unsigned cascades,
                   GLint modelviewLoc, GLint projectionLoc)
{
    static const bool off = GetEnvironmentVariableA("MXCAM_TEST_NO_RIDERBATCH", nullptr, 0) > 0;  // (tests: the old way)
    const SkinnedProgram* skin = FindSkinned(g_program);
    if (off || !anchorEye || !skin || !GetConfig().shadowBatch)
        return false;
    const int n = skin->bones;
    if (n < 1 || n > kMaxBones || skin->centres < n || skin->positions < n || skin->rotations < n || skin->centreLoc < 0 ||
        skin->positionLoc < 0 || skin->rotationLoc < 0 || skin->countLoc < 0)
        return false;
    // (Tests: MXCAM_TEST_OWN_RIDER_IMMEDIATE - your own rider cast as drawn again, as it was, to compare.)
    static const bool ownImmediate = GetEnvironmentVariableA("MXCAM_TEST_OWN_RIDER_IMMEDIATE", nullptr, 0) > 0;
    if (ownImmediate && (skin->positionEdited || skin->rotationEdited))
        return false;
    if (!StaticBuffers(draw) || !VertexArraySteady() || g_deferredCasters.size() >= 8192)
        return false;
    // Your own rider's pieces too: each cast as drawn cost little in itself, but switching to the
    // shadow map asks GL where the game is drawing, and that waits for the driver to catch up with
    // everything the game sent before it - ~0.15 ms each, ~1 ms a frame for your rider's pieces.
    // Held back, they're drawn with the game's own bones (hidden by Hide torso & head, the program
    // holds ours: skin->position keeps the game's), and in first person what the game leaves out of
    // you goes along with the piece at your hips (HoldBackRealBody), as it was drawn along before.
    // A piece is yours when one of its bones is within 0.75 m of your rider's hips (where postfx
    // found your rider, in this view). (Your hips not known: anything within 4 m of you cast as
    // drawn, as it was. Tests: MXCAM_TEST_RIDER_4M - that rule always, to compare.)
    static const bool fourMetres = GetEnvironmentVariableA("MXCAM_TEST_RIDER_4M", nullptr, 0) > 0;
    float hips[3];
    const auto mv = g_programModelview.find(g_program);
    bool yours = false, atHips = false;
    if (!fourMetres && postfx::OwnHipsEye(hips) && mv != g_programModelview.end()) {
        const GLfloat* m = mv->second.uploaded;
        const float close = static_cast<float>(0.75 * 3.2808), tight = static_cast<float>(0.05 * 3.2808);
        for (int b = 0; b < n; ++b) {
            const GLfloat* p = skin->position + b * 3;
            float d2 = 0;
            for (int r = 0; r < 3; ++r) {
                const float e = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r] - hips[r];
                d2 += e * e;
            }
            yours = yours || d2 < close * close;
            atHips = atHips || d2 < tight * tight;
        }
        if (yours && ownImmediate)
            return false;  // (yours: cast as drawn)
        if (!yours && (skin->positionEdited || skin->rotationEdited))
            return false;  // (another's with bones of ours: never so far - cast as drawn, as it was)
    } else {
        if (skin->positionEdited || skin->rotationEdited)
            return false;
        float you[3];
        if (!postfx::OwnRiderEye(you))
            return false;  // (yours not placed yet: nothing is told apart from it)
        const float dx = anchorEye[0] - you[0], dy = anchorEye[1] - you[1], dz = anchorEye[2] - you[2];
        const float reach = static_cast<float>(kWithRiderMetres * 3.2808);
        if (dx * dx + dy * dy + dz * dz < reach * reach)
            return false;
    }
    DeferredCaster c = MakeCaster(draw, modelviewLoc, projectionLoc);
    std::copy(lightModelview, lightModelview + 16, c.lightModelview);
    c.cascades = cascades;
    CasterBones bones;
    bones.count = n;
    bones.transposed = skin->transposed;
    std::copy(skin->centre, skin->centre + n * 3, bones.centre);
    std::copy(skin->position, skin->position + n * 3, bones.position);
    std::copy(skin->rotation, skin->rotation + n * 9, bones.rotation);
    c.bones = static_cast<int>(g_casterBones.size());
    g_casterBones.push_back(bones);
    g_deferredCasters.push_back(c);
    static bool logged = false, loggedYours = false;
    if (!yours && !logged) {
        logged = true;
        Log("postfx: shadow map: other riders' bodies are held back with their bones and cast in one go (program %u, %d bones)",
            g_program, n);
    }
    if (yours && !loggedYours) {
        loggedYours = true;
        Log("postfx: shadow map: your rider's body is held back with its bones and cast with the rest (program %u, %d bones%s)",
            g_program, n, skin->positionEdited || skin->rotationEdited ? ", the game's bones under your hidden torso" : "");
    }
    // In first person, the pieces of you the game leaves out: along with the first piece of yours at your hips.
    if (atHips && g_realBodyFrame != g_frameNumber && postfx::CameraAtYourHead()) {
        const int along = HoldBackRealBody(skin, c);
        if (along > 0) {
            g_realBodyFrame = g_frameNumber;
            postfx::NoteRealBodyDrawn(along);
            static bool loggedAlong = false;
            if (!loggedAlong) {
                loggedAlong = true;
                Log("postfx: shadow map: %d piece(s) of your rider the game leaves out (your body) held back along with one it "
                    "draws, with your rider's own bones", along);
            }
        }
    }
    return true;
}

// The draw as it stands, to repeat later (light matrices filled in by the caller).
DeferredCaster MakeCaster(const DrawCall& draw, GLint modelviewLoc, GLint projectionLoc)
{
    DeferredCaster c;
    c.program = g_program;
    c.vao = g_vao;
    const auto element = g_elementBuffers.find(g_vao);
    c.elementBuffer = element != g_elementBuffers.end() ? element->second : 0;
    c.draw = draw;
    c.vaoGen = g_vaoGeneration[g_vao];
    c.attribSet = g_constAttribSet;
    for (int k = 0; k < kConstAttribs; ++k) {
        if (!(g_constAttribSet & (1u << k)))
            continue;
        std::copy(g_constAttrib[k], g_constAttrib[k] + 4, c.attrib[k]);
    }
    for (int u = 0; u < kTrackedUnits; ++u)
        c.textures[u] = g_boundTextures[u];
    c.modelviewLoc = modelviewLoc;
    c.projectionLoc = projectionLoc;
    if (const SkinnedProgram* skin = FindSkinned(g_program))
        c.boneCountLoc = skin->positionLoc >= 0 ? skin->countLoc : -1;
    c.uniforms = SnapshotUniforms();
    return c;
}

// ---- Too big to cast: the stadium ------------------------------------------------------------
// In a stadium the stands and the roof are objects too. Drawn into the shadow map whenever the game
// drew them (in view), with a low sun their shadow covered the whole floor: one step and the track
// went dark and the rider's shadow was gone, the next it was sunny again, and drawing them four
// times over cost a lot of frames. Each draw call's size is measured once from its own vertices
// (read back from its buffers), and what's far bigger than anything on a track (over 80 m across),
// or all of it well overhead (a roof, the lights), doesn't cast.
struct DrawBounds {
    bool     valid = false;          // measured (false: couldn't be: it casts)
    float    lo[3] = {}, hi[3] = {};  // in its own model's space
    GLuint   buffers[2] = {};        // vertices, indices
    unsigned generation[2] = {};     // their contents then
    bool     logged = false;
};
std::unordered_map<unsigned long long, DrawBounds> g_drawBounds;
struct BufferCopy { unsigned generation = 0; std::vector<unsigned char> data; };
std::unordered_map<GLuint, BufferCopy> g_bufferCopies;  // read back (only while the contents are still those)
size_t g_bufferCopyBytes = 0;

using PFN_GetBufferParameteriv = void(APIENTRY*)(GLenum target, GLenum pname, GLint* params);
using PFN_GetBufferSubData     = void(APIENTRY*)(GLenum target, ptrdiff_t offset, ptrdiff_t size, void* data);
using PFN_GetAttribLocation    = GLint(APIENTRY*)(GLuint program, const char* name);
using PFN_GetIntegerv          = void(APIENTRY*)(GLenum pname, GLint* data);

constexpr GLenum kCopyReadBuffer = 0x8F36;  // (also its binding's name)
constexpr GLenum kBufferSize     = 0x8764;

// A buffer's contents, read back once (null: couldn't).
const std::vector<unsigned char>* BufferContents(GLuint buffer)
{
    const unsigned generation = g_bufferGeneration[buffer];
    const auto found = g_bufferCopies.find(buffer);
    if (found != g_bufferCopies.end()) {
        if (found->second.generation == generation)
            return &found->second.data;
        g_bufferCopyBytes -= std::min(g_bufferCopyBytes, found->second.data.size());
        g_bufferCopies.erase(found);  // (rewritten, or deleted and given out again: another track's)
    }
    static PFN_GetBufferParameteriv parameter = nullptr;
    static PFN_GetBufferSubData read = nullptr;
    static PFN_GetIntegerv getInteger = nullptr;
    if (!read) {
        parameter = reinterpret_cast<PFN_GetBufferParameteriv>(GetRealGLFunction("glGetBufferParameteriv"));
        read = reinterpret_cast<PFN_GetBufferSubData>(GetRealGLFunction("glGetBufferSubData"));
        getInteger = reinterpret_cast<PFN_GetIntegerv>(GetRealGLFunction("glGetIntegerv"));
    }
    if (!parameter || !read || !getInteger || !real_glBindBuffer || buffer == 0)
        return nullptr;
    GLint before = 0;
    getInteger(kCopyReadBuffer, &before);  // (a binding of its own: the arrays' and the vertex array's stay)
    real_glBindBuffer(kCopyReadBuffer, buffer);
    GLint size = 0;
    parameter(kCopyReadBuffer, kBufferSize, &size);
    std::vector<unsigned char> data;
    if (size > 0 && size <= 64 * 1024 * 1024) {
        data.resize(static_cast<size_t>(size));
        read(kCopyReadBuffer, 0, size, data.data());
    }
    real_glBindBuffer(kCopyReadBuffer, static_cast<GLuint>(before));
    if (data.empty())
        return nullptr;
    if (g_bufferCopyBytes + data.size() > 256u * 1024 * 1024) {  // (kept to a quarter of a gigabyte)
        g_bufferCopies.clear();
        g_bufferCopyBytes = 0;
    }
    g_bufferCopyBytes += data.size();
    BufferCopy& copy = g_bufferCopies[buffer];
    copy.generation = generation;
    copy.data = std::move(data);
    return &copy.data;
}

// The current draw's vertices, in its own model's space (false: not measurable).
bool MeasureDraw(const DrawCall& draw, DrawBounds& b)
{
    static PFN_GetAttribLocation attribLocation = nullptr;
    if (!attribLocation)
        attribLocation = reinterpret_cast<PFN_GetAttribLocation>(GetRealGLFunction("glGetAttribLocation"));
    static std::unordered_map<GLuint, GLint> positionOf;  // program -> its vattr_position
    auto position = positionOf.find(g_program);
    if (position == positionOf.end()) {
        const GLint location = attribLocation ? attribLocation(g_program, "vattr_position") : -1;
        position = positionOf.emplace(g_program, location >= 0 ? location : 0).first;
    }
    const auto pointer = g_vaoAttribs.find(static_cast<unsigned long long>(g_vao) << 4 | static_cast<unsigned>(position->second));
    if (pointer == g_vaoAttribs.end())
        return false;
    const AttribPointer& a = pointer->second;
    if (a.buffer == 0 || a.type != GL_FLOAT || a.size < 3)
        return false;
    const std::vector<unsigned char>* vertices = BufferContents(a.buffer);
    if (!vertices)
        return false;
    const size_t stride = a.stride > 0 ? static_cast<size_t>(a.stride) : static_cast<size_t>(a.size) * 4;
    bool any = false;
    const auto Take = [&](size_t index) {
        const size_t at = a.offset + index * stride;
        if (at + 12 > vertices->size())
            return;
        float v[3];
        memcpy(v, vertices->data() + at, 12);
        for (int k = 0; k < 3; ++k) {
            b.lo[k] = any ? std::fmin(b.lo[k], v[k]) : v[k];
            b.hi[k] = any ? std::fmax(b.hi[k], v[k]) : v[k];
        }
        any = true;
    };
    b.buffers[0] = a.buffer;
    b.generation[0] = g_bufferGeneration[a.buffer];
    if (draw.kind == DrawCall::Arrays) {
        for (int i = 0; i < draw.count; ++i)
            Take(static_cast<size_t>(draw.first) + i);
    } else {
        const auto element = g_elementBuffers.find(g_vao);
        if (element == g_elementBuffers.end() || element->second == 0)
            return false;
        const std::vector<unsigned char>* indices = BufferContents(element->second);
        if (!indices)
            return false;
        b.buffers[1] = element->second;
        b.generation[1] = g_bufferGeneration[element->second];
        const size_t width = draw.type == GL_UNSIGNED_BYTE ? 1 : draw.type == GL_UNSIGNED_SHORT ? 2 : draw.type == GL_UNSIGNED_INT ? 4 : 0;
        if (width == 0)
            return false;
        const size_t start = reinterpret_cast<uintptr_t>(draw.indices);
        for (int i = 0; i < draw.count; ++i) {
            const size_t at = start + static_cast<size_t>(i) * width;
            if (at + width > indices->size())
                break;
            unsigned index = 0;
            if (width == 1)
                index = (*indices)[at];
            else if (width == 2)
                index = static_cast<unsigned>((*indices)[at]) | static_cast<unsigned>((*indices)[at + 1]) << 8;
            else
                memcpy(&index, indices->data() + at, 4);
            Take(index);
        }
    }
    return any;
}

// Whether the draw about to be made is far bigger than anything on a track, or all of it well
// overhead (see DrawBounds): it isn't cast.
const DrawBounds* g_castBox = nullptr;  // the draw TooBigToCast just measured (null: none), for ShadowMatrices
// And how far its box is from the camera at the nearest, as the sun sees it (game units; -1: not known):
// CastShadow leaves out what's further than the shadow map reaches without working out where it lands.
double g_castBoxAway = -1.0;

// The current draw's bounds (DrawBounds), measured once per draw call and kept while its buffers'
// contents are the same. Null for geometry the game rewrites while running (dust, streamed pieces):
// reading it back every time it changes stalls the frame.
DrawBounds* CachedBoundsNow(const DrawCall& draw);
DrawBounds* CachedBounds(const DrawCall& draw)
{
    // (Asked again for the same draw by the dirt and the wheels after the shadow: the answer kept for
    // the draw it was asked about, as StaticBuffers does.)
    static unsigned long long serial = ~0ull;
    static GLuint vao = 0, program = 0;
    static DrawCall asked;
    static DrawBounds* answer = nullptr;
    static const bool noCache = GetEnvironmentVariableA("MXCAM_TEST_NO_DRAW_CACHE", nullptr, 0) > 0;  // (tests: as before)
    if (!noCache && serial == g_drawSerial && vao == g_vao && program == g_program && asked.kind == draw.kind &&
        asked.count == draw.count && asked.first == draw.first && asked.indices == draw.indices && asked.mode == draw.mode &&
        asked.type == draw.type)
        return answer;
    answer = CachedBoundsNow(draw);
    serial = g_drawSerial;
    vao = g_vao;
    program = g_program;
    asked = draw;
    return answer;
}
// The answers CachedBoundsSlow gave, by the draw call alone (one look-up, where it takes eight or so:
// every draw the game makes comes through here, ~6000 a frame on a busy track, and nearly all of them
// are the scenery's, the same draw calls from frame to frame). Each holds while nothing it was worked
// out from has changed since: no buffer given contents that wasn't rewritten every frame already, none
// deleted (g_bufferEpoch), and its vertex array as it was (g_vaoEpoch). (Tests: MXCAM_TEST_NO_QUICK_BOUNDS
// - every answer worked out afresh, as before, to compare.)
struct QuickBounds {
    GLuint          program = 0, vao = 0;
    DrawCall        draw;
    unsigned        bufferEpoch = 0, vaoEpoch = 0;
    const unsigned* vaoEpochAt = nullptr;  // (g_vaoEpoch's count for it: entries are never removed, so it stays put)
    DrawBounds*     answer = nullptr;      // (g_drawBounds' entries are never removed either)
};
std::unordered_map<unsigned long long, QuickBounds> g_quickBounds;
DrawBounds* CachedBoundsSlow(const DrawCall& draw);
DrawBounds* CachedBoundsNow(const DrawCall& draw)
{
    static const bool off = GetEnvironmentVariableA("MXCAM_TEST_NO_QUICK_BOUNDS", nullptr, 0) > 0 ||
                            GetEnvironmentVariableA("MXCAM_TEST_NO_DRAW_CACHE", nullptr, 0) > 0;
    if (off)
        return CachedBoundsSlow(draw);
    unsigned long long key = 1469598103934665603ull;
    const auto Mix = [&key](unsigned long long v) { key ^= v + 0x9E3779B97F4A7C15ull + (key << 6) + (key >> 2); };
    Mix(g_program);
    Mix(g_vao);
    Mix(static_cast<unsigned long long>(draw.kind) << 32 | draw.mode);
    Mix(static_cast<unsigned long long>(static_cast<unsigned>(draw.count)) << 32 | static_cast<unsigned>(draw.first));
    Mix(reinterpret_cast<uintptr_t>(draw.indices));
    Mix(draw.type);
    QuickBounds& q = g_quickBounds[key];
    const bool same = q.vaoEpochAt && q.program == g_program && q.vao == g_vao && q.draw.kind == draw.kind && q.draw.mode == draw.mode &&
                      q.draw.count == draw.count && q.draw.first == draw.first && q.draw.indices == draw.indices &&
                      q.draw.type == draw.type;
    if (same && q.bufferEpoch == g_bufferEpoch && q.vaoEpoch == *q.vaoEpochAt)
        return q.answer;
    // (Worked out afresh. The counts as they are now, before: working it out reads buffers back on a
    // binding of its own, which counts nothing.)
    if (!same) {
        q.program = g_program;
        q.vao = g_vao;
        q.draw = draw;
        q.vaoEpochAt = &g_vaoEpoch[g_vao];
    }
    q.bufferEpoch = g_bufferEpoch;
    q.vaoEpoch = *q.vaoEpochAt;
    q.answer = CachedBoundsSlow(draw);
    return q.answer;
}
DrawBounds* CachedBoundsSlow(const DrawCall& draw)
{
    const auto element = g_elementBuffers.find(g_vao);
    if (element != g_elementBuffers.end() && element->second && Streamed(element->second))
        return nullptr;
    const auto arrays = g_vaoArrayBuffers.find(g_vao);
    if (arrays != g_vaoArrayBuffers.end())
        for (GLuint buffer : arrays->second)
            if (Streamed(buffer))
                return nullptr;
    unsigned long long key = 1469598103934665603ull;
    const auto Mix = [&key](unsigned long long v) { key ^= v + 0x9E3779B97F4A7C15ull + (key << 6) + (key >> 2); };
    Mix(g_program);
    Mix(g_vao);
    Mix(g_vaoGeneration[g_vao]);
    Mix(element != g_elementBuffers.end() ? element->second : 0);
    Mix(static_cast<unsigned long long>(draw.kind) << 32 | draw.mode);
    Mix(static_cast<unsigned long long>(static_cast<unsigned>(draw.count)) << 32 | static_cast<unsigned>(draw.first));
    Mix(reinterpret_cast<uintptr_t>(draw.indices));
    Mix(draw.type);
    DrawBounds& b = g_drawBounds[key];
    const bool stale = b.buffers[0] && (g_bufferGeneration[b.buffers[0]] != b.generation[0] ||
                                        (b.buffers[1] && g_bufferGeneration[b.buffers[1]] != b.generation[1]));
    if (stale) {
        g_bufferCopies.erase(b.buffers[0]);
        if (b.buffers[1])
            g_bufferCopies.erase(b.buffers[1]);
        b = DrawBounds{};
    }
    if (!b.buffers[0] && !b.valid) {
        DrawBounds measured;
        measured.valid = MeasureDraw(draw, measured);
        if (!measured.buffers[0])
            measured.buffers[0] = ~0u;  // (tried: not measurable, not tried again)
        b = measured;
    }
    return &b;
}

bool TooBigToCast(const DrawCall& draw, const GLfloat uploaded[16])
{
    g_castBox = nullptr;
    g_castBoxAway = -1.0;
    const SkinnedProgram* skin = FindSkinned(g_program);
    if (skin && skin->bones != 0)
        return false;  // (a rider: its bones place it)
    // (Geometry the game rewrites while running isn't measured: it casts as before.)
    DrawBounds* cached = CachedBounds(draw);
    if (!cached)
        return false;
    DrawBounds& b = *cached;
    if (!b.valid)
        return false;
    g_castBox = &b;
    // Its box in eye space (u_modelview as drawn), then across and up in the world.
    double view[16], up[3];
    if (!postfx::FrameRenderedView(view, up))
        return false;
    const double upEye[3] = { view[0] * up[0] + view[4] * up[1] + view[8] * up[2], view[1] * up[0] + view[5] * up[1] + view[9] * up[2],
                              view[2] * up[0] + view[6] * up[1] + view[10] * up[2] };
    // (The box's corners in eye space, all eight at once: its middle there, and how far it reaches
    // along each axis - the absolute matrix times its half-size. The same as turning each corner and
    // taking the least and most, for less: this runs for every draw the game makes.)
    double mid[3], half[3], reach[3], middle[3];
    for (int k = 0; k < 3; ++k) {
        mid[k] = 0.5 * (static_cast<double>(b.lo[k]) + b.hi[k]);
        half[k] = 0.5 * (static_cast<double>(b.hi[k]) - b.lo[k]);
    }
    for (int r = 0; r < 3; ++r) {
        middle[r] = uploaded[r] * mid[0] + uploaded[4 + r] * mid[1] + uploaded[8 + r] * mid[2] + uploaded[12 + r];
        reach[r] = std::fabs(uploaded[r]) * half[0] + std::fabs(uploaded[4 + r]) * half[1] + std::fabs(uploaded[8 + r]) * half[2];
    }
    // (How far the box is from the camera at the nearest: in eye space, then in the world's units - the
    // sun's view is the world's, turned. Only with a view that is turned and evenly scaled, as the
    // game's is: otherwise not known.)
    {
        double s2[3], d2 = 0.0;
        for (int c = 0; c < 3; ++c)
            s2[c] = view[4 * c] * view[4 * c] + view[4 * c + 1] * view[4 * c + 1] + view[4 * c + 2] * view[4 * c + 2];
        const double most = std::fmax(s2[0], std::fmax(s2[1], s2[2])), least = std::fmin(s2[0], std::fmin(s2[1], s2[2]));
        const double d01 = view[0] * view[4] + view[1] * view[5] + view[2] * view[6];
        const double d02 = view[0] * view[8] + view[1] * view[9] + view[2] * view[10];
        const double d12 = view[4] * view[8] + view[5] * view[9] + view[6] * view[10];
        if (least > 1e-12 && most < least * 1.002 && std::fabs(d01) + std::fabs(d02) + std::fabs(d12) < 1e-3 * least) {
            for (int r = 0; r < 3; ++r) {
                const double e = std::fmax(0.0, std::fabs(middle[r]) - reach[r]);
                d2 += e * e;
            }
            g_castBoxAway = std::sqrt(d2 / most);
        }
    }
    // Its lowest point above the camera: the middle's height, less how far the box reaches down.
    double lowest = middle[0] * upEye[0] + middle[1] * upEye[1] + middle[2] * upEye[2];
    for (int k = 0; k < 3; ++k)
        lowest -= std::fabs(uploaded[4 * k] * upEye[0] + uploaded[4 * k + 1] * upEye[1] + uploaded[4 * k + 2] * upEye[2]) * half[k];
    const double u = 3.2808;  // (game units: feet)
    const double across = 2.0 * std::sqrt(reach[0] * reach[0] + reach[1] * reach[1] + reach[2] * reach[2]);
    const bool tooBig = across > 80.0 * u;
    // All of it well above the camera: a stadium's upper stands, its lights and roof panels - but
    // only where the track is a stadium (something far too big has been seen). Elsewhere it's a
    // tree on a hill, or another rider up the hill from you, and it casts: left out, its shadow
    // only came in once you got up close to it.
    if (tooBig && !g_stadiumTrack) {
        g_stadiumTrack = true;
        Log("postfx: shadow map: this track has a stadium (an object %.0f m across): objects all overhead are left out too",
            across / u);
    }
    const bool overhead = g_stadiumTrack && lowest > 12.0 * u;
    if ((tooBig || overhead) && !b.logged && g_loggedBigCasters < 12) {
        b.logged = true;
        ++g_loggedBigCasters;
        Log("postfx: shadow map: left out an object %s (%.0f m across, its lowest point %.0f m above the camera; program %u, "
            "%d indices): the stadium's stands or roof would shade the whole track", tooBig ? "far bigger than anything on a track" : "all overhead",
            across / u, lowest / u, g_program, draw.count);
    }
    return tooBig || overhead;
}

// Your rider's pieces the game left out (your body, in first person: it draws only your arms and
// legs), drawn into the shadow map right along with a piece of your rider it does draw - with the
// game's own state for your rider at that moment (its program, its bones, everything it set), only
// the piece's own vertex array and its bones taken in its own order from the ones the game uploaded.
// Repeated later instead, from what was kept (CastRiderPieces), they were drawn but came out invisible
// in the game: your first-person shadow had no torso. Once a frame, inside the caller's shadow draw,
// into the cascade it's drawing now. Returns how many were drawn.
int DrawRealBodyAlong(const SkinnedProgram* skin, bool firstCascade)
{
    if (!skin || skin->bones <= 0 || skin->centres < skin->bones || skin->positions < skin->bones ||
        skin->rotations < skin->bones || !real_glBindVertexArray || !real_glUniform1i)
        return 0;
    if (firstCascade && g_realBodyFrame == g_frameNumber)
        return 0;  // (once a frame: the first piece of your rider drawn)
    const double same = 1e-3 * 3.2808;
    int drawn = 0;
    GLfloat centre[kMaxBones * 3], position[kMaxBones * 3], rotation[kMaxBones * 9];
    for (const KeptRiderPiece& piece : g_riderPieces) {
        if (!piece.used || !piece.leftOut || piece.count <= 0 || piece.count > kMaxBones)
            continue;
        const auto element = g_elementBuffers.find(piece.caster.vao);
        if (piece.caster.draw.kind != DrawCall::Arrays &&
            (element == g_elementBuffers.end() || element->second != piece.caster.elementBuffer))
            continue;  // (its vertex array was given other indices since)
        bool all = true;
        for (int b = 0; b < piece.count && all; ++b) {
            const GLfloat* c = piece.centre + b * 3;
            bool found = false;
            for (int k = 0; k < skin->bones && !found; ++k) {
                const GLfloat* o = skin->centre + k * 3;
                if (std::fabs(o[0] - c[0]) + std::fabs(o[1] - c[1]) + std::fabs(o[2] - c[2]) > same)
                    continue;
                found = true;
                std::copy(o, o + 3, centre + b * 3);
                std::copy(skin->position + k * 3, skin->position + k * 3 + 3, position + b * 3);
                std::copy(skin->rotation + k * 9, skin->rotation + k * 9 + 9, rotation + b * 9);
            }
            all = found;
        }
        if (!all)
            continue;
        UploadSkinnedVectors(skin->centreLoc, piece.count, centre, skin->positionArb);
        UploadSkinnedVectors(skin->positionLoc, piece.count, position, skin->positionArb);
        UploadSkinnedRotations(skin->rotationLoc, piece.count, skin->transposed, rotation, skin->rotationArb);
        real_glUniform1i(skin->countLoc, piece.count);
        real_glBindVertexArray(piece.caster.vao);
        Replay(piece.caster.draw);
        ++drawn;
    }
    if (drawn) {
        // The game's own again: its vertex array and its bones for this draw.
        real_glBindVertexArray(g_vao);
        UploadSkinnedVectors(skin->centreLoc, skin->centres, skin->centre, skin->positionArb);
        UploadSkinnedVectors(skin->positionLoc, skin->positions, skin->position, skin->positionArb);
        UploadSkinnedRotations(skin->rotationLoc, skin->rotations, skin->transposed, skin->rotation, skin->rotationArb);
        real_glUniform1i(skin->countLoc, skin->bones);
    }
    return drawn;
}

// The same, held back instead (HoldBackRider): each left-out piece as the piece of yours just held
// back - its program, textures, uniforms, attributes, matrices and cascades - with its own vertex
// array and draw call, and its bones taken from that piece's by their rest positions.
int HoldBackRealBody(const SkinnedProgram* skin, const DeferredCaster& drawn)
{
    if (!skin || skin->bones <= 0 || skin->centres < skin->bones || skin->positions < skin->bones ||
        skin->rotations < skin->bones)
        return 0;
    const double same = 1e-3 * 3.2808;
    int held = 0;
    for (const KeptRiderPiece& piece : g_riderPieces) {
        if (!piece.used || !piece.leftOut || piece.count <= 0 || piece.count > kMaxBones)
            continue;
        if (g_deferredCasters.size() >= 8192)
            break;
        const auto element = g_elementBuffers.find(piece.caster.vao);
        if (piece.caster.draw.kind != DrawCall::Arrays &&
            (element == g_elementBuffers.end() || element->second != piece.caster.elementBuffer))
            continue;  // (its vertex array was given other indices since)
        CasterBones bones;
        bones.count = piece.count;
        bones.transposed = skin->transposed;
        bool all = true;
        for (int b = 0; b < piece.count && all; ++b) {
            const GLfloat* c = piece.centre + b * 3;
            bool found = false;
            for (int k = 0; k < skin->bones && !found; ++k) {
                const GLfloat* o = skin->centre + k * 3;
                if (std::fabs(o[0] - c[0]) + std::fabs(o[1] - c[1]) + std::fabs(o[2] - c[2]) > same)
                    continue;
                found = true;
                std::copy(o, o + 3, bones.centre + b * 3);
                std::copy(skin->position + k * 3, skin->position + k * 3 + 3, bones.position + b * 3);
                std::copy(skin->rotation + k * 9, skin->rotation + k * 9 + 9, bones.rotation + b * 9);
            }
            all = found;
        }
        if (!all)
            continue;
        DeferredCaster c = drawn;
        c.moving = true;
        c.vao = piece.caster.vao;
        c.elementBuffer = piece.caster.elementBuffer;
        c.draw = piece.caster.draw;
        c.vaoGen = g_vaoGeneration[c.vao];
        c.bones = static_cast<int>(g_casterBones.size());
        g_casterBones.push_back(bones);
        g_deferredCasters.push_back(c);
        ++held;
    }
    return held;
}

bool InverseAffine(const double m[16], double out[16]);

// Whether the rigid draw about to be made, within 6 m of a rider, is of a bike's mesh rather than a track's
// object: by how its copies move. A bike's part travels with its rider; a tuff block stays where it is while
// a rider comes up to it and goes by. Counted up for the mesh, over every copy of it near any rider: a copy
// that moved on a little since the frame before (a bike's), one still at the same spot though the rider
// nearest it has ridden on by over a metre (an object's). The same rider all along: paused in a replay with the
// camera flown about, a rider going out of the picture left the next one - a flagger some metres off - nearest
// to their bike, "gone by", and every part of it was an object's for good. Learnt from 6 m out, before it could be taken
// for a bike's part (3 m). Nothing counted yet (all standing still, at the gate): a bike's if it leans at all
// - an object without a collision shape is placed exactly upright. (Leaning alone isn't enough: the game moves
// the ones with a shape, tuff blocks among them, as bodies, and they settle leaning on the ground.)
struct BesideMesh {
    struct Copy {
        double at[3] = {};   // its origin in the world
        float first[3] = {}, rider[3] = {};  // where the rider nearest it was when it was first at this spot, and is now
    };
    GLuint   program = 0, vao = 0;
    DrawCall draw;
    unsigned vaoEpoch = 0;  // (its vertex array then: another track's is new)
    unsigned frame = 0;     // the frame now is of
    std::vector<Copy> now, last;
    int      still = 0, moving = 0;
    bool     leans = false;
    unsigned told = 0;      // (F11's log: the frame it was listed in)
};
std::unordered_map<unsigned long long, BesideMesh> g_besideMeshes;

bool BikeMesh(const DrawCall& draw, const GLfloat raw[16], double riderMetres, const float rider[3])
{
    static unsigned frame = ~0u;
    static bool haveView = false;
    static double inv[16], up[3];
    if (frame != g_frameNumber) {  // (the view as the game has it: what a camera mod does to it isn't movement)
        frame = g_frameNumber;
        double view[16], rendered[16];
        haveView = postfx::FrameRawView(view) && InverseAffine(view, inv) && postfx::FrameRenderedView(rendered, up);
    }
    if (!haveView)
        return true;  // (not known: as a bike's part)
    unsigned long long key = 1469598103934665603ull;
    const auto Mix = [&key](unsigned long long v) { key ^= v + 0x9E3779B97F4A7C15ull + (key << 6) + (key >> 2); };
    Mix(g_program);
    Mix(g_vao);
    Mix(static_cast<unsigned long long>(draw.kind) << 32 | draw.mode);
    Mix(static_cast<unsigned long long>(static_cast<unsigned>(draw.count)) << 32 | static_cast<unsigned>(draw.first));
    Mix(reinterpret_cast<uintptr_t>(draw.indices));
    if (g_besideMeshes.size() > 20000)
        g_besideMeshes.clear();
    BesideMesh& mesh = g_besideMeshes[key];
    const unsigned vaoEpoch = g_vaoEpoch[g_vao];
    if (mesh.program != g_program || mesh.vao != g_vao || mesh.draw.kind != draw.kind || mesh.draw.mode != draw.mode ||
        mesh.draw.count != draw.count || mesh.draw.first != draw.first || mesh.draw.indices != draw.indices ||
        mesh.vaoEpoch != vaoEpoch) {
        mesh = BesideMesh{};
        mesh.program = g_program;
        mesh.vao = g_vao;
        mesh.draw = draw;
        mesh.vaoEpoch = vaoEpoch;
    }
    if (mesh.frame != g_frameNumber) {
        if (mesh.frame + 1 == g_frameNumber)
            std::swap(mesh.last, mesh.now);
        else
            mesh.last.clear();  // (not near a rider the frame before)
        mesh.now.clear();
        mesh.frame = g_frameNumber;
    }
    const double u = 3.2808;  // (game units: feet)
    BesideMesh::Copy copy;
    double axis[3], length2 = 0.0, along = 0.0;
    for (int r = 0; r < 3; ++r) {
        copy.at[r] = inv[r] * raw[12] + inv[4 + r] * raw[13] + inv[8 + r] * raw[14] + inv[12 + r];
        axis[r] = inv[r] * raw[4] + inv[4 + r] * raw[5] + inv[8 + r] * raw[6];
        length2 += axis[r] * axis[r];
        along += axis[r] * up[r];
    }
    // (Off the vertical by more than 0.1 degrees; what rounding leaves an upright one is a hundredth of that.)
    mesh.leans = mesh.leans || length2 - along * along > length2 * (0.0017 * 0.0017);
    std::copy(rider, rider + 3, copy.first);
    std::copy(rider, rider + 3, copy.rider);
    const BesideMesh::Copy* before = nullptr;
    double nearest = (0.6 * u) * (0.6 * u);  // (further than that in a frame is another copy, or a reset)
    for (const BesideMesh::Copy& c : mesh.last) {
        double d2 = 0.0;
        for (int r = 0; r < 3; ++r)
            d2 += (c.at[r] - copy.at[r]) * (c.at[r] - copy.at[r]);
        if (d2 < nearest) {
            nearest = d2;
            before = &c;
        }
    }
    if (before && nearest < (0.02 * u) * (0.02 * u)) {
        const auto Apart = [](const float a[3], const float b[3]) {
            return std::sqrt(static_cast<double>((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])));
        };
        if (Apart(rider, before->rider) < 1.5 * u)  // (else another rider's the nearest now: from here on)
            std::copy(before->first, before->first + 3, copy.first);
        std::copy(before->at, before->at + 3, copy.at);  // (the spot it was first at: not crept away from)
        if (Apart(rider, copy.first) > 1.0 * u)
            ++mesh.still;
    } else if (before) {
        ++mesh.moving;
    }
    if (mesh.now.size() < 64)
        mesh.now.push_back(copy);
    if (mesh.still + mesh.moving > 4000) {  // (the latest counts most)
        mesh.still /= 2;
        mesh.moving /= 2;
    }
    const bool bike = mesh.still != mesh.moving ? mesh.moving > mesh.still : mesh.leans;
    if (postfx::PicturesThisFrame() && mesh.told != g_frameNumber) {
        mesh.told = g_frameNumber;
        Log("trace: beside a rider: program %u, vertex array %u, %d indices, %.1f m from one: %s (moved on %d, stood still %d%s)",
            g_program, g_vao, draw.count, riderMetres, bike ? "a bike's part" : "an object", mesh.moving, mesh.still,
            mesh.leans ? ", leans" : "");
    }
    return bike;
}

// Whether a 3D draw is a bike's part or a rider (for the shadow toggles and the experimental model
// look). A rider: drawn with bones. A bike's part (or a helmet): small - its box under 4 m across -
// within 3 m of a rider's hips (last frame's), and of a mesh that moves as a bike's does (BikeMesh).
// Asked once per draw (g_drawSerial): BikeMesh learns from each asking.
bool BikeOrRiderDraw(const DrawCall& draw, const ProgramModelview& mv)
{
    static unsigned long long askedSerial = ~0ull;
    static bool answer = false;
    if (askedSerial == g_drawSerial)
        return answer;
    askedSerial = g_drawSerial;
    const SkinnedProgram* skin = FindSkinned(g_program);
    bool bikeOrRider = skin && skin->bones != 0;
    if (!bikeOrRider) {
        static unsigned hipsFrame = ~0u;
        static float hips[64][3], hipsWorld[64][3];
        static int hipsCount = 0;
        if (hipsFrame != g_frameNumber) {
            hipsFrame = g_frameNumber;
            hipsCount = postfx::LastRiderHipsEye(hips, 64);
            postfx::LastRiderHipsWorld(hipsWorld, 64);
        }
        const GLfloat* m = mv.uploaded;
        float at[3] = { m[12], m[13], m[14] };  // (its origin; its box's middle if measured)
        // (First by its origin alone - a bike's parts are placed at the bike: anything placed more than 6 m
        // from every rider isn't one, and is let go without its box looked up. Most of a track goes here.)
        bool nearARider = false;
        const float roughly = 6.0f * 3.2808f;
        for (int h = 0; h < hipsCount && !nearARider; ++h) {
            const float dx = at[0] - hips[h][0], dy = at[1] - hips[h][1], dz = at[2] - hips[h][2];
            nearARider = dx * dx + dy * dy + dz * dz < roughly * roughly;
        }
        bool small = nearARider;
        const DrawBounds* b = nearARider ? CachedBounds(draw) : nullptr;
        if (b && b->valid) {
            double reach2 = 0.0;
            for (int r = 0; r < 3; ++r) {
                double reach = 0.0, middle = m[12 + r];
                for (int k = 0; k < 3; ++k) {
                    middle += m[4 * k + r] * 0.5 * (static_cast<double>(b->lo[k]) + b->hi[k]);
                    reach += std::fabs(m[4 * k + r]) * 0.5 * (static_cast<double>(b->hi[k]) - b->lo[k]);
                }
                at[r] = static_cast<float>(middle);
                reach2 += reach * reach;
            }
            small = std::sqrt(reach2) < 2.0 * 3.2808;  // (half across: under 2 m)
        }
        if (small) {
            float nearest2 = 1e12f;
            int nearest = 0;
            for (int h = 0; h < hipsCount; ++h) {
                const float dx = at[0] - hips[h][0], dy = at[1] - hips[h][1], dz = at[2] - hips[h][2];
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 < nearest2) {
                    nearest2 = d2;
                    nearest = h;
                }
            }
            const double metres = std::sqrt(static_cast<double>(nearest2)) / 3.2808;
            const bool bike = BikeMesh(draw, mv.raw, metres, hipsWorld[nearest]);  // (asked out to 6 m: it learns there)
            bikeOrRider = bike && metres < 3.0;
        }
    }
    answer = bikeOrRider;
    return answer;
}

// Whether a held-back rigid draw may move (postfx ShadowCache): placed within 6 m of a rider's hips (a bike's
// parts, what a rider knocks over, the start gate) - or no rider known yet. Everything else is scenery: its
// shadow kept, drawn anew a cascade a frame. (By its origin: a mesh placed in world space has the track's.)
bool MayMove(const GLfloat* modelview)
{
    static unsigned hipsFrame = ~0u;
    static float hips[65][3];
    static int hipsCount = 0;
    if (hipsFrame != g_frameNumber) {
        hipsFrame = g_frameNumber;
        hipsCount = postfx::LastRiderHipsEye(hips, 64);
        if (postfx::OwnRiderEye(hips[hipsCount]))
            ++hipsCount;
    }
    // (Tests: MXCAM_TEST_SCENERY_STILL - with no rider in the scene, everything taken for scenery, to compare.)
    static const bool testStill = GetEnvironmentVariableA("MXCAM_TEST_SCENERY_STILL", nullptr, 0) > 0;
    if (hipsCount == 0)
        return !testStill;
    const float roughly = 6.0f * 3.2808f;
    for (int h = 0; h < hipsCount; ++h) {
        const float dx = modelview[12] - hips[h][0], dy = modelview[13] - hips[h][1], dz = modelview[14] - hips[h][2];
        if (dx * dx + dy * dy + dz * dz < roughly * roughly)
            return true;
    }
    return false;
}

// The scenery's record for this draw, where it stands (its light modelview's place, made the world's: to a
// quarter of a unit - one that comes out on the other side of that is a new one, only drawn a few frames more).
KeptPiece* KeptPieceOf(const DeferredCaster& c)
{
    double camera[3];
    postfx::ShadowCacheCamera(camera);
    unsigned long long key = 1469598103934665603ull;
    const auto Add = [&key](unsigned long long v) {
        key = (key ^ v) * 1099511628211ull;
        key ^= key >> 29;
    };
    Add(c.vao);
    Add(c.program);
    Add(static_cast<unsigned long long>(c.draw.count));
    Add(static_cast<unsigned long long>(c.draw.first));
    Add(static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(c.draw.indices)));
    for (int i = 0; i < 3; ++i)
        Add(static_cast<unsigned long long>(std::llround((static_cast<double>(c.lightModelview[12 + i]) + camera[i]) * 4.0)));
    KeptPiece* found = g_keptBefore ? g_keptBefore->next : nullptr;
    if (!found || found->key != key) {  // (looked up only where the order changed)
        found = &g_keptPieces[key];
        found->key = key;
        if (g_keptBefore)
            g_keptBefore->next = found;
    }
    g_keptBefore = found;
    KeptPiece& piece = *found;
    if (piece.last != g_frameNumber) {  // (the same again in a frame: as it was)
        piece.still = piece.last + 1 == g_frameNumber;
        piece.last = g_frameNumber;
    }
    return &piece;
}

// The records of what's gone (a track left, what's been knocked about), now and then. (Once the casters are drawn:
// they hold on to theirs.)
void ForgetKeptPieces()
{
    static unsigned swept = 0;
    if (g_frameNumber - swept < 600 && g_keptPieces.size() < 20000)
        return;
    swept = g_frameNumber;
    g_keptBefore = nullptr;
    for (auto& [key, piece] : g_keptPieces)
        piece.next = nullptr;
    for (auto it = g_keptPieces.begin(); it != g_keptPieces.end();)
        it = g_frameNumber - it->second.last > 120 ? g_keptPieces.erase(it) : std::next(it);
}

void TrickCastSwap(ProgramModelview& modelview);  // (tricks, below)
struct TrickCast {  // your rider's or helmet's draw in a trick: as it's drawn while this lives, then as the game had it
    ProgramModelview& modelview;
    explicit TrickCast(ProgramModelview& m) : modelview(m) { TrickCastSwap(modelview); }
    ~TrickCast() { TrickCastSwap(modelview); }
};
void CastShadow(const DrawCall& draw)
{
    const auto mv = g_programModelview.find(g_program);
    const bool scene3d = mv != g_programModelview.end() && mv->second.frame == g_frameNumber &&
                         mv->second.kind == ModelviewKind::Scene && !mv->second.transposed && mv->second.location >= 0 &&
                         HasTranslation(mv->second.uploaded);
    // (For the trace: what becomes of the game's draws right around your rider - your bike, your rider.)
    bool nearYou = false;
    if (scene3d) {
        const GLfloat* m = mv->second.uploaded;
        float at[3] = { m[12], m[13], m[14] }, you[3];
        const SkinnedProgram* skin = FindSkinned(g_program);
        if (skin && skin->bones > 0 && skin->positions > 0)
            for (int r = 0; r < 3; ++r)
                at[r] = m[r] * skin->position[0] + m[4 + r] * skin->position[1] + m[8 + r] * skin->position[2] + m[12 + r];
        if (postfx::OwnRiderEye(you)) {
            const float dx = at[0] - you[0], dy = at[1] - you[1], dz = at[2] - you[2];
            nearYou = dx * dx + dy * dy + dz * dz < (2.5f * 3.2808f) * (2.5f * 3.2808f);
        }
    }
    if (nearYou)
        postfx::NoteNearCast(0);
    // See-through draws (kicked-up dirt, dust, smoke) don't write depth: they would cast solid
    // squares. (Blending alone says nothing: the game leaves it on for solid objects too.)
    if (!g_depthWrites) {
        // (Asked of GL itself: depth writes turned back on some other way than glDepthMask - a
        // glPopAttrib - left every draw after taken for see-through, casting nothing. Only asked
        // when it says off, which is a few draws a frame.)
        GLint mask = 0;
        if (!real_glGetIntegerv)
            real_glGetIntegerv = reinterpret_cast<PFN_GetIntegerv>(GetRealGLFunction("glGetIntegerv"));
        if (real_glGetIntegerv)
            real_glGetIntegerv(GL_DEPTH_WRITEMASK, &mask);
        if (mask) {
            g_depthWrites = true;
            postfx::NoteCast(7);
            static bool logged = false;
            if (!logged) {
                logged = true;
                Log("postfx: shadow map: depth writes were back on without a glDepthMask call: the draws after it are taken as solid again");
            }
        } else {
            postfx::NoteCast(4);
            if (nearYou)
                postfx::NoteNearCast(4);
            return;
        }
    }
    if (!scene3d) {
        postfx::NoteCast(6);
        return;  // not a 3D object this frame (or the sky, which has no position)
    }
    postfx::NoteCast(0);
    {
        const GLfloat* m = mv->second.uploaded;
        postfx::NoteCastDistance(std::sqrt(m[12] * m[12] + m[13] * m[13] + m[14] * m[14]) / 3.2808);
    }
    const auto projection = g_programProjection.find(g_program);
    if (projection == g_programProjection.end() || projection->second.location < 0)
        return;
    const PFN_UniformMatrix4fv upload = real_glUniformMatrix4fv ? real_glUniformMatrix4fv : real_glUniformMatrix4fvARB;
    if (!upload)
        return;

    // Rigid parts near the camera (your bike's wheels among them, see KeepOrCastWheels).
    const GLfloat* raw = mv->second.raw;
    if (g_nearDraws.size() < kMaxNearDraws && raw[12] * raw[12] + raw[13] * raw[13] + raw[14] * raw[14] <
        kNearDrawRange * kNearDrawRange && StaticDraw(draw)) {
        NearDraw candidate;
        candidate.caster = MakeCaster(draw, mv->second.location, projection->second.location);
        std::copy(raw, raw + 16, candidate.raw);
        std::copy(mv->second.uploaded, mv->second.uploaded + 16, candidate.uploaded);
        std::copy(projection->second.value, projection->second.value + 16, candidate.projection);
        g_nearDraws.push_back(candidate);
    }
    // Skinned draws near the camera (your rider's pieces among them, see CastRiderPieces), with
    // the game's own bones.
    if (const SkinnedProgram* skin = FindSkinned(g_program)) {
        const int n = skin->bones;
        if (n >= 2 && n <= kMaxBones && skin->centres >= n && skin->positions >= n && skin->rotations >= n &&
            skin->centreLoc >= 0 && skin->positionLoc >= 0 && skin->rotationLoc >= 0 && skin->countLoc >= 0 &&
            StaticBuffers(draw) && (g_riderDraws.size() < kMaxRiderDraws || (postfx::NoteRiderDrawDropped(), false))) {
            const GLfloat* m = raw;
            const GLfloat* b = skin->position;
            const float x = m[0] * b[0] + m[4] * b[1] + m[8] * b[2] + m[12], y = m[1] * b[0] + m[5] * b[1] + m[9] * b[2] + m[13],
                        z = m[2] * b[0] + m[6] * b[1] + m[10] * b[2] + m[14];
            if (x * x + y * y + z * z < kNearDrawRange * kNearDrawRange) {
                g_riderDraws.emplace_back();
                RiderDraw& r = g_riderDraws.back();
                r.caster = MakeCaster(draw, mv->second.location, projection->second.location);
                r.bones.count = n;
                r.bones.transposed = skin->transposed;
                std::copy(skin->centre, skin->centre + n * 3, r.bones.centre);
                std::copy(skin->position, skin->position + n * 3, r.bones.position);
                std::copy(skin->rotation, skin->rotation + n * 9, r.bones.rotation);
                std::copy(raw, raw + 16, r.raw);
            }
        }
    }

    if (!postfx::WantsShadowCasters())
        return;  // (collected for the tire dirt's mask only)
    const TrickCast trickCast(mv->second);  // (in a trick: the shadow of the pose drawn, from here on)
    // Bike & rider shadows / Object shadows (Config::shadowBikes, shadowObjects): which of them cast
    // (BikeOrRiderDraw). Everything else is an object: track objects, trees, stands.
    const Config& shadowCfg = GetConfig();
    if (!shadowCfg.shadowBikes || !shadowCfg.shadowObjects) {
        const bool bikeOrRider = BikeOrRiderDraw(draw, mv->second);
        if (bikeOrRider ? !shadowCfg.shadowBikes : !shadowCfg.shadowObjects) {
            postfx::NoteCast(3);
            if (nearYou)
                postfx::NoteNearCast(3);
            return;
        }
    }
    if (TooBigToCast(draw, mv->second.uploaded)) {
        postfx::NoteCast(2);
        if (nearYou)
            postfx::NoteNearCast(2);
        return;
    }
    // Riders are skinned: their bones are placed in the world, and the modelview is the bare view.
    float anchor[3];
    const float* anchorEye = nullptr;
    if (const SkinnedProgram* skin = FindSkinned(g_program)) {
        if (skin->bones > 0 && skin->positions > 0) {
            const GLfloat* m = mv->second.uploaded;
            const GLfloat* b = skin->position;
            for (int r = 0; r < 3; ++r)
                anchor[r] = m[r] * b[0] + m[4 + r] * b[1] + m[8 + r] * b[2] + m[12 + r];
            anchorEye = anchor;
        }
    }
    // Measured and wholly further from the camera than the shadow map reaches: nothing of it can land in
    // any cascade, so it's left out here, without working out where it would (ShadowMatrices). Most of a
    // track's scenery, every frame. (Tests: MXCAM_TEST_NO_FAR_SKIP - each worked out, as before.)
    static const bool noFarSkip = GetEnvironmentVariableA("MXCAM_TEST_NO_FAR_SKIP", nullptr, 0) > 0;
    double shadowReach = 0.0;
    if (!noFarSkip && g_castBox && !anchorEye && g_castBoxAway >= 0.0 && postfx::ShadowReach(&shadowReach) &&
        g_castBoxAway > shadowReach) {
        postfx::NoteBoxedOut();
        postfx::NoteCast(3);
        if (nearYou)
            postfx::NoteNearCast(3);
        return;
    }
    float lightModelview[16];
    unsigned cascades = 0;
    if (!postfx::ShadowMatrices(mv->second.uploaded, anchorEye, lightModelview, &cascades, g_castBox ? g_castBox->lo : nullptr,
                                g_castBox ? g_castBox->hi : nullptr)) {
        postfx::NoteCast(3);
        if (nearYou)
            postfx::NoteNearCast(3);
        return;
    }
    if (nearYou)
        postfx::NoteNearCast(CanHoldBack(draw, mv->second.uploaded) ? 5 : 1);  // (5: held back to be repeated later)


    // Static scenery and every bike's parts (not skinned, its geometry in buffers nothing rewrites
    // while running): held back and drawn with the others in one go before the shadows are applied
    // (FlushShadowCasters).
    if (CanHoldBack(draw, mv->second.uploaded)) {
        DeferredCaster c = MakeCaster(draw, mv->second.location, projection->second.location);
        std::copy(lightModelview, lightModelview + 16, c.lightModelview);
        c.cascades = cascades;
        c.moving = MayMove(mv->second.uploaded);
        if (!c.moving && postfx::ShadowCacheOn())
            c.kept = KeptPieceOf(c);
        if (g_deferredCasters.size() < 8192) {
            g_deferredCasters.push_back(c);
            postfx::NoteCast(5);
            return;
        }
    }
    // A rider's body (skinned: its bones change from draw to draw, so not held back above):
    // held back too, with a copy of the bones it was drawn with, and drawn with them again in the
    // batch, as the pieces of your rider the game leaves out are. Each cast one at a time switched
    // to the shadow map and back (~15-20 us): a lobby's riders cost ~90 of those a frame. Your own too
    // (with what the game leaves out of you); never a vertex array the game re-points.
    if (HoldBackRider(draw, anchorEye, lightModelview, cascades, mv->second.location, projection->second.location)) {
        postfx::NoteCast(5);
        return;
    }
    postfx::NoteCast(1);
    if (!real_glDrawElements)
        real_glDrawElements = reinterpret_cast<PFN_DrawElements>(GetRealGLFunction("glDrawElements"));
    if (!real_glDrawArrays)
        real_glDrawArrays = reinterpret_cast<PFN_DrawArrays>(GetRealGLFunction("glDrawArrays"));
    if (!postfx::BeginShadowDraw())
        return;
    ++g_castAtOnce;
    ShadowPassFlag(g_program, true);
    // Your torso and head hidden on screen (Config::hideOwnBody) still cast their shadow: the
    // game's own bones for the shadow, ours again after.
    SkinnedProgram* hiddenBody = FindSkinned(g_program);
    if (hiddenBody && !(hiddenBody->positionEdited || hiddenBody->rotationEdited))
        hiddenBody = nullptr;
    if (hiddenBody) {
        UploadSkinnedVectors(hiddenBody->positionLoc, hiddenBody->positions, hiddenBody->position, hiddenBody->positionArb);
        UploadSkinnedRotations(hiddenBody->rotationLoc, hiddenBody->rotations, hiddenBody->transposed,
                               hiddenBody->rotation, hiddenBody->rotationArb);
        static bool logged = false;
        if (!logged) {
            logged = true;
            Log("postfx: shadow map: your hidden torso still casts its shadow (program %u)", g_program);
        }
    }
    // A piece of your rider (one of its bones at your rider's hips): the pieces of it the game left
    // out are drawn right along with it (DrawRealBodyAlong).
    const SkinnedProgram* yours = nullptr;
    if (const SkinnedProgram* skin = FindSkinned(g_program)) {
        float hips[3];
        if (skin->bones > 0 && skin->positions >= skin->bones && g_realBodyFrame != g_frameNumber && postfx::CameraAtYourHead() &&
            postfx::OwnHipsEye(hips)) {
            const GLfloat* m = mv->second.uploaded;
            const float tight = (0.05f * 3.2808f) * (0.05f * 3.2808f);
            for (int b = 0; b < skin->bones && !yours; ++b) {
                const GLfloat* p = skin->position + b * 3;
                float d2 = 0;
                for (int r = 0; r < 3; ++r) {
                    const float e = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r] - hips[r];
                    d2 += e * e;
                }
                if (d2 < tight)
                    yours = skin;
            }
        }
    }
    int realBody = 0;
    upload(mv->second.location, 1, GL_FALSE, lightModelview);
    for (int i = 0; i < postfx::ShadowCascades(); ++i) {  // into each cascade it reaches
        if (!(cascades & (1u << i)))
            continue;
        float lightProjection[16];
        postfx::UseShadowCascade(i, lightProjection);
        upload(projection->second.location, 1, GL_FALSE, lightProjection);
        Replay(draw);
        if (yours) {
            const int n = DrawRealBodyAlong(yours, realBody == 0);
            realBody = std::max(realBody, n);
        }
    }
    if (yours && realBody > 0) {
        g_realBodyFrame = g_frameNumber;
        postfx::NoteRealBodyDrawn(realBody);
        static bool logged = false;
        if (!logged) {
            logged = true;
            Log("postfx: shadow map: %d piece(s) of your rider the game leaves out (your body) cast along with one it draws, "
                "with your rider's own bones", realBody);
        }
    }
    upload(mv->second.location, 1, GL_FALSE, mv->second.uploaded);
    upload(projection->second.location, 1, GL_FALSE, projection->second.value);
    if (hiddenBody) {
        UploadSkinnedVectors(hiddenBody->positionLoc, hiddenBody->positions, hiddenBody->hiddenPosition,
                             hiddenBody->positionArb);
        UploadSkinnedRotations(hiddenBody->rotationLoc, hiddenBody->rotations, hiddenBody->transposed,
                               hiddenBody->hiddenRotation, hiddenBody->rotationArb);
    }
    ShadowPassFlag(g_program, false);
    postfx::EndShadowDraw();
}

// ---- Parts of your bike and rider the game leaves out ---------------------------------------
// In first person the game doesn't draw your helmet, your rear wheel or the swingarm (a capture:
// 7 rigid parts around your rider in third person, 4 in first), so they'd cast no shadow. While the
// game draws a part that rides on your torso bone (the helmet: it keeps still there while the torso
// moves about on the bike), its draw call is kept with where it sits there; when the game leaves it
// out, it's cast from there with the held-back casters. (Parts that keep still on the bike aren't:
// another rider alongside can too. postfx draws shapes of its own for the back of your bike.)

bool SameDrawCall(const DeferredCaster& a, const DeferredCaster& b)
{
    return a.program == b.program && a.vao == b.vao && a.elementBuffer == b.elementBuffer && a.draw.kind == b.draw.kind &&
           a.draw.mode == b.draw.mode && a.draw.count == b.draw.count && a.draw.type == b.draw.type &&
           a.draw.indices == b.draw.indices && a.draw.first == b.draw.first && a.draw.start == b.draw.start &&
           a.draw.end == b.draw.end;
}

// Column-major 4 x 4 (affine) helpers.
void Mul4(const double a[16], const double b[16], double out[16])
{
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            double sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += a[k * 4 + r] * b[c * 4 + k];
            out[c * 4 + r] = sum;
        }
}

bool InverseAffine(const double m[16], double out[16])
{
    const double a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], i = m[10];
    const double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const double det = a * A + b * B + c * C;
    if (std::fabs(det) < 1e-12)
        return false;
    const double s = 1.0 / det;
    const double inv[9] = { A * s, -(b * i - c * h) * s, (b * f - c * e) * s,
                            B * s, (a * i - c * g) * s, -(a * f - c * d) * s,
                            C * s, -(a * h - b * g) * s, (a * e - b * d) * s };  // row-major
    for (int r = 0; r < 3; ++r) {
        for (int k = 0; k < 3; ++k)
            out[k * 4 + r] = inv[r * 3 + k];
        out[12 + r] = -(inv[r * 3] * m[12] + inv[r * 3 + 1] * m[13] + inv[r * 3 + 2] * m[14]);
        out[r * 4 + 3] = 0;
    }
    out[15] = 1;
    return true;
}

// How far apart two placements are: their origins (units) and their axes (about radians).
void Apart(const double a[16], const double b[16], double* move, double* turn)
{
    const double dx = a[12] - b[12], dy = a[13] - b[13], dz = a[14] - b[14];
    *move = std::sqrt(dx * dx + dy * dy + dz * dz);
    *turn = 0;
    for (int c = 0; c < 3; ++c) {
        const double x = a[c * 4] - b[c * 4], y = a[c * 4 + 1] - b[c * 4 + 1], z = a[c * 4 + 2] - b[c * 4 + 2];
        *turn = std::max(*turn, std::sqrt(x * x + y * y + z * z));
    }
}

void UpdateRiddenParts(const postfx::OwnAnchors& own)
{
    const double now = camera::ContentTime();
    const double dt = g_riddenTime >= 0 ? std::min(std::max(now - g_riddenTime, 0.0), 0.1) : 0.0;
    g_riddenTime = now;
    ++g_riddenFrame;
    double invRaw[16], invAnchor[2][16];
    if (!InverseAffine(own.raw, invRaw))
        return;
    const bool have[2] = { own.bike && InverseAffine(own.bikeWorld, invAnchor[0]),
                           own.torso && InverseAffine(own.torsoWorld, invAnchor[1]) };
    const double u = own.unitsPerMetre;
    // How far a part may stray and still ride on it: the torso carries the helmet exactly; the
    // bike's swingarm moves a little with the suspension.
    const double kAllowed[2] = { 0.10 * u, 0.03 * u };

    for (const NearDraw& drawn : g_nearDraws) {
        const SkinnedProgram* skin = FindSkinned(drawn.caster.program);
        if (!skin || skin->positionLoc < 0)
            continue;  // only the game's model shaders (riders and bikes), not its sprites
        double vm[16], world[16];
        for (int i = 0; i < 16; ++i)
            vm[i] = drawn.raw[i];
        Mul4(invRaw, vm, world);
        const double dx = world[12] - own.riderPosition[0], dy = world[13] - own.riderPosition[1],
                     dz = world[14] - own.riderPosition[2];
        if (dx * dx + dy * dy + dz * dz > (2.5 * u) * (2.5 * u))
            continue;  // not part of your bike or rider
        double rel[2][16];
        for (int a = 0; a < 2; ++a)
            if (have[a])
                Mul4(invAnchor[a], world, rel[a]);

        // Which part: the same draw call, in the same place on you (other bikes can share the model).
        RiddenPart* part = nullptr;
        double best = 0.5 * u;
        for (RiddenPart& p : g_riddenParts) {
            if (!p.used || p.drawnFrame == g_riddenFrame || !SameDrawCall(p.caster, drawn.caster))
                continue;
            const int a = have[1] && p.haveRel[1] ? 1 : have[0] && p.haveRel[0] ? 0 : -1;
            double move = 0, turn = 0;
            if (a >= 0)
                Apart(rel[a], p.rel[a], &move, &turn);
            if (move < best) {
                best = move;
                part = &p;
            }
        }
        if (!part) {
            for (RiddenPart& p : g_riddenParts)
                if (!p.used) {
                    part = &p;
                    break;
                }
            if (!part) {
                if (g_riddenParts.size() >= kMaxRiddenParts)
                    continue;
                g_riddenParts.emplace_back();
                part = &g_riddenParts.back();
            }
            *part = RiddenPart{};
            part->used = true;
        }
        RiddenPart& p = *part;
        p.caster = drawn.caster;
        const auto buffers = g_vaoArrayBuffers.find(drawn.caster.vao);
        p.buffers = buffers != g_vaoArrayBuffers.end() ? buffers->second : std::vector<GLuint>{};
        if (drawn.caster.elementBuffer)
            p.buffers.push_back(drawn.caster.elementBuffer);
        p.drawnFrame = g_riddenFrame;
        if (p.seen > 0) {
            const double mx = world[12] - p.lastWorld[0], my = world[13] - p.lastWorld[1], mz = world[14] - p.lastWorld[2];
            p.travel += std::sqrt(mx * mx + my * my + mz * mz);
        }
        p.lastWorld[0] = world[12];
        p.lastWorld[1] = world[13];
        p.lastWorld[2] = world[14];
        p.seen += std::max(dt, 1e-6);
        const double k = 1.0 - std::exp(-dt / 0.5);
        double score[2] = { 1e9, 1e9 };  // its wobble there against what's allowed there (under 1: rides on it)
        for (int a = 0; a < 2; ++a) {
            if (!have[a])
                continue;
            if (!p.haveRel[a]) {
                std::copy(rel[a], rel[a] + 16, p.mean[a]);
                p.wobble[a] = 0;
            } else {
                double move = 0, turn = 0;
                Apart(rel[a], p.mean[a], &move, &turn);
                const double off = move + 0.5 * u * turn;
                p.wobble[a] += (off * off - p.wobble[a]) * k;
                for (int i = 0; i < 16; ++i)
                    p.mean[a][i] += (rel[a][i] - p.mean[a][i]) * k;
            }
            std::copy(rel[a], rel[a] + 16, p.rel[a]);
            p.haveRel[a] = true;
            score[a] = std::sqrt(p.wobble[a]) / kAllowed[a];
        }
        // On whichever it keeps still on, once it's been seen long enough to tell: clearly stiller
        // there than on the other (the torso moves about on the bike as you ride), or still on both
        // for a long while, or the other isn't found. And only once it has gone 2 m with you: an
        // object standing beside you (the start gate, a block) keeps still on you too while you wait.
        // Only parts that ride on your torso (your helmet) are learnt. Parts that keep still on your
        // bike can be someone else's: a rider alongside at your speed off the start gate kept still
        // on it and travelled with you, and cast as a block beside your shadow.
        // And only while the camera is really in third person (metres away: the only time the game
        // draws your helmet); a camera close behind you (a replay, another view) once taught small
        // parts that then floated behind your shadow's head.
        if (own.thirdPerson && p.seen >= 0.75 && p.travel >= 2.0 * u && score[1] < 1.0 && have[0] &&
            score[0] > 2.0 * score[1] + 0.3)
            p.anchor = 1;
        p.learnt = p.anchor >= 0 && p.haveRel[p.anchor];
    }

    // The learnt parts the game didn't draw this frame: cast where they sit. Not the ones on your
    // torso (your helmet), for now: in a lobby the parts learnt there were other bikes' wheels (rims,
    // discs: kept still beside you at the gate) and stuck to your shadow's shoulders, the helmet shape
    // standing aside for them; and a rigid part repeated later is what lost every bike's shadow
    // (CanHoldBack). Your head's shape stands in for your helmet in first person instead.
    for (RiddenPart& p : g_riddenParts) {
        if (!p.used || !p.learnt || p.drawnFrame == g_riddenFrame || !have[p.anchor] || p.anchor == 1)
            continue;
        if (g_deferredCasters.size() >= 8192)
            break;
        double world[16], eye[16];
        Mul4(p.anchor == 1 ? own.torsoWorld : own.bikeWorld, p.rel[p.anchor], world);
        Mul4(own.rendered, world, eye);
        float viewModel[16];
        for (int i = 0; i < 16; ++i)
            viewModel[i] = static_cast<float>(eye[i]);
        DeferredCaster c = p.caster;
        c.moving = true;
        if (!postfx::ShadowMatrices(viewModel, nullptr, c.lightModelview, &c.cascades))
            continue;
        g_deferredCasters.push_back(c);
        if (p.anchor == 1)
            postfx::NoteRiderPartCast(false);
        if (!p.loggedCast && g_riddenLogs < 20) {
            p.loggedCast = true;
            ++g_riddenLogs;
            Log("postfx: shadow map: a part of your %s the game doesn't draw here casts its shadow anyway (program %u, %d indices)",
                p.anchor == 1 ? "rider (on the torso: the helmet)" : "bike", p.caster.program, p.caster.draw.count);
        }
    }
}

// The tire dirt's mask (postfx::WheelMaskDraw): each of your wheels the game drew this frame, every
// draw call of it (all programs: its tire, its shiny parts), drawn again as it was into the mask.
// Once a wheel's parts are known they're found every frame by themselves, not only while the wheel
// tracker holds your wheel (the dirt went whenever it let go): each the same draw call where its
// axle was last frame, moved as far as your rider moved since (within the suspension's travel), so
// another bike's identical wheel isn't it.
struct MaskPart {
    DeferredCaster id;
    double         axleLocal[3] = {};  // its axle in its own model (its origin swings round as it turns)
    double         world[3] = {};      // its axle last frame (world), and your rider then
    double         rider[3] = {};
};
struct MaskWheel {
    int      count = 0;
    MaskPart parts[postfx::kWheelMaskParts];
};
MaskWheel g_maskWheels[2];

// The rest of a wheel: the brake disc, the sprocket, whatever is bolted to it, drawn as models of
// their own. A draw that keeps exactly its place on the wheel frame after frame while the wheel
// turns is part of it (the frame and fork don't: the wheel turns against them; another bike's wheel
// doesn't stay locked to yours). (Each part's own axle estimate is no good for this: small parts
// spinning fast are followed poorly, and the mask was once the disc alone.)
struct WheelMember {
    DeferredCaster id;
    double         rel[16] = {};   // its transform on the wheel's
    int            steady = 0;     // frames in a row it kept it while the wheel turned
    unsigned       seenFrame = 0;
};
std::vector<WheelMember> g_wheelMembers[2];
double   g_lastWheelWorld[2][16] = {};
bool     g_haveLastWheel[2] = { false, false };
double   g_lastWheelInWorld[2][16] = {};          // the wheel last frame in the world itself (not on the bike)
bool     g_haveLastWheelInWorld[2] = { false, false };
unsigned g_memberFrame = 0;

void FindWheelMembers(int i, const NearDraw& main, const double invRaw[16], const postfx::OwnAnchors& own,
                      std::vector<const NearDraw*>& draws)
{
    const double unitsPerMetre = own.unitsPerMetre;
    double vm[16], wheel[16], invWheel[16];
    for (int k = 0; k < 16; ++k)
        vm[k] = main.raw[k];
    Mul4(invRaw, vm, wheel);
    if (!InverseAffine(wheel, invWheel))
        return;
    // Spinning: turned about its axle on your bike since last frame. (Turned in the world isn't
    // enough: the bike rocking, pitching or turning turns the wheel and everything on the bike
    // together, and standing still or rolling slowly the frame, the body and your helmet then kept
    // their place on the wheel and got its mud. Steering turns the front wheel on the bike too, but
    // about another axis.) A part still on a wheel that spins is on the wheel.
    bool turning = false;
    double invBike[16], onBike[16];
    if (own.bike && InverseAffine(own.bikeWorld, invBike)) {
        Mul4(invBike, wheel, onBike);
        double invLast[16], d[16];
        if (g_haveLastWheel[i] && InverseAffine(g_lastWheelWorld[i], invLast)) {
            Mul4(onBike, invLast, d);  // the turn since last frame, in the bike's space
            const double ax = d[6] - d[9], ay = d[8] - d[2], az = d[1] - d[4];  // 2 sin(angle) along its axis
            const double size = std::sqrt(ax * ax + ay * ay + az * az);
            const double along = std::fabs(ax * own.bikeAcross[0] + ay * own.bikeAcross[1] + az * own.bikeAcross[2]);
            turning = along > 0.1 && along > 0.9 * size;
        }
        std::copy(onBike, onBike + 16, g_lastWheelWorld[i]);  // (on the bike)
        g_haveLastWheel[i] = true;
    } else {
        g_haveLastWheel[i] = false;
    }
    // And spinning in the world as well. Beside other bikes (at the gate, the same model a metre to
    // the side) your bike was taken for one of them for a moment: the wheel then seemed to turn on
    // "your bike" while it stood still, and your bike's body, standing just as still against it, was
    // taken for a part of the wheel - and got its mud all over. A wheel that really spins turns in
    // the world too; one only the mix-up turned doesn't.
    bool spinning = false;
    if (g_haveLastWheelInWorld[i]) {
        double invLast[16], d[16];
        if (InverseAffine(g_lastWheelInWorld[i], invLast)) {
            Mul4(wheel, invLast, d);  // the turn since last frame, in the world
            const double ax = d[6] - d[9], ay = d[8] - d[2], az = d[1] - d[4];
            spinning = std::sqrt(ax * ax + ay * ay + az * az) > 0.1;
        }
    }
    std::copy(wheel, wheel + 16, g_lastWheelInWorld[i]);
    g_haveLastWheelInWorld[i] = true;
    turning = turning && spinning;
    std::vector<WheelMember>& members = g_wheelMembers[i];
    std::vector<bool> taken(g_nearDraws.size(), false);
    const double reach = 4.0 * unitsPerMetre;
    const auto RelOf = [&](const NearDraw& d, double rel[16]) {
        double dv[16], world[16];
        for (int k = 0; k < 16; ++k)
            dv[k] = d.raw[k];
        Mul4(invRaw, dv, world);
        Mul4(invWheel, world, rel);
    };
    // The known ones: each the draw of its kind nearest its place on the wheel.
    for (WheelMember& m : members) {
        int best = -1;
        double bestMove = 1e9, bestTurn = 1e9, bestRel[16];
        for (size_t k = 0; k < g_nearDraws.size(); ++k) {
            const NearDraw& d = g_nearDraws[k];
            if (taken[k] || !SameDrawCall(d.caster, m.id) || std::equal(d.raw, d.raw + 16, main.raw))
                continue;
            double rel[16], move = 0, turn = 0;
            RelOf(d, rel);
            Apart(rel, m.rel, &move, &turn);
            if (move < bestMove) {
                bestMove = move;
                bestTurn = turn;
                best = static_cast<int>(k);
                std::copy(rel, rel + 16, bestRel);
            }
        }
        if (best < 0)
            continue;
        taken[static_cast<size_t>(best)] = true;
        m.seenFrame = g_memberFrame;
        const bool kept = bestMove < 0.03 * unitsPerMetre && bestTurn < 0.03;
        if (!kept)
            m.steady = 0;
        else if (turning)
            ++m.steady;
        std::copy(bestRel, bestRel + 16, m.rel);
        if (m.steady >= 5)
            for (const NearDraw& d : g_nearDraws)  // every program's copy of it
                if (std::equal(d.raw, d.raw + 16, g_nearDraws[static_cast<size_t>(best)].raw))
                    draws.push_back(&d);
    }
    // Candidates: the other rigid draws close to the wheel, while it turns.
    if (turning) {
        for (size_t k = 0; k < g_nearDraws.size() && members.size() < 24; ++k) {
            const NearDraw& d = g_nearDraws[k];
            if (taken[k] || std::equal(d.raw, d.raw + 16, main.raw))
                continue;
            double rel[16];
            RelOf(d, rel);
            if (std::sqrt(rel[12] * rel[12] + rel[13] * rel[13] + rel[14] * rel[14]) > reach)
                continue;
            bool known = false;
            for (const WheelMember& m : members)
                known = known || SameDrawCall(m.id, d.caster);
            if (known)
                continue;
            WheelMember m;
            m.id = d.caster;
            std::copy(rel, rel + 16, m.rel);
            m.seenFrame = g_memberFrame;
            members.push_back(m);
            taken[k] = true;
        }
    }
    // Forget the ones gone a while.
    for (size_t k = 0; k < members.size();)
        if (g_memberFrame - members[k].seenFrame > 120)
            members.erase(members.begin() + static_cast<std::ptrdiff_t>(k));
        else
            ++k;
}

// Your wheels' draw calls as last found (DrawWheelMasks), for PaintTireDirt: each draw of one this
// frame is the same call with your wheel's axle where it should be by now.
struct PaintPart {
    DeferredCaster id;
    double         axleLocal[3] = {};
    double         world[3] = {}, velocity[3] = {};
    int            wheel = 0;         // 0 rear, 1 front
    bool           member = false;    // kept on the wheel (FindWheelMembers), not one of the tracker's own parts
};
std::vector<PaintPart> g_paintParts;
double g_paintTime = 0, g_paintUnits = 3.2808;
double g_paintAxle[2][3] = {}, g_paintAxleTime[2] = {};
bool   g_havePaintAxle[2] = { false, false };
std::unordered_map<GLuint, GLint> g_mudUniform;   // program -> u_mx_mud (-1: none)
std::unordered_map<GLuint, float> g_mudSet;       // program -> what it holds

bool OwnBikePlaced();                  // (bike dirt, below: placed, its axles learnt)
bool AtOwnAxle(const DrawCall& draw);
bool PairedWheel(const DrawCall& draw);
bool TestWheelsUnseen();
bool RoundBounds(const DrawCall& draw, float centre[3], float axle[3], float& radius);

// Right before each draw: u_mx_mud on for your wheels' draws, off for everything else. True when it
// went on (the draw is one of a wheel's: no bike dirt on it).
bool PaintTireDirt(const DrawCall& draw)
{
    auto at = g_mudUniform.find(g_program);
    if (at == g_mudUniform.end()) {
        const GLint location = real_glGetUniformLocation ? real_glGetUniformLocation(g_program, "u_mx_mud") : -1;
        at = g_mudUniform.emplace(g_program, location).first;
        g_mudSet[g_program] = 0.0f;
    }
    if (at->second < 0 || !real_glUniform1f)
        return false;
    const Config& cfg = GetConfig();
    float want = 0.0f;
    double raw[16];
    const auto mv = g_programModelview.find(g_program);
    // Every bike's tires (Config::marksEveryBike): every draw of a mesh the lobby's wheels found to be a
    // wheel (lobby_wheels.h), whoever's bike, whatever its model. The mud is worked out in the tire's
    // own model and its own texture's rubber, so nothing else about the wheel is needed.
    const double coat = TireCoat(cfg);  // (the mud, or in the snow, packed snow)
    // A wheel not seen turning yet (a bike standing at the gate, just joined): one of a pair of
    // wheel-shaped meshes a wheelbase apart (PairedWheel), at once.
    if (cfg.shaders && coat > 0.0 && cfg.marksEveryBike) {
        const auto element = g_elementBuffers.find(g_vao);
        if ((!TestWheelsUnseen() && lobby::IsWheel(g_program, g_vao, element != g_elementBuffers.end() ? element->second : 0, draw)) ||
            PairedWheel(draw))
            want = static_cast<float>(coat);
    }
    // Your own tires: with your bike placed (CurrentBodyFrame), whatever the lobby's wheels know as a
    // wheel sitting on one of its axles. The wheel tracker's list (the tire marks') only while it isn't:
    // the tracker lets go of a wheel it took for someone else's and is a while finding it again (your
    // front tire came out clean), and while it holds someone else's wheel, the mud went on theirs.
    // (Tests: MXCAM_TEST_NO_PAINT_PARTS - as if the wheel tracker had lost both your wheels.)
    static const bool noPaintParts = GetEnvironmentVariableA("MXCAM_TEST_NO_PAINT_PARTS", nullptr, 0) > 0;
    const bool placed = want == 0.0f && cfg.shaders && coat > 0.0 && OwnBikePlaced();
    if (placed && AtOwnAxle(draw))
        want = static_cast<float>(coat);
    if (want == 0.0f && !placed && !noPaintParts && cfg.shaders && coat > 0.0 && !g_paintParts.empty() && postfx::FrameRawView(raw) &&
        mv != g_programModelview.end() && mv->second.frame == g_frameNumber) {
        const DeferredCaster id = MakeCaster(draw, -1, -1);
        double invRaw[16];
        if (InverseAffine(raw, invRaw)) {
            const double ahead = camera::ContentTime() - g_paintTime;
            for (const PaintPart& part : g_paintParts) {
                if (!SameDrawCall(part.id, id))
                    continue;
                double dv[16], world[16];
                for (int e = 0; e < 16; ++e)
                    dv[e] = mv->second.raw[e];
                Mul4(invRaw, dv, world);
                double d2 = 0;
                for (int r = 0; r < 3; ++r) {
                    const double x = world[r] * part.axleLocal[0] + world[4 + r] * part.axleLocal[1] + world[8 + r] * part.axleLocal[2] +
                                     world[12 + r];
                    const double expected = part.world[r] + part.velocity[r] * ahead;
                    d2 += (x - expected) * (x - expected);
                }
                if (d2 < (0.5 * g_paintUnits) * (0.5 * g_paintUnits)) {
                    // Only a wheel's own parts: with every bike's wheels watched (lobby_wheels.h), a
                    // mesh never seen spinning like a wheel isn't one, whatever got it onto your
                    // wheel's list - next to other bikes at the gate, your bike's body did, and
                    // was covered in mud. (Each part once in the log, kept or left out.)
                    const auto element = g_elementBuffers.find(g_vao);
                    const GLuint elements = element != g_elementBuffers.end() ? element->second : 0;
                    // Only a mesh seen turning like a wheel (lobby_wheels.h, which watches every bike's
                    // parts whenever tire dirt is on). Merely "not known not to be one" let a part new to
                    // the watching through for its first moments: on joining, on a change of camera, when
                    // the tracker took a part of a bike alongside - and your bike's body and your helmet
                    // came out covered in mud for a second. A wheel of yours gets its mud as soon as it
                    // has rolled for a moment.
                    const bool wheelMesh = lobby::SeenTurning(g_program, g_vao, elements, draw);
                    static std::vector<long long> logged;
                    const long long key = (static_cast<long long>(draw.count) << 3) | (part.member ? 4 : 0) |
                                          (part.wheel ? 2 : 0) | (wheelMesh ? 1 : 0);
                    if (logged.size() < 40 && std::find(logged.begin(), logged.end(), key) == logged.end()) {
                        logged.push_back(key);
                        Log("postfx: tire dirt: %s a part on your %s wheel's list (%d indices, %s)%s",
                            wheelMesh ? "mud on" : "LEFT OUT", part.wheel ? "front" : "rear", draw.count,
                            part.member ? "kept on the wheel as it turned" : "one of the wheel tracker's own parts",
                            wheelMesh ? "" : ": not seen turning like a wheel");
                    }
                    if (wheelMesh) {
                        want = static_cast<float>(coat);
                        break;
                    }
                }
            }
        }
    }
    // (The axles at MX Simulator's usual place until they're learnt: on top of the tracker's list.)
    if (want == 0.0f && !placed && cfg.shaders && coat > 0.0 && AtOwnAxle(draw))
        want = static_cast<float>(coat);
    // The wheel's shape (where the sidewall and the tread are), from the lobby's wheels: sent when it
    // changes from the last draw of this program (a radius of 0: not known, the tread's look all over).
    if (want > 0.0f && real_glUniform4fv && real_glUniform3fv) {
        struct HubSent {
            GLint hub = -2, axle = -1;
            float sent[7] = { -1.0f, 0, 0, 0, 0, 0, 0 };
        };
        static std::unordered_map<GLuint, HubSent> hubs;
        HubSent& h = hubs[g_program];
        if (h.hub == -2) {
            h.hub = real_glGetUniformLocation ? real_glGetUniformLocation(g_program, "u_mx_hub") : -1;
            h.axle = real_glGetUniformLocation ? real_glGetUniformLocation(g_program, "u_mx_axle") : -1;
        }
        if (h.hub >= 0) {
            float c[3] = {}, a[3] = { 1.0f, 0.0f, 0.0f }, r = 0.0f;
            const auto element = g_elementBuffers.find(g_vao);
            const GLuint elements = element != g_elementBuffers.end() ? element->second : 0;
            if (!lobby::WheelShape(g_program, g_vao, elements, draw, c, a, r)) {
                // (A wheel of yours not turned yet, given its mud by its shape: from its bounds.)
                const bool unknown = !lobby::IsWheel(g_program, g_vao, elements, draw) && !lobby::SeenTurning(g_program, g_vao, elements, draw);
                if (!unknown || !RoundBounds(draw, c, a, r))
                    r = 0.0f;
            }
            const float now[7] = { c[0], c[1], c[2], r, a[0], a[1], a[2] };
            if (std::memcmp(now, h.sent, sizeof now) != 0) {
                real_glUniform4fv(h.hub, 1, now);
                if (h.axle >= 0)
                    real_glUniform3fv(h.axle, 1, now + 4);
                std::memcpy(h.sent, now, sizeof now);
            }
        }
    }
    // (WEATHER: with snow on, packed snow over the tire instead of the mud. Kept with the mud's amount,
    // so turning the snow on or off sends it again as well.)
    const float snow = want > 0.0f && cfg.weather == kWeatherSnow ? 1.0f : 0.0f;
    const float key = want + snow * 10.0f;
    float& set = g_mudSet[g_program];
    if (key != set) {
        real_glUniform1f(at->second, want);
        if (want > 0.0f && real_glGetUniformLocation) {
            const GLint metre = real_glGetUniformLocation(g_program, "u_mx_metre");
            if (metre >= 0)
                real_glUniform1f(metre, static_cast<float>(g_paintUnits));
            const GLint snowAt = real_glGetUniformLocation(g_program, "u_mx_snow");
            if (snowAt >= 0)
                real_glUniform1f(snowAt, snow);
        }
        set = key;
    }
    return want > 0.0f;
}

// ---- Bike dirt: mud and dust on your own bike's body (kBodyFragmentApply) --------------------------
// Set per draw, in the same bike shader as the tire dirt, while one of your own bike's parts is drawn:
// a rigid draw (no bones: not a rider's body), not a wheel, whose mesh's middle sits on your bike -
// from 45 cm behind the rear axle to 45 cm ahead of the front one, within 42 cm of its centreline,
// from 40 cm under the axles to 85 cm over them (your helmet sits higher, about 1.1 m over them) -
// placed from where your bike was in the game camera's own view at the end of the last frame (the
// camera rides with you: from one frame to the next your bike barely moves in its view). Never another
// bike's: on the start gate the next bike's parts sit a metre aside, and nothing else is looked at.
struct BodyFrame {
    unsigned frame = ~0u;
    bool     have = false;
    bool     fresh = false;         // placed from postfx's bike this frame (else held: see BodyAnchor)
    bool     placed = false;
    unsigned placedFrame = 0;       // the last frame it was placed (from postfx's bike, or its anchor)
    double   fromRaw[16] = {};      // the game camera's space -> your bike's (metres: x across, y up from
    double   halfWheelbase = 0.74;  // the axles' line, z forward from between them)
    double   unitsPerMetre = 3.2808;
    bool     axlesLearnt = false;   // both axles where they were learnt on your bike (not the usual place)
    int      parts = 0;             // parts given the dirt this frame (for the log)
    unsigned anchoredFrame = 0;     // the last frame placed by its anchor (exact for what's drawn after it)
    unsigned jumpFrames = 0;        // frames running your bike was found far from where it was held
    bool     haveWorld = false;
    double   world[3] = {};         // your bike's middle in the world as placed at the frame's start (game units)
    double   moved = 0.0;           // metres it moved since the last frame (0 after a jump of over 2 m)
};
BodyFrame g_bodyFrame;

// When postfx loses your bike for a few frames (in third person it's the object under your rider:
// stood up, leant off it, crashing, it isn't), the dirt went with it. Its biggest part (the frame and
// engine, drawn in both views) is kept with where it sits on your bike: while your bike isn't found,
// that part, drawn again where it was a frame ago in the camera's view, places your bike from itself.
struct BodyCall {
    GLuint   program = 0, vao = 0, elements = 0;
    DrawCall draw{};
};
bool SameBodyCall(const BodyCall& a, const BodyCall& b)
{
    return a.program == b.program && a.vao == b.vao && a.elements == b.elements && a.draw.kind == b.draw.kind &&
           a.draw.mode == b.draw.mode && a.draw.count == b.draw.count && a.draw.type == b.draw.type &&
           a.draw.indices == b.draw.indices && a.draw.first == b.draw.first && a.draw.start == b.draw.start &&
           a.draw.end == b.draw.end;
}
BodyCall MakeBodyCall(const DrawCall& draw)
{
    BodyCall c;
    c.program = g_program;
    c.vao = g_vao;
    const auto element = g_elementBuffers.find(g_vao);
    c.elements = element != g_elementBuffers.end() ? element->second : 0;
    c.draw = draw;
    return c;
}
struct BodyAnchor {
    bool     have = false;
    // Where it sits on your bike, as an average over its first 30 frames found, then kept (where your
    // bike is found wobbles by half a metre from frame to frame in third person; once settled, it's
    // what places your bike, every frame, the moment it's drawn - everything on your bike is rigid
    // with it, so drawn after it, steady).
    bool     settled = false;
    int      samples = 0;
    double   sum[16] = {};
    unsigned learnFrame = 0;    // the frame it was last learnt from (twice in one: drawn twice)
    bool     haveWorld = false;
    unsigned worldFrame = 0;    // the frame world was set
    double   world[3] = {};     // its model's origin in the world, as last seen on your bike (game units)
    BodyCall call;
    unsigned seen = 0;          // the last frame it was drawn as a part of your bike
    double   toBike[16] = {};   // its model -> your bike
};
BodyAnchor g_bodyAnchor;
constexpr unsigned kBodyHoldFrames = 45;  // held without being placed at all, at most (then off)

struct BodyStats {
    unsigned frames = 0, fresh = 0, followed = 0, lost = 0, bare = 0;
};
BodyStats g_bodyStats;

// Your bike as postfx found it (at the end of the last frame): false if it wasn't.
bool PlaceFromOwnBike(double fromRaw[16], double& halfWheelbase, double& unitsPerMetre, bool& axlesLearnt)
{
    postfx::OwnBikeFrame own;
    double bikeFromRaw[16];
    if (!postfx::GetOwnBikeFrame(own) || !InverseAffine(own.inRaw, bikeFromRaw))
        return false;
    const double u = own.unitsPerMetre > 0.0 ? own.unitsPerMetre : 3.2808;
    double o[3], x[3], y[3], z[3];
    for (int k = 0; k < 3; ++k) {
        o[k] = 0.5 * (own.rearAxle[k] + own.frontAxle[k]);
        z[k] = own.frontAxle[k] - own.rearAxle[k];
    }
    const double length = std::sqrt(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
    if (length < 0.8 * u || length > 2.2 * u)
        return false;
    for (double& c : z)
        c /= length;
    const double along = own.up[0] * z[0] + own.up[1] * z[1] + own.up[2] * z[2];
    for (int k = 0; k < 3; ++k)
        y[k] = own.up[k] - z[k] * along;
    const double ly = std::sqrt(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]);
    if (ly < 0.5)
        return false;
    for (double& c : y)
        c /= ly;
    x[0] = y[1] * z[2] - y[2] * z[1];
    x[1] = y[2] * z[0] - y[0] * z[2];
    x[2] = y[0] * z[1] - y[1] * z[0];
    double fromBike[16] = {};
    for (int c = 0; c < 3; ++c) {
        fromBike[c * 4 + 0] = x[c] / u;
        fromBike[c * 4 + 1] = y[c] / u;
        fromBike[c * 4 + 2] = z[c] / u;
    }
    fromBike[12] = -(x[0] * o[0] + x[1] * o[1] + x[2] * o[2]) / u;
    fromBike[13] = -(y[0] * o[0] + y[1] * o[1] + y[2] * o[2]) / u;
    fromBike[14] = -(z[0] * o[0] + z[1] * o[1] + z[2] * o[2]) / u;
    fromBike[15] = 1.0;
    Mul4(fromBike, bikeFromRaw, fromRaw);
    halfWheelbase = 0.5 * length / u;
    unitsPerMetre = u;
    axlesLearnt = own.learnt[0] && own.learnt[1];
    return true;
}

// The squared distance (game units) between your bike's middle as two placements put it in the view.
double BikeMiddleApart(const double fromRawA[16], const double fromRawB[16])
{
    double a[16], b[16];
    if (!InverseAffine(fromRawA, a) || !InverseAffine(fromRawB, b))
        return 0.0;
    const double dx = a[12] - b[12], dy = a[13] - b[13], dz = a[14] - b[14];
    return dx * dx + dy * dy + dz * dz;
}

BodyFrame& CurrentBodyFrame()
{
    BodyFrame& f = g_bodyFrame;
    if (f.frame == g_frameNumber)
        return f;
    // (The last frame's, for the log.)
    if (f.frame != ~0u) {
        BodyStats& st = g_bodyStats;
        ++st.frames;
        if (!f.have)
            ++st.lost;
        else if (!f.fresh)
            ++st.followed;
        else
            ++st.fresh;
        if (f.have && f.parts == 0)
            ++st.bare;
        if (st.frames >= 1200) {
            if (st.followed || st.lost || st.bare)
                Log("bike dirt: over %u frames: your bike found %u, held from its biggest part %u, lost %u; "
                    "frames with your bike placed but no part of it given the dirt %u",
                    st.frames, st.fresh, st.followed, st.lost, st.bare);
            st = BodyStats{};
        }
    }
    f.frame = g_frameNumber;
    f.parts = 0;
    double fromRaw[16], hw = 0.74, u = 3.2808;
    bool learnt = false;
    // (Tests: MXCAM_TEST_LOSE_BIKE - your bike not found from this frame on.)
    static const unsigned loseFrom = [] {
        char text[32];
        return GetEnvironmentVariableA("MXCAM_TEST_LOSE_BIKE", text, sizeof text) > 0 ? static_cast<unsigned>(atoi(text)) : ~0u;
    }();
    bool found = g_frameNumber < loseFrom && PlaceFromOwnBike(fromRaw, hw, u, learnt);
    // Your bike found over a metre from where it was placed a frame ago (in the camera's view - both
    // as the last frame left them): another bike taken for yours (in third person it's the one under
    // your rider: stood beside your bike, next to someone else's, it was theirs, and the dirt went on
    // it). Not taken while its biggest part still places it where it was (FollowBodyAnchor keeps it
    // placed); taken once that's lost too (a respawn).
    // (Found there for 2 s on end, it's believed: the part followed may be someone else's.)
    if (found && f.placed && g_frameNumber - f.placedFrame <= 2) {
        const double jump = std::sqrt(BikeMiddleApart(fromRaw, f.fromRaw)) / u;
        if (jump > 1.0 && ++f.jumpFrames <= 256) {
            static int told = 0;
            if (told < 10) {
                ++told;
                Log("bike dirt: your bike found %.2f m from where it was a frame ago: held where it was, following its biggest part", jump);
            }
            found = false;
        } else if (jump > 1.0) {
            // (And its biggest part let go: it's someone else's. Kept, it placed the frame back on itself
            // straight after - the frame taken only ever for this one - and the dirt rode round the track on
            // a bot's bike for good, 2 s at a time, after a rejoin had it settle on the wrong bike.)
            Log("bike dirt: your bike found %.2f m from where it was held for 2 s: taken (the part it followed let go)", jump);
            g_bodyAnchor = BodyAnchor{};
        }
    }
    // (A reset - a rejoin, a new race, a respawn - starts the part followed over: your bike is somewhere new.)
    static int bodyResets = -1;
    if (bodyResets != gamelog::ResetCount()) {
        if (bodyResets >= 0 && g_bodyAnchor.have)
            Log("bike dirt: the game reset: the part your bike was placed from is learnt again");
        bodyResets = gamelog::ResetCount();
        g_bodyAnchor = BodyAnchor{};
    }
    if (found)
        f.jumpFrames = 0;
    // (Tests: MXCAM_TEST_WOBBLE - from frame 100, once its parts are learnt, your bike placed half a
    // metre off every other 6 frames - to its side and down - as the game's own wobbles it in third
    // person.)
    // (MXCAM_TEST_WOBBLE=early: from the start, before anything is learnt.)
    static const int wobble = [] {
        char text[16] = "";
        if (GetEnvironmentVariableA("MXCAM_TEST_WOBBLE", text, sizeof text) <= 0)
            return 0;
        return strcmp(text, "early") == 0 ? 2 : 1;
    }();
    if (found && wobble && g_frameNumber >= (wobble == 2 ? 0u : 100u) && (g_frameNumber / 6) % 2 == 1)
    {
        fromRaw[12] += 0.35;
        fromRaw[13] += 0.35;
    }
    // (Once your bike is placed from its biggest part, a frame starts where the last one left it - the
    // camera rides with you - not where your bike is found, which wobbles: the parts drawn before that
    // part are steady too.)
    const bool keepAnchored = found && g_bodyAnchor.settled && f.anchoredFrame + 1 == g_frameNumber;
    if (found) {
        if (!keepAnchored)
            std::copy(fromRaw, fromRaw + 16, f.fromRaw);
        f.halfWheelbase = hw;
        f.unitsPerMetre = u;
        f.axlesLearnt = learnt;
        f.fresh = true;
        f.placed = true;
        f.placedFrame = g_frameNumber;
        f.have = true;
    } else {
        // Held where it was (in the camera's view, which rides with you), moved on by its anchor.
        const bool was = f.have;
        if (f.unitsPerMetre <= 0.0)
            f.unitsPerMetre = u;
        const bool wasFresh = f.fresh;
        f.fresh = false;
        f.have = f.placed && g_frameNumber - f.placedFrame <= kBodyHoldFrames;
        static int told = 0;
        if (told < 10 && (wasFresh || (was && !f.have))) {
            ++told;
            if (f.have)
                Log("bike dirt: your bike isn't found: held where it was%s", g_bodyAnchor.have ? ", following its biggest part" : "");
            else
                Log("bike dirt: your bike not found for %u frames: no dirt till it is", kBodyHoldFrames);
        }
    }
    // Where it is in the world, and how far it moved (for OwnPartsKnown: your bike's own parts are the
    // ones that keep their place on it as it travels).
    f.moved = 0.0;
    double toRaw[16], view[16], inv[16];
    if (f.have && InverseAffine(f.fromRaw, toRaw) && postfx::FrameRawView(view) && InverseAffine(view, inv)) {
        double w[3];
        for (int r = 0; r < 3; ++r)
            w[r] = inv[r] * toRaw[12] + inv[4 + r] * toRaw[13] + inv[8 + r] * toRaw[14] + inv[12 + r];
        if (f.haveWorld) {
            const double dx = w[0] - f.world[0], dy = w[1] - f.world[1], dz = w[2] - f.world[2];
            const double d = std::sqrt(dx * dx + dy * dy + dz * dz) / f.unitsPerMetre;
            // (Over 40 cm in a frame isn't riding - 40 m/s is 31 cm - it's where your bike is placed
            // jumping: counted as travel, it had a part stood against your bike learnt as yours.)
            f.moved = d < 0.4 ? d : 0.0;
        }
        std::copy(w, w + 3, f.world);
        f.haveWorld = true;
    } else {
        f.haveWorld = false;
    }
    return f;
}

// Where a draw's model origin is in the world (game units), from this frame's camera.
bool OriginInWorld(const ProgramModelview& mv, double out[3])
{
    double view[16], inv[16];
    if (!postfx::FrameRawView(view) || !InverseAffine(view, inv))
        return false;
    const double p[3] = { mv.raw[12], mv.raw[13], mv.raw[14] };
    for (int r = 0; r < 3; ++r)
        out[r] = inv[r] * p[0] + inv[4 + r] * p[1] + inv[8 + r] * p[2] + inv[12 + r];
    return true;
}

// While your bike isn't found (in third person: your rider not on it - crashed, stood off it): its
// anchor part drawn now places your bike from itself, if it's within a metre of where it was last seen
// in the world (another bike's same part is metres away), or within half a metre of where it sat on your
// bike as held in the camera's view. (Only the camera's view, it was lost in a crash: the camera swings
// round, and the part was never where it was held. Only the world, it would be lost each time the game
// moves the world's origin.)
void FollowBodyAnchor(const DrawCall& draw, const ProgramModelview& mv, BodyFrame& f)
{
    BodyAnchor& a = g_bodyAnchor;
    if (!a.have || !f.have || f.anchoredFrame == g_frameNumber || (f.fresh && !a.settled) ||
        (!f.fresh && f.placedFrame == g_frameNumber) || !SameBodyCall(a.call, MakeBodyCall(draw)))
        return;
    double raw[16], inv[16], now[16];
    for (int k = 0; k < 16; ++k)
        raw[k] = mv.raw[k];
    if (!InverseAffine(raw, inv))
        return;
    double world[3];
    const bool haveWorld = OriginInWorld(mv, world);
    double worldMove = 1e9;
    // (Within a metre of where it was last seen - and as far again as a fast bike goes since: 40 m/s at
    // 128 frames a second. Kept to a metre, a part last seen a few frames before was 3 m on and lost.)
    const double reach = std::min(6.0, 1.0 + 0.32 * static_cast<double>(g_frameNumber - a.worldFrame));
    if (haveWorld && a.haveWorld) {
        const double wx = world[0] - a.world[0], wy = world[1] - a.world[1], wz = world[2] - a.world[2];
        worldMove = std::sqrt(wx * wx + wy * wy + wz * wz) / f.unitsPerMetre;
    }
    Mul4(f.fromRaw, raw, now);
    const double dx = now[12] - a.toBike[12], dy = now[13] - a.toBike[13], dz = now[14] - a.toBike[14];
    // (Tests: MXCAM_TEST_FOLLOW_WORLD - only the world's check, as if the camera had swung away.)
    static const bool worldOnly = GetEnvironmentVariableA("MXCAM_TEST_FOLLOW_WORLD", nullptr, 0) > 0;
    const double viewMove = worldOnly ? 1e9 : std::sqrt(dx * dx + dy * dy + dz * dz);
    if (worldMove > reach && viewMove > 0.5) {
        static int told = 0;
        if (told < 10) {
            ++told;
            Log("bike dirt: its biggest part drawn %.2f m from where it was in the world, %.2f m from where it was held "
                "in view: not taken for yours", worldMove, viewMove);
        }
        return;
    }
    Mul4(a.toBike, inv, f.fromRaw);
    f.placedFrame = g_frameNumber;
    f.anchoredFrame = g_frameNumber;
    a.seen = g_frameNumber;
    if (haveWorld) {
        std::copy(world, world + 3, a.world);
        a.haveWorld = true;
        a.worldFrame = g_frameNumber;
    }
}

// A part given the dirt while your bike was found: the anchor is the biggest one drawn lately.
// (A mesh drawn twice on your bike - a left and a right fork leg - is never the anchor: learnt from one
// copy and following the other, your bike was placed the gap between them off.)
std::vector<BodyCall> g_anchorTwice;

void LearnBodyAnchor(const DrawCall& draw, const ProgramModelview& mv, const double toBike[16])
{
    BodyAnchor& a = g_bodyAnchor;
    const BodyCall c = MakeBodyCall(draw);
    for (const BodyCall& twice : g_anchorTwice)
        if (SameBodyCall(twice, c))
            return;
    const bool same = a.have && SameBodyCall(a.call, c);
    if (same && a.learnFrame == g_frameNumber) {
        if (g_anchorTwice.size() < 64)
            g_anchorTwice.push_back(c);
        a.have = false;
        static int told = 0;
        if (told < 5) {
            ++told;
            Log("bike dirt: a part drawn twice on your bike (%d indices): not the one followed", draw.count);
        }
        return;
    }
    const bool stale = !a.have || g_frameNumber - a.seen > 60;
    if (!same && !stale && draw.count <= a.call.draw.count)
        return;
    if (!same) {
        a = BodyAnchor{};
        a.have = true;
        a.call = c;
    }
    a.learnFrame = g_frameNumber;
    a.seen = g_frameNumber;
    if (!a.settled) {
        ++a.samples;
        for (int k = 0; k < 16; ++k) {
            a.sum[k] += toBike[k];
            a.toBike[k] = a.sum[k] / a.samples;
        }
        if (a.samples >= 30) {
            a.settled = true;
            static int told = 0;
            if (told < 10) {
                ++told;
                Log("bike dirt: your bike is placed from its biggest part from now on (%d indices, its origin %.2f m across, %.2f m up, "
                    "%.2f m along)", draw.count, a.toBike[12], a.toBike[13], a.toBike[14]);
            }
        }
    }
    a.haveWorld = OriginInWorld(mv, a.world);
    a.worldFrame = g_frameNumber;
}

// Whether the draw about to be made is a part of your bike's body; toBike: its model -> your bike.
bool OwnBikePart(const DrawCall& draw, const ProgramModelview& mv, const BodyFrame& f, double toBike[16], double where[3])
{
    const SkinnedProgram* skin = FindSkinned(g_program);
    // (Only rigid draws: bikes' parts, not a rider's body. The program carries the body dirt, so it's
    // the game's model shader.)
    if ((skin && skin->bones != 0) || !StaticDraw(draw))
        return false;
    double raw[16];
    for (int k = 0; k < 16; ++k)
        raw[k] = mv.raw[k];
    Mul4(f.fromRaw, raw, toBike);
    // (Everything else drawn with this shader - the scenery, other bikes - is left out before its mesh
    // is looked at: its model's origin isn't within 6 m of your bike. A bike part's model origin can
    // sit metres from the part.)
    if (toBike[12] * toBike[12] + toBike[13] * toBike[13] + toBike[14] * toBike[14] > 6.0 * 6.0)
        return false;
    const auto element = g_elementBuffers.find(g_vao);
    const GLuint elements = element != g_elementBuffers.end() ? element->second : 0;
    if (lobby::IsWheel(g_program, g_vao, elements, draw) || lobby::SeenTurning(g_program, g_vao, elements, draw))
        return false;  // (a wheel, or a part that turns like one: the tire dirt's)
    const DrawBounds* b = CachedBounds(draw);
    if (!b || !b->valid)
        return false;
    double mid[3], size[3];
    for (int k = 0; k < 3; ++k) {
        mid[k] = 0.5 * (static_cast<double>(b->lo[k]) + b->hi[k]);
        size[k] = static_cast<double>(b->hi[k]) - b->lo[k];
    }
    double at[3], extent[3];
    for (int r = 0; r < 3; ++r) {
        at[r] = toBike[r] * mid[0] + toBike[4 + r] * mid[1] + toBike[8 + r] * mid[2] + toBike[12 + r];
        where[r] = at[r];
    }
    // Its size in metres: each of its own axes' length on your bike.
    for (int c = 0; c < 3; ++c) {
        const double scale = std::sqrt(toBike[c * 4] * toBike[c * 4] + toBike[c * 4 + 1] * toBike[c * 4 + 1] + toBike[c * 4 + 2] * toBike[c * 4 + 2]);
        extent[c] = size[c] * scale;
    }
    const double hw = f.halfWheelbase;
    // (Its middle no lower than 25 cm under the axles: the ground is about 35 cm under them - a start
    // gate's grate under you had its middle there, in the box, and the dirt.)
    if (std::fabs(at[0]) > 0.42 || at[1] < -0.25 || at[1] > 0.85 || at[2] < -hw - 0.45 || at[2] > hw + 0.45)
        return false;
    // Its size along your bike's own axes (across, up, along): nothing on a bike is wider than its bars
    // (a metre), nor flat, low and big (a grate, a mat: under 10 cm thick, under the axles, over half a
    // metre either way).
    double span[3];
    for (int r = 0; r < 3; ++r)
        span[r] = std::fabs(toBike[r]) * size[0] + std::fabs(toBike[4 + r]) * size[1] + std::fabs(toBike[8 + r]) * size[2];
    if (span[0] > 1.0)
        return false;
    if (span[1] < 0.1 && at[1] < 0.0 && std::max(span[0], span[2]) > 0.5)
        return false;
    const double biggest = std::max(extent[0], std::max(extent[1], extent[2]));
    if (biggest > 2.6)
        return false;  // (bigger than a bike: the start gate, a banner)
    // A wheel the lobby's wheels haven't seen turn yet (standing still since you joined): wheel sized,
    // round (two of its sides alike, the third thin) and on one of your axles.
    double sides[3] = { extent[0], extent[1], extent[2] };
    std::sort(sides, sides + 3);
    const bool round = sides[2] > 0.45 && sides[2] < 0.95 && sides[1] > 0.85 * sides[2] && sides[0] < 0.45 * sides[2];
    for (int i = 0; i < 2 && round; ++i) {
        const double dz = at[2] - (i ? hw : -hw);
        if (std::fabs(at[0]) < 0.15 && std::sqrt(at[1] * at[1] + dz * dz) < 0.15)
            return false;
    }
    // Your helmet (learnt riding on your torso, in third person) never.
    for (const RiddenPart& p : g_riddenParts)
        if (p.used && p.anchor == 1 && SameDrawCall(p.caster, MakeCaster(draw, -1, -1)))
            return false;
    return true;
}

bool OwnBikePlaced()
{
    const BodyFrame& f = CurrentBodyFrame();
    return f.have && f.axlesLearnt;
}

// A mesh shaped like a wheel, from its bounds (its own model's space): two sides alike, the third
// thin. Its middle, the thin side's axis and half the long side.
bool RoundBounds(const DrawCall& draw, float centre[3], float axle[3], float& radius)
{
    const DrawBounds* b = CachedBounds(draw);
    if (!b || !b->valid)
        return false;
    float size[3];
    for (int k = 0; k < 3; ++k) {
        centre[k] = 0.5f * (b->lo[k] + b->hi[k]);
        size[k] = b->hi[k] - b->lo[k];
        axle[k] = 0.0f;
    }
    int thin = 0;
    for (int k = 1; k < 3; ++k)
        if (size[k] < size[thin])
            thin = k;
    const float a = size[(thin + 1) % 3], c = size[(thin + 2) % 3];
    const float big = std::max(a, c), other = std::min(a, c);
    if (big <= 0.0f || other < 0.85f * big || size[thin] > 0.45f * big)
        return false;
    axle[thin] = 1.0f;
    radius = 0.5f * big;
    return true;
}

// (Tests: MXCAM_TEST_WHEELS_UNSEEN - as if no wheel had been seen turning yet.)
bool TestWheelsUnseen()
{
    static const bool unseen = GetEnvironmentVariableA("MXCAM_TEST_WHEELS_UNSEEN", nullptr, 0) > 0;
    return unseen;
}

// Every bike's tires (Config::marksEveryBike), before the lobby's wheels have seen them turn: a rigid
// mesh shaped like a wheel (RoundBounds), 45 to 95 cm across, standing up (its axle level), with another
// like it a wheelbase away - 1 to 1.9 m along, both on parallel axles, within 20 cm of each other along
// them, the two no more than a quarter apart in size. A bike's two wheels; never a tire barrier lying
// down or a stack of them, nothing round on its own. Looked for among this frame's draws so far and the
// last frame's (the other wheel is often drawn after). In the game camera's view, metres.
struct RoundSeen {
    double centre[3], axle[3], across;
};
std::vector<RoundSeen> g_roundNow, g_roundLast;
unsigned g_roundFrame = ~0u;

bool PairedWheel(const DrawCall& draw)
{
    if (g_roundFrame != g_frameNumber) {
        if (g_roundFrame + 1 == g_frameNumber)
            g_roundLast.swap(g_roundNow);
        else
            g_roundLast.clear();
        g_roundNow.clear();
        g_roundFrame = g_frameNumber;
    }
    const SkinnedProgram* skin = FindSkinned(g_program);
    if ((skin && skin->bones != 0) || !StaticDraw(draw))
        return false;
    const auto mv = g_programModelview.find(g_program);
    if (mv == g_programModelview.end() || mv->second.frame != g_frameNumber || mv->second.kind != ModelviewKind::Scene ||
        mv->second.transposed)
        return false;
    float mid[3], axle[3], radius = 0.0f;
    if (!RoundBounds(draw, mid, axle, radius))
        return false;
    double view[16];
    if (!postfx::FrameRawView(view))
        return false;
    const double u = CurrentBodyFrame().unitsPerMetre;
    const auto& m = mv->second.raw;
    RoundSeen r;
    for (int k = 0; k < 3; ++k) {
        r.centre[k] = (m[k] * mid[0] + m[4 + k] * mid[1] + m[8 + k] * mid[2] + m[12 + k]) / u;
        r.axle[k] = m[k] * axle[0] + m[4 + k] * axle[1] + m[8 + k] * axle[2];
    }
    const double scale = std::sqrt(r.axle[0] * r.axle[0] + r.axle[1] * r.axle[1] + r.axle[2] * r.axle[2]);
    if (scale <= 0.0)
        return false;
    for (double& c : r.axle)
        c /= scale;
    r.across = 2.0 * radius * scale / u;
    if (r.across < 0.45 || r.across > 0.95)
        return false;
    // Standing up: its axle level (the world's up in the view: the game camera's second column).
    double up[3] = { view[4], view[5], view[6] };
    const double lu = std::sqrt(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
    if (lu <= 0.0)
        return false;
    if (std::fabs(r.axle[0] * up[0] + r.axle[1] * up[1] + r.axle[2] * up[2]) / lu > 0.35)
        return false;
    bool paired = false;
    double apart = 0.0;
    for (const std::vector<RoundSeen>* list : { &g_roundNow, &g_roundLast }) {
        for (const RoundSeen& o : *list) {
            if (std::fabs(o.axle[0] * r.axle[0] + o.axle[1] * r.axle[1] + o.axle[2] * r.axle[2]) < 0.95)
                continue;
            if (o.across < 0.75 * r.across || o.across > r.across / 0.75)
                continue;
            const double d[3] = { o.centre[0] - r.centre[0], o.centre[1] - r.centre[1], o.centre[2] - r.centre[2] };
            const double along = d[0] * r.axle[0] + d[1] * r.axle[1] + d[2] * r.axle[2];
            const double all = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            const double between = std::sqrt(std::max(0.0, all * all - along * along));
            if (std::fabs(along) <= 0.2 && between >= 1.0 && between <= 1.9) {
                paired = true;
                apart = between;
                break;
            }
        }
        if (paired)
            break;
    }
    g_roundNow.push_back(r);
    if (paired) {
        static int told = 0;
        if (told < 10) {
            ++told;
            Log("postfx: tire dirt: a wheel of a bike's, from its shape (%d indices, %.2f m across, its other wheel %.2f m away), "
                "before it's seen turning", draw.count, r.across, apart);
        }
    }
    return paired;
}

// Whether the draw about to be made is a wheel on one of your bike's axles, its middle within 25 cm
// across, 40 cm up or down (the suspension) and 35 cm along of where the axle sits on your bike
// (another bike's is a metre or more aside, even at the gate): a mesh the lobby's wheels know as a wheel
// (or seen turning like one) - or, so the mud is there at once, before your wheels have turned (just
// joined, standing still), one shaped like a wheel, 45 to 95 cm across.
bool AtOwnAxle(const DrawCall& draw)
{
    const auto mv = g_programModelview.find(g_program);
    if (mv == g_programModelview.end() || mv->second.frame != g_frameNumber || mv->second.kind != ModelviewKind::Scene ||
        mv->second.transposed)
        return false;
    const BodyFrame& f = CurrentBodyFrame();
    if (!f.have)
        return false;
    float mid[3], axle[3], radius = 0.0f;
    double raw[16], toBike[16], at[3];
    for (int k = 0; k < 16; ++k)
        raw[k] = mv->second.raw[k];
    Mul4(f.fromRaw, raw, toBike);
    // (Everything with its model's origin over 6 m from your bike - the scenery, the other bikes: over
    // a thousand draws a frame in a full lobby - is left at once, before the lookups below.)
    if (toBike[12] * toBike[12] + toBike[13] * toBike[13] + toBike[14] * toBike[14] > 6.0 * 6.0)
        return false;
    const auto element = g_elementBuffers.find(g_vao);
    const GLuint elements = element != g_elementBuffers.end() ? element->second : 0;
    const bool known = !TestWheelsUnseen() && (lobby::IsWheel(g_program, g_vao, elements, draw) || lobby::SeenTurning(g_program, g_vao, elements, draw));
    if (!known) {
        const SkinnedProgram* skin = FindSkinned(g_program);
        if ((skin && skin->bones != 0) || !StaticDraw(draw))
            return false;  // (a rider's body)
    }
    if (!known) {
        if (!RoundBounds(draw, mid, axle, radius))
            return false;
        // Its size on your bike (metres): the long side's model axis scaled.
        const int side = axle[0] > 0.5f ? 1 : 0;
        const double scale = std::sqrt(toBike[side * 4] * toBike[side * 4] + toBike[side * 4 + 1] * toBike[side * 4 + 1] +
                                       toBike[side * 4 + 2] * toBike[side * 4 + 2]);
        const double across = 2.0 * radius * scale;
        if (across < 0.45 || across > 0.95)
            return false;
    } else if (!lobby::WheelShape(g_program, g_vao, elements, draw, mid, axle, radius)) {
        const DrawBounds* b = CachedBounds(draw);
        if (!b || !b->valid)
            return false;
        for (int k = 0; k < 3; ++k)
            mid[k] = 0.5f * (b->lo[k] + b->hi[k]);
    }
    for (int r = 0; r < 3; ++r)
        at[r] = toBike[r] * mid[0] + toBike[4 + r] * mid[1] + toBike[8 + r] * mid[2] + toBike[12 + r];
    for (int i = 0; i < 2; ++i) {
        const double dz = at[2] - (i ? f.halfWheelbase : -f.halfWheelbase);
        if (std::fabs(at[0]) <= 0.25 && std::fabs(at[1]) <= 0.4 && std::fabs(dz) <= 0.35) {
            static std::vector<int> logged;
            const int key = draw.count * 4 + i * 2 + (known ? 1 : 0);
            if (logged.size() < 30 && std::find(logged.begin(), logged.end(), key) == logged.end()) {
                logged.push_back(key);
                Log("postfx: tire dirt: mud on a wheel at your %s axle (%d indices, %.2f m across, %.2f m up, %.2f m along from it%s)",
                    i ? "front" : "rear", draw.count, at[0], at[1], dz, known ? "" : "; by its shape, not seen turning yet");
            }
            return true;
        }
    }
    return false;
}

// Your bike's own parts, learnt: a mesh is one once it has kept its place on your bike (within 35 cm:
// the suspension, the steering) while your bike travelled 3 m. Someone else's bike alongside never does
// (it moves about against yours), and parked next to yours it doesn't travel. Each place a mesh is
// drawn on your bike is learnt on its own (a left and a right fork leg can be one mesh drawn twice).
// Once any is known and drawn lately, the parts not known don't get the dirt (a bike of another model
// stood against yours). A known one does in its place on your bike - or, wherever your bike is placed
// (in third person that wobbles from one frame to the next by half a metre and more: kept to its place,
// your own parts lost their dirt, and once wrongly placed never got it back), if it's drawn where it was
// in the world a frame ago (as far on as a fast bike goes): your bike's own part follows itself, another
// bike's copy, of your model, beside yours, is the gap between them away. Until then (just joined, not
// ridden yet), what's in your bike's box, as before.
struct OwnPartPlace {
    double   ref[3] = {};       // its model's origin on your bike (metres)
    double   travel = 0.0;      // metres your bike travelled with it there
    unsigned counted = 0;       // the last frame counted
    bool     known = false;
    unsigned offFrames = 0;     // frames running drawn off its place (following itself)
    unsigned seenFrame = 0;     // the last frame a draw of the mesh was taken for this place
    bool     haveWorld = false;
    double   world[3] = {};     // its model's origin in the world when last taken for yours (game units)
    unsigned worldFrame = 0;
    bool     haveVelocity = false;
    double   velocity[3] = {};  // its move the frame before (game units a frame)
    // Where it sits on your bike, kept from when it was learnt: its dirt is drawn from this, never from
    // where your bike is placed this frame (that wobbles: the mud slid up and down your bike with it,
    // and on a part placed high, all but went - the tire dirt, worked out on the tire alone, never did).
    bool     haveMatrix = false;
    double   toBike[16] = {};
};
struct OwnPartMemo {
    BodyCall                  call;
    std::vector<OwnPartPlace> places;  // (4 at most)
};
std::vector<OwnPartMemo> g_ownParts;
unsigned g_ownKnownSeen = 0;     // the last frame a known part of yours was drawn
constexpr double kOwnPartTravel = 3.0, kOwnPartSlack = 0.35, kOwnPartDrift = 1.2;

OwnPartMemo* FindOwnPart(const BodyCall& c)
{
    for (OwnPartMemo& o : g_ownParts)
        if (SameBodyCall(o.call, c))
            return &o;
    return nullptr;
}

double PlaceApart(const OwnPartPlace& place, const double toBike[16])
{
    const double dx = toBike[12] - place.ref[0], dy = toBike[13] - place.ref[1], dz = toBike[14] - place.ref[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// A known part of yours: 1 (yours: in its place, or following itself in the world), 0 (not yours: a
// copy of it off its place and away from where yours was), -1 (not a known part here: the box and the
// learning decide).
int KnownOwnPart(const DrawCall& draw, const ProgramModelview& mv, const BodyFrame& f, const double toBike[16], bool& exact,
                 const double** fixed)
{
    exact = false;
    *fixed = nullptr;
    OwnPartMemo* m = FindOwnPart(MakeBodyCall(draw));
    if (!m)
        return -1;
    double world[3];
    const bool haveWorld = OriginInWorld(mv, world);
    // The place it's nearest: on your bike, or (placed off) in the world.
    OwnPartPlace* nearest = nullptr;
    double apart = 1e9;
    bool follows = false;
    for (OwnPartPlace& place : m->places) {
        if (!place.known)
            continue;
        const double d = PlaceApart(place, toBike);
        bool self = false;
        if (haveWorld && place.haveWorld && place.worldFrame + 64 >= g_frameNumber) {
            // (Where it was gone on as it was going - its last frame's move - within 25 cm, and 8 cm more
            // each frame since: a bike's part moves smoothly. Not more: one mesh drawn twice on your bike,
            // 39 cm apart, was taken for the one copy.)
            const double frames = static_cast<double>(g_frameNumber - place.worldFrame);
            const double ahead = place.haveVelocity ? frames : 0.0;
            const double reach = std::min(3.0, 0.25 + 0.08 * frames + (place.haveVelocity ? 0.0 : 0.32 * frames));
            const double wx = world[0] - place.world[0] - place.velocity[0] * ahead, wy = world[1] - place.world[1] - place.velocity[1] * ahead,
                         wz = world[2] - place.world[2] - place.velocity[2] * ahead;
            self = std::sqrt(wx * wx + wy * wy + wz * wz) / f.unitsPerMetre <= reach;
        }
        if ((self && !follows) || ((self || !follows) && d < apart)) {
            apart = d;
            nearest = &place;
            follows = self;
        }
    }
    if (!nearest)
        return -1;
    const bool inPlace = apart <= kOwnPartSlack;
    if (!inPlace && !follows) {
        if (apart > kOwnPartDrift)
            return -1;
        // (Unless it's at a place of the mesh still being learnt: a second fork leg, its first known.)
        for (const OwnPartPlace& place : m->places)
            if (!place.known && PlaceApart(place, toBike) <= kOwnPartSlack)
                return -1;
        static int told = 0;
        if (told < 10) {
            ++told;
            Log("bike dirt: left out a part of your bike's model %.2f m from its place on yours, not where yours was "
                "(another bike's)", apart);
        }
        return 0;
    }
    nearest->seenFrame = g_frameNumber;
    if (haveWorld) {
        // (Its move a frame, from where it was the frame before: for where it should be next.)
        nearest->haveVelocity = nearest->haveWorld && nearest->worldFrame + 1 == g_frameNumber;
        for (int k = 0; k < 3 && nearest->haveVelocity; ++k)
            nearest->velocity[k] = world[k] - nearest->world[k];
        std::copy(world, world + 3, nearest->world);
        nearest->haveWorld = true;
        nearest->worldFrame = g_frameNumber;
    }
    g_ownKnownSeen = g_frameNumber;
    if (nearest->haveMatrix)
        *fixed = nearest->toBike;
    if (inPlace) {
        nearest->offFrames = 0;
        exact = true;
        return 1;
    }
    // Off its place, following itself: yours, where your bike is placed is off. Off it for 2 s on end
    // (and more than wobbling: over 35 cm all along): its place was learnt wrong - learnt again here.
    if (++nearest->offFrames > 256) {
        std::copy(toBike + 12, toBike + 15, nearest->ref);
        std::copy(toBike, toBike + 16, nearest->toBike);
        nearest->haveMatrix = true;
        nearest->offFrames = 0;
        static int told = 0;
        if (told < 10) {
            ++told;
            Log("bike dirt: a part of your bike (%d indices) has been %.2f m off its place for 2 s: its place learnt again", draw.count, apart);
        }
    }
    return 1;
}

// A part in your bike's box, not a known one here: learnt (each place it's drawn on its own), and
// given the dirt until any part of yours is known.
bool KeepOwnPart(const DrawCall& draw, const double toBike[16], const BodyFrame& f)
{
    const BodyCall c = MakeBodyCall(draw);
    OwnPartMemo* m = FindOwnPart(c);
    const bool learnt = g_ownKnownSeen != 0 && g_frameNumber - g_ownKnownSeen <= 120;
    if (!m) {
        if (g_ownParts.size() >= 256)
            return !learnt;
        g_ownParts.push_back(OwnPartMemo{});
        m = &g_ownParts.back();
        m->call = c;
    }
    // (Places not learnt and not seen for 30 frames go: ones where your bike was placed wobbling, before
    // it was placed from its biggest part - left, the real place never learnt, with "another" never
    // seen in the same frame.)
    m->places.erase(std::remove_if(m->places.begin(), m->places.end(),
                                   [](const OwnPartPlace& p) { return !p.known && p.seenFrame + 30 < g_frameNumber; }),
                    m->places.end());
    // Its place here: the nearest within 35 cm, else a new one (4 at most: else the least ridden with).
    OwnPartPlace* place = nullptr;
    double apart = 1e9;
    for (OwnPartPlace& candidate : m->places) {
        const double d = PlaceApart(candidate, toBike);
        if (d <= kOwnPartSlack && d < apart) {
            apart = d;
            place = &candidate;
        }
    }
    if (!place) {
        if (m->places.size() < 4) {
            m->places.push_back(OwnPartPlace{});
            place = &m->places.back();
        } else {
            place = &m->places.front();
            for (OwnPartPlace& candidate : m->places)
                if (!candidate.known && candidate.travel < place->travel)
                    place = &candidate;
            if (place->known)
                return !learnt;  // (four known places: this isn't one of them)
            *place = OwnPartPlace{};
        }
        std::copy(toBike + 12, toBike + 15, place->ref);
    }
    // Learning (only from your bike as found, not as held). A second place of a mesh only in frames
    // another of its places is drawn in too: two fork legs are drawn every frame, both; where your bike
    // is placed switching between two spots (another part of it taken for it) gives one mesh two places
    // that never are - learnt, the second let a bike of your model beside yours have the dirt.
    // (Drawn the frame before too, with another of its places this frame or the last: whichever of two
    // is drawn first each frame.)
    bool together = m->places.size() <= 1;
    if (!together && place->seenFrame + 1 == g_frameNumber)
        for (const OwnPartPlace& other : m->places)
            together = together || (&other != place && other.seenFrame + 1 >= g_frameNumber);
    place->seenFrame = g_frameNumber;
    if ((f.fresh || f.anchoredFrame == g_frameNumber) && together && place->counted != g_frameNumber && !place->known) {
        place->travel += f.moved;
        place->counted = g_frameNumber;
        if (place->travel >= kOwnPartTravel) {
            place->known = true;
            std::copy(toBike, toBike + 16, place->toBike);
            place->haveMatrix = true;
            g_ownKnownSeen = g_frameNumber;
            static int told = 0;
            if (told < 60) {
                ++told;
                Log("bike dirt: learnt a part of your bike (%d indices, %.2f m across, %.2f m up, %.2f m along)", draw.count, place->ref[0],
                    place->ref[1], place->ref[2]);
            }
        }
    }
    if (place->known)
        return true;  // (learnt just now)
    // Not learnt yet: with none of your parts known, what's in the box; else once it has kept its place
    // on your bike for half a metre of your riding - your own parts do within moments, a parked bike's
    // never (riding by, yours moves against it). (Left out till learnt, your bike's body never got the
    // dirt: its front parts were learnt first, the body's places were still settling - and then never
    // given it, nor taken for the part your bike is placed from, which would have settled them.)
    const bool riddenWith = place->travel >= 0.5;
    if (learnt && !riddenWith) {
        static int told = 0;
        if (told < 10) {
            ++told;
            Log("bike dirt: left out a part in your bike's space not yet ridden with (%d indices)", draw.count);
        }
    }
    return !learnt || riddenWith;
}

// ---- Rider dirt: mud and dust on your own rider's gear (kBodyFragmentApply, u_mx_bodyp.w) ----------
// The slider value where the old 100% now sits (RiderDirt 0.6 = the most there was before).
constexpr double kRiderDirtOldMost = 0.6;
// The same bike shader draws the riders. A rider's draw gets the mud only if it's yours, by the same
// rules as your bike's parts:
//  - in first person, the rider with the game's eye in its head (as Hide torso & head);
//  - else the one followed from frame to frame: its torso bone where it was in the world a frame ago,
//    gone on as it was going (a rider moves smoothly - even crashing; another is a metre and more away);
//  - and none followed (just joined, a respawn): the rider sat on your bike - its torso bone in your
//    bike's seat - for 30 frames on end, the same one all along (a rider riding by never is: yours
//    moves against it). A rider sat on your bike while the one followed is 2 m and more off it is taken
//    instead (the one followed was someone else).
// Your rider's measure at rest (u_mx_rleg / u_mx_rarm), from its bones' rest centres: of the bones off
// the body's midline, four each side - the two highest the arm (the shoulder nearer the midline, the
// elbow out), the other two the leg (the hip nearer the torso bone, the knee below); its feet a shin
// below the knees.
struct RiderTrack {
    bool     have = false;
    unsigned frame = 0;             // the frame world was last set
    double   world[3] = {};         // your rider's torso bone in the world (game units)
    bool     haveVelocity = false;
    double   velocity[3] = {};      // its move a frame
    bool     offBike = false;       // last seen 2 m and more from your bike
    bool     onSeat = false;        // last seen sat on your bike
    unsigned seatFrames = 0, seatFrame = 0;
    double   seatWorld[3] = {};     // a rider sat on your bike (to take it up)
    unsigned shown = 0;             // frames your rider was given the dirt in (for the log)
    bool     haveHead = false;      // where its head is (your helmet: see OwnHelmetDraw)
    unsigned headFrame = 0;
    double   head[3] = {};          // (world, game units)
    bool     haveEye = false;       // a rider with the game's eye in its head (first person) seen,
    unsigned eyeFrame = 0;          // that frame
};
RiderTrack g_riderTrack;
constexpr unsigned kRiderTakeFrames = 30;

bool RiderAtRest(const SkinnedProgram& skin, int bones, int& torso, GLfloat leg[4], GLfloat arm[4], int shoulders[2] = nullptr,
                 int hips[2] = nullptr, int knees[2] = nullptr)
{
    double halfSpan = 0;
    for (int b = 0; b < bones; ++b)
        halfSpan = std::max(halfSpan, std::fabs(double(skin.centre[b * 3])));
    if (halfSpan < 1e-3)
        return false;
    torso = -1;
    for (int b = 0; b < bones; ++b)
        if (std::fabs(skin.centre[b * 3]) <= 0.05 * halfSpan && (torso < 0 || skin.centre[b * 3 + 1] > skin.centre[torso * 3 + 1]))
            torso = b;
    if (torso < 0)
        return false;
    double shoulderX = 0, elbowX = 0, shoulderY = 0, hipY = 0, kneeY = 0;
    for (int side = 0; side < 2; ++side) {
        int limb[kMaxBones], count = 0;
        for (int b = 0; b < bones; ++b) {
            const float x = skin.centre[b * 3];
            if (side ? x > 0.05 * halfSpan : x < -0.05 * halfSpan)
                limb[count++] = b;
        }
        if (count != 4)
            return false;
        std::sort(limb, limb + 4, [&](int x, int y) { return skin.centre[x * 3 + 1] > skin.centre[y * 3 + 1]; });
        const auto Out = [&](int b) { return std::fabs(double(skin.centre[b * 3])); };
        const auto FromTorso = [&](int b) {
            double d = 0;
            for (int k = 0; k < 3; ++k)
                d += (skin.centre[b * 3 + k] - skin.centre[torso * 3 + k]) * (skin.centre[b * 3 + k] - skin.centre[torso * 3 + k]);
            return d;
        };
        const int shoulder = Out(limb[0]) <= Out(limb[1]) ? limb[0] : limb[1], elbow = shoulder == limb[0] ? limb[1] : limb[0];
        const int hip = FromTorso(limb[2]) <= FromTorso(limb[3]) ? limb[2] : limb[3], knee = hip == limb[2] ? limb[3] : limb[2];
        if (shoulders)
            shoulders[side] = shoulder;
        if (hips)
            hips[side] = hip;
        if (knees)
            knees[side] = knee;
        shoulderX += 0.5 * Out(shoulder);
        elbowX += 0.5 * Out(elbow);
        shoulderY += 0.5 * skin.centre[shoulder * 3 + 1];
        hipY += 0.5 * skin.centre[hip * 3 + 1];
        kneeY += 0.5 * skin.centre[knee * 3 + 1];
    }
    if (!(hipY > kneeY && shoulderY > hipY && elbowX > shoulderX))
        return false;
    const double footY = kneeY - (hipY - kneeY);
    leg[0] = static_cast<GLfloat>(footY);
    leg[1] = static_cast<GLfloat>(kneeY);
    leg[2] = static_cast<GLfloat>(hipY);
    leg[3] = 0.0f;
    arm[0] = static_cast<GLfloat>(shoulderX);
    arm[1] = static_cast<GLfloat>(elbowX);
    arm[2] = static_cast<GLfloat>(shoulderY);
    arm[3] = 0.0f;
    return true;
}

// In 3rd person, the rider nearest the look point (postfx's pick: the middle of your rider and bike, where
// the chase camera keeps it) is yours: within 1.5 m of it, and no further off than the nearest one drawn
// last frame (+0.3 m). A rider beside yours at the gate, 1 m over, came within 1.5 m too, and had the dirt.
struct LookPick {
    unsigned frame = 0;
    double   best = 1e9;      // m: this frame's nearest so far
    double   lastBest = 1e9;  // m: last frame's nearest (1e9: not known - none taken)
    int      steady = 0;      // frames the nearest has kept still (within 0.2 m)
};
bool NearestToLook(LookPick& pick, double metres)
{
    if (pick.frame != g_frameNumber) {
        const bool recent = g_frameNumber - pick.frame <= 4 && pick.best < 1e8;
        pick.steady = recent && pick.lastBest < 1e8 && std::fabs(pick.best - pick.lastBest) < 0.2 ? pick.steady + 1 : 0;
        pick.lastBest = recent ? pick.best : 1e9;
        pick.best = 1e9;
        pick.frame = g_frameNumber;
    }
    pick.best = std::min(pick.best, metres);
    // (None taken until the nearest has kept still a frame: the look point settles over the first frames - yours
    // 0.99 m off, then 0.39 m - and the rider beside yours, 1.07 m off, was taken as well.)
    return metres < 1.5 && pick.steady >= 1 && metres <= pick.lastBest + 0.3;
}

// Whether the rider about to be drawn is yours (its measure at rest in leg / arm).
bool OwnRiderDraw(const SkinnedProgram& skin, GLfloat leg[4], GLfloat arm[4])
{
    const int bones = skin.bones;
    int torso = -1, shoulders[2] = { -1, -1 }, hips[2] = { -1, -1 };
    if (!RiderAtRest(skin, bones, torso, leg, arm, shoulders, hips))
        return false;
    // Its torso bone: in the game camera's space (the modelview the game sent), and in the world.
    const float* m = skin.rawView;
    const float* p = skin.position + torso * 3;
    double raw[3], world[3], view[16], inv[16];
    for (int r = 0; r < 3; ++r)
        raw[r] = double(m[r]) * p[0] + double(m[4 + r]) * p[1] + double(m[8 + r]) * p[2] + m[12 + r];
    if (!postfx::FrameRawView(view) || !InverseAffine(view, inv))
        return false;
    for (int r = 0; r < 3; ++r)
        world[r] = inv[r] * raw[0] + inv[4 + r] * raw[1] + inv[8 + r] * raw[2] + inv[12 + r];
    BodyFrame& f = CurrentBodyFrame();
    const double u = f.unitsPerMetre > 0.0 ? f.unitsPerMetre : 3.2808;
    // Where it is on your bike (metres: x across, y up from the axles' line, z forward from between them).
    bool onSeat = false, nearBike = false;
    double seat[3] = {};
    if (f.have) {
        for (int r = 0; r < 3; ++r)
            seat[r] = f.fromRaw[r] * raw[0] + f.fromRaw[4 + r] * raw[1] + f.fromRaw[8 + r] * raw[2] + f.fromRaw[12 + r];
        onSeat = std::fabs(seat[0]) < 0.5 && seat[1] > -0.2 && seat[1] < 1.8 && seat[2] > -1.2 && seat[2] < 0.8;
        nearBike = seat[0] * seat[0] + seat[1] * seat[1] + seat[2] * seat[2] < 2.0 * 2.0;
    }
    RiderTrack& t = g_riderTrack;
    const auto Apart = [&](const double a[3], const double b[3]) {
        const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz) / u;
    };
    bool hidden[kMaxBones] = {};
    double rest[3] = {}, size = 0;
    const bool firstPerson = OwnTorso(skin, bones, hidden, rest, &size);
    if (t.have && g_frameNumber - t.frame > 64) {
        t.have = false;
        Log("rider dirt: your rider not seen for 64 frames: looking for it on your bike again");
    }
    bool follows = false;
    if (t.have) {
        const double frames = static_cast<double>(g_frameNumber - t.frame);
        const double ahead = t.haveVelocity ? frames : 0.0;
        const double expected[3] = { t.world[0] + t.velocity[0] * ahead, t.world[1] + t.velocity[1] * ahead, t.world[2] + t.velocity[2] * ahead };
        const double reach = std::min(3.0, 0.3 + 0.1 * frames + (t.haveVelocity ? 0.0 : 0.32 * frames));
        const double off = Apart(world, expected);
        follows = off <= reach;
        // (Not from your seat to a rider beside your bike in one jump: the one followed sat on your bike, this
        // one doesn't, and it's further off than a rider moves in a frame - at the gate, the rider next to you,
        // ~1 m over, came within reach after a few frames your rider wasn't seen, and the dirt went on to him
        // for good. Your rider thrown off it moves on from where it was: followed, as always.)
        if (follows && f.have && t.onSeat && !onSeat && off > 0.45)
            follows = false;
    }
    // A rider sat on your bike: counted frame by frame (the same one: following itself).
    bool take = false;
    if (onSeat && !follows) {
        if (t.seatFrame != g_frameNumber) {
            const bool same = t.seatFrames > 0 && t.seatFrame + 1 == g_frameNumber && Apart(world, t.seatWorld) < 0.5;
            t.seatFrames = same ? t.seatFrames + 1 : 1;
            t.seatFrame = g_frameNumber;
            std::copy(world, world + 3, t.seatWorld);
        }
        // (Taken from one followed that's off your bike - or not sat on it: a rider beside yours, followed by
        // mistake, kept it while yours sat there.)
        take = t.seatFrames >= kRiderTakeFrames && (!t.have || t.offBike || !t.onSeat);
        // (Never while a rider has the game's eye in its head: that one's yours. After a replay, your bike was
        // placed on another's 300 m off, and the rider on it and the one in your eyes were taken in turn.)
        if (t.haveEye && g_frameNumber - t.eyeFrame < 30)
            take = false;
    }
    // In 3rd person: the rider the chase camera keeps in its spot (postfx's pick, the one the look keys orbit) is
    // yours, and no other - its torso the nearest to the middle of your rider and bike (NearestToLook). Your bike's anchor (the
    // bike dirt's) took another bike every 2 s in a race with bots (155 m off), and the rider sat on it was taken
    // for yours: the dirt, the jersey flow and the untucked jersey on a bot's rider.
    double lookEye[3];
    const bool byLook = !firstPerson && postfx::OwnRiderForLook(lookEye);
    if (byLook) {
        double d2 = 0.0;
        for (int r = 0; r < 3; ++r)
            d2 += (raw[r] - lookEye[r]) * (raw[r] - lookEye[r]);
        static LookPick pick;
        if (!NearestToLook(pick, std::sqrt(d2) / postfx::GameUnitsPerMetre()))
            return false;
        if (!follows)
            take = true;
    }
    if (firstPerson) {
        t.haveEye = true;
        t.eyeFrame = g_frameNumber;
    }
    if (!firstPerson && !follows && !take)
        return false;
    static int told = 0;
    if (!follows && told < 20) {
        ++told;
        Log("rider dirt: your rider %s (its torso %.2f m across, %.2f m up, %.2f m along your bike)",
            firstPerson ? "found: the game's eye is in its head"
            : byLook    ? "found: where the 3rd person camera keeps you"
            : t.have    ? "taken: sat on your bike while the one followed was off it"
                        : "found: sat on your bike",
            seat[0], seat[1], seat[2]);
    }
    if (t.frame != g_frameNumber || !follows) {
        const unsigned frames = g_frameNumber - t.frame;
        t.haveVelocity = follows && t.have && frames >= 1 && frames <= 3;
        for (int k = 0; k < 3 && t.haveVelocity; ++k)
            t.velocity[k] = (world[k] - t.world[k]) / frames;
        std::copy(world, world + 3, t.world);
        t.frame = g_frameNumber;
        t.have = true;
        t.offBike = f.have && !nearBike;
        t.onSeat = onSeat;
        if (++t.shown % 4096 == 1)
            Log("rider dirt: on your rider (%u frames)", t.shown);
    }
    // Its head, for your helmet (a rigid draw of its own: OwnHelmetDraw): at rest, over the shoulders by
    // 60% of the way up from the hips to them; carried by the torso bone (the head turns with it), the
    // rest pose's size taken to the bones' (the hips to the shoulders, at rest and as drawn).
    {
        const float* c = skin.centre;
        const float* tp = skin.position;
        double restSh[3], restHp[3], posSh[3], posHp[3], restLen = 0, posLen = 0;
        for (int k = 0; k < 3; ++k) {
            restSh[k] = 0.5 * (double(c[shoulders[0] * 3 + k]) + c[shoulders[1] * 3 + k]);
            restHp[k] = 0.5 * (double(c[hips[0] * 3 + k]) + c[hips[1] * 3 + k]);
            posSh[k] = 0.5 * (double(tp[shoulders[0] * 3 + k]) + tp[shoulders[1] * 3 + k]);
            posHp[k] = 0.5 * (double(tp[hips[0] * 3 + k]) + tp[hips[1] * 3 + k]);
            restLen += (restSh[k] - restHp[k]) * (restSh[k] - restHp[k]);
            posLen += (posSh[k] - posHp[k]) * (posSh[k] - posHp[k]);
        }
        restLen = std::sqrt(restLen);
        posLen = std::sqrt(posLen);
        if (restLen > 1e-4) {
            const double k = std::min(10.0, std::max(0.1, posLen / restLen));
            double off[3], model[3], headRaw[3];
            for (int i = 0; i < 3; ++i)
                off[i] = (restSh[i] + (restSh[i] - restHp[i]) * 0.6 - c[torso * 3 + i]) * k;
            const GLfloat* r = skin.rotation + torso * 9;
            for (int i = 0; i < 3; ++i) {
                double sum = tp[torso * 3 + i];
                for (int j = 0; j < 3; ++j)
                    sum += (skin.transposed ? r[i * 3 + j] : r[j * 3 + i]) * off[j];
                model[i] = sum;
            }
            for (int i = 0; i < 3; ++i)
                headRaw[i] = double(m[i]) * model[0] + double(m[4 + i]) * model[1] + double(m[8 + i]) * model[2] + m[12 + i];
            for (int i = 0; i < 3; ++i)
                t.head[i] = inv[i] * headRaw[0] + inv[4 + i] * headRaw[1] + inv[8 + i] * headRaw[2] + inv[12 + i];
            t.haveHead = true;
            t.headFrame = g_frameNumber;
        }
    }
    return true;
}

// Whether the rigid draw about to be made is your helmet: a mesh the size of one (12 to 70 cm) drawn by
// the riders' program, its middle within 30 cm of your rider's head - as your rider was drawn this frame,
// or gone on as it was going since (the helmet can come first). Another rider's head is a metre away.
bool OwnHelmetDraw(const DrawCall& draw)
{
    const RiderTrack& t = g_riderTrack;
    if (!t.haveHead || g_frameNumber - t.headFrame > 8 || !StaticDraw(draw))
        return false;
    const auto mv = g_programModelview.find(g_program);
    if (mv == g_programModelview.end() || mv->second.frame != g_frameNumber || mv->second.kind != ModelviewKind::Scene ||
        mv->second.transposed)
        return false;
    const DrawBounds* b = CachedBounds(draw);
    if (!b || !b->valid)
        return false;
    const BodyFrame& f = CurrentBodyFrame();
    const double u = f.unitsPerMetre > 0.0 ? f.unitsPerMetre : 3.2808;
    const float* raw = mv->second.raw;
    double mid[3], biggest = 0;
    for (int c = 0; c < 3; ++c) {
        mid[c] = 0.5 * (static_cast<double>(b->lo[c]) + b->hi[c]);
        const double scale = std::sqrt(double(raw[c * 4]) * raw[c * 4] + double(raw[c * 4 + 1]) * raw[c * 4 + 1] +
                                       double(raw[c * 4 + 2]) * raw[c * 4 + 2]);
        biggest = std::max(biggest, (static_cast<double>(b->hi[c]) - b->lo[c]) * scale / u);
    }
    if (biggest < 0.12 || biggest > 0.7)
        return false;
    double view[16], inv[16], at[3], world[3];
    if (!postfx::FrameRawView(view) || !InverseAffine(view, inv))
        return false;
    for (int r = 0; r < 3; ++r)
        at[r] = double(raw[r]) * mid[0] + double(raw[4 + r]) * mid[1] + double(raw[8 + r]) * mid[2] + raw[12 + r];
    for (int r = 0; r < 3; ++r)
        world[r] = inv[r] * at[0] + inv[4 + r] * at[1] + inv[8 + r] * at[2] + inv[12 + r];
    const double frames = static_cast<double>(g_frameNumber - t.headFrame);
    const double ahead = t.haveVelocity ? frames : 0.0;
    double d = 0;
    for (int k = 0; k < 3; ++k) {
        const double e = world[k] - (t.head[k] + t.velocity[k] * ahead);
        d += e * e;
    }
    const double apart = std::sqrt(d) / u, reach = 0.3 + 0.05 * frames;
    if (apart > reach && apart < 0.8) {  // (near your head but not taken: for the log, if your helmet stays clean)
        static int told = 0;
        if (told < 10) {
            ++told;
            Log("rider dirt: a helmet-sized part (%d indices, %.2f m) %.2f m from your rider's head: not taken for your helmet",
                draw.count, biggest, apart);
        }
    }
    return apart <= reach;
}

// ---- Tricks: your rider's superman and nac-nac (Config::supermanTrick, nacTrick; tricks.h) ----------
// While the trick's button is held in the air, your own rider's draws get the trick's bones instead of the
// game's, as Hide torso & head does - the game's own are kept (SkinnedProgram::position), and everything that
// finds and follows your rider goes on reading those. Its helmet, a rigid draw of its own, has its modelview
// moved to match, that draw alone. Third person, riding; the shadow is the pose's. Nothing reaches the game.
struct TrickState {
    bool           held = false;       // the button (the trick's that is on, or next)
    bool           nac = false;        // that one's the nac-nac (else the superman): changes only sat on the bike
    double         nacSide = -1;       // the leg that goes over: 1 the right, -1 the left - in a whip the one that ends up under the bike, else the other one each time, the right first
    bool           watch = false;      // your bike followed before the button too, for the way it's whipped (the nac-nac on)
    tricks::Whip   whip;
    bool           ready = false;      // third person, riding: a trick can be done this frame
    double         airLeft = -1;       // seconds till the wheels touch (negative: on the ground)
    double         height = 0;         // the lower wheel over the ground (m; for the trace)
    double         airFor = 0;         // how long the tires have been off the ground
    tricks::Flight flight;             // whether they are
    double         lastAt = -1;
    tricks::Timing timing;
    // A replay: the rider it's filming does them, the free camera or its keyframes as well (postfx's WatchedRider) - by a clock
    // of its own, the replay's: slow in slow motion, standing while it's paused.
    bool     replay = false;
    double   clock = 0;                // (TrickNow)
    double   wall = 0, seenWall = 0;   // camera::ContentTime, last frame's and as the rider was last drawn
    // Your rider, followed while a trick's on or wanted (its torso bone in the world).
    bool     have = false;
    unsigned frame = 0;                // the frame it was last drawn in
    double   seenAt = 0;
    double   torso[3] = {}, velocity[3] = {};
    tricks::Seat seat;
    bool     haveSeat = false;
    // Where your bike has been (its pegs), the last frames of it: its speed now, falling freely.
    static constexpr int kPast = 32;
    double   past[kPast][4] = {};      // time, x, y, z
    int      pasts = 0;
    // This frame's pose: the game's bones and ours, matched bone by bone to each of your rider's pieces.
    bool     posed = false;
    unsigned posedFrame = 0;
    double   posedAt = 0;
    int      bones = 0;
    GLfloat  centre[kMaxBones * 3] = {}, position[kMaxBones * 3] = {};
    GLfloat  newPosition[kMaxBones * 3] = {}, newRotation[kMaxBones * 9] = {};
    bool     transposed = false;
    tricks::HeadMove head;
    bool     moved = false;            // the pose isn't the game's own
    tricks::Skeleton skeleton;         // which of its bones is which
};
TrickState g_trick;
// Your rider's whole pose, its torso and head not hidden (g_trickDraw 3).
struct TrickCastPose {
    GLfloat position[kMaxBones * 3] = {}, rotation[kMaxBones * 9] = {};
} g_trickCast;

// The goggles' tear-off (Config::tearOff; tricks.h Tear), and the dirt on them (Config::goggleDirt). Your rider's
// posed as in a trick (TrickRider), in first person as well.
struct TearState {
    bool         ready = false;        // riding: a tear-off can be done this frame
    bool         third = false;        // the game's camera in third person
    bool         pressed = false;      // the button, last frame
    double       wanted = 0;           // pressed, and your rider not found yet: so much longer
    tricks::Tear tear;
    // Where your helmet is drawn (third person): off your torso bone, in the world.
    bool     haveHelmet = false;
    unsigned helmetFrame = 0;
    double   helmetOff = 0;            // how far its middle is from your head's (the nearest of that frame's)
    double   helmetFrom[3] = {}, helmetTurn[9] = {};
    double   torso[3] = {}, torsoAt = -1, velocity[3] = {};  // your rider's speed, off its own torso
    // The sheets of film: the one in the hand, and those flying.
    static constexpr int kFilms = 4;
    tricks::Film films[kFilms];
    int      inHand = -1;
    double   filmAt = 0;
    int      glove = -1;               // your rider's left glove (fingers::Match; -1: not seen, or not one known)
    int      pulled = 0;               // tear-offs so far (which film, which spots next)
    // The dirt.
    bool     came = false;             // this tear-off has taken it
    double   dirt = 0, slide = -1;     // how far it's built up (0..1), and on its way off (0..1; negative: not)
    int      resets = -1;
};
TearState g_tear;

double TearSeconds() { return g_tear.tear.time; }
double GoggleDirt() { return g_tear.dirt; }
bool TearWanted() { return g_tear.ready && (g_tear.tear.time >= 0 || g_tear.wanted > 0); }

// The films as they are now, to be drawn.
void ShowFilms()
{
    postfx::FilmPiece pieces[TearState::kFilms];
    int count = 0;
    for (const tricks::Film& f : g_tear.films) {
        if (!f.live)
            continue;
        postfx::FilmPiece& p = pieces[count++];
        static_assert(postfx::FilmPiece::kPoints == tricks::Film::kPoints, "the same points");
        std::copy(&f.at[0][0], &f.at[0][0] + 3 * tricks::Film::kPoints, &p.at[0][0]);
        tricks::FilmEdges(f, p.half);
        p.seed = f.seed;
        p.alpha = std::min(1.0, std::max(0.0, tricks::kFilmSeconds - std::max(0.0, f.age)));
    }
    postfx::SetFilms(pieces, count);
}
struct TrickHelmetDraw {
    GLfloat raw[16] = {}, uploaded[16] = {};  // moved: as ProgramModelview's
} g_trickHelmet;

void TrickForget()
{
    g_trick.have = g_trick.haveSeat = g_trick.posed = false;
    g_trick.pasts = 0;
    g_trick.whip = tricks::Whip{};
}

double TrickAmount() { return g_trick.timing.amount; }
double TrickAirLeft() { return g_trick.airLeft; }
double TrickHeight() { return g_trick.height; }

double TrickNow() { return g_trick.replay ? g_trick.clock : camera::ContentTime(); }

// Your rider's velocity - in a replay, that of the one it's filming.
bool TrickVelocity(double world[3])
{
    return g_trick.replay ? postfx::WatchedRiderVelocity(world) : postfx::OwnRiderVelocity(world);
}

double TrickUnits() { return postfx::GameUnitsPerMetre() > 0 ? postfx::GameUnitsPerMetre() : 3.2808; }

// The lower of your bike's tires over the ground as it'd be in t seconds, falling freely as it is now (game
// units). False: no heightmap there. (The axles from the pegs, on a 450: the rear 0.61 m back, the front 0.88 m
// ahead and a little lower; tires 0.34 m round them.)
bool TrickClearance(double t, double& clearance)
{
    const TrickState& k = g_trick;
    const double u = TrickUnits();
    const double at[2][2] = { { -0.61, -0.01 }, { 0.88, -0.07 } };  // forward, up
    clearance = 1e9;
    for (const auto& a : at) {
        double p[3];
        for (int i = 0; i < 3; ++i)
            p[i] = k.seat.pegs[i] + (k.seat.forward[i] * a[0] + k.seat.up[i] * a[1]) * u + k.velocity[i] * t;
        p[1] -= (0.34 + 0.5 * 9.81 * t * t) * u;
        double ground = 0;
        if (!HillGroundAt(p[0], p[2], ground))
            return false;
        clearance = std::min(clearance, p[1] - ground);
    }
    return true;
}

// Your bike's speed this moment (k.velocity), off where its pegs were about a tenth of a second ago, gravity's
// part of it known. (postfx's own is smoothed: 0.15-0.2 s behind, and the landing looked that much further off.)
void TrickSpeed()
{
    TrickState& k = g_trick;
    const auto Past = [&](int back) -> const double* { return k.past[(k.pasts - 1 - back) % TrickState::kPast]; };
    // (A replay's: one for every step of the game's, 128 a second - the rider stands between two, in slow motion.)
    const bool same = k.replay && k.pasts > 0 && k.seenAt >= Past(0)[0] &&
                      (k.seenAt - Past(0)[0] < 0.007 ||
                       (k.seenAt - Past(0)[0] < 0.1 && std::fabs(k.seat.pegs[0] - Past(0)[1]) + std::fabs(k.seat.pegs[1] - Past(0)[2]) +
                                                               std::fabs(k.seat.pegs[2] - Past(0)[3]) < 1e-3 * TrickUnits()));
    if (!same) {
        if (k.pasts > 0 && k.seenAt <= Past(0)[0])
            return;  // (the same moment again: the game paused)
        double* next = k.past[k.pasts % TrickState::kPast];
        next[0] = k.seenAt;
        std::copy(k.seat.pegs, k.seat.pegs + 3, next + 1);
        if (++k.pasts >= 2 * TrickState::kPast)
            k.pasts -= TrickState::kPast;  // (the same places in the ring)
    }
    const double* p = Past(0);
    const int known = std::min(k.pasts, TrickState::kPast);
    for (int back = 1; back < known; ++back) {
        const double* then = Past(back);
        const double dt = p[0] - then[0];
        if (dt < 0.09)
            continue;
        if (dt > 0.3 || std::fabs(p[1] - then[1]) + std::fabs(p[2] - then[2]) + std::fabs(p[3] - then[3]) > 80.0 * dt * TrickUnits())
            return;  // (a gap, or a jump elsewhere)
        for (int i = 0; i < 3; ++i)
            k.velocity[i] = (p[1 + i] - then[1 + i]) / dt;
        k.velocity[1] -= 0.5 * 9.81 * TrickUnits() * dt;
        return;
    }
}

// In a replay: whether the bike filmed is on the ground - no free fall in how its pegs have moved the last quarter of a
// second (a parabola laid through their heights). postfx's TiresRolling goes by your own rider.
bool TrickRolling(double& speed)
{
    const TrickState& k = g_trick;
    const double u = TrickUnits();
    speed = std::sqrt(k.velocity[0] * k.velocity[0] + k.velocity[1] * k.velocity[1] + k.velocity[2] * k.velocity[2]) / u;
    const int known = std::min(k.pasts, TrickState::kPast);
    const auto Past = [&](int back) -> const double* { return k.past[(k.pasts - 1 - back) % TrickState::kPast]; };
    double m[3][4] = {};
    int n = 0;
    for (int back = 0; back < known; ++back) {
        const double* p = Past(back);
        const double t = p[0] - Past(0)[0];
        if (t < -0.25 || (back > 0 && Past(back - 1)[0] - p[0] > 0.1))
            break;
        const double row[3] = { 1.0, t * 10.0, t * t * 100.0 }, y = (p[2] - Past(0)[2]) / u;
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j)
                m[i][j] += row[i] * row[j];
            m[i][3] += row[i] * y;
        }
        ++n;
    }
    if (n < 5 || Past(0)[0] - Past(n - 1)[0] < 0.12)
        return true;
    for (int c = 0; c < 3; ++c) {  // (positive definite: no pivots needed)
        if (std::fabs(m[c][c]) < 1e-12)
            return true;
        for (int r = c + 1; r < 3; ++r) {
            const double f = m[r][c] / m[c][c];
            for (int i = c; i < 4; ++i)
                m[r][i] -= f * m[c][i];
        }
    }
    const double up = 2.0 * 100.0 * m[2][3] / m[2][2];  // m/s2
    return !(up < -0.6 * 9.81);
}

// Your bike found this frame: its speed and the way it's whipped. False: the speed not known.
bool TrickMotion()
{
    TrickState& k = g_trick;
    if (!k.haveSeat || !TrickVelocity(k.velocity))
        return false;
    TrickSpeed();
    if (!std::isfinite(k.velocity[0] + k.velocity[1] + k.velocity[2]))
        k.velocity[0] = k.velocity[1] = k.velocity[2] = 0;  // (never followed by that: it'd be lost)
    if (k.watch)
        tricks::StepWhip(k.whip, k.seenAt, k.seat, k.velocity, TrickUnits());
    return true;
}

// The goggles' tear-off, once a frame: its button, the films in the air, and the dirt on the lens.
void TearFrame(const Config& cfg, double now, double dt)
{
    TearState& t = g_tear;
    TrickState& k = g_trick;
    // (Tests: MXCAM_TEST_TEAR_AT - its button pressed that many seconds in; never a key sent anywhere.
    // MXCAM_TEST_GOGGLES - the goggles that dirty from the start.)
    const auto Number = [](const char* name) {
        char text[16] = "";
        return GetEnvironmentVariableA(name, text, sizeof text) > 0 ? atof(text) : -1.0;
    };
    static const double testAt = Number("MXCAM_TEST_TEAR_AT"), testDirt = Number("MXCAM_TEST_GOGGLES");
    static const double began = now;
    const bool third = k.replay || postfx::ThirdPersonCamera();
    const bool typing = k.replay && replayui::TypingInConsole();
    const bool key = !typing && cfg.tearOffKey > 0 && cfg.tearOffKey < 256 && GameHasFocus() && (GetAsyncKeyState(cfg.tearOffKey) & 0x8000) != 0;
    const bool pad = cfg.tearOffControl != gamepad::kNone && gamepad::IsDown(cfg.tearOffControl);
    const bool pressed = ((key || pad) && !OverlayPanelOpen()) || (testAt >= 0 && now - began >= testAt && now - began < testAt + 0.2);
    const bool press = pressed && !t.pressed;
    t.pressed = pressed;
    t.ready = cfg.tearOff && (k.replay || (replay::Current() == replay::Mode::Off && !replay::Watching() && !gamertags::Watching()));
    if (!t.ready || third != t.third) {  // (another camera: your rider's found another way)
        if (TearWanted() || t.tear.time >= 0)
            TrickForget();
        t.tear = tricks::Tear{};
        t.wanted = 0;
        t.haveHelmet = false;
        t.third = third;
    }
    // Your rider on its bike, and found: it can start (or go on).
    if (k.have && now - k.seenAt > 0.3)
        TrickForget();
    const bool onBike = k.have && k.haveSeat && k.seat.onBike;
    if (t.ready && press && t.tear.time < 0)
        t.wanted = 0.4;
    const bool was = t.tear.time >= 0;
    static int told = 0;
    if (tricks::StepTear(t.tear, dt, t.wanted > 0, onBike && k.timing.amount <= 0.0) && !was) {
        t.wanted = 0;
        t.came = false;
        if (told < 100) {
            ++told;
            Log("tear-off: pulled (%s; the goggles %.0f%% dirty)", k.replay ? "a replay" : third ? "3rd person" : "1st person", t.dirt * 100.0);
        }
    } else if (t.wanted > 0 && (t.wanted -= dt) <= 0 && told < 100) {
        ++told;
        Log("tear-off: pressed, and none done: %s", !k.have ? "your rider isn't found" : !onBike ? "your rider isn't on the bike" : "in a trick");
    }
    if (third && TearWanted()) {
        double v[3];
        if (TrickVelocity(v) && std::isfinite(v[0] + v[1] + v[2]))
            std::copy(v, v + 3, k.velocity);
    }
    // The films flying. (The one in the hand goes with it: TrickRider.)
    if (t.inHand >= 0 && !(t.tear.time >= 0 && t.tear.time < tricks::kTearLetGo && t.tear.share > 0.5))
        t.inHand = -1;
    bool flying = false;
    for (int i = 0; i < TearState::kFilms; ++i) {
        tricks::Film& f = t.films[i];
        if (!f.live)
            continue;
        flying = true;
        if (i == t.inHand)
            continue;
        double ground = -1e9;
        HillGroundAt(f.at[0][0], f.at[0][2], ground);
        tricks::StepFilm(f, dt, nullptr, TrickUnits(), ground);
    }
    if (flying)
        ShowFilms();

    // ---- The dirt on the goggles: more as you ride, off with the film as it's pulled.
    if (t.resets != gamelog::ResetCount()) {  // (a rejoin, a new race: clean ones)
        t.resets = gamelog::ResetCount();
        t.dirt = testDirt > 0 ? testDirt : 0.0;
        t.slide = -1;
    }
    if (!cfg.tearOff || cfg.goggleDirt <= 0.0) {
        t.dirt = testDirt > 0 ? testDirt : 0.0;
        t.slide = -1;
    } else if (!k.replay) {  // (a replay's rider wears goggles of their own: yours stay as you left them)
        double speed = 0;
        if (t.ready && t.slide < 0 && postfx::RiderSpeed(speed) && speed > 2.5) {
            const double weather = cfg.weather == kWeatherRain ? 1.6 : 1.0;
            const double rate = std::min(1.3, 0.35 + speed / 18.0) * weather + 5.0 * postfx::RoostInFace();
            t.dirt = std::min(1.0, t.dirt + dt * rate / (60.0 * cfg.goggleDirtMinutes));
        }
        if (t.tear.time >= tricks::kTearPull + 0.02 && !t.came) {
            t.came = true;
            t.slide = 0;
        }
        if (t.slide >= 0 && (t.slide += dt / 0.20) >= 1.0) {
            t.slide = -1;
            t.dirt = 0;
            ++t.pulled;
        }
    }
    const double off = std::max(0.0, t.slide);
    postfx::SetGoggleDirt(t.ready && !k.replay ? t.dirt : 0.0, 1 + t.pulled % 40, off * off * (3.0 - 2.0 * off));
}

// A tear-off on in third person: your speed kept up to date. (It stood at what it was as the button was pressed, and turning
// or braking the helmet, and the hand going to it, were looked for where you'd have been.)
void TearMotion()
{
    if (TearWanted() && g_tear.third && g_trick.have && TrickNow() - g_trick.seenAt < 0.3)
        TrickMotion();
}

// Whether the game plays a replay whose riders can do tricks: any camera but one on them (a GoPro). Never a race, ridden
// or watched live: those go on recording.
bool TrickReplay(const Config& cfg)
{
    if ((!cfg.AirTricks() && !cfg.tearOff) || replay::Current() == replay::Mode::Helmet)
        return false;
    static const bool pretend = GetEnvironmentVariableA("MXCAM_TEST_PAN_WATCHING", nullptr, 0) > 0;  // (tests: as if watching)
    return pretend || replayui::Active() ||
           ((replay::PlayingDemo() || gamertags::WatchingSavedReplay() || replay::Current() != replay::Mode::Off) && !gamelog::RecordingGrows());
}

// No trick, no tear-off, nobody followed: another rider's, another time, from here on.
void TrickStop()
{
    TrickState& k = g_trick;
    k.timing = tricks::Timing{};
    k.flight = tricks::Flight{};
    k.airFor = 0;
    k.airLeft = -1;
    TrickForget();
    g_tear.tear = tricks::Tear{};
    g_tear.wanted = 0;
    g_tear.haveHelmet = false;
    g_tear.torsoAt = -1;
    g_tear.inHand = -1;
    bool flying = false;
    for (tricks::Film& f : g_tear.films) {
        flying = flying || f.live;
        f.live = false;
    }
    if (flying)
        ShowFilms();
}

// The replay's clock (TrickState::clock), and what ends a trick there.
void TrickReplayFrame(const Config& cfg)
{
    TrickState& k = g_trick;
    const double wall = camera::ContentTime();
    const bool playing = TrickReplay(cfg);
    if (playing != k.replay) {
        TrickStop();
        k.replay = playing;
        k.clock = k.wall = k.seenWall = wall;
        k.lastAt = -1;
        static int told = 0;
        if (told < 20) {
            ++told;
            Log("trick: %s", playing ? "a replay: the rider it's filming does the tricks" : "the replay's over: your own rider again");
        }
    }
    if (playing) {
        const bool bar = replayui::Active();
        // (Paused: nobody drawn has moved for longer than the game's steps are apart, 128 a second as recorded.)
        const double speed = bar ? std::min(8.0, std::max(0.1, replayui::Speed())) : 1.0;
        const bool stands = postfx::RidersStoodStill() > std::max(0.04, 0.025 / speed);
        k.clock += stands ? 0.0 : std::min(0.1, std::max(0.0, wall - k.wall)) * speed;
        // (Wound on or back, or out of the picture a while: somewhere else by now.)
        if (bar && (replayui::Seeking() || replayui::Holding() != 0))
            TrickStop();
        else if ((k.timing.amount > 0.0 || g_tear.tear.time >= 0) && wall - k.seenWall > 0.6 && !(bar && replayui::Paused()))
            TrickStop();
    }
    k.wall = wall;
    postfx::FollowWatchedRider(playing, playing && (k.timing.amount > 0.0 || k.timing.going || TearWanted()));
}

// Once a frame, at its end: the button, and whether you're in the air.
void TrickFrame(const Config& cfg)
{
    TrickState& k = g_trick;
    TrickReplayFrame(cfg);
    const double now = TrickNow();
    const double dt = k.lastAt >= 0 ? std::min(0.1, std::max(0.0, now - k.lastAt)) : 0.0;
    k.lastAt = now;
    // (Tests: MXCAM_TEST_TRICK_HELD - the button held from that many seconds in; never a key sent anywhere.)
    static const double testHeld = [] {
        char text[16] = "";
        return GetEnvironmentVariableA("MXCAM_TEST_TRICK_HELD", text, sizeof text) > 0 ? atof(text) : -1.0;
    }();
    static const double testLetGo = [] {  // (MXCAM_TEST_TRICK_LETGO: let go of for a moment that many seconds in)
        char text[16] = "";
        return GetEnvironmentVariableA("MXCAM_TEST_TRICK_LETGO", text, sizeof text) > 0 ? atof(text) : 1e9;
    }();
    static const double began = now;
    const auto Held = [&](bool on, int keyCode, int control) {
        const bool key = keyCode > 0 && keyCode < 256 && !(k.replay && replayui::TypingInConsole()) && GameHasFocus() && (GetAsyncKeyState(keyCode) & 0x8000) != 0;
        const bool pad = control != gamepad::kNone && gamepad::IsDown(control);
        return on && !TearWanted() && (((key || pad) && !OverlayPanelOpen()) || (testHeld >= 0 && now - began >= testHeld && !(now - began >= testLetGo && now - began < testLetGo + 0.2)));
    };
    TearFrame(cfg, now, dt);
    const bool superman = Held(cfg.supermanTrick, cfg.trickKey, cfg.trickControl), nac = Held(cfg.nacTrick, cfg.nacKey, cfg.nacControl);
    if (k.timing.amount <= 0.0 && !k.timing.going && !(k.nac ? nac : superman) && (superman || nac)) {  // (the other one's button)
        k.nac = nac;
        k.timing.spent = false;
    }
    k.held = k.nac ? nac : superman;
    const bool before = k.ready;
    k.ready = cfg.AirTricks() &&
              (k.replay || (!(cfg.enabled && !StandsDown(cfg)) && postfx::ThirdPersonCamera() && replay::Current() == replay::Mode::Off &&
                            !replay::Watching() && !gamertags::Watching()));
    k.watch = k.ready && (cfg.nacTrick || k.replay);  // (a replay's: for how it has moved as well, TrickRolling)
    if (!k.ready) {
        if (before) {
            k.timing = tricks::Timing{};
            if (!TearWanted())
                TrickForget();
        }
        TearMotion();
        k.airLeft = -1;
        return;
    }
    // In the air: falling freely (postfx reads it off how your rider moves, as the roost and the tire sounds).
    double speed = 0;
    const bool rolling = k.replay ? TrickRolling(speed) : postfx::TiresRolling(speed);
    if (!(k.held || k.timing.amount > 0.0)) {
        if (!TearWanted()) {
            if (k.watch && k.have && now - k.seenAt < 0.3) {
                TrickMotion();
                k.have = k.haveSeat = false;  // (found afresh every frame, where the camera keeps you: never another rider followed)
            } else if (!k.watch || now - k.seenAt > 0.3) {
                TrickForget();  // (nothing to follow: no work in the draws)
            }
        } else {
            TearMotion();
        }
        k.airLeft = -1;
        k.airFor = rolling ? 0.0 : k.airFor + dt;
        k.flight = tricks::Flight{};
        k.timing.spent = false;
        return;
    }
    if (k.have && now - k.seenAt > 0.3) {  // (your rider gone: a reset, another camera)
        TrickForget();
        k.timing = tricks::Timing{};
    }
    static const bool testAir = GetEnvironmentVariableA("MXCAM_TEST_TRICK_AIR", nullptr, 0) > 0;  // (tests: in the air by height alone)
    k.airLeft = -1;
    TestHillField();
    double clearance = 0;
    if (TrickMotion()) {
        const double u = TrickUnits();
        const bool known = TrickClearance(0, clearance);
        if (known)
            k.height = clearance / u;
        const bool flying = tricks::StepFlight(k.flight, dt, rolling, known, k.height);
        k.airFor = flying ? k.airFor + dt : 0.0;
        if (known) {
            if ((flying || testAir) && k.height > 0.25) {
                // (Down the way it's going until a wheel reaches the ground: a twentieth of a second at a time.)
                double t = 0.05, last = clearance;
                for (; t < 4.0; t += 0.05) {
                    double c = 0;
                    if (!TrickClearance(t, c) || c <= 0.0) {
                        t -= 0.05 * std::min(1.0, std::max(0.0, -c / std::max(1e-6, last - c)));
                        break;
                    }
                    last = c;
                }
                k.airLeft = t;
            }
        } else if (k.airFor > 0.1) {
            k.airLeft = 10.0;  // (no heightmap: as long as it's falling freely; back as it lands)
        }
    }
    // (Held a quarter of a second off the ground or a second on it, and nothing: why, for the log.)
    static double heldFor = 0;
    static int toldWhy = 0;
    static bool toldThis = false;
    if (!k.held || k.timing.going || k.timing.spent) {
        heldFor = 0;
        toldThis = false;
    } else if ((heldFor += dt) > (!k.flight.air ? 1.0 : 0.25) && !toldThis && toldWhy < 30) {
        toldThis = true;
        ++toldWhy;
        Log("trick: the button's held, no trick: %s (rider %s, pegs to grips %.2f, tires %s, %.2f m up, %.2f s of air left, going %.1f m/s, %.1f m/s up)",
            !k.haveSeat ? "your rider isn't found" : !k.seat.onBike ? "your rider isn't on the bike" : !k.flight.air ? "on the ground"
            : k.airLeft < 0 ? "too low" : "not enough air left", k.haveSeat ? "found" : "not found", k.seat.reach, rolling ? "rolling" : "off the ground",
            k.height, k.airLeft, speed, k.velocity[1] / TrickUnits());
    }
    const bool went = k.timing.going, sat = k.timing.amount <= 0.0;
    tricks::Step(k.timing, dt, k.held && k.haveSeat && k.seat.onBike, k.airLeft);
    // (Whipped to the left the right leg comes off, to the right the left: over to the side the bike's laid down on, to
    // hang under it. The other one stuck straight up in the air.)
    const int whipped = tricks::WhipWay(k.whip);
    if (k.nac && k.timing.going && !went && sat)
        k.nacSide = whipped ? -whipped : -k.nacSide;
    static int told = 0;
    if (k.timing.going != went && told < 300) {
        ++told;
        if (k.timing.going)
            Log("trick: %s: %.2f m up, %.2f s of air left; the nose %.0f deg to the right, %.0f coming (%s)%s", !k.nac ? "superman" : k.nacSide > 0 ? "nac-nac, the right leg over" : "nac-nac, the left leg over", k.height, k.airLeft,
                k.whip.aside, k.whip.coming, whipped > 0 ? "whipped right" : whipped < 0 ? "whipped left" : "straight",
                g_hillField.w > 0 ? "" : " (no heightmap: not known)");
        else
            Log("trick: back on the bike (%s; %.2f m up, %.2f s of air left)", k.held ? "landing" : "let go", k.height, k.airLeft);
    }
}

// Right before a rider's draw: yours, with a trick on - its bones swapped for the trick's. True: they are.
bool TrickRider(SkinnedProgram& skin)
{
    TrickState& k = g_trick;
    TearState& tear = g_tear;
    if (!(k.ready && (k.held || k.timing.amount > 0.0 || k.watch)) && !TearWanted())
        return false;
    const bool third = k.ready || tear.third;
    const int n = skin.bones;
    const double u = TrickUnits(), now = TrickNow();
    // This frame's pose, by its bones: each of this piece's in the same place in yours.
    const auto Swap = [&] {
        if (!k.posed || k.posedFrame != g_frameNumber)
            return false;
        int from[kMaxBones];
        for (int b = 0; b < n; ++b) {
            from[b] = -1;
            for (int i = 0; i < k.bones && from[b] < 0; ++i) {
                const int at = (b + i) % k.bones;  // (the same order, nearly always)
                float off = 0;
                for (int c = 0; c < 3; ++c)
                    off += std::fabs(skin.centre[b * 3 + c] - k.centre[at * 3 + c]) + std::fabs(skin.position[b * 3 + c] - k.position[at * 3 + c]);
                if (off < 2e-3 * u)
                    from[b] = at;
            }
            if (from[b] < 0) {
                static int told = 0;
                if (b > 0 && told < 5) {  // (some of its bones are yours, not all: left as the game has it)
                    ++told;
                    Log("trick: a piece of %d bones shares only some with your rider's: not posed", n);
                }
                return false;
            }
        }
        if (!k.moved)
            return false;  // (yours, sat: as the game has it)
        std::copy(skin.position, skin.position + skin.positions * 3, skin.hiddenPosition);
        std::copy(skin.rotation, skin.rotation + skin.rotations * 9, skin.hiddenRotation);
        for (int b = 0; b < n; ++b) {
            std::copy(k.newPosition + from[b] * 3, k.newPosition + from[b] * 3 + 3, skin.hiddenPosition + b * 3);
            std::copy(k.newRotation + from[b] * 9, k.newRotation + from[b] * 9 + 9, skin.hiddenRotation + b * 9);
        }
        g_trickDraw = 1;
        // (First person: your torso and head hidden as ever, Config::hideOwnBody.)
        bool hidden[kMaxBones] = {};
        double rest[3] = {}, size = 0;
        const Config& cfg = GetConfig();
        if (!third && cfg.enabled && cfg.hideOwnBody && OwnTorso(skin, n, hidden, rest, &size)) {
            std::copy(skin.hiddenPosition, skin.hiddenPosition + n * 3, g_trickCast.position);
            std::copy(skin.hiddenRotation, skin.hiddenRotation + n * 9, g_trickCast.rotation);
            double eye[3];
            EyeOf(skin.usedView, eye);
            for (int b = 0; b < n; ++b) {
                if (!hidden[b])
                    continue;
                for (int i = 0; i < 3; ++i)
                    skin.hiddenPosition[b * 3 + i] = static_cast<GLfloat>(eye[i]);
                for (int i = 0; i < 9; ++i)
                    skin.hiddenRotation[b * 9 + i] *= kHiddenBoneScale;
            }
            g_trickDraw = 3;
        }
        UploadSkinnedVectors(skin.positionLoc, skin.positions, skin.hiddenPosition, skin.positionArb);
        UploadSkinnedRotations(skin.rotationLoc, skin.rotations, skin.transposed, skin.hiddenRotation, skin.rotationArb);
        skin.positionEdited = skin.rotationEdited = true;
        DumpCall("^ TRICK  your rider, %.0f%% of the way into the trick, %.2f s into a tear-off", k.timing.amount * 100.0, tear.tear.time);
        return true;
    };
    if (Swap())
        return true;
    if (k.posed && k.posedFrame == g_frameNumber)
        return false;  // (yours is known this frame: this is another rider)

    const tricks::Bones bones{ n, skin.centre, skin.position, skin.rotation, skin.transposed };
    tricks::Skeleton s;
    double view[16];
    if (!tricks::Find(bones, s) || !postfx::FrameRawView(view))
        return false;
    // (Riders' bones are in the world, their modelview the bare view: anything else isn't one to pose.)
    double apart = 0;
    for (int i = 0; i < 16; ++i)
        apart = std::max(apart, std::fabs(view[i] - skin.rawView[i]) / (i >= 12 ? 1.0 + std::fabs(view[i]) : 1.0));
    if (apart > 1e-3) {
        static bool told = false;
        if (!told) {
            told = true;
            Log("trick: a rider drawn with a modelview that isn't the camera's (%.4f off): left as it is", apart);
        }
        return false;
    }
    // Yours: the one followed (a trick mustn't drop for a frame), or the one the chase camera keeps in its spot.
    const float* tp = skin.position + s.torso * 3;
    bool mine = false;
    if (!third) {  // (first person: the one with the game's eye in its head)
        bool hidden[kMaxBones] = {};
        double rest[3] = {}, size = 0;
        mine = OwnTorso(skin, n, hidden, rest, &size);
    } else if (k.replay) {
        mine = postfx::IsWatchedRider(skin.centre, skin.position, n);
    } else if (k.have) {
        const double since = std::min(0.3, std::max(0.0, now - k.seenAt));
        double off2 = 0;
        for (int i = 0; i < 3; ++i) {
            const double e = tp[i] - (k.torso[i] + k.velocity[i] * since);
            off2 += e * e;
        }
        mine = std::sqrt(off2) < (0.35 + 4.0 * since) * u;
    } else {
        double look[3];
        if (postfx::OwnRiderForLook(look)) {
            const float* m = skin.rawView;
            double d2 = 0;
            for (int r = 0; r < 3; ++r) {
                const double e = double(m[r]) * tp[0] + double(m[4 + r]) * tp[1] + double(m[8 + r]) * tp[2] + m[12 + r] - look[r];
                d2 += e * e;
            }
            static LookPick pick;
            mine = NearestToLook(pick, std::sqrt(d2) / u);
        }
    }
    if (!mine)
        return false;
    tricks::Seat seat;
    if (!tricks::FindSeat(bones, s, seat))
        return false;
    // (Its velocity is postfx's, read at the frame's end - zero until then: one frame, before a trick starts.)
    k.have = k.haveSeat = true;
    k.frame = g_frameNumber;
    k.seenAt = now;
    k.seenWall = camera::ContentTime();
    for (int i = 0; i < 3; ++i)
        k.torso[i] = tp[i];
    if (tear.torsoAt >= 0 && now - tear.torsoAt > 1e-4) {  // (its speed, for the film)
        const double since = now - tear.torsoAt;
        double v[3], most = 0;
        for (int i = 0; i < 3; ++i) {
            v[i] = (tp[i] - tear.torso[i]) / since;
            most = std::max(most, std::fabs(v[i]));
        }
        const bool known = since < 0.1 && most < 80.0 * u;
        for (int i = 0; i < 3; ++i)
            tear.velocity[i] = known ? tear.velocity[i] + (v[i] - tear.velocity[i]) * 0.3 : 0.0;
    }
    if (now - tear.torsoAt > 1e-4 || tear.torsoAt < 0) {
        std::copy(k.torso, k.torso + 3, tear.torso);
        tear.torsoAt = now;
    }
    k.seat = seat;
    k.bones = n;
    k.skeleton = s;
    k.transposed = skin.transposed;
    std::copy(skin.centre, skin.centre + n * 3, k.centre);
    std::copy(skin.position, skin.position + n * 3, k.position);
    if (!(k.nac ? tricks::NacNac(bones, s, seat, k.timing.amount, k.timing.home, k.timing.seconds, k.nacSide, k.newPosition, k.newRotation, k.head)
                : tricks::Superman(bones, s, seat, k.timing.amount, k.timing.home, k.timing.seconds, k.newPosition, k.newRotation, k.head)))
        return false;
    k.moved = k.timing.amount > 0.0;
    if (tear.tear.time >= 0) {
        // The goggles: your helmet as last drawn - in first person, the eye the picture's drawn from.
        tricks::HeadPose head;
        if (!third) {
            double eye[3];
            EyeOf(skin.usedView, eye);
            for (int r = 0; r < 3; ++r) {
                head.at[r] = eye[r];
                for (int c = 0; c < 3; ++c)
                    head.r[r * 3 + c] = skin.usedView[r * 4 + c];
            }
        } else if (tear.haveHelmet && g_frameNumber - tear.helmetFrame < 30) {
            for (int i = 0; i < 3; ++i)
                head.at[i] = k.torso[i] + tear.helmetFrom[i];
            std::copy(tear.helmetTurn, tear.helmetTurn + 9, head.r);
        } else {
            tricks::GuessHead(bones, s, seat, head);
        }
        double hand[3] = {};
        if (tear.glove >= 0)  // (where its fingertips meet: a tear-off's first moments go without)
            fingers::Pinch(tear.glove, tear.tear.pinch);
        if (tricks::TearOff(bones, s, seat, head, !third, tear.tear, k.newPosition, k.newRotation, k.head, hand)) {
            k.moved = true;
            // The film: in the hand from the pull till it's let go.
            if (tear.tear.time >= tricks::kTearPull && tear.tear.time < tricks::kTearLetGo && tear.tear.share > 0.5) {
                if (tear.inHand < 0) {
                    static unsigned count = 0;
                    tear.inHand = static_cast<int>(count++ % TearState::kFilms);
                    tricks::StartFilm(tear.films[tear.inHand], third ? tricks::Moved(head, k.head) : head, !third, u / 3.2808, hand, tear.velocity, std::fmod(0.37 + 0.618 * count, 1.0));
                    tear.filmAt = now;
                }
                tricks::StepFilm(tear.films[tear.inHand], now - tear.filmAt, hand, u, -1e9);
                tear.filmAt = now;
                ShowFilms();
            }
        }
        static bool toldTear = false;
        if (!toldTear && tear.tear.time > 0.3) {
            toldTear = true;
            Log("tear-off: your rider posed (program %u, %d bones, %s)", g_program, n,
                !third ? "by the eye" : tear.haveHelmet ? "by your helmet" : "your helmet not seen: by the torso");
        }
    }
    k.posed = true;
    k.posedFrame = g_frameNumber;
    k.posedAt = now;
    static bool told = false;
    if (!told && k.timing.amount > 0.5) {
        told = true;
        Log("trick: your rider posed (program %u, %d bones; pegs to grips %.2f upper arms' lengths, the bike's nose %.0f deg up)", g_program, n,
            seat.reach, std::asin(std::min(1.0, std::max(-1.0, seat.forward[1]))) * 57.29578);
    }
    return Swap();
}

// Right before a rigid draw of the riders' program: your helmet (and what's on it), in a trick - moved with the
// head. (Usually drawn right after the rider; before it, where the last frame's pose has got to since.)
void TrickHelmet(const SkinnedProgram& skin, const DrawCall& draw)
{
    const TrickState& k = g_trick;
    const bool tearing = TearWanted() && g_tear.third;
    if (!k.posed || !((k.ready && k.timing.amount > 0.0) || tearing) || g_frameNumber - k.posedFrame > 2 || !StaticDraw(draw))
        return;
    const auto mv = g_programModelview.find(g_program);
    if (mv == g_programModelview.end() || mv->second.frame != g_frameNumber || mv->second.kind != ModelviewKind::Scene ||
        mv->second.transposed || mv->second.location < 0 || mv->second.location != skin.modelviewLoc)
        return;
    const float* raw = mv->second.raw;
    double view[16], inverse[16], rawD[16], rawInverse[16], model[16];
    if (!postfx::FrameRawView(view) || !WatchInverse(view, inverse))
        return;
    for (int i = 0; i < 16; ++i)
        rawD[i] = raw[i];
    if (!WatchInverse(rawD, rawInverse))
        return;
    WatchMul(inverse, rawD, model);  // (the part -> the world)
    const double since = k.posedFrame == g_frameNumber ? 0.0 : std::min(0.1, std::max(0.0, TrickNow() - k.posedAt));
    const double u = TrickUnits();
    // (Nowhere near your head: most draws, told by where they're placed alone.)
    double head[3], rough = 0;
    for (int i = 0; i < 3; ++i) {
        head[i] = k.head.middle[i] + k.velocity[i] * since;
        rough += (model[12 + i] - head[i]) * (model[12 + i] - head[i]);
    }
    if (rough > (1.5 * u) * (1.5 * u))
        return;
    const DrawBounds* b = CachedBounds(draw);
    if (!b || !b->valid)
        return;
    double middle[3], size = 0, off2 = 0;
    for (int c = 0; c < 3; ++c) {
        middle[c] = 0.5 * (static_cast<double>(b->lo[c]) + b->hi[c]);
        const double scale = std::sqrt(model[c * 4] * model[c * 4] + model[c * 4 + 1] * model[c * 4 + 1] + model[c * 4 + 2] * model[c * 4 + 2]);
        size = std::max(size, (static_cast<double>(b->hi[c]) - b->lo[c]) * scale / u);
    }
    for (int r = 0; r < 3; ++r) {
        const double e = model[r] * middle[0] + model[4 + r] * middle[1] + model[8 + r] * middle[2] + model[12 + r] - head[r];
        off2 += e * e;
    }
    static int told = 0;
    const double off = std::sqrt(off2) / u;
    if (size > 0.7 || off > 0.35) {
        if (size <= 0.7 && off < 0.6 && told < 10) {
            ++told;
            Log("trick: a part (%d indices, %.2f m) %.2f m from your head: not taken for your helmet", draw.count, size, off);
        }
        return;
    }
    if (tearing) {  // (where it is, for the hand to go to the goggles: the next frame's pose)
        TearState& t = g_tear;
        double from[3], apart2 = 0;
        for (int i = 0; i < 3; ++i) {
            from[i] = model[12 + i] - (k.torso[i] + k.velocity[i] * since);
            apart2 += (from[i] - t.helmetFrom[i]) * (from[i] - t.helmetFrom[i]);
        }
        // (Crouched over the bars, they and the number plate are as near your head as that: the hand went to them, the
        // last one drawn. The nearest of a frame it is - and what isn't placed as that is, isn't on your head.)
        const bool known = t.haveHelmet && g_frameNumber - t.helmetFrame < 30, same = known && apart2 < (0.12 * u) * (0.12 * u);
        if (known && !same && off >= t.helmetOff - 0.03)
            return;
        if (!same || t.helmetFrame != g_frameNumber || off < t.helmetOff)
            t.helmetOff = off;
        t.haveHelmet = true;
        t.helmetFrame = g_frameNumber;
        for (int c = 0; c < 3; ++c) {
            const double scale = std::sqrt(model[c * 4] * model[c * 4] + model[c * 4 + 1] * model[c * 4 + 1] + model[c * 4 + 2] * model[c * 4 + 2]);
            for (int r = 0; r < 3; ++r)
                t.helmetTurn[r * 3 + c] = model[c * 4 + r] / std::max(scale, 1e-9);
        }
        std::copy(from, from + 3, t.helmetFrom);
    }
    if (!k.moved)
        return;
    // x -> R (x - from) + to, in the world; then into the part's modelview, the game's and ours.
    double move[16] = {}, moved[16], movedRaw[16], correction[16], uploadedD[16], movedUploaded[16];
    for (int r = 0; r < 3; ++r) {
        double at = k.head.to[r] + k.velocity[r] * since;
        for (int c = 0; c < 3; ++c) {
            move[c * 4 + r] = k.head.r[r * 3 + c];
            at -= k.head.r[r * 3 + c] * (k.head.from[c] + k.velocity[c] * since);
        }
        move[12 + r] = at;
    }
    move[15] = 1;
    WatchMul(move, model, moved);
    WatchMul(view, moved, movedRaw);
    for (int i = 0; i < 16; ++i)
        uploadedD[i] = mv->second.uploaded[i];
    WatchMul(uploadedD, rawInverse, correction);
    WatchMul(correction, movedRaw, movedUploaded);
    for (int i = 0; i < 16; ++i) {
        g_trickHelmet.raw[i] = static_cast<GLfloat>(movedRaw[i]);
        g_trickHelmet.uploaded[i] = static_cast<GLfloat>(movedUploaded[i]);
    }
    const PFN_UniformMatrix4fv upload = real_glUniformMatrix4fv ? real_glUniformMatrix4fv : real_glUniformMatrix4fvARB;
    if (!upload)
        return;
    upload(mv->second.location, 1, GL_FALSE, g_trickHelmet.uploaded);
    g_trickDraw = 2;
    DumpCall("^ TRICK  your helmet, moved with the trick");
    static bool toldMoved = false;
    if (!toldMoved) {
        toldMoved = true;
        Log("trick: your helmet goes with it (%d indices, %.2f m across, %.2f m from your head's middle)", draw.count, size, off);
    }
}

// Your rider's or helmet's draw in a trick, for the shadow map: what's drawn and what the game sent change
// places, and change back (TrickCast).
void TrickCastSwap(ProgramModelview& modelview)
{
    if (g_trickDraw == 1) {
        if (SkinnedProgram* skin = FindSkinned(g_program)) {
            std::swap_ranges(skin->position, skin->position + kMaxBones * 3, skin->hiddenPosition);
            std::swap_ranges(skin->rotation, skin->rotation + kMaxBones * 9, skin->hiddenRotation);
            skin->positionEdited = skin->rotationEdited = !skin->positionEdited;  // (held: these are the program's)
        }
    } else if (g_trickDraw == 3) {  // (the torso hidden: the shadow casts skin->position, the program holds the hidden ones)
        if (SkinnedProgram* skin = FindSkinned(g_program)) {
            std::swap_ranges(skin->position, skin->position + kMaxBones * 3, g_trickCast.position);
            std::swap_ranges(skin->rotation, skin->rotation + kMaxBones * 9, g_trickCast.rotation);
        }
    } else if (g_trickDraw == 2) {
        std::swap_ranges(modelview.raw, modelview.raw + 16, g_trickHelmet.raw);
        std::swap_ranges(modelview.uploaded, modelview.uploaded + 16, g_trickHelmet.uploaded);
    }
}

// The draw's made: the helmet's modelview back as it was. (The rider's bones go back before the next draw that
// isn't your rider's: PrepareSkinnedDraw.)
void TrickDrawDone()
{
    if (g_trickDraw == 2) {
        const auto mv = g_programModelview.find(g_program);
        const PFN_UniformMatrix4fv upload = real_glUniformMatrix4fv ? real_glUniformMatrix4fv : real_glUniformMatrix4fvARB;
        if (mv != g_programModelview.end() && mv->second.location >= 0 && upload)
            upload(mv->second.location, 1, GL_FALSE, mv->second.uploaded);
    }
    g_trickDraw = 0;
}

// ---- The tear-off's fingers (kFingerVertexApply, fingers.h) ----------------------------------------
// For the draws of your rider's pieces while a tear-off is on, each alone (off again in DrawDone: the shadow map's, drawn
// later, have the hand shut). Which of a piece's points are whose: worked out once, from its vertex buffer, into a
// texture the shader looks its point up in.
struct FingerProgram {
    bool  looked = false;
    GLint on = -1, joints = -1, axes = -1, turns = -1, table = -1;
    bool  unitSet = false;
};
std::unordered_map<GLuint, FingerProgram> g_fingerPrograms;
struct FingerPiece {
    unsigned     epoch = 0;   // its vertex array's (g_vaoEpoch): deleted and given out again, it's another piece
    int          shape = -1;
    GLuint       table = 0;
    fingers::Rig rig;
};
std::unordered_map<unsigned long long, FingerPiece> g_fingerPieces;  // by vertex array and draw
constexpr int kFingerUnit = 8;  // (the game's model shader has 0-2, the untucked jersey 7)

// The draw's piece, its left glove's fingers found (null: none on it, or its points can't be read now).
const FingerPiece* FingersOf(const DrawCall& draw, const float elbow[3], double scale)
{
    const unsigned long long key = static_cast<unsigned long long>(g_vao) << 32 ^ static_cast<unsigned>(draw.count) ^
                                   static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(draw.indices)) << 8;
    const unsigned epoch = g_vaoEpoch[g_vao];
    FingerPiece& piece = g_fingerPieces[key];
    if (piece.epoch == epoch + 1)
        return piece.shape >= 0 ? &piece : nullptr;
    const DrawBounds* b = CachedBounds(draw);
    if (!b || !b->valid)
        return nullptr;  // (not measurable now: asked again next time)
    piece.epoch = epoch + 1;
    piece.shape = -1;
    if (b->lo[0] > elbow[0] - 1.0 * scale)  // (nothing of it out where the hand is)
        return nullptr;
    static const auto attribLocation = reinterpret_cast<PFN_GetAttribLocation>(GetRealGLFunction("glGetAttribLocation"));
    const GLint location = attribLocation ? attribLocation(g_program, "vattr_position") : -1;
    const auto at = location >= 0 ? g_vaoAttribs.find(static_cast<unsigned long long>(g_vao) << 4 | static_cast<unsigned>(location)) : g_vaoAttribs.end();
    if (at == g_vaoAttribs.end() || at->second.type != GL_FLOAT || at->second.size < 3)
        return nullptr;
    // (All the buffer's points by their number, as the shader has them: not just this draw's.)
    const AttribPointer& a = at->second;
    const std::vector<unsigned char>* data = BufferContents(a.buffer);
    const size_t stride = a.stride > 0 ? static_cast<size_t>(a.stride) : static_cast<size_t>(a.size) * 4;
    if (!data || data->size() < a.offset + 12)
        return nullptr;
    const size_t count = std::min<size_t>((data->size() - a.offset - 12) / stride + 1, 256 * 4096);
    std::vector<float> points(count * 3), table;
    for (size_t i = 0; i < count; ++i)
        memcpy(&points[i * 3], data->data() + a.offset + i * stride, 12);
    const int shape = fingers::Match(points, elbow, scale, table);
    static int told = 0;
    if (told < 6) {
        ++told;
        Log("tear-off: your rider's piece of %d: %s (pose %d)", draw.count, shape >= 0 ? "its left glove's fingers found" : "no left glove known on it", shape);
    }
    if (shape < 0)
        return nullptr;
    using PFN_GenTextures = void(APIENTRY*)(GLsizei, GLuint*);
    using PFN_TexImage2D = void(APIENTRY*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
    using PFN_TexParameteri = void(APIENTRY*)(GLenum, GLenum, GLint);
    static const auto gen = reinterpret_cast<PFN_GenTextures>(GetRealGLFunction("glGenTextures"));
    static const auto image = reinterpret_cast<PFN_TexImage2D>(GetRealGLFunction("glTexImage2D"));
    static const auto param = reinterpret_cast<PFN_TexParameteri>(GetRealGLFunction("glTexParameteri"));
    if (!gen || !image || !param)
        return nullptr;
    const GLsizei rows = static_cast<GLsizei>((count + 255) / 256);
    table.resize(static_cast<size_t>(rows) * 256 * 4, -1.0f);
    if (!piece.table)
        gen(1, &piece.table);
    ActiveTextureReal(kFingerUnit);
    BindTextureReal(piece.table);
    param(GL_TEXTURE_2D, 0x2801 /* MIN_FILTER */, 0x2600 /* NEAREST */);
    param(GL_TEXTURE_2D, 0x2800 /* MAG_FILTER */, 0x2600);
    image(GL_TEXTURE_2D, 0, 0x8814 /* RGBA32F */, 256, rows, 0, 0x1908 /* RGBA */, 0x1406 /* FLOAT */, table.data());
    BindTextureReal(g_boundTextures[kFingerUnit]);
    ActiveTextureReal(g_activeUnit);
    piece.shape = shape;
    piece.rig = fingers::RigOf(shape, elbow, scale);
    return &piece;
}

void SetFingers(const SkinnedProgram& skin, const DrawCall& draw)
{
    TearState& tear = g_tear;
    const TrickState& k = g_trick;
    if (!g_trickDraw || tear.tear.time < 0 || k.skeleton.elbow[0] < 0 || k.skeleton.shoulder[0] < 0 || !real_glUniform3fv || !real_glUniform1f ||
        !real_glUniform1i || !real_glGetUniformLocation)
        return;
    FingerProgram& p = g_fingerPrograms[g_program];
    if (!p.looked) {
        p.looked = true;
        p.on = real_glGetUniformLocation(g_program, "u_mx_fgn");
        if (p.on >= 0) {
            p.joints = real_glGetUniformLocation(g_program, "u_mx_fgj");
            p.axes = real_glGetUniformLocation(g_program, "u_mx_fga");
            p.turns = real_glGetUniformLocation(g_program, "u_mx_fgr");
            p.table = real_glGetUniformLocation(g_program, "u_mx_fgt");
        }
    }
    if (p.on < 0 || p.joints < 0 || p.axes < 0 || p.turns < 0 || p.table < 0)
        return;
    // The left forearm's bone in this piece.
    const float* elbow = k.centre + k.skeleton.elbow[0] * 3;
    const float* shoulder = k.centre + k.skeleton.shoulder[0] * 3;
    double arm = 0, apart = 0;
    for (int c = 0; c < 3; ++c)
        arm += (elbow[c] - shoulder[c]) * (elbow[c] - shoulder[c]);
    arm = std::sqrt(arm);
    int bone = -1;
    for (int b = 0; b < skin.bones && bone < 0; ++b) {
        apart = 0;
        for (int c = 0; c < 3; ++c)
            apart += std::fabs(skin.centre[b * 3 + c] - elbow[c]);
        if (apart < 2e-3 * arm)
            bone = b;
    }
    const FingerPiece* piece = bone >= 0 && arm > 1e-4 ? FingersOf(draw, elbow, arm / 0.9) : nullptr;  // (0.9 ft: hand_shape.h's)
    if (!piece)
        return;
    tear.glove = piece->shape;
    const fingers::Angles a = fingers::Tear(piece->shape, tear.tear.time, tricks::kTearBack, tear.tear.share);
    GLfloat turns[fingers::kFingers * 3];
    for (int f = 0; f < fingers::kFingers; ++f)
        for (int j = 0; j < 3; ++j)
            turns[f * 3 + j] = a.degrees[f][j] * 0.01745329f;
    if (!p.unitSet) {
        real_glUniform1i(p.table, kFingerUnit);
        p.unitSet = true;
    }
    real_glUniform3fv(p.joints, fingers::kFingers * 3, &piece->rig.joint[0][0]);
    real_glUniform3fv(p.axes, fingers::kFingers, &piece->rig.axis[0][0]);
    real_glUniform3fv(p.turns, fingers::kFingers, turns);
    real_glUniform1f(p.on, static_cast<GLfloat>(bone + 1));
    ActiveTextureReal(kFingerUnit);
    BindTextureReal(piece->table);
    ActiveTextureReal(g_activeUnit);
    g_fingersOn = true;
}

void FingersDone()
{
    g_fingersOn = false;
    const auto p = g_fingerPrograms.find(g_program);
    if (p != g_fingerPrograms.end() && p->second.on >= 0)
        real_glUniform1f(p->second.on, 0.0f);
    ActiveTextureReal(kFingerUnit);
    BindTextureReal(g_boundTextures[kFingerUnit]);
    ActiveTextureReal(g_activeUnit);
}

// ---- Jersey flow: your rider's jersey in the wind of your speed (kFlowVertexApply) ----------------
// Set before each skinned draw (PrepareSkinnedDraw): on for your own rider (OwnRiderDraw: the eye in its
// head, or the one followed on your bike), off for every other draw of the program. Your speed: your
// rider's torso in the world, frame to frame, by the clock (smoothed; a jump - a respawn, the camera's
// wrap - skipped). The wind: against it, turned into the rider's own model as posed (the modelview the
// game sent, and the frame's view). The cloth's time runs faster the faster you go, so a ripple speeds
// up smoothly (a time times a changing rate would jump).
struct FlowProgram {
    bool  looked = false;
    GLint params = -1, body = -1, wind = -1, arm = -1, hidden = -1, fit = -1, untuck = -1, untuckRect = -1, thighBones = -1, thighReach = -1, attach = -1;
    bool  attachUnitSet = false;
    bool  on = false;
    bool  untuckOn = false;  // u_mx_flu as it holds: out (the jersey's piece last drawn) or not
};
std::unordered_map<GLuint, FlowProgram> g_flowPrograms;
// The untucked jersey (Config::jerseyUntuck): which of your rider's pieces is the jersey - by its shape at rest
// (vattr_position, measured once a piece: CachedBounds) against the skeleton's - and how far out it's worked.
struct UntuckPiece {
    bool   jersey = false;
    float  hem = 0.0f;
    float  uv[4] = {};
    float  thigh = 0.0f;
    GLuint attach = 0;  // a texture: the band's points' bones and weights, as the pants nearest under them (0: none)
};
constexpr int kUntuckAttachUnit = 7;  // the texture unit it's on for the jersey's draw (the game's model shader: 0-2)
std::unordered_map<unsigned long long, UntuckPiece> g_untuckPieces;  // by vertex array and count
struct UntuckState {
    double amount = 0.0;            // 0 tucked .. 1 all out (WORKS LOOSE: grows with leaning)
    double pitchAverage = 0.0;      // your torso's lean forward (+) / back, over the last few seconds (degrees)
    bool   havePitch = false;
    int    resets = -1;             // gamelog::ResetCount when it was last tucked in
    int    logged = 0;              // quarters reported
};
UntuckState g_untuck;
struct FlowState {
    unsigned frame = 0;
    bool     havePos = false;
    double   pos[3] = {};                                 // your rider's torso in the world, when last measured
    std::chrono::steady_clock::time_point at;
    double   velocity[3] = {};                            // world units a second (smoothed)
    double   wind[3] = { 0.0, 0.0, -1.0 };                // the way the air goes past (world; unit)
    double   speedFactor = 0.0;                           // 0 still .. 1.3 fast (smoothed)
    double   clothTime = 0.0;
    bool     inEyes = false;                              // the one followed has the game's eye in its head
};
FlowState g_flow;
constexpr double kJerseyFlowNowMost = 0.6;  // the slider value where 100% (twice the first version's 100%) now sits

// Whether the draw about to be made carries your rider's jersey, its hem at rest and where it is on the
// gear's texture. The jersey and the pants are one mesh (the user's F10: the body is one piece from the knees
// to the collar, out to the wrists), but not joined: the jersey is a part of its own, its bottom tucked inside
// the pants' top, on a part of the texture of its own (a rider body model: the jersey u 0-0.5 v 0.37-0.74, the
// pants v 0-0.26, no triangle across). So: the piece's own points and triangles read back once (its buffers),
// split into the parts its triangles join, and the jersey's the part reaching from the waist (not the knees)
// to the shoulders and out past the elbows - its lowest point the hem, its texture's box what the shader moves.
bool JerseyPiece(const DrawCall& draw, const GLfloat leg[4], const GLfloat arm[4], const SkinnedProgram& skin, const int hips[2],
                 const int knees[2], double metre, float* hem, float uv[4], float* thigh, GLuint* attach)
{
    const unsigned long long key = static_cast<unsigned long long>(g_vao) << 32 ^ static_cast<unsigned>(draw.count) ^
                                   static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(draw.indices)) << 8;
    auto found = g_untuckPieces.find(key);
    if (found == g_untuckPieces.end()) {
        UntuckPiece piece;
        const float hipY = leg[2], kneeY = leg[1], shoulderY = arm[2], elbowX = arm[1];
        const float torsoLen = shoulderY - hipY;
        const auto Jersey = [&](float lo[3], float hi[3]) {
            return torsoLen > 0.0f && hi[1] >= shoulderY - 0.1f * torsoLen && lo[1] > kneeY && lo[1] <= hipY + 0.25f * torsoLen &&
                   hi[0] >= 0.8f * elbowX && lo[0] <= -0.8f * elbowX;
        };
        const DrawBounds* b = CachedBounds(draw);
        if (!b || !b->valid)
            return false;  // (not measurable now: asked again next time)
        // (The whole piece reaching the shoulders and past the waist, out past the elbows: the body, or a jersey of
        // its own. Else not looked into: the boots, the gloves, the neck brace.)
        const bool body = torsoLen > 0.0f && b->hi[1] >= shoulderY - 0.1f * torsoLen && b->lo[1] <= hipY + 0.25f * torsoLen &&
                          b->hi[0] >= 0.8f * elbowX && b->lo[0] <= -0.8f * elbowX;
        static PFN_GetAttribLocation attribLocation = nullptr;
        if (!attribLocation)
            attribLocation = reinterpret_cast<PFN_GetAttribLocation>(GetRealGLFunction("glGetAttribLocation"));
        const GLint posLoc = attribLocation ? attribLocation(g_program, "vattr_position") : -1;
        const GLint uvLoc = attribLocation ? attribLocation(g_program, "vattr_texcoord") : -1;
        const auto posAt = posLoc >= 0 ? g_vaoAttribs.find(static_cast<unsigned long long>(g_vao) << 4 | static_cast<unsigned>(posLoc)) : g_vaoAttribs.end();
        const auto uvAt = uvLoc >= 0 ? g_vaoAttribs.find(static_cast<unsigned long long>(g_vao) << 4 | static_cast<unsigned>(uvLoc)) : g_vaoAttribs.end();
        const char* why = nullptr;
        int parts = 0, chosenCount = 0, mixed = 0, layers = 0;
        if (!body)
            why = "not the body";
        else if (draw.mode != GL_TRIANGLES)
            why = "not triangles";
        else if (posAt == g_vaoAttribs.end() || uvAt == g_vaoAttribs.end() || posAt->second.type != GL_FLOAT || uvAt->second.type != GL_FLOAT ||
                 posAt->second.size < 3 || uvAt->second.size < 2)
            why = "its points' layout not known";
        if (!why) {
            const AttribPointer& pa = posAt->second;
            const AttribPointer& ta = uvAt->second;
            const std::vector<unsigned char>* pv = BufferContents(pa.buffer);
            const std::vector<unsigned char>* tv = BufferContents(ta.buffer);
            std::vector<unsigned> order;  // the draw's points, three a triangle
            order.reserve(static_cast<size_t>(draw.count));
            if (draw.kind == DrawCall::Arrays) {
                for (int i = 0; i < draw.count; ++i)
                    order.push_back(static_cast<unsigned>(draw.first + i));
            } else {
                const auto element = g_elementBuffers.find(g_vao);
                const std::vector<unsigned char>* iv = element != g_elementBuffers.end() && element->second ? BufferContents(element->second) : nullptr;
                const size_t width = draw.type == GL_UNSIGNED_BYTE ? 1 : draw.type == GL_UNSIGNED_SHORT ? 2 : draw.type == GL_UNSIGNED_INT ? 4 : 0;
                const size_t start = reinterpret_cast<uintptr_t>(draw.indices);
                for (int i = 0; iv && width && i < draw.count; ++i) {
                    const size_t at = start + static_cast<size_t>(i) * width;
                    if (at + width > iv->size())
                        break;
                    unsigned index = 0;
                    if (width == 1)
                        index = (*iv)[at];
                    else if (width == 2)
                        index = static_cast<unsigned>((*iv)[at]) | static_cast<unsigned>((*iv)[at + 1]) << 8;
                    else
                        memcpy(&index, iv->data() + at, 4);
                    order.push_back(index);
                }
            }
            const size_t pStride = pa.stride > 0 ? static_cast<size_t>(pa.stride) : static_cast<size_t>(pa.size) * 4;
            const size_t tStride = ta.stride > 0 ? static_cast<size_t>(ta.stride) : static_cast<size_t>(ta.size) * 4;
            unsigned most = 0;
            for (unsigned i : order)
                most = std::max(most, i);
            if (!pv || !tv || order.size() < 3 || order.size() != static_cast<size_t>(draw.count) || most > 1000000 ||
                pa.offset + most * pStride + 12 > pv->size() || ta.offset + most * tStride + 8 > tv->size()) {
                why = "its points couldn't be read";
            } else {
                // The parts the triangles join (union-find), and each part's box: place and texture.
                std::vector<int> parent(most + 1, -1);
                const auto Find = [&](int a) {
                    while (parent[a] != a) {
                        parent[a] = parent[parent[a]];
                        a = parent[a];
                    }
                    return a;
                };
                for (unsigned i : order)
                    if (parent[i] < 0)
                        parent[i] = static_cast<int>(i);
                for (size_t t = 0; t + 2 < order.size(); t += 3) {
                    const int a = Find(static_cast<int>(order[t]));
                    const int c = Find(static_cast<int>(order[t + 1])), d = Find(static_cast<int>(order[t + 2]));
                    parent[c] = a;
                    parent[d] = a;
                }
                struct Part { float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f }, uvLo[2] = { 1e9f, 1e9f }, uvHi[2] = { -1e9f, -1e9f }; int count = 0; };
                std::unordered_map<int, Part> boxes;
                const auto Read = [&](unsigned i, float p[3], float t[2]) {
                    memcpy(p, pv->data() + pa.offset + i * pStride, 12);
                    memcpy(t, tv->data() + ta.offset + i * tStride, 8);
                };
                for (unsigned i = 0; i <= most; ++i) {
                    if (parent[i] < 0)
                        continue;
                    float p[3], t[2];
                    Read(i, p, t);
                    Part& part = boxes[Find(static_cast<int>(i))];
                    for (int k = 0; k < 3; ++k) {
                        part.lo[k] = std::min(part.lo[k], p[k]);
                        part.hi[k] = std::max(part.hi[k], p[k]);
                    }
                    for (int k = 0; k < 2; ++k) {
                        part.uvLo[k] = std::min(part.uvLo[k], t[k]);
                        part.uvHi[k] = std::max(part.uvHi[k], t[k]);
                    }
                    ++part.count;
                }
                parts = static_cast<int>(boxes.size());
                int chosen = -1;
                for (auto& kv : boxes)
                    if (Jersey(kv.second.lo, kv.second.hi) && (chosen < 0 || kv.second.count > boxes[chosen].count))
                        chosen = kv.first;
                if (chosen < 0) {
                    why = "no part of it from the waist to the shoulders";
                } else {
                    const Part& j = boxes[chosen];
                    chosenCount = j.count;
                    piece.jersey = true;
                    // (Its layers: a gear can wear a shirt over the jersey - "2026 Flannel": the plain jersey and a copy a
                    // little bigger over it, on the same part of the texture. The one under, untouched by the shader, came
                    // through the one over - the user: "the flannel skins look a little weird at the bottom"; let down alike,
                    // it still did at the back (their bottoms aren't the same shape). So: the outside one - the lowest - let
                    // out, the ones under it left as the game has them (marked in the table), tucked in under it.)
                    std::unordered_set<int> jersey{ chosen };
                    const auto Overlap = [](float aLo, float aHi, float bLo, float bHi) {
                        const float shared = std::min(aHi, bHi) - std::max(aLo, bLo);
                        return shared / std::max(1e-6f, std::min(aHi - aLo, bHi - bLo));
                    };
                    for (auto& kv : boxes) {
                        Part& o = kv.second;
                        if (kv.first != chosen && Jersey(o.lo, o.hi) && o.count * 2 >= j.count &&
                            Overlap(o.uvLo[0], o.uvHi[0], j.uvLo[0], j.uvHi[0]) > 0.8f && Overlap(o.uvLo[1], o.uvHi[1], j.uvLo[1], j.uvHi[1]) > 0.8f &&
                            Overlap(o.lo[1], o.hi[1], j.lo[1], j.hi[1]) > 0.8f)
                            jersey.insert(kv.first);
                    }
                    layers = static_cast<int>(jersey.size());
                    const auto IsJersey = [&](unsigned i) { return jersey.count(Find(static_cast<int>(i))) != 0; };
                    int outside = chosen;
                    for (int k : jersey)
                        if (boxes[k].lo[1] < boxes[outside].lo[1])
                            outside = k;
                    piece.hem = boxes[outside].lo[1];
                    const float pad = 0.002f;
                    piece.uv[0] = j.uvLo[0] - pad;
                    piece.uv[1] = j.uvLo[1] - pad;
                    piece.uv[2] = j.uvHi[0] + pad;
                    piece.uv[3] = j.uvHi[1] + pad;
                    // (Other parts' points near the hem inside the jersey's texture box would move with it: counted.)
                    for (unsigned i = 0; i <= most; ++i) {
                        if (parent[i] < 0 || IsJersey(i))
                            continue;
                        float p[3], t[2];
                        Read(i, p, t);
                        if (p[1] < piece.hem + 0.6f * torsoLen && t[0] >= piece.uv[0] && t[0] <= piece.uv[2] && t[1] >= piece.uv[1] &&
                            t[1] <= piece.uv[3])
                            ++mixed;
                    }
                    // How far the pants reach out from each thigh's bone (at rest, the middle of the thigh: the
                    // other parts' points along the hip joint -> knee bar, 35% to 75% of the way; nine in ten of
                    // them within it - not a pocket or the crotch's bulge. The test gear's: ~10-11 cm).
                    std::vector<float> reach;
                    for (unsigned i = 0; i <= most; ++i) {
                        if (parent[i] < 0 || IsJersey(i))
                            continue;
                        float p[3], t[2];
                        Read(i, p, t);
                        float best = 1e9f;
                        for (int side = 0; side < 2; ++side) {
                            const float* a = skin.centre + hips[side] * 3;
                            const float* c = skin.centre + knees[side] * 3;
                            const float ax[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
                            const float l2 = ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2];
                            if (l2 < 1e-8f)
                                continue;
                            const float along = ((p[0] - a[0]) * ax[0] + (p[1] - a[1]) * ax[1] + (p[2] - a[2]) * ax[2]) / l2;
                            if (along < 0.35f || along > 0.75f)
                                continue;
                            float d2 = 0.0f;
                            for (int k = 0; k < 3; ++k) {
                                const float e = p[k] - a[k] - ax[k] * along;
                                d2 += e * e;
                            }
                            best = std::min(best, std::sqrt(d2));
                        }
                        if (best < 0.5f * torsoLen)  // (not the other leg's, nor the jersey's sleeves)
                            reach.push_back(best);
                    }
                    if (reach.size() >= 8) {
                        const size_t at = reach.size() * 9 / 10;
                        std::nth_element(reach.begin(), reach.begin() + static_cast<std::ptrdiff_t>(at), reach.end());
                        piece.thigh = reach[at];
                    }
                    // The band's points (the jersey's, up to a third of the torso over its hem): the bones and weights
                    // of the pants' points nearest where each hangs (10 cm down), four of them by their nearness, the
                    // four biggest bones kept. Two texels a point, by its number (gl_VertexID): 128 a row.
                    const GLint bonesLoc = attribLocation(g_program, "vattr_bones");
                    const GLint weightsLoc = attribLocation(g_program, "vattr_weights");
                    const auto boAt = bonesLoc >= 0 ? g_vaoAttribs.find(static_cast<unsigned long long>(g_vao) << 4 | static_cast<unsigned>(bonesLoc)) : g_vaoAttribs.end();
                    const auto weAt = weightsLoc >= 0 ? g_vaoAttribs.find(static_cast<unsigned long long>(g_vao) << 4 | static_cast<unsigned>(weightsLoc)) : g_vaoAttribs.end();
                    const std::vector<unsigned char>* bv = boAt != g_vaoAttribs.end() ? BufferContents(boAt->second.buffer) : nullptr;
                    const std::vector<unsigned char>* wv = weAt != g_vaoAttribs.end() ? BufferContents(weAt->second.buffer) : nullptr;
                    // (Any layout GL takes: floats, or whole numbers of 1, 2 or 4 bytes; 1 to 4 of them, the rest as GL
                    // fills them in - 0, 0, 1. The weights' scale doesn't matter: each point's are shared out by their sum.
                    // The user's game: not four floats - the first try left the band on the torso.)
                    const auto Width = [](GLenum type) -> size_t {
                        switch (type) {
                        case GL_FLOAT: case GL_INT: case GL_UNSIGNED_INT: return 4;
                        case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
                        case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
                        default: return 0;
                        }
                    };
                    const auto Readable = [&](const AttribPointer& a, const std::vector<unsigned char>* v) {
                        const size_t w = Width(a.type);
                        const size_t stride = a.stride > 0 ? static_cast<size_t>(a.stride) : static_cast<size_t>(a.size) * w;
                        return v && w && a.size >= 1 && a.size <= 4 && a.offset + most * stride + static_cast<size_t>(a.size) * w <= v->size();
                    };
                    const auto ReadAttrib = [&](const AttribPointer& a, const std::vector<unsigned char>* v, unsigned i, float out[4]) {
                        const size_t w = Width(a.type);
                        const size_t stride = a.stride > 0 ? static_cast<size_t>(a.stride) : static_cast<size_t>(a.size) * w;
                        const unsigned char* at = v->data() + a.offset + i * stride;
                        out[0] = out[1] = out[2] = 0.0f;
                        out[3] = 1.0f;
                        for (int c = 0; c < a.size; ++c, at += w) {
                            switch (a.type) {
                            case GL_FLOAT: { float f; memcpy(&f, at, 4); out[c] = f; break; }
                            case GL_INT: { int32_t n; memcpy(&n, at, 4); out[c] = static_cast<float>(n); break; }
                            case GL_UNSIGNED_INT: { uint32_t n; memcpy(&n, at, 4); out[c] = static_cast<float>(n); break; }
                            case GL_SHORT: { int16_t n; memcpy(&n, at, 2); out[c] = static_cast<float>(n); break; }
                            case GL_UNSIGNED_SHORT: { uint16_t n; memcpy(&n, at, 2); out[c] = static_cast<float>(n); break; }
                            case GL_BYTE: out[c] = static_cast<float>(static_cast<signed char>(*at)); break;
                            default: out[c] = static_cast<float>(*at); break;
                            }
                        }
                    };
                    char layout[200] = "";
                    {
                        const auto Describe = [&](char* out, size_t n, const char* name, bool found, const AttribPointer* a,
                                                  const std::vector<unsigned char>* v) {
                            if (!found)
                                snprintf(out, n, "%s not pointed at", name);
                            else
                                snprintf(out, n, "%s %d of type 0x%X, stride %d, at %zu of a buffer of %zu bytes", name, a->size, a->type,
                                         a->stride, static_cast<size_t>(a->offset), v ? v->size() : static_cast<size_t>(0));
                        };
                        char b1[96], b2[96];
                        Describe(b1, sizeof b1, "bones", boAt != g_vaoAttribs.end(), boAt != g_vaoAttribs.end() ? &boAt->second : nullptr, bv);
                        Describe(b2, sizeof b2, "weights", weAt != g_vaoAttribs.end(), weAt != g_vaoAttribs.end() ? &weAt->second : nullptr, wv);
                        snprintf(layout, sizeof layout, "%s; %s", b1, b2);
                    }
                    if (bv && wv && Readable(boAt->second, bv) && Readable(weAt->second, wv)) {
                        const AttribPointer& ba = boAt->second;
                        const AttribPointer& wa = weAt->second;
                        struct PantsPoint { float p[3]; float bones[4]; float weights[4]; };
                        std::vector<PantsPoint> pants;
                        for (unsigned i = 0; i <= most; ++i) {
                            if (parent[i] < 0 || IsJersey(i))
                                continue;
                            PantsPoint q;
                            float t[2];
                            Read(i, q.p, t);
                            if (q.p[1] > piece.hem + 0.25f * torsoLen || q.p[1] < hipY - 0.6f * torsoLen)
                                continue;  // (the pants' top half: not the neck, the cuffs, nor the knees)
                            ReadAttrib(ba, bv, i, q.bones);
                            ReadAttrib(wa, wv, i, q.weights);
                            pants.push_back(q);
                        }
                        const int rows = static_cast<int>(most / 128) + 1;
                        std::vector<float> table(static_cast<size_t>(rows) * 256 * 4, 0.0f);
                        int given = 0, under = 0;
                        const float down = static_cast<float>(0.10 * metre);
                        for (unsigned i = 0; i <= most && pants.size() >= 4; ++i) {
                            if (parent[i] < 0 || !IsJersey(i))
                                continue;
                            if (Find(static_cast<int>(i)) != outside) {  // (a layer under it: left alone - bone -1)
                                float* texel = table.data() + ((static_cast<size_t>(i / 128) * 256) + (i % 128) * 2) * 4;
                                texel[0] = -1.0f;
                                ++under;
                                continue;
                            }
                            float j[3], t[2];
                            Read(i, j, t);
                            if (j[1] > piece.hem + 0.34f * torsoLen)
                                continue;
                            const float at[3] = { j[0], j[1] - down, j[2] };
                            int close[4] = { -1, -1, -1, -1 };
                            float closeD[4] = { 1e30f, 1e30f, 1e30f, 1e30f };
                            for (size_t k = 0; k < pants.size(); ++k) {
                                float d = 0.0f;
                                for (int c = 0; c < 3; ++c)
                                    d += (pants[k].p[c] - at[c]) * (pants[k].p[c] - at[c]);
                                for (int n = 0; n < 4; ++n)
                                    if (d < closeD[n]) {
                                        for (int m = 3; m > n; --m) {
                                            closeD[m] = closeD[m - 1];
                                            close[m] = close[m - 1];
                                        }
                                        closeD[n] = d;
                                        close[n] = static_cast<int>(k);
                                        break;
                                    }
                            }
                            // (A soft blend of the pants round it - every point within ~20 cm, by a bell of 7 cm - so the
                            // band's points next to each other go by much the same bones, and its edge bends smoothly: by
                            // the nearest four alone, it pinched and wobbled where the left thigh, the right and the torso
                            // took turns - the user: "the bottom of the shirt looks weird like the shape". The nearest
                            // four only if none is that close.)
                            // (Round the waist wider than up and down - 12 cm against 7: at the front's middle, 10 cm under
                            // the hem, is the seam between the thighs, carried forward and up by both as you sit while the
                            // band beside it goes by the hips - it pulled the jersey's middle out to a point (the user:
                            // "this point in the middle of the shirt"). Blended with the hips' fronts either side it
                            // follows the thighs less; up and down it still follows the pants right under it.)
                            float boneW[kMaxBones] = {};
                            const float sigma = static_cast<float>(0.07 * metre);
                            const float across = 0.07f / 0.12f;  // (its sideways distances counted at 7/12)
                            float soft = 0.0f;
                            for (size_t k = 0; k < pants.size(); ++k) {
                                const float dx = (pants[k].p[0] - at[0]) * across, dy = pants[k].p[1] - at[1],
                                            dz = (pants[k].p[2] - at[2]) * across;
                                const float d2 = dx * dx + dy * dy + dz * dz;
                                if (d2 > 9.0f * sigma * sigma)
                                    continue;
                                const float w = std::exp(-d2 / (2.0f * sigma * sigma));
                                soft += w;
                                for (int c = 0; c < 4; ++c) {
                                    const int b = static_cast<int>(pants[k].bones[c] + 0.5f);
                                    if (b >= 0 && b < kMaxBones && b < skin.bones)
                                        boneW[b] += w * pants[k].weights[c];
                                }
                            }
                            for (int n = 0; n < 4 && soft < 1e-3f; ++n) {
                                if (close[n] < 0)
                                    continue;
                                const float w = 1.0f / (std::sqrt(closeD[n]) + 0.02f * static_cast<float>(metre));
                                for (int c = 0; c < 4; ++c) {
                                    const int b = static_cast<int>(pants[close[n]].bones[c] + 0.5f);
                                    if (b >= 0 && b < kMaxBones && b < skin.bones)
                                        boneW[b] += w * pants[close[n]].weights[c];
                                }
                            }
                            int top[4] = { -1, -1, -1, -1 };
                            for (int b = 0; b < kMaxBones; ++b)
                                for (int n = 0; n < 4; ++n)
                                    if (boneW[b] > 0.0f && (top[n] < 0 || boneW[b] > boneW[top[n]])) {
                                        for (int m = 3; m > n; --m)
                                            top[m] = top[m - 1];
                                        top[n] = b;
                                        break;
                                    }
                            float sum = 0.0f;
                            for (int n = 0; n < 4; ++n)
                                sum += top[n] >= 0 ? boneW[top[n]] : 0.0f;
                            if (sum <= 0.0f)
                                continue;
                            float* texel = table.data() + ((static_cast<size_t>(i / 128) * 256) + (i % 128) * 2) * 4;
                            for (int n = 0; n < 4; ++n) {
                                texel[n] = top[n] >= 0 ? static_cast<float>(top[n]) : 0.0f;
                                texel[4 + n] = top[n] >= 0 ? boneW[top[n]] / sum : 0.0f;
                            }
                            ++given;
                        }
                        if (given > 0 || under > 0) {
                            using PFN_GenTextures = void(APIENTRY*)(GLsizei, GLuint*);
                            using PFN_TexImage2D = void(APIENTRY*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
                            using PFN_TexParameteri = void(APIENTRY*)(GLenum, GLenum, GLint);
                            static const auto gen = reinterpret_cast<PFN_GenTextures>(GetRealGLFunction("glGenTextures"));
                            static const auto image = reinterpret_cast<PFN_TexImage2D>(GetRealGLFunction("glTexImage2D"));
                            static const auto param = reinterpret_cast<PFN_TexParameteri>(GetRealGLFunction("glTexParameteri"));
                            if (gen && image && param) {
                                GLuint texture = 0;
                                gen(1, &texture);
                                ActiveTextureReal(kUntuckAttachUnit);
                                BindTextureReal(texture);
                                param(GL_TEXTURE_2D, 0x2801 /* MIN_FILTER */, 0x2600 /* NEAREST */);
                                param(GL_TEXTURE_2D, 0x2800 /* MAG_FILTER */, 0x2600);
                                image(GL_TEXTURE_2D, 0, 0x8814 /* RGBA32F */, 256, rows, 0, 0x1908 /* RGBA */, 0x1406 /* FLOAT */, table.data());
                                BindTextureReal(g_boundTextures[kUntuckAttachUnit]);
                                ActiveTextureReal(g_activeUnit);
                                piece.attach = texture;
                            }
                        }
                        Log("untucked jersey: %d of the band's points carried as the pants under them, %d of layers under the jersey's "
                            "outside left alone (%zu pants points; %s)%s", given, under, pants.size(), layout, piece.attach ? "" : ": not made");
                    } else {
                        Log("untucked jersey: the pants' bones and weights couldn't be read (at %d and %d: %s): the band carried by the torso",
                            bonesLoc, weightsLoc, layout);
                    }
                }
            }
        }
        if (!piece.jersey && why && std::string(why) == "its points couldn't be read")
            return false;  // (asked again next time)
        static int told = 0;
        if (told < 24) {
            ++told;
            if (piece.jersey)
                Log("untucked jersey: your rider's piece (vertex array %u, %d indices, %d parts) carries the jersey: %d points%s, its hem %.2f "
                    "high at rest (hips %.2f), on the texture %.3f..%.3f across, %.3f..%.3f down; the thighs %.2f out from their bones%s",
                    g_vao, draw.count, parts, chosenCount, layers > 1 ? " (in layers: all let down alike)" : "", piece.hem, hipY, piece.uv[0],
                    piece.uv[2], piece.uv[1], piece.uv[3], piece.thigh, mixed ? " - some points of other parts there too" : "");
            else
                Log("untucked jersey: your rider's piece (vertex array %u, %d indices) at rest %.2f..%.2f high, %.2f..%.2f across: %s",
                    g_vao, draw.count, b->lo[1], b->hi[1], b->lo[0], b->hi[0], why ? why : "not the jersey");
        }
        found = g_untuckPieces.emplace(key, piece).first;
    }
    *hem = found->second.hem;
    std::copy(found->second.uv, found->second.uv + 4, uv);
    *thigh = found->second.thigh;
    *attach = found->second.attach;
    return found->second.jersey;
}

void SetJerseyFlow(const SkinnedProgram& skin, bool complete, const DrawCall& draw)
{
    FlowProgram& p = g_flowPrograms[g_program];
    if (!p.looked) {
        p.looked = true;
        if (real_glGetUniformLocation) {
            p.params = real_glGetUniformLocation(g_program, "u_mx_fl");
            if (p.params >= 0) {
                p.body = real_glGetUniformLocation(g_program, "u_mx_flb");
                p.wind = real_glGetUniformLocation(g_program, "u_mx_flwind");
                p.arm = real_glGetUniformLocation(g_program, "u_mx_flarm");
                if (p.arm < 0)
                    p.arm = real_glGetUniformLocation(g_program, "u_mx_flarm[0]");
                p.hidden = real_glGetUniformLocation(g_program, "u_mx_flh");
                p.fit = real_glGetUniformLocation(g_program, "u_mx_flf");
                p.untuck = real_glGetUniformLocation(g_program, "u_mx_flu");
                p.untuckRect = real_glGetUniformLocation(g_program, "u_mx_flr");
                p.thighBones = real_glGetUniformLocation(g_program, "u_mx_flk");
                p.thighReach = real_glGetUniformLocation(g_program, "u_mx_flq");
                p.attach = real_glGetUniformLocation(g_program, "u_mx_flwt");
            }
        }
    }
    if (p.params < 0 || p.body < 0 || p.wind < 0 || p.arm < 0 || !real_glUniform4fv || !real_glUniform3fv || !real_glUniform1f)
        return;
    const Config& cfg = GetConfig();
    bool on = false, untuckOn = false;
    // (Spectating a race: the camera on someone else - not yours. Watching a replay: the one watched is.)
    // (Not tied to the first person mod being on, like the rider dirt: the user plays with it off, and the
    // jersey stayed still.)
    if (complete && cfg.shaders && (cfg.jerseyFlow > 0.0 || cfg.jerseyUntuck > 0) && (!replay::Spectating() || replay::Watching())) {
        GLfloat leg[4], arm[4], rest[12];
        int torso = -1;
        bool none[kMaxBones] = {};
        double view[16], inv[16];
        // The game's 3rd person replay camera up: the rider it follows is the one (your bike isn't known
        // there - the replay put it 200 m off and it was never taken again - so the rider sat on it never
        // was: the user, the jersey still in a replay in 3rd person). Its bones' middle as the replay
        // cameras measure it, within 0.6 m (a lap's ghost rides 1.2 m off).
        double followed[3];
        bool yours = false;
        if (replay::FollowedRider(followed)) {
            if (skin.positions >= skin.bones && skin.bones > 0) {
                double mid[3] = {}, d2 = 0.0;
                for (int b = 0; b < skin.positions; ++b)
                    for (int k = 0; k < 3; ++k)
                        mid[k] += skin.position[b * 3 + k];
                for (int k = 0; k < 3; ++k) {
                    const double e = mid[k] / skin.positions - followed[k];
                    d2 += e * e;
                }
                const BodyFrame& bf = CurrentBodyFrame();
                yours = std::sqrt(d2) / (bf.unitsPerMetre > 0.0 ? bf.unitsPerMetre : 3.2808) < 0.6;
            }
        } else {
            // In 3rd person: the rider the chase camera keeps in its spot (postfx's pick, as the look keys orbit),
            // its torso the nearest to the middle of your rider and bike (NearestToLook). Not the one sat on "your bike": in a
            // race with bots the bike dirt's anchor took another bike every 2 s (155 m off), and the jersey flow
            // and the untucked jersey went onto a bot's rider far off (the user: neither did anything).
            double lookEye[3];
            int lookTorso = -1;
            GLfloat lookLeg[4], lookArm[4];
            if (postfx::OwnRiderForLook(lookEye)) {
                if (RiderAtRest(skin, skin.bones, lookTorso, lookLeg, lookArm)) {
                    const float* m = skin.rawView;
                    const float* tp = skin.position + lookTorso * 3;
                    double d2 = 0.0;
                    for (int r = 0; r < 3; ++r) {
                        const double e = double(m[r]) * tp[0] + double(m[4 + r]) * tp[1] + double(m[8 + r]) * tp[2] + m[12 + r] - lookEye[r];
                        d2 += e * e;
                    }
                    static LookPick pick;
                    yours = NearestToLook(pick, std::sqrt(d2) / postfx::GameUnitsPerMetre());
                }
            } else {
                yours = OwnRiderDraw(skin, leg, arm);
            }
        }
        int hipBones[2] = { -1, -1 }, kneeBones[2] = { -1, -1 };
        if (yours && RiderAtRest(skin, skin.bones, torso, leg, arm, nullptr, hipBones, kneeBones) &&
            ArmsAtRest(skin, skin.bones, none, rest) && postfx::FrameRawView(view) && InverseAffine(view, inv)) {
            const float* m = skin.rawView;
            const float* tp = skin.position + torso * 3;
            // The model -> the world (3x3), and the torso bone in the world.
            double toWorld[9], raw[3], world[3];
            for (int c = 0; c < 3; ++c)
                for (int r = 0; r < 3; ++r)
                    toWorld[c * 3 + r] = inv[r] * m[c * 4] + inv[4 + r] * m[c * 4 + 1] + inv[8 + r] * m[c * 4 + 2];
            for (int r = 0; r < 3; ++r)
                raw[r] = double(m[r]) * tp[0] + double(m[4 + r]) * tp[1] + double(m[8 + r]) * tp[2] + m[12 + r];
            for (int r = 0; r < 3; ++r)
                world[r] = inv[r] * raw[0] + inv[4 + r] * raw[1] + inv[8 + r] * raw[2] + inv[12 + r];
            const BodyFrame& f = CurrentBodyFrame();
            const double u = f.unitsPerMetre > 0.0 ? f.unitsPerMetre : 3.2808;
            FlowState& s = g_flow;
            const auto now = std::chrono::steady_clock::now();
            // Which rider: one, followed along its own smooth way. (The rider tracking can take two at once: in a
            // replay a lap and its ghost 1.2 m apart, after one a rider in your eyes and another where your bike
            // was last seen 300 m off - every frame "a jump", the speed never measured, the jersey still. The
            // user: not working in a replay, nor riding after it.) The one with the game's eye in its head
            // (first person) takes over at once; lost half a second, the next one found.
            bool hiddenB[kMaxBones] = {};
            double eyeRest[3] = {}, eyeSize = 0;
            const bool inEyes = OwnTorso(skin, skin.bones, hiddenB, eyeRest, &eyeSize);
            bool mine = false, fresh = !s.havePos;
            const double since = s.havePos ? std::chrono::duration<double>(now - s.at).count() : 0.0;
            if (s.havePos) {
                double off2 = 0.0;
                for (int k = 0; k < 3; ++k) {
                    const double e = world[k] - (s.pos[k] + s.velocity[k] * std::min(since, 0.25));
                    off2 += e * e;
                }
                if (std::sqrt(off2) / u < 0.4 + 5.0 * since)
                    mine = true;
                else if ((inEyes && !s.inEyes) || since > 0.5 || replay::FollowedRider(followed))
                    fresh = true;  // (the replay camera's rider moved on: a seek)
            }
            if (fresh) {
                std::copy(world, world + 3, s.pos);
                std::fill(s.velocity, s.velocity + 3, 0.0);
                s.at = now;
                s.havePos = true;
                s.inEyes = inEyes;
                s.frame = g_frameNumber;
                mine = true;
                static int told = 0;
                if (told < 10) {
                    ++told;
                    Log("jersey flow: following %s", inEyes                          ? "your rider (the game's eye in its head)"
                                                     : replay::FollowedRider(followed) ? "the rider the replay camera follows"
                                                                                       : "your rider anew");
                }
            } else if (mine && s.frame != g_frameNumber) {
                const double dt = since;
                if (dt > 1e-4 && dt < 0.25) {
                    double v[3], speed2 = 0.0;
                    for (int k = 0; k < 3; ++k) {
                        v[k] = (world[k] - s.pos[k]) / dt;
                        speed2 += v[k] * v[k];
                    }
                    if (std::sqrt(speed2) / u < 60.0) {  // (faster: a jump, not a ride)
                        const double a = 1.0 - std::exp(-dt / 0.15);
                        for (int k = 0; k < 3; ++k)
                            s.velocity[k] += (v[k] - s.velocity[k]) * a;
                    }
                    const double vl = std::sqrt(s.velocity[0] * s.velocity[0] + s.velocity[1] * s.velocity[1] + s.velocity[2] * s.velocity[2]);
                    if (vl > 1e-6)
                        for (int k = 0; k < 3; ++k)
                            s.wind[k] = -s.velocity[k] / vl;
                    const double speed = vl / u;  // m/s
                    const double t = std::min(1.0, std::max(0.0, (speed - 0.5) / 2.5));
                    const double target = std::min(1.3, speed / 18.0) * t * t * (3.0 - 2.0 * t);
                    s.speedFactor += (target - s.speedFactor) * (1.0 - std::exp(-dt / 0.3));
                    s.clothTime = std::fmod(s.clothTime + dt * (0.5 + 0.7 * s.speedFactor), 1000.0);
                    // WORKS LOOSE: the jersey pulled out bit by bit as you ride (Config::jerseyLooseMinutes: about
                    // how long till it's all out) - slowly by itself, faster as your body's thrown forward and back:
                    // the torso's lean along the way you ride, past 12 degrees off its last few seconds' average (a
                    // whip, a wheelie, a hard landing; not the steady attack position). Ridden as the user rides
                    // (those throws averaging ~0.2 of 20 degrees over 12), it takes about the time set; cruising,
                    // twice that. (By the throws alone, as it was, it came all the way out in 20 s - the user: "way
                    // too fast".) A rejoin or a new race (the game's log: "Resetting") tucks it back in.
                    UntuckState& ut = g_untuck;
                    if (ut.resets != gamelog::ResetCount()) {
                        ut = UntuckState{};
                        ut.resets = gamelog::ResetCount();
                    }
                    if (cfg.jerseyUntuck == 2 && speed > 3.0 && torso >= 0) {
                        const GLfloat* r = skin.rotation + torso * 9;
                        const double col[3] = { skin.transposed ? r[1] : r[3], r[4], skin.transposed ? r[7] : r[5] };
                        double up[3], fwd[3] = { s.velocity[0], 0.0, s.velocity[2] };
                        for (int k = 0; k < 3; ++k)
                            up[k] = toWorld[k] * col[0] + toWorld[3 + k] * col[1] + toWorld[6 + k] * col[2];
                        const double fl = std::sqrt(fwd[0] * fwd[0] + fwd[2] * fwd[2]);
                        if (fl > 1e-6) {
                            const double pitch = std::atan2((up[0] * fwd[0] + up[2] * fwd[2]) / fl, up[1]) * 57.2958;
                            if (!ut.havePitch) {
                                ut.pitchAverage = pitch;
                                ut.havePitch = true;
                            }
                            const double off = std::fabs(pitch - ut.pitchAverage);
                            ut.pitchAverage += (pitch - ut.pitchAverage) * (1.0 - std::exp(-dt / 4.0));
                            const double thrown = std::min(std::max((off - 12.0) / 20.0, 0.0), 2.0);
                            ut.amount = std::min(1.0, ut.amount + dt * (0.5 + 2.5 * thrown) / (60.0 * cfg.jerseyLooseMinutes));
                            while (ut.logged < 4 && ut.amount >= 0.25 * (ut.logged + 1)) {
                                ++ut.logged;
                                Log("untucked jersey: worked loose to %d%% (leaning %.0f degrees off your usual)", ut.logged * 25, off);
                            }
                        }
                    }
                }
                std::copy(world, world + 3, s.pos);
                s.at = now;
                s.inEyes = inEyes;
                s.frame = g_frameNumber;
            }
            // (another taken for yours this frame: its jersey left still)
            // The wind in the model (the inverse of toWorld), and the model's units a metre.
            const double* a = toWorld;  // column-major: a[c*3+r]
            const double det = a[0] * (a[4] * a[8] - a[7] * a[5]) - a[3] * (a[1] * a[8] - a[7] * a[2]) + a[6] * (a[1] * a[5] - a[4] * a[2]);
            const double scale = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
            if (mine && std::fabs(det) > 1e-12 && scale > 1e-9) {
                // (inverse * wind, by the adjugate: row r of the inverse = cofactors of column r)
                const double* w = s.wind;
                const double c0[3] = { a[4] * a[8] - a[5] * a[7], a[5] * a[6] - a[3] * a[8], a[3] * a[7] - a[4] * a[6] };
                const double c1[3] = { a[2] * a[7] - a[1] * a[8], a[0] * a[8] - a[2] * a[6], a[1] * a[6] - a[0] * a[7] };
                const double c2[3] = { a[1] * a[5] - a[2] * a[4], a[2] * a[3] - a[0] * a[5], a[0] * a[4] - a[1] * a[3] };
                double wm[3] = { (c0[0] * w[0] + c0[1] * w[1] + c0[2] * w[2]) / det, (c1[0] * w[0] + c1[1] * w[1] + c1[2] * w[2]) / det,
                                 (c2[0] * w[0] + c2[1] * w[1] + c2[2] * w[2]) / det };
                const double wl = std::sqrt(wm[0] * wm[0] + wm[1] * wm[1] + wm[2] * wm[2]);
                if (wl > 1e-9) {
                    const GLfloat wind[3] = { GLfloat(wm[0] / wl), GLfloat(wm[1] / wl), GLfloat(wm[2] / wl) };
                    // (Hide torso & head: what the torso bone carries is at your eye - left still)
                    const bool hide = cfg.enabled && cfg.hideOwnBody && inEyes && hiddenB[torso];  // (as PrepareSkinnedDraw)

                    // (Rescaled again - the user: 100% looked like 60% should, and 100% should be super heavy winds: what
                    // 100% was (2x the first most) is now at 60%, and on from there to 4x the first most at 100%.)
                    const double flowAmount = cfg.jerseyFlow <= kJerseyFlowNowMost ? cfg.jerseyFlow / kJerseyFlowNowMost * 2.0
                                                                                   : 2.0 + (cfg.jerseyFlow - kJerseyFlowNowMost) * 5.0;
                    const GLfloat params[4] = { GLfloat(flowAmount), GLfloat(s.clothTime), GLfloat(s.speedFactor), GLfloat(u / scale) };
                    const GLfloat body[4] = { leg[2], arm[2], arm[0], GLfloat(torso) };
                    real_glUniform4fv(p.params, 1, params);
                    real_glUniform4fv(p.body, 1, body);
                    real_glUniform3fv(p.wind, 1, wind);
                    real_glUniform3fv(p.arm, 4, rest);
                    if (p.hidden >= 0)
                        real_glUniform1f(p.hidden, hide ? 1.0f : 0.0f);
                    if (p.fit >= 0)  // (Jersey fit: only with the jersey untucked or working loose)
                        real_glUniform1f(p.fit, cfg.jerseyUntuck > 0 && cfg.jerseyFit == 1 ? 1.0f : 0.0f);
                    on = true;
                    // The untucked jersey: on its piece alone (the pants and the rest stay as they are).
                    const double untuck = cfg.jerseyUntuck == 1 ? 1.0 : cfg.jerseyUntuck == 2 ? g_untuck.amount : 0.0;
                    float hem = 0.0f, uv[4] = {}, thigh = 0.0f;
                    GLuint attach = 0;
                    if (p.untuck >= 0 && p.untuckRect >= 0 && untuck > 0.0 &&
                        JerseyPiece(draw, leg, arm, skin, hipBones, kneeBones, u / scale, &hem, uv, &thigh, &attach)) {
                        const GLfloat flu[4] = { GLfloat(untuck), hem, GLfloat(0.14 * u / scale), GLfloat(u / scale) };
                        real_glUniform4fv(p.untuck, 1, flu);
                        real_glUniform4fv(p.untuckRect, 1, uv);
                        // (the thighs: their bones, and the pants' reach out from them + 1.5 cm for the jersey's cloth)
                        if (p.thighBones >= 0 && p.thighReach >= 0) {
                            const GLfloat flk[4] = { GLfloat(hipBones[0]), GLfloat(kneeBones[0]), GLfloat(hipBones[1]), GLfloat(kneeBones[1]) };
                            // (the band carried as the pants under it: its table on its unit for this draw alone - DrawDone)
                            const bool attached = attach && p.attach >= 0;
                            if (attached) {
                                if (!p.attachUnitSet) {
                                    real_glUniform1i(p.attach, kUntuckAttachUnit);
                                    p.attachUnitSet = true;
                                }
                                ActiveTextureReal(kUntuckAttachUnit);
                                BindTextureReal(attach);
                                ActiveTextureReal(g_activeUnit);
                                g_untuckUnitRestore = true;
                            }
                            const GLfloat flq[4] = { thigh > 0.0f ? GLfloat(thigh + 0.015 * u / scale) : 0.0f, attached ? 1.0f : 0.0f, 0.0f, 0.0f };
                            real_glUniform4fv(p.thighBones, 1, flk);
                            real_glUniform4fv(p.thighReach, 1, flq);
                        }
                        untuckOn = true;
                        static bool loggedUntuck = false;
                        if (!loggedUntuck) {
                            loggedUntuck = true;
                            Log("untucked jersey: on your rider's jersey (vertex array %u, %d indices; its hem %.2f high at rest, the hips %.2f)",
                                g_vao, draw.count, hem, leg[2]);
                        }
                    }
                    static bool logged = false;
                    if (!logged) {
                        logged = true;
                        Log("jersey flow: on your rider (program %u, torso bone %d; at rest: hips %.2f, shoulders %.2f high, %.2f out; "
                            "%.2f model units a metre%s)", g_program, torso, leg[2], arm[2], arm[0], u / scale, hide ? "; torso hidden" : "");
                    }
                }
            }
        }
    }
    static const GLfloat zero[4] = { 0, 0, 0, 0 };
    if (!on && p.on)
        real_glUniform4fv(p.params, 1, zero);
    if (!untuckOn && p.untuckOn)
        real_glUniform4fv(p.untuck, 1, zero);
    p.on = on;
    p.untuckOn = untuckOn;
    g_drawBothSides = untuckOn;
}

struct BodyProgram {
    bool  looked = false;
    GLint amount = -1, toBike = -1, bikeView = -1, params = -1, metre = -1, rleg = -1, rarm = -1;
    float set = 0.0f;                          // u_mx_body as it holds
    float paramsSet[4] = { -1, -1, -1, -1 };
    float metreSet = -1.0f;
};
std::unordered_map<GLuint, BodyProgram> g_bodyPrograms;

// The bike and rider dirt off for the current program, for draws of the mod's own (the watched rider's
// pieces and helmet, drawn again in first person): as it holds, kept in step, so the game's next draw has
// its own sent again.
// The shadow map's casters drawn again: the untucked jersey off (its table isn't bound by then; the game's own
// uploads are put back for them, not the mod's).
void NoUntuckOnCast(GLuint program)
{
    const auto flow = g_flowPrograms.find(program);
    if (flow == g_flowPrograms.end() || flow->second.untuck < 0 || !flow->second.untuckOn || !real_glUniform4fv)
        return;
    static const GLfloat zero[4] = { 0, 0, 0, 0 };
    real_glUniform4fv(flow->second.untuck, 1, zero);
    flow->second.untuckOn = false;
}

void NoDirtOnRedraw()
{
    if (!real_glUniform1f)
        return;
    const auto found = g_bodyPrograms.find(g_program);
    if (found != g_bodyPrograms.end() && found->second.amount >= 0 && found->second.set != 0.0f) {
        real_glUniform1f(found->second.amount, 0.0f);
        found->second.set = 0.0f;
    }
    // The tire mud too (u_mx_mud: on for each tire's draw - the bikes and riders share the shader, and drawn
    // right after a tire, the watched rider's helmet came out a tire's mud all over), and the arm fade (yours).
    const auto mud = g_mudUniform.find(g_program);
    if (mud != g_mudUniform.end() && mud->second >= 0 && g_mudSet[g_program] != 0.0f) {
        real_glUniform1f(mud->second, 0.0f);
        g_mudSet[g_program] = 0.0f;
    }
    const auto arm = g_armPrograms.find(g_program);
    if (arm != g_armPrograms.end() && arm->second.fade >= 0 && arm->second.set != 0.0f) {
        real_glUniform1f(arm->second.fade, 0.0f);
        arm->second.set = 0.0f;
    }
    // (and the jersey flow - yours, the program's last draw)
    const auto flow = g_flowPrograms.find(g_program);
    if (flow != g_flowPrograms.end() && flow->second.params >= 0 && flow->second.on && real_glUniform4fv) {
        static const GLfloat zero[4] = { 0, 0, 0, 0 };
        real_glUniform4fv(flow->second.params, 1, zero);
        flow->second.on = false;
    }
    if (flow != g_flowPrograms.end() && flow->second.untuck >= 0 && flow->second.untuckOn && real_glUniform4fv) {
        static const GLfloat zero[4] = { 0, 0, 0, 0 };
        real_glUniform4fv(flow->second.untuck, 1, zero);  // (the untucked jersey's too)
        flow->second.untuckOn = false;
    }
}

void PaintBikeDirt(const DrawCall& draw, bool tire)
{
    if (!g_program)
        return;
    BodyProgram& p = g_bodyPrograms[g_program];
    if (!p.looked) {
        p.looked = true;
        if (real_glGetUniformLocation) {
            p.amount = real_glGetUniformLocation(g_program, "u_mx_body");
            if (p.amount >= 0) {
                p.toBike = real_glGetUniformLocation(g_program, "u_mx_tobike");
                p.bikeView = real_glGetUniformLocation(g_program, "u_mx_bikeview");
                p.params = real_glGetUniformLocation(g_program, "u_mx_bodyp");
                p.metre = real_glGetUniformLocation(g_program, "u_mx_metre");
                p.rleg = real_glGetUniformLocation(g_program, "u_mx_rleg");
                p.rarm = real_glGetUniformLocation(g_program, "u_mx_rarm");
            }
        }
    }
    if (p.amount < 0 || !real_glUniform1f)
        return;
    const Config& cfg = GetConfig();
    float want = 0.0f;
    // Your rider (a skinned draw of a whole rider: never a part of your bike's body).
    const SkinnedProgram* skin = FindSkinned(g_program);
    const bool riderDraw = skin && skin->bones > 0 && skin->bones <= kMaxBones && skin->centres >= skin->bones &&
                           skin->positions >= skin->bones && skin->rotations >= skin->bones && skin->haveView;
    // (Not while the game's camera is on another rider - spectating in your race, watching: in its first person
    // view the camera is in that rider's head, and it was taken for yours - your mud on it, its plain helmet
    // caked solid.)
    const bool spectating = replay::Spectating();
    const bool riderDirtOn = !tire && !spectating && cfg.shaders && cfg.riderDirt > 0.0 && real_glUniform4fv && p.params >= 0;
    // (Your rider's gear and helmet: the rider dirt's look, the same all over.)
    // (which: 1 your rider's body, 2 your helmet - less on it: the user's "the helmet gets too much".)
    const auto RiderLook = [&](float which) {
        postfx::WetLook look;
        const float wet = postfx::GetWetLook(look) ? std::min(1.0f, look.wet) : 0.0f;
        const float params[4] = { 0.0f, wet, cfg.weather == kWeatherSnow ? 1.0f : 0.0f, which };
        if (std::memcmp(params, p.paramsSet, sizeof params) != 0) {
            real_glUniform4fv(p.params, 1, params);
            std::memcpy(p.paramsSet, params, sizeof params);
        }
        const BodyFrame& f = CurrentBodyFrame();
        const float metre = static_cast<float>(f.unitsPerMetre > 0.0 ? f.unitsPerMetre : 3.2808);
        if (p.metre >= 0 && metre != p.metreSet) {
            real_glUniform1f(p.metre, metre);
            p.metreSet = metre;
        }
        // (Rescaled: what 100% was is now at 60% - the user: "the current 100% should be like 60%" - so
        // the slider reaches past it, to 1/0.6 of the old most. The shader takes amounts over 1.)
        want = static_cast<float>(cfg.riderDirt / kRiderDirtOldMost);
    };
    if (riderDraw) {
        GLfloat leg[4], arm[4];
        if (riderDirtOn && OwnRiderDraw(*skin, leg, arm)) {
            RiderLook(1.0f);
            if (p.rleg >= 0)  // (the rider's measure: not used by the shader now - its dirt is the same all over)
                real_glUniform4fv(p.rleg, 1, leg);
            if (p.rarm >= 0)
                real_glUniform4fv(p.rarm, 1, arm);
            static bool logged = false;
            if (!logged) {
                logged = true;
                Log("rider dirt: on your rider (program %u, %d bones; at rest: feet %.2f, knees %.2f, hips %.2f high, shoulders %.2f "
                    "and elbows %.2f out, shoulders %.2f high)", g_program, skin->bones, leg[0], leg[1], leg[2], arm[0], arm[1], arm[2]);
            }
        }
    } else if (riderDirtOn && skin && skin->bones == 0 && OwnHelmetDraw(draw)) {
        RiderLook(2.0f);
        static std::vector<int> logged;
        if (logged.size() < 8 && std::find(logged.begin(), logged.end(), draw.count) == logged.end()) {
            logged.push_back(draw.count);
            Log("rider dirt: on your helmet (program %u, %d indices)", g_program, draw.count);
        }
    } else if (!tire && !spectating && cfg.shaders && cfg.bikeDirt > 0.0 && real_glUniformMatrix4fv && real_glUniformMatrix3fv &&
        real_glUniform4fv && p.toBike >= 0 && p.bikeView >= 0) {
        const auto mv = g_programModelview.find(g_program);
        BodyFrame& f = CurrentBodyFrame();
        double toBike[16], where[3];
        const bool scene = mv != g_programModelview.end() && mv->second.frame == g_frameNumber &&
                           mv->second.kind == ModelviewKind::Scene && !mv->second.transposed;
        if (scene)
            FollowBodyAnchor(draw, mv->second, f);
        bool mine = false, exact = false;
        const double* fixed = nullptr;  // (a known part's own place on your bike)
        if (f.have && scene) {
            // A known part of yours: by where it's learnt on your bike (not the box: where your bike is
            // placed wobbles). Else the box, and the learning.
            double raw[16];
            for (int k = 0; k < 16; ++k)
                raw[k] = mv->second.raw[k];
            Mul4(f.fromRaw, raw, toBike);
            // (Over 6 m from your bike - the scenery, the other bikes - left at once.)
            const bool byYourBike = toBike[12] * toBike[12] + toBike[13] * toBike[13] + toBike[14] * toBike[14] <= 6.0 * 6.0;
            const int known = byYourBike ? KnownOwnPart(draw, mv->second, f, toBike, exact, &fixed) : 0;
            bool inBox = false;
            if (known >= 0) {
                mine = known == 1;
                for (int r = 0; r < 3; ++r)
                    where[r] = toBike[12 + r];
            } else {
                inBox = OwnBikePart(draw, mv->second, f, toBike, where);
                mine = inBox && KeepOwnPart(draw, toBike, f);
                exact = mine;
            }
        }
        if (mine) {
            ++f.parts;
            if (f.fresh && exact)
                LearnBodyAnchor(draw, mv->second, toBike);  // (only from a part in its place)
            // Directions in the view as drawn (u_modelview: ours, with the camera mod) -> the part's
            // model -> your bike.
            double uploaded[16], fromView[16], viewToBike[16];
            for (int k = 0; k < 16; ++k)
                uploaded[k] = mv->second.uploaded[k];
            // (A known part: from its own place on your bike, as learnt - steady whatever the placement.)
            const double* shown = fixed ? fixed : toBike;
            if (InverseAffine(uploaded, fromView)) {
                Mul4(shown, fromView, viewToBike);
                GLfloat m4[16], m3[9];
                for (int k = 0; k < 16; ++k)
                    m4[k] = static_cast<GLfloat>(shown[k]);
                for (int c = 0; c < 3; ++c)
                    for (int r = 0; r < 3; ++r)
                        m3[c * 3 + r] = static_cast<GLfloat>(viewToBike[c * 4 + r]);
                real_glUniformMatrix4fv(p.toBike, 1, GL_FALSE, m4);
                real_glUniformMatrix3fv(p.bikeView, 1, GL_FALSE, m3);
                postfx::WetLook look;
                const float wet = postfx::GetWetLook(look) ? std::min(1.0f, look.wet) : 0.0f;
                const float params[4] = { static_cast<float>(f.halfWheelbase), wet, cfg.weather == kWeatherSnow ? 1.0f : 0.0f, 0.0f };
                if (p.params >= 0 && std::memcmp(params, p.paramsSet, sizeof params) != 0) {
                    real_glUniform4fv(p.params, 1, params);
                    std::memcpy(p.paramsSet, params, sizeof params);
                }
                const float metre = static_cast<float>(f.unitsPerMetre);
                if (p.metre >= 0 && metre != p.metreSet) {
                    real_glUniform1f(p.metre, metre);
                    p.metreSet = metre;
                }
                want = static_cast<float>(cfg.bikeDirt);
                // (For the log: each part once, where it sits on your bike.)
                static std::vector<int> logged;
                if (logged.size() < 40 && std::find(logged.begin(), logged.end(), draw.count) == logged.end()) {
                    logged.push_back(draw.count);
                    Log("bike dirt: on a part of your bike (program %u, %d indices, its middle %.2f m across, %.2f m up, %.2f m along)",
                        g_program, draw.count, where[0], where[1], where[2]);
                }
            }
        }
    }
    if (want != p.set) {
        real_glUniform1f(p.amount, want);
        p.set = want;
    }
}

// WEATHER: the rain's wet shine (kWetFragmentApply) on every draw of a program that carries it, while
// it rains: its amount when that changes, the sky it reflects and the view's up once a frame.
struct WetProgram {
    bool     looked = false;
    GLint    wet = -1, shine = -1, sky = -1, ground = -1, up = -1, metre = -1;
    float    set = 0.0f;
    unsigned frame = 0;
};
std::unordered_map<GLuint, WetProgram> g_wetPrograms;

void PaintWet()
{
    if (!g_program || !real_glUniform1f || !real_glUniform3fv)
        return;
    WetProgram& w = g_wetPrograms[g_program];
    if (!w.looked) {
        w.looked = true;
        if (real_glGetUniformLocation) {
            w.wet = real_glGetUniformLocation(g_program, "u_mx_wet");
            if (w.wet >= 0) {
                w.shine = real_glGetUniformLocation(g_program, "u_mx_shine");
                w.sky = real_glGetUniformLocation(g_program, "u_mx_sky");
                w.ground = real_glGetUniformLocation(g_program, "u_mx_ground");
                w.up = real_glGetUniformLocation(g_program, "u_mx_up");
                w.metre = real_glGetUniformLocation(g_program, "u_mx_metre");
            }
        }
    }
    if (w.wet < 0)
        return;
    postfx::WetLook look;
    const float want = postfx::GetWetLook(look) ? look.wet : 0.0f;
    if (want != w.set) {
        real_glUniform1f(w.wet, want);
        w.set = want;
        w.frame = 0;  // (the rest again with it)
    }
    if (want <= 0.0f || w.frame == g_frameNumber)
        return;
    w.frame = g_frameNumber;
    if (w.shine >= 0)
        real_glUniform1f(w.shine, look.shine);
    if (w.sky >= 0)
        real_glUniform3fv(w.sky, 1, look.sky);
    if (w.ground >= 0)
        real_glUniform3fv(w.ground, 1, look.ground);
    if (w.up >= 0)
        real_glUniform3fv(w.up, 1, look.up);
    if (w.metre >= 0)
        real_glUniform1f(w.metre, static_cast<float>(g_paintUnits));
}

// EXPERIMENTAL: the rider & bike look (kLookFragmentApply) on every bike's part and rider (BikeOrRiderDraw),
// nothing else; its amounts when they change, the view's up once a frame. All three off: no asking at all.
struct LookProgram {
    bool     looked = false;
    GLint    look = -1, up = -1;
    float    set[4] = {};
    unsigned upFrame = 0;
};
std::unordered_map<GLuint, LookProgram> g_lookPrograms;

void PaintModelLook(const DrawCall& draw)
{
    if (!g_program || !real_glUniform4fv || !real_glUniform3fv)
        return;
    LookProgram& p = g_lookPrograms[g_program];
    if (!p.looked) {
        p.looked = true;
        if (real_glGetUniformLocation) {
            p.look = real_glGetUniformLocation(g_program, "u_mx_look");
            if (p.look >= 0)
                p.up = real_glGetUniformLocation(g_program, "u_mx_lup");
        }
    }
    if (p.look < 0)
        return;
    const Config& cfg = GetConfig();
    float want[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    if (cfg.shaders && (cfg.modelDetail > 0.0 || cfg.sunLight > 0.0 || cfg.modelReflections > 0.0 || cfg.modelSharpness > 0.0)) {
        const auto mv = g_programModelview.find(g_program);
        const bool scene = mv != g_programModelview.end() && mv->second.frame == g_frameNumber &&
                           mv->second.kind == ModelviewKind::Scene && !mv->second.transposed && HasTranslation(mv->second.uploaded);
        if (scene && BikeOrRiderDraw(draw, mv->second)) {
            want[0] = static_cast<float>(cfg.modelDetail);
            want[1] = static_cast<float>(cfg.sunLight);
            want[2] = static_cast<float>(cfg.modelReflections);
            want[3] = 1.0f + static_cast<float>(cfg.modelSharpness);
        }
    }
    if (std::memcmp(want, p.set, sizeof want) != 0) {
        real_glUniform4fv(p.look, 1, want);
        std::memcpy(p.set, want, sizeof want);
    }
    if (want[3] > 0.0f && p.up >= 0 && p.upFrame != g_frameNumber) {
        float up[3];
        if (postfx::ViewUpEye(up)) {
            real_glUniform3fv(p.up, 1, up);
            p.upFrame = g_frameNumber;
        }
    }
}

void DrawWheelMasks(const postfx::OwnAnchors* own)
{
    ++g_memberFrame;
    std::vector<PaintPart> paint;
    double invRaw[16];
    const bool frame = own && InverseAffine(own->raw, invRaw);
    const auto Axle = [&](const NearDraw& d, const double local[3], double out[3]) {
        double vm[16], world[16];
        for (int k = 0; k < 16; ++k)
            vm[k] = d.raw[k];
        Mul4(invRaw, vm, world);
        for (int r = 0; r < 3; ++r)
            out[r] = world[r] * local[0] + world[4 + r] * local[1] + world[8 + r] * local[2] + world[12 + r];
    };
    std::vector<const NearDraw*> draws;
    for (int i = 0; i < 2; ++i) {
        MaskWheel& m = g_maskWheels[i];
        float viewModels[postfx::kWheelMaskParts][16];
        double axleLocals[postfx::kWheelMaskParts][3];
        const int given = postfx::WheelMaskDraws(i, viewModels, axleLocals, postfx::kWheelMaskParts);
        const NearDraw* found[postfx::kWheelMaskParts] = {};
        int count = 0;
        if (given > 0) {
            // The parts as the wheel tracker gives them this frame: kept for the frames it doesn't.
            for (int k = 0; k < given; ++k) {
                for (const NearDraw& d : g_nearDraws)
                    if (std::equal(d.raw, d.raw + 16, viewModels[k])) {
                        m.parts[count].id = d.caster;
                        std::copy(axleLocals[k], axleLocals[k] + 3, m.parts[count].axleLocal);
                        found[count++] = &d;
                        break;
                    }
            }
            m.count = count;
            static int logged[2] = { 0, 0 };  // (each new most, once: how much of the wheel the mask has)
            if (count > logged[i]) {
                logged[i] = count;
                Log("postfx: tire dirt: your %s wheel's mask has %d part(s) of it (tire, rim, disc...)", i ? "front" : "rear", count);
            }
        } else if (m.count > 0 && frame) {
            for (int k = 0; k < m.count; ++k) {
                MaskPart& part = m.parts[k];
                double expected[3], best = 0.4 * own->unitsPerMetre;
                for (int c = 0; c < 3; ++c)
                    expected[c] = part.world[c] + own->riderPosition[c] - part.rider[c];
                for (const NearDraw& d : g_nearDraws) {
                    if (!SameDrawCall(d.caster, part.id))
                        continue;
                    double at[3];
                    Axle(d, part.axleLocal, at);
                    const double dx = at[0] - expected[0], dy = at[1] - expected[1], dz = at[2] - expected[2];
                    const double off = std::sqrt(dx * dx + dy * dy + dz * dz);
                    if (off < best) {
                        best = off;
                        found[k] = &d;
                    }
                }
            }
            count = m.count;
        } else if (!frame) {
            m.count = 0;
        }
        const NearDraw* main = nullptr;
        int mainPart = -1;
        const size_t first = draws.size();
        for (int k = 0; k < count; ++k) {
            if (!found[k])
                continue;
            if (!main) {
                main = found[k];
                mainPart = k;
            }
            if (frame) {
                Axle(*found[k], m.parts[k].axleLocal, m.parts[k].world);
                std::copy(own->riderPosition, own->riderPosition + 3, m.parts[k].rider);
            }
            for (const NearDraw& d : g_nearDraws)  // every program's copy of it
                if (std::equal(d.raw, d.raw + 16, found[k]->raw))
                    draws.push_back(&d);
        }
        const size_t membersFrom = draws.size();  // (the tracker's own parts before it, the ones kept on the wheel after)
        if (main && frame)
            FindWheelMembers(i, *main, invRaw, *own, draws);
        else
            g_haveLastWheel[i] = g_haveLastWheelInWorld[i] = false;
        // For PaintTireDirt next frame: each of these draws, with the wheel's axle in its own model
        // (where it'll be checked for), the axle's place now and how fast it moves.
        if (main && frame) {
            const double* axle = m.parts[mainPart].world;
            const double now = camera::ContentTime();
            double velocity[3] = {};
            if (g_havePaintAxle[i] && now > g_paintAxleTime[i])
                for (int c = 0; c < 3; ++c)
                    velocity[c] = (axle[c] - g_paintAxle[i][c]) / (now - g_paintAxleTime[i]);
            std::copy(axle, axle + 3, g_paintAxle[i]);
            g_paintAxleTime[i] = now;
            g_havePaintAxle[i] = true;
            for (size_t k = first; k < draws.size(); ++k) {
                double dv[16], world[16], inv[16];
                for (int e = 0; e < 16; ++e)
                    dv[e] = draws[k]->raw[e];
                Mul4(invRaw, dv, world);
                if (!InverseAffine(world, inv))
                    continue;
                PaintPart part;
                part.id = draws[k]->caster;
                part.wheel = i;
                part.member = k >= membersFrom;
                for (int r = 0; r < 3; ++r)
                    part.axleLocal[r] = inv[r] * axle[0] + inv[4 + r] * axle[1] + inv[8 + r] * axle[2] + inv[12 + r];
                std::copy(axle, axle + 3, part.world);
                std::copy(velocity, velocity + 3, part.velocity);
                paint.push_back(part);
            }
        } else {
            g_havePaintAxle[i] = false;
        }
    }
    g_paintParts.swap(paint);
    g_paintTime = camera::ContentTime();
    g_paintUnits = own ? own->unitsPerMetre : 3.2808;
}

// Your rider's pieces (see RiderDraw): kept while drawn, the left-out ones cast with this frame's bones.
void CastRiderPieces(const postfx::OwnAnchors& own)
{
    double invRaw[16];
    if (!InverseAffine(own.raw, invRaw))
        return;
    const double u = own.unitsPerMetre;
    // Your rider's draws this frame: every bone within 1.5 m of your rider, and your rider's own: one of
    // its bones is your rider's hips, or sits exactly on a bone of a piece that has them (a piece can be
    // drawn with only some of the skeleton: a torso with its upper bones). Within 1.5 m alone, the
    // riders beside you at the gate were yours too: their pieces were kept as yours, then cast on your
    // bones - another rider's shape stuck to your shadow.
    std::vector<const RiderDraw*> mine;
    std::vector<std::vector<double>> models;  // each one's model (world), from its u_modelview
    struct NearPiece { const RiderDraw* draw; std::vector<double> model, bones; bool hips; };
    std::vector<NearPiece> nearby;
    const double tight = (0.05 * u) * (0.05 * u);
    for (const RiderDraw& r : g_riderDraws) {
        double vm[16], world[16];
        for (int i = 0; i < 16; ++i)
            vm[i] = r.raw[i];
        Mul4(invRaw, vm, world);
        NearPiece n{ &r, std::vector<double>(world, world + 16), {}, false };
        bool close = true;
        for (int b = 0; b < r.bones.count && close; ++b) {
            const GLfloat* p = r.bones.position + b * 3;
            double at[3], d2 = 0, h2 = 0;
            for (int k = 0; k < 3; ++k) {
                at[k] = world[k] * p[0] + world[4 + k] * p[1] + world[8 + k] * p[2] + world[12 + k];
                d2 += (at[k] - own.riderPosition[k]) * (at[k] - own.riderPosition[k]);
                h2 += (at[k] - own.hips[k]) * (at[k] - own.hips[k]);
            }
            close = d2 < (1.5 * u) * (1.5 * u);
            n.hips = n.hips || h2 < tight;
            n.bones.insert(n.bones.end(), at, at + 3);
        }
        if (close)
            nearby.push_back(n);
    }
    std::vector<double> yours;  // the bones of your pieces that have your hips
    for (const NearPiece& n : nearby)
        if (n.hips)
            yours.insert(yours.end(), n.bones.begin(), n.bones.end());
    for (const NearPiece& n : nearby) {
        bool same = !own.torso || n.hips;  // (no skeleton of yours to tell by: within 1.5 m, as before)
        for (size_t b = 0; b + 2 < n.bones.size() && !same; b += 3)
            for (size_t y = 0; y + 2 < yours.size() && !same; y += 3) {
                const double dx = n.bones[b] - yours[y], dy = n.bones[b + 1] - yours[y + 1], dz = n.bones[b + 2] - yours[y + 2];
                same = dx * dx + dy * dy + dz * dz < tight;
            }
        if (same) {
            mine.push_back(n.draw);
            models.push_back(n.model);
        }
    }
    postfx::NoteRiderPiecesDrawn(static_cast<int>(mine.size()));  // (whole: no shape stands in for anything)
    if (mine.empty())
        return;  // your rider isn't drawn this frame
    // (All of your rider drawn: nothing of it is left out to cast. Counted by pieces alone, some riders'
    // gear - drawn in two pieces whatever the view - read as left out with the camera close behind, and
    // copies of the body were cast into the rider's own: jagged patches on the hoodie. Only with the
    // game's camera at your rider's eyes does it leave anything out.)
    const bool whole = mine.size() >= 5 || !postfx::CameraAtYourHead();

    for (size_t i = 0; i < mine.size(); ++i) {
        const RiderDraw& r = *mine[i];
        KeptRiderPiece* piece = nullptr;
        for (KeptRiderPiece& p : g_riderPieces)
            if (p.used && SameDrawCall(p.caster, r.caster)) {
                piece = &p;
                break;
            }
        if (!piece) {
            if (replay::Current() != replay::Mode::Off)
                continue;  // a replay's rider can be someone else: nothing new is kept from it
            for (KeptRiderPiece& p : g_riderPieces)
                if (!p.used) {
                    piece = &p;
                    break;
                }
            if (!piece) {
                if (g_riderPieces.size() >= kMaxRiderPieces)
                    continue;
                g_riderPieces.emplace_back();
                piece = &g_riderPieces.back();
            }
            *piece = KeptRiderPiece{};
            piece->used = true;
        }
        piece->caster = r.caster;
        const auto buffers = g_vaoArrayBuffers.find(r.caster.vao);
        piece->buffers = buffers != g_vaoArrayBuffers.end() ? buffers->second : std::vector<GLuint>{};
        if (r.caster.elementBuffer)
            piece->buffers.push_back(r.caster.elementBuffer);
        piece->count = r.bones.count;
        std::copy(r.bones.centre, r.bones.centre + r.bones.count * 3, piece->centre);
        piece->drawnFrame = g_riddenFrame;
    }

    // (Which ones the game left out, for next frame: DrawRealBodyAlong draws them with your rider.)
    for (KeptRiderPiece& piece : g_riderPieces)
        piece.leftOut = piece.used && !whole && piece.drawnFrame != g_riddenFrame;

    // The pieces left out: each bone by its rest position, from whichever of this frame's draws has it.
    // (Tests: MXCAM_TEST_NO_KEPT_PIECES - not these, to see the ones drawn along on their own.)
    static const bool noKept = GetEnvironmentVariableA("MXCAM_TEST_NO_KEPT_PIECES", nullptr, 0) > 0;
    const double same = 1e-3 * u;
    for (KeptRiderPiece& piece : g_riderPieces) {
        if (!piece.used || piece.drawnFrame == g_riddenFrame || whole || noKept)
            continue;
        if (g_deferredCasters.size() >= 8192)
            break;
        CasterBones bones;
        bones.count = piece.count;
        int model = -1;
        bool all = true;
        for (int b = 0; b < piece.count && all; ++b) {
            const GLfloat* c = piece.centre + b * 3;
            bool found = false;
            for (size_t i = 0; i < mine.size() && !found; ++i) {
                const CasterBones& from = mine[i]->bones;
                for (int k = 0; k < from.count && !found; ++k) {
                    const GLfloat* o = from.centre + k * 3;
                    if (std::fabs(o[0] - c[0]) + std::fabs(o[1] - c[1]) + std::fabs(o[2] - c[2]) > same)
                        continue;
                    found = true;
                    std::copy(o, o + 3, bones.centre + b * 3);
                    std::copy(from.position + k * 3, from.position + k * 3 + 3, bones.position + b * 3);
                    std::copy(from.rotation + k * 9, from.rotation + k * 9 + 9, bones.rotation + b * 9);
                    bones.transposed = from.transposed;
                    if (model < 0)
                        model = static_cast<int>(i);
                }
            }
            all = found;
        }
        if (!all) {
            if (!piece.loggedUnmatched && g_riddenLogs < 20) {
                piece.loggedUnmatched = true;
                ++g_riddenLogs;
                Log("postfx: shadow map: a piece of your rider the game doesn't draw here (%d bones, %d indices) uses bones "
                    "the game doesn't send here; it casts no shadow",
                    piece.count, piece.caster.draw.count);
            }
            continue;
        }
        // Drawn like the piece whose bones it took (riders: the bare view), in the eye space the
        // frame is drawn from.
        double eye[16];
        Mul4(own.rendered, models[static_cast<size_t>(model)].data(), eye);
        float viewModel[16];
        for (int i = 0; i < 16; ++i)
            viewModel[i] = static_cast<float>(eye[i]);
        DeferredCaster c = piece.caster;
        c.moving = true;
        if (!postfx::ShadowMatrices(viewModel, nullptr, c.lightModelview, &c.cascades))
            continue;
        c.bones = static_cast<int>(g_casterBones.size());
        g_casterBones.push_back(bones);
        g_deferredCasters.push_back(c);
        postfx::NoteRiderPartCast(true);
        if (!piece.loggedCast && g_riddenLogs < 20) {
            piece.loggedCast = true;
            ++g_riddenLogs;
            Log("postfx: shadow map: a piece of your rider the game doesn't draw here casts its shadow anyway, with your "
                "rider's bones (program %u, %d bones, %d indices)",
                piece.caster.program, piece.count, piece.caster.draw.count);
        }
    }
}

// Your wheels: a wheel the game drew this frame has its draw call kept (found among the rigid draws
// near the camera by its u_modelview); one it didn't draw is cast from the kept call, in its place
// on your bike, with the held-back casters. (A wheel never drawn this session, your rear one in
// first person, gets a shape of postfx's own instead.)
void KeepOrCastWheels()
{
    static const char* const kWheelName[2] = { "rear", "front" };
    for (int i = 1; i >= 0; --i) {
        unsigned program = 0;
        float viewModel[16];
        const postfx::WheelCast cast = postfx::OwnWheelCast(i, &program, viewModel);
        KeptWheel& kept = g_keptWheels[i];
        if (cast == postfx::WheelCast::Drawn) {
            for (const NearDraw& candidate : g_nearDraws) {
                if (candidate.caster.program != program || !std::equal(candidate.raw, candidate.raw + 16, viewModel))
                    continue;
                kept.caster = candidate.caster;
                const auto buffers = g_vaoArrayBuffers.find(candidate.caster.vao);
                kept.buffers = buffers != g_vaoArrayBuffers.end() ? buffers->second : std::vector<GLuint>{};
                if (candidate.caster.elementBuffer)
                    kept.buffers.push_back(candidate.caster.elementBuffer);
                kept.valid = true;
                if (!kept.loggedKept) {
                    kept.loggedKept = true;
                    Log("postfx: shadow map: kept your %s wheel's draw call (program %u), for when the game doesn't draw it",
                        kWheelName[i], program);
                }
                break;
            }
        }
        // (Its kept call is never cast in its place: placed from where it was learnt on your bike it
        // could sit off the real one, two front tires in your shadow. A stand-in shape of postfx's
        // covers a wheel the game doesn't draw.)
        // The game drew that call near you this frame: the wheel is drawn (and casts its own shadow),
        // whatever the wheel tracker made of it, so no stand-in tire goes beside it. (The tracker
        // letting go of your front wheel a moment, in first person where the game always draws it,
        // put a second front tire in your shadow.)
        if (!kept.valid)
            continue;
        postfx::OwnAnchors own;
        if (!postfx::GetOwnAnchors(own))
            continue;
        double eye[3];
        for (int r = 0; r < 3; ++r)
            eye[r] = own.raw[r] * own.riderPosition[0] + own.raw[4 + r] * own.riderPosition[1] +
                     own.raw[8 + r] * own.riderPosition[2] + own.raw[12 + r];
        const double reach = 3.0 * own.unitsPerMetre;
        for (const NearDraw& d : g_nearDraws) {
            if (!SameDrawCall(d.caster, kept.caster))
                continue;
            const double dx = d.raw[12] - eye[0], dy = d.raw[13] - eye[1], dz = d.raw[14] - eye[2];
            if (dx * dx + dy * dy + dz * dz < reach * reach) {
                postfx::NoteWheelDrawnByGame(i);
                break;
            }
        }
    }
}

}  // namespace

void NoteBlendFunc(bool adding)
{
    g_adding = adding;
}

void NoteTexturesDeleted(int n, const unsigned int* textures)
{
    if (textures && !g_pictureKinds.empty())
        for (int i = 0; i < n; ++i)
            g_pictureKinds.erase(textures[i]);
    if (textures && !g_hudPictures.empty())
        for (int i = 0; i < n; ++i)
            g_hudPictures.erase(textures[i]);
    if (g_hazeTextures.empty() || !textures)
        return;
    for (int i = 0; i < n; ++i)
        for (auto it = g_hazeTextures.begin(); it != g_hazeTextures.end();)
            it = static_cast<GLuint>(*it >> 32) == textures[i] ? g_hazeTextures.erase(it) : std::next(it);
}

void NoteDepthMask(bool on)
{
    g_depthWrites = on;
}

void NoteCapability(unsigned int capability, bool on)
{
    if (capability == GL_BLEND)
        g_blending = on;
    else if (capability == GL_CULL_FACE)
        g_cullFace = on;
}

void NoteBindTexture(unsigned int target, unsigned int texture)
{
    if (target == GL_TEXTURE_2D && g_activeUnit >= 0 && g_activeUnit < 16)
        g_boundTextures[g_activeUnit] = texture;
}

void DiscardShadowCasters()
{
    g_deferredCasters.clear();
    ClearUniformSnaps();
    g_nearDraws.clear();
    g_riderDraws.clear();
    g_casterBones.clear();
}

// The held-back casters drawn: all of them into this frame's map (All); or, the scenery's shadows kept
// (postfx ShadowCache), the scenery into the kept map (Kept), then what moves into this frame's (Moving).
enum class CastPass { All, Kept, Moving };
void ReplayCasters(CastPass pass)
{
    const PFN_UniformMatrix4fv upload = real_glUniformMatrix4fv ? real_glUniformMatrix4fv : real_glUniformMatrix4fvARB;
    static PFN_EnableDisable enable = nullptr, disable = nullptr;
    static PFN_BindTexture bindTexture = nullptr;
    if (!enable) {
        enable = reinterpret_cast<PFN_EnableDisable>(GetRealGLFunction("glEnable"));
        disable = reinterpret_cast<PFN_EnableDisable>(GetRealGLFunction("glDisable"));
        bindTexture = reinterpret_cast<PFN_BindTexture>(GetRealGLFunction("glBindTexture"));
    }
    if (!real_glIsEnabled)
        real_glIsEnabled = reinterpret_cast<PFN_IsEnabled>(GetRealGLFunction("glIsEnabled"));
    if (!real_glDrawElements)
        real_glDrawElements = reinterpret_cast<PFN_DrawElements>(GetRealGLFunction("glDrawElements"));
    if (!real_glDrawArrays)
        real_glDrawArrays = reinterpret_cast<PFN_DrawArrays>(GetRealGLFunction("glDrawArrays"));
    if (!upload || !real_glUseProgram || !real_glBindVertexArray || !real_glActiveTexture || !enable || !disable ||
        !bindTexture || !real_glIsEnabled || !(pass == CastPass::Kept ? postfx::BeginStaticShadowDraw() : postfx::BeginShadowDraw())) {
        if (pass != CastPass::Kept) {
            g_deferredCasters.clear();
            ClearUniformSnaps();
            g_casterBones.clear();
        }
        return;
    }
    // (For the log: fixed-function state the game left on that the held-back casters are drawn with -
    // logged whenever it changes, a few times a session, to tell a lobby's from a single race's.)
    {
        if (!real_glGetIntegerv)
            real_glGetIntegerv = reinterpret_cast<PFN_GetIntegerv>(GetRealGLFunction("glGetIntegerv"));
        static PFN_GetFloatv getFloat = reinterpret_cast<PFN_GetFloatv>(GetRealGLFunction("glGetFloatv"));
        static int logged = 0;
        static char last[192] = "";
        if (real_glGetIntegerv && getFloat && logged < 12) {
            GLint profile = 0, alphaFunc = 0;
            real_glGetIntegerv(0x9126, &profile);  // GL_CONTEXT_PROFILE_MASK (0 before 3.2: compatibility)
            const bool compatibility = (profile & 1) == 0;
            GLfloat alphaRef = 0, offset[2] = {};
            const bool alphaTest = compatibility && real_glIsEnabled(GL_ALPHA_TEST) != GL_FALSE;
            if (alphaTest) {
                real_glGetIntegerv(GL_ALPHA_TEST_FUNC, &alphaFunc);
                getFloat(GL_ALPHA_TEST_REF, &alphaRef);
            }
            const bool polygonOffset = real_glIsEnabled(GL_POLYGON_OFFSET_FILL) != GL_FALSE;
            getFloat(GL_POLYGON_OFFSET_FACTOR, &offset[0]);
            getFloat(GL_POLYGON_OFFSET_UNITS, &offset[1]);
            char now[192];
            snprintf(now, sizeof now, "alpha test %s (func 0x%X ref %.2f), polygon offset %s (%.1f %.1f), discard %d, clip %d, "
                     "alpha to coverage %d, depth clamp %d",
                     alphaTest ? "ON" : "off", alphaFunc, alphaRef, polygonOffset ? "ON" : "off", offset[0], offset[1],
                     real_glIsEnabled(0x8C89) != GL_FALSE, real_glIsEnabled(0x3000) != GL_FALSE,
                     real_glIsEnabled(0x809E) != GL_FALSE, real_glIsEnabled(0x864F) != GL_FALSE);
            if (strcmp(now, last) != 0) {
                strcpy_s(last, now);
                ++logged;
                Log("postfx: shadow map: the held-back casters are drawn with %s (%zu of them)", now, g_deferredCasters.size());
            }
        }
    }
    // Both faces: the nearest surface to the sun is the same either way, and two-sided leaves cast.
    const bool cull = real_glIsEnabled(GL_CULL_FACE) != GL_FALSE;
    disable(GL_CULL_FACE);
    GLuint program = 0, vao = 0;
    GLuint bound[kTrackedUnits];
    for (int u = 0; u < kTrackedUnits; ++u)
        bound[u] = g_boundTextures[u];
    std::vector<GLuint> touched, boned;  // programs used; those given bones of ours
    std::vector<GLuint> rigid;           // skinned programs holding the rigid draws' bone now (see below)
    // Each program's uniforms as GL holds them while the casters are drawn (from the game's, as
    // each program is first used): what a caster's own differ from is uploaded.
    std::unordered_map<GLuint, std::vector<UniformSlot>> uniformsNow;
    const auto UploadSlot = [](GLint location, const UniformSlot& slot) {
        switch (slot.kind) {
        case 1: if (real_glUniform1i) real_glUniform1i(location, slot.i); break;
        case 2: if (real_glUniform1f) real_glUniform1f(location, slot.v[0]); break;
        case 3: if (real_glUniform2fv) real_glUniform2fv(location, 1, slot.v); break;
        case 4: if (real_glUniform3fv) real_glUniform3fv(location, 1, slot.v); break;
        case 5: if (real_glUniform4fv) real_glUniform4fv(location, 1, slot.v); break;
        default: break;
        }
    };
    // (The bones and their count are a skinned program's own business, below.)
    const auto BoneLocation = [](const SkinnedProgram* skin, GLint location) {
        return skin && (location == skin->centreLoc || location == skin->positionLoc || location == skin->rotationLoc ||
                        location == skin->countLoc);
    };
    GLfloat attribNow[kConstAttribs][4];  // the constant attributes as they stand (the game's, then ours)
    std::copy(&g_constAttrib[0][0], &g_constAttrib[0][0] + kConstAttribs * 4, &attribNow[0][0]);
    // (Per program: the uniform snapshot last put in place, and the cascade whose projection it holds -
    // the same again is nothing to upload: most casters in a row share both.)
    struct ProgramNow { GLuint program; int snapshot; int cascade; GLint projectionLoc; };
    std::vector<ProgramNow> programNow;
    const auto NowOf = [&programNow](GLuint p) -> ProgramNow& {
        for (ProgramNow& n : programNow)
            if (n.program == p)
                return n;
        programNow.push_back(ProgramNow{ p, -1, -1, -1 });
        return programNow.back();
    };
    static const bool everyUpload = GetEnvironmentVariableA("MXCAM_TEST_EVERY_UPLOAD", nullptr, 0) > 0;  // (tests: as before)
    // Cascade by cascade (each a tile of the shadow map), each caster into those it reaches.
    // (The scenery's shadows kept: the scenery only into the cascades drawn anew, into the kept map; then
    // what moves into this frame's - and the scenery too there, for those, if it was started first.)
    const unsigned refresh = postfx::ShadowCacheRefresh();
    const bool early = postfx::ShadowCacheLiveEarly();
    for (int cascade = 0; cascade < postfx::ShadowCascades(); ++cascade) {
    if (pass == CastPass::Kept && !(refresh & (1u << cascade)))
        continue;
    if (pass == CastPass::Kept)
        g_keptDrawn[cascade] = g_frameNumber;
    float cascadeProjection[16];
    postfx::UseShadowCascade(cascade, cascadeProjection);
    for (const DeferredCaster& c : g_deferredCasters) {
        if (!(c.cascades & (1u << cascade)))
            continue;
        if (pass == CastPass::Kept && (c.moving || (c.kept && !c.kept->still)))
            continue;
        if (pass == CastPass::Moving && !c.moving && !(early && (refresh & (1u << cascade))) &&
            (!c.kept || (g_keptDrawn[cascade] != 0 && c.kept->in[cascade] == g_keptDrawn[cascade])))
            continue;  // (the kept map has it, and this frame's started as a copy of that)
        // (Counted once each, in the first cascade it's drawn into: the far ones are in none of the
        // near cascades.)
        const bool first = (c.cascades & ((1u << cascade) - 1)) == 0;
        const auto element = g_elementBuffers.find(c.vao);
        if (c.draw.kind != DrawCall::Arrays && (element == g_elementBuffers.end() || element->second != c.elementBuffer)) {
            if (first)
                postfx::NoteReplay(c.bones >= 0, 1);
            continue;  // its vertex array was given other indices since: skip it
        }
        if (c.program != program) {
            real_glUseProgram(c.program);
            program = c.program;
            if (std::find(touched.begin(), touched.end(), program) == touched.end()) {
                touched.push_back(program);
                ShadowPassFlag(program, true);  // (the bike shader: its cut-out test only, in the shadow map)
                NoUntuckOnCast(program);
            }
        }
        if (c.vao != vao) {
            real_glBindVertexArray(c.vao);
            vao = c.vao;
        }
        for (int u = 0; u < kTrackedUnits; ++u) {
            if (bound[u] != c.textures[u]) {
                real_glActiveTexture(kTexture0Unit + u);
                bindTexture(GL_TEXTURE_2D, c.textures[u]);
                bound[u] = c.textures[u];
            }
        }
        ProgramNow& state = NowOf(c.program);
        if (c.uniforms >= 0 && c.uniforms < static_cast<int>(g_uniformSnaps.size()) &&
            g_uniformSnaps[static_cast<size_t>(c.uniforms)].program == c.program && (everyUpload || state.snapshot != c.uniforms)) {
            state.snapshot = c.uniforms;
            auto at = uniformsNow.find(c.program);
            if (at == uniformsNow.end())
                at = uniformsNow.emplace(c.program, g_programUniforms[c.program].now).first;
            std::vector<UniformSlot>& now = at->second;
            const SkinnedProgram* own = FindSkinned(c.program);
            for (const auto& [location, slot] : g_uniformSnaps[static_cast<size_t>(c.uniforms)].slots) {
                if (location == c.modelviewLoc || location == c.projectionLoc || BoneLocation(own, location))
                    continue;
                if (now.size() <= static_cast<size_t>(location))
                    now.resize(static_cast<size_t>(location) + 1);
                if (now[static_cast<size_t>(location)] == slot)
                    continue;
                UploadSlot(location, slot);
                now[static_cast<size_t>(location)] = slot;
                static int logged = 0;
                static std::vector<unsigned long long> seen;
                const unsigned long long key = UniformKey(c.program, location);
                if (logged < 10 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
                    seen.push_back(key);
                    ++logged;
                    Log("postfx: shadow map: '%s' (program %u) put back for the held-back casters drawn with it (the game "
                        "had changed it before they were drawn again)", UniformName(c.program, location).c_str(), c.program);
                }
            }
        }
        upload(c.modelviewLoc, 1, GL_FALSE, c.lightModelview);
        if (everyUpload || state.cascade != cascade || state.projectionLoc != c.projectionLoc) {
            upload(c.projectionLoc, 1, GL_FALSE, cascadeProjection);
            state.cascade = cascade;
            state.projectionLoc = c.projectionLoc;
        }
        const SkinnedProgram* skin = c.bones >= 0 ? FindSkinned(c.program) : nullptr;
        if (skin && static_cast<size_t>(c.bones) < g_casterBones.size()) {
            const CasterBones& b = g_casterBones[static_cast<size_t>(c.bones)];
            UploadSkinnedVectors(skin->centreLoc, b.count, b.centre, skin->positionArb);
            UploadSkinnedVectors(skin->positionLoc, b.count, b.position, skin->positionArb);
            UploadSkinnedRotations(skin->rotationLoc, b.count, b.transposed, b.rotation, skin->rotationArb);
            if (real_glUniform1i)
                real_glUniform1i(skin->countLoc, b.count);
            if (std::find(boned.begin(), boned.end(), c.program) == boned.end())
                boned.push_back(c.program);
            rigid.erase(std::remove(rigid.begin(), rigid.end(), c.program), rigid.end());
        } else if (c.bones >= 0) {
            if (first)
                postfx::NoteReplay(true, 3);
            continue;
        } else if (c.boneCountLoc >= 0 && real_glUniform1i) {
            // A rigid draw of the riders' program (a bike's parts, a helmet): the game draws it with no
            // bones counted and one bone at the origin. Replayed here after the riders, the program
            // still held a rider's bones, and the part was moved by one of them - into nowhere: your
            // bike cast no shadow (every bike's held-back parts, ShadowBatch=1; drawn straight away,
            // ShadowBatch=0, it did). That bone again first, as the game had it.
            real_glUniform1i(c.boneCountLoc, 0);
            if (std::find(rigid.begin(), rigid.end(), c.program) == rigid.end()) {
                if (const SkinnedProgram* own = FindSkinned(c.program)) {
                    static const GLfloat kZero[3] = { 0, 0, 0 }, kIdentity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
                    if (own->centreLoc >= 0)
                        UploadSkinnedVectors(own->centreLoc, 1, kZero, own->positionArb);
                    if (own->positionLoc >= 0)
                        UploadSkinnedVectors(own->positionLoc, 1, kZero, own->positionArb);
                    if (own->rotationLoc >= 0)
                        UploadSkinnedRotations(own->rotationLoc, 1, false, kIdentity, own->rotationArb);
                    rigid.push_back(c.program);
                    if (std::find(boned.begin(), boned.end(), c.program) == boned.end())
                        boned.push_back(c.program);  // (its bones put back as the game had them, after)
                }
            }
        }
        if (first)
            postfx::NoteReplay(c.bones >= 0, g_vaoGeneration[c.vao] != c.vaoGen ? 2 : 0);
        if (real_glVertexAttrib4f) {
            for (int k = 0; k < kConstAttribs; ++k) {
                if (!(c.attribSet & (1u << k)))
                    continue;
                if (!std::equal(c.attrib[k], c.attrib[k] + 4, attribNow[k])) {
                    real_glVertexAttrib4f(static_cast<GLuint>(k), c.attrib[k][0], c.attrib[k][1], c.attrib[k][2], c.attrib[k][3]);
                    std::copy(c.attrib[k], c.attrib[k] + 4, attribNow[k]);
                }
            }
        }
        Replay(c.draw);
        if (pass == CastPass::Kept && c.kept)
            c.kept->in[cascade] = g_keptDrawn[cascade];
        postfx::NoteFlushIndices(cascade, c.draw.count);
    }
    }  // (each cascade)
    if (g_logHeavyCasters) {
        // (For the F11 trace: which held-back casters cost the shadow map the most - their indices times
        // the cascades they go into - and where: how far off in the sun's view, in metres.)
        g_logHeavyCasters = false;
        std::vector<std::pair<long long, size_t>> heavy;
        long long total = 0;
        for (size_t i = 0; i < g_deferredCasters.size(); ++i) {
            const DeferredCaster& c = g_deferredCasters[i];
            int n = 0;
            for (unsigned m = c.cascades; m; m &= m - 1)
                ++n;
            const long long w = static_cast<long long>(c.draw.count) * n;
            total += w;
            heavy.emplace_back(w, i);
        }
        std::sort(heavy.begin(), heavy.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        Log("trace: shadow map this frame: %zu held-back casters, %lld indices drawn in all (cascades counted)", g_deferredCasters.size(),
            total);
        size_t moving = 0, coming = 0;  // (coming: scenery not in all of its cascades of the kept map yet)
        for (const DeferredCaster& c : g_deferredCasters) {
            moving += c.moving ? 1 : 0;
            bool all = true;
            for (int k = 0; k < 4 && c.kept; ++k)
                all = all && (!(c.cascades & (1u << k)) || c.kept->in[k] == g_keptDrawn[k]);
            coming += all ? 0 : 1;
        }
        Log("trace: shadow map: the scenery's shadows kept %s: %zu of them scenery (%zu not all in it yet: drawn), %zu moving (drawn every frame); cascades drawn "
            "anew this frame %s%s%s%s%s", postfx::ShadowCacheOn() ? "(on)" : "(off: all drawn every frame)",
            g_deferredCasters.size() - moving, coming, moving, refresh & 1 ? "0" : "", refresh & 2 ? "1" : "", refresh & 4 ? "2" : "",
            refresh & 8 ? "3" : "", early ? " (this frame's map started first: the scenery drawn into it too)" : "");
        for (size_t k = 0; k < heavy.size() && k < 10; ++k) {
            const DeferredCaster& c = g_deferredCasters[heavy[k].second];
            const float* t = c.lightModelview;
            Log("trace:   %lld indices (%d each, cascades %s%s%s%s) program %u, vertex array %u, %s, its origin %.0f m from you in the sun's view (a mesh placed in world space: the track's origin)",
                heavy[k].first, c.draw.count, c.cascades & 1 ? "0" : "", c.cascades & 2 ? "1" : "", c.cascades & 4 ? "2" : "",
                c.cascades & 8 ? "3" : "", c.program, c.vao, c.bones >= 0 ? "a rider (skinned)" : "rigid",
                std::sqrt(t[12] * t[12] + t[13] * t[13]) / 3.2808);
        }
    }
    // The constant attributes as the game left them.
    if (real_glVertexAttrib4f) {
        for (int k = 0; k < kConstAttribs; ++k) {
            if (!(g_constAttribSet & (1u << k)))
                continue;
            if (!std::equal(g_constAttrib[k], g_constAttrib[k] + 4, attribNow[k]))
                real_glVertexAttrib4f(static_cast<GLuint>(k), g_constAttrib[k][0], g_constAttrib[k][1], g_constAttrib[k][2],
                                      g_constAttrib[k][3]);
        }
    }
    // Back as the game left it: each program's own matrices, its program, arrays and textures.
    for (GLuint p : touched) {
        real_glUseProgram(p);
        ShadowPassFlag(p, false);
        // Its other uniforms as the game left them (those a caster's own changed).
        if (const auto at = uniformsNow.find(p); at != uniformsNow.end()) {
            const ProgramUniforms& game = g_programUniforms[p];
            const SkinnedProgram* own = FindSkinned(p);
            for (GLint location : game.used) {
                const size_t l = static_cast<size_t>(location);
                if (l >= game.now.size() || l >= at->second.size() || game.now[l].kind == 0 || BoneLocation(own, location))
                    continue;
                if (at->second[l] != game.now[l])
                    UploadSlot(location, game.now[l]);
            }
        }
        const auto mv = g_programModelview.find(p);
        if (mv != g_programModelview.end() && mv->second.location >= 0)
            upload(mv->second.location, 1, GL_FALSE, mv->second.uploaded);
        const auto projection = g_programProjection.find(p);
        if (projection != g_programProjection.end() && projection->second.location >= 0)
            upload(projection->second.location, 1, GL_FALSE, projection->second.value);
        const SkinnedProgram* skin = FindSkinned(p);
        if (skin && skin->positionLoc >= 0 && skin->countLoc >= 0 && real_glUniform1i)
            real_glUniform1i(skin->countLoc, skin->bones);  // the game's bone count again
        if (skin && std::find(boned.begin(), boned.end(), p) != boned.end()) {
            // Its bones as they were: the game's, or ours with your torso hidden.
            if (skin->centres > 0)
                UploadSkinnedVectors(skin->centreLoc, skin->centres, skin->centre, skin->positionArb);
            if (skin->positions > 0)
                UploadSkinnedVectors(skin->positionLoc, skin->positions,
                                     skin->positionEdited ? skin->hiddenPosition : skin->position, skin->positionArb);
            if (skin->rotations > 0)
                UploadSkinnedRotations(skin->rotationLoc, skin->rotations, skin->transposed,
                                       skin->rotationEdited ? skin->hiddenRotation : skin->rotation, skin->rotationArb);
        }
    }
    real_glUseProgram(g_program);
    real_glBindVertexArray(g_vao);
    for (int u = 0; u < kTrackedUnits; ++u) {
        if (bound[u] != g_boundTextures[u]) {
            real_glActiveTexture(kTexture0Unit + u);
            bindTexture(GL_TEXTURE_2D, g_boundTextures[u]);
        }
    }
    real_glActiveTexture(kTexture0Unit + static_cast<GLenum>(g_activeUnit));
    if (cull)
        enable(GL_CULL_FACE);
    if (pass == CastPass::Kept)
        postfx::EndStaticShadowDraw();
    else
        postfx::EndShadowDraw();
}

void FlushShadowCasters()
{
    // The scenery's shadows kept (postfx ShadowCache): the scenery first, into its own map (the cascades
    // drawn anew this frame), before anything goes into this frame's map - that starts as a copy of it.
    if (!g_deferredCasters.empty() && postfx::ShadowCacheRefresh() != 0)
        ReplayCasters(CastPass::Kept);
    KeepOrCastWheels();  // (the frame already counts as applied here: ShadowMatrices says if the map is on)
    {
        postfx::OwnAnchors own;
        const bool haveOwn = postfx::GetOwnAnchors(own);
        if (haveOwn) {
            UpdateRiddenParts(own);
            if (GetConfig().shadowBikes)  // (Bike & rider shadows off: nothing of your rider cast)
                CastRiderPieces(own);
        }
        DrawWheelMasks(haveOwn ? &own : nullptr);
    }
    g_nearDraws.clear();
    g_riderDraws.clear();
    if (g_deferredCasters.empty()) {
        g_casterBones.clear();
        return;
    }
    ReplayCasters(postfx::ShadowCacheOn() ? CastPass::Moving : CastPass::All);
    ForgetKeptPieces();
    if (!g_loggedShadowBatch) {
        g_loggedShadowBatch = true;
        Log("postfx: shadow map: %d objects drawn together, %d one at a time (riders, bikes, streamed geometry)",
            static_cast<int>(g_deferredCasters.size()), g_castAtOnce);
    }
    g_deferredCasters.clear();
    ClearUniformSnaps();
    g_casterBones.clear();
}

// A see-through draw kept to be drawn again for its depth (FlushSeeThroughDepth). Not one with bones
// (the riders' program draws the scenery too: its rigid draws are fine, as for the shadow map), nor
// one whose buffers are rewritten as it goes (the game's dust): those keep the haze of what's behind.
// A streamed see-through draw that's all of it short (under kShortSeeMetres tall: a spectator, a flagger -
// trees stand taller) and not right beside you (all of it over kFarSeeMetres from the camera at its nearest:
// a small see-through bush beside the track keeps its own depth, or it took the ground's look), measured from
// what the game handed over for it (g_streamCopies; its indices from there too, or read back once if they
// don't change). Anything not measurable: false. (Tests: MXCAM_TEST_NO_FAR_SEE - every one drawn again.)
// (50 m at first: the crowd within it, drawn again in four goes a frame, still cost ~14 fps at a track's
// stands - the user: "get rid of the depth treatment for all spectator crowd".)
constexpr double kFarSeeMetres = 15.0, kShortSeeMetres = 3.0;
// (Only with more of them than this in a frame: a crowd. A few are drawn again.)
constexpr int kCrowdDraws = 64;
// One with a triangle bigger than any tree's (over kHugeSeeMetres along a side): a supercross stadium's
// haze - a sheet across the whole arena, a grey ~7% over everything behind it; a layer of it lying over the
// floor - or a light's glow, not a thing standing in front: not drawn again, so the ground behind keeps its
// look under it. (Drawn again, the dirt behind it was moved 2 to 10 steps by the haze, across the "seen
// through" line here and there: the game's own ground showed through in blotches - the user's "glitch".)
// A triangle's size, not the draw's: a track's trees are drawn many to a draw, its box hundreds of metres
// across - taken for haze, the trees went invisible (the ground's look over them). Once a piece of haze,
// the same piece (texture, program, indices) down to half the size: pieces drawn afresh each frame at
// changing sizes flickered across the line.
constexpr double kHugeSeeMetres = 40.0;
// The haze's pictures (its program and texture, once one of its draws is over kHugeSeeMetres): every draw
// of them is haze, whatever its size. (The game draws the haze afresh each frame in pieces of changing
// size: a piece under the size some frames was drawn again, and the ground behind it flickered between
// its own look and the game's.) Forgotten when the game deletes the texture (another track's could reuse
// the name for a tree's).
// (g_hazeTextures: with the blend state, near the top.)
// (F11: why the see-through draws asked about were drawn again or not, over the last whole frame - see
// LogSeeThroughNeighbours. The heights in metres of the ones too tall: up to 6, up to 15, more.)
enum SeeWhy { kSeeOff, kSeeNoCopy, kSeeNoIndices, kSeeOutside, kSeeNoView, kSeeNear, kSeeTall, kSeeLeftOut, kSeeHuge, kSeeWhys };
struct SeeStats {
    int why[kSeeWhys] = {}, remembered = 0, measured = 0, tall[3] = {};
    int farShort = 0;  // small and far off (kFarSeeMetres): left out only when the frame before had over kCrowdDraws
    long long indices = 0;  // (of the tall ones, in all)
};
SeeStats g_seeStats, g_seeStatsLast;
unsigned g_seeStatsFrame = 0;
void NoteSee(int why)
{
    if (g_seeStatsFrame != g_frameNumber) {
        g_seeStatsLast = g_seeStats;
        g_seeStats = SeeStats{};
        g_seeStatsFrame = g_frameNumber;
    }
    ++g_seeStats.why[why];
}
bool FarAndShortSeeThrough(const DrawCall& draw, const GLfloat m[16])
{
    static const bool off = GetEnvironmentVariableA("MXCAM_TEST_NO_FAR_SEE", nullptr, 0) > 0;
    if (off || draw.count <= 0 || draw.count > 65536)
        return NoteSee(kSeeOff), false;
    // (Asked for every see-through draw - a crowd's thousands a frame, all from the same program and
    // vertex array: what's looked up for those is kept while they stay the same, and the view's once a
    // frame. Looked up afresh for each, this cost about as much as it saved.)
    struct Source {
        GLuint program = 0, vao = 0;
        unsigned vaoEpoch = 0, bufferEpoch = 0, copiesEpoch = 0;
        const unsigned* vaoEpochAt = nullptr;
        AttribPointer a;
        const StreamCopy* vertices = nullptr;  // (null: not something streamed: not measured)
        GLuint elements = 0;
        const StreamCopy* elementCopy = nullptr;
    };
    static Source src;
    if (!(src.vaoEpochAt && src.program == g_program && src.vao == g_vao && src.vaoEpoch == *src.vaoEpochAt &&
          src.bufferEpoch == g_bufferEpoch && src.copiesEpoch == g_streamCopiesEpoch)) {
        using PFN_GetAttribLocationFn = GLint(APIENTRY*)(GLuint program, const char* name);
        static PFN_GetAttribLocationFn attribLocation =
            reinterpret_cast<PFN_GetAttribLocationFn>(GetRealGLFunction("glGetAttribLocation"));
        static std::unordered_map<GLuint, GLint> positionOf;  // program -> its vattr_position
        auto position = positionOf.find(g_program);
        if (position == positionOf.end()) {
            const GLint location = attribLocation ? attribLocation(g_program, "vattr_position") : -1;
            position = positionOf.emplace(g_program, location >= 0 ? location : 0).first;
        }
        src = Source{};
        src.program = g_program;
        src.vao = g_vao;
        src.vaoEpochAt = &g_vaoEpoch[g_vao];
        src.vaoEpoch = *src.vaoEpochAt;
        src.bufferEpoch = g_bufferEpoch;
        src.copiesEpoch = g_streamCopiesEpoch;
        const auto pointer = g_vaoAttribs.find(static_cast<unsigned long long>(g_vao) << 4 | static_cast<unsigned>(position->second));
        if (pointer != g_vaoAttribs.end() && pointer->second.buffer != 0 && pointer->second.type == GL_FLOAT && pointer->second.size >= 3) {
            src.a = pointer->second;
            const auto vertices = g_streamCopies.find(src.a.buffer);
            src.vertices = vertices != g_streamCopies.end() ? &vertices->second : nullptr;
        }
        const auto element = g_elementBuffers.find(g_vao);
        src.elements = element != g_elementBuffers.end() ? element->second : 0;
        if (src.elements) {
            const auto copy = g_streamCopies.find(src.elements);
            src.elementCopy = copy != g_streamCopies.end() ? &copy->second : nullptr;
        }
    }
    if (!src.vertices || src.vertices->known[0] == src.vertices->known[1])
        return NoteSee(kSeeNoCopy), false;
    const StreamCopy& v = *src.vertices;
    const AttribPointer& a = src.a;
    const size_t stride = a.stride > 0 ? static_cast<size_t>(a.stride) : static_cast<size_t>(a.size) * 4;
    // Its indices (an indexed draw): what the game handed over, or read back once if they don't change.
    const std::vector<unsigned char>* indices = nullptr;
    size_t width = 0, start = 0;
    if (draw.kind != DrawCall::Arrays) {
        if (!src.elements)
            return NoteSee(kSeeNoIndices), false;
        size_t known[2] = { 0, 0 };
        if (src.elementCopy) {
            indices = &src.elementCopy->bytes;
            known[0] = src.elementCopy->known[0];
            known[1] = src.elementCopy->known[1];
        } else if (!Streamed(src.elements)) {
            indices = BufferContents(src.elements);  // (indices that don't change: read back once)
            known[1] = indices ? indices->size() : 0;
        }
        if (!indices)
            return NoteSee(kSeeNoIndices), false;
        width = draw.type == GL_UNSIGNED_BYTE ? 1 : draw.type == GL_UNSIGNED_SHORT ? 2 : draw.type == GL_UNSIGNED_INT ? 4 : 0;
        if (width == 0)
            return false;
        start = reinterpret_cast<uintptr_t>(draw.indices);
        if (start < known[0] || start + static_cast<size_t>(draw.count) * width > known[1])
            return NoteSee(kSeeNoIndices), false;
    }
    const auto IndexAt = [&](int i) -> size_t {
        if (!indices)
            return static_cast<size_t>(draw.first) + static_cast<size_t>(i);
        const size_t at = start + static_cast<size_t>(i) * width;
        if (width == 1)
            return (*indices)[at];
        if (width == 2)
            return static_cast<size_t>((*indices)[at]) | static_cast<size_t>((*indices)[at + 1]) << 8;
        unsigned index = 0;
        std::memcpy(&index, indices->data() + at, 4);
        return index;
    };
    const auto VertexAt = [&](size_t index, float p[3]) {
        const size_t at = a.offset + index * stride;
        if (at < v.known[0] || at + 12 > v.known[1])
            return false;
        std::memcpy(p, v.bytes.data() + at, 12);
        return true;
    };
    float first[3];
    if (!VertexAt(IndexAt(0), first))
        return NoteSee(kSeeOutside), false;
    // Its box in its own space: remembered from the last time this same draw call was measured, while its
    // first vertex is still where it was (a crowd stands still: the game hands over the same people every
    // frame) - measured again otherwise. (Each measured afresh, a crowd's thousands of small models cost
    // ~0.6 ms a frame. Tests: MXCAM_TEST_NO_SEE_MEMO - every one measured afresh, as before.)
    struct Remembered {
        GLuint program = 0, vao = 0, buffer = 0, texture = 0;
        DrawCall draw;
        float first[3] = {}, lo[3] = {}, hi[3] = {};
        float triangle[3] = {};  // its biggest triangle's size along each of its own axes
    };
    static std::unordered_map<unsigned long long, Remembered> remembered;
    static const bool noMemo = GetEnvironmentVariableA("MXCAM_TEST_NO_SEE_MEMO", nullptr, 0) > 0;
    unsigned long long key = 1469598103934665603ull;
    const auto Mix = [&key](unsigned long long x) { key ^= x + 0x9E3779B97F4A7C15ull + (key << 6) + (key >> 2); };
    Mix(g_program);
    Mix(g_vao);
    Mix(a.buffer);
    Mix(g_boundTextures[0]);
    Mix(static_cast<unsigned long long>(draw.kind) << 32 | draw.mode);
    Mix(static_cast<unsigned long long>(static_cast<unsigned>(draw.count)) << 32 | static_cast<unsigned>(draw.first));
    Mix(reinterpret_cast<uintptr_t>(draw.indices));
    float lo[3], hi[3], triangle[3] = { 0, 0, 0 };
    const auto known = noMemo ? remembered.end() : remembered.find(key);
    if (known != remembered.end() && known->second.program == g_program && known->second.vao == g_vao &&
        known->second.buffer == a.buffer && known->second.texture == g_boundTextures[0] && known->second.draw.kind == draw.kind &&
        known->second.draw.mode == draw.mode && known->second.draw.count == draw.count && known->second.draw.first == draw.first &&
        known->second.draw.indices == draw.indices && std::memcmp(known->second.first, first, sizeof first) == 0) {
        std::copy(known->second.lo, known->second.lo + 3, lo);
        std::copy(known->second.hi, known->second.hi + 3, hi);
        std::copy(known->second.triangle, known->second.triangle + 3, triangle);
        ++g_seeStats.remembered;
    } else {
        ++g_seeStats.measured;
        std::copy(first, first + 3, lo);
        std::copy(first, first + 3, hi);
        // (Its triangles: in threes; a strip's or a fan's from the ones before.)
        float corner[3][3];
        const auto Triangle = [&](const float* x, const float* y, const float* z) {
            for (int k = 0; k < 3; ++k)
                triangle[k] = std::fmax(triangle[k], std::fmax(x[k], std::fmax(y[k], z[k])) - std::fmin(x[k], std::fmin(y[k], z[k])));
        };
        std::copy(first, first + 3, corner[0]);
        float fan[3];
        std::copy(first, first + 3, fan);
        for (int i = 1; i < draw.count; ++i) {
            float p[3];
            if (!VertexAt(IndexAt(i), p))
                return NoteSee(kSeeOutside), false;
            for (int k = 0; k < 3; ++k) {
                lo[k] = std::fmin(lo[k], p[k]);
                hi[k] = std::fmax(hi[k], p[k]);
            }
            if (draw.mode == GL_TRIANGLE_STRIP) {
                if (i >= 2)
                    Triangle(corner[(i - 2) % 3], corner[(i - 1) % 3], p);
                std::copy(p, p + 3, corner[i % 3]);
            } else if (draw.mode == GL_TRIANGLE_FAN) {
                if (i >= 2)
                    Triangle(fan, corner[(i - 1) % 3], p);
                std::copy(p, p + 3, corner[i % 3]);
            } else {
                std::copy(p, p + 3, corner[i % 3]);
                if (i % 3 == 2)
                    Triangle(corner[0], corner[1], corner[2]);
            }
        }
        if (!noMemo) {
            if (remembered.size() > 50000)
                remembered.clear();  // (kept to a few MB: a new track's draws, or one that keeps changing)
            Remembered& r = remembered[key];
            r.program = g_program;
            r.vao = g_vao;
            r.buffer = a.buffer;
            r.texture = g_boundTextures[0];
            r.draw = draw;
            std::copy(first, first + 3, r.first);
            std::copy(lo, lo + 3, r.lo);
            std::copy(hi, hi + 3, r.hi);
            std::copy(triangle, triangle + 3, r.triangle);
        }
    }
    // Its box in eye space (as TooBigToCast), then how far off at its nearest and how tall along the
    // world's up - in the world's units: only with a view turned and evenly scaled, as the game's is.
    // (The view's part once a frame.)
    struct ViewPart {
        unsigned frame = ~0u;
        bool ok = false;
        double scale = 1.0, upEye[3] = {};
    };
    static ViewPart view;
    if (view.frame != g_frameNumber) {
        view = ViewPart{};
        view.frame = g_frameNumber;
        double rendered[16], up[3];
        if (postfx::FrameRenderedView(rendered, up)) {
            double s2[3];
            for (int c = 0; c < 3; ++c)
                s2[c] = rendered[4 * c] * rendered[4 * c] + rendered[4 * c + 1] * rendered[4 * c + 1] + rendered[4 * c + 2] * rendered[4 * c + 2];
            const double most = std::fmax(s2[0], std::fmax(s2[1], s2[2])), least = std::fmin(s2[0], std::fmin(s2[1], s2[2]));
            if (least > 1e-12 && most < least * 1.002) {
                view.ok = true;
                view.scale = std::sqrt(most);
                for (int r = 0; r < 3; ++r)
                    view.upEye[r] = rendered[r] * up[0] + rendered[4 + r] * up[1] + rendered[8 + r] * up[2];
            }
        }
    }
    if (!view.ok)
        return NoteSee(kSeeNoView), false;
    double d2 = 0.0, tall = 0.0;
    for (int r = 0; r < 3; ++r) {
        double middle = m[12 + r], reach = 0.0;
        for (int k = 0; k < 3; ++k) {
            const double mid = 0.5 * (static_cast<double>(lo[k]) + hi[k]), half = 0.5 * (static_cast<double>(hi[k]) - lo[k]);
            middle += m[4 * k + r] * mid;
            reach += std::fabs(m[4 * k + r]) * half;
        }
        const double e = std::fmax(0.0, std::fabs(middle) - reach);
        d2 += e * e;
    }
    for (int k = 0; k < 3; ++k) {
        const double half = 0.5 * (static_cast<double>(hi[k]) - lo[k]);
        tall += 2.0 * std::fabs(m[4 * k] * view.upEye[0] + m[4 * k + 1] * view.upEye[1] + m[4 * k + 2] * view.upEye[2]) * half;
    }
    const double u = 3.2808;  // (game units: feet)
    const double away = kFarSeeMetres * u * view.scale, shortest = kShortSeeMetres * u * view.scale;
    {
        double biggest = 0.0;
        for (int k = 0; k < 3; ++k) {
            const double axis = std::sqrt(double(m[4 * k]) * m[4 * k] + double(m[4 * k + 1]) * m[4 * k + 1] + double(m[4 * k + 2]) * m[4 * k + 2]);
            biggest = std::fmax(biggest, axis * triangle[k]);
        }
        const unsigned long long piece = HazeKey(g_program, g_boundTextures[0], draw.count);
        const bool knownHaze = !g_hazeTextures.empty() && g_hazeTextures.count(piece) != 0;
        if (biggest >= (knownHaze ? 0.5 : 1.0) * kHugeSeeMetres * u * view.scale) {
            if (!knownHaze && g_boundTextures[0] != 0 && g_hazeTextures.size() < 1024)
                g_hazeTextures.insert(piece);
            static int told = 0;
            if (told < 12 && !knownHaze) {
                ++told;
                Log("postfx: a see-through draw with a triangle %.0f m across (all of it %.0f m tall; program %u, texture %u, %d indices): "
                    "haze or a glow, not drawn again - the ground behind it keeps its look", biggest / (u * view.scale),
                    tall / (u * view.scale), g_program, g_boundTextures[0], draw.count);
            }
            return NoteSee(kSeeHuge), true;
        }
    }
    if (tall >= shortest) {
        NoteSee(kSeeTall);
        const double metres = tall / (u * view.scale);
        ++g_seeStats.tall[metres < 6.0 ? 0 : metres < 15.0 ? 1 : 2];
        g_seeStats.indices += draw.count;
        return false;
    }
    if (d2 <= away * away)
        return NoteSee(kSeeNear), false;
    // (Left out for a crowd's thousands; a few - a supercross track's flaggers and cameramen, ~16 pictures -
    // drawn again: left out, the ground's look went over them till you were near - see-through.)
    ++g_seeStats.farShort;
    if (g_seeStatsLast.farShort <= kCrowdDraws)
        return NoteSee(kSeeNear), false;
    return NoteSee(kSeeLeftOut), true;
}

// Whether the see-through draw about to be made is haze or smoke by its picture (unit 0's texture): soft
// all over - no part of it nearly solid, little of it at all - read once a texture, from a copy 64 texels
// across at most (its smaller copies; the first time it's drawn: well under a millisecond, once). A
// tree's, a person's, a fence's picture has solid parts, however see-through its edges. (A stadium's low
// fog, in pieces smaller than kHugeSeeMetres, drifting over the tuff blocks: its pieces taken for things
// standing in front, the blocks' tops flickered between the ground's look and the game's.)
bool SoftPicture()
{
    const GLuint texture = g_boundTextures[0];
    if (texture == 0 || !real_glActiveTexture)
        return false;
    const auto known = g_pictureKinds.find(texture);
    if (known != g_pictureKinds.end())
        return known->second == 1;
    if (g_pictureKinds.size() > 4096)
        g_pictureKinds.clear();
    int& kind = g_pictureKinds[texture];
    kind = 2;  // (not readable: as before)
    using PFN_GetTexLevelParameteriv = void(APIENTRY*)(GLenum, GLint, GLenum, GLint*);
    using PFN_GetTexImage = void(APIENTRY*)(GLenum, GLint, GLenum, GLenum, void*);
    using PFN_BindBuffer = void(APIENTRY*)(GLenum, GLuint);
    static const auto getLevel = reinterpret_cast<PFN_GetTexLevelParameteriv>(GetRealGLFunction("glGetTexLevelParameteriv"));
    static const auto getImage = reinterpret_cast<PFN_GetTexImage>(GetRealGLFunction("glGetTexImage"));
    static const auto bindBuffer = reinterpret_cast<PFN_BindBuffer>(GetRealGLFunction("glBindBuffer"));
    if (!real_glGetIntegerv)
        real_glGetIntegerv = reinterpret_cast<PFN_GetIntegerv>(GetRealGLFunction("glGetIntegerv"));
    if (!getLevel || !getImage || !bindBuffer || !real_glGetIntegerv)
        return false;
    if (g_activeUnit != 0)
        real_glActiveTexture(kTexture0Unit);
    // (Its smallest copy at least 16 across, up to 64: soft edges stay soft, a leaf's core stays solid.)
    GLint level = 0, width = 0, height = 0;
    for (GLint l = 0; l < 16; ++l) {
        GLint w = 0, h = 0;
        getLevel(GL_TEXTURE_2D, l, GL_TEXTURE_WIDTH, &w);
        getLevel(GL_TEXTURE_2D, l, GL_TEXTURE_HEIGHT, &h);
        if (w <= 0 || h <= 0)
            break;
        level = l;
        width = w;
        height = h;
        if (w <= 64 && h <= 64)
            break;
        if (std::min(w, h) <= 16)
            break;
    }
    if (width > 0 && height > 0 && static_cast<long long>(width) * height <= 256ll * 256ll) {
        constexpr GLenum kPackBufferBinding = 0x88ED, kPackBuffer = 0x88EB, kPackAlignment = 0x0D05;
        GLint pack = 0, alignment = 4;
        real_glGetIntegerv(kPackBufferBinding, &pack);
        real_glGetIntegerv(kPackAlignment, &alignment);
        if (pack)
            bindBuffer(kPackBuffer, 0);
        std::vector<unsigned char> rgba(static_cast<size_t>(width) * height * 4);
        getImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        if (pack)
            bindBuffer(kPackBuffer, static_cast<GLuint>(pack));
        int most = 0;
        long long sum = 0;
        for (size_t i = 3; i < rgba.size(); i += 4) {
            most = std::max(most, static_cast<int>(rgba[i]));
            sum += rgba[i];
        }
        const double mean = static_cast<double>(sum) / (static_cast<double>(width) * height);
        kind = most < 0.8 * 255 && mean < 0.4 * 255 ? 1 : 2;
        static int told = 0;
        if (told < 16 && kind == 1) {
            ++told;
            Log("postfx: see-through picture %u (%d x %d, its copy %d): soft all over (alpha at most %d, on average %.0f): haze or smoke, "
                "the ground behind it keeps its look", texture, static_cast<int>(width << level), static_cast<int>(height << level),
                static_cast<int>(level), most, mean);
        }
    }
    if (g_activeUnit != 0)
        real_glActiveTexture(kTexture0Unit + g_activeUnit);
    return kind == 1;
}

namespace {
// ---- The game's pit board and speedometer (Config::hidePitBoard / hideGameSpeedo) ----------------
// The game draws its whole HUD with one program, as it draws its other flat things. Its pit board and
// its speedometer are pictures of its own (!@pitboard.png, !@tach.png - the dial - and !@shifter.png -
// the gear, from zzzz.saf, 256 x 256 each; a custom one, loose in the game's folder or in a .saf, any
// size): known by their alpha, read once a texture (HudPictureOf), matched with the game's own and with
// the ones installed (InstalledHudPictures; 16 x 16 cells' averages, HudAlphaCells; upside down too). What's
// written on them (the board's numbers, the speed) has a picture of its own (the game's font): told by
// where it lands - most of it inside where the board or the dial and gear were drawn lately
// (g_hudAreas, from what the game handed over for the draws: FlatDrawBox).
enum HudPicture { kHudOther = 0, kHudPitBoard = 1, kHudTach = 2, kHudShifter = 3 };
constexpr unsigned char kPitBoardAlpha[256] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,4,77,96,96,96,96,96,96,96,96,96,54,0,
    63,98,162,211,220,235,255,255,255,255,255,255,255,203,169,109,
    255,255,255,255,235,230,255,255,255,255,255,255,255,141,31,233,
    155,144,203,216,127,255,255,255,255,255,255,255,255,210,0,218,
    0,0,64,184,156,255,255,255,255,255,255,255,255,255,117,226,
    0,0,64,255,255,255,255,255,255,255,255,255,255,255,255,255,
    0,0,64,255,255,255,255,255,255,255,255,255,255,255,255,255,
    0,0,64,255,255,255,255,255,255,255,255,255,255,255,255,254,
    0,0,24,250,255,255,255,255,255,255,255,255,255,255,255,201,
    0,0,0,90,234,255,255,255,255,255,255,255,255,255,210,42,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};
constexpr unsigned char kTachAlpha[256] = {
    0,0,0,0,15,97,62,96,96,60,100,15,0,0,0,0,
    0,0,0,111,50,45,21,30,37,19,46,52,114,0,0,0,
    0,7,57,36,69,0,0,28,34,0,30,59,39,58,9,0,
    0,48,124,0,60,0,0,0,0,0,37,60,9,121,49,0,
    28,44,0,0,0,0,0,0,0,0,0,0,0,0,47,31,
    54,91,92,0,0,0,0,0,0,0,0,0,12,73,112,54,
    49,0,8,0,0,0,0,0,0,0,0,0,10,30,10,53,
    161,14,0,0,0,0,0,0,0,0,0,0,0,0,7,162,
    35,10,18,0,0,0,0,0,0,0,0,0,0,22,20,32,
    162,48,34,0,0,0,0,0,0,0,0,0,0,70,76,167,
    33,0,0,0,0,0,0,0,0,0,0,0,0,0,0,34,
    16,173,0,0,0,0,0,0,0,0,0,0,0,0,169,20,
    0,38,20,1,0,0,0,0,0,0,0,0,0,22,39,0,
    0,0,142,27,0,0,0,0,0,0,0,0,20,152,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};
constexpr unsigned char kShifterAlpha[256] = {
    0,57,143,102,4,0,24,129,129,24,0,4,102,143,57,0,
    63,251,255,255,155,12,223,255,255,223,12,155,255,255,251,63,
    154,255,255,255,250,79,255,255,255,255,79,250,255,255,255,154,
    121,255,255,255,216,40,254,255,255,254,40,216,255,255,255,121,
    8,165,251,215,50,0,104,239,239,104,0,50,215,251,165,8,
    0,8,60,28,0,0,0,48,48,0,0,0,28,60,8,0,
    27,221,255,250,93,0,167,255,255,167,0,93,250,255,221,27,
    141,255,255,255,237,62,255,255,255,255,62,237,255,255,255,141,
    145,255,255,255,240,66,255,255,255,255,66,240,255,255,255,145,
    33,230,255,254,105,2,181,255,255,181,2,105,254,255,230,33,
    0,14,80,39,0,0,2,65,65,2,0,0,39,80,14,0,
    8,165,251,215,50,0,104,239,239,104,0,50,215,251,165,8,
    121,255,255,255,216,40,254,255,255,254,40,216,255,255,255,121,
    154,255,255,255,250,79,255,255,255,255,79,250,255,255,255,154,
    63,251,255,255,155,12,223,255,255,223,12,155,255,255,251,63,
    0,57,143,102,4,0,24,129,129,24,0,4,102,143,57,0
};
constexpr double kHudPictureOff = 12.0;  // (alpha on average, of 255, at most: the picture itself reads ~0 off)
bool g_hudPartSeen[3] = {};  // (its picture drawn since the game started: the status line)

int HudPictureOf(GLuint texture)
{
    if (texture == 0 || !real_glActiveTexture)
        return kHudOther;
    // (The pictures as installed - custom ones too - once they've been looked for: every texture asked
    // about before is read again, against them as well.)
    static std::vector<HudPictureCells> installed;
    static bool haveInstalled = false;
    if (!haveInstalled && InstalledHudPictures(installed)) {
        haveInstalled = true;
        g_hudPictures.clear();
        Log("hud: %zu of the game's HUD pictures found as installed (custom ones included)", installed.size());
    }
    const auto known = g_hudPictures.find(texture);
    if (known != g_hudPictures.end())
        return known->second;
    if (g_hudPictures.size() > 4096)
        g_hudPictures.clear();
    int& kind = g_hudPictures[texture];
    kind = kHudOther;
    using PFN_GetTexLevelParameteriv = void(APIENTRY*)(GLenum, GLint, GLenum, GLint*);
    using PFN_GetTexImage = void(APIENTRY*)(GLenum, GLint, GLenum, GLenum, void*);
    using PFN_BindBuffer = void(APIENTRY*)(GLenum, GLuint);
    static const auto getLevel = reinterpret_cast<PFN_GetTexLevelParameteriv>(GetRealGLFunction("glGetTexLevelParameteriv"));
    static const auto getImage = reinterpret_cast<PFN_GetTexImage>(GetRealGLFunction("glGetTexImage"));
    static const auto bindBuffer = reinterpret_cast<PFN_BindBuffer>(GetRealGLFunction("glBindBuffer"));
    if (!real_glGetIntegerv)
        real_glGetIntegerv = reinterpret_cast<PFN_GetIntegerv>(GetRealGLFunction("glGetIntegerv"));
    if (!getLevel || !getImage || !bindBuffer || !real_glGetIntegerv)
        return kind;
    if (g_activeUnit != 0)
        real_glActiveTexture(kTexture0Unit);
    // Its copy no bigger than 512 across if it has one, else itself up to 2048 (a custom picture can be
    // any size: the cells are taken in proportion).
    GLint level = -1, width = 0, height = 0;
    for (GLint l = 0; l < 16; ++l) {
        GLint w = 0, h = 0;
        getLevel(GL_TEXTURE_2D, l, GL_TEXTURE_WIDTH, &w);
        getLevel(GL_TEXTURE_2D, l, GL_TEXTURE_HEIGHT, &h);
        if (w <= 0 || h <= 0)
            break;
        if (l == 0 && (w < 16 || h < 16))
            break;
        if (w <= 512 && h <= 512) {
            if (w >= 16 && h >= 16) {
                level = l;
                width = w;
                height = h;
            }
            break;
        }
        if (l == 0 && w <= 2048 && h <= 2048) {
            level = 0;
            width = w;
            height = h;
        }
    }
    if (level >= 0) {
        constexpr GLenum kPackBufferBinding = 0x88ED, kPackBuffer = 0x88EB, kPackAlignment = 0x0D05, kPackRowLength = 0x0D02,
                         kPackSkipRows = 0x0D03, kPackSkipPixels = 0x0D04;
        GLint pack = 0, alignment = 4, rowLength = 0, skipRows = 0, skipPixels = 0;
        real_glGetIntegerv(kPackBufferBinding, &pack);
        real_glGetIntegerv(kPackAlignment, &alignment);
        real_glGetIntegerv(kPackRowLength, &rowLength);
        real_glGetIntegerv(kPackSkipRows, &skipRows);
        real_glGetIntegerv(kPackSkipPixels, &skipPixels);
        if (pack)
            bindBuffer(kPackBuffer, 0);
        if (rowLength == 0 && skipRows == 0 && skipPixels == 0) {  // (packed as read: anything else, left alone)
            std::vector<unsigned char> rgba(static_cast<size_t>(width) * height * 4u);
            getImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
            unsigned char cells[256];
            HudAlphaCells(rgba.data(), width, height, cells);
            // The game's own pictures, then the ones installed.
            std::vector<std::pair<int, const unsigned char*>> pictures = { { kHudPitBoard, kPitBoardAlpha },
                                                                           { kHudTach, kTachAlpha },
                                                                           { kHudShifter, kShifterAlpha } };
            for (const HudPictureCells& c : installed)
                pictures.push_back({ c.kind, c.cells });
            double best = 1e9, bestLimit = 0.0;
            int bestKind = kHudOther;
            for (const auto& picture : pictures) {
                // (Close to it, by up to half its own alpha on average: a picture mostly see-through - a dial's
                // thin ring - isn't matched by any other mostly see-through one.)
                double mean = 0.0;
                for (int c = 0; c < 256; ++c)
                    mean += picture.second[c];
                mean /= 256.0;
                const double limit = std::fmin(kHudPictureOff, std::fmax(3.0, 0.5 * mean));
                for (int flip = 0; flip < 2; ++flip) {
                    double off = 0.0;
                    for (int c = 0; c < 256; ++c) {
                        const int row = flip ? 15 - c / 16 : c / 16;
                        off += std::abs(static_cast<int>(cells[c]) - static_cast<int>(picture.second[row * 16 + c % 16]));
                    }
                    off /= 256.0;
                    if (off - limit < best - bestLimit) {
                        best = off;
                        bestLimit = limit;
                        bestKind = picture.first;
                    }
                }
            }
            static const char* const names[4] = { "", "pit board", "speedometer's dial", "speedometer's gear" };
            if (best <= bestLimit) {
                kind = bestKind;
                Log("hud: picture %u (%d x %d) is the game's %s (alpha %.1f off)", texture, static_cast<int>(width << level),
                    static_cast<int>(height << level), names[bestKind], best);
            } else {
                static int told = 0;  // (a few of the others, the near misses: a HUD picture not found as installed)
                if (told < 12 && best < 3.0 * bestLimit) {
                    ++told;
                    Log("hud: picture %u (%d x %d) is not the game's pit board or speedometer (nearest: its %s, alpha %.1f off)",
                        texture, static_cast<int>(width << level), static_cast<int>(height << level), names[bestKind], best);
                }
            }
        }
        if (pack)
            bindBuffer(kPackBuffer, static_cast<GLuint>(pack));
    }
    if (g_activeUnit != 0)
        real_glActiveTexture(kTexture0Unit + g_activeUnit);
    return kind;
}

// Where the flat draw about to be made lands on screen (its box, -1..1 each way: x0 y0 x1 y1), from
// what the game handed over for it (g_streamCopies), or its buffers read back once if they're not
// rewritten while running. False: not measurable.
// A buffer's bytes known as they are now: [lo, hi) of data - what the game handed over (g_streamCopies), or
// read back once if it isn't rewritten while running. False: not known.
struct Bytes { const unsigned char* data = nullptr; size_t lo = 0, hi = 0; };
bool BytesOf(GLuint buffer, Bytes& b)
{
    const auto copy = g_streamCopies.find(buffer);
    if (copy != g_streamCopies.end()) {
        b.data = copy->second.bytes.data();
        b.lo = copy->second.known[0];
        b.hi = copy->second.known[1];
        return b.lo < b.hi;
    }
    if (Streamed(buffer))
        return false;  // (rewritten while running, and not as handed over: not read back every time)
    const std::vector<unsigned char>* contents = BufferContents(buffer);
    if (!contents || contents->empty())
        return false;
    b.data = contents->data();
    b.lo = 0;
    b.hi = contents->size();
    return true;
}

// A program's vattr_position (0 if it has none of that name).
GLint PositionAttrib(GLuint program)
{
    using PFN_GetAttribLocationFn = GLint(APIENTRY*)(GLuint program, const char* name);
    static PFN_GetAttribLocationFn attribLocation =
        reinterpret_cast<PFN_GetAttribLocationFn>(GetRealGLFunction("glGetAttribLocation"));
    static std::unordered_map<GLuint, GLint> positionOf;
    auto position = positionOf.find(program);
    if (position == positionOf.end()) {
        const GLint location = attribLocation ? attribLocation(program, "vattr_position") : -1;
        position = positionOf.emplace(program, location >= 0 ? location : 0).first;
    }
    return position->second;
}

// The draw's vertex indices, in order (false: not known).
bool DrawIndices(const DrawCall& draw, std::vector<size_t>& out)
{
    out.clear();
    if (draw.count <= 0 || draw.count > 65536)
        return false;
    if (draw.kind == DrawCall::Arrays) {
        for (int i = 0; i < draw.count; ++i)
            out.push_back(static_cast<size_t>(draw.first) + static_cast<size_t>(i));
        return true;
    }
    const auto element = g_elementBuffers.find(g_vao);
    Bytes indices;
    if (element == g_elementBuffers.end() || element->second == 0 || !BytesOf(element->second, indices))
        return false;
    const size_t width = draw.type == GL_UNSIGNED_BYTE ? 1 : draw.type == GL_UNSIGNED_SHORT ? 2 : draw.type == GL_UNSIGNED_INT ? 4 : 0;
    const size_t start = reinterpret_cast<uintptr_t>(draw.indices);
    if (width == 0 || start < indices.lo || start + static_cast<size_t>(draw.count) * width > indices.hi)
        return false;
    for (int i = 0; i < draw.count; ++i) {
        const unsigned char* at = indices.data + start + static_cast<size_t>(i) * width;
        out.push_back(width == 1 ? at[0] : width == 2 ? static_cast<size_t>(at[0]) | static_cast<size_t>(at[1]) << 8
                                                      : static_cast<size_t>(at[0]) | static_cast<size_t>(at[1]) << 8 |
                                                            static_cast<size_t>(at[2]) << 16 | static_cast<size_t>(at[3]) << 24);
    }
    return true;
}

// What tells the game's gear picture's draws apart - which gear it shows: its vertices' attributes other than
// where they are (texture coordinates: the picture's cell; the 2-wide ones alone if it has any), and the
// program's other matrices set while the HUD is drawn (a texture matrix). Not where it's drawn (it may move).
// 0: not readable.
unsigned long long ShifterKey(const DrawCall& draw)
{
    if (draw.count <= 0 || draw.count > 1024)
        return 0;
    std::vector<size_t> indices;
    if (!DrawIndices(draw, indices))
        return 0;
    const GLint position = PositionAttrib(g_program);
    const AttribPointer* attribs[16] = {};
    bool twoWide = false;
    for (unsigned i = 0; i < 16; ++i) {
        if (static_cast<GLint>(i) == position)
            continue;
        const auto found = g_vaoAttribs.find(static_cast<unsigned long long>(g_vao) << 4 | i);
        if (found == g_vaoAttribs.end() || found->second.buffer == 0 || found->second.type != GL_FLOAT || found->second.size < 1 ||
            found->second.size > 4)
            continue;
        attribs[i] = &found->second;
        twoWide = twoWide || found->second.size == 2;
    }
    unsigned long long key = 1469598103934665603ull;
    const auto Mix = [&key](unsigned long long x) { key = (key ^ x) * 1099511628211ull; };
    Mix(g_program);
    for (unsigned i = 0; i < 16; ++i) {
        const AttribPointer* a = attribs[i];
        if (!a || (twoWide && a->size != 2))
            continue;
        Bytes vertices;
        if (!BytesOf(a->buffer, vertices))
            return 0;
        const size_t stride = a->stride > 0 ? static_cast<size_t>(a->stride) : static_cast<size_t>(a->size) * 4;
        const size_t bytes = static_cast<size_t>(a->size) * 4;
        Mix(i);
        for (size_t index : indices) {
            const size_t at = a->offset + index * stride;
            if (at < vertices.lo || at + bytes > vertices.hi)
                return 0;
            float v[4] = {};
            std::memcpy(v, vertices.data + at, bytes);
            for (int c = 0; c < a->size; ++c)
                Mix(static_cast<unsigned long long>(std::llround(v[c] * 1024.0f)));
        }
    }
    unsigned long long matrices = 0;  // (in any order)
    for (const auto& m : g_hudMatrices)
        if (static_cast<GLuint>(m.first >> 32) == g_program)
            matrices += m.second * 0x9E3779B97F4A7C15ull ^ m.first;
    Mix(matrices);
    return key | 1;
}

unsigned long long g_shifterKey = 0;
unsigned g_shifterFrame = 0;

bool FlatDrawBox(const DrawCall& draw, float box[4])
{
    if (draw.count <= 0 || draw.count > 65536)
        return false;
    const auto pointer = g_vaoAttribs.find(static_cast<unsigned long long>(g_vao) << 4 | static_cast<unsigned>(PositionAttrib(g_program)));
    if (pointer == g_vaoAttribs.end() || pointer->second.buffer == 0 || pointer->second.type != GL_FLOAT || pointer->second.size < 2)
        return false;
    const AttribPointer& a = pointer->second;
    Bytes vertices, indices;
    if (!BytesOf(a.buffer, vertices))
        return false;
    size_t width = 0, start = 0;
    if (draw.kind != DrawCall::Arrays) {
        const auto element = g_elementBuffers.find(g_vao);
        if (element == g_elementBuffers.end() || element->second == 0 || !BytesOf(element->second, indices))
            return false;
        width = draw.type == GL_UNSIGNED_BYTE ? 1 : draw.type == GL_UNSIGNED_SHORT ? 2 : draw.type == GL_UNSIGNED_INT ? 4 : 0;
        start = reinterpret_cast<uintptr_t>(draw.indices);
        if (width == 0 || start < indices.lo || start + static_cast<size_t>(draw.count) * width > indices.hi)
            return false;
    }
    // Its u_modelview and flat projection (none known: as they come).
    static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    const auto mv = g_programModelview.find(g_program);
    const GLfloat* m = mv != g_programModelview.end() && mv->second.location >= 0 ? mv->second.raw : identity;
    const auto flat = g_flatProjection.find(g_program);
    const GLfloat* p = flat != g_flatProjection.end() ? flat->second.value : identity;
    const size_t stride = a.stride > 0 ? static_cast<size_t>(a.stride) : static_cast<size_t>(a.size) * 4;
    const size_t bytes = a.size >= 3 ? 12 : 8;
    bool any = false;
    for (int i = 0; i < draw.count; ++i) {
        size_t index = static_cast<size_t>(draw.first) + static_cast<size_t>(i);
        if (width) {
            const unsigned char* at = indices.data + start + static_cast<size_t>(i) * width;
            index = width == 1 ? at[0] : width == 2 ? static_cast<size_t>(at[0]) | static_cast<size_t>(at[1]) << 8
                                                    : static_cast<size_t>(at[0]) | static_cast<size_t>(at[1]) << 8 |
                                                          static_cast<size_t>(at[2]) << 16 | static_cast<size_t>(at[3]) << 24;
        }
        const size_t at = a.offset + index * stride;
        if (at < vertices.lo || at + bytes > vertices.hi)
            return false;
        float v[3] = { 0, 0, 0 };
        std::memcpy(v, vertices.data + at, bytes);
        float e[4], c[4];
        for (int r = 0; r < 4; ++r)
            e[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r];
        for (int r = 0; r < 4; ++r)
            c[r] = p[r] * e[0] + p[4 + r] * e[1] + p[8 + r] * e[2] + p[12 + r] * e[3];
        if (!(std::fabs(c[3]) > 1e-6f))
            return false;
        const float x = c[0] / c[3], y = c[1] / c[3];
        if (!std::isfinite(x) || !std::isfinite(y))
            return false;
        box[0] = any ? std::fmin(box[0], x) : x;
        box[1] = any ? std::fmin(box[1], y) : y;
        box[2] = any ? std::fmax(box[2], x) : x;
        box[3] = any ? std::fmax(box[3], y) : y;
        any = true;
    }
    return any;
}

// Where the pit board (0) and the speedometer - its dial and gear together (1) - were drawn lately: all
// of where they were over this window of frames and the one before (the dial may be drawn in part, with
// the revs; the board slides in and out).
struct HudArea {
    float now[4] = {}, before[4] = {};
    bool  haveNow = false, haveBefore = false;
};
HudArea  g_hudAreas[2];
unsigned g_hudAreaWindow = 0;  // the frame this window started
constexpr unsigned kHudAreaFrames = 120;

void GrowBox(float into[4], bool& have, const float box[4])
{
    if (!have) {
        std::copy(box, box + 4, into);
        have = true;
        return;
    }
    into[0] = std::fmin(into[0], box[0]);
    into[1] = std::fmin(into[1], box[1]);
    into[2] = std::fmax(into[2], box[2]);
    into[3] = std::fmax(into[3], box[3]);
}

// How much of box lies inside where the part was drawn lately (0..1; a box with no size: its middle in it).
float InsideHudArea(const HudArea& area, const float box[4])
{
    float where[4];
    bool have = false;
    if (area.haveNow)
        GrowBox(where, have, area.now);
    if (area.haveBefore)
        GrowBox(where, have, area.before);
    if (!have)
        return 0.0f;
    // (A little past its edges: text set right at the board's edge.)
    const float padX = 0.03f * (where[2] - where[0]), padY = 0.03f * (where[3] - where[1]);
    where[0] -= padX;
    where[2] += padX;
    where[1] -= padY;
    where[3] += padY;
    const float w = box[2] - box[0], h = box[3] - box[1];
    if (w <= 1e-6f || h <= 1e-6f) {
        const float x = 0.5f * (box[0] + box[2]), y = 0.5f * (box[1] + box[3]);
        return x >= where[0] && x <= where[2] && y >= where[1] && y <= where[3] ? 1.0f : 0.0f;
    }
    const float iw = std::fmin(box[2], where[2]) - std::fmax(box[0], where[0]);
    const float ih = std::fmin(box[3], where[3]) - std::fmax(box[1], where[1]);
    return iw > 0 && ih > 0 ? iw * ih / (w * h) : 0.0f;
}

int GameHudPart(const DrawCall& draw)
{
    if (g_frameNumber - g_hudAreaWindow >= kHudAreaFrames) {
        g_hudAreaWindow = g_frameNumber;
        for (HudArea& area : g_hudAreas) {
            std::copy(area.now, area.now + 4, area.before);
            area.haveBefore = area.haveNow;
            area.haveNow = false;
        }
    }
    const int picture = HudPictureOf(g_boundTextures[0]);
    float box[4] = {};
    if (picture != kHudOther) {
        const int part = picture == kHudPitBoard ? 0 : 1;
        g_hudPartSeen[part + 1] = true;
        if (picture == kHudShifter && GetConfig().speedometer) {
            g_shifterKey = ShifterKey(draw);
            g_shifterFrame = g_frameNumber;
            if (IsDumping())
                DumpCall("^ HUD  the game's gear picture: key %016llX", g_shifterKey);
        }
        if (FlatDrawBox(draw, box))
            GrowBox(g_hudAreas[part].now, g_hudAreas[part].haveNow, box);
        if (IsDumping())
            DumpCall("^ HUD  the game's %s picture (texture %u), drawn at %.2f,%.2f..%.2f,%.2f", part == 0 ? "pit board" : "speedometer",
                     g_boundTextures[0], box[0], box[1], box[2], box[3]);
        return part + 1;
    }
    const bool anyArea = g_hudAreas[0].haveNow || g_hudAreas[0].haveBefore || g_hudAreas[1].haveNow || g_hudAreas[1].haveBefore;
    if (!anyArea || !FlatDrawBox(draw, box))
        return 0;
    // (Most of it inside: text written on it. A draw of many texts, a few of them on it, isn't.)
    constexpr float kMostly = 0.6f;
    int part = 0;
    for (int k = 0; k < 2 && !part; ++k)
        if (InsideHudArea(g_hudAreas[k], box) >= kMostly)
            part = k + 1;
    if (IsDumping())
        DumpCall("^ HUD  a draw (texture %u) at %.2f,%.2f..%.2f,%.2f: %s", g_boundTextures[0], box[0], box[1], box[2], box[3],
                 part == 1 ? "on the pit board" : part == 2 ? "on the speedometer" : "neither the pit board nor the speedometer");
    return part;
}

bool GameHudPartSeen(int part)
{
    return part >= 1 && part <= 2 && g_hudPartSeen[part];
}
}  // namespace

void KeepSeeThrough(const DrawCall& draw)
{
    if (g_seeThroughDraws.size() >= 4096) {
        DumpCall("v (the next draw) see-through: NOT kept for its own depth (4096 already)");
        return;
    }
    if (SoftPicture()) {
        DumpCall("v (the next draw) see-through: NOT kept for its own depth (its picture soft all over: haze or smoke)");
        NoteSee(kSeeHuge);
        return;
    }
    const auto mv = g_programModelview.find(g_program);
    if (mv == g_programModelview.end() || mv->second.frame != g_frameNumber || mv->second.kind != ModelviewKind::Scene ||
        mv->second.location < 0) {
        DumpCall("v (the next draw) see-through: NOT kept for its own depth (no 3D modelview of this frame: %s)",
                 mv == g_programModelview.end() ? "none" : mv->second.frame != g_frameNumber ? "an old one" :
                 mv->second.kind != ModelviewKind::Scene ? "not a scene one" : "no location");
        return;
    }
    // Something small the game streams, not right beside you (a track's crowd: thousands of draws a frame,
    // each person a picture of its own, ~2 ms a frame drawn again): not drawn again. Its own depth only
    // tells it from the ground behind it; without it, it's taken for the ground's own look, as a decal
    // lying there is. Trees stand taller, and are drawn again (see FarAndShortSeeThrough).
    // (First, before anything else is looked up for it: most of a crowd goes here.)
    const SkinnedProgram* skin = FindSkinned(g_program);
    const bool bones = skin && skin->positionLoc >= 0 && skin->bones != 0;
    if (!bones && GetConfig().seeThroughDepth != 2 && FarAndShortSeeThrough(draw, mv->second.uploaded)) {
        DumpCall("v (the next draw) see-through: NOT kept for its own depth (small and far off)");
        postfx::NoteSeeThroughFar();
        return;
    }
    const auto projection = g_programProjection.find(g_program);
    if (projection == g_programProjection.end() || projection->second.location < 0) {
        DumpCall("v (the next draw) see-through: NOT kept for its own depth (no projection of its program's own)");
        return;
    }
    // Geometry the game writes afresh as it draws (a track's decals, its trees' billboards, dust) too:
    // drawn for its depth before its buffers are written again (BeforeBufferWrite). Not with bones.
    const bool streamed = !bones && !StaticBuffers(draw);
    // (A vertex array lately changed is fine for these: they're drawn before it's changed again.)
    if (bones || (!streamed && !VertexArraySteady()) || g_vao == 0 || g_activeUnit < 0 || g_activeUnit >= 16) {
        DumpCall("v (the next draw) see-through: NOT kept for its own depth (%s)", bones ? "drawn with bones" : "its vertex array changed lately");
        ++g_seeThroughSkipped;
        return;
    }
    if (streamed && GetConfig().seeThroughDepth == 2) {  // ([Debug] SeeThroughDepth=2: to compare frame rates)
        DumpCall("v (the next draw) see-through: NOT kept for its own depth (written afresh: SeeThroughDepth=2)");
        postfx::NoteSeeThroughFar();
        return;
    }
    if (streamed) {
        if (std::find(g_seeThroughPendingArrays.begin(), g_seeThroughPendingArrays.end(), g_vao) == g_seeThroughPendingArrays.end())
            g_seeThroughPendingArrays.push_back(g_vao);
        const auto buffers = g_vaoArrayBuffers.find(g_vao);
        if (buffers != g_vaoArrayBuffers.end())
            for (GLuint buffer : buffers->second)
                if (buffer && std::find(g_seeThroughPending.begin(), g_seeThroughPending.end(), buffer) == g_seeThroughPending.end())
                    g_seeThroughPending.push_back(buffer);
        const auto element = g_elementBuffers.find(g_vao);
        if (element != g_elementBuffers.end() && element->second &&
            std::find(g_seeThroughPending.begin(), g_seeThroughPending.end(), element->second) == g_seeThroughPending.end())
            g_seeThroughPending.push_back(element->second);
    }
    DumpCall("v (the next draw) see-through: kept for its own depth%s", streamed ? " (streamed: drawn before its buffer is written again)" : "");
    SeeThroughDraw s;
    s.c = MakeCaster(draw, mv->second.location, projection->second.location);
    std::copy(mv->second.uploaded, mv->second.uploaded + 16, s.modelview);
    std::copy(projection->second.value, projection->second.value + 16, s.projection);
    g_seeThroughDraws.push_back(s);
}

// The see-through draws held back this frame, drawn again depth only into postfx's own depth, all
// at once (before the shadow map's casters: their uniforms' copies are let go there). As the game
// drew them: their program, arrays, textures, constant attributes, uniforms and matrices; the game's
// put back after.
// (F11, see FlushSeeThroughDepth: what each held-back see-through draw differs from the one before it
// by, counted over this go - and which of their uniforms, by name.)
void LogSeeThroughNeighbours()
{
    const size_t total = g_seeThroughDraws.size();
    if (total < 2)
        return;
    enum { kProgram, kVao, kIndices, kTextures, kAttribs, kUniforms, kMoved, kTurned, kProjection, kKind, kSame, kKinds };
    int count[kKinds] = {};
    std::map<std::pair<GLuint, GLint>, int> uniforms;  // (program, location) -> times it differed
    for (size_t k = 1; k < total; ++k) {
        const SeeThroughDraw &a = g_seeThroughDraws[k - 1], &b = g_seeThroughDraws[k];
        const DeferredCaster &x = a.c, &y = b.c;
        if (x.program != y.program) {
            ++count[kProgram];
            continue;
        }
        bool same = true;
        const auto Note = [&](bool differs, int kind) {
            if (differs) {
                ++count[kind];
                same = false;
            }
        };
        Note(x.vao != y.vao, kVao);
        Note(x.elementBuffer != y.elementBuffer, kIndices);
        Note(!std::equal(x.textures, x.textures + kTrackedUnits, y.textures), kTextures);
        bool attribs = x.attribSet != y.attribSet;
        for (int i = 0; i < kConstAttribs && !attribs; ++i)
            attribs = (x.attribSet & (1u << i)) && !std::equal(x.attrib[i], x.attrib[i] + 4, y.attrib[i]);
        Note(attribs, kAttribs);
        bool uniformsDiffer = false;
        if (x.uniforms != y.uniforms && x.uniforms >= 0 && y.uniforms >= 0 && x.uniforms < static_cast<int>(g_uniformSnaps.size()) &&
            y.uniforms < static_cast<int>(g_uniformSnaps.size())) {
            const auto& sa = g_uniformSnaps[static_cast<size_t>(x.uniforms)].slots;
            const auto& sb = g_uniformSnaps[static_cast<size_t>(y.uniforms)].slots;
            for (const auto& [location, slot] : sb) {
                if (location == y.modelviewLoc || location == y.projectionLoc)
                    continue;
                const auto at = std::find_if(sa.begin(), sa.end(), [&](const auto& e) { return e.first == location; });
                if (at == sa.end() || !(at->second == slot)) {
                    uniformsDiffer = true;
                    ++uniforms[{ y.program, location }];
                }
            }
        } else if (x.uniforms != y.uniforms) {
            uniformsDiffer = true;
        }
        Note(uniformsDiffer, kUniforms);
        if (std::memcmp(a.modelview, b.modelview, sizeof a.modelview) != 0) {
            const bool turned = std::memcmp(a.modelview, b.modelview, 12 * sizeof(GLfloat)) != 0;
            Note(true, turned ? kTurned : kMoved);
        }
        Note(std::memcmp(a.projection, b.projection, sizeof a.projection) != 0, kProjection);
        Note(x.draw.kind != y.draw.kind || x.draw.mode != y.draw.mode || x.draw.type != y.draw.type, kKind);
        if (same)
            ++count[kSame];
    }
    Log("postfx: F11 see-through re-draw, %zu draws (program %u first): next to the one before, another program %d, vertex "
        "array %d, index buffer %d, textures %d, constant attributes %d, uniforms %d, modelview moved only %d, modelview "
        "turned/scaled %d, projection %d, kind of draw %d; everything the same %d",
        total, g_seeThroughDraws[0].c.program, count[kProgram], count[kVao], count[kIndices], count[kTextures], count[kAttribs],
        count[kUniforms], count[kMoved], count[kTurned], count[kProjection], count[kKind], count[kSame]);
    {
        const SeeStats& w = g_seeStatsLast;
        Log("postfx: F11 see-through, the last whole frame: left out (small, not right beside you) %d; drawn again: right beside "
            "you %d, too tall %d (to 6 m %d, to 15 m %d, taller %d; %lld indices in all), not measurable %d (not streamed or "
            "nothing handed over %d, its indices %d, outside what was handed over %d, the view %d, too many indices %d); sizes "
            "remembered %d, measured %d; left out as haze or a glow (a triangle over 40 m, or a picture soft all over) %d; small and "
            "far off this frame %d (left out only over 64)",
            w.why[kSeeLeftOut], w.why[kSeeNear], w.why[kSeeTall], w.tall[0], w.tall[1], w.tall[2], w.indices,
            w.why[kSeeNoCopy] + w.why[kSeeNoIndices] + w.why[kSeeOutside] + w.why[kSeeNoView] + w.why[kSeeOff], w.why[kSeeNoCopy],
            w.why[kSeeNoIndices], w.why[kSeeOutside], w.why[kSeeNoView], w.why[kSeeOff], w.remembered, w.measured, w.why[kSeeHuge],
            w.farShort);
    }
    // The uniforms that differed, by name (asked of GL: only in an F11 frame).
    using PFN_GetActiveUniform = void(APIENTRY*)(GLuint, GLuint, GLsizei, GLsizei*, GLint*, GLenum*, char*);
    using PFN_GetProgramiv = void(APIENTRY*)(GLuint, GLenum, GLint*);
    static PFN_GetActiveUniform active = reinterpret_cast<PFN_GetActiveUniform>(GetRealGLFunction("glGetActiveUniform"));
    static PFN_GetProgramiv programiv = reinterpret_cast<PFN_GetProgramiv>(GetRealGLFunction("glGetProgramiv"));
    int listed = 0;
    for (const auto& [key, times] : uniforms) {
        if (listed++ >= 8)
            break;
        char name[96] = "?";
        if (active && programiv && real_glGetUniformLocation) {
            GLint n = 0;
            programiv(key.first, 0x8B86 /* GL_ACTIVE_UNIFORMS */, &n);
            for (GLint u = 0; u < n; ++u) {
                char found[96] = {};
                GLsizei length = 0;
                GLint size = 0;
                GLenum type = 0;
                active(key.first, static_cast<GLuint>(u), sizeof found, &length, &size, &type, found);
                if (real_glGetUniformLocation(key.first, found) == key.second) {
                    std::memcpy(name, found, sizeof name);
                    break;
                }
            }
        }
        Log("postfx:   uniform '%s' (program %u, location %d) differed %d times", name, key.first, key.second, times);
    }
}

void FlushSeeThroughDepth()
{
    g_seeThroughPending.clear();
    g_seeThroughPendingArrays.clear();
    const int skipped = g_seeThroughSkipped;
    g_seeThroughSkipped = 0;
    if (g_seeThroughDraws.empty())
        return;
    // (For the trace: each go timed, and its draws counted - see_redrawn, see_flushes, cpu_see_redraw_ms.)
    struct Timed {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        int draws = 0, calls = 0;
        double beginMs = 0;  // (of which getting ready: asking GL the state it puts back after - waits for the driver)
        ~Timed() { postfx::NoteSeeThroughFlush(draws, calls, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), beginMs); }
    } timed;
    timed.draws = static_cast<int>(g_seeThroughDraws.size());
    const PFN_UniformMatrix4fv upload = real_glUniformMatrix4fv ? real_glUniformMatrix4fv : real_glUniformMatrix4fvARB;
    static PFN_BindTexture bindTexture = nullptr;
    if (!bindTexture)
        bindTexture = reinterpret_cast<PFN_BindTexture>(GetRealGLFunction("glBindTexture"));
    if (!real_glDrawElements)
        real_glDrawElements = reinterpret_cast<PFN_DrawElements>(GetRealGLFunction("glDrawElements"));
    if (!real_glDrawArrays)
        real_glDrawArrays = reinterpret_cast<PFN_DrawArrays>(GetRealGLFunction("glDrawArrays"));
    const bool ready = upload && real_glUseProgram && real_glBindVertexArray && real_glActiveTexture && bindTexture &&
                       postfx::BeginSeeThroughDepth();
    timed.beginMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - timed.start).count();
    if (!ready) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            Log("postfx: %zu see-through draws couldn't be drawn again for their depth (no depth target, or the scene isn't drawn to the window)",
                g_seeThroughDraws.size());
        }
        g_seeThroughDraws.clear();
        return;
    }
    const auto UploadSlot = [](GLint location, const UniformSlot& slot) {
        switch (slot.kind) {
        case 1: if (real_glUniform1i) real_glUniform1i(location, slot.i); break;
        case 2: if (real_glUniform1f) real_glUniform1f(location, slot.v[0]); break;
        case 3: if (real_glUniform2fv) real_glUniform2fv(location, 1, slot.v); break;
        case 4: if (real_glUniform3fv) real_glUniform3fv(location, 1, slot.v); break;
        case 5: if (real_glUniform4fv) real_glUniform4fv(location, 1, slot.v); break;
        default: break;
        }
    };
    GLuint program = 0, vao = 0;
    GLuint bound[kTrackedUnits];
    for (int u = 0; u < kTrackedUnits; ++u)
        bound[u] = g_boundTextures[u];
    std::vector<GLuint> touched, rigid;  // programs used; skinned ones given the rigid draws' bone
    std::unordered_map<GLuint, std::vector<UniformSlot>> uniformsNow;
    const auto BoneLocation = [](const SkinnedProgram* skin, GLint location) {
        return skin && (location == skin->centreLoc || location == skin->positionLoc || location == skin->rotationLoc ||
                        location == skin->countLoc);
    };
    GLfloat attribNow[kConstAttribs][4];
    std::copy(&g_constAttrib[0][0], &g_constAttrib[0][0] + kConstAttribs * 4, &attribNow[0][0]);
    int drawn = 0, calls = 0;
    // Draws in a row with everything the same - program, vertex array, indices, textures, uniforms,
    // constant attributes, matrices, the kind of draw - only their ranges differing (a crowd: thousands
    // a frame, each person or a few at a time from the same buffer): drawn in one call (glMultiDraw*),
    // which draws exactly what they do one after another. One call each, ~3400 of them a frame by a
    // crowd, cost ~2 ms. (Tests: MXCAM_TEST_NO_SEE_MERGE - one call each, as before.)
    using PFN_MultiDrawElements = void(APIENTRY*)(GLenum mode, const GLsizei* count, GLenum type, const void* const* indices, GLsizei drawcount);
    using PFN_MultiDrawArrays = void(APIENTRY*)(GLenum mode, const GLint* first, const GLsizei* count, GLsizei drawcount);
    static const bool noMerge = GetEnvironmentVariableA("MXCAM_TEST_NO_SEE_MERGE", nullptr, 0) > 0;
    static PFN_MultiDrawElements multiElements = nullptr;
    static PFN_MultiDrawArrays multiArrays = nullptr;
    static bool lookedMulti = false;
    if (!lookedMulti) {
        lookedMulti = true;
        multiElements = reinterpret_cast<PFN_MultiDrawElements>(GetRealGLFunction("glMultiDrawElements"));
        multiArrays = reinterpret_cast<PFN_MultiDrawArrays>(GetRealGLFunction("glMultiDrawArrays"));
    }
    const auto SameState = [](const SeeThroughDraw& a, const SeeThroughDraw& b) {
        const DeferredCaster &x = a.c, &y = b.c;
        const bool xArrays = x.draw.kind == DrawCall::Arrays, yArrays = y.draw.kind == DrawCall::Arrays;
        if (x.program != y.program || x.vao != y.vao || x.elementBuffer != y.elementBuffer || x.uniforms != y.uniforms ||
            x.modelviewLoc != y.modelviewLoc || x.projectionLoc != y.projectionLoc || x.boneCountLoc != y.boneCountLoc ||
            x.attribSet != y.attribSet || xArrays != yArrays || x.draw.mode != y.draw.mode || (!xArrays && x.draw.type != y.draw.type))
            return false;
        if (!std::equal(x.textures, x.textures + kTrackedUnits, y.textures))
            return false;
        for (int k = 0; k < kConstAttribs; ++k)
            if ((x.attribSet & (1u << k)) && !std::equal(x.attrib[k], x.attrib[k] + 4, y.attrib[k]))
                return false;
        return std::memcmp(a.modelview, b.modelview, sizeof a.modelview) == 0 &&
               std::memcmp(a.projection, b.projection, sizeof a.projection) == 0;
    };
    // (F11: what the draws in a row differ by, in the log - what keeps them from being merged.)
    static const bool testLook = GetEnvironmentVariableA("MXCAM_TEST_SEE_LOOK", nullptr, 0) > 0;
    if (postfx::PicturesThisFrame() || testLook)
        LogSeeThroughNeighbours();
    static std::vector<GLsizei> runCounts;
    static std::vector<const void*> runIndices;
    static std::vector<GLint> runFirsts;
    // (What's already set, so it isn't sent again for every draw: a crowd's draws differ only by their
    // texture - each person a picture of its own - and everything else re-sent ~3400 times a frame cost
    // the driver as much again. What's sent is still exactly what each draw had.)
    GLint activeNow = -1;                    // the texture unit made active last (-1: not yet)
    GLuint snapProgram = 0;                  // the program whose uniforms were last brought to snapshot snapIndex
    int snapIndex = -1;
    GLuint matrixProgram = 0;                // the program the matrices below were last uploaded to
    GLint matrixAt[2] = { -1, -1 };
    GLfloat matrixNow[2][16];
    std::vector<GLuint> countZeroed;         // programs whose bone count was set to none already
    const size_t total = g_seeThroughDraws.size();
    for (size_t i = 0; i < total;) {
        const SeeThroughDraw& s = g_seeThroughDraws[i];
        const DeferredCaster& c = s.c;
        const auto element = g_elementBuffers.find(c.vao);
        if (c.draw.kind != DrawCall::Arrays && (element == g_elementBuffers.end() || element->second != c.elementBuffer)) {
            ++i;
            continue;  // (its vertex array given other indices since)
        }
        if (c.program != program) {
            real_glUseProgram(c.program);
            program = c.program;
            if (std::find(touched.begin(), touched.end(), program) == touched.end())
                touched.push_back(program);
        }
        if (c.vao != vao) {
            real_glBindVertexArray(c.vao);
            vao = c.vao;
        }
        for (int u = 0; u < kTrackedUnits; ++u) {  // (a shader that throws away its leaves' clear texels by them)
            if (bound[u] != c.textures[u]) {
                if (activeNow != u) {
                    real_glActiveTexture(kTexture0Unit + u);
                    activeNow = u;
                }
                bindTexture(GL_TEXTURE_2D, c.textures[u]);
                bound[u] = c.textures[u];
            }
        }
        if (c.uniforms >= 0 && c.uniforms < static_cast<int>(g_uniformSnaps.size()) &&
            g_uniformSnaps[static_cast<size_t>(c.uniforms)].program == c.program &&
            !(snapProgram == c.program && snapIndex == c.uniforms)) {
            snapProgram = c.program;
            snapIndex = c.uniforms;
            auto at = uniformsNow.find(c.program);
            if (at == uniformsNow.end())
                at = uniformsNow.emplace(c.program, g_programUniforms[c.program].now).first;
            std::vector<UniformSlot>& now = at->second;
            const SkinnedProgram* own = FindSkinned(c.program);
            for (const auto& [location, slot] : g_uniformSnaps[static_cast<size_t>(c.uniforms)].slots) {
                if (location == c.modelviewLoc || location == c.projectionLoc || BoneLocation(own, location))
                    continue;
                if (now.size() <= static_cast<size_t>(location))
                    now.resize(static_cast<size_t>(location) + 1);
                if (now[static_cast<size_t>(location)] == slot)
                    continue;
                UploadSlot(location, slot);
                now[static_cast<size_t>(location)] = slot;
            }
        }
        if (matrixProgram != c.program || matrixAt[0] != c.modelviewLoc || matrixAt[1] != c.projectionLoc ||
            std::memcmp(matrixNow[0], s.modelview, sizeof s.modelview) != 0 ||
            std::memcmp(matrixNow[1], s.projection, sizeof s.projection) != 0) {
            upload(c.modelviewLoc, 1, GL_FALSE, s.modelview);
            upload(c.projectionLoc, 1, GL_FALSE, s.projection);
            matrixProgram = c.program;
            matrixAt[0] = c.modelviewLoc;
            matrixAt[1] = c.projectionLoc;
            std::copy(s.modelview, s.modelview + 16, matrixNow[0]);
            std::copy(s.projection, s.projection + 16, matrixNow[1]);
        }
        if (c.boneCountLoc >= 0 && real_glUniform1i &&
            std::find(countZeroed.begin(), countZeroed.end(), c.program) == countZeroed.end()) {
            // A rigid draw of the riders' program (the scenery's): no bones counted and one at the origin,
            // as the game draws it (the program may hold a rider's by now) - as for the shadow map.
            real_glUniform1i(c.boneCountLoc, 0);
            countZeroed.push_back(c.program);
            if (std::find(rigid.begin(), rigid.end(), c.program) == rigid.end()) {
                if (const SkinnedProgram* own = FindSkinned(c.program)) {
                    static const GLfloat kZero[3] = { 0, 0, 0 }, kIdentity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
                    if (own->centreLoc >= 0)
                        UploadSkinnedVectors(own->centreLoc, 1, kZero, own->positionArb);
                    if (own->positionLoc >= 0)
                        UploadSkinnedVectors(own->positionLoc, 1, kZero, own->positionArb);
                    if (own->rotationLoc >= 0)
                        UploadSkinnedRotations(own->rotationLoc, 1, false, kIdentity, own->rotationArb);
                    rigid.push_back(c.program);
                }
            }
        }
        if (real_glVertexAttrib4f) {
            for (int k = 0; k < kConstAttribs; ++k) {
                if (!(c.attribSet & (1u << k)))
                    continue;
                if (!std::equal(c.attrib[k], c.attrib[k] + 4, attribNow[k])) {
                    real_glVertexAttrib4f(static_cast<GLuint>(k), c.attrib[k][0], c.attrib[k][1], c.attrib[k][2], c.attrib[k][3]);
                    std::copy(c.attrib[k], c.attrib[k] + 4, attribNow[k]);
                }
            }
        }
        // (The ones after it in the row share its vertex array and indices: still good if it is.)
        size_t j = i + 1;
        const bool arrays = c.draw.kind == DrawCall::Arrays;
        if (!noMerge && (arrays ? multiArrays != nullptr : multiElements != nullptr))
            while (j < total && SameState(s, g_seeThroughDraws[j]))
                ++j;
        if (j - i == 1) {
            Replay(c.draw);
        } else if (arrays) {
            runFirsts.clear();
            runCounts.clear();
            for (size_t k = i; k < j; ++k) {
                runFirsts.push_back(g_seeThroughDraws[k].c.draw.first);
                runCounts.push_back(g_seeThroughDraws[k].c.draw.count);
            }
            multiArrays(c.draw.mode, runFirsts.data(), runCounts.data(), static_cast<GLsizei>(j - i));
        } else {
            runIndices.clear();
            runCounts.clear();
            for (size_t k = i; k < j; ++k) {
                runIndices.push_back(g_seeThroughDraws[k].c.draw.indices);
                runCounts.push_back(g_seeThroughDraws[k].c.draw.count);
            }
            multiElements(c.draw.mode, runCounts.data(), c.draw.type, runIndices.data(), static_cast<GLsizei>(j - i));
        }
        drawn += static_cast<int>(j - i);
        ++calls;
        i = j;
    }
    timed.calls = calls;
    // Back as the game left it.
    if (real_glVertexAttrib4f) {
        for (int k = 0; k < kConstAttribs; ++k) {
            if (!(g_constAttribSet & (1u << k)))
                continue;
            if (!std::equal(g_constAttrib[k], g_constAttrib[k] + 4, attribNow[k]))
                real_glVertexAttrib4f(static_cast<GLuint>(k), g_constAttrib[k][0], g_constAttrib[k][1], g_constAttrib[k][2],
                                      g_constAttrib[k][3]);
        }
    }
    for (GLuint p : touched) {
        real_glUseProgram(p);
        const SkinnedProgram* skin = FindSkinned(p);
        if (const auto at = uniformsNow.find(p); at != uniformsNow.end()) {
            const ProgramUniforms& game = g_programUniforms[p];
            for (GLint location : game.used) {
                const size_t l = static_cast<size_t>(location);
                if (l >= game.now.size() || l >= at->second.size() || game.now[l].kind == 0 || BoneLocation(skin, location))
                    continue;
                if (at->second[l] != game.now[l])
                    UploadSlot(location, game.now[l]);
            }
        }
        const auto mv = g_programModelview.find(p);
        if (mv != g_programModelview.end() && mv->second.location >= 0)
            upload(mv->second.location, 1, GL_FALSE, mv->second.uploaded);
        const auto projection = g_programProjection.find(p);
        if (projection != g_programProjection.end() && projection->second.location >= 0)
            upload(projection->second.location, 1, GL_FALSE, projection->second.value);
        if (skin && skin->positionLoc >= 0 && skin->countLoc >= 0 && real_glUniform1i)
            real_glUniform1i(skin->countLoc, skin->bones);  // the game's bone count again
        if (skin && std::find(rigid.begin(), rigid.end(), p) != rigid.end()) {
            // Its bones as they were: the game's, or ours with your torso hidden.
            if (skin->centres > 0)
                UploadSkinnedVectors(skin->centreLoc, skin->centres, skin->centre, skin->positionArb);
            if (skin->positions > 0)
                UploadSkinnedVectors(skin->positionLoc, skin->positions,
                                     skin->positionEdited ? skin->hiddenPosition : skin->position, skin->positionArb);
            if (skin->rotations > 0)
                UploadSkinnedRotations(skin->rotationLoc, skin->rotations, skin->transposed,
                                       skin->rotationEdited ? skin->hiddenRotation : skin->rotation, skin->rotationArb);
        }
    }
    real_glUseProgram(g_program);
    real_glBindVertexArray(g_vao);
    for (int u = 0; u < kTrackedUnits; ++u) {
        if (bound[u] != g_boundTextures[u]) {
            real_glActiveTexture(kTexture0Unit + u);
            bindTexture(GL_TEXTURE_2D, g_boundTextures[u]);
        }
    }
    real_glActiveTexture(kTexture0Unit + static_cast<GLenum>(g_activeUnit));
    postfx::EndSeeThroughDepth();
    static int logged = 0;
    if (logged < 3) {
        ++logged;
        Log("postfx: %d see-through draws drawn again for their depth in %d calls (%d couldn't be: their buffers rewritten as they go)",
            drawn, calls, skipped);
    }
    g_seeThroughDraws.clear();
}

bool NoteDrawInner(const DrawCall& draw, bool timed);
void NotePanDraw(const DrawCall& draw);
bool NoteDrawTimed(const DrawCall& draw);
bool NoteDraw(const DrawCall& draw)
{
    g_drawBothSides = false;
    const bool drawIt = NoteDrawTimed(draw);
    if (!drawIt) {
        DrawDone();  // (anything set for it put back: it isn't made)
        return false;
    }
    // The untucked jersey: its piece both sides, this draw alone (its hem let out over the pants, seen from
    // below on a jump: the inside of the jersey and the pants' open waist were culled - the body see-through).
    if (drawIt && g_drawBothSides && g_cullFace && !g_cullRestore) {
        static const PFN_EnableDisable disable = reinterpret_cast<PFN_EnableDisable>(GetRealGLFunction("glDisable"));
        if (disable) {
            disable(GL_CULL_FACE);
            g_cullRestore = true;
        }
    }
    return drawIt;
}

// Panning blur: the draw about to be made is the followed rider's (or their bike's) - made again into their mask
// right after it (DrawDone), everything set for it still as it was.
DrawCall g_panDraw;
bool     g_panDrawOn = false;
void NotePanDraw(const DrawCall& draw)
{
    const auto mv = g_programModelview.find(g_program);
    if (mv == g_programModelview.end() || mv->second.frame != g_frameNumber || mv->second.kind != ModelviewKind::Scene ||
        mv->second.transposed || !HasTranslation(mv->second.uploaded))
        return;
    const GLfloat* m = mv->second.uploaded;
    float at[3] = { m[12], m[13], m[14] };
    const SkinnedProgram* skin = FindSkinned(g_program);
    if (skin && skin->bones != 0 && skin->positions > 0) {  // (a rider's bones are placed in the world: by the first of them)
        const GLfloat* b = skin->position;
        for (int r = 0; r < 3; ++r)
            at[r] = m[r] * b[0] + m[4 + r] * b[1] + m[8 + r] * b[2] + m[12 + r];
    }
    if (!postfx::PanSubjectNear(at) || !BikeOrRiderDraw(draw, mv->second))
        return;
    if (!real_glDrawElements)
        real_glDrawElements = reinterpret_cast<PFN_DrawElements>(GetRealGLFunction("glDrawElements"));
    if (!real_glDrawArrays)
        real_glDrawArrays = reinterpret_cast<PFN_DrawArrays>(GetRealGLFunction("glDrawArrays"));
    g_panDraw = draw;
    g_panDrawOn = true;
}

void DrawDone()
{
    if (g_panDrawOn) {
        g_panDrawOn = false;
        if (postfx::BeginPanMask()) {
            Replay(g_panDraw);
            postfx::EndPanMask();
        }
    }
    if (g_trickDraw)
        TrickDrawDone();
    if (g_fingersOn)
        FingersDone();
    if (g_untuckUnitRestore) {
        g_untuckUnitRestore = false;
        ActiveTextureReal(kUntuckAttachUnit);
        BindTextureReal(g_boundTextures[kUntuckAttachUnit]);
        ActiveTextureReal(g_activeUnit);
    }
    if (!g_cullRestore)
        return;
    g_cullRestore = false;
    static const PFN_EnableDisable enable = reinterpret_cast<PFN_EnableDisable>(GetRealGLFunction("glEnable"));
    if (enable)
        enable(GL_CULL_FACE);
}

bool NoteDrawTimed(const DrawCall& draw)
{
    ++g_drawSerial;
    // (For the trace: all the mod's own work around the game's draws - timed on every 8th draw, counted
    // 8 times over, as its parts are. Two clock readings around every draw cost ~35 ns: ~0.3 ms a frame
    // by themselves at a busy track's 8000 draws.)
    static unsigned sampled = 0;
    const bool timed = (++sampled & 7) == 0;
    const bool terrain = g_terrain.isTerrain;
    if (!timed) {
        const bool drawIt = NoteDrawInner(draw, false);
        if (!terrain)
            postfx::NoteDrawHooks(0.0);  // (counted)
        return drawIt;
    }
    const auto start = std::chrono::steady_clock::now();
    const bool drawIt = NoteDrawInner(draw, true);
    if (!terrain)
        postfx::NoteDrawHooks(8.0 * std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    return drawIt;
}

// Ground brightness, the light itself: ground turned away from the sun has only the track's ambient light,
// and on some tracks that's next to nothing (0.08, where most have 0.35) - black berms, which brightening
// the picture can't help (nothing to brighten, and Contrast cuts it to black). So the terrain's u_ambient is
// raised with the slider, toward 0.5 at its most, in the track's own ambient colour, and the sun's share
// (u_diffuse) lowered so flat ground in the sun gets as much as before: sunny dirt doesn't wash out. Before the
// game's first terrain draw of the frame, and again if the game gives its own; its own put back when the
// slider's at 100%.
void RaiseGroundAmbient()
{
    GroundAmbient& g = g_groundAmbient;
    const Config& cfg = GetConfig();
    const double brightness = cfg.shaders ? cfg.groundBrightness : 1.0;
    if (g.program == g_program && !g.fresh && g.frame == g_frameNumber && g.brightness == brightness)
        return;
    if (brightness <= 1.0 && !(g.raised && g.program == g_program)) {
        g.frame = g_frameNumber;
        g.brightness = brightness;
        g.fresh = false;
        return;
    }
    if (g.program != g_program) {
        g = GroundAmbient{};
        g.program = g_program;
        if (real_glGetUniformLocation) {
            g.location = real_glGetUniformLocation(g_program, "u_ambient");
            g.diffuse = real_glGetUniformLocation(g_program, "u_diffuse");
            g.light = real_glGetUniformLocation(g_program, "u_light_position");
        }
    }
    g.frame = g_frameNumber;
    g.brightness = brightness;
    g.fresh = false;
    if (g.location < 0 || !real_glUniform4fv)
        return;
    // (The game's own, from what it sent: the mod's uploads here aren't followed.)
    const auto uniforms = g_programUniforms.find(g_program);
    if (uniforms == g_programUniforms.end() || uniforms->second.now.size() <= static_cast<size_t>(g.location) ||
        uniforms->second.now[static_cast<size_t>(g.location)].kind != 5) {
        if (!g.told) {
            g.told = true;
            Log("ground brightness: the game hasn't sent the ground's ambient light (program %u): left as it is", g_program);
        }
        return;
    }
    const std::vector<UniformSlot>& now = uniforms->second.now;
    const GLfloat* own = now[static_cast<size_t>(g.location)].v;
    const auto Vector = [&now](GLint location) {
        const bool known = location >= 0 && static_cast<size_t>(location) < now.size() && now[static_cast<size_t>(location)].kind == 4;
        return known ? now[static_cast<size_t>(location)].v : nullptr;
    };
    const GLfloat* sun = real_glUniform3fv ? Vector(g.diffuse) : nullptr;
    if (brightness <= 1.0) {
        real_glUniform4fv(g.location, 1, own);
        if (sun)
            real_glUniform3fv(g.diffuse, 1, sun);
        g.raised = false;
        return;
    }
    const double most = std::max({ own[0], own[1], own[2] });
    const double add = std::max(0.5 - most, 0.0) * 0.5 * (brightness - 1.0);
    GLfloat raised[4];
    for (int k = 0; k < 3; ++k)
        raised[k] = static_cast<GLfloat>(own[k] + add * (most > 0.01 ? own[k] / most : 1.0));
    raised[3] = own[3];
    real_glUniform4fv(g.location, 1, raised);
    // (What flat ground gets of the sun: its direction, as sent, up in the view it was sent in. As sent means
    // after CorrectLight - in the view as drawn, not the game's camera: measured in the game's, the share was
    // off by however far the two views are apart (15-25 deg on a hard landing, 90 looking round) and the
    // sun's light on the ground was cut to a quarter for those frames - a dark flash.)
    const GLfloat* light = Vector(g.light);
    double view[16], up[3], keep = 1.0;
    if (sun && light && postfx::FrameRenderedView(view, up)) {
        double flat = 0.0;
        for (int r = 0; r < 3; ++r)
            flat += light[r] * (view[r] * up[0] + view[4 + r] * up[1] + view[8 + r] * up[2]);
        const double share = std::max({ sun[0], sun[1], sun[2] }) * flat;
        if (share > 0.02)
            keep = std::min(std::max((share - add) / share, 0.25), 1.0);
        const GLfloat less[3] = { static_cast<GLfloat>(sun[0] * keep), static_cast<GLfloat>(sun[1] * keep), static_cast<GLfloat>(sun[2] * keep) };
        real_glUniform3fv(g.diffuse, 1, less);
    }
    g.raised = true;
    if (!g.told) {
        g.told = true;
        Log("ground brightness: the track's ambient light on the ground %.2f %.2f %.2f, raised to %.2f %.2f %.2f, the sun's x%.2f "
            "(program %u, %.0f%%)", own[0], own[1], own[2], raised[0], raised[1], raised[2], keep, g_program, brightness * 100.0);
    }
}

// The light on the ground, once a frame while sand and dirt are told apart (Config::dirtColor,
// groundBrightness): the terrain program's ambient and sun, as the game sent them.
void NoteGroundLight()
{
    static unsigned frame = 0;
    static GLuint program = 0;
    static GLint ambient = -1, diffuse = -1;
    if (frame == g_frameNumber || !postfx::WantsGroundLightColor() || !real_glGetUniformLocation)
        return;
    frame = g_frameNumber;
    if (program != g_program) {
        program = g_program;
        ambient = real_glGetUniformLocation(g_program, "u_ambient");
        diffuse = real_glGetUniformLocation(g_program, "u_diffuse");
    }
    const auto uniforms = g_programUniforms.find(g_program);
    if (uniforms == g_programUniforms.end())
        return;
    const std::vector<UniformSlot>& now = uniforms->second.now;
    const auto Value = [&now](GLint location, int kind) {
        const bool known = location >= 0 && static_cast<size_t>(location) < now.size() && now[static_cast<size_t>(location)].kind == kind;
        return known ? now[static_cast<size_t>(location)].v : nullptr;
    };
    const GLfloat* shade = Value(ambient, 5);
    const GLfloat* sun = Value(diffuse, 4);
    if (!shade || !sun)
        return;
    double light[3];  // (ground about as steep to the sun as flat ground mostly is)
    for (int k = 0; k < 3; ++k)
        light[k] = std::max(0.0, static_cast<double>(shade[k])) + 0.7 * std::max(0.0, static_cast<double>(sun[k]));
    postfx::NoteGroundLightColor(light);
    static bool told = false;
    if (!told) {
        told = true;
        Log("ground: the light on the ground %.2f %.2f %.2f", light[0], light[1], light[2]);
    }
}

// Green screen (replayui.h): the picture cleared to pure green before the frame's first draw (the window's
// own framebuffer only; the clear colour, colour mask and scissor put back as they were).
void GreenScreenClear()
{
    static unsigned clearedFrame = ~0u;
    if (clearedFrame == g_frameNumber)
        return;
    using GetIntegerv = decltype(&::glGetIntegerv);
    using GetFloatv = decltype(&::glGetFloatv);
    using GetBooleanv = decltype(&::glGetBooleanv);
    using ClearColor = decltype(&::glClearColor);
    using Clear = decltype(&::glClear);
    using ColorMask = decltype(&::glColorMask);
    using IsEnabled = decltype(&::glIsEnabled);
    static const auto getInt = reinterpret_cast<GetIntegerv>(GetRealGLFunction("glGetIntegerv"));
    static const auto getFloat = reinterpret_cast<GetFloatv>(GetRealGLFunction("glGetFloatv"));
    static const auto getBool = reinterpret_cast<GetBooleanv>(GetRealGLFunction("glGetBooleanv"));
    static const auto clearColor = reinterpret_cast<ClearColor>(GetRealGLFunction("glClearColor"));
    static const auto clear = reinterpret_cast<Clear>(GetRealGLFunction("glClear"));
    static const auto colorMask = reinterpret_cast<ColorMask>(GetRealGLFunction("glColorMask"));
    static const auto isEnabled = reinterpret_cast<IsEnabled>(GetRealGLFunction("glIsEnabled"));
    static const PFN_EnableDisable enable = reinterpret_cast<PFN_EnableDisable>(GetRealGLFunction("glEnable"));
    static const PFN_EnableDisable disable = reinterpret_cast<PFN_EnableDisable>(GetRealGLFunction("glDisable"));
    if (!getInt || !getFloat || !getBool || !clearColor || !clear || !colorMask || !isEnabled || !enable || !disable)
        return;
    GLint framebuffer = 0;
    getInt(0x8CA6 /* GL_DRAW_FRAMEBUFFER_BINDING */, &framebuffer);
    if (framebuffer != 0)
        return;  // (not the picture: a draw of the game's into a texture)
    clearedFrame = g_frameNumber;
    GLfloat was[4] = {};
    GLboolean mask[4] = {};
    getFloat(GL_COLOR_CLEAR_VALUE, was);
    getBool(GL_COLOR_WRITEMASK, mask);
    const GLboolean scissor = isEnabled(GL_SCISSOR_TEST);
    if (scissor)
        disable(GL_SCISSOR_TEST);
    colorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    clearColor(0.0f, 1.0f, 0.0f, 1.0f);
    clear(GL_COLOR_BUFFER_BIT);
    clearColor(was[0], was[1], was[2], was[3]);
    colorMask(mask[0], mask[1], mask[2], mask[3]);
    if (scissor)
        enable(GL_SCISSOR_TEST);
}

// Green screen: a draw kept only if it's a rider (drawn with bones) or a bike's part (BikeOrRiderDraw).
bool GreenScreenKeeps(const DrawCall& draw)
{
    if (g_terrain.isTerrain)
        return false;
    if (const SkinnedProgram* skin = FindSkinned(g_program))
        if (skin->bones != 0)
            return true;
    const auto mv = g_programModelview.find(g_program);
    const bool scene3d = mv != g_programModelview.end() && mv->second.frame == g_frameNumber && mv->second.kind == ModelviewKind::Scene &&
                         !mv->second.transposed && HasTranslation(mv->second.uploaded);
    return scene3d && BikeOrRiderDraw(draw, mv->second);
}

bool NoteDrawInner(const DrawCall& draw, bool timed)
{
    if (replayui::GreenScreenNow()) {
        GreenScreenClear();
        if (!GreenScreenKeeps(draw)) {
            if (IsDumping())
                DumpCall("^ SKIPPED  green screen: not a bike or a rider");
            return false;
        }
    }
    // (For the trace: every 8th draw's own parts timed - snapshots, checks, bones, wheels, shadow,
    // dirt, wet - each counted 8 times over; see postfx::NoteDrawParts.)
    LARGE_INTEGER partAt = {};
    if (timed)
        QueryPerformanceCounter(&partAt);
    const auto Part = [&](int k) {
        if (!timed)
            return;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        postfx::NoteDrawPart(k, now.QuadPart - partAt.QuadPart);
        partAt = now;
    };
    // Everything drawn so far this frame is the sky (and what sits at infinity with it): a picture of
    // it for the effects, before the first draw placed in the world (the terrain, or anything moved).
    // And everything solid, at the first see-through draw placed in the world once the terrain's done
    // (a tree's leaves or trunk, dust): what's drawn see-through after is told apart.
    const bool skyShot = postfx::WantsSkyShot();
    const bool seeShot = !g_depthWrites && !g_terrain.isTerrain && postfx::WantsSeeThroughShot();
    if (skyShot || seeShot) {
        bool placed = g_terrain.isTerrain;
        if (!placed) {
            const auto mv = g_programModelview.find(g_program);
            placed = mv != g_programModelview.end() && mv->second.frame == g_frameNumber && mv->second.kind == ModelviewKind::Scene &&
                     HasTranslation(mv->second.raw);
        }
        if (placed && skyShot)
            postfx::SnapshotSky();
        if (placed && seeShot) {
            DumpCall("v (the next draw) takes the see-through snapshot: what's drawn after it without depth is told apart");
            postfx::SnapshotSeeThrough();
        }
    }
    // (Not a glow added onto the picture - a supercross stadium's light haze, a tower's glow: only light
    // over what's behind it. Kept for its own depth, it stood in front of the ground and the ground's
    // look went from under it - the game's own ground showing through in the glow's shape.)
    if (!g_depthWrites && !g_terrain.isTerrain && postfx::WantsSeeThroughDepth() && !(g_blending && g_adding))
        KeepSeeThrough(draw);
    Part(0);
    if (!g_terrain.isTerrain && postfx::WantsSceneEnd())
        CheckSceneEnd();
    if (timed)  // (the scene's end - the shadow flush, the effects - timed on its own: not in the parts)
        QueryPerformanceCounter(&partAt);
    if (!g_terrain.isTerrain) {
        if (postfx::HidesGameFlare() && IsGameFlare()) {
            DumpCall("^ SKIPPED  the game's lens flare (a time of day is set)");
            return false;
        }
        if (LeaveOutGameOverlay(draw))
            return false;
        if (g_flagReportFrame == g_frameNumber) {  // (F11: around the flaggers)
            NoteFlagReportDraw();
            NoteFlagReportCount(draw.count);
        }
        if (IsDumping()) {
            const auto mv = g_programModelview.find(g_program);
            const bool fresh = mv != g_programModelview.end() && mv->second.frame == g_frameNumber;
            DumpCall("%s prog=%u mode=0x%X count=%d first=%d vertexArray=%u tex0=%u at=%.2f,%.2f,%.2f%s%s",
                     draw.kind == DrawCall::Elements ? "glDrawElements" : draw.kind == DrawCall::Arrays ? "glDrawArrays" : "glDrawRangeElements",
                     g_program, draw.mode, draw.count, draw.first, g_vao, g_boundTextures[0],
                     fresh ? mv->second.uploaded[12] : 0.0f, fresh ? mv->second.uploaded[13] : 0.0f, fresh ? mv->second.uploaded[14] : 0.0f,
                     g_blending ? " blend" : "", g_depthWrites ? "" : "  SEE-THROUGH");
        }
        // (For the trace: a 3D object after the effects were applied this frame gets no shadow.)
        if (postfx::SceneApplied()) {
            const auto mv = g_programModelview.find(g_program);
            if (mv != g_programModelview.end() && mv->second.frame == g_frameNumber && mv->second.kind == ModelviewKind::Scene &&
                HasTranslation(mv->second.raw))
                postfx::NoteDrawAfterScene(g_program);
        }
        Part(1);
        PrepareSkinnedDraw(draw);
        Part(2);
        // Every bike's wheels (lobby_wheels.h): this rigid 3D draw, by its mesh and where it is.
        {
            const auto mv = g_programModelview.find(g_program);
            const bool scene = mv != g_programModelview.end() && mv->second.frame == g_frameNumber &&
                               mv->second.kind == ModelviewKind::Scene && !mv->second.transposed && HasTranslation(mv->second.raw);
            if (scene && !StaticDraw(draw)) {
                const SkinnedProgram* skin = FindSkinned(g_program);
                lobby::NoteNotRigid(skin && skin->positionLoc >= 0 && skin->bones != 0 ? 1 : 2);
            }
            if (scene && StaticDraw(draw)) {
                const auto element = g_elementBuffers.find(g_vao);
                const GLuint elements = element != g_elementBuffers.end() ? element->second : 0;
                if (lobby::NoteRigidDraw(g_program, g_vao, elements, draw, mv->second.raw)) {
                    DrawBounds bounds;  // (a wheel's shape: its axle's centre and its tire's radius)
                    const bool ok = MeasureDraw(draw, bounds);
                    lobby::GiveBounds(g_program, g_vao, elements, draw, ok, bounds.lo, bounds.hi);
                }
            }
        }
        Part(3);
        if (postfx::WantsShadowCasters() || postfx::WantsWheelMask()) {
            // (For the trace: timed on every 8th draw, counted 8 times over, as the parts are. Two clock
            // readings around every draw cost ~35 ns - ~0.2 ms a frame on a busy track by themselves.)
            if (timed) {
                const auto castStart = std::chrono::steady_clock::now();
                CastShadow(draw);
                postfx::NoteCastNowMs(8.0 * std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - castStart).count());
            } else {
                CastShadow(draw);
            }
        }
        Part(4);
        PaintBikeDirt(draw, PaintTireDirt(draw));
        Part(5);
        PaintWet();
        PaintModelLook(draw);
        if (g_depthWrites && postfx::WantsPanMask())
            NotePanDraw(draw);
        Part(6);
        return true;
    }
    NoteGroundLight();
    RaiseGroundAmbient();
    const auto found = g_elementBuffers.find(g_vao);
    const GLuint elementBuffer = found != g_elementBuffers.end() ? found->second : 0;
    if (IsDumping())
        DumpCall("%s prog=%u mode=0x%X count=%d type=0x%X offset=%p first=%d vertexArray=%u elementBuffer=%u",
                 draw.kind == DrawCall::Elements ? "glDrawElements" : draw.kind == DrawCall::Arrays ? "glDrawArrays" : "glDrawRangeElements",
                 g_program, draw.mode, draw.count, draw.type, draw.indices, draw.first, g_vao, elementBuffer);

    std::vector<GamePatch>& patches = g_terrain.patches;
    if (patches.empty())
        patches.reserve(512);
    if (patches.empty() || !SamePatch(patches.back().patch, g_terrain.current) || patches.back().vao != g_vao) {
        patches.emplace_back();
        patches.back().patch = g_terrain.current;
        patches.back().vao = g_vao;
    }
    GamePatch& patch = patches.back();
    if (patch.drawCount < kMaxPatchDraws)
        patch.draws[patch.drawCount++] = draw;
    else
        patch.replayable = false;
    if (draw.kind != DrawCall::Arrays && elementBuffer == 0)
        patch.replayable = false;
    return true;
}

bool EndShaderFrame()
{
    g_deferredCasters.clear();  // a frame whose shadows weren't applied
    g_seeThroughDraws.clear();
    g_seeThroughSkipped = 0;
    ClearUniformSnaps();
    g_nearDraws.clear();
    g_riderDraws.clear();
    g_casterBones.clear();
    g_castAtOnce = 0;
    // A terrain pass still open at the end of the frame isn't filled in, only forgotten.
    g_ground.open = static_cast<int>(g_terrain.patches.size());
    g_terrain.patches.clear();
    // Once per look away: what the ground fill did, so a plain log shows it.
    if (g_terrain.lookingAway && !g_groundLogged) {
        g_groundLogged = true;
        Log("terrain: view %.0f deg from the game camera: %d pass(es), the game drew %d patches, %d filled in (%s), %d left open",
            g_ground.awayDeg, g_ground.passes, g_ground.game, g_ground.filled, g_ground.note[0] ? g_ground.note : "-",
            g_ground.open);
    } else if (!g_terrain.lookingAway && g_ground.awayDeg >= 0) {
        g_groundLogged = false;
    }
    g_terrain.haveEye = false;
    g_terrain.lookingAway = false;
    const bool captured = g_camera.capturedThisFrame;
    // The mod's own camera ran this frame (with the mod off the look keys may still have turned
    // the game's: captured, but no bike tracker, replay camera or camera trace).
    const bool modCamera = captured && GetConfig().enabled;
    if (modCamera && replay::Current() == replay::Mode::Off)
        bike::EndFrame(camera::GameTime(), camera::FrameInterval());
    if (IsDumping())
        Log("  shader path: camera %s, %d '%s' uploads corrected, %d sky preview(s), %d other rotation-only draw(s)",
            captured ? "found" : "NOT found", g_camera.correctedThisFrame, GetConfig().modelviewUniform,
            g_camera.previews, g_camera.otherRotations);
    TraceFrame(modCamera);
    g_ground = GroundStats{};
    // (The replay cameras look for replays with the first person mod off too: "no camera" there would
    // stop the detection every frame, and a replay was never found.)
    const Config& endCfg = GetConfig();
    replay::EndFrame(camera::ContentTime(),
                     captured && (endCfg.enabled || endCfg.replayCameras || endCfg.replayThirdLock || endCfg.replayControls));
    if (g_flagReportFrame != 0 && g_flagReportFrame == g_frameNumber)
        WriteFlagReport();
    camera::FrameTick();
    // The game has no look keys: the controller (the binds on the KEYBINDS tab, the d-pad unless
    // changed) turns the head for the next frame. Polled while the menu is open too, for binding.
    camera::Look look = camera::Look::Ahead;
    const Config& lookCfg = GetConfig();
    const bool trickPad = (lookCfg.supermanTrick && lookCfg.trickControl != gamepad::kNone) || (lookCfg.nacTrick && lookCfg.nacControl != gamepad::kNone) ||
                          (lookCfg.tearOff && lookCfg.tearOffControl != gamepad::kNone);
    if (lookCfg.controllerLook || OverlayPanelOpen() || (lookCfg.dabIndicator && dab::NeedsGamepad()) ||
        brake::NeedsGamepad() || trickPad) {
        gamepad::Poll();
        if (lookCfg.controllerLook) {
            const bool left = gamepad::IsDown(lookCfg.lookLeftControl);
            const bool right = gamepad::IsDown(lookCfg.lookRightControl);
            look = gamepad::IsDown(lookCfg.lookBackControl) ? camera::Look::Back
                 : left != right ? (left ? camera::Look::Left : camera::Look::Right)
                 : camera::Look::Ahead;
        }
    }
    camera::SetLook(look);
    if (lookCfg.AirTricks() || lookCfg.tearOff || g_trick.ready || g_tear.ready)  // (a frame more once both are off)
        TrickFrame(lookCfg);
    // The mod off, a look just asked for: the next frame's sky, drawn before its camera is
    // known, is to turn with it from its first frame, so a correction (none yet) is on.
    if (LookOnly(lookCfg) && look != camera::Look::Ahead && captured && !g_camera.haveCorrection) {
        for (int i = 0; i < 16; ++i)
            g_camera.correction[i] = g_camera.rotationOnly[i] = (i % 5 == 0) ? 1.0 : 0.0;
        g_camera.haveCorrection = true;
    }
    // The brake squeal (brake.h): the brakes just read, your speed as postfx follows your rider.
    {
        double speed = 0;
        const bool haveSpeed = postfx::RiderSpeed(speed);
        brake::Update(haveSpeed, speed);
    }
    // The rain's sound and its lightning's (thunder.h): the sound output on while either is heard -
    // only out on a track (the game's 3D camera seen in the last half second), never in its menus.
    {
        static std::chrono::steady_clock::time_point lastScene{};
        static bool sceneSeen = false;
        const auto nowTime = std::chrono::steady_clock::now();
        if (captured) {
            lastScene = nowTime;
            sceneSeen = true;
        }
        const bool onTrack = sceneSeen && nowTime - lastScene < std::chrono::milliseconds(500);
        g_onTrack = onTrack;
        const Config& c = GetConfig();
        const bool rain = onTrack && c.shaders && c.weather == kWeatherRain;
        const bool snow = onTrack && c.shaders && c.weather == kWeatherSnow;
        // (The snowstorm: louder the harder it snows and blows; silent with neither.)
        const double storm = std::sqrt(std::fmin(0.6 * c.snowfall + 0.6 * c.snowWind, 1.0));
        // (Your tires in the snow: heard from walking pace, nearly all of it by 5 m/s, only a little
        // louder and brighter beyond - never loud at speed. Nothing in the air, or standing still.)
        double speed = 0.0, rolling = 0.0;
        // (Asked once a frame - it keeps its own state - when either sound needs your tires on the ground.)
        const bool wantGround = (snow && c.snowTires > 0.0) || (onTrack && c.dirtSlide > 0.0 && !snow);
        const bool onGround = wantGround && postfx::TiresRolling(speed);
        if (snow && c.snowTires > 0.0 && onGround) {
            const auto Smooth = [](double a, double b, double x) {
                const double t = std::fmin(std::fmax((x - a) / (b - a), 0.0), 1.0);
                return t * t * (3.0 - 2.0 * t);
            };
            rolling = Smooth(0.3, 5.0, speed) * (0.8 + 0.2 * Smooth(5.0, 15.0, speed));
        }
        const double tiresBright = 0.5 * std::fmin(speed / 20.0, 1.0);
        // (Your tires sliding on the dirt as you brake: on the ground only; not in the snow, its own
        // tire sound is there.)
        const double slide = onTrack && !snow ? c.dirtSlide : 0.0;
        const double sliding = onGround ? brake::Sliding() : 0.0;
        // (The wind as you ride: on a track, at your rider's speed - nothing while it isn't seen.)
        const double wind = onTrack ? c.windSound : 0.0;
        double riderSpeed = 0.0;
        if (wind > 0.0 && !postfx::RiderSpeed(riderSpeed))
            riderSpeed = 0.0;
        thunder::Update(rain && c.lightning > 0.0 ? c.lightningSound : 0.0,
                        rain ? c.rainSound * std::sqrt(c.rainfall) : 0.0, snow ? c.snowSound * storm : 0.0,
                        snow ? c.snowTires : 0.0, rolling, tiresBright, slide, sliding, wind, riderSpeed);
    }

    // No camera this frame (menu, effect off): don't carry a stale correction into the
    // next frame's sky.
    if (!captured)
        g_camera.haveCorrection = false;
    g_camera.capturedThisFrame = false;
    // The game's HUD and cursor (LeaveOutGameOverlay): this frame's 3D scene, and the cursor.
    if (IsDumping() && (g_hudSkipped || g_cursorSkipped))
        Log("  hud: %d HUD draw(s) and %d cursor draw(s) left out", g_hudSkipped, g_cursorSkipped);
    if (GetConfig().hidePitBoard || GetConfig().hideGameSpeedo || GetConfig().hideCursor)
        UpdateGameMenu();
    else
        g_gameMenu.open = false;
    g_sceneOnScreen = g_shaderViewSet;
    g_hudSkipped = g_cursorSkipped = 0;
    if (GetConfig().hideCursor)
        LearnCursor();
    {
        const auto lobbyStart = std::chrono::steady_clock::now();
        lobby::FrameEnd(g_haveLobbyView ? g_lobbyView : nullptr, camera::ContentTime());
        postfx::NoteLobbyMs(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - lobbyStart).count());
    }
    g_haveLobbyView = false;
    ++g_frameNumber;
    g_shaderViewSet = false;
    g_camera.havePreview = false;
    g_camera.skyAngle = 0;
    g_camera.previews = 0;
    g_camera.otherRotations = 0;
    g_camera.correctedThisFrame = 0;
    return captured;
}

bool SceneOnScreen()
{
    return g_sceneOnScreen.load(std::memory_order_relaxed);
}

bool GameMenuOverScene()
{
    return g_gameMenu.open;
}

bool GameMenuPageShown()
{
    return g_gameMenu.open && g_gameMenu.sawMenu;
}

const char* GameOverlayStatusText()
{
    const Config& cfg = GetConfig();
    if (!cfg.hidePitBoard && !cfg.hideGameSpeedo && !cfg.hideCursor)
        return "";
    static char text[200];
    // (Which of them: the pit board, the speedometer or both. "Not seen": its picture not drawn yet.)
    const bool both = cfg.hidePitBoard && cfg.hideGameSpeedo;
    const char* what = both ? "PIT BOARD + SPEEDOMETER" : cfg.hidePitBoard ? "PIT BOARD" : "SPEEDOMETER";
    const bool seen = (cfg.hidePitBoard && GameHudPartSeen(1)) || (cfg.hideGameSpeedo && GameHudPartSeen(2));
    char hud[96] = "";
    if (cfg.hidePitBoard || cfg.hideGameSpeedo)
        snprintf(hud, sizeof hud, "%s: %s", what, g_gameMenu.open ? "SHOWN WITH THE GAME'S MENU" : seen ? "HIDDEN WHILE RIDING" : "NOT SEEN YET");
    const char* cursor = !cfg.hideCursor ? ""
                       : g_cursorSignature ? "CURSOR: FOUND, HIDDEN WHILE RIDING (MOVE THE MOUSE TO SHOW IT)"
                                           : "CURSOR: HIDDEN WHILE RIDING (MOVE THE MOUSE TO SHOW IT)";
    snprintf(text, sizeof text, "%s%s%s", hud, hud[0] && cursor[0] ? "   \xB7   " : "", cursor);
    return text;
}

bool OnTrack() { return g_onTrack.load(); }

bool GameShifterKey(unsigned long long& key)
{
    if (g_shifterFrame == 0 || g_shifterKey == 0 || g_frameNumber - g_shifterFrame > 1)
        return false;
    key = g_shifterKey;
    return true;
}

}  // namespace mxcam
