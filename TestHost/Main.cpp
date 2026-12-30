/*
    Headless test host for the "I Am Deaf" VST3 sidechain ducker.

    Loads the built .vst3 binary through juce_audio_processors_headless,
    feeds it deterministic test signals and measures the ducking behaviour:

      Test A  internal trigger (Trigger = Internal): main signal ducks itself
      Test A2 below threshold: no ducking, unity gain
      Test B  sidechain bus connected: ducking driven by the sidechain only
      Test C  Bypass: bit-exact pass-through whatever the other controls
              say, and no phantom duck when bypass is released
      Test D  Output trim with no trigger source
      Test E  SC HPF/LPF filtering shapes the sidechain detector
      Test F  offline DuckingEngine reproduces the real-time DSP exactly
      Test G  Front Cut: max hold per engagement
      Test H  null paths (Mix 0 / silent sidechain) + polarity invert
      Test I  loudness meter (BS.1770 K-weighted LUFS + peak)
      Test J  Front Cut: every hit ducks again, without gain steps
      Test K  NaN / Inf / huge samples on the sidechain
      Test L  the output does not depend on the host block size
      Test M  state save / restore, foreign and broken state data

    Run:  TestHost.exe [path\to\I Am Deaf.vst3]
*/

#include <juce_core/juce_core.h>
#include <juce_audio_processors_headless/juce_audio_processors_headless.h>

#include "../Source/DuckingEngine.h"
#include "../Source/LoudnessMeter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <utility>
#include <vector>

namespace
{
    //==============================================================================
    constexpr double testSampleRate = 44100.0;
    constexpr int    blockSize  = 4096;

    int failures = 0;
    int checks   = 0;

    void check (bool condition, const juce::String& what)
    {
        ++checks;
        std::printf ("  [%s] %s\n", condition ? "PASS" : "FAIL", what.toRawUTF8());
        if (! condition)
            ++failures;
    }

    void section (const juce::String& title)
    {
        std::printf ("\n=== %s ===\n", title.toRawUTF8());
    }

    //==============================================================================
    // Signal / measurement helpers

    double rmsDbOf (const float* data, int numSamples)
    {
        double sum = 0.0;
        for (int i = 0; i < numSamples; ++i)
            sum += (double) data[i] * (double) data[i];

        const double mean = sum / (double) juce::jmax (1, numSamples);
        return 10.0 * std::log10 (mean + 1e-20);
    }

    // Stereo sine with the given peak amplitude on the given channels.
    void fillSine (juce::AudioBuffer<float>& buf,
                   std::initializer_list<int> channels,
                   float peak, double freqHz)
    {
        const int n = buf.getNumSamples();

        for (int ch : channels)
        {
            auto* p = buf.getWritePointer (ch);
            for (int i = 0; i < n; ++i)
                p[i] = peak * (float) std::sin (2.0 * juce::MathConstants<double>::pi
                                                * freqHz * (double) i / testSampleRate);
        }
    }

    // Mono sine of any length (phase-continuous, unlike per-block fillSine).
    std::vector<float> makeSine (float peak, double freqHz, int numSamples)
    {
        std::vector<float> s ((size_t) numSamples);

        for (int i = 0; i < numSamples; ++i)
            s[(size_t) i] = peak * (float) std::sin (2.0 * juce::MathConstants<double>::pi
                                                     * freqHz * (double) i / testSampleRate);

        return s;
    }

    // A drum-like sidechain: a sine burst (-6 dBFS peak) at the start of every
    // period, with noise of the given peak level (0 = silence) in between.
    // The noise is a plain LCG, so it is the same sequence on every platform.
    std::vector<float> makeHits (double periodSeconds, double hitSeconds, double hitHz,
                                 float bleedPeak, int numHits)
    {
        const int period = (int) std::lround (periodSeconds * testSampleRate);
        const int hit    = (int) std::lround (hitSeconds * testSampleRate);

        std::vector<float> sc ((size_t) (period * numHits));
        std::uint32_t noise = 1;

        for (int i = 0; i < period * numHits; ++i)
        {
            const int pos = i % period;
            noise = noise * 1664525u + 1013904223u;

            sc[(size_t) i] = pos < hit
                ? 0.5f * (float) std::sin (2.0 * juce::MathConstants<double>::pi
                                           * hitHz * (double) pos / testSampleRate)
                : bleedPeak * ((float) (noise >> 8) / 8388608.0f - 1.0f);
        }

        return sc;
    }

    //==============================================================================
    // Exact comparisons. A NaN never compares equal and never raises a
    // running maximum, so these helpers report it instead of skipping it.

    // Number of samples in which a and b differ (a NaN on either side counts).
    int countMismatches (const float* a, const float* b, int numSamples)
    {
        int count = 0;

        for (int i = 0; i < numSamples; ++i)
            if (! juce::exactlyEqual (a[i], b[i]))
                ++count;

        return count;
    }

    // Largest |a - b|, or infinity as soon as one difference is not finite.
    double maxAbsDiff (const float* a, const float* b, int numSamples)
    {
        double m = 0.0;

        for (int i = 0; i < numSamples; ++i)
        {
            const double d = std::abs ((double) a[i] - (double) b[i]);

            if (! std::isfinite (d))
                return std::numeric_limits<double>::infinity();

            m = std::max (m, d);
        }

        return m;
    }

    int countNonFinite (const std::vector<float>& data)
    {
        int count = 0;

        for (const float x : data)
            if (! std::isfinite (x))
                ++count;

        return count;
    }

    //==============================================================================
    // Gain probe. With a constant (DC) main input and Output at 0 dB,
    // out[i] / probeLevel is the ducking gain the plug-in applied to sample i.

    constexpr float probeLevel = 0.25f;

    std::vector<float> gainDbOf (const std::vector<float>& probeOutput)
    {
        std::vector<float> g (probeOutput.size());

        for (size_t i = 0; i < g.size(); ++i)
            g[i] = 20.0f * std::log10 (probeOutput[i] / probeLevel);

        return g;
    }

    // Mean gain reduction (dB, positive) over a range of a gain trace.
    double meanReductionDb (const std::vector<float>& gainDb, int start, int numSamples)
    {
        double sum = 0.0;

        for (int i = start; i < start + numSamples; ++i)
            sum -= (double) gainDb[(size_t) i];

        return sum / (double) numSamples;
    }

    // Number of hits (see makeHits) during which the gain falls below -3 dB
    // within the given time from the start of the hit.
    int countDuckedHits (const std::vector<float>& gainDb, double periodSeconds,
                         double windowSeconds, int numHits)
    {
        const int period = (int) std::lround (periodSeconds * testSampleRate);
        const int window = (int) std::lround (windowSeconds * testSampleRate);
        int ducked = 0;

        for (int k = 0; k < numHits; ++k)
        {
            bool found = false;

            for (int i = k * period; i < k * period + window && ! found; ++i)
                found = std::isfinite (gainDb[(size_t) i]) && gainDb[(size_t) i] < -3.0f;

            if (found)
                ++ducked;
        }

        return ducked;
    }

    // Deepest gain (dB) within the first windowSeconds of every period of a
    // makeHits sidechain; NaN where the trace is not finite.
    std::vector<double> deepestGainPerHit (const std::vector<float>& gainDb, double periodSeconds,
                                           double windowSeconds, int numHits)
    {
        const int period = (int) std::lround (periodSeconds * testSampleRate);
        const int window = (int) std::lround (windowSeconds * testSampleRate);
        std::vector<double> deepest ((size_t) numHits, 0.0);

        for (int k = 0; k < numHits; ++k)
        {
            for (int i = k * period; i < k * period + window; ++i)
            {
                const double g = (double) gainDb[(size_t) i];

                if (! std::isfinite (g))
                {
                    deepest[(size_t) k] = std::numeric_limits<double>::quiet_NaN();
                    break;
                }

                deepest[(size_t) k] = std::min (deepest[(size_t) k], g);
            }
        }

        return deepest;
    }

    //==============================================================================
    // Parameter handling.
    //
    // The host sees the controller's VST3Parameter wrappers, whose values are
    // normalised 0..1. The plugin's NormalisableRange definitions are mirrored
    // here (they must stay in sync with Source/PluginProcessor.cpp) so actual
    // values can be converted to normalised form exactly, skew included.

    const juce::NormalisableRange<float> thresholdRange (-60.0f, 0.0f, 0.1f);
    const juce::NormalisableRange<float> ratioRange     (0.0f, 1000.0f, 1.0f);
    const juce::NormalisableRange<float> attackRange    (0.1f, 100.0f, 0.01f, 0.3f);
    const juce::NormalisableRange<float> releaseRange   (10.0f, 1000.0f, 0.1f, 0.3f);
    const juce::NormalisableRange<float> detectionRange (0.0f, 1.0f, 1.0f);
    const juce::NormalisableRange<float> triggerRange   (0.0f, 1.0f, 1.0f);
    const juce::NormalisableRange<float> hpfRange       (20.0f, 500.0f, 1.0f, 0.5f);
    const juce::NormalisableRange<float> lpfRange       (1000.0f, 16000.0f, 1.0f, 0.4f);
    const juce::NormalisableRange<float> mixRange       (0.0f, 100.0f, 0.1f);
    const juce::NormalisableRange<float> outputRange    (-24.0f, 24.0f, 0.1f);
    const juce::NormalisableRange<float> frontCutRange  (0.0f, 500.0f, 1.0f, 0.3f);

