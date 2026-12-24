// TearedFX DSP core. Plain C++17 (no JUCE) so it can be tested offline.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace tfx {
constexpr float kPi = 3.14159265358979f;
constexpr int kModules = 11, kBands = 3, kCurve = 128, kScope = 200;
enum Id { Volume, Time, Pitch, Reverb, Filter, Drive, Crush, Liquid, Noise, Pan, Width };
enum Trig { Sync, AudioTrig, MidiTrig, Envelope };

inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
inline float lerp(float a, float b, float t) { return a + (b - a) * t; }
struct St { float l = 0, r = 0; };

// ---------------- curves ----------------
struct Curve {
    std::array<std::atomic<float>, kCurve> v;
    Curve() { fill(1.0f); }
    void fill(float x) { for (auto& a : v) a.store(x, std::memory_order_relaxed); }
    void set(int i, float x) { v[(size_t) i].store(clampf(x, 0, 1), std::memory_order_relaxed); }
    float get(int i) const { return v[(size_t) i].load(std::memory_order_relaxed); }
    float at(float phase) const {
        float x = clampf(phase, 0, 0.999999f) * kCurve; int i = (int) x;
        return lerp(get(i), get(std::min(i + 1, kCurve - 1)), x - (float) i);
    }
};
// Factory shapes, also used by the editor's shape buttons.
enum Shape { Flat, Duck, RampUp, RampDown, Sine, Gate, Triangle, Half, Stairs, numShapes };
inline float shapeValue(int s, float p) {
    switch (s) {
        case Duck:     return p < 0.45f ? std::pow(p / 0.45f, 2.0f) : 1.0f;
        case RampUp:   return p;
        case RampDown: return 1.0f - p;
        case Sine:     return 0.5f - 0.5f * std::cos(2 * kPi * p);
        case Gate:     return ((int) (p * 8.0f) % 2 == 0) ? 1.0f : 0.0f;
        case Triangle: return 1.0f - std::abs(2 * p - 1);
        case Half:     return 0.5f;
        case Stairs:   return std::floor(p * 4.0f) / 3.0f;
        default:       return 1.0f;
    }
}

inline int defaultShape(int m) { return m == Volume ? Duck : (m == Filter || m == Pan) ? Sine : m == Liquid ? Triangle : Flat; }

// ---------------- filters ----------------
struct SVF { // topology-preserving state variable filter
    float ic1 = 0, ic2 = 0, g = 0.1f, k = 1.4142f, a1 = 0, a2 = 0, a3 = 0;
    void set(float hz, float damping, float sr) {
        g = std::tan(kPi * clampf(hz, 10.0f, sr * 0.45f) / sr); k = damping;
        a1 = 1.0f / (1.0f + g * (g + k)); a2 = g * a1; a3 = g * a2;
    }
    void tick(float x, float& lp, float& bp, float& hp) {
        float v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2 * v1 - ic1; ic2 = 2 * v2 - ic2;
        lp = v2; bp = v1; hp = x - k * v1 - v2;
    }
};
// 3-band Linkwitz-Riley (24 dB/oct). The low band is all-passed so the sum stays flat.
struct Splitter {
    struct Ch { SVF l1, l2, h1, h2, ml1, ml2, mh1, mh2, ap; } c[2];
    void set(float f1, float f2, float sr) {
        const float k = std::sqrt(2.0f);
        for (auto& s : c) {
            for (SVF* f : { &s.l1, &s.l2, &s.h1, &s.h2 }) f->set(f1, k, sr);
            for (SVF* f : { &s.ml1, &s.ml2, &s.mh1, &s.mh2, &s.ap }) f->set(f2, k, sr);
        }
    }
    static float lpf(SVF& f, float x) { float l, b, h; f.tick(x, l, b, h); return l; }
    static float hpf(SVF& f, float x) { float l, b, h; f.tick(x, l, b, h); return h; }
    void split(St in, St out[3]) {
        float x[2] = { in.l, in.r }, y[3][2];
        for (int ch = 0; ch < 2; ++ch) {
            auto& s = c[ch];
            float low = lpf(s.l2, lpf(s.l1, x[ch])), up = hpf(s.h2, hpf(s.h1, x[ch]));
            float l, b, h; s.ap.tick(low, l, b, h);
            y[0][ch] = low - 2 * s.ap.k * b;
            y[1][ch] = lpf(s.ml2, lpf(s.ml1, up));
            y[2][ch] = hpf(s.mh2, hpf(s.mh1, up));
        }
        for (int i = 0; i < 3; ++i) out[i] = { y[i][0], y[i][1] };
    }
};

