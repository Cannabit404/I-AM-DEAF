#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace
{
    // Maps ratio parameter value (0..1000) -> real ratio (1 .. ~1001, >=999 shown as inf).
    // Quadratic over the FULL knob range: fine steps at the bottom (v=32 -> 2:1,
    // v=100 -> 11:1), "1 : inf" only in the last sliver (v >= 999).
    inline float ratioFromParamValue (float v) { return 1.0f + v * v / 1000.0f; }
}

IAMDeafAudioProcessor::IAMDeafAudioProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)
                          .withInput ("Sidechain", juce::AudioChannelSet::stereo(), false)),
      apvts (*this, nullptr, "PARAMETERS",
             {
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { thresholdID, 1 }, "Threshold",
                     juce::NormalisableRange<float> (-60.0f, 0.0f, 0.1f), -24.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { ratioID, 1 }, "Ratio",
                     juce::NormalisableRange<float> (0.0f, 1000.0f, 1.0f), 200.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { attackID, 1 }, "Attack",
                     juce::NormalisableRange<float> (0.1f, 100.0f, 0.01f, 0.3f), 3.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { releaseID, 1 }, "Release",
                     juce::NormalisableRange<float> (10.0f, 1000.0f, 0.1f, 0.3f), 120.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { detectionID, 1 }, "Detection",
                     juce::NormalisableRange<float> (0.0f, 1.0f, 1.0f), 1.0f,
                     juce::AudioParameterFloatAttributes().withLabel ("")),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { triggerID, 1 }, "Trigger",
                     juce::NormalisableRange<float> (0.0f, 1.0f, 1.0f), 0.0f),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { filterOnID, 1 }, "Filter On", false),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { hpfID, 1 }, "SC HPF",
                     juce::NormalisableRange<float> (20.0f, 500.0f, 1.0f, 0.5f), 120.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { lpfID, 1 }, "SC LPF",
                     juce::NormalisableRange<float> (1000.0f, 16000.0f, 1.0f, 0.4f), 6000.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { mixID, 1 }, "Mix",
                     juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { outputID, 1 }, "Output",
                     juce::NormalisableRange<float> (-24.0f, 24.0f, 0.1f), 0.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { tailCutID, 1 }, "Tail Cut",
                     // Skewed for fine resolution at the low end: one-shot
                     // bodies/gaps live in the 50-300 ms zone.
                     juce::NormalisableRange<float> (0.0f, 500.0f, 1.0f, 0.3f), 0.0f),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { bypassID, 1 }, "Bypass", false),
                  std::make_unique<juce::AudioParameterFloat> (
                      juce::ParameterID { frontCutID, 1 }, "Front Cut",
                      juce::NormalisableRange<float> (0.0f, 500.0f, 1.0f, 0.3f), 0.0f),
                  std::make_unique<juce::AudioParameterFloat> (
                      juce::ParameterID { tailOffID, 1 }, "Tail Offset",
                      juce::NormalisableRange<float> (-200.0f, 200.0f, 1.0f), 0.0f),
                 // ---- Scope view state ----
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { viewID, 1 }, "Scope View",
                     juce::NormalisableRange<float> (0.0f, 1.0f, 1.0f), 0.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { sourceID, 1 }, "Scope Source",
                     juce::NormalisableRange<float> (0.0f, 1.0f, 1.0f), 0.0f),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { splitID, 1 }, "Scope Split L/R", false),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { trMainSumID, 1 }, "Trace Main", true),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { trSideSumID, 1 }, "Trace Sidechain", true),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { trMainLID, 1 }, "Trace Main L", true),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { trMainRID, 1 }, "Trace Main R", true),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { trSideLID, 1 }, "Trace Sidechain L", true),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { trSideRID, 1 }, "Trace Sidechain R", true),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { scopeGridID, 1 }, "Scope Grid",
                     juce::NormalisableRange<float> (0.0f, 1.0f, 1.0f), 0.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { scopeAmpID, 1 }, "Scope Amp Scale",
                     juce::NormalisableRange<float> (0.0f, 1.0f, 1.0f), 0.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { scopeWinID, 1 }, "Scope Window",
                     juce::NormalisableRange<float> (0.0f, 8.0f, 1.0f), 1.0f),
                 std::make_unique<juce::AudioParameterFloat> (
                     juce::ParameterID { scopeZoomID, 1 }, "Scope Zoom",
                     juce::NormalisableRange<float> (0.25f, 4.0f, 0.01f, 0.5f), 1.0f),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { scopeStackID, 1 }, "Scope Stack", false),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { scopeSyncID, 1 }, "Scope Sync", false),
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { scopeMatrixID, 1 }, "Matrix FX", false),
             })
{
}

