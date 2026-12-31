#include "editor.h"

#include "vstgui/lib/cdrawcontext.h"
#include "vstgui/lib/cfileselector.h"
#include "vstgui/lib/cfont.h"
#include "vstgui/lib/cframe.h"
#include "vstgui/lib/dragging.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace Steinberg {
namespace Vst {

using namespace VSTGUI;
using namespace modseq;

namespace modsequi {

// ---------------------------------------------------------------------------
// Layout constants
// ---------------------------------------------------------------------------
constexpr CCoord kEditorW = 1240.f;
constexpr CCoord kEditorH = 860.f;

// Row 1 (scope) is the top of the window. Rows 2..5 share its exact plot x range so every
// beat/bar grid line runs straight down through all five rows.
constexpr CCoord kScopeX = 16.f;
constexpr CCoord kScopeY = 10.f;
constexpr CCoord kScopeW = 998.f;
constexpr CCoord kScopeH = 80.f;

constexpr CCoord kRightX = 1020.f;
constexpr CCoord kRightW = 204.f;

constexpr CCoord kTrackX = kScopeX + 1.f;           // 17: same as ScopeView's plot.left
constexpr CCoord kTrackR = kScopeX + kScopeW - 1.f; // 1013: same as ScopeView's plot.right
constexpr CCoord kTrackW = kTrackR - kTrackX;       // 996
constexpr CCoord kLaneTop = 98.f;
constexpr CCoord kLaneH = 58.f;
constexpr CCoord kLaneStep = 64.f;

constexpr CCoord kPaletteHeaderY = 356.f;
constexpr CCoord kPaletteX = 16.f;
constexpr CCoord kPaletteTop = 380.f;
constexpr CCoord kCellW = 147.f;
constexpr CCoord kCellGapX = 4.f;
constexpr CCoord kCellGapY = 4.f;

// Cell internal vertical layout.
constexpr CCoord kWaveTop = 3.f;
constexpr CCoord kWaveH = 88.f;
constexpr CCoord kShapeTop = 95.f;
constexpr CCoord kShapeH = 19.f;
constexpr CCoord kShapeGap = 3.f;
constexpr CCoord kSpeedTop = 140.f;   // 1x 2x 3x 4x + tiny speed knob
constexpr CCoord kSpeedH = 18.f;
constexpr CCoord kCtrlTop = 162.f;
constexpr CCoord kCtrlH = 16.f;
constexpr CCoord kFooterTop = 182.f;
constexpr CCoord kFooterH = 18.f;
constexpr CCoord kCellH = 203.f;

constexpr CCoord kNullTop = kPaletteTop + 2.f * (kCellH + kCellGapY) + 2.f; // 752
constexpr CCoord kNullW = 122.f;
constexpr CCoord kNullH = 48.f;
constexpr CCoord kBottomY = kNullTop + kNullH; // 800

constexpr CCoord kCreditX = 972.f;
constexpr CCoord kCreditW = (kPaletteX + 1208.f) - kCreditX; // 252: stays inside the palette view
constexpr CCoord kHelpRight = kCreditX - 8.f;

constexpr float kPi = 3.14159265358979323846f;

// Neutral charcoal canvas: a blue-black background shifts perception of the cool
// palette colours and makes them blend together, so the canvas stays neutral grey.
const CColor kBackground(20, 21, 24);
const CColor kPanel(24, 30, 40);
const CColor kPanel2(30, 37, 49);
const CColor kBorder(48, 60, 78);
const CColor kBorderSoft(36, 45, 60);
const CColor kText(232, 238, 246);
const CColor kDim(140, 154, 174);
const CColor kAccent(84, 208, 232);
const CColor kWhite(245, 248, 252);

SharedPointer<CFontDesc> fontTitle = VSTGUI::owned(new CFontDesc("Segoe UI", 18, kBoldFace));
SharedPointer<CFontDesc> fontSection = VSTGUI::owned(new CFontDesc("Segoe UI", 10, kBoldFace));
SharedPointer<CFontDesc> fontLabel = VSTGUI::owned(new CFontDesc("Segoe UI", 9));
SharedPointer<CFontDesc> fontBold = VSTGUI::owned(new CFontDesc("Segoe UI", 9, kBoldFace));
SharedPointer<CFontDesc> fontSmall = VSTGUI::owned(new CFontDesc("Segoe UI", 8));
SharedPointer<CFontDesc> fontTiny = VSTGUI::owned(new CFontDesc("Segoe UI", 7));
SharedPointer<CFontDesc> fontTinyBold = VSTGUI::owned(new CFontDesc("Segoe UI", 7, kBoldFace));
SharedPointer<CFontDesc> fontCredit = VSTGUI::owned(new CFontDesc("Segoe UI", 12, kBoldFace));

inline CColor withAlpha(const RGB& c, uint8_t a) { return CColor(c.r, c.g, c.b, a); }
inline CColor mixColor(const CColor& a, const CColor& b, float t) {
    t = std::clamp(t, 0.f, 1.f);
    return CColor(static_cast<uint8_t>(a.red + (b.red - a.red) * t),
                  static_cast<uint8_t>(a.green + (b.green - a.green) * t),
                  static_cast<uint8_t>(a.blue + (b.blue - a.blue) * t),
                  static_cast<uint8_t>(a.alpha + (b.alpha - a.alpha) * t));
}

// Readable UI accent derived from a palette colour. Dark palette entries are
// brightened in linear RGB (scaling luminance, preserving hue and saturation) just
// enough to stand out on the dark editor background; brighter entries are returned
// unchanged. Used only for borders, badges and selection highlights - cell fills and
// lane strips still use the exact palette colour.
RGB paletteAccent(int id) {
    const RGB& c = paletteColor(id);
    auto toLinear = [](float v) {
        v /= 255.f;
        return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    };
    auto toSrgb = [](float v) -> uint8_t {
        v = std::clamp(v, 0.f, 1.f);
        const float s = v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.f / 2.4f) - 0.055f;
        return static_cast<uint8_t>(std::lround(std::clamp(s, 0.f, 1.f) * 255.f));
    };
    const float r = toLinear(static_cast<float>(c.r));
    const float g = toLinear(static_cast<float>(c.g));
    const float b = toLinear(static_cast<float>(c.b));
    const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    constexpr float kMinLum = 0.22f; // ~4.4:1 contrast against the editor background
    if (lum >= kMinLum) return c;
    float k = kMinLum / std::max(lum, 1e-5f);
    const float peak = std::max({r, g, b}) * k;
    if (peak > 1.f) k /= peak;
    return RGB{toSrgb(r * k), toSrgb(g * k), toSrgb(b * k)};
}

void strokePoly(CDrawContext* ctx, const std::vector<CPoint>& pts, const CColor& color, CCoord width) {
    if (pts.size() < 2) return;
    ctx->setFrameColor(color);
    ctx->setLineWidth(width);
    for (size_t i = 1; i < pts.size(); ++i) ctx->drawLine(pts[i - 1], pts[i]);
}

// Defined near the background view; opens the credit link in the default browser.
void openCreditUrl();

CCoord laneTop(int lane) { return kLaneTop + lane * kLaneStep; }
ParamID laneExtraParam(int lane) { return static_cast<ParamID>(pAmpShift + lane); }
const char* laneName(int lane) {
    switch (lane) {
        case kLaneAmp: return "AMP";
        case kLaneFilter: return "FILTER";
        case kLaneFold: return "DISTORT";
        default: return "PITCH";
    }
}
const char* laneSub(int lane) {
    switch (lane) {
        case kLaneAmp: return "amplitude";
        case kLaneFilter: return "filter";
        case kLaneFold: return "wavefolder";
        default: return "pitch shift";
    }
}

CCoord cellLeft(int p) { return kPaletteX + (p % 8) * (kCellW + kCellGapX); }
CCoord cellTop(int p) { return kPaletteTop + (p / 8) * (kCellH + kCellGapY); }
CRect waveRect(int p) {
    const CCoord l = cellLeft(p), t = cellTop(p);
    return CRect(l + 3, t + kWaveTop, l + kCellW - 3, t + kWaveTop + kWaveH);
}
CRect shapeButtonRect(int p, bool startRow, int i) {
    const CCoord l = cellLeft(p), t = cellTop(p);
    const CCoord inner = kCellW - 6.f;
    const CCoord x0 = l + 3 + inner * i / 5.f;
    const CCoord x1 = l + 3 + inner * (i + 1) / 5.f - 2.f;
    const CCoord y = t + kShapeTop + (startRow ? 0.f : kShapeH + kShapeGap);
    return CRect(x0, y, x1, y + kShapeH);
}
CRect reverseRect(int p) {
    const CCoord l = cellLeft(p), t = cellTop(p);
    return CRect(l + 3, t + kCtrlTop, l + 21, t + kCtrlTop + kCtrlH);
}
CRect pencilRect(int p) {
    const CCoord l = cellLeft(p), t = cellTop(p);
    return CRect(l + kCellW - 21, t + kCtrlTop, l + kCellW - 3, t + kCtrlTop + kCtrlH);
}
CRect sliderRect(int p) {
    const CCoord l = cellLeft(p), t = cellTop(p);
    return CRect(l + 23, t + kCtrlTop, l + kCellW - 23, t + kCtrlTop + kCtrlH);
}
// Palette speed row (between the shape buttons and the reverse/morph/pencil row).
// Five equal slots: 1x, 2x, 3x, 4x and the tiny unlabeled variable-speed knob.
CRect speedSlotRect(int p, int slot) {
    const CCoord l = cellLeft(p), t = cellTop(p);
    const CCoord inner = kCellW - 6.f;
    constexpr CCoord gap = 3.f;
    const CCoord w = (inner - 4.f * gap) / 5.f;
    const CCoord x = l + 3.f + slot * (w + gap);
    return CRect(x, t + kSpeedTop, x + w, t + kSpeedTop + kSpeedH);
}
CRect speedButtonRect(int p, int index) { return speedSlotRect(p, index); }
CRect speedKnobRect(int p) { return speedSlotRect(p, 4); }
// Footer strip under each colour: split horizontally into the drag handle (left) and the
// per-cell randomize button (right). The drag handle is the ONLY place a colour can be dragged from.
CRect footerRect(int p) {
    const CCoord l = cellLeft(p), t = cellTop(p);
    return CRect(l + 3, t + kFooterTop, l + kCellW - 3, t + kFooterTop + kFooterH);
}
CCoord footerSplitX(int p) {
    const CRect f = footerRect(p);
    return f.left + f.getWidth() * 0.60f;
}
CRect dragHandleRect(int p) {
    const CRect f = footerRect(p);
    return CRect(f.left, f.top, footerSplitX(p), f.bottom);
}
CRect randomizeRect(int p) {
    const CRect f = footerRect(p);
    return CRect(footerSplitX(p), f.top, f.right, f.bottom);
}
CRect nullRect() { return CRect(kPaletteX, kNullTop, kPaletteX + kNullW, kNullTop + kNullH); }
CCoord shapeSpanX(int p, bool startRow) { return shapeButtonRect(p, startRow, 0).left; }
CCoord shapeSpanW(int p) {
    const CCoord inner = kCellW - 6.f;
    return inner / 5.f;
}

// ---------------------------------------------------------------------------
// UiState
// ---------------------------------------------------------------------------
class KnobControl;
class ShiftSlider;
class CyclerControl;
class VerticalSlider;
class ScopeView;
class VuMeterView;
class LaneRowView;
class PalettePanel;

class UiState {
public:
    explicit UiState(ModSeqController* c);

    void tick();
    void ensureTables();
    void rebuildTables();
    void repaintAll();

