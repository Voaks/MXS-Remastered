// fingers.cpp - see fingers.h
#include "fingers.h"
#include <algorithm>
#include <cmath>

namespace mxcam {
namespace fingers {
namespace {

constexpr double kElbow[3] = { -1.456, 0.875, 0.01 };  // the forearm's bone in hand_shape.h's poses
constexpr int kIndex = 0, kThumb = 4;

// Each ring's share of the three joints' turns (its knuckle's, its middle joint's, its last joint's), by ring
// from the tip: half at the joint itself, so the glove bends round it and doesn't crease.
constexpr float kShare[kFingers][3][8] = {
    { { 1, 1, 1, 1, 1, .95f, .5f, .1f }, { 1, 1, 1, .9f, .5f, .08f, 0, 0 }, { 1, .85f, .45f, .08f, 0, 0, 0, 0 } },
    { { 1, 1, 1, 1, .95f, .5f, .2f, 0 }, { 1, 1, .9f, .5f, .08f, 0, 0, 0 }, { 1, .5f, .08f, 0, 0, 0, 0, 0 } },
    { { 1, 1, 1, 1, .95f, .5f, .2f, 0 }, { 1, 1, .9f, .5f, .08f, 0, 0, 0 }, { 1, .5f, .08f, 0, 0, 0, 0, 0 } },
    { { 1, 1, 1, 1, .9f, .55f, .2f, 0 }, { 1, 1, .85f, .45f, .08f, 0, 0, 0 }, { 1, .5f, .08f, 0, 0, 0, 0, 0 } },
    { { 1, 1, .9f, .55f, .2f, .05f, 0, 0 }, { 1, .5f, .05f, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0, 0, 0 } },
};
// The rings the joints are in the middle of.
constexpr int kJointRing[kFingers][3] = { { 6, 4, 2 }, { 5, 3, 1 }, { 5, 3, 1 }, { 5, 3, 1 }, { 3, 1, 0 } };

// The hand's poses, chosen by eye on the glove itself (degrees from how it's modelled): the index finger's for
// each shape (first, out on the lever; the rest, curled), the others' the same in all.
constexpr float kOpenIndex[2][3] = { { 5, 8, 8 }, { 42, 60, 20 } };
constexpr float kOpen[3][3] = { { 42, 60, 20 }, { 42, 60, 20 }, { 40, 60, 20 } };
constexpr float kFlickIndex[2][3] = { { 12, 18, 10 }, { 55, 78, 28 } };
constexpr float kFlick[3][3] = { { 54, 78, 28 }, { 54, 78, 28 }, { 50, 76, 28 } };
// (The pinch: worked out, so the two tips meet with the film between.)
constexpr float kPinchIndex[kShapes][3] = { { -14.1f, -35.9f, -22.9f }, { 51.8f, 0.0f, -24.1f }, { 51.5f, -10.1f, -7.6f }, { 51.5f, -10.1f, -7.6f } };
constexpr float kPinchThumb[kShapes][2] = { { -2.3f, -0.9f }, { -12.9f, -4.6f }, { -18.6f, 0.7f }, { -18.6f, 0.7f } };
constexpr float kPinch[3][3] = { { 20, 30, 10 }, { 17, 28, 10 }, { 15, 25, 10 } };
constexpr float kOpenThumb[2] = { 20, 10 }, kFlickThumb[2] = { 28, 14 };

double Smooth(double x)
{
    x = std::min(1.0, std::max(0.0, x));
    return x * x * (3.0 - 2.0 * x);
}

void Middle(int shape, int finger, int ring, double out[3])
{
    double sum[3] = {};
    int n = 0;
    for (int i = 0; i < kPoints; ++i)
        if (kFinger[i] == finger && kRing[i] == ring) {
            for (int c = 0; c < 3; ++c)
                sum[c] += kShape[shape][i][c] * 1e-4;
            ++n;
        }
    for (int c = 0; c < 3; ++c)
        out[c] = n ? sum[c] / n : 0.0;
}

void Cross(const double a[3], const double b[3], double out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

void Turn(const float axis[3], double angle, const float* about, float v[3])
{
    const double c = std::cos(angle), s = std::sin(angle);
    double d[3], x[3];
    for (int k = 0; k < 3; ++k)
        d[k] = v[k] - (about ? about[k] : 0.0f);
    const double a[3] = { axis[0], axis[1], axis[2] };
    Cross(a, d, x);
    const double along = (a[0] * d[0] + a[1] * d[1] + a[2] * d[2]) * (1.0 - c);
    for (int k = 0; k < 3; ++k)
        v[k] = static_cast<float>((about ? about[k] : 0.0f) + d[k] * c + x[k] * s + a[k] * along);
}

}  // namespace

int Match(const std::vector<float>& points, const float elbow[3], double scale, std::vector<float>& table)
{
    const size_t n = points.size() / 3;
    table.assign(n * 4, 0.0f);
    for (size_t i = 0; i < n; ++i)
        table[i * 4] = -1.0f;
    if (!(scale > 1e-6))
        return -1;
    // The points about where the glove is, in hand_shape.h's units.
    struct Near { size_t i; float p[3]; };
    std::vector<Near> near;
    for (size_t i = 0; i < n; ++i) {
        Near q{ i, {} };
        for (int c = 0; c < 3; ++c)
            q.p[c] = static_cast<float>(((points[i * 3 + c] - elbow[c]) / scale + kElbow[c]) * 1e4);
        if (q.p[0] < -23300.0f && q.p[0] > -29800.0f && q.p[1] > 6600.0f && q.p[1] < 10700.0f && q.p[2] > -2000.0f && q.p[2] < 2600.0f)
            near.push_back(q);
    }
    if (near.size() < 150)
        return -1;
    const auto Apart2 = [](const std::int16_t a[3], const float b[3]) {
        const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
        return x * x + y * y + z * z;
    };
    // The pose whose every point has one of the gear's on it (a gear with more - an armguard, a logo - has them too).
    int best = -1;
    double least = 1e30;
    for (int shape = 0; shape < kShapes; ++shape) {
        double off = 0;
        for (int i = 0; i < kPoints; ++i) {
            float d2 = 1e12f;
            for (const Near& q : near)
                d2 = std::min(d2, Apart2(kShape[shape][i], q.p));
            off += std::sqrt(std::min(d2, 1e6f));
        }
        if (off < least) {
            least = off;
            best = shape;
        }
    }
    if (least / kPoints > 60.0)  // (2 mm off it on the average: another glove, not known)
        return -1;
    for (const Near& q : near) {
        int closest = 0;
        float d2 = 1e12f;
        for (int i = 0; i < kPoints; ++i) {
            const float e = Apart2(kShape[best][i], q.p);
            if (e < d2) {
                d2 = e;
                closest = i;
            }
        }
        if (d2 > 250.0f * 250.0f || kRing[closest] >= 8)  // (the palm, the cuff)
            continue;
        float* t = &table[q.i * 4];
        t[0] = kFinger[closest];
        for (int j = 0; j < 3; ++j)
            t[1 + j] = kShare[kFinger[closest]][j][kRing[closest]];
    }
    return best;
}

Rig RigOf(int shape, const float elbow[3], double scale)
{
    Rig rig;
    for (int f = 0; f < kFingers; ++f) {
        double at[4][3];
        for (int j = 0; j < 3; ++j)
            Middle(shape, f, kJointRing[f][j], at[j]);
        Middle(shape, f, 0, at[3]);
        // The axis: square to the plane the finger's curled in.
        double axis[3] = {};
        const int bends[3][3] = { { 0, 1, 2 }, { 1, 2, 3 }, { 0, 1, 3 } };
        for (const auto& b : bends) {
            double u[3], v[3], x[3];
            for (int c = 0; c < 3; ++c) {
                u[c] = at[b[1]][c] - at[b[0]][c];
                v[c] = at[b[2]][c] - at[b[1]][c];
            }
            Cross(u, v, x);
            for (int c = 0; c < 3; ++c)
                axis[c] -= x[c];
        }
        const double length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
        for (int c = 0; c < 3; ++c) {
            rig.axis[f][c] = static_cast<float>(length > 1e-9 ? axis[c] / length : c == 2 ? -1.0 : 0.0);
            for (int j = 0; j < 3; ++j)
                rig.joint[f * 3 + j][c] = static_cast<float>((at[j][c] - kElbow[c]) * scale + elbow[c]);
        }
    }
    return rig;
}

Angles Tear(int shape, double t, double back, double share)
{
    Angles out;
    if (shape < 0 || shape >= kShapes || share <= 0.0)
        return out;
    const int lever = shape == 0 ? 0 : 1;
    for (int f = 0; f < kFingers; ++f) {
        // (Not all at once: the index finger leads, the little one last; back round the grip the other way.)
        const double late = f == kThumb ? 0.01 : 0.014 * f, early = f == kThumb ? 0.03 : 0.014 * (3 - f);
        const double open = Smooth((t - late) / 0.15), pinch = Smooth((t - 0.27 - late) / 0.16) * (1.0 - Smooth((t - 0.695 - 0.5 * late) / 0.07));
        const double flick = Smooth((t - 0.695 - 0.5 * late) / 0.07) * (1.0 - Smooth((t - 0.82 - late) / 0.24));
        const double held = 1.0 - Smooth((t - (back - 0.20 + early)) / 0.16);
        for (int j = 0; j < 3; ++j) {
            const bool thumb = f == kThumb;
            const double a = thumb ? (j < 2 ? kOpenThumb[j] : 0.0f) : f == kIndex ? kOpenIndex[lever][j] : kOpen[f - 1][j];
            const double b = thumb ? (j < 2 ? kPinchThumb[shape][j] : 0.0f) : f == kIndex ? kPinchIndex[shape][j] : kPinch[f - 1][j];
            const double c = thumb ? (j < 2 ? kFlickThumb[j] : 0.0f) : f == kIndex ? kFlickIndex[lever][j] : kFlick[f - 1][j];
            out.degrees[f][j] = static_cast<float>((a + (b - a) * pinch + (c - a) * flick) * open * held * std::min(1.0, share));
        }
    }
    return out;
}

void Pinch(int shape, double out[3])
{
    const Angles a = Tear(std::max(0, std::min(kShapes - 1, shape)), 0.6, 2.0, 1.0);
    const float elbow[3] = { 0, 0, 0 };
    const int s = std::max(0, std::min(kShapes - 1, shape));
    const Rig rig = RigOf(s, elbow, 1.0);
    double middle[3] = {};
    for (int f : { kIndex, kThumb }) {
        double tip[3];
        Middle(s, f, 0, tip);
        float p[3];
        for (int c = 0; c < 3; ++c)
            p[c] = static_cast<float>(tip[c] - kElbow[c]);
        const float texel[4] = { static_cast<float>(f), kShare[f][0][0], kShare[f][1][0], kShare[f][2][0] };
        Bend(rig, a, texel, p, nullptr);
        for (int c = 0; c < 3; ++c)
            middle[c] += 0.5 * p[c];
    }
    std::copy(middle, middle + 3, out);
}

void Bend(const Rig& rig, const Angles& a, const float texel[4], float p[3], float* n)
{
    const int f = static_cast<int>(std::floor(texel[0] + 0.5f));
    if (f < 0 || f >= kFingers)
        return;
    for (int j = 2; j >= 0; --j) {  // (the last joint first: each about where it is at rest)
        const double angle = a.degrees[f][j] * texel[1 + j] * 3.14159265358979 / 180.0;
        Turn(rig.axis[f], angle, rig.joint[f * 3 + j], p);
        if (n)
            Turn(rig.axis[f], angle, nullptr, n);
    }
}

}  // namespace fingers
}  // namespace mxcam
