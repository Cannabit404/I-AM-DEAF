#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace
{
    const juce::Colour accentBlue   (0xFF2E6DF6);
    const juce::Colour accentBlueLt (0xFF7FA8FF);
    const juce::Colour accentGreen  (0xFF4CAF50);
    const juce::Colour accentGreenLt(0xFFA5D6A7);
    const juce::Colour panelBg      (0xFF1E1E22);
    const juce::Colour windowBg     (0xFF141417);
    const juce::Colour trackBg      (0xFF35353C);

    // Three-band scope colour scheme: main ("bass") = orange, sidechain = red,
    // cancellation highlight = blue. The accent colours above stay for UI chrome.
    const juce::Colour traceMain   (0xFFFF9800);  // orange
    const juce::Colour traceMainLt (0xFFFFCC80);  // light orange
    const juce::Colour traceSc     (0xFFF44336);  // red
    const juce::Colour traceScLt   (0xFFEF9A9A);  // light red
    const juce::Colour cancelCol   (0xFF42A5F5);  // blue cancellation glow

    //========================================================================
    // Dark look & feel for all standard buttons
    //========================================================================
    class DeafLookAndFeel : public juce::LookAndFeel_V4
    {
    public:
        void drawButtonBackground (juce::Graphics& g, juce::Button& b,
                                   const juce::Colour&,
                                   bool highlighted, bool down) override
        {
            auto r = b.getLocalBounds().toFloat();

            auto fill = b.getToggleState() ? accentBlue
                                           : (highlighted ? juce::Colour (0xFF3A3A42)
                                                          : juce::Colour (0xFF2A2A30));
            if (down)
                fill = fill.darker (0.3f);

            g.setColour (fill);
            g.fillRoundedRectangle (r, 6.0f);
            g.setColour (juce::Colours::white.withAlpha (0.08f));
            g.drawRoundedRectangle (r.reduced (0.5f), 6.0f, 1.0f);
        }

        void drawButtonText (juce::Graphics& g, juce::TextButton& b,
                             bool, bool) override
        {
            g.setFont (juce::Font (juce::FontOptions (13.0f)));
            g.setColour (juce::Colours::white.withAlpha (b.isEnabled() ? 0.95f : 0.35f));

            const int indent = juce::jmin (8, b.getWidth() / 8);
            g.drawFittedText (b.getButtonText(),
                              indent, 0, b.getWidth() - indent * 2, b.getHeight(),
                              juce::Justification::centred, 1);
        }
    };

    DeafLookAndFeel deafLookAndFeel; // single shared instance

    //========================================================================
    // Factory presets: name + parameter values (threshold dB, ratio param,
    // attack ms, release ms, mix %, output dB)
    //========================================================================
    struct Preset
    {
        juce::String name;
        float threshold, ratio, attack, release, mix, output;
    };

    const Preset factoryPresets[] =
    {
        { "Default",         -24.0f, 632.0f,   3.0f, 120.0f, 100.0f,  0.0f }, // ~400:1
        { "Vocal Ducker",    -30.0f, 139.0f,   5.0f, 150.0f, 100.0f,  0.0f }, // ~20:1
        { "Subtle Glue",     -18.0f,  32.0f,  15.0f, 250.0f, 100.0f, -1.0f }, // ~2:1
        { "Pumping",         -36.0f, 632.0f,   1.0f, 400.0f, 100.0f,  0.0f }, // ~400:1
        { "Limiter",         -42.0f, 999.0f,   2.0f,  80.0f, 100.0f,  2.0f }, // 1:inf
    };

    //========================================================================
    // Scope time-window presets. Beat-based presets (beats > 0) are sized
    // from the host tempo; ms-based presets are fixed.
    struct WindowPreset
    {
        juce::String name;
        double beats; // > 0: beat-based window
        double ms;    // used when beats == 0
    };

    const WindowPreset windowPresets[] =
    {
        { "0.5 beat",       0.5,   0 },
        { "1 beat",         1.0,   0 },
        { "2 beats",        2.0,   0 },
        { "4 beats",        4.0,   0 },
        { "8 beats",        8.0,   0 },
        { "50 ms",          0.0,  50 },
        { "100 ms",         0.0, 100 },
        { "250 ms",         0.0, 250 },
        { "500 ms",         0.0, 500 },
    };

    constexpr int numWindowPresets = (int) (sizeof (windowPresets) / sizeof (windowPresets[0]));

    //========================================================================
    // Matrix rain: glyph tables + font pick. Katakana when a CJK font can
    // actually render it (probe-render a glyph and check the width), plain
    // ASCII otherwise - never boxes.
    std::vector<std::string> buildGlyphs (bool katakana)
    {
        std::vector<std::string> glyphs;

        if (katakana)
        {
            for (int c = 0x30A1; c <= 0x30F6; ++c)   // ァ .. ヶ
            {
                std::string s;
                s += (char) (0xE0 | (c >> 12));
                s += (char) (0x80 | ((c >> 6) & 0x3F));
                s += (char) (0x80 | (c & 0x3F));
                glyphs.push_back (std::move (s));
            }
        }
        else
        {
            for (int c = 33; c <= 126; ++c)
                glyphs.emplace_back (1, (char) c);
        }

        return glyphs;
    }

    const std::vector<std::string>& katakanaGlyphs()
    {
        static const std::vector<std::string> t = buildGlyphs (true);
        return t;
    }

    const std::vector<std::string>& asciiGlyphs()
    {
        static const std::vector<std::string> t = buildGlyphs (false);
        return t;
    }

    constexpr int katakanaGlyphCount = 0x30F6 - 0x30A1 + 1;
    constexpr int asciiGlyphCount    = 126 - 33 + 1;

    juce::Font pickRainFont (bool& outKatakana)
    {
        const char* families[] = { "Meiryo", "Yu Gothic UI", "Yu Gothic",
                                   "MS Gothic", "Noto Sans CJK JP",
                                   "Noto Sans Mono CJK JP" };

        const juce::String probe = juce::String::fromUTF8 ("\xE3\x82\xA2"); // ア

        for (const char* f : families)
        {
            const juce::Font test (juce::FontOptions (juce::String (f), 12.0f, 0));

            if (juce::GlyphArrangement::getStringWidth (test, probe) > 0.5f)
            {
                outKatakana = true;
                return juce::Font (juce::FontOptions (juce::String (f), 11.0f, 0));
            }
        }

        outKatakana = false;
        return juce::Font (juce::FontOptions (11.0f));
    }

    //========================================================================
    // Scope rendering helpers
    //
    // PlaneAccess reads the six scope planes (dryL, dryR, outL, outR, scL,
    // scR) by absolute sample position, either from the editor-side ring
    // mirror or from contiguous frozen/preview buffers.
    struct PlaneAccess
    {
        const float* planes[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
        int len = 0;              // samples per plane
        int64_t base = 0;         // absolute position stored at index 0 (non-ring mode)
        bool ring = false;        // index = abs mod len
        int64_t validFrom = 0;    // oldest absolute position holding valid data
        int64_t validTo = 0;      // one past the newest absolute position

        float at (int ch, int64_t abs) const
        {
            if (planes[ch] == nullptr || len <= 0 || abs < validFrom || abs >= validTo)
                return 0.0f;

            const int64_t i = ring ? (((abs % len) + len) % len) : (abs - base);
            if (i < 0 || i >= len)
                return 0.0f;

            return planes[ch][(size_t) i];
        }
    };

    // One trace resampled to exactly one column (pixel) of the scope width.
    // Zoomed out (>= 2 samples per column): per-column min/max envelope.
    // Zoomed in: linear interpolation at the column centre.
    struct TraceColumns
    {
        bool envelope = false;
        std::vector<float> vals;            // size W (interpolation mode)
        std::vector<float> mins, maxs;      // size W (envelope mode)
        std::vector<float> cancels;         // size W, summed traces only: 0..1

        void prepare (int w, bool env)
        {
            envelope = env;
            vals.assign ((size_t) w, 0.0f);
            cancels.assign ((size_t) w, 0.0f);
            if (env)
            {
                mins.assign ((size_t) w, 0.0f);
                maxs.assign ((size_t) w, 0.0f);
            }
            else
            {
                mins.clear();
                maxs.clear();
            }
        }

        float peak() const
        {
            float p = 0.0f;
            if (envelope)
            {
                for (int c = 0; c < (int) vals.size(); ++c)
                    p = std::max ({ p, std::abs (mins[(size_t) c]), std::abs (maxs[(size_t) c]) });
            }
            else
            {
                for (float v : vals)
                    p = std::max (p, std::abs (v));
            }
            return p;
        }
    };

    void fillTraceColumns (const PlaneAccess& src, int chL, int chR, bool sum,
                           double startAbs, double nSamples, int W, TraceColumns& out,
                           const float* fastL = nullptr, const float* fastR = nullptr,
                           int64_t fastBase = 0)
    {
        const double spc = nSamples / (double) W;   // samples per column
        const bool envelope = spc >= 2.0;
        out.prepare (W, envelope);

        // Contiguous fast path: raw pointers when the window lies inside the
        // source without wrap - skips the per-sample modulo + bounds checks.
        const float* fL = fastL;
        const float* fR = fastR;

        auto readL = [&] (int64_t i) -> float
        { return fL != nullptr ? fL[(size_t) (i - fastBase)] : src.at (chL, i); };

        auto readR = [&] (int64_t i) -> float
        { return fR != nullptr ? fR[(size_t) (i - fastBase)] : src.at (chR, i); };

        for (int c = 0; c < W; ++c)
        {
            const double a = startAbs + (double) c * spc;
            const double b = a + spc;

            if (envelope)
            {
                const int64_t i0 = (int64_t) std::floor (a);
                const int64_t i1 = (int64_t) std::ceil (b);

                float mn = std::numeric_limits<float>::max();
                float mx = -std::numeric_limits<float>::max();
                float peakL = 0.0f, peakR = 0.0f;

                for (int64_t i = i0; i < i1; ++i)
                {
                    const float vL = readL (i);
                    const float v  = sum ? 0.5f * (vL + readR (i)) : vL;

                    mn = std::min (mn, v);
                    mx = std::max (mx, v);

                    if (sum)
                    {
                        peakL = std::max (peakL, std::abs (vL));
                        peakR = std::max (peakR, std::abs (readR (i)));
                    }
                }

                if (i1 <= i0) { mn = 0.0f; mx = 0.0f; }

                out.mins[(size_t) c] = mn;
                out.maxs[(size_t) c] = mx;

                if (sum)
                {
                    // Cancellation: the mono sum collapses relative to the
                    // individual channels (L and R out of phase, e.g. kick
                    // vs. sub/bass). 0 = in phase / mono, 1 = full cancel.
                    const float denom = (peakL + peakR) * 0.5f;
                    if (denom > 0.005f)
                    {
                        const float sumPeak = std::max (std::abs (mn), std::abs (mx));
                        out.cancels[(size_t) c] =
                            juce::jlimit (0.0f, 1.0f, 1.0f - sumPeak / denom);
                    }
                }
            }
            else
            {
                const double p = (a + b) * 0.5;      // column centre
                const int64_t i = (int64_t) std::floor (p);
                const float f = (float) (p - (double) i);

                const float vL0 = readL (i),       vL1 = readL (i + 1);
                const float v0  = sum ? 0.5f * (vL0 + readR (i))     : vL0;
                const float v1  = sum ? 0.5f * (vL1 + readR (i + 1)) : vL1;

                out.vals[(size_t) c] = v0 + (v1 - v0) * f;

                if (sum)
                {
                    const float vR0 = readR (i), vR1 = readR (i + 1);
                    const float vLc = vL0 + (vL1 - vL0) * f;
                    const float vRc = vR0 + (vR1 - vR0) * f;
                    const float denom = std::abs (vLc) + std::abs (vRc);

                    if (denom > 0.01f)
                        out.cancels[(size_t) c] =
                            juce::jlimit (0.0f, 1.0f, 1.0f - std::abs (vLc + vRc) / denom);
                }
            }
        }

        // Smooth the cancellation curve (forward + backward EMA) so the glow
        // band has stable edges instead of flickering column to column.
        if (sum && W > 0)
        {
            float s = out.cancels.front ();
            for (int c = 0; c < W; ++c)
            {
                s = 0.5f * s + 0.5f * out.cancels[(size_t) c];
                out.cancels[(size_t) c] = s;
            }

            s = out.cancels.back ();
            for (int c = W - 1; c >= 0; --c)
            {
                s = 0.5f * s + 0.5f * out.cancels[(size_t) c];
                out.cancels[(size_t) c] = s;
            }
        }
    }
} // namespace

//==============================================================================
//  Knob
//==============================================================================
Knob::Knob (juce::AudioProcessorValueTreeState& vts,
            const juce::String& paramID,
            juce::String title,
            float defaultValue,
            std::function<juce::String (float)> valueText)
    : param (dynamic_cast<juce::AudioParameterFloat*> (vts.getParameter (paramID))),
      title (std::move (title)),
      valueText (std::move (valueText)),
      defaultValue (defaultValue)
{
    setInterceptsMouseClicks (true, true);
}

void Knob::paint (juce::Graphics& g)
{
    const float w = (float) getWidth();
    const float h = (float) getHeight();

    const float cx     = w * 0.5f;
    const float cy     = h * 0.36f;
    const float radius = juce::jmin (w * 0.34f, h * 0.30f);

    // Knob arc: 7:30 position -> clockwise through 12:00 -> 4:30 position.
    // addCentredArc uses 0 = 12 o'clock, clockwise positive.
    constexpr float startA = juce::MathConstants<float>::pi * 1.25f;
    constexpr float spanA  = juce::MathConstants<float>::pi * 1.5f;

    float norm = 0.5f;
    if (param != nullptr)
        norm = param->getNormalisableRange().convertTo0to1 (param->get());
    norm = juce::jlimit (0.0f, 1.0f, norm);

    // Track
    juce::Path track;
    track.addCentredArc (cx, cy, radius, radius, 0.0f, startA, startA + spanA, true);
    g.setColour (trackBg);
    g.strokePath (track, juce::PathStrokeType (5.0f,
                     juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Value arc
    const float valueA = startA + norm * spanA;
    juce::Path arc;
    arc.addCentredArc (cx, cy, radius, radius, 0.0f, startA, valueA, true);
    g.setColour (hovering ? accentBlueLt : accentBlue);
    g.strokePath (arc, juce::PathStrokeType (5.0f,
                     juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Body
    g.setColour (juce::Colour (0xFF26262C));
    g.fillEllipse (cx - radius * 0.62f, cy - radius * 0.62f,
                   radius * 1.24f, radius * 1.24f);

    // Pointer
    const float px = std::sin (valueA), py = -std::cos (valueA);
    g.setColour (juce::Colours::white.withAlpha (0.9f));
    g.drawLine (cx + px * radius * 0.30f, cy + py * radius * 0.30f,
                cx + px * radius * 0.82f, cy + py * radius * 0.82f, 2.5f);

    // Title (font scales down on narrow knobs so labels like "Front Cut" fit)
    const float titleFs = juce::jlimit (8.5f, 11.5f, (float) w / 6.0f);
    g.setColour (juce::Colours::white.withAlpha (0.85f));
    g.setFont (juce::Font (juce::FontOptions (titleFs)));
    g.drawFittedText (title, 0, (int) h - 26, (int) w, 13,
                      juce::Justification::centred, 1);

    // Live value while hovering
    if (hovering && param != nullptr && valueText)
    {
        g.setColour (accentBlueLt);
        g.setFont (juce::Font (juce::FontOptions (titleFs, juce::Font::bold)));
        g.drawFittedText (valueText (param->get()), 0, (int) h - 13, (int) w, 12,
                          juce::Justification::centred, 1);
    }
}

void Knob::mouseEnter (const juce::MouseEvent&)
{
    hovering = true;
    repaint();
}

void Knob::mouseExit (const juce::MouseEvent&)
{
    hovering = false;
    repaint();
}

void Knob::mouseDown (const juce::MouseEvent& e)
{
    if (param == nullptr) return;

    toFront (true);
    dragStartY    = e.getPosition().getY();
    dragStartNorm = param->getNormalisableRange().convertTo0to1 (param->get());
    param->beginChangeGesture();
}

void Knob::mouseDrag (const juce::MouseEvent& e)
{
    if (param == nullptr) return;

    // Drag up = increase; Shift for fine control
    const float dy        = (float) (dragStartY - e.getPosition().getY());
    const float sensitivity = e.mods.isShiftDown() ? 0.001f : 0.005f;
    const float newNorm = juce::jlimit (0.0f, 1.0f, dragStartNorm + dy * sensitivity);

    param->setValueNotifyingHost (newNorm);
}

void Knob::mouseUp (const juce::MouseEvent&)
{
    if (param == nullptr) return;
    param->endChangeGesture();
}

void Knob::mouseDoubleClick (const juce::MouseEvent&)
{
    if (param == nullptr) return;
    param->setValueNotifyingHost (param->getNormalisableRange().convertTo0to1 (defaultValue));
}

void Knob::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    if (param == nullptr) return;

    // JUCE convention (same as juce::Slider): positive deltaY = wheel away from
    // the user = increase. One Windows notch is ~0.47, so 0.1 gives ~4.7% per
    // notch; holding Shift gives fine control.
    const float raw = (std::abs (wheel.deltaX) > std::abs (wheel.deltaY)) ? -wheel.deltaX
                                                                          :  wheel.deltaY;
    const float step = raw * (wheel.isReversed ? -1.0f : 1.0f)
                       * (e.mods.isShiftDown() ? 0.02f : 0.1f);

    const auto& range = param->getNormalisableRange();
    const float norm  = range.convertTo0to1 (param->get());
    param->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, norm + step));
}

//==============================================================================
//  SegToggle
//==============================================================================
SegToggle::SegToggle (juce::AudioProcessorValueTreeState& vts,
                      const juce::String& paramID,
                      juce::String optionA,
                      juce::String optionB)
    : param (dynamic_cast<juce::AudioParameterFloat*> (vts.getParameter (paramID))),
      optionA (std::move (optionA)),
      optionB (std::move (optionB))
{
}

void SegToggle::paint (juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();

    // Background
    g.setColour (juce::Colour (0xFF1B1B1F));
    g.fillRoundedRectangle (r, 6.0f);

    // Active half
    int index = 0;
    if (param != nullptr)
        index = (param->get() >= 0.5f) ? 1 : 0;

    auto half = r.withWidth (r.getWidth() * 0.5f);
    if (index == 1)
        half = half.withX (half.getX() + r.getWidth() * 0.5f);

    g.setColour (accentBlue);
    g.fillRoundedRectangle (half.reduced (2.0f), 5.0f);

    // Labels
    g.setFont (juce::Font (juce::FontOptions (12.0f)));
    g.setColour (juce::Colours::white.withAlpha (0.55f));
    g.drawFittedText (optionA, (int) r.getX(), (int) r.getY(),
                      (int) (r.getWidth() * 0.5f), (int) r.getHeight(),
                      juce::Justification::centred, 1);
    g.setColour (juce::Colours::white);
    g.drawFittedText (optionB, (int) (r.getX() + r.getWidth() * 0.5f), (int) r.getY(),
                      (int) (r.getWidth() * 0.5f), (int) r.getHeight(),
                      juce::Justification::centred, 1);
}

void SegToggle::mouseDown (const juce::MouseEvent& e)
{
    if (param == nullptr) return;

    const int index = (e.getPosition().getX() < getWidth() / 2) ? 0 : 1;
    param->setValueNotifyingHost (static_cast<float> (index)); // range is 0..1
    repaint();
}

//==============================================================================
//  IAMDeafAudioProcessorEditor
//==============================================================================
IAMDeafAudioProcessorEditor::IAMDeafAudioProcessorEditor (IAMDeafAudioProcessor& p)
    : juce::AudioProcessorEditor (p),
      audioProcessor (p),
      apvts (p.apvts),
      autoScale (1.0f),
      grSmoothed (0.0f),
      knobThreshold (apvts, IAMDeafAudioProcessor::thresholdID, "Threshold", -24.0f,
                     [](float v) { return juce::String (v, 1) + " dB"; }),
      knobRatio (apvts, IAMDeafAudioProcessor::ratioID, "Ratio", 200.0f,
                 [](float v) { return IAMDeafAudioProcessor::ratioText (v); }),
      knobAttack (apvts, IAMDeafAudioProcessor::attackID, "Attack", 3.0f,
                  [](float v) { return juce::String (v, 1) + " ms"; }),
      knobRelease (apvts, IAMDeafAudioProcessor::releaseID, "Release", 120.0f,
                   [](float v) { return juce::String (v, 0) + " ms"; }),
      knobTail (apvts, IAMDeafAudioProcessor::tailCutID, "Tail Cut", 0.0f,
                [](float v) { return v < 0.5f ? juce::String ("off")
                                              : juce::String (v, 0) + " ms"; }),
      knobFront (apvts, IAMDeafAudioProcessor::frontCutID, "Front Cut", 0.0f,
                 [](float v) { return v < 0.5f ? juce::String ("off")
                                               : juce::String (v, 0) + " ms"; }),
      knobMix (apvts, IAMDeafAudioProcessor::mixID, "Mix", 100.0f,
               [](float v) { return juce::String (v, 0) + " %"; }),
      knobOutput (apvts, IAMDeafAudioProcessor::outputID, "Output", 0.0f,
                  [](float v) { return juce::String (v, 1) + " dB"; }),
      knobHpf (apvts, IAMDeafAudioProcessor::hpfID, "HPF", 120.0f,
               [](float v) { return juce::String (v, 0) + " Hz"; }),
      knobLpf (apvts, IAMDeafAudioProcessor::lpfID, "LPF", 6000.0f,
               [](float v) { return juce::String (v / 1000.0, 1) + " kHz"; }),
      viewToggle (apvts, IAMDeafAudioProcessor::viewID, "Single", "Multi"),
      sourceToggle (apvts, IAMDeafAudioProcessor::sourceID, "Main", "Sidechain"),
      detectionToggle (apvts, IAMDeafAudioProcessor::detectionID, "Peak", "RMS"),
      triggerToggle (apvts, IAMDeafAudioProcessor::triggerID, "Sidechain", "Internal"),
      gridToggle (apvts, IAMDeafAudioProcessor::scopeGridID, "Beats", "ms"),
      ampScaleToggle (apvts, IAMDeafAudioProcessor::scopeAmpID, "Auto", "dB"),
      presetsBtn ("Presets"),
      pauseBtn ("Pause"),
      stackBtn ("Stack"),
      syncBtn ("Sync"),
      measureBtn ("Measure"),
      alignBtn ("Align"),
      matrixBtn ("Matrix"),
      scStatusLabel()
{
    setSize (820, 600);
    setResizable (true, true);
    setResizeLimits (820, 600, 1600, 1100);
    setLookAndFeel (&deafLookAndFeel);

    tooltipWindow = std::make_unique<juce::TooltipWindow> (this);

    rainFont = pickRainFont (rainKatakana);

    // The scope buffers are sized by the timer/pipeline on the first tick.

    // ---- Left column ----
    addAndMakeVisible (knobThreshold);
    addAndMakeVisible (knobRatio);
    addAndMakeVisible (detectionToggle);
    addAndMakeVisible (knobAttack);
    addAndMakeVisible (knobRelease);
    addAndMakeVisible (knobTail);
    addAndMakeVisible (knobFront);
    addAndMakeVisible (triggerToggle);
    addAndMakeVisible (filterOnBtn);
    addAndMakeVisible (knobHpf);
    addAndMakeVisible (knobLpf);
    addAndMakeVisible (knobMix);
    addAndMakeVisible (knobOutput);

    filterOnBtn.setButtonText ("Sidechain Filter");
    filterOnBtn.setClickingTogglesState (true);

    addAndMakeVisible (btnTailBack);
    addAndMakeVisible (btnTailFwd);
    addAndMakeVisible (tailOffsetLabel);

    // Predicted-end fine-tune: each click shifts the sample end (and thus
    // the Tail Cut boundary) by 1 ms in steps.
    auto nudgeOffset = [this] (int deltaMs)
    {
        auto* f = dynamic_cast<juce::AudioParameterFloat*>
                  (apvts.getParameter (IAMDeafAudioProcessor::tailOffID));
        if (f == nullptr)
            return;

        const float v = juce::jlimit (-200.0f, 200.0f, f->get () + (float) deltaMs);
        f->beginChangeGesture ();
        f->setValueNotifyingHost (f->convertTo0to1 (v));
        f->endChangeGesture ();
    };
    // Real arrow glyphs from explicit UTF-8 bytes: the literals previously
    // got mangled by the compiler's code page (mojibake boxes).
    btnTailBack.setButtonText (juce::String::fromUTF8 ("\xE2\x97\x80"));  // left arrow
    btnTailFwd.setButtonText  (juce::String::fromUTF8 ("\xE2\x96\xb6"));  // right arrow
    btnTailBack.onClick = [nudgeOffset] { nudgeOffset (-1); };
    btnTailFwd.onClick  = [nudgeOffset] { nudgeOffset (+1); };
    btnTailBack.setTooltip ("Shift the predicted onset timeline 1 ms EARLIER (fine-tune the Tail Cut boundary).");
    btnTailFwd.setTooltip  ("Shift the predicted onset timeline 1 ms LATER (fine-tune the Tail Cut boundary).");

    tailOffsetLabel.setFont (juce::Font (juce::FontOptions (9.0f)));
    tailOffsetLabel.setColour (juce::Label::textColourId, juce::Colours::grey);
    tailOffsetLabel.setColour (juce::Label::textWhenEditingColourId, juce::Colours::white);
    tailOffsetLabel.setColour (juce::Label::backgroundWhenEditingColourId,
                               juce::Colour (0xFF1A1A1E));
    tailOffsetLabel.setJustificationType (juce::Justification::centredRight);
    tailOffsetLabel.setEditable (true);
    tailOffsetLabel.setText ("+0 ms", juce::dontSendNotification);
    tailOffsetLabel.setTooltip ("Predicted-timeline offset (ms): type a value and press Enter, "
                                "or use the arrows for 1 ms steps.");
    tailOffsetLabel.onTextChange = [this]
    {
        if (offsetCommitting)
            return;

        juce::String t = tailOffsetLabel.getText ();
        t = t.substring (0, t.length () - juce::jmin (3, t.length ()));  // strip " ms"
        t = t.trim ();

        const int v = juce::jlimit (-200, 200, t.getIntValue ());

        auto* f = dynamic_cast<juce::AudioParameterFloat*>
                  (apvts.getParameter (IAMDeafAudioProcessor::tailOffID));
        if (f == nullptr)
            return;

        offsetCommitting = true;
        f->beginChangeGesture ();
        f->setValueNotifyingHost (f->convertTo0to1 ((float) v));
        f->endChangeGesture ();
        vcLastOffset = v;
        tailOffsetLabel.setText ((v > 0 ? "+" : "") + juce::String (v) + " ms",
                                 juce::dontSendNotification);
        offsetCommitting = false;
    };

    knobTail.setTooltip ("Tail Cut: duck ends X ms BEFORE the predicted sample end (measured from your loop's hit timing); falls back to the after-end cap until history exists.");
    knobFront.setTooltip ("Front Cut: max hold per engagement - ducking never stays engaged longer than this (0 = off). Re-arms when the level drops below threshold.");

    // ---- Right side ----
    addAndMakeVisible (viewToggle);
    addAndMakeVisible (sourceToggle);
    addAndMakeVisible (splitBtn);
    addAndMakeVisible (bypassBtn);
    addAndMakeVisible (presetsBtn);

    splitBtn.setButtonText ("L / R Split");
    splitBtn.setClickingTogglesState (true);
    bypassBtn.setButtonText ("Bypass");
    bypassBtn.setClickingTogglesState (true);

    addAndMakeVisible (trMainSumBtn);
    addAndMakeVisible (trSideSumBtn);
    addAndMakeVisible (trMainLBtn);
    addAndMakeVisible (trMainRBtn);
    addAndMakeVisible (trSideLBtn);
    addAndMakeVisible (trSideRBtn);

    trMainSumBtn.setButtonText ("M-Sum");  trMainSumBtn.setClickingTogglesState (true);
    trSideSumBtn.setButtonText ("S-Sum");  trSideSumBtn.setClickingTogglesState (true);
    trMainLBtn.setButtonText   ("M-L");    trMainLBtn.setClickingTogglesState (true);
    trMainRBtn.setButtonText   ("M-R");    trMainRBtn.setClickingTogglesState (true);
    trSideLBtn.setButtonText   ("S-L");    trSideLBtn.setClickingTogglesState (true);
    trSideRBtn.setButtonText   ("S-R");    trSideRBtn.setClickingTogglesState (true);

    addAndMakeVisible (scStatusLabel);
    scStatusLabel.setJustificationType (juce::Justification::centred);
    scStatusLabel.setFont (juce::Font (juce::FontOptions (12.0f)));

    addAndMakeVisible (gridToggle);
    addAndMakeVisible (ampScaleToggle);
    addAndMakeVisible (pauseBtn);
    addAndMakeVisible (stackBtn);
    addAndMakeVisible (syncBtn);
    addAndMakeVisible (measureBtn);
    addAndMakeVisible (alignBtn);
    addAndMakeVisible (windowCombo);

    // Pause freezes the scope AND enables inspection: wheel-zoom and drag-pan
    // work on the frozen data, and changing any setting re-renders it offline
    // with the current parameters (preview mode).
    pauseBtn.setClickingTogglesState (true);
    pauseBtn.onClick = [this]
    {
        paused = pauseBtn.getToggleState();

        if (paused)
            freezeScope();
        else
        {
            dispInit = false;           // snap to the live head on resume
            previewValid = false;
            previewCacheValid = false;
        }
    };

    stackBtn.setClickingTogglesState (true);
    stackBtn.setTooltip ("Multi view: show traces as stacked rows instead of overlaying them");

    syncBtn.setClickingTogglesState (true);
    syncBtn.setTooltip ("SC Sync: lock the scope timebase to sidechain transients (trigger view)");

    alignBtn.setClickingTogglesState (true);
    alignBtn.setTooltip ("Align: shift the main trace by the measured SC->Main latency so onsets line up at the trigger marker (display only)");
    alignBtn.onClick = [this] { alignOn = alignBtn.getToggleState(); };

    measureBtn.setTooltip ("Measure: collect 16 SC->Main latency samples and hold the median (click again to cancel)");
    measureBtn.onClick = [this]
    {
        if (measureMode == 1)
        {
            measureMode = 0;              // cancel the collection
        }
        else
        {
            pendingLatency.clear ();
            latencyValid = false;
            measureMode = 1;              // start a fresh 16-pair pass
        }
    };

    matrixBtn.setClickingTogglesState (true);
    matrixBtn.setTooltip ("Matrix FX: animated hexagon + glyph background (costs CPU)");

    // ---- Tooltips for every remaining control ----
    knobThreshold.setTooltip ("Threshold (dB): the sidechain level above which ducking starts");
    knobRatio.setTooltip     ("Ducking ratio: fine steps over the whole knob, '1 : inf' only at the very end");
    knobAttack.setTooltip    ("Attack: how fast the duck closes (ms)");
    knobRelease.setTooltip   ("Release: how fast the duck opens again (ms)");
    knobMix.setTooltip       ("Mix: 0% = no ducking, 100% = full ducking");
    knobOutput.setTooltip    ("Output trim (dB) applied to the main signal");
    knobHpf.setTooltip       ("Sidechain high-pass: removes rumble below this cutoff before detection");
    knobLpf.setTooltip       ("Sidechain low-pass: softens the trigger above this cutoff");

    viewToggle.setTooltip      ("Single: one source. Multi: overlay or stack all traces");
    sourceToggle.setTooltip    ("Single view: show the Main output or the Sidechain input");
    detectionToggle.setTooltip ("Peak vs RMS envelope detection of the sidechain");
    triggerToggle.setTooltip   ("Sidechain: duck from the SC bus. Internal: duck from the main signal");
    gridToggle.setTooltip      ("Beat grid from the host tempo, or a millisecond ruler");
    ampScaleToggle.setTooltip  ("Auto: normalise to the window peak. dB: absolute dBFS scale");

    splitBtn.setTooltip    ("Single view: show Left and Right as separate traces");
    bypassBtn.setTooltip   ("Fully transparent bypass (bit-exact)");
    filterOnBtn.setTooltip ("Enable the sidechain HPF/LPF before detection");
    presetsBtn.setTooltip  ("Factory presets");
    pauseBtn.setTooltip    ("Freeze the scope: wheel zooms, drag pans, double-click resets; settings still preview on the frozen audio");
    windowCombo.setTooltip ("Time window shown in the scope");

    // ---- Trace preset dropdown (action menu on top of the trace buttons) ----
    addAndMakeVisible (matrixBtn);
    addAndMakeVisible (tracePresetCombo);
    tracePresetCombo.addItemList ({ "All", "Main only", "Sidechain only", "Sums only" }, 1);
    tracePresetCombo.setSelectedItemIndex (-1, juce::dontSendNotification);
    tracePresetCombo.setTooltip ("Set all trace toggles at once");
    tracePresetCombo.onChange = [this]
    {
        const int idx = tracePresetCombo.getSelectedItemIndex();   // 0..3, -1 = none
        if (idx < 0)
            return;

        const bool all      = idx == 0;
        const bool mainOnly = idx == 1;
        const bool scOnly   = idx == 2;
        const bool sumsOnly = idx == 3;

        auto setT = [] (juce::AudioProcessorValueTreeState& vts,
                        const juce::String& id, bool on)
        {
            if (auto* p = vts.getParameter (id))
                p->setValueNotifyingHost (on ? 1.0f : 0.0f);
        };

        setT (apvts, IAMDeafAudioProcessor::trMainSumID, all || mainOnly || sumsOnly);
        setT (apvts, IAMDeafAudioProcessor::trSideSumID, all || scOnly   || sumsOnly);
        setT (apvts, IAMDeafAudioProcessor::trMainLID,   all || mainOnly);
        setT (apvts, IAMDeafAudioProcessor::trMainRID,   all || mainOnly);
        setT (apvts, IAMDeafAudioProcessor::trSideLID,   all || scOnly);
        setT (apvts, IAMDeafAudioProcessor::trSideRID,   all || scOnly);

        // Action, not state: collapse back to "nothing selected".
        tracePresetCombo.setSelectedItemIndex (-1, juce::dontSendNotification);
    };

    for (int i = 0; i < numWindowPresets; ++i)
        windowCombo.addItem (windowPresets[i].name, i);

    windowCombo.setSelectedItemIndex (windowPresetIndex());
    windowCombo.onChange = [this]
    {
        const int idx = windowCombo.getSelectedItemIndex();
        if (idx >= 0)
            setParam (IAMDeafAudioProcessor::scopeWinID, (float) idx);
    };

    presetsBtn.onClick = [this]
    {
        juce::PopupMenu menu;
        for (int i = 0; i < (int) std::size (factoryPresets); ++i)
            menu.addItem (i + 1, factoryPresets[i].name);

        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (presetsBtn),
                            [this] (int result)
                            {
                                if (result >= 1 && result <= (int) std::size (factoryPresets))
                                    applyPreset (result - 1);
                            });
    };

    // ---- Parameter attachments for boolean buttons ----
    splitAtt     = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::splitID,     splitBtn);
    bypassAtt    = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::bypassID,    bypassBtn);
    filterOnAtt  = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::filterOnID,  filterOnBtn);
    trMainSumAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::trMainSumID, trMainSumBtn);
    trSideSumAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::trSideSumID, trSideSumBtn);
    trMainLAtt   = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::trMainLID,   trMainLBtn);
    trMainRAtt   = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::trMainRID,   trMainRBtn);
    trSideLAtt   = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::trSideLID,   trSideLBtn);
    trSideRAtt   = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::trSideRID,   trSideRBtn);
    stackAtt     = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::scopeStackID, stackBtn);
    syncAtt      = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::scopeSyncID,  syncBtn);
    matrixAtt    = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (apvts, IAMDeafAudioProcessor::scopeMatrixID, matrixBtn);

    startTimerHz (60);
}

