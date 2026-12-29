#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "DuckingEngine.h"
#include <atomic>
#include <vector>

class IAMDeafAudioProcessor : public juce::AudioProcessor
{
public:
    IAMDeafAudioProcessor();
    ~IAMDeafAudioProcessor() override;

    //==============================================================================
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    // Expose the APVTS "Bypass" parameter as the canonical bypass, so the
    // VST3 wrapper does not add a second host-side "Bypass" parameter.
    juce::AudioProcessorParameter* getBypassParameter() const override;

    //==============================================================================
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override;

    const juce::String getName() const override;

    bool acceptsMidi() const override;
    bool producesMidi() const override;
    bool isMidiEffect() const override;
    double getTailLengthSeconds() const override;

    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& newName) override;

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    //==============================================================================
    // Parameter IDs
    static constexpr auto thresholdID = "threshold";
    static constexpr auto ratioID     = "ratio";
    static constexpr auto attackID    = "attack";
    static constexpr auto releaseID   = "release";
    static constexpr auto detectionID = "detection";   // 0 = Peak, 1 = RMS
    static constexpr auto triggerID   = "trigger";     // 0 = Sidechain (external), 1 = Internal
    static constexpr auto filterOnID  = "filterOn";
    static constexpr auto hpfID       = "hpf";
    static constexpr auto lpfID       = "lpf";
    static constexpr auto mixID       = "mix";
    static constexpr auto outputID    = "output";
    static constexpr auto tailCutID   = "tailCut";     // silent-tail cap from trigger END (0 = off)
    static constexpr auto frontCutID  = "frontCut";    // max hold per engagement (0 = off)
    static constexpr auto tailOffID   = "tailOffset";  // predicted-end fine-tune offset (ms)
    static constexpr auto bypassID    = "bypass";
    // Scope view state (persisted with the plugin state)
    static constexpr auto viewID      = "scopeView";   // 0 = Single, 1 = Multi
    static constexpr auto sourceID    = "scopeSource"; // 0 = Main, 1 = Sidechain (Single view)
    static constexpr auto splitID     = "scopeSplit";  // L/R split
    static constexpr auto trMainSumID = "trMainSum";
    static constexpr auto trSideSumID = "trSideSum";
    static constexpr auto trMainLID   = "trMainL";
    static constexpr auto trMainRID   = "trMainR";
    static constexpr auto trSideLID   = "trSideL";
    static constexpr auto trSideRID   = "trSideR";
    static constexpr auto scopeGridID = "scopeGrid";    // 0 = Beats, 1 = ms ruler
    static constexpr auto scopeAmpID  = "scopeAmp";     // 0 = Auto, 1 = dBFS
    static constexpr auto scopeWinID  = "scopeWindow";  // time-window preset index
    static constexpr auto scopeZoomID = "scopeZoom";    // 0.25 .. 4.0
    static constexpr auto scopeStackID = "scopeStack";  // Multi view: stacked lanes instead of overlay
    static constexpr auto scopeSyncID  = "scopeSync";   // trigger-locked scope timebase (SC Sync)
    static constexpr auto scopeMatrixID = "scopeMatrix"; // animated Matrix FX background (off by default)

    juce::AudioProcessorValueTreeState apvts;

    //==============================================================================
    // Oscilloscope + gain-reduction data for the editor (visual only, not audio-critical)

    // The ring buffers hold about scopeSeconds of audio at the current rate.
    static constexpr double scopeSeconds = 4.0;

    int getScopeRingLength() const { return scopeRingLength; }

    // Copies up to count samples starting at the absolute sample position
    // fromAbs into out, laid out as six consecutive planes of the returned
    // count: [dryL, dryR, outL, outR, scL, scR]. Older history than the ring
    // holds is not available; the call returns the number of samples copied
    // (0 when fromAbs is entirely out of range). Positions at or beyond the
    // current write head are likewise not available.
    int readScopeSpan (float* out, int64_t fromAbs, int count) const;

    // Beat-grid sync: the host's PPQ position at absolute ring sample S equals
    // getScopeBeatOffset() + S / samplesPerBeat. Captured on the audio thread
    // from the host playhead; meaningful only while the flag is set.
    double getScopeBeatOffset() const   { return scopeBeatOffset.load(); }
    bool isScopeBeatOffsetValid() const { return scopeBeatOffsetValid.load(); }
    int64_t getScopeTotalWritten() const { return scopeTotalWritten.load(); }

    // Scope-sync events, published by the audio thread. The seq counters
    // change whenever a new event is published; the positions are absolute
    // samples (-1 while none has been seen). Trigger = transient on the
    // detection source (sidechain bus, or main input in internal mode);
    // onset = level rise on the main input, used for the latency readout.
    int64_t getScopeTriggerSeq() const { return scopeTriggerSeq.load(); }
    int64_t getScopeTriggerPos() const { return scopeTriggerPos.load(); }
    int64_t getScopeOnsetSeq() const   { return scopeOnsetSeq.load(); }
    int64_t getScopeOnsetPos() const   { return scopeOnsetPos.load(); }

    float getGainReductionDb() const { return grDb.load(); }
    bool isSidechainActive() const { return scActive.load(); }

    // True while the tail-cut flash window is open (scope "TC" chip).
    bool isTailCutIndicating() const { return monoSamples.load() < tailCutFlashUntil.load(); }

    // True while a Tail Cut budget is counting (trigger silent, waiting out
    // the knob value) - the scope shows a dim "TC" chip so the anchor moment
    // is visible in the DAW.
    std::atomic<bool> tailCutArmed { false };
    bool isTailCutArmed() const { return tailCutArmed.load(); }

    // Maps a ratio parameter value (0..1000) to a real ratio (1 .. inf).
    static float ratioFromParam (float v);
    static juce::String ratioText (float v);

