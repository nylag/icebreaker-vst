#include "modseq_core.h"
#include "modseq_engine.h"
#include "parameters.h"
#include "host_state.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace modseq;

namespace {

int gFailures = 0;

void check(bool ok, const std::string& label) {
    std::printf("  %s: %s\n", ok ? "ok" : "FAIL", label.c_str());
    if (!ok) ++gFailures;
    std::fflush(stdout);
}

void checkNear(double value, double expected, double tol, const std::string& label) {
    const bool ok = std::fabs(value - expected) <= tol;
    std::printf("  %s: %s (got %.6f, expected %.6f +/- %.6f)\n",
                ok ? "ok" : "FAIL", label.c_str(), value, expected, tol);
    if (!ok) ++gFailures;
    std::fflush(stdout);
}

float peak(const std::vector<float>& v) {
    float p = 0.f;
    for (float x : v) p = std::max(p, std::fabs(x));
    return p;
}

double rms(const std::vector<float>& v, size_t from = 0, size_t to = 0) {
    if (to == 0 || to > v.size()) to = v.size();
    double sum = 0.0;
    for (size_t i = from; i < to; ++i) sum += static_cast<double>(v[i]) * v[i];
    return std::sqrt(sum / std::max<size_t>(1, to - from));
}

// Minimal in-memory IBStream used to exercise host-state (de)serialization.
class MemStream : public Steinberg::IBStream {
public:
    std::vector<uint8_t> data;
    size_t pos = 0;

    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID, void** obj) override {
        if (obj) *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }

    Steinberg::tresult PLUGIN_API read(void* buffer, Steinberg::int32 numBytes, Steinberg::int32* numBytesRead) override {
        const size_t n = (numBytes > 0 && pos < data.size())
            ? std::min(static_cast<size_t>(numBytes), data.size() - pos) : 0;
        if (n > 0) std::memcpy(buffer, data.data() + pos, n);
        pos += n;
        if (numBytesRead) *numBytesRead = static_cast<Steinberg::int32>(n);
        return n == static_cast<size_t>(std::max(0, numBytes)) ? Steinberg::kResultTrue : Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API write(void* buffer, Steinberg::int32 numBytes, Steinberg::int32* numBytesWritten) override {
        if (numBytes < 0) return Steinberg::kResultFalse;
        if (pos + static_cast<size_t>(numBytes) > data.size()) data.resize(pos + static_cast<size_t>(numBytes));
        if (numBytes > 0) std::memcpy(data.data() + pos, buffer, static_cast<size_t>(numBytes));
        pos += static_cast<size_t>(numBytes);
        if (numBytesWritten) *numBytesWritten = numBytes;
        return Steinberg::kResultTrue;
    }
    Steinberg::tresult PLUGIN_API seek(Steinberg::int64 p, Steinberg::int32 mode, Steinberg::int64* result) override {
        Steinberg::int64 np = p;
        if (mode == kIBSeekCur) np = static_cast<Steinberg::int64>(pos) + p;
        else if (mode == kIBSeekEnd) np = static_cast<Steinberg::int64>(data.size()) + p;
        if (np < 0) return Steinberg::kResultFalse;
        pos = static_cast<size_t>(np);
        if (result) *result = np;
        return Steinberg::kResultTrue;
    }
    Steinberg::tresult PLUGIN_API tell(Steinberg::int64* p) override {
        if (p) *p = static_cast<Steinberg::int64>(pos);
        return Steinberg::kResultTrue;
    }
};

// Serialize a session using the legacy v1 layout (no palette cycles field).
std::vector<uint8_t> serializeSessionV1(const SessionState& session) {
    std::vector<uint8_t> out;
    auto pod = [&out](const auto& v) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
        out.insert(out.end(), p, p + sizeof(v));
    };
    pod(int32_t{0x4D534553});
    pod(int32_t{1});
    pod(int32_t{session.totalTicks});
    for (int i = 0; i < kNumPalette; ++i) {
        const PaletteDef& d = session.palette[static_cast<size_t>(i)];
        pod(int32_t{d.startShape});
        pod(int32_t{d.endShape});
        pod(float{d.morphCenter});
        const uint8_t flags = (d.reversed ? 1u : 0u) | (d.custom ? 2u : 0u);
        pod(flags);
        pod(uint8_t{0});
        pod(uint8_t{0});
        if (d.custom) {
            const uint8_t* p = reinterpret_cast<const uint8_t*>(d.customTable.data());
            out.insert(out.end(), p, p + sizeof(float) * kTableSize);
        }
    }
    for (int l = 0; l < kNumLanes; ++l) {
        const LaneDef& lane = session.lanes[static_cast<size_t>(l)];
        const int32_t n = lane.numSlices();
        pod(n);
        for (int i = 0; i <= n; ++i) pod(int32_t{lane.bounds[static_cast<size_t>(i)]});
        for (int i = 0; i < n; ++i) pod(uint8_t{lane.palette[static_cast<size_t>(i)]});
    }
    return out;
}

int risingZeroCrossings(const std::vector<float>& v, size_t from, size_t to) {
    int count = 0;
    for (size_t i = from + 1; i < to; ++i) {
        if (v[i - 1] <= 0.f && v[i] > 0.f) ++count;
    }
    return count;
}

EngineParams bypassAll() {
    EngineParams p;
    p.wet[0] = p.wet[1] = p.wet[2] = 0.f;
    p.pitchWeight = 0.f;
    p.loopMeasures = 1;
    p.followHost = true;
    return p;
}

PaletteDef constantPalette(float v) {
    PaletteDef d;
    d.custom = true;
    d.reversed = false;
    d.customTable.fill(v);
    return d;
}

void setSingleSlice(LaneDef& lane, uint8_t palette, int total) {
    lane.bounds = {0, total};
    lane.palette = {palette};
}

struct EngineRun {
    std::vector<float> l, r;
    EngineShared shared;
};