IAMDeafAudioProcessorEditor::~IAMDeafAudioProcessorEditor()
{
    stopTimer();
    setLookAndFeel (nullptr);
}

void IAMDeafAudioProcessorEditor::setParam (const juce::String& paramID, float value)
{
    if (auto* param = dynamic_cast<juce::AudioParameterFloat*> (apvts.getParameter (paramID)))
        param->setValueNotifyingHost (param->getNormalisableRange().convertTo0to1 (value));
}

void IAMDeafAudioProcessorEditor::applyPreset (int presetID)
{
    if (presetID < 0 || presetID >= (int) std::size (factoryPresets))
        return;

    const auto& pr = factoryPresets[presetID];
    setParam (IAMDeafAudioProcessor::thresholdID, pr.threshold);
    setParam (IAMDeafAudioProcessor::ratioID,     pr.ratio);
    setParam (IAMDeafAudioProcessor::attackID,    pr.attack);
    setParam (IAMDeafAudioProcessor::releaseID,   pr.release);
    setParam (IAMDeafAudioProcessor::mixID,       pr.mix);
    setParam (IAMDeafAudioProcessor::outputID,    pr.output);
}

void IAMDeafAudioProcessorEditor::updateViewControls()
{
    const bool multi = (apvts.getParameter (IAMDeafAudioProcessor::viewID) != nullptr)
                    && (static_cast<juce::AudioParameterFloat*> (apvts.getParameter (IAMDeafAudioProcessor::viewID))
                            ->get() >= 0.5f);

    sourceToggle.setEnabled (!multi);
    splitBtn.setEnabled     (!multi);

    trMainSumBtn.setEnabled (multi);
    trSideSumBtn.setEnabled (multi);
    trMainLBtn.setEnabled   (multi);
    trMainRBtn.setEnabled   (multi);
    trSideLBtn.setEnabled   (multi);
    trSideRBtn.setEnabled   (multi);
    stackBtn.setEnabled     (multi);
    syncBtn.setEnabled      (!paused);

    const bool filterOn = filterOnBtn.getToggleState();
    knobHpf.setEnabled (filterOn);
    knobLpf.setEnabled (filterOn);

    const bool scActive = audioProcessor.isSidechainActive();

    // Offset readout only on change.
    const int offNow = (int) std::lround (getParamValue (IAMDeafAudioProcessor::tailOffID));
    if (offNow != vcLastOffset && !tailOffsetLabel.hasKeyboardFocus (false))
    {
        vcLastOffset = offNow;
        tailOffsetLabel.setText ((offNow > 0 ? "+" : "") + juce::String (offNow) + " ms",
                                 juce::dontSendNotification);
    }

    // Status text only on change (avoids per-tick allocations).
    const int state = (multi ? 1 : 0) | (filterOn ? 2 : 0) | (scActive ? 4 : 0);
    if (state != vcLastState)
    {
        vcLastState = state;
        scStatusLabel.setText ("Sidechain: " + juce::String (scActive ? "connected" : "not connected"),
                               juce::dontSendNotification);
        scStatusLabel.setColour (juce::Label::textColourId,
                                 scActive ? accentGreen : juce::Colours::grey);
    }
}

