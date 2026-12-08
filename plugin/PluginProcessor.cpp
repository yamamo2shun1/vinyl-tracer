// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Shunichi Yamamoto

#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
// New timecodes go at the end: saved sessions store the index.
const juce::StringArray kTimecodeNames { "Serato CV02 Side A", "Serato CV02 Side B",
                                         "Traktor MK2 Side A", "Traktor MK2 Side B" };
const juce::StringArray kModeNames     { "Absolute", "Relative" };
const juce::StringArray kRpmNames      { "33 1/3", "45" };

// Built on first use (the first instance), shared by all instances.
const std::array<std::unique_ptr<vt::LfsrTable>, 4>& sharedTables()
{
    static const std::array<std::unique_ptr<vt::LfsrTable>, 4> t {
        std::make_unique<vt::LfsrTable> (vt::kSeratoSideA),
        std::make_unique<vt::LfsrTable> (vt::kSeratoSideB),
        std::make_unique<vt::LfsrTable> (vt::kTraktorMk2SideA),
        std::make_unique<vt::LfsrTable> (vt::kTraktorMk2SideB)
    };
    return t;
}
} // namespace

//==============================================================================
VinylTracerProcessor::VinylTracerProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Timecode", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output",   juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMS", createLayout())
{
    static_assert (kNumTimecodes == 4, "kTimecodeNames / sharedTables");
    for (int i = 0; i < kNumTimecodes; ++i)
        tables[size_t (i)] = sharedTables()[size_t (i)].get();

    pTimecode  = apvts.getRawParameterValue ("timecode");
    pMode      = apvts.getRawParameterValue ("mode");
    pRpm       = apvts.getRawParameterValue ("rpm");
    pThreshold = apvts.getRawParameterValue ("threshold");
    pGain      = apvts.getRawParameterValue ("gain");
    pThru      = apvts.getRawParameterValue ("thru");
    pLoop      = apvts.getRawParameterValue ("loop");
    for (int i = 0; i < kNumCues; ++i)
    {
        const juce::String id ("cue" + juce::String (i + 1));
        pCue[size_t (i)]      = apvts.getRawParameterValue (id);
        cueParams[size_t (i)] = apvts.getParameter (id);
    }

    for (auto& c : cuePoints) c.store (std::nan (""));

    formatManager.registerBasicFormats();
    startTimer (500);
}

VinylTracerProcessor::~VinylTracerProcessor()
{
    stopTimer();
    cancelPendingUpdate();
}

juce::AudioProcessorValueTreeState::ParameterLayout VinylTracerProcessor::createLayout()
{
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { "timecode", 1 }, "Timecode", kTimecodeNames, 0));
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { "mode", 1 }, "Mode", kModeNames, 0));
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { "rpm", 1 }, "RPM", kRpmNames, 0));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "threshold", 1 }, "Threshold",
                                                        NormalisableRange<float> (-60.f, -12.f, 0.5f), -36.f,
                                                        AudioParameterFloatAttributes().withLabel ("dB")));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "gain", 1 }, "Output Gain",
                                                        NormalisableRange<float> (-24.f, 12.f, 0.1f), 0.f,
                                                        AudioParameterFloatAttributes().withLabel ("dB")));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "thru", 1 }, "Timecode Thru", false));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "loop", 1 }, "Loop Sample", false));
    for (int i = 1; i <= kNumCues; ++i)
        layout.add (std::make_unique<AudioParameterBool> (ParameterID { "cue" + String (i), 1 }, "Cue " + String (i), false));
    return layout;
}

bool VinylTracerProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet()  == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

