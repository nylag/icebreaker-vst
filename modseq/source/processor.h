#pragma once

#include "host_state.h"
#include "modseq_core.h"
#include "modseq_engine.h"
#include "parameters.h"

#include "public.sdk/source/vst/vstaudioeffect.h"

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace Steinberg {
namespace Vst {

class ModSeqProcessor : public AudioEffect {
public:
    static FUnknown* createInstance(void* /*context*/) {
        return (IAudioProcessor*)new ModSeqProcessor();
    }

    ModSeqProcessor();

    tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE;
    tresult PLUGIN_API terminate() SMTG_OVERRIDE;
    tresult PLUGIN_API getControllerClassId(TUID classId) SMTG_OVERRIDE;
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* inputs, int32 numIns,
                                          SpeakerArrangement* outputs, int32 numOuts) SMTG_OVERRIDE;
    tresult PLUGIN_API canProcessSampleSize(int32 symbolicSampleSize) SMTG_OVERRIDE;
    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) SMTG_OVERRIDE;
    tresult PLUGIN_API setProcessing(TBool state) SMTG_OVERRIDE;
    tresult PLUGIN_API process(ProcessData& data) SMTG_OVERRIDE;
    uint32 PLUGIN_API getProcessContextRequirements() SMTG_OVERRIDE;

    tresult PLUGIN_API connect(IConnectionPoint* other) SMTG_OVERRIDE;
    tresult PLUGIN_API notify(IMessage* message) SMTG_OVERRIDE;

    tresult PLUGIN_API setState(IBStream* state) SMTG_OVERRIDE;
    tresult PLUGIN_API getState(IBStream* state) SMTG_OVERRIDE;

    OBJ_METHODS(ModSeqProcessor, AudioEffect)
    DEFINE_INTERFACES
    END_DEFINE_INTERFACES(AudioEffect)
    REFCOUNT_METHODS(AudioEffect)

private:
    void sendScopePointer();
    void loadNormFromAtomics(double* out) const;

    modseq::Engine engine_;
    std::unique_ptr<modseq::EngineShared> shared_;
    std::array<std::atomic<double>, modseq::kNumParams> paramsNorm_;

    // Processor <-> controller session state
    std::mutex pendingMutex_;
    modseq::SessionState stateSession_;                    // guarded by pendingMutex_, for getState
    std::shared_ptr<const modseq::Snapshot> pendingSnapshot_; // guarded by pendingMutex_
    bool hasPending_ = false;

    // Audio-thread-owned copies
    modseq::SessionState appliedSession_;
    std::shared_ptr<const modseq::Snapshot> appliedSnapshot_;

    std::vector<float> tempL_;
    std::vector<float> tempR_;
};

} // namespace Vst
} // namespace Steinberg
