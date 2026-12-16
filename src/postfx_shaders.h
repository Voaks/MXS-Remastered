// postfx_shaders.h
//   GLSL for the post-processing passes (postfx.cpp). Every fragment shader is compiled as
//   "#version 150" (or 130) + kPrelude + its body, and drawn as one fullscreen triangle.
//
//   Conventions: v_uv is 0..1 with y up (OpenGL). Depth is the window depth buffer (0..1). View
//   space is the camera's: x right, y up, looking down -z. Colours in the HDR buffers are linear;
//   the game's image is taken as gamma 2.2 and turned back at the end.
#pragma once

namespace mxcam {
namespace postfx {
namespace shaders {

constexpr const char* kVertex = R"GLSL(
in vec2 a_pos;
out vec2 v_uv;
void main()
{
    v_uv = a_pos * 0.5 + 0.5;
    gl_Position = vec4(a_pos, 0.0, 1.0);
}
)GLSL";

// Shared by every fragment shader.
constexpr const char* kPrelude = R"GLSL(
in vec2 v_uv;
out vec4 o_color;
uniform mat4  u_invProj;   // clip -> view
uniform mat4  u_proj;      // view -> clip
uniform vec2  u_texel;     // 1 / full resolution
uniform float u_skyDepth;  // depth values at or above this are the sky

// A colour from a float target, made safe: a NaN or an infinity (one bad pixel, a division by nothing in
// some effect) spread by the passes that gather from many pixels - bloom most of all, level by level -
// into solid black blocks round a rider (players saw it spectating another rider). Nothing there instead.
vec3 Finite(vec3 v)
{
    return (any(isnan(v)) || any(isinf(v))) ? vec3(0.0) : clamp(v, vec3(0.0), vec3(65000.0));
}

vec3 ViewPos(vec2 uv, float d)
{
    vec4 p = u_invProj * vec4(uv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);
    return p.xyz / p.w;
}

// Distance in front of the camera (positive), from a depth buffer value.
float LinearZ(float d)
{
    float z = min(d, 0.9999999) * 2.0 - 1.0;
    float vz = u_invProj[2][2] * z + u_invProj[3][2];
    float vw = u_invProj[2][3] * z + u_invProj[3][3];
    return -vz / vw;
}

vec2 Project(vec3 p)
{
    vec4 c = u_proj * vec4(p, 1.0);
    return c.xy / c.w * 0.5 + 0.5;
}

// Interleaved gradient noise: a cheap per-pixel rotation for sample patterns.
float Noise(vec2 pixel)
{
    return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

float Luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
bool IsSky(float d) { return d >= u_skyDepth; }
bool OnScreen(vec2 uv) { return uv.x >= 0.0 && uv.y >= 0.0 && uv.x <= 1.0 && uv.y <= 1.0; }

// Surface normal (view space) from the depth buffer: of the two neighbours on each axis, the
// one on the same surface (smaller depth step) is used, so silhouettes don't bend it.
vec3 NormalAt(sampler2D depth, vec2 uv, vec3 p)
{
    vec2 dx = vec2(u_texel.x, 0.0), dy = vec2(0.0, u_texel.y);
    vec3 pr = ViewPos(uv + dx, textureLod(depth, uv + dx, 0.0).r);
    vec3 pl = ViewPos(uv - dx, textureLod(depth, uv - dx, 0.0).r);
    vec3 pu = ViewPos(uv + dy, textureLod(depth, uv + dy, 0.0).r);
    vec3 pd = ViewPos(uv - dy, textureLod(depth, uv - dy, 0.0).r);
    vec3 ddx = abs(pr.z - p.z) < abs(p.z - pl.z) ? pr - p : p - pl;
    vec3 ddy = abs(pu.z - p.z) < abs(p.z - pd.z) ? pu - p : p - pd;
    return normalize(cross(ddx, ddy));
}
)GLSL";

// ---- Ambient occlusion + screen-space sun shadows (half resolution) -> RG ------------------
constexpr const char* kLighting = R"GLSL(
uniform sampler2D u_depth;
uniform vec3  u_sunView;      // toward the light, view space
uniform float u_aoOn;
uniform float u_aoRadius;     // m
uniform float u_shadowOn;
uniform float u_shadowLength; // m

float AmbientOcclusion(vec3 p, vec3 n, float noise)
{
    const int kSamples = 12;
    vec3 t = normalize(abs(n.y) < 0.99 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0)));
    vec3 b = cross(n, t);
    float z = -p.z;
    float occlusion = 0.0;
    for (int i = 0; i < kSamples; ++i) {
        float f = (float(i) + 0.5) / float(kSamples);
        float phi = float(i) * 2.39996323 + noise * 6.2831853;
        float r = sqrt(f);
        vec3 dir = t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(1.0 - f);  // cosine-weighted
        float s = fract(float(i) * 0.618034 + noise);
        vec3 q = p + dir * (u_aoRadius * mix(0.12, 1.0, s * s));
        vec2 uv = Project(q);
        if (!OnScreen(uv))
            continue;
        float sceneZ = LinearZ(textureLod(u_depth, uv, 0.0).r);
        float range = smoothstep(0.0, 1.0, u_aoRadius / max(abs(z - sceneZ), 1e-4));
        occlusion += sceneZ < -q.z - (0.02 * u_aoRadius + 0.0015 * z) ? range : 0.0;
    }
    float ao = 1.0 - occlusion / float(kSamples);
    return mix(ao, 1.0, smoothstep(60.0, 120.0, z));
}

// 1 = lit, 0 = something on screen stands between this point and the sun.
float SunShadow(vec3 p, vec3 n, float noise)
{
    const int kSteps = 24;
    float z = -p.z;
    vec3 origin = p + n * (0.015 + 0.0015 * z);
    for (int i = 0; i < kSteps; ++i) {
        float f = (float(i) + noise) / float(kSteps);
        vec3 r = origin + u_sunView * (u_shadowLength * f * f + 0.02);
        if (r.z > -0.05)
            break;
        vec2 uv = Project(r);
        if (!OnScreen(uv))
            break;
        float sceneZ = LinearZ(textureLod(u_depth, uv, 0.0).r);
        float rayZ = -r.z;
        float behind = rayZ - sceneZ;  // > 0: the surface seen there is in front of the ray
        if (behind > 0.02 + 0.004 * rayZ && behind < 0.5 + 0.03 * rayZ) {
            vec2 e = min(uv, 1.0 - uv);
            float edge = smoothstep(0.0, 0.06, min(e.x, e.y));
            return 1.0 - edge * (1.0 - 0.5 * f * f);
        }
    }
    return 1.0;
}

void main()
{
    // At half resolution each pixel here reads exactly one of the depth's pixels (the bottom left of
    // its 2 x 2), and its neighbours one full pixel away: its own centre falls on the line between two
    // of the depth's rows, and which one was read came down to rounding. On rows where it and the one
    // beside it read the same depth the ground looked tilted, its AO dark: evenly spaced lines across
    // the screen at some sizes (1920 x 1080 among them, full screen).
    vec2 uv = (floor(gl_FragCoord.xy) * 2.0 + 0.5) * u_texel;
    float d = textureLod(u_depth, uv, 0.0).r;
    if (IsSky(d)) {
        o_color = vec4(1.0);
        return;
    }
    vec3 p = ViewPos(uv, d);
    vec3 n = NormalAt(u_depth, uv, p);
    float noise = Noise(gl_FragCoord.xy);
    float ao = u_aoOn > 0.5 ? AmbientOcclusion(p, n, noise) : 1.0;
    float lit = 1.0;
    if (u_shadowOn > 0.5 && dot(n, u_sunView) > 0.05) {
        lit = SunShadow(p, n, noise);
        lit = mix(lit, 1.0, smoothstep(80.0, 150.0, -p.z));
    }
    o_color = vec4(ao, lit, 0.0, 1.0);
}
)GLSL";

// ---- Composite: dirt detail, AO, shadows, time of day (sky and grading) -> linear HDR -------
constexpr const char* kComposite = R"GLSL(
uniform sampler2D u_color;
uniform sampler2D u_depth;
uniform sampler2D u_terrainDepth;
uniform sampler2D u_light;      // half resolution: AO, sun
uniform sampler2D u_detail;     // tiling dirt detail: normal xy, height, albedo
uniform sampler2D u_detailFrag; // Dirt texture woodchip / rocky: r how much of a texel is a fragment (a chip, a stone), g its tone (times r)
uniform float u_fragOn;         // 0: none (default, hardpack)
uniform vec3  u_fragDark, u_fragLight;  // a fragment's colour, dark to light tone, over the ground's own brightness
uniform sampler2D u_skyShot;    // the window's image once the game had drawn its sky (SnapshotSky)
uniform float u_skyShotOn;
uniform sampler2D u_seeShot;    // and at the first see-through draw after the terrain (SnapshotSeeThrough)
uniform sampler2D u_seeDepth;
uniform float u_seeShotOn;
uniform sampler2D u_ownDepth;   // the see-through draws' own depth, drawn again into ours (SeeThroughDepth)
uniform float u_ownDepthOn;
uniform float u_ownDepthUsed;   // see-through draws are drawn again for their own depth (on whether or not any was this frame)
uniform vec2  u_halfTexel;
uniform float u_depthOk;        // depth and projection known: depth-based effects possible
uniform float u_lightOn;
uniform float u_ao;
uniform float u_shadow;
uniform float u_dirt;
uniform float u_dirtScale;
uniform float u_ultra;          // Config::dirtTexture hardpack: the ground's detail further out, stronger, with patches
// The ground's patterns are laid over the world at fixed frequencies (per game unit): the detail
// texture's scales and the procedural noises (kPattern* below, postfx.cpp's kPatterns). The
// world position the shader has is the camera's wrapped every 64 units (float precision) plus the
// pixel's offset from it, and a pattern's phase can't be taken from that: it jumped at every wrap,
// the whole ground's texture changing under you every 20 m. Each pattern's phase at the camera's
// true position comes from the CPU instead, in double precision, as its whole part and fraction.
uniform float u_freq[24];
uniform vec3  u_phaseI[24];
uniform vec3  u_phaseF[24];
uniform float u_haveTerrain;
uniform sampler2D u_markMap;    // tire marks on the ground (see postfx.cpp: TireMarks)
uniform float u_marks;          // 0 = off
uniform float u_markDepth;      // m at the deepest: what the map's groove values measure down
uniform vec2  u_markCam;        // the camera in the map's window, in texels
uniform vec2  u_markPhys;       // where the window's corner is in the (wrapping) texture
uniform vec3  u_markU, u_markV; // the map's axes, view space
uniform vec3  u_markUW, u_markVW; // and world space
uniform float u_markTexel;      // m
uniform float u_markSize;       // texels
uniform float u_markBlend;      // m: the fade before the window's edge (kMarkBlend; a few m when the
                                // window holds every rut ridden: postfx.cpp, kMarkFitMargin)
