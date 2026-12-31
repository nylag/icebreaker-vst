#include "processor.h"
#include "pluginids.h"

#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Steinberg {
namespace Vst {

using namespace modseq;

namespace {
constexpr const char* kSessionMessageID = "ModSeqSession";
constexpr const char* kScopeMessageID = "ModSeqScope";
constexpr const char* kScopeRequestID = "ModSeqRequestScope";
} // namespace

ModSeqProcessor::ModSeqProcessor() {
    const auto defaults = defaultNormalizedHostParams();
    for (ParamID id = 0; id < kNumParams; ++id) {
        paramsNorm_[id].store(defaults[id], std::memory_order_relaxed);
    }
    makeDefaultSession(stateSession_, 32, 8);
    appliedSession_ = stateSession_;
    appliedSnapshot_ = buildSnapshot(appliedSession_);
}

tresult PLUGIN_API ModSeqProcessor::initialize(FUnknown* context) {
    tresult result = AudioEffect::initialize(context);
    if (result != kResultTrue) return result;
    addAudioInput(STR16("Audio Input"), SpeakerArr::kStereo);
    addAudioOutput(STR16("Audio Output"), SpeakerArr::kStereo);
    shared_ = std::make_unique<EngineShared>();
    return kResultTrue;
}

tresult PLUGIN_API ModSeqProcessor::terminate() {
    shared_.reset();
    return AudioEffect::terminate();
}

tresult PLUGIN_API ModSeqProcessor::getControllerClassId(TUID classId) {
    ModSeqControllerUID.toTUID(classId);
    return kResultTrue;
}

tresult PLUGIN_API ModSeqProcessor::setBusArrangements(SpeakerArrangement* inputs, int32 numIns,
                                                       SpeakerArrangement* outputs, int32 numOuts) {
    if (numIns == 1 && numOuts == 1 && inputs[0] == SpeakerArr::kStereo && outputs[0] == SpeakerArr::kStereo) {
        return AudioEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
    }
    return kResultFalse;
}

tresult PLUGIN_API ModSeqProcessor::canProcessSampleSize(int32 symbolicSampleSize) {
    return (symbolicSampleSize == kSample32 || symbolicSampleSize == kSample64) ? kResultTrue : kResultFalse;
}

tresult PLUGIN_API ModSeqProcessor::setupProcessing(ProcessSetup& setup) {
    tresult result = AudioEffect::setupProcessing(setup);
    if (result != kResultTrue) return result;
    engine_.prepare(setup.sampleRate);
    return kResultTrue;
}

tresult PLUGIN_API ModSeqProcessor::setProcessing(TBool /*state*/) {
    return kResultTrue;
}

uint32 PLUGIN_API ModSeqProcessor::getProcessContextRequirements() {
    return IProcessContextRequirements::kNeedTempo |
           IProcessContextRequirements::kNeedTimeSignature |
           IProcessContextRequirements::kNeedProjectTimeMusic |
           IProcessContextRequirements::kNeedTransportState;
}

tresult PLUGIN_API ModSeqProcessor::connect(IConnectionPoint* other) {
    tresult result = AudioEffect::connect(other);
    if (result == kResultTrue) sendScopePointer();
    return result;
}

void ModSeqProcessor::sendScopePointer() {
    if (!getPeer() || !shared_) return;
    IMessage* msg = allocateMessage();
    if (!msg) return;
    msg->setMessageID(kScopeMessageID);
    if (IAttributeList* attrs = msg->getAttributes()) {
        attrs->setInt("ptr", static_cast<int64>(reinterpret_cast<intptr_t>(shared_.get())));
    }
    sendMessage(msg);
    msg->release();
}

tresult PLUGIN_API ModSeqProcessor::notify(IMessage* message) {
    if (!message) return kInvalidArgument;
    FIDString id = message->getMessageID();
    if (id && std::strcmp(id, kSessionMessageID) == 0) {
        IAttributeList* attrs = message->getAttributes();
        if (!attrs) return kInvalidArgument;
        const void* data = nullptr;
        uint32 size = 0;
        if (attrs->getBinary("data", data, size) != kResultTrue || !data || size == 0) return kInvalidArgument;
        std::vector<uint8_t> bytes(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
        SessionState session;
        if (!deserializeSession(bytes, session)) return kResultFalse;
        auto snap = buildSnapshot(session);
        std::lock_guard<std::mutex> lock(pendingMutex_);
        stateSession_ = std::move(session);
        pendingSnapshot_ = std::move(snap);
        hasPending_ = true;
        return kResultTrue;
    }
    if (id && std::strcmp(id, kScopeRequestID) == 0) {
        sendScopePointer();
        return kResultTrue;
    }
    return AudioEffect::notify(message);
}

tresult PLUGIN_API ModSeqProcessor::setState(IBStream* state) {
    if (!state) return kInvalidArgument;
    modseq::HostState hs;
    if (readHostState(state, hs) != kResultTrue) return kResultFalse;
    for (ParamID id = 0; id < kNumParams; ++id) {
        paramsNorm_[id].store(hs.norm[id], std::memory_order_relaxed);
    }
    auto snap = buildSnapshot(hs.session);
    std::lock_guard<std::mutex> lock(pendingMutex_);
    stateSession_ = std::move(hs.session);
    pendingSnapshot_ = std::move(snap);
    hasPending_ = true;
    return kResultTrue;
}

tresult PLUGIN_API ModSeqProcessor::getState(IBStream* state) {
    if (!state) return kInvalidArgument;
    modseq::HostState hs;
    for (ParamID id = 0; id < kNumParams; ++id) {
        hs.norm[id] = paramsNorm_[id].load(std::memory_order_relaxed);
    }
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        hs.session = stateSession_;
    }
    return writeHostState(state, hs);
}

void ModSeqProcessor::loadNormFromAtomics(double* out) const {
    for (ParamID id = 0; id < kNumParams; ++id) {
        out[id] = paramsNorm_[id].load(std::memory_order_relaxed);
    }
}

tresult PLUGIN_API ModSeqProcessor::process(ProcessData& data) {
    const int32 numSamples = data.numSamples;
    if (numSamples <= 0) return kResultTrue;

    // --- parameter changes ---------------------------------------------------
    if (data.inputParameterChanges) {
        const int32 numQueues = data.inputParameterChanges->getParameterCount();
        for (int32 q = 0; q < numQueues; ++q) {
            IParamValueQueue* queue = data.inputParameterChanges->getParameterData(q);
            if (!queue) continue;
            const ParamID id = queue->getParameterId();
            if (id >= kNumParams) continue;
            const int32 points = queue->getPointCount();
            int32 offset = 0;
            ParamValue value = 0.0;
            if (points > 0 && queue->getPoint(points - 1, offset, value) == kResultTrue) {
                paramsNorm_[id].store(std::clamp(value, 0.0, 1.0), std::memory_order_relaxed);
            }
        }
    }
    double norm[kNumParams];
    loadNormFromAtomics(norm);
    const EngineParams ep = engineParamsFromNorm(norm);

    // --- transport -----------------------------------------------------------
    TransportInfo transport;
    transport.tempo = 120.0;
    if (ProcessContext* ctx = data.processContext) {
        transport.playing = (ctx->state & ProcessContext::kPlaying) != 0;
        transport.hasTime = (ctx->state & ProcessContext::kProjectTimeMusicValid) != 0;
        transport.timeQuarters = ctx->projectTimeMusic;
        if ((ctx->state & ProcessContext::kTempoValid) != 0 && ctx->tempo > 0.0) transport.tempo = ctx->tempo;
        transport.timeSigValid = (ctx->state & ProcessContext::kTimeSigValid) != 0;
        transport.timeSigNum = ctx->timeSigNumerator > 0 ? ctx->timeSigNumerator : 4;
        transport.timeSigDen = ctx->timeSigDenominator > 0 ? ctx->timeSigDenominator : 4;
    }

    // --- pick up a new session snapshot (lock-free-ish try_lock) --------------
    if (pendingMutex_.try_lock()) {
        if (hasPending_) {
            // stateSession_ and pendingSnapshot_ are always stored together.
            appliedSession_ = stateSession_;
            appliedSnapshot_ = pendingSnapshot_;
            hasPending_ = false;
        }
        pendingMutex_.unlock();
    }

    // Keep the applied session in sync with loop length / meter (also follows the host meter).
    int effNum = 4, effDen = 4;
    effectiveMeter(ep, transport, effNum, effDen);
    const int expectedTicks = std::clamp(ep.loopMeasures * ticksPerBar(effNum, effDen), 1, kMaxTicks);
    if (!appliedSnapshot_ || appliedSession_.totalTicks != expectedTicks) {
        remapSession(appliedSession_, expectedTicks);
        appliedSnapshot_ = buildSnapshot(appliedSession_);
    }

    // --- render --------------------------------------------------------------
    if (static_cast<int32>(tempL_.size()) < numSamples) {
        tempL_.resize(static_cast<size_t>(numSamples));
        tempR_.resize(static_cast<size_t>(numSamples));
    }
    const bool is64 = data.symbolicSampleSize == kSample64;
    const bool hasIn = data.numInputs > 0 && data.inputs[0].numChannels > 0;
    const int inCh = hasIn ? data.inputs[0].numChannels : 0;
    for (int32 i = 0; i < numSamples; ++i) {
        float l = 0.f, r = 0.f;
        if (inCh > 0) {
            if (is64) {
                const double* p0 = data.inputs[0].channelBuffers64[0];
                const double* p1 = inCh > 1 ? data.inputs[0].channelBuffers64[1] : nullptr;
                if (p0) l = static_cast<float>(p0[i]);
                r = p1 ? static_cast<float>(p1[i]) : l;
            } else {
                const float* p0 = data.inputs[0].channelBuffers32[0];
                const float* p1 = inCh > 1 ? data.inputs[0].channelBuffers32[1] : nullptr;
                if (p0) l = p0[i];
                r = p1 ? p1[i] : l;
            }
        }
        tempL_[static_cast<size_t>(i)] = l;
        tempR_[static_cast<size_t>(i)] = r;
    }

    engine_.render(tempL_.data(), tempR_.data(), numSamples, transport, ep, *appliedSnapshot_, shared_.get());

    if (data.numOutputs > 0 && data.outputs[0].numChannels > 0) {
        const int outCh = data.outputs[0].numChannels;
        for (int32 i = 0; i < numSamples; ++i) {
            const float l = tempL_[static_cast<size_t>(i)];
            const float r = tempR_[static_cast<size_t>(i)];
            if (is64) {
                if (double* p0 = data.outputs[0].channelBuffers64[0]) p0[i] = static_cast<double>(l);
                if (outCh > 1) {
                    if (double* p1 = data.outputs[0].channelBuffers64[1]) p1[i] = static_cast<double>(r);
                }
            } else {
                if (float* p0 = data.outputs[0].channelBuffers32[0]) p0[i] = l;
                if (outCh > 1) {
                    if (float* p1 = data.outputs[0].channelBuffers32[1]) p1[i] = r;
                }
            }
        }
        data.outputs[0].silenceFlags = 0;
    }
    return kResultTrue;
}

} // namespace Vst
} // namespace Steinberg
