// tricks.h - freestyle tricks your rider does in the air (Config::supermanTrick, nacTrick): the pose maths alone.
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
    double footing[3] = {};                                 // across by the feet alone: the bars turned don't show in it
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

// The nac-nac: one boot off its peg and over the back of the bike, to hang off the other side with the hands on the bars and
// the other boot on its peg, looking back. side: 1 the right leg goes over (to the left), -1 the left. The rest as Superman's.
bool NacNac(const Bones& bones, const Skeleton& s, const Seat& seat, double amount, double home, double seconds, double side,
            float* position, float* rotation, HeadMove& head);

// Which way your bike's whipped, or about to be: its nose to the side of the way it's flying, and how it's laid over,
// which comes first. Fed once a frame. (The measures fitted on 4000 jumps of recorded races: a tenth to half a second
// after takeoff it has 9 of 10 whips the right way, and 1 in 25 the wrong one.)
struct Whip {
    static constexpr int kPast = 32;
    double past[kPast][3] = {};  // time, the nose's way off the flight's (degrees, + to the right), the lean (+ to the right)
    int    count = 0;
    double aside = 0, coming = 0;  // the nose's way off now; and what it's expected to come to
};
void StepWhip(Whip& w, double now, const Seat& seat, const double velocity[3], double unitsPerMetre);
// 1: the nose to the right, the back wheel out to the left; -1 the other way; 0 straight.
int WhipWay(const Whip& w);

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

// Whether your bike's off the ground, for the tricks: what the rider's own movement says (rolling: no free fall in it),
// checked against how high the wheels are. Your rider's lean in the air reads as a landing for a tenth of a second at a
// time, and each of those ended the trick, metres up: with the wheels high that's only believed once it lasts.
struct Flight {
    double doubt = 1e9;  // how long it's said "rolling" with the wheels high (s)
    bool   air = false;
};
constexpr double kHighUp = 1.0;          // the wheels this far over the ground (m): not rolling on it
constexpr double kBelieveRolling = 0.4;  // ...unless it's said so for this long (a bridge, a ramp the heightmap hasn't got)
constexpr double kBelieveUnknown = 0.15; // the same with no heightmap to tell the height by
bool StepFlight(Flight& f, double dt, bool rolling, bool heightKnown, double height);

// ---- The goggles' tear-off (Config::tearOff) ----
// The left hand off the bar, up to the tab at the goggles' left end, a pull out to the side and a flick: a sheet of
// clear film comes off and flies. The right hand stays on the throttle, the body where the game has it.

// The helmet, or the eye in first person: a point x of it (feet, as the game's helmets are modelled: x to the right,
// y up, looking at -z, off the base of the neck) is at r x + at. r by row, a rotation.
struct HeadPose { double at[3] = {}; double r[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 }; };
// Where a rider's helmet about is, going by its torso and the bike: until the helmet's own draw has been seen.
bool GuessHead(const Bones& bones, const Skeleton& s, const Seat& seat, HeadPose& out);

struct Tear {
    double time = -1;      // seconds in (negative: none)
    double share = 1;      // how much of it is shown: 1, gone in a moment if the rider comes off the bike
    bool   spent = false;  // the button's press used up: let go before another
    double pinch[3] = { -1.36, -0.06, -0.03 };  // where the thumb and index finger meet, off the elbow at rest (feet: fingers::Pinch)
};
constexpr double kTearGrab    = 0.46;   // the hand's at the tab
constexpr double kTearPull    = 0.55;   // and pulls
constexpr double kTearLetGo   = 0.70;   // the film's let go
constexpr double kTearBack    = 1.48;   // the hand's on the bar again (over it, and down on it)
constexpr double kTearSeconds = 1.72;   // and the body has settled
// Stepped once a frame. held: its button. can: your rider's on its bike, and not in another trick. True: one's on.
bool StepTear(Tear& t, double dt, bool held, bool can);

// Puts the tear-off into position and rotation, which hold the game's pose (or ours). firstPerson: head is the eye,
// the hand comes up where it's seen. hand: where the film's held. head's move: the helmet's, as the superman's.
bool TearOff(const Bones& bones, const Skeleton& s, const Seat& seat, const HeadPose& head, bool firstPerson, const Tear& tear,
             float* position, float* rotation, HeadMove& move, double hand[3]);

// The sheet of film: a strip of points, pulled along by the hand, then loose in the air. World, game units.
struct Film {
    static constexpr int kPoints = 9;
    double at[kPoints][3] = {}, velocity[kPoints][3] = {};
    double wide[3] = { 0, 1, 0 };  // across the strip at its held end
    double age = -1;               // seconds since it was let go (negative: in the hand)
    double step = 0;               // between two of its points
    double seed = 0;
    double hand[3] = {};
    double flick[3] = {};          // the push it's let go with
    double down = 0;               // seconds it has lain on the ground
    bool   live = false;
};
constexpr double kFilmSeconds = 5.0;   // loose this long, gone by then
// That head, moved as TearOff moves it: where the film comes off.
HeadPose Moved(const HeadPose& head, const HeadMove& move);
// Off the goggles' lens, the hand at its left end. velocity: the bike's.
void StartFilm(Film& f, const HeadPose& head, bool firstPerson, double unit, const double hand[3], const double velocity[3], double seed);
// hand: where the hand is now, or null: let go. ground: the height of the ground under it (very low: not known).
void StepFilm(Film& f, double dt, const double* hand, double unitsPerMetre, double ground);
// The strip's two edges at each of its points: at[i] + and - half[i].
void FilmEdges(const Film& f, double half[Film::kPoints][3]);

}  // namespace tricks
}  // namespace mxcam