uniform float u_tireDirt;       // 0..1
uniform float u_metre;          // game units per metre (MX Simulator: feet)
uniform float u_wheelOn[2];     // 0 rear, 1 front
uniform mat4  u_wheelLocal[2];  // view space -> the wheel's own (axle along x, turning with it)
uniform float u_wheelRadius[2]; // m, to the outside of the tire
uniform sampler2D u_wheelMask;    // depth of your wheels as the game drew them (tire dirt goes only there)
uniform float u_wheelMaskOn;
uniform float u_wheelStretch[2];// 1 standing still; smaller the faster it turns (the mud blurs into rings)
uniform mat3  u_viewToWorld;
uniform vec3  u_camWrapped;     // camera position, wrapped to keep the numbers small
uniform vec3  u_up;
uniform vec3  u_lightWorld;     // toward the light the scene is lit by
uniform vec3  u_sunWorld;
uniform vec3  u_moonWorld;
uniform float u_tod;            // 1: the time of day grades the picture and paints the sky
uniform vec3  u_tint;
uniform float u_exposure;
uniform float u_desaturate;
uniform float u_day;
uniform float u_golden;
uniform float u_night;
uniform float u_haze;
uniform float u_nightLevel;  // how bright the night is (1 = default)
uniform float u_time;
uniform float u_pixelAngle;     // radians per pixel
uniform sampler2DShadow u_shadowMap;  // depth seen from the sun (shadow map)
uniform float u_shadowMapOn;
uniform float u_shadowView;     // Config::shadowView: a debug view of the detailed shadows (0 off)
uniform mat4  u_viewToShadow[4];  // view space -> each cascade's clip space (the sun's)
uniform float u_shadowTexel;      // one texel of the whole map (the cascades are its 2 x 2 tiles)
uniform float u_shadowBias[4];
uniform float u_shadowTexelWorld[4];  // one texel of each cascade on the ground, game units
uniform float u_shadowSoft;     // 0..1: how soft detailed shadows' edges are (Config::shadowSoftness)
uniform float u_shadowGround;   // 1: ground turned from the sun shaded (Config::shadowGround)
uniform float u_groundBright;   // 1..3: the ground alone brighter (Config::groundBrightness)
uniform float u_dirtColor;      // 0..2: how strong the dirt's colour is, 1 as the track has it (Config::dirtColor)
uniform vec3  u_dirtShade;      // the dirt's new colour (linear, luma 1) (Config::dirtShade)
uniform float u_dirtShadeLight; // and how bright, next to the track's own dirt; 0: as the track has it
uniform sampler2D u_tillMap;    // tilled dirt (tilled.h): r how far left (+) or right of a ridden line (game units), g how surely
uniform float u_till;           // 0: off (or nothing to go by yet)
uniform vec2  u_tillCam;        // the camera in the map, texels
uniform vec3  u_tillU, u_tillV; // the world's x and z in view space, over the map's texel (texels a unit)
uniform float u_tillSize;       // the map's texels to a side
uniform float u_tillTexel;      // and its texel, game units
uniform float u_paintYellow;    // the loaded track's own paint's yellow (tilled.h PaintYellow; -1: not known, or a sand track)
uniform vec3  u_dirtLight;      // takes the colour of the track's light out of the ground's (1 1 1: white light)
uniform float u_shadowCast;     // 0: nothing cast into the map (bikes and objects both off): not looked up
uniform vec3  u_lightView;      // toward the light, view space
uniform float u_headlight;      // 0 = off
uniform int   u_headCount;      // headlights: yours first, then the nearest other bikes'
uniform vec3  u_headPos[12];    // view space: the front plate
uniform vec3  u_headDir[12];    // view space: where the beam points
uniform vec3  u_headRight[12];  // view space: the beam's own right and up (across the bike)
uniform vec3  u_headUp[12];
uniform float u_headPower[12];  // each one's strength (0..1: fading in and out as bikes are found and lost)
uniform vec3  u_headBeam;       // radians: the beam's half-width, the middle of it below level, its half-height
uniform vec3  u_headColor;      // the light's colour (white or amber, Config::headlightAmber)
uniform float u_headReach;      // how far it reaches (1 = level; more aimed up, less aimed down)
uniform int   u_stadiumCount;   // the stadium lights (Config::stadiumLights): the nearest light towers' (a pole's lamps as one)
uniform vec3  u_stadiumPos[16]; // view space: the lamps' middle
uniform vec3  u_stadiumAim[16]; // view space: where they shine (down and in, toward the track)
uniform vec3  u_stadiumColor[16]; // their colour x how many lamps (x the setting's strength)
uniform float u_stadiumReach;   // game units: half as bright this far off
uniform float u_snow;           // WEATHER: 0..1 snow on the ground and an overcast sky (0: no weather)
uniform float u_snowAmount;     // how much of it lies on the ground (Config::snowAmount: 0.75 the snow as it was made)
uniform float u_snowDepth;      // how deep (Config::snowDepth, 0..1: a dusting .. deep)
uniform vec4  u_riderSpots[32];  // every bike and rider drawn (view space; w: how far round it), no snow on them
uniform int   u_riderSpotCount;
uniform float u_leaves;         // WEATHER autumn: how many leaves lie on the ground (Config::leafAmount; 0 off)
uniform sampler2D u_leafTex;    // leaf litter (tiling): r how much is a leaf, g its colour, b its shade, a which leaf (0..1)
uniform vec2  u_leafPhaseA, u_leafPhaseB;  // the two (turned) leaf layers' phase at the camera (CPU, double)
uniform float u_overcast;       // WEATHER: 0..1 how overcast the sky is (snow or rain)
uniform float u_weatherHaze;    // 0..1 the haze the falling snow or rain makes in the distance
uniform vec3  u_weatherFog;     // that haze's colour (as bright as the light of the time of day)
uniform float u_rain;           // WEATHER: 1 = rain (a darker sky, wet ground, puddles)
uniform float u_rainfall;       // 0..1 how hard it rains (the rings in the puddles)
uniform float u_wet;            // 0..1 how wet the ground is (Config::wetness)
uniform float u_puddles;        // 0..1 how much standing water
uniform float u_reflect;        // 0..1 how strongly the water and the wet ground reflect
uniform float u_flash;          // WEATHER: how bright the lightning's flash is now (0: none; 1 a close strike's)
uniform vec3  u_flashDir;       // world: toward the cloud it lit (above the strike)
uniform float u_flashSpread;    // how tightly the lit cloud gathers round it (more: a far strike's, smaller)
uniform vec3  u_flashColour;    // its light (a cold white)
)GLSL" R"GLSL(
uniform sampler2DArray u_realTex;  // EXPERIMENTAL dirt (postfx.cpp MakeExpDirt): layer 0 realistic, 1 loose; normal xy, height (1 the top), tone
uniform float u_real;           // Config::realDirt 0..1 (0: off)
uniform float u_realDepth;      // Config::dirtDepth 0..1: how deep its relief reads (parallax; 0 flat)
uniform float u_loose;          // Config::looseDirt 0..1: loose clumps on steep faces (0: off)
uniform float u_tread;          // Config::treadPrints: 1 the knobs' prints in the ruts
uniform float u_sunLook;        // Config::sunLight 0..1 (by the daylight): the sunlit warmer, the shade cooler and deeper (0: off)

// 1 = lit, 0 = in the shadow of something the sun's view saw first. 3 x 3 hardware-filtered
// taps for soft edges; fades out at the edge of the map.
// One cascade's shadow at q (1 = lit), and how far inside it q is (0 at its usable edge, up to 1).
float CascadeShadow(int i, vec3 p, vec3 n, float onGround, out float inside)
{
    // Pushed off the surface before it's looked up. The ground: 0.04 game units and a little more with
    // distance, as it always was. Anything standing on it (a rider's gear, a bike): a texel and a half
    // of this cascade (the nearest one's are 2.3 cm in the game; 0.04 of its feet is 1.2 cm, half of
    // one, and a rider's curved gear shaded itself in blotches). Pushed further, thin shadows on the
    // ground - where it isn't known as ground - thinned out.
    // The ground: the same, but by how steeply the sun meets it - flat ground facing the sun keeps its
    // small push (thin shadows on it stay whole), a berm's face the sun only grazes gets the most:
    // pushed 1.2 cm, those faces shaded themselves in jagged stripes.
    bool object = onGround < 0.5;
    float facingSun = clamp(dot(n, u_lightView), 0.0, 1.0);
    float grazing = sqrt(1.0 - facingSun * facingSun);
    float push = max(0.04, 1.5 * u_shadowTexelWorld[i] * (object ? 1.0 : grazing * grazing));
    vec3 q = p + n * (push + 0.0015 * -p.z);
    vec4 s = u_viewToShadow[i] * vec4(q, 1.0);
    vec3 c = s.xyz / s.w * 0.5 + 0.5;
    vec2 e = min(c.xy, 1.0 - c.xy);
    // (Blended into the next one out over its outer 6%.)
    inside = clamp((min(e.x, e.y) - 0.02) / 0.06, 0.0, 1.0);
    if (c.z >= 1.0 || inside <= 0.0)
        return 1.0;
    vec2 tile = vec2(float(i - (i / 2) * 2), float(i / 2)) * 0.5;  // each a quarter tile of the map
    vec2 uv = tile + c.xy * 0.5;
    // (Softer on what stands on the ground: up close a rider's gear spans ten pixels to one of the
    // map's texels, and its shadow on itself - an arm across the hoodie - came out in blocks.)
    // On the ground, softer the more the sun grazes it: a low sun stretches each texel into a long
    // strip across a berm's face, and its shadow's edge came out as a staircase. (The same nine taps.)
    // (How soft, by the softness setting: half way, a little crisper than they've been - the extra
    // on ground the sun grazes softened the riders' and bikes' shadows in a low sun as well.)
    // (The two far cascades' texels show as stairs even set crisp: on the ground, smoothed a little.)
    float far = i >= 3 ? 1.0 : (i == 2 ? 0.5 : 0.0);
    float spread = object ? mix(1.0, 2.0, u_shadowSoft)
                          : max(mix(1.0, 1.5, u_shadowSoft), 1.0 + 0.6 * far) +
                                1.25 * max(u_shadowSoft, 0.6 * far) * grazing * grazing;
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            sum += texture(u_shadowMap, vec3(uv + vec2(float(x), float(y)) * u_shadowTexel * spread, c.z - u_shadowBias[i]));
    return sum / 9.0;
}

// (For the debug view, Config::shadowView: the cascade the last MapShadow took, what it cast, and what
// the ground turned from the sun gave.)
int   g_viewCascade = -1;
float g_viewCast = 1.0, g_viewSide = 1.0;

float MapShadow(vec3 p, vec3 n, float onGround)
{
    // The smallest (sharpest) cascade it's inside. Near that one's edge it blends into the next
    // one out, so there's no line where shadows suddenly turn softer (those lines go round with
    // the camera: they flickered). The biggest fades out at its edge.
    for (int i = 0; i < 4; ++i) {
        float inside;
        float lit = CascadeShadow(i, p, n, onGround, inside);
        if (inside <= 0.0)
            continue;
        g_viewCascade = i;
        if (inside >= 1.0)
            return lit;
        if (i == 3)
            return mix(1.0, lit, inside);
        float outerInside;
        float outer = CascadeShadow(i + 1, p, n, onGround, outerInside);
        return mix(mix(1.0, outer, outerInside), lit, smoothstep(0.0, 1.0, inside));
    }
    return 1.0;
}

// The headlight's light on a surface: a round, soft-edged cone seen from the plate, aimed down
// so its bottom edge lands just in front of the front wheel and its top edge reaches out into the
// distance. On the ground that makes an oval pool joined to the bike, brightest a few metres
// ahead (a real headlight throws most of its light near the top of the beam); surfaces facing
// the bike catch more of it. Nothing behind the plate or on the bike itself.
float HeadlightOne(vec3 p, vec3 n, int i)
{
    vec3 l = u_headPos[i] - p;
    float d = length(l);
    if (d > 70.0 * u_headReach)
        return 0.0;
    l /= max(d, 1e-4);
    vec3 q = -l * d;
    float ahead = dot(q, u_headDir[i]);
    if (ahead <= 0.0)
        return 0.0;
    float side = atan(dot(q, u_headRight[i]), max(ahead, 1e-4));
    float down = atan(-dot(q, u_headUp[i]), max(ahead, 1e-4));
    vec2 e = vec2(side / u_headBeam.x, (down - u_headBeam.y) / u_headBeam.z);
    float cone = ahead > 0.0 ? smoothstep(1.0, 0.45, length(e)) : 0.0;
    float hot = mix(0.3, 1.0, smoothstep(0.8, 0.12, down));
    float own = smoothstep(0.7, 1.3, d);
    float facing = mix(0.35, 1.0, clamp(dot(n, l) * 3.0, 0.0, 1.0)) * step(0.0, dot(n, l));
    float reach = (1.0 / (1.0 + d * d / (144.0 * u_headReach * u_headReach))) *
                  (1.0 - smoothstep(45.0 * u_headReach, 70.0 * u_headReach, d));
    return cone * hot * own * facing * reach;
}

)GLSL" R"GLSL(
// The stadium lights on a surface: each light tower (or a stadium roof's cluster of lamps) a floodlight
// high up, shining down and in toward the track - most in the middle of its aim, some all round it (the
// spill) - fading with the distance (half as bright u_stadiumReach off, gone at three times that), and
// lighting only what faces it. No shadows (the poles are far up, many and all round).
// onGround: 1 the terrain, 0 anything standing on it. What stands on it - a rider, a bike - is lit nearly
// evenly all round (a stadium's lights come from every side): its facing found from the depth is only its
// model's flat triangles, and lit by it the rider's gear showed every one of them, in blocks.
vec3 StadiumLight(vec3 albedo, vec3 p, vec3 n, float onGround)
{
    vec3 sum = vec3(0.0);
    float reach2 = u_stadiumReach * u_stadiumReach;
    for (int i = 0; i < u_stadiumCount; ++i) {
        vec3 l = u_stadiumPos[i] - p;
        float d2 = dot(l, l);
        if (d2 > 9.0 * reach2)
            continue;
        float d = sqrt(d2);
        l /= max(d, 1e-4);
        float towards = dot(n, l);
        float facing = mix(0.7 + 0.3 * clamp(towards * 0.5 + 0.5, 0.0, 1.0), max(towards, 0.0), onGround);
        float cone = mix(0.3, 1.0, smoothstep(0.35, 0.85, dot(-l, u_stadiumAim[i])));
        float fall = (1.0 / (1.0 + d2 / reach2)) * (1.0 - smoothstep(2.0 * u_stadiumReach, 3.0 * u_stadiumReach, d));
        sum += u_stadiumColor[i] * (facing * cone * fall);
    }
    return albedo * sum;
}

vec3 Headlight(vec3 albedo, vec3 p, vec3 n)
{
    float sum = 0.0;
    for (int i = 0; i < u_headCount; ++i)
        sum += HeadlightOne(p, n, i) * u_headPower[i];
    return albedo * u_headColor * (sum * u_headlight * 2.6);
}

float Hash13(vec3 p)
{
    p = fract(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return fract((p.x + p.y) * p.z);
}

vec2 LightAt(vec2 uv, float z)
{
    vec2 sum = vec2(0.0);
    float total = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 o = vec2(float(x), float(y)) * u_halfTexel;
            float sz = LinearZ(textureLod(u_depth, uv + o, 0.0).r);
            float w = exp(-abs(sz - z) / (0.03 * z + 0.05)) * ((x == 0 && y == 0) ? 2.0 : 1.0);
            sum += textureLod(u_light, uv + o, 0.0).rg * w;
            total += w;
        }
    }
    return sum / max(total, 1e-4);
}

)GLSL" R"GLSL(
// Which pattern (u_freq / u_phase*).
const int kPatternDirt = 0, kPatternDirtFine = 1, kPatternClods = 2, kPatternPatches = 3, kPatternPatchesWide = 4,
          kPatternRutFloor = 5, kPatternRutClods = 6, kPatternRutCrumbs = 7, kPatternDrifts = 8, kPatternDriftsFine = 9,
          kPatternSnow = 10, kPatternPuddles = 11, kPatternPuddlesFine = 12, kPatternRipples = 13,
          kPatternSnowLumps = 14, kPatternSnowRipples = 15, kPatternSnowGrain = 16, kPatternReal = 17,
          kPatternRealWide = 18, kPatternLoose = 19, kPatternTillLumps = 20, kPatternLeaves = 21,
          kPatternLeavesB = 22, kPatternTread = 23;

// wp (the shader's world position: the wrapped camera plus the pixel's offset) times pattern k's
// frequency: its fraction-carrying part, small and exact - the pixel's offset scaled, plus the
// fraction of the camera's own. The whole part is u_phaseI[k] (add it for the full value).
vec3 PatternPos(vec3 wp, int k) { return (wp - u_camWrapped) * u_freq[k] + u_phaseF[k]; }

// Value noise of pattern k at wp, its lattice where the world's is (the camera's whole part added
// back after floor, exactly).
float PatternNoise(vec3 wp, int k)
{
    vec3 q = PatternPos(wp, k);
    vec3 i = floor(q) + u_phaseI[k], f = fract(q);
    f = f * f * (3.0 - 2.0 * f);
    float a = mix(Hash13(i), Hash13(i + vec3(1, 0, 0)), f.x);
    float b = mix(Hash13(i + vec3(0, 1, 0)), Hash13(i + vec3(1, 1, 0)), f.x);
    float c = mix(Hash13(i + vec3(0, 0, 1)), Hash13(i + vec3(1, 0, 1)), f.x);
    float d = mix(Hash13(i + vec3(0, 1, 1)), Hash13(i + vec3(1, 1, 1)), f.x);
    return mix(mix(a, b, f.y), mix(c, d, f.y), f.z);
}

// The detail texel of pattern k over the ground, triplanar (three faces weighted by w), and the
// bump it gives in world space. (The texture repeats each unit of its coordinates: the fraction is
// all its phase needs.) Nearly flat ground - most of a track - reads its top face only: the other
// two weigh under 2% there, and a third of the reads is a third of the cost.
// The detail texture read without its tiling showing: the same tile in a grid over the whole track
// read as a pattern. A slow noise over the ground (a few tiles a cell, on the world's lattice like
// PatternNoise) picks which part of the texture each place reads - two neighbouring picks, blended
// where it changes over (the blend leaning on the texels themselves, so it follows the grains
// rather than fading through them). Offsets only, never turned: the bumps' normals stay right.
struct NoTile { vec2 a, b; float t; };
NoTile NoTileAt(vec3 wp, int k)
{
    vec2 q = (PatternPos(wp, k).xz + u_phaseI[k].xz) * 0.31;
    vec2 i = floor(q), f = fract(q);
    f = f * f * (3.0 - 2.0 * f);
    float layer = float(k) * 7.13;
    float n = mix(mix(Hash13(vec3(i, layer)), Hash13(vec3(i + vec2(1.0, 0.0), layer)), f.x),
                  mix(Hash13(vec3(i + vec2(0.0, 1.0), layer)), Hash13(vec3(i + vec2(1.0, 1.0), layer)), f.x), f.y);
    float l = n * 8.0;
    float ia = floor(l);
    NoTile r;
    r.a = sin(vec2(3.0, 7.0) * ia);
    r.b = sin(vec2(3.0, 7.0) * (ia + 1.0));
    r.t = fract(l);
    return r;
}
vec4 ReadNoTile(vec2 uv, vec2 gx, vec2 gy, NoTile v)
{
    vec4 a = textureGrad(u_detail, uv + v.a, gx, gy);
    vec4 b = textureGrad(u_detail, uv + v.b, gx, gy);
    return mix(a, b, smoothstep(0.2, 0.8, v.t - 0.1 * dot(a.ba - b.ba, vec2(1.0))));
}

vec4 DetailTexel(vec3 wp, vec3 dwx, vec3 dwy, vec3 w, int k, vec2 shift, out vec3 bump)
{
    float s = u_freq[k];
    vec3 q = PatternPos(wp, k);
    NoTile v = NoTileAt(wp, k);
    if (w.y > 0.98) {
        vec4 ty = ReadNoTile(q.xz + shift, dwx.xz * s, dwy.xz * s, v);
        vec2 gy = ty.rg * 2.0 - 1.0;
        bump = vec3(gy.x, 0.0, gy.y);
        return ty;
    }
    vec4 tx = ReadNoTile(q.zy + shift, dwx.zy * s, dwy.zy * s, v);
    vec4 ty = ReadNoTile(q.xz + shift, dwx.xz * s, dwy.xz * s, v);
    vec4 tz = ReadNoTile(q.xy + shift, dwx.xy * s, dwy.xy * s, v);
    vec2 gx = tx.rg * 2.0 - 1.0, gy = ty.rg * 2.0 - 1.0, gz = tz.rg * 2.0 - 1.0;
    bump = vec3(0.0, gx.y, gx.x) * w.x + vec3(gy.x, 0.0, gy.y) * w.y + vec3(gz.x, gz.y, 0.0) * w.z;
    return tx * w.x + ty * w.y + tz * w.z;
}

// DetailTexel, with the fragments (Dirt texture woodchip / rocky: u_detailFrag) read where its top face's
// texels are, blended the same way (so a chip's colour lies on its own bump): frag.x how much is a fragment,
// frag.y its tone.
vec4 DetailTexelFrag(vec3 wp, vec3 dwx, vec3 dwy, vec3 w, int k, vec2 shift, out vec3 bump, out vec2 frag)
{
    float s = u_freq[k];
    vec3 q = PatternPos(wp, k);
    NoTile v = NoTileAt(wp, k);
    vec2 uv = q.xz + shift, gx = dwx.xz * s, gy = dwy.xz * s;
    vec4 a = textureGrad(u_detail, uv + v.a, gx, gy);
    vec4 b = textureGrad(u_detail, uv + v.b, gx, gy);
    float t = smoothstep(0.2, 0.8, v.t - 0.1 * dot(a.ba - b.ba, vec2(1.0)));
    vec2 fa = textureGrad(u_detailFrag, uv + v.a, gx, gy).rg, fb = textureGrad(u_detailFrag, uv + v.b, gx, gy).rg;
    vec2 f = mix(fa, fb, t);
    frag = vec2(f.x, f.y / max(f.x, 1e-3));
    vec4 ty = mix(a, b, t);
    if (w.y > 0.98) {
        vec2 g = ty.rg * 2.0 - 1.0;
        bump = vec3(g.x, 0.0, g.y);
        return ty;
    }
    vec4 tx = ReadNoTile(q.zy + shift, dwx.zy * s, dwy.zy * s, v);
    vec4 tz = ReadNoTile(q.xy + shift, dwx.xy * s, dwy.xy * s, v);
    vec2 gxx = tx.rg * 2.0 - 1.0, gyy = ty.rg * 2.0 - 1.0, gzz = tz.rg * 2.0 - 1.0;
    bump = vec3(0.0, gxx.y, gxx.x) * w.x + vec3(gyy.x, 0.0, gyy.y) * w.y + vec3(gzz.x, gzz.y, 0.0) * w.z;
    frag.x *= w.y;
    return tx * w.x + ty * w.y + tz * w.z;
}

// Fine detail laid over the ground in world space (triplanar, two scales), lit by the sun. Ultra
// graphics: a third, coarser scale (clods, a couple of metres a tile), every scale reaching about
// five times further out, the bumps standing out more against the sun (more of the light coming
// from it, the shading let go further either way; lit faces a touch warm, the crumbs' shadows a
// touch cool), and the ground broken into big patches - lighter and drier, darker and richer - as
// real ground is, from the same texture read very large.
vec3 Dirt(vec3 c, vec3 wp, vec3 dwx, vec3 dwy, vec3 n, float z, float mask)
{
    vec3 w = pow(abs(n), vec3(4.0));
    w /= (w.x + w.y + w.z);
    bool ultra = u_ultra > 0.5;
    float m = u_metre;
    float fades[3];
    fades[0] = ultra ? 1.0 - smoothstep(30.0 * m, 70.0 * m, z) : 1.0 - smoothstep(25.0, 60.0, z);
    fades[1] = ultra ? 1.0 - smoothstep(6.0 * m, 20.0 * m, z) : 1.0 - smoothstep(7.0, 22.0, z);
    fades[2] = ultra ? 1.0 - smoothstep(50.0 * m, 100.0 * m, z) : 0.0;
    vec3 bump = vec3(0.0);
    vec2 tone = vec2(0.0);
    bool frags = u_fragOn > 0.5;
    float bare = 1.0, fragSum = 0.0, fragTone = 0.0;  // (woodchip / rocky: how much isn't a fragment, and theirs)
    for (int k = 0; k < 3; ++k) {
        if (fades[k] <= 0.0)
            continue;
        vec3 b;
        int kind = k == 0 ? kPatternDirt : k == 1 ? kPatternDirtFine : kPatternClods;
        vec2 shift = k == 2 ? vec2(0.37, 0.71) : vec2(0.0);
        vec4 t;
        if (frags && k != 1) {  // (not the fine scale's: its fragments would be under a millimetre)
            vec2 fr;
            t = DetailTexelFrag(wp, dwx, dwy, w, kind, shift, b, fr);
            float cover = fr.x * fades[k];
            bare *= 1.0 - cover;
            fragSum += cover;
            fragTone += fr.y * cover;
        } else {
            t = DetailTexel(wp, dwx, dwy, w, kind, shift, b);
        }
        float f = fades[k] * (k == 0 ? 0.7 : k == 1 ? 1.0 : 0.8);
        bump += b * f;
        tone += (t.ba - 0.5) * f;
    }
    float relief = ultra ? 2.0 : 1.3;
    float direct = ultra ? 0.9 : 0.75, ambient = ultra ? 0.22 : 0.35;
    vec3 nd = normalize(n + bump * relief);
    float before = max(dot(n, u_lightWorld), 0.0) * direct + ambient;
    float after = max(dot(nd, u_lightWorld), 0.0) * direct + ambient;
    float shade = ultra ? clamp(after / before, 0.45, 1.75) : clamp(after / before, 0.6, 1.45);
    float cavity = 1.0 + tone.x * (ultra ? 0.7 : 0.5);
    float albedo = 1.0 + tone.y * (ultra ? 0.8 : 0.55);
    vec3 lit = c * (shade * cavity * albedo);
    // Woodchip / rocky: the fragments their own colour (bark and wood, grey stone), as bright as the
    // ground they lie on, lit by their own bumps and as varied (further out, where they blur together,
    // the ground went flat grey otherwise).
    if (frags && bare < 0.999) {
        vec3 fc = vec3(Luma(lit)) * mix(u_fragDark, u_fragLight, fragTone / max(fragSum, 1e-4));
        lit = mix(lit, fc, 1.0 - bare);
    }
    if (ultra) {
        // (Warm where the sun catches a crumb, cool in its shadow - the sky lighting it there.)
        lit *= mix(vec3(0.95, 0.98, 1.05), vec3(1.04, 1.0, 0.95), clamp((shade - 0.7) / 0.6, 0.0, 1.0));
        // The patches: the texture's albedo read at ~25 m and ~90 m a tile (two reads, the top face).
        float s1 = u_freq[kPatternPatches], s2 = u_freq[kPatternPatchesWide];
        float p1 = textureGrad(u_detail, PatternPos(wp, kPatternPatches).xz + vec2(0.13, 0.57), dwx.xz * s1, dwy.xz * s1).a;
        float p2 = textureGrad(u_detail, PatternPos(wp, kPatternPatchesWide).xz + vec2(0.61, 0.29), dwx.xz * s2, dwy.xz * s2).a;
        float patches = clamp((p1 - 0.5) * 1.1 + (p2 - 0.5) * 0.9, -0.5, 0.5);
        float l = Luma(lit);
        lit = mix(vec3(l), lit, 1.0 - patches * 0.35) * (1.0 + patches * 0.32);  // lighter and paler, or darker and richer
    }
    return mix(c, lit, mask);
}

// The ground's own detail texel at wp (triplanar, the three faces weighted by the surface's
// own normal), as Dirt reads it: rg are the bump's xy, b its height and a its albedo. Only the
// blended texel comes back, which is what the marks want of it: their floor is the same dirt
// the surface has, so it has to be the same texel, just read closer.
vec4 DetailAt(vec3 wp, vec3 dwx, vec3 dwy, vec3 n, int k)
{
    vec3 w = pow(abs(n), vec3(4.0));
    w /= (w.x + w.y + w.z);
    vec3 unused;
    return DetailTexel(wp, dwx, dwy, w, k, vec2(0.0), unused);
}

// How much a ground colour's yellow (the light's colour taken out: (g - b) / (r - b)) is the loaded track's
// own paint's, when that paint is yellow enough to pass for sand: a supercross track's dirt is as yellow
// as sand is elsewhere (Philadelphia's 0.55-0.59), and was left alone as sand.
float TrackPaint(float yellow)
{
    return u_paintYellow > 0.43 ? 1.0 - smoothstep(0.08, 0.14, abs(yellow - u_paintYellow)) : 0.0;
}
// How much it's dirt by its yellow: not sand (sand is yellower than brown dirt), or the track's own paint.
float NotSand(float yellow) { return max(1.0 - smoothstep(0.43, 0.49, yellow), TrackPaint(yellow)); }

// Tilled dirt (Config::tilledDirt): the dirt worked into rows beside the line a rider took there (the
// map: how far left or right of it this is, so the rows bend with it), with loose clumps over them; where
// nobody has ridden yet, the clumps alone (churned). Round-topped ridges, sharp furrows, 33 cm apart and
// 7 cm deep - a ripper's tines, as the user's photos of a tilled track (they were 0.8 m: too few) - lit as
// Dirt lights its bumps, dark in the furrows; the rows let go before they're finer than a pixel, the ground
// keeping their darkness on average (it didn't look untilled further off). Not on the steep (berms, jump
// faces): the map's sureness lets go there (tilled.cpp MakeFlat). tamped: how much a tire has dug and packed
// it here (tamped: a rut - no rows in it, few clumps).
vec3 Tilled(vec3 c, vec3 p, vec3 wp, vec3 dwx, vec3 dwy, vec3 n, float z, float mask, float tamped)
{
    float m = u_metre;
    mask *= 1.0 - smoothstep(30.0 * m, 70.0 * m, z);
    if (mask < 0.004)
        return c;
    vec2 t = u_tillCam + vec2(dot(p, u_tillU), dot(p, u_tillV));  // texels
    float inMap = step(0.0, t.x) * step(0.0, t.y) * step(t.x, u_tillSize) * step(t.y, u_tillSize);
    vec2 uv = t / u_tillSize;
    float e = 1.0 / u_tillSize;
    vec2 here = texture(u_tillMap, uv).rg;
    float ax = texture(u_tillMap, uv + vec2(e, 0.0)).r, az = texture(u_tillMap, uv + vec2(0.0, e)).r;
    // The way across the rows (world x, z): a unit long within a line's reach. Not so where two lines meet
    // or the learnt part ends - no rows there, rather than rows squeezed or smeared.
    vec2 g = vec2(ax - here.r, az - here.r) / u_tillTexel;
    float glen = length(g);
    vec2 gd = g / max(glen, 1e-4);
    float tilled = here.g * inMap * smoothstep(0.3, 0.5, glen) * (1.0 - smoothstep(2.2, 3.0, glen)) * (1.0 - tamped);
    float period = 0.33 * m;
    float span = max(abs(dot(dwx.xz, gd)), abs(dot(dwy.xz, gd))) / period;  // rows a pixel spans
    float seen = 1.0 - smoothstep(0.15, 0.35, span);  // (before they shimmer)
    float rows = tilled * seen;
    float x = 3.14159265 * here.r / period;
    float s = sin(x);
    float h = abs(s);  // 0 in a furrow, 1 on a ridge's top
    float slope = 3.14159265 * cos(x) * (s < 0.0 ? -1.0 : 1.0) * (0.07 * m) / period;
    // The clumps: the detail texture read large, nearer only.
    float lumps = (1.0 - smoothstep(10.0 * m, 35.0 * m, z)) * (1.0 - 0.8 * tamped);
    vec3 w = pow(abs(n), vec3(4.0));
    w /= (w.x + w.y + w.z);
    vec3 lb = vec3(0.0);
    vec4 lt = vec4(0.5);
    if (lumps > 0.0)
        lt = DetailTexel(wp, dwx, dwy, w, kPatternTillLumps, vec2(0.29, 0.83), lb);
    vec3 nd = normalize(n - vec3(gd.x, 0.0, gd.y) * (slope * rows) + lb * (lumps * (1.4 + 0.8 * (1.0 - rows))));
    float before = max(dot(n, u_lightWorld), 0.0) * 0.8 + 0.3;
    float after = max(dot(nd, u_lightWorld), 0.0) * 0.8 + 0.3;
    float shade = clamp(after / before, 0.45, 1.7);
    // (Furrows dark, ridges lit; too fine to draw, their average: 0.52 + 0.58 x 2/pi.)
    float cavity = mix(1.0, mix(0.52, 1.1, h), rows) * mix(1.0, 0.89, tilled * (1.0 - seen)) * (1.0 + (lt.b - 0.5) * 0.6 * lumps);
    float albedo = 1.0 + (lt.a - 0.5) * 0.5 * lumps;
    vec3 lit = c * (shade * cavity * albedo * 0.93);  // (freshly worked: a touch darker)
    return mix(c, lit, mask);
}

float ValueNoise(vec3 p)
{
    vec3 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = mix(Hash13(i), Hash13(i + vec3(1, 0, 0)), f.x);
    float b = mix(Hash13(i + vec3(0, 1, 0)), Hash13(i + vec3(1, 1, 0)), f.x);
    float c = mix(Hash13(i + vec3(0, 0, 1)), Hash13(i + vec3(1, 0, 1)), f.x);
    float d = mix(Hash13(i + vec3(0, 1, 1)), Hash13(i + vec3(1, 1, 1)), f.x);
    return mix(mix(a, b, f.y), mix(c, d, f.y), f.z);
}
)GLSL" R"GLSL(
// ---- EXPERIMENTAL (GRAPHICS > EXPERIMENTAL SETTINGS) -----------------------------------------------------
// Realistic dirt (u_real): the dirt up close as a photo of a track has it - grit, pebbles half sunk in firm soil, a
// few stones (postfx.cpp MakeRealDirtTexture) - on the ground's top face, near (~0.6 m a tile) and wide (~2.3 m:
// everything nearly four times the size, small stones and clods further out), lit by the sun with the tiny shadows
// each stone casts and the dark of the gaps between them. Dirt depth (u_realDepth): the near one read where the
// eye's ray meets that relief (parallax), so the pebbles stand up out of the ground. Loose dirt on slopes (u_loose):
// a heap of clods and crumbs over steep faces (berms, jump faces; postfx.cpp MakeLooseDirtTexture). Only on the dirt.
// Both go by the ground's smooth normal (BroadNormal), not its triangles': by those, where they lay and which way their
// texture ran broke off along the triangles' edges, out of line with the berm.

// The realistic dirt's texel (NoTile, as the detail's: no tiling showing), its two picks blended by height.
vec4 RealRead(vec2 uv, vec2 gx, vec2 gy, NoTile v)
{
    vec4 a = textureGrad(u_realTex, vec3(uv + v.a, 0.0), gx, gy);
    vec4 b = textureGrad(u_realTex, vec3(uv + v.b, 0.0), gx, gy);
    return mix(a, b, smoothstep(0.2, 0.8, v.t - 0.2 * (a.b - b.b)));
}

// One scale of it (pattern k) at wp, on the top face: the texel the eye sees there - with depth (game units from the
// relief's top to its bottom; 0: flat), where the eye's ray meets the relief, the ground's own level its middle - and
// lit: how much of the sun gets past the relief toward it (shadow: that relief's height, game units; 0: not asked).
vec4 RealLayer(vec3 wp, vec3 dwx, vec3 dwy, vec3 n, vec3 dir, int k, float depth, float shadow, out float lit)
{
    float s = u_freq[k];
    vec2 uv = PatternPos(wp, k).xz;
    vec2 gx = dwx.xz * s, gy = dwy.xz * s;
    NoTile v = NoTileAt(wp, k);
    if (depth > 0.0) {
        // (Along the ray from the relief's top down to its bottom: texture units over the whole height. Marched over
        // the one of NoTile's two picks that counts most here (one read a step, not two: the march was most of the
        // cost), in 4 steps looking down on it to 12 across it, then the crossing found between the last two.)
        float facing = max(-dot(dir, n), 0.0);
        vec2 full = dir.xz / max(facing, 0.4) * depth * s;
        int steps = int(mix(12.0, 4.0, smoothstep(0.35, 0.9, facing)));
        vec2 stepUv = full / float(steps);
        float dh = 1.0 / float(steps);
        vec2 pick = v.t < 0.5 ? v.a : v.b;
        vec2 at = uv - full * 0.5;
        float ray = 1.0;
        float th = textureGrad(u_realTex, vec3(at + pick, 0.0), gx, gy).b;
        vec2 prevAt = at;
        float prevRay = ray, prevTh = th;
        for (int i = 0; i < 12; ++i) {
            if (i >= steps || th >= ray)
                break;
            prevAt = at;
            prevRay = ray;
            prevTh = th;
            at += stepUv;
            ray -= dh;
            th = textureGrad(u_realTex, vec3(at + pick, 0.0), gx, gy).b;
        }
        float a0 = prevRay - prevTh, a1 = ray - th;
        float f = a0 > 0.0 ? clamp(a0 / max(a0 - a1, 1e-4), 0.0, 1.0) : 0.0;
        uv = mix(prevAt, at, f);
    }
    vec4 t = RealRead(uv, gx, gy, v);
    lit = 1.0;
    float ln = dot(u_lightWorld, n);
    if (shadow > 0.0 && ln > 0.02) {
        // Toward the sun, rising from the texel's own height: what stands higher than that ray shades it (softly).
        vec2 toSun = u_lightWorld.xz / max(ln, 0.15) * shadow * s;  // (texture units, a whole height up)
        float block = 0.0;
        for (int i = 1; i <= 4; ++i) {
            float rise = float(i) * 0.12;
            float th = RealRead(uv + toSun * rise, gx, gy, v).b;
            block = max(block, (th - (t.b + rise)) * 5.0);
        }
        lit = 1.0 - clamp(block, 0.0, 1.0);
    }
    return t;
}

// sun: how much of the sun reaches this bit of ground (the shadows'; 1 without them).
vec3 RealDirt(vec3 c, vec3 wp, vec3 dwx, vec3 dwy, vec3 n, vec3 dir, float z, float mask, float sun)
{
    float m = u_metre;
    float nearF = 1.0 - smoothstep(10.0 * m, 28.0 * m, z);
    float wideF = 1.0 - smoothstep(35.0 * m, 80.0 * m, z);
    mask *= smoothstep(0.45, 0.7, n.y) * wideF;  // (the top face: steep faces are loose dirt's)
    if (mask < 0.004)
        return c;
    vec3 bump = vec3(0.0);
    float tone = 0.0, height = 0.5, selfLit = 1.0, stone = 0.0;
    if (nearF > 0.0) {
        // (Its stones stand up to ~8 mm at 100%: about as tall as they really are. Deeper, the march smeared them.)
        float depth = u_realDepth * 0.008 * m * (1.0 - smoothstep(4.0 * m, 10.0 * m, z));
        float shadow = (0.007 + 0.006 * u_realDepth) * m * (1.0 - smoothstep(6.0 * m, 15.0 * m, z));
        float lit;
        vec4 t = RealLayer(wp, dwx, dwy, n, dir, kPatternReal, depth, shadow, lit);
        vec2 g = t.rg * 2.0 - 1.0;
        bump += vec3(g.x, 0.0, g.y) * nearF;
        tone += (t.a - 0.5) * nearF;
        height = mix(0.5, t.b, nearF);
        selfLit = mix(1.0, lit, nearF);
        stone = smoothstep(0.7, 0.9, t.a) * nearF;
    }
    {
        float unused;
        vec4 t = RealLayer(wp, dwx, dwy, n, dir, kPatternRealWide, 0.0, 0.0, unused);
        vec2 g = t.rg * 2.0 - 1.0;
        float f = wideF * 0.55;
        bump += vec3(g.x, 0.0, g.y) * f;
        tone += (t.a - 0.5) * f;
    }
    vec3 nd = normalize(n + bump * 1.7);
    float direct = 0.9 * sun, ambient = 0.22;
    float before = max(dot(n, u_lightWorld), 0.0) * direct + ambient;
    float ao = mix(1.0, mix(0.72, 1.06, height), nearF);
    float after = max(dot(nd, u_lightWorld), 0.0) * direct * selfLit + ambient * ao;
    float shade = clamp(after / max(before, 1e-3), 0.3, 1.9);
    vec3 lit = c * (shade * max(1.0 + tone * 1.1, 0.2));
    // (The lighter stones a little greyer than the soil; warm where the sun catches a grain, cool in its shadow.)
    lit = mix(lit, vec3(Luma(lit)) * vec3(1.03, 1.0, 0.96), stone * 0.45);
    lit *= mix(vec3(0.94, 0.97, 1.05), vec3(1.04, 1.0, 0.95), clamp((shade - 0.6) / 0.8, 0.0, 1.0));
    return mix(c, lit, mask);
}

// The loose dirt's texel (NoTile, as the others).
vec4 LooseRead(vec2 uv, vec2 gx, vec2 gy, NoTile v)
{
    vec4 a = textureGrad(u_realTex, vec3(uv + v.a, 1.0), gx, gy);
    vec4 b = textureGrad(u_realTex, vec3(uv + v.b, 1.0), gx, gy);
    return mix(a, b, smoothstep(0.2, 0.8, v.t - 0.2 * (a.b - b.b)));
}

// n: the ground's smooth normal. On the faces of the world it faces (triplanar, by that normal: no seams), from about
// 20 degrees steep, all of it from ~37; its edge broken up by the heap itself (its tall clods reach out onto the flat,
// as loose dirt spills), and thinner in patches.
vec3 LooseDirt(vec3 c, vec3 wp, vec3 dwx, vec3 dwy, vec3 n, float z, float mask, float sun)
{
    float m = u_metre;
    float steep = 1.0 - n.y;
    mask *= 1.0 - smoothstep(45.0 * m, 90.0 * m, z);
    if (mask < 0.004 || steep < 0.02)
        return c;
    vec3 w = pow(abs(n), vec3(4.0));
    w /= w.x + w.y + w.z;
    float s = u_freq[kPatternLoose];
    vec3 q = PatternPos(wp, kPatternLoose);
    NoTile v = NoTileAt(wp, kPatternLoose);
    vec4 t = vec4(0.0);
    vec3 bump = vec3(0.0);
    float used = 0.0;
    if (w.y > 0.03) {
        vec4 ty = LooseRead(q.xz, dwx.xz * s, dwy.xz * s, v);
        vec2 g = ty.rg * 2.0 - 1.0;
        bump += vec3(g.x, 0.0, g.y) * w.y;
        t += ty * w.y;
        used += w.y;
    }
    if (w.x > 0.03) {
        vec4 tx = LooseRead(q.zy + vec2(0.37, 0.11), dwx.zy * s, dwy.zy * s, v);
        vec2 g = tx.rg * 2.0 - 1.0;
        bump += vec3(0.0, g.y, g.x) * w.x;
        t += tx * w.x;
        used += w.x;
    }
    if (w.z > 0.03) {
        vec4 tz = LooseRead(q.xy + vec2(0.71, 0.53), dwx.xy * s, dwy.xy * s, v);
        vec2 g = tz.rg * 2.0 - 1.0;
        bump += vec3(g.x, g.y, 0.0) * w.z;
        t += tz * w.z;
        used += w.z;
    }
    t /= max(used, 1e-4);
    bump /= max(used, 1e-4);
    float patches = mix(0.6, 1.0, smoothstep(0.3, 0.7, PatternNoise(wp, kPatternPatches)));
    float amount = smoothstep(0.06, 0.2, steep + (t.b - 0.5) * 0.2) * patches * mask;
    if (amount < 0.004)
        return c;
    vec3 nd = normalize(n + bump * 1.6);
    float direct = 0.95 * sun, ambient = 0.2;
    float before = max(dot(n, u_lightWorld), 0.0) * direct + ambient;
    float ao = mix(0.55, 1.08, t.b);  // (down in the gaps, little light gets in)
    float after = max(dot(nd, u_lightWorld), 0.0) * direct + ambient * ao;
    float shade = clamp(after / max(before, 1e-3), 0.25, 2.2);
    float albedo = max(1.0 + (t.a - 0.45) * 1.4, 0.15);
    // Freshly turned: a little darker and richer than the packed dirt round it.
    vec3 loose = c * 0.82;
    loose = mix(vec3(Luma(loose)), loose, 1.15);
    return mix(c, loose * (shade * albedo), amount);
}
)GLSL" R"GLSL(
// How far inside the map's window this is (m), and how much of the map is used there: the
// ruts hold on until the window's edge and fade out over the last kMarkBlend metres before
// it. What the window's wrap-around cleared is not lost: postfx.cpp keeps the ruts you
// pressed in a cache and re-presses them into the fresh strip the window lets in, with the
// very same stamps a rut gets when it's first dug - so a mark never ends on a line where
// ground is reused, and last lap's ruts come back whole after a U-turn.
float MarkBlend() { return max(u_markBlend, 1.0); }

float MarkNear(vec2 t) { return texture(u_markMap, (t + u_markPhys) / u_markSize).r; }

// How much groove is at t, and the fullest of the four texels two each way of it (the rut's
// edges are where a neighbour holds a groove and this one little).
vec2 MarkStatsNear(vec2 t)
{
    return vec2(MarkNear(t), max(max(MarkNear(t + vec2(2.0, 0.0)), MarkNear(t - vec2(2.0, 0.0))),
                               max(MarkNear(t + vec2(0.0, 2.0)), MarkNear(t - vec2(0.0, 2.0)))));
}

// The height field's own slope at t, over texels two each way along the map's axes: the dug
// walls. Two texels rather than one, because the map holds 8-bit steps and a nearer stencil
// reads those steps as ridges in the sides.
vec2 MarkGrad(vec2 t)
{
    return vec2(MarkNear(t + vec2(2.0, 0.0)) - MarkNear(t - vec2(2.0, 0.0)),
                MarkNear(t + vec2(0.0, 2.0)) - MarkNear(t - vec2(0.0, 2.0)));
}

)GLSL" R"GLSL(
// EXPERIMENTAL tread prints (u_tread): a knobby tire's prints pressed into the floor of the ruts - rows of blocks
// across the rut, ~5.5 cm apart. The map holds only how deep each rut is, so its way is found from how the groove
// bends here (across it, it bends down most) and how far this is from its middle from its slope over that bend;
// the rows are laid out along that way from cells over the ground (blended where they meet), so a bending rut keeps
// its rows square to it. Seen only up close (a print ~2 cm across).
float KnobBox(vec2 d, vec2 size, float soft) { vec2 q = d - size; return 1.0 - smoothstep(-soft, soft, max(q.x, q.y)); }
// The prints (1 inside one) at sa (m): x along the rut, y across from its middle. A row of the middle knobs (3.6 cm
// across, 2.2 along), and half way between those rows, the shoulder knobs either side.
float KnobPrint(vec2 sa, float soft)
{
    const float pitch = 0.055;
    float r = sa.x / pitch;
    float a = abs(sa.y);
    float mid = KnobBox(vec2(abs(fract(r + 0.5) - 0.5) * pitch, a), vec2(0.011, 0.018), soft);
    float side = KnobBox(vec2(abs(fract(r) - 0.5) * pitch, abs(a - 0.047)), vec2(0.010, 0.012), soft);
    return max(mid, side);
}

vec3 TreadPrints(vec3 col, vec2 t, float m, vec3 wp, vec3 dwx, vec3 dwy, vec3 n)
{
    // (More defined - the user: "needs to be more defined": the walls were ~3 mm wide, under a pixel a few
    // metres off, and the prints all but faded by 1 cm a pixel. Now darker in, outlined, walls at least 1.5
    // pixels wide, crisper edges and cell blends, out to 2-3 cm a pixel.)
    float floorW = smoothstep(0.1, 0.35, m);
    float px = max(length(dwx), length(dwy)) / u_metre;  // m a pixel
    float seen = 1.0 - smoothstep(0.014, 0.028, px);
    if (floorW * seen < 0.004)
        return col;
    // How the groove bends, two texels each way.
    float c0 = MarkNear(t);
    float xp = MarkNear(t + vec2(2.0, 0.0)), xm = MarkNear(t - vec2(2.0, 0.0));
    float yp = MarkNear(t + vec2(0.0, 2.0)), ym = MarkNear(t - vec2(0.0, 2.0));
    float hxy = (MarkNear(t + vec2(2.0, 2.0)) - MarkNear(t + vec2(2.0, -2.0)) - MarkNear(t + vec2(-2.0, 2.0)) +
                 MarkNear(t - vec2(2.0, 2.0))) * 0.25;
    float hxx = xp - 2.0 * c0 + xm, hyy = yp - 2.0 * c0 + ym;
    float mean = 0.5 * (hxx + hyy), dev = sqrt(0.25 * (hxx - hyy) * (hxx - hyy) + hxy * hxy);
    float lam = mean - dev;  // (the most it bends down: across the rut)
    float sure = smoothstep(0.02, 0.06, -lam) * smoothstep(0.005, 0.02, dev);
    if (sure <= 0.0)
        return col;
    float th = 0.5 * atan(2.0 * hxy, hxx - hyy) + 1.5707963;
    vec2 e = vec2(cos(th), sin(th));  // across, in the map
    vec2 g = vec2(xp - xm, yp - ym) * 0.5;
    // From the middle: its slope over its bend (a groove's section near its middle is a parabola), m.
    float across = clamp(2.0 * dot(g, e) / lam, -4.0, 4.0) * u_markTexel / u_metre;
    vec3 acrossW = u_markUW * e.x + u_markVW * e.y, alongW = u_markVW * e.x - u_markUW * e.y;
    float soft = max(0.0015, 0.5 * px);
    float h = max(0.004, 1.5 * px);  // (the walls' width, m)
    float s = u_freq[kPatternTread];
    vec2 q = PatternPos(wp, kPatternTread).xz - 0.5;
    vec2 f = q - floor(q), wgt = smoothstep(0.4, 0.6, f);
    float k = 0.0, ks = 0.0, ka = 0.0;
    for (int j = 0; j < 4; ++j) {
        vec2 cell = vec2(float(j - (j / 2) * 2), float(j / 2));
        float w = (cell.x > 0.5 ? wgt.x : 1.0 - wgt.x) * (cell.y > 0.5 ? wgt.y : 1.0 - wgt.y);
        if (w <= 0.0)
            continue;
        vec2 local = (f - cell) / (s * u_metre);  // m from the cell's middle (x, z)
        vec2 sa = vec2(dot(local, alongW.xz), across);
        float k0 = KnobPrint(sa, soft);
        k += w * k0;
        ks += w * (KnobPrint(sa + vec2(h, 0.0), soft) - KnobPrint(sa - vec2(h, 0.0), soft)) * 0.5;
        ka += w * (KnobPrint(sa + vec2(0.0, h), soft) - KnobPrint(sa - vec2(0.0, h), soft)) * 0.5;
    }
    float amount = floorW * seen * sure;
    // Pressed 12 mm deep: lit by the sun on their walls, darker in them (packed harder), their edges outlined.
    vec3 tilt = (alongW * ks + acrossW * ka) * (0.012 / h);
    vec3 nd = normalize(n + tilt * amount);
    float before = max(dot(n, u_lightWorld), 0.0) * 0.8 + 0.3;
    float after = max(dot(nd, u_lightWorld), 0.0) * 0.8 + 0.3;
    float shade = clamp(after / before, 0.35, 1.8);
    float edge = clamp(length(vec2(ks, ka)) * 2.0, 0.0, 1.0);
    return col * mix(1.0, shade * (1.0 - 0.32 * k) * (1.0 - 0.22 * edge), amount);
}

// Ruts your tires dug into the ground: a channel of darker, packed and damp dirt, deepest on
// the tire's own line and easing out to the undisturbed ground on either side, its walls lit
// by the sun like any slope, and loose dirt thrown up along both edges. The ruts sink the
// ground itself: GrooveDepth below says how far this pixel's ray reaches down into a groove,
// and main pulls the whole look of the surface (the scene's own colour, the ground's detail,
// and these marks) from that lower point - the whole ground texture moves with the groove,
// not just the marks. The map only covers the window around you: its own ruts, and whatever
// the cache re-pressed into ground the window reused, and what's left thins out over the last
// kMarkBlend metres before the window's edge instead of ending on a line.
// The look the rut has of the ground it lies in comes from main: n is the surface's own normal
// where the groove's floor is (not this pixel's, so a rut across a hillside is lit against the
// ground it really sits on), and lFloor / lHere are the scene's own ambient and sun where that
// floor was drawn and where this pixel is - their ratio is what carries the rut into the same
// shade and light the ground around it stands in. relief is how deep this pixel's groove can
// be at all, as the displacement actually left it: the walls' shading has to lean on the same
// height the floor was lowered by, or the sides read steeper than the ground they hold.
vec3 TireMarks(vec3 c, vec3 p, vec3 wp, vec3 dwx, vec3 dwy, vec3 n, vec2 lFloor, vec2 lHere,
               float relief)
{
    vec2 g = vec2(dot(p, u_markU), dot(p, u_markV));  // this pixel on the ground's plane, game units
    vec2 t = u_markCam + g / u_markTexel;             // in the map's texels
    // How far inside the window this is (m), and how much of the map counts there: the last
    // kMarkBlend metres before its edge fade out.
    float inNear = min(min(t.x, u_markSize - t.x), min(t.y, u_markSize - t.y)) * (u_markTexel / u_metre);
    float wNear = smoothstep(0.0, MarkBlend(), inNear);
    if (wNear < 0.004)
        return c;
    vec2 sNear = MarkStatsNear(t);
    float m = sNear.x * wNear, around = max(sNear.y * wNear, m);
    if (m < 0.004 && around < 0.004)
        return c;
    float gx = (MarkNear(t + vec2(1.0, 0.0)) - MarkNear(t - vec2(1.0, 0.0))) * wNear;
    float gy = (MarkNear(t + vec2(0.0, 1.0)) - MarkNear(t - vec2(0.0, 1.0))) * wNear;
    float texel = u_markTexel;
    float k = u_marks;
    // The sides, from the height field's own slope two texels each way and over the height the
    // floor was really lowered here: the dug walls light as real slopes, and their shading
    // lines up with where main lowered this pixel.
    vec2 gr = MarkGrad(t);
    vec3 nd = normalize(n + (u_markUW * gr.x + u_markVW * gr.y) *
                            (wNear * relief / (4.0 * texel)));
    float before = max(dot(n, u_lightWorld), 0.0) * 0.75 + 0.35;
    float after = max(dot(nd, u_lightWorld), 0.0) * 0.75 + 0.35;
    float shade = clamp(after / before, 0.45, 1.6);
    // The floor's own dirt: the ground's detail texture, read finer than the ground wears it,
    // so the packed floor is the same dirt the surface has, pressed close - and it agrees with
    // the ground around it in grain and colour by construction.
    vec4 tex = vec4(0.5);
    if (u_dirt > 0.0)
        tex = DetailAt(wp, dwx, dwy, n, kPatternRutFloor);
    // The dirt the tire left is this ground's own dirt, pressed: only the things pressed dirt
    // does to a colour are done to it - a little less varied, a touch warmer, and darker. Not
    // one of these is a colour of its own, so the track's own texture comes through and the
    // rut reads as the surface read through dirt rather than as dirt painted on it.
    float depth = min(m * k, 1.0);
    float l = max(Luma(c), 1e-3);
    vec3 col = mix(c, vec3(l), 0.22 * depth);  // packed earth varies less than the surface
    col *= mix(vec3(1.0), vec3(1.07, 0.99, 0.87), depth);  // browner (the user: "slightly darker brown")
    col *= mix(1.0, 0.55, depth);              // and darker: the press, not a paint
    // The ground already wears the detail texture, so the floor wears it again only lightly:
    // its grain then reads as the same dirt pressed close, not as a second layer of it.
    col *= 1.0 + (tex.a - 0.5) * 0.25 * depth;
    col *= 1.0 + (tex.b - 0.5) * 0.3 * depth;
    // Groove floors keep down out of the light: darker where the map's height steps up to a
    // lip around them, and up the walls, where the ground climbs back out of the channel.
    float aoGroove = clamp(sNear.y * wNear - m, 0.0, 1.0);
    // And lit as the ground that holds it is lit: where its floor was drawn in the sun and this
    // pixel stands in a shadow (or the other way round), the ratio carries the rut across, the
    // way the composite itself weighs ao and sun below.
    float aoR = clamp(lFloor.x / max(lHere.x, 1e-3), 0.35, 2.0);
    float litR = clamp(mix(0.42, 1.0, lFloor.y) / max(mix(0.42, 1.0, lHere.y), 1e-3), 0.35, 2.2);
    float relight = mix(1.0, aoR, u_ao) * mix(1.0, litR, u_shadow);
    col *= shade * relight * (1.0 - 0.3 * k * aoGroove);
    // Loose dirt thrown up along the lips: this ground's own colour, broken up and catching a
    // little more of the light. Mixed in rather than added to, so the lips don't leave a pale
    // ring on pale ground or a dark one on dark. Kept to the rut's shallow flanks: the walls,
    // where the dirt really was pushed aside, not down the floor of the channel.
    float edge = clamp(around - m, 0.0, 1.0) * k * smoothstep(0.25, 0.1, m);
    float clods = smoothstep(0.35, 0.75, PatternNoise(wp, kPatternRutClods) * 0.6 +
                                             Hash13(floor(PatternPos(wp, kPatternRutCrumbs)) + u_phaseI[kPatternRutCrumbs]) * 0.4);
    col = mix(col, c * (0.92 + 0.24 * clods) * relight, edge * (0.3 + 0.45 * clods));
    if (u_tread > 0.5)
        col = TreadPrints(col, t, m, wp, dwx, dwy, n);
    return col;
}

)GLSL" R"GLSL(
// Whether the game drew bare ground at this pixel, nothing standing on it: not your bike, not your
// boots (the dug grooves borrow the ground's look from a little way off, and borrowing your tire there
// put a copy of it in the rut). Its depth where the ground was expected (zExpect, when asked: < 0 not),
// the ground the terrain left there before anything stood on it, to the millimetre, and not one of your
// own wheels as the game drew them. And, asked with nExpect (view space; zero: not), facing the way
// the ground here faces: where a tire or a boot touches the ground it's within a centimetre of it,
// and the terrain's own depth can have your bike in it (drawn before the terrain pass ended), but the
// bottom of a tire curves away underneath and a boot's side stands up - neither faces like the ground.
bool BareGroundAt(vec2 uv, float zExpect, vec3 nExpect)
{
    float d = textureLod(u_depth, uv, 0.0).r;
    if (IsSky(d))
        return false;
    float z = LinearZ(d);
    if (zExpect > 0.0 && abs(z - zExpect) > 0.01 * zExpect + 0.03 * u_metre)
        return false;
    if (dot(nExpect, nExpect) > 0.5 && dot(NormalAt(u_depth, uv, ViewPos(uv, d)), nExpect) < 0.9)
        return false;
    if (u_haveTerrain > 0.5 && abs(LinearZ(textureLod(u_terrainDepth, uv, 0.0).r) - z) > 0.002 * z + 0.004)
        return false;
    if (u_wheelMaskOn > 0.5 && abs(LinearZ(textureLod(u_wheelMask, uv, 0.0).r) - z) < 0.006 * z + 0.02)
        return false;
    return true;
}

// The rut your tires dug here: how much groove (x) and the fullest groove beside it (y), as
// TireMarks reads them (0..1, with the marks' strength). Where y is well above x is a rut's lip.
vec2 RutStatsAt(vec3 p)
{
    vec2 t = u_markCam + vec2(dot(p, u_markU), dot(p, u_markV)) / u_markTexel;
    float inNear = min(min(t.x, u_markSize - t.x), min(t.y, u_markSize - t.y)) * (u_markTexel / u_metre);
    return MarkStatsNear(t) * (smoothstep(0.0, MarkBlend(), inNear) * u_marks);
}

// Value noise over the ground on a stretched lattice: pattern k's position turned onto the rows r0 and r1
// (whole numbers, so the camera's whole part of the phase stays whole - stretched any other way, it would
// jump as the camera wraps). x: its value (0..1); yz: its slope over the world's x and z, a game unit.
vec3 PlaneNoise(vec2 q, vec2 w, float freq, vec2 r0, vec2 r1, float layer)
{
    vec2 s = vec2(dot(q, r0), dot(q, r1));
    vec2 i = floor(s) + vec2(dot(w, r0), dot(w, r1)), f = fract(s);
    vec2 u = f * f * (3.0 - 2.0 * f), du = 6.0 * f * (1.0 - f);
    float a = Hash13(vec3(i, layer)), b = Hash13(vec3(i + vec2(1.0, 0.0), layer));
    float c = Hash13(vec3(i + vec2(0.0, 1.0), layer)), d = Hash13(vec3(i + vec2(1.0, 1.0), layer));
    float e = a - b - c + d;
    vec2 g = du * vec2(b - a + e * u.y, c - a + e * u.x);
    return vec3(a + (b - a) * u.x + (c - a) * u.y + e * u.x * u.y, (r0 * g.x + r1 * g.y) * freq);
}
// (Over the ground: the world's x and z.)
vec3 StretchedNoise(vec3 wp, int k, vec2 r0, vec2 r1, float layer)
{
    return PlaneNoise(PatternPos(wp, k).xz, u_phaseI[k].xz, u_freq[k], r0, r1, layer);
}
// The same over any surface, triplanar (wts: how much each of the world's planes faces it - x, y, z): x its
// value, yzw its slope in the world. A steep face reads the planes it faces rather than the ground's,
// which, seen down it, stretched the pattern into streaks.
vec4 SurfaceNoise(vec3 wp, int k, vec2 r0, vec2 r1, float layer, vec3 wts)
{
    vec3 q = PatternPos(wp, k), w = u_phaseI[k];
    vec3 t = PlaneNoise(q.xz, w.xz, u_freq[k], r0, r1, layer);
    vec4 r = vec4(t.x, t.y, 0.0, t.z) * wts.y;
    if (wts.y < 0.98) {
        vec3 sx = PlaneNoise(q.zy, w.zy, u_freq[k], r0, r1, layer);  // (facing x: its z and y)
        vec3 sz = PlaneNoise(q.xy, w.xy, u_freq[k], r0, r1, layer);  // (facing z: its x and y)
        r += vec4(sx.x, 0.0, sx.z, sx.y) * wts.x + vec4(sz.x, sz.y, sz.z, 0.0) * wts.z;
    }
    return r;
}

// Snow on what isn't the track's terrain - the land round it, a roof (WEATHER): how much (0..1). Only what was
// drawn solid before anything see-through (not a tree, a bush), what faces up (not a wall, a banner), and
// never a bike or a rider (a ball round each one drawn: u_riderSpots) nor anything right by the camera
// (your own bike, in first person).
float SnowOnScenery(vec3 p, vec3 nWorld, float d)
{
    float up = smoothstep(0.45, 0.75, dot(nWorld, u_up));
    if (up <= 0.0)
        return 0.0;
    if (u_seeShotOn > 0.5 && abs(d - textureLod(u_seeDepth, v_uv, 0.0).r) > 1e-7)
        return 0.0;
    up *= smoothstep(2.5 * u_metre, 4.0 * u_metre, length(p));
    for (int i = 0; i < u_riderSpotCount; ++i) {
        vec4 s = u_riderSpots[i];
        up *= smoothstep(s.w, 1.25 * s.w, length(p - s.xyz));
    }
    return up;
}

// Snow on the ground (WEATHER): white, a little blue in it, with the fine texture the wind gives it up close -
// soft lumps (~30 cm) and small ripples over them (~8 cm across, a few times as long), lit by the sun and
// faded before they'd shimmer (never long lines across the track) - and its powdery grain; its slopes plainly
// shaded (a jump's face turned from the sun grey-blue). How much (u_snowAmount) is how much of the ground it
// covers, all over alike: lower, it breaks up into patches with the dirt between (fewest on steep faces), each
// patch still solid snow, its edges broken up finely - never the snow made see-through. A rut through it goes
// by how deep it was dug: packed snow where a tire only pressed it, its walls in their own blue-grey shade with
// slush, the dark wet dirt at the bottom (darker the deeper the snow, u_snowDepth - deeper snow also has
// crisper edges); along its edges a lip of snow pushed aside. cover: how much of this is snow (for the cold
// blue of its shadows, after the lighting).
vec3 Snow(vec3 c, vec3 p, vec3 wp, vec3 dwx, vec3 dwy, vec3 n, vec3 nb, float z, float ground, vec2 rut, out float cover)
{
    float deep = u_snowDepth;
    float a = u_snow * u_snowAmount;
    float upright = smoothstep(0.15, 0.55, dot(n, u_up));
    // The drifts over the ground (a few metres, and ~60 cm on them).
    vec3 d1 = StretchedNoise(wp, kPatternDrifts, vec2(1.0, 0.0), vec2(0.0, 1.0), 11.0);
    vec3 d2 = StretchedNoise(wp, kPatternDriftsFine, vec2(1.0, 0.0), vec2(0.0, 1.0), 12.0);
    float drifts = d1.x * 0.65 + d2.x * 0.35;
    // Its texture: the lumps (10 times their pattern's frequency both ways) and the ripples on them (25 times
    // across, 10 along (4, 3)/5), each faded as it comes down to a pixel across.
    // (On a steep face, read along the face itself - SurfaceNoise.)
    vec3 wts = pow(abs(n), vec3(4.0));
    wts /= wts.x + wts.y + wts.z;
    float px = max(length(dwx), length(dwy));
    float fl = 10.0 * u_freq[kPatternSnowLumps], fr = 25.0 * u_freq[kPatternSnowRipples];
    vec4 lumps = SurfaceNoise(wp, kPatternSnowLumps, vec2(10.0, 0.0), vec2(0.0, 10.0), 3.1, wts);
    vec4 ripples = SurfaceNoise(wp, kPatternSnowRipples, vec2(-15.0, 20.0), vec2(8.0, 6.0), 5.7, wts);
    float seenL = 1.0 - smoothstep(0.15, 0.4, px * fl), seenR = 1.0 - smoothstep(0.12, 0.35, px * fr);
    seenL *= 1.0 - smoothstep(8.0 * u_metre, 20.0 * u_metre, z);  // (further, they read as blotches)
    // (Its slope laid along the surface itself - on a berm's face too.)
    vec3 tilt = lumps.yzw / fl * 0.07 * seenL + ripples.yzw / fr * 0.16 * seenR;
    vec3 ns = normalize(n - (tilt - n * dot(tilt, n)));
    // Its grain: from above, and on a steep face along the side it faces most.
    float sg = u_freq[kPatternSnowGrain];
    float nearGrain = 1.0 - smoothstep(3.0 * u_metre, 10.0 * u_metre, z);
    vec3 gq = PatternPos(wp, kPatternSnowGrain);
    float grainRaw = textureGrad(u_detail, gq.xz, dwx.xz * sg, dwy.xz * sg).a;
    if (wts.y < 0.98) {
        bool facesX = wts.x > wts.z;
        vec2 sq = facesX ? gq.zy : gq.xy, sx = facesX ? dwx.zy : dwx.xy, sy = facesX ? dwy.zy : dwy.xy;
        grainRaw = mix(textureGrad(u_detail, sq + vec2(0.37, 0.61), sx * sg, sy * sg).a, grainRaw, wts.y);
    }
    float grain = (grainRaw - 0.5) * nearGrain;
    // Lit: the ground's broad shape by the sun (more of it than the overcast's own light, so a slope reads)
    // and by the sky - less of it on a steep face, whatever the sun does; its texture on that. Turned away,
    // bluer (the sky lights it).
    const float sunW = 0.5;
    float flatL = 1.0 - sunW + sunW * max(dot(u_up, u_lightWorld), 0.0);
    float upB = clamp(dot(nb, u_up), 0.0, 1.0);
    float sky = upB * upB;
    float shading = clamp((1.0 - sunW + sunW * max(dot(nb, u_lightWorld), 0.0)) / max(flatL, 0.2) * (0.65 + 0.35 * sky),
                          0.5, 1.15);
    // (The texture lit from low, ~35 degrees off the surface itself, the sun's way round along it: lit from high
    // or by an overcast sky, a texture this fine hardly showed at all. Off the surface, not the world's level: lit
    // from a fixed low light, a berm's face turned from it had its texture blown up into bands.)
    vec3 along = u_lightWorld - n * dot(u_lightWorld, n);
    along = dot(along, along) > 1e-4 ? normalize(along) : normalize(cross(n, vec3(0.0, 0.0, 1.0)) + vec3(1e-4));
    vec3 low = normalize(along * 0.82 + n * 0.57);
    float relief = clamp((max(dot(ns, low), 0.0) * 0.8 + 0.3) / 0.756, 0.7, 1.3) * (1.0 + 0.04 * (lumps.x - 0.5) * seenL);
    vec3 fresh = vec3(0.6, 0.63, 0.69) * (1.0 + 0.1 * grain);  // (less bright: the user)
    fresh *= mix(vec3(0.8, 0.88, 1.08), vec3(1.0), smoothstep(0.6, 1.0, shading * relief));
    vec3 snow = fresh * shading * relief;
    // Where it lies: covered where the drifts are over the amount's edge (75% all the flat ground, steep faces
    // bare in places; 100% all of it; lower, patches spread all over), fewer on steep faces. Solid snow in
    // a patch, faded at its edge (below).
    float field = drifts - 0.3 * (1.0 - upright);
    // (The edge for a share of the ground bare - the drifts' values aren't spread evenly, mostly near the
    // middle: their spread measured, this fits it - so the amount is how much is covered, evenly: 50% about
    // two thirds of it, 25% a third. From 70% all the flat ground; on to 100%, the steep faces too.)
    float bareShare = 1.0 - min(a / 0.7, 1.0), b5 = bareShare - 0.5;
    float edge = a <= 0.7 ? 0.5 + b5 * 0.42 + b5 * b5 * b5 * 1.1 : mix(0.15, -0.5, (a - 0.7) / 0.3);
    // Its edge faded, as the user's picture has it: over a metre or two the snow thins out over the dirt - a
    // soft fade, broken up a little by its texture (not by its grain: specks everywhere read as salt), the dirt
    // under it dark and damp. (Wider for thin snow.)
    float speckle = (clamp((grainRaw - 0.5) * 2.0, -0.5, 0.5) * nearGrain * 0.25 + (mix(0.5, ripples.x, seenR) - 0.5) * 0.45 +
                     (lumps.x - 0.5) * 0.6) * mix(0.1, 0.06, deep);
    float soft = mix(0.11, 0.06, deep);
    float settled = smoothstep(edge - soft, edge + soft, field + speckle) * smoothstep(0.0, 0.03, a);
    // The dirt under it, damp; a rut's floor wet and dark.
    vec3 wet = c * mix(1.0, 0.62, min(a / 0.75, 1.0)) * mix(1.0, 0.88, deep);
    vec3 floorDirt = c * mix(0.5, 0.24, deep);
    float m = rut.x, lip = clamp(rut.y - rut.x, 0.0, 1.0);
    float pressed = smoothstep(0.03, 0.18, m);
    float wall = smoothstep(0.1, mix(0.3, 0.42, deep), m);
    float bare = smoothstep(mix(0.28, 0.4, deep), mix(0.55, 0.7, deep), m);
    vec3 col = mix(snow, snow * vec3(0.84, 0.87, 0.92), pressed);  // packed: duller, greyer
    col = mix(col, mix(snow * vec3(0.58, 0.63, 0.72), wet, 0.3), wall);  // its walls, in their own shade
    col = mix(col, snow * 1.07, lip * (1.0 - wall) * 0.8);  // the snow pushed aside, fresh and lit
    vec3 under = mix(wet, floorDirt, bare);
    col = mix(col, under, bare);
    cover = settled * (1.0 - wall) * ground;
    return mix(c, mix(under, col, settled), ground);
}


)GLSL" R"GLSL(
// An autumn leaf's colour (linear albedo) by a number 0..1: deep red, red-orange, orange, golden yellow,
// brown, now and then a yellow-green one not turned yet.
vec3 LeafColour(float h)
{
    const vec3 c0 = vec3(0.42, 0.05, 0.03), c1 = vec3(0.62, 0.14, 0.03), c2 = vec3(0.74, 0.30, 0.04);
    const vec3 c3 = vec3(0.72, 0.50, 0.06), c4 = vec3(0.30, 0.15, 0.06), c5 = vec3(0.42, 0.40, 0.08);
    float x = clamp(h, 0.0, 1.0) * 5.0;
    return x < 1.0 ? mix(c0, c1, x) : x < 2.0 ? mix(c1, c2, x - 1.0) : x < 3.0 ? mix(c2, c3, x - 2.0)
         : x < 4.0 ? mix(c3, c4, x - 3.0) : mix(c4, c5, x - 4.0);
}
// A maple leaf's outline in its own square (-1..1, the stem at -y, the tip at +y): > 0 inside. Five
// pointed lobes - the long one at the tip, two at the sides, two small ones by the stem - with deep notches
// between them, a toothed edge, and its stem. jag: how toothed (0..1).
float LeafShape(vec2 q, float jag)
{
    vec2 p = q - vec2(0.0, -0.1);
    float a = atan(p.x, p.y);  // (0 at the tip, +-pi at the stem)
    float r = 0.36;
    r += 0.52 * pow(max(0.0, 1.0 - abs(a) / 0.7), 1.1);
    r += 0.47 * pow(max(0.0, 1.0 - abs(abs(a) - 1.2) / 0.62), 1.1);
    r += 0.26 * pow(max(0.0, 1.0 - abs(abs(a) - 2.2) / 0.55), 1.1);
    r += (0.02 + 0.03 * jag) * abs(sin(a * 22.0));
    float leaf = r - length(p);
    float stem = min(0.035 - abs(q.x), min(q.y + 1.0, -0.1 - q.y));
    return max(leaf, stem);
}

// Autumn: fallen leaves on the ground (two layers of the litter texture, a metre and 0.73 m a tile, so its
// tiling doesn't show), more in some places than others; as many as the slider says (each leaf has its
// own number: those under the amount lie there), fewer in the ruts (pressed in, pushed aside). Lit as the
// snow is, by the ground's broad shape, under the shadows and the light the composite lays on after.
vec3 Leaves(vec3 c, vec3 wp, vec3 dwx, vec3 dwy, vec3 nb, float ground, vec2 rut)
{
    float s1 = u_freq[kPatternLeaves], s2 = u_freq[kPatternLeavesB];
    // (Each layer turned its own way: their repeats, lined up with the world's axes, read as rows running to
    // the horizon.)
    const mat2 turnA = mat2(0.921, 0.391, -0.391, 0.921), turnB = mat2(0.602, -0.799, 0.799, 0.602);
    // (Placed from the camera: its own phase in the turned layer comes from the CPU, in double - turning
    // PatternPos's fraction alone moved the leaves each time the camera crossed a metre.)
    vec2 offset = (wp - u_camWrapped).xz;
    vec4 a = textureGrad(u_leafTex, turnA * offset * s1 + u_leafPhaseA, turnA * dwx.xz * s1, turnA * dwy.xz * s1);
    vec4 b = textureGrad(u_leafTex, turnB * offset * s2 + u_leafPhaseB + vec2(0.37, 0.61), turnB * dwx.xz * s2,
                         turnB * dwy.xz * s2);
    // (Scattered: the litter itself is leaves well apart. The amount: how much of the ground has them - a
    // broad noise over the track, the slider letting more of it in - and at the top of it a second layer.
    // Nothing here depends on the texture's own blending far off, so they hold still as you ride.)
    float spread = PatternNoise(wp, kPatternDrifts) * 0.7 + PatternNoise(wp, kPatternDriftsFine) * 0.3;
    float here = smoothstep(1.0 - u_leaves, 1.0 - u_leaves + 0.3, spread + 0.15 * u_leaves);
    a.r = max(a.r, 1e-3);  // (the texture is times how much of a texel is a leaf: divided back out)
    float ca = a.r * here;
    float cb = b.r * here * smoothstep(0.7, 1.0, u_leaves) * smoothstep(0.3, 0.7, spread);
    float cover = ca + cb * (1.0 - ca);
    if (cover < 0.003)
        return c;
    vec3 la = LeafColour(a.g / a.r) * (0.45 + 0.75 * a.b / a.r), lb = LeafColour(b.g / max(b.r, 1e-3)) * (0.45 + 0.75 * b.b / max(b.r, 1e-3));
    vec3 leaf = (la * ca + lb * cb * (1.0 - ca)) / cover;
    float sunW = 0.6 * (1.0 - 0.5 * u_overcast);
    float flatL = 1.0 - sunW + sunW * max(dot(u_up, u_lightWorld), 0.0);
    float shading = clamp((1.0 - sunW + sunW * max(dot(nb, u_lightWorld), 0.0)) / max(flatL, 0.2), 0.6, 1.08);
    float tamped = smoothstep(0.03, 0.25, max(rut.x, 0.7 * rut.y));
    // (Far off, where the leaves are smaller than a pixel, a light scatter of their colour rather than rows of
    // them glinting along the tiles.)
    float distant = 1.0 - 0.9 * smoothstep(15.0 * u_metre, 45.0 * u_metre, length(wp - u_camWrapped));
    return mix(c, leaf * shading, cover * ground * distant * (1.0 - 0.85 * tamped));
}

// How far (in game units) this pixel's ray has to go down along the ray to reach the groove's
// surface, 0 where there's none: the map holds how deep each 4 cm texel is pressed, and the
// ray is marched against those heights, down from the deepest stop to the surface - where the
// groove there is deeper than this stop's height, the ray has reached the dirt. main takes the
// whole look of the surface from that lower point, which is what cuts the grooves into the
// ground rather than laying them on it.
float GrooveDepth(vec3 p, vec3 n, vec3 dirW)
{
    float texel = u_markTexel;
    // The groove's full depth, kept under eight texels (32 cm): marching further than that would
    // slide the surface far outside the groove and carry it with the camera.
    float dep = min(u_markDepth * u_metre * u_marks, 8.0 * texel);
    float vdZ = dot(dirW, n);  // < 0: this pixel's ray goes into the ground; a view shallower
                               // than this keeps its own shift growing, so the depth eases out
    if (dep <= 0.5 * texel || vdZ > -0.12)
        return 0.0;
    dep *= smoothstep(-0.12, -0.26, vdZ);  // eases out rather than cutting: a hard cut would
                                          // make whole strips of the rut appear and vanish at
                                          // once as you walk round it
    if (dep <= 0.5 * texel)
        return 0.0;
    vec2 t = u_markCam + vec2(dot(p, u_markU), dot(p, u_markV)) / texel;
    // How far inside the window this is: the depth fades out over the last kMarkBlend metres
    // with the map, so the floor can't slide past the fade into the strip the window cleared.
    float inNear = min(min(t.x, u_markSize - t.x), min(t.y, u_markSize - t.y)) * (texel / u_metre);
    float wNear = smoothstep(0.0, MarkBlend(), inNear);
    if (wNear < 0.004)
        return 0.0;
    vec2 sNear = MarkStatsNear(t);
    float m = sNear.x * wNear, around = max(sNear.y * wNear, m);
    if (m < 0.004 && around < 0.004)
        return 0.0;
    // Where the floor sits at full depth: texels along the ray's own course over the map - the part
    // of it along the surface (the groove is dug in along the surface's normal; the map is the
    // ground seen from above). Taken whole, the ray's way into a steep berm faced head-on is mostly
    // level: the march ran across the map to ruts up or down the slope, and the floor came from
    // there - the ruts smeared up and down a berm seen from the front. (Flat ground: the same.)
    vec3 across = dirW - n * vdZ;
    vec2 shift = vec2(dot(across, u_markUW), dot(across, u_markVW)) * (dep / max(-vdZ, 1e-3)) / texel;
    shift *= wNear;
    // Down from the deepest stop to the ground itself: the first stop under whose height the
    // ray's own height there has fallen is where the ray has reached the dirt. The crossing is
    // then weighed from that stop and the deeper one it missed, so the floor is put where the
    // two say rather than at a stop: no steps in the depth, and no jitter to grow into noise
    // the deeper the groove is. The last stop is the ground's own level, which the depth of a
    // shallow pixel is measured from.
    float sPrev = 1.0, gPrev = 0.0;
    for (int i = 0; i <= 5; ++i) {
        float s = float(5 - i) / 5.0;
        // The map's own press never goes above 1.0, so this only keeps a texel that did
        // (strength from the panel rounding up) from asking for a floor below the march.
        float g = min(MarkNear(t + shift * s) * wNear, 1.0) - s;  // >= 0: the ray is in the dirt
        if (g >= 0.0) {
            if (i == 0)
                return dep;  // the ray is already under the dirt at the groove's full depth
            return clamp(sPrev - gPrev * (s - sPrev) / max(g - gPrev, 1e-4), 0.0, 1.0) * dep;
        }
        sPrev = s;
        gPrev = g;
    }
    return 0.0;
}

// Mud on your tires: clumps caked on the tread and the sidewalls that turn with the wheel, a
// little dust on the rim and hub. Lit by the sun from the surface's own normal.
vec3 TireDirt(vec3 c, vec3 p, vec3 nView, float ground)
{
    float m = u_metre;
    for (int i = 0; i < 2; ++i) {
        if (u_wheelOn[i] < 0.5)
            continue;
        vec3 q = (u_wheelLocal[i] * vec4(p, 1.0)).xyz;
        float r = length(q.yz), a = abs(q.x), R = u_wheelRadius[i];
        // Only pixels of your wheel get here (the mask), so where the tire is isn't guessed from how
        // far it is from the axle (that guess, a few cm off, put the mud on the rim and spokes): the
        // tire is the dark rubber. From the rim (about 0.6 of the wheel's radius) out to a little past
        // the tire (in case its size or the axle is a bit off).
        // (From the rim out: the spokes in the bike's shade are dark too.)
        if (r < 0.58 * R || r > 1.25 * R || a > 0.25 * m)
            continue;
        float radial = smoothstep(0.58 * R, 0.66 * R, r) * (1.0 - smoothstep(1.15 * R, 1.25 * R, r));
        float rubber = 1.0 - smoothstep(0.08, 0.2, Luma(c));  // c is linear here
        float tire = radial * rubber;
        float hub = radial * (1.0 - rubber);                  // the rim, spokes and hub: a dusting
        float tread = smoothstep(0.75 * R, 0.95 * R, r);
        float edge0 = 0.7 - 0.7 * u_tireDirt - 0.2 * tread;
        // The pattern turns with the tire. Turning fast, a frame apart it would be a different one
        // (it flickered), so it's blended into how much mud there is all the way round at that
        // distance from the axle, 8 places round averaged: what a spinning tire looks like. Never
        // all or nothing, and steady whatever the speed.
        float spin = 1.0 - u_wheelStretch[i];  // 0 standing still, towards 1 turning fast
        vec3 cp = vec3(atan(q.z, q.y) * R, q.x, r) * (26.0 / m);
        float n = ValueNoise(cp) * 0.6 + ValueNoise(cp * 2.4 + 7.0) * 0.4;
        float still = smoothstep(edge0, edge0 + 0.1, n), around = 0.0, hubRound = 0.0;
        if (spin > 0.01) {
            for (int k = 0; k < 8; ++k) {
                vec3 ck = vec3(float(k) * (6.2831853 * R / 8.0) * (26.0 / m) + 0.37, cp.y, cp.z);
                float nk = ValueNoise(ck) * 0.6 + ValueNoise(ck * 2.4 + 7.0) * 0.4;
                around += smoothstep(edge0, edge0 + 0.1, nk) * 0.125;
                hubRound += smoothstep(0.45, 0.7, nk) * 0.125;
            }
        }
        float cover = tire * mix(still, around, spin);
        cover = max(cover, hub * 0.35 * u_tireDirt * mix(smoothstep(0.45, 0.7, n), hubRound, spin));
        vec3 mud = mix(vec3(0.15, 0.095, 0.055), vec3(0.34, 0.23, 0.14), ValueNoise(vec3(cp.x * (1.0 - spin), cp.yz) * 0.45 + 3.0));
        float lit = 0.45 + 0.8 * max(dot(nView, u_lightView), 0.0);
        c = mix(c, mud * lit, cover);
    }
    return c;
}
)GLSL" R"GLSL(
vec3 Stars(vec3 d)
{
    vec3 a = abs(d);
    vec2 uv;
    float face;
    if (a.x >= a.y && a.x >= a.z) { uv = d.yz / a.x; face = d.x > 0.0 ? 0.0 : 1.0; }
    else if (a.y >= a.z)          { uv = d.xz / a.y; face = d.y > 0.0 ? 2.0 : 3.0; }
    else                          { uv = d.xy / a.z; face = d.z > 0.0 ? 4.0 : 5.0; }
    // About 1 cell in 70 holds a star: a sparse sky, mostly faint ones and a few bright.
    const float kCells = 110.0;  // per half face
    vec2 g = uv * kCells;
    vec2 cell = floor(g);
    float h = Hash13(vec3(cell, face));
    if (h < 0.986)
        return vec3(0.0);
    vec2 at = vec2(Hash13(vec3(cell, face + 7.0)), Hash13(vec3(cell, face + 13.0))) * 0.6 + 0.2;
    vec2 off = (fract(g) - at) / max(u_pixelAngle * kCells, 1e-5);  // in pixels
    float mag = fract(h * 37.0);
    float bright = 0.12 + 0.9 * mag * mag * mag;
    float b = exp(-dot(off, off) * 3.2);  // a point about a pixel wide
    float twinkle = 0.8 + 0.2 * sin(u_time * (1.5 + 3.0 * fract(h * 91.0)) + h * 60.0);
    vec3 colour = mix(vec3(0.75, 0.82, 1.0), vec3(1.0, 0.9, 0.75), fract(h * 13.0));
    return colour * (b * bright * twinkle);
}

// The night sky's own colour: a little lighter toward the horizon.
vec3 NightBase(float h)
{
    return mix(vec3(0.0040, 0.0060, 0.0130), vec3(0.0007, 0.0011, 0.0032), sqrt(max(h, 0.0))) * u_nightLevel;
}

vec3 NightSky(vec3 d)
{
    float h = dot(d, u_up);
    vec3 col = NightBase(h);
    // (WEATHER: the clouds hide the stars and the moon - its glow through them a little.)
    col += Stars(d) * (smoothstep(0.0, 0.2, h) * (1.0 - u_overcast));
    float m = dot(d, u_moonWorld);
    col += vec3(0.85, 0.88, 0.95) * smoothstep(0.99955, 0.99975, m) * (1.5 * (1.0 - u_overcast));
    col += vec3(0.25, 0.30, 0.45) * (pow(max(m, 0.0), 300.0) * 0.12 + pow(max(m, 0.0), 16.0) * 0.012) * u_nightLevel *
           (1.0 - 0.7 * u_overcast);
    return col;
}

// The colour the distance fades into at dusk and at night, looking along d.
vec3 HazeColour(vec3 d)
{
    float toward = max(dot(d, u_sunWorld), 0.0);
    vec3 dusk = mix(vec3(0.45, 0.32, 0.30), vec3(0.95, 0.55, 0.30), u_golden * pow(toward, 3.0)) * u_exposure;
    return mix(dusk, NightBase(0.0), u_night);
}

vec3 Sky(vec3 game, vec3 d)
{
    float h = dot(d, u_up);
    float toward = max(dot(d, u_sunWorld), 0.0);
    vec3 base = game * u_exposure * mix(vec3(1.0), vec3(0.7, 0.75, 0.95), 1.0 - u_day);
    float band = 1.0 - smoothstep(-0.05, 0.5, h);
    vec3 glow = mix(vec3(0.95, 0.38, 0.12), vec3(1.0, 0.72, 0.38), pow(toward, 8.0));
    float glowAmount = clamp(u_golden * band * (0.35 + 1.1 * pow(toward, 4.0)), 0.0, 0.9);
    vec3 dusk = mix(base, glow * (0.3 + 0.9 * pow(toward, 3.0)), glowAmount);
    dusk += vec3(1.0, 0.85, 0.6) * pow(toward, 900.0) * 3.0 * u_golden;  // the low sun's disc
    return mix(dusk, NightSky(d), u_night);
}

)GLSL" R"GLSL(
// ---- Rain (WEATHER) ----------------------------------------------------------------------
// The sky as the composite shows it, looking along d (world): the game's sky colour there (game,
// as it drew it), painted by the time of day and, in the weather, overcast - darker in the rain.
vec3 SkyLook(vec3 game, vec3 d)
{
    vec3 c = game;
    if (u_tod > 0.5)
        c = Sky(c, d);
    if (u_overcast > 0.0) {
        // Overcast: the blue goes grey, the clouds stay a little lighter, the sun is hidden.
        float l = Luma(c);
        vec3 overcast = (vec3(l) * vec3(0.93, 0.97, 1.04) * 0.92 + u_weatherFog * 0.08) * (1.0 - 0.3 * u_rain);
        c = mix(c, overcast, (0.85 + 0.1 * u_rain) * u_overcast);
        c = mix(c, u_weatherFog, 0.35 * u_weatherHaze * u_overcast * (1.0 - smoothstep(0.0, 0.35, dot(d, u_up))));
    }
    if (u_flash > 0.0) {
        // Lightning: the clouds lit from inside - brightest round the strike, patchy as clouds are
        // (thicker parts brighter), and the whole deck a little.
        float h = dot(d, u_up);
        vec3 onCloud = d / max(h, 0.08);  // where d meets the cloud deck, a deck's height up
        float patchy = ValueNoise(onCloud * 0.9 + 3.1) * 0.65 + ValueNoise(onCloud * 2.6 + 7.7) * 0.35;
        float atStrike = exp(u_flashSpread * (dot(d, u_flashDir) - 1.0));
        float thick = clamp(Luma(c) / max(Luma(u_weatherFog), 1e-3), 0.5, 1.8);
        c += u_flashColour * (u_flash * thick * smoothstep(-0.08, 0.1, h) *
                              (0.25 + 1.7 * atStrike * (0.3 + 0.95 * patchy)));
    }
    return c;
}

// The overcast sky's light, soft, for what reflects it blurred (wet dirt) or where the sky itself
// isn't on screen: the haze's colour at the horizon, lighter overhead.
vec3 SoftSky(vec3 d)
{
    return u_weatherFog * mix(1.0, 1.3, sqrt(clamp(dot(d, u_up), 0.0, 1.0)));
}

// The picture graded as the composite grades the ground (the time of day's tint, its exposure):
// for what a reflection finds on screen, which is the game's own colour.
vec3 Graded(vec3 c)
{
    if (u_tod > 0.5) {
        c *= u_tint * u_exposure;
        c = mix(c, vec3(Luma(c)), u_desaturate);
    }
    return c;
}

// Standing water at wp (0..1): puddles where the ground lies level, in patches over the track
// (more of them and bigger the more Puddles asks for), and here and there in the deepest ruts
// (rut: how much groove the tires dug here). damp: the soaked band around each puddle.
float PuddleAt(vec3 wp, vec3 n, float rut, out float damp)
{
    damp = 0.0;
    if (u_puddles <= 0.0)
        return 0.0;
    float level = smoothstep(0.955, 0.993, dot(n, u_up));
    float fine = PatternNoise(wp, kPatternPuddlesFine);
    float noise = PatternNoise(wp, kPatternPuddles) * 0.7 + fine * 0.3;
    float edge = 0.76 - 0.2 * u_puddles;
    damp = smoothstep(edge - 0.1, edge, noise);
    float pool = smoothstep(edge, edge + 0.02, noise) * level;
    float inRut = smoothstep(0.45, 0.8, rut) * smoothstep(0.62 - 0.22 * u_puddles, 0.66 - 0.22 * u_puddles, fine);
    return max(pool, inRut);
}

// The rain's rings on standing water: the slope they give its surface across the ground. Each
// cell of a grid over the water (about 25 cm, two grids a half cell apart) has a drop land in it
// now and then, at a place of its own each time, and its ring spreads out and dies away. Faded out
// with the distance, where the rings would only shimmer.
vec2 Ripples(vec3 wp, float z)
{
    float fade = (1.0 - smoothstep(5.0 * u_metre, 20.0 * u_metre, z)) * u_rainfall;
    vec2 slope = vec2(0.0);
    if (fade <= 0.0)
        return slope;
    vec2 q0 = PatternPos(wp, kPatternRipples).xz;
    for (int layer = 0; layer < 2; ++layer) {
        vec2 q = q0 + vec2(0.5 * float(layer));
        vec2 cell = floor(q), f = q - cell;
        vec2 whole = u_phaseI[kPatternRipples].xz + cell;
        float t = u_time * 1.3 + Hash13(vec3(whole, 1.0 + float(layer)));
        float drop = floor(t);
        t -= drop;
        vec3 key = vec3(whole, drop * 7.0 + float(layer));
        if (Hash13(key + 5.0) > 0.25 + 0.7 * u_rainfall)
            continue;
        vec2 centre = 0.3 + 0.4 * vec2(Hash13(key), Hash13(key + 2.0));
        vec2 dv = f - centre;
        float d = length(dv);
        float x = d - t * 0.42;  // behind the ring's front: < 0
        float wave = cos(x * 70.0) * exp(-x * x * 900.0) * (1.0 - t) * (1.0 - t);
        slope += dv / max(d, 1e-3) * wave;
    }
    return slope * (0.22 * fade);
}

// Screen-space reflection: what the ray from p along r (view space) meets on the screen, the
// game's own colour of it; found: how sure (0 = nothing, off the screen or only sky). Steps that
// grow as it goes (about 45 m in all), then a few halvings onto the surface it went behind.
vec3 TraceReflection(vec3 p, vec3 r, float jitter, out float found)
{
    found = 0.0;
    float stepLen = 0.15 * u_metre + 0.004 * (-p.z);
    vec3 q = p + r * (stepLen * jitter);
    vec3 prev = q;
    for (int i = 0; i < 24; ++i) {
        prev = q;
        q += r * stepLen;
        stepLen *= 1.18;
        if (q.z > -0.05 * u_metre)
            break;  // behind the camera
        vec2 uv = Project(q);
        if (!OnScreen(uv))
            break;
        float d = textureLod(u_depth, uv, 0.0).r;
        if (IsSky(d))
            continue;
        float behind = -q.z - LinearZ(d);
        if (behind > 0.0) {
            if (behind > stepLen * 1.5 + 0.3 * u_metre)
                continue;  // went behind something nearer: not what it meets
            vec3 a = prev, b = q;
            for (int k = 0; k < 4; ++k) {
                vec3 m = 0.5 * (a + b);
                if (-m.z > LinearZ(textureLod(u_depth, Project(m), 0.0).r))
                    b = m;
                else
                    a = m;
            }
            uv = Project(b);
            vec2 edge = smoothstep(vec2(0.0), vec2(0.07), uv) * smoothstep(vec2(0.0), vec2(0.07), 1.0 - uv);
            found = edge.x * edge.y * (1.0 - 0.5 * float(i) / 24.0);
            return Graded(pow(max(textureLod(u_color, uv, 0.0).rgb, vec3(0.0)), vec3(2.2)));
        }
    }
    return vec3(0.0);
}

// The ground's slope smoothed over about a metre around p (view space), not the one triangle of
// the track's mesh under it: on a berm or a jump's face the mesh is flat faces at quite different
// angles, and the wet shine (glancing, it changes fast with the slope) showed each one as a patch.
// The slopes of six points around it are averaged in, read from the terrain's own depth (nothing
// standing on it - your arm, the bike, a fence - is in that, so none of them can print a ghost of
// itself into the shine), each counted less the further it is from p itself (the ground past a
// crest, behind it on screen, isn't this ground).
vec3 BroadNormalIn(sampler2D depthTex, vec2 uv, vec3 p, vec3 nLocal)
{
    float z = max(-p.z, 1e-3);
    float s = clamp(0.6 * u_metre * u_proj[1][1] / (2.0 * u_texel.y * z), 1.0, 40.0);  // pixels
    vec3 sum = nLocal;
    for (int i = 0; i < 6; ++i) {
        float a = float(i) * 1.0471976 + 0.5;
        vec2 suv = uv + vec2(cos(a), sin(a)) * (s * (i - (i / 2) * 2 == 0 ? 1.0 : 0.55)) * u_texel;
        float d = textureLod(depthTex, suv, 0.0).r;
        if (IsSky(d) || !OnScreen(suv))
            continue;
        vec3 q = ViewPos(suv, d);
        float w = 1.0 - smoothstep(1.2 * u_metre, 2.5 * u_metre, length(q - p));
        vec3 nq = NormalAt(depthTex, suv, q);
        if (w > 0.0 && dot(nq, nLocal) > 0.2)
            sum += nq * w;
    }
    return normalize(sum);
}
vec3 BroadNormal(vec2 uv, vec3 p, vec3 nLocal) { return BroadNormalIn(u_terrainDepth, uv, p, nLocal); }

// Rain on the ground (WEATHER): the dirt soaked, darker and deeper in colour (more so around the
// puddles), and muddy water standing in them. Returns the ground's own colour; refl / reflW: what
// its surface reflects and how much of it, laid over after the lighting (a reflection isn't in the
// sun's shadows): the soft sky on wet dirt, strongest at a glance (the wet look of the distance),
// and in the puddles a mirror - the sky as it's on screen along the reflected ray, and whatever
// the ray meets on screen (bikes, riders, trees, banners), rippled by the rain.
vec3 Rain(vec3 c, vec3 p, vec3 nView, vec3 wp, vec3 n, vec3 dir, float z, float ground, float rut,
          out vec3 refl, out float reflW)
{
    refl = vec3(0.0);
    reflW = 0.0;
    float damp;
    float water = PuddleAt(wp, n, rut, damp) * ground;
    float soak = clamp(u_wet * (0.8 + 0.2 * damp), 0.0, 1.0) * ground;
    vec3 deep = max(mix(vec3(Luma(c)), c, 1.3), vec3(0.0)) * 0.5;
    c = mix(c, deep, soak);
    vec3 muddy = mix(c * 0.6, vec3(Luma(c)) * vec3(1.05, 0.95, 0.8) * 0.55, 0.4);
    c = mix(c, muddy, water);
    float wet = max(u_wet * ground, water);
    if (u_reflect <= 0.0 || wet <= 0.001)
        return c;
    vec2 rip = water > 0.02 ? Ripples(wp, z) : vec2(0.0);
    vec3 nw = normalize(u_up + vec3(rip.x, 0.0, rip.y));  // the water lies level (world y up, as the patterns)
    vec3 nr = normalize(mix(n, nw, water));
    float fres = 0.02 + 0.98 * pow(1.0 - clamp(dot(-dir, nr), 0.0, 1.0), 5.0);
    vec3 r = reflect(dir, nr);
    r = normalize(r + u_up * max(0.03 - dot(r, u_up), 0.0));  // never down into the ground
    vec3 env = SoftSky(r);
    vec3 mirror = env;
    if (water > 0.02 && z < 150.0 * u_metre) {
        vec3 rv = transpose(u_viewToWorld) * r;  // view space
        // The sky along r is the sky on screen where r's vanishing point is.
        vec4 vc = u_proj * vec4(rv, 0.0);
        if (vc.w > 1e-4) {
            vec2 vuv = vc.xy / vc.w * 0.5 + 0.5;
            if (OnScreen(vuv) && IsSky(textureLod(u_depth, vuv, 0.0).r)) {
                vec2 edge = smoothstep(vec2(0.0), vec2(0.1), vuv) * smoothstep(vec2(0.0), vec2(0.1), 1.0 - vuv);
                vec3 s = SkyLook(pow(max(textureLod(u_color, vuv, 0.0).rgb, vec3(0.0)), vec3(2.2)), r);
                mirror = mix(env, s, edge.x * edge.y);
            }
        }
        float found;
        vec3 hit = TraceReflection(p + nView * (0.03 * u_metre), rv, Noise(gl_FragCoord.xy), found);
        mirror = mix(mirror, hit, found);
    }
    float sheen = fres * 0.5 * u_wet * ground;
    reflW = clamp(mix(sheen, fres * 1.15, water) * u_reflect, 0.0, 1.0);
    refl = mix(env, mirror, water);
    return c;
}
// What's seen through (a tree, dust over the ground; a far hill over the sky): its own look, lit by the
// time of day as the ground is, hazed as far off as it is: where its draw was repeated into a depth of
// ours (SeeThroughDepth), its own distance - the whole tree alike. Where not (a draw that couldn't be
// repeated): over the sky, half the haze or fog a far hill gets; over the ground, as far as what's behind
// it, the most it can be. (That alone outlined the fence and the ground's far edge behind a tree through
// its leaves, in rain and snow: its top hazed as the far hill behind, its foot as the near ground.)
vec3 SeeThroughLook(vec3 c, vec3 p, vec3 dir, bool overSky)
{
    float zBehind = -p.z;
    float zOwn = -1.0;
    if (u_ownDepthOn > 0.5) {
        float od = textureLod(u_ownDepth, v_uv, 0.0).r;
        if (od < 1.0)
            zOwn = -ViewPos(v_uv, od).z;
    }
    bool known = zOwn > 0.0;
    float zIt = known ? (overSky ? zOwn : min(zOwn, zBehind)) : zBehind;
    bool guessed = overSky && !known;
    if (u_tod > 0.5) {
        c *= u_tint * u_exposure;
        c = mix(c, vec3(Luma(c)), u_desaturate);
        c = mix(c, HazeColour(dir), guessed ? 0.45 * u_haze : (1.0 - exp(-zIt / (450.0 * u_metre))) * 0.8 * u_haze);
    }
    if (u_overcast > 0.0) {
        c = mix(c, vec3(Luma(c)) * vec3(0.96, 0.99, 1.04), 0.25 * u_overcast);
        c *= 1.0 - 0.15 * u_rain;
        c = mix(c, u_weatherFog + u_flashColour * (0.3 * u_flash),
                (guessed ? 0.5 : 0.5 * (1.0 - exp(-zIt / (75.0 * u_metre)))) * 0.7 * u_weatherHaze * u_overcast);
    }
    return c;
}
)GLSL" R"GLSL(
void main()
{
    vec3 c = pow(max(texture(u_color, v_uv).rgb, vec3(0.0)), vec3(2.2));
    float d = textureLod(u_depth, v_uv, 0.0).r;
    bool sky = u_depthOk > 0.5 && IsSky(d);
    // Drawn over the sky without depth (a track's distant hills, its trees): not the sky, though nothing
    // in the depth says so - what differs from the sky as the game drew it.
    bool overSky = false;
    if (sky && u_skyShotOn > 0.5) {
        vec3 drawn = texture(u_color, v_uv).rgb, shot = textureLod(u_skyShot, v_uv, 0.0).rgb;
        overSky = any(greaterThan(abs(drawn - shot), vec3(1.5 / 255.0)));
        sky = !overSky;
    }
    // Drawn over something solid without depth (a tree's trunk and leaves, the game's own dust): the
    // depth says whatever is behind it - the ground, a hill, a fence - and every effect that goes by
    // depth (the dirt detail, ruts, wet and snow, shadows, AO, haze) went onto it: what's behind seen
    // through the tree. What changed in colour since the first see-through draw, its depth as it was.
    // But not what lies flat on the ground itself (a track's decals: painted lines, ruts and patches,
    // the dark under a tuff block - drawn without depth too, the stadiums' floors covered in them): where
    // its draw was repeated into a depth of ours (u_ownDepth) and that's the ground's own, within 15 cm
    // or 1% of the way, it's the ground's look and gets the ground's effects. (Taken for "seen through",
    // a stadium's floor lost its shadows, AO and detail everywhere but right around you.)
    bool overGround = false;
    float seeShare = 0.0;  // how much of it is what's seen through (1: all; less: faint haze, smoke - the ground's look under it)
    // Haze over the ground (drawn without depth, none of its own: a supercross stadium's dust): the effects are
    // worked out on the ground as it was under it (the snapshot's colour), and the change they make to it is
    // given to the colour with the haze (hazeRatio: drawn over that, linear). Worked out on the colour with the
    // haze, the effects that go by the colour - the ground's brightness most, dark ground brightened most -
    // took the darker hazed ground for darker ground: every sheet of dust stood out from the ground beside it.
    bool overHaze = false;
    vec3 hazeDrawn = vec3(0.0);
    if (!sky && !overSky && u_seeShotOn > 0.5 && abs(d - textureLod(u_seeDepth, v_uv, 0.0).r) < 1e-7) {
        vec3 drawn = texture(u_color, v_uv).rgb, shot = textureLod(u_seeShot, v_uv, 0.0).rgb;
        // (By more than a nudge: a stadium lays a faint overlay over its whole floor and stands, drawn
        // without depth, floating above the dirt in places - it moved the floor's colour a few steps and
        // took everything past ~15 m for "seen through": no shadows there. A tree's leaves change it a lot.)
        // (All or nothing, as it was: the haze that changed it by a little - a supercross stadium's - isn't
        // kept for its own depth at all now (kHugeSeeMetres), so it's never told apart here. Shares by how
        // much it changed, and "only lighter: light", took leaves lighter than the dirt behind for haze - the
        // ground's look over the trees.)
        seeShare = any(greaterThan(abs(drawn - shot), vec3(8.5 / 255.0))) ? 1.0 : 0.0;
        overGround = seeShare > 0.0;
        // Only what's known to stand in front: where no see-through draw's own depth was drawn (one that
        // couldn't be drawn again), it's taken for the ground's own look.
        if (overGround && u_ownDepthOn > 0.5) {
            float od = textureLod(u_ownDepth, v_uv, 0.0).r;
            if (od >= 1.0) {
                overGround = false;
            } else {
                float zBehind = -ViewPos(v_uv, min(d, 0.99999)).z, zOwn = -ViewPos(v_uv, od).z;
                if (zBehind - zOwn < max(0.15 * u_metre, 0.01 * zBehind))
                    overGround = false;
            }
        } else if (overGround && u_ownDepthUsed > 0.5) {
            // (None drawn again this frame - nothing see-through near enough, all of it haze: nothing known to
            // stand in front anywhere, the ground's own look everywhere, as where none was drawn above. Taken
            // for "seen through" instead, a supercross stadium's faint dust - hundreds of soft sheets, a few
            // steps of colour each, past 8.5 where they overlap - left patches of ground with no detail, shadows
            // or AO, in the frames with no tree or person near you.)
            overGround = false;
        }
        if (!overGround)
            seeShare = 0.0;
        // (Nothing of its own drawn there - none standing in front, nor a decal lying on the ground: haze.)
        bool ownThere = u_ownDepthOn > 0.5 && textureLod(u_ownDepth, v_uv, 0.0).r < 1.0;
        if (!overGround && !ownThere && u_ownDepthUsed > 0.5 && any(greaterThan(abs(drawn - shot), vec3(0.5 / 255.0)))) {
            overHaze = true;
            hazeDrawn = c;
            c = pow(max(shot, vec3(0.0)), vec3(2.2));
        }
    }

)GLSL" R"GLSL(
    // In uniform control flow, for the detail texture's mip selection.
    vec3 p = ViewPos(v_uv, min(d, 0.99999));
    vec3 wp = u_camWrapped + u_viewToWorld * p;
    vec3 dwx = dFdx(wp), dwy = dFdy(wp);
    vec3 dir = u_viewToWorld * normalize(ViewPos(v_uv, 0.5));
    vec3 rainRefl = vec3(0.0);  // (WEATHER: what wet ground and puddles reflect, and how much)
    float rainReflW = 0.0;

    if (sky) {
        c = SkyLook(c, dir);
    } else if (overSky || seeShare > 0.999) {
        vec3 own = c;
        c = SeeThroughLook(c, p, dir, overSky);
        // The stadium lights on it too (a tree, a cut-out person, a picture's not-quite-clear background - drawn
        // without depth): as on the ground it stands on (the depth behind it), so it's lit with what's round it.
        // (Left unlit, every cut-out person stood in a dark box on the lit ground.)
        if (u_stadiumCount > 0 && !overSky && u_depthOk > 0.5)
            c += StadiumLight(own, p, NormalAt(u_depth, v_uv, p), 0.0);
    } else {
        vec3 seenThrough = seeShare > 0.0 ? SeeThroughLook(c, p, dir, false) : c;
        float z = -p.z;
        vec3 albedo = c;  // what the headlight lights: the surface before the sun's shadows
        vec3 nView = vec3(0.0, 0.0, 1.0);
        float lightOnGround = 0.0;  // (the stadium lights': the terrain, or something on it)
        if (u_depthOk > 0.5) {
            nView = NormalAt(u_depth, v_uv, p);
            float ground = 0.0;
            if (u_haveTerrain > 0.5) {
                float tz = LinearZ(textureLod(u_terrainDepth, v_uv, 0.0).r);
                ground = 1.0 - smoothstep(0.002 * z + 0.004, 0.006 * z + 0.02, abs(tz - z));
            }
            lightOnGround = ground;
            vec3 nWorld = normalize(u_viewToWorld * nView);
            // The scene's own ambient and sun here, gathered once: the rut's lighting below is
            // asked for at the same place the game's picture was, and the two are then weighed
            // against each other and against these the way the composite weighs them at the end.
            vec2 lHere = vec2(1.0);
            if (u_lightOn > 0.5)
                lHere = LightAt(v_uv, z);
            float snowCover = 0.0;  // (WEATHER: how much of this is snow, for its shadows' cold blue)
            // Grooves sink the ground itself: where this pixel's ray reaches down into one, the
            // whole look of the surface (the scene's own colour, its detail, the marks) comes
            // from the groove floor the ray sees through this pixel - a point gd below the
            // ground's level, gd / -vdZ further down the ray. That point itself projects back
            // to this very pixel (it's on the ray), so the game's picture is asked at the point
            // of the ground's level right above it, which sits off to the side on screen: the
            // ground's own texture moves with the groove. The floor's own normal and light are
            // asked there too, so a rut across a hillside or into a shadow is lit as the ground
            // it really sits on.
            vec3 pD = p, wpD = wp, dwxD = dwx, dwyD = dwy;
            vec3 nFloor = nWorld;
            vec2 lFloor = lHere;  // unknown until the floor's own point is asked for: kept equal
                                  // so the rut's own relighting is neutral where it can't be had
            // The relief the marks can reach for this pixel's own view: what the slider asks for,
            // eased out where the ray comes in so shallow that its shift grows faster than it can
            // buy any more floor. GrooveDepth eases exactly this way, so the height the shading
            // below weighs the walls against is the height actually dug here.
            float relief = 0.0;
            if (u_marks > 0.0 && ground > 0.5) {
                float vdZ = dot(dir, nWorld);
                relief = min(u_markDepth * u_metre * u_marks, 8.0 * u_markTexel) *
                         smoothstep(-0.12, -0.26, vdZ);
                float gd = GrooveDepth(p, nWorld, dir);
                if (gd > 0.0 && vdZ < -0.12) {
                    float along = gd / max(-vdZ, 1e-3);
                    vec3 pF = p + transpose(u_viewToWorld) * (dir * along);  // the floor point, view space
                    vec2 suv = Project(pF + nView * gd);  // above it, back at the ground's level: where the game drew it
                    if (OnScreen(suv)) {
                        // One pixel exactly (no filtering: blended with the next one, the edge of a
                        // tire leaked in), and only bare ground: there and in the four pixels around
                        // it, all or nothing. Taken from your tire or a boot instead, the rut showed a
                        // copy of your bike beside the bike - a second tire, a second exhaust, smeared
                        // gear - and, kept soft, a faint one where they touch the ground.
                        suv = (floor(suv / u_texel) + 0.5) * u_texel;
                        float dS = textureLod(u_depth, suv, 0.0).r;
                        vec3 cF = pow(max(textureLod(u_color, suv, 0.0).rgb, vec3(0.0)), vec3(2.2));
                        float zE = -(pF + nView * gd).z;
                        bool bare = BareGroundAt(suv, zE, nView) &&
                                    BareGroundAt(suv + vec2(u_texel.x, 0.0), -1.0, vec3(0.0)) &&
                                    BareGroundAt(suv - vec2(u_texel.x, 0.0), -1.0, vec3(0.0)) &&
                                    BareGroundAt(suv + vec2(0.0, u_texel.y), -1.0, vec3(0.0)) &&
                                    BareGroundAt(suv - vec2(0.0, u_texel.y), -1.0, vec3(0.0));
                        float onGround = bare ? 1.0 : 0.0;
                        // The lip's last part of the way takes a little of each: the depth
                        // there is a fraction of what this groove can reach at all, so the
                        // band stays a band whatever the depth slider says - taking all of
                        // one or none of the other makes that edge flip as you move.
                        float wd = smoothstep(0.05 * relief, 0.3 * relief, gd) * onGround;
                        c = mix(c, cF, wd);
                        if (gd > 0.5 * u_markTexel && onGround > 0.5) {
                            // (The floor's place on the map and its dirt: the surface right over it,
                            // where the groove was pressed in - on flat ground, where it always was;
                            // on a berm's face, the same spot of the face, not one up or down it.)
                            pD = pF + nView * gd;
                            wpD = wp + dir * along + nWorld * gd;
                            dwxD = dFdx(wpD);
                            dwyD = dFdy(wpD);
                        }
                        if (onGround > 0.5) {
                            vec3 pv = ViewPos(suv, dS);  // the floor's own view point: its normal and its light
                            nFloor = NormalAt(u_depth, suv, pv);
                            if (u_lightOn > 0.5)
                                lFloor = LightAt(suv, -pv.z);
                        }
                    }
                }
            }
            // Tilled dirt: only on the dirt (told from sand and grass as Dirt colour below tells it), under the
            // fine detail and the tire marks.
            if (u_till > 0.0 && ground > 0.0) {
                vec3 own = c * u_dirtLight;
                float yl = (own.g - own.b) / max(own.r - own.b, 1e-4);
                float rd = smoothstep(0.02, 0.18, (own.r - own.g) / max(own.r, 1e-4));
                vec2 rut = u_marks > 0.0 ? RutStatsAt(pD) : vec2(0.0);
                c = Tilled(c, pD, wpD, dwxD, dwyD, nFloor, z, ground * rd * NotSand(yl),
                           smoothstep(0.03, 0.25, max(rut.x, 0.7 * rut.y)));
            }
            // EXPERIMENTAL realistic dirt and loose dirt on slopes: only on the dirt (told from sand and grass as
            // tilled dirt tells it).
            float expMask = 0.0;
            if (u_real + u_loose > 0.0 && ground > 0.0) {
                vec3 own = c * u_dirtLight;
                float yl = (own.g - own.b) / max(own.r - own.b, 1e-4);
                float rd = smoothstep(0.02, 0.18, (own.r - own.g) / max(own.r, 1e-4));
                expMask = ground * rd * NotSand(yl);
            }
            if (u_dirt > 0.0) {
                float mask = ground * u_dirt * (u_ultra > 0.5 ? 1.0 - smoothstep(70.0 * u_metre, 110.0 * u_metre, z)
                                                              : 1.0 - smoothstep(45.0, 60.0, z));
                // (Where realistic dirt lies near, its own grit stands for most of the detail's.)
                mask *= 1.0 - 0.75 * u_real * expMask * (1.0 - smoothstep(12.0 * u_metre, 30.0 * u_metre, z));
                if (mask > 0.001)
                    c = Dirt(c, wpD, dwxD, dwyD, nFloor, z, mask);
            }
            if (expMask > 0.0) {
                float sun = u_lightOn > 0.5 ? mix(1.0, lFloor.y, u_shadow) : 1.0;
                vec3 nSmooth = normalize(u_viewToWorld * BroadNormal(v_uv, p, nView));
                if (u_real > 0.0)
                    c = RealDirt(c, wpD, dwxD, dwyD, nSmooth, dir, z, expMask * u_real, sun);
                if (u_loose > 0.0)
                    c = LooseDirt(c, wpD, dwxD, dwyD, nSmooth, z, expMask * u_loose, sun);
            }
            if (u_marks > 0.0 && ground > 0.5)
                c = TireMarks(c, pD, wpD, dwxD, dwyD, nFloor, lFloor, lHere, relief);
)GLSL" R"GLSL(
            // Dirt colour: the dirt's own colour stronger or weaker, as bright as it was. Only where it's dirt:
            // more red than green (a track's grass is as green as red or greener), eased in, and not sand: sand is
            // yellower (the same however strong its colour or bright it is: 0.5 and up here, brown dirt 0.2 to
            // 0.43; by the pictures and the tracks' own textures). Under the snow and the rain.
            float sand = 0.0;  // (how much this is sand: for the ground brightness below)
            float yellow = 0.0, reddish = 0.0;
            if ((u_dirtColor != 1.0 || u_groundBright > 1.0 || u_dirtShadeLight > 0.0) && ground > 0.0) {
                vec3 own = c * u_dirtLight;
                yellow = (own.g - own.b) / max(own.r - own.b, 1e-4);
                reddish = smoothstep(0.02, 0.18, (own.r - own.g) / max(own.r, 1e-4));
                sand = reddish * smoothstep(0.42, 0.52, yellow) * (1.0 - TrackPaint(yellow));
            }
            // Dirt shade: the dirt another colour (rich brown, red clay), as bright as it was (times the shade's
            // own brightness) and in the track's light. Only the dirt, the same as the dirt colour below (not
            // sand, not grass); never brighter than its brightest colour was or 1, so it doesn't clip.
            if (u_dirtShadeLight > 0.0 && ground > 0.0) {
                float dirt = ground * reddish * NotSand(yellow);
                vec3 shade = u_dirtShade / u_dirtLight;
                shade *= Luma(c) * u_dirtShadeLight / max(Luma(shade), 1e-5);
                shade *= min(1.0, max(max(c.r, max(c.g, c.b)), 1.0) / max(shade.r, max(shade.g, shade.b)));
                c = mix(c, shade, dirt);
            }
            if (u_dirtColor != 1.0 && ground > 0.0) {
                float dirt = reddish * NotSand(yellow);
                // (Never so strong that its weakest colour - its blue - falls under a quarter of what it was: dirt
                // already strongly coloured, under a warm sun, went neon orange.)
                float l = Luma(c), least = min(c.r, min(c.g, c.b));
                float strongest = (l - 0.25 * least) / max(l - least, 1e-5);
                c = max(mix(vec3(l), c, min(1.0 + (u_dirtColor - 1.0) * ground * dirt, strongest)), vec3(0.0));
            }
            // (Snow on what this pixel shows of the ground: where a groove was dug, its floor - so a rut
            // that is dug into the ground also shows the dirt through the snow.)
            // (And on the land round the track, and roofs: not the terrain, but the snow lies there too.)
            float snowGround = ground;
            if (u_snow > 0.0 && ground < 0.999)
                snowGround = max(ground, SnowOnScenery(p, nWorld, d));
            if (u_snow > 0.0 && snowGround > 0.001)
                c = Snow(c, pD, wpD, dwx, dwy, nFloor, normalize(u_viewToWorld * BroadNormal(v_uv, p, nView)), z, snowGround,
                         u_marks > 0.0 && ground > 0.5 ? RutStatsAt(pD) : vec2(0.0), snowCover);
            // (Autumn: the fallen leaves, on the ground and in the ruts' floors, fewer there.)
            if (u_leaves > 0.0 && ground > 0.001)
                c = Leaves(c, wpD, dwxD, dwyD, normalize(u_viewToWorld * BroadNormal(v_uv, p, nView)), ground,
                           u_marks > 0.0 ? RutStatsAt(pD) : vec2(0.0));
            // (Rain: the soaked dirt and the puddles, on what this pixel shows of the ground too - water
            // stands in a rut's floor.)
            // (Its slope over a metre or so, not the mesh's one flat face: see BroadNormal.)
            if (u_rain > 0.0 && ground > 0.001)
                c = Rain(c, p, nView, wpD, normalize(u_viewToWorld * BroadNormal(v_uv, p, nView)), dir, z, ground,
                         u_marks > 0.0 ? RutStatsAt(pD).x : 0.0, rainRefl, rainReflW);
            // (Not tied to the ground mask: when your bike is drawn before the terrain pass ends, the
            // tire is in the terrain's depth too and counted as ground, and its mud came and went.
            // TireDirt keeps to the tire around its own axle.)
            // (Tire dirt: drawn by the bike shader itself on your tires, see proc_hooks PaintTireDirt.)
            float ao = lHere.x, lit = lHere.y;  // gathered above, beside the groove itself
            // On what stands on the ground, eased in as the surface turns to the sun rather than cut at
            // facing it: the normal read from the depth is noisy on small curved things (a rider's gear),
            // and pixel by pixel it flipped in and out of the map's shadow - pixelated patches.
            float towards = dot(nView, u_lightView);
            if (u_shadowMapOn > 0.5) {
                if (ground > 0.5) {
                    // The ground: its own light is baked in by the game, not turned to this sun, so
                    // ground turned away from the sun is put in shade here, eased in as it turns edge-on.
                    // (Cut at edge-on, as this was, a berm face edge-on to a low sun behind a wall had
                    // its noisy normal flip pixel by pixel between the wall's shadow and full sun: a
                    // speckled patch where the shadow should have been solid.)
                    // (Far off: by the ground's slope smoothed over a metre, eased in gently - the
                    // depth's slope gets noisy with distance.)
                    float far = smoothstep(12.0 * u_metre, 30.0 * u_metre, z);
                    float towardsSun = towards;
                    if (far > 0.0 && abs(towards) < 0.35)
                        towardsSun = dot(normalize(mix(nView, BroadNormal(v_uv, p, nView), far)), u_lightView);
                    float sunSide = u_shadowGround > 0.5 ? smoothstep(-0.02 - 0.08 * far, 0.12 + 0.08 * far, towardsSun) : 1.0;
                    float shade = sunSide > 0.0 ? (u_shadowCast > 0.5 ? MapShadow(p, nView, ground) : 1.0) : 0.0;
                    lit = min(lit, sunSide * shade);
                    g_viewSide = sunSide;
                    g_viewCast = sunSide > 0.0 ? shade : 1.0;
                } else {
                    // (Far off: by its slope smoothed over a metre, eased in gently - noisy, a stadium's
                    // floor piece edge-on to the light took blotches of an arch's shadow.)
                    float far = smoothstep(12.0 * u_metre, 30.0 * u_metre, z);
                    float towardsSun = towards;
                    if (far > 0.0 && abs(towards) < 0.35)
                        towardsSun = dot(normalize(mix(nView, BroadNormalIn(u_depth, v_uv, p, nView), far)), u_lightView);
                    float facing = smoothstep(0.1 * far, 0.2 + 0.15 * far, towardsSun);
                    g_viewSide = facing;
                    if (facing > 0.0 && u_shadowCast > 0.5) {
                        float mapLit = MapShadow(p, nView, ground);
                        lit = min(lit, mix(1.0, mapLit, facing));
                        g_viewCast = mapLit;
                    }
                }
            }
            ao = mix(1.0, ao, u_ao);
            albedo = c * ao;
            // (Overcast in the snow: the sun's shadows fade, the light comes from the whole sky.)
            c *= ao * mix(1.0, mix(0.42, 1.0, lit), u_shadow * (1.0 - 0.65 * u_overcast));
            // Realistic sun lighting (experimental): what the sun reaches a warm white and a little brighter, the shade
            // lit by the blue sky alone - cooler and deeper. Everything the sun's shadow covers here: the ground, the
            // bikes, the riders, the scenery.
            if (u_sunLook > 0.0)
                c *= mix(vec3(1.0), mix(vec3(0.80, 0.87, 1.02), vec3(1.09, 1.03, 0.92), lit), u_sunLook * (1.0 - 0.65 * u_overcast));
            // Ground brightness: dark ground by all of it, sunny ground by a third, what's bright already by less
            // still, sand by a third of that, snow hardly. (Sand is bright as it is: at the slider's most it went
            // past white, all its grain gone, beside dirt that had only come up to a good brightness.)
            if (u_groundBright > 1.0) {
                float l = Luma(c);
                c *= 1.0 + (u_groundBright - 1.0) * ground * mix(1.0, 0.35, smoothstep(0.01, 0.12, l)) *
                               (1.0 - 0.6 * smoothstep(0.15, 0.5, l)) * (1.0 - 0.65 * sand) * (1.0 - 0.8 * snowCover);
            }
            // Snow in shade (the sun's shadow, a crease) is lit by the sky alone: cold, blue-grey.
            if (snowCover > 0.0)
                c *= mix(vec3(1.0), vec3(0.84, 0.92, 1.1),
                         snowCover * max((1.0 - lit) * u_shadow * (1.0 - 0.5 * u_snow), 1.0 - ao));
        }
        if (u_tod > 0.5) {
            c *= u_tint * u_exposure;
            c = mix(c, vec3(Luma(c)), u_desaturate);
            if (u_depthOk > 0.5)
                // (Thin, and far: half of it ~340 m off. At 350 game units - ~107 m - a berm across the track
                // went flat with it, a hard line along its top against the trees, and a tree in front of it -
                // drawn without depth, so taken for the berm - was hazed see-through.)
                c = mix(c, HazeColour(dir), (1.0 - exp(-z / (450.0 * u_metre))) * 0.8 * u_haze);
        }
        // (Wet ground and puddles: their reflection, graded already.)
        if (rainReflW > 0.0)
            c = mix(c, rainRefl, rainReflW);
        if (u_overcast > 0.0) {
            // A cold, grey day: the colours fade a little (and the rain's is darker), and the falling
            // snow or rain hazes the distance.
            c = mix(c, vec3(Luma(c)) * vec3(0.96, 0.99, 1.04), 0.25 * u_overcast);
            c *= 1.0 - 0.15 * u_rain;
            if (u_depthOk > 0.5)
                c = mix(c, u_weatherFog + u_flashColour * (0.3 * u_flash),
                        0.5 * (1.0 - exp(-z / (75.0 * u_metre))) * 0.7 * u_weatherHaze * u_overcast);
                // (As thick up close as 1-exp(-z/150 m) was, but levelling off at what the depthless hills and
                // trees beyond the ground get (0.5): rising on to 0.7 of it, the far ground was a white wall
                // foggier than the hills behind it, its top a hard line, the trees over it veiled.)
        }
        if (u_headlight > 0.0)
            c += Headlight(albedo, p, nView);
        if (u_stadiumCount > 0) {
            // (Where something see-through was drawn after the snapshot with depth of its own - a picture
            // of a person, a flare - but left the colour as it was there (its clear corners), what's seen is
            // what was behind it: lit there, as it faces. Lit as the picture's flat face, a box showed
            // round every cut-out person, darker than the ground round it.)
            vec3 lp = p, ln = nView;
            bool lit = true;
            if (u_seeShotOn > 0.5) {
                float sd = textureLod(u_seeDepth, v_uv, 0.0).r;
                if (sd > d + 1e-7) {
                    vec3 drawn = texture(u_color, v_uv).rgb, shot = textureLod(u_seeShot, v_uv, 0.0).rgb;
                    if (all(lessThan(abs(drawn - shot), vec3(1.5 / 255.0)))) {
                        lit = !IsSky(sd);
                        lp = ViewPos(v_uv, min(sd, 0.99999));
                        ln = NormalAt(u_seeDepth, v_uv, lp);
                    }
                }
            }
            if (lit)
                c += StadiumLight(albedo, lp, ln, lightOnGround);
        }
        if (u_flash > 0.0) {
            // Lightning: the whole sky lights everything for a moment - from above, more toward the
            // strike. (Fading with the haze: the distance is lit as the haze is, above.)
            vec3 nW = u_viewToWorld * nView;
            float lit = 0.5 + 0.4 * dot(nW, u_up) + 0.35 * max(dot(nW, u_flashDir), 0.0);
            float clear = u_depthOk > 0.5 ? exp(-z / (150.0 * u_metre) * u_weatherHaze) : 1.0;
            c += albedo * u_flashColour * (1.5 * u_flash * lit * clear);
        }
        // (The haze over it given the ground's change: see overHaze.)
        if (overHaze) {
            vec3 under = pow(max(textureLod(u_seeShot, v_uv, 0.0).rgb, vec3(0.0)), vec3(2.2));
            c *= clamp((hazeDrawn + 0.004) / (under + 0.004), vec3(0.0), vec3(8.0));
        }
        // (Faint haze or smoke over the ground: the ground's look under it, its share seen through.)
        if (seeShare > 0.0)
            c = mix(c, seenThrough, seeShare);
    }
    // The debug view (Config::shadowView), over the 3D scene.
    if (u_shadowView > 0.5 && u_depthOk > 0.5 && !IsSky(textureLod(u_depth, v_uv, 0.0).r)) {
        int view = int(u_shadowView + 0.5);
        vec3 tint = g_viewCascade == 0 ? vec3(1.0, 0.35, 0.35) : g_viewCascade == 1 ? vec3(0.35, 1.0, 0.35)
                  : g_viewCascade == 2 ? vec3(0.4, 0.55, 1.0) : g_viewCascade == 3 ? vec3(1.0, 1.0, 0.3) : vec3(0.6);
        float shown = view == 2 ? g_viewSide : view == 3 ? g_viewCast : g_viewSide * g_viewCast;
        c = view == 1 ? tint * mix(0.25, 1.0, shown) : vec3(shown);
    }
    o_color = vec4(Finite(c), 1.0);  // (see Finite)
}
)GLSL";

