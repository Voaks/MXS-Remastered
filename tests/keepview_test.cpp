// keepview_test.cpp
//   Keep bike in view (Config::keepFrontInView) through the camera module (camera.cpp) and the bike tracker:
//   riding straight and level with the game camera pitched so the front fender's tip sits below the bottom
//   of the view. At 0 the view is left as the game has it; at 100% the head tilts down until the tip is at
//   the kept edge (80% of the way to the bottom); at 50% half of that. Looking well down already (the tip
//   in view): nothing. Then a whip under a held view: the bike swung 70 deg across and laid over 25 deg in
//   0.35 s while the view stays straight down the track - at 100% the tip never leaves the screen (on every
//   frame, through the final view), at 0 it does. Game camera. Runs in real time, ~30 s.
//
//   Build: cl /EHsc /std:c++17 tests\keepview_test.cpp src\camera.cpp src\bike.cpp src\config.cpp src\log.cpp user32.lib

#include <windows.h>
#include <timeapi.h>
#include <cmath>
#include <cstdio>

#include "../src/bike.h"
#include "../src/camera.h"
#include "../src/config.h"

namespace {
constexpr double kPi = 3.14159265358979, kDeg = kPi / 180.0;
constexpr double kHalfFovY = 35.0;              // deg: the projection's half height
const double kFender[3] = { 0.0, 0.2, -2.6 };   // the tip in the bike's space (eyes at 0, 3, 0: 47 deg below)
}

namespace mxcam {
bool IsDumping() { return false; }  // the frame dump lives in hooks.cpp, not linked here
namespace gamepad {                 // (the controller binds' names, for the ini: not needed here)
const char* ControlKey(int) { return ""; }
int ParseControl(const char*) { return 0; }
}  // namespace gamepad
namespace postfx {                  // (postfx.cpp's accessors: what it would have measured)
double GameUnitsPerMetre() { return 3.2808; }
bool CameraFieldOfView(double& cotHalfY, double& cotHalfX)
{
    cotHalfY = 1.0 / std::tan(kHalfFovY * kDeg);
    cotHalfX = cotHalfY / 1.7778;
    return true;
}
bool GameFieldOfView(double& cotHalfY, double& cotHalfX) { return CameraFieldOfView(cotHalfY, cotHalfX); }
void NoteGameFieldOfView(double, double) {}
bool BikeFrontOnBike(double front[3], double eye[3])
{
    for (int i = 0; i < 3; ++i)
        front[i] = kFender[i];
    eye[0] = 0; eye[1] = 3.0; eye[2] = 0;
    return true;
}
}  // namespace postfx
}  // namespace mxcam

using namespace mxcam;