//==============================================================================
void VinylTracerProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    decoder.prepare (sampleRate);
    currentTimecode = -1;
    if (savedConfig.load() >= 0)
        decoder.setPreferredConfig (savedConfig.load());
    if (savedNominalDb.load() > kNoNominal)
        decoder.setNominalDb (savedNominalDb.load());
    player.prepare (sampleRate);

    const size_t n = size_t (juce::jmax (64, samplesPerBlock));
    posAbs.assign (n, 0.0);
    posRel.assign (n, 0.0);
    vinyl.assign (n, 0.0);
    quality.assign (n, 1.f);
    speedBuf.assign (n, 0.f);
    lockErrBuf.assign (n, 0.f);
    offsetBuf.assign (n, 0.f);
    scopeLBuf.assign (n, 0.f);
    scopeRBuf.assign (n, 0.f);
    diagFrameLen = juce::jmax (1, juce::roundToInt (sampleRate / 1000.0));
    diagCount = diagOpen = 0;
    lastMode = -1;

#if VT_DIAG_BUILD
    dInL.assign (n, 0.f);
    dInR.assign (n, 0.f);
    dQG.assign (n, 1.f);
    dVG.assign (n, 1.f);
    dMG.assign (n, 1.f);
    dSrc.assign (n, -1.f);
    dFrames.assign (n, {});

    juce::String settings;
    settings << "version: " << JucePlugin_VersionString << "\n";
    settings << "timecode: " << kTimecodeNames[juce::jlimit (0, 3, int (pTimecode->load()))] << "\n";
    settings << "mode: " << kModeNames[juce::jlimit (0, 1, int (pMode->load()))] << "\n";
    settings << "rpm: " << kRpmNames[juce::jlimit (0, 1, int (pRpm->load()))] << "\n";
    settings << "gainDb: " << juce::String (pGain->load(), 2) << "\n";
    settings << "loop: " << (pLoop->load() > 0.5f ? "on" : "off") << "\n";
    settings << "thru: " << (pThru->load() > 0.5f ? "on" : "off") << "\n";
    settings << "thresholdDb: " << juce::String (pThreshold->load(), 2) << "\n";
    settings << "hostBlockSize: " << samplesPerBlock << "\n";
    settings << "sampleFile: " << sampleFile.getFullPathName() << "\n";
    diagRecorder.start (sampleRate, settings);
#endif
}

void VinylTracerProcessor::releaseResources()
{
#if VT_DIAG_BUILD
    diagRecorder.stop();
#endif
}

void VinylTracerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    if (buffer.getNumChannels() < 2 || numSamples <= 0)
    {
        buffer.clear();
        return;
    }

    // Parameters
    const int tc = juce::jlimit (0, kNumTimecodes - 1, int (pTimecode->load()));
    if (tc != currentTimecode)
    {
        decoder.setTable (tables[size_t (tc)]);
        currentTimecode = tc;
        lastMode = -1; // the position scale may change: re-base Relative mode
    }
    decoder.setGateDb (pThreshold->load());
    if (nominalRequest.exchange (false))
        decoder.setNominalDb (savedNominalDb.load());

    // Cue parameters (MIDI mapping): play from the cue when one turns on
    {
        unsigned reset = 0;
        for (int i = 0; i < kNumCues; ++i)
        {
            const bool on = pCue[size_t (i)]->load() > 0.5f;
            auto& hold = cueHoldSamples[size_t (i)];
            if (on && ! cueWasOn[size_t (i)] && hold <= 0)
            {
                recallCue (i);
                reset |= 1u << i;
                // The host can pass a click's "on" back to the processor after
                // it was turned off again here, which would play the cue a
                // second time a few ms later.
                hold = int (0.1 * getSampleRate());
            }
            hold = juce::jmax (0, hold - numSamples);
            cueWasOn[size_t (i)] = on;
        }
        if (reset != 0)
        {
            cueResetMask.fetch_or (reset);
            triggerAsyncUpdate();
        }
    }

    const int  mode = int (pMode->load());          // 0 = absolute, 1 = relative
    const bool thru = pThru->load() > 0.5f;

    vt::ScratchPlayer::Params pp;
    // Record positions here (and the player's thresholds) are in cycles of a
    // 1000 Hz carrier, i.e. ms of record at 33 1/3 rpm. Other carriers
    // (Traktor MK2: 2500 Hz) are scaled to that.
    const double toMs  = 1000.0 / tables[size_t (tc)]->def().resolution;
    pp.cyclesPerSecond = 1000.0 * (int (pRpm->load()) == 1 ? 1.35 : 1.0);
    pp.gain            = juce::Decibels::decibelsToGain (pGain->load());
    pp.loop            = pLoop->load() > 0.5f;

    const vt::SampleData* sample = audioSample.load (std::memory_order_acquire);

    float* outL = buffer.getWritePointer (0);
    float* outR = buffer.getWritePointer (1);
    const float* inL = buffer.getReadPointer (0);
    const float* inR = buffer.getReadPointer (1);

    // input peaks for the level meter (before the output overwrites the input)
    {
        const float pl = buffer.getMagnitude (0, 0, numSamples);
        const float pr = buffer.getMagnitude (1, 0, numSamples);
        if (pl > inPeak[0].load (std::memory_order_relaxed)) inPeak[0].store (pl, std::memory_order_relaxed);
        if (pr > inPeak[1].load (std::memory_order_relaxed)) inPeak[1].store (pr, std::memory_order_relaxed);
    }

    const int chunkMax = int (vinyl.size());
    for (int offset = 0; offset < numSamples; offset += chunkMax)
    {
        const int n = juce::jmin (chunkMax, numSamples - offset);

#if VT_DIAG_BUILD
        for (int i = 0; i < n; ++i)
        {
            dInL[size_t (i)] = inL[offset + i];
            dInR[size_t (i)] = inR[offset + i];
            dQG[size_t (i)] = 1.f;
            dVG[size_t (i)] = 1.f;
            dMG[size_t (i)] = 1.f;
            dSrc[size_t (i)] = -1.f;
        }
#endif

        // 1. decode (reads the input before the output overwrites it)
        decoder.process (inL + offset, inR + offset, n, posAbs.data(), posRel.data(), speedBuf.data(), quality.data(),
                         lockErrBuf.data(), offsetBuf.data(), scopeLBuf.data(), scopeRBuf.data());

        // diagnostics: 1 ms frames for the editor (dropped while it does not read them)
        for (int i = 0; i < n; ++i)
        {
            const float v = speedBuf[size_t (i)], e = lockErrBuf[size_t (i)], o = offsetBuf[size_t (i)];
            if (diagCount == 0)
                diagAcc = { v, v, e, 0.f, 0.f };
            diagAcc.vMin = juce::jmin (diagAcc.vMin, v);
            diagAcc.vMax = juce::jmax (diagAcc.vMax, v);
            diagAcc.lockErr = juce::jmax (diagAcc.lockErr, e);
            if (o >= 0.f) { diagAcc.offset = juce::jmax (diagAcc.offset, o); ++diagOpen; }
            if (++diagCount >= diagFrameLen)
            {
                diagAcc.open = float (diagOpen) / float (diagCount);
                int s1, n1, s2, n2;
                diagFifo.prepareToWrite (1, s1, n1, s2, n2);
                if (n1 + n2 > 0)
                {
                    diagData[size_t (n1 > 0 ? s1 : s2)] = diagAcc;
                    diagFifo.finishedWrite (1);
                }
                diagCount = diagOpen = 0;
            }
        }

        // scope: raw input, normalised to the tracked nominal level. Offset
        // timecodes (MK2) draw the decoder's pair instead: the input with
        // the bit offset removed, already normalised -- the raw pair would
        // draw the circle wandering with the bits.
        {
            const bool offsetTc = tables[size_t (tc)]->def().encoding == vt::TimecodeDef::Encoding::Offset;
            const float refLin = juce::Decibels::decibelsToGain (decoder.status().refDb, -120.f);
            const float norm = refLin > 1e-6f ? 1.f / refLin : 1.f;
            for (int i = 0; i < n; ++i)
            {
                if (++scopeDecim < 2) continue;
                scopeDecim = 0;
                int s1, n1, s2, n2;
                scopeFifo.prepareToWrite (1, s1, n1, s2, n2);
                if (n1 + n2 == 0) break;
                const int idx = n1 > 0 ? s1 : s2;
                scopeData[size_t (idx * 2)]     = offsetTc ? scopeLBuf[size_t (i)] : inL[offset + i] * norm;
                scopeData[size_t (idx * 2 + 1)] = offsetTc ? scopeRBuf[size_t (i)] : inR[offset + i] * norm;
                scopeFifo.finishedWrite (1);
            }
        }

        // 2. record position in the current mode's coordinates
        if (mode != lastMode)
        {
            if (mode == 1) relBase = lastVinyl - posRel[0] * toMs; // continue seamlessly
            lastMode = mode;
        }
        if (mode == 1)
            for (int i = 0; i < n; ++i) vinyl[size_t (i)] = posRel[size_t (i)] * toMs + relBase;
        else
            for (int i = 0; i < n; ++i) vinyl[size_t (i)] = posAbs[size_t (i)] * toMs;
        lastVinyl = vinyl[size_t (n - 1)];

        // 3. sample start: automatically at the first absolute lock; a jump (a
        //    recalled cue point, a click in the overview) moves it so that the
        //    record plays from that point now (the player cross-fades the jump)
        const bool anchored = decoder.status().anchored;
        if (! cueValid.load() && (anchored || mode == 1))
        {
            cueCycles.store (lastVinyl);
            cueValid.store (true);
        }
        const double jump = jumpRequest.exchange (std::nan (""));
        if (! std::isnan (jump))
        {
            cueCycles.store (lastVinyl - jump * pp.cyclesPerSecond);
            cueValid.store (true);
        }
        pp.cueCycles = cueCycles.load();

        // 4. output
        if (thru)
        {
#if VT_DIAG_BUILD
            for (int i = 0; i < n; ++i)
            {
                auto& fr = dFrames[size_t (i)];
                fr.inL = dInL[size_t (i)];
                fr.inR = dInR[size_t (i)];
                fr.outL = dInL[size_t (i)];
                fr.outR = dInR[size_t (i)];
                fr.speed = speedBuf[size_t (i)];
                fr.quality = quality[size_t (i)];
                fr.qGain = 1.f;
                fr.vGain = 1.f;
                fr.mGain = 1.f;
                fr.srcSec = -1.f;
            }
            diagRecorder.push (dFrames.data(), n);
#endif
            continue; // leave the timecode in the buffer for checking the routing
        }

        player.render (sample, vinyl.data(), n, pp, outL + offset, outR + offset, quality.data()
#if VT_DIAG_BUILD
                       , dQG.data(), dVG.data(), dMG.data(), dSrc.data()
#endif
                      );

#if VT_DIAG_BUILD
        for (int i = 0; i < n; ++i)
        {
            auto& fr = dFrames[size_t (i)];
            fr.inL = dInL[size_t (i)];
            fr.inR = dInR[size_t (i)];
            fr.outL = outL[offset + i];
            fr.outR = outR[offset + i];
            fr.speed = speedBuf[size_t (i)];
            fr.quality = quality[size_t (i)];
            fr.qGain = dQG[size_t (i)];
            fr.vGain = dVG[size_t (i)];
            fr.mGain = dMG[size_t (i)];
            fr.srcSec = dSrc[size_t (i)];
        }
        diagRecorder.push (dFrames.data(), n);
#endif
    }

    for (int ch = 2; ch < buffer.getNumChannels(); ++ch)
        buffer.clear (ch, 0, numSamples);

    // Publish status for the editor
    const auto& st = decoder.status();
    stSignal.store (st.signal);
    stBitLock.store (st.bitLock);
    stAnchored.store (st.anchored);
    stSpeed.store (st.speed);
    stRecord.store (lastVinyl / pp.cyclesPerSecond);
    stSample.store (player.lastSourceSeconds());
    stLevel.store (st.levelDb);
    stRef.store (st.refDb);
    stGate.store (st.gateDb);
    stConfig.store (st.config);
    stReanchors.store (st.reanchors);
    if (st.config >= 0) savedConfig.store (st.config);
    if (st.refLearned)  savedNominalDb.store (st.refDb);
}

