#include "modseq_core.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace modseq {

namespace {
constexpr float kPi = 3.14159265358979323846f;

float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

float shapeRaw(int shape, float t) {
    switch (shape) {
        case kSquare: return t < 0.5f ? 1.f : -1.f;
        case kSine: return std::sin(2.f * kPi * t);
        case kTriangle: return 1.f - 4.f * std::fabs(t - 0.5f);
        case kSaw: return 2.f * t - 1.f;
        case kRevSaw: return 1.f - 2.f * t;
        default: return std::sin(2.f * kPi * t);
    }
}

struct Writer {
    std::vector<uint8_t> out;
    template <typename T> void pod(const T& v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        out.insert(out.end(), p, p + sizeof(T));
    }
    void bytes(const void* data, size_t n) {
        const auto* p = static_cast<const uint8_t*>(data);
        out.insert(out.end(), p, p + n);
    }
};

struct Reader {
    const uint8_t* data;
    size_t size;
    size_t pos = 0;
    bool ok = true;
    template <typename T> bool pod(T& v) {
        if (!ok || pos + sizeof(T) > size) { ok = false; return false; }
        std::memcpy(&v, data + pos, sizeof(T));
        pos += sizeof(T);
        return true;
    }
    bool bytes(void* dst, size_t n) {
        if (!ok || pos + n > size) { ok = false; return false; }
        std::memcpy(dst, data + pos, n);
        pos += n;
        return true;
    }
    bool skip(size_t n) {
        if (!ok || pos + n > size) { ok = false; return false; }
        pos += n;
        return true;
    }
};

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
} // namespace

float shapeValue(int shape, float t) {
    t = t - std::floor(t);
    return shapeRaw(shape, t);
}

void buildPaletteTable(const PaletteDef& def, float* out) {
    std::array<float, kTableSize> base{};
    if (def.custom) {
        std::memcpy(base.data(), def.customTable.data(), sizeof(float) * kTableSize);
    } else {
        const int startShape = (def.startShape >= 0 && def.startShape < kNumShapes) ? def.startShape : kSine;
        const int endShape = (def.endShape >= 0 && def.endShape < kNumShapes) ? def.endShape : kSine;
        std::array<float, kTableSize> fwd{};
        if (startShape == endShape) {
            for (int i = 0; i < kTableSize; ++i) {
                fwd[i] = shapeRaw(startShape, static_cast<float>(i) / kTableSize);
            }
        } else {
            const float c = clampf(def.morphCenter, 0.f, 1.f);
            constexpr float w = 0.25f;
            for (int i = 0; i < kTableSize; ++i) {
                const float t = static_cast<float>(i) / kTableSize;
                float u = clampf((t - (c - w)) / (2.f * w), 0.f, 1.f);
                u = u * u * (3.f - 2.f * u); // smoothstep
                const float a = shapeRaw(startShape, t);
                const float b = shapeRaw(endShape, t);
                fwd[i] = a + (b - a) * u;
            }
        }
        if (def.reversed) {
            for (int i = 0; i < kTableSize; ++i) {
                base[i] = fwd[(kTableSize - i) % kTableSize];
            }
        } else {
            base = fwd;
        }
    }

    // Palette speed: resample the one-cycle table so it completes `cycles` cycles per
    // slice. cycles == 1 keeps the native table untouched; fractional values use linear
    // interpolation across the periodic wrap.
    const float cycles = clampf(def.cycles, kMinCycles, kMaxCycles);
    if (std::fabs(cycles - 1.f) < 1e-6f) {
        std::memcpy(out, base.data(), sizeof(float) * kTableSize);
        return;
    }
    for (int i = 0; i < kTableSize; ++i) {
        double pos = static_cast<double>(i) * cycles;
        pos -= std::floor(pos / kTableSize) * kTableSize;
        const int i0 = static_cast<int>(pos) % kTableSize;
        const int i1 = (i0 + 1) % kTableSize;
        const float frac = static_cast<float>(pos - std::floor(pos));
        out[i] = base[i0] + (base[i1] - base[i0]) * frac;
    }
}

std::array<float, kTableSize> effectivePaletteTable(const PaletteDef& def) {
    std::array<float, kTableSize> t{};
    buildPaletteTable(def, t.data());
    return t;
}