void IAMDeafAudioProcessorEditor::resized()
{
    const int W = getWidth(), H = getHeight();

    // ---- Left column (top-anchored knobs; GR meter bottom-anchored) ----
    knobThreshold.setBounds (20,   44, 105, 88);
    knobRatio.setBounds     (135,  44, 105, 88);

    detectionToggle.setBounds (20, 140, 220, 26);

    // 4-across row: Attack / Release / Front Cut / Tail Cut. Front Cut sits
    // in the old Tail Cut slot (from-start max-hold behavior); Tail Cut is
    // the predicted right-to-left cut. Row shrunk to 76 px to make room for
    // the offset-arrow strip below the Tail Cut column.
    knobAttack.setBounds  (20,  176, 52, 76);
    knobRelease.setBounds (76,  176, 52, 76);
    knobFront.setBounds   (132, 176, 52, 76);
    knobTail.setBounds    (188, 176, 52, 76);

    // Predicted-timeline fine-tune strip: writable offset + 1 ms arrows.
    tailOffsetLabel.setBounds (120, 252, 62, 18);
    btnTailBack.setBounds     (186, 252, 26, 18);
    btnTailFwd.setBounds      (214, 252, 26, 18);

    triggerToggle.setBounds (20, 272, 220, 26);

    filterOnBtn.setBounds (20, 308, 220, 26);

    knobHpf.setBounds (20,  344, 105, 88);
    knobLpf.setBounds (135, 344, 105, 88);

    knobMix.setBounds    (20,  440, 105, 88);
    knobOutput.setBounds (135, 440, 105, 88);

    // ---- Right side ----
    viewToggle.setBounds   (280, 20, 180, 30);
    sourceToggle.setBounds (468, 20, 180, 30);
    syncBtn.setBounds      (656, 20, 64, 30);
    alignBtn.setBounds     (728, 20, 82, 30);

    splitBtn.setBounds   (280, 60, 110, 28);
    bypassBtn.setBounds  (400, 60, 110, 28);
    presetsBtn.setBounds (530, 60, 130, 28);

    // Scope toolbar
    gridToggle.setBounds    (280,  92, 120, 24);
    ampScaleToggle.setBounds (408,  92, 120, 24);
    windowCombo.setBounds   (536,  92, 110, 24);
    pauseBtn.setBounds      (654,  92,  70, 24);
    measureBtn.setBounds    (730,  92,  80, 24);

    // Trace toggles + Stack + status anchored to the bottom.
    const int traceY = H - 90, traceH = 28, traceW = 70, gap = 6;
    trMainSumBtn.setBounds (280 + (traceW + gap) * 0, traceY, traceW, traceH);
    trSideSumBtn.setBounds (280 + (traceW + gap) * 1, traceY, traceW, traceH);
    trMainLBtn.setBounds   (280 + (traceW + gap) * 2, traceY, traceW, traceH);
    trMainRBtn.setBounds   (280 + (traceW + gap) * 3, traceY, traceW, traceH);
    trSideLBtn.setBounds   (280 + (traceW + gap) * 4, traceY, traceW, traceH);
    trSideRBtn.setBounds   (280 + (traceW + gap) * 5, traceY, traceW, traceH);
    stackBtn.setBounds     (280 + (traceW + gap) * 6, traceY, traceW, traceH);

    // Status row (well below the scope, so nothing clips into the scope):
    // preset dropdown + Matrix FX toggle right-aligned, status text left.
    tracePresetCombo.setBounds (W - 240, H - 54, 140, 20);
    matrixBtn.setBounds        (W -  92, H - 56,  70, 22);

    scStatusLabel.setBounds (280, H - 54, W - 560, 22);

    buildHexSkin();
}