//==============================================================================
VinylTracerProcessor::Status VinylTracerProcessor::getStatus() const noexcept
{
    Status s;
    s.signal        = stSignal.load();
    s.bitLock       = stBitLock.load();
    s.anchored      = stAnchored.load();
    s.cueValid      = cueValid.load();
    s.speed         = stSpeed.load();
    s.recordSeconds = stRecord.load();
    s.sampleSeconds = stSample.load();
    s.levelDb       = stLevel.load();
    s.refDb         = stRef.load();
    s.gateDb        = stGate.load();
    s.config        = stConfig.load();
    s.reanchors     = stReanchors.load();
    return s;
}

void VinylTracerProcessor::storeCue (int index)
{
    if (index < 0 || index >= kNumCues || currentSample == nullptr || currentSample->length == 0)
        return;
    // Position of the last block, kept inside the sample (wrapped when looping).
    const double len = double (currentSample->length) / currentSample->sampleRate;
    double t = stSample.load();
    if (pLoop->load() > 0.5f) t -= len * std::floor (t / len);
    cuePoints[size_t (index)].store (juce::jlimit (0.0, len, t));
    saveCuesToLibrary();
}

void VinylTracerProcessor::recallCue (int index) noexcept
{
    if (index >= 0 && index < kNumCues)
        jumpTo (cuePoints[size_t (index)].load()); // nothing when empty (NaN)
}

