#include "controller.h"
#include "editor.h"
#include "pluginids.h"

#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstmessage.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace Steinberg {
namespace Vst {

using namespace modseq;

namespace {
constexpr const char* kSessionMessageID = "ModSeqSession";
constexpr const char* kScopeMessageID = "ModSeqScope";
constexpr const char* kScopeRequestID = "ModSeqRequestScope";

bool isTimingParam(ParamID id) {
    return id == pLoopMeasures || id == pFollowHost || id == pMeterNum || id == pMeterDen;
}

bool isPercentParam(ParamID id) {
    return id == pAmpWet || id == pFilterWet || id == pFoldWet || id == pPitchWeight ||
           id == pAmpShift || id == pFilterShift || id == pFoldShift || id == pPitchShift ||
           id == pMasterWet || id == pLimiter;
}
} // namespace

ModSeqController::ModSeqController() {
    makeDefaultSession(session_, 32, 8);
}

tresult PLUGIN_API ModSeqController::initialize(FUnknown* context) {
    tresult result = EditControllerEx1::initialize(context);
    if (result != kResultTrue) return result;

    for (ParamID id = 0; id < kNumParams; ++id) {
        const auto& info = hostParamInfo(id);
        Parameter* param = new Parameter();
        ParameterInfo& pinfo = param->getInfo();
        UString(pinfo.title, USTRINGSIZE(pinfo.title)).assign(USTRING(info.name));
        UString(pinfo.shortTitle, USTRINGSIZE(pinfo.shortTitle)).assign(USTRING(info.shortName));
        pinfo.id = id;
        pinfo.flags = ParameterInfo::kCanAutomate;
        pinfo.defaultNormalizedValue = plainToNormalized(id, info.defaultPlain);
        pinfo.stepCount = info.discrete ? static_cast<int32>(std::max(1, info.steps - 1)) : kStepCountContinuous;
        param->setNormalized(pinfo.defaultNormalizedValue);
        parameters.addParameter(param);
    }
    updateEffectiveMeter();
    revision_.store(1);
    return kResultTrue;
}

tresult PLUGIN_API ModSeqController::terminate() {
    shared_ = nullptr;
    return EditControllerEx1::terminate();
}

void ModSeqController::updateEffectiveMeter() {
    double norm[kNumParams];
    for (ParamID id = 0; id < kNumParams; ++id) norm[id] = getParamNormalized(id);
    EngineParams ep = engineParamsFromNorm(norm);
    int n = ep.meterNum;
    int d = validDenominator(ep.meterDen) ? ep.meterDen : 4;
    hostValid_ = false;
    if (shared_) {
        const bool hv = shared_->hostMeterValid.load(std::memory_order_relaxed);
        hostValid_ = hv;
        if (ep.followHost && hv) {
            n = std::clamp(shared_->hostNum.load(std::memory_order_relaxed), 1, 32);
            const int hd = shared_->hostDen.load(std::memory_order_relaxed);
            d = validDenominator(hd) ? hd : 4;
        }
    }
    effNum_ = n;
    effDen_ = d;
    tpb_ = ticksPerBar(n, d);
    tpbBeat_ = ticksPerBeat(d);
}

void ModSeqController::syncTiming(bool sendToProcessor) {
    updateEffectiveMeter();
    double norm[kNumParams];
    for (ParamID id = 0; id < kNumParams; ++id) norm[id] = getParamNormalized(id);
    EngineParams ep = engineParamsFromNorm(norm);
    const int want = std::clamp(ep.loopMeasures * tpb_, 1, kMaxTicks);
    bool changed = false;
    if (want != session_.totalTicks) {
        remapSession(session_, want);
        changed = true;
    }
    if (changed) touchSession(sendToProcessor);
}

void ModSeqController::touchSession(bool sendToProcessor) {
    revision_.fetch_add(1, std::memory_order_relaxed);
    if (!sendToProcessor || !getPeer()) return;
    const std::vector<uint8_t> blob = serializeSession(session_);
    IMessage* msg = allocateMessage();
    if (!msg) return;
    msg->setMessageID(kSessionMessageID);
    if (IAttributeList* attrs = msg->getAttributes()) {
        attrs->setBinary("data", blob.data(), static_cast<uint32>(blob.size()));
    }
    sendMessage(msg);
    msg->release();
}

void ModSeqController::applyLoadedState(const HostState& hs, bool sendToProcessor) {
    loading_ = true;
    for (ParamID id = 0; id < kNumParams; ++id) {
        EditControllerEx1::setParamNormalized(id, std::clamp(hs.norm[id], 0.0, 1.0));
    }
    loading_ = false;
    session_ = hs.session;
    updateEffectiveMeter();
    double norm[kNumParams];
    for (ParamID id = 0; id < kNumParams; ++id) norm[id] = getParamNormalized(id);
    EngineParams ep = engineParamsFromNorm(norm);
    const int want = std::clamp(ep.loopMeasures * tpb_, 1, kMaxTicks);
    if (want != session_.totalTicks) remapSession(session_, want);
    if (sendToProcessor) touchSession(true);
    else revision_.fetch_add(1, std::memory_order_relaxed);
}

tresult PLUGIN_API ModSeqController::setComponentState(IBStream* state) {
    if (!state) return kInvalidArgument;
    HostState hs;
    if (readHostState(state, hs) != kResultTrue) return kResultFalse;
    applyLoadedState(hs, false);
    return kResultTrue;
}

tresult PLUGIN_API ModSeqController::getState(IBStream* state) {
    if (!state) return kInvalidArgument;
    HostState hs;
    for (ParamID id = 0; id < kNumParams; ++id) hs.norm[id] = getParamNormalized(id);
    hs.session = session_;
    return writeHostState(state, hs);
}

tresult PLUGIN_API ModSeqController::setState(IBStream* state) {
    if (!state) return kInvalidArgument;
    HostState hs;
    if (readHostState(state, hs) != kResultTrue) return kResultFalse;
    applyLoadedState(hs, false);
    return kResultTrue;
}

tresult PLUGIN_API ModSeqController::setParamNormalized(ParamID tag, ParamValue value) {
    if (loading_) return EditControllerEx1::setParamNormalized(tag, value);
    tresult r = EditControllerEx1::setParamNormalized(tag, value);
    if (tag < kNumParams && isTimingParam(tag)) {
        syncTiming(true);
        revision_.fetch_add(1, std::memory_order_relaxed);
    }
    return r;
}

void ModSeqController::editParam(ParamID id, double normalizedValue, bool continuous) {
    if (id >= kNumParams) return;
    normalizedValue = std::clamp(normalizedValue, 0.0, 1.0);
    if (continuous) beginEdit(id);
    setParamNormalized(id, normalizedValue);
    performEdit(id, normalizedValue);
    if (continuous) endEdit(id);
}

void ModSeqController::nudgeDiscrete(ParamID id, int delta) {
    if (id >= kNumParams) return;
    const auto& info = hostParamInfo(id);
    if (!info.discrete || info.steps <= 1) return;
    if (id == pMeterDen) {
        int idx = static_cast<int>(std::lround(getParamNormalized(id) * 4.0)) + delta;
        idx = std::clamp(idx, 0, 4);
        editParam(id, static_cast<double>(idx) / 4.0, true);
        return;
    }
    double plain = normalizedToPlain(id, getParamNormalized(id));
    const double step = (info.maxPlain - info.minPlain) / (info.steps - 1);
    plain = std::clamp(plain + delta * step, info.minPlain, info.maxPlain);
    editParam(id, plainToNormalized(id, plain), true);
}

tresult PLUGIN_API ModSeqController::getParamStringByValue(ParamID tag, ParamValue valueNormalized,
                                                           String128 string) {
    if (tag >= kNumParams) return kInvalidArgument;
    const std::string text = formatHostParam(tag, normalizedToPlain(tag, valueNormalized));
    UString(string, 128).fromAscii(text.c_str());
    return kResultTrue;
}

tresult PLUGIN_API ModSeqController::getParamValueByString(ParamID tag, TChar* string,
                                                           ParamValue& valueNormalized) {
    if (tag >= kNumParams) return kInvalidArgument;
    UString wrapper(string, -1);
    char ascii[128] = {};
    wrapper.toAscii(ascii, static_cast<int32>(sizeof(ascii)));
    std::string text(ascii);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.erase(text.begin());
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.pop_back();
    if (text.empty()) return kResultFalse;
    std::string lower = text;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (tag == pFollowHost) {
        if (lower == "host" || lower == "on" || lower == "follow") { valueNormalized = 1.0; return kResultTrue; }
        if (lower == "manual" || lower == "off") { valueNormalized = 0.0; return kResultTrue; }
    }
    if (tag == pLimiter) {
        if (lower == "open" || lower == "off" || lower == "bypass") { valueNormalized = 1.0; return kResultTrue; }
        if (lower == "0db" || lower == "0 db") {
            valueNormalized = 0.0;
            return kResultTrue;
        }
    }
    if (tag == pLoopMeasures && (lower == "one" || lower == "two" || lower == "three" || lower == "four")) {
        static const char* words[] = {"one", "two", "three", "four"};
        for (int i = 0; i < 4; ++i) {
            if (lower == words[i]) {
                valueNormalized = plainToNormalized(tag, static_cast<double>(i + 1));
                return kResultTrue;
            }
        }
    }
    char* end = nullptr;
    double value = std::strtod(text.c_str(), &end);
    if (end == text.c_str()) return kResultFalse;
    std::string suffix(end);
    for (auto& c : suffix) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (suffix.find("khz") != std::string::npos) value *= 1000.0;
    if (suffix.find('%') != std::string::npos) value /= 100.0;
    else if (isPercentParam(tag) && value > 1.0) value /= 100.0;
    valueNormalized = plainToNormalized(tag, value);
    return kResultTrue;
}

IPlugView* PLUGIN_API ModSeqController::createView(FIDString name) {
    if (name && std::strcmp(name, ViewType::kEditor) == 0) {
        return new ModSeqEditor(this);
    }
    return nullptr;
}

tresult PLUGIN_API ModSeqController::notify(IMessage* message) {
    if (!message) return kInvalidArgument;
    FIDString id = message->getMessageID();
    if (id && std::strcmp(id, kScopeMessageID) == 0) {
        IAttributeList* attrs = message->getAttributes();
        int64 ptr = 0;
        if (attrs && attrs->getInt("ptr", ptr) == kResultTrue) {
            shared_ = reinterpret_cast<EngineShared*>(static_cast<intptr_t>(ptr));
            pollShared();
        }
        return kResultTrue;
    }
    return EditControllerEx1::notify(message);
}

tresult PLUGIN_API ModSeqController::disconnect(IConnectionPoint* other) {
    shared_ = nullptr;
    return EditControllerEx1::disconnect(other);
}

void ModSeqController::requestScope() {
    if (getPeer()) sendMessageID(kScopeRequestID);
}

void ModSeqController::pollShared() {
    updateEffectiveMeter();
    double norm[kNumParams];
    for (ParamID id = 0; id < kNumParams; ++id) norm[id] = getParamNormalized(id);
    EngineParams ep = engineParamsFromNorm(norm);
    const int want = std::clamp(ep.loopMeasures * tpb_, 1, kMaxTicks);
    if (want != session_.totalTicks) {
        remapSession(session_, want);
        touchSession(true);
    }
}

bool ModSeqController::splitSlice(int lane, int tick) {
    if (lane < 0 || lane >= kNumLanes) return false;
    if (!splitLane(session_.lanes[static_cast<size_t>(lane)], tick)) return false;
    touchSession(true);
    return true;
}

bool ModSeqController::glueSlice(int lane, int sliceIndex) {
    if (lane < 0 || lane >= kNumLanes) return false;
    if (!glueLane(session_.lanes[static_cast<size_t>(lane)], sliceIndex)) return false;
    touchSession(true);
    return true;
}

bool ModSeqController::setSlicePalette(int lane, int sliceIndex, int paletteId) {
    if (lane < 0 || lane >= kNumLanes) return false;
    LaneDef& ld = session_.lanes[static_cast<size_t>(lane)];
    if (sliceIndex < 0 || sliceIndex >= ld.numSlices()) return false;
    paletteId = std::clamp(paletteId, 0, kNullPalette);
    if (ld.palette[static_cast<size_t>(sliceIndex)] == static_cast<uint8_t>(paletteId)) return false;
    ld.palette[static_cast<size_t>(sliceIndex)] = static_cast<uint8_t>(paletteId);
    touchSession(true);
    return true;
}

void ModSeqController::setPaletteShape(int paletteId, bool start, int shape) {
    if (paletteId < 0 || paletteId >= kNumPalette) return;
    shape = std::clamp(shape, 0, kNumShapes - 1);
    PaletteDef& d = session_.palette[static_cast<size_t>(paletteId)];
    if (start) d.startShape = shape; else d.endShape = shape;
    if (d.custom) {
        d.custom = false;
        d.reversed = false;
    }
    touchSession(true);
}

void ModSeqController::setPaletteMorph(int paletteId, float center) {
    if (paletteId < 0 || paletteId >= kNumPalette) return;
    center = std::clamp(center, 0.f, 1.f);
    PaletteDef& d = session_.palette[static_cast<size_t>(paletteId)];
    if (std::fabs(d.morphCenter - center) < 1e-4f) return;
    d.morphCenter = center;
    touchSession(true);
}

void ModSeqController::setPaletteCycles(int paletteId, float cycles) {
    if (paletteId < 0 || paletteId >= kNumPalette) return;
    cycles = std::clamp(cycles, kMinCycles, kMaxCycles);
    PaletteDef& d = session_.palette[static_cast<size_t>(paletteId)];
    if (std::fabs(d.cycles - cycles) < 1e-4f) return;
    d.cycles = cycles;
    touchSession(true);
}

void ModSeqController::togglePaletteReverse(int paletteId) {
    if (paletteId < 0 || paletteId >= kNumPalette) return;
    PaletteDef& d = session_.palette[static_cast<size_t>(paletteId)];
    if (d.custom) {
        std::reverse(d.customTable.begin() + 1, d.customTable.end());
    } else {
        d.reversed = !d.reversed;
    }
    touchSession(true);
}

void ModSeqController::beginPalettePencil(int paletteId) {
    if (paletteId < 0 || paletteId >= kNumPalette) return;
    PaletteDef& d = session_.palette[static_cast<size_t>(paletteId)];
    if (!d.custom) {
        d.customTable = effectivePaletteTable(d);
        d.custom = true;
        d.reversed = false;
        touchSession(false);
    }
}

bool ModSeqController::loadWavToPalette(int paletteId, const std::string& path) {
    if (paletteId < 0 || paletteId >= kNumPalette) return false;
    if (!loadPaletteFromWav(session_.palette[static_cast<size_t>(paletteId)], path)) return false;
    touchSession(true);
    return true;
}

} // namespace Vst
} // namespace Steinberg