float sampleTable(const float* table, float phase) {
    phase = phase - std::floor(phase);
    const float pos = phase * kTableSize;
    const int i0 = static_cast<int>(pos) & (kTableSize - 1);
    const int i1 = (i0 + 1) & (kTableSize - 1);
    const float frac = pos - std::floor(pos);
    return table[i0] + (table[i1] - table[i0]) * frac;
}

void ensureLaneValid(LaneDef& lane, int totalTicks, uint8_t fillPalette) {
    totalTicks = std::max(1, totalTicks);
    std::vector<int> bounds;
    std::vector<uint8_t> pal;
    bounds.push_back(0);
    // Keep only valid, strictly increasing boundaries and matching palette entries.
    const int n = lane.numSlices();
    for (int i = 0; i < n; ++i) {
        int b = lane.bounds[static_cast<size_t>(i) + 1];
        if (b <= bounds.back()) continue;
        if (b > totalTicks) break;
        bounds.push_back(b);
        pal.push_back(lane.palette[static_cast<size_t>(i)] <= kNullPalette
                          ? lane.palette[static_cast<size_t>(i)] : static_cast<uint8_t>(kNullPalette));
        if (bounds.back() == totalTicks) break;
    }
    if (bounds.back() < totalTicks) {
        if (bounds.size() == 1) {
            bounds.push_back(totalTicks);
            pal.push_back(fillPalette <= kNullPalette ? fillPalette : static_cast<uint8_t>(kNullPalette));
        } else {
            bounds.push_back(totalTicks);
            pal.push_back(pal.back());
        }
    }
    // Drop any palette entries beyond bounds (should not happen).
    if (pal.size() >= bounds.size()) pal.resize(bounds.size() - 1);
    lane.bounds = std::move(bounds);
    lane.palette = std::move(pal);
}

void makeDefaultSession(SessionState& session, int totalTicks, int ticksPerBeatIn) {
    totalTicks = std::max(1, totalTicks);
    ticksPerBeatIn = std::max(1, ticksPerBeatIn);
    for (auto& p : session.palette) {
        p = PaletteDef{};
        p.startShape = kSine;
        p.endShape = kSine;
        p.morphCenter = 0.5f;
    }
    for (int l = 0; l < kNumLanes; ++l) {
        LaneDef& lane = session.lanes[l];
        lane.bounds.clear();
        lane.palette.clear();
        // Default: one slice per beat, ending with the final (possibly partial) slice.
        lane.bounds.push_back(0);
        for (int t = ticksPerBeatIn; t < totalTicks; t += ticksPerBeatIn) {
            lane.bounds.push_back(t);
        }
        lane.bounds.push_back(totalTicks);
        const int slices = static_cast<int>(lane.bounds.size()) - 1;
        lane.palette.assign(static_cast<size_t>(slices), static_cast<uint8_t>(kNullPalette));
        if (l == kLaneAmp) {
            for (auto& p : lane.palette) p = 0; // amp defaults to palette 0 (sine)
        }
    }
    session.totalTicks = totalTicks;
}

void remapSession(SessionState& session, int newTotalTicks) {
    newTotalTicks = std::clamp(newTotalTicks, 1, kMaxTicks);
    const int oldTotal = session.totalTicks;
    for (int l = 0; l < kNumLanes; ++l) {
        LaneDef& lane = session.lanes[l];
        ensureLaneValid(lane, std::max(1, oldTotal));
    }
    if (newTotalTicks == oldTotal) {
        session.totalTicks = newTotalTicks;
        return;
    }
    const double scale = static_cast<double>(newTotalTicks) / static_cast<double>(std::max(1, oldTotal));
    for (int l = 0; l < kNumLanes; ++l) {
        LaneDef& lane = session.lanes[l];
        std::vector<int> nb{0};
        std::vector<uint8_t> np;
        int last = 0;
        const int n = lane.numSlices();
        for (int i = 0; i < n; ++i) {
            int ne = static_cast<int>(std::lround(lane.bounds[static_cast<size_t>(i) + 1] * scale));
            ne = std::clamp(ne, 0, newTotalTicks);
            if (ne <= last) continue; // collapsed slice
            np.push_back(lane.palette[static_cast<size_t>(i)]);
            nb.push_back(ne);
            last = ne;
            if (last >= newTotalTicks) break;
        }
        if (np.empty()) {
            nb = {0, newTotalTicks};
            np = {static_cast<uint8_t>(kNullPalette)};
        } else if (last < newTotalTicks) {
            nb.push_back(newTotalTicks);
            np.push_back(np.back());
        }
        lane.bounds = std::move(nb);
        lane.palette = std::move(np);
    }
    session.totalTicks = newTotalTicks;
}

