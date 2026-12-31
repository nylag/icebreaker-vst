#pragma once

#include "modseq_engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

namespace modseq {

using ParamID = uint32_t;

enum HostParamID : ParamID {
    pLoopMeasures = 0,
    pFollowHost,
    pMeterNum,
    pMeterDen,
    pAmpWet,
    pFilterWet,
    pFoldWet,
    pPitchWeight,
    pAmpShift,
    pFilterShift,
    pFoldShift,
    pPitchShift,
    pMasterWet,
    pLimiter,
    kNumParams
};

struct HostParamInfo {
    const char* name;
    const char* shortName;
    double minPlain;
    double maxPlain;
    double defaultPlain;
    bool discrete;
    int steps; // 0 = continuous
};

inline constexpr int kDenValues[5] = {2, 4, 8, 16, 32};

inline const HostParamInfo& hostParamInfo(ParamID id) {
    static const HostParamInfo infos[kNumParams] = {
        {"Loop Length",       "Loop",    1,  4,   1,   true,  4},
        {"Follow Host Meter", "MeterSrc",0,  1,   1,   true,  2},
        {"Meter Numerator",   "Num",     1,  32,  4,   true,  32},
        {"Meter Denominator", "Den",     2,  32,  4,   true,  5},
        {"Amp Wet/Dry",       "Amp Mix", 0,  1,   1,   false, 0},
        {"Filter Wet/Dry",    "Flt Mix", 0,  1,   1,   false, 0},
        {"Distort Wet/Dry",   "Dist Mix",0,  1,   1,   false, 0},
        {"Pitch Weight",      "Pitch Wt",0,  1,   1,   false, 0},
        {"Amp Start Shift",   "Amp Shft",0,  1,   0,   false, 0},
        {"Filter Start Shift","Flt Shft",0,  1,   0,   false, 0},
        {"Distort Start Shift","Dist Shft",0, 1,   0,   false, 0},
        {"Pitch Start Shift", "Ptch Shft",0, 1,   0,   false, 0},
        {"Master Dry/Wet",    "Mast Mix", 0, 1,   1,   false, 0},
        {"Peak Limiter",      "Limiter",  0, 1,   1,   false, 0}
    };
    return infos[id < kNumParams ? id : 0];
}

inline double denFromIndex(int idx) {
    return static_cast<double>(kDenValues[std::clamp(idx, 0, 4)]);
}

inline int denIndexFromPlain(double plain) {
    int best = 1;
    double bestDiff = 1e9;
    for (int i = 0; i < 5; ++i) {
        const double d = std::fabs(static_cast<double>(kDenValues[i]) - plain);
        if (d < bestDiff) { bestDiff = d; best = i; }
    }
    return best;
}

inline double plainToNormalized(ParamID id, double plain) {
    const auto& info = hostParamInfo(id);
    if (id == pMeterDen) {
        return static_cast<double>(denIndexFromPlain(plain)) / 4.0;
    }
    plain = std::clamp(plain, info.minPlain, info.maxPlain);
    return (plain - info.minPlain) / (info.maxPlain - info.minPlain);
}

inline double normalizedToPlain(ParamID id, double norm) {
    norm = std::clamp(norm, 0.0, 1.0);
    const auto& info = hostParamInfo(id);
    if (id == pMeterDen) {
        return denFromIndex(static_cast<int>(std::lround(norm * 4.0)));
    }
    if (info.discrete && info.steps > 1) {
        const int step = static_cast<int>(std::lround(norm * (info.steps - 1)));
        return info.minPlain + step * (info.maxPlain - info.minPlain) / (info.steps - 1);
    }
    return info.minPlain + norm * (info.maxPlain - info.minPlain);
}

inline std::array<double, kNumParams> defaultNormalizedHostParams() {
    std::array<double, kNumParams> out{};
    for (ParamID id = 0; id < kNumParams; ++id) {
        out[id] = plainToNormalized(id, hostParamInfo(id).defaultPlain);
    }
    return out;
}

inline std::string formatHostParam(ParamID id, double plain) {
    char buf[64];
    switch (id) {
        case pLoopMeasures: {
            const int m = std::clamp(static_cast<int>(std::lround(plain)), 1, 4);
            std::snprintf(buf, sizeof(buf), "%d bar%s", m, m == 1 ? "" : "s");
            return buf;
        }
        case pFollowHost:
            return plain > 0.5 ? "Host" : "Manual";
        case pMeterNum:
            return std::to_string(std::clamp(static_cast<int>(std::lround(plain)), 1, 32));
        case pMeterDen:
            return std::to_string(kDenValues[denIndexFromPlain(plain)]);
        case pAmpWet: case pFilterWet: case pFoldWet: case pPitchWeight: case pMasterWet: {
            std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::lround(plain * 100.0)));
            return buf;
        }
        case pLimiter: {
            if (plain >= 0.999) return "Open";
            if (plain <= 0.001) return "0 dB";
            std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::lround(plain * 100.0)));
            return buf;
        }
        default: {
            std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(std::lround(plain * 100.0)));
            return buf;
        }
    }
}

// Build engine parameters from normalized host parameter values.
inline EngineParams engineParamsFromNorm(const double* norm) {
    EngineParams p;
    p.loopMeasures = std::clamp(static_cast<int>(std::lround(normalizedToPlain(pLoopMeasures, norm[pLoopMeasures]))), 1, 4);
    p.followHost = normalizedToPlain(pFollowHost, norm[pFollowHost]) > 0.5;
    p.meterNum = std::clamp(static_cast<int>(std::lround(normalizedToPlain(pMeterNum, norm[pMeterNum]))), 1, 32);
    p.meterDen = static_cast<int>(std::lround(normalizedToPlain(pMeterDen, norm[pMeterDen])));
    p.wet[0] = static_cast<float>(normalizedToPlain(pAmpWet, norm[pAmpWet]));
    p.wet[1] = static_cast<float>(normalizedToPlain(pFilterWet, norm[pFilterWet]));
    p.wet[2] = static_cast<float>(normalizedToPlain(pFoldWet, norm[pFoldWet]));
    p.pitchWeight = static_cast<float>(normalizedToPlain(pPitchWeight, norm[pPitchWeight]));
    for (int l = 0; l < kNumLanes; ++l) {
        p.startShift[l] = static_cast<float>(normalizedToPlain(static_cast<ParamID>(pAmpShift + l), norm[pAmpShift + l]));
    }
    p.masterWet = static_cast<float>(normalizedToPlain(pMasterWet, norm[pMasterWet]));
    p.limiter = static_cast<float>(normalizedToPlain(pLimiter, norm[pLimiter]));
    return p;
}

} // namespace modseq
