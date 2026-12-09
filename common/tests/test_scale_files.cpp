// Tests for common/scale_files.h. Usage: sh common/tests/run.sh
#include "../scale_files.h"

#include <cstdio>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static void touchFile(const std::string& p) { std::ofstream(p) << "x\n"; }

int main()
{
    char tmpl[] = "/tmp/scalefilesXXXXXX";
    const std::string dir = mkdtemp(tmpl);

    // missing folder: the built-in entries only
    {
        auto s = scales::scaleList(dir + "/nothing");
        CHECK(s.size() == 1 && s[0].name == "12-EDO" && s[0].path.empty());
        auto m = scales::mappingList(dir + "/nothing");
        CHECK(m.size() == 1 && m[0].name == "Linear" && m[0].path.empty());
    }

    touchFile(dir + "/12-EDO.scl");     // hidden: the built-in 12-EDO stands for it (any case)
    touchFile(dir + "/b.scl");
    touchFile(dir + "/A.scl");
    touchFile(dir + "/ji_7.SCL");
    touchFile(dir + "/notes.txt");
    touchFile(dir + "/31edo.kbm");
    {
        auto s = scales::scaleList(dir);
        CHECK(s.size() == 4);
        CHECK(s[0].name == "12-EDO" && s[0].path.empty());
        CHECK(s[1].name == "A" && s[2].name == "b" && s[3].name == "ji_7");
        CHECK(s[1].path == dir + "/A.scl");
        CHECK(scales::find(s, "b") == 2 && scales::find(s, "gone") == -1);
        auto m = scales::mappingList(dir);
        CHECK(m.size() == 2 && m[1].name == "31edo");
    }

    // a file named 12-edo2 is not the built-in one
    touchFile(dir + "/12-edo2.scl");
    CHECK(scales::find(scales::scaleList(dir), "12-edo2") >= 0);

    // the cap: at most 64 entries, built-in included
    for (int i = 0; i < 80; ++i) { char n[64]; std::snprintf(n, sizeof n, "/z%02d.scl", i); touchFile(dir + n); }
    {
        auto s = scales::scaleList(dir);
        CHECK((int)s.size() == scales::kMaxEntries);
        CHECK(s[0].name == "12-EDO");
    }

    // knob steps: 1-based, past the end stays on the last entry
    CHECK(scales::entryOfStep(1, 4) == 0);
    CHECK(scales::entryOfStep(4, 4) == 3);
    CHECK(scales::entryOfStep(9, 4) == 3);
    CHECK(scales::entryOfStep(0, 4) == 0);
    CHECK(scales::entryOfStep(5, 0) == 0);

    std::printf(fails ? "scale_files: %d FAIL\n" : "scale_files: all pass\n", fails);
    return fails ? 1 : 0;
}
