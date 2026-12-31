#pragma once

#include "host_state.h"
#include "modseq_core.h"
#include "parameters.h"

#include "public.sdk/source/vst/vsteditcontroller.h"

#include <array>
#include <atomic>
#include <string>

namespace Steinberg {
namespace Vst {

class ModSeqController : public EditControllerEx1 {
public:
    static FUnknown* createInstance(void* /*context*/) {
        return (IEditController*)new ModSeqController();
    }

    ModSeqController();

    tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE;
    tresult PLUGIN_API terminate() SMTG_OVERRIDE;

    tresult PLUGIN_API setComponentState(IBStream* state) SMTG_OVERRIDE;
    tresult PLUGIN_API setState(IBStream* state) SMTG_OVERRIDE;
    tresult PLUGIN_API getState(IBStream* state) SMTG_OVERRIDE;
    tresult PLUGIN_API setParamNormalized(ParamID tag, ParamValue value) SMTG_OVERRIDE;

    tresult PLUGIN_API getParamStringByValue(ParamID tag, ParamValue valueNormalized,
                                             String128 string) SMTG_OVERRIDE;
    tresult PLUGIN_API getParamValueByString(ParamID tag, TChar* string,
                                             ParamValue& valueNormalized) SMTG_OVERRIDE;

    IPlugView* PLUGIN_API createView(FIDString name) SMTG_OVERRIDE;
    tresult PLUGIN_API notify(IMessage* message) SMTG_OVERRIDE;
    tresult PLUGIN_API disconnect(IConnectionPoint* other) SMTG_OVERRIDE;

    OBJ_METHODS(ModSeqController, EditControllerEx1)
    DEFINE_INTERFACES
    END_DEFINE_INTERFACES(EditControllerEx1)
    REFCOUNT_METHODS(EditControllerEx1)

    // ---- editor-facing API (UI thread) ------------------------------------
    modseq::SessionState& session() { return session_; }
    const modseq::SessionState& session() const { return session_; }
    uint32_t sessionRevision() const { return revision_.load(std::memory_order_relaxed); }
    void touchSession(bool sendToProcessor);

    // Parameter helpers
    double norm(ParamID id) { return getParamNormalized(id); }
    void editParam(ParamID id, double normalizedValue, bool continuous = true);
    void nudgeDiscrete(ParamID id, int delta);

    // Session editing
    bool splitSlice(int lane, int tick);
    bool glueSlice(int lane, int sliceIndex);
    bool setSlicePalette(int lane, int sliceIndex, int paletteId);
    void setPaletteShape(int paletteId, bool start, int shape);
    void setPaletteMorph(int paletteId, float center);
    void setPaletteCycles(int paletteId, float cycles);
    void togglePaletteReverse(int paletteId);
    void beginPalettePencil(int paletteId);
    bool loadWavToPalette(int paletteId, const std::string& path);

    // Live data / timing
    modseq::EngineShared* shared() const { return shared_; }
    void requestScope();
    void pollShared();
    int effectiveNum() const { return effNum_; }
    int effectiveDen() const { return effDen_; }
    int effectiveTicksPerBar() const { return tpb_; }
    int effectiveTicksPerBeat() const { return tpbBeat_; }
    bool hostMeterActive() const { return hostValid_; }
    int totalTicks() const { return session_.totalTicks; }

private:
    void updateEffectiveMeter();
    void syncTiming(bool sendToProcessor);
    void applyLoadedState(const modseq::HostState& hs, bool sendToProcessor);

    modseq::SessionState session_;
    std::atomic<uint32_t> revision_{0};
    modseq::EngineShared* shared_ = nullptr;
    int effNum_ = 4;
    int effDen_ = 4;
    int tpb_ = 32;
    int tpbBeat_ = 8;
    bool hostValid_ = false;
    bool loading_ = false;
    bool logWarnedScope_ = false;
};

} // namespace Vst
} // namespace Steinberg
