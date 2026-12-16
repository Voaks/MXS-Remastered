// config.h
//   Tunables, loaded from MXS_REMASTERED.ini (see paths.h). The defaults below match the shipped
//   MXS_REMASTERED.ini; see that file for what each value does in practice.
#pragma once

#include <string>

#include "gamepad.h"

namespace mxcam {

// What one cached rut segment costs in memory (postfx.cpp's MarkSeg: four doubles for its two
// contacts, and four floats for the rut's half width, for how far its first contact lies along
// the wheel's run of ruts and for how far that run's end turn runs out), so the settings panel
// and the log can say what a segment count costs. The index that keeps big counts cheap to
// re-press adds about 2 bytes a segment of boxes on top.
constexpr unsigned long long kMarkSegBytes = 48;

constexpr int kWeatherNone = 0, kWeatherRain = 1, kWeatherSnow = 2, kWeatherAutumn = 3;

struct Config {
    // [General]
    bool   enabled   = true;
    int    toggleKey = 0x77;  // VK_F8
    int    reloadKey = 0x78;  // VK_F9
    int    dumpKey   = 0x79;  // VK_F10
    int    menuKey   = 0x45;  // 'E': in-game settings panel
    int    traceKey  = 0x7A;  // VK_F11: save the last 15 s (+5 s) of per-frame trace

    // [Detection]
    // Shader path (MX Simulator): matrices arrive as glUniformMatrix4fv uploads. Both names are
    // read once at startup, because uniform roles are assigned as the game looks them up.
    char   modelviewUniform[64]     = "u_modelview";  // per-object View * Model uniform
    char   cameraProgramUniform[64] = "u_heights";    // a uniform only the terrain shader has
    char   lightUniform[64]         = "u_light_position";  // light direction, sent in eye space
    char   envUniform[64]           = "u_envmat";    // reflection lookup rotation (eye -> world)
    int    viewMatrixIndex  = 0;          // fixed-function path: which perspective-pass modelview load is the camera
    double worldUp[3]       = { 0, 1, 0 };
    double snapAngleDeg     = 60.0;       // bigger jumps are camera cuts: reset the filters
    double teleportDistance = 5.0;
    double bikeSearchRadius = 6.0;        // how close to the camera the rider's bike is drawn

    // [Camera]
    bool   customCamera   = false;        // build the view from the bike, ignoring the game's 1st-person settings
    double cameraAngleDeg = 8.0;          // custom camera: look-down angle (positive = down)
    double headForward    = 0.0;          // eye offset along the bike, units (+ = forward)
    double headHeight     = 0.0;          // eye offset along the bike's up axis (+ = up)
    bool   hideOwnBody    = false;        // hide your own rider's torso and head (for high FOVs)
    double hillTilt       = 0.0;          // 0..1 third person: the game's chase camera tilted up on a steep climb (Off: untouched)
    double armFade        = 0.0;          // 0..1 your upper arms faded out from the shoulder towards the elbow, in first person (high FOVs)

    // [Smoothing]
    double rotationResponse = 14.0;       // 1/s, 0 = off
    double maxLagDeg        = 12.0;

    // [Leveling]
    double horizonLock          = 0.6;    // 0..1 fraction of roll removed
    double pitchLock            = 0.5;    // 0..1 fraction of the bike's pitch removed (wheelies, jump faces)
    double maxRollCorrectionDeg = 90.0;
    double steadiness           = 0.6;    // 0..2 how much of the bike's quick jolts (bumps, landings, suspension) the view ignores
    double leanLimiter          = 0.0;    // 0..1 how much of the game camera's swing as you lean forward / back is taken out (0: off)
    int    keepViewMethod       = 1;      // how Keep bike in view keeps it: 0 the head tilts / turns to it, 1 the eyes move back along the view
    double keepFrontInView      = 0.0;    // 0..1 first person: the head tilts down (and turns back) to keep the bike's front end on
                                          // screen when it would drop out of it (0: off; camera.cpp KeepFrontInView)

