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
class Knob : public juce::Component, public juce::SettableTooltipClient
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
class SegToggle : public juce::Component, public juce::SettableTooltipClient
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
    // While paused the tempo frozen at pause time wins, so the window size
    // cannot jump when the live transport changes.
    double windowPresetSeconds (int presetIndex) const;
    double effectiveBpm() const;
    int currentWindowSamples() const;
    juce::Rectangle<int> scopeArea() const;

    //--------------------------------------------------------------------------
    // Scope data pipeline
    void updateMirror();       // incremental copy of fresh ring samples
    void freezeScope();        // pause: snapshot the whole ring, init view
    void runPreview();         // pause: re-render frozen audio with current params
    void clampPausedView();    // keep the paused window inside the frozen data
    double pausedWindowSamples() const;
    void updateMatrix (double dt);
    void drawMatrixRain (juce::Graphics& g);
    void buildHexSkin ();

    IAMDeafAudioProcessor& audioProcessor;
    juce::AudioProcessorValueTreeState& apvts;

    // Hover pop-ups for setTooltip() on knobs/buttons (single instance).
    std::unique_ptr<juce::TooltipWindow> tooltipWindow;

    // ---- Display state ----
    int displayWindow = 8192;   // samples in the current live time window
    float autoScale = 1.0f;     // peak-normalisation factor (Auto amp scale)
    float grSmoothed = 0.0f;
    bool paused = false;

    // Smoothed display timebase: absolute sample position of the right edge.
    // Follows the audio write head with a short time constant so the waveform
    // glides instead of stepping in audio-block increments. In SC Sync mode
    // it follows the last sidechain transient instead (trigger-locked view).
    double dispTotal = 0.0;
    bool dispInit = false;
    int64_t lastTickNs = 0;
    double dtSmoothed = 0.0;

    // SC Sync event bookkeeping (fed by the processor's detectors).
    int64_t prevHeadSeen = 0;
    int64_t lastSyncTriggerSeq = -1;
    int64_t lastSyncOnsetSeq = -1;
    int64_t scTriggerAbs = -1;        // newest transient (keeps the sync lock)
    int64_t latencyTriggerAbs = -1;   // newest transient awaiting onset pairing
    std::vector<int64_t> pendingLatency; // recent SC->onset deltas in samples
    double latencyMs = 0.0;           // rolling median (live)
    bool latencyValid = false;
    int measureMode = 0;              // 0 = off, 1 = collecting, 2 = frozen result
    double latencyFrozenMs = 0.0;     // median held by the Measure button
    bool alignOn = false;             // display-only: shift main trace by latency
    double latchedBpm = 0.0;          // last tempo ever reported by the host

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
    std::vector<uint8_t> previewCutFlags;   // per-sample cut flags (shading)
    bool previewValid = false;
    std::array<float, 16> previewParamCache{};
    double previewSrCache = 0.0;
    bool previewCacheValid = false;

    std::vector<float> laneScales;   // per-lane Auto scale (stack mode), smoothed
    int vcLastState = -1;            // updateViewControls change tracking

    // Matrix FX: optional animated glyph rain around the controls (never
    // inside the scope - the scope's opaque background paints over it) plus
    // an always-on purple hexagon skin. Off-by-default rain costs CPU.
    struct MatrixColumn
    {
        bool active = false;
        float headY = 0.0f;
        float speed = 0.0f;          // px/s
        int trailLen = 0;
        float spawnIn = 0.0f;
        float mutateIn = 0.0f;
        std::vector<uint8_t> chars;  // glyph-table indices
    };
    std::vector<MatrixColumn> matrixCols;
    juce::Random matrixRng;
    juce::Font rainFont;
    bool rainKatakana = true;

    // Cached purple hexagon skin (rebuilt on resize only).
    std::unique_ptr<juce::Image> hexSkin;
    int hexSkinW = 0, hexSkinH = 0;

    // Stopped-transport freeze: while the host is stopped and the write head
    // is static, the whole render timebase is cached so the grid cannot
    // wobble no matter what the host's playhead info does.
    bool stoppedFrozen = false;
    int stoppedTicks = 0;
    double stoppedStartAbs = 0.0;
    int stoppedN = 0;
    double stoppedBpm = 0.0;
    double stoppedBeatOff = 0.0;
    bool stoppedBeatValid = false;
    bool stoppedCacheValid = false;
    int lastTimerRate = 0;

    // SC Sync phase anchor (held timebase shift; see timer tick).
    double syncAnchorS = 0.0;
    bool   syncAnchorValid = false;

    // Host transport (refreshed by the timer; empty when the host gives none)
    juce::Optional<double> hostBpm;
    bool hostPlaying = false;

    // ---- Controls ----
    Knob knobThreshold, knobRatio, knobAttack;
    Knob knobRelease, knobTail, knobFront, knobMix, knobOutput;
    Knob knobHpf, knobLpf;
    SegToggle viewToggle, sourceToggle, detectionToggle, triggerToggle;
    SegToggle gridToggle, ampScaleToggle;

    juce::TextButton splitBtn, bypassBtn, filterOnBtn;
    juce::TextButton trMainSumBtn, trSideSumBtn;
    juce::TextButton trMainLBtn, trMainRBtn, trSideLBtn, trSideRBtn;
    juce::TextButton presetsBtn, pauseBtn, stackBtn, syncBtn, measureBtn, alignBtn, matrixBtn;
    juce::TextButton btnTailBack, btnTailFwd;   // +/- 1 ms predicted-end nudge
    juce::ComboBox windowCombo;
    juce::ComboBox tracePresetCombo;
    juce::Label scStatusLabel;
    juce::Label tailOffsetLabel;
    int vcLastOffset = 0;
    bool offsetCommitting = false;

    // Bindings for the boolean ToggleButton parameters (must outlive the editor).
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>
        splitAtt, bypassAtt, filterOnAtt,
        trMainSumAtt, trSideSumAtt, trMainLAtt, trMainRAtt, trSideLAtt, trSideRAtt,
        stackAtt, syncAtt, matrixAtt;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (IAMDeafAudioProcessorEditor)
};