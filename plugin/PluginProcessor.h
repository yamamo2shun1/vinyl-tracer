// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Shunichi Yamamoto

#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "ScratchPlayer.h"
#include "TimecodeDecoder.h"
#if VT_DIAG_BUILD
 #include "DiagRecorder.h"
#endif

#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

class VinylTracerProcessor : public juce::AudioProcessor,
                                 private juce::Timer,
                                 private juce::AsyncUpdater
{
public:
    VinylTracerProcessor();
    ~VinylTracerProcessor() override;

    //==========================================================================
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override  { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    //==========================================================================
    // Message-thread API for the editor
    bool loadSample (const juce::File& file, juce::String& error);
    juce::File getSampleFile() const { return sampleFile; }
    std::shared_ptr<const vt::SampleData> getSampleForUI() const { return currentSample; }

    // Cue points: positions in the sample (seconds), NaN when empty. Storing
    // and clearing also update the settings folder (message thread).
    static constexpr int kNumCues = 6;
    void   storeCue (int index);                    // the current playback position
    void   recallCue (int index) noexcept;          // play from the cue (done on the audio thread)
    void   clearCue (int index);
    double getCue (int index) const noexcept;
    // Turns the "Cue n" parameter on (as a gesture), which plays from the cue
    // on the audio thread like a mapped MIDI button. Message thread.
    void   triggerCue (int index);
    // cues.json in the user's settings folder (may not exist yet)
    static juce::File cueLibraryFile();
    // Play from this position in the sample (seconds), done on the audio thread.
    void   jumpTo (double seconds) noexcept { if (! std::isnan (seconds)) jumpRequest.store (seconds); }

    // Visible span of the scrolling waveform (1, 2, 4, 6 or 8 s), stored with the state.
    static constexpr int kWaveViewChoices[] { 1, 2, 4, 6, 8 };
    int  getWaveViewSeconds() const noexcept { return waveViewSeconds.load(); }
    void setWaveViewSeconds (int s) noexcept
    {
        for (int c : kWaveViewChoices)
            if (c == s) { waveViewSeconds.store (s); return; }
    }

    struct Status
    {
        bool   signal = false, bitLock = false, anchored = false, cueValid = false;
        double speed = 0.0, recordSeconds = 0.0, sampleSeconds = 0.0;
        float  levelDb = -120.f, refDb = -120.f, gateDb = -120.f;
        int    config = -1, reanchors = 0;
    };
    Status getStatus() const noexcept;

    // Largest |sample| of the input channel (0 = L, 1 = R) since the last call.
    float takeInputPeak (int ch) noexcept { return inPeak[size_t (ch & 1)].exchange (0.f); }

    // Lissajous points (x, y interleaved), normalised to the nominal level.
    int readScope (float* xy, int maxPoints) noexcept;

    // Diagnostics, one frame per millisecond: decoded speed range, the phase
    // loop's mean |residual| and the L/R path's centre offset (largest in the
    // frame), and the share of the frame with the gate open.
    struct DiagFrame { float vMin = 0.f, vMax = 0.f, lockErr = 0.f, offset = 0.f, open = 0.f; };
    int  readDiagnostics (DiagFrame* out, int maxFrames) noexcept;
    // Whether the editor shows the diagnostics strip (stored with the state).
    bool getShowDiagnostics() const noexcept { return showDiagnostics.load(); }
    void setShowDiagnostics (bool b) noexcept { showDiagnostics.store (b); }

    juce::AudioProcessorValueTreeState apvts;

#if VT_DIAG_BUILD
    // Path of the diagnostics file currently being written (empty if none).
    juce::String getDiagFilePath() const { return diagRecorder.filePath(); }
#endif

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void timerCallback() override;
    void handleAsyncUpdate() override; // turns the cue parameters off again

    // Cue points of every sample, kept in the user's settings folder (shared
    // by all Live sets and plugin instances) and found by a fingerprint of the
    // audio, so they follow a moved or renamed file. Message thread.
    bool loadCuesFromLibrary();  // false when the current sample has no entry
    void saveCuesToLibrary();

    // Timecode tables (Serato A / B, Traktor MK2 A / B), built once per
    // process and shared by all instances (~22 MB)
    static constexpr int kNumTimecodes = 4;
    std::array<const vt::LfsrTable*, kNumTimecodes> tables {};

    vt::TimecodeDecoder decoder;
    vt::ScratchPlayer   player;

    std::vector<double> posAbs, posRel, vinyl;
    std::vector<float>  quality, speedBuf, lockErrBuf, offsetBuf, scopeLBuf, scopeRBuf;
    int    currentTimecode = -1;
    int    lastMode = -1;
    double relBase = 0.0;
    double lastVinyl = 0.0;

    std::atomic<double> cueCycles { 0.0 };
    std::atomic<bool>   cueValid { false };
    std::array<std::atomic<double>, kNumCues> cuePoints;  // sample seconds, NaN = empty
    std::atomic<double> jumpRequest { std::nan ("") };   // sample seconds to jump to, NaN = none
    std::atomic<int>    waveViewSeconds { 2 };
    std::atomic<int>    savedConfig { -1 };
    static constexpr float kNoNominal = -100.f;          // "no stored level"
    std::atomic<float>  savedNominalDb { kNoNominal };   // measured timecode level (dBFS)
    std::atomic<bool>   nominalRequest { false };

    // Sample ownership: the message thread owns shared_ptrs; the audio thread
    // only sees a raw pointer. Replaced samples are kept alive for a while.
    std::shared_ptr<const vt::SampleData> currentSample;
    std::atomic<const vt::SampleData*> audioSample { nullptr };
    struct Retired { std::shared_ptr<const vt::SampleData> s; juce::uint32 time; };
    std::vector<Retired> retired;
    juce::File sampleFile;
    juce::String sampleFingerprint; // hash of the decoded audio (finds its cue points)
    juce::AudioFormatManager formatManager;

    // Status published by the audio thread
    std::atomic<bool>   stSignal { false }, stBitLock { false }, stAnchored { false };
    std::atomic<double> stSpeed { 0.0 }, stRecord { 0.0 }, stSample { 0.0 };
    std::atomic<float>  stLevel { -120.f }, stRef { -120.f }, stGate { -120.f };
    std::array<std::atomic<float>, 2> inPeak {};       // input peaks for the level meter
    std::atomic<int>    stConfig { -1 }, stReanchors { 0 };

    // Scope FIFO (single producer: audio thread, single consumer: editor)
    static constexpr int scopeSize = 4096;
    juce::AbstractFifo scopeFifo { scopeSize };
    std::array<float, scopeSize * 2> scopeData {};
    int scopeDecim = 0;

    // Diagnostics FIFO (audio thread -> editor), ~16 s of 1 ms frames
    static constexpr int diagSize = 16384;
    juce::AbstractFifo diagFifo { diagSize };
    std::array<DiagFrame, diagSize> diagData {};
    DiagFrame diagAcc;
    int diagCount = 0, diagOpen = 0, diagFrameLen = 48;
    std::atomic<bool> showDiagnostics { false };

#if VT_DIAG_BUILD
    // Verification-build diagnostics capture (see DiagRecorder.h). The frame
    // assembly buffers are sized in prepareToPlay like the other chunk arrays.
    DiagRecorder diagRecorder;
    std::vector<float> dInL, dInR, dQG, dVG, dMG, dSrc;
    std::vector<DiagRecorder::Frame> dFrames;
#endif

    // Parameters
    std::atomic<float>* pTimecode = nullptr;
    std::atomic<float>* pMode = nullptr;
    std::atomic<float>* pRpm = nullptr;
    std::atomic<float>* pThreshold = nullptr;
    std::atomic<float>* pGain = nullptr;
    std::atomic<float>* pThru = nullptr;
    std::atomic<float>* pLoop = nullptr;

    // "Cue 1".."Cue 6" parameters for MIDI mapping: turning one on plays from
    // that cue (like a click on its button). It is turned off again right
    // away, so both momentary and toggling controller buttons fire on every press.
    std::array<std::atomic<float>*, kNumCues>   pCue {};
    std::array<juce::RangedAudioParameter*, kNumCues> cueParams {};
    std::array<bool, kNumCues> cueWasOn {};
    std::array<int, kNumCues>  cueHoldSamples {}; // ignore a cue's re-trigger for 100 ms
    std::atomic<unsigned> cueResetMask { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VinylTracerProcessor)
};