    bool findSliceAt(CPoint pos, int& lane, int& slice) const;
    bool findPaletteCellAt(CPoint pos, int& palette) const;
    bool handleFileDrop(CPoint pos, const std::string& path);

    void setDragPalette(int palette) { dragPalette_ = palette; }
    void setDropTarget(int lane, int slice) { dropLane_ = lane; dropSlice_ = slice; }
    void clearDropTarget() { dropLane_ = dropSlice_ = -1; }
    int dropLane() const { return dropLane_; }
    int dropSlice() const { return dropSlice_; }

    ModSeqController* ctrl = nullptr;
    std::array<std::array<float, kTableSize>, kNumPalette> tables;
    uint32_t tablesRev = 0;

    std::vector<KnobControl*> knobs;
    std::vector<ShiftSlider*> sliders;
    std::vector<CyclerControl*> cyclers;
    std::vector<VerticalSlider*> vSliders;
    ScopeView* scope = nullptr;
    VuMeterView* meter = nullptr;
    PalettePanel* palette = nullptr;
    std::vector<LaneRowView*> lanes;

    int dragPalette_ = -1;
    int dropLane_ = -1;
    int dropSlice_ = -1;
};

// ---------------------------------------------------------------------------
// Controls
// ---------------------------------------------------------------------------
class KnobControl : public CControl {
public:
    KnobControl(const CRect& size, ModSeqController* ctrl, ParamID id,
                const std::string& label, const std::string& functionLabel, CColor accent)
    : CControl(size, nullptr, static_cast<int32_t>(id))
    , ctrl_(ctrl), id_(id), label_(label), functionLabel_(functionLabel), accent_(accent) {
        setMin(0.f);
        setMax(1.f);
        setValue(static_cast<float>(ctrl_->norm(id_)));
    }
    CLASS_METHODS_NOCOPY(KnobControl, CControl)

    void draw(CDrawContext* context) override {
        const CRect r = getViewSize();
        context->setFillColor(CColor(22, 28, 38));
        context->drawRect(r, kDrawFilled);
        context->setFrameColor(kBorderSoft);
        context->setLineWidth(1.f);
        context->drawRect(r, kDrawStroked);

        const CCoord cx = r.left + 18;
        const CCoord cy = r.top + 17;
        const CCoord radius = 11;
        context->setFrameColor(CColor(56, 68, 88));
        context->setLineWidth(3.f);
        context->drawEllipse(CRect(cx - radius, cy - radius, cx + radius, cy + radius), kDrawStroked);
        const float t = std::clamp(static_cast<float>(getValue()), 0.f, 1.f);
        // 270-degree arc with 24 segments.
        context->setFrameColor(accent_);
        context->setLineWidth(3.f);
        const float a0 = 135.f, a1 = 135.f + 270.f * t;
        CPoint prev;
        for (int i = 0; i <= 24; ++i) {
            const float a = (a0 + (a1 - a0) * i / 24.f) * kPi / 180.f;
            const CPoint p(cx + radius * std::cos(a), cy + radius * std::sin(a));
            if (i > 0 && t > 0.01f) context->drawLine(prev, p);
            prev = p;
        }
        const float ta = (135.f + 270.f * t) * kPi / 180.f;
        context->setLineWidth(2.f);
        context->setFrameColor(kText);
        context->drawLine(CPoint(cx + radius * 0.25f * std::cos(ta), cy + radius * 0.25f * std::sin(ta)),
                          CPoint(cx + radius * 0.85f * std::cos(ta), cy + radius * 0.85f * std::sin(ta)));

        context->setFont(fontTinyBold);
        context->setFontColor(kDim);
        context->drawString(label_.c_str(), CRect(r.left + 34, r.top + 5, r.right - 2, r.top + 17), kLeftText);
        context->setFont(fontBold);
        context->setFontColor(kText);
        const std::string valueText = formatHostParam(id_, normalizedToPlain(id_, t));
        context->drawString(valueText.c_str(), CRect(r.left + 34, r.top + 16, r.right - 70, r.top + 30), kLeftText);

        // Function name to the right of the knob (AMP / FILTER / DISTORT / PITCH).
        context->setFont(fontBold);
        context->setFontColor(accent_);
        context->drawString(functionLabel_.c_str(), CRect(r.right - 70, r.top, r.right - 6, r.bottom), kRightText);

        if (isEditing()) {
            context->setFrameColor(accent_);
            context->setLineWidth(1.f);
            context->drawRect(r, kDrawStroked);
        }
    }

    void onMouseDownEvent(MouseDownEvent& event) override {
        if (event.buttonState.isLeft()) {
            if (!isEditing()) beginEdit();
            dragStartY_ = event.mousePosition.y;
            dragStartValue_ = getValue();
            event.consumed = true;
        } else if (event.buttonState.isRight()) {
            resetToDefault();
            event.consumed = true;
        }
    }
    void onMouseMoveEvent(MouseMoveEvent& event) override {
        if (isEditing() && event.buttonState.has(MouseButton::Left)) {
            const CCoord sensitivity = event.modifiers.is(ModifierKey::Shift) ? 600.f : 140.f;
            const float delta = static_cast<float>((dragStartY_ - event.mousePosition.y) / sensitivity);
            setValue(std::clamp(dragStartValue_ + delta, 0.f, 1.f));
            valueChanged();
            invalid();
            event.consumed = true;
        }
    }
    void onMouseUpEvent(MouseUpEvent& event) override {
        if (isEditing()) { endEdit(); event.consumed = true; }
    }
    void onMouseCancelEvent(MouseCancelEvent& event) override {
        if (isEditing()) {
            setValue(dragStartValue_);
            valueChanged();
            endEdit();
            event.consumed = true;
        }
    }
    void onMouseWheelEvent(MouseWheelEvent& event) override {
        const float nv = std::clamp(static_cast<float>(getValue()) + static_cast<float>(event.deltaY) * 0.02f, 0.f, 1.f);
        ctrl_->editParam(id_, nv, true);
        setValue(nv);
        invalid();
        event.consumed = true;
    }
    void beginEdit() override { CControl::beginEdit(); if (ctrl_) ctrl_->beginEdit(id_); }
    void endEdit() override { if (ctrl_) ctrl_->endEdit(id_); CControl::endEdit(); }
    void valueChanged() override {
        if (ctrl_) {
            const double v = getValue();
            ctrl_->setParamNormalized(id_, v);
            ctrl_->performEdit(id_, v);
        }
    }
    void resetToDefault() {
        const double def = plainToNormalized(id_, hostParamInfo(id_).defaultPlain);
        ctrl_->editParam(id_, def, true);
        setValue(static_cast<float>(def));
        invalid();
    }
    void syncFromController() {
        if (!ctrl_ || isEditing()) return;
        const float nv = static_cast<float>(ctrl_->norm(id_));
        if (std::fabs(nv - getValue()) > 1e-5f) {
            setValue(nv);
            setDirty(true);
        }
    }

private:
    ModSeqController* ctrl_;
    ParamID id_;
    std::string label_;
    std::string functionLabel_;
    CColor accent_;
    CCoord dragStartY_ = 0.f;
    float dragStartValue_ = 0.f;
};

class ShiftSlider : public CControl {
public:
    ShiftSlider(const CRect& size, ModSeqController* ctrl, ParamID id)
    : CControl(size, nullptr, static_cast<int32_t>(id)), ctrl_(ctrl), id_(id) {
        setMin(0.f);
        setMax(1.f);
        setValue(static_cast<float>(ctrl_->norm(id_)));
    }
    CLASS_METHODS_NOCOPY(ShiftSlider, CControl)

    CRect trackRect() const {
        const CRect r = getViewSize();
        return CRect(r.left + 54, r.top + 3, r.right - 34, r.bottom - 3);
    }

    void draw(CDrawContext* context) override {
        const CRect r = getViewSize();
        context->setFillColor(CColor(19, 25, 34));
        context->drawRect(r, kDrawFilled);
        context->setFrameColor(kBorderSoft);
        context->setLineWidth(1.f);
        context->drawRect(r, kDrawStroked);

        context->setFont(fontTiny);
        context->setFontColor(kDim);
        context->drawString("START SHIFT", CRect(r.left + 3, r.top, r.left + 54, r.bottom), kLeftText);

        const CRect tr = trackRect();
        const CCoord midY = (tr.top + tr.bottom) * 0.5f;
        context->setFillColor(CColor(48, 60, 78));
        context->drawRect(CRect(tr.left, midY - 2, tr.right, midY + 2), kDrawFilled);
        const float t = std::clamp(static_cast<float>(getValue()), 0.f, 1.f);
        const CCoord tx = tr.left + (tr.right - tr.left) * t;
        context->setFillColor(kAccent);
        context->drawRect(CRect(tr.left, midY - 2, tx, midY + 2), kDrawFilled);
        context->setFillColor(kWhite);
        context->drawRect(CRect(tx - 3, tr.top, tx + 3, tr.bottom), kDrawFilled);

        char buf[16];
        std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(std::lround(t * 100.f)));
        context->setFont(fontBold);
        context->setFontColor(kText);
        context->drawString(buf, CRect(tr.right + 2, r.top, r.right - 2, r.bottom), kRightText);
        if (isEditing()) {
            context->setFrameColor(kAccent);
            context->setLineWidth(1.f);
            context->drawRect(r, kDrawStroked);
        }
    }

    void onMouseDownEvent(MouseDownEvent& event) override {
        if (event.buttonState.isRight()) {
            ctrl_->editParam(id_, 0.0, true);
            setValue(0.f);
            invalid();
            event.consumed = true;
            return;
        }
        if (event.buttonState.isLeft()) {
            if (!isEditing()) beginEdit();
            applyX(event.mousePosition.x);
            event.consumed = true;
        }
    }
    void onMouseMoveEvent(MouseMoveEvent& event) override {
        if (isEditing() && event.buttonState.has(MouseButton::Left)) {
            applyX(event.mousePosition.x);
            event.consumed = true;
        }
    }
    void onMouseUpEvent(MouseUpEvent& event) override {
        if (isEditing()) { endEdit(); event.consumed = true; }
    }
    void onMouseCancelEvent(MouseCancelEvent& event) override {
        if (isEditing()) { endEdit(); event.consumed = true; }
    }
    void onMouseWheelEvent(MouseWheelEvent& event) override {
        const float nv = std::clamp(static_cast<float>(getValue()) + static_cast<float>(event.deltaY) * 0.01f, 0.f, 1.f);
        ctrl_->editParam(id_, nv, true);
        setValue(nv);
        invalid();
        event.consumed = true;
    }
    void beginEdit() override { CControl::beginEdit(); if (ctrl_) ctrl_->beginEdit(id_); }
    void endEdit() override { if (ctrl_) ctrl_->endEdit(id_); CControl::endEdit(); }
    void valueChanged() override {
        if (ctrl_) {
            const double v = getValue();
            ctrl_->setParamNormalized(id_, v);
            ctrl_->performEdit(id_, v);
        }
    }
    void syncFromController() {
        if (!ctrl_ || isEditing()) return;
        const float nv = static_cast<float>(ctrl_->norm(id_));
        if (std::fabs(nv - getValue()) > 1e-5f) {
            setValue(nv);
            setDirty(true);
        }
    }

private:
    void applyX(CCoord x) {
        const CRect tr = trackRect();
        const float t = std::clamp(static_cast<float>((x - tr.left) / std::max(1.f, static_cast<float>(tr.getWidth()))), 0.f, 1.f);
        setValue(t);
        valueChanged();
        invalid();
    }
    ModSeqController* ctrl_;
    ParamID id_;
};