bool splitLane(LaneDef& lane, int tick) {
    const int n = lane.numSlices();
    for (int i = 0; i < n; ++i) {
        const int s = lane.bounds[static_cast<size_t>(i)];
        const int e = lane.bounds[static_cast<size_t>(i) + 1];
        if (tick > s && tick < e) {
            if (n >= kMaxSlicesPerLane) return false;
            lane.bounds.insert(lane.bounds.begin() + (i + 1), tick);
            lane.palette.insert(lane.palette.begin() + (i + 1), lane.palette[static_cast<size_t>(i)]);
            return true;
        }
        if (tick == s) return false; // already a boundary
    }
    return false;
}

bool glueLane(LaneDef& lane, int sliceIndex) {
    const int n = lane.numSlices();
    if (sliceIndex < 0 || sliceIndex >= n - 1) return false;
    lane.bounds.erase(lane.bounds.begin() + (sliceIndex + 1));
    lane.palette.erase(lane.palette.begin() + (sliceIndex + 1));
    return true;
}

int sliceAtTick(const LaneDef& lane, double tick) {
    const int n = lane.numSlices();
    if (n <= 0) return -1;
    if (tick < lane.bounds.front() || tick >= lane.bounds.back()) return -1;
    for (int i = 0; i < n; ++i) {
        if (tick >= lane.bounds[static_cast<size_t>(i)] &&
            tick < lane.bounds[static_cast<size_t>(i) + 1]) {
            return i;
        }
    }
    return -1;
}

std::vector<uint8_t> serializeSession(const SessionState& session) {
    Writer w;
    w.pod<int32_t>(0x4D534553); // 'MSES'
    w.pod<int32_t>(2);          // version 2: adds palette cycles
    w.pod<int32_t>(session.totalTicks);
    for (int p = 0; p < kNumPalette; ++p) {
        const PaletteDef& d = session.palette[static_cast<size_t>(p)];
        w.pod<int32_t>(d.startShape);
        w.pod<int32_t>(d.endShape);
        w.pod<float>(d.morphCenter);
        uint8_t flags = (d.reversed ? 1u : 0u) | (d.custom ? 2u : 0u);
        w.pod<uint8_t>(flags);
        w.pod<uint8_t>(0);
        w.pod<uint8_t>(0);
        w.pod<float>(d.cycles);
        if (d.custom) w.bytes(d.customTable.data(), sizeof(float) * kTableSize);
    }
    for (int l = 0; l < kNumLanes; ++l) {
        const LaneDef& lane = session.lanes[static_cast<size_t>(l)];
        int32_t n = lane.numSlices();
        w.pod<int32_t>(n);
        for (int i = 0; i <= n; ++i) w.pod<int32_t>(lane.bounds[static_cast<size_t>(i)]);
        for (int i = 0; i < n; ++i) w.pod<uint8_t>(lane.palette[static_cast<size_t>(i)]);
    }
    return w.out;
}

