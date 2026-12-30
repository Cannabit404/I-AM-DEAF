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

    // The scope ring samples are atomics written on the audio thread: they
    // must be plain lock-free words there.
    static_assert (std::atomic<float>::is_always_lock_free, "the scope ring needs lock-free float atomics");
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
                 std::make_unique<juce::AudioParameterBool> (
                     juce::ParameterID { polarityID, 1 }, "Polarity", false),
                  std::make_unique<juce::AudioParameterFloat> (
                      juce::ParameterID { frontCutID, 1 }, "Front Cut",
                      juce::NormalisableRange<float> (0.0f, 500.0f, 1.0f, 0.3f), 0.0f),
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
void IAMDeafAudioProcessor::prepareToPlay (double newSampleRate, int samplesPerBlock)
{
    const bool rateChanged = ! juce::exactlyEqual (newSampleRate, sampleRate);

    sampleRate = newSampleRate;
    duckEngine.reset();
    duckEngine.sampleRate = newSampleRate;
    grDb.store (0.0f);

    // Feed-forward gain smoothing: no delay buffer, no lookahead - the output
    // is sample-locked to the input. Declare it explicitly so hosts (VST3 PDC)
    // receive a deliberate zero instead of the default by accident.
    setLatencySamples (0);

    meter.prepare (newSampleRate);
    meterMomentaryLufs.store (-70.0);
    meterShortTermLufs.store (-70.0);
    meterPeakDb.store (-70.0);

    // Scope-sync detectors start from silence.
    scFastLevel = scSlowLevel = 0.0f;
    lastTriggerAbs = -1;
    scopeTriggerPos.store (-1);

    // Size the scope ring for the sample rate and block size. The write head
    // keeps counting in either case, so positions the editor still holds can
    // never alias new audio.
    {
        const int ringLength = juce::jmax (8192, (int) (scopeSeconds * newSampleRate));

        // Guard region on top of the advertised length: room for the block in
        // flight plus what lands between a reader sampling the write head and
        // finishing its copy.
        const int guard = juce::jmax (4096, 2 * juce::jlimit (0, 65536, samplesPerBlock),
                                      (int) (0.1 * newSampleRate));
        const int capacity = ringLength + guard;

        // Same rate and same capacity: the ring stays as it is. The slot of a
        // position depends on the capacity alone, so what was captured before
        // remains readable, and a reader in the middle of a copy is not
        // affected. (scopeCapacity is only ever written here, so it can be
        // compared without the lock.)
        //
        // Otherwise a new, silent ring takes its place, and what was captured
        // before reads as silence. Audio is stopped here, but the editor may
        // still read - swap the buffer under the lock. The new epoch tells
        // the editor to drop the copy it made of the old ring.
        if (rateChanged || capacity != scopeCapacity)
        {
            // Value-initialised, i.e. silence.
            auto newData = std::make_unique<std::atomic<float>[]> ((size_t) capacity * 6);

            const juce::ScopedLock lock (scopeResizeLock);
            scopeData = std::move (newData);
            scopeCapacity = capacity;
            scopeRingLength.store (ringLength);
            scopeRingEpoch.fetch_add (1);
        }
    }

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

int IAMDeafAudioProcessor::readScopeSpan (float* out, int64_t fromAbs, int count,
                                          int64_t* actualFromOut) const
{
    if (actualFromOut != nullptr)
        *actualFromOut = fromAbs;

    // Keeps prepareToPlay from replacing the ring during the copy. The audio
    // thread does not take this lock and keeps writing.
    const juce::ScopedLock lock (scopeResizeLock);

    const int cap = scopeCapacity;
    const int64_t head = scopeTotalWritten.load();

    if (out == nullptr || count <= 0 || cap <= 0 || fromAbs >= head)
        return 0;

    // Oldest position whose slot the audio thread has not begun to reuse.
    const auto oldestIntact = [this, cap]
    {
        return std::max<int64_t> (0, scopeWriteEnd.load() - (int64_t) cap);
    };

    // Clamp to the range the ring still holds; only published samples (below
    // the head read above) are copied.
    const int64_t from = std::max (fromAbs, oldestIntact());
    const int64_t to = std::min (fromAbs + (int64_t) count, head);
    if (to <= from)
        return 0;

    const int n = (int) (to - from);
    const int startPos = (int) (from % cap);

    for (int ch = 0; ch < 6; ++ch)
    {
        const std::atomic<float>* src = scopeData.get() + (size_t) ch * (size_t) cap;
        float* dst = out + (size_t) ch * (size_t) n;
        int pos = startPos;

        for (int i = 0; i < n; ++i)
        {
            dst[i] = src[pos].load (std::memory_order_acquire);

            if (++pos == cap)
                pos = 0;
        }
    }

    // The audio thread may have started the next block(s) during the copy and
    // reused the oldest slots. Keep only what was still intact afterwards and
    // close the planes up to the shorter length.
    const int64_t validFrom = std::max (from, oldestIntact());
    if (to <= validFrom)
        return 0;

    const int skip = (int) (validFrom - from);
    const int kept = n - skip;

    if (skip > 0)
        for (int ch = 0; ch < 6; ++ch)
            std::memmove (out + (size_t) ch * (size_t) kept,
                          out + (size_t) ch * (size_t) n + (size_t) skip,
                          (size_t) kept * sizeof (float));

    if (actualFromOut != nullptr)
        *actualFromOut = validFrom;

    return kept;
}

void IAMDeafAudioProcessor::writeScopePlanes (int firstPlane, const float* srcA, const float* srcB,
                                              int64_t startAbs, int numSamples) noexcept
{
    const int cap = scopeCapacity;
    std::atomic<float>* const planeA = scopeData.get() + (size_t) firstPlane * (size_t) cap;
    std::atomic<float>* const planeB = planeA + cap;
    int pos = (int) (startAbs % cap);

    for (int i = 0; i < numSamples; ++i)
    {
        planeA[pos].store (srcA != nullptr ? srcA[i] : 0.0f, std::memory_order_release);
        planeB[pos].store (srcB != nullptr ? srcB[i] : 0.0f, std::memory_order_release);

        if (++pos == cap)
            pos = 0;
    }
}

//==============================================================================
void IAMDeafAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    // A zero-length block carries no audio (hosts use it to flush parameter
    // changes): leave the scope, the meters and the published gain reduction
    // as they are.
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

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

    // Absolute sample position of the first sample of this block (the write
    // head only advances once the block is complete in the scope ring).
    const int64_t blockStartAbs = scopeTotalWritten.load ();

    // The scope ring and the loudness meter are allocated by prepareToPlay;
    // a block that arrives before it is processed but not captured or metered.
    const bool prepared = scopeCapacity > 0;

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
    // whole block.
    const float* scL = nullptr;
    const float* scR = nullptr;
    if (scConnected)
    {
        const auto scIn = getBusBuffer (buffer, true, 1);
        scL = scIn.getReadPointer (0);
        scR = scIn.getReadPointer (1);
    }

    // ---------------------------------------------------------------------
    // Oscilloscope capture, part 1: dry main input and raw sidechain bus.
    // The main input and output buses share the same host channels and the
    // engine works in place, so the dry signal has to be captured before the
    // engine runs. Dry + SC let the editor re-render the frozen audio with
    // the current settings while paused (preview mode).
    if (prepared)
    {
        // Announce the ring slots this block reuses before touching them.
        scopeWriteEnd.store (blockStartAbs + numSamples);

        writeScopePlanes (0, mainIn.getReadPointer (0), mainIn.getReadPointer (1),
                          blockStartAbs, numSamples);
        writeScopePlanes (4, scL, scR, blockStartAbs, numSamples);
    }

    // ---------------------------------------------------------------------
    // Scope-sync detector: transients on the detection source (sidechain
    // bus, or the main input in internal mode). Runs before the engine so
    // that internal mode sees the dry input, not the ducked output. Purely
    // visual - never touches the audio path.
    {
        const float coefFast = 1.0f - std::exp (-1.0f / (float) (0.001 * sampleRate));
        const float coefSlow = 1.0f - std::exp (-1.0f / (float) (0.150 * sampleRate));
        const int64_t rearmTrig = (int64_t) (0.04 * sampleRate);

        const float* mainLp = mainIn.getReadPointer (0);
        const float* mainRp = mainIn.getReadPointer (1);

        const float* syncL = internal ? mainLp : (scConnected ? scL : nullptr);
        const float* syncR = internal ? mainRp : (scConnected ? scR : nullptr);

        for (int i = 0; i < numSamples; ++i)
        {
            const int64_t abs = blockStartAbs + i;

            if (syncL == nullptr)
                continue;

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
    duckEngine.frontCutMs      = *apvts.getRawParameterValue (frontCutID);

    duckEngine.processSpan (mainIn.getReadPointer (0), mainIn.getReadPointer (1),
                            scL, scR, numSamples,
                            mainOut.getWritePointer (0), mainOut.getWritePointer (1));

    grDb.store (std::max (0.0f, -duckEngine.lastGainDb));

    // Front-cut flash: note each force-release start, light the scope chip ~400 ms.
    const uint64_t forceCount = duckEngine.forceStartCount;
    if (forceCount != lastSeenForceCount.load ())
    {
        lastSeenForceCount.store (forceCount);
        tailCutFlashUntil.store (monoSamples.load ()
                                 + (int64_t) (0.4 * sampleRate));
    }
    monoSamples.fetch_add (numSamples);

    // Polarity invert: null-test aid - flip the final output so a duplicated,
    // polarity-inverted track sums to silence against the dry signal. Not
    // applied while bypassed: bypass is a bit-exact pass-through.
    if (! bypass && *apvts.getRawParameterValue (polarityID) > 0.5f)
    {
        float* oL = mainOut.getWritePointer (0);
        float* oR = mainOut.getWritePointer (1);

        for (int i = 0; i < numSamples; ++i)
        {
            oL[i] = -oL[i];
            oR[i] = -oR[i];
        }
    }

    // ---------------------------------------------------------------------
    // Oscilloscope capture, part 2: the final output (post mix / trim /
    // polarity), at the same ring positions as the dry and sidechain planes.
    // Raising the write head then publishes all six planes of the block.
    if (prepared)
    {
        writeScopePlanes (2, mainOut.getReadPointer (0), mainOut.getReadPointer (1),
                          blockStartAbs, numSamples);
        scopeTotalWritten.store (blockStartAbs + numSamples);
    }

    // ---------------------------------------------------------------------
    // Loudness metering on the final output (post mix / trim / polarity).
    if (prepared)
    {
        const float* mL = mainOut.getReadPointer (0);
        const float* mR = mainOut.getReadPointer (1);

        for (int i = 0; i < numSamples; ++i)
            meter.feed ((double) mL[i], (double) mR[i]);

        // Peak hold with ~1.5 s exponential decay.
        const double hold = meter.decayPeak (std::exp (-numSamples / (1.5 * sampleRate)));

        meterMomentaryLufs.store (meter.lufsOf (meter.momSum, meter.momCount));
        meterShortTermLufs.store  (meter.lufsOf (meter.stSum,  meter.stCount));
        meterPeakDb.store (hold > 1e-9 ? 20.0 * std::log10 (hold) : -70.0);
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
    // copyState() first flushes pending parameter changes into the tree and
    // takes the APVTS lock; apvts.state on its own can lag behind the
    // parameters.
    if (auto xml = apvts.copyState().createXml(); xml != nullptr)
        copyXmlToBinary (*xml, destData);
}

void IAMDeafAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary (data, sizeInBytes);

    // Only accept this plug-in's own state tree.
    if (xml == nullptr || ! xml->hasTagName (apvts.state.getType()))
        return;

    auto newState = juce::ValueTree::fromXml (*xml);

    // A NaN value passes every range clamp and would reach the audio path:
    // drop such entries, which makes APVTS load the parameter's default.
    for (int i = newState.getNumChildren(); --i >= 0;)
        if (std::isnan ((double) newState.getChild (i).getProperty ("value")))
            newState.removeChild (i, nullptr);

    apvts.replaceState (newState);
}

//==============================================================================
// This creates new instances of the plugin..
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new IAMDeafAudioProcessor();
}