void IAMDeafAudioProcessorEditor::paint (juce::Graphics& g)
{
    const int W = getWidth(), H = getHeight();

    g.fillAll (windowBg);

    // Panels
    g.setColour (panelBg);
    g.fillRoundedRectangle (10.0f, 10.0f, 240.0f, (float) H - 20.0f, 10.0f);
    g.fillRoundedRectangle (260.0f, 10.0f, (float) W - 270.0f, (float) H - 20.0f, 10.0f);

    // Purple hexagon skin - always on, cached image (rebuilt on resize).
    if (hexSkin != nullptr)
        g.drawImageAt (*hexSkin, 0, 0);

    // Matrix rain around the controls. The scope's opaque background paints
    // over this later, so no letters ever land inside the oscilloscope;
    // opaque buttons cover the rain where they sit, transparent knob
    // backgrounds let it show through around them.
    if (getParamValue (IAMDeafAudioProcessor::scopeMatrixID) >= 0.5f)
        drawMatrixRain (g);

    // Title
    g.setColour (juce::Colours::white);
    g.setFont (juce::Font (juce::FontOptions (16.0f, juce::Font::bold)));
    g.drawText ("I AM DEAF", 20, 16, 220, 22, juce::Justification::centred);

    // Sub-labels for the scope controls row
    g.setColour (juce::Colours::white.withAlpha (0.5f));
    g.setFont (juce::Font (juce::FontOptions (11.0f)));
    g.drawText ("View",   280, 6, 60, 12, juce::Justification::left);
    g.drawText ("Source", 468, 6, 60, 12, juce::Justification::left);
    g.drawText ("Traces (Multi view)", 280, H - 104, 200, 12, juce::Justification::left);

    drawGainMeter (g, { 20, H - 62, 220, 24 });
    drawScope (g, scopeArea ());
}

void IAMDeafAudioProcessorEditor::drawGainMeter (juce::Graphics& g, juce::Rectangle<int> area)
{
    auto r = area.toFloat();

    // Background
    g.setColour (juce::Colour (0xFF2A2A30));
    g.fillRoundedRectangle (r, 4.0f);

    // Bar (gain reduction is <= 0 dB; show up to 40 dB of reduction)
    const float fraction = juce::jlimit (0.0f, 1.0f, -grSmoothed / 40.0f);
    if (fraction > 0.003f)
    {
        auto bar = r.reduced (3.0f).withWidth (r.reduced (3.0f).getWidth() * fraction);
        g.setColour (juce::Colour (0xFF4CAF50));
        g.fillRoundedRectangle (bar, 3.0f);
    }

    // Scale ticks every 10 dB
    g.setColour (juce::Colours::white.withAlpha (0.25f));
    for (int db = 10; db <= 40; db += 10)
    {
        float x = r.getX() + r.getWidth() * (db / 40.0f);
        g.drawVerticalLine ((int) x, r.getY() + 2.0f, r.getBottom() - 2.0f);
    }

    // Readout
    g.setColour (juce::Colours::white.withAlpha (0.9f));
    g.setFont (juce::Font (juce::FontOptions (11.0f)));
    g.drawFittedText ("GR  " + juce::String (grSmoothed, 1) + " dB",
                      area.reduced (6, 0), juce::Justification::centred, 1);
}