void renderConstant(EngineRun& run, Engine& eng, const Snapshot& snap, const EngineParams& p,
                    const TransportInfo& tr, double seconds, float inputL, float inputR, double sr = 48000.0) {
    const int block = 256;
    const int total = static_cast<int>(seconds * sr);
    run.l.assign(static_cast<size_t>(total), 0.f);
    run.r.assign(static_cast<size_t>(total), 0.f);
    std::vector<float> bl(block), br(block);
    int done = 0;
    while (done < total) {
        const int n = std::min(block, total - done);
        std::fill(bl.begin(), bl.begin() + n, inputL);
        std::fill(br.begin(), br.begin() + n, inputR);
        TransportInfo t = tr;
        t.timeQuarters = tr.timeQuarters + (tr.playing ? done / sr * (tr.tempo / 60.0) : 0.0);
        eng.render(bl.data(), br.data(), n, t, p, snap, &run.shared);
        for (int i = 0; i < n; ++i) {
            run.l[static_cast<size_t>(done + i)] = bl[static_cast<size_t>(i)];
            run.r[static_cast<size_t>(done + i)] = br[static_cast<size_t>(i)];
        }
        done += n;
    }
}

void renderSignal(EngineRun& run, Engine& eng, const Snapshot& snap, const EngineParams& p,
                  const TransportInfo& tr, double seconds, float freq, float amp, double sr = 48000.0) {
    const int block = 256;
    const int total = static_cast<int>(seconds * sr);
    run.l.assign(static_cast<size_t>(total), 0.f);
    run.r.assign(static_cast<size_t>(total), 0.f);
    std::vector<float> bl(block), br(block);
    int done = 0;
    while (done < total) {
        const int n = std::min(block, total - done);
        for (int i = 0; i < n; ++i) {
            const double t = static_cast<double>(done + i) / sr;
            bl[static_cast<size_t>(i)] = br[static_cast<size_t>(i)] = amp * static_cast<float>(std::sin(2.0 * M_PI * freq * t));
        }
        TransportInfo t = tr;
        t.timeQuarters = tr.timeQuarters + (tr.playing ? done / sr * (tr.tempo / 60.0) : 0.0);
        eng.render(bl.data(), br.data(), n, t, p, snap, &run.shared);
        for (int i = 0; i < n; ++i) {
            run.l[static_cast<size_t>(done + i)] = bl[static_cast<size_t>(i)];
            run.r[static_cast<size_t>(done + i)] = br[static_cast<size_t>(i)];
        }
        done += n;
    }
}

void writeWav(const std::string& path, int sampleRate, int channels, int bits, bool isFloat,
              const std::vector<float>& samples) {
    const int bytesPerSample = bits / 8;
    const uint32_t dataBytes = static_cast<uint32_t>(samples.size() * bytesPerSample);
    std::ofstream f(path, std::ios::binary);
    auto w32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto w16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    f.write("RIFF", 4);
    w32(36 + dataBytes);
    f.write("WAVE", 4);
    f.write("fmt ", 4);
    w32(16);
    w16(isFloat ? 3 : 1);
    w16(static_cast<uint16_t>(channels));
    w32(static_cast<uint32_t>(sampleRate));
    w32(static_cast<uint32_t>(sampleRate * channels * bytesPerSample));
    w16(static_cast<uint16_t>(channels * bytesPerSample));
    w16(static_cast<uint16_t>(bits));
    f.write("data", 4);
    w32(dataBytes);
    for (float s : samples) {
        if (isFloat) {
            f.write(reinterpret_cast<const char*>(&s), 4);
        } else if (bits == 16) {
            const int16_t v = static_cast<int16_t>(std::lround(std::clamp(s, -1.f, 1.f) * 32767.f));
            f.write(reinterpret_cast<const char*>(&v), 2);
        } else if (bits == 8) {
            const uint8_t v = static_cast<uint8_t>(std::lround(std::clamp(s, -1.f, 1.f) * 127.f + 128.f));
            f.write(reinterpret_cast<const char*>(&v), 1);
        }
    }
}

void testPaletteSpeed() {
    std::printf("[palette speed]\n");
    PaletteDef sine;
    sine.startShape = kSine;
    sine.endShape = kSine;
    sine.cycles = 2.0f;
    auto t2 = effectivePaletteTable(sine);
    float maxErr2 = 0.f;
    for (int i = 0; i < kTableSize; ++i) {
        const float expected = static_cast<float>(std::sin(2.0 * M_PI * 2.0 * i / kTableSize));
        maxErr2 = std::max(maxErr2, std::fabs(t2[static_cast<size_t>(i)] - expected));
    }
    check(maxErr2 < 1e-4f, "2x cycles doubles the waveform frequency");
    checkNear(sampleTable(t2.data(), 0.125f), 1.0, 1e-4, "2x sine peaks at 12.5% slice phase");
    checkNear(sampleTable(t2.data(), 0.25f), 0.0, 1e-4, "2x sine crosses zero at 25% slice phase");

    sine.cycles = 0.25f;
    auto tq = effectivePaletteTable(sine);
    checkNear(sampleTable(tq.data(), 0.5f), std::sin(2.0 * M_PI * 0.25 * 0.5), 1e-4, "0.25x plays a quarter cycle per slice");
    sine.cycles = 3.5f;
    auto tf = effectivePaletteTable(sine);
    checkNear(sampleTable(tf.data(), 0.125f), std::sin(2.0 * M_PI * 3.5 * 0.125), 2e-3, "fractional 3.5x cycles interpolate correctly");

    sine.cycles = 1.0f;
    auto t1 = effectivePaletteTable(sine);
    checkNear(sampleTable(t1.data(), 0.25f), 1.0, 1e-5, "1x is the native single-cycle waveform");
    sine.reversed = true;
    sine.cycles = 2.0f;
    auto tr = effectivePaletteTable(sine);
    checkNear(sampleTable(tr.data(), 0.125f), -1.0, 1e-4, "reverse still applies at non-1x speed");
}