// ---- Rainfall (WEATHER): drops around the camera, drawn into the HDR image after the composite ----
// Like the snowfall (no buffers: each drop is 6 vertices of a quad from gl_VertexID, in a box of
// u_box that wraps round the camera), but each drop is a streak: where it is now and where it was a
// moment ago as the camera saw it (its fall less the camera's own motion: riding into the rain
// tilts the streaks toward you), a thin quad between the two facing the camera. A far drop is kept
// about a pixel wide, fainter instead of thinner, so it doesn't shimmer.
constexpr const char* kRainVertex = R"GLSL(
uniform mat4  u_proj;
uniform mat3  u_viewRot;     // world -> view (rotation)
uniform vec3  u_camBox;      // the camera in the box (world, wrapped to it)
uniform float u_box;         // the box's size, game units
uniform vec3  u_drift;       // world: how far the rain has fallen, the wind's part too (added up, wrapped)
uniform vec3  u_streak;      // world: a drop's way in one exposure, seen from the moving camera
uniform float u_width;       // a drop's half width, game units
uniform float u_pixel;       // game units per pixel at one unit away
uniform float u_metre;
uniform vec3  u_colour;      // a drop's colour, lit as the weather lights the scene
// Your headlight (view space; as the composite's u_head*[0]): the drops in its beam light up.
uniform float u_headOn;      // its strength, 0 = off
uniform vec3  u_headPos, u_headDir, u_headRight, u_headUp;
uniform vec3  u_headBeam;    // radians: the beam's half-width, the middle of it below level, its half-height
uniform float u_headReach;
uniform vec3  u_headColor;
out vec2  v_corner;
out float v_alpha;
out float v_z;
out vec3  v_light;

