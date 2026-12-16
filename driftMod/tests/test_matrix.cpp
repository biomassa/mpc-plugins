// test_matrix.cpp - driftMod's MATRIX row maths (dm_matrix.h) against the MPC's own Mod Matrix, measured on the MPC One
// G2 (MPC 3.11, 2026-12-17): Source = Velocity (x = velocity / 127), Target = Pitch (full scale 12 semitones). Each
// file in tests/mpc_matrix/ is one setting; every measured point must match within 0.03 semitone.
//
// SPDX-License-Identifier: MIT

#include "dm_matrix.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

static int checks = 0, fails = 0;

struct Case { const char* file; dmx::RowCfg cfg; };

static dmx::RowCfg cfg(int shp = dmx::kLinear, float samt = 1, float amt = 1, bool bip = false, float mn = 0, float mx = 1,
                       bool via = false, float vamt = 1)
{
    dmx::RowCfg c;
    c.src = 1; c.shp = (uint8_t)shp; c.samt = samt; c.amt = amt; c.bip = bip; c.mn = mn; c.mx = mx;
    c.via = via ? 1 : 0; c.vamt = vamt;   // VIA = Velocity as well: v = x
    return c;
}

int main(int argc, char** argv)
{
    const std::string dir = argc > 1 ? argv[1] : "tests/mpc_matrix";
    using namespace dmx;
    const std::vector<Case> cases = {
        {"linear_uni", cfg()},
        {"shp00_Linear", cfg(kLinear)}, {"shp01_Square", cfg(kSquare)}, {"shp01_Square_samt50", cfg(kSquare, 0.5f)},
        {"shp02_Cubic", cfg(kCubic)}, {"shp03_InvSquare", cfg(kInvSquare)}, {"shp04_InvCubic", cfg(kInvCubic)},
        {"shp05_SquareRoot", cfg(kSqrt)}, {"shp06_CubeRoot", cfg(kCbrt)}, {"shp07_Sine", cfg(kSine)},
        {"shp07_Sine_samt50", cfg(kSine, 0.5f)}, {"shp08_DoubleSine", cfg(kDoubleSine)},
        {"shp09_Q0025", cfg(kQ0025)}, {"shp09_Q0025_samt50", cfg(kQ0025, 0.5f)}, {"shp10_Q0050", cfg(kQ0050)},
        {"shp11_Q0075", cfg(kQ0075)}, {"shp12_Q2550", cfg(kQ2550)}, {"shp13_Q5075", cfg(kQ5075)},
        {"shp13_Q5075_fine", cfg(kQ5075)},
        {"amt50", cfg(kLinear, 1, 0.5f)}, {"amt-50", cfg(kLinear, 1, -0.5f)}, {"amt-100", cfg(kLinear, 1, -1)},
        {"bip_amt100", cfg(kLinear, 1, 1, true)}, {"bip_amt50", cfg(kLinear, 1, 0.5f, true)},
        {"min25_max75", cfg(kLinear, 1, 1, false, 0.25f, 0.75f)}, {"min50_max100", cfg(kLinear, 1, 1, false, 0.5f, 1)},
        {"min0_max50", cfg(kLinear, 1, 1, false, 0, 0.5f)}, {"min75_max25", cfg(kLinear, 1, 1, false, 0.75f, 0.25f)},
        {"bip_min25_max75", cfg(kLinear, 1, 1, true, 0.25f, 0.75f)},
        {"via_vel_vamt100", cfg(kLinear, 1, 1, false, 0, 1, true, 1)}, {"via_vel_vamt50", cfg(kLinear, 1, 1, false, 0, 1, true, 0.5f)},
        {"via_vel_vamt100_amt50", cfg(kLinear, 1, 0.5f, false, 0, 1, true, 1)},
        {"combo_square_bip", cfg(kSquare, 1, 1, true)}, {"combo_square_min25_max75", cfg(kSquare, 1, 1, false, 0.25f, 0.75f)},
        {"combo_amt50_min25_max75", cfg(kLinear, 1, 0.5f, false, 0.25f, 0.75f)},
        {"combo_via_min25_max75", cfg(kLinear, 1, 1, false, 0.25f, 0.75f, true, 1)},
    };
    for (const Case& c : cases)
    {
        std::ifstream f(dir + "/" + c.file + ".csv");
        if (!f) { ++checks; ++fails; std::printf("FAIL %s: file missing\n", c.file); continue; }
        std::string line;
        std::getline(f, line);   // header
        int points = 0;
        double worst = 0;
        while (std::getline(f, line))
        {
            std::stringstream ss(line);
            std::string a, b, s;
            std::getline(ss, a, ','); std::getline(ss, b, ','); std::getline(ss, s, ',');
            const double st = std::atof(s.c_str());
            if (s.find("nan") != std::string::npos || std::isnan(st)) continue;   // a note too quiet to measure
            const float x = std::atoi(a.c_str()) / 127.0f;
            const double ours = 12.0 * rowOut(c.cfg, x, x);
            worst = std::max(worst, std::fabs(ours - st));
            ++points;
        }
        ++checks;
        if (points < 4 || worst > 0.03) { ++fails; std::printf("FAIL %s: %d points, worst %.4f semitones\n", c.file, points, worst); }
    }
    // a BIPOLAR modulator enters as 0..1 (user 2026-12-17)
    ++checks;
    if (std::fabs(srcValue(-1.0f, true)) > 1e-6f || std::fabs(srcValue(1.0f, true) - 1.0f) > 1e-6f || std::fabs(srcValue(0.3f, false) - 0.3f) > 1e-6f)
    { ++fails; std::printf("FAIL srcValue\n"); }
    std::printf("matrix: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