void testMasterLimiterAndMeter() {
    std::printf("[master mix, limiter, meter]\n");
    SessionState s;
    makeDefaultSession(s, 32, 8);
    s.palette[0] = constantPalette(0.f); // amp gain = 0.5
    auto snap = buildSnapshot(s);
    TransportInfo tr;
    tr.tempo = 120.0;

    auto renderMaster = [&](float masterWet) {
        EngineParams p = bypassAll();
        p.wet[0] = 1.f;
        p.masterWet = masterWet;
        Engine eng;
        eng.prepare(48000.0);
        EngineRun run;
        renderConstant(run, eng, *snap, p, tr, 0.4, 1.0f, 1.0f);
        return run.l.back();
    };
    checkNear(renderMaster(1.0f), 0.5, 0.01, "master 100% = fully processed (0.5x)");
    checkNear(renderMaster(0.5f), 0.75, 0.01, "master 50% = equal dry/wet blend (0.75x)");
    checkNear(renderMaster(0.0f), 1.0, 0.01, "master 0% = fully dry");

    auto renderLimit = [&](float limiter, float input) {
        EngineParams p = bypassAll();
        p.limiter = limiter;
        Engine eng;
        eng.prepare(48000.0);
        EngineRun run;
        renderConstant(run, eng, *snap, p, tr, 0.1, input, input);
        return run.l.back();
    };
    checkNear(renderLimit(1.0f, 2.0f), 2.0, 1e-5, "limiter top (open) leaves signal untouched");
    checkNear(renderLimit(0.0f, 2.0f), 1.0, 1e-6, "limiter bottom hard-limits at 0 dBFS");
    checkNear(renderLimit(0.0f, -3.0f), -1.0, 1e-6, "limiter bottom hard-limits negative peaks at -0 dBFS");
    checkNear(renderLimit(0.5f, 2.0f), 1.425, 1e-4, "limiter middle gently compresses (thr 0.85, ratio 2)");
    const float nearOpen = renderLimit(0.95f, 2.0f);
    checkNear(nearOpen, 0.985 + (2.0 - 0.985) / (1.0 / 0.95), 1e-4, "limiter just below top = tiny reduction");
    check(nearOpen > renderLimit(0.5f, 2.0f) && renderLimit(0.5f, 2.0f) > renderLimit(0.0f, 2.0f),
          "limiter reduction increases as slider moves down");

    {
        EngineParams p = bypassAll();
        p.limiter = 1.0f;
        Engine eng;
        eng.prepare(48000.0);
        EngineRun run;
        renderConstant(run, eng, *snap, p, tr, 0.1, 0.5f, 0.5f);
        checkNear(run.shared.meterL.load(), 0.5, 0.01, "output meter tracks post-limiter peak");
        check(run.shared.clipL.load() == 0, "no clip count below full scale");
    }
    {
        EngineParams p = bypassAll();
        p.limiter = 0.0f;
        Engine eng;
        eng.prepare(48000.0);
        EngineRun run;
        renderConstant(run, eng, *snap, p, tr, 0.1, 2.0f, 2.0f);
        checkNear(run.shared.meterL.load(), 1.0, 0.01, "meter reads limited output level");
        check(run.shared.clipL.load() > 0 && run.shared.clipR.load() > 0, "clip counters increment at 0 dBFS / limiting");
    }
}

void testPaletteTables() {
    std::printf("[palette tables]\n");
    checkNear(shapeValue(kSquare, 0.25f), 1.0, 1e-6, "square high before half");
    checkNear(shapeValue(kSquare, 0.75f), -1.0, 1e-6, "square low after half");
    checkNear(shapeValue(kSine, 0.25f), 1.0, 1e-5, "sine peak at quarter");
    checkNear(shapeValue(kSaw, 0.0f), -1.0, 1e-6, "saw starts at -1");
    checkNear(shapeValue(kRevSaw, 0.0f), 1.0, 1e-6, "reverse saw starts at +1");

    PaletteDef same;
    same.startShape = kTriangle;
    same.endShape = kTriangle;
    same.morphCenter = 0.9f;
    std::array<float, kTableSize> a{};
    buildPaletteTable(same, a.data());
    PaletteDef triOnly;
    triOnly.startShape = triOnly.endShape = kTriangle;
    triOnly.morphCenter = 0.1f;
    std::array<float, kTableSize> b{};
    buildPaletteTable(triOnly, b.data());
    double maxDiff = 0.0;
    for (int i = 0; i < kTableSize; ++i) maxDiff = std::max(maxDiff, std::fabs(static_cast<double>(a[i] - b[i])));
    checkNear(maxDiff, 0.0, 1e-7, "start==end ignores morph centre");

    PaletteDef saw;
    saw.startShape = saw.endShape = kSaw;
    saw.reversed = true;
    std::array<float, kTableSize> rev{};
    buildPaletteTable(saw, rev.data());
    PaletteDef rsaw;
    rsaw.startShape = rsaw.endShape = kRevSaw;
    std::array<float, kTableSize> rs{};
    buildPaletteTable(rsaw, rs.data());
    // sample-centred comparison (the reversed table indexes (N-i)%N)
    double diff = 0.0;
    for (int i = 1; i < kTableSize; ++i) diff = std::max(diff, std::fabs(static_cast<double>(rev[i] - rs[i])));
    check(diff < 0.01, "reversed saw matches reverse-saw shape");

    PaletteDef morph;
    morph.startShape = kSquare;
    morph.endShape = kSaw;
    morph.morphCenter = 0.25f;
    std::array<float, kTableSize> m1{}, m2{};
    buildPaletteTable(morph, m1.data());
    morph.morphCenter = 0.75f;
    buildPaletteTable(morph, m2.data());
    double md = 0.0;
    for (int i = 0; i < kTableSize; ++i) md = std::max(md, std::fabs(static_cast<double>(m1[i] - m2[i])));
    check(md > 0.2, "morph centre changes the blended shape");
    // near the start the first shape dominates, near the end the last one
    morph.morphCenter = 0.5f;
    std::array<float, kTableSize> mm{};
    buildPaletteTable(morph, mm.data());
    checkNear(mm[4], shapeValue(kSquare, 4.f / kTableSize), 0.05, "morph starts as start shape");
    checkNear(mm[kTableSize - 5], shapeValue(kSaw, (kTableSize - 5.f) / kTableSize), 0.05, "morph ends as end shape");

    PaletteDef c = constantPalette(0.25f);
    std::array<float, kTableSize> ct{};
    buildPaletteTable(c, ct.data());
    checkNear(ct[123], 0.25, 1e-7, "custom table used verbatim");
}