uint Hash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
float Random(uint drop, uint k) { return float(Hash(drop * 8u + k) & 0xffffffu) / 16777216.0; }

void main()
{
    int drop = gl_VertexID / 6, corner = gl_VertexID - drop * 6;
    vec2 c = vec2((corner == 1 || corner == 2 || corner == 4) ? 1.0 : -1.0,   // across
                  (corner == 2 || corner == 4 || corner == 5) ? 1.0 : -1.0);  // along: -1 the tail, 1 the head
    uint id = uint(drop);
    vec3 at = vec3(Random(id, 0u), Random(id, 1u), Random(id, 2u)) * u_box + u_drift;
    vec3 rel = (fract((at - u_camBox) / u_box + 0.5) - 0.5) * u_box;  // the nearest copy, around the camera
    vec3 head = u_viewRot * rel;
    vec3 tail = u_viewRot * (rel - u_streak * (0.7 + 0.6 * Random(id, 3u)));
    vec3 axis = head - tail, mid = 0.5 * (head + tail);
    vec3 side = cross(axis, mid);
    float sl = length(side);
    side = sl > 1e-6 ? side / sl : vec3(1.0, 0.0, 0.0);
    float z = -mid.z;
    float shown = max(u_width, 0.6 * u_pixel * max(z, 0.0));
    v_alpha = (0.17 + 0.15 * Random(id, 4u)) * sqrt(u_width / shown)
            * smoothstep(0.35 * u_metre, 1.2 * u_metre, z)                    // not right in front of the lens
            * (1.0 - smoothstep(0.38 * u_box, 0.5 * u_box, length(rel)));   // nor where the box wraps
    float al = length(axis);
    vec3 along = al > 1e-6 ? axis / al : vec3(0.0, 1.0, 0.0);
    vec3 v = (c.y > 0.0 ? head : tail) + side * (c.x * shown) + along * (c.y * shown);
    // In your headlight's beam (as the composite's HeadlightOne, the cone seen from the plate, with only
    // a faint edge past it - at night the drops outside the beam stay unseen): lit up, bright near the
    // bike, fading with the distance.
    v_light = u_colour;
    if (u_headOn > 0.0) {
        vec3 q = mid - u_headPos;
        float d = length(q), ahead = dot(q, u_headDir);
        if (ahead > 0.0 && d < 70.0 * u_headReach) {
            float sideA = atan(dot(q, u_headRight), ahead);
            float downA = atan(-dot(q, u_headUp), ahead);
            vec2 e = vec2(sideA / u_headBeam.x, (downA - u_headBeam.y) / u_headBeam.z);
            float cone = smoothstep(1.0, 0.5, length(e)) + 0.06 * smoothstep(1.3, 0.9, length(e));
            float reach = 1.0 / (1.0 + d * d / (144.0 * u_headReach * u_headReach));
            v_light += u_headColor * (cone * reach * smoothstep(0.5 * u_metre, 1.5 * u_metre, d) * u_headOn * 5.0);
        }
    }
    v_corner = c;
    v_z = -v.z;
    gl_Position = u_proj * vec4(v, 1.0);
}
)GLSL";

