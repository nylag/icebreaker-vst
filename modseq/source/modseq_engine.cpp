#include "modseq_engine.h"

#include <algorithm>
#include <cmath>

namespace modseq {

namespace {
constexpr float kPi = 3.14159265358979323846f;

inline float softCoef(double sr, double ms) {
    return static_cast<float>(1.0 - std::exp(-1.0 / (std::max(1.0, sr) * ms * 0.001)));
}

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
} // namespace

std::shared_ptr<const Snapshot> buildSnapshot(const SessionState& session) {
    auto snap = std::make_shared<Snapshot>();
    for (int p = 0; p < kNumPalette; ++p) {
        buildPaletteTable(session.palette[static_cast<size_t>(p)], snap->tables[static_cast<size_t>(p)].data());
    }
    snap->totalTicks = std::max(1, session.totalTicks);
    for (int l = 0; l < kNumLanes; ++l) {
        LaneDef lane = session.lanes[static_cast<size_t>(l)];
        ensureLaneValid(lane, snap->totalTicks);
        LaneSnap& out = snap->lanes[l];
        out.count = std::min(lane.numSlices(), kMaxSlicesPerLane);
        for (int i = 0; i < out.count; ++i) {
            out.slices[i].startTick = lane.bounds[static_cast<size_t>(i)];
            out.slices[i].endTick = lane.bounds[static_cast<size_t>(i) + 1];
            out.slices[i].palette = lane.palette[static_cast<size_t>(i)];
        }
        if (out.count == 0) {
            out.count = 1;
            out.slices[0] = {0, snap->totalTicks, static_cast<uint8_t>(kNullPalette)};
        }
    }
    return snap;
}

void effectiveMeter(const EngineParams& params, const TransportInfo& transport, int& num, int& den) {
    if (params.followHost && transport.timeSigValid && transport.timeSigNum >= 1 &&
        transport.timeSigNum <= 32 && validDenominator(transport.timeSigDen)) {
        num = transport.timeSigNum;
        den = transport.timeSigDen;
    } else {
        num = std::clamp(params.meterNum, 1, 32);
        den = validDenominator(params.meterDen) ? params.meterDen : 4;
    }
}

Engine::Engine() {
    bufL_.assign(kPitchBufSize, 0.f);
    bufR_.assign(kPitchBufSize, 0.f);
}

void Engine::prepare(double sampleRate) {
    sr_ = std::max(8000.0, sampleRate);
    grainLen_ = std::max(64, static_cast<int>(std::lround(sr_ * 0.030)));
    if (grainLen_ * 3 > kPitchBufSize - 4) grainLen_ = (kPitchBufSize - 4) / 3;
    prepared_ = true;
    reset();
}

void Engine::reset() {
    resetPitch();
    for (int l = 0; l < kNumLanes; ++l) {
        laneIdx_[l] = -1;
        shiftSm_[l] = 0.f;
    }
    phaseTicks_ = 0.0;
    lastHostTarget_ = -1.0;
    wasPlaying_ = false;
    lastTempo_ = 120.0;
    wetAmpSm_ = 1.f;
    wetFilterSm_ = 1.f;
    wetFoldSm_ = 1.f;
    pitchActiveSm_ = 0.f;
    gainSm_ = 1.f;
    masterSm_ = 1.f;
    limiterSm_ = 1.f;
    logCutoffSm_ = 13.f;
    ic1_[0] = ic1_[1] = ic2_[0] = ic2_[1] = 0.f;
    meterEnvL_ = 0.f;
    meterEnvR_ = 0.f;
    started_ = false;
}

void Engine::resetPitch() {
    std::fill(bufL_.begin(), bufL_.end(), 0.f);
    std::fill(bufR_.begin(), bufR_.end(), 0.f);
    wp_ = 0;
    grainCounter_ = 0;
    grainIdx_ = 0;
    for (auto& g : grains_) g = Grain{};
    semisSm_ = 0.f;
    ratioSm_ = 1.0;
    pitchActiveSm_ = 0.f;
}

void Engine::resetScope(EngineShared* shared) {
    if (!shared) return;
    for (auto& v : shared->scope) v.store(0.f, std::memory_order_relaxed);
    shared->progress.store(0.f, std::memory_order_relaxed);
    shared->loopSerial.fetch_add(1, std::memory_order_relaxed);
}

void Engine::render(float* left, float* right, int numSamples, const TransportInfo& transport,
                    const EngineParams& params, const Snapshot& snapshot, EngineShared* shared) {
    if (numSamples <= 0) return;
    if (!prepared_) prepare(sr_);

    const int total = std::max(1, snapshot.totalTicks);
    int effNum = 4, effDen = 4;
    effectiveMeter(params, transport, effNum, effDen);
    const int tpb = ticksPerBar(effNum, effDen);
    const int beats = std::max(1, effNum);
    const bool hostValid = transport.timeSigValid && transport.timeSigNum >= 1 &&
                           transport.timeSigNum <= 32 && validDenominator(transport.timeSigDen);
    if (shared) {
        shared->ticksPerBar.store(tpb, std::memory_order_relaxed);
        shared->beatsPerBar.store(beats, std::memory_order_relaxed);
        shared->loopTicks.store(total, std::memory_order_relaxed);
        shared->hostNum.store(hostValid ? transport.timeSigNum : 4, std::memory_order_relaxed);
        shared->hostDen.store(hostValid ? transport.timeSigDen : 4, std::memory_order_relaxed);
        shared->hostMeterValid.store(transport.timeSigValid, std::memory_order_relaxed);
        shared->effectiveNum.store(effNum, std::memory_order_relaxed);
        shared->effectiveDen.store(effDen, std::memory_order_relaxed);
    }

    double tempo = transport.tempo;
    if (!(tempo > 0.0) || !std::isfinite(tempo)) tempo = lastTempo_;
    tempo = std::clamp(tempo, 20.0, 999.0);
    lastTempo_ = tempo;
    if (shared) shared->tempo.store(tempo, std::memory_order_relaxed);
    const double tickRate = tempo * 8.0 / (60.0 * sr_); // quarter note = 8 ticks of 1/32nd

    // --- transport phase sync -------------------------------------------------
    bool resetScopeNow = false;
    const bool playing = transport.playing && transport.hasTime && std::isfinite(transport.timeQuarters);
    if (playing) {
        double target = std::fmod(transport.timeQuarters * 8.0, static_cast<double>(total));
        if (target < 0.0) target += total;
        if (!wasPlaying_) {
            phaseTicks_ = target;
            resetScopeNow = true;
        } else {
            double diff = target - phaseTicks_;
            diff -= std::round(diff / total) * total; // shortest circular difference
            if (std::fabs(diff) > 0.35) resetScopeNow = true; // locate / seek
            // Natural host-side loop wrap (target jumps back to the start).
            if (lastHostTarget_ >= 0.0 && target + 0.5 < lastHostTarget_ && lastHostTarget_ - target > 1.0) {
                resetScopeNow = true;
            }
            phaseTicks_ = target;
        }
        lastHostTarget_ = target;
    } else {
        lastHostTarget_ = -1.0;
    }
    wasPlaying_ = playing;
    if (phaseTicks_ >= total || phaseTicks_ < 0.0) phaseTicks_ = 0.0;
    if (resetScopeNow) resetScope(shared);

    // Smoothed parameter targets
    const float ampCoef = softCoef(sr_, 1.2);
    const float wetCoef = softCoef(sr_, 4.0);
    const float shiftCoef = softCoef(sr_, 8.0);
    const float cutoffCoef = softCoef(sr_, 3.0);
    const float pitchCoef = softCoef(sr_, 6.0);
    const float semisCoef = softCoef(sr_, 2.0);
    const float ratioCoef = softCoef(sr_, 2.0);

    const float targetWet[3] = {
        clampf(params.wet[0], 0.f, 1.f),
        clampf(params.wet[1], 0.f, 1.f),
        clampf(params.wet[2], 0.f, 1.f)
    };
    const float targetWeight = clampf(params.pitchWeight, 0.f, 1.f);
    const float targetMaster = clampf(params.masterWet, 0.f, 1.f);
    const float targetLimiter = clampf(params.limiter, 0.f, 1.f);
    if (!started_) {
        // First render after prepare/reset: start the smoothers at their targets so that
        // bypassed stages are bit-transparent from the very first sample.
        wetAmpSm_ = targetWet[0];
        wetFilterSm_ = targetWet[1];
        wetFoldSm_ = targetWet[2];
        masterSm_ = targetMaster;
        limiterSm_ = targetLimiter;
        for (int l = 0; l < kNumLanes; ++l) shiftSm_[l] = clampf(params.startShift[l], 0.f, 1.f);
    }
    const double ratioMin = 0.5, ratioMax = 2.0;
    const float kLogMin = 6.3219281f;                 // log2(80 Hz)
    const float kLogRange = 7.8137812f;               // log2(18000/80)
    const float kQ = 0.70710678f;
    const float kFilterK = 1.f / kQ;

    int laneS[kNumLanes] = {0, 0, 0, 0};
    int laneE[kNumLanes] = {1, 1, 1, 1};
    const float* lanePal[kNumLanes] = {nullptr, nullptr, nullptr, nullptr};
    // Initialize slices for the current phase.
    auto refind = [&](int l, double tick) {
        const LaneSnap& ln = snapshot.lanes[l];
        laneIdx_[l] = -1;
        for (int i = 0; i < ln.count; ++i) {
            if (tick >= ln.slices[i].startTick && tick < ln.slices[i].endTick) {
                laneIdx_[l] = i;
                laneS[l] = ln.slices[i].startTick;
                laneE[l] = ln.slices[i].endTick;
                lanePal[l] = &snapshot.tables[ln.slices[i].palette < kNumPalette ? ln.slices[i].palette : 0][0];
                break;
            }
        }
    };
    for (int l = 0; l < kNumLanes; ++l) refind(l, phaseTicks_);

    const double twoPiOverGrain = 2.0 * 3.14159265358979323846 / static_cast<double>(grainLen_);
    const float meterRelease = static_cast<float>(std::exp(-1.0 / (std::max(1000.0, sr_) * 0.25)));
    uint32_t blockClipL = 0, blockClipR = 0;

    for (int n = 0; n < numSamples; ++n) {
        const double tick = phaseTicks_;

        // Make sure lane caches point at the right slice.
        for (int l = 0; l < kNumLanes; ++l) {
            if (laneIdx_[l] < 0 || tick < static_cast<double>(laneS[l]) || tick >= static_cast<double>(laneE[l])) {
                refind(l, tick);
            }
        }

        // Evaluate the four modulation lanes.
        float w[kNumLanes];
        bool bypass[kNumLanes];
        for (int l = 0; l < kNumLanes; ++l) {
            const LaneSnap& ln = snapshot.lanes[l];
            if (laneIdx_[l] < 0 || laneIdx_[l] >= ln.count) {
                w[l] = 0.f;
                bypass[l] = true;
                continue;
            }
            const SliceSnap& sl = ln.slices[laneIdx_[l]];
            shiftSm_[l] += (clampf(params.startShift[l], 0.f, 1.f) - shiftSm_[l]) * shiftCoef;
            if (sl.palette >= kNumPalette) {
                w[l] = 0.f;
                bypass[l] = true;
            } else {
                bypass[l] = false;
                const double len = static_cast<double>(sl.endTick - sl.startTick);
                const float p = static_cast<float>((tick - sl.startTick) / std::max(1.0, len));
                w[l] = sampleTable(&snapshot.tables[sl.palette][0], p - shiftSm_[l]);
            }
        }

        float xl = left[n];
        float xr = right[n];
        const float dryL = xl;
        const float dryR = xr;

        // --- 1. pitch (precedes distortion) ----------------------------------
        const float pitchTargetActive = (!bypass[kLanePitch] && targetWeight > 0.0005f) ? 1.f : 0.f;
        pitchActiveSm_ += (pitchTargetActive - pitchActiveSm_) * pitchCoef;
        const float semisTarget = bypass[kLanePitch] ? 0.f : w[kLanePitch] * targetWeight * 12.f;
        semisSm_ += (semisTarget - semisSm_) * semisCoef;
        const double targetRatio = std::clamp(std::exp2(static_cast<double>(semisSm_) / 12.0), ratioMin, ratioMax);
        ratioSm_ += (targetRatio - ratioSm_) * ratioCoef;

        const int idx = wp_;
        bufL_[static_cast<size_t>(idx)] = xl;
        bufR_[static_cast<size_t>(idx)] = xr;
        if (grainCounter_ == 0) {
            Grain& g = grains_[grainIdx_];
            grainIdx_ = (grainIdx_ + 1) & 3;
            g.active = true;
            g.age = 0;
            g.delay = static_cast<double>(grainLen_) * ratioSm_;
        }
        grainCounter_++;
        if (grainCounter_ >= grainLen_ / 2) grainCounter_ = 0;

        float wetL = 0.f, wetR = 0.f;
        for (auto& g : grains_) {
            if (!g.active) continue;
            if (g.age >= grainLen_) { g.active = false; continue; }
            const float win = 0.5f - 0.5f * static_cast<float>(std::cos(twoPiOverGrain * g.age));
            const double d = std::clamp(g.delay, 0.0, static_cast<double>(kPitchBufSize - 2));
            double rd = static_cast<double>(idx) - d;
            rd -= std::floor(rd / kPitchBufSize) * kPitchBufSize;
            const int i0 = static_cast<int>(rd) & kPitchBufMask;
            const int i1 = (i0 + 1) & kPitchBufMask;
            const float frac = static_cast<float>(rd - std::floor(rd));
            const float sl = bufL_[static_cast<size_t>(i0)] + (bufL_[static_cast<size_t>(i1)] - bufL_[static_cast<size_t>(i0)]) * frac;
            const float sr2 = bufR_[static_cast<size_t>(i0)] + (bufR_[static_cast<size_t>(i1)] - bufR_[static_cast<size_t>(i0)]) * frac;
            wetL += sl * win;
            wetR += sr2 * win;
            g.delay += 1.0 - ratioSm_;
            g.age++;
            if (g.age >= grainLen_) g.active = false;
        }
        wp_ = (wp_ + 1) & kPitchBufMask;
        xl = xl + (wetL - xl) * pitchActiveSm_;
        xr = xr + (wetR - xr) * pitchActiveSm_;

        // --- 2. wavefolder ----------------------------------------------------
        wetFoldSm_ += (targetWet[2] - wetFoldSm_) * wetCoef;
        float foldAmt = 0.f;
        if (!bypass[kLaneFold]) foldAmt = 0.5f * (w[kLaneFold] + 1.f);
        {
            const float gain = 1.f + foldAmt * 8.f;
            auto fold = [gain](float x) {
                // Triangle folding: identity for |x| <= 1, reflects back inside [-1,1].
                const float u = x * gain * 0.25f + 0.25f;
                const float fr = u - std::floor(u);
                return 1.f - 4.f * std::fabs(fr - 0.5f);
            };
            const float fl = fold(xl), fr = fold(xr);
            xl = xl + (fl - xl) * wetFoldSm_;
            xr = xr + (fr - xr) * wetFoldSm_;
        }

        // --- 3. filter --------------------------------------------------------
        wetFilterSm_ += (targetWet[1] - wetFilterSm_) * wetCoef;
        float cutoffLog = 13.f;
        if (!bypass[kLaneFilter]) cutoffLog = kLogMin + (w[kLaneFilter] + 1.f) * 0.5f * kLogRange;
        if (!started_) logCutoffSm_ = cutoffLog;
        logCutoffSm_ += (cutoffLog - logCutoffSm_) * cutoffCoef;
        float fc = std::exp2(clampf(logCutoffSm_, 4.f, 15.2f));
        fc = std::min(fc, static_cast<float>(sr_) * 0.45f);
        const float g = static_cast<float>(std::tan(kPi * fc / static_cast<float>(sr_)));
        const float a1 = 1.f / (1.f + g * (g + kFilterK));
        const float a2 = g * a1;
        const float a3 = g * a2;
        float fltL, fltR;
        {
            const float v3 = xl - ic2_[0];
            const float v1 = a1 * ic1_[0] + a2 * v3;
            const float v2 = ic2_[0] + a2 * ic1_[0] + a3 * v3;
            ic1_[0] = 2.f * v1 - ic1_[0];
            ic2_[0] = 2.f * v2 - ic2_[0];
            fltL = v2;
        }
        {
            const float v3 = xr - ic2_[1];
            const float v1 = a1 * ic1_[1] + a2 * v3;
            const float v2 = ic2_[1] + a2 * ic1_[1] + a3 * v3;
            ic1_[1] = 2.f * v1 - ic1_[1];
            ic2_[1] = 2.f * v2 - ic2_[1];
            fltR = v2;
        }
        const float filtWet = bypass[kLaneFilter] ? 0.f : wetFilterSm_;
        xl = xl + (fltL - xl) * filtWet;
        xr = xr + (fltR - xr) * filtWet;

        // --- 4. amplitude (final stage) ---------------------------------------
        wetAmpSm_ += (targetWet[0] - wetAmpSm_) * wetCoef;
        const float modGain = bypass[kLaneAmp] ? 1.f : 0.5f * (w[kLaneAmp] + 1.f);
        const float targetGain = 1.f - wetAmpSm_ + wetAmpSm_ * modGain;
        gainSm_ += (targetGain - gainSm_) * ampCoef;
        xl *= gainSm_;
        xr *= gainSm_;

        // --- 5. master dry/wet -------------------------------------------------
        masterSm_ += (targetMaster - masterSm_) * wetCoef;
        if (masterSm_ >= 0.99999f) {
            // fully processed: leave untouched (bit-transparent at default)
        } else if (masterSm_ <= 0.00001f) {
            xl = dryL;
            xr = dryR;
        } else {
            xl = dryL + (xl - dryL) * masterSm_;
            xr = dryR + (xr - dryR) * masterSm_;
        }

        // --- 6. adjustable peak limiter ---------------------------------------
        // 1 (top) = open / no change. Sliding down blends toward a gentle
        // compression at the middle and a hard 0 dBFS ceiling at the bottom.
        limiterSm_ += (targetLimiter - limiterSm_) * wetCoef;
        if (limiterSm_ < 0.9999f) {
            if (limiterSm_ <= 0.0001f) {
                xl = clampf(xl, -1.f, 1.f);
                xr = clampf(xr, -1.f, 1.f);
            } else {
                const float thr = 0.7f + 0.3f * limiterSm_;
                const float ratio = 1.f / limiterSm_;
                auto limit = [thr, ratio](float x) {
                    const float ax = std::fabs(x);
                    if (ax <= thr) return x;
                    const float y = thr + (ax - thr) / ratio;
                    return x < 0.f ? -y : y;
                };
                xl = limit(xl);
                xr = limit(xr);
            }
        }

        left[n] = xl;
        right[n] = xr;

        // Output meter: peak with fast attack and 250 ms release, plus clip counters.
        const float absL = std::fabs(xl);
        const float absR = std::fabs(xr);
        if (absL >= 0.9999f) ++blockClipL;
        if (absR >= 0.9999f) ++blockClipR;
        meterEnvL_ = absL > meterEnvL_ ? absL : meterEnvL_ * meterRelease;
        meterEnvR_ = absR > meterEnvR_ ? absR : meterEnvR_ * meterRelease;

        if (shared) {
            const float phaseNorm = static_cast<float>(tick / static_cast<double>(total));
            int si = static_cast<int>(phaseNorm * EngineShared::kScopeSize);
            si = std::clamp(si, 0, EngineShared::kScopeSize - 1);
            shared->scope[si].store(gainSm_, std::memory_order_relaxed);
            shared->progress.store(clampf(phaseNorm, 0.f, 1.f), std::memory_order_relaxed);
            shared->phaseNorm.store(clampf(phaseNorm, 0.f, 1.f), std::memory_order_relaxed);
        }

        phaseTicks_ += tickRate;
        if (phaseTicks_ >= total) {
            phaseTicks_ -= total;
            if (phaseTicks_ >= total) phaseTicks_ = std::fmod(phaseTicks_, static_cast<double>(total));
            resetScope(shared);
        }
        started_ = true;
    }

    if (shared) {
        shared->meterL.store(meterEnvL_, std::memory_order_relaxed);
        shared->meterR.store(meterEnvR_, std::memory_order_relaxed);
        if (blockClipL) shared->clipL.fetch_add(blockClipL, std::memory_order_relaxed);
        if (blockClipR) shared->clipR.fetch_add(blockClipR, std::memory_order_relaxed);
    }
}

} // namespace modseq