    // The processor overrides getBypassParameter(), so the VST3 wrapper does
    // NOT add its own 'byps' bool - the plugin's "Bypass" (hashed id) is the
    // single canonical bypass. The wrapper-provided id is kept here
    // defensively, in case a build ever exposes it again.
    const juce::String wrapperBypassId = "1652125811"; // 0x62797073

    // Hosted parameters (everything a hosted plugin exposes) carry a stable
    // format-specific id; the plain AudioProcessorParameter base does not.
    juce::String paramIdOf (juce::AudioProcessorParameter* p)
    {
        if (auto* hosted = dynamic_cast<juce::HostedAudioProcessorParameter*> (p))
            return hosted->getParameterID();

        return {};
    }

    juce::AudioProcessorParameter* findParam (juce::AudioPluginInstance& inst,
                                              const juce::String& name)
    {
        for (auto* p : inst.getParameters())
        {
            if (p->getName (256) != name)
                continue;

            if (name == "Bypass" && paramIdOf (p) == wrapperBypassId)
                continue; // wrapper-provided bypass, not the plugin's

            return p;
        }
        return nullptr;
    }

    void setParam (juce::AudioPluginInstance& inst, const juce::String& name, float actualValue)
    {
        auto* p = findParam (inst, name);

        // A test that silently runs with the wrong settings proves nothing.
        if (p == nullptr)
        {
            check (false, "setParam: the plug-in has no parameter named " + name);
            return;
        }

        float normalised = 0.0f;

        if (name == "Threshold")       normalised = thresholdRange.convertTo0to1 (actualValue);
        else if (name == "Ratio")      normalised = ratioRange.convertTo0to1 (actualValue);
        else if (name == "Attack")     normalised = attackRange.convertTo0to1 (actualValue);
        else if (name == "Release")    normalised = releaseRange.convertTo0to1 (actualValue);
        else if (name == "Detection")  normalised = detectionRange.convertTo0to1 (actualValue);
        else if (name == "Trigger")    normalised = triggerRange.convertTo0to1 (actualValue);
        else if (name == "SC HPF")     normalised = hpfRange.convertTo0to1 (actualValue);
        else if (name == "SC LPF")     normalised = lpfRange.convertTo0to1 (actualValue);
        else if (name == "Mix")        normalised = mixRange.convertTo0to1 (actualValue);
        else if (name == "Output")     normalised = outputRange.convertTo0to1 (actualValue);
        else if (name == "Front Cut")  normalised = frontCutRange.convertTo0to1 (actualValue);
        else if (name == "Filter On" || name == "Bypass" || name == "Polarity"
                 || name == "Scope Stack" || name == "Matrix FX")
            normalised = actualValue > 0.5f ? 1.0f : 0.0f;
        else
        {
            check (false, "setParam: no value range known for " + name);
            return;
        }

        p->setValueNotifyingHost (normalised);
    }

    //==============================================================================
    // Plugin loading

    std::unique_ptr<juce::AudioPluginInstance> loadPlugin (const juce::String& path,
                                                           juce::String& errorMessage)
    {
        juce::AudioPluginFormatManager formats;
        juce::addHeadlessDefaultFormatsToManager (formats);

        juce::OwnedArray<juce::PluginDescription> descriptions;
        for (auto* format : formats.getFormats())
            format->findAllTypesForFile (descriptions, path);

        if (descriptions.isEmpty())
        {
            errorMessage = "No plugin types found in file: " + path;
            return nullptr;
        }

        // Prefer the VST3 description if the file happens to contain several.
        juce::PluginDescription* chosen = descriptions[0];
        for (auto* d : descriptions)
            if (d->fileOrIdentifier.endsWithIgnoreCase (".vst3"))
                chosen = d;

        return formats.createPluginInstance (*chosen, testSampleRate, blockSize, errorMessage);
    }

    //==============================================================================
    // Known starting point and block rendering for the tests further down.

    // Two stereo input buses (main + sidechain), one stereo output bus.
    juce::AudioProcessor::BusesLayout sidechainLayout()
    {
        juce::AudioProcessor::BusesLayout layout;
        layout.inputBuses.add  (juce::AudioChannelSet::stereo());
        layout.inputBuses.add  (juce::AudioChannelSet::stereo());
        layout.outputBuses.add (juce::AudioChannelSet::stereo());
        return layout;
    }

    // Puts the plug-in into a known state: sidechain layout, every parameter
    // at its default and freshly prepared DSP (prepareToPlay resets the
    // engine). A test that starts with this does not depend on what earlier
    // tests left behind.
    void resetPlugin (juce::AudioPluginInstance& inst)
    {
        inst.releaseResources();

        if (inst.getTotalNumInputChannels() != 4 && ! inst.setBusesLayout (sidechainLayout()))
            check (false, "resetPlugin: the sidechain layout is accepted");

        for (auto* p : inst.getParameters())
            p->setValueNotifyingHost (p->getDefaultValue());

        inst.prepareToPlay (testSampleRate, blockSize);
    }

    using Stereo = std::array<std::vector<float>, 2>;

    // Feeds mainIn to both main channels and scIn to both sidechain channels
    // (an empty scIn is a silent sidechain) and returns the main output.
    // The host block sizes are taken from blockSizes in turn, over and over;
    // none may exceed the prepared blockSize, 0 is a zero-length block. The
    // plug-in is not re-prepared, so consecutive calls continue one stream.
    Stereo render (juce::AudioPluginInstance& inst,
                   const std::vector<float>& mainIn, const std::vector<float>& scIn,
                   const std::vector<int>& blockSizes = { blockSize })
    {
        const int total = (int) mainIn.size();

        Stereo out { std::vector<float> ((size_t) total), std::vector<float> ((size_t) total) };
        juce::AudioBuffer<float> storage (4, blockSize);
        juce::MidiBuffer midi;
        size_t nextSize = 0;

        for (int pos = 0; pos < total;)
        {
            const int n = juce::jmin (blockSizes[nextSize], total - pos);
            nextSize = (nextSize + 1) % blockSizes.size();

            // The host buffer is exactly as long as the block.
            juce::AudioBuffer<float> buf (storage.getArrayOfWritePointers(), 4, n);

            for (int i = 0; i < n; ++i)
            {
                const float m = mainIn[(size_t) (pos + i)];
                const float s = scIn.empty() ? 0.0f : scIn[(size_t) (pos + i)];

                buf.getWritePointer (0)[i] = m;
                buf.getWritePointer (1)[i] = m;
                buf.getWritePointer (2)[i] = s;
                buf.getWritePointer (3)[i] = s;
            }

            inst.processBlock (buf, midi);

            for (int i = 0; i < n; ++i)
            {
                out[0][(size_t) (pos + i)] = buf.getReadPointer (0)[i];
                out[1][(size_t) (pos + i)] = buf.getReadPointer (1)[i];
            }

            pos += n;
        }

        return out;
    }

    // Number of samples in which two renders of the same length differ.
    int countMismatches (const Stereo& a, const Stereo& b)
    {
        const int n = (int) a[0].size();
        return countMismatches (a[0].data(), b[0].data(), n)
             + countMismatches (a[1].data(), b[1].data(), n);
    }

    // Hands processorState to the plug-in as its saved state. The data is
    // wrapped the way JUCE's VST3 host stores a component state (see
    // getStateInformation in juce_VST3PluginFormatImpl.h), so it reaches the
    // plug-in's setStateInformation as it is.
    void loadProcessorState (juce::AudioPluginInstance& inst, const juce::MemoryBlock& processorState)
    {
        juce::XmlElement wrapper ("VST3PluginState");
        wrapper.createNewChildElement ("IComponent")
               ->addTextElement (processorState.toBase64Encoding());

        juce::MemoryBlock data;
        juce::AudioProcessor::copyXmlToBinary (wrapper, data);
        inst.setStateInformation (data.getData(), (int) data.getSize());
    }

    //==============================================================================
    // Test A / A2: internal trigger mode.
    //
    // With Trigger = Internal the main input drives the detector itself.
    // A -6 dBFS-peak sine has an RMS of -9.03 dBFS. In RMS detection the
    // envelope follows the squared waveform, whose 880 Hz ripple is fast
    // compared with the 3 ms attack, so the follower settles near the peak
    // of the square: the detector reads about -6 dBFS rather than the true
    // -9.03 dBFS RMS. With Threshold -24 and Ratio 200 (real ratio
    // 1 + 200^2/1000 = 41) that predicts a steady-state gain reduction of
    // about 17.6 dB; the measured value sits in the 12..18 dB window below.

    void testInternalTrigger (juce::AudioPluginInstance& inst)
    {
        section ("Test A: internal trigger ducking");

        setParam (inst, "Trigger",   1.0f);   // Internal
        setParam (inst, "Threshold", -24.0f);
        setParam (inst, "Ratio",     200.0f); // ~401 : 1
        setParam (inst, "Detection", 1.0f);   // RMS
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    0.0f);

        inst.prepareToPlay (testSampleRate, blockSize);

