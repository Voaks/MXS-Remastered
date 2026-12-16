// tricks.cpp - see tricks.h.
#include "tricks.h"

#include <algorithm>
#include <cmath>

namespace mxcam {
namespace tricks {
namespace {

constexpr double kPi = 3.14159265358979;

struct V3 { double x = 0, y = 0, z = 0; };
V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
V3 operator*(V3 a, double s) { return { a.x * s, a.y * s, a.z * s }; }
double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
double Length(V3 a) { return std::sqrt(Dot(a, a)); }
V3 Unit(V3 a, V3 otherwise = { 0, 1, 0 })
{
    const double l = Length(a);
    return l > 1e-9 ? a * (1.0 / l) : otherwise;
}
V3 Mix(V3 a, V3 b, double t) { return a + (b - a) * t; }
double Mix(double a, double b, double t) { return a + (b - a) * t; }
double Clamp01(double t) { return std::min(1.0, std::max(0.0, t)); }
double Smooth(double t) { t = Clamp01(t); return t * t * (3.0 - 2.0 * t); }
// Up from 0 at a to 1 halfway and back to 0 at b, easing at both ends.
double Swell(double t, double a, double b) { const double s = std::sin(kPi * Clamp01((t - a) / (b - a))); return s * s; }

// A rotation by its columns: where x, y and z go.
struct M3 { V3 x{ 1, 0, 0 }, y{ 0, 1, 0 }, z{ 0, 0, 1 }; };
V3 operator*(const M3& m, V3 v) { return m.x * v.x + m.y * v.y + m.z * v.z; }
M3 operator*(const M3& a, const M3& b) { return { a * b.x, a * b.y, a * b.z }; }
M3 Transpose(const M3& m) { return { { m.x.x, m.y.x, m.z.x }, { m.x.y, m.y.y, m.z.y }, { m.x.z, m.y.z, m.z.z } }; }

M3 Turn(V3 axis, double angle)
{
    const V3 a = Unit(axis);
    const double c = std::cos(angle), s = std::sin(angle);
    const auto Of = [&](V3 v) { return v * c + Cross(a, v) * s + a * (Dot(a, v) * (1.0 - c)); };
    return { Of({ 1, 0, 0 }), Of({ 0, 1, 0 }), Of({ 0, 0, 1 }) };
}

// The shortest turn taking direction a to direction b.
M3 TurnTo(V3 a, V3 b)
{
    a = Unit(a);
    b = Unit(b);
    V3 axis = Cross(a, b);
    const double s = Length(axis), c = Dot(a, b);
    if (s < 1e-9) {
        if (c > 0)
            return {};
        axis = Cross(a, std::fabs(a.x) < 0.9 ? V3{ 1, 0, 0 } : V3{ 0, 1, 0 });
        return Turn(axis, kPi);
    }
    return Turn(axis, std::atan2(s, c));
}

// The turn from identity to m, only part of the way (0..1).
M3 Part(const M3& m, double part)
{
    const double c = std::min(1.0, std::max(-1.0, (m.x.x + m.y.y + m.z.z - 1.0) * 0.5));
    const double angle = std::acos(c);
    if (angle < 1e-6)
        return {};
    V3 axis{ m.y.z - m.z.y, m.z.x - m.x.z, m.x.y - m.y.x };
    if (Length(axis) < 1e-6) {  // half a turn: its axis from the diagonal
        const V3 d{ std::sqrt(std::max(0.0, (m.x.x + 1.0) * 0.5)), std::sqrt(std::max(0.0, (m.y.y + 1.0) * 0.5)),
                    std::sqrt(std::max(0.0, (m.z.z + 1.0) * 0.5)) };
        axis = d;
        if (d.x >= d.y && d.x >= d.z)
            axis = { d.x, m.x.y < 0 ? -d.y : d.y, m.x.z < 0 ? -d.z : d.z };
        else if (d.y >= d.z)
            axis = { m.x.y < 0 ? -d.x : d.x, d.y, m.y.z < 0 ? -d.z : d.z };
        else
            axis = { m.x.z < 0 ? -d.x : d.x, m.y.z < 0 ? -d.y : d.y, d.z };
    }
    return Turn(axis, angle * part);
}
M3 Between(const M3& a, const M3& b, double t) { return Part(b * Transpose(a), t) * a; }

V3 At(const float* p, int bone) { return { p[bone * 3], p[bone * 3 + 1], p[bone * 3 + 2] }; }
M3 RotationOf(const Bones& b, int bone)
{
    const float* r = b.rotation + bone * 9;
    const M3 m{ { r[0], r[1], r[2] }, { r[3], r[4], r[5] }, { r[6], r[7], r[8] } };
    return b.transposed ? Transpose(m) : m;
}
void Put(V3 v, double out[3]) { out[0] = v.x; out[1] = v.y; out[2] = v.z; }
V3 Get(const double v[3]) { return { v[0], v[1], v[2] }; }

// The rest pose's own measures (the stock rider's, as its gear is modelled: in shoulder-to-elbow lengths, so
// another scale works too): the palm past the elbow along the arm, the sole's middle under the knee, the base of
// the neck over the shoulders, the head's middle over that.
constexpr double kPalmPastElbow = 1.31, kSoleUnderKnee = 1.83, kNeckOverShoulders = 0.36, kHeadOverNeck = 0.8;
// The pegs to the grips on the bike: this far forward of straight up (a 450's: 2.5 ft up, 1.2 ft forward).
constexpr double kBarsAheadDeg = 25.0;
// Where the hands take the seat, from the pegs (a 450's, in the same lengths): either side of its back half, just
// under its top edge - 1.7 ft up, 0.95 ft back, 0.36 ft out from the middle.
// How much wider each leg goes round the bike (degrees at the hip; the boot's last way to its peg in arms' lengths).
// Measured on that 450's own panels and exhaust with the rider's mesh: no part of a leg in the bike.
constexpr double kRoundOut = 12.0, kRoundBackRight = 24.0, kRoundBackLeft = 8.0, kBootRight = 0.45, kBootLeft = 0.2;
constexpr double kSeatUp = 1.86, kSeatBack = 1.06, kSeatOut = 0.40;

struct Rest {
    double arm = 0;                    // the shoulder to the elbow
    V3     palm[2], sole[2], neck;     // at rest
};
Rest RestOf(const Bones& b, const Skeleton& s)
{
    Rest r;
    for (int i = 0; i < 2; ++i)
        r.arm += 0.5 * Length(At(b.centre, s.elbow[i]) - At(b.centre, s.shoulder[i]));
    for (int i = 0; i < 2; ++i) {
        const V3 elbow = At(b.centre, s.elbow[i]);
        r.palm[i] = elbow + Unit(elbow - At(b.centre, s.shoulder[i])) * (kPalmPastElbow * r.arm);
        r.sole[i] = At(b.centre, s.knee[i]) + V3{ 0, -1, 0 } * (kSoleUnderKnee * r.arm);
    }
    r.neck = (At(b.centre, s.shoulder[0]) + At(b.centre, s.shoulder[1])) * 0.5 + V3{ 0, 1, 0 } * (kNeckOverShoulders * r.arm);
    r.neck.x = At(b.centre, s.torso).x;
    return r;
}
V3 Carried(const Bones& b, int bone, V3 rest) { return RotationOf(b, bone) * (rest - At(b.centre, bone)) + At(b.position, bone); }
// A bone's place and turn into a pose, in the game's layout.
void StoreBone(const Bones& b, float* position, float* rotation, int bone, const M3& r, V3 at)
{
    position[bone * 3] = static_cast<float>(at.x);
    position[bone * 3 + 1] = static_cast<float>(at.y);
    position[bone * 3 + 2] = static_cast<float>(at.z);
    const M3 m = b.transposed ? Transpose(r) : r;
    const V3 columns[3] = { m.x, m.y, m.z };
    for (int c = 0; c < 3; ++c) {
        rotation[bone * 9 + c * 3] = static_cast<float>(columns[c].x);
        rotation[bone * 9 + c * 3 + 1] = static_cast<float>(columns[c].y);
        rotation[bone * 9 + c * 3 + 2] = static_cast<float>(columns[c].z);
    }
}

}  // namespace

bool Find(const Bones& b, Skeleton& out)
{
    out = Skeleton{};
    if (b.count < 9 || b.count > kMaxBones || !b.centre || !b.position || !b.rotation)
        return false;
    double span = 0;
    for (int i = 0; i < b.count; ++i)
        span = std::max(span, std::fabs(static_cast<double>(b.centre[i * 3])));
    if (span < 1e-3)
        return false;
    for (int i = 0; i < b.count; ++i)
        if (std::fabs(b.centre[i * 3]) <= 0.05 * span && (out.torso < 0 || b.centre[i * 3 + 1] > b.centre[out.torso * 3 + 1]))
            out.torso = i;
    if (out.torso < 0)
        return false;
    const V3 middle = At(b.centre, out.torso);
    for (int side = 0; side < 2; ++side) {
        int limb[kMaxBones], n = 0;
        for (int i = 0; i < b.count; ++i) {
            const float x = b.centre[i * 3];
            if (side ? x > 0.05 * span : x < -0.05 * span)
                limb[n++] = i;
        }
        if (n != 4)
            return false;
        std::sort(limb, limb + 4, [&](int p, int q) { return b.centre[p * 3 + 1] > b.centre[q * 3 + 1]; });
        const auto Out = [&](int i) { return std::fabs(b.centre[i * 3]); };
        out.shoulder[side] = Out(limb[0]) <= Out(limb[1]) ? limb[0] : limb[1];
        out.elbow[side] = out.shoulder[side] == limb[0] ? limb[1] : limb[0];
        out.hip[side] = Length(At(b.centre, limb[2]) - middle) <= Length(At(b.centre, limb[3]) - middle) ? limb[2] : limb[3];
        out.knee[side] = out.hip[side] == limb[2] ? limb[3] : limb[2];
        if (!(b.centre[out.hip[side] * 3 + 1] > b.centre[out.knee[side] * 3 + 1] &&
              b.centre[out.shoulder[side] * 3 + 1] > b.centre[out.hip[side] * 3 + 1] && Out(out.elbow[side]) > Out(out.shoulder[side])))
            return false;
    }
    return true;
}

bool FindSeat(const Bones& b, const Skeleton& s, Seat& out)
{
    out = Seat{};
    const Rest rest = RestOf(b, s);
    if (rest.arm < 1e-4)
        return false;
    V3 palm[2], sole[2];
    for (int i = 0; i < 2; ++i) {
        palm[i] = Carried(b, s.elbow[i], rest.palm[i]);
        sole[i] = Carried(b, s.knee[i], rest.sole[i]);
    }
    const V3 grips = (palm[0] + palm[1]) * 0.5, pegs = (sole[0] + sole[1]) * 0.5, rise = grips - pegs;
    // Across: the feet on the pegs and the hands on the bars, both (the bars turn, so the feet count for more).
    const V3 wide = Unit(sole[1] - sole[0]) * 2.0 + Unit(palm[1] - palm[0]);
    const V3 up0 = Unit(rise);
    V3 across = wide - up0 * Dot(wide, up0);
    const double apart = Length(rise) / rest.arm;
    if (Length(across) < 0.5)
        return false;
    across = Unit(across);
    // The bars are ahead of straight up from the pegs by kBarsAheadDeg: back by that is the bike's up.
    const M3 back = Turn(across, kBarsAheadDeg * kPi / 180.0);
    const V3 up = back * up0, forward = Cross(up, across);
    Put(grips, out.grips);
    Put(pegs, out.pegs);
    Put(forward, out.forward);
    Put(up, out.up);
    Put(across, out.across);
    const V3 feet = sole[1] - sole[0];
    Put(Unit(feet - up * Dot(feet, up), across), out.footing);
    out.reach = apart;
    out.onBike = apart > 2.2 && apart < 4.2 && Length(palm[1] - palm[0]) > 1.2 * rest.arm && Length(palm[1] - palm[0]) < 3.6 * rest.arm;
    return true;
}

bool Superman(const Bones& b, const Skeleton& s, const Seat& seat, double amount, double home, double seconds,
              float* position, float* rotation, HeadMove& head)
{
    head = HeadMove{};
    std::copy(b.position, b.position + b.count * 3, position);
    std::copy(b.rotation, b.rotation + b.count * 9, rotation);
    const Rest rest = RestOf(b, s);
    if (rest.arm < 1e-4)
        return false;
    Put(Carried(b, s.torso, rest.neck + V3{ 0, 1, 0 } * (kHeadOverNeck * rest.arm)), head.middle);
    if (amount <= 0.0)
        return true;
    const V3 forward = Get(seat.forward), up = Get(seat.up), across = Get(seat.across), pegs = Get(seat.pegs);
    const double arm = rest.arm, fore = kPalmPastElbow * arm, full = arm + fore;
    // The hands go from the bars to the seat one after the other, the body leaves the bike with them; the legs trail
    // it out, and lead it back down.
    // (Both ways on one curve, the way back looked stiff: everything set off and stopped together. Back, they go one
    // after another, as a rider does it: the knees tuck and lead, the hips swing in over the seat, the chest comes
    // up last, a hand at a time reaches for the bars with the shoulder behind it; the boots find the pegs and the
    // knees take it up, a dip and a rise.)
    home = Smooth(home);
    const double body = Smooth((amount - 0.05) / 0.95), body0 = Smooth(amount / 0.25);
    const double turnIn = body + (Smooth(amount / 0.86) - body) * home;  // (the torso's turn: behind the hips, back)
    const double legsOut = Smooth((amount - 0.12) / 0.88), legs = legsOut + (Smooth((amount - 0.20) / 0.80) - legsOut) * home;
    // Out there the legs aren't held still: the left one higher, both swung up a little as they get there, then a
    // slow scissor kick, the knees a moment behind; the hips give with it. (Degrees.)
    const double loose = legs * legs, beat = 2.0 * kPi * 0.95;
    const double whip = 6.0 * std::cos(beat * (seconds - 0.85)), kick = 5.0 * std::sin(beat * (seconds - 0.62)),
                 kneeKick = 9.0 * std::sin(beat * (seconds - 0.62) - 0.9), roll = 3.5 * std::sin(beat * (seconds - 0.62) - 0.4);
    const double onPegs = home * (1.0 - Smooth((amount - 0.10) / 0.26));   // the boots on the pegs again
    const double dip = home * Swell(amount, 0.0, 0.42), twist = home * Swell(amount, 0.12, 0.92);
    const auto Back = [&](double degrees) {  // a direction behind the bike, this much above level (the bike's)
        const double a = degrees * kPi / 180.0;
        return forward * -std::cos(a) + up * std::sin(a);
    };

    // ---- The hands: off the bars, round the outside of the knees, onto the sides of the seat.
    const V3 seatMid = pegs + up * (kSeatUp * arm) - forward * (kSeatBack * arm);
    V3 palm[2], palmWas[2];
    double hold[2];  // how far to the seat each is
    for (int i = 0; i < 2; ++i) {
        const double side = i ? 1.0 : -1.0;
        hold[i] = Smooth((amount - (i ? 0.12 + 0.06 * home : 0.02)) / 0.62);
        palmWas[i] = Carried(b, s.elbow[i], rest.palm[i]);
        palm[i] = Mix(palmWas[i], seatMid + across * (side * kSeatOut * arm), hold[i]) +
                  (across * (side * 0.55) + up * 0.45) * (std::sin(kPi * hold[i]) * arm * (1.0 + 0.25 * home));
    }

    // ---- The torso: from the shoulders back, near level, chest down, the arms up and back from the seat.
    const V3 torsoC = At(b.centre, s.torso), torsoT = At(b.position, s.torso);
    const V3 shouldersC = (At(b.centre, s.shoulder[0]) + At(b.centre, s.shoulder[1])) * 0.5;
    const M3 torsoR = RotationOf(b, s.torso);
    const V3 spine = Back(7.0) * -1.0;                   // the hips to the shoulders
    const M3 torsoTarget{ across, spine, Cross(across, spine) };  // (chest down: at rest it faces -z)
    const double half = 0.5 * Length(At(b.centre, s.shoulder[1]) - At(b.centre, s.shoulder[0]));
    const double sideways = kSeatOut * arm - half, reach = std::sqrt(std::max(0.2 * full * full, 0.96 * 0.96 * full * full - sideways * sideways));
    const V3 shoulders = seatMid + Back(42.0) * reach;
    const V3 hipsTarget = shoulders - torsoTarget * (shouldersC - torsoC);
    // (Back: the shoulder of the hand that goes first ahead, the chest up past how it rides and down again.)
    const M3 newTorsoR = Turn(up, 13.0 * kPi / 180.0 * twist) * Turn(forward, 3.0 * kPi / 180.0 * twist) *
                         Turn(across, home * kPi / 180.0 * (9.0 * Swell(amount, 0.10, 0.60) - 7.0 * Swell(amount, 0.0, 0.34))) *
                         Turn(forward, roll * loose * kPi / 180.0) * Between(torsoR, torsoTarget, turnIn);
    // (On the way: up over the seat before it's back, so it clears it.)
    V3 newTorsoT = Mix(torsoT, hipsTarget, body) + up * (std::sin(kPi * body) * (0.45 + 0.15 * home) * arm) -
                  up * (0.42 * arm * dip) - forward * (0.10 * arm * dip) - across * (0.06 * arm * twist);

    // The body no further off than the arms reach.
    const auto Shoulder = [&](int i) { return newTorsoR * (At(b.centre, s.shoulder[i]) - torsoC) + newTorsoT; };
    // (As the game has them they may be stretched a hair further than these measures: that much is let be.)
    double most[2];
    for (int i = 0; i < 2; ++i)
        most[i] = std::max(0.985 * full, std::min(1.1 * full, (1.0 - body) * Length(palmWas[i] - At(b.position, s.shoulder[i]))));
    // (First gently, from well before an arm's straight - a fifth of it: brought up short at its very end it was
    // a jolt through the whole body, and the arm snapped straight. Then what's left, if anything.)
    {
        const double give = 0.2 * full * body0;
        V3 pull;
        for (int i = 0; i < 2 && give > 1e-6; ++i) {
            const V3 to = palm[i] - Shoulder(i);
            const double away = Length(to), over = std::min(2.0 * give, std::max(0.0, away - (most[i] - give)));
            pull = pull + Unit(to) * (over * over / (4.0 * give) + std::max(0.0, away - (most[i] + give)));
        }
        newTorsoT = newTorsoT + pull;
    }
    for (int pass = 0; pass < 12; ++pass)
        for (int i = 0; i < 2; ++i) {
            const V3 to = palm[i] - Shoulder(i);
            const double away = Length(to);
            if (away > most[i])
                newTorsoT = newTorsoT + to * ((away - most[i]) / away);
        }

    const auto Store = [&](int bone, const M3& r, V3 t) { StoreBone(b, position, rotation, bone, r, t); };
    Store(s.torso, newTorsoR, newTorsoT);

    for (int i = 0; i < 2; ++i) {
        const double side = i ? 1.0 : -1.0;
        // ---- An arm: from the shoulder to the hand, the elbow where the two lengths leave it: on the game's own
        // side of that line to start with, out and a little back once on the seat.
        const int upper = s.shoulder[i], lower = s.elbow[i];
        const V3 upperC = At(b.centre, upper);
        const V3 oldShoulder = At(b.position, upper), oldElbow = At(b.position, lower);
        // (Where the game's own shoulder sits off its torso bone's, carried along: none of it jumps at the start.)
        const V3 slip = oldShoulder - (torsoR * (upperC - torsoC) + torsoT);
        const V3 newShoulder = Shoulder(i) + newTorsoR * (Transpose(torsoR) * slip) * (1.0 - body);
        const V3 line = palm[i] - newShoulder, along = Unit(line);
        const double d = std::min(Length(line), 0.9995 * (arm + fore));
        const double a = (d * d + arm * arm - fore * fore) / (2.0 * d), h = std::sqrt(std::max(0.0, arm * arm - a * a));
        const V3 oldAlong = Unit(palmWas[i] - oldShoulder);
        V3 oldBend = (oldElbow - oldShoulder) - oldAlong * Dot(oldElbow - oldShoulder, oldAlong);
        const V3 out = across * side - forward * 0.3;
        oldBend = Unit(oldBend, Unit(out));
        V3 bend = Mix(oldBend, Unit(out), body);
        bend = Unit(bend - along * Dot(bend, along), Unit(out));
        const V3 newElbow = newShoulder + along * a + bend * h;
        const M3 upperR = RotationOf(b, upper), lowerR = RotationOf(b, lower);
        // (Each turned the shortest way from how the game has it.)
        Store(upper, TurnTo(oldElbow - oldShoulder, newElbow - newShoulder) * upperR, newShoulder);
        // The hand: rolled about the forearm from how it held the bar, the palm to the seat's side.
        const V3 forearm = Unit(palm[i] - newElbow);
        const M3 reached = TurnTo(palmWas[i] - oldElbow, palm[i] - newElbow) * lowerR;
        const V3 faces = reached * V3{ 0, -1, 0 }, wanted = across * -side - up * 0.35;  // (at rest the palm is down)
        const V3 from = Unit(faces - forearm * Dot(faces, forearm)), to = Unit(wanted - forearm * Dot(wanted, forearm), from);
        const double roll = std::atan2(Dot(Cross(from, to), forearm), Dot(from, to));
        Store(lower, Turn(forearm, roll * hold[i]) * reached, newElbow);

        // ---- A leg: out behind and up, the back arched, the knees bent: the boots high over the fender.
        const int thigh = s.hip[i], shin = s.knee[i];
        const V3 thighC = At(b.centre, thigh), shinC = At(b.centre, shin);
        const M3 toTorso = Transpose(torsoR);
        const M3 thighWas = toTorso * RotationOf(b, thigh), shinWas = Transpose(RotationOf(b, thigh)) * RotationOf(b, shin);
        // (In the torso's own axes, x across and z out of the back: the leg swung back, and apart.)
        // (Wider on the way: round the seat, the side panels and the exhaust. Back, the right one more: the body's
        // twist brings that hip in, and the leg went through the bike.)
        const double round = (1.0 - home) * kRoundOut * Swell(amount, 0.04, 0.60) +
                             home * (i ? kRoundBackRight : kRoundBackLeft) * Swell(amount, 0.0, 0.66);
        const double apart = (6.0 + 20.0 * std::sin(kPi * legs)) * kPi / 180.0;
        const M3 thighOut = Turn({ 0, 0, 1 }, side * apart) * Turn({ 1, 0, 0 }, -(26.0 + loose * (whip - side * (9.0 + kick))) * kPi / 180.0);
        const M3 shinOut = Turn({ 1, 0, 0 }, -((i ? 26.0 : 44.0) - loose * side * kneeKick) * kPi / 180.0);
        // (Back: the knees drawn up under the body on the way, one a little ahead of the other.)
        const double tuck = home * Swell(amount, i ? 0.22 : 0.16, i ? 1.0 : 0.94) * kPi / 180.0;
        M3 thighR = Turn(forward, -side * round * kPi / 180.0) * newTorsoR * Turn({ 1, 0, 0 }, 30.0 * tuck) * Between(thighWas, thighOut, legs);
        M3 shinR = thighR * Turn({ 1, 0, 0 }, -42.0 * tuck) * Between(shinWas, shinOut, legs);
        const V3 hipSlip = At(b.position, thigh) - (torsoR * (thighC - torsoC) + torsoT);
        const V3 newHip = newTorsoR * (thighC - torsoC) + newTorsoT + newTorsoR * (toTorso * hipSlip) * (1.0 - legs);
        V3 newKnee = thighR * (shinC - thighC) + newHip;
        if (onPegs > 0.0) {
            // The boot to its peg, the knee bent as much as that takes, on the side the game has it: the hips can
            // still move over it.
            const V3 hipWas = At(b.position, thigh), kneeWas = At(b.position, shin), peg = Carried(b, shin, rest.sole[i]);
            const V3 boot = Mix(shinR * (rest.sole[i] - shinC) + newKnee, peg, onPegs) +
                            across * (side * home * (i ? kBootRight : kBootLeft) * arm * Swell(amount, 0.0, 0.44));
            const double upperLeg = Length(kneeWas - hipWas), lowerLeg = Length(peg - kneeWas), longest = upperLeg + lowerLeg;
            const V3 line = boot - newHip, along = Unit(line);
            // (Never quite straight: eased off from a tenth before it, as the arms are.)
            double d = Length(line);
            const double give = 0.05 * longest, most1 = std::max(0.99 * longest, std::min(longest, Length(peg - hipWas)));
            const double over = std::min(2.0 * give, std::max(0.0, d - (most1 - give)));
            d = std::min(d, 0.9999 * longest) - (d >= most1 + give ? d - most1 : over * over / (4.0 * give)) * Smooth(amount / 0.1);
            d = std::min(0.9999 * longest, std::max(std::fabs(upperLeg - lowerLeg) * 1.01, d));
            const double a = (d * d + upperLeg * upperLeg - lowerLeg * lowerLeg) / (2.0 * d);
            const double h = std::sqrt(std::max(0.0, upperLeg * upperLeg - a * a));
            const V3 wasAlong = Unit(peg - hipWas);
            const V3 wasBend = Unit((kneeWas - hipWas) - wasAlong * Dot(kneeWas - hipWas, wasAlong), forward);
            const V3 bend = Unit(wasBend - along * Dot(wasBend, along), forward);
            const V3 knee = newHip + along * a + bend * h, ankle = newHip + along * d;
            const M3 thighPeg = TurnTo(kneeWas - hipWas, knee - newHip) * RotationOf(b, thigh);
            const M3 shinPeg = TurnTo(peg - kneeWas, ankle - knee) * RotationOf(b, shin);
            thighR = Between(thighR, thighPeg, onPegs);
            shinR = Between(shinR, shinPeg, onPegs);
            newKnee = thighR * (shinC - thighC) + newHip;
        }
        Store(thigh, thighR, newHip);
        Store(shin, shinR, newKnee);
    }

    // ---- The head: it goes with the neck, and looks on ahead as it was - only part of the body's turn.
    const V3 neckWas = torsoR * (rest.neck - torsoC) + torsoT, neckNow = newTorsoR * (rest.neck - torsoC) + newTorsoT;
    // (Back: a look down at the bars as the hands go to them.)
    const M3 turned = Turn(across, -9.0 * kPi / 180.0 * home * Swell(amount, 0.08, 0.80)) * Part(newTorsoR * Transpose(torsoR), 0.3);
    const double r[9] = { turned.x.x, turned.y.x, turned.z.x, turned.x.y, turned.y.y, turned.z.y, turned.x.z, turned.y.z, turned.z.z };
    std::copy(r, r + 9, head.r);
    Put(neckWas, head.from);
    Put(neckNow, head.to);
    Put(neckWas + torsoR * V3{ 0, 1, 0 } * (kHeadOverNeck * arm), head.middle);
    return true;
}

double Step(Timing& t, double dt, bool held, double airLeft)
{
    dt = std::min(0.1, std::max(0.0, dt));
    if (!held)
        t.spent = false;
    // (From here, sat again in time for the landing: the way back, and getting going on it.)
    const double backSeconds = kBackSeconds * t.pace;
    const double backBy = t.amount * backSeconds + kLandSpare + 0.5 * kTurnSeconds + std::max(0.0, t.rate) * kTurnSeconds * backSeconds;
    if (t.going) {
        // (Let go over halfway out, it's finished first: turned back just short of it looked cut off.)
        if ((!held && (t.amount < 0.55 || t.amount >= 1.0)) || airLeft <= backBy + dt)
            t.going = false;
    } else if (held && !t.spent && airLeft > kLeastAir) {
        t.going = true;
        t.spent = true;
        // (Time for all of it, and a moment held out; on a shorter jump each part that much quicker.)
        t.pace = std::min(1.0, std::max(kLeastPace, (airLeft - kLandSpare) / (kOutSeconds + kBackSeconds + 0.15)));
    }
    // How fast it should be going; and it gets there over kTurnSeconds, not at once.
    double wanted = 1.0 / (kOutSeconds * t.pace), change = 1.3 / (kOutSeconds * kTurnSeconds);
    if (!t.going) {
        // (Let go with time to spare: the whole of kBackSeconds. The landing sooner than seen - a hill in the way:
        // back all the quicker.)
        const double left = std::max(0.06, airLeft - kLandSpare * 0.6), needed = t.amount / left;
        wanted = -std::max(1.0 / kBackSeconds, needed);
        if (needed > 1.4 / backSeconds)
            change = 80.0;
    }
    t.seconds += dt;
    t.home = t.going ? std::max(0.0, t.home - dt / 0.25) : std::min(1.0, t.home + dt / 0.25);
    t.rate += std::min(change * dt, std::max(-change * dt, wanted - t.rate));
    t.amount += t.rate * dt;
    if (t.amount <= 0.0 || t.amount >= 1.0) {  // (there: every part of the body has eased to a stop by then)
        t.amount = t.amount <= 0.0 ? 0.0 : 1.0;
        if ((t.amount > 0.0) == (t.rate > 0.0))
            t.rate = 0;
        if (t.amount <= 0.0)
            t.home = t.seconds = 0;
    }
    return t.amount;
}

void StepWhip(Whip& w, double now, const Seat& seat, const double velocity[3], double unitsPerMetre)
{
    if (w.count > 0) {
        const double since = now - w.past[(w.count - 1) % Whip::kPast][0];
        if (since <= 1e-6 && since > -1.0)
            return;  // (the same moment again)
        if (since < 0 || since > 0.2)
            w = Whip{};
    }
    const double deg = 180.0 / kPi;
    const V3 right = Get(seat.footing), nose = Cross(Get(seat.up), right);
    const double level = std::sqrt(nose.x * nose.x + nose.z * nose.z), fast = std::sqrt(velocity[0] * velocity[0] + velocity[2] * velocity[2]);
    const V3 way = fast > 1e-9 ? V3{ velocity[0] / fast, 0, velocity[2] / fast } : V3{};
    // (Pointing all but straight up or down, or hardly moving: no telling where the nose is to the side.)
    const double told = Smooth((level - 0.30) / 0.25) * Smooth((fast / unitsPerMetre - 2.0) / 2.0);
    const double aside = told * deg * std::atan2(nose.z * way.x - nose.x * way.z, nose.x * way.x + nose.z * way.z);
    const double lean = deg * std::asin(std::min(1.0, std::max(-1.0, -right.y)));
    if (!std::isfinite(aside + lean))
        return;
    double turning = 0, leaning = 0;
    for (int back = 1; back <= std::min(w.count, Whip::kPast - 1); ++back) {
        const double* then = w.past[(w.count - back) % Whip::kPast];
        const double dt = now - then[0];
        if (dt < 0.07)
            continue;
        turning = std::min(200.0, std::max(-200.0, (aside - then[1]) / dt));
        leaning = std::min(250.0, std::max(-250.0, (lean - then[2]) / dt));
        break;
    }
    double* p = w.past[w.count % Whip::kPast];
    p[0] = now;
    p[1] = aside;
    p[2] = lean;
    if (++w.count >= 2 * Whip::kPast)
        w.count -= Whip::kPast;  // (the same places in the ring)
    w.aside = aside;
    w.coming = 0.70 * aside + 0.12 * turning + 0.16 * lean + 0.22 * leaning;
}

int WhipWay(const Whip& w)
{
    if (std::fabs(w.aside) > 15.0)  // (plain to see already: that way, even if it's on its way back)
        return w.aside > 0 ? 1 : -1;
    return w.coming > 10.0 ? 1 : w.coming < -10.0 ? -1 : 0;
}

bool StepFlight(Flight& f, double dt, bool rolling, bool heightKnown, double height)
{
    const bool high = heightKnown && height > kHighUp;
    if (!rolling)
        f.doubt = 0;
    else if (heightKnown && !high)
        f.doubt = 1e9;  // (down by the ground, and rolling: landed, or not taken off yet)
    else if (high && f.doubt >= 1e8)
        f.doubt = 0;    // (just come up from it, or only now known: the free fall takes a moment to show)
    else
        f.doubt += std::max(0.0, dt);
    f.air = !rolling || f.doubt < (high ? kBelieveRolling : kBelieveUnknown);
    return f.air;
}

// ---- The goggles' tear-off -------------------------------------------------------------------------

// On the helmets the game's made for (measured on one with its tear-offs modelled; feet): where the
// fingertips have hold of the tab at the goggles' left end (a hand's breadth further back, on the strap's side of the
// lens, the arm folded all but shut and the elbow snapped round), the lens's middle and how it curves back.
constexpr V3 kTab{ -0.47, 0.34, -0.54 };
constexpr V3 kLens{ 0.0, 0.30, -0.56 };
constexpr double kLensCurve = 2.2, kLensLeft = -0.46, kLensRight = 0.27;
// In first person, off the eye: further in front and in, or the hand would be out of sight to the side.
constexpr V3 kTabSeen{ -0.46, -0.06, -0.66 };
constexpr V3 kLensSeen{ 0.0, -0.02, -0.62 };
constexpr double kFilmWide = 0.27;
// How near the shoulder the hand comes: this much (upper arms' lengths) over the arm folded shut, eased in over this.
constexpr double kFoldLeast = 0.06, kFoldEase = 0.07, kFoldBack = 0.95;
// Where the elbow points with the hand up there (out, down and a little back), and the wrist's turn round the forearm
// at the tab and on the flick (radians): chosen by eye on the rider's own mesh.
constexpr double kElbowOut = -1.0, kElbowUp = -0.8, kElbowBack = 0.6, kWristTab = -1.0, kWristFlick = 0.4;
constexpr double kRestArm = 0.9;  // the stock rider's shoulder to elbow (feet): the measures above go by it

V3 OnHead(const HeadPose& h, V3 x, double unit)
{
    x = x * unit;
    return { h.r[0] * x.x + h.r[1] * x.y + h.r[2] * x.z + h.at[0], h.r[3] * x.x + h.r[4] * x.y + h.r[5] * x.z + h.at[1],
             h.r[6] * x.x + h.r[7] * x.y + h.r[8] * x.z + h.at[2] };
}
V3 HeadWay(const HeadPose& h, V3 x) { HeadPose turn = h; turn.at[0] = turn.at[1] = turn.at[2] = 0; return OnHead(turn, x, 1.0); }

// From a (going va) to b (going vb) in the time between, evenly: no jolt at either end.
V3 Glide(V3 a, V3 va, V3 b, V3 vb, double from, double to, double t)
{
    const double T = to - from, s = Clamp01((t - from) / T), s3 = s * s * s, s4 = s3 * s, s5 = s4 * s;
    const double end = 10 * s3 - 15 * s4 + 6 * s5;
    return a * (1.0 - end) + b * end + va * (T * (s - 6 * s3 + 8 * s4 - 3 * s5)) + vb * (T * (-4 * s3 + 7 * s4 - 3 * s5));
}

bool GuessHead(const Bones& b, const Skeleton& s, const Seat& seat, HeadPose& out)
{
    const Rest rest = RestOf(b, s);
    if (rest.arm < 1e-4)
        return false;
    // (A dump's helmet: its own middle over the shoulders', looking ahead and a little down.)
    const V3 neck = (At(b.position, s.shoulder[0]) + At(b.position, s.shoulder[1])) * 0.5 + Get(seat.up) * (0.12 * rest.arm);
    const M3 r = Turn(Get(seat.across), -8.0 * kPi / 180.0) * M3{ Get(seat.across), Get(seat.up), Get(seat.forward) * -1.0 };
    const double rows[9] = { r.x.x, r.y.x, r.z.x, r.x.y, r.y.y, r.z.y, r.x.z, r.y.z, r.z.z };
    std::copy(rows, rows + 9, out.r);
    Put(neck, out.at);
    return true;
}

bool StepTear(Tear& t, double dt, bool held, bool can)
{
    dt = std::min(0.1, std::max(0.0, dt));
    if (t.time >= 0) {
        t.time += dt;
        t.share = std::max(0.0, std::min(1.0, t.share + (can ? 0.0 : -dt / 0.15)));
        if (t.time >= kTearSeconds || t.share <= 0.0) {
            t.time = -1;
            t.share = 1;
        }
    }
    if (!held)
        t.spent = false;
    else if (!t.spent && t.time < 0 && can) {
        t.spent = true;
        t.time = 0;
        t.share = 1;
    }
    return t.time >= 0;
}

bool TearOff(const Bones& b, const Skeleton& s, const Seat& seat, const HeadPose& headWas, bool firstPerson, const Tear& tear,
             float* position, float* rotation, HeadMove& move, double hand[3])
{
    const Rest rest = RestOf(b, s);
    if (rest.arm < 1e-4 || tear.time < 0)
        return false;
    const double arm = rest.arm, fore = kPalmPastElbow * arm, unit = arm / kRestArm, t = tear.time;
    const V3 up = Get(seat.up), across = Get(seat.across), forward = Get(seat.forward);

    // ---- The body (third person; with the left arm alone moving, the rest of the rider stood there like a post - the
    // user: "more steeze ... less stiff"). It comes up off the bars as the hand goes up, the weight over on the right
    // arm, the chest open to the left to let the elbow by; the left shoulder comes forward and round with the pull, the
    // hips going back from it and the left knee out; and it settles back down a little past where it was and up again,
    // after the hand's home. Every part on a time of its own: together
    // they looked like one stiff piece. The right hand stays on its grip and the boots on their pegs.
    const V3 torsoT = At(b.position, s.torso);
    M3 turned;             // the torso's turn, about its hips
    V3 hips = torsoT;
    HeadPose head = headWas;
    const auto Rise = [&](double from, double full, double leave, double gone) { return Smooth((t - from) / (full - from)) * (1.0 - Smooth((t - leave) / (gone - leave))); };
    if (!firstPerson) {
        const double k = kPi / 180.0 * tear.share;
        // (Sat down the hips stay in the seat: hardly any sway or dip.)
        const double stood = 0.25 + 0.75 * Smooth((Dot(torsoT - Get(seat.pegs), up) / arm - 2.1) / 0.45);
        const double open = 8.0 * Rise(0.04, 0.40, 0.46, 0.68) - 9.0 * Rise(0.48, 0.74, 0.82, 1.26) + 4.0 * Swell(t, 1.06, kTearSeconds);
        const double over = 6.0 * Rise(0.02, 0.40, 0.50, 0.80) - 3.0 * Rise(0.54, 0.80, 0.86, 1.22) - 3.0 * Swell(t, 1.02, 1.58);
        const double rise = 9.0 * Rise(0.00, 0.40, 0.48, 0.76) + 4.0 * Rise(0.60, 0.80, 0.86, 1.24) - 2.5 * Swell(t, 1.00, 1.60);
        turned = Turn(up, open * k) * Turn(forward, over * k) * Turn(across, rise * k);
        hips = hips + (across * (0.13 * Rise(0.08, 0.46, 0.54, 0.94) - 0.05 * Swell(t, 0.62, 1.24) - 0.04 * Swell(t, 1.10, kTearSeconds)) +
                       up * (0.05 * Rise(0.02, 0.36, 0.66, 1.00) - 0.05 * Swell(t, 0.86, 1.50)) -
                       forward * (0.08 * Rise(0.10, 0.46, 0.84, 1.36) + 0.12 * Swell(t, 0.50, 1.06))) * (stood * arm * tear.share);
        // As far as the right arm and the legs reach: eased off from a tenth before they're straight.
        const struct { int joint; V3 end; double longest; } held[3] = {
            { s.shoulder[1], Carried(b, s.elbow[1], rest.palm[1]), arm + fore },
            { s.hip[0], Carried(b, s.knee[0], rest.sole[0]), Length(At(b.centre, s.knee[0]) - At(b.centre, s.hip[0])) + kSoleUnderKnee * arm },
            { s.hip[1], Carried(b, s.knee[1], rest.sole[1]), Length(At(b.centre, s.knee[1]) - At(b.centre, s.hip[1])) + kSoleUnderKnee * arm },
        };
        // (A limb that's all but straight bends a little first, or the body stopped dead at the end of its reach.)
        const double soft = 0.06 * Rise(0.0, 0.34, 1.0, kTearSeconds) * tear.share;
        for (int pass = 0; pass < 8; ++pass)
            for (const auto& h : held) {
                const V3 joint = At(b.position, h.joint), line = h.end - (turned * (joint - torsoT) + hips);
                // (No further than the game has it already, if that's nearly straight.)
                const double was = Length(h.end - joint), most = std::min(0.9995 * h.longest, std::max(0.985 * h.longest, was + 0.01 * h.longest));
                const double give = std::max({ 1e-6, most - std::max(0.92 * h.longest, was), soft * h.longest }), past = std::max(0.0, Length(line) - (most - give));
                hips = hips + Unit(line) * (past < 2.0 * give ? past * past / (4.0 * give) : past - give);
            }

        // The head: down and round to the hand as it comes, tugged forward as the film goes, then up and round to the
        // right after it, and a nod as the body settles.
        const double meet = Rise(0.08, 0.42, 0.62, 0.90), tug = Swell(t, kTearPull - 0.01, kTearPull + 0.26), look = Rise(0.58, 0.82, 0.94, 1.26);
        const double nod = Swell(t, 1.06, kTearSeconds);
        const M3 turn = Turn(HeadWay(headWas, { 0, 1, 0 }), (10.0 * meet - 5.0 * tug - 15.0 * look + 2.0 * nod) * k) *
                        Turn(HeadWay(headWas, { 1, 0, 0 }), (-8.0 * meet - 5.0 * tug + 5.0 * look - 7.0 * nod) * k) *
                        Turn(HeadWay(headWas, { 0, 0, 1 }), (6.0 * meet - 2.0 * tug - 4.0 * look) * k) * Part(turned, 0.3);
        const M3 now = turn * M3{ { headWas.r[0], headWas.r[3], headWas.r[6] }, { headWas.r[1], headWas.r[4], headWas.r[7] }, { headWas.r[2], headWas.r[5], headWas.r[8] } };
        const double rows[9] = { now.x.x, now.y.x, now.z.x, now.x.y, now.y.y, now.z.y, now.x.z, now.y.z, now.z.z };
        std::copy(rows, rows + 9, head.r);
        Put(turned * (Get(headWas.at) - torsoT) + hips, head.at);
        const double moved[9] = { turn.x.x, turn.y.x, turn.z.x, turn.x.y, turn.y.y, turn.z.y, turn.x.z, turn.y.z, turn.z.z };
        std::copy(moved, moved + 9, move.r);
        std::copy(headWas.at, headWas.at + 3, move.from);
        std::copy(head.at, head.at + 3, move.to);
    }
    const auto Store = [&](int bone, const M3& r, V3 at) { StoreBone(b, position, rotation, bone, r, at); };
    const auto Joint = [&](int bone) { return turned * (At(b.position, bone) - torsoT) + hips; };
    // A limb whose end stays where the game has it: its root gone with the torso, the knee or elbow where its two
    // lengths leave it, swung round the line between them by this much.
    const auto Planted = [&](int top, int low, V3 endRest, double swing) {
        const V3 rootWas = At(b.position, top), midWas = At(b.position, low), end = Carried(b, low, endRest), root = Joint(top);
        const double one = Length(midWas - rootWas), two = Length(end - midWas);
        const V3 line = end - root, along = Unit(line), wasAlong = Unit(end - rootWas);
        const double d = std::min(0.99995 * (one + two), std::max(1.01 * std::fabs(one - two), Length(line)));
        const double a = (d * d + one * one - two * two) / (2.0 * d), h = std::sqrt(std::max(0.0, one * one - a * a));
        const V3 wasBend = Unit((midWas - rootWas) - wasAlong * Dot(midWas - rootWas, wasAlong), forward);
        const V3 mid = root + along * a + Turn(along, swing) * (TurnTo(wasAlong, along) * wasBend) * h;
        Store(top, TurnTo(midWas - rootWas, mid - root) * RotationOf(b, top), root);
        Store(low, TurnTo(end - midWas, end - mid) * RotationOf(b, low), mid);
    };
    if (!firstPerson) {
        const double k = kPi / 180.0 * tear.share;
        Store(s.torso, turned * RotationOf(b, s.torso), hips);
        Planted(s.shoulder[1], s.elbow[1], rest.palm[1], -9.0 * k * Rise(0.10, 0.60, 0.84, 1.40));
        Planted(s.hip[0], s.knee[0], rest.sole[0], 13.0 * k * Rise(0.40, 0.76, 0.90, 1.46));   // (the left knee out with the pull)
        Planted(s.hip[1], s.knee[1], rest.sole[1], -5.0 * k * Swell(t, 0.80, kTearSeconds));  // (the right after it, as it settles)
    }

    // ---- The left hand: up to the tab, a moment to get hold of it, a pull, and down to the bar. The pull goes
    // forward off the face and a little across it to the right (the tab's on the left, and it's the left hand - the
    // user's word), carrying on round as the film's flicked away. From the eye less far forward: it stays in sight.
    const int upper = s.shoulder[0], lower = s.elbow[0];
    const V3 shoulderWas = At(b.position, upper), elbowWas = At(b.position, lower), palmWas = Carried(b, lower, rest.palm[0]);
    const V3 tab = OnHead(head, firstPerson ? kTabSeen : kTab, unit);
    const auto Way = [&](double right, double high, double back) { return HeadWay(headWas, { right, high, back }) * unit; };
    const V3 pulled = tab + (firstPerson ? Way(0.62, 0.02, -0.46) : Way(0.40, 0.00, -0.84));
    const V3 flicked = tab + (firstPerson ? Way(0.86, -0.22, -0.58) : Way(0.66, -0.28, -1.06));
    const V3 pulling = firstPerson ? Way(3.6, -0.3, -2.2) : Way(2.8, -0.4, -4.0), flicking = Way(-0.6, -1.6, 0.4);
    const double flickEnd = 0.86, over = 1.20;
    // (Back from in front of the bars: over them, till it's above its grip and a little in front, and down on that. Straight
    // there, the hand and the forearm went through the lever and the bars. No higher nor further back: that near the
    // shoulder the arm folded shut, and crouched the elbow was thrown up and back behind it. The body dips only a little then
    // for the same reason.)
    const V3 above = palmWas + (up * 0.36 + forward * 0.22 - across * 0.06) * arm, dropping = (up * -1.0 - forward * 0.6 - across * 0.5) * arm;
    const V3 path = t < kTearGrab ? Glide(palmWas, {}, tab, {}, 0.0, kTearGrab, t) + Way(-0.22, 0.0, -0.10) * Swell(t, 0.0, kTearGrab)
                  : t < kTearPull ? tab
                  : t < kTearLetGo ? Glide(tab, {}, pulled, pulling, kTearPull, kTearLetGo, t)
                  : t < flickEnd ? Glide(pulled, pulling, flicked, flicking, kTearLetGo, flickEnd, t)
                  : t < over ? Glide(flicked, flicking, above, dropping, flickEnd, over, t)
                             : Glide(above, dropping, palmWas, {}, over, kTearBack, t);
    const double off = Smooth(t / (0.9 * kTearGrab)) * (1.0 - Smooth((t - flickEnd) / (kTearBack - flickEnd))) * tear.share;
    // (Up there it's the fingertips that go that way - they have hold of the tab - and from the bar and back to it the palm.)
    const double tips = Smooth((t - 0.08) / 0.32) * (1.0 - Smooth((t - 0.80) / 0.32));

    // ---- The arm after it: the shoulder a little up, the elbow out to the side and under the hand.
    const V3 shoulder = Joint(upper) + (up * 0.09 - across * 0.03) * (arm * off);
    const M3 upperR = RotationOf(b, upper), lowerR = RotationOf(b, lower);
    // (What goes to the path's end: a point fixed to the forearm, from the palm to the fingertips. So the arm's two lengths
    // give its fold at once. It was found in a few goes, each from the last one's turn, and with the goggles near the
    // shoulder - leaning over the bars, looking round - they didn't settle: the arm flipped over from frame to frame.)
    const V3 palmOff = rest.palm[0] - At(b.centre, lower), tipsOff = Get(tear.pinch) * unit, endOff = Mix(palmOff, tipsOff, tips * tear.share);
    const double two = Length(endOff), full = arm + two, was = Length(palmWas - shoulderWas), most = std::max(0.97 * full, std::min(was, 1.1 * full));
    V3 end = Mix(palmWas, path, tear.share);
    // (Nearer the shoulder than the arm folds: out ahead of the face, as far as it takes - eased into. On the way back,
    // nothing to reach there, it goes by further off.)
    {
        const double back = Smooth((t - kTearLetGo) / 0.25) * off;
        const double least = Mix((two - arm) + kFoldLeast * arm, kFoldBack * arm, back), ease = kFoldEase * arm, near = Length(end - shoulder);
        if (near < least + ease) {
            const double want = near > least - ease ? least + (near - least + ease) * (near - least + ease) / (4.0 * ease) : least;
            const V3 out = HeadWay(headWas, Unit(V3{ -0.25, 0.25, -1.0 }));
            end = shoulder + Unit(end - shoulder + out * (3.0 * (want - near)), out) * want;
        }
    }
    V3 line = end - shoulder;
    if (Length(line) > most) {
        line = line * (most / Length(line));
        end = shoulder + line;
    }
    const V3 along = Unit(line);
    const double d = std::min(Length(line), 0.9995 * full);
    const double a = (d * d + arm * arm - two * two) / (2.0 * d), h = std::sqrt(std::max(0.0, arm * arm - a * a));
    // (Which way the elbow points, off the line from the shoulder to the hand: from where the game has it over to out and
    // down. Both are out to the side, so it never has to choose a way round.)
    const V3 alongWas = Unit(palmWas - shoulderWas), low = Unit(across * kElbowOut + up * kElbowUp - forward * kElbowBack);
    const V3 foldWas = (elbowWas - shoulderWas) - alongWas * Dot(elbowWas - shoulderWas, alongWas), lowWas = Unit(low - alongWas * Dot(low, alongWas), up);
    // (An arm held all but straight bends no way in particular: the lower way, as the hand's up.)
    const V3 bendWas = Unit(foldWas + lowWas * (0.25 * arm * off * (1.0 - Smooth(Length(foldWas) / (0.3 * arm)))), lowWas);
    // (Back where the game has it sooner than the rest: with the hand coming down past the shoulder, out and down is the
    // way the whole arm points.)
    const double down = off * (1.0 - Smooth((t - 0.90) / 0.25));
    const V3 pole = bendWas * (1.0 - down) + low * down, bend = Unit(pole - along * Dot(pole, along), TurnTo(alongWas, along) * bendWas);
    const V3 elbow = shoulder + along * a + bend * h;
    // (Each turned with the elbow's hinge, not the shortest way from how the game has it: the arm folds so far up
    // that the shortest way is nearly half a turn, and it snapped over from one side to the other.)
    const auto Hinged = [](V3 bone, V3 hinge) { const V3 x = Unit(bone), z = Unit(hinge - x * Dot(hinge, x)); return M3{ x, Cross(z, x), z }; };
    const V3 hingeWas = Cross(alongWas, bendWas), hinge = Cross(along, bend), reach = end - elbow;
    const M3 raised = Hinged(elbow - shoulder, hinge) * Transpose(Hinged(elbowWas - shoulderWas, hingeWas)) * upperR;
    M3 reached = Hinged(reach, hinge) * Transpose(Hinged(palmWas - elbowWas, hingeWas)) * lowerR;
    // (The wrist: the palm in to the goggles, turned over on the flick. Round the forearm, from how the arm's fold has it.)
    const double roll = kWristTab + (kWristFlick - kWristTab) * Smooth((t - kTearPull) / 0.28);
    reached = Turn(Unit(reach), roll * off) * reached;
    reached = TurnTo(reached * endOff, reach) * reached;  // (by the point that goes there, not the palm)
    Store(upper, raised, shoulder);
    Store(lower, reached, elbow);
    Put(elbow + reached * tipsOff, hand);  // (the film's end)
    return true;
}

HeadPose Moved(const HeadPose& head, const HeadMove& move)
{
    HeadPose out;
    for (int r = 0; r < 3; ++r) {
        out.at[r] = move.to[r];
        for (int c = 0; c < 3; ++c) {
            out.at[r] += move.r[r * 3 + c] * (head.at[c] - move.from[c]);
            out.r[r * 3 + c] = 0;
            for (int k = 0; k < 3; ++k)
                out.r[r * 3 + c] += move.r[r * 3 + k] * head.r[k * 3 + c];
        }
    }
    return out;
}

void StartFilm(Film& f, const HeadPose& head, bool firstPerson, double unit, const double hand[3], const double velocity[3], double seed)
{
    f = Film{};
    const V3 lens = firstPerson ? kLensSeen : kLens;
    V3 last = Get(hand);
    double length = 0;
    for (int i = 0; i < Film::kPoints; ++i) {
        const double x = kLensLeft + (kLensRight - kLensLeft) * i / (Film::kPoints - 1);
        const V3 p = i == 0 ? Get(hand) : OnHead(head, { lens.x + x, lens.y, lens.z + kLensCurve * std::min(x * x, 0.1) }, unit);
        Put(p, f.at[i]);
        std::copy(velocity, velocity + 3, f.velocity[i]);
        length += Length(p - last);
        last = p;
    }
    f.step = 0.85 * length / (Film::kPoints - 1);
    Put(HeadWay(head, { 0, 1, 0 }), f.wide);
    std::copy(hand, hand + 3, f.hand);
    // (Away to the side the pull goes: the faster the bike the harder, or the wind had it back in the rider's face.)
    const double speed = Length(Get(velocity)) / unit;
    Put(HeadWay(head, V3{ 11.0 + 0.18 * std::min(speed, 120.0), 2.5 + 0.03 * std::min(speed, 120.0), -2.0 }) * unit, f.flick);
    f.seed = seed;
    f.live = true;
}

void StepFilm(Film& f, double dt, const double* hand, double u, double ground)
{
    if (!f.live)
        return;
    dt = std::min(0.1, std::max(0.0, dt));
    if (!hand) {
        if (f.age < 0)  // (let go this moment: flicked away from the bike, or it flew through the rider's back)
            for (auto& v : f.velocity)
                for (int c = 0; c < 3; ++c)
                    v[c] += f.flick[c];
        f.age = std::max(0.0, f.age) + dt;
        if (f.age > kFilmSeconds) {
            f.live = false;
            return;
        }
    }
    if (dt <= 0.0)
        return;
    constexpr int n = Film::kPoints;
    const int steps = std::max(1, static_cast<int>(std::ceil(dt * 400.0)));
    const double h = dt / steps;
    const V3 from = Get(f.hand), to = hand ? Get(hand) : from;
    V3 p[n], v[n], was[n];
    for (int i = 0; i < n; ++i) {
        p[i] = Get(f.at[i]);
        v[i] = Get(f.velocity[i]);
    }
    for (int k = 0; k < steps; ++k) {
        const double at = std::max(0.0, f.age) - dt + (k + 1) * h;
        for (int i = 0; i < n; ++i) {
            was[i] = p[i];
            // Light, and wide: the air all but stops it, and it flutters as it's held up.
            const V3 way = Unit(i + 1 < n ? p[i + 1] - p[i] : p[i] - p[i - 1]), flat = Unit(Cross(way, Get(f.wide)), { 0, 0, 1 });
            const double speed = Length(v[i]) / u;
            const double shake = std::sin(31.0 * at + 0.9 * i + 6.28 * f.seed) + 0.6 * std::sin(47.0 * at - 1.3 * i + 11.0 * f.seed);
            v[i] = (v[i] - V3{ 0, 1, 0 } * (9.81 * u * h)) * std::exp(-h / 0.17) + flat * (shake * u * h * (6.0 + 5.0 * std::min(speed, 14.0)));
            p[i] = p[i] + v[i] * h;
        }
        const V3 held = Mix(from, to, static_cast<double>(k + 1) / steps);
        for (int pass = 0; pass < 6; ++pass) {
            if (hand)
                p[0] = held;
            for (int i = 0; i + 1 < n; ++i) {  // (as long as it is, and no sharp folds)
                const auto Keep = [&](int x, int y, double length, bool least) {
                    const V3 between = p[y] - p[x];
                    const double now = Length(between);
                    if (now < 1e-9 || (least && now >= length))
                        return;
                    const V3 give = between * ((now - length) / now);
                    if (hand && x == 0) {
                        p[y] = p[y] - give;
                    } else {
                        p[x] = p[x] + give * 0.5;
                        p[y] = p[y] - give * 0.5;
                    }
                };
                Keep(i, i + 1, f.step, false);
                if (i + 2 < n)
                    Keep(i, i + 2, 1.7 * f.step, true);
            }
        }
        for (int i = 0; i < n; ++i) {
            const bool low = !hand && p[i].y < ground + 0.015 * u;
            if (low)
                p[i].y = ground + 0.015 * u;
            v[i] = low ? V3{} : (p[i] - was[i]) * (1.0 / h);
        }
    }
    bool lies = !hand;
    for (int i = 0; i < n; ++i) {
        lies = lies && p[i].y < ground + 0.06 * u;
        Put(p[i], f.at[i]);
        Put(v[i], f.velocity[i]);
    }
    f.down = lies ? f.down + dt : 0.0;
    // Turning over as it goes (not once it lies there).
    const V3 way = Unit(p[1] - p[0]);
    V3 wide = Get(f.wide);
    if (!hand && !lies)
        wide = Turn(way, (2.5 + 4.0 * f.seed) * dt) * wide;
    else if (lies)
        wide = Mix(wide, Cross(way, { 0, 1, 0 }), std::min(1.0, 8.0 * dt));
    Put(Unit(wide - way * Dot(wide, way), Unit(Cross(way, { 0.3, 1, 0.2 }))), f.wide);
    Put(to, f.hand);
}

void FilmEdges(const Film& f, double half[Film::kPoints][3])
{
    constexpr int n = Film::kPoints;
    const double size = 0.5 * kFilmWide / ((kLensRight - kLensLeft) * 1.12) * f.step * (n - 1) / 0.85;
    V3 wide = Get(f.wide);
    for (int i = 0; i < n; ++i) {
        const V3 way = Unit(Get(f.at[std::min(i + 1, n - 1)]) - Get(f.at[std::max(i - 1, 0)]));
        const V3 square = wide - way * Dot(wide, way);
        if (Length(square) > 0.05)
            wide = Unit(square);
        wide = Turn(way, 0.07 * std::sin(5.0 * std::max(0.0, f.age) + 6.28 * f.seed)) * wide;
        Put(wide * size, half[i]);
    }
}

// ---- The nac-nac -----------------------------------------------------------------------------------

// The boot that goes over, from its peg to where it's held out: places in feet (the stock rider's) off the middle of the
// pegs - towards its own side, up, back - and when it's there (0..1 of the way). Measured on a 450: the side panels and the
// exhaust stick out 0.57, the fender's top is 1.78 up and its end 2.8 back.
constexpr int kNacPoints = 6;
constexpr double kNacAt[kNacPoints] = { 0.0, 0.22, 0.42, 0.60, 0.78, 1.0 };
constexpr double kNacWay[kNacPoints][3] = {
    { 0.0, 0.0, 0.0 },  // (its peg: where the game has the boot)
    { 1.35, 0.85, 1.15 }, { 1.35, 2.50, 2.35 }, { 0.20, 3.25, 3.25 }, { -1.15, 2.95, 3.65 }, { -2.00, 2.10, 3.80 },
};
constexpr double kNacPegOut = 0.18, kNacPegTurn = 28.0;  // feet; degrees

bool NacNac(const Bones& b, const Skeleton& s, const Seat& seat, double amount, double home, double seconds, double side,
            float* position, float* rotation, HeadMove& head)
{
    head = HeadMove{};
    std::copy(b.position, b.position + b.count * 3, position);
    std::copy(b.rotation, b.rotation + b.count * 9, rotation);
    const Rest rest = RestOf(b, s);
    if (rest.arm < 1e-4)
        return false;
    Put(Carried(b, s.torso, rest.neck + V3{ 0, 1, 0 } * (kHeadOverNeck * rest.arm)), head.middle);
    if (amount <= 0.0)
        return true;
    side = side < 0 ? -1.0 : 1.0;
    const int over = side > 0 ? 1 : 0, stay = 1 - over;  // the leg that goes over the back, and the one on its peg
    const double arm = rest.arm, fore = kPalmPastElbow * arm, unit = arm / kRestArm, deg = kPi / 180.0;
    const V3 forward = Get(seat.forward), up = Get(seat.up), across = Get(seat.across), pegs = Get(seat.pegs);
    const auto Way = [&](double own, double high, double back) { return (across * (side * own) + up * high - forward * back) * unit; };

    // Each part on a time of its own. Out: a wind-up - down into the bike, the hips to the leg's own side, a glance
    // down - then the hips are thrown off the other side, the leg whips round after them and the look back comes last.
    // Home: the look ahead and the leg first, the hips after it, the chest last, and a dip as the boot's on its peg.
    home = Smooth(home);
    const auto Both = [&](double out, double back) { return out + (back - out) * home; };
    // (Down only as far as there's room for: stood up all of it, sat on the seat next to none.)
    const double room = 0.15 + 0.85 * Smooth((Dot(At(b.position, s.torso) - pegs, up) / unit - 2.35) / 0.45);
    const double body = Both(Smooth((amount - 0.10) / 0.80), Smooth(amount / 0.88)), turn = Both(Smooth((amount - 0.12) / 0.88), Smooth(amount / 0.96));
    const double leg = Both(Smooth((amount - 0.08) / 0.90), Smooth((amount - 0.13) / 0.87)), look = Both(Smooth((amount - 0.34) / 0.62), Smooth((amount - 0.40) / 0.60));
    const double wind = (1.0 - home) * Swell(amount, 0.0, 0.50) * room, dip = home * Swell(amount, 0.0, 0.46) * room, high = Swell(leg, 0.14, 0.92);
    // Out there nothing's held still. The leg goes past where it'll hang and swings back to it, the hips, chest and head
    // each a moment behind; the longer it's held, the lower they hang and the further the leg's poked out; and a slow
    // drift, of two beats that never line up.
    const double loose = leg * leg * leg, since = std::max(0.0, seconds - 0.66);
    const auto Swing = [&](double late) {
        const double t = std::max(0.0, since - late);
        return loose * std::exp(-2.4 * t) * std::sin(2.0 * kPi * 1.05 * t) * Smooth(t / 0.12);
    };
    const auto Drift = [&](double late) { const double t = since - late; return loose * Smooth(since / 0.5) * (0.70 * std::sin(2.0 * kPi * 0.62 * t) + 0.45 * std::sin(2.0 * kPi * 1.03 * t + 0.9)); };
    const double whip = Swing(0.0), whipHips = Swing(0.07), whipChest = Swing(0.12), whipHead = Swing(0.18);
    const double drift = Drift(0.0), after = Drift(0.16), poke = loose * Smooth((since - 0.15) / 0.95);

    // ---- The torso: off to the other side, up as the leg goes over, the shoulders still over the bars; its leg's hip
    // turned back with it.
    const V3 torsoT = At(b.position, s.torso);
    const M3 torsoR = RotationOf(b, s.torso);
    const M3 bike{ across, up, forward * -1.0 };  // (a rider at rest faces -z)
    const M3 wanted = bike * Turn({ 0, 0, 1 }, -side * (24.0 + 3.0 * poke + 6.0 * whipChest + 2.5 * after) * deg) * Turn({ 1, 0, 0 }, -(64.0 - 12.0 * high + 3.0 * drift) * deg) *
                      Turn({ 0, 1, 0 }, -side * (50.0 + 8.0 * poke + 10.0 * whipChest + 3.0 * after) * deg);
    const M3 torsoNow = Turn(forward, side * 7.0 * wind * deg) * Turn(across, -6.0 * (wind + 0.6 * dip) * deg) * Between(torsoR, wanted, turn), turned = torsoNow * Transpose(torsoR);
    V3 hips = Mix(torsoT, pegs + Way(-1.35 - 0.14 * poke - 0.16 * whipHips, 3.00 - 0.08 * poke + 0.06 * after - 0.10 * whipHips, 1.25), body) + Way(0.0, 0.34, 0.0) * high + Way(0.04, -0.28, 0.08) * dip +
              Way(0.16, -0.26, 0.10) * wind;
    // (The boot that stays, out to the end of its peg: it turns on it, and the toes have to clear the engine.)
    const double pivot = Both(Smooth((amount - 0.12) / 0.80), Smooth(amount / 0.90));
    // As far as the arms and the leg that stays reach (eased off before they're straight, as the tear-off's).
    const auto Long = [&](int top, int low, double end) { return Length(At(b.centre, low) - At(b.centre, top)) + end; };
    const double soft = 0.14 * Smooth(amount / 0.45);  // (that leg nearly straight, as you'd stand on it)
    const struct { int joint; V3 end; double longest, soft; } held[3] = {
        { s.shoulder[0], Carried(b, s.elbow[0], rest.palm[0]), arm + fore, soft },
        { s.shoulder[1], Carried(b, s.elbow[1], rest.palm[1]), arm + fore, soft },
        { s.hip[stay], Carried(b, s.knee[stay], rest.sole[stay]) + Way(-kNacPegOut, 0.03, 0.0) * pivot, Long(s.hip[stay], s.knee[stay], kSoleUnderKnee * arm), 0.35 * soft },
    };
    for (int pass = 0; pass < 14; ++pass)
        for (const auto& h : held) {
            const V3 joint = At(b.position, h.joint), line = h.end - (turned * (joint - torsoT) + hips);
            const double was = Length(h.end - joint), most = std::min(0.9995 * h.longest, std::max(0.985 * h.longest, was + 0.01 * h.longest));
            const double give = std::max({ 1e-6, most - std::max(0.92 * h.longest, was), h.soft * h.longest }), past = std::max(0.0, Length(line) - (most - give));
            hips = hips + Unit(line) * (past < 2.0 * give ? past * past / (4.0 * give) : past - give);
        }
    const auto Joint = [&](int bone) { return turned * (At(b.position, bone) - torsoT) + hips; };
    StoreBone(b, position, rotation, s.torso, torsoNow, hips);

    // A limb from its joint on the torso to its end: the knee or elbow where its two lengths leave it, on the side of the
    // line between them that bend (the game's own side of it, and the line now) says. Each bone turned with the joint's
    // hinge: never over the wrong way.
    const auto Limb = [&](int top, int low, V3 endRest, V3 end, auto&& bend) {
        const V3 rootWas = At(b.position, top), midWas = At(b.position, low), endWas = Carried(b, low, endRest), root = Joint(top);
        const double one = Length(midWas - rootWas), two = Length(endWas - midWas);
        const V3 line = end - root, along = Unit(line), wasAlong = Unit(endWas - rootWas);
        const double d = std::min(0.9998 * (one + two), std::max(1.01 * std::fabs(one - two), Length(line)));
        const double a = (d * d + one * one - two * two) / (2.0 * d), h = std::sqrt(std::max(0.0, one * one - a * a));
        const V3 wasBend = Unit((midWas - rootWas) - wasAlong * Dot(midWas - rootWas, wasAlong), forward);
        const V3 way = bend(TurnTo(wasAlong, along) * wasBend, along), now = Unit(way - along * Dot(way, along), forward);
        const V3 mid = root + along * a + now * h, tip = root + along * d;
        const auto Hinged = [](V3 bone, V3 hinge) { const V3 x = Unit(bone), z = Unit(hinge - x * Dot(hinge, x)); return M3{ x, Cross(z, x), z }; };
        const V3 hingeWas = Cross(wasAlong, wasBend), hinge = Cross(along, now);
        StoreBone(b, position, rotation, top, Hinged(mid - root, hinge) * Transpose(Hinged(midWas - rootWas, hingeWas)) * RotationOf(b, top), root);
        StoreBone(b, position, rotation, low, Hinged(tip - mid, hinge) * Transpose(Hinged(endWas - midWas, hingeWas)) * RotationOf(b, low), mid);
    };
    // ---- The hands on the grips, the elbows as they were; the one boot on its peg. That leg turns with the hips: the knee in
    // towards the bike, the way the chest's turned, and the boot round on the peg with it. (The knee out to the side, against
    // the hips' turn, the leg looked torn off.)
    for (int i = 0; i < 2; ++i)
        Limb(s.shoulder[i], s.elbow[i], rest.palm[i], held[i].end, [&](V3 was, V3) { return was; });
    Limb(s.hip[stay], s.knee[stay], rest.sole[stay], held[2].end, [&](V3 was, V3 along) {
        return Turn(along, side * (kNacPegTurn * pivot + 5.0 * whipChest + 4.0 * after) * deg) * was;
    });

    // ---- The other leg: off its peg and out round the side, up over the fender with the knee out, and stretched away
    // behind on the other side.
    const V3 peg = Carried(b, s.knee[over], rest.sole[over]);
    const auto Point = [&](int i) { return i == 0 ? peg : pegs + Way(kNacWay[i][0], kNacWay[i][1], kNacWay[i][2]); };
    const auto Slope = [&](int i) { return i == 0 || i == kNacPoints - 1 ? V3{} : (Point(i + 1) - Point(i - 1)) * (1.0 / (kNacAt[i + 1] - kNacAt[i - 1])); };
    int from = 0;
    while (from < kNacPoints - 2 && leg > kNacAt[from + 1])
        ++from;
    const double span = kNacAt[from + 1] - kNacAt[from], x = (leg - kNacAt[from]) / span, x2 = x * x, x3 = x2 * x;
    V3 boot = Point(from) * (2 * x3 - 3 * x2 + 1) + Slope(from) * (span * (x3 - 2 * x2 + x)) + Point(from + 1) * (3 * x2 - 2 * x3) + Slope(from + 1) * (span * (x3 - x2));
    boot = boot + Way(-0.42 * whip - 0.22 * poke - 0.06 * after, -0.20 * whip + 0.16 * poke + 0.15 * drift, -0.10 * whip);
    const V3 hip = Joint(s.hip[over]), reach = boot - hip;
    // (Never quite straight - but for how the game has it, to begin with.)
    const double longest = Long(s.hip[over], s.knee[over], kSoleUnderKnee * arm), legWas = Length(peg - At(b.position, s.hip[over])), ease = Smooth(leg / 0.22);
    const double give = std::max(1e-6, 0.05 * ease) * longest, most = Mix(std::max(1.01 * legWas, 0.985 * longest), 0.985 * longest, ease), away = Length(reach);
    if (away > most - give) {
        const double past = away - (most - give);
        boot = boot - Unit(reach) * (past < 2.0 * give ? past * past / (4.0 * give) : past - give);
    }
    Limb(s.hip[over], s.knee[over], rest.sole[over], boot, [&](V3 was, V3) {
        const V3 out = Unit(Way(1.0, -0.10, -0.35)), behind = Unit(Way(0.30, -0.70, -0.65));
        return Mix(Mix(was, out, Smooth(leg / 0.34)), behind, Smooth((leg - 0.42) / 0.58));
    });

    // ---- The head: with the neck, and round over the shoulder of the leg that went, to look back.
    const V3 neckWas = torsoR * (rest.neck - At(b.centre, s.torso)) + torsoT, neckNow = torsoNow * (rest.neck - At(b.centre, s.torso)) + hips + (up * 0.13 + across * (side * 0.08)) * (unit * look);  // (the head held up, clear of the shoulder it looks over)
    const M3 looks = Turn(up, -side * (74.0 * look + 7.0 * whipHead + 4.0 * after) * deg) * Turn(forward, -side * (3.0 * look + 3.0 * whipHead) * deg) *
                     Turn(across, (16.0 * look - 7.0 * wind - 6.0 * home * Swell(amount, 0.05, 0.6)) * deg) * Part(turned, 0.35);
    const double r[9] = { looks.x.x, looks.y.x, looks.z.x, looks.x.y, looks.y.y, looks.z.y, looks.x.z, looks.y.z, looks.z.z };
    std::copy(r, r + 9, head.r);
    Put(neckWas, head.from);
    Put(neckNow, head.to);
    return true;
}

}  // namespace tricks
}  // namespace mxcam
