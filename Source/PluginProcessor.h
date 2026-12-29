#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <atomic>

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

    juce::AudioProcessorValueTreeState apvts;

    //==============================================================================
    // Oscilloscope + gain-reduction data for the editor (visual only, not audio-critical)
    static constexpr int scopeLength = 8192;

    // Reads a snapshot of the scope ring buffers in chronological order
    // (oldest sample first). out: 4 blocks of scopeLength floats,
    // laid out as [mainL, mainR, scL, scR].
    void readScopeData (float* out) const;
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

    // Scope ring buffers: 0 = mainL, 1 = mainR, 2 = scL, 3 = scR
    mutable juce::SpinLock scopeLock;
    std::array<std::array<float, scopeLength>, 4> scopeData = {};
    int scopeWritePos = 0;

    std::atomic<float> grDb { 0.0f };
    std::atomic<bool> scActive { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (IAMDeafAudioProcessor)
};