void testSessionEditing() {
    std::printf("[session editing]\n");
    SessionState s;
    makeDefaultSession(s, 32, 8);
    check(s.totalTicks == 32, "default total ticks 32");
    check(s.lanes[kLaneAmp].numSlices() == 4, "default amp lane has 4 slices");
    check(s.lanes[kLaneAmp].palette[0] == 0, "amp defaults to palette 0");
    check(s.lanes[kLaneFilter].palette[0] == kNullPalette, "other lanes default to null");
    check(s.lanes[kLaneAmp].bounds[0] == 0 && s.lanes[kLaneAmp].bounds[4] == 32, "lane bounds span loop");

    LaneDef lane = s.lanes[kLaneAmp];
    check(!splitLane(lane, 0) && !splitLane(lane, 8) && !splitLane(lane, 32), "split on existing boundary rejected");
    check(splitLane(lane, 3), "split at tick 3");
    check(lane.numSlices() == 5 && lane.bounds[1] == 3, "split inserted boundary");
    check(lane.palette[0] == 0 && lane.palette[1] == 0, "split copies palette");
    check(lane.bounds[2] == 8, "left slice shortened to 3 ticks");
    lane.palette[0] = 5;
    lane.palette[1] = 7;
    check(glueLane(lane, 0), "glue slice 0 with next");
    check(lane.numSlices() == 4 && lane.bounds[1] == 8, "glue removed boundary");
    check(lane.palette[0] == 5, "glue keeps left palette");
    check(!glueLane(lane, lane.numSlices() - 1), "glue on last slice rejected");
    check(!glueLane(lane, -1), "glue negative rejected");

    // remap 32 -> 20 ticks (5/8, one bar): 4x8-tick slices -> 4x5-tick slices
    SessionState r;
    makeDefaultSession(r, 32, 8);
    remapSession(r, 20);
    check(r.totalTicks == 20, "remap total ticks");
    check(r.lanes[0].numSlices() == 4, "remap keeps slice count when divisible");
    check(r.lanes[0].bounds[1] == 5 && r.lanes[0].bounds[4] == 20, "remap scales boundaries");

    SessionState r2;
    makeDefaultSession(r2, 32, 8);
    r2.lanes[0].bounds = {0, 3, 17, 32};
    r2.lanes[0].palette = {1, 2, 3};
    remapSession(r2, 20);
    check(r2.lanes[0].numSlices() == 3, "remap odd ratio preserves valid slices");
    bool monotonic = true;
    for (int i = 1; i <= r2.lanes[0].numSlices(); ++i) {
        if (r2.lanes[0].bounds[static_cast<size_t>(i)] <= r2.lanes[0].bounds[static_cast<size_t>(i) - 1]) monotonic = false;
    }
    check(monotonic && r2.lanes[0].bounds.back() == 20 && r2.lanes[0].bounds.front() == 0, "remapped lane is valid");

    // collapsing to very few ticks still leaves a valid lane
    SessionState r3;
    makeDefaultSession(r3, 128, 8);
    remapSession(r3, 2);
    check(r3.lanes[0].numSlices() >= 1 && r3.lanes[0].bounds.back() == 2, "remap to tiny length valid");

    check(sliceAtTick(s.lanes[kLaneAmp], 0.0) == 0, "sliceAtTick start");
    check(sliceAtTick(s.lanes[kLaneAmp], 7.99) == 0, "sliceAtTick within first");
    check(sliceAtTick(s.lanes[kLaneAmp], 8.0) == 1, "sliceAtTick boundary selects next");
    check(sliceAtTick(s.lanes[kLaneAmp], 32.0) == -1, "sliceAtTick past end");
}

void testSerialization() {
    std::printf("[serialization]\n");
    SessionState s;
    makeDefaultSession(s, 32, 8);
    s.lanes[1].bounds = {0, 5, 32};
    s.lanes[1].palette = {3, 4};
    s.palette[3].startShape = kSquare;
    s.palette[3].endShape = kSaw;
    s.palette[3].morphCenter = 0.3f;
    s.palette[3].reversed = true;
    s.palette[3].cycles = 2.5f;
    s.palette[9] = constantPalette(-0.75f);
    s.palette[9].customTable[500] = 0.5f;
    auto bytes = serializeSession(s);
    SessionState out;
    check(deserializeSession(bytes, out), "round-trip deserialize");
    check(out.totalTicks == 32, "total ticks preserved");
    check(out.lanes[1].numSlices() == 2 && out.lanes[1].bounds[1] == 5 && out.lanes[1].palette[1] == 4, "lane preserved");
    check(out.palette[3].startShape == kSquare && out.palette[3].endShape == kSaw &&
          std::fabs(out.palette[3].morphCenter - 0.3f) < 1e-6f && out.palette[3].reversed, "palette morph fields preserved");
    check(std::fabs(out.palette[3].cycles - 2.5f) < 1e-6f, "palette cycles preserved");
    check(out.palette[9].custom && std::fabs(out.palette[9].customTable[500] - 0.5f) < 1e-6f, "custom table preserved");
    auto again = serializeSession(out);
    check(again == bytes, "re-serialization identical");

    // Legacy v1 blob (no cycles field): loads with cycles defaulted to 1.
    SessionState v1src;
    makeDefaultSession(v1src, 32, 8);
    v1src.lanes[1].bounds = {0, 5, 32};
    v1src.lanes[1].palette = {3, 4};
    v1src.palette[3].startShape = kSquare;
    v1src.palette[3].cycles = 1.0f;
    const auto v1bytes = serializeSessionV1(v1src);
    SessionState v1out;
    check(deserializeSession(v1bytes, v1out), "v1 session blob still loads");
    check(v1out.lanes[1].numSlices() == 2 && v1out.lanes[1].bounds[1] == 5 &&
          v1out.palette[3].startShape == kSquare, "v1 session lane/palette preserved");
    bool allOnes = true;
    for (int p = 0; p < kNumPalette; ++p) {
        if (std::fabs(v1out.palette[static_cast<size_t>(p)].cycles - 1.f) > 1e-6f) allOnes = false;
    }
    check(allOnes, "v1 session defaults all palette cycles to 1x");

    std::vector<uint8_t> bad = bytes;
    bad.resize(bad.size() / 2);
    SessionState tmp;
    check(!deserializeSession(bad, tmp), "truncated blob rejected");
    bad = bytes;
    bad[0] = 0;
    check(!deserializeSession(bad, tmp), "bad magic rejected");
    // invalid boundary (duplicate) must fail
    SessionState invalid = s;
    invalid.lanes[0].bounds = {0, 4, 4, 32};
    invalid.lanes[0].palette = {0, 0, 0};
    check(!deserializeSession(serializeSession(invalid), tmp), "non-increasing boundaries rejected");
}

