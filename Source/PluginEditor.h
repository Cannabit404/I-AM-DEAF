#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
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
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;

private:
    void timerCallback() override;
    void applyPreset (int presetID);
    void setParam (const juce::String& paramID, float value);
    void updateViewControls();
    void drawScope (juce::Graphics& g, juce::Rectangle<int> area);
    void drawScopeGrid (juce::Graphics& g, const juce::Rectangle<int> area,
                        double startAbs, double nSamples) const;
    void drawGainMeter (juce::Graphics& g, juce::Rectangle<int> area);

    float getParamValue (const juce::String& paramID) const;
    int windowPresetIndex() const;
    // Length in seconds of the selected time-window preset. Beat-based presets
    // use the host tempo when available, otherwise a 120 BPM fallback.
    double windowPresetSeconds (int presetIndex) const;
    int currentWindowSamples() const;
    juce::Rectangle<int> scopeArea() const;

    //--------------------------------------------------------------------------
    // Scope data pipeline
    void updateMirror();       // incremental copy of fresh ring samples
    void freezeScope();        // pause: snapshot the whole ring, init view
    void runPreview();         // pause: re-render frozen audio with current params
    void clampPausedView();    // keep the paused window inside the frozen data
    double pausedWindowSamples() const;

    IAMDeafAudioProcessor& audioProcessor;
    juce::AudioProcessorValueTreeState& apvts;

    // ---- Display state ----
    int displayWindow = 8192;   // samples in the current live time window
    float autoScale = 1.0f;     // peak-normalisation factor (Auto amp scale)
    float grSmoothed = 0.0f;
    bool paused = false;

    // Smoothed display timebase: absolute sample position of the right edge.
    // Follows the audio write head with a short time constant so the waveform
    // glides instead of stepping in audio-block increments.
    double dispTotal = 0.0;
    bool dispInit = false;
    int64_t lastTickNs = 0;

    // Editor-side mirror of the processor's scope ring (six planes:
    // dryL, dryR, outL, outR, scL, scR). Only the incremental copy touches
    // the processor's lock; rendering reads the mirror lock-free.
    std::vector<float> mirrorBuf;
    std::vector<float> spanTmp;
    int64_t mirrorValidFrom = 0;
    int64_t mirrorAbsEnd = 0;
    int mirrorRingLen = 0;
    bool mirrorValid = false;

    // Frozen data while paused (six contiguous planes) + the paused view.
    std::vector<float> frozenBuf;
    int64_t frozenValidFrom = 0;
    int frozenLen = 0;
    double pausedStart = 0.0;   // absolute sample position at the left edge
    double pausedZoom = 1.0;    // 1 .. 64, cursor-anchored via the wheel
    bool scopeDragging = false;
    int lastDragX = 0;

    // Transport state captured at freeze time (the frozen grid must not
    // drift with the live playhead).
    juce::Optional<double> frozenBpm;
    double frozenBeatOffset = 0.0;
    bool frozenBeatValid = false;

    // Offline preview re-render (paused only): the frozen dry main + sidechain
    // passed through DuckingEngine with the CURRENT settings.
    std::vector<float> previewOutL, previewOutR, previewTrigL, previewTrigR, previewGainDb;
    bool previewValid = false;
    std::array<float, 13> previewParamCache{};
    double previewSrCache = 0.0;
    bool previewCacheValid = false;

    std::vector<float> laneScales;   // per-lane Auto scale (stack mode), smoothed

    // Host transport (refreshed by the timer; empty when the host gives none)
    juce::Optional<double> hostBpm;
    bool hostPlaying = false;

    // ---- Controls ----
    Knob knobThreshold, knobRatio, knobAttack;
    Knob knobRelease, knobMix, knobOutput;
    Knob knobHpf, knobLpf;
    SegToggle viewToggle, sourceToggle, detectionToggle, triggerToggle;
    SegToggle gridToggle, ampScaleToggle;

    juce::TextButton splitBtn, bypassBtn, filterOnBtn;
    juce::TextButton trMainSumBtn, trSideSumBtn;
    juce::TextButton trMainLBtn, trMainRBtn, trSideLBtn, trSideRBtn;
    juce::TextButton presetsBtn, pauseBtn, stackBtn;
    juce::ComboBox windowCombo;
    juce::Label scStatusLabel;

    // Bindings for the boolean ToggleButton parameters (must outlive the editor).
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>
        splitAtt, bypassAtt, filterOnAtt,
        trMainSumAtt, trSideSumAtt, trMainLAtt, trMainRAtt, trSideLAtt, trSideRAtt,
        stackAtt;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (IAMDeafAudioProcessorEditor)
};