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
double Clamp01(double t) { return std::min(1.0, std::max(0.0, t)); }
double Smooth(double t) { t = Clamp01(t); return t * t * (3.0 - 2.0 * t); }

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
    out.reach = apart;
    out.onBike = apart > 2.2 && apart < 4.2 && Length(palm[1] - palm[0]) > 1.2 * rest.arm && Length(palm[1] - palm[0]) < 3.6 * rest.arm;
    return true;
}

bool Superman(const Bones& b, const Skeleton& s, const Seat& seat, double amount, float* position, float* rotation, HeadMove& head)
{
    head = HeadMove{};
    std::copy(b.position, b.position + b.count * 3, position);
    std::copy(b.rotation, b.rotation + b.count * 9, rotation);
    if (amount <= 0.0)
        return true;
    const Rest rest = RestOf(b, s);
    if (rest.arm < 1e-4)
        return false;
    const V3 forward = Get(seat.forward), up = Get(seat.up), across = Get(seat.across), pegs = Get(seat.pegs);
    const double arm = rest.arm, fore = kPalmPastElbow * arm, full = arm + fore;
    // The hands go from the bars to the seat one after the other, the body leaves the bike with them; the legs trail
    // it out, and lead it back down.
    const double body = Smooth((amount - 0.05) / 0.95), legs = Smooth((amount - 0.12) / 0.88);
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
        hold[i] = Smooth((amount - (i ? 0.16 : 0.04)) / 0.46);
        palmWas[i] = Carried(b, s.elbow[i], rest.palm[i]);
        palm[i] = Mix(palmWas[i], seatMid + across * (side * kSeatOut * arm), hold[i]) +
                  (across * (side * 0.55) + up * 0.45) * (std::sin(kPi * hold[i]) * arm);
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
    const M3 newTorsoR = Between(torsoR, torsoTarget, body);
    // (On the way: up over the seat before it's back, so it clears it.)
    V3 newTorsoT = Mix(torsoT, hipsTarget, body) + up * (std::sin(kPi * body) * 0.45 * arm);

    // The body no further off than the arms reach.
    const auto Shoulder = [&](int i) { return newTorsoR * (At(b.centre, s.shoulder[i]) - torsoC) + newTorsoT; };
    // (As the game has them they may be stretched a hair further than these measures: that much is let be.)
    double most[2];
    for (int i = 0; i < 2; ++i)
        most[i] = std::max(0.985 * full, std::min(1.1 * full, (1.0 - body) * Length(palmWas[i] - At(b.position, s.shoulder[i]))));
    for (int pass = 0; pass < 12; ++pass)
        for (int i = 0; i < 2; ++i) {
            const V3 to = palm[i] - Shoulder(i);
            const double away = Length(to);
            if (away > most[i])
                newTorsoT = newTorsoT + to * ((away - most[i]) / away);
        }

    const auto Store = [&](int bone, const M3& r, V3 t) {
        float* p = position + bone * 3;
        p[0] = static_cast<float>(t.x);
        p[1] = static_cast<float>(t.y);
        p[2] = static_cast<float>(t.z);
        const M3 m = b.transposed ? Transpose(r) : r;
        float* o = rotation + bone * 9;
        const V3 columns[3] = { m.x, m.y, m.z };
        for (int c = 0; c < 3; ++c) {
            o[c * 3] = static_cast<float>(columns[c].x);
            o[c * 3 + 1] = static_cast<float>(columns[c].y);
            o[c * 3 + 2] = static_cast<float>(columns[c].z);
        }
    };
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
        const double apart = (6.0 + 20.0 * std::sin(kPi * legs)) * kPi / 180.0;  // (wider on the way: clear of the seat)
        const M3 thighOut = Turn({ 0, 0, 1 }, side * apart) * Turn({ 1, 0, 0 }, -26.0 * kPi / 180.0);
        const M3 shinOut = Turn({ 1, 0, 0 }, -(i ? 30.0 : 40.0) * kPi / 180.0);
        const M3 thighR = newTorsoR * Between(thighWas, thighOut, legs);
        const M3 shinR = thighR * Between(shinWas, shinOut, legs);
        const V3 hipSlip = At(b.position, thigh) - (torsoR * (thighC - torsoC) + torsoT);
        const V3 newHip = newTorsoR * (thighC - torsoC) + newTorsoT + newTorsoR * (toTorso * hipSlip) * (1.0 - legs);
        Store(thigh, thighR, newHip);
        Store(shin, shinR, thighR * (shinC - thighC) + newHip);
    }

    // ---- The head: it goes with the neck, and looks on ahead as it was - only part of the body's turn.
    const V3 neckWas = torsoR * (rest.neck - torsoC) + torsoT, neckNow = newTorsoR * (rest.neck - torsoC) + newTorsoT;
    const M3 turned = Part(newTorsoR * Transpose(torsoR), 0.3);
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
    const double backBy = t.amount * kBackSeconds + kLandSpare;  // (from here, sat again in time for the landing)
    if (t.going) {
        if (!held || airLeft <= backBy + dt)
            t.going = false;
    } else if (held && !t.spent && airLeft > kLeastAir) {
        t.going = true;
        t.spent = true;
    }
    if (t.going)
        t.amount = std::min(1.0, t.amount + dt / kOutSeconds);
    else {
        // (The landing sooner than seen - a hill in the way: back all the quicker.)
        const double left = std::max(0.08, airLeft - kLandSpare * 0.5);
        const double rate = airLeft < backBy ? std::max(1.0 / kBackSeconds, t.amount / left) : 1.0 / kBackSeconds;
        t.amount = std::max(0.0, t.amount - dt * rate);
    }
    return t.amount;
}

}  // namespace tricks
}  // namespace mxcam