IAMDeafAudioProcessor::~IAMDeafAudioProcessor() {}

//==============================================================================
const juce::String IAMDeafAudioProcessor::getName() const { return "I Am Deaf"; }
bool IAMDeafAudioProcessor::acceptsMidi() const { return false; }
bool IAMDeafAudioProcessor::producesMidi() const { return false; }
bool IAMDeafAudioProcessor::isMidiEffect() const { return false; }
double IAMDeafAudioProcessor::getTailLengthSeconds() const { return 0.0; }

int IAMDeafAudioProcessor::getNumPrograms() { return 1; }
int IAMDeafAudioProcessor::getCurrentProgram() { return 0; }
void IAMDeafAudioProcessor::setCurrentProgram (int) {}
const juce::String IAMDeafAudioProcessor::getProgramName (int) { return {}; }
void IAMDeafAudioProcessor::changeProgramName (int, const juce::String&) {}

//==============================================================================
void IAMDeafAudioProcessor::prepareToPlay (double newSampleRate, int)
{
    sampleRate = newSampleRate;
    duckEngine.reset();
    duckEngine.sampleRate = newSampleRate;
    grDb.store (0.0f);

    // Scope-sync detectors start from silence.
    scFastLevel = scSlowLevel = mainFastLevel = mainSlowLevel = 0.0f;
    lastTriggerAbs = lastOnsetAbs = -1;
    scopeTriggerPos.store (-1);
    scopeOnsetPos.store (-1);

    // (Re)allocate the scope rings for the new sample rate. Audio is stopped
    // here, but the editor may still read - take the lock.
    {
        const juce::SpinLock::ScopedLockType lock (scopeLock);
        scopeRingLength = juce::jmax (8192, (int) (scopeSeconds * newSampleRate));
        scopeData.assign ((size_t) scopeRingLength * 6, 0.0f);
        scopeWritePos = 0;
    }

    scopeTotalWritten.store (0);
    scopeBeatOffset.store (0.0);
    scopeBeatOffsetValid.store (false);
}

void IAMDeafAudioProcessor::releaseResources() {}

bool IAMDeafAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    // Main in/out must be stereo.
    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
        return false;
    if (layouts.getMainInputChannelSet() != juce::AudioChannelSet::stereo())
        return false;

    // Any additional (sidechain) input bus must be stereo or disabled.
    // Ableton Live only ever exposes main + one sidechain to VST3 plugins.
    for (int i = 0; i < layouts.inputBuses.size(); ++i)
    {
        const auto& cs = layouts.inputBuses[(size_t) i];
        if (cs != juce::AudioChannelSet::stereo() && cs != juce::AudioChannelSet::disabled())
            return false;
    }

    return true;
}

//==============================================================================
juce::AudioProcessorParameter* IAMDeafAudioProcessor::getBypassParameter() const
{
    return apvts.getParameter (bypassID);
}

//==============================================================================
float IAMDeafAudioProcessor::ratioFromParam (float v) { return ratioFromParamValue (v); }

juce::String IAMDeafAudioProcessor::ratioText (float v)
{
    const float r = ratioFromParamValue (v);
    if (r >= 999.0f)
        return "1 : inf";
    if (r < 1.05f)
        return "1 : 1";
    return "1 : " + juce::String (r, 1);
}

int IAMDeafAudioProcessor::readScopeSpan (float* out, int64_t fromAbs, int count) const
{
    const juce::SpinLock::ScopedLockType lock (scopeLock);

    const int L = scopeRingLength;
    const int64_t head = scopeTotalWritten.load();
    const int64_t oldest = head - L;

    // Clamp to the range the ring still holds.
    const int64_t from = std::max (fromAbs, std::max<int64_t> (oldest, 0));
    const int64_t to = std::min (fromAbs + (int64_t) count, head);
    if (to <= from)
        return 0;

    const int n = (int) (to - from);
    const int startPos = (int) (((from % L) + L) % L);

    for (int ch = 0; ch < 6; ++ch)
    {
        const float* src = scopeData.data() + (size_t) ch * L;
        float* dst = out + (size_t) ch * n;

        // Copy with ring wrap handled as at most two contiguous chunks.
        const int first = std::min (n, L - startPos);
        std::memcpy (dst, src + startPos, (size_t) first * sizeof (float));
        if (n > first)
            std::memcpy (dst + first, src, (size_t) (n - first) * sizeof (float));
    }

    return n;
}