    // [Air]
    double airLooseness     = 0.6;        // 0..1 how much of the nose's left / right swing in the air the view lets pass
    double whipLock         = 0.0;        // 0..1 in the air: hold the view on the direction of travel, level

    // [Look] a controller looks left / right / back (the game has no look keys)
    bool   controllerLook  = true;
    // ...with these (gamepad::Control: any button, trigger, stick direction or paddle). Keybinds,
    // like the keys: not part of the presets. In the ini by name: LookLeftControl=DPAD_LEFT.
    int    lookLeftControl  = gamepad::kDPadLeft;
    int    lookRightControl = gamepad::kDPadRight;
    int    lookBackControl  = gamepad::kDPadDown;
    // The trick's (Config::supermanTrick): a control and a key, either one held. Unbound until picked
    // (kNone, 0); keybinds too: TrickControl, TrickKey in [Look].
    int    trickControl     = gamepad::kNone;
    int    trickKey         = 0;
    // The nac-nac's (Config::nacTrick), the same way: NacControl, NacKey in [Look].
    int    nacControl       = gamepad::kNone;
    int    nacKey           = 0;
    // The goggles' tear-off's (Config::tearOff), the same way: TearOffControl, TearOffKey in [Look].
    int    tearOffControl   = gamepad::kNone;
    int    tearOffKey       = 0;
    double lookSideDeg     = 90.0;        // how far left / right looks turn the head
    double lookTurnSpeed   = 12.0;        // 1/s how quickly the head turns (12: 90 deg in about 0.25 s)
    double apexLook        = 0.0;         // 0..1 in corners the head turns toward the apex
    double apexSpeed       = 2.5;         // 1/s how quickly it turns in and back out
    double apexAnticipation = 0.0;        // s how far ahead it reads the corner (work in progress: always 0)
    // extra eye offsets while looking sideways / back (custom camera)
    double lookSideForward = 0.0;
    double lookSideHeight  = 0.0;
    double lookBackForward = 0.0;
    double lookBackHeight  = 0.0;

    // [Neck]
    double verticalResponse = 20.0;       // 1/s, 0 = off
    double maxVerticalLag   = 0.05;
    double compressionPerG  = 0.012;      // units of sag per g of vertical acceleration
    double springHz         = 3.0;
    double dampingRatio     = 0.5;
    double maxCompression   = 0.07;
    double maxExtension     = 0.04;
    double nodDegPerMeter   = 40.0;
    double accelFilterHz    = 12.0;

    // [Replay]
    bool   replayCameras    = false;      // the GoPro replay cameras (replay.h), on their own - not with the first person mod
    bool   replayThirdLock  = false;      // the game's 3rd person replay camera locked behind the rider (its own setting)
    bool   replayControls   = true;       // the replay controls (replayui.h): a bar over a replay the game plays, never riding or spectating
    double replayDistance   = 4.5;        // 3rd person camera: m behind the rider
    double replayHeight     = 1.55;       // m above the rider (the middle of its body)
    double replayPitchDeg   = 12.0;       // look-down angle (positive = down)
    // helmet camera: a camera mounted on top of the rider's helmet, placed from its eyes
    int    replayMount      = 0;          // the GoPro's mount: 0 = on top of the helmet, 1 = its left side,
                                          // 2 = its right side, 3 = the chest
    double helmetHeight     = 0.7;        // top mount: above the eyes, along the head's up axis
    double helmetForward    = 0.0;        // top mount: along the head's forward axis (+ = forward)
    double helmetTiltDeg    = 20.0;       // top mount: how far the camera is angled down
    double sideHeight       = 0.35;       // side mount: the same three, kept apart from the top mount's
    double sideForward      = -0.6;
    double sideTiltDeg      = 5.0;
    double sideOut          = 0.6;        // side mount: how far out from the middle of the head
    double chestHeight      = -0.55;      // chest mount: above the middle of the shoulders (- = below), along the torso
    double chestForward     = 0.45;       // chest mount: in front of the shoulders
    double chestTiltDeg     = 10.0;       // chest mount: how far the camera is angled down from the torso
    double helmetSmoothing  = 0.3;        // 0..1 stabilisation of its rotation (0 = every jolt of the head)
    double helmetLevel      = 0.0;        // 0..1 fraction of the head's roll removed