constexpr const char* kRainFragment = R"GLSL(
uniform sampler2D u_depth;   // the scene's
uniform mat4  u_invProj;
uniform vec2  u_texel;
uniform float u_metre;
in vec2  v_corner;
in float v_alpha;
in float v_z;
in vec3  v_light;            // its colour, lit by the weather (and your headlight)
out vec4 o_color;

void main()
{
    if (v_alpha < 0.002)
        discard;
    // A drop, not a stripe: a round bright head with a thin tail behind it, fading out.
    float t = v_corner.y;  // -1 the tail, 1 just past the head
    float width = mix(0.3, 1.0, smoothstep(-1.0, 0.75, t));
    float x = v_corner.x / width;
    float across = max(1.0 - x * x, 0.0);
    float along = smoothstep(-1.0, -0.1, t) * (1.0 - smoothstep(0.82, 1.0, t));
    float head = exp(-(t - 0.76) * (t - 0.76) * 45.0);
    across *= 0.45 + 1.1 * head;
    float d = texture(u_depth, gl_FragCoord.xy * u_texel).r;
    float seen = 1.0;
    if (d < 0.999999) {
        float n = d * 2.0 - 1.0;
        float sceneZ = -(u_invProj[2][2] * n + u_invProj[3][2]) / (u_invProj[2][3] * n + u_invProj[3][3]);
        seen = clamp((sceneZ - v_z) / (0.1 * u_metre + 0.02 * v_z), 0.0, 1.0);  // softly behind what's nearer
    }
    float a = across * along * v_alpha * seen;
    o_color = vec4(v_light * a, a);  // premultiplied
}
)GLSL";

// ---- The stadium lights' glow (Config::stadiumLights): drawn into the HDR image after the composite ----
// Each of u_count lamps (6 vertices of a quad from gl_VertexID, facing the camera): a small white-hot core
// and a soft halo round it, bright enough to bloom. Seen or not as a whole, by the scene's depth at the
// lamp and round it (five taps): a lamp behind a stand or a hill is hidden, one in front of the roof or
// the sky shows - with a few metres' grace, as a lamp sits in its own fixture.
constexpr const char* kGlowVertex = R"GLSL(
uniform sampler2D u_depth;   // the scene's: as it was before anything see-through was drawn (the see-through
                             // snapshot's, when there is one: a flare's or a cut-out person's own depth hid
                             // the lamps behind it, flickering as the camera moved), else as drawn
uniform mat4  u_proj, u_invProj;
uniform vec4  u_glowPos[64];    // view space: the lamp's middle, and its halo's radius (game units)
uniform vec4  u_glowColor[64];  // its colour x brightness, and its core's radius (game units)
uniform float u_pixel;       // game units per pixel at one unit away
uniform float u_metre;
out vec2  v_q;               // across the quad, -1..1
out vec3  v_colour;
out float v_core;            // the core's radius, over the quad's

float SceneZ(vec2 uv)
{
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return 1e9;  // (off screen: nothing known in front)
    float d = textureLod(u_depth, uv, 0.0).r;
    if (d >= 0.999999)
        return 1e9;  // (the sky)
    float n = d * 2.0 - 1.0;
    return -(u_invProj[2][2] * n + u_invProj[3][2]) / (u_invProj[2][3] * n + u_invProj[3][3]);
}

void main()
{
    int lamp = gl_VertexID / 6, corner = gl_VertexID - lamp * 6;
    vec2 c = vec2((corner == 1 || corner == 2 || corner == 4) ? 1.0 : -1.0,
                  (corner == 2 || corner == 4 || corner == 5) ? 1.0 : -1.0);
    vec3 centre = u_glowPos[lamp].xyz;
    float z = -centre.z;
    v_q = c;
    v_colour = vec3(0.0);
    v_core = 0.1;
    if (z < 0.5 * u_metre) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);  // (behind the camera, or right at it: none)
        return;
    }
    float radius = max(u_glowPos[lamp].w, 4.0 * u_pixel * z);
    float core = max(u_glowColor[lamp].w, 1.2 * u_pixel * z);
    // Seen? The scene at the lamp and a core's width round it, against the lamp's own distance.
    vec4 clip = u_proj * vec4(centre, 1.0);
    vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
    vec2 tapSpan = vec2(abs(u_proj[0][0]), abs(u_proj[1][1])) * (0.5 * core / z);  // (the core's radius, in the picture)
    float grace = max(3.0 * u_metre, 0.04 * z);
    float seen = 0.0;
    vec2 taps[5] = vec2[5](vec2(0.0), vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(0.0, 1.0), vec2(0.0, -1.0));
    for (int k = 0; k < 5; ++k)
        seen += clamp((SceneZ(uv + taps[k] * tapSpan) - (z - grace)) / grace + 1.0, 0.0, 1.0);
    seen /= 5.0;
    v_colour = u_glowColor[lamp].rgb * seen * smoothstep(2.0 * u_metre, 6.0 * u_metre, z);
    v_core = core / radius;
    gl_Position = u_proj * vec4(centre + vec3(c * radius, 0.0), 1.0);
}
)GLSL";

constexpr const char* kGlowFragment = R"GLSL(
in vec2  v_q;
in vec3  v_colour;
in float v_core;
out vec4 o_color;

void main()
{
    float r2 = dot(v_q, v_q);
    if (r2 >= 1.0 || v_colour.r + v_colour.g + v_colour.b <= 0.0)
        discard;
    float halo = (1.0 - r2) * (1.0 - r2) * exp(-r2 * 3.0);
    float core = exp(-r2 / max(v_core * v_core, 1e-5));
    o_color = vec4(v_colour * (0.22 * halo + 3.0 * core), 0.0);  // (added onto the picture; its alpha kept)
}
)GLSL";

// ---- Splashes (WEATHER): where the rain lands, drawn into the HDR image with the rainfall ----
// Each of u_count slots is a drop landing again and again (6 vertices of a quad from gl_VertexID):
// every so often at a new place in a box of u_box around you, across the ground (the box wraps round
// the camera, so a splash stays where it landed as you ride past). What it lands on is found in the
// scene's depth: from a first guess below the camera, the surface on screen straight through it,
// then again at that surface's height, until the two agree - the ground, or the top of whatever
// stands on it (a bike's seat, a banner). Nothing found (off screen, the sky, behind something
// nearer): no splash this time. Then a little crown of water rises round the spot and falls back,
// throwing a few droplets out, in a fifth of a second.
constexpr const char* kSplashVertex = R"GLSL(
uniform sampler2D u_depth;   // the scene's
uniform mat4  u_proj, u_invProj;
uniform mat3  u_viewRot;     // world -> view (rotation)
uniform vec3  u_up, u_east, u_north;  // world: up, and two directions across the ground
uniform vec2  u_camPlane;    // the camera along u_east / u_north, wrapped to the box
uniform float u_box;         // the box's size, game units
uniform float u_time;        // s
uniform float u_guess;       // the first guess at the ground: this far below the camera, game units (less
                             // than it really is: the ray through a point above the ground meets it beyond)
uniform vec2  u_texel;       // 1 / the depth's size
uniform float u_size;        // a splash's half width, game units
uniform float u_pixel;       // game units per pixel at one unit away
uniform float u_metre;
uniform vec3  u_colour;      // lit as the weather lights the scene
uniform float u_headOn;      // your headlight (as the rainfall's)
uniform vec3  u_headPos, u_headDir, u_headRight, u_headUp;
uniform vec3  u_headBeam;
uniform float u_headReach;
uniform vec3  u_headColor;
out vec2  v_q;               // across the splash (-1..1), up it (0 at the ground, 1 at the top)
out float v_life;            // 0..1 through its fifth of a second
out float v_alpha;
out float v_z;
out vec3  v_light;
out vec4  v_seed;

uint Hash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
float Random(uint s, uint k) { return float(Hash(s * 8u + k) & 0xffffffu) / 16777216.0; }

vec3 SurfaceAt(vec2 uv, out bool sky)
{
    float d = textureLod(u_depth, uv, 0.0).r;
    sky = d >= 0.999999;
    vec4 p = u_invProj * vec4(uv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);
    return p.xyz / p.w;
}

