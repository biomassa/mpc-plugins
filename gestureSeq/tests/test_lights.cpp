// Checks the LinnStrument light patterns (src/linn_lights.h) against linnkit's reference grids, pad by pad, as
// linn.lights.js is tested: the fixtures in ~/Dropbox/musicstuff/Max 9/linnstrument/tests/fixtures/linnkit-grids*
// (FIXTURES), scales in its SCL folder (SCL). Patterns: root ji kite factors steps consonance harmonics.
// Options from the file name: _limitN, _rootN, _lowN, _32, _nosub. Build + run: sh tests/run.sh
#include "../src/linn_lights.h"

#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <map>
#include <sstream>

static std::string readFile(const std::string& p)
{
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

int main()
{
    const char* fx = std::getenv("FIXTURES");
    const char* sclDir = std::getenv("SCL");
    if (!fx || !sclDir) { std::printf("lights: FIXTURES / SCL not set, skipped\n"); return 0; }
    const std::map<std::string, int> pat = {{"root", linn::kRoot}, {"ji", linn::kJi}, {"kite", linn::kKite}, {"factors", linn::kFactors},
                                            {"steps", linn::kSteps}, {"consonance", linn::kConsonance}, {"harmonics", linn::kHarmonics}};
    int files = 0, fails = 0, pads = 0, colours = 0;
    for (const char* sub : {"/linnkit-grids", "/linnkit-grids-more"})
    {
        const std::string dir = std::string(fx) + sub;
        DIR* d = opendir(dir.c_str());
        if (!d) continue;
        while (dirent* e = readdir(d))
        {
            const std::string fn = e->d_name;
            if (fn.size() < 5 || fn.substr(fn.size() - 4) != ".txt") continue;
            const std::string text = readFile(dir + "/" + fn);
            const size_t h = text.find("\nrows +");
            if (h == std::string::npos) continue;
            int off = 0, low = 0, root = 60;
            char lights[32] = {0};
            if (std::sscanf(text.c_str() + h + 1, "rows +%d, bottom-left MIDI %d, notes %*d..%*d, root MIDI %d, lights %31s", &off, &low, &root, lights) != 4) continue;
            auto it = pat.find(lights);
            if (it == pat.end()) continue;   // patterns scalaMPE does not have (names, mos, chain ...)
            // the scale name: the file name before _<pattern>
            const std::string key = std::string("_") + lights;
            const std::string scaleName = fn.substr(0, fn.find(key));
            int limit = 7; bool h32 = fn.find("_32") != std::string::npos, sub = fn.find("_nosub") == std::string::npos;
            const size_t lp = fn.find("_limit");
            if (lp != std::string::npos) limit = std::atoi(fn.c_str() + lp + 6);
            linn::Scl s;
            if (!linn::readScl(readFile(std::string(sclDir) + "/" + scaleName + ".scl"), s)) { std::printf("no scale %s\n", scaleName.c_str()); ++fails; continue; }
            const std::vector<linn::Swatch> sw = linn::Painter(s).swatches(it->second, limit, h32, sub);
            // the 8 grid rows (top first) after the header
            std::istringstream is(text.substr(h + 1));
            std::string line;
            std::getline(is, line);
            bool ok = true;
            for (int r = 7; r >= 0 && std::getline(is, line); --r)
            {
                std::istringstream ls(line);
                std::string w1, w2, cell;
                ls >> w1 >> w2;   // "row N"
                for (int c = 0; c < 25 && (ls >> cell); ++c)
                {
                    const int note = low + r * off + c;
                    std::string want = cell, got;
                    if (note < 0 || note > 127) got = "!!";
                    else
                    {
                        const int n = s.n();
                        const linn::Swatch& w = sw[(size_t)(((note - root) % n + n) % n)];
                        got = w.label.empty() ? "." : w.label;
                    }
                    ++pads;
                    if (got != want)
                    {
                        if (ok) std::printf("FAIL %s row %d col %d note %d: want %s got %s\n", fn.c_str(), r + 1, c + 1, note, want.c_str(), got.c_str());
                        ok = false;
                    }
                }
            }
            // the CC 22 colours, when the grid lists them
            const size_t cp = text.find("CC22 colours");
            if (cp != std::string::npos)
            {
                std::istringstream cs(text.substr(cp));
                std::getline(cs, line);
                for (int r = 7; r >= 0 && std::getline(cs, line); --r)
                {
                    std::istringstream ls(line);
                    std::string w1, w2;
                    ls >> w1 >> w2;
                    int want = 0;
                    for (int c = 0; c < 25 && (ls >> want); ++c)
                    {
                        const int note = low + r * off + c;
                        int got = linn::kOff;
                        if (note >= 0 && note <= 127) { const int n = s.n(); got = sw[(size_t)(((note - root) % n + n) % n)].colour; }
                        ++colours;
                        if (got != want)
                        {
                            if (ok) std::printf("FAIL %s colour row %d col %d: want %d got %d\n", fn.c_str(), r + 1, c + 1, want, got);
                            ok = false;
                        }
                    }
                }
            }
            ++files;
            if (!ok) ++fails;
        }
        closedir(d);
    }
    std::printf("lights: %d grids, %d labels and %d colours compared, %d grids failed\n", files, pads, colours, fails);
    return fails ? 1 : 0;
}