//==============================================================================
void IAMDeafAudioProcessorEditor::drawScope (juce::Graphics& g, juce::Rectangle<int> area)
{
    auto r = area.toFloat();
    const int W = juce::jmax (1, area.getWidth());
    const int H = juce::jmax (1, area.getHeight());

    // Background, clipped to the scope area
    g.saveState();
    g.reduceClipRegion (area);

    g.setColour (juce::Colour (0xFF0A0A0C));
    g.fillRoundedRectangle (r, 8.0f);

    // ---- Read view state ----
    const bool dBMode = getParamValue (IAMDeafAudioProcessor::scopeAmpID) >= 0.5f;
    const int  view   = (getParamValue (IAMDeafAudioProcessor::viewID)   >= 0.5f) ? 1 : 0;
    const int  source = (getParamValue (IAMDeafAudioProcessor::sourceID) >= 0.5f) ? 1 : 0;
    const bool split  = splitBtn.getToggleState();
    const bool stack  = view == 1 && stackBtn.getToggleState();

    // ---- Time window + plane source ----
    PlaneAccess src;
    double nSamples = 0.0;
    double startAbs = 0.0;
    bool haveData = false;

    if (paused)
    {
        if (frozenLen > 0)
        {
            nSamples = pausedWindowSamples();
            startAbs = pausedStart;
            haveData = true;

            for (int ch = 0; ch < 6; ++ch)
                src.planes[ch] = frozenBuf.data() + (size_t) ch * frozenLen;

            src.len = frozenLen;
            src.ring = false;
            src.base = frozenValidFrom;
            src.validFrom = frozenValidFrom;
            src.validTo = frozenValidFrom + frozenLen;

            if (previewValid)
            {
                // Swap in the offline re-render: main planes become the
                // simulated output, sidechain planes the filtered trigger.
                src.planes[2] = previewOutL.data();
                src.planes[3] = previewOutR.data();
                src.planes[4] = previewTrigL.data();
                src.planes[5] = previewTrigR.data();
            }
        }
    }
    else
    {
        if (stoppedFrozen && stoppedCacheValid)
        {
            // Stopped transport: cached timebase, nothing moves.
            nSamples = stoppedN;
            startAbs = stoppedStartAbs;
        }
        else
        {
            nSamples = displayWindow;
            startAbs = dispTotal - nSamples;   // smoothed timebase: glides, never steps
        }

        if (mirrorValid && !mirrorBuf.empty())
        {
            for (int ch = 0; ch < 6; ++ch)
                src.planes[ch] = mirrorBuf.data() + (size_t) ch * mirrorRingLen;

            src.len = mirrorRingLen;
            src.ring = true;
            src.validFrom = mirrorValidFrom;
            src.validTo = mirrorAbsEnd;
            haveData = true;
        }
    }

    // ---- Time grid (beat lines or ms ruler) ----
    drawScopeGrid (g, area, startAbs, nSamples);

    // ---- Build the trace list for the current view ----
    struct Trace
    {
        int chL, chR;
        bool sum;
        float yOff;        // vertical pixel offset (L/R split view)
        int lane;          // >= 0: stack-mode lane index
        juce::Colour colour;
        juce::String label;
    };

    std::vector<Trace> traces;

    if (view == 0) // ---- Single view ----
    {
        const int baseCh = (source == 0) ? 2 : 4;   // outL / scL
        const juce::Colour c  = (source == 0) ? traceMain   : traceSc;
        const juce::Colour c2 = (source == 0) ? traceMainLt : traceScLt;

        if (!split)
            traces.push_back ({ baseCh, baseCh + 1, true, 0.0f, -1, c,
                                source == 0 ? "Main" : "Sidechain" });
        else
        {
            const float halfH = (float) H * 0.24f;
            traces.push_back ({ baseCh,     baseCh,     false, -halfH, -1, c,  juce::String() });
            traces.push_back ({ baseCh + 1, baseCh + 1, false,  halfH, -1, c2, juce::String() });
        }
    }
    else // ---- Multi view ----
    {
        struct Cand { bool on; int chL, chR; bool sum; juce::Colour c; juce::String label; };

        const Cand cands[] =
        {
            { trMainSumBtn.getToggleState(), 2, 3, true,  traceMain,   "Main Sum" },
            { trSideSumBtn.getToggleState(), 4, 5, true,  traceSc,     "SC Sum"   },
            { trMainLBtn.getToggleState(),   2, 2, false, traceMain,   "Main L"   },
            { trMainRBtn.getToggleState(),   3, 3, false, traceMainLt, "Main R"   },
            { trSideLBtn.getToggleState(),   4, 4, false, traceSc,     "SC L"     },
            { trSideRBtn.getToggleState(),   5, 5, false, traceScLt,   "SC R"     },
        };

        int laneIdx = 0;
        for (const auto& c : cands)
            if (c.on)
                traces.push_back ({ c.chL, c.chR, c.sum, 0.0f, stack ? laneIdx++ : -1,
                                    c.c, c.label });
    }

    const int laneCount = stack ? (int) traces.size() : 1;
    const float laneH = (float) H / (float) juce::jmax (1, laneCount);

    // ---- Resample every visible trace to one column (pixel) ----
    std::vector<TraceColumns> cols (traces.size());

    // Align: shift the MAIN trace's resampling origin by the measured SC->Main
    // latency, so the onset lands exactly at the trigger marker. Display-only;
    // the sidechain trace (and the grid) keep the unshifted timebase.
    double alignShift = 0.0;
    if (alignOn && !paused)
    {
        const bool haveLatency = (measureMode == 2) || latencyValid;
        const double ms = (measureMode == 2) ? latencyFrozenMs : latencyMs;
        if (haveLatency && ms > 0.0)
            alignShift = ms * 0.001 * audioProcessor.getSampleRate ();
    }

    if (haveData)
        for (size_t t = 0; t < traces.size(); ++t)
        {
            const double trStart = (traces[t].chL >= 2 && traces[t].chL <= 3)
                                 ? startAbs + alignShift
                                 : startAbs;

            // Contiguous fast path for the resampler (no modulo, no bounds
            // checks per sample) when the window fits inside the source.
            const float* fL = nullptr;
            const float* fR = nullptr;
            int64_t fBase = 0;

            const int64_t first = (int64_t) std::floor (trStart);
            const int64_t need  = (int64_t) std::ceil (trStart + nSamples) + 1;

            if (first >= src.validFrom && need <= src.validTo)
            {
                const int64_t off = src.ring ? (((first % src.len) + src.len) % src.len)
                                             : (first - src.base);

                if (off + (need - first) <= src.len)
                {
                    fBase = first;
                    if (src.planes[traces[t].chL] != nullptr)
                        fL = src.planes[traces[t].chL] + off;
                    if (src.planes[traces[t].chR] != nullptr)
                        fR = src.planes[traces[t].chR] + off;
                }
            }

            fillTraceColumns (src, traces[t].chL, traces[t].chR, traces[t].sum,
                              trStart, nSamples, W, cols[t], fL, fR, fBase);
        }

    // ---- Auto scale (global, or per lane in stack mode) ----
    if (haveData && !dBMode)
    {
        if (!stack)
        {
            float peak = 0.0f;
            for (const auto& cc : cols)
                peak = std::max (peak, cc.peak());

            const float target = (peak > 0.005f) ? (1.0f / peak) : 1.0f;
            autoScale += (target - autoScale) * 0.08f;
        }
        else
        {
            if ((int) laneScales.size() != (int) traces.size())
                laneScales.assign (traces.size(), autoScale);

            for (size_t t = 0; t < traces.size(); ++t)
            {
                const float target = (cols[t].peak() > 0.005f) ? (1.0f / cols[t].peak()) : 1.0f;
                laneScales[t] += (target - laneScales[t]) * 0.08f;
            }
        }
    }

    // ---- Grids and lane furniture ----
    auto drawDbGrid = [&] (float cy, float halfScale, bool withLabels)
    {
        g.setFont (juce::Font (juce::FontOptions (10.0f)));

        for (const float db : { 0.0f, -6.0f, -12.0f, -18.0f, -24.0f, -30.0f })
        {
            const float dy = std::pow (10.0f, db * 0.05f) * halfScale;
            if (dy < 3.0f)
                continue;

            g.setColour (juce::Colours::white.withAlpha (db == 0.0f ? 0.12f : 0.07f));
            g.drawHorizontalLine ((int) (cy - dy), r.getX(), r.getRight());
            g.drawHorizontalLine ((int) (cy + dy), r.getX(), r.getRight());
        }
    };

    // dB scale labels: drawn AFTER the traces on dark chips so they stay
    // readable no matter how dense the waveform is (they used to be painted
    // under the waveform at 35% white and vanished into it).
    auto drawDbLabels = [&] (float cy, float halfScale, bool withLabels)
    {
        if (!withLabels)
            return;

        g.setFont (juce::Font (juce::FontOptions (10.0f)));

        for (const float db : { -6.0f, -12.0f, -18.0f, -24.0f, -30.0f })
        {
            const float dy = std::pow (10.0f, db * 0.05f) * halfScale;
            if (dy < 3.0f)
                continue;

            const int ty = (int) (cy - dy - 13);
            if (ty < (int) r.getY() || ty + 13 > (int) r.getBottom())
                continue;

            const float tw = 42.0f;
            const float rx = r.getRight() - 4.0f - tw;

            g.setColour (juce::Colour (0xFF0A0A0C).withAlpha (0.78f));
            g.fillRoundedRectangle (rx, (float) ty - 1.0f, tw, 13.0f, 3.0f);
            g.setColour (juce::Colours::white.withAlpha (0.85f));
            g.drawText (juce::String ((int) db) + " dB", (int) rx, ty,
                        (int) tw, 11, juce::Justification::right);
        }
    };

    // Faint horizontal reference lines in Auto amp mode (non-stack only)
    if (!dBMode && !stack)
    {
        g.setColour (juce::Colours::white.withAlpha (0.05f));
        for (int i = 1; i < 4; ++i)
            g.drawHorizontalLine ((int) (r.getY() + r.getHeight() * i / 4.0f), r.getX(), r.getRight());
    }

    // dBFS amplitude grid
    if (dBMode)
    {
        if (stack)
        {
            for (int i = 0; i < laneCount; ++i)
                drawDbGrid (r.getY() + laneH * ((float) i + 0.5f), laneH * 0.42f, i == 0);
        }
        else
        {
            drawDbGrid (r.getCentreY(), (float) H * 0.42f, true);
        }
    }

    if (haveData)
    {
        if (stack)
        {
            // Lane separators, centre lines and labels
            for (int i = 0; i < laneCount; ++i)
            {
                const float top = r.getY() + laneH * (float) i;
                const float cy  = top + laneH * 0.5f;

                if (i > 0)
                {
                    g.setColour (juce::Colours::white.withAlpha (0.10f));
                    g.drawHorizontalLine ((int) top, r.getX(), r.getRight());
                }

                g.setColour (juce::Colours::white.withAlpha (0.12f));
                g.drawHorizontalLine ((int) cy, r.getX(), r.getRight());

                g.setFont (juce::Font (juce::FontOptions (10.0f)));
                g.setColour (juce::Colours::white.withAlpha (0.45f));
                g.drawText (traces[(size_t) i].label,
                            (int) (r.getX() + 6), (int) (top + 3), 90, 12,
                            juce::Justification::left);
            }
        }
        else
        {
            // Centre line
            g.setColour (juce::Colours::white.withAlpha (0.15f));
            g.drawHorizontalLine ((int) r.getCentreY(), r.getX(), r.getRight());
        }

        // ---- Cut shading (paused preview): where Front / Tail Cut acts ----
        // Orange = front cut (max hold from sample start), purple = tail cut
        // (silent-tail cap / safety release). Acting spans are stronger than
        // counting spans, so the cut window is visible at a glance.
        if (paused && previewValid && !previewCutFlags.empty ())
        {
            const double spcC = nSamples / (double) W;

            for (int c = 0; c < W; ++c)
            {
                const double p = pausedStart + ((double) c + 0.5) * spcC;
                const int64_t i = (int64_t) std::floor (p);
                if (i < frozenValidFrom || i >= frozenValidFrom + (int64_t) frozenLen)
                    continue;

                const uint8_t f = previewCutFlags[(size_t) (i - frozenValidFrom)];
                if (f == 0)
                    continue;

                const bool  front  = (f & 0x05) != 0;      // acting | counting
                const float alpha  = (f & 0x03) ? 0.16f : 0.07f;

                g.setColour ((front ? juce::Colour (0xFFFB8C00)
                                    : juce::Colour (0xFFAB47BC))
                             .withAlpha (alpha));
                g.fillRect ((float) (area.getX() + c), (float) r.getY (),
                            1.0f, (float) r.getHeight ());
            }
        }

        // ---- Cancellation glow (summed traces) ----
        // Subtle blue band wherever L and R cancel each other out (e.g. kick
        // vs. sub/bass out of phase): the mono sum collapses while the
        // individual channels stay loud.
        for (size_t t = 0; t < traces.size(); ++t)
        {
            if (!traces[t].sum || cols[t].cancels.empty())
                continue;

            float top, bandH;
            if (stack)
            {
                top   = r.getY() + laneH * (float) traces[t].lane;
                bandH = laneH;
            }
            else
            {
                top   = r.getY();
                bandH = (float) H;
            }

            for (int c = 0; c < W; ++c)
            {
                const float cancel = cols[t].cancels[(size_t) c];
                if (cancel < 0.5f)
                    continue;

                const float strength = juce::jlimit (0.0f, 1.0f, (cancel - 0.5f) * 2.0f);
                g.setColour (cancelCol.withAlpha (0.06f + 0.10f * strength));
                g.fillRect ((float) (area.getX() + c), top, 1.0f, bandH);
            }
        }

        // ---- SC Sync trigger marker ----
        const bool syncOn = getParamValue (IAMDeafAudioProcessor::scopeSyncID) >= 0.5f;

        if (!paused && syncOn && scTriggerAbs >= 0 && nSamples >= 1.0)
        {
            const float x = r.getX()
                          + (float) (((double) scTriggerAbs - startAbs) / nSamples
                                     * (double) r.getWidth());

            if (x >= r.getX() && x <= r.getRight())
            {
                g.setColour (juce::Colours::white.withAlpha (0.30f));
                g.drawLine (x, r.getY(), x, r.getBottom(), 1.0f);

                juce::Path tri;
                tri.addTriangle (x - 4.0f, r.getY() + 1.0f,
                                 x + 4.0f, r.getY() + 1.0f,
                                 x,        r.getY() + 7.0f);
                g.setColour (juce::Colours::white.withAlpha (0.5f));
                g.fillPath (tri);
            }
        }

        // ---- Traces ----
        auto drawOneTrace = [&] (size_t t)
        {
            const auto& tr = traces[t];
            const auto& cc = cols[t];

            float cy, scaleY;
            if (stack)
            {
                cy = r.getY() + laneH * ((float) tr.lane + 0.5f);
                scaleY = (dBMode ? 1.0f : laneScales[t]) * laneH * 0.42f;
            }
            else if (tr.yOff != 0.0f)   // L/R split: fit into the respective half
            {
                cy = r.getCentreY();
                scaleY = (dBMode ? 1.0f : autoScale) * (float) H * 0.20f;
            }
            else
            {
                cy = r.getCentreY();
                scaleY = (dBMode ? 1.0f : autoScale) * (float) H * 0.42f;
            }

            if (cc.envelope)
            {
                // Zoomed out: one min/max bar per pixel column (classic scope)
                g.setColour (tr.colour);

                for (int c = 0; c < W; ++c)
                {
                    const float yTop = cy + tr.yOff - cc.maxs[(size_t) c] * scaleY;
                    const float yBot = cy + tr.yOff - cc.mins[(size_t) c] * scaleY;
                    const float y0 = std::min (yTop, yBot);
                    const float y1 = std::max (yTop, yBot);
                    g.fillRect ((float) (area.getX() + c), y0, 1.0f,
                                juce::jmax (0.8f, y1 - y0));
                }
            }
            else
            {
                // Zoomed in: interpolated polyline, one point per pixel
                juce::Path path;

                for (int c = 0; c < W; ++c)
                {
                    const float x = r.getX() + (float) c + 0.5f;
                    const float y = cy + tr.yOff - cc.vals[(size_t) c] * scaleY;
                    if (c == 0) path.startNewSubPath (x, y);
                    else        path.lineTo (x, y);
                }

                g.setColour (tr.colour);
                g.strokePath (path, juce::PathStrokeType (1.4f));
            }
        };

        for (size_t t = 0; t < traces.size(); ++t)
            drawOneTrace (t);

        // Scale labels over the traces (readable chips).
        if (dBMode)
        {
            if (stack)
            {
                for (int i = 0; i < laneCount; ++i)
                    drawDbLabels (r.getY() + laneH * ((float) i + 0.5f),
                                  laneH * 0.42f, i == 0);
            }
            else
            {
                drawDbLabels (r.getCentreY(), (float) H * 0.42f, true);
            }
        }

        // ---- Tail-cut chip ("TC"), top-right corner ----
        // Bright while a cut fires; dim while a Tail Cut budget is counting
        // down from the sample end (makes the anchor moment visible).
        const bool tcFire = audioProcessor.isTailCutIndicating ();
        const bool tcArm  = !tcFire && audioProcessor.isTailCutArmed ();

        if (tcFire || tcArm)
        {
            const float cw = 34.0f, chh = 15.0f;
            const float cx = r.getRight() - cw - 6.0f;
            const float cy = r.getY() + 6.0f;
            const juce::Colour tcCol = juce::Colour (0xFFCE93D8)
                                     .withAlpha (tcFire ? 0.9f : 0.40f);

            g.setColour (juce::Colour (0xFF0A0A0C).withAlpha (0.80f));
            g.fillRoundedRectangle (cx, cy, cw, chh, 4.0f);
            g.setColour (tcCol);
            g.drawRoundedRectangle (cx, cy, cw, chh, 4.0f, 1.0f);
            g.setFont (juce::Font (juce::FontOptions (9.0f, juce::Font::bold)));
            g.drawText ("TC", (int) cx, (int) cy + 1, (int) cw, (int) chh - 2,
                        juce::Justification::centred);
        }

        // ---- GR preview overlay (paused + previewed): the offline gain
        // envelope as a thin green line, -60 dB at the bottom of the scale ----
        if (paused && previewValid && !stack && frozenLen > 0)
        {
            const double spc = nSamples / (double) W;
            const float cyG = r.getCentreY();

            auto gainAt = [&] (int64_t s) -> float
            {
                if (s < frozenValidFrom || s >= frozenValidFrom + frozenLen)
                    return 0.0f;
                return previewGainDb[(size_t) (s - frozenValidFrom)];
            };

            juce::Path grPath;
            for (int c = 0; c < W; ++c)
            {
                const double p = pausedStart + ((double) c + 0.5) * spc;
                const int64_t i = (int64_t) std::floor (p);
                const float f = (float) (p - (double) i);
                const float g0 = gainAt (i), g1 = gainAt (i + 1);
                const float gv = g0 + (g1 - g0) * f;
                const float frac = juce::jlimit (0.0f, 1.0f, -gv / 60.0f);
                const float x = r.getX() + (float) c + 0.5f;
                const float y = cyG + frac * ((float) H * 0.42f);

                if (c == 0) grPath.startNewSubPath (x, y);
                else        grPath.lineTo (x, y);
            }

            g.setColour (accentGreen.withAlpha (0.55f));
            g.strokePath (grPath, juce::PathStrokeType (1.2f));
        }
    }

    // ---- Corner readouts ----
    g.setFont (juce::Font (juce::FontOptions (10.5f)));
    g.setColour (juce::Colours::white.withAlpha (0.4f));

    const int winIdx = windowPresetIndex();

    if (paused)
    {
        const double secs = nSamples / audioProcessor.getSampleRate();
        g.drawText (windowPresets[winIdx].name + "  -  " + juce::String (secs, 3) + " s  -  frozen "
                     + juce::String (pausedZoom, 1) + "x",
                    (int) (r.getX() + 8), (int) (r.getY() + 5), 280, 13,
                    juce::Justification::left);
    }
    else
    {
        const double zoom = juce::jlimit (0.25, 4.0, (double) getParamValue (IAMDeafAudioProcessor::scopeZoomID));
        const double secs = windowPresetSeconds (winIdx) / zoom;
        g.drawText (windowPresets[winIdx].name + "  -  " + juce::String (secs, 2) + " s  -  "
                     + juce::String (zoom, 1) + "x",
                    (int) (r.getX() + 8), (int) (r.getY() + 5), 280, 13,
                    juce::Justification::left);
    }

    // Latency readout (visible while Sync is on or a Measure pass is active)
    const bool syncOnView = getParamValue (IAMDeafAudioProcessor::scopeSyncID) >= 0.5f;

    if (!paused && (syncOnView || measureMode != 0))
    {
        g.setColour (juce::Colours::white.withAlpha (0.45f));
        g.setFont (juce::Font (juce::FontOptions (10.0f)));

        juce::String line1;
        if (measureMode == 1)
            line1 = "SC -> Main: measuring... " + juce::String ((int) pendingLatency.size ()) + "/16";
        else if (measureMode == 2)
            line1 = "SC -> Main (held): " + juce::String (latencyFrozenMs, 1) + " ms";
        else if (latencyValid)
            line1 = "SC -> Main (total): " + juce::String (latencyMs, 1) + " ms";
        else
            line1 = "SC -> Main: waiting for trigger...";

        const int smp = audioProcessor.getLatencySamples ();
        const double pluginMs = (double) smp / audioProcessor.getSampleRate () * 1000.0;

        g.drawText (line1, (int) (r.getX() + 8), (int) (r.getY() + 20), 240, 13,
                    juce::Justification::left);
        g.drawText ("Plugin: " + juce::String (pluginMs, 2) + " ms (" + juce::String (smp) + " smp)",
                    (int) (r.getX() + 8), (int) (r.getY() + 33), 240, 13,
                    juce::Justification::left);
    }

    // Auto-scale readout (bottom left, Auto mode, non-stack)
    if (!dBMode && !stack)
    {
        const float peakDb = (autoScale > 0.0001f) ? -20.0f * std::log10 (autoScale) : 60.0f;
        g.setColour (juce::Colours::white.withAlpha (0.4f));
        g.drawText ("Auto  FS ~ " + juce::String (peakDb, 1) + " dBFS",
                    (int) (r.getX() + 8), (int) (r.getBottom() - 18), 200, 13,
                    juce::Justification::left);
    }

    // ---- Pause / preview badge + interaction hint (top right) ----
    if (paused)
    {
        g.setColour (juce::Colour (0xFFFFB300));
        g.setFont (juce::Font (juce::FontOptions (11.5f, juce::Font::bold)));
        g.drawText (previewValid ? "PAUSED - PREVIEW" : "PAUSED",
                    (int) (r.getRight() - 150), (int) (r.getY() + 5), 142, 15,
                    juce::Justification::right);

        g.setColour (juce::Colours::white.withAlpha (0.35f));
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        g.drawText ("wheel: zoom   drag: pan   double-click: reset",
                    (int) (r.getRight() - 268), (int) (r.getY() + 21), 260, 13,
                    juce::Justification::right);
    }

    // Hint when the sidechain is silent / not connected
    const bool scTracesVisible = (view == 1 && (trSideSumBtn.getToggleState() || trSideLBtn.getToggleState() || trSideRBtn.getToggleState()))
                              || (view == 0 && source == 1);
    if (scTracesVisible && !audioProcessor.isSidechainActive())
    {
        g.setColour (juce::Colours::white.withAlpha (0.4f));
        g.setFont (juce::Font (juce::FontOptions (13.0f)));
        g.drawText ("No sidechain connected - showing pass-through",
                    area.reduced (10, 10), juce::Justification::centred, 1);
    }

    g.restoreState();
}