void main()
{
    int slot = gl_VertexID / 6, corner = gl_VertexID - slot * 6;
    vec2 c = vec2((corner == 1 || corner == 2 || corner == 4) ? 1.0 : -1.0,
                  (corner == 2 || corner == 4 || corner == 5) ? 1.0 : 0.0);
    uint id = uint(slot);
    float qy = c.y * 1.15 - 0.15;
    v_q = vec2(c.x, qy);
    v_alpha = 0.0;
    v_life = 1.0;
    v_z = 1.0;
    v_light = u_colour;
    v_seed = vec4(0.5);
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);  // (nothing: outside the screen)
    float period = 0.4 + 0.4 * Random(id, 0u);
    float t = u_time / period + Random(id, 1u);
    float landing = floor(t);
    float life = (t - landing) * period / (0.15 + 0.08 * Random(id, 2u));
    if (life >= 1.0)
        return;
    uint k = Hash(id * 4099u + uint(landing) * 7919u);  // this landing's own
    vec2 rel = (fract((vec2(Random(k, 0u), Random(k, 1u)) * u_box - u_camPlane) / u_box + 0.5) - 0.5) * u_box;
    vec3 across = u_east * rel.x + u_north * rel.y;
    mat3 toWorld = transpose(u_viewRot);
    float h = -u_guess;
    vec3 at = vec3(0.0);
    vec2 atUv = vec2(0.0);
    bool found = false;
    for (int i = 0; i < 4; ++i) {
        vec3 v = u_viewRot * (across + u_up * h);
        if (v.z > -0.3 * u_metre)
            return;
        vec4 cl = u_proj * vec4(v, 1.0);
        vec2 uv = cl.xy / cl.w * 0.5 + 0.5;
        if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0)
            return;
        bool sky;
        vec3 s = toWorld * SurfaceAt(uv, sky);  // from the camera, world directions
        if (sky)
            return;
        float sh = dot(s, u_up);
        if (i > 0 && length(s - u_up * sh - across) < 0.06 * u_metre + 0.01 * length(s)) {
            at = s;
            atUv = uv;
            found = true;
            break;
        }
        h = sh;
    }
    if (!found)
        return;
    // Only on what faces up (the ground, a seat, a roof): on a wall, the search matches anywhere up it.
    {
        bool skyX, skyY, skyC;
        vec3 c0 = SurfaceAt(atUv, skyC);
        vec3 nv = cross(SurfaceAt(atUv + vec2(2.0 * u_texel.x, 0.0), skyX) - c0, SurfaceAt(atUv + vec2(0.0, 2.0 * u_texel.y), skyY) - c0);
        if (skyX || skyY || abs(dot(normalize(toWorld * nv), u_up)) < 0.75)
            return;
    }
    vec3 va = u_viewRot * at;
    float z = -va.z;
    vec3 upV = u_viewRot * u_up;
    vec3 right = cross(upV, normalize(-va));
    float rl = length(right);
    right = rl > 1e-4 ? right / rl : vec3(1.0, 0.0, 0.0);
    float w = u_size * (0.75 + 0.5 * Random(k, 2u));
    float shown = max(w, 1.0 * u_pixel * z);
    v_alpha = (w / shown) * 0.85
            * smoothstep(0.6 * u_metre, 1.5 * u_metre, z)
            * (1.0 - smoothstep(0.35 * u_box, 0.5 * u_box, length(rel)));
    v_life = life;
    v_z = z;
    v_seed = vec4(Random(k, 3u), Random(k, 4u), Random(k, 5u), Random(k, 6u));
    vec3 v = va + right * (c.x * shown) + upV * (qy * shown * 1.1);
    v_light = u_colour * 1.3;
    if (u_headOn > 0.0) {
        vec3 q = va - u_headPos;
        float d = length(q), ahead = dot(q, u_headDir);
        if (ahead > 0.0 && d < 70.0 * u_headReach) {
            vec2 e = vec2(atan(dot(q, u_headRight), ahead) / u_headBeam.x,
                          (atan(-dot(q, u_headUp), ahead) - u_headBeam.y) / u_headBeam.z);
            float cone = smoothstep(1.0, 0.5, length(e)) + 0.05 * smoothstep(1.3, 0.9, length(e));
            float reach = 1.0 / (1.0 + d * d / (144.0 * u_headReach * u_headReach));
            v_light += u_headColor * (cone * reach * u_headOn * 3.0);
        }
    }
    v_z = -v.z;
    gl_Position = u_proj * vec4(v, 1.0);
}
)GLSL";

constexpr const char* kSplashFragment = R"GLSL(
uniform sampler2D u_depth;   // the scene's
uniform mat4  u_invProj;
uniform vec2  u_texel;
uniform float u_metre;
in vec2  v_q;
in float v_life;
in float v_alpha;
in float v_z;
in vec3  v_light;
in vec4  v_seed;
out vec4 o_color;

void main()
{
    if (v_alpha < 0.003)
        discard;
    float t = v_life;
    // The hit: a flat flash on the surface, spreading and gone in the first third.
    float flash = exp(-v_q.x * v_q.x / (0.03 + 0.3 * t) - v_q.y * v_q.y / 0.003) * (1.0 - smoothstep(0.0, 0.35, t));
    // The crown: a thin sheet of water round the spot, flaring outward as it rises, then falling back.
    float top = (0.1 + 0.55 * sqrt(t)) * (1.0 - t);
    float flare = 0.1 + 0.4 * t + 0.8 * max(v_q.y, 0.0);
    float wall = exp(-pow((abs(v_q.x) - flare) / 0.06, 2.0)) * smoothstep(top + 0.04, top - 0.03, v_q.y) *
                 smoothstep(-0.08, 0.0, v_q.y);
    // The droplets it throws: six, up and out in arcs, falling back.
    float drops = 0.0;
    for (int k = 0; k < 6; ++k) {
        float r1 = fract(v_seed[k & 3] * 7.31 + float(k) * 0.618), r2 = fract(v_seed[(k + 1) & 3] * 3.17 + float(k) * 0.382);
        float side = (k & 1) == 0 ? -1.0 : 1.0;
        float angle = 0.35 + 1.0 * r1;                 // above the ground: 20 to 77 degrees
        float speed = 1.3 + 1.2 * r2;
        vec2 at = vec2(side * cos(angle), sin(angle)) * (speed * t) - vec2(0.0, 2.6 * t * t);
        vec2 dq = v_q - vec2(at.x, max(at.y, 0.0) + 0.02);
        drops += exp(-dot(dq, dq) / 0.0022) * step(-0.02, at.y);
    }
    float a = clamp(flash * 0.5 + wall * 0.4 + drops * 0.8, 0.0, 1.0) * pow(1.0 - t, 1.2) * v_alpha;
    float d = texture(u_depth, gl_FragCoord.xy * u_texel).r;
    if (d < 0.999999) {  // softly behind what's nearer (the splash's foot sits on the ground itself)
        float n = d * 2.0 - 1.0;
        float sceneZ = -(u_invProj[2][2] * n + u_invProj[3][2]) / (u_invProj[2][3] * n + u_invProj[3][3]);
        a *= clamp((sceneZ - v_z + 0.12 * u_metre) / (0.06 * u_metre + 0.01 * v_z), 0.0, 1.0);
    }
    o_color = vec4(v_light * a, a);  // premultiplied
}
)GLSL";

// ---- Roost: the dirt your rear tire throws (postfx.cpp: Roost*) ---------------------------------
// The dirt's colour, learnt from the picture: the ground right behind your rear wheel where the roost
// comes from, your front wheel's, and a few places on the ground ahead of you (in first person the
// wheels are out of view), each only where the picture shows bare ground there (the terrain's own
// depth: not your bike, not a rider). Blended into what it held (a 1 x 1 target), so it follows the
// track, the sun and the shade, the time of day and the weather (the snow's white) without flicker.
constexpr const char* kRoostProbeVertex = R"GLSL(
void main()
{
    gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);
}
)GLSL";

constexpr const char* kRoostProbeFragment = R"GLSL(
uniform sampler2D u_scene;          // the composite's picture (linear)
uniform sampler2D u_depth, u_terrainDepth;
uniform float u_haveTerrain;
uniform mat4  u_invProj;
uniform vec2  u_texel;
uniform vec2  u_probe[6];           // screen places to look (outside the screen: none)
uniform float u_rate;               // how much of this frame's colour goes in
out vec4 o_color;

float LinZ(float d)
{
    float n = min(d, 0.9999999) * 2.0 - 1.0;
    return -(u_invProj[2][2] * n + u_invProj[3][2]) / (u_invProj[2][3] * n + u_invProj[3][3]);
}

void main()
{
    vec3 sum = vec3(0.0);
    float count = 0.0;
    for (int i = 0; i < 6; ++i) {
        vec2 uv = u_probe[i];
        if (uv.x < 0.02 || uv.y < 0.02 || uv.x > 0.98 || uv.y > 0.98)
            continue;
        float d = textureLod(u_depth, uv, 0.0).r;
        if (d >= 0.999999)
            continue;
        float z = LinZ(d);
        if (u_haveTerrain > 0.5 && abs(LinZ(textureLod(u_terrainDepth, uv, 0.0).r) - z) > 0.004 * z + 0.02)
            continue;  // not bare ground there
        for (int k = 0; k < 5; ++k) {
            vec2 o = (k == 1 ? vec2(6.0, 0.0) : k == 2 ? vec2(-6.0, 0.0) : k == 3 ? vec2(0.0, 6.0) : k == 4 ? vec2(0.0, -6.0) : vec2(0.0)) * u_texel;
            sum += textureLod(u_scene, uv + o, 0.0).rgb;
            count += 1.0;
        }
    }
    if (count < 0.5)
        discard;
    o_color = vec4(sum / count, u_rate);
}
)GLSL";

// The roost itself: each bit of it a quad facing the camera (6 vertices, its own values in each).
// Dust: a soft, billowing puff, turned at its own angle, that grows as it drifts. A clod: a small
// dark lump, drawn streaked along the way it moves across the picture in an exposure (so a fast one
// reads as flying, not as a dotted line), at least about a pixel across, fainter rather than smaller.
constexpr const char* kRoostVertex = R"GLSL(
in vec4 a_pos;              // from the camera (world directions), and its radius: game units
in vec4 a_data;             // how opaque, which (0 dust, 1 a clod), its own random number, its age (0..1)
in vec3 a_move;             // how far it moves across the picture in an exposure (world)
uniform mat3  u_viewRot;    // world -> view (rotation)
uniform mat4  u_proj;
uniform float u_pixel;      // game units per pixel at one unit away
uniform float u_metre;
out vec2  v_uv;
out float v_alpha;
out float v_kind;
out float v_seed;
out float v_z;
out float v_size;
out float v_age;

void main()
{
    int corner = gl_VertexID - (gl_VertexID / 6) * 6;
    vec2 c = vec2((corner == 1 || corner == 2 || corner == 4) ? 1.0 : -1.0,
                  (corner == 2 || corner == 4 || corner == 5) ? 1.0 : -1.0);
    vec3 v = u_viewRot * a_pos.xyz;
    float z = max(-v.z, 1e-3);
    float r = a_pos.w;
    float shown = max(r, 0.7 * u_pixel * z);
    float a = a_data.x * (r / shown) * (r / shown);
    if (a_data.y > 0.5 && a_data.y < 2.5) {  // (a clod or a water drop: streaked)
        vec2 m = (u_viewRot * a_move).xy;
        float ml = length(m);
        vec2 along = ml > 1e-5 ? m / ml : vec2(0.0, 1.0);
        vec2 side = vec2(-along.y, along.x);
        float halfLength = shown + 0.5 * ml;
        v.xy += side * (c.x * shown) + along * (c.y * halfLength);
        a *= shown / halfLength;  // streaked: spread thinner
    } else if (a_data.y > 3.5) {  // (autumn: a leaf, flipping over as it flutters down; a stick, thin, tumbling)
        float turn = a_data.z * 6.2831853 + a_data.w * (a_data.z - 0.5) * 40.0;
        vec2 q = c * shown;
        if (a_data.y > 4.5)
            q.x *= 0.14;
        else
            q.x *= 0.3 + 0.7 * abs(cos(a_data.w * (12.0 + 20.0 * a_data.z)));
        v.xy += mat2(cos(turn), sin(turn), -sin(turn), cos(turn)) * q;
    } else {
        float turn = a_data.z * 6.2831853;
        v.xy += mat2(cos(turn), sin(turn), -sin(turn), cos(turn)) * (c * shown);
    }
    a *= smoothstep(0.3 * u_metre, 1.0 * u_metre, z);  // not right in front of the lens
    v_uv = c;
    v_alpha = a;
    v_kind = a_data.y;
    v_seed = a_data.z;
    v_z = -v.z;
    v_size = shown;
    v_age = a_data.w;
    gl_Position = u_proj * vec4(v, 1.0);
}
)GLSL";

constexpr const char* kRoostFragment = R"GLSL(
uniform sampler2D u_depth;  // the scene's
uniform sampler2D u_dirt;   // the dirt's colour (1 x 1, kRoostProbeFragment)
uniform mat4  u_invProj;
uniform vec2  u_texel;
uniform float u_metre;
uniform vec3  u_clodShade;  // a clod's colour against the dirt's (darker; mud in the rain, snow in the snow)
uniform float u_dustBright; // the dust's against the dirt's
uniform vec3  u_water;      // the rain's light (the water spray: muddy water lit by the grey sky)
uniform vec3  u_leafLight;  // autumn: the light on the leaves and sticks
in vec2  v_uv;
in float v_alpha;
in float v_kind;
in float v_seed;
in float v_z;
in float v_size;
in float v_age;
out vec4 o_color;

float Hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float Noise(vec2 p)
{
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(Hash(i), Hash(i + vec2(1.0, 0.0)), f.x), mix(Hash(i + vec2(0.0, 1.0)), Hash(i + vec2(1.0, 1.0)), f.x), f.y);
}

// An autumn leaf's colour (linear albedo) by a number 0..1: deep red, red-orange, orange, golden yellow,
// brown, now and then a yellow-green one not turned yet.
vec3 LeafColour(float h)
{
    const vec3 c0 = vec3(0.42, 0.05, 0.03), c1 = vec3(0.62, 0.14, 0.03), c2 = vec3(0.74, 0.30, 0.04);
    const vec3 c3 = vec3(0.72, 0.50, 0.06), c4 = vec3(0.30, 0.15, 0.06), c5 = vec3(0.42, 0.40, 0.08);
    float x = clamp(h, 0.0, 1.0) * 5.0;
    return x < 1.0 ? mix(c0, c1, x) : x < 2.0 ? mix(c1, c2, x - 1.0) : x < 3.0 ? mix(c2, c3, x - 2.0)
         : x < 4.0 ? mix(c3, c4, x - 3.0) : mix(c4, c5, x - 4.0);
}
// A maple leaf's outline in its own square (-1..1, the stem at -y, the tip at +y): > 0 inside. Five
// pointed lobes - the long one at the tip, two at the sides, two small ones by the stem - with deep notches
// between them, a toothed edge, and its stem. jag: how toothed (0..1).
float LeafShape(vec2 q, float jag)
{
    vec2 p = q - vec2(0.0, -0.1);
    float a = atan(p.x, p.y);  // (0 at the tip, +-pi at the stem)
    float r = 0.36;
    r += 0.52 * pow(max(0.0, 1.0 - abs(a) / 0.7), 1.1);
    r += 0.47 * pow(max(0.0, 1.0 - abs(abs(a) - 1.2) / 0.62), 1.1);
    r += 0.26 * pow(max(0.0, 1.0 - abs(abs(a) - 2.2) / 0.55), 1.1);
    r += (0.02 + 0.03 * jag) * abs(sin(a * 22.0));
    float leaf = r - length(p);
    float stem = min(0.035 - abs(q.x), min(q.y + 1.0, -0.1 - q.y));
    return max(leaf, stem);
}

void main()
{
    float d2 = dot(v_uv, v_uv);
    if (v_kind > 3.5) {  // (autumn: leaves and sticks - their own shapes, not the round sprite)
        if (v_alpha < 0.002)
            discard;
        float a2;
        vec3 col2;
        if (v_kind < 4.5) {
            float inside = LeafShape(v_uv, step(0.6, fract(v_seed * 7.31)));
            a2 = clamp(inside / max(fwidth(inside), 1e-3) + 0.5, 0.0, 1.0);
            float vein = 1.0 - 0.25 * (1.0 - smoothstep(0.0, 0.06, abs(v_uv.x)));
            col2 = LeafColour(fract(v_seed * 5.3)) * u_leafLight * (1.2 * vein);
        } else {
            float end = 1.0 - smoothstep(0.85, 1.0, abs(v_uv.y));
            a2 = (1.0 - smoothstep(0.6, 1.0, abs(v_uv.x))) * end;
            float grain = 0.75 + 0.5 * Noise(vec2(v_uv.y * 6.0, v_seed * 40.0));
            col2 = vec3(0.17, 0.11, 0.07) * u_leafLight * grain * (1.1 - 0.4 * abs(v_uv.x));
        }
        a2 *= v_alpha;
        float dd = texture(u_depth, gl_FragCoord.xy * u_texel).r;
        if (dd < 0.999999) {
            float nn = dd * 2.0 - 1.0;
            float sceneZ = -(u_invProj[2][2] * nn + u_invProj[3][2]) / (u_invProj[2][3] * nn + u_invProj[3][3]);
            a2 *= clamp((sceneZ - v_z) / (0.04 * u_metre), 0.0, 1.0);
        }
        o_color = vec4(col2 * a2, a2);
        return;
    }
    if (d2 > 1.0 || v_alpha < 0.002)
        discard;
    vec3 dirt = textureLod(u_dirt, vec2(0.5), 0.0).rgb;
    float a;
    vec3 col;
    // Muddy water: the track's dirt, thinned and lit by the sky through it.
    vec3 muddy = mix(dirt * 2.2, u_water * 0.8, 0.3);
    if (v_kind > 2.5) {
        // A puff of spray: fine water, soft and smooth (less billow than dust), paler than the mud.
        vec2 q = v_uv * 1.3 + v_seed * 29.0;
        float wisp = Noise(q) * 0.7 + Noise(q * 2.7 + 3.0) * 0.3;
        a = smoothstep(1.0, 0.05, sqrt(d2)) * (0.45 + 0.7 * wisp);
        col = muddy * mix(0.9, 1.15, wisp);
    } else if (v_kind > 1.5) {
        // A water drop: a soft round bead of muddy water, the sky glinting in it.
        float r = sqrt(d2);
        a = smoothstep(1.0, 0.45, r);
        col = muddy * 1.1 + u_water * 0.5 * smoothstep(0.6, 0.0, length(v_uv - vec2(-0.25, 0.3)));
    } else if (v_kind < 0.5) {
        // Dust: soft-edged, billowing (thicker and lighter in places, thin and wispy at its edges).
        vec2 q = v_uv * 1.7 + v_seed * 37.0;
        float billow = Noise(q) * 0.6 + Noise(q * 2.4 + 5.0) * 0.4;
        a = smoothstep(1.0, 0.1, sqrt(d2)) * (0.3 + 0.9 * billow);
        // (Lighter and paler than the ground it came off: fine dust in the air scatters the light.)
        col = mix(dirt, vec3(dot(dirt, vec3(0.2126, 0.7152, 0.0722))), 0.2) * u_dustBright * mix(0.85, 1.15, billow);
    } else {
        // A clod: a chunk of dirt (the user's picture: solid, ragged, lit, from crumbs to fist-sized
        // lumps - not a faint oval). Its outline: a lumpy, uneven edge all its own (noise round the
        // circle, so no seam), turning as it tumbles; a hard edge, a pixel soft. Lit as a lumpy ball
        // from above (fixed on screen as it turns), with a crumbly grain and its own tone.
        float turn = v_seed * 6.2831853 + v_age * (v_seed - 0.5) * 60.0;
        vec2 p = mat2(cos(turn), sin(turn), -sin(turn), cos(turn)) * v_uv;
        float r = length(p);
        vec2 dir = r > 1e-4 ? p / r : vec2(1.0, 0.0);
        float rim = 0.55 + 0.3 * Noise(dir * 1.9 + v_seed * 91.0) + 0.14 * Noise(dir * 4.7 + v_seed * 13.0);
        float soft = max(fwidth(r), 0.04);
        a = 1.0 - smoothstep(rim - soft, rim + soft, r);
        vec2 q = v_uv / rim;
        vec3 n = vec3(q, sqrt(max(1.0 - dot(q, q), 0.0)) + 0.25);
        n.xy += 0.6 * (vec2(Noise(p * 4.5 + v_seed * 7.0), Noise(p * 4.5 + v_seed * 11.0)) - 0.5);
        float lit = 0.42 + 0.95 * max(dot(normalize(n), normalize(vec3(-0.35, 0.8, 0.5))), 0.0);
        float grain = 0.68 + 0.64 * Noise(p * 9.0 + v_seed * 71.0);
        float tone = 0.78 + 0.44 * fract(v_seed * 7.13);
        col = dirt * u_clodShade * lit * grain * tone;
    }
    a = clamp(a, 0.0, 1.0) * v_alpha;
    // Softly into what's nearer: dust settling on the ground fades into it rather than cutting off.
    float d = texture(u_depth, gl_FragCoord.xy * u_texel).r;
    if (d < 0.999999) {
        float n = d * 2.0 - 1.0;
        float sceneZ = -(u_invProj[2][2] * n + u_invProj[3][2]) / (u_invProj[2][3] * n + u_invProj[3][3]);
        a *= clamp((sceneZ - v_z) / max((v_kind < 0.5 || v_kind > 2.5) ? 0.6 * v_size : 0.04 * u_metre, 0.02 * u_metre), 0.0, 1.0);
    }
    o_color = vec4(col * a, a);  // premultiplied
}
)GLSL";

// ---- Snowfall (WEATHER): flakes around the camera, drawn into the HDR image after the composite ----
// No buffers: each flake is 6 vertices of a quad, made from gl_VertexID. Every flake has its own
// place in a box of u_box around the world (its corner a multiple of u_box), drifting with the wind
// and falling at its own pace; the box wraps round the camera, so the same flakes are always around
// you and fly past as you ride (true parallax, no streaks painted on the screen). They fade out near
// the box's edge (no flake pops in where it wraps) and right in front of the lens, and are hidden
// behind whatever is nearer (the scene's depth). A far flake is kept at least about a pixel and a
// half across, fainter instead of smaller, so it doesn't shimmer.
constexpr const char* kSnowVertex = R"GLSL(
uniform mat4  u_proj;
uniform mat3  u_viewRot;     // world -> view (rotation)
uniform vec3  u_camBox;      // the camera in the box (world, wrapped to it)
uniform float u_box;         // the box's size, game units
uniform float u_time;        // s
uniform vec3  u_fall;        // world: how far the snow falls in a second (each flake at its own pace)
uniform vec3  u_drift;       // world: how far the wind has carried it (added up frame by frame, wrapped)
uniform vec3  u_sway1, u_sway2;  // world: two directions across the fall, for each flake's wobble
uniform float u_size;        // a flake's radius, game units
uniform float u_pixel;       // game units per pixel at one unit away
uniform float u_metre;
out vec2  v_corner;
out float v_alpha;
out float v_z;

uint Hash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
float Random(uint flake, uint k) { return float(Hash(flake * 8u + k) & 0xffffffu) / 16777216.0; }

void main()
{
    int flake = gl_VertexID / 6, corner = gl_VertexID - flake * 6;
    vec2 c = vec2((corner == 1 || corner == 2 || corner == 4) ? 1.0 : -1.0,
                  (corner == 2 || corner == 4 || corner == 5) ? 1.0 : -1.0);
    uint id = uint(flake);
    vec3 base = vec3(Random(id, 0u), Random(id, 1u), Random(id, 2u)) * u_box;
    float pace = 0.7 + 0.6 * Random(id, 3u);
    float phase = Random(id, 4u) * 6.2831853;
    float wobble = 0.12 * u_metre;
    vec3 sway = (u_sway1 * sin(u_time * (0.9 + 0.8 * Random(id, 5u)) + phase) +
                 u_sway2 * cos(u_time * (0.7 + 0.6 * Random(id, 6u)) + phase * 1.7)) * wobble;
    vec3 at = base + u_fall * (pace * u_time) + u_drift + sway;
    vec3 rel = (fract((at - u_camBox) / u_box + 0.5) - 0.5) * u_box;  // the nearest copy, around the camera
    vec3 v = u_viewRot * rel;
    float z = -v.z;
    float r = u_size * (0.6 + 0.8 * Random(id, 7u));
    float least = 0.75 * u_pixel * max(z, 0.0);  // at least ~1.5 pixels across
    float shown = max(r, least);
    v_alpha = (r / shown) * (r / shown)
            * smoothstep(0.3 * u_metre, 0.9 * u_metre, z)              // not right in front of the lens
            * (1.0 - smoothstep(0.38 * u_box, 0.5 * u_box, length(rel)));  // nor where the box wraps
    v.xy += c * shown;
    v_corner = c;
    v_z = z;
    gl_Position = u_proj * vec4(v, 1.0);
}
)GLSL";

constexpr const char* kSnowFragment = R"GLSL(
uniform sampler2D u_depth;   // the scene's
uniform mat4  u_invProj;
uniform vec2  u_texel;
uniform float u_metre;
uniform vec3  u_colour;      // a flake's colour, lit as the time of day lights the scene
in vec2  v_corner;
in float v_alpha;
in float v_z;
out vec4 o_color;

void main()
{
    float r2 = dot(v_corner, v_corner);
    if (r2 > 1.0 || v_alpha < 0.003)
        discard;
    float d = texture(u_depth, gl_FragCoord.xy * u_texel).r;
    float seen = 1.0;
    if (d < 0.999999) {
        float n = d * 2.0 - 1.0;
        float sceneZ = -(u_invProj[2][2] * n + u_invProj[3][2]) / (u_invProj[2][3] * n + u_invProj[3][3]);
        seen = clamp((sceneZ - v_z) / (0.1 * u_metre + 0.02 * v_z), 0.0, 1.0);  // softly behind what's nearer
    }
    float a = (1.0 - r2);
    a = a * a * v_alpha * seen;
    o_color = vec4(u_colour * a, a);  // premultiplied
}
)GLSL";

// ---- Leaf fall (WEATHER autumn): leaves around the camera, as the snowfall's flakes are made ----------------
// Each leaf a quad turning in the world (its own spin, a flutter from side to side), falling slowly with
// the wind, its own colour; lit on either face (a leaf lets the light through), fainter rather than
// smaller far off, softly behind what's nearer.
constexpr const char* kLeafVertex = R"GLSL(
uniform mat4  u_proj;
uniform mat3  u_viewRot;
uniform vec3  u_camBox;
uniform float u_box;
uniform float u_time;
uniform vec3  u_fall;        // world: a leaf's fall in a second
uniform vec3  u_drift;       // world: how far the wind has carried them
uniform vec3  u_sway1, u_sway2;
uniform vec3  u_light;       // world, toward the sun
uniform float u_size;        // a leaf's half length
uniform float u_pixel;
uniform float u_metre;
out vec2  v_corner;
out float v_alpha;
out float v_z;
out float v_seed;
out float v_lit;

uint Hash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
float Random(uint leaf, uint k) { return float(Hash(leaf * 12u + k) & 0xffffffu) / 16777216.0; }

void main()
{
    int leaf = gl_VertexID / 6, corner = gl_VertexID - leaf * 6;
    vec2 c = vec2((corner == 1 || corner == 2 || corner == 4) ? 1.0 : -1.0,
                  (corner == 2 || corner == 4 || corner == 5) ? 1.0 : -1.0);
    uint id = uint(leaf);
    vec3 base = vec3(Random(id, 0u), Random(id, 1u), Random(id, 2u)) * u_box;
    float pace = 0.7 + 0.6 * Random(id, 3u), phase = Random(id, 4u) * 6.2831853;
    float flutter = (0.9 + 0.8 * Random(id, 5u));
    vec3 sway = (u_sway1 * sin(u_time * flutter + phase) + u_sway2 * cos(u_time * flutter * 0.7 + phase * 1.3)) * (0.45 * u_metre);
    vec3 at = base + u_fall * (pace * u_time) + u_drift + sway;
    vec3 rel = (fract((at - u_camBox) / u_box + 0.5) - 0.5) * u_box;
    // Its spin: the leaf's plane turning about an axis of its own.
    float spin = u_time * (1.5 + 2.5 * Random(id, 6u)) + phase;
    vec3 axis = normalize(vec3(Random(id, 7u), Random(id, 8u), Random(id, 9u)) - 0.5);
    vec3 e1 = normalize(cross(axis, abs(axis.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0)));
    vec3 e2 = cross(axis, e1);
    vec3 a1 = e1 * cos(spin) + e2 * sin(spin), a2 = cross(axis, a1);
    vec3 normal = axis;
    float r = u_size * (0.7 + 0.6 * Random(id, 10u));
    vec3 v = u_viewRot * rel;
    float z = -v.z;
    float least = 0.75 * u_pixel * max(z, 0.0);
    float grow = max(1.0, least / r);
    vec3 offset = u_viewRot * ((a1 * c.x + a2 * c.y) * r * grow);
    v_alpha = (1.0 / (grow * grow)) * smoothstep(0.8 * u_metre, 1.8 * u_metre, z)  // (a leaf right at the lens: a pale blur)
            * (1.0 - smoothstep(0.38 * u_box, 0.5 * u_box, length(rel)));
    v_corner = c;
    v_z = z;
    v_seed = Random(id, 11u);
    v_lit = 0.45 + 0.55 * abs(dot(normal, u_light));
    gl_Position = u_proj * vec4(v + offset, 1.0);
}
)GLSL";