bool deserializeSession(const std::vector<uint8_t>& bytes, SessionState& session) {
    Reader r{bytes.data(), bytes.size()};
    int32_t magic = 0, version = 0, total = 0;
    if (!r.pod(magic) || !r.pod(version) || !r.pod(total)) return false;
    if (magic != 0x4D534553 || (version != 1 && version != 2)) return false;
    if (total < 1 || total > kMaxTicks) return false;

    SessionState out;
    out.totalTicks = total;
    for (int p = 0; p < kNumPalette; ++p) {
        PaletteDef& d = out.palette[static_cast<size_t>(p)];
        int32_t ss = 1, es = 1;
        float mc = 0.5f;
        uint8_t flags = 0, pad0 = 0, pad1 = 0;
        if (!r.pod(ss) || !r.pod(es) || !r.pod(mc) || !r.pod(flags) || !r.pod(pad0) || !r.pod(pad1)) return false;
        d.startShape = (ss >= 0 && ss < kNumShapes) ? ss : kSine;
        d.endShape = (es >= 0 && es < kNumShapes) ? es : kSine;
        d.morphCenter = clampf(mc, 0.f, 1.f);
        d.reversed = (flags & 1u) != 0;
        d.custom = (flags & 2u) != 0;
        d.cycles = 1.f;
        if (version >= 2) {
            float cyc = 1.f;
            if (!r.pod(cyc)) return false;
            if (!std::isfinite(cyc)) cyc = 1.f;
            d.cycles = clampf(cyc, kMinCycles, kMaxCycles);
        }
        if (d.custom) {
            if (!r.bytes(d.customTable.data(), sizeof(float) * kTableSize)) return false;
            for (auto& v : d.customTable) {
                if (!std::isfinite(v)) v = 0.f;
                v = clampf(v, -1.f, 1.f);
            }
        }
    }
    for (int l = 0; l < kNumLanes; ++l) {
        LaneDef& lane = out.lanes[static_cast<size_t>(l)];
        int32_t n = 0;
        if (!r.pod(n) || n < 1 || n > kMaxSlicesPerLane) return false;
        lane.bounds.resize(static_cast<size_t>(n) + 1);
        for (int i = 0; i <= n; ++i) {
            int32_t b = 0;
            if (!r.pod(b)) return false;
            lane.bounds[static_cast<size_t>(i)] = b;
        }
        lane.palette.resize(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            uint8_t p = 0;
            if (!r.pod(p) || p > kNullPalette) return false;
            lane.palette[static_cast<size_t>(i)] = p;
        }
        // Basic validation: must start at 0, end at total, strictly increasing.
        if (lane.bounds.front() != 0 || lane.bounds.back() != total) return false;
        for (int i = 0; i < n; ++i) {
            if (lane.bounds[static_cast<size_t>(i) + 1] <= lane.bounds[static_cast<size_t>(i)]) return false;
        }
    }
    session = std::move(out);
    return true;
}

const RGB& paletteColor(int id) {
    // Bright full-spectrum rainbow: 16 evenly spaced hues (22.5 degrees apart),
    // high saturation and full brightness, running red -> orange -> yellow -> green
    // -> cyan -> blue -> violet -> magenta across the two rows. Each column's top
    // and bottom cells are complementary hues (180 degrees apart).
    static const RGB colors[kNumPalette] = {
        {255, 46, 46},   {255, 124, 46},  {255, 203, 46},  {229, 255, 46},
        {150, 255, 46},  {72, 255, 46},   {46, 255, 98},   {46, 255, 177},
        {46, 255, 255},  {46, 177, 255},  {46, 98, 255},   {72, 46, 255},
        {150, 46, 255},  {229, 46, 255},  {255, 46, 203},  {255, 46, 124}
    };
    static const RGB nullColor{150, 158, 170};
    if (id < 0 || id >= kNumPalette) return nullColor;
    return colors[id];
}

