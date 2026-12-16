// rider_pose.h - the stock rider's bones stood on a 450's pegs, hands on its grips (tricks_test, postfx_test).
#pragma once
#include <algorithm>
#include <cmath>

namespace riderpose {

struct V { double x, y, z; };
inline V operator+(V a, V b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline V operator-(V a, V b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline V operator*(V a, double s) { return { a.x * s, a.y * s, a.z * s }; }
inline double Dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V Cross(V a, V b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline double Len(V a) { return std::sqrt(Dot(a, a)); }
inline V Unit(V a) { return a * (1.0 / Len(a)); }
struct M { V x, y, z; };
inline V operator*(const M& m, V v) { return m.x * v.x + m.y * v.y + m.z * v.z; }
inline M operator*(const M& a, const M& b) { return { a * b.x, a * b.y, a * b.z }; }
inline M Turn(V axis, double deg)
{
    const V a = Unit(axis);
    const double r = deg * 3.14159265358979 / 180, c = std::cos(r), s = std::sin(r);
    const auto Of = [&](V v) { return v * c + Cross(a, v) * s + a * (Dot(a, v) * (1 - c)); };
    return { Of({ 1, 0, 0 }), Of({ 0, 1, 0 }), Of({ 0, 0, 1 }) };
}

// armlower L R, armupper L R, leglower L R, legupper L R, torso (as the game has them).
const float kCentre[27] = { -1.456f, 0.875f, 0.01f, 1.456f, 0.875f, 0.01f, -0.556f, 0.875f, 0.01f, 0.556f, 0.875f, 0.01f,
                            -0.269f, -2.208f, 0.01f, 0.269f, -2.208f, 0.01f, -0.269f, -0.88f, 0.01f, 0.269f, -0.88f, 0.01f,
                            0.0f, -0.88f, 0.01f };
inline V C(int b) { return { kCentre[b * 3], kCentre[b * 3 + 1], kCentre[b * 3 + 2] }; }

struct Pose { float p[27]; float r[81]; };
inline void Set(Pose& o, int b, const M& m, V t)
{
    o.p[b * 3] = float(t.x); o.p[b * 3 + 1] = float(t.y); o.p[b * 3 + 2] = float(t.z);
    const V c[3] = { m.x, m.y, m.z };
    for (int k = 0; k < 3; ++k) {
        o.r[b * 9 + k * 3] = float(c[k].x); o.r[b * 9 + k * 3 + 1] = float(c[k].y); o.r[b * 9 + k * 3 + 2] = float(c[k].z);
    }
}
inline V Carry(const Pose& o, int b, V at)
{
    const float* r = o.r + b * 9;
    const V d = at - C(b);
    return V{ r[0] * d.x + r[3] * d.y + r[6] * d.z, r[1] * d.x + r[4] * d.y + r[7] * d.z, r[2] * d.x + r[5] * d.y + r[8] * d.z } +
           V{ o.p[b * 3], o.p[b * 3 + 1], o.p[b * 3 + 2] };
}
inline V Palm(const Pose& o, int i) { return Carry(o, i, C(i) + V{ i ? 1.18 : -1.18, 0, 0 }); }
inline V Sole(const Pose& o, int i) { return Carry(o, 4 + i, C(4 + i) + V{ 0, -1.65, 0 }); }

// A bone turned so its rest direction (from) goes to (to), its front as near (front) as that allows.
inline M Aim(V from, V to, V restFront, V front)
{
    const auto Frame = [](V a, V f) { const V y = Unit(a), x = Unit(Cross(y, f)); return M{ x, y, Cross(x, y) }; };
    const M a = Frame(from, restFront), b = Frame(to, front);
    const M at{ { a.x.x, a.y.x, a.z.x }, { a.x.y, a.y.y, a.z.y }, { a.x.z, a.y.z, a.z.z } };
    return b * at;
}

// Stood on the pegs, leaning forward, hands on the grips. (The bike's space: feet, y up, -z forward.)
inline Pose Riding(double leanDeg, V hips)
{
    Pose o{};
    const V right{ 1, 0, 0 };
    const M torso = Turn(right, -leanDeg);
    Set(o, 8, torso, hips);
    for (int i = 0; i < 2; ++i) {
        const double side = i ? 1 : -1;
        const V shoulder = torso * (C(2 + i) - C(8)) + hips, grip{ side * 1.12, 2.02, -0.74 };
        const double a = 0.9, f = 1.18;
        V line = grip - shoulder;
        const double d = std::min(Len(line), (a + f) * 0.999);
        line = Unit(line);
        const double s = (d * d + a * a - f * f) / (2 * d), h = std::sqrt(std::max(0.0, a * a - s * s));
        V bend{ side, 0.6, 0 };
        bend = Unit(bend - line * Dot(bend, line));
        const V elbow = shoulder + line * s + bend * h;
        Set(o, 2 + i, Aim({ side, 0, 0 }, elbow - shoulder, { 0, 0, -1 }, { 0, -1, -0.3 }), shoulder);
        Set(o, i, Aim({ side, 0, 0 }, grip - elbow, { 0, 1, 0 }, { 0, 1, 0.2 }), elbow);
        const V hip = torso * (C(6 + i) - C(8)) + hips, peg{ side * 0.55, -0.5, 0.45 };
        const double t = 1.328, n = 1.65;
        V down = peg - hip;
        const double e = std::min(Len(down), (t + n) * 0.999);
        down = Unit(down);
        const double q = (e * e + t * t - n * n) / (2 * e), g = std::sqrt(std::max(0.0, t * t - q * q));
        V front{ side * 0.15, 0, -1 };
        front = Unit(front - down * Dot(front, down));
        const V knee = hip + down * q + front * g;
        Set(o, 6 + i, Aim({ 0, -1, 0 }, knee - hip, { 0, 0, -1 }, { 0, 0.5, -1 }), hip);
        Set(o, 4 + i, Aim({ 0, -1, 0 }, peg - knee, { 0, 0, -1 }, { 0, 0.3, -1 }), knee);
    }
    return o;
}

// The same with the body twisted and rolled, the bars turned (degrees) and the elbows up by more or less.
inline Pose RidingAbout(double leanDeg, double twistDeg, double rollDeg, V hips, double steerDeg, double elbowUp)
{
    Pose o = Riding(leanDeg, hips);
    const M torso = Turn({ 0, 1, 0 }, twistDeg) * Turn({ 0, 0, 1 }, rollDeg) * Turn({ 1, 0, 0 }, -leanDeg);
    Set(o, 8, torso, hips);
    const auto Bent = [](V from, V to, double one, double two, V bend) {  // (the elbow or knee)
        V line = to - from;
        const double d = std::min(Len(line), (one + two) * 0.999), along = (d * d + one * one - two * two) / (2 * d);
        line = Unit(line);
        return from + line * along + Unit(bend - line * Dot(bend, line)) * std::sqrt(std::max(0.0, one * one - along * along));
    };
    for (int i = 0; i < 2; ++i) {
        const double side = i ? 1 : -1;
        const V stem{ 0, 2.02, -0.90 }, grip = Turn({ 0, 1, 0.35 }, steerDeg) * (V{ side * 1.12, 2.02, -0.74 } - stem) + stem;
        const V shoulder = torso * (C(2 + i) - C(8)) + hips, elbow = Bent(shoulder, grip, 0.9, 1.18, { side, elbowUp, 0 });
        Set(o, 2 + i, Aim({ side, 0, 0 }, elbow - shoulder, { 0, 0, -1 }, { 0, -1, -0.3 }), shoulder);
        // (The forearm by the elbow's hinge: never a flip of its own.)
        const V x = Unit(grip - elbow), z = Unit(Cross(elbow - shoulder, grip - elbow));
        Set(o, i, M{ x, Cross(z, x), z } * M{ { side, 0, 0 }, { 0, 1, 0 }, { 0, 0, side } }, elbow);
        const V hip = torso * (C(6 + i) - C(8)) + hips, peg{ side * 0.55, -0.5, 0.45 }, knee = Bent(hip, peg, 1.328, 1.65, { side * 0.15, 0, -1 });
        Set(o, 6 + i, Aim({ 0, -1, 0 }, knee - hip, { 0, 0, -1 }, { 0, 0.5, -1 }), hip);
        Set(o, 4 + i, Aim({ 0, -1, 0 }, peg - knee, { 0, 0, -1 }, { 0, 0.3, -1 }), knee);
    }
    return o;
}

inline Pose Moved(const Pose& o, const M& m, V t)
{
    Pose n{};
    for (int b = 0; b < 9; ++b) {
        const float* r = o.r + b * 9;
        const M own{ { r[0], r[1], r[2] }, { r[3], r[4], r[5] }, { r[6], r[7], r[8] } };
        Set(n, b, m * own, m * V{ o.p[b * 3], o.p[b * 3 + 1], o.p[b * 3 + 2] } + t);
    }
    return n;
}

}  // namespace riderpose
