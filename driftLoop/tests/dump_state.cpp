// Writes the parameter values and display texts of a sample state (for tools/preview.py).
#define private public
#include "../src/DriftLoop.cpp"
#undef private
#include <cstdio>
int main(int argc, char** argv)
{
    DriftLoop p;
    p.prepare(44100, 512);
    p.reset();
    float l[128], r[128]; float* o[2] = {l, r};
    auto blk = [&](std::vector<mpc::MidiEvent> ev) { mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.midi = ev.data(); c.numMidiEvents = (int)ev.size(); p.process(c); };
    p.set(vp(0, fPan), -55); p.set(vp(0, fLevel), 0.89f);
    p.set(vp(1, fPan), 20); p.set(vp(1, fLevel), 0.67f); p.set(vp(1, fStart), 0.22f); p.set(vp(1, fLen), 0.35f); p.set(vp(1, fSpeed), 386.3f);
    p.set(vp(2, fPan), 70); p.set(vp(2, fLevel), 0.42f);
    p.set(vp(3, fPan), -10); p.set(vp(3, fLevel), 0.18f);
    blk({mpc::MidiEvent::noteOn(0, 72, 100)}); blk({mpc::MidiEvent::noteOn(0, 74, 100)});
    p.set(eCount(0), 4);
    const float xs[4] = {0, 0.15f, 0.5f, 1}, ys[4] = {0.2f, 1, 0.6f, 0};
    for (int k = 0; k < 4; ++k) { p.set(eX(0, k), xs[k]); p.set(eY(0, k), ys[k]); }
    p.set(gCount(1, 0), 4);
    const float px[4] = {0, 0.3f, 0.7f, 1}, py[4] = {0.5f, 0.9f, 0.15f, 0.5f};
    for (int k = 0; k < 4; ++k) { p.set(gX(1, 0, k), px[k]); p.set(gY(1, 0, k), py[k]); }
    for (int i = 0; i < 300; ++i) blk({});
    p.gest_[1].state = 2; p.gest_[1].x = {0.6f, 0.6f}; p.gest_[1].y = {0.67f, 0.67f}; p.gest_[3].state = 1;
    if (argc > 2) p.set(kListOpen, 1);
    if (argc > 3) { p.set(kEnvSync0, 1); p.set(kEnvTime0, 4.5f); }
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    FILE* f = std::fopen(argv[1], "w");
    for (int i = 0; i < p.numParams(); ++i)
    {
        std::string t;
        if (!p.formatValue(i, p.get(i), t)) t = p.param(i).display(p.get(i));
        std::fprintf(f, "%d\t%.6f\t%s\t%s\n", i, p.getNormalised(i), p.param(i).name.c_str(), t.c_str());
    }
    std::fclose(f);
}
