// Tests for common/track_keys.h (review PB-15, user 2026-12-19): targets follow their track by name and session id.
#include "../track_keys.h"

#include <cstdio>
#include <string>
#include <vector>

static int fails = 0, checks = 0;
#define CHECK(c, ...) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// a fake project: track i+1 = g_tr[i] (name, session id)
struct Tr { std::string name; uint64_t uid; };
static std::vector<Tr> g_tr;
static int fCount() { return (int)g_tr.size(); }
static int fName(int t, char* out, int n, uint64_t* uid)
{
    if (t < 1 || t > (int)g_tr.size()) return -1;
    std::snprintf(out, (size_t)n, "%s", g_tr[(size_t)t - 1].name.c_str());
    if (uid) *uid = g_tr[(size_t)t - 1].uid;
    return 0;
}
static PbApi api8() { PbApi a{}; a.version = 8; a.track_count = fCount; a.track_name = fName; return a; }

int main()
{
    const PbApi a = api8();
    double now = 0;
    auto tick = [&](tkey::Table& t) { now += 1.0; t.refresh(&a, now); };

    // assign: a key per track; the first key of a track is its number when free
    g_tr = {{"Drum 001", 11}, {"MIDI 001", 12}, {"CV 001", 13}};
    tkey::Table t;
    const int kCv = t.keyOf(&a, 3), kDrum = t.keyOf(&a, 1);
    CHECK(kCv == 3 && kDrum == 1 && t.keyOf(&a, 3) == 3, "keys %d %d", kCv, kDrum);
    CHECK(t.trackOf(kCv) == 3 && t.nameOf(kCv) == "CV 001", "CV 001 on 3");

    // delete track 2: CV 001 is now track 2, by its session id
    g_tr.erase(g_tr.begin() + 1);
    tick(t);
    CHECK(t.trackOf(kCv) == 2 && t.trackOf(kDrum) == 1, "after the delete: CV 001 on %d", t.trackOf(kCv));
    // a new assignment to today's track 2 is the same key
    CHECK(t.keyOf(&a, 2) == kCv, "today's track 2 has the CV key");

    // rename (same session id): the key follows and takes the new name
    g_tr[1].name = "Mod CV";
    tick(t);
    CHECK(t.trackOf(kCv) == 2 && t.nameOf(kCv) == "Mod CV", "renamed: %s", t.nameOf(kCv).c_str());

    // deleted: gone, the name stays; a track with that name comes back (new id): works again
    g_tr.erase(g_tr.begin() + 1);
    tick(t);
    CHECK(t.gone(kCv) && t.trackOf(kCv) == 0 && t.nameOf(kCv) == "Mod CV", "gone");
    g_tr.push_back({"Mod CV", 99});
    tick(t);
    CHECK(t.trackOf(kCv) == 2 && !t.gone(kCv), "back on %d", t.trackOf(kCv));

    // no track list for a moment (count 0): the last map stays
    std::vector<Tr> keep = g_tr;
    g_tr.clear();
    tick(t);
    CHECK(t.trackOf(kCv) == 2 && t.trackOf(kDrum) == 1, "no list: the map stays");
    g_tr = keep;

    // state round trip into a new project load (new session ids, other order): found by name
    std::vector<uint8_t> st;
    t.save(st);
    tkey::Table u;
    size_t pos = 0;
    CHECK(u.load(st.data(), st.size(), pos) && pos == st.size(), "load");
    g_tr = {{"Mod CV", 501}, {"Drum 001", 502}};
    u.refresh(&a, 100.0);
    CHECK(u.trackOf(kCv) == 1 && u.trackOf(kDrum) == 2 && u.nameOf(kDrum) == "Drum 001", "loaded: %d %d", u.trackOf(kCv), u.trackOf(kDrum));

    // without API 8: a key is its own number (as before)
    PbApi old = a; old.version = 7;
    tkey::Table v;
    CHECK(v.keyOf(&old, 5) == 5 && v.trackOf(5) == 5, "no API 8: identity");
    // a free key that is not the track's number when that number's key is bound to another track
    g_tr = {{"A", 1}, {"B", 2}};
    tkey::Table w;
    const int kb = w.keyOf(&a, 2);
    g_tr = {{"B", 2}, {"C", 3}};
    w.refresh(&a, 200.0);
    const int kc = w.keyOf(&a, 2);   // today's track 2 is C; key 2 is bound to B (now track 1)
    CHECK(kb == 2 && w.trackOf(kb) == 1 && kc != kb && w.trackOf(kc) == 2 && w.nameOf(kc) == "C", "keys %d %d", kb, kc);
    // a damaged state is refused
    std::vector<uint8_t> bad = st;
    bad[2] = 9;
    size_t p2 = 0;
    CHECK(!w.load(bad.data(), bad.size(), p2) && p2 == 0, "damaged state refused");

    // keyFast (the audio thread, no paramBridge call): the key mapped to the track; a new track reserves a free key that
    // the next refresh binds to the track's name
    {
        g_tr = {{"Drum 001", 1}, {"MIDI 001", 2}, {"CV 001", 3}};
        tkey::Table f;
        const int kd = f.keyOf(&a, 1);
        CHECK(f.keyFast(1) == kd, "keyFast: the bound key of track 1");
        const int kc = f.keyFast(3);
        CHECK(kc == 3 && f.trackOf(kc) == 3 && f.nameOf(kc).empty(), "keyFast: a reserved key (%d), not bound yet", kc);
        CHECK(f.keyFast(3) == kc, "keyFast: the same key again before the refresh");
        f.refresh(&a, 1.0);
        CHECK(f.nameOf(kc) == "CV 001", "keyFast: bound by the refresh ('%s')", f.nameOf(kc).c_str());
        g_tr.erase(g_tr.begin() + 1);   // CV 001 is now track 2
        f.refresh(&a, 2.0);
        CHECK(f.trackOf(kc) == 2 && f.keyFast(2) == kc, "keyFast: follows the delete");
        // a key reserved for today's track 3 when key 3 is bound to CV 001 (now track 2): another free key
        g_tr.push_back({"New 1", 9});
        const int kn = f.keyFast(3);
        f.refresh(&a, 3.0);
        CHECK(kn != kc && kn != kd && f.trackOf(kn) == 3 && f.nameOf(kn) == "New 1", "keyFast: a free key %d for the new track 3", kn);
    }

    // listGen: bumped when the track list changes, also for tracks without keys; not by a new assignment
    {
        g_tr = {{"A", 1}, {"B", 2}, {"C", 3}};
        tkey::Table g;
        g.refresh(&a, 1.0);
        const uint32_t l0 = g.listGen();
        g.keyOf(&a, 2);
        g.refresh(&a, 2.0);
        CHECK(g.listGen() == l0, "listGen: an assignment is not a list change");
        g_tr.erase(g_tr.begin());   // A (no key) deleted
        g.refresh(&a, 3.0);
        CHECK(g.listGen() == l0 + 1, "listGen: a delete of a track without keys is a list change");
        g_tr[0].name = "B2";
        g.refresh(&a, 4.0);
        CHECK(g.listGen() == l0 + 2, "listGen: a rename is a list change");
    }

    std::printf("track_keys: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