// Narrow vertical slider (top = maximum / 100%, bottom = minimum / 0%). Used for the
// master dry/wet and peak limiter controls to the right of row 1.
class VerticalSlider : public CControl {
public:
    VerticalSlider(const CRect& size, ModSeqController* ctrl, ParamID id,
                   const std::string& label, CColor topColor, CColor bottomColor)
    : CControl(size, nullptr, static_cast<int32_t>(id))
    , ctrl_(ctrl), id_(id), label_(label), topColor_(topColor), bottomColor_(bottomColor) {
        setMin(0.f);
        setMax(1.f);
        setValue(static_cast<float>(ctrl_->norm(id_)));
    }
    CLASS_METHODS_NOCOPY(VerticalSlider, CControl)

    CRect trackRect() const {
        const CRect r = getViewSize();
        return CRect(r.left + 9, r.top + 13, r.right - 9, r.bottom - 14);
    }

    void draw(CDrawContext* context) override {
        const CRect r = getViewSize();
        context->setFillColor(CColor(22, 28, 38));
        context->drawRect(r, kDrawFilled);
        context->setFrameColor(kBorderSoft);
        context->setLineWidth(1.f);
        context->drawRect(r, kDrawStroked);

        context->setFont(fontTinyBold);
        context->setFontColor(kDim);
        context->drawString(label_.c_str(), CRect(r.left + 1, r.top + 1, r.right - 1, r.top + 11), kCenterText);

        const CRect tr = trackRect();
        context->setFillColor(CColor(10, 14, 20));
        context->drawRect(tr, kDrawFilled);
        context->setFrameColor(CColor(40, 50, 64));
        context->setLineWidth(1.f);
        context->drawRect(tr, kDrawStroked);

        const float t = std::clamp(static_cast<float>(getValue()), 0.f, 1.f);
        const CCoord thumbY = tr.bottom - (tr.bottom - tr.top) * t;
        const CColor fillCol = mixColor(bottomColor_, topColor_, t);
        if (thumbY < tr.bottom - 1.f) {
            context->setFillColor(fillCol);
            context->drawRect(CRect(tr.left + 1, thumbY, tr.right - 1, tr.bottom - 1), kDrawFilled);
        }
        // Thumb
        context->setFillColor(kWhite);
        context->drawRect(CRect(r.left + 4, thumbY - 2.f, r.right - 4, thumbY + 2.f), kDrawFilled);
        context->setFrameColor(CColor(12, 18, 26));
        context->setLineWidth(1.f);
        context->drawRect(CRect(r.left + 4, thumbY - 2.f, r.right - 4, thumbY + 2.f), kDrawStroked);

        const std::string value = formatHostParam(id_, normalizedToPlain(id_, t));
        context->setFont(fontTiny);
        context->setFontColor(kText);
        context->drawString(value.c_str(), CRect(r.left + 1, r.bottom - 12, r.right - 1, r.bottom - 1), kCenterText);

        if (isEditing()) {
            context->setFrameColor(topColor_);
            context->setLineWidth(1.f);
            context->drawRect(r, kDrawStroked);
        }
    }

    void onMouseDownEvent(MouseDownEvent& event) override {
        if (event.buttonState.isRight()) {
            resetToDefault();
            event.consumed = true;
            return;
        }
        if (event.buttonState.isLeft()) {
            if (!isEditing()) beginEdit();
            dragStartValue_ = getValue();
            setFromY(event.mousePosition.y);
            event.consumed = true;
        }
    }
    void onMouseMoveEvent(MouseMoveEvent& event) override {
        if (isEditing() && event.buttonState.has(MouseButton::Left)) {
            setFromY(event.mousePosition.y);
            event.consumed = true;
        }
    }
    void onMouseUpEvent(MouseUpEvent& event) override {
        if (isEditing()) { endEdit(); event.consumed = true; }
    }
    void onMouseCancelEvent(MouseCancelEvent& event) override {
        if (isEditing()) {
            setValue(dragStartValue_);
            valueChanged();
            endEdit();
            event.consumed = true;
        }
    }
    void onMouseWheelEvent(MouseWheelEvent& event) override {
        const float nv = std::clamp(static_cast<float>(getValue()) + static_cast<float>(event.deltaY) * 0.02f, 0.f, 1.f);
        ctrl_->editParam(id_, nv, true);
        setValue(nv);
        invalid();
        event.consumed = true;
    }
    void beginEdit() override { CControl::beginEdit(); if (ctrl_) ctrl_->beginEdit(id_); }
    void endEdit() override { if (ctrl_) ctrl_->endEdit(id_); CControl::endEdit(); }
    void valueChanged() override {
        if (ctrl_) {
            const double v = getValue();
            ctrl_->setParamNormalized(id_, v);
            ctrl_->performEdit(id_, v);
        }
    }
    void resetToDefault() {
        const double def = plainToNormalized(id_, hostParamInfo(id_).defaultPlain);
        ctrl_->editParam(id_, def, true);
        setValue(static_cast<float>(def));
        invalid();
    }
    void syncFromController() {
        if (!ctrl_ || isEditing()) return;
        const float nv = static_cast<float>(ctrl_->norm(id_));
        if (std::fabs(nv - getValue()) > 1e-5f) {
            setValue(nv);
            setDirty(true);
        }
    }

private:
    void setFromY(CCoord y) {
        const CRect tr = trackRect();
        const float t = std::clamp(static_cast<float>((tr.bottom - y) / std::max(1.f, static_cast<float>(tr.getHeight()))), 0.f, 1.f);
        setValue(t);
        valueChanged();
        invalid();
    }
    ModSeqController* ctrl_;
    ParamID id_;
    std::string label_;
    CColor topColor_;
    CColor bottomColor_;
    float dragStartValue_ = 0.f;
};

class CyclerControl : public CControl {
public:
    CyclerControl(const CRect& size, ModSeqController* ctrl, ParamID id, const std::string& label)
    : CControl(size, nullptr, static_cast<int32_t>(id)), ctrl_(ctrl), id_(id), label_(label) {
        setMin(0.f);
        setMax(1.f);
        setValue(static_cast<float>(ctrl_->norm(id_)));
    }
    CLASS_METHODS_NOCOPY(CyclerControl, CControl)

    bool dimmed() const {
        if (!ctrl_) return false;
        const bool follow = ctrl_->norm(pFollowHost) > 0.5;
        return follow && (id_ == pMeterNum || id_ == pMeterDen);
    }

    void draw(CDrawContext* context) override {
        const CRect r = getViewSize();
        context->setFillColor(CColor(22, 28, 38));
        context->drawRect(r, kDrawFilled);
        context->setFrameColor(kBorderSoft);
        context->setLineWidth(1.f);
        context->drawRect(r, kDrawStroked);
        const bool dim = dimmed();
        context->setFont(fontTinyBold);
        context->setFontColor(dim ? CColor(84, 96, 114) : kDim);
        context->drawString(label_.c_str(), CRect(r.left + 5, r.top, r.left + 42, r.bottom), kLeftText);
        const std::string value = formatHostParam(id_, normalizedToPlain(id_, getValue()));
        context->setFont(fontBold);
        context->setFontColor(dim ? CColor(110, 122, 142) : kText);
        context->drawString(("< " + value + " >").c_str(),
                            CRect(r.left + 40, r.top, r.right - 3, r.bottom), kCenterText);
    }

    void step(int dir) { ctrl_->nudgeDiscrete(id_, dir); }

    void onMouseDownEvent(MouseDownEvent& event) override {
        if (!event.buttonState.isLeft()) return;
        const CRect r = getViewSize();
        // The value is centred between left+40 and right-3: left half decrements, right half increments.
        const CCoord mid = (r.left + 40 + r.right - 3) * 0.5f;
        const bool dec = event.mousePosition.x < mid;
        step(dec ? -1 : 1);
        setValue(static_cast<float>(ctrl_->norm(id_)));
        invalid();
        event.consumed = true;
    }
    void onMouseWheelEvent(MouseWheelEvent& event) override {
        const int dir = event.deltaY > 0.f ? 1 : -1;
        step(dir);
        setValue(static_cast<float>(ctrl_->norm(id_)));
        invalid();
        event.consumed = true;
    }
    void syncFromController() {
        if (!ctrl_) return;
        const float nv = static_cast<float>(ctrl_->norm(id_));
        if (std::fabs(nv - getValue()) > 1e-5f) {
            setValue(nv);
            setDirty(true);
        }
    }

private:
    ModSeqController* ctrl_;
    ParamID id_;
    std::string label_;
};

// ---------------------------------------------------------------------------
// Scope (Row 1): live amp gain
// ---------------------------------------------------------------------------
class ScopeView : public CView {
public:
    ScopeView(const CRect& size, UiState* ui) : CView(size), ui_(ui) {}
    CLASS_METHODS_NOCOPY(ScopeView, CView)

    void draw(CDrawContext* context) override {
        UiState& ui = *ui_;
        ModSeqController* ctrl = ui.ctrl;
        const CRect r = getViewSize();
        context->setFillColor(CColor(10, 14, 20));
        context->drawRect(r, kDrawFilled);
        context->setFrameColor(kBorder);
        context->setLineWidth(1.f);
        context->drawRect(r, kDrawStroked);

        const int total = std::max(1, ctrl->totalTicks());
        const int tpbBeat = std::max(1, ctrl->effectiveTicksPerBeat());
        const int tpbBar = std::max(1, ctrl->effectiveTicksPerBar());
        const CRect plot(r.left + 1, r.top + 15, r.right - 1, r.bottom - 1);

        // Grid
        for (int tick = 0; tick <= total; tick += tpbBeat) {
            const CCoord x = plot.left + plot.getWidth() * static_cast<float>(tick) / total;
            context->setFrameColor(tick % tpbBar == 0 ? CColor(40, 52, 68) : CColor(26, 35, 48));
            context->setLineWidth(1.f);
            context->drawLine(CPoint(x, plot.top), CPoint(x, plot.bottom));
        }
        for (int i = 0; i <= 4; ++i) {
            const CCoord y = plot.bottom - (plot.bottom - plot.top) * i / 4.f;
            context->setFrameColor(i == 0 || i == 4 ? CColor(38, 50, 66) : CColor(24, 33, 46));
            context->setLineWidth(1.f);
            context->drawLine(CPoint(plot.left, y), CPoint(plot.right, y));
        }

        EngineShared* sh = ctrl->shared();
        std::vector<CPoint> curve;
        const int pts = 512;
        bool live = false;
        float liveProgress = -1.f;
        if (sh) {
            const float progress = std::clamp(sh->progress.load(std::memory_order_relaxed), 0.f, 1.f);
            for (int i = 0; i <= pts; ++i) {
                const float f = static_cast<float>(i) / pts;
                if (f > progress + 0.002f) break;
                const float g = std::clamp(sh->scope[std::min(i, EngineShared::kScopeSize - 1)].load(std::memory_order_relaxed), 0.f, 1.15f);
                const CCoord x = plot.left + plot.getWidth() * f;
                const CCoord y = plot.bottom - plot.getHeight() * (g / 1.1f);
                curve.emplace_back(x, y);
            }
            live = progress > 0.001f;
            liveProgress = progress;
            if (!live) curve.clear();
        }
        if (!live) {
            // Preview computed from the session model (no live link yet, or the host is not running audio).
            curve.clear();
            ui.ensureTables();
            const LaneDef& lane = ctrl->session().lanes[kLaneAmp];
            const float wet = static_cast<float>(normalizedToPlain(pAmpWet, ctrl->norm(pAmpWet)));
            const float shift = static_cast<float>(normalizedToPlain(pAmpShift, ctrl->norm(pAmpShift)));
            for (int i = 0; i <= pts; ++i) {
                const float f = static_cast<float>(i) / pts;
                const double tick = f * total;
                const int si = sliceAtTick(lane, tick);
                float g = 1.f;
                if (si >= 0) {
                    const uint8_t pal = lane.palette[static_cast<size_t>(si)];
                    if (pal < kNumPalette) {
                        const float p = static_cast<float>((tick - lane.bounds[static_cast<size_t>(si)]) /
                                                           std::max(1, lane.bounds[static_cast<size_t>(si) + 1] - lane.bounds[static_cast<size_t>(si)]));
                        const float wv = sampleTable(ui.tables[pal].data(), p - shift);
                        g = 1.f - wet + wet * (0.5f * (wv + 1.f));
                    }
                }
                const CCoord x = plot.left + plot.getWidth() * f;
                const CCoord y = plot.bottom - plot.getHeight() * (std::clamp(g, 0.f, 1.f) / 1.1f);
                curve.emplace_back(x, y);
            }
        }
        if (!curve.empty()) {
            if (live) {
                // Simple filled area using thin vertical lines under the curve.
                context->setFrameColor(CColor(84, 208, 232, 46));
                context->setLineWidth(1.f);
                for (size_t i = 0; i < curve.size(); i += 2) {
                    context->drawLine(CPoint(curve[i].x, plot.bottom), curve[i]);
                }
            }
            strokePoly(context, curve, live ? kAccent : CColor(110, 130, 156), 2.f);
        }
        // Live loop playhead (same x position is drawn on every lane row below).
        if (liveProgress >= 0.f) {
            const CCoord px = plot.left + plot.getWidth() * liveProgress;
            context->setFrameColor(CColor(255, 255, 255, 150));
            context->setLineWidth(1.f);
            context->drawLine(CPoint(px, plot.top), CPoint(px, plot.bottom));
        }

        context->setFont(fontTinyBold);
        context->setFontColor(kDim);
        context->drawString("AMP MODULATOR OUTPUT  (GAIN 0 \xE2\x86\x92 1)", CRect(r.left + 6, r.top + 2, r.left + 360, r.top + 14), kLeftText);
        char info[96];
        std::snprintf(info, sizeof(info), "%s  |  %d bar%s  |  grid %d/%d  |  %d ticks",
                      live ? "LIVE" : "PREVIEW",
                      static_cast<int>(std::lround(normalizedToPlain(pLoopMeasures, ctrl->norm(pLoopMeasures)))),
                      static_cast<int>(std::lround(normalizedToPlain(pLoopMeasures, ctrl->norm(pLoopMeasures)))) == 1 ? "" : "s",
                      ctrl->effectiveNum(), ctrl->effectiveDen(), total);
        context->drawString(info, CRect(r.right - 360, r.top + 2, r.right - 6, r.top + 14), kRightText);
    }

private:
    UiState* ui_;
};