constexpr const char* kLeafFragment = R"GLSL(
uniform sampler2D u_depth;
uniform mat4  u_invProj;
uniform vec2  u_texel;
uniform float u_metre;
uniform vec3  u_colour;      // the light on them, as the time of day lights the scene
in vec2  v_corner;
in float v_alpha;
in float v_z;
in float v_seed;
in float v_lit;
out vec4 o_color;
)GLSL" R"GLSL(
// An autumn leaf's colour (linear albedo) by a number 0..1: deep red, red-orange, orange, golden yellow,
// brown, now and then a yellow-green one not turned yet.
vec3 LeafColour(float h)
{
    const vec3 c0 = vec3(0.42, 0.05, 0.03), c1 = vec3(0.62, 0.14, 0.03), c2 = vec3(0.74, 0.30, 0.04);
    const vec3 c3 = vec3(0.72, 0.50, 0.06), c4 = vec3(0.30, 0.15, 0.06), c5 = vec3(0.42, 0.40, 0.08);
    float x = clamp(h, 0.0, 1.0) * 5.0;
    return x < 1.0 ? mix(c0, c1, x) : x < 2.0 ? mix(c1, c2, x - 1.0) : x < 3.0 ? mix(c2, c3, x - 2.0)
         : x < 4.0 ? mix(c3, c4, x - 3.0) : mix(c4, c5, x - 4.0);
}
// A maple leaf's outline in its own square (-1..1, the stem at -y, the tip at +y): > 0 inside. Five
// pointed lobes - the long one at the tip, two at the sides, two small ones by the stem - with deep notches
// between them, a toothed edge, and its stem. jag: how toothed (0..1).
float LeafShape(vec2 q, float jag)
{
    vec2 p = q - vec2(0.0, -0.1);
    float a = atan(p.x, p.y);  // (0 at the tip, +-pi at the stem)
    float r = 0.36;
    r += 0.52 * pow(max(0.0, 1.0 - abs(a) / 0.7), 1.1);
    r += 0.47 * pow(max(0.0, 1.0 - abs(abs(a) - 1.2) / 0.62), 1.1);
    r += 0.26 * pow(max(0.0, 1.0 - abs(abs(a) - 2.2) / 0.55), 1.1);
    r += (0.02 + 0.03 * jag) * abs(sin(a * 22.0));
    float leaf = r - length(p);
    float stem = min(0.035 - abs(q.x), min(q.y + 1.0, -0.1 - q.y));
    return max(leaf, stem);
}

void main()
{
    float inside = LeafShape(v_corner, step(0.6, fract(v_seed * 7.31)));
    float a = clamp(inside / max(fwidth(inside), 1e-3) + 0.5, 0.0, 1.0) * v_alpha;
    if (a < 0.003)
        discard;
    float d = texture(u_depth, gl_FragCoord.xy * u_texel).r;
    if (d < 0.999999) {
        float n = d * 2.0 - 1.0;
        float sceneZ = -(u_invProj[2][2] * n + u_invProj[3][2]) / (u_invProj[2][3] * n + u_invProj[3][3]);
        a *= clamp((sceneZ - v_z) / (0.1 * u_metre + 0.02 * v_z), 0.0, 1.0);
    }
    float vein = 1.0 - 0.25 * (1.0 - smoothstep(0.0, 0.06, abs(v_corner.x)));  // (its midrib)
    vec3 col = LeafColour(v_seed) * u_colour * (v_lit * vein * 1.4);
    o_color = vec4(col * a, a);  // premultiplied
}
)GLSL";

// ---- Bloom: 13-tap downsample (the first one also keeps only what's bright) ----------------
constexpr const char* kBloomDown = R"GLSL(
uniform sampler2D u_src;
uniform vec2  u_srcTexel;
uniform float u_prefilter;
uniform float u_threshold;

vec3 S(vec2 o) { return Finite(textureLod(u_src, v_uv + o * u_srcTexel, 0.0).rgb); }

void main()
{
    vec3 col = S(vec2(0.0)) * 0.125
             + (S(vec2(-2.0, 2.0)) + S(vec2(2.0, 2.0)) + S(vec2(-2.0, -2.0)) + S(vec2(2.0, -2.0))) * 0.03125
             + (S(vec2(0.0, 2.0)) + S(vec2(-2.0, 0.0)) + S(vec2(2.0, 0.0)) + S(vec2(0.0, -2.0))) * 0.0625
             + (S(vec2(-1.0, 1.0)) + S(vec2(1.0, 1.0)) + S(vec2(-1.0, -1.0)) + S(vec2(1.0, -1.0))) * 0.125;
    if (u_prefilter > 0.5) {
        float bright = max(col.r, max(col.g, col.b));
        float knee = u_threshold * 0.5 + 1e-4;
        float soft = clamp(bright - u_threshold + knee, 0.0, 2.0 * knee);
        soft = soft * soft / (4.0 * knee + 1e-4);
        col *= max(soft, bright - u_threshold) / max(bright, 1e-4);
    }
    o_color = vec4(col, 1.0);
}
)GLSL";

// ---- Bloom: 9-tap tent upsample, added onto the next larger level ---------------------------
constexpr const char* kBloomUp = R"GLSL(
uniform sampler2D u_src;
uniform vec2 u_srcTexel;

vec3 S(vec2 o) { return Finite(textureLod(u_src, v_uv + o * u_srcTexel, 0.0).rgb); }

void main()
{
    vec3 col = (S(vec2(-1.0, 1.0)) + S(vec2(1.0, 1.0)) + S(vec2(-1.0, -1.0)) + S(vec2(1.0, -1.0)))
             + (S(vec2(0.0, 1.0)) + S(vec2(-1.0, 0.0)) + S(vec2(1.0, 0.0)) + S(vec2(0.0, -1.0))) * 2.0
             + S(vec2(0.0)) * 4.0;
    o_color = vec4(col / 16.0, 1.0);
}
)GLSL";

// ---- Sun rays: radial blur of the bright sky around the sun (half resolution) --------------
constexpr const char* kRays = R"GLSL(
uniform sampler2D u_src;
uniform sampler2D u_depth;
uniform vec2  u_sunUV;
uniform float u_aspect;

void main()
{
    const int kSamples = 40;
    vec2 delta = (v_uv - u_sunUV) / float(kSamples) * 0.85;
    vec2 uv = v_uv - delta * Noise(gl_FragCoord.xy);
    float decay = 1.0;
    vec3 sum = vec3(0.0);
    for (int i = 0; i < kSamples; ++i) {
        uv -= delta;
        if (!OnScreen(uv))
            break;
        vec2 o = (uv - u_sunUV) * vec2(u_aspect, 1.0);
        float near = exp(-dot(o, o) * 9.0);
        if (IsSky(textureLod(u_depth, uv, 0.0).r))
            sum += Finite(textureLod(u_src, uv, 0.0).rgb) * (near * decay);
        decay *= 0.965;
    }
    o_color = vec4(sum * (2.5 / float(kSamples)), 1.0);
}
)GLSL";

// ---- Tire marks: a groove from a to b (texels), or 0 to clear (strength 0, blending off) -------
constexpr const char* kStamp = R"GLSL(
uniform vec2  u_a, u_b;
uniform float u_half;
uniform float u_strength;
uniform float u_arcA;             // how far this segment's first contact lies along the wheel's
                                  // current run of ruts, in the map's texels of trail, counted from
                                  // the run's own first contact (so 0: this is where it began)
uniform float u_fadeOut;          // how far along that run its end turn has run out, the same for
                                  // every segment of a run: past it nothing is pressed. Huge while
                                  // the run is still going: the tire may still come down again
uniform float u_fadeLen;          // how far either turn spreads over, in the same texels of trail
uniform vec3  u_eyeA, u_eyeB;   // the two contacts (view space): pressed only where the tire is down
uniform sampler2D u_ground;     // the terrain's depth, before anything stood on it
uniform float u_check;          // 1: check against it on screen
uniform float u_fallback;       // this wheel's own answer, from its height in the world: 0 in the
                                // air, presses nothing anywhere; 1: where the screen can see this
                                // groove, the terrain's depth decides; 2 (another bike's wheel, whose
                                // air nothing else knows): pressed only where the screen says down
uniform float u_groundTol;      // how far above the ground still counts as down
uniform vec3  u_upView;
uniform float u_fill;           // 1: the first of a groove's two passes (min blend): the ruts already
                                // there are filled in to what this tire leaves of them (see main)

// A tire pressing a fresh rut pushes the dirt aside: ruts already beside it, within kLipReach of its
// half-width, are filled in to kLipFill of their depth (the one under it, to its own new shape). Each
// rut was once a near-flat channel kept by the deepest press anywhere, and a lobby riding much the
// same line merged a dozen of them into one flat trench a couple of metres wide: one huge tire mark.
const float kLipReach = 2.2;
const float kLipFill  = 0.35;

// Both answers must agree. The terrain's depth is the exact one but exists only where the game drew
// the terrain under this wheel, and as the wheel rises the camera rises with it, so in first person
// that pixel holds far-ahead ground at about the tire's height and calls a tire that is in the air
// "down": the world's own answer has to hold as well rather than speak only off screen.
float OnGround(float t)
{
    if (u_fallback < 0.5)
        return 0.0;
    vec3 c = mix(u_eyeA, u_eyeB, t);
    if (u_check > 0.5 && c.z < -0.05) {
        vec2 uv = Project(c);
        if (OnScreen(uv)) {
            float d = textureLod(u_ground, uv, 0.0).r;
            if (!IsSky(d)) {
                vec3 g = ViewPos(uv, d);
                if (u_fallback > 1.5) {
                    // Another bike's wheel: the ground seen there must be at the tire, not past it -
                    // as high within the tolerance either way, and near it along the line of sight.
                    // (Only "no higher than it" pressed ruts under wheels in the air, wherever the
                    // ground seen past them stood as high: a hill, a jump's face.)
                    return abs(dot(c - g, u_upView)) < u_groundTol && length(c - g) < 10.0 * u_groundTol ? 1.0 : 0.0;
                }
                return dot(c - g, u_upView) < u_groundTol ? 1.0 : 0.0;
            }
        }
    }
    return u_fallback > 1.5 ? 0.0 : u_fallback;
}

// The ground's own unevenness: the hash read bilinear over a lattice nine texels wide (about
// 36 cm), so the wobble turns across the ground rather than changing at every texel, and stays
// a function of this texel alone, which is what makes overlapping stamps and a re-press agree.
float Wobble(vec2 p)
{
    vec2 q = p * (1.0 / 9.0);
    vec2 i = floor(q), f = q - i;
    f = f * f * (3.0 - 2.0 * f);
    float a = Noise(i), b = Noise(i + vec2(1.0, 0.0));
    float c = Noise(i + vec2(0.0, 1.0)), d = Noise(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

void main()
{
    vec2 p = gl_FragCoord.xy;
    // Clearing (the window's wipe) comes through with no strength: write nothing.
    if (u_strength <= 0.0) {
        o_color = vec4(0.0);
        return;
    }
    vec2 ab = u_b - u_a;
    // Unclamped along the trail, and clamped only at the ends of it below: a neighbouring
    // segment's rectangle reaches past this segment's contacts, and if the fade stopped at
    // those it would hold the wrong share of the press there - the deeper of the two wins,
    // which steps the ramp at every contact. Read along the trail it keeps on as the same
    // line, so overlapping stamps agree and the fade comes out smooth.
    float te = dot(p - u_a, ab) / max(dot(ab, ab), 1e-6);
    float t = clamp(te, 0.0, 1.0);
    float d = length(p - (u_a + ab * t));
    // Where this texel lies along the trail, in the same distance the run's turns are measured
    // with. Read as a distance rather than as a share of this segment, and every segment of a
    // run answers against the same two marks on the trail: where their rectangles overlap they
    // hold the same value there, which is what lets a turn come out smooth under a max blend.
    // A share of the segment would answer as a straight line of its own, and neighbouring
    // segments reach full depth at different distances, so their lines disagree where they
    // overlap and the deeper of the two steps the turn at every contact.
    float arc = u_arcA + te * length(ab);
    // How much of the press this holds: a wheel's run turns in over the first of it and out over
    // the last of it. The end turn runs over ground beyond the tire's last contact, which the
    // ground test below keeps to where that ground really is - over a jump's gap there is none,
    // so a rut still ends at the lip, only without a straight cut across it.
    float fade = min(clamp(arc / u_fadeLen, 0.0, 1.0), clamp((u_fadeOut - arc) / u_fadeLen, 0.0, 1.0));
    // A tire enters and leaves the ground as a wedge, so where the press is shallow its face
    // doesn't sit as wide either: the rut's beginning and its end narrow along with their depth.
    float hw = max(u_half * (0.4 + 0.6 * fade), 1.5);
    float x = clamp(d / max(hw, 1e-3), 0.0, 1.0);
    // The rut's cross-section: it goes down gradually from the undisturbed ground on either
    // side to the tire's own centre line, where the whole face was pressed deepest and is
    // deepest still. A rounded section, like a tire's channel in soft ground: the walls curve
    // in, they don't drop, so nothing here stands above the ground it came out of.
    // (Rounded down to nothing at its edge: a channel still 70% deep there, as this was, left no
    // ridge between ruts side by side - they merged into one flat trench.)
    float profile = sqrt(max(cos(x * 1.5707963), 0.0));
    // A little wider than the deepest section, so the ground eases into the groove over the
    // last texels and its lips hold the faintest press.
    float cover = 1.0 - smoothstep(hw - 1.5, hw + 0.5, d);
    // And nothing on the ground is quite even, so a little unevenness rides on the whole depth.
    // This has to be a wobble over ground about half a metre across rather than texel to texel:
    // the march answers against this height field, and a field that changes at every texel is a
    // sawtooth whose crossing jumps per texel, which reads as speckle inside the rut and gives
    // its walls random normals - and the jump is a share of the depth, so it grows the deeper
    // you dig. A function of this texel only, so overlapping stamps agree on it and a cache
    // re-press leaves the very same marks.
    float depth = profile * (0.85 + 0.15 * Wobble(p));  // never above 1: the map holds the press
                                                        // as a share of the depth, so going over
                                                        // it would only be flattened where the ray
                                                        // keeps to it, a plateau along the rut
    float down = OnGround(t);
    float press = cover * depth * u_strength * fade * down;
    if (u_fill > 0.5) {
        // Beside this segment (not past its ends, where the same rut carries on): the ruts there
        // are filled in to kLipFill, easing back to untouched at kLipReach; under the tire, to its
        // own new shape. Where nothing is pressed (in the air, a run's ends) nothing is filled.
        float level = te >= 0.0 && te <= 1.0 ? mix(kLipFill, 1.0, smoothstep(hw, hw * kLipReach, d)) : 1.0;
        o_color = vec4(mix(1.0, max(press, level), fade * down));
        return;
    }
    o_color = vec4(press);
}
)GLSL";

// ---- Auto-focus (1x1): eases towards the distance in the middle of the screen --------------
constexpr const char* kFocus = R"GLSL(
uniform sampler2D u_depth;
uniform sampler2D u_prev;
uniform float u_rate;      // 0..1 how far to move this frame (1: jump)
uniform float u_manual;    // m, 0 = auto
uniform float u_subject;   // auto in third person: how far your rider is (0: not known - the middle of the screen)

void main()
{
    float focus;
    if (u_manual > 0.0) {
        focus = u_manual;
    } else if (u_subject > 0.0) {
        // (on your rider, as a photographer keeps the rider sharp: the chase camera's distance changes smoothly,
        // so it's followed straight away - eased, the rider went soft every time the camera swung in or out)
        focus = u_subject;
    } else {
        float sum = 0.0;
        for (int y = -2; y <= 2; ++y) {
            for (int x = -2; x <= 2; ++x) {
                vec2 uv = vec2(0.5) + vec2(float(x) * 0.025, float(y) * 0.035);
                float z = min(LinearZ(textureLod(u_depth, uv, 0.0).r), 300.0);
                sum += log(max(z, 0.3));
            }
        }
        float target = sum / 25.0;
        float prev = log(max(textureLod(u_prev, vec2(0.5), 0.0).r, 0.3));
        focus = (u_rate >= 0.999 || isnan(prev)) ? exp(target) : exp(mix(prev, target, u_rate));
    }
    o_color = vec4(focus, 0.0, 0.0, 1.0);
}
)GLSL";

// ---- Depth of field: the picture at half resolution, averaged (rgb, signed circle of confusion) ----
// (The gather picked single pixels out of the full picture: a crowd, a banner's letters - detail finer than its
// taps - came out as speckle, the user: "super fuzzy looking and not clean". Each pixel here is the average of
// the 4 x 4 full pixels round it, so what the gather takes is already smooth.)
constexpr const char* kDofDown = R"GLSL(
uniform sampler2D u_src;
uniform sampler2D u_depth;
uniform sampler2D u_focus;
uniform float u_strength;
uniform float u_maxBlur;    // half-resolution pixels
uniform float u_zone;       // how far either side of the focus is still sharp (a share of the focus distance)
uniform vec2  u_srcTexel;   // a full resolution pixel

void main()
{
    vec3 color = vec3(0.0);
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i)
            color += Finite(textureLod(u_src, v_uv + (vec2(float(i), float(j)) * 2.0 - 1.0) * u_srcTexel, 0.0).rgb);
    float focus = textureLod(u_focus, vec2(0.5), 0.0).r;
    float z = LinearZ(textureLod(u_depth, v_uv, 0.0).r);
    // (Sharp a little way either side of the focus, as a lens's depth of focus: on your rider the whole bike and
    // rider stay crisp, not just its middle; the far distance blurs as much as it did. Signed: behind the focus
    // +, in front -, so it grows with the distance and tells the gather which of two pixels is further.)
    float s = 1.0 - focus / z;
    float coc = clamp(max(abs(s) - u_zone, 0.0) / (1.0 - u_zone) * u_strength * u_maxBlur, 0.0, u_maxBlur);
    o_color = vec4(color * 0.25, s < 0.0 ? -coc : coc);
}
)GLSL";

// ---- Depth of field: bokeh gather at half resolution (rgb, circle of confusion) ------------
constexpr const char* kDof = R"GLSL(
uniform sampler2D u_src;    // kDofDown's
uniform float u_maxBlur;    // half-resolution pixels
uniform float u_reach;      // the most any pixel blurs at this strength (half-resolution pixels)
uniform float u_radScale;
uniform vec2  u_halfTexel;

void main()
{
    vec4 center = textureLod(u_src, v_uv, 0.0);
    float centerSize = abs(center.a);
    vec3 color = Finite(center.rgb);
    float total = 1.0;
    float radius = u_radScale;
    // (The spiral turned one of four ways in each 2 x 2 block of pixels, which the merge averages back
    // together: smooth. A random turn per pixel, as it was, was never averaged - the blur looked grainy.)
    vec2 cell = mod(floor(gl_FragCoord.xy), 2.0);
    float angle = (cell.x + 2.0 * cell.y) * 0.6;
    // (Over as far as anything blurs at this strength, not the most it could at 100%: at 40% only ~12 of its
    // taps fell inside the blur seen - grainy.)
    for (int i = 0; i < 96; ++i) {
        if (radius >= u_reach)
            break;
        vec2 uv = v_uv + vec2(cos(angle), sin(angle)) * u_halfTexel * radius;
        vec4 s = textureLod(u_src, uv, 0.0);
        float sampleSize = abs(s.a);
        if (s.a > center.a)  // (further than this pixel: it can't blur over something nearer and sharper)
            sampleSize = clamp(sampleSize, 0.0, centerSize * 2.0);
        float m = smoothstep(radius - 0.5, radius + 0.5, sampleSize);
        color += mix(color / total, Finite(s.rgb), m);
        total += 1.0;
        radius += u_radScale / radius;
        angle += 2.39996323;
    }
    o_color = vec4(color / total, center.a);
}
)GLSL";

// ---- Depth of field: the gather smoothed (a 3 x 3 tent over pixels blurred alike): what grain is left goes ----
constexpr const char* kDofPost = R"GLSL(
uniform sampler2D u_src;    // kDof's
uniform float u_maxBlur;
uniform vec2  u_halfTexel;

void main()
{
    vec4 center = textureLod(u_src, v_uv, 0.0);
    vec3 sum = vec3(0.0);
    float weights = 0.0;
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            vec4 s = textureLod(u_src, v_uv + vec2(float(i), float(j)) * u_halfTexel, 0.0);
            float w = (2.0 - abs(float(i))) * (2.0 - abs(float(j)));
            w /= 1.0 + 3.0 * abs(abs(s.a) - abs(center.a));  // (not across an edge between sharp and blurred)
            sum += Finite(s.rgb) * w;
            weights += w;
        }
    }
    o_color = vec4(weights > 0.0 ? sum / weights : Finite(center.rgb), abs(center.a) / u_maxBlur);
}
)GLSL";

// ---- Depth of field: the sharp image blended with the blurred one by circle of confusion ---
constexpr const char* kDofMerge = R"GLSL(
uniform sampler2D u_src;
uniform sampler2D u_blur;
uniform sampler2D u_depth;
uniform sampler2D u_focus;
uniform float u_strength;
uniform float u_maxBlur;
uniform vec2  u_blurSize;   // the half resolution blur's size in pixels
uniform float u_zone;       // (as the gather's)

void main()
{
    float focus = textureLod(u_focus, vec2(0.5), 0.0).r;
    float z = LinearZ(textureLod(u_depth, v_uv, 0.0).r);
    float coc = clamp(max(abs(1.0 - focus / z) - u_zone, 0.0) / (1.0 - u_zone) * u_strength * u_maxBlur, 0.0, u_maxBlur);
    vec3 sharp = Finite(textureLod(u_src, v_uv, 0.0).rgb);
    // The four half resolution pixels around this one (each of the gather's four turns once), weighted by
    // nearness and by how alike their blur is to this pixel's: a blurred background beside something in
    // focus doesn't take its colour (a fuzzy halo round it, as plain bilinear gave).
    vec2 hp = v_uv * u_blurSize - 0.5;
    vec2 base = floor(hp), f = hp - base;
    vec3 sum = vec3(0.0);
    float weights = 0.0;
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            ivec2 q = clamp(ivec2(base) + ivec2(i, j), ivec2(0), ivec2(u_blurSize) - 1);
            vec4 b = texelFetch(u_blur, q, 0);
            float w = 0.5 + (i == 0 ? 1.0 - f.x : f.x) * (j == 0 ? 1.0 - f.y : f.y);
            w /= 1.0 + 3.0 * abs(b.a * u_maxBlur - coc);
            sum += Finite(b.rgb) * w;
            weights += w;
        }
    }
    vec3 blur = weights > 0.0 ? sum / weights : Finite(texture(u_blur, v_uv).rgb);
    o_color = vec4(mix(sharp, blur, smoothstep(0.4, 1.5, coc)), 1.0);
}
)GLSL";

// ---- Camera motion blur: each pixel's movement since last frame, from depth -----------------
constexpr const char* kMotion = R"GLSL(
uniform sampler2D u_src;
uniform sampler2D u_depth;
uniform mat4  u_reproj;     // this frame's clip space -> last frame's
uniform float u_scale;
uniform float u_maxPx;

void main()
{
    float d = textureLod(u_depth, v_uv, 0.0).r;
    vec3 c = Finite(textureLod(u_src, v_uv, 0.0).rgb);
    vec4 prev = u_reproj * vec4(v_uv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);
    if (prev.w <= 1e-6) {
        o_color = vec4(c, 1.0);
        return;
    }
    vec2 vel = (v_uv - (prev.xy / prev.w * 0.5 + 0.5)) * u_scale;
    float z = LinearZ(d);
    vel *= smoothstep(1.0, 3.0, z);  // the bike and the rider ride along with the camera
    float len = length(vel / u_texel);
    if (len < 0.5) {
        o_color = vec4(c, 1.0);
        return;
    }
    if (len > u_maxPx)
        vel *= u_maxPx / len;
    const int kSamples = 12;
    vec3 sum = c;
    float total = 1.0;
    float jitter = Noise(gl_FragCoord.xy) - 0.5;
    for (int i = 0; i < kSamples; ++i) {
        float t = (float(i) + 0.5 + jitter) / float(kSamples) - 0.5;
        vec2 uv = v_uv + vel * t;
        float sz = LinearZ(textureLod(u_depth, uv, 0.0).r);
        float w = (sz < 2.5 && z > 4.0) ? 0.0 : 1.0;  // keep the bike out of the background's streaks
        sum += Finite(textureLod(u_src, uv, 0.0).rgb) * w;
        total += w;
    }
    o_color = vec4(sum / total, 1.0);
}
)GLSL";

// ---- The ground read back (postfx.cpp: FillTerrainFromDepth) -----------------------------------
constexpr const char* kGroundRead = R"GLSL(
// The terrain's depth at the middle of each sample's share of the window, for FillTerrainFromDepth.
uniform sampler2D u_depth;
uniform vec2 u_step;  // the window's pixels a sample stands for
// (A sample's middle falls between two pixels: the lower one, as a blit takes.)

void main() { o_color = vec4(texelFetch(u_depth, ivec2(gl_FragCoord.xy * u_step - 0.01), 0).r, 0.0, 0.0, 1.0); }
)GLSL";

// ---- Panning blur: a slow shutter following a rider (postfx.cpp: PanFrame) --------------------
// The scene with, in alpha, what each pixel is: 1 the background, 0.7 the background right beside the rider
// (blurred, but its colour not taken into any streak: the rider's edge is smoothed into it), 0.4 to 0 the rider
// (0: all sharp, 0.4: not at all - their outline a little of both).
constexpr const char* kPanPrepare = R"GLSL(
uniform sampler2D u_src;
uniform sampler2D u_depth;
uniform sampler2D u_mask;       // the rider's own draws alone, their depth
uniform sampler2D u_ownDepth;   // the see-through draws' (a tree in front of the rider)
uniform float u_ownDepthOn;
uniform float u_metre;

bool Rider(ivec2 at)
{
    at = clamp(at, ivec2(0), textureSize(u_depth, 0) - 1);
    float m = texelFetch(u_mask, at, 0).r;
    if (m >= 0.9999999)
        return false;
    float rider = LinearZ(m), scene = LinearZ(texelFetch(u_depth, at, 0).r);
    if (scene < rider - 0.006 * rider - 0.02 * u_metre)
        return false;  // (something solid in front)
    return u_ownDepthOn < 0.5 || LinearZ(texelFetch(u_ownDepth, at, 0).r) > rider - 4.0 * u_metre;  // (dust round them is no tree in front)
}

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    float n = (Rider(at + ivec2(1, 0)) ? 1.0 : 0.0) + (Rider(at - ivec2(1, 0)) ? 1.0 : 0.0) +
              (Rider(at + ivec2(0, 1)) ? 1.0 : 0.0) + (Rider(at - ivec2(0, 1)) ? 1.0 : 0.0);
    float what = Rider(at) ? 0.4 * (1.0 - min((n + 3.0) / 4.0, 1.0)) : n > 0.5 ? 0.7 : 1.0;
    o_color = vec4(Finite(texelFetch(u_src, at, 0).rgb), what);
}
)GLSL";

// Each pixel streaked along the way it goes over the picture while the shutter's open, the camera turning with
// the rider: what stands still at p moves by -(camera's velocity + turning x p) in it. Drawn twice: samples
// along the whole streak, then samples across the gap between two of those - the streak smooth, no grain.
constexpr const char* kPan = R"GLSL(
uniform sampler2D u_src;       // (kPanPrepare's)
uniform sampler2D u_depth;
uniform sampler2D u_ownDepth;
uniform float u_ownDepthOn;
uniform vec3  u_move;          // the camera's own movement while it's open, view space
uniform vec3  u_turn;          // its turning (radians about each axis)
uniform float u_longest;       // the longest streak, a share of the picture's width
uniform float u_aspect;
uniform float u_span;          // the share of the streak the samples cover
uniform int   u_samples;
uniform float u_last;

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    vec4 c = texelFetch(u_src, at, 0);
    float sharp = c.a < 0.55 ? 1.0 - c.a / 0.4 : 0.0;
    float left = u_last > 0.5 ? 1.0 : c.a;
    if (sharp > 0.99) {
        o_color = vec4(c.rgb, left);
        return;
    }
    float d = texelFetch(u_depth, at, 0).r;
    if (u_ownDepthOn > 0.5)
        d = min(d, texelFetch(u_ownDepth, at, 0).r);
    vec3 p = ViewPos(v_uv, min(d, 0.9999999));
    float z = max(-p.z, 1e-3);
    vec3 m = u_move + cross(u_turn, p);
    vec2 step2 = 0.5 * vec2(u_proj[0][0], u_proj[1][1]) * (m.xy * z + p.xy * m.z) / (z * z);
    float len = length(step2 * vec2(1.0, 1.0 / u_aspect));
    if (len > 1e-6)
        step2 *= u_longest * (1.0 - exp(-len / u_longest)) / len;  // (eased up to the longest)
    step2 *= u_span;
    vec3 sum = c.rgb * 0.001;
    float total = 0.001;
    for (int i = 0; i < u_samples; ++i) {
        vec2 uv = v_uv + step2 * ((float(i) + 0.5) / float(u_samples) - 0.5);
        if (!OnScreen(uv))
            continue;
        vec4 s = textureLod(u_src, uv, 0.0);
        float w = smoothstep(0.85, 0.99, s.a);
        sum += s.rgb * w;
        total += w;
    }
    o_color = vec4(mix(sum / total, c.rgb, sharp), left);
}
)GLSL";

// ---- Grade: bloom, rays, exposure, saturation, contrast, vignette -> display (luma in alpha) -
constexpr const char* kGrade = R"GLSL(
uniform sampler2D u_src;
uniform sampler2D u_bloom;
uniform sampler2D u_rays;
uniform float u_bloomAmount;
uniform float u_raysAmount;
uniform vec3  u_raysTint;
uniform float u_exposure;
uniform float u_contrast;
uniform float u_saturation;
uniform float u_vignette;
uniform float u_aspect;

void main()
{
    vec3 c = Finite(textureLod(u_src, v_uv, 0.0).rgb);
    c += Finite(texture(u_bloom, v_uv).rgb) * u_bloomAmount;
    c += Finite(texture(u_rays, v_uv).rgb) * u_raysTint * u_raysAmount;
    c *= u_exposure;
    c = max(mix(vec3(Luma(c)), c, 1.0 + u_saturation), 0.0);
    vec3 g = pow(min(c, vec3(1.0)), vec3(1.0 / 2.2));
    g = clamp((g - 0.5) * (1.0 + u_contrast) + 0.5, 0.0, 1.0);
    vec2 p = (v_uv - 0.5) * vec2(u_aspect, 1.0);
    g *= 1.0 - u_vignette * smoothstep(0.4, 1.1, length(p));
    o_color = vec4(g, dot(g, vec3(0.299, 0.587, 0.114)));
}
)GLSL";

// ---- Final: FXAA (3.11 quality algorithm) and contrast-adaptive sharpening -> the window ---
constexpr const char* kFinal = R"GLSL(
uniform sampler2D u_src;          // display colour, luma in alpha
uniform float u_fxaa;
uniform float u_steps[12];
uniform int   u_stepCount;
uniform float u_edgeThreshold;
uniform float u_edgeThresholdMin;
uniform float u_subpix;
uniform float u_sharpen;

float L(vec2 uv) { return textureLod(u_src, uv, 0.0).a; }

