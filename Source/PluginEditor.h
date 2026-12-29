#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

class IAMDeafAudioProcessor;

//==============================================================================
// A big rotary knob bound to an AudioProcessorValueTreeState float parameter.
class Knob : public juce::Component
{
public:
    Knob (juce::AudioProcessorValueTreeState& vts,
          const juce::String& paramID,
          juce::String title,
          float defaultValue,
          std::function<juce::String (float)> valueText);

    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseEnter (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;

private:
    juce::AudioParameterFloat* param { nullptr };
    juce::String title;
    std::function<juce::String (float)> valueText;
    float defaultValue = 0.0f;
    int dragStartY = 0;
    float dragStartNorm = 0.0f;
    bool hovering = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Knob)
};

//==============================================================================
// A two-option segmented toggle bound to a 0/1 float parameter.
class SegToggle : public juce::Component
{
public:
    SegToggle (juce::AudioProcessorValueTreeState& vts,
              const juce::String& paramID,
              juce::String optionA,
              juce::String optionB);

    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;

private:
    juce::AudioParameterFloat* param { nullptr };
    juce::String optionA, optionB;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SegToggle)
};

//==============================================================================
class IAMDeafAudioProcessorEditor : public juce::AudioProcessorEditor,
                                    private juce::Timer
{
public:
    explicit IAMDeafAudioProcessorEditor (IAMDeafAudioProcessor&);
    ~IAMDeafAudioProcessorEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void applyPreset (int presetID);
    void setParam (const juce::String& paramID, float value);
    void updateViewControls();
    void drawScope (juce::Graphics& g, juce::Rectangle<int> area);
    void drawGainMeter (juce::Graphics& g, juce::Rectangle<int> area);

    IAMDeafAudioProcessor& audioProcessor;
    juce::AudioProcessorValueTreeState& apvts;

    // Scope snapshot (4 channels x scopeLength floats) + display smoothing
    std::vector<float> scopeBuf;
    std::vector<float> sumBuf; // scratch for summed (L+R)/2 traces
    float scopeScale = 1.0f;
    float grSmoothed = 0.0f;
    int lastView = -1;
    int lastSplit = -1;
    bool lastFilterOn = false;

    // Controls
    Knob knobThreshold, knobRatio, knobAttack;
    Knob knobRelease, knobMix, knobOutput;
    Knob knobHpf, knobLpf;
    SegToggle viewToggle, sourceToggle, detectionToggle, triggerToggle;

    juce::TextButton splitBtn, bypassBtn, filterOnBtn;
    juce::TextButton trMainSumBtn, trSideSumBtn;
    juce::TextButton trMainLBtn, trMainRBtn, trSideLBtn, trSideRBtn;
    juce::TextButton presetsBtn;
    juce::Label scStatusLabel;

    // Bindings for the boolean ToggleButton parameters (must outlive the editor).
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>
        splitAtt, bypassAtt, filterOnAtt,
        trMainSumAtt, trSideSumAtt, trMainLAtt, trMainRAtt, trSideLAtt, trSideRAtt;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (IAMDeafAudioProcessorEditor)
};