struct Delay {
    std::vector<St> d; int w = 0;
    void prepare(int n) { d.assign((size_t) std::max(n, 8), St{}); w = 0; }
    void push(St x) { d[(size_t) w] = x; w = (w + 1) % (int) d.size(); }
    St read(float back) const { // back = 0 returns the sample just pushed
        int n = (int) d.size(); back = clampf(back, 0, (float) (n - 3));
        float p = (float) w - 1.0f - back; while (p < 0) p += (float) n;
        int i = (int) p; float f = p - (float) i; St a = d[(size_t) (i % n)], b = d[(size_t) ((i + 1) % n)];
        return { lerp(a.l, b.l, f), lerp(a.r, b.r, f) };
    }
};

struct Ctx { float v, p1, p2, phase, cycleLen, sr; int mode; bool newCycle; };

// ---------------- modules (one instance per band) ----------------
struct Fx {
    virtual ~Fx() = default;
    virtual void prepare(float) {}
    virtual St tick(St x, const Ctx& c) = 0;
};

struct VolumeFx : Fx {
    float g = 1, coef = 0.1f;
    void prepare(float sr) override { coef = 1 - std::exp(-1.0f / (0.0005f * sr)); g = 1; }
    St tick(St x, const Ctx& c) override {
        float t = c.mode == 1 ? (c.v > 0.5f ? 1.0f : 0.0f) : c.v;
        g += coef * (t - g); return { x.l * g, x.r * g };
    }
};

struct TimeFx : Fx { // modes: half-time, tape stop, scratch, stutter
    Delay buf; float lag = 0, t = 0, fade = 1, slice = 0; bool stut = false; St last, held;
    void prepare(float sr) override { buf.prepare((int) (sr * 12)); lag = t = slice = 0; fade = 1; stut = false; }
    St tick(St x, const Ctx& c) override {
        buf.push(x);
        if (c.newCycle) { lag = t = 0; fade = 0; held = last; }
        float back = 0;
        if (c.mode == 0) { back = t * 0.5f * c.v; }
        else if (c.mode == 1) { lag += 1.0f - c.v; back = lag; }
        else if (c.mode == 2) { back = (1.0f - c.v) * std::min(c.cycleLen * 0.25f, c.sr); }
        else {
            bool on = c.v > 0.5f;
            if (on != stut) { stut = on; slice = 0; fade = 0; held = last; }
            if (on) {
                float len = std::max(64.0f, c.cycleLen / (2.0f + std::floor(c.p1 * 14.0f)));
                if (slice >= len) back = len * std::floor(slice / len);
                float pos = std::fmod(slice, len), edge = std::min(pos, len - pos);
                slice += 1; t += 1;
                St y = buf.read(back); float e = clampf(edge / 64.0f, 0, 1);
                return last = { y.l * e, y.r * e };
            }
        }
        t += 1;
        St y = buf.read(back);
        if (fade < 1) { y.l = lerp(held.l, y.l, fade); y.r = lerp(held.r, y.r, fade); fade += 1.0f / (0.004f * c.sr); }
        return last = y;
    }
};