void VinylTracerProcessor::clearCue (int index)
{
    if (index >= 0 && index < kNumCues)
    {
        cuePoints[size_t (index)].store (std::nan (""));
        saveCuesToLibrary();
    }
}

//==============================================================================
// Cue library: cues.json in the user's settings folder, one entry per sample.
// A sample is found by a fingerprint of its decoded audio, so its cue points
// follow it when the file is moved or renamed (the path and name are kept for
// reading only). Format (cue n = cues[n - 1], seconds, null = empty):
//   { "version": 1,
//     "samples": [ { "name": "Fresh.wav", "path": "C:\\Samples\\Fresh.wav",
//                    "fingerprint": "3f9a...", "cues": [ 1.234567, null, 10.5, null, null, null ] } ] }
namespace
{
juce::File cueSettingsDir()
{
    auto dir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    dir = dir.getChildFile ("Application Support");
   #endif
    return dir.getChildFile ("Vinyl Tracer");
}

// 64-bit hash of the decoded audio (format, length and every sample value).
// Unchanged by moving, renaming or editing the file's tags.
juce::String audioFingerprint (const juce::AudioBuffer<float>& buf, double sampleRate)
{
    uint64_t h = 0xcbf29ce484222325ull;
    auto mix = [&h] (uint64_t v) { h ^= v; h *= 0x100000001b3ull; h ^= h >> 29; };
    mix (uint64_t (buf.getNumChannels()));
    mix (uint64_t (buf.getNumSamples()));
    mix (uint64_t (juce::roundToInt (sampleRate)));
    for (int c = 0; c < buf.getNumChannels(); ++c)
    {
        const float* x = buf.getReadPointer (c);
        for (int i = 0; i < buf.getNumSamples(); ++i)
        {
            uint32_t bits;
            std::memcpy (&bits, x + i, sizeof (bits));
            mix (bits);
        }
    }
    return juce::String::toHexString ((juce::int64) h).paddedLeft ('0', 16);
}

// Reads the library. The first time, the entries of the old cues.xml (found
// by path only) are carried over; they get a fingerprint when next loaded.
juce::Array<juce::var> readCueLibrary (const juce::File& jsonFile)
{
    juce::Array<juce::var> entries;
    if (jsonFile.existsAsFile())
    {
        const auto root = juce::JSON::parse (jsonFile);
        if (const auto* arr = root.getProperty ("samples", juce::var()).getArray())
            for (const auto& e : *arr)
                if (e.isObject())
                    entries.add (e);
        return entries;
    }
    if (const auto xml = juce::XmlDocument::parse (jsonFile.getSiblingFile ("cues.xml")))
    {
        for (auto* e : xml->getChildWithTagNameIterator ("SAMPLE"))
        {
            auto* o = new juce::DynamicObject();
            const juce::File f (e->getStringAttribute ("path"));
            o->setProperty ("name", f.getFileName());
            o->setProperty ("path", f.getFullPathName());
            juce::Array<juce::var> cues;
            for (int i = 1; i <= VinylTracerProcessor::kNumCues; ++i)
            {
                const juce::String id ("cue" + juce::String (i));
                cues.add (e->hasAttribute (id) ? juce::var (e->getDoubleAttribute (id)) : juce::var());
            }
            o->setProperty ("cues", cues);
            entries.add (juce::var (o));
        }
    }
    return entries;
}

void writeCueLibrary (const juce::File& jsonFile, const juce::Array<juce::var>& entries)
{
    auto* root = new juce::DynamicObject();
    root->setProperty ("version", 1);
    root->setProperty ("samples", entries);
    jsonFile.getParentDirectory().createDirectory();
    jsonFile.replaceWithText (juce::JSON::toString (juce::var (root),
                                                    juce::JSON::FormatOptions().withMaxDecimalPlaces (6)) + "\n");
}

// Entry for the sample: by fingerprint, else (an entry carried over from
// cues.xml, without one) by path. -1 if none.
int findCueEntry (const juce::Array<juce::var>& entries, const juce::String& fingerprint, const juce::String& path)
{
    for (int k = 0; k < entries.size(); ++k)
        if (fingerprint.isNotEmpty() && entries[k].getProperty ("fingerprint", juce::var()).toString() == fingerprint)
            return k;
    for (int k = 0; k < entries.size(); ++k)
        if (entries[k].getProperty ("fingerprint", juce::var()).toString().isEmpty()
            && entries[k].getProperty ("path", juce::var()).toString() == path)
            return k;
    return -1;
}
} // namespace