// ---------------------------------------------------------------------------
// Output VU meter with clip indicators (vertical, right of the limiter)
// ---------------------------------------------------------------------------
class VuMeterView : public CView {
public:
    VuMeterView(const CRect& size, UiState* ui) : CView(size), ui_(ui) { setMouseEnabled(true); }
    CLASS_METHODS_NOCOPY(VuMeterView, CView)

    static float levelNorm(float lin) {
        if (!(lin > 1e-5f)) return 0.f;
        const float db = 20.f * std::log10(lin);
        return std::clamp((db + 60.f) / 60.f, 0.f, 1.f);
    }

    void draw(CDrawContext* context) override {
        const CRect r = getViewSize();
        context->setFillColor(CColor(22, 28, 38));
        context->drawRect(r, kDrawFilled);
        context->setFrameColor(kBorderSoft);
        context->setLineWidth(1.f);
        context->drawRect(r, kDrawStroked);

        context->setFont(fontTinyBold);
        context->setFontColor(kDim);
        context->drawString("OUT", CRect(r.left + 1, r.top + 1, r.right - 1, r.top + 11), kCenterText);

        EngineShared* sh = (ui_ && ui_->ctrl) ? ui_->ctrl->shared() : nullptr;
        const float pl = sh ? sh->meterL.load(std::memory_order_relaxed) : 0.f;
        const float pr = sh ? sh->meterR.load(std::memory_order_relaxed) : 0.f;
        const uint32_t cl = sh ? sh->clipL.load(std::memory_order_relaxed) : 0;
        const uint32_t cr = sh ? sh->clipR.load(std::memory_order_relaxed) : 0;
        const auto now = std::chrono::steady_clock::now();
        const auto hold = std::chrono::milliseconds(2000);
        if (cl != lastClipL_) { lastClipL_ = cl; latchL_ = true; clipTimeL_ = now; }
        if (cr != lastClipR_) { lastClipR_ = cr; latchR_ = true; clipTimeR_ = now; }
        if (latchL_ && now - clipTimeL_ > hold) latchL_ = false;
        if (latchR_ && now - clipTimeR_ > hold) latchR_ = false;

        // Two tiny clip LEDs under the label.
        auto drawLed = [&](CCoord x, bool lit) {
            const CRect led(x, r.top + 12, x + 8, r.top + 17);
            context->setFillColor(lit ? CColor(255, 78, 70) : CColor(54, 34, 38));
            context->drawRect(led, kDrawFilled);
            context->setFrameColor(lit ? CColor(255, 190, 180) : CColor(76, 52, 58));
            context->setLineWidth(1.f);
            context->drawRect(led, kDrawStroked);
        };
        drawLed(r.left + 3, latchL_);
        drawLed(r.right - 11, latchR_);

        // Bars (L left, R right), -60 dB at the bottom to 0 dB at the top.
        const CCoord barTop = r.top + 21;
        const CCoord barBottom = r.bottom - 4;
        const CCoord barH = barBottom - barTop;
        const CColor green(72, 200, 120), amber(240, 190, 72), red(245, 90, 82);
        auto drawBar = [&](CCoord x, float level) {
            const CRect bg(x, barTop, x + 6, barBottom);
            context->setFillColor(CColor(10, 14, 20));
            context->drawRect(bg, kDrawFilled);
            context->setFrameColor(CColor(40, 50, 64));
            context->setLineWidth(1.f);
            context->drawRect(bg, kDrawStroked);
            const float n = levelNorm(level);
            if (n <= 0.001f) return;
            const CCoord yFill = barBottom - barH * n;
            auto zone = [&](float lo, float hi, const CColor& col) {
                const CCoord zTop = barBottom - barH * hi;
                const CCoord zBot = barBottom - barH * lo;
                const CCoord fTop = std::max(yFill, zTop);
                const CCoord fBot = std::max(yFill, zBot);
                if (fBot - fTop > 0.5f) {
                    context->setFillColor(col);
                    context->drawRect(CRect(x + 1, fTop, x + 5, fBot), kDrawFilled);
                }
            };
            zone(0.f, 0.80f, green);
            zone(0.80f, 0.95f, amber);
            zone(0.95f, 1.00f, red);
        };
        drawBar(r.left + 4, pl);
        drawBar(r.right - 10, pr);

        // Small unity tick mark at 0 dB.
        context->setFrameColor(CColor(70, 84, 102));
        context->setLineWidth(1.f);
        context->drawLine(CPoint(r.left + 1, barTop), CPoint(r.left + 3, barTop));
        context->drawLine(CPoint(r.right - 3, barTop), CPoint(r.right - 1, barTop));
    }

    void onMouseDownEvent(MouseDownEvent& event) override {
        if (event.buttonState.isLeft()) {
            // Click clears latched clip indicators.
            EngineShared* sh = (ui_ && ui_->ctrl) ? ui_->ctrl->shared() : nullptr;
            if (sh) {
                lastClipL_ = sh->clipL.load(std::memory_order_relaxed);
                lastClipR_ = sh->clipR.load(std::memory_order_relaxed);
            }
            latchL_ = false;
            latchR_ = false;
            invalid();
            event.consumed = true;
        }
    }

private:
    UiState* ui_;
    uint32_t lastClipL_ = 0;
    uint32_t lastClipR_ = 0;
    bool latchL_ = false;
    bool latchR_ = false;
    std::chrono::steady_clock::time_point clipTimeL_{};
    std::chrono::steady_clock::time_point clipTimeR_{};
};

// ---------------------------------------------------------------------------
// Lane row (rows 2..5)
// ---------------------------------------------------------------------------
class LaneRowView : public CView {
public:
    LaneRowView(const CRect& size, UiState* ui, int lane) : CView(size), ui_(ui), lane_(lane) {}
    CLASS_METHODS_NOCOPY(LaneRowView, CView)

    void draw(CDrawContext* context) override {
        UiState& ui = *ui_;
        ModSeqController* ctrl = ui.ctrl;
        ui.ensureTables();
        // No left-hand label block: this view is exactly the track, spanning the same x range as
        // row 1's scope plot so every beat/bar line and slice lines up with the drawn waveform.
        const CRect track = getViewSize();
        const CCoord top = track.top;
        const CCoord h = track.getHeight();
        context->setFillColor(CColor(15, 16, 19));
        context->drawRect(track, kDrawFilled);
        context->setFrameColor(kBorder);
        context->setLineWidth(1.f);
        context->drawRect(track, kDrawStroked);

        const int total = std::max(1, ctrl->totalTicks());
        const int tpbBeat = std::max(1, ctrl->effectiveTicksPerBeat());
        const int tpbBar = std::max(1, ctrl->effectiveTicksPerBar());
        const float shift = static_cast<float>(normalizedToPlain(laneExtraParam(lane_), ctrl->norm(laneExtraParam(lane_))));
        const LaneDef& lane = ctrl->session().lanes[static_cast<size_t>(lane_)];

        auto xOfTick = [&](double tick) {
            return track.left + track.getWidth() * static_cast<float>(tick / total);
        };

        // Slices
        for (int i = 0; i < lane.numSlices(); ++i) {
            const int s = lane.bounds[static_cast<size_t>(i)];
            const int e = lane.bounds[static_cast<size_t>(i) + 1];
            const CCoord sx = xOfTick(s);
            const CCoord ex = xOfTick(e);
            const uint8_t pal = lane.palette[static_cast<size_t>(i)];
            const CRect sr(sx + 1, top + 2, ex - 1, top + h - 2);
            if (sr.getWidth() < 1) continue;

            if (pal < kNumPalette) {
                const RGB& col = paletteColor(pal);
                context->setFillColor(CColor(col.r, col.g, col.b, 72));
            } else {
                context->setFillColor(CColor(120, 130, 148, 26));
            }
            context->drawRect(sr, kDrawFilled);

            if (pal < kNumPalette) {
                const CColor col = withAlpha(paletteColor(pal), 235);
                context->setFillColor(col);
                context->drawRect(CRect(sr.left, sr.top, sr.right, sr.top + 2), kDrawFilled);
            }

            // Waveform inside the slice
            const float midY = (sr.top + sr.bottom) * 0.5f + 1.f;
            const float amp = (sr.bottom - sr.top) * 0.5f - 5.f;
            const int n = std::clamp(static_cast<int>(sr.getWidth() / 2.2f), 4, 240);
            std::vector<CPoint> pts;
            pts.reserve(static_cast<size_t>(n) + 1);
            if (pal < kNumPalette) {
                const float* table = ui.tables[pal].data();
                for (int k = 0; k <= n; ++k) {
                    const float p = static_cast<float>(k) / n;
                    const float wv = sampleTable(table, p - shift);
                    pts.emplace_back(sr.left + 2 + (sr.getWidth() - 4) * p, midY - wv * amp);
                }
                strokePoly(context, pts, CColor(236, 241, 248, 235), 1.4f);
            } else {
                context->setFrameColor(CColor(150, 160, 178, 150));
                context->setLineWidth(1.f);
                context->drawLine(CPoint(sr.left + 3, midY), CPoint(sr.right - 3, midY));
                if (sr.getWidth() > 30) {
                    context->setFont(fontTiny);
                    context->setFontColor(CColor(140, 152, 172, 190));
                    context->drawString("null", CRect(sr.left, midY - 16, sr.right, midY - 4), kCenterText);
                }
            }

            // Drop highlight
            if (ui.dropLane() == lane_ && ui.dropSlice() == i) {
                context->setFrameColor(kWhite);
                context->setLineWidth(2.f);
                context->drawRect(sr, kDrawStroked);
                context->setFillColor(CColor(255, 255, 255, 38));
                context->drawRect(sr, kDrawFilled);
            }
        }

        // Beat / bar grid lines
        for (int tick = tpbBeat; tick < total; tick += tpbBeat) {
            const CCoord x = xOfTick(tick);
            const bool bar = (tick % tpbBar) == 0;
            context->setFrameColor(bar ? CColor(230, 238, 250, 88) : CColor(170, 186, 208, 42));
            context->setLineWidth(bar ? 1.6f : 1.f);
            context->drawLine(CPoint(x, top + 1), CPoint(x, top + h - 1));
        }
        // Slice boundary ticks
        for (int i = 1; i < lane.numSlices(); ++i) {
            const CCoord x = xOfTick(lane.bounds[static_cast<size_t>(i)]);
            context->setFrameColor(CColor(12, 16, 22, 200));
            context->setLineWidth(1.f);
            context->drawLine(CPoint(x, top + 2), CPoint(x, top + h - 2));
        }
        // Shared playhead (identical x position to row 1's scope playhead).
        if (EngineShared* sh = ctrl->shared()) {
            const float progress = std::clamp(sh->progress.load(std::memory_order_relaxed), 0.f, 1.f);
            if (progress > 0.001f) {
                const CCoord px = xOfTick(progress * total);
                context->setFrameColor(CColor(255, 255, 255, 170));
                context->setLineWidth(1.2f);
                context->drawLine(CPoint(px, top + 1), CPoint(px, top + h - 1));
            }
        }
    }