//==============================================================================
void IAMDeafAudioProcessorEditor::drawScopeGrid (juce::Graphics& g, const juce::Rectangle<int> area,
                                                 double startAbs, double nSamples) const
{
    if (nSamples < 1.0)
        return;

    auto r = area.toFloat();
    const bool beatMode = getParamValue (IAMDeafAudioProcessor::scopeGridID) < 0.5f;
    const double sr = audioProcessor.getSampleRate();

    const auto xOf = [&] (double absPos)
    {
        return r.getX() + (float) ((absPos - startAbs) / nSamples * (double) r.getWidth());
    };

    // Transport state: paused uses the frozen snapshot; a stopped transport
    // uses the cached timebase so the grid cannot wobble at all.
    juce::Optional<double> bpm;
    bool   beatValid = false;
    double beatOff   = 0.0;

    if (paused)
    {
        bpm       = frozenBpm;
        beatValid = frozenBeatValid;
        beatOff   = frozenBeatOffset;
    }
    else if (stoppedFrozen && stoppedCacheValid)
    {
        bpm       = stoppedBpm;
        beatValid = stoppedBeatValid;
        beatOff   = stoppedBeatOff;
    }
    else
    {
        bpm       = hostBpm;
        beatValid = audioProcessor.isScopeBeatOffsetValid();
        beatOff   = audioProcessor.getScopeBeatOffset();
    }

    // Millisecond ruler: lines at a "nice" interval, counted back from the
    // right edge (the newest sample).
    auto drawMsRuler = [&] ()
    {
        double intervalMs = nSamples / 6.0 / sr * 1000.0;
        const double mag = std::pow (10.0, std::floor (std::log10 (juce::jmax (0.1, intervalMs))));
        const double norm = intervalMs / mag;
        intervalMs = (norm < 1.5 ? 1.0 : (norm < 3.5 ? 2.0 : (norm < 7.5 ? 5.0 : 10.0))) * mag;

        const int64_t interval = juce::jmax<int64_t> (1, (int64_t) (intervalMs * sr / 1000.0));
        const int64_t first = (int64_t) std::ceil (startAbs);
        const int64_t last  = (int64_t) std::floor (startAbs + nSamples) - 1;
        if (last < first)
            return;

        // First multiple of the interval >= first (correct for negatives too).
        const int64_t q = (first >= 0) ? ((first + interval - 1) / interval)
                                       : (- ((-first) / interval));
        int64_t s = q * interval;

        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        for (; s <= last; s += interval)
        {
            const float x = xOf ((double) s);

            g.setColour (juce::Colours::white.withAlpha (0.08f));
            g.drawLine (x, r.getY(), x, r.getBottom(), 1.0f);   // antialiased: no pixel snapping

            const int msAgo = (int) std::llround ((double) (last - s) / sr * 1000.0);
            g.setColour (juce::Colours::white.withAlpha (0.35f));
            g.drawText (juce::String (msAgo) + " ms", (int) x + 3, (int) (r.getBottom() - 15), 56, 12,
                        juce::Justification::left);
        }
    };

    if (beatMode && bpm.hasValue() && beatValid)
    {
        const double spb = sr * 60.0 / juce::jmax (20.0, *bpm); // samples per beat
        const double hbStart = beatOff + startAbs / spb;
        const double hbEnd   = beatOff + (startAbs + nSamples) / spb;

        for (int k = (int) std::ceil (hbStart); k <= (int) std::floor (hbEnd); ++k)
        {
            const double samplePos = ((double) k - beatOff) * spb; // absolute sample of beat k
            const float x = xOf (samplePos);
            const bool isBar = (k % 4) == 0;

            g.setColour (juce::Colours::white.withAlpha (isBar ? 0.18f : 0.08f));
            g.drawLine (x, r.getY(), x, r.getBottom(), 1.0f);   // antialiased: no pixel snapping

            if (isBar)
            {
                g.setFont (juce::Font (juce::FontOptions (10.0f)));
                g.setColour (juce::Colours::white.withAlpha (0.35f));
                g.drawText (juce::String (k / 4 + 1), (int) x + 3, (int) (r.getY() + 4), 30, 12,
                            juce::Justification::left);
            }
        }

        return;
    }

    // ms ruler - also the fallback when beat mode has no host tempo
    drawMsRuler ();

    if (beatMode)
    {
        g.setColour (juce::Colours::white.withAlpha (0.4f));
        g.setFont (juce::Font (juce::FontOptions (10.5f)));
        g.drawText ("no host tempo - ms ruler", (int) (r.getX() + 8), (int) (r.getBottom() - 32), 200, 13,
                    juce::Justification::left);
    }
}

//==============================================================================
float IAMDeafAudioProcessorEditor::getParamValue (const juce::String& paramID) const
{
    auto* p = apvts.getParameter (paramID);
    if (p == nullptr)
        return 0.0f;

    // AudioParameterBool is NOT derived from AudioParameterFloat (both hang
    // off RangedAudioParameter) - a Float-only cast silently read 0 for
    // every bool param (Matrix FX, SC Sync, ...), killing those toggles.
    if (auto* f = dynamic_cast<juce::AudioParameterFloat*> (p))
        return f->get();

    if (auto* b = dynamic_cast<juce::AudioParameterBool*> (p))
        return b->get() ? 1.0f : 0.0f;

    return 0.0f;
}

int IAMDeafAudioProcessorEditor::windowPresetIndex() const
{
    return juce::jlimit (0, numWindowPresets - 1,
                         (int) std::lround (getParamValue (IAMDeafAudioProcessor::scopeWinID)));
}

double IAMDeafAudioProcessorEditor::windowPresetSeconds (int presetIndex) const
{
    presetIndex = juce::jlimit (0, numWindowPresets - 1, presetIndex);
    const auto& p = windowPresets[presetIndex];

    if (p.beats > 0.0)
        return p.beats * 60.0 / juce::jmax (20.0, effectiveBpm ());

    return p.ms * 0.001;
}

double IAMDeafAudioProcessorEditor::effectiveBpm() const
{
    // While paused the tempo frozen at pause time wins, so beat-based window
    // sizes cannot jump when the live transport changes or stops. The latched
    // BPM covers hosts whose playhead info degrades on stop, and the stopped
    // cache covers the frozen state after Stop (no grid wobble at all).
    if (paused && frozenBpm.hasValue())
        return *frozenBpm;

    if (stoppedFrozen && stoppedCacheValid && stoppedBpm > 1.0)
        return stoppedBpm;

    if (hostBpm.hasValue())
        return *hostBpm;

    if (latchedBpm > 1.0)
        return latchedBpm;

    return 120.0;
}

