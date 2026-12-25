#include <juce_audio_utils/juce_audio_utils.h>
#include "BinaryData.h"
#include "DSP.h"
using namespace juce;

namespace {
const char* const kNames[] = { "VOLUME", "TIME", "PITCH", "REVERB", "FILTER", "DRIVE", "CRUSH", "LIQUID", "NOISE", "PAN", "WIDTH" };
const uint32 kHue[] = { 0xff4de8ff, 0xff7aa2ff, 0xffb58cff, 0xff6ff2d0, 0xff39c6ff, 0xffff8a6b, 0xffffc857, 0xff57a0ff, 0xffc7d8ff, 0xffff7ac3, 0xff8dffa0 };
Colour hue(int m) { return Colour(kHue[m]); }
StringArray modeNames(int m) {
    static const char* n[] = { "Duck|Gate", "Half-Time|Tape Stop|Scratch|Stutter", "Vocal|Drum|Vintage", "Hall|Room", "Low-Pass|High-Pass|Band-Pass",
                               "Soft|Hard|Wavefold|Tube", "Stepped|Smooth", "Flanger|Phaser", "Vinyl|Tape Hiss|White", "Level|Haas", "Mid/Side|Auto Mono" };
    return StringArray::fromTokens(n[m], "|", "");
}
const char* const kP1[] = { "", "SLICE", "SEMITONES", "SIZE", "RESONANCE", "DRIVE", "BITS", "FEEDBACK", "LEVEL", "AMOUNT", "WIDTH" };
const char* const kP2[] = { "", "", "FORMANT/TONE", "DAMPING", "INPUT SAT", "TONE", "RATE", "STAGES", "DYNAMICS", "", "" };
float defP1(int m) { return m == tfx::Pitch ? 19.0f / 24.0f : m == tfx::Pan ? 0.8f : m == tfx::Width ? 0.75f : 0.45f; }
float defP2(int m) { return m == tfx::Drive ? 0.8f : m == tfx::Filter ? 0.2f : 0.5f; }
String mid(int m, const char* k) { return "m" + String(m) + "_" + k; }

AudioProcessorValueTreeState::ParameterLayout layout() {
    AudioProcessorValueTreeState::ParameterLayout l;
    auto pid = [](const String& s) { return ParameterID { s, 1 }; };
    auto flt = [&](const String& id, const String& name, float lo, float hi, float def, float skewMid, std::function<String(float)> txt) {
        NormalisableRange<float> r(lo, hi);
        if (skewMid > 0) r.setSkewForCentre(skewMid);
        l.add(std::make_unique<AudioParameterFloat>(pid(id), name, r, def,
              AudioParameterFloatAttributes().withStringFromValueFunction([txt](float v, int) { return txt(v); })));
    };
    auto pct = [](float v) { return String(roundToInt(v * 100)) + "%"; };
    auto dB = [](float v) { return String(v, 1) + " dB"; };
    auto hz = [](float v) { return String(roundToInt(v)) + " Hz"; };
    for (int m = 0; m < tfx::kModules; ++m) {
        String n = String(kNames[m]) + " ";
        l.add(std::make_unique<AudioParameterBool>(pid(mid(m, "on")), n + "On", false));
        l.add(std::make_unique<AudioParameterBool>(pid(mid(m, "split")), n + "Split", false));
        l.add(std::make_unique<AudioParameterChoice>(pid(mid(m, "rate")), n + "Rate", StringArray { "1/16", "1/8", "1/4", "1/2", "1 Bar", "2 Bars" }, m == 0 ? 2 : 4));
        l.add(std::make_unique<AudioParameterChoice>(pid(mid(m, "trig")), n + "Trigger", StringArray { "Tempo Sync", "Audio Hit", "MIDI Note", "Env Follow" }, 0));
        l.add(std::make_unique<AudioParameterChoice>(pid(mid(m, "mode")), n + "Mode", modeNames(m), 0));
        flt(mid(m, "mix"), n + "Mix", 0, 1, 1, 0, pct);
        flt(mid(m, "lo"), n + "Low", 0, 1, 1, 0, pct);
        flt(mid(m, "md"), n + "Mid", 0, 1, 1, 0, pct);
        flt(mid(m, "hi"), n + "High", 0, 1, 1, 0, pct);
        if (m == tfx::Pitch) flt(mid(m, "p1"), n + "Semitones", 0, 1, defP1(m), 0, [](float v) { return String(v * 24 - 12, 1) + " st"; });
        else flt(mid(m, "p1"), n + "Param 1", 0, 1, defP1(m), 0, pct);
        flt(mid(m, "p2"), n + "Param 2", 0, 1, defP2(m), 0, pct);
    }
    flt("xlow", "Low Crossover", 60, 800, 200, 220, hz);
    flt("xhigh", "High Crossover", 1000, 10000, 3000, 3200, hz);
    flt("thrlo", "Comp Low", -36, 0, -6, 0, dB);
    flt("thrmd", "Comp Mid", -36, 0, -6, 0, dB);
    flt("thrhi", "Comp High", -36, 0, -6, 0, dB);
    flt("ratio", "Comp Ratio", 1, 20, 3, 4, [](float v) { return String(v, 1) + ":1"; });
    flt("sens", "Hit Sensitivity", 0, 1, 0.5f, 0, pct);
    flt("out", "Output", -18, 12, 0, 0, dB);
    l.add(std::make_unique<AudioParameterBool>(pid("comp"), "Compressor", true));
    l.add(std::make_unique<AudioParameterBool>(pid("sc"), "External Sidechain", false));
    return l;
}
} // namespace