namespace {

constexpr double kSpeed = 12.0;
constexpr double kEnd = 3.6;

int g_failures = 0;
void Check(bool ok, const char* what)
{
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    g_failures += ok ? 0 : 1;
}

struct V { double x, y, z; };
V operator+(V a, V b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
V operator*(V a, double s) { return { a.x * s, a.y * s, a.z * s }; }
V Cross(V a, V b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
double Dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V Normalize(V a) { return a * (1.0 / std::sqrt(Dot(a, a))); }

void View(V eye, double yaw, double pitch, double m[16])
{
    const V heading{ std::cos(yaw), 0, std::sin(yaw) }, worldUp{ 0, 1, 0 };
    const V forward = heading * std::cos(pitch) + worldUp * std::sin(pitch);
    const V right = Normalize(Cross(heading, worldUp));
    const V up = Cross(right, forward);
    const V back = forward * -1.0;
    const V axes[3] = { right, up, back };
    for (int r = 0; r < 3; ++r) {
        m[0 * 4 + r] = axes[r].x;
        m[1 * 4 + r] = axes[r].y;
        m[2 * 4 + r] = axes[r].z;
        m[3 * 4 + r] = -Dot(axes[r], eye);
        m[r * 4 + 3] = 0;
    }
    m[15] = 1;
}

const camera::Telemetry& Draw(V bike, double bikeYaw, V eye, double camPitch)
{
    double view[16], axes[16];
    View(eye, bikeYaw, camPitch, view);
    View({ 0, 0, 0 }, bikeYaw, 0.0, axes);
    double model[16] = {};
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r)
            model[c * 4 + r] = axes[r * 4 + c];
    model[12] = bike.x; model[13] = bike.y; model[14] = bike.z; model[15] = 1;
    float viewModel[16];
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            double sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += view[k * 4 + r] * model[c * 4 + k];
            viewModel[c * 4 + r] = float(sum);
        }
    camera::FrameTick();
    bike::BeginFrame(view);
    double correction[16];
    camera::Update(view, correction);
    bike::Observe(0, viewModel);
    bike::EndFrame(camera::GameTime(), camera::FrameInterval());
    return camera::LastTelemetry();
}

double Clamp01(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
int g_method = 0;  // Config::keepViewMethod for the rides: 0 turning the head, 1 widening the view
double g_skyOff = 0;  // the sky's previewed rotation against the world's, this frame (largest element)

// The bike's rotation (model -> world): yaw (0 = facing +x), then rolled about its forward axis.
double g_bikePitch = 0, g_noseDown = 0;  // rad, - = nose down (the whip rides)
void BikeAxes(double yaw, double roll, V& right, V& up, V& back)
{
    const V level{ std::cos(yaw), 0, std::sin(yaw) }, worldUp{ 0, 1, 0 };
    const V fwd = level * std::cos(g_bikePitch) + worldUp * std::sin(g_bikePitch);
    const V r0 = Normalize(Cross(level, worldUp));
    const V u0 = Cross(r0, fwd);
    right = r0 * std::cos(roll) + u0 * std::sin(roll);
    up = Cross(right, fwd);
    back = fwd * -1.0;
}
V OnBike(V bike, double yaw, double roll, const double p[3])
{
    V r, u, b;
    BikeAxes(yaw, roll, r, u, b);
    return bike + r * p[0] + u * p[1] + b * p[2];
}

// One frame with the bike at its own yaw / roll; the tip of the fender through the final view, in the
// projection's -1..1 (x right, y up).
const camera::Telemetry& DrawWhip(V bike, double bikeYaw, double bikeRoll, V eye, double camYaw, double camPitch,
                                  double& ndcX, double& ndcY, bool& ahead)
{
    double view[16];
    View(eye, camYaw, camPitch, view);
    V r, u, b;
    BikeAxes(bikeYaw, bikeRoll, r, u, b);
    double model[16] = { r.x, r.y, r.z, 0, u.x, u.y, u.z, 0, b.x, b.y, b.z, 0, bike.x, bike.y, bike.z, 1 };
    float viewModel[16];
    for (int c = 0; c < 4; ++c)
        for (int rr = 0; rr < 4; ++rr) {
            double sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += view[k * 4 + rr] * model[c * 4 + k];
            viewModel[c * 4 + rr] = float(sum);
        }
    camera::FrameTick();
    bike::BeginFrame(view);
    // (The sky first, as the game draws it: the view's rotation alone, previewed.)
    double skyView[16], sky[16], world[16];
    for (int i = 0; i < 16; ++i)
        skyView[i] = view[i];
    skyView[12] = skyView[13] = skyView[14] = 0;
    const bool previewed = camera::PreviewRotation(skyView, sky);
    double correction[16];
    camera::Update(view, correction);
    g_skyOff = 0;
    if (previewed && camera::RotationCorrection(world))
        for (int i = 0; i < 16; ++i)
            g_skyOff = std::fmax(g_skyOff, std::fabs(sky[i] - world[i]));
    bike::Observe(0, viewModel);
    bike::EndFrame(camera::GameTime(), camera::FrameInterval());
    // final = correction * view
    double fin[16];
    for (int c = 0; c < 4; ++c)
        for (int rr = 0; rr < 4; ++rr) {
            double sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += correction[k * 4 + rr] * view[c * 4 + k];
            fin[c * 4 + rr] = sum;
        }
    const V tip = OnBike(bike, bikeYaw, bikeRoll, kFender);
    double e[3];
    for (int rr = 0; rr < 3; ++rr)
        e[rr] = fin[0 * 4 + rr] * tip.x + fin[1 * 4 + rr] * tip.y + fin[2 * 4 + rr] * tip.z + fin[12 + rr];
    const double cotY = 1.0 / std::tan(kHalfFovY * kDeg), cotX = cotY / 1.7778;
    ahead = e[2] < 0;
    // (Widening the view: the projection as the game's times the zoom - proc_hooks' WidenProjection.)
    const double zoom = camera::ViewZoom();
    ndcX = e[0] * cotX * zoom / -e[2];
    ndcY = e[1] * cotY * zoom / -e[2];
    return camera::LastTelemetry();
}

struct Whip {
    double worst = 0;        // the tip's furthest from the middle (max of |x|, |y| in -1..1; > 1 off screen)
    double turn = 0, tilt = 0;
    double jerk = 0;         // the correction's largest change of speed in a frame (deg/s per frame)
    double sky = 0;          // the sky's rotation off the world's, largest
    double lastTilt = 0, lastTurn = 0, lastTiltRate = 0, lastTurnRate = 0, lastT = 0;
    int frames = 0;
    double offTime = 0;      // how long the tip was off screen (s)
    double endTilt = 0, endTurn = 0;
    double airborne = 0;     // the camera's own idea of it, at most
    double heldReach = 0;    // the tip's distance toward the edge with the swing held (-1..1 units of the screen)
    double firstT = 0;
    double backAt5 = -1;     // from the swing coming back (3.6 s): how long until the tilt is under 5 deg (s; -1 never)
    double highest = -1;     // from then on: the tip's highest on screen (y, -1..1; above the middle = over-tilted)
    double minZoom = 1;      // widening: the most it zoomed out (1: never)
    double zoomJerk = 0;     // ...its rate's largest change in a frame (1/s per frame)
    double endZoom = 1;      // ...at the end of the ride (the swing back 1 s before)
    double lastZoom = 1, lastZoomRate = 0;
    bool tracked = true;
};

Whip RideWhip(double keep, double camPitchDeg = -6.0, double whipYawDeg = 70.0, double whipRollDeg = -25.0,
              bool stepped = false, double thrown = 0.0, bool jump = false)
{
    Config& cfg = EditConfig();
    cfg.customCamera = false;
    cfg.steadiness = 0.0;
    cfg.pitchLock = 0.0;
    cfg.leanLimiter = 0.0;
    cfg.keepFrontInView = keep;
    cfg.keepViewMethod = g_method;
    camera::Reset();
    bike::Reset();
    Whip w;
    double lastClock = 0;
    const double yaw = 0.3;
    const V fwd{ std::cos(yaw), 0, std::sin(yaw) };
    V pos{ 0, 0, 0 };
    LARGE_INTEGER frequency, start, now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    for (;;) {
        QueryPerformanceCounter(&now);
        const double t = double(now.QuadPart - start.QuadPart) / frequency.QuadPart;
        if (t > 4.2 + (jump ? 0.0 : 0.8))
            break;
        const double dt = t - lastClock;
        lastClock = t;
        // (Stepped: the bike and the camera move in the game's 128 Hz physics steps, frames ~7.5 ms apart -
        // some frames two steps, some none.)
        const double tp = stepped ? std::floor(t * 128.0) / 128.0 : t;
        pos = fwd * (kSpeed * tp);
        // (A jump: off the lip at 2.7 s, in free fall for 1.2 s.)
        if (jump && tp > 2.7 && tp < 3.9) {
            const double air = tp - 2.7;
            pos.y = 9.81 * 0.6 * air - 0.5 * 9.81 * air * air;
        }
        // (Swung out from 3.0 s over 0.35 s - a quick whip, ~300 deg/s at its fastest - held to 3.6 s, back by 3.95 s.)
        const double out = tp < 3.0 ? 0.0 : tp < 3.35 ? (tp - 3.0) / 0.35 : tp < 3.6 ? 1.0 : tp < 3.95 ? 1.0 - (tp - 3.6) / 0.35 : 0.0;
        const double s = out * out * (3 - 2 * out);
        const double bikeYaw = yaw + whipYawDeg * kDeg * s, bikeRoll = whipRollDeg * kDeg * s;
        g_bikePitch = g_noseDown * kDeg * s;
        const double eyeOnBike[3] = { 0, 3.0, 0 };
        // (Thrown: from 2.9 s the eyes leave the bike, up and to the side, as a rider thrown off.)
        const V eye = OnBike(pos, bikeYaw, bikeRoll, eyeOnBike) + V{ 0, 0.5, 1.0 } * (thrown * Clamp01((tp - 2.9) / 0.3));
        double x, y;
        bool ahead;
        const camera::Telemetry& tel = DrawWhip(pos, bikeYaw, bikeRoll, eye, yaw, camPitchDeg * kDeg, x, y, ahead);
        if (t > 2.6) {
            w.tracked &= tel.bikeTracked;
            const double reach = ahead ? std::fmax(std::fabs(x), std::fabs(y)) : 99.0;
            w.worst = std::fmax(w.worst, reach);
            if (reach > 1.0) w.offTime += dt;
            if (getenv("KEEP_DEBUG") && t > 3.1 && t < 3.5) printf("    t %.2f x %+.2f y %+.2f ahead %d tracked %d below %.1f turn %.1f tilt %.1f\n", t, x, y, ahead ? 1 : 0, tel.bikeTracked ? 1 : 0, tel.keepBelowDeg, tel.keepTurnDeg, tel.keepTiltDeg);
            if (std::fabs(tel.keepTurnDeg) > std::fabs(w.turn))
                w.turn = tel.keepTurnDeg;
            w.tilt = std::fmax(w.tilt, tel.keepTiltDeg);
            w.sky = std::fmax(w.sky, g_skyOff);
            w.airborne = std::fmax(w.airborne, tel.airborne);
            const double step = t - w.lastT;
            if (step > 0) {
                const double tiltRate = (tel.keepTiltDeg - w.lastTilt) / step, turnRate = (tel.keepTurnDeg - w.lastTurn) / step;
                if (w.frames > 1)
                    w.jerk = std::fmax(w.jerk, std::fmax(std::fabs(tiltRate - w.lastTiltRate), std::fabs(turnRate - w.lastTurnRate)));
                w.lastTiltRate = tiltRate;
                w.lastTurnRate = turnRate;
            }
            const double zoom = camera::ViewZoom();
            w.minZoom = std::fmin(w.minZoom, zoom);
            w.endZoom = zoom;
            if (step > 0) {
                const double zoomRate = (zoom - w.lastZoom) / step;
                if (w.frames > 1)
                    w.zoomJerk = std::fmax(w.zoomJerk, std::fabs(zoomRate - w.lastZoomRate));
                w.lastZoomRate = zoomRate;
            }
            w.lastZoom = zoom;
            w.lastTilt = tel.keepTiltDeg;
            w.lastTurn = tel.keepTurnDeg;
            w.lastT = t;
            if (t < 3.58) {  // (the swing held: where it would otherwise be turned furthest)
                w.heldReach = reach;
                w.endTilt = tel.keepTiltDeg;
                w.endTurn = tel.keepTurnDeg;
            }
            if (tp >= 3.6) {
                if (w.backAt5 < 0 && std::fabs(tel.keepTiltDeg) < 5.0)
                    w.backAt5 = tp - 3.6;
                if (ahead)
                    w.highest = std::fmax(w.highest, y);
            }
            if (w.frames == 0) w.firstT = t;
            ++w.frames;
        }
        Sleep(7);
    }
    return w;
}

struct Result {
    double pitch = 0;   // the view's pitch, held (deg)
    double tilt = 0;    // the telemetry's tilt (deg, + = down)
    double below = 0;   // the tip below the game view's middle (deg)
    double edge = 0;
    bool tracked = true;
};

Result Ride(double keep, double camPitchDeg)
{
    Config& cfg = EditConfig();
    cfg.customCamera = false;
    cfg.steadiness = 0.0;
    cfg.pitchLock = 0.0;
    cfg.leanLimiter = 0.0;
    cfg.keepFrontInView = keep;
    cfg.keepViewMethod = g_method;
    camera::Reset();
    bike::Reset();
    Result result;
    double lastClock = 0, n = 0;
    const double yaw = 0.3;
    const V fwd{ std::cos(yaw), 0, std::sin(yaw) };
    V pos{ 0, 0, 0 };
    LARGE_INTEGER frequency, start, now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    for (;;) {
        QueryPerformanceCounter(&now);
        const double t = double(now.QuadPart - start.QuadPart) / frequency.QuadPart;
        if (t > kEnd)
            break;
        const double dt = t - lastClock;
        lastClock = t;
        pos = pos + fwd * (kSpeed * dt);
        const V eye = pos + V{ 0, 3.0, 0 };
        const camera::Telemetry& tel = Draw(pos, yaw, eye, camPitchDeg * kDeg);
        if (t > 2.6) {
            result.tracked &= tel.bikeTracked;
            result.pitch += tel.outPitch;
            result.tilt += tel.keepTiltDeg;
            result.below += tel.keepBelowDeg;
            result.edge += tel.keepEdgeDeg;
            n += 1;
        }
        Sleep(7);
    }
    if (n > 0) {
        result.pitch /= n; result.tilt /= n; result.below /= n; result.edge /= n;
    }
    return result;
}

}  // namespace

int main()
{
    timeBeginPeriod(1);  // (frames ~8 ms apart, as the game's: Sleep's usual 15 ms tick otherwise)
    const double tipBelowLevel = std::atan2(3.0 - kFender[1], -kFender[2]) / kDeg;
    const double edge = std::atan(0.8 * std::tan(kHalfFovY * kDeg)) / kDeg;
    printf("The fender's tip %.1f deg below level from the eyes; the kept edge %.1f deg below the view's middle\n",
           tipBelowLevel, edge);

    printf("\nGame camera looking 6 deg down (the tip %.1f deg below its middle: out of view)\n", tipBelowLevel - 6.0);
    const double settings[4] = { 0.0, 0.25, 0.5, 1.0 };
    Result r[4];
    for (int i = 0; i < 4; ++i) {
        r[i] = Ride(settings[i], -6.0);
        printf("  keep bike in view %3.0f%%: view pitch %+.2f deg, tilted %+.2f deg down (tip measured %.1f below, edge %.1f)%s\n",
               settings[i] * 100, r[i].pitch, r[i].tilt, r[i].below, r[i].edge, r[i].tracked ? "" : " (the tracker lost the bike)");
    }
    const double want = tipBelowLevel - 6.0 - edge - 2.5;  // (the first 5 deg past the edge rounded: 2.5 less)
    const double edge70 = std::atan(0.7 * std::tan(kHalfFovY * kDeg)) / kDeg;
    const double want100 = tipBelowLevel - 6.0 - edge70 - 2.5;
    Check(r[0].tracked && r[1].tracked && r[2].tracked && r[3].tracked, "the bike is tracked");
    Check(std::fabs(r[0].pitch + 6.0) < 0.3 && std::fabs(r[0].tilt) < 1e-6, "off: the view is the game's");
    Check(std::fabs(r[3].below - (tipBelowLevel - 6.0)) < 0.5, "the tip measured where it is (bike's place carried on by its velocity)");
    Check(std::fabs((r[0].pitch - r[2].pitch) - want) < 0.5, "50%: tilted down until the tip is at the kept edge (80% of the way)");
    Check(std::fabs((r[0].pitch - r[1].pitch) - 0.5 * want) < 0.5, "25%: half of that");
    Check(std::fabs((r[0].pitch - r[3].pitch) - want100) < 0.5, "100% on the ground: the tip kept further in (70% of the way)");

    printf("\nGame camera looking 25 deg down (the tip in view)\n");
    const Result down = Ride(1.0, -25.0);
    printf("  keep bike in view 100%%: view pitch %+.2f deg, tilted %+.2f deg\n", down.pitch, down.tilt);
    Check(std::fabs(down.pitch + 25.0) < 0.3 && std::fabs(down.tilt) < 0.05, "already in view: left alone");

    printf("\nA whip under a held view: the bike swung 70 deg across, laid over 25 deg in 0.35 s\n");
    const Whip w0 = RideWhip(0.0), w1 = RideWhip(0.5);
    printf("  keep bike in view   0%%: the tip at most %.2f of the way to the edge\n", w0.worst);
    printf("  keep bike in view 100%%: the tip at most %.2f of the way to the edge (turned %+.1f deg, tilted %+.1f deg)\n",
           w1.worst, w1.turn, w1.tilt);
    printf("    smoothness: its speed changed by at most %.0f deg/s in a frame; the sky off the world by %.2g (frames %.1f ms)\n", w1.jerk, w1.sky, 1000.0 * (w1.lastT - w1.firstT) / (w1.frames - 1));
    Check(w0.tracked && w1.tracked, "the bike is tracked through the whip");
    Check(w0.worst > 1.0, "off: the front leaves the screen (the test is a real one)");
    Check(w1.worst <= 1.0, "100%: the tip stays on screen on every frame");
    Check(w1.sky < 1e-6, "the sky turns exactly with the world");
    Check(w1.jerk < 60.0, "smooth: no step in the correction's speed");

    printf("\nA flat whip, the view already looking down 30 deg: the bike swung 75 deg across in 0.35 s (extreme)\n");
    const Whip s0 = RideWhip(0.0, -30.0, 75.0, 0.0), s1 = RideWhip(0.5, -30.0, 75.0, 0.0);
    printf("  keep bike in view   0%%: the tip at most %.2f of the way to the edge\n", s0.worst);
    printf("  keep bike in view 100%%: the tip at most %.2f of the way to the edge (turned %+.1f deg, tilted %+.1f deg)\n", s1.worst, s1.turn, s1.tilt);
    printf("    smoothness: its speed changed by at most %.0f deg/s in a frame; the sky off the world by %.2g; off screen %.0f ms (%.0f ms with it off)\n", s1.jerk, s1.sky, s1.offTime * 1000, s0.offTime * 1000);
    Check(s0.worst > 1.0, "off: the front goes off the side");
    Check(std::fabs(s1.turn) > 3.0 && s1.offTime < 0.25 * s0.offTime && s1.worst < 1.2, "100%: the head turns with it; the tip dips out a moment at most (the fender all but beside you)");
    Check(s1.sky < 1e-6, "the sky turns exactly with the world");
    Check(s1.jerk < 60.0, "smooth: no step in the correction's speed");

    printf("\nA landing: the bike pitched 30 deg nose down in 0.35 s under the view (50%%)\n");
    g_noseDown = -30.0;
    const Whip n0 = RideWhip(0.0, -6.0, 0.0, 0.0), n1 = RideWhip(0.5, -6.0, 0.0, 0.0), n2 = RideWhip(1.0, -6.0, 0.0, 0.0);
    g_noseDown = 0.0;
    printf("  keep bike in view   0%%: the tip at most %.2f of the way to the edge\n", n0.worst);
    printf("  keep bike in view  50%%: the tip at most %.2f of the way to the edge (tilted %+.1f deg; held %+.1f), off screen %.0f ms (%.0f ms with it off)\n", n1.worst, n1.tilt, n1.endTilt, n1.offTime * 1000, n0.offTime * 1000);
    printf("  keep bike in view 100%%: the tip at most %.2f of the way to the edge (tilted %+.1f deg), off screen %.0f ms\n", n2.worst, n2.tilt, n2.offTime * 1000);
    Check(n0.worst > 1.0, "off: nose down, the front drops out");
    Check(n1.endTilt > 20.0 && n1.offTime < 0.25 * n0.offTime, "50%: nose down it follows the front all the way (not taken for a crash)");
    Check(n2.worst < n1.worst && n2.offTime <= n1.offTime, "100%: further in than 50%");

    printf("\nComing back up: the view 25 deg down (the front in view when level), nosed 30 deg down, back level over 0.35 s from 3.6 s\n");
    g_noseDown = -30.0;
    const Whip b1 = RideWhip(0.5, -25.0, 0.0, 0.0), b2 = RideWhip(1.0, -25.0, 0.0, 0.0);
    g_noseDown = 0.0;
    printf("  50%%: tilted %+.1f deg, back under 5 deg %.0f ms after the nose starts back up; 100%%: %+.1f deg, %.0f ms; the tip at most %+.2f up the screen\n",
           b1.tilt, b1.backAt5 * 1000, b2.tilt, b2.backAt5 * 1000, std::fmax(b1.highest, b2.highest));
    Check(b1.tilt > 10.0 && b2.tilt > 10.0, "it did tilt down (the test is a real one)");
    Check(b1.backAt5 >= 0 && b1.backAt5 < 0.55 && b2.backAt5 >= 0 && b2.backAt5 < 0.55, "back up quickly once the front is back in view (not a slow drift)");
    Check(std::fmax(b1.highest, b2.highest) < 0.0, "coming back never leaves the view aimed so low the tip is above the middle");

    printf("\nOver a jump (1.2 s in the air), nosed 30 deg down in the air: 50%% against 100%%\n");
    g_noseDown = -30.0;
    const Whip j1 = RideWhip(0.5, -6.0, 0.0, 0.0, false, 0.0, true), j2 = RideWhip(1.0, -6.0, 0.0, 0.0, false, 0.0, true);
    g_noseDown = 0.0;
    printf("  held there: 50%% tilted %+.1f deg, the tip %.2f of the way to the edge; 100%% %+.1f deg, %.2f (airborne read %.2f)\n",
           j1.endTilt, j1.heldReach, j2.endTilt, j2.heldReach, j2.airborne);
    Check(j2.airborne > 0.5, "the jump is seen as one");
    Check(j2.endTilt > j1.endTilt + 6.0 && j2.heldReach < 0.65 && j1.heldReach > 0.75, "100% in the air: the front end kept well into the picture (50%: by the edge)");

    printf("\nThe leaned whip again, the bike and camera moving in 128 Hz physics steps (frames 0, 1 or 2 steps)\n");
    const Whip st = RideWhip(1.0, -6.0, 70.0, -25.0, true);
    printf("  keep bike in view 100%%: the tip at most %.2f of the way to the edge; its speed changed by at most %.0f deg/s in a frame (%.0f smooth)\n",
           st.worst, st.jerk, w1.jerk);
    Check(st.worst <= 1.0, "stepped: the tip stays on screen");
    Check(st.jerk < 2.0 * w1.jerk + 5.0, "stepped: as smooth as without the steps (no flicker from them)");

    printf("\nA crash: the leaned whip, the rider thrown 1.5 m off the bike from 2.9 s (let go smoothly)\n");
    const Whip cr = RideWhip(1.0, -6.0, 70.0, -25.0, false, 4.6);  // (x 1.12 units = 1.57 m)
    printf("  keep bike in view 100%%: with the swing held, tilted %+.1f deg, turned %+.1f deg (on the bike: %+.1f deg)\n", cr.endTilt, cr.endTurn, w1.endTilt);
    Check(std::fabs(cr.endTilt) < 1.0 && std::fabs(cr.endTurn) < 1.0, "thrown off: it lets the bike go");

    // ---- Widening the view (Config::keepViewMethod 1): the view zooms out (to 1/0.7 of the game's at most) before
    // the head turns at all; only what the widest view can't keep is left to the tilt / turn.
    g_method = 1;
    printf("\nWidening the view, a landing: the bike pitched 30 deg nose down in 0.35 s under the view (the tip 41 deg below the middle before it)\n");
    g_noseDown = -30.0;
    const Whip wn1 = RideWhip(0.5, -6.0, 0.0, 0.0), wn2 = RideWhip(1.0, -6.0, 0.0, 0.0);
    g_noseDown = 0.0;
    printf("  50%%: the tip at most %.2f of the way to the edge, zoomed to %.2f, tilted %+.1f deg (turning the head alone: %+.1f), off screen %.0f ms (%.0f with it off); its zoom's rate changed by at most %.2f/s in a frame\n",
           wn1.worst, wn1.minZoom, wn1.tilt, n1.tilt, wn1.offTime * 1000, n0.offTime * 1000, wn1.zoomJerk);
    printf("  100%%: the tip at most %.2f of the way to the edge, zoomed to %.2f, tilted %+.1f deg (%+.1f), off screen %.0f ms\n",
           wn2.worst, wn2.minZoom, wn2.tilt, n2.tilt, wn2.offTime * 1000);
    Check(std::fabs(wn1.minZoom - 0.7) < 0.01, "widening: zoomed out as far as it goes (1.4x) before turning");
    Check(wn1.tilt < n1.tilt - 8.0 && wn2.tilt < n2.tilt - 8.0, "widening: the head tilts far less than turning it alone");
    Check(wn1.offTime < 0.25 * n0.offTime && wn2.worst <= wn1.worst + 0.02, "widening: the front stays in the picture (100% no less than 50%)");

    printf("\nWidening the view, a smaller landing: the view 25 deg down (the front in view), nosed 30 deg down, back level from 3.6 s\n");
    g_noseDown = -30.0;
    const Whip wb = RideWhip(0.5, -25.0, 0.0, 0.0);
    g_noseDown = 0.0;
    printf("  50%%: zoomed to %.2f, tilted %+.1f deg (turning the head alone: %+.1f), the tip at most %.2f of the way to the edge; back to %.2f at the end (1 s after)\n",
           wb.minZoom, wb.tilt, b1.tilt, wb.worst, wb.endZoom);
    Check(wb.minZoom < 0.75 && wb.worst < 1.1, "widening: zoomed out, the front kept in the picture (a moment's dip at most)");
    Check(wb.tilt < b1.tilt - 5.0, "widening: tilts less than turning the head alone (what 1.4x wider can't keep, at this test's narrow 35 deg view)");
    Check(wb.endZoom > 0.9, "widening: eases back in once the front is back in view");

    printf("\nWidening the view, the leaned whip under a held view (70 deg across, laid over 25 deg in 0.35 s)\n");
    const Whip ww = RideWhip(1.0), wst = RideWhip(1.0, -6.0, 70.0, -25.0, true);
    printf("  100%%: the tip at most %.2f of the way to the edge (%.2f with it off), zoomed to %.2f, tilted %+.1f (%+.1f), its zoom's rate changed by at most %.2f/s in a frame (stepped: %.2f, at most %.2f of the way)\n",
           ww.worst, w0.worst, ww.minZoom, ww.tilt, w1.tilt, ww.zoomJerk, wst.zoomJerk, wst.worst);
    Check(ww.worst <= 1.0 && wst.worst <= 1.0, "widening, the whip: the tip stays on screen on every frame");
    Check(ww.sky < 1e-6, "widening: the sky turns exactly with the world");
    Check(ww.jerk < 60.0 && wst.zoomJerk < 2.0 * ww.zoomJerk + 0.5, "widening: smooth, and as smooth in physics steps");
    g_method = 0;

    printf("\n%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