juce::File VinylTracerProcessor::cueLibraryFile()
{
    return cueSettingsDir().getChildFile ("cues.json");
}

bool VinylTracerProcessor::loadCuesFromLibrary()
{
    if (sampleFile == juce::File())
        return false;
    const auto file = cueLibraryFile();
    auto entries = readCueLibrary (file);
    const auto path = sampleFile.getFullPathName();
    const int k = findCueEntry (entries, sampleFingerprint, path);
    if (k < 0)
        return false;

    const double len = currentSample != nullptr ? double (currentSample->length) / currentSample->sampleRate : 0.0;
    const auto* cues = entries[k].getProperty ("cues", juce::var()).getArray();
    for (int i = 0; i < kNumCues; ++i)
    {
        const juce::var v = (cues != nullptr && i < cues->size()) ? (*cues)[i] : juce::var();
        const bool valid = (v.isDouble() || v.isInt() || v.isInt64()) && len > 0.0;
        cuePoints[size_t (i)].store (valid ? juce::jlimit (0.0, len, double (v)) : std::nan (""));
    }

    // Keep the entry's fingerprint, path and name up to date (moved or
    // renamed file, an entry carried over from cues.xml, a new library).
    auto& e = entries.getReference (k);
    if (e.getProperty ("fingerprint", juce::var()).toString() != sampleFingerprint
        || e.getProperty ("path", juce::var()).toString() != path
        || ! file.existsAsFile())
    {
        if (auto* o = e.getDynamicObject())
        {
            o->setProperty ("name", sampleFile.getFileName());
            o->setProperty ("path", path);
            o->setProperty ("fingerprint", sampleFingerprint);
        }
        writeCueLibrary (file, entries);
    }
    return true;
}

