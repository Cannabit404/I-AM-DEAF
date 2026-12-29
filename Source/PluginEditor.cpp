#include "PluginProcessor.h"
#include "PluginEditor.h"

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
        { "Default",         -24.0f, 200.0f,   3.0f, 120.0f, 100.0f,  0.0f },
        { "Vocal Ducker",    -30.0f,  44.0f,   5.0f, 150.0f, 100.0f,  0.0f }, // ~20:1
        { "Subtle Glue",     -18.0f,  10.0f,  15.0f, 250.0f, 100.0f, -1.0f }, // 2:1
        { "Pumping",         -36.0f, 200.0f,   1.0f, 400.0f, 100.0f,  0.0f },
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

    // Title
    g.setColour (juce::Colours::white.withAlpha (0.85f));
    g.setFont (juce::Font (juce::FontOptions (11.5f)));
    g.drawFittedText (title, 0, (int) h - 26, (int) w, 13,
                      juce::Justification::centred, 1);

    // Live value while hovering
    if (hovering && param != nullptr && valueText)
    {
        g.setColour (accentBlueLt);
        g.setFont (juce::Font (juce::FontOptions (11.5f, juce::Font::bold)));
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
      scStatusLabel()
{
    setSize (820, 600);
    setResizable (true, true);
    setResizeLimits (820, 600, 1600, 1100);
    setLookAndFeel (&deafLookAndFeel);

    // The timer replaces these with properly sized buffers on its first tick.
    displayWindow = 8192;
    scopeBuf.assign ((size_t) displayWindow * 4, 0.0f);
    sumBuf.assign ((size_t) displayWindow, 0.0f);
    scSumBuf.assign ((size_t) displayWindow, 0.0f);

    // ---- Left column ----
    addAndMakeVisible (knobThreshold);
    addAndMakeVisible (knobRatio);
    addAndMakeVisible (detectionToggle);
    addAndMakeVisible (knobAttack);
    addAndMakeVisible (knobRelease);
    addAndMakeVisible (triggerToggle);
    addAndMakeVisible (filterOnBtn);
    addAndMakeVisible (knobHpf);
    addAndMakeVisible (knobLpf);
    addAndMakeVisible (knobMix);
    addAndMakeVisible (knobOutput);

    filterOnBtn.setButtonText ("Sidechain Filter");
    filterOnBtn.setClickingTogglesState (true);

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
    addAndMakeVisible (windowCombo);

    pauseBtn.setClickingTogglesState (true);
    pauseBtn.onClick = [this] { paused = pauseBtn.getToggleState(); };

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
    const bool multi = viewToggle.isEnabled() // always true; read param below
                       && (apvts.getParameter (IAMDeafAudioProcessor::viewID) != nullptr)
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

    const bool filterOn = filterOnBtn.getToggleState();
    knobHpf.setEnabled (filterOn);
    knobLpf.setEnabled (filterOn);

    const bool scActive = audioProcessor.isSidechainActive();
    scStatusLabel.setText ("Sidechain: " + juce::String (scActive ? "connected" : "not connected"),
                           juce::dontSendNotification);
    scStatusLabel.setColour (juce::Label::textColourId,
                             scActive ? accentGreen : juce::Colours::grey);
}

void IAMDeafAudioProcessorEditor::resized()
{
    const int W = getWidth(), H = getHeight();

    // ---- Left column (top-anchored knobs; GR meter bottom-anchored) ----
    knobThreshold.setBounds (20,   44, 105, 88);
    knobRatio.setBounds     (135,  44, 105, 88);

    detectionToggle.setBounds (20, 140, 220, 26);

    knobAttack.setBounds  (20,  176, 105, 88);
    knobRelease.setBounds (135, 176, 105, 88);

    triggerToggle.setBounds (20, 272, 220, 26);

    filterOnBtn.setBounds (20, 308, 220, 26);

    knobHpf.setBounds (20,  344, 105, 88);
    knobLpf.setBounds (135, 344, 105, 88);

    knobMix.setBounds    (20,  440, 105, 88);
    knobOutput.setBounds (135, 440, 105, 88);

    // ---- Right side ----
    viewToggle.setBounds   (280, 20, 200, 30);
    sourceToggle.setBounds (500, 20, juce::jmin (200, W - 520), 30);

    splitBtn.setBounds   (280, 60, 110, 28);
    bypassBtn.setBounds  (400, 60, 110, 28);
    presetsBtn.setBounds (530, 60, 130, 28);

    // Scope toolbar
    gridToggle.setBounds    (280,  92, 120, 24);
    ampScaleToggle.setBounds (408, 92, 120, 24);
    windowCombo.setBounds   (536,  92, 110, 24);
    pauseBtn.setBounds      (654,  92,  70, 24);

    // Trace toggles + status anchored to the bottom.
    const int traceY = H - 90, traceH = 28, traceW = 81, gap = 6;
    trMainSumBtn.setBounds (280 + (traceW + gap) * 0, traceY, traceW, traceH);
    trSideSumBtn.setBounds (280 + (traceW + gap) * 1, traceY, traceW, traceH);
    trMainLBtn.setBounds   (280 + (traceW + gap) * 2, traceY, traceW, traceH);
    trMainRBtn.setBounds   (280 + (traceW + gap) * 3, traceY, traceW, traceH);
    trSideLBtn.setBounds   (280 + (traceW + gap) * 4, traceY, traceW, traceH);
    trSideRBtn.setBounds   (280 + (traceW + gap) * 5, traceY, traceW, traceH);

    scStatusLabel.setBounds (280, H - 54, W - 310, 22);
}

void IAMDeafAudioProcessorEditor::paint (juce::Graphics& g)
{
    const int W = getWidth(), H = getHeight();

    g.fillAll (windowBg);

    // Panels
    g.setColour (panelBg);
    g.fillRoundedRectangle (10.0f, 10.0f, 240.0f, (float) H - 20.0f, 10.0f);
    g.fillRoundedRectangle (260.0f, 10.0f, (float) W - 270.0f, (float) H - 20.0f, 10.0f);

    // Title
    g.setColour (juce::Colours::white);
    g.setFont (juce::Font (juce::FontOptions (16.0f, juce::Font::bold)));
    g.drawText ("I AM DEAF", 20, 16, 220, 22, juce::Justification::centred);

    // Sub-labels for the scope controls row
    g.setColour (juce::Colours::white.withAlpha (0.5f));
    g.setFont (juce::Font (juce::FontOptions (11.0f)));
    g.drawText ("View",   280, 6, 60, 12, juce::Justification::left);
    g.drawText ("Source", 500, 6, 60, 12, juce::Justification::left);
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

void IAMDeafAudioProcessorEditor::drawScope (juce::Graphics& g, juce::Rectangle<int> area)
{
    auto r = area.toFloat();

    // Background, clipped to the scope area
    g.saveState();
    g.reduceClipRegion (area);

    g.setColour (juce::Colour (0xFF0A0A0C));
    g.fillRoundedRectangle (r, 8.0f);

    const int N = juce::jmax (1, displayWindow);
    const float* data = scopeBuf.data();
    const bool dBMode = getParamValue (IAMDeafAudioProcessor::scopeAmpID) >= 0.5f;

    // Time grid (beat lines or ms ruler)
    drawScopeGrid (g, area, N, snapshotTotal);

    // Faint horizontal reference lines in Auto amp mode
    if (!dBMode)
    {
        g.setColour (juce::Colours::white.withAlpha (0.05f));
        for (int i = 1; i < 4; ++i)
            g.drawHorizontalLine ((int) (r.getY() + r.getHeight() * i / 4.0f), r.getX(), r.getRight());
    }

    // ---- Read view state ----
    const int view   = (getParamValue (IAMDeafAudioProcessor::viewID)   >= 0.5f) ? 1 : 0;
    const int source = (getParamValue (IAMDeafAudioProcessor::sourceID) >= 0.5f) ? 1 : 0;
    const bool split = splitBtn.getToggleState();

    // dBFS amplitude grid
    if (dBMode)
    {
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        for (const float db : { 0.0f, -6.0f, -12.0f, -18.0f, -24.0f, -30.0f })
        {
            const float dy = std::pow (10.0f, db * 0.05f) * r.getHeight() * 0.42f;
            if (dy < 3.0f)
                continue;

            g.setColour (juce::Colours::white.withAlpha (db == 0.0f ? 0.12f : 0.07f));
            g.drawHorizontalLine ((int) (r.getCentreY() - dy), r.getX(), r.getRight());
            g.drawHorizontalLine ((int) (r.getCentreY() + dy), r.getX(), r.getRight());

            if (db != 0.0f)
            {
                g.setColour (juce::Colours::white.withAlpha (0.35f));
                g.drawText (juce::String ((int) db) + " dB",
                            (int) (r.getRight() - 46), (int) (r.getCentreY() - dy - 13), 42, 11,
                            juce::Justification::right);
            }
        }
    }

    // Centre line
    g.setColour (juce::Colours::white.withAlpha (0.15f));
    g.drawHorizontalLine ((int) r.getCentreY(), r.getX(), r.getRight());

    const float yScale = (dBMode ? 1.0f : autoScale) * r.getHeight() * 0.42f;
    const float halfH  = r.getHeight() * 0.24f;

    auto drawTrace = [&] (const float* buf, juce::Colour colour, float yOff)
    {
        juce::Path path;
        for (int i = 0; i < N; ++i)
        {
            const float x = r.getX() + (float) i / (float) (N - 1) * r.getWidth();
            const float y = r.getCentreY() + yOff + buf[i] * yScale;
            if (i == 0) path.startNewSubPath (x, y);
            else        path.lineTo (x, y);
        }
        g.setColour (colour);
        g.strokePath (path, juce::PathStrokeType (1.4f));
    };

    if (view == 0) // ---- Single view ----
    {
        if (source == 0) // Main
        {
            if (!split)
                drawTrace (sumBuf.data(), accentBlue, 0.0f);
            else
            {
                drawTrace (data,           accentBlue,   -halfH); // Main L
                drawTrace (data + N,       accentBlueLt,  halfH); // Main R
            }
        }
        else // Sidechain
        {
            if (!split)
                drawTrace (scSumBuf.data(), accentGreen, 0.0f);
            else
            {
                drawTrace (data + 2 * N, accentGreen,   -halfH); // SC L
                drawTrace (data + 3 * N, accentGreenLt,  halfH); // SC R
            }
        }
    }
    else // ---- Multi view: overlay enabled traces ----
    {
        if (trMainSumBtn.getToggleState()) drawTrace (sumBuf.data(),   accentBlue,    0.0f);
        if (trSideSumBtn.getToggleState()) drawTrace (scSumBuf.data(), accentGreen,   0.0f);
        if (trMainLBtn.getToggleState())   drawTrace (data,            accentBlue,    0.0f);
        if (trMainRBtn.getToggleState())   drawTrace (data + N,        accentBlueLt,  0.0f);
        if (trSideLBtn.getToggleState())   drawTrace (data + 2 * N,    accentGreen,   0.0f);
        if (trSideRBtn.getToggleState())   drawTrace (data + 3 * N,    accentGreenLt, 0.0f);
    }

    // ---- Corner readouts ----
    g.setFont (juce::Font (juce::FontOptions (10.5f)));

    // Time-window info (top right)
    const int winIdx = windowPresetIndex();
    const double zoom = juce::jlimit (0.25, 4.0, (double) getParamValue (IAMDeafAudioProcessor::scopeZoomID));
    const double secs = windowPresetSeconds (winIdx) / zoom;
    g.setColour (juce::Colours::white.withAlpha (0.4f));
    g.drawText (windowPresets[winIdx].name + "  -  " + juce::String (secs, 2) + " s  -  "
                 + juce::String (zoom, 1) + "x",
                (int) (r.getX() + 8), (int) (r.getY() + 5), 280, 13, juce::Justification::left);

    // Auto-scale readout (bottom left, Auto mode only)
    if (!dBMode)
    {
        const float peakDb = (autoScale > 0.0001f) ? -20.0f * std::log10 (autoScale) : 60.0f;
        g.setColour (juce::Colours::white.withAlpha (0.4f));
        g.drawText ("Auto  FS ~ " + juce::String (peakDb, 1) + " dBFS",
                    (int) (r.getX() + 8), (int) (r.getBottom() - 18), 200, 13, juce::Justification::left);
    }

    if (paused)
    {
        g.setColour (juce::Colour (0xFFFFB300));
        g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        g.drawText ("PAUSED", (int) (r.getRight() - 80), (int) (r.getY() + 5), 72, 15, juce::Justification::right);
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
                                                 int N, int64_t snapTotal) const
{
    auto r = area.toFloat();
    const bool beatMode = getParamValue (IAMDeafAudioProcessor::scopeGridID) < 0.5f;
    const double sr = audioProcessor.getSampleRate();

    // Millisecond ruler: lines at a "nice" interval, counted back from the
    // right edge (the newest sample).
    auto drawMsRuler = [&] ()
    {
        double intervalMs = (double) N / 6.0 / sr * 1000.0;
        const double mag = std::pow (10.0, std::floor (std::log10 (juce::jmax (0.1, intervalMs))));
        const double norm = intervalMs / mag;
        intervalMs = (norm < 1.5 ? 1.0 : (norm < 3.5 ? 2.0 : (norm < 7.5 ? 5.0 : 10.0))) * mag;

        const int64_t interval = juce::jmax<int64_t> (1, (int64_t) (intervalMs * sr / 1000.0));
        const int64_t first = snapTotal - N;
        const int64_t last = snapTotal - 1;

        int64_t s = ((first + interval - 1) / interval) * interval; // first multiple >= first

        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        for (; s <= last; s += interval)
        {
            const int i = (int) (s - first);
            const float x = r.getX() + (float) i / (float) (N - 1) * r.getWidth();

            g.setColour (juce::Colours::white.withAlpha (0.08f));
            g.drawVerticalLine ((int) x, r.getY(), r.getBottom());

            const int msAgo = (int) std::llround ((double) (last - s) / sr * 1000.0);
            g.setColour (juce::Colours::white.withAlpha (0.35f));
            g.drawText (juce::String (msAgo) + " ms", (int) x + 3, (int) (r.getBottom() - 15), 56, 12,
                        juce::Justification::left);
        }
    };

    if (beatMode && hostBpm.hasValue() && audioProcessor.isScopeBeatOffsetValid())
    {
        const double spb = sr * 60.0 / juce::jmax (20.0, *hostBpm); // samples per beat
        const double offset = audioProcessor.getScopeBeatOffset();  // beats at 'first' sample
        const int64_t first = snapTotal - N;

        const double hbFirst = offset + (double) first / spb;
        const double hbLast = offset + (double) (first + N - 1) / spb;

        for (int k = (int) std::ceil (hbFirst); k <= (int) std::floor (hbLast); ++k)
        {
            const double samplePos = ((double) k - offset) * spb; // absolute sample of beat k
            const int i = (int) (samplePos - (double) first);
            if (i < 0 || i >= N)
                continue;

            const float x = r.getX() + (float) i / (float) (N - 1) * r.getWidth();
            const bool isBar = (k % 4) == 0;

            g.setColour (juce::Colours::white.withAlpha (isBar ? 0.18f : 0.08f));
            g.drawVerticalLine ((int) x, r.getY(), r.getBottom());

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
    if (auto* p = dynamic_cast<juce::AudioParameterFloat*> (apvts.getParameter (paramID)))
        return p->get();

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
    {
        const double bpm = hostBpm.hasValue() ? *hostBpm : 120.0;
        return p.beats * 60.0 / juce::jmax (20.0, bpm);
    }

    return p.ms * 0.001;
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

void IAMDeafAudioProcessorEditor::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    if (!scopeArea().contains (e.getPosition()))
        return;

    if (auto* p = dynamic_cast<juce::AudioParameterFloat*> (apvts.getParameter (IAMDeafAudioProcessor::scopeZoomID)))
    {
        // JUCE convention: positive deltaY = increase = zoom in.
        const float step = (wheel.deltaY > 0.0f ? 0.15f : -0.15f)
                         * (e.mods.isShiftDown() ? 0.3f : 1.0f);
        const float newZoom = juce::jlimit (0.25f, 4.0f, p->get() * (1.0f + step));
        p->setValueNotifyingHost (p->getNormalisableRange().convertTo0to1 (newZoom));
    }
}

void IAMDeafAudioProcessorEditor::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (scopeArea().contains (e.getPosition()))
        setParam (IAMDeafAudioProcessor::scopeZoomID, 1.0f);
}

void IAMDeafAudioProcessorEditor::timerCallback()
{
    // Host transport (for the beat grid).
    hostBpm.reset();
    hostPlaying = false;
    if (auto* ph = audioProcessor.getPlayHead())
        if (auto info = ph->getPosition())
        {
            if (auto bpm = info->getBpm())
                hostBpm = *bpm;
            hostPlaying = info->getIsPlaying();
        }

    if (!paused)
    {
        displayWindow = currentWindowSamples();
        scopeBuf.assign ((size_t) displayWindow * 4, 0.0f);
        snapshotTotal = audioProcessor.readScopeData (scopeBuf.data(), displayWindow);

        // Summed traces
        sumBuf.assign ((size_t) displayWindow, 0.0f);
        scSumBuf.assign ((size_t) displayWindow, 0.0f);
        for (int i = 0; i < displayWindow; ++i)
        {
            sumBuf[(size_t) i] = 0.5f * (scopeBuf[(size_t) i]
                                       + scopeBuf[(size_t) i + displayWindow]);
            scSumBuf[(size_t) i] = 0.5f * (scopeBuf[(size_t) i + 2 * displayWindow]
                                         + scopeBuf[(size_t) i + 3 * displayWindow]);
        }

        // Auto-scale: find the peak over all four channels of the window,
        // smooth the scale factor.
        float peak = 0.0f;
        for (int i = 0; i < displayWindow * 4; ++i)
            peak = juce::jmax (peak, std::abs (scopeBuf[(size_t) i]));

        const float targetScale = (peak > 0.005f) ? (1.0f / peak) : 1.0f;
        autoScale += (targetScale - autoScale) * 0.08f;
    }

    // Keep the window combo in sync with the parameter (host-side changes).
    if (windowCombo.getSelectedItemIndex() != windowPresetIndex())
        windowCombo.setSelectedItemIndex (windowPresetIndex());

    // GR meter keeps updating while the scope is paused
    grSmoothed += (audioProcessor.getGainReductionDb() - grSmoothed) * 0.2f;

    updateViewControls();
    repaint();
}