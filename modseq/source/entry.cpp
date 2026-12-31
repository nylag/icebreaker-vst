#include "controller.h"
#include "pluginids.h"
#include "processor.h"

#include "public.sdk/source/main/pluginfactory.h"

#define stringPluginName "ICE BREAKER"
#define stringCompanyName "DualMorph Audio"
#define stringCompanyWeb "https://allhousemusic.com"
#define stringCompanyEmail "mailto:developer@example.com"
#define FULL_VERSION_STR "0.2.0"

BEGIN_FACTORY_DEF(stringCompanyName, stringCompanyWeb, stringCompanyEmail)

DEF_CLASS2(INLINE_UID_FROM_FUID(Steinberg::Vst::ModSeqProcessorUID),
           Steinberg::PClassInfo::kManyInstances,
           kVstAudioEffectClass,
           stringPluginName,
           Steinberg::Vst::kDistributable,
           ModSeqCategory,
           FULL_VERSION_STR,
           kVstVersionString,
           Steinberg::Vst::ModSeqProcessor::createInstance)

DEF_CLASS2(INLINE_UID_FROM_FUID(Steinberg::Vst::ModSeqControllerUID),
           Steinberg::PClassInfo::kManyInstances,
           kVstComponentControllerClass,
           stringPluginName " Controller",
           0,
           "",
           FULL_VERSION_STR,
           kVstVersionString,
           Steinberg::Vst::ModSeqController::createInstance)

END_FACTORY
