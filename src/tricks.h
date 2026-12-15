// tricks.h - freestyle tricks your rider does in the air (Config::supermanTrick): the pose maths alone.
//
// The game sends its riders' bones through OpenGL every frame (v = R (p - c) + t, blended by weight). A trick
// is another set of them for your own rider's draws, worked out from the game's: the hands go from the bars to the
// back of the seat, the body swings out behind the bike and back. proc_hooks.cpp finds your rider and uploads
// them; nothing here touches OpenGL or the game. Only a picture: the game still rides you sat on the bike.
#pragma once

namespace mxcam {
namespace tricks {

constexpr int kMaxBones = 32;

// A rider's bones as the game sends them (GL's layout: a rotation's 9 values by column, or by row if transposed).
struct Bones {
    int          count = 0;
    const float* centre = nullptr;    // count x 3: each bone's joint at rest (arms straight out, legs down, forward -z)
    const float* position = nullptr;  // count x 3: where the joint is
    const float* rotation = nullptr;  // count x 9
    bool         transposed = false;
};

// Which bone is which (left, right).
struct Skeleton {
    int torso = -1, shoulder[2] = { -1, -1 }, elbow[2] = { -1, -1 }, hip[2] = { -1, -1 }, knee[2] = { -1, -1 };
};
bool Find(const Bones& bones, Skeleton& out);

// Where the rider is on the bike, from its own hands and feet (they're on the grips and the pegs).
struct Seat {
    double grips[3] = {}, pegs[3] = {};                     // the middles between them
    double forward[3] = {}, up[3] = {}, across[3] = {};     // the bike's own (across: to the rider's right)
    double reach = 0;                                       // the pegs to the grips, in upper arms' lengths (about 3 on the bike)
    bool   onBike = false;                                  // both as far apart as they are on a bike (not thrown off it)
};
bool FindSeat(const Bones& bones, const Skeleton& s, Seat& out);

// How the head moved with it: a point x of the helmet goes to R (x - from) + to (R by row).
struct HeadMove {
    double r[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    double from[3] = {}, to[3] = {};
    double middle[3] = {};  // the middle of the head, as the game has it (to know the helmet's draws by)
};

// The superman (a seat grab): hands on the sides of the seat's back, the body out behind the bike, boots high. amount 0 (the game's own pose, exactly)
// to 1. home: 0 on the way out, 1 on the way back, which moves in a way of its own (the parts of the body one after
// another). seconds: since the trick began (the legs kick a little while they're out). position and rotation: count x 3 and count x 9, in the game's layout.
bool Superman(const Bones& bones, const Skeleton& s, const Seat& seat, double amount, double home, double seconds,
              float* position, float* rotation, HeadMove& head);

// How far into the trick, stepped once a frame. held: the trick's button. airLeft: seconds until the bike lands
// (negative: not in the air). Only starts with time for it, and is back on the bike before landing, held or not.
struct Timing {
    double amount = 0;      // 0..1 (Superman eases each part of the body over its own stretch of it)
    double rate = 0;        // how fast it's changing (a second): never changed at once, so turning back halfway is smooth
    double pace = 1;        // this trick's times against the ones below: less on a jump too short for them
    double home = 0;        // 0..1: on the way back (Superman's home), going over to it as it turns back
    double seconds = 0;     // since it began (Superman's seconds)
    bool   going = false;   // swinging out or held out (false: on the way back, or sat)
    bool   spent = false;   // the button's press used up: let go before another
};
// (0.60 and 0.50 at first: "a little too fast, especially when the rider returns to the seat".)
constexpr double kOutSeconds  = 0.80;   // swinging out
constexpr double kBackSeconds = 1.00;   // and back
constexpr double kLeastPace   = 0.62;   // on a short jump, at most this much quicker
constexpr double kTurnSeconds = 0.16;   // from standing still to full speed
constexpr double kLandSpare   = 0.12;   // sat again this long before the wheels touch
constexpr double kLeastAir    = 0.85;   // no trick started with less air than this left
double Step(Timing& t, double dt, bool held, double airLeft);

}  // namespace tricks
}  // namespace mxcam