void VinylTracerProcessor::saveCuesToLibrary()
{
    if (sampleFile == juce::File())
        return;
    // Read the file again before writing: other instances may have changed it.
    const auto file = cueLibraryFile();
    auto entries = readCueLibrary (file);
    const auto path = sampleFile.getFullPathName();
    const int k = findCueEntry (entries, sampleFingerprint, path);

    bool any = false;
    juce::Array<juce::var> cues;
    for (int i = 0; i < kNumCues; ++i)
    {
        const double t = cuePoints[size_t (i)].load();
        any |= ! std::isnan (t);
        cues.add (std::isnan (t) ? juce::var() : juce::var (t));
    }

    if (! any)
    {
        if (k < 0)
            return;
        entries.remove (k); // no cue points left
    }
    else
    {
        auto* o = new juce::DynamicObject();
        o->setProperty ("name", sampleFile.getFileName());
        o->setProperty ("path", path);
        o->setProperty ("fingerprint", sampleFingerprint);
        o->setProperty ("cues", cues);
        if (k < 0) entries.add (juce::var (o));
        else       entries.set (k, juce::var (o));
    }
    writeCueLibrary (file, entries);
}

void VinylTracerProcessor::triggerCue (int index)
{
    if (index < 0 || index >= kNumCues)
        return;
    auto* p = cueParams[size_t (index)];
    p->beginChangeGesture();
    p->setValueNotifyingHost (1.f);
    p->endChangeGesture();
}

void VinylTracerProcessor::handleAsyncUpdate()
{
    const unsigned mask = cueResetMask.exchange (0);
    for (int i = 0; i < kNumCues; ++i)
        if ((mask >> i) & 1u)
            cueParams[size_t (i)]->setValueNotifyingHost (0.f);
}

double VinylTracerProcessor::getCue (int index) const noexcept
{
    return (index >= 0 && index < kNumCues) ? cuePoints[size_t (index)].load() : std::nan ("");
}

int VinylTracerProcessor::readScope (float* xy, int maxPoints) noexcept
{
    int s1, n1, s2, n2;
    scopeFifo.prepareToRead (maxPoints, s1, n1, s2, n2);
    int k = 0;
    for (int i = 0; i < n1; ++i, ++k) { xy[k * 2] = scopeData[size_t ((s1 + i) * 2)]; xy[k * 2 + 1] = scopeData[size_t ((s1 + i) * 2 + 1)]; }
    for (int i = 0; i < n2; ++i, ++k) { xy[k * 2] = scopeData[size_t ((s2 + i) * 2)]; xy[k * 2 + 1] = scopeData[size_t ((s2 + i) * 2 + 1)]; }
    scopeFifo.finishedRead (n1 + n2);
    return k;
}

int VinylTracerProcessor::readDiagnostics (DiagFrame* out, int maxFrames) noexcept
{
    int s1, n1, s2, n2;
    diagFifo.prepareToRead (maxFrames, s1, n1, s2, n2);
    int k = 0;
    for (int i = 0; i < n1; ++i) out[k++] = diagData[size_t (s1 + i)];
    for (int i = 0; i < n2; ++i) out[k++] = diagData[size_t (s2 + i)];
    diagFifo.finishedRead (n1 + n2);
    return k;
}

//==============================================================================
bool VinylTracerProcessor::loadSample (const juce::File& file, juce::String& error)
{
    std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (file));
    if (reader == nullptr)
    {
        error = "Unsupported or unreadable file: " + file.getFileName();
        return false;
    }

    const double maxSeconds = 20.0 * 60.0;
    const auto frames = reader->lengthInSamples;
    if (frames <= 0 || double (frames) / reader->sampleRate > maxSeconds)
    {
        error = "File is empty or longer than 20 minutes.";
        return false;
    }

    const int numCh = juce::jlimit (1, 2, int (reader->numChannels));
    juce::AudioBuffer<float> buf (numCh, int (frames));
    reader->read (&buf, 0, int (frames), 0, true, numCh > 1);

    auto sd = std::make_shared<vt::SampleData>();
    const float* chans[2] = { buf.getReadPointer (0), buf.getReadPointer (numCh > 1 ? 1 : 0) };
    sd->build (chans, numCh, int64_t (frames), reader->sampleRate);
    sd->name = file.getFileName().toStdString();

    if (currentSample != nullptr)
        retired.push_back ({ currentSample, juce::Time::getMillisecondCounter() });
    currentSample = sd;
    audioSample.store (sd.get(), std::memory_order_release);
    sampleFile = file;
    sampleFingerprint = audioFingerprint (buf, reader->sampleRate);
    // cue points belong to the previous sample: use the ones stored for this file
    for (auto& c : cuePoints) c.store (std::nan (""));
    loadCuesFromLibrary();
    return true;
}