        // Parameter round-trip: the normalised value the host sees must match
        // the normalised form of the actual value we asked for.
        auto* thr = findParam (inst, "Threshold");
        check (thr != nullptr && std::abs (thr->getValue() - thresholdRange.convertTo0to1 (-24.0f)) < 1e-4f,
               "Threshold parameter round-trips through the host");

        juce::AudioBuffer<float> probe (2, blockSize);
        fillSine (probe, { 0, 1 }, 0.5f, 440.0); // -6 dBFS peak
        const double inRms = rmsDbOf (probe.getReadPointer (0), blockSize);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (2, blockSize);

        fillSine (buf, { 0, 1 }, 0.5f, 440.0);   // settling block
        inst.processBlock (buf, midi);

        fillSine (buf, { 0, 1 }, 0.5f, 440.0);   // measured block
        inst.processBlock (buf, midi);

        const double outRms = rmsDbOf (buf.getReadPointer (0), blockSize);

        std::printf ("  input RMS      : %6.2f dBFS\n", inRms);
        std::printf ("  output RMS     : %6.2f dBFS\n", outRms);
        std::printf ("  gain reduction : %6.2f dB\n", inRms - outRms);

        check (std::abs (inRms - (-9.03)) < 0.5,
               "input RMS is about -9 dBFS (-6 dBFS peak sine)");