    // [Graphics] shaders (postfx.cpp) and texture filtering (texfilter.cpp). Pure OpenGL: the
    // finished 3D image (colour + depth) is reworked before the HUD is drawn over it.
    bool   shaders          = true;       // master switch for every effect below
    int    shaderToggleKey  = 0x76;       // VK_F7: flips the master switch
    // The replay controls' keys (KEYBINDS > REPLAY): only while the game plays a replay, the menu closed.
    int    replayHideKey     = 'H';       // the controls shown or hidden
    int    replayPlayKey     = 'K';       // play / pause
    int    replayBackKey     = 'J';       // back a few seconds (the game's rewind key, pressed once)
    int    replayForwardKey  = 'L';       // on a few seconds (its skip key, pressed once)
    int    replaySlowerKey   = 0xBD;      // VK_OEM_MINUS: slower
    int    replayFasterKey   = 0xBB;      // VK_OEM_PLUS: faster
    int    replayFreeCamKey  = 'F';       // the game's free (floating) camera
    int    replayAddKeyKey   = 'N';       // a camera keyframe added where the free camera is
    int    replayPlayKeysKey = 'P';       // the keyframes played (the game's keycam)
    int    replayGreenKey    = 'G';       // green screen: only the bikes and riders
    bool   applyBeforeHud   = true;       // run the effects before the HUD (else at the end of the frame)
    double timeOfDay        = -1.0;       // hours 0..24; -1 = the game's own lighting
    bool   moveSun          = true;       // the time of day also turns the game's sun (its lighting)
    double nightBrightness  = 1.0;        // 0..2 how much moonlight the night keeps (1 = default)
    bool   hideGameFlare    = true;       // with a time of day set: hide the game's lens flare (it stays at the game's sun)
    bool   invertLight      = false;      // the light uniform points away from the sun, not toward it
    double shadows          = 0.6;        // 0..1 sun shadows
    bool   shadowMap        = true;       // shadow maps: objects drawn again from the sun (off: screen-space only)
    double shadowDistance   = 20.0;       // m (real metres: the game's unit is feet): shadow maps cover this far around the camera
    int    shadowResolution = 0;          // 0 = 2048, 1 = 4096, 2 = 8192 texels per side
    int    shadowMapSize    = 2048;       // texels per side (from shadowResolution)
    bool   shadowBikes      = true;       // detailed shadows: bikes and riders cast them (yours and everyone's)
    bool   shadowObjects    = true;       // detailed shadows: everything else solid casts them (track objects, trees, stands)
    double groundBrightness = 1.0;        // 1..3: the ground alone brighter, its dark places (berms in shade) the most
    double dirtColor = 1.0;               // 0..2: how strong the dirt's own colour is (1 as the track has it; grass left alone)
    bool   tilledDirt = false;            // the dirt worked into rows that follow the track (learnt from riding: tilled.h)
    int    dirtShade = 0;                 // the dirt's colour: 0 as the track has it, 1 rich brown, 2 red clay (sand and grass left alone)
    // GRAPHICS > EXPERIMENTAL (dirt only, sand and grass left alone; all off costs nothing)
    double realDirt = 0.0;                // 0..1 realistic dirt: grit, pebbles and stones lit by the sun, casting their own tiny shadows
    double dirtDepth = 0.0;               // 0..1 how deep that relief reads (parallax: the pebbles stand up out of the ground)
    double looseDirt = 0.0;               // 0..1 loose clumps of dirt on steep faces (berms, jump faces)
    bool   treadPrints = false;           // the tire knobs' prints pressed into the ruts (with Tire marks)
    double modelDetail = 0.0;             // 0..1 bikes and riders: sharper textures, deeper bumps, darker seams (the game's model shader)
    double sunLight = 0.0;                // 0..1 realistic sun: sky and ground light on bikes and riders, a warm sun, cool shade everywhere
    double modelReflections = 0.0;        // 0..1 the sky reflected in helmets and bike plastics, and the sun's glint
    double modelSharpness = 0.0;          // 0..1 bikes' and riders' textures from a sharper mip (supersampled): crisp from the 3rd person camera
    double jerseyFlow = 0.0;              // 0..1 your rider's jersey billows and flutters in the wind of your speed (the game's model shader)
    int    jerseyUntuck = 0;              // your rider's jersey: 0 tucked in (as the game has it), 1 untucked, 2 works loose as you lean forward and back
    double jerseyLooseMinutes = 5.0;      // 1..30 WORKS LOOSE: about how many minutes of riding until it's all the way out
    int    jerseyFit = 0;                 // untucked / works loose: 0 baggy (the jersey flow all over), 1 fitted (tight but for the loose hem)
    bool   supermanTrick = false;         // your rider does a superman in the air while the trick's button is held (tricks.h; 3rd person)
    bool   nacTrick = false;              // a nac-nac the same way, on a button of its own: the right leg over the back, the next time the left
    bool   AirTricks() const { return supermanTrick || nacTrick; }
    bool   tearOff = false;               // a press of its button: your rider pulls a tear-off off the goggles (tricks.h; 1st and 3rd person)
    double goggleDirt = 0.0;              // 0..1 with it on: dirt builds up on the screen as you ride, gone with the next tear-off (postfx kLensDirt)
    double goggleDirtMinutes = 2.0;       // 0.5..10 about how many minutes of riding until it's as dirty as it gets
    bool   shadowGround     = true;       // detailed shadows: the ground turned away from the sun is shaded (berm faces, slopes)
    double shadowSoftness   = 0.5;        // 0..1 detailed shadows' edges: 0 crisp, 1 soft (and the steps a
                                          // low sun leaves on a berm's face smoothed the most)
    bool   shadowBatch      = true;       // static objects' shadows drawn together (0: one at a time)
    bool   shadowCache      = true;       // the scenery's shadows kept, one cascade drawn anew a frame (0: all of it every frame)
    double shadowLength     = 6.0;        // m: how far a screen-space shadow can reach
    double headlight        = 0.8;        // 0..1 the bike's headlight (when the time of day makes it dark)
    double headlightBeamDeg = 22.0;       // the beam's half-angle
    double headlightForward = 0.55;       // m: the front plate, from the rider's eyes along the bike
    double headlightHeight  = -0.45;      // m: the same, up the bike (negative = below the eyes)
    double headlightAimDeg  = 0.0;        // where the beam's top edge is aimed, degrees above level (up: it
                                          // reaches further ahead; down: nearer)
    // WEATHER (postfx: the composite pass and the rainfall / snowfall passes). One at a time:
    int    weather          = 0;          // kWeatherNone, kWeatherRain (drops falling around you and splashing
                                          // on the ground, wet ground and bikes, puddles, a dark overcast sky;
                                          // the bike shader's wet shine, proc_hooks PaintWet) or kWeatherSnow
                                          // (snow on the ground, your ruts dig through it; an overcast sky) or
                                          // kWeatherAutumn (leaves falling, lying on the ground; the roost
                                          // leaves and sticks)
    double rainfall         = 0.6;        // 0..1 how hard it rains (the drops around you, the ripples in the
                                          // puddles, the haze in the distance); 0: wet, nothing falling
    double rainWind         = 0.15;       // 0..1 how hard the wind blows the rain sideways
    double wetness          = 0.75;       // 0..1 how wet everything looks: darker dirt, and the shine on the
                                          // ground, the bikes and the riders
    double puddles          = 0.5;        // 0..1 how much standing water: puddles on the flat ground, water in
                                          // the deepest ruts
    double rainReflections  = 0.8;        // 0..1 how strongly the puddles and wet surfaces reflect (the sky,
                                          // and what's on screen: bikes, trees, the track's banners)
    double rainSound        = 0.6;        // 0..1 how loud the rain sounds (0: silent; thunder.h), with how
                                          // hard it rains
    double waterSpray       = 0.6;        // 0..1 water your rear tire throws in the rain (0: none): a spray of
                                          // muddy drops and mist off the wet track (postfx Roost)
    double screenDrops      = 0.0;        // 0..1 water on the screen in the rain (0: none): blurry drops that
                                          // bead up and run down it (postfx kLensDrops)
    double lightning        = 0.0;        // 0..1 how often lightning strikes in the rain (0: never): a bolt in
                                          // the sky, the clouds and the ground lit by its flash (postfx)
    double lightningSound   = 0.7;        // 0..1 how loud a strike sounds (0: silent; thunder.h), heard as late
                                          // as the strike was far
    double snowAmount       = 0.75;       // 0..1 how much of the ground the snow covers: lower, patches with
                                          // the dirt between (steep faces bare first); 1: all of it white,
                                          // steep faces too (postfx Snow)
    double snowDepth        = 0.5;        // 0..1 how deep it lies (0: a dusting, 1: deep): the ruts dug deeper
                                          // through it, its patches' edges crisper (postfx Snow)
    double snowfall         = 0.5;        // 0..1 how heavily it falls (flakes around you, and the haze they make)
    double snowWind         = 0.2;        // 0..1 how hard the wind blows the falling snow
    double snowSound        = 0.6;        // 0..1 how loud the snowstorm sounds (0: silent; thunder.h): a
                                          // blizzard's wind, louder the more it snows and blows
    double snowTires        = 0.6;        // 0..1 how loud your tires sound in the snow (0: silent; thunder.h):
                                          // a crunch that plays louder and faster the faster you ride
    double leafAmount       = 0.6;        // 0..1 autumn: how many leaves lie on the ground (fewer in the ruts; postfx Leaves)
    double leafFall         = 0.4;        // 0..1 autumn: how many leaves fall around you (postfx DrawLeafFall)
    double leafWind         = 0.3;        // 0..1 autumn: how hard the wind blows the falling leaves
    double leafRoost        = 0.7;        // 0..1 autumn: how much of the roost's clods are leaves and sticks
    int    dirtTexture      = 0;          // the ground's texture: 0 default (Dirt detail's), 1 hardpack (more detail, further
                                          // out, lit more strongly, patches: postfx Dirt) - was the "Better dirt" toggle;
                                          // 2 woodchip, 3 rocky (hardpack's, with their own texture and fragments)
    int    headlightColor   = 0;          // the headlight's colour (every bike's): 0 white, 1 amber, 2 rainbow
    bool   headlightEveryBike = true;     // a headlight on every bike around you too, not just yours (found
                                          // by their wheels: lobby_wheels.h)
    bool   stadiumLights    = false;      // a track's light towers and stadium roof lights lit up (stadiumlights.h): a bright
                                          // glow at each of its light flares, and their light on the ground, bikes and riders
    double lightsGlow       = 1.0;        // 0..2 how bright the lights' glow is (postfx DrawLampGlow)
    double lightsGlowSize   = 1.0;        // 0.25..3 how big it is
    double lightsGround     = 1.0;        // 0..2 how strongly they light what's around them (postfx: the composite's StadiumLight)
    double lightsReach      = 45.0;       // m: how far their light carries (half as bright this far from a lamp)
    int    lightsColor      = 0;          // their colour: 0 the track's own (its flare pictures'), 1 warm, 2 cool white
    double ambientOcclusion = 0.5;        // 0..1
    double aoRadius         = 0.8;        // m
    double sunRays          = 0.35;       // 0..1
    double bloom            = 0.3;        // 0..1
    double bloomThreshold   = 0.7;        // linear brightness where bloom starts
    double exposure         = 0.0;        // EV
    double contrast         = 0.0;        // -0.5..0.5
    double saturation       = 0.0;        // -1..1
    double vignette         = 0.2;        // 0..1
    int    antiAliasing     = 1;          // 0 = off, 1 = FXAA, 2 = FXAA high quality
    double sharpen          = 0.25;       // 0..1
    double anisotropy       = 16.0;       // 1 = off
    bool   trilinear        = true;       // bilinear mipmapped textures blend between mip levels
    double textureLodBias   = 0.0;        // negative = sharper (can shimmer)
    double dirtDetail       = 0.6;        // 0..1 extra fine detail on the ground
    double dirtScale        = 1.0;        // size of the detail (2 = twice as big)
    double tireMarks        = 0.7;        // 0..1 grooves your tires leave in the dirt
    double markCacheSegs    = 40000.0;    // segments per wheel (10000..1000000) of your ruts kept
    bool   marksEveryBike   = false;      // tire marks from every bike in the lobby, not just yours (lobby_wheels.h)
                                          // in memory: how far back along your ride they come
                                          // back exactly as they were (the panel shows the memory
                                          // it costs: kMarkSegBytes each, both wheels)
    double markDepth        = 0.5;        // 0..1: how deep the ruts' floors read below the ground:
                                          // the map doubles as a height, and the mark's floor is
                                          // sampled where this pixel's ray reaches down into it,
                                          // so the near lip covers the floor and the far side
                                          // shows at low angles (0: flat on the ground)
    double tireDirt         = 0.6;        // 0..1 mud caked on your tires
    double bikeDirt         = 0.5;        // 0..1 mud and dust on your own bike's body (frame, plastics,
                                          // engine, swingarm, fork): your bike only, never other bikes
    double riderDirt        = 0.5;        // 0..1 mud and dust on your own rider's gear (boots and legs most, flecks
                                          // up the front, dusty gloves): your rider only, never anyone else's
    double roost            = 0.7;        // 0..1 the dirt your rear tire throws (dust and clods; most on the gas
                                          // and sliding through turns); 0 = off (postfx Roost)
    double roostDust        = 0.7;        // 0..1 how much fine dust there is in it (hangs in the air behind you)
    bool   roostEveryBike   = true;       // roost from every bike around you too (found by their wheels:
                                          // lobby_wheels.h), not just yours
    double motionBlur       = 0.0;        // 0..1 camera motion blur
    double panBlur          = 0.0;        // 0..1 a slow shutter following the rider: they stay sharp, everything behind them
                                          // streaks past (postfx's PanFrame); watching a replay or a race, not in first person
    bool   panBlurRiding    = false;      // and on your own rider in third person, riding
    double depthOfField     = 0.0;        // 0..1
    double dofFocus         = 0.0;        // m; 0 = auto-focus on the middle of the screen
    bool   dumpShaders      = false;      // writes the game's shader sources to MXS_REMASTERED_shaders\ (diagnostics)