void testWavLoading() {
    std::printf("[wav loading]\n");
    const char* tmp = std::getenv("TEMP");
    const std::string path = std::string(tmp ? tmp : ".") + "/modseq_test_tone.wav";

    // 3 seconds mono 16-bit at 1 kHz: the first 2 s have small amplitude, the last second is full scale.
    const int sr = 1000;
    const int frames = 3000;
    std::vector<float> samples(static_cast<size_t>(frames));
    for (int i = 0; i < frames; ++i) {
        const float amp = (i < 2000) ? 0.1f : 1.0f;
        samples[static_cast<size_t>(i)] = amp * static_cast<float>(std::sin(2.0 * M_PI * 20.0 * i / sr));
    }
    writeWav(path, sr, 1, 16, false, samples);

    PaletteDef def;
    def.startShape = kSquare;
    def.endShape = kSquare;
    check(loadPaletteFromWav(def, path), "16-bit wav loads");
    check(def.custom && !def.reversed, "wav sets custom mode");
    float p = 0.f;
    for (float v : def.customTable) p = std::max(p, std::fabs(v));
    checkNear(p, 1.0, 1e-3, "wav table is peak-normalised");
    // first 2 s contain 40 cycles of a 20 Hz sine; the last 1 s (which we clip away) would be louder.
    // Check the resampled table still looks like a 20 Hz sine over 2 s (40 cycles): count rising zero crossings.
    int zc = 0;
    for (int i = 1; i < kTableSize; ++i) {
        if (def.customTable[static_cast<size_t>(i - 1)] <= 0.f && def.customTable[static_cast<size_t>(i)] > 0.f) ++zc;
    }
    check(zc >= 38 && zc <= 42, "clip taken from start, capped at 2 s (40 cycles present)");

    // stereo 32-bit float, short file shorter than the cap
    const std::string path2 = std::string(tmp ? tmp : ".") + "/modseq_test_float.wav";
    std::vector<float> st;
    for (int i = 0; i < 200; ++i) {
        st.push_back(static_cast<float>(std::sin(2.0 * M_PI * 5.0 * i / 200.0)) * 0.5f);
        st.push_back(static_cast<float>(std::sin(2.0 * M_PI * 5.0 * i / 200.0)) * 0.25f);
    }
    writeWav(path2, 2000, 2, 32, true, st);
    PaletteDef def2;
    check(loadPaletteFromWav(def2, path2), "stereo float32 wav loads");
    check(def2.custom, "float wav sets custom mode");

    // 24-bit mono stem
    const std::string path3 = std::string(tmp ? tmp : ".") + "/modseq_test_24.wav";
    {
        std::vector<float> mono(400);
        for (int i = 0; i < 400; ++i) mono[static_cast<size_t>(i)] = static_cast<float>(std::sin(2.0 * M_PI * i / 400.0) * 0.8);
        std::ofstream f(path3, std::ios::binary);
        const uint32_t dataBytes = 400 * 3;
        auto w32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
        auto w16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
        f.write("RIFF", 4); w32(36 + dataBytes); f.write("WAVE", 4);
        f.write("fmt ", 4); w32(16); w16(1); w16(1); w32(2000); w32(6000); w16(3); w16(24);
        f.write("data", 4); w32(dataBytes);
        for (float s : mono) {
            const int32_t v = static_cast<int32_t>(std::lround(std::clamp(s, -1.f, 1.f) * 8388607.f));
            const uint8_t b[3] = {static_cast<uint8_t>(v & 0xFF), static_cast<uint8_t>((v >> 8) & 0xFF),
                                  static_cast<uint8_t>((v >> 16) & 0xFF)};
            f.write(reinterpret_cast<const char*>(b), 3);
        }
    }
    PaletteDef def24;
    check(loadPaletteFromWav(def24, path3), "24-bit wav loads");
    float p3 = 0.f;
    for (float v : def24.customTable) p3 = std::max(p3, std::fabs(v));
    checkNear(p3, 1.0, 1e-3, "24-bit wav normalised");
    std::remove(path3.c_str());

    PaletteDef def3;
    check(!loadPaletteFromWav(def3, std::string(tmp ? tmp : ".") + "/does_not_exist_modseq.wav"), "missing file fails");
    std::remove(path.c_str());
    std::remove(path2.c_str());
}

void testEngineAmpAndScope() {
    std::printf("[engine: amp + scope + transport]\n");
    Engine eng;
    eng.prepare(48000.0);
    EngineParams p = bypassAll();
    p.wet[0] = 1.f;
    TransportInfo tr;
    tr.playing = true;
    tr.hasTime = true;
    tr.timeQuarters = 0.0;
    tr.tempo = 120.0;
    tr.timeSigValid = true;
    tr.timeSigNum = 4;
    tr.timeSigDen = 4;

    SessionState s;
    makeDefaultSession(s, 32, 8); // 4 slices of 8 ticks (quarter notes), amp uses sine palette 0
    auto snap = buildSnapshot(s);
    EngineRun run;
    renderConstant(run, eng, *snap, p, tr, 1.9, 1.0f, 1.0f, 48000.0);

    auto at = [&](double t) { return run.l[static_cast<size_t>(std::lround(t * 48000.0))]; };
    // each quarter note (0.5 s at 120 bpm) plays one full sine cycle: gain = (sin+1)/2
    checkNear(at(0.125), 1.0, 0.02, "sine peak -> full gain at t=0.125s");
    checkNear(at(0.375), 0.0, 0.02, "sine trough -> zero gain at t=0.375s");
    checkNear(at(0.625), 1.0, 0.02, "second slice full gain at t=0.625s");
    checkNear(at(0.875), 0.0, 0.02, "second slice zero gain at t=0.875s");
    check(std::fabs(run.l[100] - run.r[100]) < 1e-6f, "stereo channels processed identically");
    check(peak(run.l) <= 1.001f, "no gain above unity");
    check(run.l[run.l.size() - 1] < 0.5f, "output returns low near loop end (slice 4 trough at t=1.875..2.0)");

    // Live scope: at 0.125s the bucket at phase 0.0625 should hold gain ~1; progress moves forward.
    const int idx = static_cast<int>(0.125 / 2.0 * EngineShared::kScopeSize);
    const float sc = run.shared.scope[static_cast<size_t>(idx)].load();
    checkNear(sc, 1.0, 0.05, "scope stores amp gain at loop position");
    const int troughIdx = static_cast<int>(0.375 / 2.0 * EngineShared::kScopeSize);
    const float scT = run.shared.scope[static_cast<size_t>(troughIdx)].load();
    checkNear(scT, 0.0, 0.05, "scope stores trough gain");
    const uint32_t serialBeforeWrap = run.shared.loopSerial.load();
    check(serialBeforeWrap >= 1, "scope reset published when playback started");
    check(run.shared.progress.load() > 0.9f, "scope progress near loop end at 1.9 s");
    // Continue into the next loop: after 0.25 s more the loop has wrapped and the scope restarted.
    EngineRun runWrap;
    TransportInfo trWrap = tr;
    trWrap.timeQuarters = 1.9 * (tr.tempo / 60.0);
    renderConstant(runWrap, eng, *snap, p, trWrap, 0.25, 1.0f, 1.0f, 48000.0);
    check(runWrap.shared.loopSerial.load() > serialBeforeWrap, "loop wrap (host time passes 1 bar) resets scope serial");
    check(runWrap.shared.progress.load() < 0.1f, "scope progress restarted after loop wrap");

    // Wet/dry at 0 is bit-transparent.
    EngineParams dry = bypassAll();
    Engine eng2;
    eng2.prepare(48000.0);
    EngineRun run2;
    renderConstant(run2, eng2, *snap, dry, tr, 0.5, 0.37f, -0.21f, 48000.0);
    float maxErr = 0.f;
    for (size_t i = 0; i < run2.l.size(); ++i) {
        maxErr = std::max(maxErr, std::fabs(run2.l[i] - 0.37f));
        maxErr = std::max(maxErr, std::fabs(run2.r[i] + 0.21f));
    }
    checkNear(maxErr, 0.0, 1e-6, "all wet 0 and pitch weight 0 -> bit transparent");

    // Null palette on amp lane -> unity gain even with wet = 1
    SessionState s2 = s;
    s2.lanes[kLaneAmp].palette.assign(4, static_cast<uint8_t>(kNullPalette));
    auto snap2 = buildSnapshot(s2);
    Engine eng3;
    eng3.prepare(48000.0);
    EngineRun run3;
    renderConstant(run3, eng3, *snap2, p, tr, 0.5, 0.5f, 0.5f, 48000.0);
    checkNear(run3.l.back(), 0.5, 1e-5, "null palette is lane bypass");

    // Free-run when stopped still advances the loop (no host playhead).
    TransportInfo stopped;
    stopped.playing = false;
    stopped.tempo = 120.0;
    Engine eng4;
    eng4.prepare(48000.0);
    EngineRun run4;
    renderConstant(run4, eng4, *snap, p, stopped, 2.1, 1.0f, 1.0f, 48000.0);
    check(run4.shared.loopSerial.load() >= 1, "free-run wraps loop without transport");
}