int IAMDeafAudioProcessorEditor::currentWindowSamples() const
{
    const double sr = audioProcessor.getSampleRate();
    const double zoom = juce::jlimit (0.25, 4.0, (double) getParamValue (IAMDeafAudioProcessor::scopeZoomID));
    const double seconds = windowPresetSeconds (windowPresetIndex()) / zoom;

    return juce::jlimit (64, audioProcessor.getScopeRingLength(), (int) (seconds * sr));
}

juce::Rectangle<int> IAMDeafAudioProcessorEditor::scopeArea() const
{
    return { 280, 124, getWidth() - 300, getHeight() - 234 };
}

//==============================================================================
// Scope data pipeline
//==============================================================================
void IAMDeafAudioProcessorEditor::updateMirror()
{
    const int64_t head = audioProcessor.getScopeTotalWritten();
    const int L = audioProcessor.getScopeRingLength();

    // Full resync needed when the mirror was never built, the ring length
    // changed (sample rate), the write head went backwards (prepareToPlay),
    // or the timer stalled so long that fresh samples would be lost.
    const bool needResync = ! mirrorValid || L != mirrorRingLen || head < mirrorAbsEnd
                         || (head - mirrorAbsEnd) > (int64_t) L - 64;

    if (needResync)
    {
        const int64_t from = std::max<int64_t> (0, head - L);
        const int n = (int) (head - from);

        mirrorRingLen = L;
        mirrorBuf.assign ((size_t) L * 6, 0.0f);
        spanTmp.assign ((size_t) juce::jmax (n, 1) * 6, 0.0f);

        const int got = (n > 0) ? audioProcessor.readScopeSpan (spanTmp.data(), from, n) : 0;

        for (int ch = 0; ch < 6; ++ch)
        {
            const float* src = spanTmp.data() + (size_t) ch * got;
            float* dst = mirrorBuf.data() + (size_t) ch * L;

            for (int i = 0; i < got; ++i)
            {
                const int64_t abs = from + i;
                dst[(size_t) (((abs % L) + L) % L)] = src[i];
            }
        }

        mirrorValidFrom = from;
        mirrorAbsEnd = head;
        mirrorValid = (got == n);
        return;
    }

    // Incremental copy of just the fresh samples (keeps the lock hold time
    // in the microsecond range, no matter how wide the display window is).
    const int64_t newCount64 = head - mirrorAbsEnd;
    if (newCount64 <= 0)
        return;

    const int newCount = (int) newCount64;
    spanTmp.resize ((size_t) newCount * 6);

    const int got = audioProcessor.readScopeSpan (spanTmp.data(), mirrorAbsEnd, newCount);
    if (got != newCount)
    {
        mirrorValid = false;   // desynced - full resync on the next tick
        return;
    }

    for (int ch = 0; ch < 6; ++ch)
    {
        const float* src = spanTmp.data() + (size_t) ch * got;
        float* dst = mirrorBuf.data() + (size_t) ch * mirrorRingLen;

        // Copy in at most two chunks, split at the ring wrap.
        int64_t abs = mirrorAbsEnd;
        int i = 0;
        while (i < got)
        {
            const int64_t pos = ((abs % mirrorRingLen) + mirrorRingLen) % mirrorRingLen;
            const int chunk = (int) std::min<int64_t> (got - i, mirrorRingLen - pos);
            std::memcpy (dst + pos, src + i, (size_t) chunk * sizeof (float));
            abs += chunk;
            i += chunk;
        }
    }

    mirrorAbsEnd = head;
    mirrorValidFrom = std::max (mirrorValidFrom, mirrorAbsEnd - mirrorRingLen);
}

void IAMDeafAudioProcessorEditor::freezeScope()
{
    const int64_t head = audioProcessor.getScopeTotalWritten();
    const int L = audioProcessor.getScopeRingLength();

    frozenLen = (int) juce::jmin<int64_t> ((int64_t) L, head);
    frozenValidFrom = head - frozenLen;
    frozenBuf.assign ((size_t) juce::jmax (0, frozenLen) * 6, 0.0f);

    if (frozenLen > 0)
        audioProcessor.readScopeSpan (frozenBuf.data(), frozenValidFrom, frozenLen);

    // Transport state at freeze time - the frozen grid must not drift.
    frozenBpm = hostBpm;
    frozenBeatOffset = audioProcessor.getScopeBeatOffset();
    frozenBeatValid = audioProcessor.isScopeBeatOffsetValid();

    previewValid = false;
    previewCacheValid = false;

    // Right-aligned at the newest sample, 1:1 zoom.
    pausedZoom = 1.0;
    displayWindow = currentWindowSamples();
    pausedStart = (double) (frozenValidFrom + frozenLen) - pausedWindowSamples();
    clampPausedView();

    runPreview();
}

void IAMDeafAudioProcessorEditor::runPreview()
{
    if (!paused || frozenLen <= 0)
    {
        previewValid = false;
        return;
    }

    const double sr = audioProcessor.getSampleRate();

    // Re-render only when a relevant setting changed.
    std::array<float, 16> now{};
    now[0]  = getParamValue (IAMDeafAudioProcessor::thresholdID);
    now[1]  = getParamValue (IAMDeafAudioProcessor::ratioID);
    now[2]  = getParamValue (IAMDeafAudioProcessor::attackID);
    now[3]  = getParamValue (IAMDeafAudioProcessor::releaseID);
    now[4]  = getParamValue (IAMDeafAudioProcessor::detectionID);
    now[5]  = getParamValue (IAMDeafAudioProcessor::triggerID);
    now[6]  = getParamValue (IAMDeafAudioProcessor::filterOnID);
    now[7]  = getParamValue (IAMDeafAudioProcessor::hpfID);
    now[8]  = getParamValue (IAMDeafAudioProcessor::lpfID);
    now[9]  = getParamValue (IAMDeafAudioProcessor::mixID);
    now[10] = getParamValue (IAMDeafAudioProcessor::outputID);
    now[11] = getParamValue (IAMDeafAudioProcessor::bypassID);
    now[12] = audioProcessor.isSidechainActive() ? 1.0f : 0.0f;
    now[13] = getParamValue (IAMDeafAudioProcessor::tailCutID);
    now[14] = getParamValue (IAMDeafAudioProcessor::frontCutID);
    now[15] = getParamValue (IAMDeafAudioProcessor::tailOffID);

    if (previewCacheValid && previewSrCache == sr
        && std::equal (now.begin(), now.end(), previewParamCache.begin()))
        return;

    previewOutL.assign  ((size_t) frozenLen, 0.0f);
    previewOutR.assign  ((size_t) frozenLen, 0.0f);
    previewTrigL.assign ((size_t) frozenLen, 0.0f);
    previewTrigR.assign ((size_t) frozenLen, 0.0f);
    previewGainDb.assign ((size_t) frozenLen, 0.0f);
    previewCutFlags.assign ((size_t) frozenLen, 0);

    // Frozen planes are contiguous: dryL, dryR, outL, outR, scL, scR.
    const float* dryL = frozenBuf.data();
    const float* dryR = dryL + frozenLen;
    const float* scL  = dryL + 4 * (size_t) frozenLen;
    const float* scR  = dryL + 5 * (size_t) frozenLen;

    // The engine state restarts from silence at the ring's beginning (~4 s
    // back); only the leftmost attack/release-length stretch can differ from
    // what the live processor had at that moment.
    DuckingEngine eng;
    eng.reset();
    eng.sampleRate      = sr;
    eng.thresholdDb     = now[0];
    eng.ratio           = IAMDeafAudioProcessor::ratioFromParam (now[1]);
    eng.attackMs        = now[2];
    eng.releaseMs       = now[3];
    eng.useRms          = now[4] >= 0.5f;
    eng.internalTrigger = now[5] >= 0.5f;
    eng.filterOn        = now[6] >= 0.5f;
    eng.hpfHz           = now[7];
    eng.lpfHz           = now[8];
    eng.mix             = now[9] * 0.01f;
    eng.outputDb        = now[10];
    eng.bypass          = now[11] >= 0.5f;
    eng.scAvailable     = now[12] >= 0.5f;
    eng.tailCutMs       = now[13];
    eng.frontCutMs      = now[14];
    eng.tailOffsetMs    = now[15];

    eng.processSpan (dryL, dryR, scL, scR, frozenLen,
                     previewOutL.data(), previewOutR.data(),
                     previewTrigL.data(), previewTrigR.data(),
                     previewGainDb.data(), previewCutFlags.data());

    previewParamCache = now;
    previewSrCache = sr;
    previewCacheValid = true;
    previewValid = true;
}

double IAMDeafAudioProcessorEditor::pausedWindowSamples() const
{
    const double base = (double) juce::jmax (64, displayWindow);
    const double maxN = (double) juce::jmax (64, frozenLen);
    return juce::jlimit (64.0, maxN, base / pausedZoom);
}

//==============================================================================
// Matrix FX: hexagon skin (always on) + glyph rain around the controls
//==============================================================================
void IAMDeafAudioProcessorEditor::buildHexSkin()
{
    const int W = getWidth(), H = getHeight();
    if (W == hexSkinW && H == hexSkinH && hexSkin != nullptr)
        return;

    hexSkinW = W;
    hexSkinH = H;
    hexSkin = std::make_unique<juce::Image> (juce::Image::ARGB, W, H, true);

    juce::Graphics hg (*hexSkin);
    hg.setColour (juce::Colour (0xFF9C27B0).withAlpha (0.17f));

    const float s = 26.0f;                          // hexagon radius
    const float vSpacing = std::sqrt (3.0f) * s;
    const float d60 = juce::MathConstants<float>::pi / 3.0f;

    juce::Path hexes;
    int j = 0;
    for (float cx = -s; cx < (float) W + s; cx += 1.5f * s, ++j)
    {
        const float yOff = (j & 1) ? (vSpacing * 0.5f) : 0.0f;

        for (float cy = -vSpacing + yOff; cy < (float) H + vSpacing; cy += vSpacing)
        {
            for (int k = 0; k < 6; ++k)
            {
                const float a = d60 * (float) k;
                const float px = cx + s * std::cos (a);
                const float py = cy + s * std::sin (a);
                if (k == 0) hexes.startNewSubPath (px, py);
                else        hexes.lineTo (px, py);
            }
            hexes.closeSubPath ();
        }
    }

    hg.strokePath (hexes, juce::PathStrokeType (1.2f));
}

void IAMDeafAudioProcessorEditor::updateMatrix (double dt)
{
    const int W = getWidth();
    const int H = getHeight();
    // Width-aware spacing: ~72 columns at any window width, so the glyph
    // budget spreads over the whole window instead of starving the right
    // side (a fixed 12 px spacing made ~125 columns on wide windows and the
    // per-frame cap only ever fed the leftmost ones).
    const int colSpacing = juce::jmax (12, W / 72);
    const int cellH = 13;
    const int wantCols = juce::jmax (1, W / colSpacing);
    const int glyphCount = rainKatakana ? katakanaGlyphCount : asciiGlyphCount;

    if ((int) matrixCols.size() != wantCols)
    {
        matrixCols.assign ((size_t) wantCols, MatrixColumn {});
        for (auto& c : matrixCols)
            c.spawnIn = matrixRng.nextFloat () * 1.5f;
    }

    for (auto& c : matrixCols)
    {
        if (!c.active)
        {
            c.spawnIn -= (float) dt;
            if (c.spawnIn <= 0.0f)
            {
                c.active   = true;
                c.headY    = -matrixRng.nextFloat () * (float) H * 0.4f;
                c.speed    = 90.0f + matrixRng.nextFloat () * 190.0f;
                // Wide layouts get shorter trails so the per-frame budget
                // still reaches every column.
                c.trailLen = (W > 1100) ? 5 + matrixRng.nextInt (6)    // 5..10
                                        : 8 + matrixRng.nextInt (11);  // 8..18
                c.chars.assign ((size_t) c.trailLen,
                                (uint8_t) matrixRng.nextInt (glyphCount));
                c.mutateIn = 0.08f + matrixRng.nextFloat () * 0.25f;
            }
            continue;
        }

        c.headY += c.speed * (float) dt;

        // Glyphs mutate slowly - the classic code-rain shimmer.
        c.mutateIn -= (float) dt;
        if (c.mutateIn <= 0.0f)
        {
            c.chars[(size_t) matrixRng.nextInt (c.trailLen)] =
                (uint8_t) matrixRng.nextInt (glyphCount);
            c.mutateIn = 0.08f + matrixRng.nextFloat () * 0.25f;
        }

        if (c.headY - (float) c.trailLen * (float) cellH > (float) H)
        {
            c.active  = false;
            c.spawnIn = 0.1f + matrixRng.nextFloat () * 1.4f;
        }
    }
}