    // [Other] quality of life
    bool   hidePitBoard     = false;      // hide the game's pit board while riding (shown with the game's menu)
    bool   hideGameSpeedo   = false;      // hide the game's own speedometer (tach + gear) while riding (same)
    bool   hideCursor       = false;      // hide the game's mouse cursor while riding (same)
    double brakeSqueal      = 0.0;        // 0..1 the brake squeal's loudness (brake.cpp; 0 = off): OTHER, SOUND MODS
    bool   dabIndicator     = false;      // bottom right: red standing, green while the game's Sit/Dab key sits you (dab.cpp)
    bool   gamerTags        = false;      // the riders' names over their heads (gamertags.h)
    double gamerTagDistance = 60.0;       // m: riders out to this far
    double gamerTagSize     = 1.0;        // 0.5..2: how big
    bool   gamerTagPlace    = true;       // each rider's place in the race in front of the name (standings.h)
    bool   lapTimer         = false;
    bool   racingFlags      = false;      // a yellow / white / checkered card at the side while a flagger waves one
    bool   standings        = false;  // the top ten of the race (standings.h); where: StandingsPlace
    int    standingsSkin    = 0;      // its look: 0 the default (see-through, no logos), 1 Monster Energy Supercross (broadcasts), 2 Top of the Moto Media
    int    standingsView    = 0;      // 0 DEFAULT (the top ten; pages), 1 RELATIVE (the riders round you, their gaps to you)
    int    standingsMenu    = 0;      // (only the menu's Standings row's name: OFF / DEFAULT / RELATIVE is standings + standingsView; never read)
    bool   standingsPages   = false;  // past 10 riders: the next 10 swipe in every 10 s, round to the first again
    bool   standingsPopups  = false;  // a card under the board for the holeshot and each new fastest lap
    bool   speedometer      = false;  // speed, gear and a rev bar (the revs and gear from the game's recording); where: SpeedometerPlace
    int    speedoUnits      = 0;      // its speed: 0 mph, 1 km/h
    int    seeThroughDepth  = 1;          // [Debug] SeeThroughDepth=0: see-through draws (trees, the crowd) aren't drawn
                                          // again for their own depth; 2: only those the game writes afresh every frame
                                          // (the crowd, trees' billboards) aren't - only to compare frame rates; trees and
                                          // decals may then look wrong (F9 reloads). 1: as always
    int    shadowView       = 0;          // [Debug] ShadowView: 0 off; 1 the detailed shadows' cascades tinted (red, green,
                                          // blue, yellow: sharpest to coarsest), the light on them; 2 only the ground turned
                                          // from the sun; 3 only the shadows things cast; 4 the light the two leave      // your laps timed from the track's own timing gates (laptimer.h); where: LapTimerPlace
    int    dabSticky        = 0;          // the indicator's Sticky Sit/Dab: 0 = as the game's config file says, 1 = off
                                          // (held), 2 = on (a press switches). The game writes its file only now and
                                          // then (not when the setting is changed), so it can say the old one.
    bool   fadeMenu         = true;       // fade this menu while a graphics setting is being adjusted
    double dirtSlide        = 0.6;        // 0..1 how loud your tires sliding on the dirt sound as you brake
                                          // (0: off; thunder.h, brake::Sliding)
    double windSound        = 0.5;        // 0..1 how loud the wind is as you ride, louder the faster (0: off; thunder.h)
    double menuOpacity      = 1.0;        // 0.2..1 how solid this menu is (all of it: panel, text, help)
    bool   fullscreenWindow = false;      // windowed mode: the window made borderless, covering its monitor
                                          // (a display choice: not part of the presets or DEFAULTS)
    int    menuColor        = 0xCE121A;   // this menu's main colour (0xRRGGBB; red) and its second, dark one
    int    menuDark         = 0x0E0E10;   // (black) - also the logo's flag and MXS. Display choices too.