vec3 Fxaa(vec2 uv)
{
    vec2 t = u_texel;
    vec4 rgbyM = textureLod(u_src, uv, 0.0);
    float lumaM = rgbyM.a;
    // FXAA's own texture-space offsets (+y is "south"): the sign logic below depends on them.
    float lumaS = L(uv + vec2(0.0, t.y));
    float lumaE = L(uv + vec2(t.x, 0.0));
    float lumaN = L(uv + vec2(0.0, -t.y));
    float lumaW = L(uv + vec2(-t.x, 0.0));
    float rangeMax = max(max(lumaN, lumaW), max(lumaE, max(lumaS, lumaM)));
    float rangeMin = min(min(lumaN, lumaW), min(lumaE, min(lumaS, lumaM)));
    float range = rangeMax - rangeMin;
    if (range < max(u_edgeThresholdMin, rangeMax * u_edgeThreshold))
        return rgbyM.rgb;

    float lumaNW = L(uv + vec2(-t.x, -t.y));
    float lumaSE = L(uv + vec2(t.x, t.y));
    float lumaNE = L(uv + vec2(t.x, -t.y));
    float lumaSW = L(uv + vec2(-t.x, t.y));
    float lumaNS = lumaN + lumaS;
    float lumaWE = lumaW + lumaE;
    float subpixRcpRange = 1.0 / range;
    float subpixNSWE = lumaNS + lumaWE;
    float edgeHorz1 = -2.0 * lumaM + lumaNS;
    float edgeVert1 = -2.0 * lumaM + lumaWE;
    float lumaNESE = lumaNE + lumaSE;
    float lumaNWNE = lumaNW + lumaNE;
    float edgeHorz2 = -2.0 * lumaE + lumaNESE;
    float edgeVert2 = -2.0 * lumaN + lumaNWNE;
    float lumaNWSW = lumaNW + lumaSW;
    float lumaSWSE = lumaSW + lumaSE;
    float edgeHorz4 = abs(edgeHorz1) * 2.0 + abs(edgeHorz2);
    float edgeVert4 = abs(edgeVert1) * 2.0 + abs(edgeVert2);
    float edgeHorz3 = -2.0 * lumaW + lumaNWSW;
    float edgeVert3 = -2.0 * lumaS + lumaSWSE;
    float edgeHorz = abs(edgeHorz3) + edgeHorz4;
    float edgeVert = abs(edgeVert3) + edgeVert4;
    float subpixNWSWNESE = lumaNWSW + lumaNESE;
    float lengthSign = t.x;
    bool horzSpan = edgeHorz >= edgeVert;
    float subpixA = subpixNSWE * 2.0 + subpixNWSWNESE;
    if (!horzSpan) {
        lumaN = lumaW;
        lumaS = lumaE;
    } else {
        lengthSign = t.y;
    }
    float subpixB = subpixA * (1.0 / 12.0) - lumaM;
    float gradientN = lumaN - lumaM;
    float gradientS = lumaS - lumaM;
    float lumaNN = lumaN + lumaM;
    float lumaSS = lumaS + lumaM;
    bool pairN = abs(gradientN) >= abs(gradientS);
    float gradient = max(abs(gradientN), abs(gradientS));
    if (pairN)
        lengthSign = -lengthSign;
    float subpixC = clamp(abs(subpixB) * subpixRcpRange, 0.0, 1.0);

    vec2 posB = uv;
    vec2 offNP = horzSpan ? vec2(t.x, 0.0) : vec2(0.0, t.y);
    if (!horzSpan) posB.x += lengthSign * 0.5;
    if (horzSpan)  posB.y += lengthSign * 0.5;
    vec2 posN = posB - offNP * u_steps[0];
    vec2 posP = posB + offNP * u_steps[0];
    float subpixD = -2.0 * subpixC + 3.0;
    float lumaEndN = L(posN);
    float subpixE = subpixC * subpixC;
    float lumaEndP = L(posP);
    if (!pairN)
        lumaNN = lumaSS;
    float gradientScaled = gradient * 0.25;
    float lumaMM = lumaM - lumaNN * 0.5;
    float subpixF = subpixD * subpixE;
    bool lumaMLTZero = lumaMM < 0.0;
    lumaEndN -= lumaNN * 0.5;
    lumaEndP -= lumaNN * 0.5;
    bool doneN = abs(lumaEndN) >= gradientScaled;
    bool doneP = abs(lumaEndP) >= gradientScaled;
    if (!doneN) posN -= offNP * u_steps[1];
    if (!doneP) posP += offNP * u_steps[1];
    for (int i = 2; i < 12; ++i) {
        if (i >= u_stepCount || (doneN && doneP))
            break;
        if (!doneN) lumaEndN = L(posN) - lumaNN * 0.5;
        if (!doneP) lumaEndP = L(posP) - lumaNN * 0.5;
        doneN = abs(lumaEndN) >= gradientScaled;
        doneP = abs(lumaEndP) >= gradientScaled;
        if (!doneN) posN -= offNP * u_steps[i];
        if (!doneP) posP += offNP * u_steps[i];
    }
    float dstN = horzSpan ? uv.x - posN.x : uv.y - posN.y;
    float dstP = horzSpan ? posP.x - uv.x : posP.y - uv.y;
    bool goodSpanN = (lumaEndN < 0.0) != lumaMLTZero;
    bool goodSpanP = (lumaEndP < 0.0) != lumaMLTZero;
    float spanLengthRcp = 1.0 / (dstP + dstN);
    bool directionN = dstN < dstP;
    float dst = min(dstN, dstP);
    bool goodSpan = directionN ? goodSpanN : goodSpanP;
    float subpixG = subpixF * subpixF;
    float pixelOffset = dst * -spanLengthRcp + 0.5;
    float subpixH = subpixG * u_subpix;
    float pixelOffsetGood = goodSpan ? pixelOffset : 0.0;
    float pixelOffsetSubpix = max(pixelOffsetGood, subpixH);
    if (!horzSpan) uv.x += pixelOffsetSubpix * lengthSign;
    if (horzSpan)  uv.y += pixelOffsetSubpix * lengthSign;
    return textureLod(u_src, uv, 0.0).rgb;
}

void main()
{
    vec3 c = u_fxaa > 0.5 ? Fxaa(v_uv) : textureLod(u_src, v_uv, 0.0).rgb;
    if (u_sharpen > 0.0) {
        vec3 n = textureLod(u_src, v_uv + vec2(0.0, u_texel.y), 0.0).rgb;
        vec3 s = textureLod(u_src, v_uv - vec2(0.0, u_texel.y), 0.0).rgb;
        vec3 e = textureLod(u_src, v_uv + vec2(u_texel.x, 0.0), 0.0).rgb;
        vec3 w = textureLod(u_src, v_uv - vec2(u_texel.x, 0.0), 0.0).rgb;
        vec3 mn = min(c, min(min(n, s), min(e, w)));
        vec3 mx = max(c, max(max(n, s), max(e, w)));
        vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
        vec3 wgt = -amp / mix(8.0, 4.5, u_sharpen);
        c = clamp((c + (n + s + e + w) * wgt) / (1.0 + 4.0 * wgt), 0.0, 1.0);
    }
    o_color = vec4(c, 1.0);
}
)GLSL";

// ---- Lightning (WEATHER): the bolt, drawn into the HDR image after the composite ----------------
// Each piece of the channel (the main one and its branches) is a quad between two points of it, as
// directions from the camera (it's kilometres away: drawn at infinity), a few pixels wide on screen:
// a white-hot core and a blue-white glow round it. Only where the sky shows (behind the hills and the
// trees it's hidden); its pieces meet by the brighter of the two (GL_MAX), never doubling at a joint.
constexpr const char* kBoltVertex = R"GLSL(
in vec4 a_from;            // world direction to one end, and its core's half width (pixels)
in vec4 a_to;              // world direction to the other end, and how bright it is
uniform mat3 u_viewRot;    // world -> view (rotation)
uniform mat4 u_proj;
uniform vec2 u_screen;     // pixels
out vec2  v_at;            // pixels: across it from its middle, and along it from its start
out float v_length;        // its length, pixels
out float v_core;          // its core's half width, pixels
out float v_bright;

void main()
{
    int corner = gl_VertexID - (gl_VertexID / 6) * 6;
    vec2 c = vec2((corner == 1 || corner == 2 || corner == 4) ? 1.0 : -1.0,
                  (corner == 2 || corner == 4 || corner == 5) ? 1.0 : -1.0);
    vec4 a = u_proj * vec4(u_viewRot * a_from.xyz, 0.0);
    vec4 b = u_proj * vec4(u_viewRot * a_to.xyz, 0.0);
    v_core = a_from.w;
    v_bright = a_to.w;
    if (a.w < 1e-3 || b.w < 1e-3) {  // (behind you)
        v_at = vec2(0.0);
        v_length = 0.0;
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }
    vec2 sa = a.xy / a.w * 0.5 * u_screen, sb = b.xy / b.w * 0.5 * u_screen;
    vec2 d = sb - sa;
    float l = length(d);
    vec2 along = l > 1e-4 ? d / l : vec2(0.0, 1.0);
    vec2 side = vec2(-along.y, along.x);
    float halfWidth = 3.0 * v_core + 5.0;
    vec2 s = (c.y < 0.0 ? sa : sb) + along * (c.y * halfWidth) + side * (c.x * halfWidth);
    v_at = vec2(c.x * halfWidth, c.y < 0.0 ? -halfWidth : l + halfWidth);
    v_length = l;
    gl_Position = vec4(s / (0.5 * u_screen), 0.0, 1.0);
}
)GLSL";

constexpr const char* kBoltFragment = R"GLSL(
uniform sampler2D u_depth;
uniform vec2  u_texel;
uniform float u_skyDepth;
uniform vec3  u_coreColour;   // the core: white, very bright (it blooms)
uniform vec3  u_glowColour;   // round it: blue-white
in vec2  v_at;
in float v_core;
in float v_length;
in float v_bright;
out vec4 o_color;

void main()
{
    if (textureLod(u_depth, gl_FragCoord.xy * u_texel, 0.0).r < u_skyDepth || v_bright <= 0.0)
        discard;
    // How far from the piece (its ends rounded: where pieces meet at an angle they join cleanly).
    float beyond = max(max(-v_at.y, v_at.y - v_length), 0.0);
    float x = length(vec2(v_at.x, beyond));
    float core = exp(-2.0 * (x / v_core) * (x / v_core));
    float glow = exp(-x / (0.8 * v_core + 1.3));
    o_color = vec4((u_coreColour * core + u_glowColour * glow) * v_bright, 0.0);
}
)GLSL";

// ---- Screen drops (WEATHER, Config::screenDrops): water on the lens in the rain ----------------
// A pass over the finished HDR image (after depth of field and motion blur: the water is on the
// glass, not out in the scene), drawn from screen position and time alone. Drops run down the glass
// in fits and starts (in columns, two to a column, each run starting somewhere new), each pulling a
// thin wandering film behind it with small beads left on it, that dries away once it's gone. Between
// them, many beads sit where the rain landed (tiny ones thickest, in patches), wiped away where a
// drop runs. Each is a little dome of clear water: the scene through it upside down, squeezed most
// toward its edge, the sky reflected along its upper edge, a small highlight; a drop's film behind
// it only bends what's seen a little.
constexpr const char* kLensDrops = R"GLSL(
uniform sampler2D u_src;
uniform float u_time;     // s
uniform float u_amount;   // 0..1: how much water
uniform float u_aspect;   // width / height
uniform float u_light;    // the weather's light (for the glint)
uniform float u_pixel;    // a pixel, in screen heights

uint Hash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
float R(vec2 cell, float k)
{
    ivec2 c = ivec2(cell);
    return float(Hash(uint(c.x) * 73856093u ^ uint(c.y) * 19349663u ^ uint(k) * 83492791u) & 0xffffffu) / 16777216.0;
}
float ValueNoise(vec2 p)
{
    vec2 i = floor(p), f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(R(i, 90.0), R(i + vec2(1.0, 0.0), 90.0), f.x),
               mix(R(i + vec2(0.0, 1.0), 90.0), R(i + vec2(1.0, 1.0), 90.0), f.x), f.y);
}

// What the water at a point is: how much of it (0 = none), where its lens looks (an offset, screen
// heights), its surface's normal (z toward you), how soft what's seen through it is, and how near
// its edge.
struct Hit { float m; vec2 off; vec3 n; float blur; float rim; };
Hit None() { return Hit(0.0, vec2(0.0), vec3(0.0, 0.0, 1.0), 0.0, 0.0); }
void Keep(inout Hit best, Hit h) { if (h.m > best.m) best = h; }

// A drop (a bead, or a running drop's head), rel from its middle: a little dome of water, a touch
// out of round. Clear: the scene through it upside down, squeezed most toward its edge.
Hit Round(vec2 rel, float radius, float shown, float seed)
{
    if (shown <= 0.0 || radius <= 0.0)
        return None();
    vec2 d = rel / radius;
    d.y *= d.y > 0.0 ? 1.1 : 0.92;  // heavier at the bottom
    d.x *= 0.8 + 0.45 * fract(seed * 7.31);  // some wider, some narrower
    float l = length(d);
    if (l >= 1.1)
        return None();
    if (l > 0.2)
        l *= 1.0 + 0.06 * sin(atan(d.y, d.x) * 3.0 + seed * 6.283) + 0.03 * sin(atan(d.y, d.x) * 5.0 + seed * 17.0);
    if (l >= 1.0)
        return None();
    Hit h;
    float edge = clamp(2.0 * u_pixel / radius, 0.25, 0.6);
    h.m = smoothstep(1.0, 1.0 - edge, l) * min(shown, 1.0);
    float z = sqrt(max(1.0 - l * l, 0.0));
    h.n = normalize(vec3(d, max(z, 0.08)));
    h.off = -d * (radius + 0.22 * (0.6 + 0.4 * (1.0 - z)));  // a wide view through it, upside down
    h.blur = 0.0008 + radius * 0.1;  // (sharper than the glass around it: a lens, focused)
    h.rim = smoothstep(0.78, 1.0, l);
    return h;
}

// The thin stream a running drop leaves: a long narrow lens, the scene across it flipped side to
// side (bright along one edge and dark along the other, as what's beside it is).
Hit Film(float across, float width, float shown)
{
    float a = across / width;
    if (abs(a) >= 1.0 || shown <= 0.0)
        return None();
    Hit h;
    float edge = clamp(2.0 * u_pixel / width, 0.35, 0.8);
    h.m = smoothstep(1.0, 1.0 - edge, abs(a)) * min(shown, 1.0);
    float z = sqrt(max(1.0 - a * a, 0.0));
    h.n = normalize(vec3(a, 0.0, max(z, 0.1)));
    h.off = vec2(-a * 0.07, 0.0);
    h.blur = 0.002;
    h.rim = smoothstep(0.6, 1.0, abs(a)) * 0.5;
    return h;
}

const float kColumn = 0.05;  // screen heights

float Wander(float y, vec2 s) { return 0.22 * sin(y * 9.0 + s.x * 6.283) + 0.08 * sin(y * 31.0 + s.y * 6.283); }
float WanderSlope(float y, vec2 s) { return 1.98 * cos(y * 9.0 + s.x * 6.283) + 2.48 * cos(y * 31.0 + s.y * 6.283); }

// One running drop (column col, slot 0 or 1): now and then it starts somewhere up the glass (or above
// it) and runs down off the bottom, held back and let go, leaving a film and small beads behind it.
void Runner(inout Hit best, inout float wipe, vec2 q, float col, float slot, float share)
{
    vec2 id = vec2(col, slot);
    if (R(id, 60.0) > share)
        return;
    float period = 5.5 + 4.0 * R(id, 61.0);
    float life = u_time / period + R(id, 62.0);
    float round_ = floor(life);
    float t = (life - round_) * period;  // s into this run
    vec2 key = id * vec2(1.0, 101.0) + vec2(round_ * 7.0, round_ * 13.0);
    vec2 seed = vec2(R(key, 63.0), R(key, 64.0));
    float start = 0.45 + 0.7 * R(key, 65.0);  // (1 is the top of the screen)
    float speed = max(0.15 + 0.3 * R(key, 66.0), (start + 0.08) / (period - 2.2));
    float k = 6.2831853 * (0.4 + 0.9 * R(key, 67.0));
    float headY = start - speed * (t - sin(k * t) / k);  // in fits and starts
    float exitT = (start + 0.08) / speed;
    float fade = 1.0 - smoothstep(exitT, exitT + 1.8, t);  // what it left dries once it's gone
    if (fade <= 0.0 || q.y > start + 0.02)
        return;
    float x0 = (col + 0.5) * kColumn + (R(key, 68.0) - 0.5) * 0.5 * kColumn;
    float radius = 0.011 + 0.009 * R(key, 69.0);
    // Its head.
    if (headY > -0.05) {
        vec2 rel = vec2(q.x - x0 - kColumn * Wander(headY, seed), q.y - headY);
        rel.y *= rel.y > 0.0 ? 0.62 : 1.0;  // drawn out upward, where it came from
        Keep(best, Round(rel, radius * 0.72 * smoothstep(0.0, 0.4, t), 1.0, seed.x));  // (about twice its stream's width)
    }
    // Where it has been, from where it started down to it.
    if (q.y > headY && q.y < start) {
        float slope = kColumn * WanderSlope(q.y, seed);
        float pathX = x0 + kColumn * Wander(q.y, seed);
        float across = (q.x - pathX) / sqrt(1.0 + slope * slope);
        float above = q.y - headY;
        float width = radius * 0.38 * mix(1.0, 0.6, smoothstep(0.0, 0.6, above)) * smoothstep(start, start - 0.04, q.y);
        wipe = max(wipe, (1.0 - smoothstep(width * 2.0, width * 4.0, abs(across))) * fade);
        Keep(best, Film(across, width, fade));
        // Small beads it left on its way, here and there.
        const float S = 0.02;
        float j = floor(q.y / S);
        vec2 piece = vec2(j, key.x * 3.0 + key.y);
        if (R(piece, 70.0) < 0.5) {
            float by = (j + 0.4 + 0.2 * R(piece, 71.0)) * S;
            if (by > headY + radius * 1.2 && by < start - 0.01) {
                float bx = x0 + kColumn * Wander(by, seed) + (R(piece, 72.0) - 0.5) * radius * 0.5;
                float br = min(radius * (0.18 + 0.27 * R(piece, 73.0)), 0.0065) * (0.6 + 0.4 * fade);
                Keep(best, Round(q - vec2(bx, by), br, fade, R(piece, 74.0)));
            }
        }
    }
}

// Beads: in cells `size` tall, one in some of them, landing, sitting a long while and drying away,
// then landing again somewhere else in the cell.
void Beads(inout Hit best, vec2 q, float size, float share, float layer)
{
    vec2 g = q / size;
    vec2 cell = floor(g), f = g - cell;
    float period = 10.0 + 20.0 * R(cell, layer + 1.0);
    float life = u_time / period + R(cell, layer + 2.0);
    float round_ = floor(life), age = life - round_;
    vec2 key = cell + vec2(round_ * 17.0, round_ * 31.0);
    if (R(key, layer + 3.0) > share)
        return;
    vec2 centre = 0.38 + 0.24 * vec2(R(key, layer + 4.0), R(key, layer + 5.0));
    float shown = smoothstep(0.0, 0.01, age) * (1.0 - smoothstep(0.7, 1.0, age));
    float r = 0.1 + 0.22 * R(key, layer + 6.0) * R(key, layer + 7.0) * 1.6;
    Keep(best, Round((f - centre) * size, min(r, 0.3) * size * (0.6 + 0.4 * shown), shown, R(key, layer + 8.0)));
}

vec3 Blurred(vec2 uv, float r)
{
    vec2 a = vec2(r / u_aspect, r);
    vec3 sum = textureLod(u_src, uv, 0.0).rgb;
    for (int i = 0; i < 12; ++i) {  // a disc, spiralling out
        float f = (float(i) + 0.5) / 12.0;
        float angle = float(i) * 2.39996;
        sum += textureLod(u_src, clamp(uv + a * sqrt(f) * vec2(cos(angle), sin(angle)), 0.0, 1.0), 0.0).rgb;
    }
    return sum / 13.0;
}

void main()
{
    // Behind wet glass the scene is a little soft.
    vec3 scene = Blurred(v_uv, 0.003 * u_amount);
    vec2 q = vec2(v_uv.x * u_aspect, v_uv.y);
    Hit best = None();
    float wipe = 0.0;
    float col = floor(q.x / kColumn);
    for (int i = -1; i <= 1; ++i) {
        Runner(best, wipe, q, col + float(i), 0.0, 0.85 * u_amount);
        Runner(best, wipe, q, col + float(i), 1.0, 0.85 * u_amount);
    }
    if (wipe < 0.5) {  // (a running drop wipes the beads off its way)
        float clump = mix(0.3, 1.0, smoothstep(0.25, 0.75, ValueNoise(q * 2.5 + 3.1)));
        Beads(best, q, 0.014, 0.85 * u_amount * clump, 0.0);
        Beads(best, q + 0.37, 0.034, 0.7 * u_amount * clump, 10.0);
        Beads(best, q + 0.71, 0.075, 0.4 * u_amount, 20.0);
    }
    vec3 c = scene;
    if (best.m > 0.0) {
        vec3 n = best.n;
        vec2 uv = clamp(v_uv + vec2(best.off.x / u_aspect, best.off.y), 0.0, 1.0);
        vec3 water = Blurred(uv, best.blur);
        // Its edge: a little darker toward the bottom (light bent away), and on its upper side the
        // sky reflected, more the more it's turned away from you.
        float below = clamp(-n.y * 1.4, 0.0, 1.0), above = clamp(n.y * 1.4 + 0.2, 0.0, 1.0);
        water *= 1.0 - best.rim * (0.35 + 0.25 * below);  // a thin dark edge
        vec3 sky = Blurred(vec2(v_uv.x, 0.92), 0.04);
        float fresnel = pow(1.0 - n.z, 3.0);
        water = mix(water, sky, fresnel * above * 0.4);
        // A small sharp highlight, from the light above.
        float spec = pow(max(dot(n, normalize(vec3(-0.35, 0.75, 0.55))), 0.0), 60.0);
        water += spec * (1.0 * Luma(sky) + 0.3 * u_light);
        c = mix(c, water, best.m);
    }
    o_color = vec4(c, 1.0);
}
)GLSL";

// ---- The goggles' tear-off (Config::tearOff) -------------------------------------------------------
// The sheet of film pulled off the goggles (tricks.h Film), drawn into the HDR image after the composite: clear
// plastic, seen by the sky in it at a slant, its edges, a glint of the sun, and the dirt it came off with.
constexpr const char* kFilmVertex = R"GLSL(
in vec3 a_pos;              // from the camera (world directions, game units)
in vec3 a_normal;
in vec4 a_data;             // along it 0..1, across it -1..1, how opaque, its own random number
uniform mat3  u_viewRot;    // world -> view (rotation)
uniform mat4  u_proj;
out vec3  v_pos;
out vec3  v_normal;
out vec4  v_data;
out float v_z;

void main()
{
    vec3 v = u_viewRot * a_pos;
    v_pos = a_pos;
    v_normal = a_normal;
    v_data = a_data;
    v_z = -v.z;
    gl_Position = u_proj * vec4(v, 1.0);
}
)GLSL";

constexpr const char* kFilmFragment = R"GLSL(
uniform sampler2D u_depth;  // the scene's
uniform mat4  u_invProj;
uniform vec2  u_texel;
uniform float u_metre;
uniform vec3  u_sun;        // world, toward it
uniform vec3  u_sky;        // the sky's light
uniform vec3  u_sunLight;
uniform vec3  u_mud;        // the dirt on it, lit
uniform float u_muddy;      // how much of that
in vec3  v_pos;
in vec3  v_normal;
in vec4  v_data;
in float v_z;
out vec4 o_color;

float Hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float Noise(vec2 p)
{
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(Hash(i), Hash(i + vec2(1.0, 0.0)), f.x), mix(Hash(i + vec2(0.0, 1.0)), Hash(i + vec2(1.0, 1.0)), f.x), f.y);
}

void main()
{
    vec3 n = normalize(v_normal), eye = normalize(-v_pos);
    if (dot(n, eye) < 0.0)
        n = -n;
    float slant = pow(1.0 - clamp(dot(n, eye), 0.0, 1.0), 3.0);
    vec2 at = vec2(v_data.x, v_data.y);
    float edge = max(smoothstep(0.86, 1.0, abs(at.y)), max(smoothstep(0.96, 1.0, at.x), 1.0 - smoothstep(0.0, 0.04, at.x)));
    float a = 0.14 + 0.5 * slant + 0.3 * edge;
    vec3 c = u_sky * (0.75 + 0.5 * max(n.y, 0.0));
    vec2 q = vec2(at.x * 9.0, at.y * 1.5) + v_data.w * 31.0;
    float spots = smoothstep(0.60, 0.68, Noise(q * 1.3) * 0.65 + Noise(q * 4.1) * 0.35) * u_muddy;
    c = mix(c, u_mud, spots);
    a = mix(a, 0.85, spots);
    // (The sun in it: flat plastic, a hard glint that comes and goes as it flutters.)
    float glint = pow(max(dot(reflect(-u_sun, n), eye), 0.0), 40.0) * (1.0 - spots);
    a *= v_data.z * smoothstep(0.04 * u_metre, 0.12 * u_metre, v_z);
    glint *= v_data.z;
    float d = texture(u_depth, gl_FragCoord.xy * u_texel).r;
    if (d < 0.999999) {
        float z = d * 2.0 - 1.0;
        float sceneZ = -(u_invProj[2][2] * z + u_invProj[3][2]) / (u_invProj[2][3] * z + u_invProj[3][3]);
        float seen = clamp((sceneZ - v_z) / (0.01 * u_metre) + 1.5, 0.0, 1.0);
        a *= seen;
        glint *= seen;
    }
    o_color = vec4(c * a + u_sunLight * glint, min(a + glint * 0.5, 1.0));  // premultiplied
}
)GLSL";

// Dirt on the goggles (Config::goggleDirt): a pass over the finished HDR image, as the screen drops are: the dirt
// is on the lens, not out in the scene. Spots of three sizes, each in a cell of its own with a number that says
// when it lands: they come one by one as u_level goes up, and stay. Ragged, a little out of focus (right in front
// of the eye), the biggest with smaller ones round them; a thin dusty haze between. Smaller and fewer in the
// middle of the picture, where you look. A tear-off: all of it slides off to the right with the film, as the hand pulls it.
constexpr const char* kLensDirt = R"GLSL(
uniform sampler2D u_src;
uniform float u_level;    // 0..1: how far it has built up
uniform float u_amount;   // 0..1: how much there is then
uniform float u_aspect;   // width / height
uniform float u_seed;     // which spots (another after each tear-off)
uniform float u_slide;    // 0..1: the film on its way off
uniform vec3  u_mud;      // the dirt, lit

uint Hash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
float R(vec2 cell, float k)
{
    ivec2 c = ivec2(cell);
    return float(Hash(uint(c.x + 512) * 73856093u ^ uint(c.y + 512) * 19349663u ^ uint(int(k) + 64 * int(u_seed)) * 83492791u) & 0xffffffu) / 16777216.0;
}
float Noise(vec2 p, float k)
{
    vec2 i = floor(p), f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(R(i, k), R(i + vec2(1.0, 0.0), k), f.x), mix(R(i + vec2(0.0, 1.0), k), R(i + vec2(1.0, 1.0), k), f.x), f.y);
}

// The spots of one size at q: how much of the light they stop.
float Spots(vec2 q, float size, float least, float most, float share, float soft, float k)
{
    float thick = 0.0;
    vec2 home = floor(q / size);
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            vec2 cell = home + vec2(float(x), float(y));
            vec2 middle = (cell + 0.15 + 0.7 * vec2(R(cell, k + 1.0), R(cell, k + 2.0))) * size;
            float away = length((middle - vec2(0.5 * u_aspect, 0.5)) * vec2(0.75, 1.0));
            float outer = smoothstep(0.08, 0.42, away);
            float landed = share * u_level * mix(0.45, 1.0, outer) - R(cell, k);
            if (landed <= 0.0)
                continue;
            float big = R(cell, k + 3.0);
            float radius = mix(least, most, big * big) * mix(0.6, 1.0, outer) * mix(0.7, 1.0, u_amount) * min(0.6 + landed * 40.0, 1.0);
            vec2 d = (q - middle) / radius;
            float turn = 6.2831853 * R(cell, k + 4.0);
            d = mat2(cos(turn), sin(turn), -sin(turn), cos(turn)) * d;
            d.x *= 1.0 + 0.7 * R(cell, k + 5.0);
            float l = length(d);
            if (l > 1.7)
                continue;
            vec2 way = l > 1e-4 ? d / l : vec2(1.0, 0.0);
            float ragged = 0.62 + 0.5 * Noise(way * 1.6 + cell * 3.7, k + 6.0) + 0.22 * Noise(way * 4.3 + cell * 1.9, k + 7.0);
            float a = 1.0 - smoothstep(ragged - soft, ragged + soft, l);
            a *= 0.78 + 0.35 * Noise(d * 2.2 + cell, k + 8.0);
            thick = 1.0 - (1.0 - thick) * (1.0 - clamp(a, 0.0, 1.0));
        }
    return thick;
}

void main()
{
    vec3 scene = textureLod(u_src, v_uv, 0.0).rgb;
    vec2 q = vec2(v_uv.x * u_aspect, v_uv.y);
    q.x -= u_slide * u_aspect * 1.15;  // (all of it off to the right)
    q.y += u_slide * 0.06;
    float a = 0.0;
    float end = smoothstep(0.0, 0.02, q.x);  // (the film's own left end, sliding by)
    if (u_slide <= 0.0)
        end = 1.0;
    if (end > 0.0) {
        float share = mix(0.35, 1.0, u_amount);
        a = Spots(q, 0.30, 0.022, 0.115, 0.85 * share, 0.22, 0.0);
        a = 1.0 - (1.0 - a) * (1.0 - Spots(q + 5.3, 0.11, 0.007, 0.032, 0.75 * share, 0.28, 16.0));
        a = 1.0 - (1.0 - a) * (1.0 - Spots(q + 9.1, 0.045, 0.002, 0.0085, 0.70 * share, 0.40, 32.0));
        a *= 0.94;
        // (Dust between them, smeared and patchy: thin over the middle, caked toward the edges.)
        float rim = smoothstep(0.30, 0.75, length((v_uv - 0.5) * vec2(1.1, 1.0)));
        float patches = Noise(q * 2.6, 50.0) * 0.6 + Noise(q * vec2(6.0, 8.5), 51.0) * 0.4;
        float haze = u_level * u_amount * (0.05 + 0.16 * patches + rim * (0.12 + 0.75 * smoothstep(0.35, 0.8, patches)));
        a = (1.0 - (1.0 - a) * (1.0 - haze)) * end;
    }
    // (Thicker dirt darker, and a little of it lighter: clay and dust.)
    vec3 mud = u_mud * mix(1.25, 0.75, a) * (0.85 + 0.3 * Noise(q * 26.0, 52.0));
    o_color = vec4(mix(scene, mud, clamp(a, 0.0, 1.0)), 1.0);
}
)GLSL";

}  // namespace shaders
}  // namespace postfx
}  // namespace mxcam