void VinylTracerProcessor::timerCallback()
{
    // Free replaced samples once the audio thread can no longer be using them.
    const auto now = juce::Time::getMillisecondCounter();
    retired.erase (std::remove_if (retired.begin(), retired.end(),
                                   [now] (const Retired& r) { return now - r.time > 2000; }),
                   retired.end());
}

//==============================================================================
void VinylTracerProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    state.setProperty ("samplePath", sampleFile.getFullPathName(), nullptr);
    state.setProperty ("cueCycles", cueCycles.load(), nullptr);
    state.setProperty ("cueValid", cueValid.load(), nullptr);
    for (int i = 0; i < kNumCues; ++i)
    {
        const double t = cuePoints[size_t (i)].load();
        if (! std::isnan (t))
            state.setProperty ("cuePoint" + juce::String (i + 1), t, nullptr);
    }
    state.setProperty ("waveViewSeconds", waveViewSeconds.load(), nullptr);
    state.setProperty ("showDiagnostics", showDiagnostics.load(), nullptr);
    state.setProperty ("config", savedConfig.load(), nullptr);
    if (savedNominalDb.load() > kNoNominal)
        state.setProperty ("nominalDb", savedNominalDb.load(), nullptr);
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void VinylTracerProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary (data, sizeInBytes);
    if (xml == nullptr || ! xml->hasTagName (apvts.state.getType()))
        return;

    auto state = juce::ValueTree::fromXml (*xml);
    apvts.replaceState (state);

    cueCycles.store (double (state.getProperty ("cueCycles", 0.0)));
    cueValid.store (bool (state.getProperty ("cueValid", false)));
    setWaveViewSeconds (int (state.getProperty ("waveViewSeconds", 2)));
    showDiagnostics.store (bool (state.getProperty ("showDiagnostics", false)));
    const int cfg = int (state.getProperty ("config", -1));
    savedConfig.store (cfg);
    if (cfg >= 0)
        decoder.setPreferredConfig (cfg);
    const float nominal = float (state.getProperty ("nominalDb", double (kNoNominal)));
    if (nominal > kNoNominal)
    {
        savedNominalDb.store (nominal);
        nominalRequest.store (true); // applied on the audio thread
    }

    const juce::File f (state.getProperty ("samplePath", juce::String()).toString());
    bool loaded = false;
    if (f.existsAsFile())
    {
        juce::String err;
        loaded = loadSample (f, err);
    }

    // Cue points: the ones in the settings folder (loaded with the sample)
    // win; a set saved before they were kept there brings its own, which are
    // then added to the settings folder.
    if (! loaded || ! loadCuesFromLibrary())
    {
        bool any = false;
        for (int i = 0; i < kNumCues; ++i)
        {
            const juce::Identifier id ("cuePoint" + juce::String (i + 1));
            cuePoints[size_t (i)].store (state.hasProperty (id) ? double (state.getProperty (id)) : std::nan (""));
            any |= state.hasProperty (id);
        }
        if (loaded && any)
            saveCuesToLibrary();
    }
}

//==============================================================================
juce::AudioProcessorEditor* VinylTracerProcessor::createEditor()
{
    return new VinylTracerEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new VinylTracerProcessor();
}