void testEngineMeterAndTiming() {
    std::printf("[engine: meter / timing]\n");
    EngineParams p = bypassAll();
    TransportInfo tr;
    tr.timeSigValid = true;
    tr.timeSigNum = 5;
    tr.timeSigDen = 8;
    int num = 0, den = 0;
    effectiveMeter(p, tr, num, den);
    check(num == 5 && den == 8, "follow host picks up 5/8");
    check(ticksPerBar(5, 8) == 20, "5/8 bar = 20 thirty-second ticks");
    check(ticksPerBeat(8) == 4, "eighth-note beat = 4 ticks");
    p.followHost = false;
    p.meterNum = 7;
    p.meterDen = 8;
    effectiveMeter(p, tr, num, den);
    check(num == 7 && den == 8, "manual override ignores host meter");
    p.followHost = true;
    tr.timeSigValid = false;
    effectiveMeter(p, tr, num, den);
    check(num == 7 && den == 8, "invalid host meter falls back to manual");
    check(ticksPerBar(16, 2) == 256, "16/2 bar ticks");
    check(ticksPerBar(4, 4) == 32, "4/4 bar ticks");
}

void testEngineFilterFold() {
    std::printf("[engine: filter + wavefolder]\n");
    TransportInfo tr;
    tr.playing = true;
    tr.hasTime = true;
    tr.timeQuarters = 0.0;
    tr.tempo = 120.0;

    // --- Filter: constant cutoff 80 Hz (custom palette all -1) on a 1 kHz sine.
    {
        SessionState s;
        makeDefaultSession(s, 32, 8);
        setSingleSlice(s.lanes[kLaneAmp], kNullPalette, 32);
        setSingleSlice(s.lanes[kLaneFilter], 15, 32);
        s.palette[15] = constantPalette(-1.f);
        auto snap = buildSnapshot(s);
        EngineParams p = bypassAll();
        p.wet[1] = 1.f;
        Engine eng;
        eng.prepare(48000.0);
        EngineRun run;
        renderSignal(run, eng, *snap, p, tr, 1.0, 1000.0f, 0.5f, 48000.0);
        const double inRms = 0.5 / std::sqrt(2.0);
        const double outRms = rms(run.l, 24000, 48000);
        check(outRms < inRms * 0.08, "low-pass at 80 Hz strongly attenuates 1 kHz");

        // wet=0 -> transparent again
        p.wet[1] = 0.f;
        Engine eng2;
        eng2.prepare(48000.0);
        EngineRun run2;
        renderSignal(run2, eng2, *snap, p, tr, 0.5, 1000.0f, 0.5f, 48000.0);
        checkNear(rms(run2.l, 12000, 24000), inRms, 1e-4, "filter wet 0 is transparent");
    }

    // --- Wavefolder: constant full fold (palette all +1) on 0.5 amplitude sine.
    {
        SessionState s;
        makeDefaultSession(s, 32, 8);
        setSingleSlice(s.lanes[kLaneAmp], kNullPalette, 32);
        setSingleSlice(s.lanes[kLaneFilter], kNullPalette, 32);
        setSingleSlice(s.lanes[kLaneFold], 14, 32);
        s.palette[14] = constantPalette(1.f);
        auto snap = buildSnapshot(s);
        EngineParams p = bypassAll();
        p.wet[2] = 1.f;
        Engine eng;
        eng.prepare(48000.0);
        EngineRun run;
        renderSignal(run, eng, *snap, p, tr, 0.5, 100.0f, 0.5f, 48000.0);
        check(peak(run.l) > 0.95f && peak(run.l) <= 1.001f, "full fold reaches and respects +/-1");
        const double inRms = 0.5 / std::sqrt(2.0);
        const double outRms = rms(run.l, 12000, 24000);
        check(std::fabs(outRms - inRms) > 0.03, "full fold changes the signal level");
        check(std::fabs(run.l[12000 + 37] - 0.5f * std::sin(2.0 * 3.14159265358979 * 100.0 * (12000 + 37) / 48000.0)) > 0.1f,
              "folded sample differs from dry sine");

        // null palette bypasses the fold even with wet = 1
        SessionState s2 = s;
        s2.lanes[kLaneFold].palette[0] = kNullPalette;
        auto snap2 = buildSnapshot(s2);
        Engine eng2;
        eng2.prepare(48000.0);
        EngineRun run2;
        renderSignal(run2, eng2, *snap2, p, tr, 0.25, 100.0f, 0.5f, 48000.0);
        double err = 0.0;
        for (size_t i = 0; i < run2.l.size(); ++i) {
            const double dry = 0.5 * std::sin(2.0 * 3.14159265358979323846 * 100.0 * i / 48000.0);
            err = std::max(err, std::fabs(run2.l[i] - dry));
        }
        check(err < 1e-4, "fold null slice is bypass");
    }
}