class TearedFX : public AudioProcessor {
public:
    tfx::Engine engine;
    AudioProcessorValueTreeState apvts;
    std::atomic<int> preset { 0 };

    TearedFX() : AudioProcessor(BusesProperties().withInput("Input", AudioChannelSet::stereo(), true)
                                                 .withInput("Sidechain", AudioChannelSet::stereo(), false)
                                                 .withOutput("Output", AudioChannelSet::stereo(), true)),
                 apvts(*this, nullptr, "TearedFX", layout()) {
        auto get = [this](const String& id) { return apvts.getRawParameterValue(id); };
        const char* keys[] = { "on", "split", "rate", "trig", "mode", "mix", "lo", "md", "hi", "p1", "p2" };
        for (int m = 0; m < tfx::kModules; ++m) for (int k = 0; k < 11; ++k) mp[m][k] = get(mid(m, keys[k]));
        const char* g[] = { "xlow", "xhigh", "thrlo", "thrmd", "thrhi", "ratio", "sens", "out", "comp", "sc" };
        for (int k = 0; k < 10; ++k) gp[k] = get(g[k]);
    }
    const String getName() const override { return "TearedFX"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 5.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
    bool hasEditor() const override { return true; }
    AudioProcessorEditor* createEditor() override;
    bool isBusesLayoutSupported(const BusesLayout& b) const override {
        auto in = b.getMainInputChannelSet();
        return in == b.getMainOutputChannelSet() && (in == AudioChannelSet::mono() || in == AudioChannelSet::stereo());
    }
    void prepareToPlay(double sr, int block) override {
        engine.prepare((float) sr);
        monoR.assign((size_t) jmax(block, 8192), 0.0f);
    }
    void releaseResources() override {}

    void processBlock(AudioBuffer<float>& buffer, MidiBuffer& midi) override {
        ScopedNoDenormals noDenormals;
        const int n = buffer.getNumSamples();
        auto main = getBusBuffer(buffer, false, 0);
        if (n == 0 || main.getNumChannels() == 0) return;
        tfx::Params p;
        for (int m = 0; m < tfx::kModules; ++m) {
            auto v = [&](int k) { return mp[m][k]->load(); };
            auto& d = p.m[m];
            d.on = v(0) > 0.5f; d.split = v(1) > 0.5f; d.rate = (int) v(2); d.trig = (int) v(3); d.mode = (int) v(4);
            d.mix = v(5); d.amt[0] = v(6); d.amt[1] = v(7); d.amt[2] = v(8); d.p1 = v(9); d.p2 = v(10);
        }
        p.xLow = *gp[0]; p.xHigh = *gp[1]; p.compThr[0] = *gp[2]; p.compThr[1] = *gp[3]; p.compThr[2] = *gp[4];
        p.compRatio = *gp[5]; p.sens = *gp[6]; p.outDb = *gp[7]; p.comp = *gp[8] > 0.5f;

        double ppq = 0, bpm = 120; bool playing = false;
        if (auto* head = getPlayHead())
            if (auto pos = head->getPosition()) {
                bpm = pos->getBpm().orFallback(120.0); ppq = pos->getPpqPosition().orFallback(0.0); playing = pos->getIsPlaying();
            }
        int notes[256]; int numNotes = 0;
        for (const auto meta : midi)
            if (meta.getMessage().isNoteOn() && numNotes < 256) notes[numNotes++] = meta.samplePosition;

        const float* side = nullptr;
        if (*gp[9] > 0.5f && getBusCount(true) > 1 && getChannelCountOfBus(true, 1) > 0)
            side = getBusBuffer(buffer, true, 1).getReadPointer(0);

        float* L = main.getWritePointer(0);
        float* R = nullptr;
        if (main.getNumChannels() > 1) R = main.getWritePointer(1);
        else { if ((int) monoR.size() < n) monoR.resize((size_t) n); FloatVectorOperations::copy(monoR.data(), L, n); R = monoR.data(); }
        engine.process(L, R, n, p, ppq, bpm, playing, side, notes, numNotes);
    }

    void setParam(const String& id, float value) {
        if (auto* q = apvts.getParameter(id)) q->setValueNotifyingHost(q->convertTo0to1(value));
    }
    void setShape(int m, int band, int shape) {
        for (int i = 0; i < tfx::kCurve; ++i) engine.curve[m][band].set(i, tfx::shapeValue(shape, (i + 0.5f) / tfx::kCurve));
    }
    std::array<int, tfx::kModules> getOrder() const {
        std::array<int, tfx::kModules> o; auto v = engine.order.load();
        for (int i = 0; i < tfx::kModules; ++i) o[(size_t) i] = (int) ((v >> (4 * i)) & 15);
        return o;
    }
    void loadPreset(int index) {
        const auto& all = tfx::presets();
        if (index < 0 || index >= (int) all.size()) return;
        preset = index;
        for (auto* q : getParameters()) q->setValueNotifyingHost(q->getDefaultValue());
        for (int m = 0; m < tfx::kModules; ++m) for (int b = 0; b < 3; ++b) setShape(m, b, tfx::defaultShape(m));
        std::array<int, tfx::kModules> o; bool used[tfx::kModules] {}; int at = 0;
        for (auto& pm : all[(size_t) index].mods) {
            const int m = pm.id; o[(size_t) at++] = m; used[m] = true;
            setParam(mid(m, "on"), 1); setParam(mid(m, "rate"), (float) pm.rate); setParam(mid(m, "mode"), (float) pm.mode);
            setParam(mid(m, "mix"), pm.mix); setParam(mid(m, "p1"), pm.p1); setParam(mid(m, "p2"), pm.p2);
            setParam(mid(m, "split"), (float) pm.split);
            setParam(mid(m, "lo"), pm.lo); setParam(mid(m, "md"), pm.mid); setParam(mid(m, "hi"), pm.hi);
            for (int b = 0; b < 3; ++b) setShape(m, b, pm.shape);
        }
        for (int m = 0; m < tfx::kModules; ++m) if (!used[m]) o[(size_t) at++] = m;
        engine.order = tfx::packOrder(o);
    }

    void getStateInformation(MemoryBlock& dest) override {
        auto state = apvts.copyState();
        MemoryOutputStream curves;
        for (auto& m : engine.curve) for (auto& c : m) for (int i = 0; i < tfx::kCurve; ++i) curves.writeFloat(c.get(i));
        state.setProperty("curves", curves.getMemoryBlock().toBase64Encoding(), nullptr);
        state.setProperty("order", String((int64) engine.order.load()), nullptr);
        state.setProperty("preset", preset.load(), nullptr);
        if (auto xml = state.createXml()) copyXmlToBinary(*xml, dest);
    }
    void setStateInformation(const void* data, int size) override {
        auto xml = getXmlFromBinary(data, size);
        if (xml == nullptr || !xml->hasTagName(apvts.state.getType())) return;
        auto state = ValueTree::fromXml(*xml);
        MemoryBlock mb;
        if (mb.fromBase64Encoding(state.getProperty("curves").toString())
            && mb.getSize() == (size_t) tfx::kModules * 3 * tfx::kCurve * sizeof(float)) {
            MemoryInputStream in(mb, false);
            for (auto& m : engine.curve) for (auto& c : m) for (int i = 0; i < tfx::kCurve; ++i) c.set(i, in.readFloat());
        }
        const auto ord = (uint64) state.getProperty("order").toString().getLargeIntValue();
        int seen = 0;
        for (int i = 0; i < tfx::kModules; ++i) seen |= 1 << (int) ((ord >> (4 * i)) & 15);
        if (seen == (1 << tfx::kModules) - 1) engine.order = ord;
        preset = (int) state.getProperty("preset", 0);
        apvts.replaceState(state);
    }
private:
    std::atomic<float>* mp[tfx::kModules][11] {};
    std::atomic<float>* gp[10] {};
    std::vector<float> monoR;
};

// ============================ UI ============================
namespace {
struct Fonts {
    Typeface::Ptr title = Typeface::createSystemTypefaceFor(BinaryData::title_ttf, BinaryData::title_ttfSize);
    Typeface::Ptr head = Typeface::createSystemTypefaceFor(BinaryData::head_ttf, BinaryData::head_ttfSize);
    Typeface::Ptr ui = Typeface::createSystemTypefaceFor(BinaryData::ui_ttf, BinaryData::ui_ttfSize);
};
Font makeFont(const Typeface::Ptr& t, float h) { return Font(FontOptions(t).withHeight(h)); }
const Colour kInk(0xff060b1a), kPanel(0xff0d1630), kLine(0xff223463), kText(0xffdcebff), kDim(0xff7d92bd), kAqua(0xff38d6ff), kViolet(0xff9b6bff), kPink(0xffff6fd0);
void panel(Graphics& g, Rectangle<int> r) {
    auto f = r.toFloat();
    g.setGradientFill(ColourGradient(kPanel.brighter(0.08f), f.getX(), f.getY(), kPanel.darker(0.35f), f.getX(), f.getBottom(), false));
    g.fillRoundedRectangle(f, 12);
    g.setColour(kLine); g.drawRoundedRectangle(f.reduced(0.5f), 12, 1);
}

struct Look : LookAndFeel_V4 {
    Fonts fonts;
    Look() {
        setColour(Slider::textBoxTextColourId, kText);
        setColour(Slider::textBoxOutlineColourId, Colours::transparentBlack);
        setColour(ComboBox::textColourId, kText);
        setColour(PopupMenu::backgroundColourId, kPanel);
        setColour(PopupMenu::textColourId, kText);
        setColour(PopupMenu::highlightedBackgroundColourId, Colour(0xff2458b8));
    }
    Font getTextButtonFont(TextButton&, int h) override { return makeFont(fonts.ui, jmin(14.0f, h * 0.55f)); }
    Font getComboBoxFont(ComboBox&) override { return makeFont(fonts.ui, 14); }
    Font getPopupMenuFont() override { return makeFont(fonts.ui, 15); }
    Font getLabelFont(Label&) override { return makeFont(fonts.ui, 12.5f); }
    void drawButtonBackground(Graphics& g, Button& b, const Colour&, bool over, bool down) override {
        auto r = b.getLocalBounds().toFloat().reduced(down ? 2.0f : 1.0f);
        const bool on = b.getToggleState();
        g.setGradientFill(ColourGradient(on ? Colour(0xff1fb6ff) : Colour(0xff162447), r.getX(), r.getY(),
                                         on ? Colour(0xff7a4dff) : Colour(0xff0e1833), r.getRight(), r.getBottom(), false));
        g.fillRoundedRectangle(r, r.getHeight() * 0.35f);
        g.setColour(over ? kAqua : kLine); g.drawRoundedRectangle(r, r.getHeight() * 0.35f, over ? 1.6f : 1.0f);
    }
    void drawComboBox(Graphics& g, int w, int h, bool, int, int, int, int, ComboBox&) override {
        auto r = Rectangle<float>(0, 0, (float) w, (float) h).reduced(1);
        g.setColour(Colour(0xff111d3d)); g.fillRoundedRectangle(r, 8);
        g.setColour(kLine); g.drawRoundedRectangle(r, 8, 1);
        Path p; p.addTriangle(w - 18.0f, h * 0.42f, w - 9.0f, h * 0.42f, w - 13.5f, h * 0.64f);
        g.setColour(kAqua); g.fillPath(p);
    }
    void drawRotarySlider(Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, Slider& s) override {
        auto r = Rectangle<int>(x, y, w, h).toFloat();
        const float rad = jmin(r.getWidth(), r.getHeight()) * 0.5f - 4, a = a0 + pos * (a1 - a0);
        const auto c = r.getCentre();
        const auto col = s.findColour(Slider::rotarySliderFillColourId);
        Path back, arc;
        back.addCentredArc(c.x, c.y, rad, rad, 0, a0, a1, true);
        arc.addCentredArc(c.x, c.y, rad, rad, 0, a0, a, true);
        g.setColour(kLine); g.strokePath(back, PathStrokeType(4, PathStrokeType::curved, PathStrokeType::rounded));
        g.setColour(col.withAlpha(0.25f)); g.strokePath(arc, PathStrokeType(9, PathStrokeType::curved, PathStrokeType::rounded));
        g.setGradientFill(ColourGradient(col, r.getX(), r.getBottom(), kViolet, r.getRight(), r.getY(), false));
        g.strokePath(arc, PathStrokeType(4, PathStrokeType::curved, PathStrokeType::rounded));
        g.setGradientFill(ColourGradient(Colour(0xff2a3d70), c.x, c.y - rad, Colour(0xff0b1330), c.x, c.y + rad, false));
        g.fillEllipse(Rectangle<float>(rad * 1.45f, rad * 1.45f).withCentre(c));
        g.setColour(Colours::white);
        g.drawLine(Line<float>(c.getPointOnCircumference(rad * 0.3f, a), c.getPointOnCircumference(rad * 0.66f, a)), 2.4f);
    }
};

struct Knob : Component {
    Slider s { Slider::RotaryHorizontalVerticalDrag, Slider::TextBoxBelow };
    Label name;
    std::unique_ptr<AudioProcessorValueTreeState::SliderAttachment> att;
    Knob() {
        s.setTextBoxStyle(Slider::TextBoxBelow, true, 80, 16);
        s.setColour(Slider::rotarySliderFillColourId, kAqua);
        name.setJustificationType(Justification::centred);
        name.setColour(Label::textColourId, kDim);
        addAndMakeVisible(s); addAndMakeVisible(name);
    }
    void bind(AudioProcessorValueTreeState& a, const String& id, const String& title, Colour c) {
        att.reset();
        name.setText(title, dontSendNotification);
        s.setColour(Slider::rotarySliderFillColourId, c);
        att = std::make_unique<AudioProcessorValueTreeState::SliderAttachment>(a, id, s);
        s.updateText(); setVisible(title.isNotEmpty()); repaint();
    }
    void resized() override { auto r = getLocalBounds(); name.setBounds(r.removeFromTop(16)); s.setBounds(r); }
};

// drawable curve with oscilloscope overlay
struct CurveView : Component {
    TearedFX& proc; Look& look; int module = 0, band = 0; int lastI = -1; float lastV = 0; int startI = 0; float startV = 0;
    CurveView(TearedFX& p, Look& l) : proc(p), look(l) { setMouseCursor(MouseCursor::CrosshairCursor); }
    std::pair<int, float> at(const MouseEvent& e) const {
        return { jlimit(0, tfx::kCurve - 1, (int) (e.position.x / (float) getWidth() * tfx::kCurve)),
                 jlimit(0.0f, 1.0f, 1.0f - (e.position.y - 8) / ((float) getHeight() - 16)) };
    }
    void line(int i0, float v0, int i1, float v1) {
        for (int i = jmin(i0, i1); i <= jmax(i0, i1); ++i)
            proc.engine.curve[module][band].set(i, i1 == i0 ? v1 : v0 + (v1 - v0) * (float) (i - i0) / (float) (i1 - i0));
    }
    void mouseDown(const MouseEvent& e) override { auto [i, v] = at(e); startI = lastI = i; startV = lastV = v; line(i, v, i, v); repaint(); }
    void mouseDrag(const MouseEvent& e) override {
        auto [i, v] = at(e);
        if (e.mods.isShiftDown()) line(startI, startV, i, v); else line(lastI, lastV, i, v);
        lastI = i; lastV = v; repaint();
    }
    void paint(Graphics& g) override {
        const float w = (float) getWidth(), h = (float) getHeight();
        g.setGradientFill(ColourGradient(Colour(0xff0a1330), 0, 0, Colour(0xff050916), 0, h, false));
        g.fillRoundedRectangle(getLocalBounds().toFloat(), 12);
        for (int i = 1; i < 16; ++i) { g.setColour(kLine.withAlpha(i % 4 == 0 ? 0.8f : 0.3f)); g.drawVerticalLine((int) (w * i / 16), 4, h - 4); }
        for (int i = 1; i < 4; ++i) { g.setColour(kLine.withAlpha(0.4f)); g.drawHorizontalLine((int) (h * i / 4), 4, w - 4); }
        const float bw = w / tfx::kScope;
        for (int i = 0; i < tfx::kScope; ++i) {
            const float a = jmin(1.0f, proc.engine.scopeIn[i].load()) * h * 0.45f, b = jmin(1.0f, proc.engine.scopeOut[i].load()) * h * 0.45f;
            g.setColour(kDim.withAlpha(0.28f)); g.fillRect(i * bw, h * 0.5f - a, bw - 1, a * 2);
            g.setColour(kPink.withAlpha(0.38f)); g.fillRect(i * bw + 1, h * 0.5f - b, bw - 3, b * 2);
        }
        Path p;
        for (int i = 0; i < tfx::kCurve; ++i) {
            const float x = w * i / (tfx::kCurve - 1), y = 8 + (1 - proc.engine.curve[module][band].get(i)) * (h - 16);
            if (i == 0) p.startNewSubPath(x, y); else p.lineTo(x, y);
        }
        Path fill(p); fill.lineTo(w, h); fill.lineTo(0, h); fill.closeSubPath();
        const auto c = hue(module);
        g.setGradientFill(ColourGradient(c.withAlpha(0.35f), 0, 0, c.withAlpha(0.02f), 0, h, false)); g.fillPath(fill);
        g.setColour(c.withAlpha(0.25f)); g.strokePath(p, PathStrokeType(8));
        g.setGradientFill(ColourGradient(c, 0, 0, kViolet, w, 0, false)); g.strokePath(p, PathStrokeType(2.5f));
        const float ph = proc.engine.scopePhase.load();
        g.setColour(Colours::white.withAlpha(0.8f)); g.fillRect(ph * w, 4.0f, 1.5f, h - 8);
        g.fillEllipse(ph * w - 4, 8 + (1 - proc.engine.curve[module][band].at(ph)) * (h - 16) - 4, 9, 9);
        g.setColour(kDim); g.setFont(makeFont(look.fonts.ui, 12));
        g.drawText("drag to draw  -  hold Shift for a straight line", getLocalBounds().reduced(10, 6), Justification::bottomRight);
    }
};

// reorderable module rack: click dot = on/off, click name = select, drag = reorder
struct Rack : Component {
    TearedFX& proc; Look& look; int selected = 0, dragging = -1; float y[tfx::kModules] {};
    std::function<void(int)> onSelect;
    static constexpr int rowH = 44;
    Rack(TearedFX& p, Look& l) : proc(p), look(l) { auto o = p.getOrder(); for (int i = 0; i < tfx::kModules; ++i) y[o[(size_t) i]] = (float) (i * rowH); }
    bool isOn(int m) const { return proc.apvts.getRawParameterValue(mid(m, "on"))->load() > 0.5f; }
    int rowAt(int py) const { return jlimit(0, tfx::kModules - 1, py / rowH); }
    void tick() { auto o = proc.getOrder(); for (int i = 0; i < tfx::kModules; ++i) { auto& v = y[o[(size_t) i]]; v += ((float) (i * rowH) - v) * 0.35f; } repaint(); }
    void mouseDown(const MouseEvent& e) override {
        const int m = proc.getOrder()[(size_t) rowAt(e.y)];
        if (e.x < 40) { proc.setParam(mid(m, "on"), isOn(m) ? 0.0f : 1.0f); dragging = -1; }
        else dragging = m;
        selected = m; if (onSelect) onSelect(m); repaint();
    }
    void mouseDrag(const MouseEvent& e) override {
        if (dragging < 0) return;
        auto o = proc.getOrder();
        int from = 0; for (int i = 0; i < tfx::kModules; ++i) if (o[(size_t) i] == dragging) from = i;
        const int to = rowAt(e.y);
        if (to == from) return;
        for (int i = from; i != to; i += to > from ? 1 : -1) std::swap(o[(size_t) i], o[(size_t) (i + (to > from ? 1 : -1))]);
        proc.engine.order = tfx::packOrder(o);
    }
    void mouseUp(const MouseEvent&) override { dragging = -1; }
    void paint(Graphics& g) override {
        for (int m = 0; m < tfx::kModules; ++m) {
            auto r = Rectangle<float>(0, y[m], (float) getWidth(), rowH - 4.0f);
            const bool sel = m == selected, on = isOn(m);
            g.setGradientFill(ColourGradient(sel ? hue(m).withAlpha(0.32f) : kPanel.brighter(0.05f), 0, r.getY(), kPanel.darker(0.2f), r.getRight(), r.getY(), false));
            g.fillRoundedRectangle(r, 10);
            g.setColour(sel ? hue(m) : kLine); g.drawRoundedRectangle(r.reduced(0.5f), 10, sel ? 1.6f : 1.0f);
            auto dot = Rectangle<float>(13, r.getCentreY() - 7, 14, 14);
            if (on) { g.setColour(hue(m).withAlpha(0.3f)); g.fillEllipse(dot.expanded(5)); g.setColour(hue(m)); g.fillEllipse(dot); }
            else { g.setColour(kDim); g.drawEllipse(dot, 1.5f); }
            g.setColour(on ? kText : kDim); g.setFont(makeFont(look.fonts.head, 19));
            g.drawText(kNames[m], r.withTrimmedLeft(44).toNearestInt(), Justification::centredLeft);
            g.setColour(kDim.withAlpha(0.6f));
            for (int i = 0; i < 3; ++i) g.fillRect(r.getRight() - 24, r.getCentreY() - 6 + i * 5, 12.0f, 1.5f);
        }
    }
};

// water ripples on every click
struct Ripples : Component, private Timer {
    struct R { Point<float> p; float t; };
    std::vector<R> list;
    Ripples() { setInterceptsMouseClicks(false, false); }
    void add(Point<float> p) { list.push_back({ p, 0 }); if (!isTimerRunning()) startTimerHz(60); }
    void timerCallback() override {
        for (auto& r : list) r.t += 0.035f;
        list.erase(std::remove_if(list.begin(), list.end(), [](const R& r) { return r.t >= 1; }), list.end());
        if (list.empty()) stopTimer();
        repaint();
    }
    void paint(Graphics& g) override {
        for (auto& r : list) {
            const float a = 1 - r.t, e = 1 - a * a;
            for (int k = 0; k < 2; ++k) {
                const float rad = 6 + e * (46 - k * 18);
                g.setColour((k ? kViolet : kAqua).withAlpha(a * 0.85f)); g.drawEllipse(r.p.x - rad, r.p.y - rad, rad * 2, rad * 2, 2.5f * a + 0.5f);
            }
            for (int i = 0; i < 7; ++i) {
                const float ang = i * MathConstants<float>::twoPi / 7, d = e * 34, s = 6 * a;
                g.setColour(kAqua.withAlpha(a)); g.fillEllipse(r.p.x + std::cos(ang) * d - s / 2, r.p.y + std::sin(ang) * d + r.t * r.t * 16 - s / 2, s, s);
            }
        }
    }
};

// opening animation: the drop falls, splashes, then the title appears
struct Splash : Component, private Timer {
    Look& look; Image drop; double start = Time::getMillisecondCounterHiRes();
    Splash(Look& l) : look(l) {
        auto img = ImageCache::getFromMemory(BinaryData::splash_png, BinaryData::splash_pngSize);
        int x0 = img.getWidth(), y0 = img.getHeight(), x1 = 0, y1 = 0; // trim transparent border
        for (int y = 0; y < img.getHeight(); y += 2) for (int x = 0; x < img.getWidth(); x += 2)
            if (img.getPixelAt(x, y).getAlpha() > 20) { x0 = jmin(x0, x); y0 = jmin(y0, y); x1 = jmax(x1, x); y1 = jmax(y1, y); }
        drop = x1 > x0 ? img.getClippedImage({ x0, y0, x1 - x0 + 1, y1 - y0 + 1 }) : img;
        startTimerHz(60);
    }
    float now() const { return (float) ((Time::getMillisecondCounterHiRes() - start) / 1000.0); }
    void mouseDown(const MouseEvent&) override { stopTimer(); setVisible(false); }
    void timerCallback() override { if (now() > 3.0f) { stopTimer(); setVisible(false); } repaint(); }
    void paint(Graphics& g) override {
        const float t = now(), W = (float) getWidth(), H = (float) getHeight();
        g.setOpacity(1.0f);
        const float alpha = t < 2.5f ? 1.0f : jmax(0.0f, 1 - (t - 2.5f) * 2);
        g.beginTransparencyLayer(alpha);
        g.setGradientFill(ColourGradient(Colour(0xff12306a), W / 2, H * 0.45f, Colour(0xff030611), 0, 0, true));
        g.fillAll();
        const float hit = 0.7f, land = H * 0.6f, dh = 230, dw = dh * drop.getWidth() / (float) jmax(1, drop.getHeight());
        float fall = jmin(1.0f, t / hit), bottom = -20 + (land + 20) * fall * fall, sx = 1, sy = 1;
        if (t < hit) { sy = 1 + fall * 0.18f; sx = 1 - fall * 0.1f; }
        else { const float u = t - hit, k = std::exp(-u * 5) * std::cos(u * 20); sx = 1 + 0.35f * k; sy = 1 - 0.3f * k; }
        if (t >= hit) {
            const float u = t - hit;
            for (int i = 0; i < 4; ++i) {
                const float v = u - i * 0.16f;
                if (v <= 0 || v > 1.2f) continue;
                const float rw = 40 + v * 420;
                g.setColour(kAqua.withAlpha(0.8f * (1 - v / 1.2f))); g.drawEllipse(W / 2 - rw / 2, land - rw * 0.11f, rw, rw * 0.22f, 3);
            }
            for (int i = 0; i < 28; ++i) {
                const float vx = (i - 13.5f) * 22 + std::sin(i * 7.3f) * 30, vy = -220 - 180 * std::abs(std::sin(i * 3.1f));
                const float px = W / 2 + vx * u, py = land + vy * u + 520 * u * u, s = jmax(0.0f, 10 - u * 6);
                if (py < land + 30) { g.setColour(kAqua.interpolatedWith(Colours::white, (i % 3) * 0.3f)); g.fillEllipse(px - s / 2, py - s / 2, s, s * 1.3f); }
            }
        }
        g.setOpacity(1.0f);
        g.drawImage(drop, Rectangle<float>(W / 2 - dw * sx / 2, bottom - dh * sy, dw * sx, dh * sy));
        const float tt = jlimit(0.0f, 1.0f, (t - 1.0f) * 2.0f);
        if (tt > 0) {
            g.setGradientFill(ColourGradient(kAqua.withAlpha(tt), W / 2 - 180, 0, kPink.withAlpha(tt), W / 2 + 180, 0, false));
            g.setFont(makeFont(look.fonts.title, 72));
            g.drawText("TearedFX", Rectangle<float>(0, land + 36 + (1 - tt) * 30, W, 80), Justification::centred);
            g.setColour(kDim.withAlpha(tt)); g.setFont(makeFont(look.fonts.head, 20));
            g.drawText("T E A R E D T E C H", Rectangle<float>(0, land + 112, W, 30), Justification::centred);
        }
        g.endTransparencyLayer();
    }
};

constexpr int kW = 1100, kH = 700;

struct MainView : Component, private Timer {
    TearedFX& proc; Look& look;
    Rack rack; CurveView curve;
    TextButton link1 { "@ch2ce" }, link2 { "@llosemynumber" }, prev { "<" }, next { ">" }, split { "3-BAND SPLIT" },
               comp { "COMPRESSOR" }, sc { "EXT SIDECHAIN" }, bandBtn[3], shapeBtn[tfx::numShapes], smooth { "SMOOTH" };
    ComboBox presetBox, mode, rate, trig;
    Knob knob[6], global[8];
    std::unique_ptr<AudioProcessorValueTreeState::ButtonAttachment> splitAtt, compAtt, scAtt;
    std::unique_ptr<AudioProcessorValueTreeState::ComboBoxAttachment> modeAtt, rateAtt, trigAtt;
    int band = 0, shownPreset = -1;