    void onMouseDownEvent(MouseDownEvent& event) override {
        UiState& ui = *ui_;
        ModSeqController* ctrl = ui.ctrl;
        const CPoint p = event.mousePosition;
        const CRect track = getViewSize();
        if (p.x < track.left || p.x > track.right || p.y < track.top || p.y > track.bottom) return;
        const int total = std::max(1, ctrl->totalTicks());
        const double tickF = (p.x - kTrackX) / kTrackW * total;
        if (event.buttonState.isLeft()) {
            const int tick = std::clamp(static_cast<int>(std::lround(tickF)), 0, total - 1);
            ctrl->splitSlice(lane_, tick);
            event.consumed = true;
        } else if (event.buttonState.isRight()) {
            const int tick = std::clamp(static_cast<int>(std::floor(tickF)), 0, total - 1);
            const LaneDef& lane = ctrl->session().lanes[static_cast<size_t>(lane_)];
            const int si = sliceAtTick(lane, tick);
            if (si >= 0) ctrl->glueSlice(lane_, si);
            event.consumed = true;
        }
    }

private:
    UiState* ui_;
    int lane_;
};

// ---------------------------------------------------------------------------
// Palette panel
// ---------------------------------------------------------------------------
class PalettePanel : public CView {
public:
    PalettePanel(const CRect& size, UiState* ui) : CView(size), ui_(ui) {}
    CLASS_METHODS_NOCOPY(PalettePanel, CView)

    void setStatus(const std::string& s) {
        status_ = s;
        statusTime_ = std::chrono::steady_clock::now();
        invalid();
    }