//==============================================================================
void IAMDeafAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    // Beat-grid sync: capture the host transport position at block start, on
    // the audio thread, so editor and audio share one consistent clock.
    if (auto* ph = getPlayHead())
        if (auto info = ph->getPosition())
        {
            const auto ppq = info->getPpqPosition();
            const auto bpm = info->getBpm();

            if (ppq.hasValue() && bpm.hasValue() && *bpm > 1.0)
            {
                const double samplesPerBeat = sampleRate * 60.0 / *bpm;
                scopeBeatOffset.store (*ppq - (double) scopeTotalWritten.load() / samplesPerBeat);
                scopeBeatOffsetValid.store (true);
            }
        }

    // getBusBuffer returns an AudioBuffer view BY VALUE (it references the host's
    // memory), so hold it as a value, not a pointer.
    auto mainIn  = getBusBuffer (buffer, true, 0);
    auto mainOut = getBusBuffer (buffer, false, 0);
    const int numSamples = buffer.getNumSamples();

    // Absolute sample position of the first sample of this block (before the
    // ring capture advances the write head). Used by the scope-sync detectors.
    const int64_t blockStartAbs = scopeTotalWritten.load ();

    // ---------------------------------------------------------------------
    // Determine whether the host connected the sidechain bus (second input bus).
    const bool scConnected = getChannelCountOfBus (true, 1) >= 2;

    // ---------------------------------------------------------------------
    // Read parameters (snapshot once per block).
    const float threshold = *apvts.getRawParameterValue (thresholdID);
    const float ratio     = ratioFromParamValue (*apvts.getRawParameterValue (ratioID));
    const float attackMs  = *apvts.getRawParameterValue (attackID);
    const float releaseMs = *apvts.getRawParameterValue (releaseID);
    const bool  useRms    = *apvts.getRawParameterValue (detectionID) > 0.5f;
    const bool  internal  = *apvts.getRawParameterValue (triggerID) > 0.5f;
    const bool  filterOn  = *apvts.getRawParameterValue (filterOnID) > 0.5f;
    const float hpfHz     = *apvts.getRawParameterValue (hpfID);
    const float lpfHz     = *apvts.getRawParameterValue (lpfID);
    const float mix       = *apvts.getRawParameterValue (mixID) * 0.01f;
    const float outputDb  = *apvts.getRawParameterValue (outputID);
    const bool  bypass    = *apvts.getRawParameterValue (bypassID) > 0.5f;

    const bool hasSc = scConnected && ! internal;
    scActive.store (hasSc);

    // Raw sidechain bus view (input bus index 1). getBusBuffer returns a view
    // that references the host's memory, so the pointers stay valid for the
    // whole block (and for the scope capture further below).
    const float* scL = nullptr;
    const float* scR = nullptr;
    if (scConnected)
    {
        const auto scIn = getBusBuffer (buffer, true, 1);
        scL = scIn.getReadPointer (0);
        scR = scIn.getReadPointer (1);
    }

    // ---------------------------------------------------------------------
    // Run the shared ducking engine. The editor's paused "preview" re-render
    // runs the very same code, so what the scope shows while paused is what
    // the current settings would do to the frozen audio.
    duckEngine.sampleRate      = sampleRate;
    duckEngine.thresholdDb     = threshold;
    duckEngine.ratio           = ratio;
    duckEngine.attackMs        = attackMs;
    duckEngine.releaseMs       = releaseMs;
    duckEngine.useRms          = useRms;
    duckEngine.internalTrigger = internal;
    duckEngine.filterOn        = filterOn;
    duckEngine.hpfHz           = hpfHz;
    duckEngine.lpfHz           = lpfHz;
    duckEngine.mix             = mix;
    duckEngine.outputDb        = outputDb;
    duckEngine.bypass          = bypass;
    duckEngine.scAvailable     = scConnected;
    duckEngine.tailCutMs       = *apvts.getRawParameterValue (tailCutID);
    duckEngine.frontCutMs      = *apvts.getRawParameterValue (frontCutID);
    duckEngine.tailOffsetMs    = *apvts.getRawParameterValue (tailOffID);

    duckEngine.processSpan (mainIn.getReadPointer (0), mainIn.getReadPointer (1),
                            scL, scR, numSamples,
                            mainOut.getWritePointer (0), mainOut.getWritePointer (1));

    grDb.store (std::max (0.0f, -duckEngine.lastGainDb));

    // Tail-cut flash: note each force-release start, light the scope chip ~400 ms.
    const uint64_t forceCount = duckEngine.forceStartCount;
    if (forceCount != lastSeenForceCount.load ())
    {
        lastSeenForceCount.store (forceCount);
        tailCutFlashUntil.store (monoSamples.load ()
                                 + (int64_t) (0.4 * sampleRate));
    }
    monoSamples.fetch_add (numSamples);

    // Scope diagnostic: dim chip while the Tail Cut budget counts down.
    tailCutArmed.store (duckEngine.tailCutMs > 0.0f
                        && duckEngine.releaseStartSample >= 0
                        && !duckEngine.tailCutLatched
                        && !duckEngine.forceActive);

    // ---------------------------------------------------------------------
    // Oscilloscope capture, six planes: dry main input, processed output and
    // the raw sidechain bus. Dry + SC let the editor re-render the frozen
    // audio with the current settings while paused (preview mode).
    {
        const juce::SpinLock::ScopedLockType lock (scopeLock);

        const float* dryL = mainIn.getReadPointer (0);
        const float* dryR = mainIn.getReadPointer (1);
        const float* outL = mainOut.getReadPointer (0);
        const float* outR = mainOut.getReadPointer (1);
        const int L = scopeRingLength;

        for (int i = 0; i < numSamples; ++i)
        {
            const int pos = (scopeWritePos + i) % L;
            scopeData[(size_t) 0 * L + pos] = dryL[i];
            scopeData[(size_t) 1 * L + pos] = dryR[i];
            scopeData[(size_t) 2 * L + pos] = outL[i];
            scopeData[(size_t) 3 * L + pos] = outR[i];
            scopeData[(size_t) 4 * L + pos] = scL != nullptr ? scL[i] : 0.0f;
            scopeData[(size_t) 5 * L + pos] = scR != nullptr ? scR[i] : 0.0f;
        }

        scopeWritePos = (scopeWritePos + numSamples) % L;
        scopeTotalWritten.fetch_add (numSamples, std::memory_order_relaxed);
    }

    // ---------------------------------------------------------------------
    // Scope-sync detectors: transients on the detection source (sidechain
    // bus, or the main input in internal mode) and level onsets on the main
    // input. The editor pairs them for the SC Sync lock and the latency
    // readout. Purely visual - never touches the audio path.
    {
        const float coefFast = 1.0f - std::exp (-1.0f / (float) (0.001 * sampleRate));
        const float coefSlow = 1.0f - std::exp (-1.0f / (float) (0.150 * sampleRate));
        const int64_t rearmTrig = (int64_t) (0.04 * sampleRate);
        const int64_t rearmOns  = (int64_t) (0.02 * sampleRate);

        const float* mainLp = mainIn.getReadPointer (0);
        const float* mainRp = mainIn.getReadPointer (1);

        const float* syncL = internal ? mainLp : (scConnected ? scL : nullptr);
        const float* syncR = internal ? mainRp : (scConnected ? scR : nullptr);

        for (int i = 0; i < numSamples; ++i)
        {
            const int64_t abs = blockStartAbs + i;

            if (syncL != nullptr)
            {
                const float x = std::max (std::abs (syncL[i]), std::abs (syncR[i]));
                scFastLevel += (x - scFastLevel) * coefFast;
                scSlowLevel += (x - scSlowLevel) * coefSlow;

                if (x > scSlowLevel * 4.0f + 0.002f && x > 0.02f
                    && abs - lastTriggerAbs > rearmTrig)
                {
                    scopeTriggerPos.store (abs);
                    scopeTriggerSeq.fetch_add (1, std::memory_order_release);
                    lastTriggerAbs = abs;
                }
            }

            const float xm = std::max (std::abs (mainLp[i]), std::abs (mainRp[i]));
            mainFastLevel += (xm - mainFastLevel) * coefFast;
            mainSlowLevel += (xm - mainSlowLevel) * coefSlow;

            if (xm > mainSlowLevel * 2.5f + 0.002f && xm > 0.02f
                && abs - lastOnsetAbs > rearmOns)
            {
                scopeOnsetPos.store (abs);
                scopeOnsetSeq.fetch_add (1, std::memory_order_release);
                lastOnsetAbs = abs;
            }
        }
    }
}

//==============================================================================
bool IAMDeafAudioProcessor::hasEditor() const { return true; }

juce::AudioProcessorEditor* IAMDeafAudioProcessor::createEditor()
{
    return new IAMDeafAudioProcessorEditor (*this);
}

//==============================================================================
void IAMDeafAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    if (auto xml = apvts.state.createXml(); xml != nullptr)
        copyXmlToBinary (*xml, destData);
}

void IAMDeafAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes); xml != nullptr)
        apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

//==============================================================================
// This creates new instances of the plugin..
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new IAMDeafAudioProcessor();
}