// modes: vocal (pitch-synchronous grains, independent formant), drum, vintage
struct PitchFx : Fx {
    static constexpr int N = 16384, M = N - 1;
    std::vector<float> in[2], ola[2], norm;
    int w = 0, since = 0; float period = 256, next = 0, phase = 0, lp[2] {}, hold[2] {}; int holdN = 0;
    void prepare(float) override {
        for (int c = 0; c < 2; ++c) { in[c].assign(N, 0); ola[c].assign(N, 0); lp[c] = hold[c] = 0; }
        norm.assign(N, 0); w = since = holdN = 0; next = phase = 0; period = 256;
    }
    float rd(const std::vector<float>& b, float p) const {
        while (p < 0) p += N;
        int i = (int) p; float f = p - (float) i;
        return lerp(b[(size_t) (i & M)], b[(size_t) ((i + 1) & M)], f);
    }
    void detect(float sr) { // decimated autocorrelation, 70-600 Hz
        int lo = (int) (sr / 600), hi = (int) (sr / 70), win = hi; float best = 0.3f, bl = period;
        for (int lag = lo; lag <= hi; lag += 2) {
            float ab = 0, aa = 1e-9f, bb = 1e-9f;
            for (int i = 0; i < win; i += 4) {
                float a = in[0][(size_t) ((w - 1 - i) & M)], b = in[0][(size_t) ((w - 1 - i - lag) & M)];
                ab += a * b; aa += a * a; bb += b * b;
            }
            float r = ab / std::sqrt(aa * bb);
            if (r > best + (lag > bl * 1.5f ? 0.08f : 0.0f)) { best = r; bl = (float) lag; }
        }
        period = bl;
    }
    St tick(St x, const Ctx& c) override {
        in[0][(size_t) w] = x.l; in[1][(size_t) w] = x.r;
        float semis = (c.p1 * 24.0f - 12.0f) * c.v, ratio = std::pow(2.0f, semis / 12.0f);
        float formant = std::pow(2.0f, c.p2 - 0.5f); // +/- 6 semitones
        float out[2];
        if (c.mode == 0) {
            if (++since >= (int) (c.sr * 0.012f)) { since = 0; detect(c.sr); }
            if (--next <= 0) { // overlap-add one two-period grain
                float P = clampf(period, 32.0f, c.sr / 70);
                int half = (int) P; float centre = (float) (w + N) - P * formant - 4;
                // align the grain to the nearest pitch period
                float ph = std::fmod((float) phase, P); centre -= ph;
                for (int i = -half; i < half; ++i) {
                    float win = 0.5f + 0.5f * std::cos(kPi * (float) i / (float) half);
                    int o = (w + half + i + 2) & M;
                    for (int ch = 0; ch < 2; ++ch) ola[ch][(size_t) o] += win * rd(in[ch], centre + (float) i * formant);
                    norm[(size_t) o] += win;
                }
                next = P / ratio;
            }
            phase += 1; if (phase >= period) phase -= period;
            float n = std::max(norm[(size_t) w], 0.35f);
            for (int ch = 0; ch < 2; ++ch) { out[ch] = ola[ch][(size_t) w] / n; ola[ch][(size_t) w] = 0; }
            norm[(size_t) w] = 0;
        } else {
            float W = c.sr * (c.mode == 1 ? 0.018f : 0.060f);
            phase = std::fmod(phase + (1.0f - ratio) / W + 2.0f, 1.0f);
            for (int ch = 0; ch < 2; ++ch) {
                float y = 0;
                for (int h = 0; h < 2; ++h) {
                    float p = std::fmod(phase + 0.5f * (float) h, 1.0f), s = std::sin(kPi * p);
                    y += s * s * rd(in[ch], (float) w - 2 - p * W);
                }
                // formant knob = tone tilt in these modes
                lp[ch] += 0.25f * (y - lp[ch]); y += (c.p2 - 0.5f) * 1.6f * (y - lp[ch]);
                if (c.mode == 2) {
                    if (holdN == 0) hold[ch] = std::round(y * 1024.0f) / 1024.0f;
                    y = std::tanh(hold[ch] * 1.2f) / 1.2f;
                }
                out[ch] = y;
            }
            holdN = (holdN + 1) % 2;
        }
        w = (w + 1) & M;
        return { out[0], out[1] };
    }
};