private:
    //==============================================================================
    double sampleRate = 44100.0;

    // Shared ducking DSP (filter + envelope + gain computer). State persists
    // across blocks; the editor's paused preview runs its own instance.
    DuckingEngine duckEngine;

    // Scope ring buffers, six planes of ringLength samples each:
    // 0 = dryL, 1 = dryR, 2 = outL, 3 = outR, 4 = scL, 5 = scR
    mutable juce::SpinLock scopeLock;
    std::vector<float> scopeData;
    int scopeRingLength = 8192;
    int scopeWritePos = 0;
    std::atomic<int64_t> scopeTotalWritten { 0 };
    std::atomic<double> scopeBeatOffset { 0.0 };
    std::atomic<bool> scopeBeatOffsetValid { false };

    // Transient / onset detectors for the scope sync (audio thread only).
    // Fast level (tau ~1 ms) vs slow level (tau ~150 ms); a transient fires
    // when the fast level jumps well above the slow one, with re-arm
    // hysteresis so ringing cannot re-trigger.
    float scFastLevel = 0.0f, scSlowLevel = 0.0f;
    float mainFastLevel = 0.0f, mainSlowLevel = 0.0f;
    int64_t lastTriggerAbs = -1;
    int64_t lastOnsetAbs = -1;
    std::atomic<int64_t> scopeTriggerPos { -1 };
    std::atomic<int64_t> scopeTriggerSeq { 0 };
    std::atomic<int64_t> scopeOnsetPos { -1 };
    std::atomic<int64_t> scopeOnsetSeq { 0 };

    std::atomic<float> grDb { 0.0f };
    std::atomic<bool> scActive { false };

    // Tail-cut flash diagnostic: monotonic sample position + flash deadline,
    // so the scope can light a "TC" chip for ~400 ms after each force release.
    std::atomic<int64_t> monoSamples { 0 };
    std::atomic<int64_t> tailCutFlashUntil { 0 };
    std::atomic<uint64_t> lastSeenForceCount { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (IAMDeafAudioProcessor)
};