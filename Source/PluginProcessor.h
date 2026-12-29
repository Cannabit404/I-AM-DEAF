#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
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

    juce::AudioProcessorValueTreeState apvts;

    //==============================================================================
    // Oscilloscope + gain-reduction data for the editor (visual only, not audio-critical)

    // The ring buffers hold about scopeSeconds of audio at the current rate.
    static constexpr double scopeSeconds = 4.0;

    int getScopeRingLength() const { return scopeRingLength; }

    // Copies the most recent windowSamples samples of all four channels in
    // chronological order (oldest first) into out (4 blocks of windowSamples
    // floats laid out as [mainL, mainR, scL, scR]). Returns the total number
    // of samples written to the rings at the moment of the snapshot, so the
    // caller can map display indices to absolute sample positions.
    int64_t readScopeData (float* out, int windowSamples) const;

    // Beat-grid sync: the host's PPQ position at absolute ring sample S equals
    // getScopeBeatOffset() + S / samplesPerBeat. Captured on the audio thread
    // from the host playhead; meaningful only while the flag is set.
    double getScopeBeatOffset() const   { return scopeBeatOffset.load(); }
    bool isScopeBeatOffsetValid() const { return scopeBeatOffsetValid.load(); }
    int64_t getScopeTotalWritten() const { return scopeTotalWritten.load(); }

    float getGainReductionDb() const { return grDb.load(); }
    bool isSidechainActive() const { return scActive.load(); }

    // Maps a ratio parameter value (0..1000) to a real ratio (1 .. inf).
    static float ratioFromParam (float v);
    static juce::String ratioText (float v);

private:
    //==============================================================================
    double sampleRate = 44100.0;

    // One-pole filter state (per sidechain channel)
    float hpfZ[2] = { 0.0f, 0.0f };
    float lpfZ[2] = { 0.0f, 0.0f };
    float prevScX[2] = { 0.0f, 0.0f };

    // Envelope follower state (per trigger channel)
    float env[2] = { 0.0f, 0.0f };
    float prevMainX[2] = { 0.0f, 0.0f }; // only used for internal trigger (not filtered)

    // Scope ring buffers: 0 = mainL, 1 = mainR, 2 = scL, 3 = scR (flat: 4 x ringLength)
    mutable juce::SpinLock scopeLock;
    std::vector<float> scopeData;
    int scopeRingLength = 8192;
    int scopeWritePos = 0;
    std::atomic<int64_t> scopeTotalWritten { 0 };
    std::atomic<double> scopeBeatOffset { 0.0 };
    std::atomic<bool> scopeBeatOffsetValid { false };

    std::atomic<float> grDb { 0.0f };
    std::atomic<bool> scActive { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (IAMDeafAudioProcessor)
};