struct ReverbFx : Fx {
    struct Comb { std::vector<float> b; int i = 0; float s = 0;
        float tick(float x, float fb, float damp) {
            float y = b[(size_t) i]; s = y * (1 - damp) + s * damp + 1e-20f;
            b[(size_t) i] = x + s * fb; i = (i + 1) % (int) b.size(); return y; } };
    struct AP { std::vector<float> b; int i = 0;
        float tick(float x) { float y = b[(size_t) i]; b[(size_t) i] = x + y * 0.5f;
            i = (i + 1) % (int) b.size(); return y - x; } };
    Comb co[2][8]; AP ap[2][4]; float env = 1;
    void prepare(float sr) override {
        const int c[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 }, a[4] = { 556, 441, 341, 225 };
        for (int ch = 0; ch < 2; ++ch) {
            for (int i = 0; i < 8; ++i) { auto& k = co[ch][i]; k.b.assign((size_t) ((c[i] + ch * 23) * sr / 44100), 0.0f); k.i = 0; k.s = 0; }
            for (int i = 0; i < 4; ++i) { auto& k = ap[ch][i]; k.b.assign((size_t) ((a[i] + ch * 23) * sr / 44100), 0.0f); k.i = 0; }
        }
        env = 1;
    }
    St tick(St x, const Ctx& c) override {
        float in = (x.l + x.r) * 0.015f, fb = (c.mode == 1 ? 0.55f : 0.7f) + 0.28f * c.p1, out[2] = { 0, 0 };
        for (int ch = 0; ch < 2; ++ch) {
            for (auto& k : co[ch]) out[ch] += k.tick(in, fb, c.p2 * 0.6f);
            for (auto& k : ap[ch]) out[ch] = k.tick(out[ch]);
        }
        env += 0.005f * (c.v - env);
        return { x.l * 0.8f + out[0] * env, x.r * 0.8f + out[1] * env };
    }
};

struct FilterFx : Fx { // modes: LP, HP, BP with input saturation
    SVF f[2]; float cv = 1; int n = 0;
    void prepare(float) override { f[0] = f[1] = SVF(); cv = 1; n = 0; }
    St tick(St x, const Ctx& c) override {
        cv += 0.01f * (c.v - cv);
        float hz = 30.0f * std::pow(2.0f, cv * 9.3f), damp = 2.0f - 1.93f * c.p1, d = 1.0f + c.p2 * 5.0f;
        if (n++ % 8 == 0) for (auto& s : f) s.set(hz, damp, c.sr);
        float io[2] = { x.l, x.r };
        for (int ch = 0; ch < 2; ++ch) {
            float l, b, h; f[ch].tick(std::tanh(io[ch] * d) / d, l, b, h);
            f[ch].ic1 = 3.0f * std::tanh(f[ch].ic1 / 3.0f); // bounded resonance, analog style
            io[ch] = c.mode == 0 ? l : c.mode == 1 ? h : b;
        }
        return { io[0], io[1] };
    }
};

struct DriveFx : Fx { // modes: soft, hard, fold, tube. 1st-order antiderivative anti-aliasing.
    float px[2] {}, dc[2] {}, dcx[2] {}, lp[2] {};
    void prepare(float) override { for (int i = 0; i < 2; ++i) px[i] = dc[i] = dcx[i] = lp[i] = 0; }
    static float f(float x, int m) {
        if (m == 1) return clampf(x, -1, 1);
        if (m == 2) return std::sin(x);
        if (m == 3) return std::tanh(x + 0.35f) - std::tanh(0.35f);
        return std::tanh(x);
    }
    static float logcosh(float x) { float a = std::abs(x); return a + std::log1p(std::exp(-2 * a)) - 0.69314718f; }
    static float F(float x, int m) {
        if (m == 1) return std::abs(x) <= 1 ? 0.5f * x * x : std::abs(x) - 0.5f;
        if (m == 2) return -std::cos(x);
        if (m == 3) return logcosh(x + 0.35f) - x * std::tanh(0.35f);
        return logcosh(x);
    }
    St tick(St x, const Ctx& c) override {
        float g = std::pow(10.0f, c.p1 * c.v * 36.0f / 20.0f), comp = 1.0f / std::pow(g, 0.45f);
        float io[2] = { x.l, x.r };
        for (int ch = 0; ch < 2; ++ch) {
            float u = io[ch] * g, du = u - px[ch];
            float y = std::abs(du) > 0.01f ? (F(u, c.mode) - F(px[ch], c.mode)) / du : f(0.5f * (u + px[ch]), c.mode);
            px[ch] = u;
            dc[ch] = y - dcx[ch] + 0.9995f * dc[ch]; dcx[ch] = y; y = dc[ch];
            lp[ch] += clampf(0.08f + c.p2 * 0.92f, 0, 1) * (y - lp[ch]);
            io[ch] = lp[ch] * comp;
        }
        return { io[0], io[1] };
    }
};

