// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Shunichi Yamamoto

#include "DiagRecorder.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace
{
template <typename T>
void writePod (std::FILE* f, const T& v)
{
    std::fwrite (&v, sizeof (T), 1, f);
}
} // namespace

DiagRecorder::DiagRecorder()
{
    ring_.resize (size_t (kCapacity));
    indexRing_.resize (size_t (kCapacity));
}

DiagRecorder::~DiagRecorder()
{
    stop();
}

void DiagRecorder::start (double sampleRate, const juce::String& settingsText)
{
    stop();

    sampleRate_ = sampleRate;
    settings_ = settingsText;
    writePos_.store (0);
    readPos_.store (0);
    nextIndex_.store (0);
    dropped_.store (0);

    const auto dir = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
                         .getChildFile ("VinylTracerDiag");
    dir.createDirectory();
    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
    filePath_ = dir.getChildFile ("diag-" + stamp + ".vtdiag").getFullPathName();

    stopRequested_.store (false);
    running_.store (true);
    worker_ = std::thread ([this] { run(); });
}

void DiagRecorder::stop()
{
    if (! running_.exchange (false))
        return;
    stopRequested_.store (true);
    if (worker_.joinable())
        worker_.join();
}

void DiagRecorder::push (const Frame* frames, int numFrames) noexcept
{
    if (! running_.load (std::memory_order_relaxed) || numFrames <= 0)
        return;

    const auto tail = writePos_.load (std::memory_order_relaxed);
    const auto head = readPos_.load (std::memory_order_acquire);
    const auto freeSlots = kCapacity - (tail - head);
    if (std::uint64_t (numFrames) > freeSlots)
    {
        dropped_.fetch_add (numFrames, std::memory_order_relaxed);
        nextIndex_.fetch_add (std::uint64_t (numFrames), std::memory_order_relaxed);
        return;
    }
    const auto baseIndex = nextIndex_.load (std::memory_order_relaxed);
    for (int i = 0; i < numFrames; ++i)
    {
        const auto slot = size_t ((tail + std::uint64_t (i)) & (kCapacity - 1));
        ring_[slot] = frames[i];
        indexRing_[slot] = baseIndex + std::uint64_t (i);
    }
    nextIndex_.fetch_add (std::uint64_t (numFrames), std::memory_order_relaxed);
    writePos_.store (tail + std::uint64_t (numFrames), std::memory_order_release);
}

void DiagRecorder::run()
{
    std::FILE* f = std::fopen (filePath_.toRawUTF8(), "wb");
    if (f == nullptr)
        return;

    // Sidecar with the settings in plain text.
    {
        const auto sidecar = juce::File (filePath_).withFileExtension ("txt");
        sidecar.replaceWithText ("Vinyl Tracer diagnostics\nfile: " + filePath_
                                 + "\nsampleRate: " + juce::String (sampleRate_)
                                 + "\n" + settings_ + "\n");
    }

    const char magic[8] = { 'V', 'T', 'D', 'I', 'A', 'G', '1', '\0' };
    std::fwrite (magic, 1, 8, f);
    writePod (f, std::uint32_t (1));
    writePod (f, sampleRate_);
    writePod (f, std::int64_t (juce::Time::currentTimeMillis()));
    const auto settingsUtf8 = settings_.toRawUTF8();
    const auto settingsLen = std::uint32_t (std::strlen (settingsUtf8));
    writePod (f, settingsLen);
    std::fwrite (settingsUtf8, 1, settingsLen, f);

    std::vector<Frame> chunk;
    chunk.resize (8192);
    std::vector<std::uint64_t> chunkIndex;
    chunkIndex.resize (8192);

    auto drain = [&] (bool finalDrain)
    {
        for (;;)
        {
            const auto tail = writePos_.load (std::memory_order_acquire);
            const auto head = readPos_.load (std::memory_order_relaxed);
            const auto avail = tail - head;
            if (avail == 0)
                return;
            const auto n = size_t (std::min<std::uint64_t> (avail, chunk.size()));
            const auto startSlot = size_t (head & (kCapacity - 1));
            const auto first = std::min (n, size_t (kCapacity) - startSlot);
            std::memcpy (chunk.data(), &ring_[startSlot], first * sizeof (Frame));
            std::memcpy (chunkIndex.data(), &indexRing_[startSlot], first * sizeof (std::uint64_t));
            if (n > first)
            {
                std::memcpy (chunk.data() + first, &ring_[0], (n - first) * sizeof (Frame));
                std::memcpy (chunkIndex.data() + first, &indexRing_[0], (n - first) * sizeof (std::uint64_t));
            }
            // Split into runs of consecutive global indices (a producer drop
            // leaves a gap), one record per run.
            size_t runStart = 0;
            for (size_t i = 1; i <= n; ++i)
            {
                if (i == n || chunkIndex[i] != chunkIndex[i - 1] + 1)
                {
                    writePod (f, chunkIndex[runStart]);
                    writePod (f, std::uint32_t (i - runStart));
                    std::fwrite (chunk.data() + runStart, sizeof (Frame), i - runStart, f);
                    runStart = i;
                }
            }
            readPos_.store (head + n, std::memory_order_release);
            if (! finalDrain)
                return; // one chunk per pass keeps the loop responsive
        }
    };

    while (! stopRequested_.load (std::memory_order_relaxed))
    {
        drain (false);
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
    }
    drain (true);

    const char endMagic[8] = { 'V', 'T', 'E', 'N', 'D', '1', '\0', '\0' };
    std::fwrite (endMagic, 1, 8, f);
    writePod (f, std::int64_t (nextIndex_.load()));
    writePod (f, std::int64_t (dropped_.load()));
    std::fclose (f);
}