    MainView(TearedFX& p, Look& l) : proc(p), look(l), rack(p, l), curve(p, l) {
        for (auto* c : std::initializer_list<Component*> { &rack, &curve, &link1, &link2, &prev, &next, &split, &comp, &sc, &smooth, &presetBox, &mode, &rate, &trig })
            addAndMakeVisible(c);
        link1.onClick = [] { URL("https://www.instagram.com/ch2ce/").launchInDefaultBrowser(); };
        link2.onClick = [] { URL("https://www.instagram.com/llosemynumber/").launchInDefaultBrowser(); };
        for (int i = 0; i < (int) tfx::presets().size(); ++i) presetBox.addItem(tfx::presets()[(size_t) i].name, i + 1);
        presetBox.setSelectedId(proc.preset + 1, dontSendNotification);
        presetBox.onChange = [this] { proc.loadPreset(presetBox.getSelectedId() - 1); select(proc.getOrder()[0]); };
        auto step = [this](int d) { const int n = (int) tfx::presets().size(); presetBox.setSelectedId((proc.preset + d + n) % n + 1, sendNotificationSync); };
        prev.onClick = [step] { step(-1); }; next.onClick = [step] { step(1); };
        const char* bn[] = { "LOW", "MID", "HIGH" };
        for (int b = 0; b < 3; ++b) { addAndMakeVisible(bandBtn[b]); bandBtn[b].setButtonText(bn[b]); bandBtn[b].onClick = [this, b] { band = b; refreshBand(); }; }
        const char* sn[] = { "FLAT", "DUCK", "UP", "DOWN", "SINE", "GATE", "TRI", "HALF", "STAIRS" };
        for (int s = 0; s < tfx::numShapes; ++s) {
            addAndMakeVisible(shapeBtn[s]); shapeBtn[s].setButtonText(sn[s]);
            shapeBtn[s].onClick = [this, s] { proc.setShape(curve.module, curve.band, s); curve.repaint(); };
        }
        smooth.onClick = [this] {
            auto& c = proc.engine.curve[curve.module][curve.band];
            std::array<float, tfx::kCurve> t; for (int i = 0; i < tfx::kCurve; ++i) t[(size_t) i] = c.get(i);
            for (int i = 0; i < tfx::kCurve; ++i) { float s = 0; for (int k = -3; k <= 3; ++k) s += t[(size_t) ((i + k + tfx::kCurve) % tfx::kCurve)]; c.set(i, s / 7); }
        };
        split.setClickingTogglesState(true); comp.setClickingTogglesState(true); sc.setClickingTogglesState(true);
        splitAtt = nullptr;
        compAtt = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment>(p.apvts, "comp", comp);
        scAtt = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment>(p.apvts, "sc", sc);
        for (auto& k : knob) addAndMakeVisible(k);
        const char* ids[] = { "xlow", "xhigh", "thrlo", "thrmd", "thrhi", "ratio", "sens", "out" };
        const char* nm[] = { "LOW XOVER", "HIGH XOVER", "COMP LOW", "COMP MID", "COMP HIGH", "RATIO", "HIT SENS", "OUTPUT" };
        for (int i = 0; i < 8; ++i) { addAndMakeVisible(global[i]); global[i].bind(p.apvts, ids[i], nm[i], i < 2 ? kAqua : i < 6 ? kViolet : kPink); }
        rack.onSelect = [this](int m) { select(m); };

        link1.setBounds(16, 20, 100, 32); link2.setBounds(122, 20, 160, 32);
        prev.setBounds(772, 20, 32, 32); presetBox.setBounds(810, 20, 236, 32); next.setBounds(1052, 20, 32, 32);
        rack.setBounds(16, 82, 196, 11 * Rack::rowH);
        for (int b = 0; b < 3; ++b) bandBtn[b].setBounds(226 + b * 72, 82, 68, 28);
        split.setBounds(448, 82, 130, 28);
        curve.setBounds(226, 116, 858, 270);
        for (int s = 0; s < tfx::numShapes; ++s) shapeBtn[s].setBounds(226 + s * 86, 394, 80, 26);
        smooth.setBounds(1004, 394, 80, 26);
        mode.setBounds(242, 444, 150, 28); rate.setBounds(242, 484, 150, 28); trig.setBounds(242, 524, 150, 28);
        for (int i = 0; i < 6; ++i) knob[i].setBounds(420 + i * 108, 440, 100, 118);
        for (int i = 0; i < 8; ++i) global[i].setBounds(30 + i * 108, 582, 100, 104);
        comp.setBounds(910, 596, 160, 32); sc.setBounds(910, 640, 160, 32);
        select(p.getOrder()[0]);
        startTimerHz(30);
    }

