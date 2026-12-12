// standings_test.cpp
//   The standings (standings.cpp) on a square track 100 units a side: four timing gates, one in the middle
//   of each side (the first lap 0 1 2 3, a later lap "3 0 1 2 3" from the finish line), riders going round
//   it at their own speeds from the same start. Some of the states come in before the gates are known (as
//   in the game, where the lap timer tells the track a few checkpoints in).
//     A 25 u/s, B 24 u/s, C 20 u/s, D 12 u/s (lapped).
//
//   Build: cl /EHsc /std:c++17 tests\standings_test.cpp src\standings.cpp

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "../src/standings.h"

using namespace mxcam;

namespace {
int g_failures = 0;
void Check(bool ok, const char* what)
{
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    g_failures += ok ? 0 : 1;
}

// Round the square (corners at 0 and 100), anticlockwise from (50, 0) along +x: where after d units.
void At(double d, float& x, float& z)
{
    d = std::fmod(d + 50.0, 400.0);
    if (d < 100) { x = static_cast<float>(d); z = 0; }
    else if (d < 200) { x = 100; z = static_cast<float>(d - 100); }
    else if (d < 300) { x = static_cast<float>(300 - d); z = 100; }
    else { x = 0; z = static_cast<float>(400 - d); }
}
}  // namespace