    void draw(CDrawContext* context) override {
        UiState& ui = *ui_;
        ModSeqController* ctrl = ui.ctrl;
        ui.ensureTables();
        const auto now = std::chrono::steady_clock::now();

        // Palette cells
        for (int p = 0; p < kNumPalette; ++p) {
            const PaletteDef& def = ctrl->session().palette[static_cast<size_t>(p)];
            const RGB col = paletteColor(p);      // exact fill colour
            const RGB acc = paletteAccent(p);     // brightened chrome/badge accent
            const CCoord l = cellLeft(p), t = cellTop(p);
            const CRect cell(l, t, l + kCellW, t + kCellH);
            const bool pencil = pencilMode_ == p;

            // Card surface carries a gentle wash of the palette colour on a neutral
            // charcoal base so neighbouring colours are obvious at a glance.
            context->setFillColor(mixColor(CColor(26, 27, 31), CColor(col.r, col.g, col.b), 0.15f));
            context->drawRect(cell, kDrawFilled);
            context->setFrameColor(CColor(acc.r, acc.g, acc.b, 170));
            context->setLineWidth(pencil ? 2.f : 1.f);
            context->drawRect(cell, kDrawStroked);
            // Solid colour chip along the top edge: an unambiguous swatch of the exact
            // palette colour, matching the colour strip on each lane slice.
            context->setFillColor(CColor(col.r, col.g, col.b));
            context->drawRect(CRect(l + 1, t + 1, l + kCellW - 1, t + 4), kDrawFilled);

            // Waveform display
            const CRect wr = waveRect(p);
            context->setFillColor(mixColor(CColor(13, 14, 17), CColor(col.r, col.g, col.b), 0.32f));
            context->drawRect(wr, kDrawFilled);
            context->setFrameColor(CColor(acc.r, acc.g, acc.b, 185));
            context->setLineWidth(1.f);
            context->drawRect(wr, kDrawStroked);
            const CCoord wmid = (wr.top + wr.bottom) * 0.5f;
            context->setFrameColor(CColor(acc.r, acc.g, acc.b, 110));
            context->setLineWidth(1.f);
            context->drawLine(CPoint(wr.left + 2, wmid), CPoint(wr.right - 2, wmid));
            {
                const float* table = ui.tables[p].data();
                const int n = 180;
                std::vector<CPoint> pts;
                pts.reserve(n + 1);
                const float amp = wr.getHeight() * 0.5f - 4.f;
                for (int k = 0; k <= n; ++k) {
                    const float ph = static_cast<float>(k) / n;
                    pts.emplace_back(wr.left + 2 + (wr.getWidth() - 4) * ph,
                                     wmid - sampleTable(table, ph) * amp);
                }
                strokePoly(context, pts, CColor(238, 243, 250), 1.6f);
            }
            if (def.custom) {
                context->setFont(fontTinyBold);
                context->setFontColor(CColor(255, 226, 150));
                context->drawString("CUSTOM", CRect(wr.right - 48, wr.top + 2, wr.right - 3, wr.top + 13), kRightText);
            }
            if (pencil) {
                context->setFont(fontTinyBold);
                context->setFontColor(kAccent);
                context->drawString("DRAWING", CRect(wr.left + 3, wr.top + 2, wr.left + 52, wr.top + 13), kLeftText);
            }
            // Non-native speed badge (cycles per slice).
            const float cycDisp = std::clamp(def.cycles, kMinCycles, kMaxCycles);
            if (std::fabs(cycDisp - 1.f) > 0.005f) {
                char cb[24];
                std::snprintf(cb, sizeof(cb), "%.3gx", cycDisp);
                context->setFont(fontTinyBold);
                context->setFontColor(CColor(acc.r, acc.g, acc.b, 240));
                context->drawString(cb, CRect(wr.left + 3, wr.bottom - 14, wr.right - 4, wr.bottom - 3), kRightText);
            }

            // Shape buttons (start row, end row)
            for (int row = 0; row < 2; ++row) {
                const bool isStart = row == 0;
                const int selected = isStart ? def.startShape : def.endShape;
                for (int i = 0; i < kNumShapes; ++i) {
                    const CRect br = shapeButtonRect(p, isStart, i);
                    const bool sel = !def.custom && selected == i;
                    context->setFillColor(sel ? CColor(acc.r, acc.g, acc.b, 150) : CColor(30, 37, 49));
                    context->drawRect(br, kDrawFilled);
                    context->setFrameColor(sel ? CColor(acc.r, acc.g, acc.b, 240) : CColor(56, 68, 86));
                    context->setLineWidth(sel ? 1.5f : 1.f);
                    context->drawRect(br, kDrawStroked);
                    // Mini waveform diagram
                    const CColor waveCol = sel ? kWhite : CColor(168, 180, 198);
                    context->setFrameColor(waveCol);
                    context->setLineWidth(1.f);
                    const CCoord midY = (br.top + br.bottom) * 0.5f;
                    const float wa = 5.2f;
                    CPoint prev;
                    for (int k = 0; k <= 12; ++k) {
                        const float ph = static_cast<float>(k) / 12.f;
                        const float v = shapeValue(i, ph * 0.999f);
                        const CPoint pt(br.left + 3 + (br.getWidth() - 6) * ph, midY - v * wa);
                        if (k > 0) context->drawLine(prev, pt);
                        prev = pt;
                    }
                }
            }

            // Reverse button
            const CRect rr = reverseRect(p);
            const bool revActive = !def.custom && def.reversed;
            context->setFillColor(revActive ? CColor(acc.r, acc.g, acc.b, 150) : CColor(30, 37, 49));
            context->drawRect(rr, kDrawFilled);
            context->setFrameColor(revActive ? CColor(acc.r, acc.g, acc.b, 240) : CColor(56, 68, 86));
            context->setLineWidth(1.f);
            context->drawRect(rr, kDrawStroked);
            {
                context->setFillColor(revActive ? kWhite : CColor(176, 188, 206));
                const CCoord cy = (rr.top + rr.bottom) * 0.5f;
                for (int k = 0; k < 2; ++k) {
                    const CCoord xo = rr.left + 5 + k * 5.f;
                    context->drawPolygon(PointList{CPoint(xo + 4, cy - 4), CPoint(xo, cy), CPoint(xo + 4, cy + 4)}, kDrawFilled);
                }
            }

            // Morph slider
            const CRect sr = sliderRect(p);
            const bool morphActive = !def.custom && def.startShape != def.endShape;
            const CCoord smid = (sr.top + sr.bottom) * 0.5f;
            context->setFillColor(CColor(44, 55, 72));
            context->drawRect(CRect(sr.left, smid - 2, sr.right, smid + 2), kDrawFilled);
            const float mc = std::clamp(def.morphCenter, 0.f, 1.f);
            const CCoord mx = sr.left + 3 + (sr.getWidth() - 6) * mc;
            if (morphActive) {
                context->setFillColor(CColor(acc.r, acc.g, acc.b, 210));
                context->drawRect(CRect(sr.left, smid - 2, mx, smid + 2), kDrawFilled);
                context->setFillColor(kWhite);
                context->drawRect(CRect(mx - 2.5f, sr.top + 1, mx + 2.5f, sr.bottom - 1), kDrawFilled);
            } else {
                context->setFillColor(CColor(92, 104, 124));
                context->drawRect(CRect(mx - 2, sr.top + 3, mx + 2, sr.bottom - 3), kDrawFilled);
            }

            // Pencil button
            const CRect pr = pencilRect(p);
            context->setFillColor(pencil ? CColor(84, 208, 232, 170) : CColor(30, 37, 49));
            context->drawRect(pr, kDrawFilled);
            context->setFrameColor(pencil ? kAccent : CColor(56, 68, 86));
            context->setLineWidth(1.f);
            context->drawRect(pr, kDrawStroked);
            {
                context->setFrameColor(pencil ? CColor(12, 18, 26) : CColor(196, 208, 224));
                context->setLineWidth(2.f);
                context->drawLine(CPoint(pr.left + 4, pr.bottom - 4), CPoint(pr.right - 4, pr.top + 4));
                context->setFillColor(pencil ? CColor(12, 18, 26) : CColor(196, 208, 224));
                context->drawPolygon(PointList{CPoint(pr.left + 3, pr.bottom - 3), CPoint(pr.left + 6, pr.bottom - 7), CPoint(pr.left + 8, pr.bottom - 5)}, kDrawFilled);
            }

            // Speed row: 1x / 2x / 3x / 4x boxes + tiny unlabelled variable-speed knob.
            for (int i = 0; i < 4; ++i) {
                const CRect br = speedButtonRect(p, i);
                const bool sel = std::fabs(def.cycles - static_cast<float>(i + 1)) < 0.02f;
                context->setFillColor(sel ? CColor(acc.r, acc.g, acc.b, 150) : CColor(30, 37, 49));
                context->drawRect(br, kDrawFilled);
                context->setFrameColor(sel ? CColor(acc.r, acc.g, acc.b, 240) : CColor(56, 68, 86));
                context->setLineWidth(sel ? 1.5f : 1.f);
                context->drawRect(br, kDrawStroked);
                context->setFont(fontTinyBold);
                context->setFontColor(sel ? kWhite : CColor(196, 208, 224));
                const std::string lbl = std::to_string(i + 1) + "x";
                context->drawString(lbl.c_str(), CRect(br.left, br.top, br.right, br.bottom), kCenterText);
            }
            {
                const CRect kr = speedKnobRect(p);
                context->setFillColor(CColor(30, 37, 49));
                context->drawRect(kr, kDrawFilled);
                context->setFrameColor(CColor(56, 68, 86));
                context->setLineWidth(1.f);
                context->drawRect(kr, kDrawStroked);
                const CCoord cx = (kr.left + kr.right) * 0.5f;
                const CCoord cy = (kr.top + kr.bottom) * 0.5f;
                const CCoord radius = 5.5f;
                context->setFrameColor(CColor(78, 92, 112));
                context->setLineWidth(2.f);
                context->drawEllipse(CRect(cx - radius, cy - radius, cx + radius, cy + radius), kDrawStroked);
                // 270-degree arc (same orientation as the bigger lane knobs), mapped 0.1..11 cycles.
                const float kt = std::clamp((cycDisp - kMinCycles) / (kMaxCycles - kMinCycles), 0.f, 1.f);
                context->setFrameColor(CColor(acc.r, acc.g, acc.b, 235));
                context->setLineWidth(2.f);
                CPoint prev;
                for (int k = 0; k <= 14; ++k) {
                    const float a = (135.f + 270.f * kt * k / 14.f) * kPi / 180.f;
                    const CPoint pt(cx + radius * std::cos(a), cy + radius * std::sin(a));
                    if (k > 0 && kt > 0.01f) context->drawLine(prev, pt);
                    prev = pt;
                }
                const float ta = (135.f + 270.f * kt) * kPi / 180.f;
                context->setFrameColor(kText);
                context->setLineWidth(1.5f);
                context->drawLine(CPoint(cx + radius * 0.2f * std::cos(ta), cy + radius * 0.2f * std::sin(ta)),
                                  CPoint(cx + radius * 0.9f * std::cos(ta), cy + radius * 0.9f * std::sin(ta)));
            }

            // Footer strip: "DRAG TO SLICE" handle (left) + "RANDOMIZE" (right)
            {
                const CRect dr = dragHandleRect(p);
                const CRect rz = randomizeRect(p);
                const bool dragActive = dragging_ && pendingDrag_ == p;
                context->setFillColor(dragActive ? CColor(acc.r, acc.g, acc.b, 180) : CColor(acc.r, acc.g, acc.b, 62));
                context->drawRect(dr, kDrawFilled);
                context->setFrameColor(CColor(acc.r, acc.g, acc.b, dragActive ? 240 : 150));
                context->setLineWidth(1.f);
                context->drawRect(dr, kDrawStroked);
                context->setFont(fontTinyBold);
                context->setFontColor(dragActive ? CColor(12, 18, 26) : kText);
                context->drawString("DRAG TO SLICE", CRect(dr.left + 1, dr.top, dr.right, dr.bottom), kCenterText);

                context->setFillColor(CColor(30, 37, 49));
                context->drawRect(rz, kDrawFilled);
                context->setFrameColor(CColor(56, 68, 86));
                context->setLineWidth(1.f);
                context->drawRect(rz, kDrawStroked);
                context->setFont(fontTinyBold);
                context->setFontColor(CColor(196, 208, 224));
                context->drawString("RANDOMIZE", CRect(rz.left, rz.top, rz.right, rz.bottom), kCenterText);
            }
        }

        // Null / reset palette button
        {
            const CRect nr = nullRect();
            context->setFillColor(CColor(34, 41, 53));
            context->drawRect(nr, kDrawFilled);
            context->setFrameColor(CColor(176, 188, 206));
            context->setLineWidth(1.4f);
            context->drawRect(nr, kDrawStroked);
            const CCoord midY = (nr.top + nr.bottom) * 0.5f;
            context->setFont(fontBold);
            context->setFontColor(kText);
            context->drawString("null", CRect(nr.left + 4, nr.top + 4, nr.right - 4, midY - 1), kCenterText);
            context->setFrameColor(CColor(200, 212, 228));
            context->setLineWidth(1.2f);
            context->drawLine(CPoint(nr.left + 12, midY), CPoint(nr.right - 12, midY));
            context->setFont(fontTinyBold);
            context->setFontColor(kDim);
            context->drawString("reset", CRect(nr.left + 4, midY + 2, nr.right - 4, nr.bottom - 3), kCenterText);
        }

        // Help / status text next to the null button (stops short of the bottom-right credit block)
        context->setFont(fontLabel);
        context->setFontColor(kDim);
        context->drawString("Drag a colour from its DRAG TO SLICE strip onto any slice.  Left-click a slice = cut at 32nd.  Right-click a slice = glue to next.",
                            CRect(kPaletteX + kNullW + 14, kNullTop + 2, kHelpRight, kNullTop + 18), kLeftText);
        context->setFont(fontLabel);
        if (!status_.empty()) {
            const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(now - statusTime_).count();
            context->setFontColor(age < 4000 ? CColor(255, 226, 150) : kDim);
            if (age > 8000) status_.clear();
        }
        context->drawString("Double-click a palette waveform (or drop a .wav on it) to load the first 2 s.  Pencil draws custom; RANDOMIZE randomises that colour.",
                            CRect(kPaletteX + kNullW + 14, kNullTop + 20, kHelpRight, kNullTop + 36), kLeftText);
        if (!status_.empty()) {
            context->drawString(status_.c_str(), CRect(kPaletteX + kNullW + 14, kNullTop + 33, kHelpRight, kNullTop + 47), kLeftText);
        }

        // Bottom-right credit block: "ICE BREAKER (beta)" + "Rylan White - allhousemusic.com".
        // The domain is clickable (handled in onMouseDownEvent) and opens the website.
        {
            const CCoord right = kCreditX + kCreditW;
            context->setFont(fontCredit);
            context->setFontColor(kText);
            context->drawString("ICE BREAKER (beta)", CRect(kCreditX, kNullTop - 3, right, kNullTop + 19), kRightText);
            const CCoord lineY = kNullTop + 22.f;
            context->setFont(fontSmall);
            const std::string prefix = "Rylan White - ";
            const std::string link = "allhousemusic.com";
            const CCoord w1 = context->getStringWidth(prefix.c_str());
            const CCoord w2 = context->getStringWidth(link.c_str());
            const CCoord x0 = right - (w1 + w2);
            context->setFontColor(kDim);
            context->drawString(prefix.c_str(), CRect(x0, lineY, x0 + w1 + 2, lineY + 16), kLeftText);
            context->setFontColor(creditHover_ ? kWhite : kAccent);
            context->drawString(link.c_str(), CRect(x0 + w1, lineY, right, lineY + 16), kLeftText);
            context->setFrameColor(creditHover_ ? kWhite : kAccent);
            context->setLineWidth(1.f);
            context->drawLine(CPoint(x0 + w1, lineY + 13), CPoint(right, lineY + 13));
            creditLinkLeft_ = x0 + w1;
        }
    }

