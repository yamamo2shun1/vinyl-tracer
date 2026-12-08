// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Shunichi Yamamoto

#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

// Verification-build diagnostics recorder (VT_DIAG_BUILD only).
//
// The audio thread pushes per-sample frames (timecode input, VST output,
// decoder speed / quality, the gains ScratchPlayer applied, and the material
// read position) into a lock-free ring; a worker thread streams them to a
// binary file, so no file I/O happens on the audio thread. Files land in
// <Documents>/VinylTracerDiag/ as diag-<timestamp>.vtdiag with a human
// readable .txt sidecar holding the settings snapshot.
//
// File format (little-endian):
//   header: char magic[8] = "VTDIAG1", uint32 version (1), double sampleRate,
//           int64 startUnixMs, uint32 settingsBytes, settings UTF-8 text
//   record: uint64 firstFrameIndex, uint32 numFrames, Frame[numFrames]
//   footer: char magic[8] = "VTEND1", int64 totalFrames, int64 droppedFrames
// Frame indices are a running count since start(), so any dropped frames
// show up as gaps in the indices.
class DiagRecorder
{
public:
    struct Frame
    {
        float inL = 0.f, inR = 0.f;     // timecode input, as fed to the decoder
        float outL = 0.f, outR = 0.f;   // VST output, after the player
        float speed = 0.f;              // decoder output speed (x)
        float quality = 0.f;            // decoder quality
        float qGain = 1.f;              // qualityGain_ applied by the player
        float vGain = 1.f;              // vinylGain_ (low-speed level)
        float mGain = 1.f;              // muteGain_ (standstill mute)
        float srcSec = -1.f;            // material read position (seconds)
    };

    DiagRecorder();
    ~DiagRecorder();

    // Called from prepareToPlay (not the audio thread). Restarts the file
    // if already running. settingsText is stored in the header and sidecar.
    void start (double sampleRate, const juce::String& settingsText);
    // Called from releaseResources. Drains the ring, writes the footer.
    void stop();

    // Audio thread: lock-free, no allocation, no I/O.
    void push (const Frame* frames, int numFrames) noexcept;

    juce::String filePath() const { return filePath_; }
    std::int64_t dropped() const noexcept { return dropped_.load (std::memory_order_relaxed); }

private:
    void run();

    static constexpr std::uint64_t kCapacity = 1u << 18; // ~5.5 s at 48 kHz; the writer drains continuously
    std::vector<Frame> ring_;
    std::vector<std::uint64_t> indexRing_; // global frame index per ring slot
    std::atomic<std::uint64_t> writePos_ { 0 };  // producer (audio thread)
    std::atomic<std::uint64_t> readPos_ { 0 };   // consumer (worker thread)
    std::atomic<std::uint64_t> nextIndex_ { 0 }; // frame index of the next pushed frame
    std::atomic<std::int64_t>  dropped_ { 0 };
    std::atomic<bool> running_ { false };
    std::atomic<bool> stopRequested_ { false };
    std::thread worker_;
    juce::String filePath_;
    double sampleRate_ = 0.0;
    juce::String settings_;
};
