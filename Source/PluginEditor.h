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
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;

private:
    void timerCallback() override;
    void applyPreset (int presetID);
    void setParam (const juce::String& paramID, float value);
    void updateViewControls();
    void drawScope (juce::Graphics& g, juce::Rectangle<int> area);
    void drawScopeGrid (juce::Graphics& g, const juce::Rectangle<int> area,
                        int windowSamples, int64_t snapshotTotal) const;
    void drawGainMeter (juce::Graphics& g, juce::Rectangle<int> area);

    float getParamValue (const juce::String& paramID) const;
    int windowPresetIndex() const;
    // Length in seconds of the selected time-window preset. Beat-based presets
    // use the host tempo when available, otherwise a 120 BPM fallback.
    double windowPresetSeconds (int presetIndex) const;
    int currentWindowSamples() const;
    juce::Rectangle<int> scopeArea() const;

    IAMDeafAudioProcessor& audioProcessor;
    juce::AudioProcessorValueTreeState& apvts;

    // Scope snapshot (4 channels x display window) + display state
    std::vector<float> scopeBuf;
    std::vector<float> sumBuf;  // scratch for summed (L+R)/2 traces
    std::vector<float> scSumBuf;
    int displayWindow = 8192;   // samples currently displayed
    int64_t snapshotTotal = 0;  // total samples written at snapshot time
    float autoScale = 1.0f;     // peak-normalisation factor (Auto amp scale)
    float grSmoothed = 0.0f;
    bool paused = false;
    int lastSplit = -1;
    bool lastFilterOn = false;

    // Host transport (refreshed by the timer; empty when the host gives none)
    juce::Optional<double> hostBpm;
    bool hostPlaying = false;

    // Controls
    Knob knobThreshold, knobRatio, knobAttack;
    Knob knobRelease, knobMix, knobOutput;
    Knob knobHpf, knobLpf;
    SegToggle viewToggle, sourceToggle, detectionToggle, triggerToggle;
    SegToggle gridToggle, ampScaleToggle;

    juce::TextButton splitBtn, bypassBtn, filterOnBtn;
    juce::TextButton trMainSumBtn, trSideSumBtn;
    juce::TextButton trMainLBtn, trMainRBtn, trSideLBtn, trSideRBtn;
    juce::TextButton presetsBtn, pauseBtn;
    juce::ComboBox windowCombo;
    juce::Label scStatusLabel;

    // Bindings for the boolean ToggleButton parameters (must outlive the editor).
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>
        splitAtt, bypassAtt, filterOnAtt,
        trMainSumAtt, trSideSumAtt, trMainLAtt, trMainRAtt, trSideLAtt, trSideRAtt;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (IAMDeafAudioProcessorEditor)
};