void IAMDeafAudioProcessorEditor::drawMatrixRain (juce::Graphics& g)
{
    const float H = (float) getHeight ();
    const int colSpacing = juce::jmax (12, getWidth() / 72), cellH = 13;
    const int maxGlyphs = 480;   // hard CPU cap per frame

    const std::vector<std::string>& glyphs =
        rainKatakana ? katakanaGlyphs() : asciiGlyphs();

    g.setFont (rainFont);

    // Per-column share of the global budget: no column may be starved by
    // an earlier one claiming everything.
    const int perCol = juce::jmax (1, maxGlyphs
                                   / juce::jmax (1, (int) matrixCols.size ()));

    int drawn = 0;
    for (int c = 0; c < (int) matrixCols.size () && drawn < maxGlyphs; ++c)
    {
        const auto& col = matrixCols[(size_t) c];
        if (!col.active)
            continue;

        const float x = (float) c * colSpacing;
        int colDrawn = 0;

        for (int k = 0; k < col.trailLen && colDrawn < perCol; ++k)
        {
            const float y = col.headY - (float) k * (float) cellH;
            if (y < -cellH || y > H + cellH)
                continue;

            const float fade = 1.0f - (float) k / (float) juce::jmax (1, col.trailLen);
            const float alpha = 0.8f * fade * fade + 0.02f;
            if (alpha < 0.05f)   // sub-visible tail: skip the draw call
                continue;

            g.setColour (juce::Colour (0xFFE040FB).withAlpha (alpha));
            g.drawText (juce::String::fromUTF8 (glyphs[(size_t) col.chars[(size_t) k]].c_str ()),
                        (int) x, (int) y, colSpacing, cellH, juce::Justification::centred);
            ++colDrawn;
            ++drawn;
        }
    }
}

void IAMDeafAudioProcessorEditor::clampPausedView()
{
    const double n = pausedWindowSamples();
    const double lo = (double) frozenValidFrom;
    const double hi = (double) (frozenValidFrom + frozenLen) - n;
    pausedStart = (hi > lo) ? juce::jlimit (lo, hi, pausedStart) : lo;
}

//==============================================================================
// Mouse: live wheel zoom on the parameter; paused wheel zoom is cursor
// anchored on the frozen view, dragging pans.
//==============================================================================
void IAMDeafAudioProcessorEditor::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    if (!scopeArea().contains (e.getPosition()))
        return;

    const double fine = e.mods.isShiftDown() ? 0.3 : 1.0;

    if (paused)
    {
        // Cursor-anchored zoom into the frozen data.
        const double n0 = pausedWindowSamples();
        const double fx = juce::jlimit (0.0, 1.0,
            (double) (e.getPosition().getX() - scopeArea().getX()) / (double) scopeArea().getWidth());
        const double cursorAbs = pausedStart + fx * n0;

        const double factor = 1.0 + (wheel.deltaY > 0.0 ? 0.15 : -0.15) * fine;
        pausedZoom = juce::jlimit (1.0, 64.0, pausedZoom * factor);

        const double n1 = pausedWindowSamples();
        pausedStart = cursorAbs - fx * n1;
        clampPausedView();
        repaint();
        return;
    }

    if (auto* p = dynamic_cast<juce::AudioParameterFloat*> (apvts.getParameter (IAMDeafAudioProcessor::scopeZoomID)))
    {
        // JUCE convention: positive deltaY = increase = zoom in.
        const float step = (wheel.deltaY > 0.0f ? 0.15f : -0.15f) * (float) fine;
        const float newZoom = juce::jlimit (0.25f, 4.0f, p->get() * (1.0f + step));
        p->setValueNotifyingHost (p->getNormalisableRange().convertTo0to1 (newZoom));
    }
}

void IAMDeafAudioProcessorEditor::mouseDown (const juce::MouseEvent& e)
{
    if (paused && scopeArea().contains (e.getPosition()))
    {
        scopeDragging = true;
        lastDragX = e.getPosition().getX();
    }
}

void IAMDeafAudioProcessorEditor::mouseDrag (const juce::MouseEvent& e)
{
    if (!scopeDragging || !paused)
        return;

    const int dx = e.getPosition().getX() - lastDragX;
    lastDragX = e.getPosition().getX();

    // Grab the waveform: dragging right moves the view back in time.
    pausedStart -= (double) dx / (double) scopeArea().getWidth() * pausedWindowSamples();
    clampPausedView();
    repaint();
}

void IAMDeafAudioProcessorEditor::mouseUp (const juce::MouseEvent&)
{
    scopeDragging = false;
}

void IAMDeafAudioProcessorEditor::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (!scopeArea().contains (e.getPosition()))
        return;

    if (paused)
    {
        pausedZoom = 1.0;
        pausedStart = (double) (frozenValidFrom + frozenLen) - pausedWindowSamples();
        clampPausedView();
    }
    else
    {
        setParam (IAMDeafAudioProcessor::scopeZoomID, 1.0f);
    }

    repaint();
}

//==============================================================================
void IAMDeafAudioProcessorEditor::timerCallback()
{
    // Host transport (for the beat grid).
    hostBpm.reset();
    hostPlaying = false;
    if (auto* ph = audioProcessor.getPlayHead())
        if (auto info = ph->getPosition())
        {
            if (auto bpm = info->getBpm())
            {
                hostBpm = *bpm;
                latchedBpm = *bpm;   // once seen, the tempo never "un-sees" itself
            }
            hostPlaying = info->getIsPlaying();
        }

    // Frame dt for the timebase follower (smoothed: jittery frame times would
    // otherwise modulate the follower speed and shimmer the grid lines).
    const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>
        (std::chrono::steady_clock::now ().time_since_epoch ()).count ();
    double dtRaw = 0.016;
    if (lastTickNs != 0)
        dtRaw = juce::jlimit (0.001, 0.1, (double) (nowNs - lastTickNs) * 1e-9);
    lastTickNs = nowNs;

    dtSmoothed = (dtSmoothed <= 0.0) ? dtRaw : dtSmoothed * 0.8 + dtRaw * 0.2;

    // Matrix rain animation advances on the smoothed frame dt.
    if (getParamValue (IAMDeafAudioProcessor::scopeMatrixID) >= 0.5f)
        updateMatrix (dtSmoothed);

    if (!paused)
    {
        updateMirror();
        displayWindow = currentWindowSamples();

        // ---- SC Sync event bookkeeping ----
        const int64_t head = audioProcessor.getScopeTotalWritten ();

        // Stopped transport with a static write head: hold the picture
        // exactly instead of integrating tiny follower deltas.
        // The write head is ground truth: it only advances while
        // processBlock runs, so a static head means no audio moved -
        // regardless of what the host's playing/playhead info reports.
        // (Gating on !hostPlaying made the freeze flicker on Stop in Ableton:
        // the playing flag toggles for a tick or two, and every flicker tick
        // drew the LIVE timebase = one visible grid jump.)
        const bool headStatic = (head == prevHeadSeen);

        if (head < prevHeadSeen)   // prepareToPlay reset the counters
        {
            lastSyncTriggerSeq = -1;
            lastSyncOnsetSeq = -1;
            scTriggerAbs = -1;
            latencyTriggerAbs = -1;
            pendingLatency.clear ();
            latencyValid = false;
        }
        prevHeadSeen = head;

        // Stopped-transport freeze: after 3 static ticks, cache the render
        // timebase so nothing (grid included) can move while stopped, no
        // matter what the host's playhead info does.
        if (headStatic)
            ++stoppedTicks;
        else
        {
            stoppedTicks = 0;
            stoppedCacheValid = false;
        }

        const bool wantFrozen = headStatic && stoppedTicks >= 3;
        if (wantFrozen && !stoppedCacheValid)
        {
            stoppedStartAbs  = dispTotal - (double) displayWindow;
            stoppedN         = displayWindow;
            stoppedBpm       = effectiveBpm ();
            stoppedBeatOff   = audioProcessor.getScopeBeatOffset ();
            stoppedBeatValid = audioProcessor.isScopeBeatOffsetValid ();
            stoppedCacheValid = true;
        }
        stoppedFrozen = wantFrozen;

        const int64_t trigSeq = audioProcessor.getScopeTriggerSeq ();
        if (trigSeq != lastSyncTriggerSeq)
        {
            lastSyncTriggerSeq = trigSeq;
            scTriggerAbs      = audioProcessor.getScopeTriggerPos ();
            latencyTriggerAbs = scTriggerAbs;
        }

        const int64_t onsetSeq = audioProcessor.getScopeOnsetSeq ();
        if (onsetSeq != lastSyncOnsetSeq)
        {
            lastSyncOnsetSeq = onsetSeq;
            const int64_t onPos = audioProcessor.getScopeOnsetPos ();

            if (latencyTriggerAbs >= 0 && onPos >= latencyTriggerAbs
                && onPos - latencyTriggerAbs < (int64_t) (0.1 * audioProcessor.getSampleRate ()))
            {
                pendingLatency.push_back (onPos - latencyTriggerAbs);
                if (pendingLatency.size () > 16)
                    pendingLatency.erase (pendingLatency.begin ());

                latencyTriggerAbs = -1;   // consumed by this onset

                std::vector<int64_t> sorted = pendingLatency;
                std::sort (sorted.begin (), sorted.end ());
                latencyMs = (double) sorted[sorted.size () / 2]
                          / audioProcessor.getSampleRate () * 1000.0;
                latencyValid = true;

                // The Measure button holds its result once 16 pairs arrived.
                if (measureMode == 1 && pendingLatency.size () >= 16)
                {
                    latencyFrozenMs = latencyMs;
                    measureMode = 2;
                }
            }
        }

        // ---- Timebase follower ----
        // Free-scroll: the display right edge follows the audio write head.
        // SC Sync: phase-anchored lock. The anchor S = (head - trigger),
        // offset so the newest transient sits 25% from the left, is computed
        // once when Sync turns on and then HELD - the view scrolls smoothly
        // at a fixed phase instead of teleporting on every transient (the
        // old per-transient re-anchor jumped a whole beat per hit, which
        // read as a glitch). S only glides to a new value when the lock goes
        // stale (> half a window); toggling Sync off drops the anchor.
        const bool syncOn = getParamValue (IAMDeafAudioProcessor::scopeSyncID) >= 0.5f;

        if (!syncOn)
        {
            syncAnchorValid = false;
        }
        else if (scTriggerAbs >= 0)
        {
            // S = head - trigger (NO window-offset term): with the anchor
            // held, a -0.75*window term would park the right edge permanently
            // 0.75 windows AHEAD of the write head - i.e. the scope showed
            // mostly not-yet-recorded silence. Without it the view sits at
            // the head and each new transient lands at the right edge when
            // detected, scrolling left at beat speed: everything visible,
            // nothing empty, no jumps.
            const double desiredS = (double) (head - scTriggerAbs);

            if (!syncAnchorValid)
            {
                syncAnchorS = desiredS;
                syncAnchorValid = true;
            }
            else if (std::abs (desiredS - syncAnchorS) > 0.5 * (double) displayWindow)
            {
                syncAnchorS += (desiredS - syncAnchorS) * 0.08;   // stale: glide
            }
        }

        const double rightTarget = syncAnchorValid ? (double) head - syncAnchorS
                                                   : (double) head;

        // Snap on big jumps (first frame, sample-rate change, long stalls).
        // While synced the anchor glides, so no hard snap is needed.
        const double tau = syncOn ? 0.015 : 0.030;
        const double alpha = 1.0 - std::exp (-dtSmoothed / tau);

        if (!dispInit || (!syncOn && std::abs (rightTarget - dispTotal) > 16384.0))
        {
            dispTotal = rightTarget;
            dispInit = true;
        }
        else if (!headStatic)
        {
            dispTotal += (rightTarget - dispTotal) * alpha;
        }
    }
    else
    {
        displayWindow = currentWindowSamples();
        runPreview();
        clampPausedView();
        stoppedFrozen = false;
        stoppedTicks = 0;
    }

    // Adaptive timer rate: 60 Hz only while something actually moves.
    const bool matrixOnNow = getParamValue (IAMDeafAudioProcessor::scopeMatrixID) >= 0.5f;
    const int wantRate = (hostPlaying || matrixOnNow) ? 60 : (paused ? 30 : 15);
    if (wantRate != lastTimerRate)
    {
        lastTimerRate = wantRate;
        startTimerHz (wantRate);
    }

    // Keep the window combo in sync with the parameter (host-side changes).
    if (windowCombo.getSelectedItemIndex() != windowPresetIndex())
        windowCombo.setSelectedItemIndex (windowPresetIndex());

    // GR meter keeps updating while the scope is paused
    grSmoothed += (audioProcessor.getGainReductionDb() - grSmoothed) * 0.2f;

    updateViewControls();
    repaint();
}