int main()
{
    standings::TestReset();
    standings::NewRace(7, { "96", "94", "3", "26" }, { "Lawrence", "Roczen", "Tomac", "Prado" },
                       { "crf450(2025)|x", "rmz450|x", "yz450f|x", "250sxf(2018)|@!Dew Racing KTM/x" }, 2, 5);
    // Gates: across each side's middle, the way round. (Side 1 middle (100, 50) going +z, side 2 (50, 100)
    // going -x, side 3 (0, 50) going -z, and the finish (50, 0) going +x a little past the start: (60, 0).)
    const std::vector<double> gates = { 100, 50, 0, 20, 50, 100, -20, 0, 0, 50, 0, -20, 60, 0, 20, 0 };
    const double speed[4] = { 25, 24, 20, 12 };
    std::vector<standings::Sample> batch;
    for (int step = 1; step <= 50 * 70; ++step) {  // 70 s at 50 states a second
        const double t = step / 50.0;
        batch.clear();
        for (int r = 0; r < 4; ++r) {
            float x, z;
            At(speed[r] * t, x, z);
            batch.push_back(standings::Sample{ r, x, z, t });
        }
        standings::Feed(7, batch);
        if (step == 50 * 6)  // the track told 6 s in
            standings::SetCourse(1, gates, { 0, 1, 2, 3 }, { 3, 0, 1, 2, 3 });
    }
    standings::Board b;
    unsigned version = 0;
    const bool have = standings::Current(b, version);
    printf("LAP %d/%d\n", b.lap, b.laps);
    for (size_t i = 0; i < b.rows.size(); ++i)
        printf("  %zu. #%-3s %-10s %s%.3f %s%s\n", i + 1, b.rows[i].number.c_str(), b.rows[i].name.c_str(), i ? "-" : " ", b.rows[i].gap,
               b.rows[i].lapsDown ? "(laps down " : "", b.rows[i].lapsDown ? std::to_string(b.rows[i].lapsDown).append(")").c_str() : "");
    Check(have && b.rows.size() == 4, "all four on the board");
    Check(b.rows.size() == 4 && b.rows[0].name == "Lawrence" && b.rows[1].name == "Roczen" && b.rows[2].name == "Tomac" &&
              b.rows[3].name == "Prado", "in order of who's furthest round");
    // 70 s: A has gone 1750 units (4.4 laps: lap 5). B's gap at its last gate: the same point reached
    // 1/24 - 1/25 s per unit later.
    Check(b.lap == 5, "the leader's lap (from the first lap's gates and the later laps')");
    if (b.rows.size() == 4) {
        const double p = std::floor((24.0 * 70.0 - 10.0) / 100.0) * 100.0 + 10.0;  // (B's last gate: every 100 units from 10 on)
        const double want = p / 24.0 - p / 25.0;
        printf("  B's gap %.3f, expected %.3f\n", b.rows[1].gap, want);
        Check(std::fabs(b.rows[1].gap - want) < 0.05, "the gap: the time between them at the second's last gate");
        Check(b.rows[3].lapsDown == 2 && b.rows[2].lapsDown == 0, "a lapped rider shows the laps down (D: 910 units behind, 2 laps)");
        Check(b.rows[2].you, "yours marked");
    }
    // The holeshot: A, leading 15 s after the gate's drop (seen a moment in). The fastest lap: A's (400 units at 25 u/s: 16 s), every lap the same - the first one
    // counted, lap 2, ending at the finish line 410 + 400 = 810 units round.
    printf("  holeshot slot %d at %.2f s; fastest lap slot %d %.3f s, ended %.2f s\n", b.holeshot, b.holeshotAt, b.fastest, b.fastestLap, b.fastestAt);
    Check(b.holeshot == 0 && std::fabs(b.holeshotAt - 15.0) < 0.01, "the holeshot: the leader 15 s after the drop, when");
    Check(b.fastest == 0 && std::fabs(b.fastestLap - 16.0) < 0.05 && std::fabs(b.fastestAt - 810.0 / 25.0) < 0.2,
          "the fastest lap: whose, how long, and when it was first set");
    Check(b.rows.size() == 4 && b.rows[0].maker == standings::kHonda && b.rows[1].maker == standings::kSuzuki &&
              b.rows[2].maker == standings::kYamaha && b.rows[3].maker == standings::kKtm, "each rider's maker from the bike's model");
    Check(standings::MakerOf("2025 ktm 250|x") == standings::kKtm && standings::MakerOf("kx250f|x") == standings::kKawasaki &&
              standings::MakerOf("fc250|x") == standings::kHusqvarna && standings::MakerOf("mc450f|x") == standings::kGasGas &&
              standings::MakerOf("2019 TM Racing 4s 250|x") == standings::kTm && standings::MakerOf("mystery|x") == standings::kMakerUnknown,
          "makers by name and by model");
    // The bike skin's name over the model (lines from a real lobby's recording): most ride the KTM 250 or
    // the Husqvarna 450 with another maker's skin.
    const auto Of = [](const char* line) { return standings::MakerOf(line); };
    Check(Of("250sxf(2018)|@Jerryn 2026 Kit by Cadams/rider_body-2026 Thor Synth Blue-900.png|@Jerryn 2026 Kit by Cadams/250sxfv2016-2026 GPF Yamaha-900.png|@Pirelli MX 32/wheels-Pirelli mx32 By LC Creations-Black.png|@Jerryn 2026 Kit by Cadams/rider_head-2026 Astars SM10-Blue White Black Jerryn.png") == standings::kYamaha &&
              Of("fc450(2017)|@!!!Alpinestars boots gear/rider_body-@DrDewRacing MXS26- Blurred Lines - 44 Blue Boots.png|@Dew Racing Honda/fc450v2016-@DrDewRacing- Dew Racing Honda - 404.png|@twizzy sx blue wheels/wheels-2023 Twizzy SX-Black X Blue.png|@Bell Moto 10/rider_head-@DrDewRacing Bell Moto 10- MXS26 Blurred Lines.png") == standings::kHonda &&
              Of("fc450(2018)|@Leatt Gear/rider_body-2027 Leatt-4.5 Lite Red Black RB Good  #82.png|@ducati/fc450v2016-2027 Ducati Desmo-Public Stock.png|@!!!!WHEELS/wheels-2025 BH Wheels -Black Ti.png|@shoei/rider_head-Shoei VFX-Monster Plain Bentley.png") == standings::kDucati &&
              Of("250sxf(2017)|@rider_body-2026 110 Racing-Hyperion Crimson.png|@Dewcati/250sxfv2016-@DrDewRacing- Dewcati - Blank.png|@@DrDewRacing/wheels-2026 @DrDewRacing Dunlop MX32- Black Black.png|@AMA PAck/rider_head-2026 AMA Fox V3 RS-DNGR Blue.png") == standings::kDucati &&
              Of("rmz450(2018)|@2026-5 FXR Vapor/rider_body-2026 FXR Vapor-Force.png||@Scram/wheels-MX14-Black.png|@6D KMR/rider_head-26' KMR 6D ATR3 - Brian - White x White.png") == standings::kSuzuki &&
              Of("fc450(2018)|@26 FNR SX GEAR HELMETS/rider_body-26 FNR SX-TLD SE ULTRA Optic White #926.png|@926/fc450v2016-bydfc-#926.png|@26 FNR SX BIKE WHEELS/wheels-26 FNR SX-Dunlop MX34 BLACK BLACK.png|@26 FNR SX GEAR HELMETS/rider_head-26 FNR SX-TLD SE5 Stealth Black (TLD Graph White).png") == standings::kHusqvarna &&
              Of("250sxf(2018)|@x/rider_body-a.png|@!!!BIKES/250sxfv2016-2023 Platinum KTM-#70.png|@2027.DEFYxJZMC.Honda.Test/wheels-2027 DEFY x JZMC Honda Dunlop MX34-Test Black & Red.png|@h/rider_head-b.png") == standings::kKtm &&
              Of("fc450(2017)|@g/rider_body-2026 Flannel-Red.png|@Dew Racing TM/fc450v2016-@DrDewRacing- Dew Racing TM - Blank.png|@w/wheels-2026 @DrDewRacing Dunlop MX32- Black Red.png|@h/rider_head-@DrDewRacing Fox V3- Black Crow.png") == standings::kTm &&
              Of("fc450(2017)|@g/rider_body-a.png|@Dew Racing TM/fc450v2016-@DrDewRacing- Blank.png||") == standings::kTm &&
              Of("fc450(2017)|@g/rider_body-a.png|@x/fc450v2016-Factory TM.png||") == standings::kTm,
          "the bike skin's maker first (not the gear's, the wheels' or the helmet's), else the model's");
    Check(Of("250sxf(2018)|@g/rider_body-a.png|@Honda Pack/250sxfv2016-Yamaha replica.png||") == standings::kYamaha &&
              Of("fc450(2018)|@g/rider_body-a.png|@skins/fc450v2016-Beta version 2.png||") == standings::kHusqvarna &&
              Of("fc450(2018)|@g/rider_body-a.png|@TM Designs/fc450v2016-Custom.png||") == standings::kHusqvarna &&
              Of("250sxf(2018)|@g/rider_body-a.png|@x/250sxfv2016-Team Beta Factory.png||") == standings::kBeta,
          "safeguards: the file's name before its folder's; short names only as words of their own");
    Check(Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-2026 GPF YZ250F #12.png||") == standings::kYamaha &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-Factory CRF450R.png||") == standings::kHonda &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-KX450 replica.png||") == standings::kKawasaki &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-Team RM-Z 450.png||") == standings::kSuzuki &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-Platinum SX-F.png||") == standings::kKtm &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-MC 250F stock.png||") == standings::kGasGas &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-CR 250 two stroke.png||") == standings::kHonda &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-26 FNR SX.png||") == standings::kHusqvarna &&
              Of("250sxf(2018)|@g/rider_body-a.png|@2023 Covenant Racing/250sxfv2016-2023 CR SX Yamaha-233.png||") == standings::kYamaha &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-MC 2026 Kit.png||") == standings::kKtm,
          "the models' own names in a skin's: yz, crf, kx, rm-z, sx-f; mc/cr only with a size; never SX (supercross), CR (Covenant Racing) or a year");
    Check(Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-2026 TM 450 Fi Corse.png||") == standings::kTm &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-250Fi factory.png||") == standings::kTm &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-EN 300 kit.png||") == standings::kTm &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-MX 250 kit.png||") == standings::kKtm &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-RX 450 factory.png||") == standings::kBeta &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-2027 450 RXF.png||") == standings::kBeta &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-RR 300 race.png||") == standings::kBeta &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-X-Trainer.png||") == standings::kBeta &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-SE 300 Factory.png||") == standings::kSherco &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-450 SEF.png||") == standings::kSherco &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-TF 250-X.png||") == standings::kTriumph &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-Desmo450 MX.png||") == standings::kDucati &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-XXF 450 2026.png||") == standings::kFantic &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Kit/250sxfv2016-XX 125.png||") == standings::kFantic &&
              Of("250sxf(2018)|@g/rider_body-a.png|@Fantic Factory/250sxfv2016-Blank.png||") == standings::kFantic &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-SE Blue.png||") == standings::kHusqvarna &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-Team XX.png||") == standings::kHusqvarna &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-Desmo250 EDX.png||") == standings::kDucati &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-Desmo 450 MX Factory.png||") == standings::kDucati &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-450 EDS.png||") == standings::kDucati &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-Stark Varg MX 1.2.png||") == standings::kStark &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-VargEX Alpha.png||") == standings::kStark &&
              Of("fc450(2018)|@Stark Future/fc450v2016-Blank.png||") == standings::kStark &&
              Of("fc450(2018)|@g/rider_body-a.png|@Kit/fc450v2016-Starkey Blue.png||") == standings::kHusqvarna,
          "the smaller makers' models: TM Fi/EN (not MX 250), Beta RX/RXF/RR/Xtrainer, Sherco SE/SEF, Triumph TF, Ducati Desmo, Fantic XX/XXF; none without a size");
    standings::Feed(8, batch);  // (another recording's: ignored)
    Check(standings::Current(b, version), "states of another recording are left out");

    // The lap timer told another track first (a stadium's tracks share a start gate: in the game it named
    // Philadelphia on Salt Lake City) and the right one 40 s in: counted over from the race's start, the
    // board is as above - not one or two riders in the wrong order.
    std::vector<std::string> before;
    for (const standings::Row& r : b.rows)
        before.push_back(r.name + "/" + std::to_string(r.lapsDown) + "/" + std::to_string(static_cast<int>(r.gap * 100)));
    standings::TestReset();
    standings::NewRace(9, { "96", "94", "3", "26" }, { "Lawrence", "Roczen", "Tomac", "Prado" },
                       { "crf450(2025)|x", "rmz450|x", "yz450f|x", "250sxf(2018)|x" }, 2, 5);
    const std::vector<double> wrong = { 300, 300, 1, 0, 320, 300, 1, 0, 340, 300, 1, 0 };
    for (int step = 1; step <= 50 * 70; ++step) {
        const double t = step / 50.0;
        batch.clear();
        for (int r = 0; r < 4; ++r) {
            float x, z;
            At(speed[r] * t, x, z);
            batch.push_back(standings::Sample{ r, x, z, t });
        }
        standings::Feed(9, batch);
        if (step == 50 * 2)
            standings::SetCourse(5, wrong, { 0, 1, 2 }, { 2, 0, 1, 2 });
        if (step == 50 * 40)
            standings::SetCourse(1, gates, { 0, 1, 2, 3 }, { 3, 0, 1, 2, 3 });
    }
    standings::Board b2;
    unsigned version2 = 0;
    standings::Current(b2, version2);
    std::vector<std::string> after;
    for (const standings::Row& r : b2.rows)
        after.push_back(r.name + "/" + std::to_string(r.lapsDown) + "/" + std::to_string(static_cast<int>(r.gap * 100)));
    for (const std::string& s : after)
        printf("  %s\n", s.c_str());
    bool same = b2.rows.size() == b.rows.size() && b2.lap == b.lap;
    for (size_t i = 0; same && i < b.rows.size(); ++i)  // (the gaps from the kept states, a tenth of a second apart: within 0.05 s)
        same = b2.rows[i].name == b.rows[i].name && b2.rows[i].lapsDown == b.rows[i].lapsDown && std::fabs(b2.rows[i].gap - b.rows[i].gap) < 0.05;
    Check(same, "another track told first, the right one later: counted over from the race's start");
    // Joined a race already going (watching): the recording starts 100 s in. Nobody crosses the start's
    // checkpoints - before, nobody was counted, one rider at most on the board. Now all four, in order,
    // the lapped one's laps down worked out from the race's clock.
    standings::TestReset();
    standings::NewRace(10, { "96", "94", "3", "26" }, { "Lawrence", "Roczen", "Tomac", "Prado" },
                       { "crf450(2025)|x", "rmz450|x", "yz450f|x", "250sxf(2018)|x" }, -1, 0);
    standings::SetCourse(1, gates, { 0, 1, 2, 3 }, { 3, 0, 1, 2, 3 });
    for (int step = 50 * 100; step <= 50 * 220; ++step) {
        const double t = step / 50.0;
        batch.clear();
        for (int r = 0; r < 4; ++r) {
            float x, z;
            At(speed[r] * t, x, z);
            batch.push_back(standings::Sample{ r, x, z, t });
        }
        standings::Feed(10, batch);
    }
    standings::Board b3;
    unsigned version3 = 0;
    standings::Current(b3, version3);
    printf("  joined 100 s in, at 220 s: lap %d\n", b3.lap);
    for (size_t i = 0; i < b3.rows.size(); ++i)
        printf("    %zu. %s -%.3f, %d laps down\n", i + 1, b3.rows[i].name.c_str(), b3.rows[i].gap, b3.rows[i].lapsDown);
    // (At 220 s A has gone 5500 units: 13.75 laps round; D 2640: 6.6 - about 7 laps down.)
    Check(b3.rows.size() == 4 && b3.rows[0].name == "Lawrence" && b3.rows[1].name == "Roczen" && b3.rows[2].name == "Tomac" &&
              b3.rows[3].name == "Prado",
          "joined mid-race: everyone on the board, in order");
    // The same race counted from its start: the board joined mid-race must say the same (laps down are
    // counted in checkpoints, so C - just short of the line - is a checkpoint-count 3 either way).
    standings::TestReset();
    standings::NewRace(11, { "96", "94", "3", "26" }, { "Lawrence", "Roczen", "Tomac", "Prado" },
                       { "crf450(2025)|x", "rmz450|x", "yz450f|x", "250sxf(2018)|x" }, -1, 0);
    standings::SetCourse(1, gates, { 0, 1, 2, 3 }, { 3, 0, 1, 2, 3 });
    for (int step = 1; step <= 50 * 220; ++step) {
        const double t = step / 50.0;
        batch.clear();
        for (int r = 0; r < 4; ++r) {
            float x, z;
            At(speed[r] * t, x, z);
            batch.push_back(standings::Sample{ r, x, z, t });
        }
        standings::Feed(11, batch);
    }
    standings::Board whole;
    unsigned wholeVersion = 0;
    standings::Current(whole, wholeVersion);
    bool sameLaps = whole.rows.size() == b3.rows.size() && whole.lap == b3.lap;
    for (size_t i = 0; sameLaps && i < whole.rows.size(); ++i) {
        printf("    from the start: %zu. %s, %d laps down\n", i + 1, whole.rows[i].name.c_str(), whole.rows[i].lapsDown);
        sameLaps = whole.rows[i].name == b3.rows[i].name && whole.rows[i].lapsDown == b3.rows[i].lapsDown;
    }
    Check(sameLaps, "joined mid-race: the leader's lap and the laps down as if counted from the start (from the race's clock)");
    // A race of 60 s + 1 lap, the riders standing in the gate till it drops at 13.875 s (as the game's
    // recordings have it), then at their speeds; ridden on for a minute after (the cool-down lap): the
    // timer from the drop, time up, LAST LAP, the leader's flag, everyone after it finished at their next
    // time over the line, and the order kept from there.
    standings::TestReset();
    standings::NewRace(12, { "96", "94", "3", "26" }, { "Lawrence", "Roczen", "Tomac", "Prado" },
                       { "crf450(2025)|x", "rmz450|x", "yz450f|x", "250sxf(2018)|x" }, 2, 1, 60.0);
    standings::SetCourse(1, gates, { 0, 1, 2, 3 }, { 3, 0, 1, 2, 3 });
    const double drop = 1776.0 / 128.0;
    bool sawTimeUp = false, sawLast = false;
    double finishedAt = -1;
    std::vector<std::string> atFlag;
    for (int step = 0; step <= 50 * 160; ++step) {
        const double t = step / 50.0;
        batch.clear();
        for (int r = 0; r < 4; ++r) {
            float x, z;
            // (Slow ones a bit quicker here: all on the lead lap but D, a lap down by the end.)
            const double v = r == 3 ? 15.0 : speed[r];
            At(v * std::max(0.0, t - drop), x, z);
            batch.push_back(standings::Sample{ r, x, z, t });
        }
        standings::Feed(12, batch);
        standings::Board now;
        unsigned nowVersion = 0;
        standings::Current(now, nowVersion);
        sawTimeUp = sawTimeUp || now.phase == standings::kTimeUp;
        sawLast = sawLast || (now.phase == standings::kTimeUp && now.toGo == 1);
        if (now.phase == standings::kFinished && finishedAt < 0) {
            finishedAt = t;
            char status[32];
            standings::StatusText(now, status, sizeof status);
            printf("  the flag at %.2f s (timer %.2f): [%s]\n", t, now.clock, status);
        }
        if (step == 50 * 120)
            for (const standings::Row& r : now.rows)
                atFlag.push_back(r.name);
    }
    standings::Board end;
    unsigned endVersion = 0;
    standings::Current(end, endVersion);
    for (size_t i = 0; i < end.rows.size(); ++i)
        printf("    %zu. %s -%.3f%s%s\n", i + 1, end.rows[i].name.c_str(), end.rows[i].gap, end.rows[i].lapsDown ? " (laps down)" : "",
               end.rows[i].finished ? "  FINISHED" : "");
    // (A: 400 units a lap at 25/s, 16 s; its laps end at the line, 410 + 400k units in. Time's up 73.875 s
    // in: A's lap then ends at 1610 units (64.4 s after the drop: 78.3 s) - then one more, at 2010 (94.3 s).)
    Check(sawTimeUp && sawLast && std::fabs(finishedAt - (drop + 2010.0 / 25.0)) < 0.1,
          "a race of time + 1 lap: time up, LAST LAP, the leader's flag at the line after (drop + 80.4 s)");
    std::vector<std::string> endNames;
    for (const standings::Row& r : end.rows)
        endNames.push_back(r.name);
    bool allIn = end.rows.size() == 4;
    for (size_t i = 0; allIn && i < 4; ++i)
        allIn = end.rows[i].finished;
    // (The timer a touch short: the gate's drop is seen once riders have moved 2 units off. C 400 units
    // behind at the flag, D 800: one and two laps down.)
    Check(end.phase == standings::kFinished && allIn && endNames == atFlag && std::fabs(end.clock - 2010.0 / 25.0) < 0.2 &&
              endNames.size() == 4 && endNames[0] == "Lawrence" && endNames[3] == "Prado" && end.rows[1].lapsDown == 0 &&
              end.rows[2].lapsDown == 1 && end.rows[3].lapsDown == 2,
          "after the flag: everyone finished at the line, the order kept through the cool-down lap, the timer stopped at the race's time");
    std::vector<int> places;
    unsigned placesVersion = 0;
    Check(standings::Places(places, placesVersion) && places.size() == 4 && places[0] == 1 && places[1] == 2 && places[2] == 3 && places[3] == 4,
          "each rider's place, for the gamer tags");
    // The holeshot with a gate near the start: B (slot 1) launches at 40 u/s for 3 s - through the first
    // gate first, 2.5 s after the drop - then fades to 15 u/s; A holds 25 u/s and leads by 15 s (375 units
    // round to B's 300). Not known before 15 s; then A's, not B's.
    standings::TestReset();
    standings::NewRace(13, { "96", "94" }, { "Lawrence", "Roczen" }, { "crf450(2025)|x", "rmz450|x" }, 0, 5);
    standings::SetCourse(1, gates, { 0, 1, 2, 3 }, { 3, 0, 1, 2, 3 });
    int holeBefore = -2;
    for (int step = 0; step <= 50 * 40; ++step) {
        const double t = step / 50.0, run = std::max(0.0, t - drop);
        batch.clear();
        float x, z;
        At(25.0 * run, x, z);
        batch.push_back(standings::Sample{ 0, x, z, t });
        At(run < 3.0 ? 40.0 * run : 120.0 + 15.0 * (run - 3.0), x, z);
        batch.push_back(standings::Sample{ 1, x, z, t });
        standings::Feed(13, batch);
        if (step == static_cast<int>((drop + 10.0) * 50)) {
            standings::Board early;
            unsigned earlyVersion = 0;
            standings::Current(early, earlyVersion);
            holeBefore = early.holeshot;
        }
    }
    standings::Board hole;
    unsigned holeVersion = 0;
    standings::Current(hole, holeVersion);
    printf("  gate near the start: holeshot at 10 s %d, then slot %d at %.2f s\n", holeBefore, hole.holeshot, hole.holeshotAt);
    Check(holeBefore == -1 && hole.holeshot == 0 && std::fabs(hole.holeshotAt - 15.0) < 0.01,
          "the holeshot: who leads 15 s in, not who was first through a gate by the start");
    printf("\n%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