struct CrushFx : Fx {
    float acc = 1; St h, sm;
    void prepare(float) override { acc = 1; h = sm = {}; }
    St tick(St x, const Ctx& c) override {
        float rate = 1.0f + c.p2 * c.p2 * 49.0f * c.v, bits = 16.0f - c.p1 * 14.0f * c.v;
        acc += 1.0f / rate;
        if (acc >= 1) { acc -= std::floor(acc); float q = std::pow(2.0f, bits - 1);
            h = { std::round(x.l * q) / q, std::round(x.r * q) / q }; }
        if (c.mode == 0) return sm = h;
        sm.l += 0.35f * (h.l - sm.l); sm.r += 0.35f * (h.r - sm.r); return sm; // smooth mode
    }
};

struct LiquidFx : Fx { // modes: through-zero flanger, phaser
    Delay dl; float s[2][12] {}, fb[2] {}, cv = 0.5f;
    void prepare(float sr) override { dl.prepare((int) (sr * 0.05f)); cv = 0.5f;
        for (int c = 0; c < 2; ++c) { fb[c] = 0; for (float& z : s[c]) z = 0; } }
    St tick(St x, const Ctx& c) override {
        cv += 0.02f * (c.v - cv); float g = c.p1 * 0.85f;
        if (c.mode == 0) {
            dl.push({ x.l + fb[0] * g, x.r + fb[1] * g });
            float base = 0.004f * c.sr; St dry = dl.read(base), wet = dl.read(cv * 2 * base);
            fb[0] = wet.l; fb[1] = wet.r; float n = 1.0f - 0.35f * g;
            return { (dry.l + wet.l) * 0.5f * n, (dry.r + wet.r) * 0.5f * n };
        }
        int stages = 4 + 2 * (int) (c.p2 * 4.0f);
        float t = std::tan(kPi * clampf(100.0f * std::pow(2.0f, cv * 6.5f), 20, c.sr * 0.4f) / c.sr), a = (t - 1) / (t + 1);
        float io[2] = { x.l, x.r };
        for (int ch = 0; ch < 2; ++ch) {
            float y = io[ch] + fb[ch] * g;
            for (int i = 0; i < stages; ++i) { float o = a * y + s[ch][i]; s[ch][i] = y - a * o; y = o; }
            fb[ch] = y; io[ch] = (io[ch] + y) * 0.5f;
        }
        return { io[0], io[1] };
    }
};

struct NoiseFx : Fx { // modes: vinyl, tape, white
    uint32_t seed = 22222; float env = 0, lp = 0, hp = 0, pop = 0;
    void prepare(float) override { env = lp = hp = pop = 0; }
    float rnd() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return (float) seed * 4.6566128e-10f - 1.0f; }
    St tick(St x, const Ctx& c) override {
        float a = std::max(std::abs(x.l), std::abs(x.r));
        env += (a > env ? 0.01f : 0.0005f) * (a - env);
        float w = rnd(), n;
        if (c.mode == 0) {
            if (rnd() > 1.0f - 16.0f / c.sr) pop = rnd() * 4.0f;
            lp += 0.15f * (w - lp); n = lp * 0.25f + pop; pop *= 0.92f;
        } else if (c.mode == 1) { lp += 0.6f * (w - lp); hp += 0.08f * (lp - hp); n = lp - hp; }
        else n = w;
        float amp = c.p1 * c.p1 * 0.25f * c.v * lerp(1.0f, clampf(env * 4.0f, 0, 2), c.p2);
        return { x.l + n * amp, x.r + n * amp };
    }
};