        const double dropDb = inRms - outRms;
        check (dropDb > 12.0 && dropDb < 18.0,
               "internal trigger ducks by ~15 dB (12..18 dB window)");
        check (outRms < -18.0, "output level clearly reduced");
    }

    void testBelowThreshold (juce::AudioPluginInstance& inst)
    {
        section ("Test A2: below threshold, no ducking");

        setParam (inst, "Threshold", 0.0f); // -9 dBFS RMS is below 0 dBFS

        juce::AudioBuffer<float> buf (2, blockSize);
        fillSine (buf, { 0, 1 }, 0.5f, 440.0);

        const double inRms = rmsDbOf (buf.getReadPointer (0), blockSize);

        juce::MidiBuffer midi;
        inst.processBlock (buf, midi); // envelope already settled from Test A

        const double outRms = rmsDbOf (buf.getReadPointer (0), blockSize);

        std::printf ("  input RMS  : %6.2f dBFS\n", inRms);
        std::printf ("  output RMS : %6.2f dBFS\n", outRms);

        check (std::abs (inRms - outRms) < 0.5,
               "signal below threshold passes through unchanged");
    }

    //==============================================================================
    // Test B: the real sidechain bus.
    //
    // The layout is switched to two stereo input buses (main + sidechain)
    // while the instance is still deactivated, then prepared again. Host
    // buffer layout: ch0-1 main in, ch2-3 sidechain in, ch0-1 main out.

    void testSidechainBus (juce::AudioPluginInstance& inst)
    {
        section ("Test B: sidechain bus routing");

        // The bus layout can only be changed while the plug-in is inactive:
        // Test A prepared (and thus activated) the instance, so deactivate
        // it first - exactly what a real host does before setBusArrangements.
        inst.releaseResources();

        check (inst.setBusesLayout (sidechainLayout()), "sidechain layout accepted");
        check (inst.getTotalNumInputChannels() == 4, "host buffer has 4 input channels");

        setParam (inst, "Trigger",   0.0f);   // Sidechain
        setParam (inst, "Threshold", -24.0f);
        setParam (inst, "Ratio",     200.0f);
        setParam (inst, "Detection", 1.0f);   // RMS
        setParam (inst, "Filter On", 0.0f);
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    0.0f);

        inst.prepareToPlay (testSampleRate, blockSize);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (4, blockSize);

        // -30 dBFS-peak main (RMS -33.0 dB), loud sidechain (-6 dBFS peak).
        auto runBlock = [&] (float mainPeak, float scPeak)
        {
            buf.clear();
            fillSine (buf, { 0, 1 }, mainPeak, 440.0);
            if (scPeak > 0.0f)
                fillSine (buf, { 2, 3 }, scPeak, 440.0);
            inst.processBlock (buf, midi);
        };

        // Phase 1: loud sidechain ducks the (quiet) main signal.
        runBlock (0.0316f, 0.5f); // settling
        runBlock (0.0316f, 0.5f); // measured

        const double inRms  = -33.01; // -30 dBFS peak sine RMS, computed analytically
        const double outRms = rmsDbOf (buf.getReadPointer (0), blockSize);

        std::printf ("  main RMS in    : %6.2f dBFS\n", inRms);
        std::printf ("  main RMS out   : %6.2f dBFS\n", outRms);
        std::printf ("  sidechain gain reduction: %6.2f dB\n", inRms - outRms);

        const double dropDb = inRms - outRms;
        check (dropDb > 10.0 && dropDb < 18.0,
               "sidechain drives ducking (~15 dB, 10..18 dB window)");

        // Phase 2: sidechain silent -> envelope releases, gain returns to 0.
        // In RMS detection the envelope follows the squared signal, so the
        // level (= sqrt(envelope)) decays at half the envelope's dB rate:
        // release 120 ms at 44.1 kHz gives ~3.36 dB per 4096-sample block.
        // Eight blocks pull the level ~27 dB down, well below the -24 dB
        // threshold, so the gain must be back at unity.
        for (int i = 0; i < 8; ++i)
            runBlock (0.0316f, 0.0f);

        const double outRms2 = rmsDbOf (buf.getReadPointer (0), blockSize);

        std::printf ("  main RMS out (SC silent): %6.2f dBFS\n", outRms2);
        check (std::abs (inRms - outRms2) < 0.5,
               "ducking releases when the sidechain goes silent");
    }

    //==============================================================================
    // Test C: bypass.
    //
    // The processor overrides getBypassParameter(), so the host sees exactly
    // one "Bypass" parameter - the plugin's own - and it must route to the
    // DSP (bit-exact pass-through when on).
    //
    // The layout is the 4-channel sidechain one, with a loud sidechain:
    // without bypass the main would be ducked, with bypass the output must
    // be bit-exact input - also with Polarity, Output and Mix set, because
    // bypass means fully transparent.
    //
    // Releasing bypass: the detector does not run while bypassed, so a duck
    // that was active when bypass was switched on must not come back
    // afterwards. With a silent sidechain the gain is 0 dB from the first
    // sample.

    void testBypass (juce::AudioPluginInstance& inst)
    {
        section ("Test C: bypass pass-through");

        resetPlugin (inst);

        int bypassCount = 0;
        juce::AudioProcessorParameter* pluginBypass = nullptr;

        for (auto* p : inst.getParameters())
        {
            if (p->getName (256) != "Bypass")
                continue;

            ++bypassCount;
            if (paramIdOf (p) != wrapperBypassId)
                pluginBypass = p;
        }

        check (bypassCount == 1, "host sees exactly one Bypass parameter");
        check (pluginBypass != nullptr, "that Bypass is the plugin's own (not the wrapper's)");

        setParam (inst, "Trigger",   1.0f);   // would duck loudly without bypass
        setParam (inst, "Threshold", -24.0f);
        setParam (inst, "Ratio",     200.0f);
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    0.0f);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (4, blockSize);
        juce::AudioBuffer<float> saved (2, blockSize);

        // Processes one block and returns the number of main output samples
        // that are not exactly the input sample.
        auto changedSamples = [&]
        {
            fillSine (buf, { 0, 1 }, 0.5f, 440.0);
            fillSine (buf, { 2, 3 }, 0.5f, 440.0); // loud sidechain

            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < blockSize; ++i)
                    saved.getWritePointer (ch)[i] = buf.getReadPointer (ch)[i];

            inst.processBlock (buf, midi);

            double maxDiff = 0.0;
            int changed = 0;

            for (int ch = 0; ch < 2; ++ch)
            {
                maxDiff = std::max (maxDiff, maxAbsDiff (buf.getReadPointer (ch),
                                                         saved.getReadPointer (ch), blockSize));
                changed += countMismatches (buf.getReadPointer (ch),
                                            saved.getReadPointer (ch), blockSize);
            }

            std::printf ("  max |out - in|: %.3e, %d samples changed\n", maxDiff, changed);
            return changed;
        };

        setParam (inst, "Bypass", 1.0f);
        check (changedSamples() == 0, "bypassed output is bit-exact input");

        setParam (inst, "Polarity", 1.0f);
        setParam (inst, "Output",   -12.0f);
        setParam (inst, "Mix",      50.0f);
        check (changedSamples() == 0,
               "bypass stays bit-exact with Polarity on, Output -12 dB and Mix 50 %");

        // ---- Releasing bypass after a ducked bypass ----
        resetPlugin (inst);
        setParam (inst, "Release", 1000.0f);   // slow: a kept envelope would hold the duck

        const int n = 2 * blockSize;
        const std::vector<float> probe ((size_t) n, probeLevel);
        const std::vector<float> silence;

        const auto ducked = render (inst, probe, makeSine (0.5f, 440.0, n));
        const double grBefore = std::abs ((double) gainDbOf (ducked[0]).back());

        setParam (inst, "Bypass", 1.0f);
        render (inst, probe, silence);
        setParam (inst, "Bypass", 0.0f);

        const auto released = render (inst, probe, silence);
        const double grAfter = std::abs ((double) gainDbOf (released[0]).front());
        const int ducking = countMismatches (released, Stereo { probe, probe });

        std::printf ("  GR when bypass is switched on           : %6.2f dB\n", grBefore);
        std::printf ("  GR in the first sample after the release: %6.2f dB, %d samples changed\n",
                     grAfter, ducking);

        check (grBefore > 10.0, "duck is engaged when bypass is switched on");
        check (ducking == 0,
               "releasing bypass with a silent sidechain leaves the gain at 0 dB");

        // D and E continue from the default settings.
        resetPlugin (inst);
    }

    //==============================================================================
    // Test D: output trim with no ducking.

    void testOutputTrim (juce::AudioPluginInstance& inst)
    {
        section ("Test D: output trim");

        setParam (inst, "Trigger",   1.0f);   // internal
        setParam (inst, "Threshold", 0.0f);   // -9 dBFS RMS stays below -> no ducking
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    -12.0f);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (4, blockSize);

        // Fresh input for every block: the output is written into the same
        // buffer, so re-processing without refilling would attenuate twice.
        for (int block = 0; block < 2; ++block)
        {
            fillSine (buf, { 0, 1 }, 0.5f, 440.0); // -6 dBFS peak, RMS -9.03 dBFS
            inst.processBlock (buf, midi);
        }

        const double outRms = rmsDbOf (buf.getReadPointer (0), blockSize);

        std::printf ("  input RMS  : %6.2f dBFS\n", -9.03);
        std::printf ("  output RMS : %6.2f dBFS\n", outRms);

        check (std::abs ((-9.03 - outRms) - 12.0) < 0.5,
               "Output -12 dB trims the level by 12 dB");
    }

    //==============================================================================
    // Test E: sidechain filtering.
    //
    // With Filter On, the sidechain passes through a one-pole HPF (SC HPF)
    // and a one-pole LPF (SC LPF) before detection. A 100 Hz trigger below
    // the HPF cutoff must be heavily attenuated, producing much less ducking
    // than with the filter wide open.

    void testSidechainFilter (juce::AudioPluginInstance& inst)
    {
        section ("Test E: sidechain HPF/LPF filtering");

        setParam (inst, "Trigger",   0.0f);   // Sidechain
        setParam (inst, "Threshold", -24.0f);
        setParam (inst, "Ratio",     200.0f);
        setParam (inst, "Detection", 1.0f);   // RMS
        setParam (inst, "Filter On", 1.0f);
        setParam (inst, "SC LPF",    16000.0f); // wide open
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    0.0f);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (4, blockSize);

        // Returns the steady-state gain reduction (dB) for a 100 Hz sidechain.
        auto duckingFor = [&] (float hpfHz) -> double
        {
            setParam (inst, "SC HPF", hpfHz);

            // Six blocks let the envelope settle from its previous state
            // (release 120 ms needs ~4.5 blocks to travel the full distance).
            for (int block = 0; block < 6; ++block)
            {
                buf.clear();
                fillSine (buf, { 0, 1 }, 0.0316f, 440.0); // quiet main
                fillSine (buf, { 2, 3 }, 0.5f, 100.0);    // 100 Hz trigger
                inst.processBlock (buf, midi);
            }

            return -33.01 - rmsDbOf (buf.getReadPointer (0), blockSize);
        };

        const double grFiltered = duckingFor (500.0f); // 100 Hz below cutoff
        const double grOpen     = duckingFor (20.0f);  // HPF wide open

        std::printf ("  GR, SC HPF 500 Hz (100 Hz trigger filtered): %6.2f dB\n", grFiltered);
        std::printf ("  GR, SC HPF  20 Hz (100 Hz trigger passes) : %6.2f dB\n", grOpen);

        check (grFiltered < 8.0, "HPF above the trigger frequency kills most of the ducking");
        check (grOpen > 12.0, "open HPF lets the trigger duck normally");
        check (grOpen - grFiltered > 8.0, "SC HPF measurably shapes the detector");
    }

    //==============================================================================
    // Test F: offline engine identity.
    //
    // The editor's paused "preview" re-renders the frozen audio through
    // DuckingEngine. This check proves the engine reproduces the real-time
    // DSP sample-exact for identical input and settings, so the preview can
    // never drift away from what the plugin actually does.

    void testEngineIdentity (juce::AudioPluginInstance& inst)
    {
        section ("Test F: offline engine matches real-time DSP");

        constexpr int numBlocks = 4;
        const int total = numBlocks * blockSize;

        // Fresh engine state inside the plugin.
        inst.releaseResources();
        inst.prepareToPlay (testSampleRate, blockSize);

        const double w = 2.0 * juce::MathConstants<double>::pi;

        auto maxDiffOf = [&] (const std::vector<float>& a, const std::vector<float>& b)
        {
            return maxAbsDiff (a.data(), b.data(), total);
        };

        // ---- Variant 1: external sidechain, filter on ----
        setParam (inst, "Trigger",   0.0f);
        setParam (inst, "Threshold", -24.0f);
        setParam (inst, "Ratio",     200.0f);
        setParam (inst, "Detection", 1.0f);   // RMS
        setParam (inst, "Filter On", 1.0f);
        setParam (inst, "SC HPF",    120.0f);
        setParam (inst, "SC LPF",    6000.0f);
        setParam (inst, "Attack",    3.0f);
        setParam (inst, "Release",   120.0f);
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    -3.0f);
        setParam (inst, "Bypass",    0.0f);

        std::vector<float> mainL ((size_t) total), mainR ((size_t) total);
        std::vector<float> scL ((size_t) total),   scR ((size_t) total);
        std::vector<float> hostL ((size_t) total), hostR ((size_t) total);

        for (int i = 0; i < total; ++i)
        {
            const double t = (double) i / testSampleRate;
            mainL[(size_t) i] = 0.0316f * (float) std::sin (w * 440.0 * t);
            mainR[(size_t) i] = 0.0316f * (float) std::sin (w * 440.0 * t);
            scL[(size_t) i]   = 0.5f * (float) std::sin (w * 100.0 * t) * (float) std::cos (w * 7.0 * t);
            scR[(size_t) i]   = 0.25f * (float) std::sin (w * 233.0 * t);
        }

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (4, blockSize);

        for (int b = 0; b < numBlocks; ++b)
        {
            const int off = b * blockSize;
            for (int i = 0; i < blockSize; ++i)
            {
                buf.getWritePointer (0)[i] = mainL[(size_t) off + i];
                buf.getWritePointer (1)[i] = mainR[(size_t) off + i];
                buf.getWritePointer (2)[i] = scL[(size_t) off + i];
                buf.getWritePointer (3)[i] = scR[(size_t) off + i];
            }

            inst.processBlock (buf, midi);

            for (int i = 0; i < blockSize; ++i)
            {
                hostL[(size_t) off + i] = buf.getReadPointer (0)[i];
                hostR[(size_t) off + i] = buf.getReadPointer (1)[i];
            }
        }

        std::vector<float> offL ((size_t) total), offR ((size_t) total);

        DuckingEngine eng;
        eng.reset();
        eng.sampleRate      = testSampleRate;
        eng.thresholdDb     = -24.0f;
        eng.ratio           = 1.0f + 200.0f * 200.0f / 1000.0f; // param 200 -> 41
        eng.attackMs        = 3.0f;
        eng.releaseMs       = 120.0f;
        eng.useRms          = true;
        eng.internalTrigger = false;
        eng.filterOn        = true;
        eng.hpfHz           = 120.0f;
        eng.lpfHz           = 6000.0f;
        eng.mix             = 1.0f;
        eng.outputDb        = -3.0f;
        eng.bypass          = false;
        eng.scAvailable     = true;

        eng.processSpan (mainL.data(), mainR.data(), scL.data(), scR.data(), total,
                         offL.data(), offR.data());

        const double diffSC = std::max (maxDiffOf (offL, hostL), maxDiffOf (offR, hostR));

        std::printf ("  max |offline - realtime| (sidechain, filtered): %.3e\n", diffSC);
        check (diffSC < 1e-5, "offline engine reproduces real-time DSP (sidechain, filtered)");

        // ---- Variant 2: internal trigger, filter off ----
        inst.releaseResources();
        inst.prepareToPlay (testSampleRate, blockSize);

        setParam (inst, "Trigger",   1.0f);   // Internal
        setParam (inst, "Filter On", 0.0f);
        setParam (inst, "Output",    0.0f);

        for (int i = 0; i < total; ++i)
        {
            const double t = (double) i / testSampleRate;
            mainL[(size_t) i] = 0.5f * (float) std::sin (w * 440.0 * t);
            mainR[(size_t) i] = 0.5f * (float) std::sin (w * 440.0 * t);
            scL[(size_t) i] = 0.0f;
            scR[(size_t) i] = 0.0f;
        }

        for (int b = 0; b < numBlocks; ++b)
        {
            const int off = b * blockSize;
            for (int i = 0; i < blockSize; ++i)
            {
                buf.getWritePointer (0)[i] = mainL[(size_t) off + i];
                buf.getWritePointer (1)[i] = mainR[(size_t) off + i];
                buf.getWritePointer (2)[i] = 0.0f;
                buf.getWritePointer (3)[i] = 0.0f;
            }

            inst.processBlock (buf, midi);

            for (int i = 0; i < blockSize; ++i)
            {
                hostL[(size_t) off + i] = buf.getReadPointer (0)[i];
                hostR[(size_t) off + i] = buf.getReadPointer (1)[i];
            }
        }

        eng.reset();
        eng.internalTrigger = true;
        eng.filterOn        = false;
        eng.outputDb        = 0.0f;

        eng.processSpan (mainL.data(), mainR.data(), scL.data(), scR.data(), total,
                         offL.data(), offR.data());

        const double diff2 = std::max (maxDiffOf (offL, hostL), maxDiffOf (offR, hostR));

        std::printf ("  max |offline - realtime| (internal trigger) : %.3e\n", diff2);
        check (diff2 < 1e-5, "offline engine reproduces real-time DSP (internal trigger)");
    }

    //==============================================================================
    // Test G: Front Cut - max hold per engagement.
    //
    // Case 1 - sustained sidechain: the duck may never stay engaged longer
    //   than the budget; without the cut a drone holds it indefinitely.
    // Case 2 - burst then silence: a one-shot longer than the knob is cut
    // mid-body; without the cut the slow release drags the duck on.
    // Parameter export check.


    void testTailCut (juce::AudioPluginInstance& inst)
    {
        section ("Test G: front cut max hold per engagement");

        constexpr int numBlocks = 6;

        // burstBlocks = loud sidechain blocks (numBlocks = fully sustained).
        // Returns the last block's RMS (comfortably past burst end + budget).
        auto runCase = [&] (float frontCutMs, int burstBlocks) -> double
        {
            inst.releaseResources();
            inst.prepareToPlay (testSampleRate, blockSize);

            setParam (inst, "Trigger",   0.0f);    // Sidechain
            setParam (inst, "Threshold", -24.0f);
            setParam (inst, "Ratio",     200.0f);
            setParam (inst, "Detection", 1.0f);    // RMS
            setParam (inst, "Filter On", 0.0f);
            setParam (inst, "Attack",    3.0f);
            setParam (inst, "Release",   1000.0f); // slow: the tail drags without cut
            setParam (inst, "Mix",       100.0f);
            setParam (inst, "Output",    0.0f);
            setParam (inst, "Bypass",    0.0f);
            setParam (inst, "Front Cut", frontCutMs);

            juce::MidiBuffer midi;
            juce::AudioBuffer<float> buf (4, blockSize);
            double lastRms = 0.0;

            for (int b = 0; b < numBlocks; ++b)
            {
                buf.clear();
                fillSine (buf, { 0, 1 }, 0.0316f, 440.0);   // quiet main
                if (b < burstBlocks)
                    fillSine (buf, { 2, 3 }, 0.5f, 440.0);  // trigger burst

                inst.processBlock (buf, midi);

                if (b == numBlocks - 1)
                    lastRms = rmsDbOf (buf.getReadPointer (0), blockSize);
            }

            return lastRms;
        };

        const double inRms = -33.01;

        // ---- Case 1: sustained sidechain, max hold ----
        const double susFront = runCase (100.0f, numBlocks);
        const double susNone  = runCase (0.0f,   numBlocks);

        std::printf ("  sustained, Front Cut 100 ms : %6.2f dBFS\n", susFront);
        std::printf ("  sustained, no cut           : %6.2f dBFS\n", susNone);

        check (std::abs (inRms - susFront) < 0.5,
               "Front Cut force-releases a sustained duck within the budget");
        check (inRms - susNone > 10.0,
               "sustained sidechain holds the duck without any cut");

        // ---- Case 2: burst then silence ----
        const double bsFront = runCase (100.0f, 2);
        const double bsNone  = runCase (0.0f,   2);

        std::printf ("  burst+silence, Front Cut 100 : %6.2f dBFS\n", bsFront);
        std::printf ("  burst+silence, no cut        : %6.2f dBFS\n", bsNone);

        check (std::abs (inRms - bsFront) < 0.5,
               "Front Cut cuts a one-shot longer than the knob");
        check (inRms - bsNone > 7.0,
               "slow release keeps the duck alive after the trigger ended");
    }

    //==============================================================================
    // Test H: null paths + polarity invert.
    //
    // Case 1 - active duck, Mix = 0: the gain computer's output is scaled by
    //   zero, so the dry path must survive bit-exactly (null-test transparency).
    // Case 2 - silent sidechain, Mix = 100: the duck never engages, unity gain
    //   must pass the dry signal through bit-exactly.
    // Case 3 - Polarity on vs off: the inverted output must be the exact
    //   negation of the non-inverted one.

    void testNullAndPolarity (juce::AudioPluginInstance& inst)
    {
        section ("Test H: null paths + polarity invert");

        constexpr int numBlocks = 3;

        resetPlugin (inst);

        // Max |out - in| residual and the number of samples that are not
        // exactly the input sample (both 0 = bit-exact null).
        struct Residual
        {
            double maxAbs = 0.0;
            int changedSamples = 0;
        };

        // Runs numBlocks blocks: sine on main, the given sidechain peak.
        // Returns the residual against the input and optionally captures the
        // output samples for comparison.
        auto runCase = [&] (float mixPct, float scPeak, bool polarity,
                            std::vector<float>* capture) -> Residual
        {
            inst.releaseResources();
            inst.prepareToPlay (testSampleRate, blockSize);

            setParam (inst, "Trigger",   0.0f);    // Sidechain
            setParam (inst, "Threshold", -24.0f);
            setParam (inst, "Ratio",     200.0f);
            setParam (inst, "Detection", 1.0f);    // RMS
            setParam (inst, "Filter On", 0.0f);
            setParam (inst, "Attack",    3.0f);
            setParam (inst, "Release",   120.0f);
            setParam (inst, "Mix",       mixPct);
            setParam (inst, "Output",    0.0f);
            setParam (inst, "Front Cut", 0.0f);
            setParam (inst, "Bypass",    0.0f);
            setParam (inst, "Polarity",  polarity ? 1.0f : 0.0f);

            juce::MidiBuffer midi;
            juce::AudioBuffer<float> buf (4, blockSize);
            Residual residual;

            for (int b = 0; b < numBlocks; ++b)
            {
                buf.clear();
                fillSine (buf, { 0, 1 }, 0.0316f, 440.0);       // quiet main
                if (scPeak > 0.0f)
                    fillSine (buf, { 2, 3 }, scPeak, 440.0);    // trigger

                const float* inL = buf.getReadPointer (0);
                const float* inR = buf.getReadPointer (1);
                std::vector<float> copyL (inL, inL + blockSize);
                std::vector<float> copyR (inR, inR + blockSize);

                inst.processBlock (buf, midi);

                const float* outL = buf.getReadPointer (0);
                const float* outR = buf.getReadPointer (1);

                residual.maxAbs = std::max ({ residual.maxAbs,
                                              maxAbsDiff (outL, copyL.data(), blockSize),
                                              maxAbsDiff (outR, copyR.data(), blockSize) });
                residual.changedSamples += countMismatches (outL, copyL.data(), blockSize)
                                         + countMismatches (outR, copyR.data(), blockSize);

                if (capture != nullptr)
                {
                    for (int i = 0; i < blockSize; ++i)
                    {
                        capture->push_back (outL[i]);
                        capture->push_back (outR[i]);
                    }
                }
            }

            return residual;
        };

        // ---- Case 1: active duck, Mix = 0 -> dry path must be bit-exact ----
        const Residual resMix0 = runCase (0.0f, 0.5f, false, nullptr);
        std::printf ("  Mix 0%%, duck active, max residual : %.3e, %d samples changed\n",
                     resMix0.maxAbs, resMix0.changedSamples);
        check (resMix0.changedSamples == 0, "Mix 0% passes the dry signal bit-exactly (null)");

        // ---- Case 2: silent sidechain, Mix = 100 -> unity gain, bit-exact ----
        const Residual resUnity = runCase (100.0f, 0.0f, false, nullptr);
        std::printf ("  silent SC, Mix 100%%, max residual : %.3e, %d samples changed\n",
                     resUnity.maxAbs, resUnity.changedSamples);
        check (resUnity.changedSamples == 0,
               "silent sidechain passes unity gain bit-exactly (null)");

        // ---- Case 3: polarity on vs off -> exact negation ----
        std::vector<float> capOff, capOn;
        runCase (100.0f, 0.0f, false, &capOff);
        runCase (100.0f, 0.0f, true,  &capOn);

        bool inverted = ! capOff.empty () && capOff.size () == capOn.size ();
        for (size_t i = 0; inverted && i < capOff.size (); ++i)
            inverted = capOn[i] == -capOff[i];

        std::printf ("  polarity on == -off               : %s\n",
                     inverted ? "yes" : "no");
        check (inverted, "Polarity inverts the output exactly (null-test aid)");
    }

    //==============================================================================
    // Test I: loudness meter (ITU-R BS.1770 K-weighting).
    //
    // Unit test on the shared LoudnessMeter DSP (the processor feeds it the
    // final output on the audio thread). Checks: silence reads the floor, a
    // 0 dBFS 1 kHz sine reads a sane momentary LUFS, halving the amplitude
    // drops the reading by exactly 20*log10(2) = 6.02 dB (K-weighting is
    // linear, so the level difference carries through), and the peak hold
    // matches the sine's true peak.

    void testLoudnessMeter ()
    {
        section ("Test I: loudness meter (BS.1770 K-weighted)");

        // Feeds the given stereo sine peak (0 = silence) through the meter
        // and returns { momentary LUFS, short-term LUFS, peak dBFS }.
        auto runMeter = [] (double peak, int numBlocks) -> std::array<double, 3>
        {
            LoudnessMeter m;
            m.prepare (testSampleRate);

            const double w = 2.0 * juce::MathConstants<double>::pi
                           * 1000.0 / testSampleRate;

            for (int b = 0; b < numBlocks; ++b)
                for (int i = 0; i < blockSize; ++i)
                {
                    const double x = peak > 0.0
                        ? peak * std::sin (w * (double) (b * blockSize + i))
                        : 0.0;

                    m.feed (x, x);
                    m.decayPeak (1.0);   // no decay inside a test run
                }

            return { m.lufsOf (m.momSum, m.momCount),
                     m.lufsOf (m.stSum,  m.stCount),
                     m.peakHold > 1e-9 ? 20.0 * std::log10 (m.peakHold) : -70.0 };
        };

        const int nBlocks = (int) (0.6 * testSampleRate / blockSize) + 1;

        // ---- Silence reads the floor ----
        const auto sil = runMeter (0.0, nBlocks);
        std::printf ("  silence         : M %.1f  S %.1f  PK %.1f\n",
                     sil[0], sil[1], sil[2]);
        check (sil[0] <= -69.0 && sil[2] <= -69.0,
               "meter reads the floor on silence");

        // ---- 0 dBFS 1 kHz sine: sane momentary reading ----
        const auto full = runMeter (1.0, nBlocks);
        std::printf ("  0 dBFS 1 kHz    : M %.2f  S %.2f  PK %.2f\n",
                     full[0], full[1], full[2]);
        check (full[0] > -4.0 && full[0] < 3.0,
               "0 dBFS 1 kHz sine reads a sane momentary LUFS");

        // ---- Amplitude halving drops the reading by exactly 6.02 dB ----
        const auto half = runMeter (0.5, nBlocks);
        const double drop = full[0] - half[0];
        std::printf ("  -6 dB amplitude : drop %.3f dB (expect 6.021)\n", drop);
        check (std::abs (drop - 6.0206) < 0.15,
               "meter is linear: halving amplitude drops 6.02 dB");

        // ---- Peak hold matches the sine's true peak ----
        check (std::abs (full[2]) < 0.5,
               "peak readout matches a 0 dBFS sine");
    }

    //==============================================================================
    // Test J: Front Cut with repeated hits.
    //
    // Front Cut ends a duck after the knob time and holds the gain at unity.
    // Every new hit on the sidechain has to start a new duck:
    //
    // Case 1 - bleed: the sidechain never goes quiet between the hits (noise
    //   at -36 dBFS peak), as with a real drum bus.
    // Case 2 - continuity: the gain must not jump when a hit lifts the hold
    //   (silent gaps, slow release, so the envelope gain is still deep then).
    // Case 3 - tight patterns: 30 ms hits every 130 / 150 ms arrive while the
    //   forced release of the previous hit is still gliding to unity.
    // Case 4 - depth: with Attack longer than Front Cut the hits after the
    //   first must duck as deep as the envelope does within the Front Cut
    //   time, and no less than the first hit (fast and slow release).
    // Case 5 - quiet bed: noise that is above the threshold uses up the Front
    //   Cut time; the first loud hit over it is a new hit all the same.
    //
    // The main input is the DC gain probe, so the gain is known per sample.

    void testFrontCutHits (juce::AudioPluginInstance& inst)
    {
        section ("Test J: front cut re-engages on every hit");

        // Returns the per-sample gain (dB) for the given sidechain.
        auto gainFor = [&] (const std::vector<float>& sc, float attackMs, float releaseMs,
                            float frontCutMs, float thresholdDb = -24.0f)
        {
            resetPlugin (inst);

            setParam (inst, "Threshold", thresholdDb);
            setParam (inst, "Ratio",     200.0f);
            setParam (inst, "Detection", 1.0f);    // RMS
            setParam (inst, "Attack",    attackMs);
            setParam (inst, "Release",   releaseMs);
            setParam (inst, "Front Cut", frontCutMs);

            return gainDbOf (render (inst, std::vector<float> (sc.size(), probeLevel), sc)[0]);
        };

        // ---- Case 1: 150 ms kick every 500 ms, bleed in between ----
        {
            constexpr int numHits = 8;
            const auto gain = gainFor (makeHits (0.5, 0.15, 60.0, 0.0158f, numHits), 3.0f, 1000.0f, 100.0f);

            const int ducked = countDuckedHits (gain, 0.5, 0.15, numHits);

            // Without Front Cut the 1000 ms release would still hold about
            // 15 dB at the end of each period.
            const int period = (int) gain.size() / numHits;
            int cut = 0;
            for (int k = 1; k <= numHits; ++k)
                if (std::abs (gain[(size_t) (k * period - 1)]) < 0.5f)
                    ++cut;

            std::printf ("  bleed -36 dBFS between hits : %d / %d hits ducked, %d / %d cut back to unity\n",
                         ducked, numHits, cut, numHits);

            check (ducked == numHits, "every hit ducks with bleed between the hits");
            check (cut == numHits, "Front Cut returns the gain to unity after every hit");
        }

        // ---- Case 2: same kick, silent gaps, largest one-sample gain change ----
        {
            constexpr int numHits = 8;
            const auto sc = makeHits (0.5, 0.15, 60.0, 0.0f, numHits);

            const auto gainCut     = gainFor (sc, 3.0f, 1000.0f, 100.0f);
            const auto gainNatural = gainFor (sc, 3.0f, 1000.0f, 0.0f);

            // Largest one-sample change, infinite if the trace is not finite.
            auto largestStep = [] (const std::vector<float>& g)
            {
                double step = 0.0;

                for (size_t i = 0; i < g.size(); ++i)
                {
                    if (! std::isfinite (g[i]))
                        return std::numeric_limits<double>::infinity();

                    if (i > 0)
                        step = std::max (step, (double) std::abs (g[i] - g[i - 1]));
                }

                return step;
            };

            double deepestNatural = 0.0;
            for (const float g : gainNatural)
                deepestNatural = std::max (deepestNatural, (double) -g);

            // The engine applies  gain = natural * (1 - cut)  in dB, where
            // 'natural' is the envelope gain and 'cut' moves between 0 and 1:
            // towards 1 with an 8 ms time constant once the hold is used up
            // (snapping to 1 when less than 0.01 dB is left), and back to 0
            // along a 2 ms ramp when a new hit lifts the hold. One sample can
            // therefore change the gain by at most
            //   |natural step| + |natural| * max (ramp step, 8 ms coef) + 0.01 dB.
            // The Front Cut off render has the same natural gain and supplies
            // the first two quantities; 0.001 dB covers the float rounding of
            // the probe.
            const double rampStep  = 1.0 / (0.002 * testSampleRate);
            const double forceCoef = 1.0 - std::exp (-1.0 / (0.008 * testSampleRate));

            const double stepNatural = largestStep (gainNatural);
            const double stepCut     = largestStep (gainCut);
            const double bound       = stepNatural + deepestNatural * std::max (rampStep, forceCoef)
                                     + 0.01 + 0.001;

            const int ducked = countDuckedHits (gainCut, 0.5, 0.15, numHits);

            std::printf ("  silent gaps, Front Cut 100  : %d / %d hits ducked\n", ducked, numHits);
            std::printf ("  largest one-sample gain step: %.3f dB (Front Cut off %.3f dB, bound %.3f dB)\n",
                         stepCut, stepNatural, bound);

            check (ducked == numHits && std::isfinite (bound) && stepCut <= bound,
                   "a new hit re-engages the duck without a gain step");
        }

        // ---- Case 3: 30 ms hits arriving during the forced release ----
        for (const double period : { 0.13, 0.15 })
        {
            constexpr int numHits = 20;
            const auto gain = gainFor (makeHits (period, 0.03, 200.0, 0.0f, numHits), 3.0f, 120.0f, 100.0f);

            const int ducked = countDuckedHits (gain, period, 0.035, numHits);

            std::printf ("  30 ms hits every %3.0f ms     : %d / %d hits ducked\n",
                         period * 1000.0, ducked, numHits);

            check (ducked == numHits,
                   "every hit ducks at a " + juce::String ((int) std::lround (period * 1000.0))
                       + " ms period (hits during the forced release)");
        }

        // Largest distance (dB) between the deepest gain of a hit with Front
        // Cut and the deepest envelope gain (Front Cut off render) within the
        // Front Cut time of the same hit, over hits firstHit .. numHits - 1.
        // Infinite if a trace is not finite.
        auto distanceFromEnvelope = [] (const std::vector<double>& withCut,
                                        const std::vector<double>& envelope, int firstHit)
        {
            double worst = 0.0;

            for (size_t k = (size_t) firstHit; k < withCut.size(); ++k)
            {
                const double d = std::abs (withCut[k] - envelope[k]);
                worst = std::isfinite (d) ? std::max (worst, d)
                                          : std::numeric_limits<double>::infinity();
            }

            return worst;
        };

        // ---- Case 4: Attack 30 ms, Front Cut 20 ms, silent gaps ----
        for (const float releaseMs : { 120.0f, 1000.0f })
        {
            constexpr int   numHits    = 8;
            constexpr float frontCutMs = 20.0f;
            const auto sc = makeHits (0.5, 0.15, 60.0, 0.0f, numHits);

            const auto withCut  = deepestGainPerHit (gainFor (sc, 30.0f, releaseMs, frontCutMs),
                                                     0.5, 0.5, numHits);
            const auto envelope = deepestGainPerHit (gainFor (sc, 30.0f, releaseMs, 0.0f),
                                                     0.5, frontCutMs * 0.001, numHits);

            // With the fast release every hit starts from nearly the same
            // envelope; with the slow one the later hits start deeper, so
            // they may only be deeper than the first.
            double shallowestLater = -std::numeric_limits<double>::infinity();
            for (size_t k = 1; k < withCut.size(); ++k)
                shallowestLater = std::isfinite (withCut[k]) ? std::max (shallowestLater, withCut[k])
                                                             : std::numeric_limits<double>::infinity();

            const double lessThanFirst = shallowestLater - withCut[0];
            const double distance      = distanceFromEnvelope (withCut, envelope, 1);

            std::printf ("  Attack 30, Front Cut 20, Release %4.0f: hit 1 %6.2f dB, shallowest later hit %6.2f dB,\n"
                         "      largest distance from the envelope gain in the Front Cut time %.2f dB\n",
                         (double) releaseMs, withCut[0], shallowestLater, distance);

            // Measured: 0.32 / 0.13 dB (Release 120) and -3.08 / 0.03 dB
            // (Release 1000). An engine that returns to the envelope gain at
            // the Attack rate is 5 to 8 dB off.
            check (lessThanFirst <= 1.0 && distance <= 1.0,
                   "the hits after the first duck as deep as the envelope allows (Attack 30 ms, Front Cut 20 ms, Release "
                       + juce::String ((int) releaseMs) + " ms)");
        }

        // ---- Case 5: 1.5 s of noise at -30 dBFS peak, then the kicks ----
        {
            constexpr int   bedPeriods = 3;
            constexpr int   numHits    = 5;
            constexpr float frontCutMs = 100.0f;

            auto sc = makeHits (0.5, 0.0, 60.0, 0.0316f, bedPeriods);
            const auto hits = makeHits (0.5, 0.15, 60.0, 0.0316f, numHits);
            const int firstHitAt = (int) sc.size();
            sc.insert (sc.end(), hits.begin(), hits.end());

            // Threshold -40 dB: the noise alone (about -35 dBFS RMS) engages
            // the duck.
            const auto gainCut     = gainFor (sc, 3.0f, 120.0f, frontCutMs, -40.0f);
            const auto gainNatural = gainFor (sc, 3.0f, 120.0f, 0.0f, -40.0f);

            const auto withCut  = deepestGainPerHit (gainCut, 0.5, 0.5, bedPeriods + numHits);
            const auto envelope = deepestGainPerHit (gainNatural, 0.5, frontCutMs * 0.001, bedPeriods + numHits);

            const double bedDuck   = withCut[0];
            const double beforeHit = (double) gainCut[(size_t) (firstHitAt - 1)];
            const double distance  = distanceFromEnvelope (withCut, envelope, bedPeriods);

            std::printf ("  noise bed: ducked %.2f dB, cut back to %.2f dB before the first hit; first hit %.2f dB\n"
                         "      (Front Cut off %.2f dB), largest distance over the %d hits %.2f dB\n",
                         bedDuck, beforeHit, withCut[(size_t) bedPeriods], envelope[(size_t) bedPeriods],
                         numHits, distance);

            // Measured: bed -8.8 dB, first hit -32.8 dB with and without
            // Front Cut (distance 0.00 dB).
            check (bedDuck < -3.0 && std::abs (beforeHit) < 0.5 && distance <= 1.0,
                   "a loud hit over a quieter bed that used up the Front Cut time ducks");
        }
    }

    //==============================================================================
    // Test K: non-finite and huge sidechain samples.
    //
    // A single bad sample from upstream (NaN, infinity, or a value whose
    // square overflows) must neither reach the main output nor stick in the
    // detector: the output stays finite and one second later the duck is
    // back at the depth it had before. Each case runs with the sidechain
    // filter off and on, because the filter has recursive state of its own,
    // and with the default and the longest Release, because a bad sample
    // that is let into the envelope takes the Release time to leave it.

    void testNonFiniteSidechain (juce::AudioPluginInstance& inst)
    {
        section ("Test K: NaN / Inf on the sidechain");

        const int badAt = (int) testSampleRate;          // the duck has settled by then
        const int total = 2 * badAt + blockSize;         // ends 1 s after the bad sample

        struct BadSample
        {
            const char* name;
            float value;
        };

        const BadSample cases[] = { { "NaN",  std::numeric_limits<float>::quiet_NaN() },
                                    { "+Inf", std::numeric_limits<float>::infinity() },
                                    { "3e38", 3.0e38f } };

        struct Variant
        {
            float releaseMs;
            bool filterOn;
        };

        const Variant variants[] = { { 120.0f, false }, { 120.0f, true }, { 1000.0f, false }, { 1000.0f, true } };

        for (const auto& c : cases)
        {
            int  nonFinite = 0;
            bool recovered = true;

            for (const auto& v : variants)
            {
                // Defaults: Threshold -24 dB, Ratio 200, RMS, SC HPF 120 Hz,
                // SC LPF 6 kHz.
                resetPlugin (inst);
                setParam (inst, "Release",   v.releaseMs);
                setParam (inst, "Filter On", v.filterOn ? 1.0f : 0.0f);

                auto sc = makeSine (0.5f, 440.0, total);
                sc[(size_t) badAt] = c.value;

                const auto out  = render (inst, std::vector<float> ((size_t) total, probeLevel), sc);
                const auto gain = gainDbOf (out[0]);

                const int    bad      = countNonFinite (out[0]) + countNonFinite (out[1]);
                const double grBefore = meanReductionDb (gain, badAt - blockSize, blockSize);
                const double grAfter  = meanReductionDb (gain, total - blockSize, blockSize);

                std::printf ("  %-4s, Release %4.0f, filter %-3s: %d non-finite output samples, "
                             "GR before %6.2f dB, 1 s later %6.2f dB\n",
                             c.name, (double) v.releaseMs, v.filterOn ? "on" : "off", bad, grBefore, grAfter);

                nonFinite += bad;
                recovered = recovered && grBefore > 10.0 && std::abs (grAfter - grBefore) < 0.5;
            }

            check (nonFinite == 0,
                   juce::String ("output stays finite after a ") + c.name + " sidechain sample");
            check (recovered,
                   juce::String ("ducking is back to normal 1 s after a ") + c.name + " sidechain sample");
        }
    }

    //==============================================================================
    // Test L: block-size invariance.
    //
    // The DSP keeps its state per sample and takes its parameters once per
    // block, so with constant parameters the output must not depend on how
    // the host slices the stream - bit for bit. The reference is rendered in
    // 4096-sample blocks; the others use small, odd and changing block sizes,
    // including a zero-length block. Settings are off their defaults and
    // Front Cut is on, so every stage of the engine takes part.

    void testBlockSizeInvariance (juce::AudioPluginInstance& inst)
    {
        section ("Test L: block-size invariance");

        constexpr int numHits = 4;
        const auto sc     = makeHits (0.5, 0.15, 60.0, 0.0158f, numHits);
        const auto mainIn = makeSine (0.3f, 220.0, (int) sc.size());

        auto renderWith = [&] (const std::vector<int>& blockSizes)
        {
            resetPlugin (inst);

            setParam (inst, "Threshold", -30.0f);
            setParam (inst, "Ratio",     100.0f);
            setParam (inst, "Attack",    5.0f);
            setParam (inst, "Release",   200.0f);
            setParam (inst, "Filter On", 1.0f);
            setParam (inst, "SC HPF",    40.0f);
            setParam (inst, "SC LPF",    3000.0f);
            setParam (inst, "Mix",       80.0f);
            setParam (inst, "Output",    -3.0f);
            setParam (inst, "Front Cut", 60.0f);
            setParam (inst, "Polarity",  1.0f);

            return render (inst, mainIn, sc, blockSizes);
        };

        const auto reference = renderWith ({ blockSize });

        // Deepest gain of the reference, measured where the input is not
        // close to a zero crossing (includes the -3 dB Output trim).
        double deepestDb = 0.0;
        for (size_t i = 0; i < mainIn.size(); ++i)
            if (std::abs (mainIn[i]) > 0.1f)
                deepestDb = std::min (deepestDb,
                                      20.0 * std::log10 ((double) std::abs (reference[0][i] / mainIn[i])));

        const int nonFinite = countNonFinite (reference[0]) + countNonFinite (reference[1]);

        std::printf ("  reference (4096-sample blocks): deepest gain %.2f dB, %d non-finite samples\n",
                     deepestDb, nonFinite);
        check (nonFinite == 0 && deepestDb < -10.0,
               "the reference render is finite and ducks the signal");

        struct Slicing
        {
            const char* name;
            std::vector<int> blockSizes;
        };

        const Slicing slicings[] = { { "64-sample blocks",  { 64 } },
                                     { "480-sample blocks", { 480 } },
                                     { "changing block sizes with a zero-length block",
                                       { 1, 7, 0, 33, 512, 4096, 100, 2048, 3 } } };

        for (const auto& s : slicings)
        {
            const int differing = countMismatches (renderWith (s.blockSizes), reference);

            std::printf ("  %-46s: %d samples differ\n", s.name, differing);
            check (differing == 0,
                   juce::String (s.name) + " give the same output as 4096-sample blocks");
        }
    }

    //==============================================================================
    // Test M: state save / restore.
    //
    // Case 1 - round trip: a state saved right after the parameters were set
    //   must hold those values (no message loop runs in this host, so nothing
    //   but the save itself can bring the plug-in's state tree up to date),
    //   and loading it must bring back both the values and the sound.
    // Case 2 - a state that is not this plug-in's (foreign root tag, random
    //   bytes) must be ignored.
    // Case 3 - a NaN value in an otherwise valid state must not reach the
    //   DSP: that parameter loads its default.
    //
    // The plug-in's own state is its APVTS tree as XML, root tag PARAMETERS
    // with one <PARAM id=".." value=".."/> per parameter (ids as in
    // Source/PluginProcessor.h).

    void testStateRoundTrip (juce::AudioPluginInstance& inst)
    {
        section ("Test M: state save / restore");

        const auto& params = inst.getParameters();

        auto currentValues = [&]
        {
            std::vector<float> values;
            for (auto* p : params)
                values.push_back (p->getValue());
            return values;
        };

        // Number of parameters that are not at the given normalised values.
        auto countChanged = [&] (const std::vector<float>& expected)
        {
            int changed = 0;
            for (int i = 0; i < params.size(); ++i)
                if (! (std::abs (params[i]->getValue() - expected[(size_t) i]) < 1e-4f))
                    ++changed;
            return changed;
        };

        auto stateFrom = [] (const char* rootTag,
                             std::initializer_list<std::pair<const char*, const char*>> entries)
        {
            juce::XmlElement xml (rootTag);

            for (const auto& entry : entries)
            {
                auto* param = xml.createNewChildElement ("PARAM");
                param->setAttribute ("id", entry.first);
                param->setAttribute ("value", entry.second);
            }

            juce::MemoryBlock block;
            juce::AudioProcessor::copyXmlToBinary (xml, block);
            return block;
        };

        const auto sc     = makeHits (0.5, 0.15, 60.0, 0.0158f, 2);
        const auto mainIn = makeSine (0.3f, 220.0, (int) sc.size());

        // ---- Case 1: round trip ----
        resetPlugin (inst);

        setParam (inst, "Threshold",   -37.5f);
        setParam (inst, "Ratio",       123.0f);
        setParam (inst, "Attack",      12.5f);
        setParam (inst, "Release",     450.0f);
        setParam (inst, "Detection",   0.0f);    // Peak
        setParam (inst, "Filter On",   1.0f);
        setParam (inst, "SC HPF",      40.0f);
        setParam (inst, "SC LPF",      3000.0f);
        setParam (inst, "Mix",         65.0f);
        setParam (inst, "Output",      -7.5f);
        setParam (inst, "Front Cut",   80.0f);
        setParam (inst, "Polarity",    1.0f);
        setParam (inst, "Scope Stack", 1.0f);
        setParam (inst, "Matrix FX",   1.0f);

        const auto savedValues = currentValues();

        juce::MemoryBlock savedState;
        inst.getStateInformation (savedState);

        const auto soundBefore = render (inst, mainIn, sc);

        resetPlugin (inst);    // everything back to the defaults, fresh DSP
        const int movedAway = countChanged (savedValues);    // the 14 set above

        inst.setStateInformation (savedState.getData(), (int) savedState.getSize());
        const int notRestored = countChanged (savedValues);

        const int differing = countMismatches (render (inst, mainIn, sc), soundBefore);

        std::printf ("  %d parameters off their saved value before loading, %d after\n",
                     movedAway, notRestored);
        std::printf ("  render after loading: %d samples differ from the render before saving\n",
                     differing);

        check (movedAway == 14 && notRestored == 0,
               "a saved state brings every parameter back");
        check (differing == 0, "the restored state renders the same output");

        // ---- Case 2: state data that is not this plug-in's ----
        auto valuesBefore = currentValues();
        loadProcessorState (inst, stateFrom ("SOMEONE_ELSE", { { "threshold", "-60" },
                                                              { "output", "24" } }));
        const int changedByForeign = countChanged (valuesBefore);

        juce::MemoryBlock garbage;
        std::uint32_t noise = 1;
        for (int i = 0; i < 256; ++i)
        {
            noise = noise * 1664525u + 1013904223u;
            const auto byte = (char) (noise >> 16);
            garbage.append (&byte, 1);
        }

        valuesBefore = currentValues();
        loadProcessorState (inst, garbage);
        const int changedByGarbage = countChanged (valuesBefore);

        std::printf ("  parameters changed by a foreign state: %d, by random bytes: %d\n",
                     changedByForeign, changedByGarbage);

        check (changedByForeign == 0, "a state with a foreign root tag is ignored");
        check (changedByGarbage == 0, "random bytes as state are ignored");

        // ---- Case 3: NaN in a valid state ----
        loadProcessorState (inst, stateFrom ("PARAMETERS", { { "threshold", "-12" },
                                                            { "output", "nan" } }));

        auto valueOf = [&] (const char* name)
        {
            auto* p = findParam (inst, name);
            return p != nullptr ? p->getValue() : std::numeric_limits<float>::quiet_NaN();
        };

        const float thresholdNow = valueOf ("Threshold");
        const float outputNow    = valueOf ("Output");

        const auto sound = render (inst, mainIn, sc);
        const int nonFinite = countNonFinite (sound[0]) + countNonFinite (sound[1]);

        std::printf ("  state with Threshold -12, Output NaN: Threshold %.4f (expect %.4f), "
                     "Output %.4f (expect %.4f), %d non-finite output samples\n",
                     (double) thresholdNow, (double) thresholdRange.convertTo0to1 (-12.0f),
                     (double) outputNow, (double) outputRange.convertTo0to1 (0.0f), nonFinite);

        check (std::abs (thresholdNow - thresholdRange.convertTo0to1 (-12.0f)) < 1e-4f
                   && std::abs (outputNow - outputRange.convertTo0to1 (0.0f)) < 1e-4f
                   && nonFinite == 0,
               "a NaN value in a state loads that parameter's default");

        resetPlugin (inst);
    }

    void testParameterExport (juce::AudioPluginInstance& inst)
    {
        section ("Parameter export");

        std::printf ("  %d parameters visible to the host:\n",
                     (int) inst.getParameters().size());

        for (auto* p : inst.getParameters())
            std::printf ("    %-24s id %s\n",
                         p->getName (256).toRawUTF8(), paramIdOf (p).toRawUTF8());

        const juce::StringArray expected
            { "Threshold", "Ratio", "Attack", "Release", "Detection", "Trigger",
              "Filter On", "SC HPF", "SC LPF", "Mix", "Output",
              "Front Cut", "Bypass", "Polarity",
              "Scope Grid", "Scope Amp Scale", "Scope Window", "Scope Zoom",
              "Scope Stack", "Scope Sync", "Matrix FX" };

        for (const auto& name : expected)
            check (findParam (inst, name) != nullptr, name + " is exposed to the host");
    }
}