void testEnginePitch() {
    std::printf("[engine: pitch]\n");
    TransportInfo tr;
    tr.playing = true;
    tr.hasTime = true;
    tr.timeQuarters = 0.0;
    tr.tempo = 120.0;

    SessionState s;
    makeDefaultSession(s, 32, 8);
    for (int l = 0; l < kNumLanes; ++l) setSingleSlice(s.lanes[l], kNullPalette, 32);
    setSingleSlice(s.lanes[kLanePitch], 13, 32);
    s.palette[13] = constantPalette(1.f); // +1 -> +12 semitones at weight 1
    auto snap = buildSnapshot(s);

    EngineParams p = bypassAll();
    p.pitchWeight = 1.f;
    Engine eng;
    eng.prepare(48000.0);
    EngineRun run;
    renderSignal(run, eng, *snap, p, tr, 1.5, 220.0f, 0.4f, 48000.0);
    // Skip the first 0.5 s (grain start / smoothing), measure the next 1 s.
    const int from = 24000, to = 72000;
    const int zc = risingZeroCrossings(run.l, static_cast<size_t>(from), static_cast<size_t>(to));
    const double freq = zc / ((to - from) / 48000.0);
    checkNear(freq, 440.0, 25.0, "pitch weight 1 with +1 wave shifts 220 Hz up one octave");
    check(rms(run.l, static_cast<size_t>(from), static_cast<size_t>(to)) > 0.15, "pitch stage still produces signal");

    // Weight 0 -> pitch stage bypassed.
    p.pitchWeight = 0.f;
    Engine eng2;
    eng2.prepare(48000.0);
    EngineRun run2;
    renderSignal(run2, eng2, *snap, p, tr, 0.3, 220.0f, 0.4f, 48000.0);
    double err = 0.0;
    for (size_t i = 0; i < run2.l.size(); ++i) {
        const double dry = 0.4 * std::sin(2.0 * 3.14159265358979323846 * 220.0 * i / 48000.0);
        err = std::max(err, std::fabs(run2.l[i] - dry));
    }
    check(err < 1e-4, "pitch weight 0 is transparent");

    // Null pitch slice with weight 1 -> bypass.
    SessionState s2 = s;
    s2.lanes[kLanePitch].palette[0] = kNullPalette;
    auto snap2 = buildSnapshot(s2);
    Engine eng3;
    eng3.prepare(48000.0);
    EngineRun run3;
    renderSignal(run3, eng3, *snap2, p, tr, 0.3, 220.0f, 0.4f, 48000.0);
    check(std::fabs(run3.l[6000] - 0.4f * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * 220.0 * 6000 / 48000.0))) < 2e-3f,
          "pitch null slice is bypass");
}

void testStartShiftAndPhases() {
    std::printf("[engine: start shift + start phase]\n");
    TransportInfo tr;
    tr.playing = true;
    tr.hasTime = true;
    tr.timeQuarters = 0.0;
    tr.tempo = 120.0;

    // Saw palette on amp: gain rises linearly across each slice. Start shift 50% wraps the wave.
    SessionState s;
    makeDefaultSession(s, 32, 8);
    for (int l = 0; l < kNumLanes; ++l) setSingleSlice(s.lanes[l], kNullPalette, 32);
    setSingleSlice(s.lanes[kLaneAmp], 12, 32);
    s.palette[12].startShape = kSaw;
    s.palette[12].endShape = kSaw;
    auto snap = buildSnapshot(s);

    EngineParams p = bypassAll();
    p.wet[0] = 1.f;
    p.startShift[kLaneAmp] = 0.f;
    Engine eng;
    eng.prepare(48000.0);
    EngineRun runA;
    renderConstant(runA, eng, *snap, p, tr, 0.5, 1.0f, 1.0f, 48000.0);
    // Loop = 32 ticks = 2 s. One slice spans the whole loop, so slice phase p = tick / 32.
    // At 0.25 s -> tick 4 -> p = 0.125 -> saw = -0.75 -> gain = 0.125.
    checkNear(runA.l[12000], 0.125, 0.02, "saw slice at 12.5% phase -> 0.125 gain");
    checkNear(runA.l[18000], 0.1875, 0.02, "saw slice at 18.75% phase -> 0.1875 gain");

    p.startShift[kLaneAmp] = 0.5f;
    Engine eng2;
    eng2.prepare(48000.0);
    EngineRun runB;
    renderConstant(runB, eng2, *snap, p, tr, 1.1, 1.0f, 1.0f, 48000.0);
    // At 0.75 s (tick 12): p = 0.375, u = 0.375 - 0.5 = -0.125 -> wraps to 0.875 -> saw = +0.75 -> gain 0.875.
    checkNear(runB.l[36000], 0.875, 0.03, "start shift 50% wraps saw at 37.5% phase -> 0.875 gain");
    // At 0.5 s (tick 8): p = 0.25, u = -0.25 -> wraps to 0.75 -> saw = +0.5 -> gain 0.75.
    checkNear(runB.l[24000], 0.75, 0.03, "start shift 50% at quarter phase -> wrapped value 0.75");
    // Just after the wrap point: at 1.03125 s (tick 16.5): p = 0.515625, u = 0.015625 -> saw = -0.96875 -> gain ~0.016.
    checkNear(runB.l[49500], 0.015625, 0.03, "start shift 50% just after half phase -> ~0 gain");
    // And on the other side of the wrap: tick 15.5 (t = 0.96875 s): p = 0.484375, u = -0.015625 -> 0.984375 -> saw ~+0.969 -> gain ~0.984.
    checkNear(runB.l[46500], 0.984375, 0.03, "start shift 50% just before half phase -> ~1 gain");

    // Host transport jump resets the scope serial.
    Engine eng3;
    eng3.prepare(48000.0);
    EngineRun runC;
    EngineParams dry = bypassAll();
    tr.timeQuarters = 0.25; // 2 ticks
    renderConstant(runC, eng3, *snap, dry, tr, 0.2, 0.2f, 0.2f, 48000.0);
    const uint32_t serialBefore = runC.shared.loopSerial.load();
    tr.timeQuarters = 1.0; // jump to tick 8
    renderConstant(runC, eng3, *snap, dry, tr, 0.05, 0.2f, 0.2f, 48000.0);
    check(runC.shared.loopSerial.load() > serialBefore, "host transport jump resets scope");
}

