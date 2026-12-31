#pragma once

#include "modseq_core.h"

#include <array>
#include <memory>

namespace modseq {

struct EngineParams {
    float wet[3] = {1.f, 1.f, 1.f};        // amp, filter, fold
    float pitchWeight = 1.f;
    float startShift[kNumLanes] = {0.f, 0.f, 0.f, 0.f};
    float masterWet = 1.f;                  // 0 = dry, 1 = fully processed
    float limiter = 1.f;                    // 1 = open/bypass, 0 = 0 dB hard limit
    int loopMeasures = 1;
    bool followHost = true;
    int meterNum = 4;
    int meterDen = 4;
};

struct TransportInfo {
    bool playing = false;
    bool hasTime = false;
    double timeQuarters = 0.0;       // projectTimeMusic, in quarter notes
    double tempo = 120.0;
    bool timeSigValid = false;
    int timeSigNum = 4;
    int timeSigDen = 4;
};

struct SliceSnap {
    int startTick = 0;
    int endTick = 1;
    uint8_t palette = kNullPalette;
};

struct LaneSnap {
    int count = 0;
    SliceSnap slices[kMaxSlicesPerLane];
};

struct Snapshot {
    int totalTicks = 32;
    LaneSnap lanes[kNumLanes];
    std::array<std::array<float, kTableSize>, kNumPalette> tables;
};

std::shared_ptr<const Snapshot> buildSnapshot(const SessionState& session);

// Effective meter helper shared by engine and processor.
void effectiveMeter(const EngineParams& params, const TransportInfo& transport, int& num, int& den);

class Engine {
public:
    Engine();
    void prepare(double sampleRate);
    void reset();
    void render(float* left, float* right, int numSamples, const TransportInfo& transport,
                const EngineParams& params, const Snapshot& snapshot, EngineShared* shared);

private:
    void resetScope(EngineShared* shared);
    void resetPitch();

    double sr_ = 48000.0;
    bool prepared_ = false;

    // Lane cache
    int laneIdx_[kNumLanes] = {-1, -1, -1, -1};

    // Transport
    double phaseTicks_ = 0.0;
    double lastHostTarget_ = -1.0;
    bool wasPlaying_ = false;
    double lastTempo_ = 120.0;

    // Smoothed parameters
    float shiftSm_[kNumLanes] = {0.f, 0.f, 0.f, 0.f};
    float wetAmpSm_ = 1.f;
    float wetFilterSm_ = 1.f;
    float wetFoldSm_ = 1.f;
    float pitchActiveSm_ = 0.f;
    float gainSm_ = 1.f;
    float masterSm_ = 1.f;
    float limiterSm_ = 1.f;
    float logCutoffSm_ = 13.f; // log2(Hz), reset when needed
    float semisSm_ = 0.f;
    double ratioSm_ = 1.0;
    bool started_ = false;

    // Output meter envelopes (linear peak, fast attack / 250 ms release)
    float meterEnvL_ = 0.f;
    float meterEnvR_ = 0.f;

    // Filter state (stereo TPT SVF)
    float ic1_[2] = {0.f, 0.f};
    float ic2_[2] = {0.f, 0.f};

    // Granular pitch shifter
    static constexpr int kPitchBufSize = 32768;
    static constexpr int kPitchBufMask = kPitchBufSize - 1;
    std::vector<float> bufL_, bufR_;
    int wp_ = 0;
    int grainLen_ = 1440;
    int grainCounter_ = 0;
    int grainIdx_ = 0;
    struct Grain {
        bool active = false;
        double delay = 0.0;
        int age = 0;
    };
    Grain grains_[4];
};

} // namespace modseq