struct PanFx : Fx { // modes: level, Haas
    Delay dl; float p = 0;
    void prepare(float sr) override { dl.prepare((int) (sr * 0.05f)); p = 0; }
    St tick(St x, const Ctx& c) override {
        dl.push(x); p += 0.01f * ((c.v * 2 - 1) * c.p1 - p);
        if (c.mode == 0) { float a = (p + 1) * kPi * 0.25f;
            return { x.l * std::cos(a) * 1.41421f, x.r * std::sin(a) * 1.41421f }; }
        float ms = 0.03f * c.sr;
        return { dl.read(std::max(p, 0.0f) * ms).l, dl.read(std::max(-p, 0.0f) * ms).r };
    }
};

struct WidthFx : Fx {
    float w = 1;
    void prepare(float) override { w = 1; }
    St tick(St x, const Ctx& c) override {
        w += 0.01f * (lerp(1.0f, c.mode == 0 ? c.p1 * 2.0f : 0.0f, c.v) - w); // mode 1 = auto mono
        float m = (x.l + x.r) * 0.5f, s = (x.l - x.r) * 0.5f * w;
        return { m + s, m - s };
    }
};

inline std::unique_ptr<Fx> makeFx(int id) {
    switch (id) {
        case Volume: return std::make_unique<VolumeFx>(); case Time: return std::make_unique<TimeFx>();
        case Pitch: return std::make_unique<PitchFx>();   case Reverb: return std::make_unique<ReverbFx>();
        case Filter: return std::make_unique<FilterFx>(); case Drive: return std::make_unique<DriveFx>();
        case Crush: return std::make_unique<CrushFx>();   case Liquid: return std::make_unique<LiquidFx>();
        case Noise: return std::make_unique<NoiseFx>();   case Pan: return std::make_unique<PanFx>();
        default: return std::make_unique<WidthFx>();
    }
}

// ---------------- engine ----------------
struct ModuleParams { bool on = false, split = false; int rate = 4, trig = Sync, mode = 0;
    float mix = 1, amt[3] = { 1, 1, 1 }, p1 = 0.5f, p2 = 0.5f; };
struct Params {
    ModuleParams m[kModules];
    float xLow = 200, xHigh = 3000, compThr[3] = { -6, -6, -6 }, compRatio = 3, outDb = 0, sens = 0.5f;
    bool comp = true;
};
inline float rateBeats(int r) { const float b[] = { 0.25f, 0.5f, 1, 2, 4, 8 }; return b[std::min(std::max(r, 0), 5)]; }
inline uint64_t packOrder(const std::array<int, kModules>& o) {
    uint64_t v = 0; for (int i = 0; i < kModules; ++i) v |= (uint64_t) o[(size_t) i] << (4 * i); return v; }

struct Engine {
    float sr = 44100; Curve curve[kModules][kBands];
    std::atomic<uint64_t> order { 0 };
    std::atomic<int> scopeModule { Volume }, scopeBand { 0 };
    std::atomic<float> scopeIn[kScope], scopeOut[kScope], scopePhase { 0 };

    struct Slot { std::unique_ptr<Fx> fx[3]; Splitter split; float on = 0, phase = 1, lastPhase = 1; bool trigged = false, was = false; };
    Slot slot[kModules];
    Splitter compSplit; float compEnv[3] {}, det = 0, detSlow = 0, follow = 0; int hold = 0;
    double freeBeat = 0; int lastBin = -1;

