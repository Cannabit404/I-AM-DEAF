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
      scopeScale (1.0f),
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
      presetsBtn ("Presets"),
      scStatusLabel()
{
    setSize (820, 600);
    setResizable (false, false);
    setLookAndFeel (&deafLookAndFeel);

    scopeBuf.resize ((size_t) IAMDeafAudioProcessor::scopeLength * 4);
    sumBuf.resize (IAMDeafAudioProcessor::scopeLength);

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
    // ---- Left column ----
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
    sourceToggle.setBounds (500, 20, 200, 30);

    splitBtn.setBounds   (280, 60, 110, 28);
    bypassBtn.setBounds  (400, 60, 110, 28);
    presetsBtn.setBounds (530, 60, 130, 28);

    // Scope area is used by paint()/drawScope(); keep in sync there.
    // Trace toggles:
    const int traceY = 510, traceH = 28, traceW = 81, gap = 6;
    trMainSumBtn.setBounds (280 + (traceW + gap) * 0, traceY, traceW, traceH);
    trSideSumBtn.setBounds (280 + (traceW + gap) * 1, traceY, traceW, traceH);
    trMainLBtn.setBounds   (280 + (traceW + gap) * 2, traceY, traceW, traceH);
    trMainRBtn.setBounds   (280 + (traceW + gap) * 3, traceY, traceW, traceH);
    trSideLBtn.setBounds   (280 + (traceW + gap) * 4, traceY, traceW, traceH);
    trSideRBtn.setBounds   (280 + (traceW + gap) * 5, traceY, traceW, traceH);

    scStatusLabel.setBounds (280, 546, 520, 22);
}

void IAMDeafAudioProcessorEditor::paint (juce::Graphics& g)
{
    g.fillAll (windowBg);

    // Panels
    g.setColour (panelBg);
    g.fillRoundedRectangle (10.0f, 10.0f, 240.0f, 580.0f, 10.0f);
    g.fillRoundedRectangle (260.0f, 10.0f, 550.0f, 580.0f, 10.0f);

    // Title
    g.setColour (juce::Colours::white);
    g.setFont (juce::Font (juce::FontOptions (16.0f, juce::Font::bold)));
    g.drawText ("I AM DEAF", 20, 16, 220, 22, juce::Justification::centred);

    // Sub-labels for the scope controls row
    g.setColour (juce::Colours::white.withAlpha (0.5f));
    g.setFont (juce::Font (juce::FontOptions (11.0f)));
    g.drawText ("View",   280, 6, 60, 12, juce::Justification::left);
    g.drawText ("Source", 500, 6, 60, 12, juce::Justification::left);
    g.drawText ("Traces (Multi view)", 280, 496, 200, 12, juce::Justification::left);

    drawGainMeter (g, { 20, 538, 220, 24 });
    drawScope (g, { 280, 100, 520, 400 });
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

    // Background + grid, clipped to the scope area
    g.saveState();
    g.reduceClipRegion (area);

    g.setColour (juce::Colour (0xFF0A0A0C));
    g.fillRoundedRectangle (r, 8.0f);

    g.setColour (juce::Colours::white.withAlpha (0.05f));
    for (int i = 1; i < 4; ++i)
        g.drawHorizontalLine ((int) (r.getY() + r.getHeight() * i / 4.0f), r.getX(), r.getRight());
    for (int i = 1; i < 6; ++i)
        g.drawVerticalLine ((int) (r.getX() + r.getWidth() * i / 6.0f), r.getY(), r.getBottom());

    g.setColour (juce::Colours::white.withAlpha (0.15f));
    g.drawHorizontalLine ((int) r.getCentreY(), r.getX(), r.getRight());

    // ---- Read view state ----
    auto getF = [this] (const juce::String& id) -> float
    {
        if (auto* p = dynamic_cast<juce::AudioParameterFloat*> (apvts.getParameter (id)))
            return p->get();
        return 0.0f;
    };

    const int view   = (getF (IAMDeafAudioProcessor::viewID)   >= 0.5f) ? 1 : 0;
    const int source = (getF (IAMDeafAudioProcessor::sourceID) >= 0.5f) ? 1 : 0;
    const bool split = splitBtn.getToggleState();

    const float* data = scopeBuf.data();
    constexpr int L = IAMDeafAudioProcessor::scopeLength;

    // Sidechain sum (recomputed per frame; only needed for summed SC traces)
    static std::vector<float> scSum;
    scSum.assign (L, 0.0f);
    for (int i = 0; i < L; ++i)
        scSum[(size_t) i] = 0.5f * (data[i + 2 * L] + data[i + 3 * L]);

    const float yScale = scopeScale * r.getHeight() * 0.42f;
    const float halfH  = r.getHeight() * 0.24f;

    auto drawTrace = [&] (const float* buf, juce::Colour colour, float yOff)
    {
        juce::Path path;
        for (int i = 0; i < L; ++i)
        {
            const float x = r.getX() + (float) i / (float) (L - 1) * r.getWidth();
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
                drawTrace (data,             accentBlue,   -halfH); // Main L
                drawTrace (data + L,         accentBlueLt,  halfH); // Main R
            }
        }
        else // Sidechain
        {
            if (!split)
                drawTrace (scSum.data(), accentGreen, 0.0f);
            else
            {
                drawTrace (data + 2 * L, accentGreen,   -halfH); // SC L
                drawTrace (data + 3 * L, accentGreenLt,  halfH); // SC R
            }
        }
    }
    else // ---- Multi view: overlay enabled traces ----
    {
        if (trMainSumBtn.getToggleState()) drawTrace (sumBuf.data(), accentBlue,    0.0f);
        if (trSideSumBtn.getToggleState()) drawTrace (scSum.data(),  accentGreen,   0.0f);
        if (trMainLBtn.getToggleState())   drawTrace (data,          accentBlue,    0.0f);
        if (trMainRBtn.getToggleState())   drawTrace (data + L,      accentBlueLt,  0.0f);
        if (trSideLBtn.getToggleState())   drawTrace (data + 2 * L,  accentGreen,   0.0f);
        if (trSideRBtn.getToggleState())   drawTrace (data + 3 * L,  accentGreenLt, 0.0f);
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

void IAMDeafAudioProcessorEditor::timerCallback()
{
    constexpr int L = IAMDeafAudioProcessor::scopeLength;

    // Snapshot scope data (thread-safe inside the processor)
    audioProcessor.readScopeData (scopeBuf.data());

    // Main summed trace
    for (int i = 0; i < L; ++i)
        sumBuf[(size_t) i] = 0.5f * (scopeBuf[(size_t) i] + scopeBuf[(size_t) i + L]);

    // Auto-scale: find peak over all four channels, smooth the scale factor
    float peak = 0.0f;
    for (int i = 0; i < L * 4; ++i)
        peak = juce::jmax (peak, std::abs (scopeBuf[(size_t) i]));

    const float targetScale = (peak > 0.005f) ? (1.0f / peak) : 1.0f;
    scopeScale += (targetScale - scopeScale) * 0.08f;

    // Smooth the GR meter
    grSmoothed += (audioProcessor.getGainReductionDb() - grSmoothed) * 0.2f;

    updateViewControls();
    repaint();
}