    void select(int m) {
        rack.selected = curve.module = m;
        proc.engine.scopeModule = m;
        modeAtt.reset(); rateAtt.reset(); trigAtt.reset(); splitAtt.reset();
        auto fill = [this, m](ComboBox& box, const char* k, std::unique_ptr<AudioProcessorValueTreeState::ComboBoxAttachment>& a) {
            box.clear(dontSendNotification);
            if (auto* c = dynamic_cast<AudioParameterChoice*>(proc.apvts.getParameter(mid(m, k)))) box.addItemList(c->choices, 1);
            a = std::make_unique<AudioProcessorValueTreeState::ComboBoxAttachment>(proc.apvts, mid(m, k), box);
        };
        fill(mode, "mode", modeAtt); fill(rate, "rate", rateAtt); fill(trig, "trig", trigAtt);
        splitAtt = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment>(proc.apvts, mid(m, "split"), split);
        const char* keys[] = { "mix", "p1", "p2", "lo", "md", "hi" };
        const String titles[] = { "MIX", kP1[m], kP2[m], "LOW AMT", "MID AMT", "HIGH AMT" };
        for (int i = 0; i < 6; ++i) knob[i].bind(proc.apvts, mid(m, keys[i]), titles[i], hue(m));
        refreshBand(); repaint();
    }
    void refreshBand() {
        const bool on = split.getToggleState();
        curve.band = on ? band : 0;
        proc.engine.scopeBand = curve.band;
        for (int b = 0; b < 3; ++b) { bandBtn[b].setToggleState(on && b == band, dontSendNotification); bandBtn[b].setEnabled(on); bandBtn[b].setAlpha(on ? 1.0f : 0.35f); }
        for (int i = 3; i < 6; ++i) { knob[i].setEnabled(on); knob[i].setAlpha(on ? 1.0f : 0.35f); }
        curve.repaint();
    }
    void timerCallback() override {
        if ((split.getToggleState() ? band : 0) != curve.band || bandBtn[0].isEnabled() != split.getToggleState()) refreshBand();
        if (shownPreset != proc.preset) { shownPreset = proc.preset; presetBox.setSelectedId(shownPreset + 1, dontSendNotification); }
        rack.tick(); curve.repaint();
    }
    void paint(Graphics& g) override {
        g.setGradientFill(ColourGradient(Colour(0xff101c45), 0, 0, kInk, (float) kW * 0.6f, (float) kH, false));
        g.fillAll();
        g.setGradientFill(ColourGradient(kViolet.withAlpha(0.22f), 950, 0, kViolet.withAlpha(0.0f), 700, 300, true));
        g.fillAll();
        g.setGradientFill(ColourGradient(kAqua, 420, 14, kPink, 680, 54, false));
        g.setFont(makeFont(look.fonts.title, 42));
        g.drawText("TearedFX", 300, 8, 500, 48, Justification::centred);
        g.setColour(kDim); g.setFont(makeFont(look.fonts.head, 13));
        g.drawText("T E A R E D T E C H", 300, 52, 500, 18, Justification::centred);
        panel(g, { 226, 430, 858, 138 });
        panel(g, { 16, 576, 1068, 112 });
    }
};
} // namespace

struct TearedEditor : AudioProcessorEditor {
    Look look; MainView view; Ripples ripples; Splash splash;
    struct Clicks : MouseListener {
        TearedEditor& ed;
        Clicks(TearedEditor& e) : ed(e) {}
        void mouseDown(const MouseEvent& e) override {
            auto* c = e.eventComponent;
            if (dynamic_cast<Button*>(c) || dynamic_cast<ComboBox*>(c) || dynamic_cast<Rack*>(c) || dynamic_cast<ComboBox*>(c->getParentComponent()))
                ed.ripples.add(ed.view.getLocalPoint(c, e.position));
        }
    } clicks { *this };

    TearedEditor(TearedFX& p) : AudioProcessorEditor(p), view(p, look), splash(look) {
        setLookAndFeel(&look);
        addAndMakeVisible(view);
        view.addAndMakeVisible(ripples); view.addAndMakeVisible(splash);
        view.setBounds(0, 0, kW, kH); ripples.setBounds(view.getLocalBounds()); splash.setBounds(view.getLocalBounds());
        view.addMouseListener(&clicks, true);
        setResizable(true, true);
        getConstrainer()->setFixedAspectRatio((double) kW / kH);
        setResizeLimits(kW * 6 / 10, kH * 6 / 10, kW * 2, kH * 2);
        setSize(kW, kH);
    }
    ~TearedEditor() override { view.removeMouseListener(&clicks); setLookAndFeel(nullptr); }
    void resized() override { view.setTransform(AffineTransform::scale((float) getWidth() / kW)); }
};

AudioProcessorEditor* TearedFX::createEditor() { return new TearedEditor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new TearedFX(); }
