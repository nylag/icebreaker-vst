#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace modseq {

// Lanes are stored in processing order from the last stage to the first:
//   0 = amp (final stage), 1 = filter, 2 = wavefolder, 3 = pitch.
// Audio flows 3 -> 2 -> 1 -> 0.
enum LaneIndex : int {
    kLaneAmp = 0,
    kLaneFilter = 1,
    kLaneFold = 2,
    kLanePitch = 3,
    kNumLanes = 4
};

constexpr int kNumPalette = 16;
constexpr int kNullPalette = 16;          // special "null / reset" entry
constexpr int kTableSize = 1024;          // waveform table resolution
constexpr int kMaxSlicesPerLane = 256;
constexpr int kMaxTicks = 2048;           // 32nd-note ticks (4 measures of 16/2 is 1024)
constexpr float kMinCycles = 0.1f;        // palette waveform speed range (cycles per slice)
constexpr float kMaxCycles = 11.0f;

enum WaveShape : int {
    kSquare = 0,
    kSine = 1,
    kTriangle = 2,
    kSaw = 3,
    kRevSaw = 4,
    kNumShapes = 5
};

inline const char* shapeName(int shape) {
    switch (shape) {
        case kSquare: return "Square";
        case kSine: return "Sine";
        case kTriangle: return "Triangle";
        case kSaw: return "Saw";
        case kRevSaw: return "Rev Saw";
        default: return "?";
    }
}

// One palette entry: morphing between a start shape and an end shape, or a custom
// table (pencil drawing or WAV clip). `reversed` flips the effective shape in time.
struct PaletteDef {
    int startShape = kSine;
    int endShape = kSine;
    float morphCenter = 0.5f;   // 0..1 position of the morph transition
    bool reversed = false;
    bool custom = false;        // when true, customTable is the shape (already reversed)
    float cycles = 1.0f;        // waveform speed: cycles per slice (0.1 .. 11; 1 = native)
    std::array<float, kTableSize> customTable{};
};

// A lane is a list of slices. bounds has (numSlices + 1) tick positions:
// bounds.front() == 0, bounds.back() == totalTicks. palette[i] applies to
// [bounds[i], bounds[i+1]).
struct LaneDef {
    std::vector<int> bounds;
    std::vector<uint8_t> palette;
    int numSlices() const { return palette.empty() ? 0 : static_cast<int>(palette.size()); }
};

struct SessionState {
    std::array<PaletteDef, kNumPalette> palette;
    std::array<LaneDef, kNumLanes> lanes;
    int totalTicks = 32;        // loop length in 32nd notes at the time of the last edit
};

// --- timing helpers -------------------------------------------------------
inline bool validDenominator(int den) {
    return den == 1 || den == 2 || den == 4 || den == 8 || den == 16 || den == 32;
}
// 32nd-note ticks per notated beat (one denominator unit).
inline int ticksPerBeat(int den) {
    return validDenominator(den) ? 32 / den : 8;
}
// 32nd-note ticks in one bar (num beats of 1/den).
inline int ticksPerBar(int num, int den) {
    if (num < 1 || num > 32) num = 4;
    if (!validDenominator(den)) den = 4;
    return num * ticksPerBeat(den);
}

// --- waveform tables ------------------------------------------------------
float shapeValue(int shape, float t);                  // t in [0,1), returns [-1,1]
void buildPaletteTable(const PaletteDef& def, float* out); // effective table (custom or morph + reverse)
std::array<float, kTableSize> effectivePaletteTable(const PaletteDef& def);
float sampleTable(const float* table, float phase);    // linear interpolation, phase wraps

// --- session editing (all UI side, no audio thread access) ----------------
void makeDefaultSession(SessionState& session, int totalTicks, int ticksPerBeat);
void ensureLaneValid(LaneDef& lane, int totalTicks, uint8_t fillPalette = kNullPalette);
void remapSession(SessionState& session, int newTotalTicks);
bool splitLane(LaneDef& lane, int tick);               // cut at tick, returns false if invalid
bool glueLane(LaneDef& lane, int sliceIndex);          // merge slice with the next, keeps left palette
int sliceAtTick(const LaneDef& lane, double tick);     // -1 if outside

// --- serialization --------------------------------------------------------
std::vector<uint8_t> serializeSession(const SessionState& session);
bool deserializeSession(const std::vector<uint8_t>& bytes, SessionState& session);

// --- palette colours (soft tints, index 0..15; 16 = null grey) ------------
struct RGB { uint8_t r, g, b; };
const RGB& paletteColor(int id);

// --- WAV loading ----------------------------------------------------------
// Loads a .wav from disk, clips it from sample 0 to maxSeconds, downmixes to mono,
// removes DC, peak-normalises and resamples it to a kTableSize palette table.
bool loadPaletteFromWav(PaletteDef& def, const std::string& path, float maxSeconds = 2.0f);

// --- live data shared between processor and controller (in-process) -------
struct EngineShared {
    static constexpr int kScopeSize = 512;
    std::atomic<float> scope[kScopeSize];
    std::atomic<float> progress{0.f};
    std::atomic<uint32_t> loopSerial{0};
    std::atomic<float> phaseNorm{0.f};
    std::atomic<int> ticksPerBar{32};
    std::atomic<int> beatsPerBar{4};
    std::atomic<int> loopTicks{32};
    std::atomic<int> hostNum{4};
    std::atomic<int> hostDen{4};
    std::atomic<bool> hostMeterValid{false};
    std::atomic<int> effectiveNum{4};
    std::atomic<int> effectiveDen{4};
    std::atomic<double> tempo{120.0};

    // Output stage metering (post master mix / limiter).
    std::atomic<float> meterL{0.f};
    std::atomic<float> meterR{0.f};
    std::atomic<uint32_t> clipL{0};
    std::atomic<uint32_t> clipR{0};

    EngineShared() {
        for (auto& v : scope) v.store(0.f, std::memory_order_relaxed);
    }
};

} // namespace modseq