    Engine() {
        std::array<int, kModules> o; for (int i = 0; i < kModules; ++i) o[(size_t) i] = i;
        order = packOrder(o);
        for (int m = 0; m < kModules; ++m) for (int b = 0; b < 3; ++b) slot[m].fx[b] = makeFx(m);
        for (int m = 0; m < kModules; ++m) for (int b = 0; b < 3; ++b)
            for (int i = 0; i < kCurve; ++i) curve[m][b].set(i, shapeValue(defaultShape(m), (i + 0.5f) / kCurve));
        for (int i = 0; i < kScope; ++i) { scopeIn[i] = 0; scopeOut[i] = 0; }
    }
    void prepare(float rate) {
        sr = rate;
        for (auto& s : slot) { for (auto& f : s.fx) f->prepare(sr); s.split = Splitter(); s.on = 0; s.phase = s.lastPhase = 1; s.was = false; }
        compSplit = Splitter(); for (float& e : compEnv) e = 0; det = detSlow = follow = 0; hold = 0; freeBeat = 0;
    }
    // side may be null (then the main input drives triggers and followers).
    // midi = sample offsets of note-ons.
    void process(float* L, float* R, int n, const Params& p, double ppq, double bpm, bool playing,
                 const float* side = nullptr, const int* midi = nullptr, int numMidi = 0) {
        bpm = bpm > 20 ? bpm : 120;
        const double bps = bpm / 60.0 / sr;
        if (playing) freeBeat = ppq;
        const uint64_t ord = order.load();
        for (int m = 0; m < kModules; ++m) slot[m].split.set(p.xLow, p.xHigh, sr);
        compSplit.set(p.xLow, p.xHigh, sr);
        const int sm = scopeModule.load(), sb = scopeBand.load();
        const float outGain = std::pow(10.0f, p.outDb / 20.0f);
        const float atk = 1 - std::exp(-1.0f / (0.005f * sr)), rel = 1 - std::exp(-1.0f / (0.12f * sr));
        int mi = 0;
        for (int i = 0; i < n; ++i) {
            St x { L[i], R[i] };
            float key = side ? std::abs(side[i]) : std::max(std::abs(x.l), std::abs(x.r));
            det += (key > det ? 0.2f : 0.002f) * (key - det);
            detSlow += 0.0008f * (det - detSlow);
            follow += (key > follow ? atk : rel) * (key - follow);
            bool hit = false;
            if (hold > 0) --hold;
            else if (det > lerp(0.3f, 0.01f, p.sens) && det > detSlow * 1.6f) { hit = true; hold = (int) (0.09f * sr); }
            bool note = false; while (mi < numMidi && midi[mi] <= i) { note = true; ++mi; }

            for (int k = 0; k < kModules; ++k) {
                int m = (int) ((ord >> (4 * k)) & 15); if (m >= kModules) continue;
                Slot& s = slot[m]; const ModuleParams& mp = p.m[m];
                const double len = rateBeats(mp.rate);
                bool fresh = false;
                if (mp.on && !s.was) { for (auto& f : s.fx) f->prepare(sr); s.phase = 1; s.lastPhase = 1; fresh = true; }
                s.was = mp.on || s.on > 0.001f;
                s.on += 0.003f * ((mp.on ? 1.0f : 0.0f) - s.on);
                if (mp.trig == Sync) {
                    double b = freeBeat / len; s.phase = (float) (b - std::floor(b));
                    fresh = fresh || s.phase < s.lastPhase - 0.5f;
                } else if (mp.trig == Envelope) {
                    s.phase = clampf(follow * 2.0f, 0, 0.999f);
                } else if ((mp.trig == AudioTrig && hit) || (mp.trig == MidiTrig && note)) {
                    s.phase = 0; fresh = true;
                } else s.phase = std::min(0.999999f, s.phase + (float) (bps / len));
                s.lastPhase = s.phase;
                if (!mp.on && s.on <= 0.001f) { s.on = 0; if (m == sm) capture(x, x, s.phase); continue; }

                St band[3]; int bands = 1; band[0] = x;
                if (mp.split) { s.split.split(x, band); bands = 3; }
                St sum, dryRef, in = x;
                for (int b = 0; b < bands; ++b) {
                    Ctx c { curve[m][b].at(s.phase), mp.p1, mp.p2, s.phase, (float) (len / bps), sr, mp.mode, fresh };
                    St wet = s.fx[b]->tick(band[b], c);
                    float a = mp.mix * (mp.split ? mp.amt[b] : 1.0f);
                    St y { lerp(band[b].l, wet.l, a), lerp(band[b].r, wet.r, a) };
                    sum.l += y.l; sum.r += y.r; dryRef.l += band[b].l; dryRef.r += band[b].r;
                    if (m == sm && mp.split && b == sb) capture(band[b], y, s.phase);
                }
                // on/off fade compares against the same filtered dry signal
                x = { lerp(in.l, sum.l, s.on), lerp(in.r, sum.r, s.on) };
                if (m == sm && !mp.split) capture(in, x, s.phase);
            }

            if (p.comp) {
                St band[3]; compSplit.split(x, band); x = {};
                for (int b = 0; b < 3; ++b) {
                    float a = std::max(std::abs(band[b].l), std::abs(band[b].r));
                    compEnv[b] += (a > compEnv[b] ? atk : rel) * (a - compEnv[b]);
                    float over = 20.0f * std::log10(compEnv[b] + 1e-9f) - p.compThr[b], g = 1;
                    if (over > 0) g = std::pow(10.0f, -over * (1 - 1 / p.compRatio) / 20.0f);
                    x.l += band[b].l * g; x.r += band[b].r * g;
                }
            }
            auto ceilClip = [](float v) { // transparent below 0.95, never exceeds 1.0
                if (!std::isfinite(v)) return 0.0f;
                float a = std::abs(v); if (a <= 0.95f) return v;
                return std::copysign(0.95f + 0.05f * std::tanh((a - 0.95f) / 0.05f), v); };
            L[i] = ceilClip(x.l * outGain); R[i] = ceilClip(x.r * outGain);
            freeBeat += bps;
        }
    }
    void capture(St in, St out, float phase) {
        int bin = std::min(kScope - 1, (int) (phase * kScope));
        float a = std::max(std::abs(in.l), std::abs(in.r)), b = std::max(std::abs(out.l), std::abs(out.r));
        if (bin == lastBin) { a = std::max(a, scopeIn[bin].load()); b = std::max(b, scopeOut[bin].load()); }
        lastBin = bin; scopeIn[bin] = a; scopeOut[bin] = b; scopePhase = phase;
    }
};

