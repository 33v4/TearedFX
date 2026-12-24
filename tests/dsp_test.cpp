#include "../Source/DSP.h"
#include <chrono>
#include <cstdio>
using namespace tfx;
static int fails = 0;
#define CHECK(c, ...) do { bool pass_ = (c); if (!pass_) ++fails; printf("%s ", pass_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); puts(""); } while (0)
struct Out { std::vector<float> l, r; };
static Out run(Engine& e, const Params& p, float sr, float hz, float amp, int n) {
    Out o; o.l.resize((size_t) n); o.r.resize((size_t) n); e.prepare(sr);
    for (int i = 0; i < n; ++i) { o.l[(size_t) i] = amp * std::sin(2 * kPi * hz * i / sr); o.r[(size_t) i] = o.l[(size_t) i] * 0.8f; }
    for (int i = 0; i < n; i += 256) e.process(o.l.data() + i, o.r.data() + i, std::min(256, n - i), p, i * 2.0 / sr, 120, true);
    return o;
}
static float rms(const std::vector<float>& v) { double s = 0; size_t a = v.size() / 2; for (size_t i = a; i < v.size(); ++i) s += v[i] * v[i]; return (float) std::sqrt(s / (v.size() - a)); }
static float crossingsHz(const std::vector<float>& v, float sr) { int c = 0; size_t a = v.size() / 2; for (size_t i = a + 1; i < v.size(); ++i) if (v[i - 1] < 0 && v[i] >= 0) ++c; return c * sr / (float) (v.size() - a); }

int main() {
    const float sr = 48000; const int N = 96000;
    static Engine e; Params p; p.comp = false;
    auto o = run(e, p, sr, 440, .5f, N); float d = 0;
    for (int i = 0; i < N; ++i) d = std::max(d, std::abs(o.l[(size_t) i] - .5f * std::sin(2 * kPi * 440 * i / sr)));
    CHECK(d < 1e-6f, "all modules off is bit-transparent (max diff %g)", d);

    for (float hz : { 50.f, 200.f, 800.f, 3000.f, 10000.f }) {
        Params q = p; q.m[Width].on = q.m[Width].split = true;
        auto r = run(e, q, sr, hz, .5f, N); float db = 20 * std::log10(rms(r.l) / (.5f / std::sqrt(2.f)));
        CHECK(std::abs(db) < 0.6f, "3-band split sum at %5.0f Hz: %+.2f dB (stereo width also active)", hz, db);
    }
    const int modes[] = { 2, 4, 3, 2, 3, 4, 2, 2, 3, 2, 2 };
    const char* names[] = { "Volume", "Time", "Pitch", "Reverb", "Filter", "Drive", "Crush", "Liquid", "Noise", "Pan", "Width" };
    for (float rate : { 44100.f, 96000.f })
        for (int m = 0; m < kModules; ++m) {
            bool ok = true; float peak = 0;
            for (int md = 0; md < modes[m]; ++md) for (int sh = 0; sh < numShapes; ++sh) {
                for (int b = 0; b < 3; ++b) for (int i = 0; i < kCurve; ++i) e.curve[m][b].set(i, shapeValue(sh, (i + .5f) / kCurve));
                Params q; q.m[m] = { true, sh % 2 == 0, 1, sh % 4, md, 1, { 1, 1, 1 }, sh % 3 * .5f, (sh + 1) % 3 * .5f };
                auto r = run(e, q, rate, 220, .9f, 24000);
                for (float v : r.l) { ok = ok && std::isfinite(v); peak = std::max(peak, std::abs(v)); }
            }
            CHECK(ok && peak <= 1.0f, "%-6s all modes/shapes/trigger types @%.0f: finite, peak %.3f", names[m], rate, peak);
        }
    for (int b = 0; b < 3; ++b) e.curve[Pitch][b].fill(1);
    for (int md = 0; md < 3; ++md) if (md) for (float knob : { 1.0f, 0.0f }) {
        Params q = p; q.m[Pitch].on = true; q.m[Pitch].mode = md; q.m[Pitch].p1 = knob;
        auto r = run(e, q, sr, 220, .5f, N); float f = crossingsHz(r.l, sr), want = knob > 0 ? 440.f : 110.f;
        CHECK(std::abs(f - want) < want * .08f && rms(r.l) > .15f, "pitch mode %d: 220 Hz -> %.1f Hz (want %.0f), rms %.2f", md, f, want, rms(r.l));
    }
    // vocal mode is pitch-synchronous, so it needs a voice-like (harmonic-rich) input, not a sine
    for (float knob : { 0.5f, 0.75f, 0.25f }) {
        Params q = p; q.m[Pitch].on = true; q.m[Pitch].p1 = knob; e.prepare(sr);
        std::vector<float> l(N), r(N);
        for (int i = 0; i < N; ++i) { float s = 0; for (int h = 1; h < 16; ++h) s += std::sin(2 * kPi * 200 * h * i / sr) * std::exp(-std::pow((200 * h - 800) / 500.f, 2.f)); l[i] = r[i] = s * .2f; }
        for (int i = 0; i < N; i += 256) e.process(l.data() + i, r.data() + i, std::min(256, N - i), q, i * 2.0 / sr, 120, true);
        int best = 60; double bv = -1e9;
        for (int lag = 80; lag < 600; ++lag) { double c = 0; for (int i = N / 2; i < N / 2 + 9600; ++i) c += l[i] * l[i - lag]; if (c > bv * 1.02) { bv = c; best = lag; } }
        float f = sr / best, want = 200 * std::pow(2.f, (knob * 24 - 12) / 12);
        CHECK(std::abs(f - want) < want * .06f && rms(l) > .05f, "vocal mode: 200 Hz voice-like -> %.1f Hz (want %.1f), rms %.2f", f, want, rms(l));
    }
    { for (int b = 0; b < 3; ++b) e.curve[Volume][b].fill(0); Params q = p; q.m[Volume].on = true;
      CHECK(rms(run(e, q, sr, 440, .5f, N).l) < 1e-4f, "volume curve at zero silences"); }
    { for (int b = 0; b < 3; ++b) e.curve[Filter][b].fill(.45f); Params q = p; q.m[Filter].on = true; q.m[Filter].p1 = 0; q.m[Filter].p2 = 0;
      float a = rms(run(e, q, sr, 8000, .5f, N).l); CHECK(a < .02f, "low-pass rejects 8 kHz (rms %.4f)", a); }
    { Params q; float a = rms(run(e, q, sr, 440, .9f, N).l); CHECK(a < .55f, "compressor tames a hot signal (rms %.2f from .64)", a); }
    { Params q; for (int m = 0; m < kModules; ++m) q.m[m].on = q.m[m].split = true;
      auto t0 = std::chrono::steady_clock::now(); run(e, q, sr, 220, .5f, 480000);
      double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      CHECK(s < 10, "worst case: 11 modules x 3 bands = %.0f%% of one core (this machine)", s * 10); }
    printf("\n%d failure(s)\n", fails); return fails != 0;
}
