#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace
{
    // One-pole low-pass coefficient from a cutoff frequency.
    inline float lpfCoeff (float cutoffHz, double sr)
    {
        const float rc = (float) (1.0 / (2.0f * juce::MathConstants<float>::pi * cutoffHz));
        const float dt = (float) (1.0 / sr);
        return dt / (rc + dt);
    }

    inline float decibelsToLinear (float db) { return std::pow (10.0f, db * 0.05f); }

    // Maps ratio parameter value (0..1000) -> real ratio (1 .. ~10001, >=1000 shown as inf)
    inline float ratioFromParamValue (float v) { return 1.0f + (v / 10.0f) * (v / 10.0f); }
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
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { bypassID, 1 }, "Bypass", false),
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
    hpfZ[0] = hpfZ[1] = lpfZ[0] = lpfZ[1] = 0.0f;
    prevScX[0] = prevScX[1] = 0.0f;
    env[0] = env[1] = 0.0f;
    prevMainX[0] = prevMainX[1] = 0.0f;
    grDb.store (0.0f);

    // (Re)allocate the scope rings for the new sample rate. Audio is stopped
    // here, but the editor may still read - take the lock.
    {
        const juce::SpinLock::ScopedLockType lock (scopeLock);
        scopeRingLength = juce::jmax (8192, (int) (scopeSeconds * newSampleRate));
        scopeData.assign ((size_t) scopeRingLength * 4, 0.0f);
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

int64_t IAMDeafAudioProcessor::readScopeData (float* out, int windowSamples) const
{
    const juce::SpinLock::ScopedLockType lock (scopeLock);

    const int L = scopeRingLength;
    const int n = juce::jlimit (1, L, windowSamples);
    const int64_t total = scopeTotalWritten.load();

    // Ring position of the oldest wanted sample (chronological, oldest first).
    int start = scopeWritePos - n;
    while (start < 0)
        start += L;

    for (int ch = 0; ch < 4; ++ch)
    {
        const float* src = scopeData.data() + (size_t) ch * L;
        float* dst = out + (size_t) ch * n;

        for (int i = 0; i < n; ++i)
        {
            const int pos = start + i;
            dst[i] = src[pos >= L ? pos - L : pos];
        }
    }

    return total;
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

    // ---------------------------------------------------------------------
    // Envelope follower / ducking engine.
    // Attack/release in seconds -> smoothing coefficients.
    const float atkCoef = 1.0f - std::exp (-1.0f / (float) (attackMs  * 0.001 * sampleRate));
    const float relCoef = 1.0f - std::exp (-1.0f / (float) (releaseMs * 0.001 * sampleRate));
    const float aLpf    = filterOn ? lpfCoeff (lpfHz, sampleRate) : 1.0f;
    // One-pole high-pass in the form y = a * (y_prev + x - x_prev) uses
    // a = rc / (rc + dt) = 1 - lpfCoeff() at its own cutoff frequency.
    const float aHpf    = filterOn ? (1.0f - lpfCoeff (hpfHz, sampleRate)) : 1.0f;

    // Trigger source channels: sidechain bus, or the main input (internal trigger).
    const float* triggerL = nullptr;
    const float* triggerR = nullptr;
    const bool   triggerFiltered = hasSc; // filters only apply to the sidechain path

    if (hasSc)
    {
        // Sidechain bus is connected: build a view of it (input bus index 1) and
        // read its two channels. getBusBuffer returns a view that references the
        // host's memory, so these pointers stay valid for the whole block.
        const auto scIn = getBusBuffer (buffer, true, 1);
        triggerL = scIn.getReadPointer (0);
        triggerR = scIn.getReadPointer (1);
    }
    else if (internal)
    {
        triggerL = mainIn.getReadPointer (0);
        triggerR = mainIn.getReadPointer (1);
    }

    float gainDb = 0.0f;

    if (bypass)
    {
        // Pure pass-through: bypass means fully transparent.
        for (int i = 0; i < numSamples; ++i)
        {
            mainOut.getWritePointer (0)[i] = mainIn.getReadPointer (0)[i];
            mainOut.getWritePointer (1)[i] = mainIn.getReadPointer (1)[i];
        }
    }
    else if (triggerL != nullptr)
    {
        for (int i = 0; i < numSamples; ++i)
        {
            // ---- Sidechain filtering (HPF -> LPF, one-pole each) ----
            float tl = triggerL[i];
            float tr = triggerR[i];

            if (triggerFiltered)
            {
                const float yl = aHpf * (hpfZ[0] + tl - prevScX[0]);
                hpfZ[0] = yl;
                prevScX[0] = tl;
                tl = yl;

                const float yr = aHpf * (hpfZ[1] + tr - prevScX[1]);
                hpfZ[1] = yr;
                prevScX[1] = tr;
                tr = yr;

                lpfZ[0] += aLpf * (tl - lpfZ[0]);
                lpfZ[1] += aLpf * (tr - lpfZ[1]);
                tl = lpfZ[0];
                tr = lpfZ[1];
            }

            // ---- Envelope follower (Peak or RMS) ----
            const float rl = useRms ? tl * tl : std::abs (tl);
            const float rr = useRms ? tr * tr : std::abs (tr);

            env[0] += (rl > env[0] ? atkCoef : relCoef) * (rl - env[0]);
            env[1] += (rr > env[1] ? atkCoef : relCoef) * (rr - env[1]);

            const float levelL = useRms ? std::sqrt (env[0]) : env[0];
            const float levelR = useRms ? std::sqrt (env[1]) : env[1];
            const float levelDb = 20.0f * std::log10 (std::max (levelL, levelR) + 1e-6f);

            // ---- Gain computer (threshold + ratio) ----
            float targetDb = 0.0f;
            if (levelDb > threshold)
            {
                const float over = levelDb - threshold;
                const float outDb = (ratio >= 999.0f) ? threshold : threshold + over / ratio;
                targetDb = outDb - levelDb;
            }

            // Mix: 0% = no ducking, 100% = full ducking.
            gainDb = mix * targetDb;

            // ---- Apply gain + output trim to the main signal ----
            const float g = decibelsToLinear (gainDb + outputDb);
            mainOut.getWritePointer (0)[i] = mainIn.getReadPointer (0)[i] * g;
            mainOut.getWritePointer (1)[i] = mainIn.getReadPointer (1)[i] * g;
        }
    }
    else
    {
        // Bypass, internal-trigger-less pass-through, or no trigger source.
        for (int i = 0; i < numSamples; ++i)
        {
            const float g = decibelsToLinear (outputDb);
            mainOut.getWritePointer (0)[i] = mainIn.getReadPointer (0)[i] * g;
            mainOut.getWritePointer (1)[i] = mainIn.getReadPointer (1)[i] * g;
        }
        gainDb = 0.0f;
    }

    grDb.store (std::max (0.0f, -gainDb));

    // ---------------------------------------------------------------------
    // Oscilloscope capture: main OUTPUT (so ducking is visible) + raw sidechain.
    {
        const juce::SpinLock::ScopedLockType lock (scopeLock);

        const float* outL = mainOut.getReadPointer (0);
        const float* outR = mainOut.getReadPointer (1);
        const int L = scopeRingLength;

        for (int i = 0; i < numSamples; ++i)
        {
            const int pos = (scopeWritePos + i) % L;
            scopeData[(size_t) pos]         = outL[i];
            scopeData[(size_t) L + pos]     = outR[i];
            scopeData[(size_t) 2 * L + pos] = hasSc ? triggerL[i] : 0.0f;
            scopeData[(size_t) 3 * L + pos] = hasSc ? triggerR[i] : 0.0f;
        }

        scopeWritePos = (scopeWritePos + numSamples) % L;
        scopeTotalWritten.fetch_add (numSamples, std::memory_order_relaxed);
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