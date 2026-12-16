// tricks_test.cpp - the superman's pose maths (src/tricks.cpp), without the game.
//
// A rider stood on a bike's pegs, its hands on the grips (the stock rider's bones, a 450's pegs and grips), the
// bike turned every which way. Checked: the trick at 0 is the game's own pose exactly; the hands end up
// on the sides of the seat, the bones keep their lengths and nothing jumps all the way through; the body ends up behind the bike;
// the timing is back on the bike before it lands.
//   tricks_test            the checks
//   tricks_test out.txt    and the bones at a few amounts (bike level, no turn), to draw them with
// Build: cl /O2 /EHsc /std:c++17 tests\tricks_test.cpp src\tricks.cpp src\fingers.cpp
#include "../src/fingers.h"
#include "../src/tricks.h"
#include "rider_pose.h"
#include "hand_mesh.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace mxcam;
using namespace riderpose;

namespace {

int g_failed = 0;
void Check(bool ok, const char* what, double value = 0)
{
    if (!ok)
        ++g_failed;
    printf("%s  %s (%.4f)\n", ok ? "PASS" : "FAIL", what, value);
}

}  // namespace

int main(int argc, char** argv)
{
    const struct { const char* name; double lean; V hips; } stances[] = {
        { "stood up", 42, { 0, 2.35, 1.15 } }, { "sat", 24, { 0, 1.85, 0.95 } }, { "over the bars", 55, { 0, 2.6, 0.75 } },
    };
    for (const auto& stance : stances) {
        printf("-- %s\n", stance.name);
        double grip = 0, length = 0, jump = 0, zero = 0, low = 1e9, back = -1e9, forwardOff = 0, same = 0;
        for (int turn = 0; turn < 4; ++turn) {
            const M m = turn == 0 ? Turn({ 1, 0, 0 }, 0) : turn == 1 ? Turn({ 0, 0, 1 }, 80) : turn == 2 ? Turn({ 1, 0, 0 }, 170) : Turn({ 0.3, 1, 0.2 }, 130);
            const V move{ 400.0 * turn, 30, -900.0 * turn };
            const Pose ride = Moved(Riding(stance.lean, stance.hips), m, move);
            for (int way = 0; way < 4; ++way) {  // (the game's two layouts, out and back)
                const int transposed = way % 2;
                const double home = way / 2;
                Pose sent = ride;
                if (transposed)
                    for (int b = 0; b < 9; ++b)
                        for (int r = 0; r < 3; ++r)
                            for (int c = 0; c < 3; ++c)
                                sent.r[b * 9 + r * 3 + c] = ride.r[b * 9 + c * 3 + r];
                const tricks::Bones bones{ 9, kCentre, sent.p, sent.r, transposed != 0 };
                tricks::Skeleton s;
                tricks::Seat seat;
                if (!tricks::Find(bones, s) || !tricks::FindSeat(bones, s, seat) || !seat.onBike) {
                    Check(false, "the rider is found on its bike", seat.reach);
                    continue;
                }
                const V f{ seat.forward[0], seat.forward[1], seat.forward[2] }, f0 = m * V{ 0, 0, -1 };
                forwardOff = std::max(forwardOff, std::acos(std::min(1.0, Dot(f, f0))) * 57.2958);
                Pose last{};
                for (int step = 0; step <= 200; ++step) {
                    Pose out{};
                    tricks::HeadMove head;
                    tricks::Superman(bones, s, seat, step / 200.0, home, 0.8, out.p, out.r, head);
                    if (transposed)
                        for (int b = 0; b < 9; ++b)
                            for (int r = 0; r < 3; ++r)
                                for (int c = r + 1; c < 3; ++c)
                                    std::swap(out.r[b * 9 + r * 3 + c], out.r[b * 9 + c * 3 + r]);
                    if (step == 0)
                        for (int k = 0; k < 81; ++k)
                            zero = std::max(zero, double(std::fabs(out.r[k] - ride.r[k])) + (k < 27 ? std::fabs(out.p[k] - ride.p[k]) : 0.0));
                    for (int i = 0; i < 2; ++i) {
                        if (step == 200)  // (the seat's side where it is on the bike, turned and moved with it)
                            grip = std::max(grip, Len(Palm(out, i) - (m * V{ i ? 0.36 : -0.36, 1.15, 1.4 } + move)));
                        if (step > 0)
                            jump = std::max(jump, Len(Palm(out, i) - Palm(last, i)));
                        // (Each joint carried by the bone above it where the bone below has it.)
                        length = std::max(length, Len(Carry(out, 2 + i, C(i)) - V{ out.p[i * 3], out.p[i * 3 + 1], out.p[i * 3 + 2] }));
                        length = std::max(length, Len(Carry(out, 6 + i, C(4 + i)) - V{ out.p[12 + i * 3], out.p[13 + i * 3], out.p[14 + i * 3] }));
                        length = std::max(length, Len(Carry(out, 8, C(2 + i)) - V{ out.p[6 + i * 3], out.p[7 + i * 3], out.p[8 + i * 3] }));
                        length = std::max(length, Len(Carry(out, 8, C(6 + i)) - V{ out.p[18 + i * 3], out.p[19 + i * 3], out.p[20 + i * 3] }));
                        if (step > 0)
                            jump = std::max(jump, std::max(Len(Sole(out, i) - Sole(last, i)), Len(V{ out.p[i * 3], out.p[i * 3 + 1], out.p[i * 3 + 2] } - V{ last.p[i * 3], last.p[i * 3 + 1], last.p[i * 3 + 2] })));
                        if (step == 200) {
                            const V up = m * V{ 0, 1, 0 }, g{ seat.grips[0], seat.grips[1], seat.grips[2] };
                            low = std::min(low, Dot(Sole(out, i) - g, up));
                            back = std::max(back, Dot(Sole(out, i) - g, f0));
                        }
                    }
                    if (step == 200 && way == 0)
                        same = Dot(V{ out.p[24], out.p[25], out.p[26] } - V{ seat.grips[0], seat.grips[1], seat.grips[2] }, f0);
                    last = out;
                }
            }
        }
        Check(zero < 1e-5, "at 0 it's the game's own pose", zero);
        Check(grip < 0.25, "the hands end up on the seat's sides (ft off)", grip);
        Check(length < 0.01, "the bones keep their lengths (ft)", length);
        Check(jump < 0.15, "nothing jumps (ft a 200th of the way)", jump);
        Check(low > 0.8, "the feet end up over the bars (ft)", low);
        Check(back < -5.0, "and well behind them (ft)", back);
        Check(same < -2.8, "the hips behind them (ft)", same);
        Check(forwardOff < 12.0, "the bike's forward, from hands and feet (deg off)", forwardOff);
    }

    printf("-- the timing\n");
    // Held the whole jump: out, and sat again before it lands, whatever the jump.
    for (double air : { 0.6, 0.9, 1.4, 2.5 }) {
        tricks::Timing t;
        double most = 0, end = 1;
        for (double now = 0; now < air; now += 1.0 / 120) {
            most = std::max(most, tricks::Step(t, 1.0 / 120, true, air - now));
            if (air - now < 0.06)
                end = std::min(end, t.amount);
        }
        Check(end <= 0.001, "sat again before landing", end);
        Check(air < tricks::kLeastAir ? most == 0 : most > 0.3, air < 0.75 ? "not on a short hop" : "out on a jump", most);
    }
    {
        tricks::Timing t;
        for (int i = 0; i < 150; ++i)
            tricks::Step(t, 1.0 / 120, true, 5);
        Check(t.amount > 0.999, "all the way out, held", t.amount);
        for (int i = 0; i < 150; ++i)
            tricks::Step(t, 1.0 / 120, false, 5);
        Check(t.amount < 0.001, "let go: back", t.amount);
        for (int i = 0; i < 150; ++i)
            tricks::Step(t, 1.0 / 120, true, 5);
        for (int i = 0; i < 150; ++i)
            tricks::Step(t, 1.0 / 120, true, -1);
        Check(t.amount < 0.001, "landed early: back", t.amount);
        for (int i = 0; i < 150; ++i)
            tricks::Step(t, 1.0 / 120, true, 5);
        Check(t.amount < 0.001, "still held from the last jump: not again", t.amount);
    }

    // Smooth: on jumps like the user's, nothing jolts, snaps round or rushes - let go at any moment, or held.
    {
        const Pose ride = Riding(stances[0].lean, stances[0].hips);
        const tricks::Bones bones{ 9, kCentre, ride.p, ride.r, false };
        tricks::Skeleton s;
        tricks::Seat seat;
        tricks::Find(bones, s);
        tricks::FindSeat(bones, s, seat);
        double fast = 0, jolt = 0, spin = 0, late = 0;
        const double dt = 1.0 / 240;
        for (double air : { 2.0, 2.5 })
            for (double let = 0.15; let < 2.6; let += 0.15) {
                tricks::Timing t;
                V before[2][5] = {};
                Pose last{};
                int n = 0;
                for (double now = 0; now < air; now += dt, ++n) {
                    tricks::Step(t, dt, now < let, air - now);
                    Pose o{};
                    tricks::HeadMove head;
                    tricks::Superman(bones, s, seat, t.amount, t.home, t.seconds, o.p, o.r, head);
                    const V at[5] = { Palm(o, 0), Palm(o, 1), V{ o.p[24], o.p[25], o.p[26] }, Sole(o, 0), Sole(o, 1) };
                    for (int k = 0; k < 5; ++k) {
                        if (n > 0)
                            fast = std::max(fast, Len(at[k] - before[0][k]) / dt);
                        if (n > 1)
                            jolt = std::max(jolt, Len(at[k] - before[0][k] * 2 + before[1][k]) / (dt * dt));
                        before[1][k] = before[0][k];
                        before[0][k] = at[k];
                    }
                    for (int b = 0; b < 9 && n > 0; ++b) {
                        double trace = 0;
                        for (int k = 0; k < 9; ++k)
                            trace += double(o.r[b * 9 + k]) * last.r[b * 9 + k];
                        spin = std::max(spin, std::acos(std::min(1.0, (trace - 1) / 2)) * 57.2958 / dt);
                    }
                    last = o;
                }
                late = std::max(late, t.amount);
            }
        Check(fast < 26, "no part of the rider rushes (ft/s)", fast);
        Check(jolt < 400, "nothing jolts (ft/s^2)", jolt);
        Check(spin < 500, "no limb snaps round (deg/s)", spin);
        Check(late < 0.001, "home before landing, let go whenever", late);
    }

    // In the air or not: your rider's lean mid-jump reads as a landing for a tenth of a second (seen in the game, 4 to 6 m
    // up), and the trick goes on through it; a real landing ends it at once, a bridge the heightmap hasn't got a little after.
    printf("-- in the air\n");
    {
        const double dt = 1.0 / 120;
        const auto Fly = [&](bool known, double from, double to, double late) {  // "rolling" from..to; the fall seen this late
            tricks::Flight f;
            tricks::Timing t;
            double most = 0;
            for (double now = 0; now < 2.6; now += dt) {
                const double height = 0.2 + 12.0 * now - 4.9 * now * now, left = (12.0 + std::sqrt(144.0 + 4 * 4.9 * 0.2)) / 9.8 - now;
                const bool rolling = now < late || (now >= from && now < to);
                const bool air = tricks::StepFlight(f, dt, rolling, known, height);
                tricks::Step(t, dt, now < 1.0, !air ? -1.0 : known ? left : 10.0);
                if (now < 1.2)
                    most = std::max(most, t.amount);
            }
            return most;
        };
        Check(Fly(true, 9, 9, 0.25) > 0.999, "a jump as it should be: all the way out", Fly(true, 9, 9, 0.25));
        double least = 1;
        for (double at = 0.2; at < 1.0; at += 0.05)
            least = std::min(least, Fly(true, at, at + 0.11, 0.15));
        Check(least > 0.85, "a false landing high up, at any moment: the trick goes on", least);
        Check(Fly(false, 0.6, 0.71, 0.15) > 0.85, "with no heightmap either", Fly(false, 0.6, 0.71, 0.15));
        tricks::Flight f;
        for (int i = 0; i < 60; ++i)
            tricks::StepFlight(f, dt, false, true, 3.0);
        Check(!tricks::StepFlight(f, dt, true, true, 0.1), "a real landing: at once", 0);
        double bridge = 0;
        for (tricks::StepFlight(f, dt, false, true, 3.0); tricks::StepFlight(f, dt, true, true, 3.0) && bridge < 2;)
            bridge += dt;
        Check(bridge < 0.45, "on a bridge the heightmap hasn't got: a moment later (s)", bridge);
        tricks::Flight riding;
        bool air = false;
        for (int i = 0; i < 600; ++i)
            air = air || tricks::StepFlight(riding, dt, true, true, 0.05 + 0.3 * std::fabs(std::sin(i * 0.1)));
        Check(!air, "riding along the ground: never", 0);
    }

    // Which way it's whipped: the bike turned and laid over in the air, flying any way there is, the bars turned as well.
    printf("-- the whip\n");
    const auto Smooth01 = [](double t) { t = std::min(1.0, std::max(0.0, t)); return t * t * (3.0 - 2.0 * t); };
    for (int heading = 0; heading < 360; heading += 45)
        for (int way = -1; way <= 1; ++way) {
            tricks::Whip w;
            int early = 0, full = 0;
            for (int n = 0; n <= 80; ++n) {
                const double t = n / 120.0, out = Smooth01((t - 0.10) / 0.6), over = Smooth01(t / 0.35);
                // (Turned to the right is round -y; laid over to the right, its right side down.)
                const M turn = Turn({ 0, 1, 0 }, heading - way * 45.0 * out) * Turn({ 1, 0, 0 }, 15) * Turn({ 0, 0, 1 }, -way * 40.0 * over);
                const Pose p = Moved(Riding(42, { 0, 2.35, 1.15 }), turn, { 0, 0, 0 });
                const tricks::Bones bones{ 9, kCentre, p.p, p.r, false };
                tricks::Skeleton s;
                tricks::Seat seat;
                if (!tricks::Find(bones, s) || !tricks::FindSeat(bones, s, seat))
                    Check(false, "the rider is found on its bike");
                const V fly = Turn({ 0, 1, 0 }, heading) * V{ 0, 0, -39 };
                const double v[3] = { fly.x, 12.0 - 32.0 * t, fly.z };
                tricks::StepWhip(w, 5.0 + t, seat, v, 3.2808);
                if (n == 24)
                    early = tricks::WhipWay(w);
            }
            full = tricks::WhipWay(w);
            if (early != way || full != way)
                Check(false, "the way it's whipped", heading);
        }
    Check(true, "right, left and straight, told 0.2 s in and at the full of it");

    // The nac-nac, let go at any moment or held till the landing, off either side, in every stance, the bike turned and in both
    // layouts: the game's own pose at either end, the hands and the one boot where they are, nothing jolted, the leg round
    // the bike and not through it, and the two sides each other's mirror.
    printf("-- the nac-nac\n");
    for (const auto& stance : stances) {
        double zero = 0, end = 0, planted = 0, stretch = 0, fast = 0, jolt = 0, spin = 0, body = 0, through = 9, overBy = 9, far = 0, look = 0, mirror = 0, late = 0, slid = 0, twist = 0, twistWas = 0, pivot = 0;
        const double dt = 1.0 / 240;
        for (int way = 0; way < 4; ++way) {
            const bool transposed = way >= 2;
            const double side = way % 2 ? -1 : 1;
            const M m = way == 0 ? Turn({ 1, 0, 0 }, 0) : way == 1 ? Turn({ 0, 0, 1 }, 70) : way == 2 ? Turn({ 1, 0.3, 0 }, 150) : Turn({ 0, 1, 0 }, 200);
            const V move{ 300.0 * way, 20, -500.0 * way };
            const Pose ride = Moved(Riding(stance.lean, stance.hips), m, move);
            const auto Flip = [&](Pose& p) {
                if (transposed)
                    for (int b = 0; b < 9; ++b)
                        for (int r = 0; r < 3; ++r)
                            for (int c = r + 1; c < 3; ++c)
                                std::swap(p.r[b * 9 + r * 3 + c], p.r[b * 9 + c * 3 + r]);
            };
            Pose sent = ride;
            Flip(sent);
            const tricks::Bones bones{ 9, kCentre, sent.p, sent.r, transposed };
            tricks::Skeleton s;
            tricks::Seat seat;
            if (!tricks::Find(bones, s) || !tricks::FindSeat(bones, s, seat)) {
                Check(false, "the rider is found on its bike");
                continue;
            }
            const int over = side > 0 ? 1 : 0, stay = 1 - over;
            const V pegs = (Sole(ride, 0) + Sole(ride, 1)) * 0.5, right{ seat.across[0], seat.across[1], seat.across[2] }, up{ seat.up[0], seat.up[1], seat.up[2] },
                    ahead{ seat.forward[0], seat.forward[1], seat.forward[2] };
            for (double air : { 1.1, 1.9, 2.6 })
                for (double let = 0.2; let < 2.7; let += 0.3) {
                    tricks::Timing t;
                    Pose last{};
                    V before[2][3] = {};
                    int n = 0;
                    double most = 0;
                    for (double now = 0; now < air; now += dt, ++n) {
                        tricks::Step(t, dt, now < let, air - now);
                        Pose o{};
                        tricks::HeadMove head;
                        tricks::NacNac(bones, s, seat, t.amount, t.home, t.seconds, side, o.p, o.r, head);
                        Flip(o);
                        if (way == 0 && n % 12 == 0) {  // (the other leg, on the same bike: mirrored)
                            Pose other{};
                            tricks::HeadMove otherHead;
                            tricks::NacNac(bones, s, seat, t.amount, t.home, t.seconds, -side, other.p, other.r, otherHead);
                            for (int i = 0; i < 2; ++i) {
                                const V a = Sole(o, i), b = Sole(other, 1 - i);
                                mirror = std::max(mirror, Len(a - V{ -b.x, b.y, b.z }));
                            }
                        }
                        for (int k = 0; k < 108; ++k) {
                            const double e = k < 27 ? std::fabs(o.p[k] - ride.p[k]) : std::fabs(o.r[k - 27] - ride.r[k - 27]);
                            if (n == 0)
                                zero = std::max(zero, e);
                            else if (t.amount <= 0)
                                end = std::max(end, e);
                        }
                        planted = std::max({ planted, Len(Palm(o, 0) - Palm(ride, 0)), Len(Palm(o, 1) - Palm(ride, 1)) });
                        slid = std::max(slid, Len(Sole(o, stay) - Sole(ride, stay)));
                        // (The leg on the peg: its thigh's turn about its own length against the hips - a hip gives some 50
                        // degrees before it looks torn off - and how far the boot's turned on its peg.)
                        const auto Twist = [&](const Pose& p) {
                            const auto Of = [&](int c, int d) { double sum = 0; for (int k = 0; k < 3; ++k) sum += double(p.r[72 + c * 3 + k]) * p.r[(6 + stay) * 9 + d * 3 + k]; return sum; };
                            const double w = std::sqrt(std::max(0.0, 1 + Of(0, 0) + Of(1, 1) + Of(2, 2))) / 2, a = 2 * std::atan2((Of(0, 2) - Of(2, 0)) / (4 * w + 1e-9), w) * 57.2958;
                            return std::fabs(std::remainder(a, 360.0));
                        };
                        twist = std::max(twist, Twist(o));
                        twistWas = std::max(twistWas, Twist(ride));
                        double same = 0;
                        for (int k = 0; k < 9; ++k)
                            same += double(o.r[(4 + stay) * 9 + k]) * ride.r[(4 + stay) * 9 + k];
                        pivot = std::max(pivot, std::acos(std::min(1.0, (same - 1) / 2)) * 57.2958);
                        for (int i = 0; i < 2; ++i) {
                            const auto Bone = [&](int b) { return V{ o.p[b * 3], o.p[b * 3 + 1], o.p[b * 3 + 2] }; };
                            stretch = std::max({ stretch, Len(Carry(o, 2 + i, C(i)) - Bone(i)), Len(Carry(o, 6 + i, C(4 + i)) - Bone(4 + i)),
                                                 Len(Carry(o, 8, C(2 + i)) - Bone(2 + i)), Len(Carry(o, 8, C(6 + i)) - Bone(6 + i)) });
                        }
                        // (The bike, off the middle of its pegs, roughly a 450: the seat and fender, and the side panels and the
                        // exhaust under them. The leg's middle line this far out of it: 0.2 is the leg itself.)
                        const V knee{ o.p[(4 + over) * 3], o.p[(4 + over) * 3 + 1], o.p[(4 + over) * 3 + 2] }, hip{ o.p[(6 + over) * 3], o.p[(6 + over) * 3 + 1], o.p[(6 + over) * 3 + 2] };
                        const V boot = Sole(o, over);
                        for (int k = t.amount > 0.4 ? 0 : 7; k <= 20 && t.amount > 0.22; ++k) {  // (nearly home its thigh's beside the seat again)
                            const V at = (k < 7 ? hip + (knee - hip) * (0.4 + 0.1 * k) : knee + (boot - knee) * ((k - 6) / 14.0)) - pegs;
                            const double x = std::fabs(Dot(at, right)), y = Dot(at, up), z = -Dot(at, ahead);
                            const auto Box = [&](double wide, double low, double high, double from, double to) {
                                const V d{ std::max(0.0, x - wide), std::max({ 0.0, low - y, y - high }), std::max({ 0.0, from - z, z - to }) };
                                return Len(d);
                            };
                            through = std::min({ through, Box(0.27, 0.3, 1.74, -0.3, 2.8), Box(0.52, 0.8, 1.6, 0.6, 2.0) });
                        }
                        if (std::fabs(Dot(boot - pegs, right)) < 0.3 && t.amount > 0.3)
                            overBy = std::min(overBy, Dot(boot - pegs, up) - 1.78);
                        far = std::max(far, -side * Dot(boot - pegs, right));
                        most = std::max(most, t.amount);
                        look = std::max(look, std::acos(std::min(1.0, (head.r[0] + head.r[4] + head.r[8] - 1) / 2)) * 57.2958);
                        const V at[3] = { boot, V{ o.p[24], o.p[25], o.p[26] }, Carry(o, 8, V{ 0, 0.995, 0.01 }) };
                        for (int k = 0; k < 3; ++k) {
                            if (n > 0)
                                fast = std::max(fast, Len(at[k] - before[0][k]) / dt);
                            if (n > 1)
                                jolt = std::max(jolt, Len(at[k] - before[0][k] * 2 + before[1][k]) / (dt * dt));
                            before[1][k] = before[0][k];
                            before[0][k] = at[k];
                        }
                        for (int b = 0; b < 9 && n > 0; ++b) {
                            double trace = 0;
                            for (int k = 0; k < 9; ++k)
                                trace += double(o.r[b * 9 + k]) * last.r[b * 9 + k];
                            double& most1 = b == 4 + over || b == 6 + over ? spin : body;
                            most1 = std::max(most1, std::acos(std::min(1.0, (trace - 1) / 2)) * 57.2958 / dt);
                        }
                        last = o;
                    }
                    late = std::max(late, t.amount);
                }
        }
        printf("   %s\n", stance.name);
        Check(zero < 1e-4 && end < 1e-4, "it starts and ends at the game's own pose", std::max(zero, end));
        Check(late < 0.001, "home before landing, let go whenever", late);
        Check(planted < 0.03, "the hands stay where they are (ft)", planted);
        Check(slid > 0.1 && slid < 0.25, "the other boot stays on its peg, out to the end of it (ft)", slid);
        Check(twist < std::max(50.0, twistWas + 5), "and its leg turned with the hips (deg against them)", twist);
        Check(pivot > 15, "the boot round with it (deg)", pivot);
        Check(stretch < 0.02, "the joints hold together (ft)", stretch);
        Check(far > 1.6, "the leg's stretched out off the other side (ft)", far);
        Check(overBy > 0.6, "its boot goes over the fender (ft above it)", overBy);
        Check(through > 0.08, "and the leg not through the bike (ft its middle's off it)", through);
        Check(look > 80 && look < 110, "the head looks out to the side (deg)", look);
        Check(fast < 40, "nothing rushes, on the shortest jump either (ft/s)", fast);
        Check(jolt < 800, "nothing jolts (ft/s^2)", jolt);
        Check(spin < 1400, "the leg doesn't snap over (deg/s)", spin);
        Check(body < 450, "nor the rest of the rider (deg/s)", body);
        Check(mirror < 0.05, "the left leg's is the right leg's mirrored (ft)", mirror);
    }

    // The goggles' tear-off: in every stance, the bike turned every way, in the game's two layouts, seen from outside and
    // from the eye: the hand gets to the goggles and back, its bones keep their lengths, nothing snaps. From the eye only the left
    // arm moves; from outside the whole body goes with it, the right hand on its grip and the boots on their pegs.
    printf("-- the tear-off\n");
    for (const auto& stance : stances) {
        double zero = 0, others = 0, length = 0, fast = 0, jolt = 0, spin = 0, off = 0, end = 0, strip = 0, planted = 0, stretch = 0, chest = 0, sway = 0, nod = 0, bodySpin = 0, bodyJolt = 0, limp = 0, lens = 0, across = 9, ahead = 9, seenAcross = 9, seenAhead = 9, clear = 9, overBars = 9;
        for (int way = 0; way < 12; ++way) {
            const int turn = way % 3;
            const bool transposed = (way / 3) % 2 != 0, eye = way >= 6;
            const M m = turn == 0 ? Turn({ 1, 0, 0 }, 0) : turn == 1 ? Turn({ 0, 0, 1 }, 80) : Turn({ 0.3, 1, 0.2 }, 130);
            const Pose ride = Moved(Riding(stance.lean, stance.hips), m, V{ 400.0 * turn, 30, -900.0 * turn });
            const auto Flip = [&](Pose& p) {
                if (transposed)
                    for (int b = 0; b < 9; ++b)
                        for (int r = 0; r < 3; ++r)
                            for (int c = r + 1; c < 3; ++c)
                                std::swap(p.r[b * 9 + r * 3 + c], p.r[b * 9 + c * 3 + r]);
            };
            Pose sent = ride;
            Flip(sent);
            const tricks::Bones bones{ 9, kCentre, sent.p, sent.r, transposed };
            tricks::Skeleton s;
            tricks::Seat seat;
            tricks::HeadPose head;
            if (!tricks::Find(bones, s) || !tricks::FindSeat(bones, s, seat) || !tricks::GuessHead(bones, s, seat, head)) {
                Check(false, "the rider's head is found");
                continue;
            }
            tricks::Tear t;
            tricks::Film film;
            const double dt = 1.0 / 240;
            V tabAt{};
            V before[2] = {}, neckWas[2] = {};
            Pose last{};
            int n = 0;
            for (double now = 0; now < 2.0; now += dt, ++n) {
                const bool on = tricks::StepTear(t, n ? dt : 0.0, now < 0.3, true);
                Pose o = sent;
                double hand[3] = {};
                tricks::HeadMove move;
                if (on && !tricks::TearOff(bones, s, seat, head, eye, t, o.p, o.r, move, hand))
                    Check(false, "the tear-off's pose");
                if (on && t.time >= tricks::kTearPull) {
                    if (!film.live) {
                        const double still[3] = {};
                        if (!eye) {
                            const tricks::HeadPose at = tricks::Moved(head, move);
                            lens = std::max(lens, Len(V{ at.at[0] - hand[0], at.at[1] - hand[1], at.at[2] - hand[2] }));
                        }
                        tricks::StartFilm(film, eye ? head : tricks::Moved(head, move), eye, 1.0, hand, still, 0.4);
                    }
                }
                tricks::StepFilm(film, dt, on && t.time < tricks::kTearLetGo ? hand : nullptr, 3.2808, -1e9);
                for (int k = 0; film.live && k + 1 < tricks::Film::kPoints; ++k)
                    strip = std::max(strip, std::fabs(Len(V{ film.at[k][0] - film.at[k + 1][0], film.at[k][1] - film.at[k + 1][1], film.at[k][2] - film.at[k + 1][2] }) / film.step - 1));
                Flip(o);
                for (int k = 0; k < 27; ++k) {
                    const double e = std::fabs(o.p[k] - ride.p[k]);
                    if (n == 0)
                        zero = std::max(zero, e);
                    else if (eye && k / 3 != 0 && k / 3 != 2)
                        others = std::max(others, e);
                    if (!on)
                        end = std::max(end, e);
                }
                if (!eye) {
                    planted = std::max({ planted, Len(Palm(o, 1) - Palm(ride, 1)), Len(Sole(o, 0) - Sole(ride, 0)), Len(Sole(o, 1) - Sole(ride, 1)) });
                    for (int i = 0; i < 2; ++i) {  // (each joint where the bone above it ends; the left shoulder comes up a little)
                        const auto Bone = [&](int b) { return V{ o.p[b * 3], o.p[b * 3 + 1], o.p[b * 3 + 2] }; };
                        const double elbow = Len(Carry(o, 2 + i, C(i)) - Bone(i)), knee = Len(Carry(o, 6 + i, C(4 + i)) - Bone(4 + i));
                        const double shoulder = Len(Carry(o, 8, C(2 + i)) - Bone(2 + i)) - (i ? 0.0 : 0.1), hip = Len(Carry(o, 8, C(6 + i)) - Bone(6 + i));
                        stretch = std::max({ stretch, elbow, knee, shoulder, hip });
                    }
                    double trace = 0;
                    for (int k = 72; k < 81; ++k)
                        trace += double(o.r[k]) * ride.r[k];
                    chest = std::max(chest, std::acos(std::min(1.0, (trace - 1) / 2)) * 57.2958);
                    sway = std::max(sway, Len(V{ o.p[24] - ride.p[24], o.p[25] - ride.p[25], o.p[26] - ride.p[26] }));
                    nod = std::max(nod, std::acos(std::min(1.0, (move.r[0] + move.r[4] + move.r[8] - 1) / 2)) * 57.2958);
                    const V neck = Carry(o, 8, V{ 0, 0.995, 0.01 });
                    if (n > 1)
                        bodyJolt = std::max(bodyJolt, Len(neck - neckWas[0] * 2 + neckWas[1]) / (dt * dt));
                    neckWas[1] = neckWas[0];
                    neckWas[0] = neck;
                }
                length = std::max(length, Len(Carry(o, 2, C(0)) - V{ o.p[0], o.p[1], o.p[2] }));
                const V palm = Palm(o, 0);
                if (std::fabs(t.time - 0.5) < dt)  // (from the eye, or the helmet's origin, to the hand)
                    off = std::max(off, Len(palm - V{ head.at[0], head.at[1], head.at[2] }));
                const auto OnHead = [&](const tricks::HeadPose& h, V p) {  // (right, up, back of it)
                    const V d = p - V{ h.at[0], h.at[1], h.at[2] };
                    return V{ h.r[0] * d.x + h.r[3] * d.y + h.r[6] * d.z, h.r[1] * d.x + h.r[4] * d.y + h.r[7] * d.z, h.r[2] * d.x + h.r[5] * d.y + h.r[8] * d.z };
                };
                if (std::fabs(t.time - 0.53) < dt / 2)
                    tabAt = OnHead(head, palm);
                if (std::fabs(t.time - tricks::kTearLetGo) < dt / 2) {
                    const V went = OnHead(head, palm) - tabAt;
                    if (eye) {
                        seenAcross = std::min(seenAcross, went.x);
                        seenAhead = std::min(seenAhead, -went.z);
                    } else {
                        across = std::min(across, went.x);
                        ahead = std::min(ahead, -went.z - went.x);
                    }
                }
                if (t.time > tricks::kTearLetGo) {  // (on the way back: above the bars till it's over its grip)
                    const V from = palm - Palm(ride, 0), high{ seat.up[0], seat.up[1], seat.up[2] };
                    const double height = Dot(from, high);
                    if (Len(from - high * height) > 0.2)
                        overBars = std::min(overBars, height);
                }
                if (!eye && film.live && t.time >= tricks::kTearLetGo)  // (the loose film and the helmet, as it has moved)
                    for (const auto& at : film.at)
                        clear = std::min(clear, Len(OnHead(tricks::Moved(head, move), V{ at[0], at[1], at[2] }) - V{ 0, 0.35, 0 }));
                if (n > 0)
                    fast = std::max(fast, Len(palm - before[0]) / dt);
                if (n > 1)
                    jolt = std::max(jolt, Len(palm - before[0] * 2 + before[1]) / (dt * dt));
                before[1] = before[0];
                before[0] = palm;
                for (int b = 0; b < 9 && n > 0; ++b) {
                    double trace = 0;
                    for (int k = 0; k < 9; ++k)
                        trace += double(o.r[b * 9 + k]) * last.r[b * 9 + k];
                    const double rate = std::acos(std::min(1.0, (trace - 1) / 2)) * 57.2958 / dt;
                    (b == 0 || b == 2 ? spin : b == 8 ? bodySpin : limp) = std::max(b == 0 || b == 2 ? spin : b == 8 ? bodySpin : limp, rate);
                }
                last = o;
            }
        }
        printf("   %s\n", stance.name);
        Check(zero < 1e-4 && end < 1e-6, "it starts and ends at the game's own pose", zero);
        Check(others < 1e-6, "from the eye only the left arm moves", others);
        Check(planted < 0.02, "the right hand and the boots stay where they are (ft)", planted);
        Check(stretch < 0.02, "the joints hold together (ft)", stretch);
        Check(chest > 10 && chest < 40, "the chest goes with it (deg)", chest);
        Check(sway > 0.03 && sway < 0.4, "the hips shift (ft)", sway);
        Check(nod > 12 && nod < 45, "the head follows (deg)", nod);
        Check(across > 0.1 && ahead > 0.2, "outside, the pull goes forward and a little to the right (ft)", across);
        Check(seenAcross > 0.3 && seenAhead > 0.1, "from the eye as well, more across than forward: it stays in sight (ft)", seenAcross);
        Check(clear > 0.6, "the film flies clear of the helmet (ft from its middle)", clear);
        Check(overBars > 0.25, "it comes back over the bars, not through them (ft above its grip till it's over it)", overBars);
        Check(lens < 1.2, "the film comes off the moved goggles (ft from the head to the hand)", lens);
        Check(bodySpin < 200, "the body doesn't jerk round (deg/s)", bodySpin);
        Check(bodyJolt < 80, "nor jolt (the neck, ft/s^2)", bodyJolt);
        Check(limp < 500, "nor do the other limbs snap (deg/s)", limp);
        Check(off > 0.3 && off < 1.1, "the hand's at the goggles (ft from the head's origin)", off);
        Check(length < 0.01, "the arm keeps its length (ft)", length);
        Check(fast < 18, "the hand doesn't rush (ft/s)", fast);
        Check(jolt < 500, "nothing jolts (ft/s^2)", jolt);
        Check(spin < 1100, "the arm doesn't snap round (deg/s; most in the yank itself)", spin);
        Check(strip < 0.35, "the film keeps its length (part of it)", strip);
    }
    // And while riding: the body leaning, twisting and shifting, the bars turning and the head looking about, all at once. The goggles come
    // as near the shoulder as the arm folds, or nearer: it must never flip over.
    {
        unsigned seed = 5;
        const auto Any = [&](double a, double b) { seed = seed * 1664525u + 1013904223u; return a + (b - a) * (seed >> 8) / 16777215.0; };
        const double low[9] = { 22, -12, -8, -0.15, 1.85, 0.75, -30, 0.2, -25 }, high[9] = { 60, 12, 8, 0.15, 2.6, 1.35, 30, 1.2, 25 }, sway[9] = { 8, 5, 4, 0.06, 0.15, 0.12, 12, 0.1, 12 };
        double spin[2] = {}, rush[2] = {}, thrown = 0;
        const double dt = 1.0 / 240;
        for (int n = 0; n < 1200; ++n) {
            const bool eye = n % 2 != 0;
            double middle[9], much[9], often[9], from[9];
            for (int k = 0; k < 9; ++k)
                middle[k] = Any(low[k], high[k]), much[k] = sway[k] * Any(0, 1), often[k] = Any(0.5, 2) * 6.28319, from[k] = Any(0, 6.28);
            const double nod = Any(-20, 15);
            tricks::Tear t;
            Pose last{}, rideLast{};
            for (int i = 0; i < 420; ++i) {
                double v[9];
                for (int k = 0; k < 9; ++k)
                    v[k] = middle[k] + much[k] * std::sin(often[k] * i * dt + from[k]);
                const Pose ride = RidingAbout(v[0], v[1], v[2], { v[3], v[4], v[5] }, v[6], v[7]);
                const tricks::Bones bones{ 9, kCentre, ride.p, ride.r, false };
                tricks::Skeleton s;
                tricks::Seat seat;
                tricks::HeadPose head;
                if (!tricks::Find(bones, s) || !tricks::FindSeat(bones, s, seat) || !tricks::GuessHead(bones, s, seat, head))
                    break;
                const M looks = Turn({ seat.up[0], seat.up[1], seat.up[2] }, v[8]) *
                                M{ { head.r[0], head.r[3], head.r[6] }, { head.r[1], head.r[4], head.r[7] }, { head.r[2], head.r[5], head.r[8] } } * Turn({ 1, 0, 0 }, nod);
                const V c[3] = { looks.x, looks.y, looks.z };
                for (int q = 0; q < 3; ++q)
                    head.r[q] = c[q].x, head.r[3 + q] = c[q].y, head.r[6 + q] = c[q].z;
                Pose o = ride;
                double hand[3];
                tricks::HeadMove move;
                if (tricks::StepTear(t, i ? dt : 0.0, i * dt < 0.3, true))
                    tricks::TearOff(bones, s, seat, head, eye, t, o.p, o.r, move, hand);
                const auto Rate = [&](const Pose& a, const Pose& b, int bone) {
                    double same = 0;
                    for (int k = 0; k < 9; ++k)
                        same += double(a.r[bone * 9 + k]) * b.r[bone * 9 + k];
                    return std::acos(std::max(-1.0, std::min(1.0, (same - 1) / 2))) * 57.2958 / dt;
                };
                if (i > 0 && std::max(Rate(ride, rideLast, 0), Rate(ride, rideLast, 2)) < 250) {  // (the game's own arm not whipping round)
                    spin[eye] = std::max({ spin[eye], Rate(o, last, 0), Rate(o, last, 2) });
                    rush[eye] = std::max(rush[eye], Len(Palm(o, 0) - Palm(last, 0)) / dt);
                }
                if (!eye && t.time > 0.9)  // (the elbow over the shoulder, against how you ride)
                    thrown = std::max(thrown, double(o.p[1] - o.p[7]) - double(ride.p[1] - ride.p[7]));
                last = o;
                rideLast = ride;
            }
        }
        // (A flip is 180 degrees in a frame: 43200 a second.)
        Check(spin[0] < 7000 && spin[1] < 7000, "riding about, the arm never flips over (deg/s)", std::max(spin[0], spin[1]));
        Check(rush[0] < 60 && rush[1] < 60, "nor does the hand jump (ft/s)", std::max(rush[0], rush[1]));
        Check(thrown < 0.85, "and on its way back to the bar the elbow isn't thrown up behind the shoulder (ft)", thrown);
    }

    // The left glove's fingers: every gear's glove found in its pose - at another scale, its points in another order, among
    // others - and no glove where there's none; the shader's sums (Bend) start and end at the game's own hand, hold
    // each finger's shape (no edge of the mesh torn), nothing snaps; and pinching, the two fingertips meet.
    printf("-- the fingers\n");
    {
        std::vector<float> none, table;
        const float elbow[3] = { -2.9f, 3.0f, 1.0f };
        const double scale = 1.7;
        for (int i = 0; i < 900; ++i)
            none.insert(none.end(), { elbow[0] - 0.001f * i, elbow[1] + 0.3f * std::sin(i * 1.7f), elbow[2] + 0.3f * std::cos(i * 2.3f) });
        Check(fingers::Match(none, elbow, scale, table) == -1, "a forearm without a known glove has none");
        for (int shape = 0; shape < fingers::kShapes; ++shape) {
            std::vector<float> points = none;
            std::vector<int> at(fingers::kPoints);
            for (int i = 0; i < fingers::kPoints; ++i) {
                const int k = (i * 101 + 7) % fingers::kPoints;  // (297 = 27 x 11)
                at[k] = static_cast<int>(points.size() / 3);
                const double rest[3] = { -1.456, 0.875, 0.01 };
                for (int c = 0; c < 3; ++c)
                    points.push_back(static_cast<float>((fingers::kShape[shape][k][c] * 1e-4 - rest[c]) * scale + elbow[c]));
            }
            const int found = fingers::Match(points, elbow, scale, table);
            Check(found == shape, "its glove's pose is known", found);
            const fingers::Rig rig = fingers::RigOf(shape, elbow, scale);
            int given = 0;
            for (int i = 0; i < fingers::kPoints; ++i)
                given += table[at[i] * 4] >= 0;
            Check(given > 120, "its fingers' points are told from the palm's", given);
            const auto Bent = [&](double t, int i) {
                const fingers::Angles a = fingers::Tear(shape, t, tricks::kTearBack, 1.0);
                float q[3] = { points[at[i] * 3], points[at[i] * 3 + 1], points[at[i] * 3 + 2] };
                fingers::Bend(rig, a, &table[at[i] * 4], q, nullptr);
                return V{ q[0], q[1], q[2] } * (1 / scale);
            };
            double startEnd = 0, fast = 0, most = 0, torn = 0;
            std::vector<V> was(fingers::kPoints);
            for (int step = 0; step <= static_cast<int>(tricks::kTearSeconds * 240); ++step) {
                const double t = step / 240.0;
                std::vector<V> now(fingers::kPoints);
                for (int i = 0; i < fingers::kPoints; ++i) {
                    now[i] = Bent(t, i);
                    const V rest = V{ points[at[i] * 3], points[at[i] * 3 + 1], points[at[i] * 3 + 2] } * (1 / scale);
                    const double moved = Len(now[i] - rest);
                    most = std::max(most, moved);
                    if (step == 0 || t >= tricks::kTearBack + 0.02)
                        startEnd = std::max(startEnd, moved);
                    if (step > 0)
                        fast = std::max(fast, Len(now[i] - was[i]) * 240.0);
                }
                was = now;
                for (const auto& tri : kHandTriangles)
                    for (int c = 0; c < 3; ++c) {
                        const int a = tri[c], b = tri[(c + 1) % 3];
                        const V ra = V{ points[at[a] * 3], points[at[a] * 3 + 1], points[at[a] * 3 + 2] } * (1 / scale), rb = V{ points[at[b] * 3], points[at[b] * 3 + 1], points[at[b] * 3 + 2] } * (1 / scale);
                        torn = std::max(torn, Len(now[a] - now[b]) - Len(ra - rb));
                    }
            }
            Check(startEnd < 1e-5, "its fingers start and end round the grip (ft)", startEnd);
            Check(most > 0.15, "they open (ft)", most);
            Check(fast < 8, "they don't snap (ft/s)", fast);
            Check(torn < 0.11, "the glove isn't torn (ft an edge grows)", torn);
            double pinch[3];
            fingers::Pinch(shape, pinch);
            V tips[2] = {};
            for (int f = 0; f < 2; ++f) {
                int n = 0;
                for (int i = 0; i < fingers::kPoints; ++i)
                    if (fingers::kFinger[i] == (f ? 4 : 0) && fingers::kRing[i] == 0) {
                        tips[f] = tips[f] + Bent(0.6, i);
                        ++n;
                    }
                tips[f] = tips[f] * (1.0 / n);
            }
            Check(Len(tips[0] - tips[1]) < 0.06, "pinching, the two fingertips meet (ft)", Len(tips[0] - tips[1]));
            const V middle = (tips[0] + tips[1]) * 0.5 - V{ elbow[0], elbow[1], elbow[2] } * (1 / scale);
            Check(Len(middle - V{ pinch[0], pinch[1], pinch[2] }) < 1e-3, "where the film is", Len(middle - V{ pinch[0], pinch[1], pinch[2] }));
        }
    }

    if (argc > 1) {
        FILE* f = nullptr;
        if (fopen_s(&f, argv[1], "w") != 0 || !f)
            return 1;
        const Pose ride = Riding(stances[0].lean, stances[0].hips);
        const tricks::Bones bones{ 9, kCentre, ride.p, ride.r, false };
        tricks::Skeleton s;
        tricks::Seat seat;
        tricks::Find(bones, s);
        tricks::FindSeat(bones, s, seat);
        for (double a : { 0.1, 0.3, 0.4, 0.5, 0.7, 1.0 }) {
            Pose out{};
            tricks::HeadMove head;
            tricks::Superman(bones, s, seat, a, 0.0, 0.8, out.p, out.r, head);
            fprintf(f, "%g", a);
            for (float v : out.p) fprintf(f, " %g", v);
            for (float v : out.r) fprintf(f, " %g", v);
            for (double v : head.r) fprintf(f, " %g", v);
            for (double v : head.from) fprintf(f, " %g", v);
            for (double v : head.to) fprintf(f, " %g", v);
            fprintf(f, "\n");
        }
        fclose(f);
    }
    printf(g_failed ? "%d check(s) FAILED\n" : "All checks passed\n", g_failed);
    return g_failed ? 1 : 0;
}