    void onMouseDownEvent(MouseDownEvent& event) override {
        UiState& ui = *ui_;
        ModSeqController* ctrl = ui.ctrl;
        const CPoint pos = event.mousePosition;

        // Clicking "allhousemusic.com" in the bottom-right credit opens the website.
        if (event.buttonState.isLeft() && creditLinkRect().pointInside(pos)) {
            openCreditUrl();
            event.consumed = true;
            return;
        }

        // Null cell starts a drag with palette 16.
        if (nullRect().pointInside(pos)) {
            if (event.buttonState.isLeft()) beginDrag(kNullPalette, pos);
            event.consumed = true;
            return;
        }

        for (int p = 0; p < kNumPalette; ++p) {
            const CCoord l = cellLeft(p), t = cellTop(p);
            if (pos.x < l || pos.x > l + kCellW || pos.y < t || pos.y > t + kCellH) continue;
            if (!event.buttonState.isLeft()) { event.consumed = true; return; }

            // The footer drag handle is the ONLY portion of a colour that can be dragged to a slice.
            if (dragHandleRect(p).pointInside(pos)) {
                beginDrag(p, pos);
                event.consumed = true;
                return;
            }
            if (randomizeRect(p).pointInside(pos)) {
                randomizeCell(p);
                event.consumed = true;
                return;
            }

            if (waveRect(p).pointInside(pos)) {
                const auto now = std::chrono::steady_clock::now();
                const auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastClickTime_).count();
                const bool dbl = lastClickCell_ == p && dt < 360;
                lastClickCell_ = p;
                lastClickTime_ = now;
                if (dbl) {
                    cancelDrag();
                    openWavDialog(p);
                } else if (pencilMode_ == p) {
                    beginPencilStroke(p, pos);
                }
                // Otherwise: clicking the waveform does nothing - dragging starts from the footer only.
                event.consumed = true;
                return;
            }
            // Palette speed row: 1x/2x/3x/4x buttons and the tiny variable-speed knob.
            for (int i = 0; i < 4; ++i) {
                if (speedButtonRect(p, i).pointInside(pos)) {
                    ctrl->setPaletteCycles(p, static_cast<float>(i + 1));
                    event.consumed = true;
                    return;
                }
            }
            if (speedKnobRect(p).pointInside(pos)) {
                speedDrag_ = p;
                speedDragStart_ = pos;
                speedDragStartCycles_ = ctrl->session().palette[static_cast<size_t>(p)].cycles;
                event.consumed = true;
                return;
            }
            if (pencilMode_ == p) {
                // Any non-wave click leaves pencil mode on this palette entry.
                pencilMode_ = -1;
                invalid();
            }
            for (int row = 0; row < 2; ++row) {
                for (int i = 0; i < kNumShapes; ++i) {
                    if (shapeButtonRect(p, row == 0, i).pointInside(pos)) {
                        ctrl->setPaletteShape(p, row == 0, i);
                        event.consumed = true;
                        return;
                    }
                }
            }
            if (reverseRect(p).pointInside(pos)) {
                ctrl->togglePaletteReverse(p);
                event.consumed = true;
                return;
            }
            if (pencilRect(p).pointInside(pos)) {
                if (pencilMode_ == p) {
                    pencilMode_ = -1;
                } else {
                    pencilMode_ = p;
                    ctrl->beginPalettePencil(p);
                }
                invalid();
                event.consumed = true;
                return;
            }
            if (sliderRect(p).pointInside(pos)) {
                sliderDrag_ = p;
                applySlider(p, pos.x, false);
                event.consumed = true;
                return;
            }
            event.consumed = true;
            return;
        }
    }

    void onMouseMoveEvent(MouseMoveEvent& event) override {
        UiState& ui = *ui_;
        const CPoint pos = event.mousePosition;
        // Hover highlight / hand cursor over the clickable credit link.
        const bool overCredit = creditLinkRect().pointInside(pos);
        if (overCredit != creditHover_) {
            creditHover_ = overCredit;
            if (CFrame* f = getFrame()) f->setCursor(overCredit ? kCursorHand : kCursorDefault);
            invalid();
        }
        if (!event.buttonState.has(MouseButton::Left)) return;

        if (pencilDrawing_ >= 0) {
            applyPencil(pos);
            event.consumed = true;
            return;
        }
        if (speedDrag_ >= 0) {
            applySpeedDrag(pos);
            event.consumed = true;
            return;
        }
        if (sliderDrag_ >= 0) {
            applySlider(sliderDrag_, pos.x, false);
            event.consumed = true;
            return;
        }
        if (pendingDrag_ >= 0) {
            if (!dragging_) {
                const CCoord dx = pos.x - dragStart_.x, dy = pos.y - dragStart_.y;
                if (std::fabs(dx) + std::fabs(dy) > 4.f) {
                    dragging_ = true;
                    ui.setDragPalette(pendingDrag_);
                }
            }
            if (dragging_) {
                int lane = -1, slice = -1;
                if (ui.findSliceAt(pos, lane, slice)) {
                    ui.setDropTarget(lane, slice);
                } else {
                    ui.clearDropTarget();
                }
                ui.repaintAll();
                event.consumed = true;
            }
        }
    }

    void onMouseUpEvent(MouseUpEvent& event) override {
        UiState& ui = *ui_;
        const CPoint pos = event.mousePosition;
        if (pencilDrawing_ >= 0) {
            pencilDrawing_ = -1;
            ui.ctrl->touchSession(true);
            ui.repaintAll();
            event.consumed = true;
            return;
        }
        if (speedDrag_ >= 0) {
            const int p = speedDrag_;
            speedDrag_ = -1;
            applySpeedDragFor(p, pos);
            ui.ctrl->touchSession(true);
            ui.repaintAll();
            event.consumed = true;
            return;
        }
        if (sliderDrag_ >= 0) {
            const int p = sliderDrag_;
            sliderDrag_ = -1;
            applySlider(p, pos.x, true);
            event.consumed = true;
            return;
        }
        if (dragging_) {
            int lane = -1, slice = -1;
            if (ui.findSliceAt(pos, lane, slice) && pendingDrag_ >= 0) {
                ui.ctrl->setSlicePalette(lane, slice, pendingDrag_);
            }
            cancelDrag();
            ui.repaintAll();
            event.consumed = true;
            return;
        }
        pendingDrag_ = -1;
    }

    void onMouseCancelEvent(MouseCancelEvent& event) override {
        if (pencilDrawing_ >= 0) {
            pencilDrawing_ = -1;
            ui_->ctrl->touchSession(true);
        }
        if (speedDrag_ >= 0) {
            ui_->ctrl->session().palette[static_cast<size_t>(speedDrag_)].cycles = speedDragStartCycles_;
            speedDrag_ = -1;
            ui_->ctrl->touchSession(true);
        }
        if (sliderDrag_ >= 0) {
            const int p = sliderDrag_;
            sliderDrag_ = -1;
            applySlider(p, getViewSize().left, true);
        }
        cancelDrag();
        ui_->repaintAll();
        event.consumed = true;
    }

private:
    void randomizeCell(int p) {
        if (!ui_ || !ui_->ctrl || p < 0 || p >= kNumPalette) return;
        static std::mt19937 rng(static_cast<uint32_t>(
            std::chrono::steady_clock::now().time_since_epoch().count()) ^
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(this)));
        std::uniform_int_distribution<int> shapeDist(0, kNumShapes - 1);
        std::uniform_real_distribution<float> morphDist(0.25f, 0.75f);
        std::bernoulli_distribution revDist(0.5f);
        PaletteDef& def = ui_->ctrl->session().palette[static_cast<size_t>(p)];
        def.startShape = shapeDist(rng);
        def.endShape = shapeDist(rng);
        def.morphCenter = morphDist(rng);
        def.reversed = revDist(rng);
        def.custom = false;
        def.customTable.fill(0.f);
        if (pencilMode_ == p) pencilMode_ = -1;
        ui_->ctrl->touchSession(true);
        ui_->repaintAll();
    }
    void applySpeedDrag(CPoint pos) {
        if (speedDrag_ < 0) return;
        applySpeedDragFor(speedDrag_, pos);
        ui_->ctrl->touchSession(false);
        ui_->repaintAll();
    }
    void applySpeedDragFor(int p, CPoint pos) {
        if (!ui_ || !ui_->ctrl || p < 0 || p >= kNumPalette) return;
        const float dy = speedDragStart_.y - pos.y;
        const float range = kMaxCycles - kMinCycles;
        const float c = std::clamp(speedDragStartCycles_ + dy / 140.f * range, kMinCycles, kMaxCycles);
        ui_->ctrl->session().palette[static_cast<size_t>(p)].cycles = c;
    }
    void beginDrag(int palette, CPoint pos) {
        pendingDrag_ = palette;
        dragStart_ = pos;
        dragging_ = false;
    }
    void onMouseExitEvent(MouseExitEvent& event) override {
        if (creditHover_) {
            creditHover_ = false;
            if (CFrame* f = getFrame()) f->setCursor(kCursorDefault);
            invalid();
        }
        event.consumed = true;
    }
    CRect creditLinkRect() const {
        const CCoord right = kCreditX + kCreditW;
        return CRect(std::min(creditLinkLeft_, right - 4.f), kNullTop + 21.f, right, kNullTop + 42.f);
    }
    void cancelDrag() {
        pendingDrag_ = -1;
        dragging_ = false;
        ui_->clearDropTarget();
        ui_->setDragPalette(-1);
        invalid();
    }

    void applySlider(int p, CCoord x, bool finalize) {
        if (p < 0 || p >= kNumPalette) return;
        const CRect sr = sliderRect(p);
        const float t = std::clamp(static_cast<float>((x - sr.left - 3) / std::max(1.f, static_cast<float>(sr.getWidth() - 6))), 0.f, 1.f);
        ui_->ctrl->session().palette[static_cast<size_t>(p)].morphCenter = t;
        ui_->ctrl->touchSession(finalize);
        ui_->repaintAll();
    }

    void beginPencilStroke(int p, CPoint pos) {
        paletteBeingDrawn_ = p;
        pencilDrawing_ = p;
        lastPenIndex_ = -1;
        lastPenValue_ = 0.f;
        ui_->ctrl->beginPalettePencil(p);
        applyPencil(pos);
    }

    void applyPencil(CPoint pos) {
        if (pencilDrawing_ < 0) return;
        const int p = pencilDrawing_;
        const CRect wr = waveRect(p);
        const float fx = std::clamp(static_cast<float>((pos.x - wr.left - 2) / std::max(1.f, static_cast<float>(wr.getWidth() - 4))), 0.f, 1.f);
        const float fy = std::clamp(static_cast<float>((pos.y - wr.top - 2) / std::max(1.f, static_cast<float>(wr.getHeight() - 4))), 0.f, 1.f);
        const float value = std::clamp(1.f - 2.f * fy, -1.f, 1.f);
        const int index = std::clamp(static_cast<int>(std::lround(fx * (kTableSize - 1))), 0, kTableSize - 1);
        PaletteDef& def = ui_->ctrl->session().palette[static_cast<size_t>(p)];
        if (!def.custom) return;
        if (lastPenIndex_ < 0) {
            def.customTable[static_cast<size_t>(index)] = value;
        } else {
            const int a = std::min(lastPenIndex_, index);
            const int b = std::max(lastPenIndex_, index);
            for (int i = a; i <= b; ++i) {
                const float t = (b == a) ? 1.f : static_cast<float>(i - lastPenIndex_) / static_cast<float>(index - lastPenIndex_);
                def.customTable[static_cast<size_t>(i)] = lastPenValue_ + (value - lastPenValue_) * t;
            }
        }
        lastPenIndex_ = index;
        lastPenValue_ = value;
        ui_->ctrl->touchSession(false);
        invalid();
    }

    void openWavDialog(int p) {
        CNewFileSelector* sel = CNewFileSelector::create(getFrame(), CNewFileSelector::kSelectFile);
        if (!sel) return;
        sel->setTitle("Load WAV as palette waveform (first 2 seconds)");
        sel->addFileExtension(CFileExtension("WAV audio", "wav"));
        sel->run([this, p](CNewFileSelector* s) {
            if (!s || s->getNumSelectedFiles() == 0) return;
            const std::string path = s->getSelectedFile(0);
            if (ui_ && ui_->ctrl && ui_->ctrl->loadWavToPalette(p, path)) {
                std::string name = path;
                const size_t slash = name.find_last_of("\\/");
                if (slash != std::string::npos) name = name.substr(slash + 1);
                setStatus("Loaded WAV into palette " + std::to_string(p + 1) + ": " + name);
            } else {
                setStatus("Could not load WAV (needs PCM 8/16/24/32-bit or float, mono/stereo).");
            }
            if (ui_) ui_->repaintAll();
        });
        sel->forget();
    }

    UiState* ui_;
    int pendingDrag_ = -1;
    bool dragging_ = false;
    CPoint dragStart_{};
    int sliderDrag_ = -1;
    int speedDrag_ = -1;
    CPoint speedDragStart_{};
    float speedDragStartCycles_ = 1.f;
    int pencilMode_ = -1;
    int pencilDrawing_ = -1;
    int paletteBeingDrawn_ = -1;
    int lastPenIndex_ = -1;
    float lastPenValue_ = 0.f;
    int lastClickCell_ = -1;
    std::chrono::steady_clock::time_point lastClickTime_{};
    std::string status_;
    std::chrono::steady_clock::time_point statusTime_{};
    bool creditHover_ = false;
    CCoord creditLinkLeft_ = 0.f;
};

// ---------------------------------------------------------------------------
// Background
// ---------------------------------------------------------------------------
class BackgroundView : public CView {
public:
    explicit BackgroundView(const CRect& size) : CView(size) { setMouseEnabled(false); }
    CLASS_METHODS_NOCOPY(BackgroundView, CView)

    void draw(CDrawContext* context) override {
        const CRect r = getViewSize();
        context->setFillColor(kBackground);
        context->drawRect(r, kDrawFilled);

        // Palette header (the old top title banner is gone: row 1 is now the top of the window).
        context->setFont(fontSection);
        context->setFontColor(kText);
        context->drawString("PALETTE", CRect(kPaletteX, kPaletteHeaderY, 120, kPaletteHeaderY + 16), kLeftText);
        context->setFont(fontTiny);
        context->setFontColor(kDim);
        context->drawString("16 COLOURS  /  5+5 SHAPES  /  MORPH  /  SPEED 1x-4x + VAR  /  REVERSE  /  PENCIL  /  WAV  /  DRAG TO SLICE  /  RANDOMIZE",
                            CRect(kPaletteX + 62, kPaletteHeaderY + 2, 1200, kPaletteHeaderY + 16), kLeftText);
    }
};