bool loadPaletteFromWav(PaletteDef& def, const std::string& path, float maxSeconds) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (file.size() < 44) return false;
    if (std::memcmp(file.data(), "RIFF", 4) != 0 || std::memcmp(file.data() + 8, "WAVE", 4) != 0) return false;

    const uint8_t* fmt = nullptr;
    uint32_t fmtSize = 0;
    const uint8_t* data = nullptr;
    uint32_t dataSize = 0;
    size_t pos = 12;
    while (pos + 8 <= file.size()) {
        const uint8_t* ck = file.data() + pos;
        const uint32_t ckSize = rd32(ck + 4);
        const size_t body = pos + 8;
        if (body + ckSize > file.size()) {
            // Truncated trailing chunk; clamp to available bytes.
            if (std::memcmp(ck, "data", 4) == 0) {
                data = file.data() + body;
                dataSize = static_cast<uint32_t>(file.size() - body);
            }
            break;
        }
        if (std::memcmp(ck, "fmt ", 4) == 0) {
            fmt = file.data() + body;
            fmtSize = ckSize;
        } else if (std::memcmp(ck, "data", 4) == 0 && !data) {
            data = file.data() + body;
            dataSize = ckSize;
        }
        pos = body + ckSize + (ckSize & 1u);
    }
    if (!fmt || !data || fmtSize < 16 || dataSize == 0) return false;

    uint16_t format = rd16(fmt + 0);
    uint16_t channels = rd16(fmt + 2);
    uint32_t sampleRate = rd32(fmt + 4);
    uint16_t bits = rd16(fmt + 14);
    if (format == 0xFFFE && fmtSize >= 26) {
        // WAVE_FORMAT_EXTENSIBLE: the first two bytes of the subformat GUID hold the format tag.
        format = rd16(fmt + 24);
    }
    if (sampleRate < 1000 || sampleRate > 768000 || channels < 1 || channels > 8) return false;
    if (!((format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) ||
          (format == 3 && (bits == 32 || bits == 64)))) {
        return false;
    }
    const int bytesPerSample = bits / 8;
    const uint32_t frameBytes = static_cast<uint32_t>(bytesPerSample) * channels;
    if (frameBytes == 0) return false;
    uint32_t frames = dataSize / frameBytes;
    if (frames == 0) return false;

    const uint32_t maxFrames = static_cast<uint32_t>(std::max(1.f, maxSeconds) * sampleRate);
    if (frames > maxFrames) frames = maxFrames;

    std::vector<float> clip(frames, 0.f);
    for (uint32_t i = 0; i < frames; ++i) {
        float mix = 0.f;
        for (uint16_t c = 0; c < channels; ++c) {
            const uint8_t* p = data + static_cast<size_t>(i) * frameBytes + static_cast<size_t>(c) * bytesPerSample;
            float v = 0.f;
            if (format == 1) {
                if (bits == 8) v = (static_cast<int>(p[0]) - 128) / 128.f;
                else if (bits == 16) v = static_cast<int16_t>(rd16(p)) / 32768.f;
                else if (bits == 24) {
                    int32_t x = static_cast<int32_t>(p[0]) | (static_cast<int32_t>(p[1]) << 8) |
                                (static_cast<int32_t>(p[2]) << 16);
                    if (x & 0x800000) x |= ~0xFFFFFF;
                    v = static_cast<float>(x) / 8388608.f;
                } else {
                    v = static_cast<float>(static_cast<int32_t>(rd32(p))) / 2147483648.f;
                }
            } else {
                if (bits == 32) {
                    float fv = 0.f;
                    std::memcpy(&fv, p, 4);
                    v = fv;
                } else {
                    double dv = 0.0;
                    std::memcpy(&dv, p, 8);
                    v = static_cast<float>(dv);
                }
                if (!std::isfinite(v)) v = 0.f;
            }
            mix += v;
        }
        clip[i] = mix / static_cast<float>(channels);
    }

    // DC removal.
    double mean = 0.0;
    for (float v : clip) mean += v;
    mean /= static_cast<double>(frames);
    float peak = 0.f;
    for (float& v : clip) {
        v = static_cast<float>(v - mean);
        peak = std::max(peak, std::fabs(v));
    }
    if (peak < 1e-5f) return false;
    for (float& v : clip) v = clampf(v / peak, -1.f, 1.f);

    // Resample the clip (from its start) onto a kTableSize table.
    PaletteDef out = def;
    for (int i = 0; i < kTableSize; ++i) {
        const double src = (frames > 1) ? (static_cast<double>(i) * (frames - 1) / (kTableSize - 1)) : 0.0;
        const uint32_t i0 = static_cast<uint32_t>(std::floor(src));
        const uint32_t i1 = std::min<uint32_t>(i0 + 1, frames - 1);
        const float frac = static_cast<float>(src - i0);
        out.customTable[static_cast<size_t>(i)] = clip[i0] + (clip[i1] - clip[i0]) * frac;
    }
    out.custom = true;
    out.reversed = false;
    def = out;
    return true;
}

} // namespace modseq