void testHostStateCompat() {
    std::printf("[host state]\n");
    // v1 state: 12 parameters, v1 session blob, no master mix / limiter entries.
    SessionState s;
    makeDefaultSession(s, 32, 8);
    s.palette[2].cycles = 1.0f;
    const auto sessionV1 = serializeSessionV1(s);
    MemStream v1;
    auto pod = [&v1](const auto& v) { v1.write(const_cast<void*>(static_cast<const void*>(&v)), sizeof(v), nullptr); };
    pod(int32_t{0x4D535150});
    pod(int32_t{1});
    constexpr int32_t kOldCount = 12;
    pod(kOldCount);
    for (int i = 0; i < kOldCount; ++i) pod(float{0.4f});
    pod(static_cast<int32_t>(sessionV1.size()));
    if (!sessionV1.empty()) v1.write(const_cast<uint8_t*>(sessionV1.data()), static_cast<int32_t>(sessionV1.size()), nullptr);
    v1.pos = 0;
    HostState loaded;
    check(readHostState(&v1, loaded) == Steinberg::kResultTrue, "v1 host state (12 params) loads");
    checkNear(loaded.norm[0], 0.4, 1e-6, "v1 param value preserved");
    checkNear(loaded.norm[pMasterWet], defaultNormalizedHostParams()[pMasterWet], 1e-6, "master mix defaults to 100% wet");
    checkNear(loaded.norm[pLimiter], defaultNormalizedHostParams()[pLimiter], 1e-6, "limiter defaults to open");
    check(loaded.session.lanes[0].palette[0] == 0, "v1 embedded session preserved");

    // v2 round-trip with non-default new params and cycles.
    HostState st;
    st.norm = defaultNormalizedHostParams();
    st.norm[pMasterWet] = 0.25;
    st.norm[pLimiter] = 0.0;
    makeDefaultSession(st.session, 32, 8);
    st.session.palette[5].cycles = 3.75f;
    MemStream ms;
    check(writeHostState(&ms, st) == Steinberg::kResultTrue, "v2 host state writes");
    ms.pos = 0;
    HostState back;
    check(readHostState(&ms, back) == Steinberg::kResultTrue, "v2 host state reads");
    checkNear(back.norm[pMasterWet], 0.25, 1e-6, "v2 master mix round-trip");
    checkNear(back.norm[pLimiter], 0.0, 1e-6, "v2 limiter round-trip");
    check(std::fabs(back.session.palette[5].cycles - 3.75f) < 1e-5f, "v2 palette cycles round-trip");

    // Version 2 with the old parameter count must be rejected.
    MemStream bad;
    auto wb = [&bad](const auto& v) { bad.write(const_cast<void*>(static_cast<const void*>(&v)), sizeof(v), nullptr); };
    wb(int32_t{0x4D535150});
    wb(int32_t{2});
    wb(kOldCount);
    for (int i = 0; i < kOldCount; ++i) wb(float{0.5f});
    wb(static_cast<int32_t>(sessionV1.size()));
    if (!sessionV1.empty()) bad.write(const_cast<uint8_t*>(sessionV1.data()), static_cast<int32_t>(sessionV1.size()), nullptr);
    HostState reject;
    check(readHostState(&bad, reject) == Steinberg::kResultFalse, "v2 state with wrong param count rejected");
}

void testHostParams() {
    std::printf("[host parameters]\n");
    check(hostParamInfo(pMasterWet).defaultPlain == 1.0, "master dry/wet defaults to 100%");
    check(hostParamInfo(pLimiter).defaultPlain == 1.0, "peak limiter defaults to open");
    check(formatHostParam(pLimiter, 1.0) == "Open", "limiter top formats as Open");
    check(formatHostParam(pLimiter, 0.0) == "0 dB", "limiter bottom formats as 0 dB");
    check(formatHostParam(pMasterWet, 0.5) == "50%", "master dry/wet formats as percent");
    const auto def = defaultNormalizedHostParams();
    for (ParamID id = 0; id < kNumParams; ++id) {
        const double plain = normalizedToPlain(id, def[id]);
        checkNear(plain, hostParamInfo(id).defaultPlain, 1e-6, std::string("default round-trip: ") + hostParamInfo(id).name);
    }
    checkNear(normalizedToPlain(pMeterDen, plainToNormalized(pMeterDen, 8)), 8.0, 1e-9, "denominator 8 round-trip");
    checkNear(normalizedToPlain(pMeterDen, 0.26), 4.0, 1e-9, "denominator snaps to nearest option");
    check(formatHostParam(pLoopMeasures, 2.0) == "2 bars", "loop format");
    check(formatHostParam(pFollowHost, 0.0) == "Manual", "meter source format");

    auto norm = def;
    norm[pLoopMeasures] = plainToNormalized(pLoopMeasures, 3);
    norm[pAmpWet] = 0.25;
    EngineParams ep = engineParamsFromNorm(norm.data());
    check(ep.loopMeasures == 3 && std::fabs(ep.wet[0] - 0.25f) < 1e-6f, "engine params from normalised values");
}

} // namespace

int main() {
    testPaletteTables();
    testSessionEditing();
    testSerialization();
    testWavLoading();
    testEngineAmpAndScope();
    testEngineMeterAndTiming();
    testEngineFilterFold();
    testEnginePitch();
    testStartShiftAndPhases();
    testPaletteSpeed();
    testMasterLimiterAndMeter();
    testHostStateCompat();
    testHostParams();
    std::printf("\n%s (%d failure%s)\n", gFailures == 0 ? "ALL TESTS PASSED" : "TESTS FAILED",
                gFailures, gFailures == 1 ? "" : "s");
    return gFailures == 0 ? 0 : 1;
}