// ---------------- factory presets ----------------
struct PMod { int id, rate, mode, shape; float mix, p1, p2; int split; float lo, mid, hi; };
struct Preset { const char* name; std::vector<PMod> mods; };
inline const std::vector<Preset>& presets() {
    static const std::vector<Preset> p = {
        { "Init", {} },
        { "Sidechain Splash", { { Volume, 2, 0, Duck, 1, .5f, .5f, 0, 1, 1, 1 } } },
        { "808 Safe Pump", { { Volume, 2, 0, Duck, 1, .5f, .5f, 1, 1, .5f, 0 } } },
        { "Ripple Gate", { { Volume, 4, 1, Gate, .9f, .5f, .5f, 0, 1, 1, 1 }, { Reverb, 4, 0, Flat, .35f, .6f, .4f, 0, 1, 1, 1 } } },
        { "Half-Time Tide", { { Time, 4, 0, Flat, 1, .5f, .5f, 1, 0, 1, 1 } } },
        { "Tape Drain", { { Time, 4, 1, RampDown, 1, .5f, .5f, 0, 1, 1, 1 } } },
        { "Stutter Drops", { { Time, 4, 3, RampUp, 1, .4f, .5f, 0, 1, 1, 1 } } },
        { "Vocal Teardrop", { { Pitch, 4, 0, Flat, .5f, .79f, .6f, 0, 1, 1, 1 }, { Reverb, 2, 0, RampUp, .45f, .75f, .35f, 1, 0, .8f, 1 } } },
        { "Underwater", { { Filter, 4, 0, Sine, 1, .45f, .2f, 0, 1, 1, 1 }, { Liquid, 5, 1, Triangle, .7f, .5f, .5f, 0, 1, 1, 1 } } },
        { "Lo-Fi Puddle", { { Crush, 4, 0, Flat, .7f, .45f, .35f, 1, 0, 1, 1 }, { Noise, 4, 0, Flat, 1, .35f, .6f, 0, 1, 1, 1 },
                            { Filter, 4, 0, Flat, .6f, .1f, .2f, 0, 1, 1, 1 } } },
        { "808 Grit", { { Drive, 4, 3, Flat, 1, .45f, .8f, 1, .4f, 1, .7f } } },
        { "Haas Waves", { { Pan, 4, 1, Sine, 1, .5f, .5f, 1, 0, 1, 1 }, { Width, 4, 0, Flat, 1, .8f, .5f, 1, 0, .7f, 1 } } },
    };
    return p;
}
} // namespace tfx