//==============================================================================
// On Windows a narrow main() receives its arguments in the ANSI code page;
// the wide entry point keeps a non-ASCII bundle path intact.
#if JUCE_WINDOWS
int wmain (int argc, wchar_t* argv[])
#else
int main (int argc, char* argv[])
#endif
{
    // The thread that first touches the MessageManager becomes the message
    // thread; everything below runs synchronously on it, so no dispatch
    // loop is needed.
    juce::MessageManager::getInstance();

    juce::String pluginPath = argc > 1
       #if JUCE_WINDOWS
        ? juce::String (argv[1])
       #else
        ? juce::String::fromUTF8 (argv[1])
       #endif
        : juce::String ("build\\IAMDeaf_artefacts\\Release\\VST3\\I Am Deaf.vst3");

    juce::String errorMessage;
    auto plugin = loadPlugin (pluginPath, errorMessage);

    if (plugin == nullptr)
    {
        std::printf ("ERROR: could not load '%s': %s\n",
                     pluginPath.toRawUTF8(), errorMessage.toRawUTF8());
        return 2;
    }

    std::printf ("Loaded '%s' from %s\n",
                 plugin->getPluginDescription().name.toRawUTF8(), pluginPath.toRawUTF8());

    testParameterExport (*plugin);
    testInternalTrigger (*plugin);
    testBelowThreshold (*plugin);
    testSidechainBus (*plugin);
    testBypass (*plugin);
    testOutputTrim (*plugin);
    testSidechainFilter (*plugin);
    testEngineIdentity (*plugin);
    testTailCut (*plugin);
    testNullAndPolarity (*plugin);
    testLoudnessMeter ();
    testFrontCutHits (*plugin);
    testNonFiniteSidechain (*plugin);
    testBlockSizeInvariance (*plugin);
    testStateRoundTrip (*plugin);

    std::printf ("\n%d / %d checks passed\n", checks - failures, checks);
    return failures == 0 ? 0 : 1;
}