// ---------------------------------------------------------------------------
// Bottom-right credit block: "ICE BREAKER (beta)" + "Rylan White - allhousemusic.com"
// The domain is clickable and opens https://allhousemusic.com in the default browser.
// ---------------------------------------------------------------------------
void openCreditUrl() {
#if defined(_WIN32)
    ::ShellExecuteW(nullptr, L"open", L"https://allhousemusic.com", nullptr, nullptr, SW_SHOWNORMAL);
#endif
}



// ---------------------------------------------------------------------------
// File drop target for WAV files
// ---------------------------------------------------------------------------
class FileDropTarget : public DropTargetAdapter, public NonAtomicReferenceCounted {
public:
    using Callback = std::function<bool(CPoint, const std::string&)>;
    explicit FileDropTarget(Callback cb) : cb_(std::move(cb)) {}

    DragOperation onDragEnter(DragEventData data) override {
        return acceptsPath(data.drag) ? DragOperation::Copy : DragOperation::None;
    }
    DragOperation onDragMove(DragEventData data) override {
        return acceptsPath(data.drag) ? DragOperation::Copy : DragOperation::None;
    }
    bool onDrop(DragEventData data) override {
        if (!data.drag) return false;
        for (uint32_t i = 0; i < data.drag->getCount(); ++i) {
            const void* buf = nullptr;
            IDataPackage::Type type = IDataPackage::kError;
            const uint32_t sz = data.drag->getData(i, buf, type);
            if (type != IDataPackage::kFilePath || !buf || sz == 0) continue;
            const char* c = static_cast<const char*>(buf);
            size_t len = 0;
            while (len < sz && c[len] != '\0') ++len;
            const std::string path(c, len);
            if (!path.empty() && cb_) return cb_(data.pos, path);
        }
        return false;
    }

private:
    static bool acceptsPath(IDataPackage* pkg) {
        if (!pkg) return false;
        for (uint32_t i = 0; i < pkg->getCount(); ++i) {
            const void* buf = nullptr;
            IDataPackage::Type type = IDataPackage::kError;
            pkg->getData(i, buf, type);
            if (type == IDataPackage::kFilePath) return true;
        }
        return false;
    }
    Callback cb_;
};

// ---------------------------------------------------------------------------
// UiState implementation
// ---------------------------------------------------------------------------
UiState::UiState(ModSeqController* c) : ctrl(c) {}

void UiState::ensureTables() {
    if (!ctrl) return;
    const uint32_t rev = ctrl->sessionRevision();
    if (rev != tablesRev) rebuildTables();
}

void UiState::rebuildTables() {
    if (!ctrl) return;
    for (int p = 0; p < kNumPalette; ++p) {
        tables[static_cast<size_t>(p)] = effectivePaletteTable(ctrl->session().palette[static_cast<size_t>(p)]);
    }
    tablesRev = ctrl->sessionRevision();
}

void UiState::repaintAll() {
    if (scope) scope->setDirty(true);
    for (auto* l : lanes) if (l) l->setDirty(true);
    if (palette) palette->setDirty(true);
    if (meter) meter->setDirty(true);
}

void UiState::tick() {
    if (!ctrl) return;
    ctrl->pollShared();
    for (auto* k : knobs) if (k) k->syncFromController();
    for (auto* s : sliders) if (s) s->syncFromController();
    for (auto* c : cyclers) if (c) c->syncFromController();
    for (auto* v : vSliders) if (v) v->syncFromController();
    if (ctrl->sessionRevision() != tablesRev) {
        rebuildTables();
        repaintAll();
    }
    // Always repaint the scope, lane rows and output meter: start-shift / wet changes,
    // loop-length remaps, the live playhead and VU levels all need to stay in step.
    if (scope) scope->setDirty(true);
    for (auto* l : lanes) if (l) l->setDirty(true);
    if (meter) meter->setDirty(true);
}

bool UiState::findSliceAt(CPoint pos, int& lane, int& slice) const {
    if (!ctrl) return false;
    if (pos.x < kTrackX || pos.x > kTrackR) return false;
    for (int l = 0; l < kNumLanes; ++l) {
        const CCoord top = laneTop(l);
        if (pos.y < top || pos.y > top + kLaneH) continue;
        const int total = std::max(1, ctrl->totalTicks());
        const double tickF = (pos.x - kTrackX) / kTrackW * total;
        const int tick = std::clamp(static_cast<int>(std::floor(tickF)), 0, total - 1);
        const LaneDef& ld = ctrl->session().lanes[static_cast<size_t>(l)];
        const int si = sliceAtTick(ld, tick);
        if (si < 0) return false;
        lane = l;
        slice = si;
        return true;
    }
    return false;
}

bool UiState::findPaletteCellAt(CPoint pos, int& paletteOut) const {
    for (int p = 0; p < kNumPalette; ++p) {
        const CCoord l = cellLeft(p), t = cellTop(p);
        if (pos.x >= l && pos.x <= l + kCellW && pos.y >= t && pos.y <= t + kCellH) {
            paletteOut = p;
            return true;
        }
    }
    return false;
}

bool UiState::handleFileDrop(CPoint pos, const std::string& path) {
    int p = -1;
    if (!findPaletteCellAt(pos, p)) {
        // Also allow dropping directly on a slice? Not required; ignore.
        return false;
    }
    if (ctrl->loadWavToPalette(p, path)) {
        std::string name = path;
        const size_t slash = name.find_last_of("\\/");
        if (slash != std::string::npos) name = name.substr(slash + 1);
        if (palette) palette->setStatus("Loaded WAV into palette " + std::to_string(p + 1) + ": " + name);
        repaintAll();
        return true;
    }
    if (palette) palette->setStatus("Could not load WAV (needs PCM 8/16/24/32-bit or float, mono/stereo).");
    return false;
}

} // namespace modsequi

// ---------------------------------------------------------------------------
// ModSeqEditor
// ---------------------------------------------------------------------------
using namespace modsequi;

ModSeqEditor::ModSeqEditor(ModSeqController* controller)
: VSTGUIEditor(controller, new ViewRect(0, 0, static_cast<int32>(kEditorW), static_cast<int32>(kEditorH)))
, modController_(controller) {
    setIdleRate(50);
}

ModSeqEditor::~ModSeqEditor() {
    delete ui_;
    ui_ = nullptr;
}

bool PLUGIN_API ModSeqEditor::open(void* parent, const PlatformType& platformType) {
    frame = new CFrame(CRect(0, 0, kEditorW, kEditorH), this);
    buildUI();
    frame->open(parent, platformType);
    return true;
}

void PLUGIN_API ModSeqEditor::close() {
    delete ui_;
    ui_ = nullptr;
    if (frame) {
        frame->forget();
        frame = nullptr;
    }
}

CMessageResult ModSeqEditor::notify(CBaseObject* sender, const char* message) {
    if (message == CVSTGUITimer::kMsgTimer) {
        if (frame) {
            frame->idle();
            if (ui_) ui_->tick();
        }
        return kMessageNotified;
    }
    return VSTGUIEditor::notify(sender, message);
}

void ModSeqEditor::buildUI() {
    if (!frame || !modController_) return;
    ui_ = new UiState(modController_);
    ModSeqController* c = modController_;
    UiState* ui = ui_;

    frame->addView(new BackgroundView(CRect(0, 0, kEditorW, kEditorH)));

    // Row 1: live scope
    auto* scope = new ScopeView(CRect(kScopeX, kScopeY, kScopeX + kScopeW, kScopeY + kScopeH), ui);
    frame->addView(scope);
    ui->scope = scope;

    // Rows 2..5: lanes. Same x range as row 1's plot: no left label gutter.
    for (int l = 0; l < kNumLanes; ++l) {
        auto* laneView = new LaneRowView(CRect(kTrackX, laneTop(l), kTrackR, laneTop(l) + kLaneH), ui, l);
        frame->addView(laneView);
        ui->lanes.push_back(laneView);
    }

    // Right-side per-lane controls: knob (caption + function name to its right) + start shift slider
    const ParamID knobIds[4] = {pAmpWet, pFilterWet, pFoldWet, pPitchWeight};
    const char* knobLabels[4] = {"WET", "WET", "WET", "WEIGHT"};
    const char* knobFunctions[4] = {"AMP", "FILTER", "DISTORT", "PITCH"};
    const CColor knobColors[4] = {CColor(84, 208, 232), CColor(120, 170, 255), CColor(255, 178, 96), CColor(196, 150, 255)};
    for (int l = 0; l < kNumLanes; ++l) {
        const CCoord top = laneTop(l);
        auto* knob = new KnobControl(CRect(kRightX, top + 2, kRightX + kRightW, top + 34), c, knobIds[l],
                                     knobLabels[l], knobFunctions[l], knobColors[l]);
        frame->addView(knob);
        ui->knobs.push_back(knob);

        auto* slider = new ShiftSlider(CRect(kRightX, top + 37, kRightX + kRightW, top + 55), c, laneExtraParam(l));
        frame->addView(slider);
        ui->sliders.push_back(slider);
    }

    // Loop / meter controls plus master mix, peak limiter and output VU (level with the scope).
    {
        constexpr CCoord kCyclerW = 120.f;
        constexpr CCoord kStripW = 24.f;
        constexpr CCoord kStripGap = 3.f;
        const CCoord stripTop = kScopeY;
        const CCoord stripBottom = kScopeY + kScopeH;
        auto addCycler = [&](const CRect& r, ParamID id, const char* label) {
            auto* cyc = new CyclerControl(r, c, id, label);
            frame->addView(cyc);
            ui->cyclers.push_back(cyc);
        };
        addCycler(CRect(kRightX, kScopeY, kRightX + kCyclerW, kScopeY + 18), pLoopMeasures, "LENGTH");
        addCycler(CRect(kRightX, kScopeY + 20, kRightX + kCyclerW, kScopeY + 38), pFollowHost, "METER");
        addCycler(CRect(kRightX, kScopeY + 40, kRightX + kCyclerW, kScopeY + 58), pMeterNum, "NUM");
        addCycler(CRect(kRightX, kScopeY + 60, kRightX + kCyclerW, kScopeY + 78), pMeterDen, "DEN");

        const CCoord x0 = kRightX + kCyclerW + 4.f;
        const CCoord x1 = x0 + kStripW + kStripGap;
        const CCoord x2 = x1 + kStripW + kStripGap;
        auto* mix = new VerticalSlider(CRect(x0, stripTop, x0 + kStripW, stripBottom), c, pMasterWet,
                                       "MIX", kAccent, CColor(120, 170, 255));
        frame->addView(mix);
        ui->vSliders.push_back(mix);
        auto* lim = new VerticalSlider(CRect(x1, stripTop, x1 + kStripW, stripBottom), c, pLimiter,
                                       "LIM", CColor(120, 206, 134), CColor(255, 104, 96));
        frame->addView(lim);
        ui->vSliders.push_back(lim);
        auto* vu = new VuMeterView(CRect(x2, stripTop, x2 + kStripW, stripBottom), ui);
        frame->addView(vu);
        ui->meter = vu;
    }

    // Palette
    auto* palette = new PalettePanel(CRect(kPaletteX, kPaletteTop, kPaletteX + 1208, kNullTop + kNullH), ui);
    frame->addView(palette);
    ui->palette = palette;

    // OS file drop for WAVs onto palette cells
    IDropTarget* rawDrop = new FileDropTarget([ui](CPoint pos, const std::string& path) {
        return ui->handleFileDrop(pos, path);
    });
    SharedPointer<IDropTarget> drop(rawDrop, false);
    frame->setDropTarget(drop);

    // Ask the processor for the live scope pointer now that the controller exists.
    c->requestScope();
    ui->rebuildTables();
    ui->repaintAll();
}

} // namespace Vst
} // namespace Steinberg
