#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "DuckingEngine.h"
#include "LoudnessMeter.h"
#include <atomic>
#include <cstdint>
#include <memory>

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
    static constexpr auto frontCutID  = "frontCut";    // max hold per engagement (0 = off)
    static constexpr auto bypassID    = "bypass";
    static constexpr auto polarityID  = "polarity";    // Ø invert (null-test aid)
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

    // Length of the history the ring offers, in samples per plane.
    int getScopeRingLength() const { return scopeRingLength.load(); }

    // Changes whenever prepareToPlay starts a new ring (see readScopeSpan):
    // a copy of the history taken before then no longer matches the ring.
    uint32_t getScopeRingEpoch() const { return scopeRingEpoch.load(); }

    // Copies up to count samples starting at absolute sample position fromAbs
    // into out as six consecutive planes [dryL, dryR, outL, outR, scL, scR],
    // each plane exactly <return value> samples long (plane k starts at
    // out + k * returnValue); out needs room for 6 * count floats. Returns the
    // number of samples copied (0 if none). If actualFromOut is non-null it
    // receives the absolute position of the first copied sample, which can be
    // later than fromAbs when the ring no longer holds the start of the
    // requested range (fromAbs itself when nothing was copied).
    //
    // Readable are the positions from 0 up to (not including)
    // getScopeTotalWritten() that are at most about one ring length old.
    // A prepareToPlay that changes neither the sample rate nor the size of
    // the ring keeps its contents; any other starts a new ring, and whatever
    // was captured before it reads as silence. dry is the main input before
    // processing, out the final output (post trim and polarity). Never blocks
    // the audio thread.
    int readScopeSpan (float* out, int64_t fromAbs, int count, int64_t* actualFromOut = nullptr) const;

    // Beat-grid sync: the host's PPQ position at absolute ring sample S equals
    // getScopeBeatOffset() + S / samplesPerBeat. Captured on the audio thread
    // from the host playhead; meaningful only while the flag is set.
    double getScopeBeatOffset() const   { return scopeBeatOffset.load(); }
    bool isScopeBeatOffsetValid() const { return scopeBeatOffsetValid.load(); }

    // Absolute position of the write head: the number of samples captured
    // since the plug-in was created. It keeps counting across prepareToPlay,
    // so a position never refers to two different samples.
    int64_t getScopeTotalWritten() const { return scopeTotalWritten.load(); }

    // Scope-sync events, published by the audio thread. The seq counters
    // change whenever a new event is published; the positions are absolute
    // samples (-1 while none has been seen). Trigger = transient on the
    // detection source (sidechain bus, or main input in internal mode).
    int64_t getScopeTriggerSeq() const { return scopeTriggerSeq.load(); }
    int64_t getScopeTriggerPos() const { return scopeTriggerPos.load(); }

    // Loudness meter (ITU-R BS.1770 K-weighted): momentary 400 ms LUFS,
    // short-term 3 s LUFS and a decaying peak dBFS, for the on-panel readout.
    double getMeterMomentaryLufs() const { return meterMomentaryLufs.load(); }
    double getMeterShortTermLufs() const { return meterShortTermLufs.load(); }
    double getMeterPeakDb() const { return meterPeakDb.load(); }

    float getGainReductionDb() const { return grDb.load(); }
    bool isSidechainActive() const { return scActive.load(); }

    // True while the front-cut flash window is open (scope "FC" chip).
    bool isCutFlashActive() const { return monoSamples.load() < tailCutFlashUntil.load(); }

    // Maps a ratio parameter value (0..1000) to a real ratio (1 .. inf).
    static float ratioFromParam (float v);
    static juce::String ratioText (float v);

private:
    //==============================================================================
    double sampleRate = 44100.0;

    // Shared ducking DSP (filter + envelope + gain computer). State persists
    // across blocks; the editor's paused preview runs its own instance.
    DuckingEngine duckEngine;

    // Scope ring, six planes of scopeCapacity samples each:
    // 0 = dryL, 1 = dryR, 2 = outL, 3 = outR, 4 = scL, 5 = scR
    // The sample at absolute position p sits at index p % scopeCapacity of
    // its plane.
    //
    // The audio thread is the only writer and takes no lock. For every block
    // it first raises scopeWriteEnd to the end of the block (announcing which
    // slots it is about to reuse), then writes the samples, then publishes
    // them by raising scopeTotalWritten. A reader copies positions below
    // scopeTotalWritten and afterwards discards everything older than
    // scopeWriteEnd - scopeCapacity, i.e. every slot the writer may have
    // started to reuse during the copy. The samples are atomics so that this
    // overlap is not a data race; release stores and acquire loads make a
    // reader that sees a reused slot also see the raised scopeWriteEnd.
    //
    // scopeCapacity exceeds the advertised scopeRingLength by a guard region,
    // so the newest scopeRingLength samples stay readable while a block is in
    // flight.
    //
    // scopeResizeLock keeps prepareToPlay (which replaces the buffer when the
    // sample rate or the capacity changes) apart from readers. processBlock
    // never takes it: the host does not run prepareToPlay and processBlock
    // concurrently.
    juce::CriticalSection scopeResizeLock;
    std::unique_ptr<std::atomic<float>[]> scopeData;
    int scopeCapacity = 0;                          // 0 until prepareToPlay
    std::atomic<int> scopeRingLength { 8192 };
    std::atomic<uint32_t> scopeRingEpoch { 0 };
    std::atomic<int64_t> scopeWriteEnd { 0 };
    std::atomic<int64_t> scopeTotalWritten { 0 };
    std::atomic<double> scopeBeatOffset { 0.0 };
    std::atomic<bool> scopeBeatOffsetValid { false };

    // Transient detector for the scope sync (audio thread only).
    // Fast level (tau ~1 ms) vs slow level (tau ~150 ms); a transient fires
    // when the fast level jumps well above the slow one, with re-arm
    // hysteresis so ringing cannot re-trigger.
    float scFastLevel = 0.0f, scSlowLevel = 0.0f;
    int64_t lastTriggerAbs = -1;
    std::atomic<int64_t> scopeTriggerPos { -1 };
    std::atomic<int64_t> scopeTriggerSeq { 0 };

    // Loudness meter state (audio thread only): the shared BS.1770 K-weighted
    // DSP lives in LoudnessMeter.h (unit-tested by the TestHost). The editor
    // reads the published atomics.
    LoudnessMeter meter;
    std::atomic<double> meterMomentaryLufs { -70.0 };
    std::atomic<double> meterShortTermLufs { -70.0 };
    std::atomic<double> meterPeakDb { -70.0 };

    std::atomic<float> grDb { 0.0f };
    std::atomic<bool> scActive { false };

    // Front-cut flash diagnostic: monotonic sample position + flash deadline,
    // so the scope can light an "FC" chip for ~400 ms after each force release.
    std::atomic<int64_t> monoSamples { 0 };
    std::atomic<int64_t> tailCutFlashUntil { 0 };
    std::atomic<uint64_t> lastSeenForceCount { 0 };

    // Audio thread only: writes numSamples of two adjacent scope planes
    // (firstPlane from srcA, firstPlane + 1 from srcB; nullptr = silence),
    // starting at absolute position startAbs. Requires scopeCapacity > 0.
    void writeScopePlanes (int firstPlane, const float* srcA, const float* srcB,
                           int64_t startAbs, int numSamples) noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (IAMDeafAudioProcessor)
};