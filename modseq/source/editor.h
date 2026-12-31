#pragma once

#include "controller.h"

#include "public.sdk/source/vst/vstguieditor.h"

namespace Steinberg {
namespace Vst {

namespace modsequi {
class UiState;
}

class ModSeqEditor : public VSTGUIEditor {
public:
    explicit ModSeqEditor(ModSeqController* controller);
    ~ModSeqEditor() override;

    bool PLUGIN_API open(void* parent, const VSTGUI::PlatformType& platformType) override;
    void PLUGIN_API close() override;
    VSTGUI::CMessageResult notify(VSTGUI::CBaseObject* sender, const char* message) override;

private:
    void buildUI();

    ModSeqController* modController_ = nullptr;
    modsequi::UiState* ui_ = nullptr;
};

} // namespace Vst
} // namespace Steinberg