    // [Other] sound mods: which engine sound packs are installed (see sound_packs.h). What's in the
    // game folder is what counts: read from it at startup, never from the ini, and not part of the
    // presets or DEFAULTS.
    bool   soundPack125     = false;
    bool   soundPack250     = false;
    bool   soundPack250f    = false;
    bool   soundPack450f    = false;
    bool   soundPack450fClear = false;    // the 450F's other pack: the limiter a little more muffled, the rest less
};

const Config& GetConfig();
Config& EditConfig();  // for the settings panel; changes apply from the next frame

// Remembers the path and loads it. A missing file just leaves the defaults in place.
void LoadConfig(const wchar_t* iniPath);
void ReloadConfig();
void SetEnabled(bool enabled);

// The shadow map's texels per side, from the Shadow resolution choice as it is now (a change in
// the menu applies straight away, without reloading the ini).
// How much your tires are coated (what the tire dirt's drawing does): the Tire dirt setting's mud, or
// in the snow, packed snow all over them whatever that's set to.
inline double TireCoat(const Config& c)
{
    return c.weather == kWeatherSnow ? 1.0 : c.tireDirt;
}

inline int ShadowMapSize(const Config& c)
{
    return 2048 << (c.shadowResolution < 0 ? 0 : c.shadowResolution > 2 ? 2 : c.shadowResolution);
}

// Writes Enabled, MenuKey and the camera tunables back to MXS_REMASTERED.ini (comments and other keys are kept).
bool SaveConfig();

// What the mod learnt about your bike, kept in the ini's [Learned] section between sessions
// (three numbers). Read returns false when the key isn't there.
bool ReadLearned(const char* key, double value[3]);
void WriteLearned(const char* key, const double value[3]);
void ForgetLearned(const char* key);
// The settings menu's size (its bottom right corner dragged), against its usual size: [Other]
// MenuSize, written as soon as a drag ends. Not part of the presets or DEFAULTS. 1 when not saved.
double ReadMenuSize();
void WriteMenuSize(double size);

// The lap timer's panel (Config::lapTimer): where it is (its top left, a share of the window's width
// and height), its size (1 the usual) and whether it's pinned (can't be dragged). Saved as it's moved.
struct LapTimerPlace {
    double x = 0.012, y = 0.16, size = 1.0;
    bool   pinned = false;
};
LapTimerPlace ReadLapTimerPlace();
void WriteLapTimerPlace(const LapTimerPlace& place);
// The standings' panel (Config::standings), the same way.
LapTimerPlace ReadStandingsPlace();
void WriteStandingsPlace(const LapTimerPlace& place);
// The racing flags' card (Config::racingFlags), the same way.
LapTimerPlace ReadFlagsPlace();
void WriteFlagsPlace(const LapTimerPlace& place);
LapTimerPlace ReadPopupsPlace();
void WritePopupsPlace(const LapTimerPlace& place);
// The speedometer's (Config::speedometer), the same way.
LapTimerPlace ReadSpeedometerPlace();
void WriteSpeedometerPlace(const LapTimerPlace& place);
// Puts the camera and graphics tunables back to their defaults; keys and detection settings are untouched.
void ResetTunables();

// Copies every setting the presets and DEFAULTS cover (the FIRST PERSON, GRAPHICS, REPLAY and OTHER
// tabs; not the keybinds or the detection settings).
void CopyTunables(const Config& from, Config& to);

// Presets: five whole sets of those settings to switch between. The live settings are always the
// active preset's. Switching keeps them with the preset they belong to and loads the other's (not
// written to the ini until SaveConfig, which writes them all). A preset never saved starts as a
// copy of the settings in use.
constexpr int kPresetCount = 5;
int  ActivePreset();
void SwitchPreset(int index);

// Each preset's name, as the menu shows it (yours to set: printable ASCII, up to kPresetNameMax
// characters; empty: its number). Kept apart from the settings: switching, DEFAULTS and loading a
// preset code never change it. In the ini's [Presets] (Name1 .. Name5), written by SaveConfig.
constexpr int kPresetNameMax = 16;
std::string PresetName(int index);         // as set ("" if never named)
std::string PresetLabel(int index);        // as shown: the name, or its number
void SetPresetName(int index, const std::string& name);

// Preset codes, to share settings as one line of text (on Discord): one for the first person tab and
// one for the graphics tab (tab: overlay's kTabs, 0 or 1; the other tabs are preferences, with none).
// "MXS-REMASTERED-CAM-" or "MXS-REMASTERED-GFX-" and that tab's settings that aren't at their defaults,
// packed. PresetCode gives the active preset's (as it is now, saved or not); LoadPresetCode finds a
// code anywhere in text (a whole message pasted is fine) and loads it into the active preset: every
// setting of its tab to the code's (its default where the code doesn't name it), every other tab's
// kept (not saved until SaveConfig).
bool HasPresetCode(int tab);
std::string PresetCode(int tab);
struct PresetCodeResult {
    enum Status { NotFound, Damaged, Newer, Loaded } status = NotFound;
    int tab = -1;      // the tab it's for
    int settings = 0;  // settings it set
    int unknown = 0;   // settings it names that this version doesn't have (left out)
};
PresetCodeResult LoadPresetCode(const char* text);

}  // namespace mxcam
