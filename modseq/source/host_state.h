#pragma once

#include "modseq_core.h"
#include "parameters.h"

#include "pluginterfaces/base/ibstream.h"

#include <array>
#include <vector>

namespace modseq {

struct HostState {
    std::array<double, kNumParams> norm = defaultNormalizedHostParams();
    SessionState session;
};

inline Steinberg::tresult writeHostState(Steinberg::IBStream* stream, const HostState& state) {
    using namespace Steinberg;
    int32_t magic = 0x4D535150; // 'MSQP'
    int32_t version = 2;        // v2: adds master dry/wet + peak limiter params
    int32_t count = static_cast<int32_t>(kNumParams);
    if (stream->write(&magic, sizeof(magic)) != kResultTrue) return kResultFalse;
    if (stream->write(&version, sizeof(version)) != kResultTrue) return kResultFalse;
    if (stream->write(&count, sizeof(count)) != kResultTrue) return kResultFalse;
    for (int32_t i = 0; i < count; ++i) {
        float v = static_cast<float>(state.norm[static_cast<size_t>(i)]);
        if (stream->write(&v, sizeof(v)) != kResultTrue) return kResultFalse;
    }
    std::vector<uint8_t> blob = serializeSession(state.session);
    int32_t bytes = static_cast<int32_t>(blob.size());
    if (stream->write(&bytes, sizeof(bytes)) != kResultTrue) return kResultFalse;
    if (bytes > 0 && stream->write(blob.data(), bytes) != kResultTrue) return kResultFalse;
    return kResultTrue;
}

inline Steinberg::tresult readHostState(Steinberg::IBStream* stream, HostState& state) {
    using namespace Steinberg;
    int32_t magic = 0, version = 0, count = 0;
    if (stream->read(&magic, sizeof(magic)) != kResultTrue || magic != 0x4D535150) return kResultFalse;
    if (stream->read(&version, sizeof(version)) != kResultTrue || (version != 1 && version != 2)) return kResultFalse;
    if (stream->read(&count, sizeof(count)) != kResultTrue || count < 0 || count > static_cast<int32_t>(kNumParams)) {
        return kResultFalse;
    }
    // v1 had 12 params; newer params keep their defaults so old sessions load unchanged.
    if (version >= 2 && count != static_cast<int32_t>(kNumParams)) return kResultFalse;
    HostState out;
    out.norm = defaultNormalizedHostParams();
    for (int32_t i = 0; i < count; ++i) {
        float v = 0.f;
        if (stream->read(&v, sizeof(v)) != kResultTrue) return kResultFalse;
        out.norm[static_cast<size_t>(i)] = std::clamp(static_cast<double>(v), 0.0, 1.0);
    }
    int32_t bytes = 0;
    if (stream->read(&bytes, sizeof(bytes)) != kResultTrue || bytes < 0 || bytes > 4 * 1024 * 1024) {
        return kResultFalse;
    }
    std::vector<uint8_t> blob(static_cast<size_t>(bytes));
    if (bytes > 0 && stream->read(blob.data(), bytes) != kResultTrue) return kResultFalse;
    SessionState session;
    if (!deserializeSession(blob, session)) return kResultFalse;
    out.session = std::move(session);
    state = std::move(out);
    return kResultTrue;
}

} // namespace modseq
