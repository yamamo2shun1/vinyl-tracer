// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Shunichi Yamamoto

#include "PluginEditor.h"

#include <BinaryData.h>
#include <cmath>

namespace
{
// Black base with a yellow accent (DJ software style)
const juce::Colour kBg      { 0xff0a0a0b };
const juce::Colour kPanel   { 0xff161618 };
const juce::Colour kRaised  { 0xff222225 }; // buttons, boxes, slider tracks
const juce::Colour kOutline { 0xff35353a };
const juce::Colour kAccent  { 0xffffcc00 };
const juce::Colour kWarn    { 0xffff5a36 };
const juce::Colour kText    { 0xffececec };
const juce::Colour kDim     { 0xff8a8a90 };
// Input level meter zones
const juce::Colour kMeterOk  { 0xff3ddc97 };
const juce::Colour kMeterHot { 0xffff9a3d };
// Cue point colours (buttons and waveform markers); none is the accent yellow
const juce::Colour kCueColours[VinylTracerProcessor::kNumCues] {
    juce::Colour (0xffff5c5c), juce::Colour (0xff4da3ff), juce::Colour (0xff3ddc97), juce::Colour (0xffd36bff),
    juce::Colour (0xffff9a3d), juce::Colour (0xffff70b8)
};

// Waveform colours by amplitude relative to the sample's peak: kWaveSteps steps,
// interpolated between these anchors (dark blue -> green -> yellow -> red)
constexpr int kWaveSteps = 16;
const juce::Colour kWaveAnchors[] {
    juce::Colour (0xff24507a), juce::Colour (0xff2a7fa8), juce::Colour (0xff2fb3b0), juce::Colour (0xff3ddc97),
    juce::Colour (0xff9be05a), juce::Colour (0xffe8d44d), juce::Colour (0xffff9a3d), juce::Colour (0xffff4f3d)
};

juce::Colour waveColour (float a) // a: amplitude relative to the sample's peak
{
    static const auto table = []
    {
        constexpr int nA = int (std::size (kWaveAnchors));
        std::array<juce::Colour, kWaveSteps> t;
        for (int i = 0; i < kWaveSteps; ++i)
        {
            const float p = float (i) / float (kWaveSteps - 1) * float (nA - 1);
            const int   j = juce::jmin (int (p), nA - 2);
            t[size_t (i)] = kWaveAnchors[j].interpolatedWith (kWaveAnchors[j + 1], p - float (j));
        }
        return t;
    }();
    return table[size_t (juce::jlimit (0, kWaveSteps - 1, int (a * float (kWaveSteps))))];
}

// Waveform colours by brightness of the sound: the RMS frequency
// f = sr / 2pi * sqrt(mean (dx)^2 / mean x^2), a time-domain stand-in for the
// spectral centroid that needs no FFT and adds up exactly over bins. Mapped on
// a log scale from kHueLowHz (red: kick, bass) to kHueHighHz (violet: hats, noise).
constexpr float kHueLowHz = 200.f, kHueHighHz = 10000.f;
constexpr int   kHueSteps = 64;

juce::Colour brightnessColour (double meanSq, double diffSq, double sampleRate)
{
    static const auto table = []
    {
        std::array<juce::Colour, kHueSteps> t;
        for (int i = 0; i < kHueSteps; ++i)
            t[size_t (i)] = juce::Colour::fromHSV (0.75f * float (i) / float (kHueSteps - 1), 0.75f, 0.95f, 1.f);
        return t;
    }();
    if (meanSq <= 1e-12)
        return table[0];
    const double f = sampleRate / juce::MathConstants<double>::twoPi * std::sqrt (diffSq / meanSq);
    const double p = std::log (juce::jmax (1.0, f) / kHueLowHz) / std::log (double (kHueHighHz / kHueLowHz));
    return table[size_t (juce::jlimit (0, kHueSteps - 1, int (p * kHueSteps)))];
}

// Draws waveform columns into an image at the screen's physical resolution,
// which is then drawn in one go (a gradient fill per column through Graphics
// took about 45 ms per frame).
//
// A column: the min..max range dark, and in front of it a body symmetric about
// the centre line whose half height is the RMS envelope (RMS * sqrt 2, at most
// the peak; a sine's peak), glowing white towards the centre. The body follows
// the loudness, so a kick shows as a solid block even where a column holds only
// part of its slow cycle.
class ColumnPainter
{
public:
    ColumnPainter (juce::Image& img, juce::Graphics& g, juce::Rectangle<float> area)
        : scale (g.getInternalContext().getPhysicalPixelScaleFactor()), origin (area.getPosition())
    {
        const int w = juce::jmax (1, juce::roundToInt (area.getWidth() * scale));
        const int h = juce::jmax (1, juce::roundToInt (area.getHeight() * scale));
        if (! img.isValid() || img.getWidth() != w || img.getHeight() != h)
            img = juce::Image (juce::Image::ARGB, w, h, true);
        else
            img.clear (img.getBounds());
        bd = std::make_unique<juce::Image::BitmapData> (img, juce::Image::BitmapData::writeOnly);
    }

    // x, w, mid in component coordinates; lo / hi / env in component pixels
    // from the centre line (upwards positive, lo usually negative).
    void column (float x, float w, float mid, float lo, float hi, float env, juce::Colour col)
    {
        const int W = bd->width, H = bd->height;
        const int px0 = juce::jlimit (0, W, juce::roundToInt ((x - origin.x) * scale));
        const int px1 = juce::jlimit (0, W, juce::jmax (px0 + 1, juce::roundToInt ((x + w - origin.x) * scale)));
        if (px0 >= px1)
            return;
        const float m = (mid - origin.y) * scale;
        const int y0 = juce::jlimit (0, H, int (std::floor (m - hi * scale)));
        const int y1 = juce::jlimit (0, H, juce::jmax (y0 + 1, int (std::ceil (m - lo * scale))));
        const float e = env * scale;
        const bool body = e >= 0.5f;
        const int b0 = body ? juce::jlimit (0, H, int (std::floor (m - e))) : y0;
        const int b1 = body ? juce::jlimit (0, H, int (std::ceil (m + e))) : y0;
        const juce::PixelARGB dark = col.withMultipliedBrightness (0.35f).getPixelARGB();

        for (int y = juce::jmin (y0, b0); y < juce::jmax (y1, b1); ++y)
        {
            juce::PixelARGB p;
            if (y >= b0 && y < b1)
            {
                // white mix (1 - r)^3 * 0.55, r = distance from the centre / env
                const float r = juce::jmin (1.f, std::abs (float (y) + 0.5f - m) / e);
                const float q = 1.f - r;
                p = col.interpolatedWith (juce::Colours::white, q * q * q * 0.55f).getPixelARGB();
            }
            else if (y >= y0 && y < y1)
                p = dark;
            else
                continue;
            for (int xx = px0; xx < px1; ++xx)
                *reinterpret_cast<juce::PixelARGB*> (bd->getPixelPointer (xx, y)) = p;
        }
    }

private:
    float scale;
    juce::Point<float> origin;
    std::unique_ptr<juce::Image::BitmapData> bd;
};

constexpr int   kTimerHz    = 60;   // editor refresh rate
constexpr float kWaveHeight = 0.8f; // waveform height relative to its area (margin above / below)

bool sameCue (double a, double b) { return (std::isnan (a) && std::isnan (b)) || a == b; }

juce::String formatMinSec (double seconds) // m:ss
{
    const bool neg = seconds < 0;
    const int total = int (std::floor (std::abs (seconds)));
    return (neg ? "-" : "") + juce::String (total / 60) + ":" + juce::String (total % 60).paddedLeft ('0', 2);
}

juce::String formatTime (double seconds)
{
    const bool neg = seconds < 0;
    seconds = std::abs (seconds);
    const int m = int (seconds / 60.0);
    const double s = seconds - 60.0 * m;
    return (neg ? "-" : "") + juce::String (m) + ":" + juce::String (s, 3).paddedLeft ('0', 6);
}
} // namespace

//==============================================================================
void ScopeView::push (const float* xy, int numPoints)
{
    for (int i = 0; i < numPoints; ++i)
    {
        points[size_t (writePos)] = { xy[i * 2], xy[i * 2 + 1] };
        writePos = (writePos + 1) % capacity;
    }
}

void ScopeView::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour (kPanel);
    g.fillRoundedRectangle (r, 6.f);

    const auto c = r.getCentre();
    const float radius = 0.42f * juce::jmin (r.getWidth(), r.getHeight());
    g.setColour (kDim.withAlpha (0.4f));
    g.drawEllipse (c.x - radius, c.y - radius, 2 * radius, 2 * radius, 1.f);
    g.drawLine (c.x - radius, c.y, c.x + radius, c.y, 0.5f);
    g.drawLine (c.x, c.y - radius, c.x, c.y + radius, 0.5f);

    // Inside the guide circle: its edge is 1.4 x the nominal level, larger
    // points are pulled in to it. Colour by the distance from the centre
    // (16 steps).
    constexpr float kEdge = 1.4f;
    const float scale = radius / kEdge;
    for (const auto& p : points)
    {
        const float m = std::sqrt (p.x * p.x + p.y * p.y);
        const float k = m > kEdge ? kEdge / m : 1.f;
        g.setColour (waveColour (juce::jmin (m, kEdge) / kEdge));
        g.fillRect (c.x + p.x * k * scale - 0.75f, c.y - p.y * k * scale - 0.75f, 1.5f, 1.5f);
    }

    g.setColour (kDim);
    g.setFont (juce::Font (juce::FontOptions (11.f)));
    g.drawText ("L / R", r.reduced (6.f), juce::Justification::topLeft);
}

//==============================================================================
namespace
{
constexpr float kMeterFloorDb = -60.f;
constexpr float kClipDb       = -0.3f;  // at or above: clip lamp
constexpr float kHotDb        = -3.f;   // at or above: close to clipping
constexpr float kMeterFallDbS = 24.f;   // bar fall rate (dB/s)
constexpr double kHoldSeconds = 1.5;
constexpr double kClipSeconds = 2.0;
}

void LevelMeter::update (float peakL, float peakR, float nominalDb, float gateDb, double dt)
{
    const float peaks[2] { peakL, peakR };
    for (size_t ch = 0; ch < 2; ++ch)
    {
        const float db = juce::Decibels::gainToDecibels (peaks[ch], -120.f);
        levelDb[ch] = juce::jmax (db, levelDb[ch] - kMeterFallDbS * float (dt));
        if (db >= holdDb[ch]) { holdDb[ch] = db; holdAge[ch] = 0.0; }
        else if ((holdAge[ch] += dt) > kHoldSeconds) holdDb[ch] = levelDb[ch];
        clipAge[ch] = db >= kClipDb ? 0.0 : clipAge[ch] + dt;
    }
    nominal = nominalDb;
    gate = gateDb;
    repaint();
}

void LevelMeter::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour (kPanel);
    g.fillRoundedRectangle (r, 4.f);

    auto inner = r.reduced (2.f);
    auto lamps = inner.removeFromTop (6.f);
    inner.removeFromTop (2.f);
    const float colW = (inner.getWidth() - 1.f) / 2.f;
    auto yOf = [&] (float db)
    {
        const float t = juce::jlimit (0.f, 1.f, (db - kMeterFloorDb) / -kMeterFloorDb);
        return inner.getBottom() - t * inner.getHeight();
    };
    // The bar's colour tells where its top is: below the gate (too low, no
    // signal), in range, close to clipping, clipping.
    auto zoneColour = [this] (float db)
    {
        if (db >= kClipDb) return kWarn;
        if (db >= kHotDb)  return kMeterHot;
        if (db >= gate)    return kMeterOk;
        return kOutline.brighter (0.4f);
    };

    for (size_t ch = 0; ch < 2; ++ch)
    {
        const float x = inner.getX() + float (ch) * (colW + 1.f);
        // clip lamp
        g.setColour (clipAge[ch] < kClipSeconds ? kWarn : kRaised);
        g.fillRect (x, lamps.getY(), colW, lamps.getHeight());
        // track and bar
        g.setColour (kRaised);
        g.fillRect (x, inner.getY(), colW, inner.getHeight());
        const float y = yOf (levelDb[ch]);
        g.setColour (zoneColour (levelDb[ch]));
        g.fillRect (x, y, colW, inner.getBottom() - y);
        // peak hold
        if (holdDb[ch] > kMeterFloorDb)
        {
            g.setColour (zoneColour (holdDb[ch]).brighter (0.3f));
            g.fillRect (x, yOf (holdDb[ch]) - 0.5f, colW, 1.f);
        }
    }

    // scale ticks every 12 dB
    g.setColour (kBg.withAlpha (0.7f));
    for (float db = -12.f; db > kMeterFloorDb; db -= 12.f)
        g.fillRect (inner.getX(), yOf (db) - 0.5f, inner.getWidth(), 1.f);

    // gate (dim) and nominal level (accent) across both bars
    if (gate > kMeterFloorDb)
    {
        g.setColour (kDim);
        g.fillRect (r.getX(), yOf (gate) - 0.5f, r.getWidth(), 1.f);
    }
    if (nominal > kMeterFloorDb)
    {
        g.setColour (kAccent);
        g.fillRect (r.getX(), yOf (nominal) - 0.75f, r.getWidth(), 1.5f);
    }
}

//==============================================================================
void WaveView::setSample (std::shared_ptr<const vt::SampleData> s)
{
    mins.clear();
    maxs.clear();
    meanSq.clear();
    diffSq.clear();
    ovMins.clear();
    ovMaxs.clear();
    ovRms.clear();
    duration = 0.0;
    peak = 1.f;
    name = {};
    if (s == nullptr || s->levels.empty() || s->length == 0)
    {
        repaint();
        return;
    }

    // Fixed-size bins (not a fixed number for the whole sample): the view shows
    // a few seconds, so a long sample needs as much detail as a short one.
    const auto& lv = s->levels[0];
    const int64_t n = s->length;
    const size_t bins = size_t ((n + kBinFrames - 1) / kBinFrames);
    mins.assign (bins, 0.f);
    maxs.assign (bins, 0.f);
    meanSq.assign (bins, 0.f);
    diffSq.assign (bins, 0.f);
    float pk = 0.f;
    for (size_t b = 0; b < bins; ++b)
    {
        const int64_t a = int64_t (b) * kBinFrames;
        const int64_t e = juce::jmin (n, a + kBinFrames);
        float mn = 0.f, mx = 0.f;
        double sq = 0.0, dsq = 0.0;
        for (const auto& ch : lv)
        {
            float prev = ch[size_t (a > 0 ? a - 1 : 0)];
            for (int64_t i = a; i < e; ++i)
            {
                const float v = ch[size_t (i)];
                mn = juce::jmin (mn, v);
                mx = juce::jmax (mx, v);
                sq += double (v) * v;
                const float d = v - prev;
                dsq += double (d) * d;
                prev = v;
            }
        }
        const double cnt = double (juce::jmax<int64_t> (1, (e - a) * int64_t (lv.size())));
        mins[b] = mn;
        maxs[b] = mx;
        meanSq[b] = float (sq / cnt);
        diffSq[b] = float (dsq / cnt);
        pk = juce::jmax (pk, mx, -mn);
    }
    peak = pk > 1e-6f ? pk : 1.f;
    sampleRate = s->sampleRate;
    binSeconds = double (kBinFrames) / s->sampleRate;
    duration = double (n) / s->sampleRate;
    name = juce::String (s->name);
    repaint();
}

void WaveView::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour (kPanel);
    g.fillRoundedRectangle (r, 6.f);

    if (mins.empty() || duration <= 0.0)
    {
        g.setColour (kDim);
        g.setFont (juce::Font (juce::FontOptions (14.f)));
        g.drawText ("Drop an audio file here or press \"Load Sample...\"", r, juce::Justification::centred);
        return;
    }

    juce::Rectangle<float> scrollArea, overviewArea;
    layout (scrollArea, overviewArea);

    paintScroll (g, scrollArea);
    g.setColour (kBg.withAlpha (0.6f));
    g.fillRect (r.getX() + 6.f, overviewArea.getY() - 2.5f, r.getWidth() - 12.f, 1.f);
    paintOverview (g, overviewArea);

    g.setColour (kText);
    g.setFont (juce::Font (juce::FontOptions (12.f)));
    g.drawText (name, scrollArea.reduced (2.f, 0.f).withTrimmedLeft (16.f).withTrimmedRight (130.f),
                juce::Justification::topLeft);
    // playback position / total length
    g.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 13.f, juce::Font::bold)));
    g.drawText (formatMinSec (wrapped (playhead)) + " / " + formatMinSec (duration), scrollArea.reduced (2.f, 0.f),
                juce::Justification::topRight);
}

void WaveView::layout (juce::Rectangle<float>& scroll, juce::Rectangle<float>& overview) const
{
    auto inner = getLocalBounds().toFloat().reduced (6.f, 6.f);
    scroll = inner.removeFromTop (inner.getHeight() * 2.f / 3.f);
    inner.removeFromTop (4.f);
    overview = inner;
}

void WaveView::mouseDown (const juce::MouseEvent& e)
{
    // A click in the overview plays from that point of the sample.
    juce::Rectangle<float> scroll, overview;
    layout (scroll, overview);
    if (duration <= 0.0 || ! overview.contains (e.position) || onSeek == nullptr)
        return;
    onSeek (duration * double ((e.position.x - overview.getX()) / overview.getWidth()));
}

void WaveView::paintScroll (juce::Graphics& g, juce::Rectangle<float> area)
{
    const float mid  = area.getCentreY();
    const float h    = area.getHeight() * 0.5f * kWaveHeight;
    const int   cols = juce::jmax (1, int (area.getWidth()));
    const double pxSeconds = viewSeconds / double (cols);

    // Playhead in the centre; with Loop on the sample repeats.
    const double tStart = wrapped (playhead) - 0.5 * viewSeconds;
    auto xOf = [&] (double t) { return area.getX() + float ((t - tStart) / viewSeconds) * area.getWidth(); };

    // Every place a sample time appears in the view (repeated when looping).
    auto forEachX = [&] (double t, auto&& fn)
    {
        if (! loop) { fn (xOf (t)); return; }
        for (double u = t + duration * std::floor ((tStart - t) / duration); u <= tStart + viewSeconds; u += duration)
            fn (xOf (u));
    };

    {
        juce::Graphics::ScopedSaveState clip (g);
        g.reduceClipRegion (area.toNearestInt());

        // Columns sit on a grid fixed to the sample time, so a column always
        // shows the same bins while the view scrolls (no shimmering); x is
        // snapped to whole pixels so neighbouring columns touch without gaps.
        const int64_t n  = int64_t (mins.size());
        const int64_t k0 = int64_t (std::floor (tStart / pxSeconds));
        const int binsPerCol = juce::jmax (1, int (std::round (pxSeconds / binSeconds)));
        {   // the painter writes into scrollImg until it goes out of scope
            ColumnPainter painter (scrollImg, g, area);
            for (int64_t k = k0; k <= k0 + cols + 1; ++k)
            {
                double ts = double (k) * pxSeconds;
                if (loop) ts -= duration * std::floor (ts / duration);
                else if (ts < 0.0 || ts >= duration) continue;

                const int64_t b0 = int64_t (ts / binSeconds);
                float mn = 0.f, mx = 0.f;
                double sq = 0.0, dsq = 0.0;
                int cnt = 0;
                for (int j = 0; j < binsPerCol; ++j, ++cnt)
                {
                    int64_t b = b0 + j;
                    if (b >= n) { if (! loop) break; b -= n; }
                    mn = juce::jmin (mn, mins[size_t (b)]);
                    mx = juce::jmax (mx, maxs[size_t (b)]);
                    sq  += meanSq[size_t (b)];
                    dsq += diffSq[size_t (b)];
                }

                const float x0 = std::round (xOf (double (k) * pxSeconds));
                const float x1 = std::round (xOf (double (k + 1) * pxSeconds));
                const float rms = float (std::sqrt (sq / double (juce::jmax (1, cnt))));
                painter.column (x0, juce::jmax (1.f, x1 - x0), mid, mn / peak * h, mx / peak * h,
                                juce::jmin (rms * 1.414f, juce::jmax (mx, -mn)) / peak * h,
                                brightnessColour (sq, dsq, sampleRate));
            }
        }
        g.setImageResamplingQuality (juce::Graphics::lowResamplingQuality);
        g.drawImage (scrollImg, area);

        // zero axis
        g.setColour (kText.withAlpha (0.3f));
        g.fillRect (area.getX(), std::round (mid) - 0.5f, area.getWidth(), 1.f);

        // sample start
        g.setColour (kWarn);
        forEachX (0.0, [&] (float x) { g.fillRect (x - 0.5f, area.getY(), 1.f, area.getHeight()); });
    }

    // cue point markers (over the waveform)
    g.setFont (juce::Font (juce::FontOptions (10.f, juce::Font::bold)));
    for (int k = 0; k < VinylTracerProcessor::kNumCues; ++k)
    {
        const double t = cues[size_t (k)];
        if (std::isnan (t)) continue;
        forEachX (t, [&] (float x)
        {
            if (x < area.getX() || x > area.getRight()) return;
            g.setColour (kCueColours[k].withAlpha (0.85f));
            g.fillRect (x - 0.75f, area.getY(), 1.5f, area.getHeight());
            const juce::Rectangle<float> flag (x, area.getY(), 13.f, 13.f); // number at the top
            g.setColour (kCueColours[k]);
            g.fillRect (flag);
            g.setColour (kBg);
            g.drawText (juce::String (k + 1), flag, juce::Justification::centred);
        });
    }

    // playhead (fixed in the centre)
    g.setColour (juce::Colours::white);
    g.fillRect (area.getCentreX() - 1.f, area.getY(), 2.f, area.getHeight());
}

void WaveView::paintOverview (juce::Graphics& g, juce::Rectangle<float> area)
{
    const int cols = juce::jmax (1, int (area.getWidth()));
    const float colW = area.getWidth() / float (cols);
    const float mid  = area.getCentreY();
    const float h    = area.getHeight() * 0.5f * kWaveHeight;

    // one min / max / RMS per pixel column, rebuilt only when the width changes
    if (int (ovMins.size()) != cols)
    {
        const int64_t n = int64_t (mins.size());
        ovMins.assign (size_t (cols), 0.f);
        ovMaxs.assign (size_t (cols), 0.f);
        ovRms.assign (size_t (cols), 0.f);
        ovCol.assign (size_t (cols), juce::Colour());
        ovRmsMax = 0.f;
        for (int c = 0; c < cols; ++c)
        {
            const int64_t b0 = n * c / cols;
            const int64_t b1 = juce::jmax (b0 + 1, n * (c + 1) / cols);
            float mn = 0.f, mx = 0.f;
            double sq = 0.0, dsq = 0.0;
            int64_t cnt = 0;
            for (int64_t b = b0; b < b1 && b < n; ++b, ++cnt)
            {
                mn = juce::jmin (mn, mins[size_t (b)]);
                mx = juce::jmax (mx, maxs[size_t (b)]);
                sq  += meanSq[size_t (b)];
                dsq += diffSq[size_t (b)];
            }
            ovMins[size_t (c)] = mn;
            ovMaxs[size_t (c)] = mx;
            ovRms[size_t (c)]  = float (std::sqrt (sq / double (juce::jmax<int64_t> (1, cnt))));
            ovCol[size_t (c)]  = brightnessColour (sq, dsq, sampleRate);
            ovRmsMax = juce::jmax (ovRmsMax, ovRms[size_t (c)]);
        }
        if (ovRmsMax <= 1e-9f) ovRmsMax = 1.f;
    }

    auto xOf = [&] (double t) { return area.getX() + area.getWidth() * float (t / duration); };

    // the part shown in the scrolling view
    {
        const double t = wrapped (playhead);
        const float x0 = xOf (t - 0.5 * viewSeconds), x1 = xOf (t + 0.5 * viewSeconds);
        juce::Graphics::ScopedSaveState clip (g);
        g.reduceClipRegion (area.toNearestInt());
        g.setColour (kText.withAlpha (0.08f));
        g.fillRect (juce::Rectangle<float>::leftTopRightBottom (x0, area.getY(), x1, area.getBottom()));
    }

    // A pixel column of a long sample spans a lot of audio, so its peak is
    // nearly always the maximum. Drawn like the scrolling view.
    {
        ColumnPainter painter (ovImg, g, area);
        for (int c = 0; c < cols; ++c)
        {
            const float mn = ovMins[size_t (c)], mx = ovMaxs[size_t (c)];
            const float rms = ovRms[size_t (c)];
            painter.column (area.getX() + float (c) * colW, colW, mid, mn / peak * h, mx / peak * h,
                            juce::jmin (rms * 1.414f, juce::jmax (mx, -mn)) / peak * h, ovCol[size_t (c)]);
        }
    }
    g.setImageResamplingQuality (juce::Graphics::lowResamplingQuality);
    g.drawImage (ovImg, area);

    // cue points
    for (int k = 0; k < VinylTracerProcessor::kNumCues; ++k)
    {
        const double t = cues[size_t (k)];
        if (std::isnan (t)) continue;
        g.setColour (kCueColours[k]);
        g.fillRect (xOf (juce::jlimit (0.0, duration, t)) - 0.75f, area.getY(), 1.5f, area.getHeight());
    }

    // playhead
    const double t = wrapped (playhead);
    if (t >= 0.0 && t <= duration)
    {
        g.setColour (juce::Colours::white);
        g.fillRect (xOf (t) - 1.f, area.getY(), 2.f, area.getHeight());
    }
}

//==============================================================================
namespace
{
constexpr int   kEditorW     = 780;
constexpr int   kEditorH     = 434;  // without the diagnostics strip
constexpr int   kDiagH       = 156;  // diagnostics strip (+ 6 px gap)
constexpr float kDiagGutter  = 112.f; // lane names and values at the left, then the guide labels
// speed lane: compressed scale, +-4x at the edges, 0.05x still visible
constexpr float kSpeedKnee   = 0.05f, kSpeedEdge = 4.f;
// lock error lane: log scale
constexpr float kErrLow      = 0.002f, kErrHigh = 0.2f;
// centre offset lane: linear
constexpr float kOffsetHigh  = 1.5f;
} // namespace

void DiagView::push (const VinylTracerProcessor::DiagFrame* frames, int n)
{
    for (int i = 0; i < n; ++i)
        hist[size_t (total++ % capacity)] = frames[i];
}

void DiagView::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour (kPanel);
    g.fillRoundedRectangle (r, 6.f);

    auto inner = r.reduced (6.f, 4.f);
    const float laneGap = 4.f;
    const float laneH = (inner.getHeight() - 2.f * laneGap) / 3.f;
    juce::Rectangle<float> lanes[3];
    for (int k = 0; k < 3; ++k)
    {
        lanes[k] = inner.removeFromTop (laneH);
        inner.removeFromTop (laneGap);
    }
    auto plot = [&] (int k) { return lanes[k].withTrimmedLeft (kDiagGutter); };

    const int cols = juce::jmax (1, int (plot (0).getWidth()));
    const double fpp = spanSeconds * 1000.0 / double (cols); // frames per pixel column
    const int64_t oldest = juce::jmax<int64_t> (0, total - capacity);

    // y of a value in each lane (0..1 from the bottom, speed -1..1 about the middle)
    auto speedPos = [] (float v)
    {
        const float a = std::log1p (std::abs (v) / kSpeedKnee) / std::log1p (kSpeedEdge / kSpeedKnee);
        return juce::jlimit (-1.f, 1.f, v < 0.f ? -a : a);
    };
    auto errPos = [] (float e)
    {
        return juce::jlimit (0.f, 1.f, std::log (juce::jmax (e, 1e-6f) / kErrLow) / std::log (kErrHigh / kErrLow));
    };
    auto offPos = [] (float o) { return juce::jlimit (0.f, 1.f, o / kOffsetHigh); };
    auto levelColour = [] (float x, float ok, float warn) { return x < ok ? kMeterOk : x < warn ? kAccent : kWarn; };

    // guide lines with labels (in the gutter)
    g.setFont (juce::Font (juce::FontOptions (10.f)));
    auto guide = [&] (int k, float y, const juce::String& label)
    {
        const auto p = plot (k);
        g.setColour (kOutline);
        g.fillRect (p.getX(), y - 0.5f, p.getWidth(), 1.f);
        g.setColour (kDim);
        g.drawText (label, juce::Rectangle<float> (p.getX() - 34.f, y - 6.f, 30.f, 12.f), juce::Justification::centredRight);
    };
    {
        const auto p = plot (0);
        const float mid = p.getCentreY(), h = p.getHeight() * 0.5f;
        guide (0, mid - speedPos (1.f) * h, "+1x");
        guide (0, mid, "0");
        guide (0, mid - speedPos (-1.f) * h, "-1x");
    }
    {
        const auto p = plot (1);
        guide (1, p.getBottom() - errPos (0.02f) * p.getHeight(), "0.02");
        guide (1, p.getBottom() - errPos (0.05f) * p.getHeight(), "0.05");
    }
    {
        const auto p = plot (2);
        guide (2, p.getBottom() - offPos (1.f) * p.getHeight(), "1.0");
        guide (2, p.getBottom() - offPos (0.5f) * p.getHeight(), "0.5");
    }

    // columns, newest at the right
    for (int c = 0; c < cols; ++c)
    {
        const double f1 = double (total) - double (cols - 1 - c) * fpp;
        int64_t i0 = int64_t (std::floor (f1 - fpp)), i1 = int64_t (std::floor (f1));
        if (i1 <= i0) i1 = i0 + 1;
        i0 = juce::jmax (i0, oldest);
        if (i1 <= i0 || i1 > total) continue;

        float vMin = 1e9f, vMax = -1e9f, err = 0.f, off = 0.f, open = 0.f;
        for (int64_t i = i0; i < i1; ++i)
        {
            const auto& f = hist[size_t (i % capacity)];
            vMin = juce::jmin (vMin, f.vMin);
            vMax = juce::jmax (vMax, f.vMax);
            err  = juce::jmax (err, f.lockErr);
            off  = juce::jmax (off, f.offset);
            open += f.open;
        }
        open /= float (i1 - i0);

        const float x = plot (0).getX() + float (c);
        if (open < 0.5f)
        {
            // no carrier (gate closed): a faint band across the lanes
            g.setColour (kOutline.withAlpha (0.35f));
            for (int k = 0; k < 3; ++k)
                g.fillRect (x, plot (k).getY(), 1.f, plot (k).getHeight());
            continue;
        }
        {   // speed range in this column (thick when it jitters)
            const auto p = plot (0);
            const float mid = p.getCentreY(), h = p.getHeight() * 0.5f;
            const float y0 = mid - speedPos (vMax) * h, y1 = mid - speedPos (vMin) * h;
            g.setColour (kText.withAlpha (0.85f));
            g.fillRect (x, y0, 1.f, juce::jmax (1.f, y1 - y0));
        }
        {
            const auto p = plot (1);
            const float y = p.getBottom() - errPos (err) * p.getHeight();
            // clean playback stays below ~0.02; from 0.05 the player turns the level down
            g.setColour (levelColour (err, 0.02f, 0.05f));
            g.fillRect (x, y, 1.f, juce::jmax (1.f, p.getBottom() - y));
        }
        {
            const auto p = plot (2);
            const float y = p.getBottom() - offPos (off) * p.getHeight();
            // Below ~0.3x the carrier itself gets through the centre's low-pass,
            // so the offset does not mean a shaken stylus there: drawn grey.
            const bool slow = juce::jmax (std::abs (vMin), std::abs (vMax)) < 0.3f;
            g.setColour (slow ? kOutline.brighter (0.3f) : levelColour (off, 0.3f, 0.7f));
            g.fillRect (x, y, 1.f, juce::jmax (1.f, p.getBottom() - y));
        }
    }

    // lane names and the latest values
    const auto* last = total > 0 ? &hist[size_t ((total - 1) % capacity)] : nullptr;
    const bool on = last != nullptr && last->open >= 0.5f;
    const juce::String values[3] {
        on ? juce::String (0.5f * (last->vMin + last->vMax), 2) + "x" : juce::String ("--"),
        on ? juce::String (last->lockErr, 3) : juce::String ("--"),
        on ? juce::String (last->offset, 2) : juce::String ("--")
    };
    const char* names[3] { "speed", "lock error", "centre offset" };
    for (int k = 0; k < 3; ++k)
    {
        auto gtr = lanes[k].withWidth (kDiagGutter - 38.f);
        g.setColour (kText);
        g.setFont (juce::Font (juce::FontOptions (11.f)));
        g.drawText (names[k], gtr.removeFromTop (14.f), juce::Justification::topLeft);
        g.setColour (kAccent);
        g.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 11.f, juce::Font::plain)));
        g.drawText (values[k], gtr.removeFromTop (14.f), juce::Justification::topLeft);
    }
}

//==============================================================================
VinylTracerEditor::VinylTracerEditor (VinylTracerProcessor& p)
    : AudioProcessorEditor (&p), proc (p)
{
    setLookAndFeel (&lnf.get());
    // JUCE resolves the default font through the *default* look-and-feel, so
    // ours (with JetBrains Mono as the default face) becomes the default while
    // any editor is open. The typeface cache may hold a face resolved before.
    if (openEditors++ == 0)
    {
        juce::LookAndFeel::setDefaultLookAndFeel (&lnf.get());
        juce::Typeface::clearTypefaceCache();
    }
    logo =juce::Drawable::createFromImageData (VinylTracerData::vinyltracermarkdark_svg,
                                                size_t (VinylTracerData::vinyltracermarkdark_svgSize));
    nameTypeface = juce::Typeface::createSystemTypefaceFor (VinylTracerData::SpaceGroteskSemiBold_ttf,
                                                            size_t (VinylTracerData::SpaceGroteskSemiBold_ttfSize));
    auto& vts = proc.apvts;

    auto setupLabel = [this] (juce::Label& l, const juce::String& text)
    {
        l.setText (text, juce::dontSendNotification);
        l.setColour (juce::Label::textColourId, kText);
        l.setFont (juce::Font (juce::FontOptions (12.f)));
        addAndMakeVisible (l);
    };

    addAndMakeVisible (loadButton);
    loadButton.onClick = [this] { openChooser(); };

    diagButton.setToggleState (proc.getShowDiagnostics(), juce::dontSendNotification);
    diagButton.setTooltip ("Show the last seconds of the decoded speed, the tracker's lock error\n"
                           "(clean carrier ~0.005; above 0.05 the level is turned down) and the\n"
                           "centre offset of the L/R path (1.0 = the path passes the origin)");
    diagButton.onClick = [this]
    {
        proc.setShowDiagnostics (diagButton.getToggleState());
        updateDiagnosticsVisibility();
    };
    addAndMakeVisible (diagButton);
    addChildComponent (diag);
#if JUCE_MAC
    const juce::String storeKey = "Cmd", deleteKey = "Option";
#else
    const juce::String storeKey = "Ctrl", deleteKey = "Alt";
#endif
    for (int k = 0; k < VinylTracerProcessor::kNumCues; ++k)
    {
        auto& b = cueButtons[size_t (k)];
        b.setButtonText (juce::String (k + 1)); // the "Cue" label stands before the buttons
        b.setTooltip ("Click: play from cue " + juce::String (k + 1) + "\n"
                      + storeKey + "+click: store the current position\n"
                      + deleteKey + "+click: delete");
        b.onClick = [this, k] { cueClicked (k); };
        addAndMakeVisible (b);
        shownCues[size_t (k)] = 0.0; // differs from any stored state -> first update draws it
    }
    updateCueButtons();
    setupLabel (cueLabel, "Cue");
    cueHelpButton.setTooltip ("How to use cue points, and where they are saved");
    cueHelpButton.onClick = [this] { showCueHelp(); };
    addAndMakeVisible (cueHelpButton);

    setupLabel (timecodeLabel, "Timecode");
    setupLabel (modeLabel, "Mode");
    setupLabel (rpmLabel, "RPM");
    setupLabel (thresholdLabel, "Threshold (dB)");
    setupLabel (gainLabel, "Output (dB)");

    fillChoices (timecodeBox, vts.getParameter ("timecode"));
    fillChoices (modeBox, vts.getParameter ("mode"));
    fillChoices (rpmBox, vts.getParameter ("rpm"));
    for (auto* b : { &timecodeBox, &modeBox, &rpmBox }) addAndMakeVisible (*b);

    for (auto* s : { &thresholdSlider, &gainSlider })
    {
        s->setSliderStyle (juce::Slider::LinearHorizontal);
        s->setTextBoxStyle (juce::Slider::TextBoxRight, false, 56, 20);
        addAndMakeVisible (*s);
    }
    addAndMakeVisible (thruButton);
    addAndMakeVisible (loopButton);

    setupLabel (viewLabel, "Wave view");
    for (int s : VinylTracerProcessor::kWaveViewChoices)
        viewBox.addItem (juce::String (s) + " s", s); // item id = seconds
    shownViewSeconds = proc.getWaveViewSeconds();
    viewBox.setSelectedId (shownViewSeconds, juce::dontSendNotification);
    viewBox.onChange = [this]
    {
        proc.setWaveViewSeconds (viewBox.getSelectedId());
        shownViewSeconds = proc.getWaveViewSeconds();
    };
    addAndMakeVisible (viewBox);
    wave.setViewSeconds (double (proc.getWaveViewSeconds()));
    wave.onSeek = [this] (double seconds) { proc.jumpTo (seconds); };

    timecodeAtt  = std::make_unique<ComboAttachment>  (vts, "timecode", timecodeBox);
    modeAtt      = std::make_unique<ComboAttachment>  (vts, "mode", modeBox);
    rpmAtt       = std::make_unique<ComboAttachment>  (vts, "rpm", rpmBox);
    thresholdAtt = std::make_unique<SliderAttachment> (vts, "threshold", thresholdSlider);
    gainAtt      = std::make_unique<SliderAttachment> (vts, "gain", gainSlider);
    thruAtt      = std::make_unique<ButtonAttachment> (vts, "thru", thruButton);
    loopAtt      = std::make_unique<ButtonAttachment> (vts, "loop", loopButton);

    statusLabel.setColour (juce::Label::textColourId, kText);
    levelLabel.setColour (juce::Label::textColourId, kDim);
    statusLabel.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 13.f, juce::Font::plain)));
    levelLabel.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 12.f, juce::Font::plain)));
    addAndMakeVisible (statusLabel);
    addAndMakeVisible (levelLabel);

    addAndMakeVisible (scope);
    addAndMakeVisible (meter);
    addAndMakeVisible (wave);

    // drop diagnostics collected while the editor was closed
    while (proc.readDiagnostics (diagBuf.data(), int (diagBuf.size())) > 0) {}
    updateDiagnosticsVisibility(); // sets the size
    startTimerHz (kTimerHz); // smooth scrolling of the waveform
}

VinylTracerEditor::~VinylTracerEditor()
{
    stopTimer();
    setLookAndFeel (nullptr);
    if (--openEditors == 0)
    {
        juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
        juce::Typeface::clearTypefaceCache();
    }
}

//==============================================================================
void VtLookAndFeel::drawCallOutBoxBackground (juce::CallOutBox&, juce::Graphics& g, const juce::Path& path, juce::Image&)
{
    g.setColour (kPanel);
    g.fillPath (path);
    g.setColour (kOutline);
    g.strokePath (path, juce::PathStrokeType (1.5f));
}

juce::Typeface::Ptr VtLookAndFeel::getTypefaceForFont (const juce::Font& font)
{
    const auto name = font.getTypefaceName();
    if (name == juce::Font::getDefaultSansSerifFontName() || name == juce::Font::getDefaultMonospacedFontName())
        if (auto& t = font.isBold() ? bold : regular; t != nullptr)
            return t;

    return juce::LookAndFeel_V4::getTypefaceForFont (font);
}

VtLookAndFeel::VtLookAndFeel()
    : juce::LookAndFeel_V4 ({ kBg, kRaised, kPanel, kOutline, kText, kAccent, kBg, kAccent, kText })
{
    // Text that would use the system sans-serif (Verdana on Windows) or
    // monospaced font (Consolas) uses the embedded JetBrains Mono instead, the
    // same on every system (see getTypefaceForFont).
    regular = juce::Typeface::createSystemTypefaceFor (VinylTracerData::JetBrainsMonoRegular_ttf,
                                                       size_t (VinylTracerData::JetBrainsMonoRegular_ttfSize));
    bold    = juce::Typeface::createSystemTypefaceFor (VinylTracerData::JetBrainsMonoBold_ttf,
                                                       size_t (VinylTracerData::JetBrainsMonoBold_ttfSize));
    setDefaultSansSerifTypeface (regular);

    setColour (juce::ResizableWindow::backgroundColourId, kBg);

    setColour (juce::TextButton::buttonColourId,   kRaised);
    setColour (juce::TextButton::buttonOnColourId, kAccent);
    setColour (juce::TextButton::textColourOffId,  kText);
    setColour (juce::TextButton::textColourOnId,   kBg);

    setColour (juce::ComboBox::backgroundColourId,     kRaised);
    setColour (juce::ComboBox::outlineColourId,        kOutline);
    setColour (juce::ComboBox::textColourId,           kText);
    setColour (juce::ComboBox::arrowColourId,          kAccent);
    setColour (juce::ComboBox::focusedOutlineColourId, kAccent);

    setColour (juce::PopupMenu::backgroundColourId,            kPanel);
    setColour (juce::PopupMenu::textColourId,                  kText);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, kAccent);
    setColour (juce::PopupMenu::highlightedTextColourId,       kBg);

    setColour (juce::Slider::backgroundColourId,        kRaised);
    setColour (juce::Slider::trackColourId,             kAccent);
    setColour (juce::Slider::thumbColourId,             kAccent);
    setColour (juce::Slider::textBoxTextColourId,       kText);
    setColour (juce::Slider::textBoxBackgroundColourId, kPanel);
    setColour (juce::Slider::textBoxOutlineColourId,    kOutline);
    setColour (juce::Slider::textBoxHighlightColourId,  kAccent.withAlpha (0.4f));

    setColour (juce::ToggleButton::textColourId,         kText);
    setColour (juce::ToggleButton::tickColourId,         kAccent);
    setColour (juce::ToggleButton::tickDisabledColourId, kOutline);

    setColour (juce::Label::textColourId, kText);
    setColour (juce::TooltipWindow::backgroundColourId, kPanel);
    setColour (juce::TooltipWindow::textColourId,       kText);
    setColour (juce::TooltipWindow::outlineColourId,    kOutline);
}

void VinylTracerEditor::fillChoices (juce::ComboBox& box, juce::RangedAudioParameter* param)
{
    if (auto* c = dynamic_cast<juce::AudioParameterChoice*> (param))
        box.addItemList (c->choices, 1);
}

void VinylTracerEditor::paint (juce::Graphics& g)
{
    g.fillAll (kBg);
    // Logo at the top right with the version right-aligned below it, and the
    // plugin name (Space Grotesk SemiBold) to the left of the logo.
    // The logo is a vector (SVG): change logoH to resize it, it stays sharp.
    const float right = float (getWidth() - 14);
    constexpr float logoH = 36.f, logoTop = 6.f, nameH = 23.f, nameGap = 8.f;
    float logoLeft = right;
    if (logo != nullptr)
    {
        const auto bounds = logo->getDrawableBounds();
        const float logoW = bounds.getHeight() > 0.f ? logoH * bounds.getWidth() / bounds.getHeight() : logoH;
        logoLeft = right - logoW;
        logo->drawWithin (g, juce::Rectangle<float> (logoLeft, logoTop, logoW, logoH),
                          juce::RectanglePlacement::centred, 1.f);
    }
    g.setColour (kText);
    g.setFont (nameTypeface != nullptr ? juce::Font (juce::FontOptions (nameTypeface).withHeight (nameH))
                                       : juce::Font (juce::FontOptions (nameH, juce::Font::bold)));
    g.drawText ("Vinyl Tracer", juce::Rectangle<float> (logoLeft - nameGap - 300.f, logoTop, 300.f, logoH),
                juce::Justification::centredRight);
    g.setColour (kDim);
    g.setFont (juce::Font (juce::FontOptions (11.f)));
    // Version from CMake (project VERSION), so a replaced build is recognisable.
#if VT_DIAG_BUILD
    g.drawText ("DIAG build - capturing to Documents/VinylTracerDiag",
                juce::Rectangle<float> (14.f, logoTop + logoH, 420.f, 14.f),
                juce::Justification::centredLeft);
#endif
    g.drawText ("v" JucePlugin_VersionString,
                juce::Rectangle<float> (right - 300.f, logoTop + logoH, 300.f, 14.f),
                juce::Justification::centredRight);
}

void VinylTracerEditor::resized()
{
    auto r = getLocalBounds().reduced (14);
    r.removeFromTop (4); // the name / version sit at the right of the first row

    auto top = r.removeFromTop (28);
    loadButton.setBounds (top.removeFromLeft (130));
    top.removeFromLeft (12);
    diagButton.setBounds (top.removeFromLeft (120));

    r.removeFromTop (10);
    auto row = r.removeFromTop (44);
    auto col = [&row] (int w) { auto c = row.removeFromLeft (w); row.removeFromLeft (10); return c; };
    {
        auto c = col (170); timecodeLabel.setBounds (c.removeFromTop (18)); timecodeBox.setBounds (c.removeFromTop (24));
    }
    {
        auto c = col (110); modeLabel.setBounds (c.removeFromTop (18)); modeBox.setBounds (c.removeFromTop (24));
    }
    {
        auto c = col (80); rpmLabel.setBounds (c.removeFromTop (18)); rpmBox.setBounds (c.removeFromTop (24));
    }
    int cueLeft = 0, cueRight = 0; // the cue buttons go under the Threshold and Output sliders
    {
        auto c = col (170); thresholdLabel.setBounds (c.removeFromTop (18)); thresholdSlider.setBounds (c.removeFromTop (24));
        cueLeft = c.getX();
    }
    {
        auto c = col (150); gainLabel.setBounds (c.removeFromTop (18)); gainSlider.setBounds (c.removeFromTop (24));
        cueRight = c.getRight();
    }

    r.removeFromTop (6);
    auto toggles = r.removeFromTop (24);
    {
        auto cues = toggles.withLeft (cueLeft).withRight (cueRight);
        cueLabel.setBounds (cues.removeFromLeft (32));
        cueHelpButton.setBounds (cues.removeFromLeft (24));
        cues.removeFromLeft (8);
        const int gap = 4, n = VinylTracerProcessor::kNumCues;
        const int w = (cues.getWidth() - gap * (n - 1)) / n;
        for (auto& b : cueButtons)
        {
            b.setBounds (cues.removeFromLeft (w));
            cues.removeFromLeft (gap);
        }
    }
    thruButton.setBounds (toggles.removeFromLeft (140));
    loopButton.setBounds (toggles.removeFromLeft (80));
    // the Wave view box lines up with the RPM box above it, its label just before it
    viewBox.setBounds (toggles.withLeft (rpmBox.getX()).withWidth (rpmBox.getWidth()));
    viewLabel.setBounds (toggles.withRight (viewBox.getX()).withLeft (viewBox.getX() - 70));

    r.removeFromTop (10);
    auto bottom = r;
    // the level and status text at the bottom, the diagnostics strip (when
    // shown) above them across the full width, the L / R scope level with the
    // waveform above that
    auto texts = bottom.removeFromBottom (48);
    bottom.removeFromBottom (6);
    if (diag.isVisible())
    {
        diag.setBounds (bottom.removeFromBottom (kDiagH));
        bottom.removeFromBottom (6);
    }
    auto left = bottom.removeFromLeft (220);
    meter.setBounds (left.removeFromLeft (14)); // input level, left of the L / R scope
    left.removeFromLeft (6);
    scope.setBounds (left);
    bottom.removeFromLeft (12);
    wave.setBounds (bottom);

    levelLabel.setBounds (texts.removeFromLeft (220).removeFromTop (40));
    texts.removeFromLeft (12);
    statusLabel.setBounds (texts);
}

void VinylTracerEditor::timerCallback()
{
    const int n = proc.readScope (scopeBuf.data(), int (scopeBuf.size() / 2));
    if (n > 0)
    {
        scope.push (scopeBuf.data(), n);
        scope.repaint();
    }

    auto s = proc.getSampleForUI();
    if (s.get() != shownSample)
    {
        shownSample = s.get();
        wave.setSample (s); // the waveform shows the sample's name
    }

    updateCueButtons(); // also picks up cue points restored with a Live set

    const auto st = proc.getStatus();
    meter.update (proc.takeInputPeak (0), proc.takeInputPeak (1), st.refDb, st.gateDb, 1.0 / kTimerHz);
    wave.setLoop (loopButton.getToggleState());
    {
        const int span = proc.getWaveViewSeconds();
        wave.setViewSeconds (double (span));
        // Follow the processor only when its value changed elsewhere (a restored
        // state). The box notifies onChange asynchronously; comparing with the
        // box itself here reset a fresh selection before onChange had run.
        if (span != shownViewSeconds)
        {
            shownViewSeconds = span;
            viewBox.setSelectedId (span, juce::dontSendNotification);
        }
    }
    wave.setPlayhead (st.sampleSeconds);

    // diagnostics (always drained; drawn when shown)
    if (proc.getShowDiagnostics() != diag.isVisible())
        updateDiagnosticsVisibility(); // changed by a restored state
    for (int k; (k = proc.readDiagnostics (diagBuf.data(), int (diagBuf.size()))) > 0;)
        if (diag.isVisible())
            diag.push (diagBuf.data(), k);
    if (diag.isVisible())
    {
        diag.setSpanSeconds (double (proc.getWaveViewSeconds()));
        diag.repaint();
    }

    auto flag = [] (bool b, const char* on, const char* off) { return juce::String (b ? on : off); };
    juce::String line1 = flag (st.signal, "SIGNAL ok ", "SIGNAL -- ")
                       + "| " + flag (st.bitLock, "CODE ok ", "CODE -- ")
                       + "| " + flag (st.anchored, "ABS ok ", "ABS -- ")
                       + "| speed " + juce::String (st.speed, 3) + "x";
    juce::String line2 = "record " + formatTime (st.recordSeconds)
                       + "   sample " + formatTime (st.sampleSeconds)
                       + "   corrections " + juce::String (st.reanchors);
    statusLabel.setText (line1 + "\n" + line2, juce::dontSendNotification);
    statusLabel.setColour (juce::Label::textColourId, st.signal ? kText : kWarn);

    levelLabel.setText ("input " + juce::String (st.levelDb, 1) + " dBFS\nnominal " + juce::String (st.refDb, 1)
                            + " dBFS  cfg " + juce::String (st.config),
                        juce::dontSendNotification);
}

void VinylTracerEditor::updateDiagnosticsVisibility()
{
    const bool on = proc.getShowDiagnostics();
    diagButton.setToggleState (on, juce::dontSendNotification);
    diag.setVisible (on);
    // the strip adds to the window's height, the other views keep their size
    setSize (kEditorW, kEditorH + (on ? kDiagH + 6 : 0));
    resized(); // also when the size did not change
}

namespace
{
// Contents of the "?" call-out next to the cue buttons: how to use them and
// where cues.json is, with a button that shows it in Explorer / Finder.
class CueHelp : public juce::Component
{
public:
    CueHelp()
    {
       #if JUCE_MAC
        const juce::String storeKey = "Cmd", deleteKey = "Option", reveal = "Show in Finder";
       #else
        const juce::String storeKey = "Ctrl", deleteKey = "Alt", reveal = "Show in Explorer";
       #endif
        const auto file = VinylTracerProcessor::cueLibraryFile();

        text.setMultiLine (true);
        text.setReadOnly (true);
        text.setCaretVisible (false);
        text.setScrollbarsShown (false);
        text.setFont (juce::Font (juce::FontOptions (12.f)));
        text.setColour (juce::TextEditor::backgroundColourId, juce::Colours::transparentBlack);
        text.setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
        text.setColour (juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);
        text.setColour (juce::TextEditor::textColourId, kText);
        text.setText ("CUE POINTS\n"
                      "  Click         : play from the cue\n"
                      "  " + (storeKey + "+click").paddedRight (' ', 14) + ": store the current position\n"
                      "  " + (deleteKey + "+click").paddedRight (' ', 14) + ": delete the cue\n"
                      "  MIDI          : map the parameters Cue 1-6 to\n"
                      "                  controller buttons in your DAW\n"
                      "\n"
                      "SAVED IN\n"
                      "  " + file.getFullPathName() + "\n"
                      "  per sample, found by its audio, so the cues stay with\n"
                      "  a file that is moved or renamed",
                      false);
        addAndMakeVisible (text);

        revealButton.setButtonText (reveal);
        revealButton.onClick = [file]
        {
            if (file.existsAsFile())
                file.revealToUser();
            else
            {
                // nothing stored yet: open the folder
                const auto dir = file.getParentDirectory();
                dir.createDirectory();
                dir.startAsProcess();
            }
        };
        addAndMakeVisible (revealButton);

        const auto font = juce::Font (juce::FontOptions (12.f));
        int w = 0;
        for (const auto& line : juce::StringArray::fromLines (text.getText()))
            w = juce::jmax (w, juce::roundToInt (juce::GlyphArrangement::getStringWidth (font, line)));
        setSize (juce::jlimit (380, 760, w + 24), 11 * 16 + 48);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (6);
        revealButton.setBounds (r.removeFromBottom (26).removeFromLeft (160));
        r.removeFromBottom (6);
        text.setBounds (r);
    }

private:
    juce::TextEditor text;
    juce::TextButton revealButton;
};
} // namespace

void VinylTracerEditor::showCueHelp()
{
    // inside the editor (a desktop window can end up behind the host's plugin window)
    juce::CallOutBox::launchAsynchronously (std::make_unique<CueHelp>(), cueHelpButton.getBounds(), this);
}

void VinylTracerEditor::cueClicked (int index)
{
    // Ctrl (Cmd on macOS) + click stores / overwrites, Alt (Option) + click
    // deletes, a plain click plays from the cue (nothing if it is empty).
    const auto mods = juce::ModifierKeys::getCurrentModifiers();
    if (mods.isAltDown())          proc.clearCue (index);
    else if (mods.isCommandDown()) proc.storeCue (index);
    else                           proc.triggerCue (index); // through the parameter, so Live's Configure picks it up
    updateCueButtons();
}

void VinylTracerEditor::updateCueButtons()
{
    std::array<double, VinylTracerProcessor::kNumCues> now {};
    bool changed = false;
    for (int k = 0; k < VinylTracerProcessor::kNumCues; ++k)
    {
        now[size_t (k)] = proc.getCue (k);
        changed |= ! sameCue (now[size_t (k)], shownCues[size_t (k)]);
    }
    if (! changed)
        return;
    shownCues = now;
    for (int k = 0; k < VinylTracerProcessor::kNumCues; ++k)
    {
        auto& b = cueButtons[size_t (k)];
        const bool set = ! std::isnan (now[size_t (k)]);
        b.setColour (juce::TextButton::buttonColourId, set ? kCueColours[k].withAlpha (0.75f) : kRaised);
        b.setColour (juce::TextButton::textColourOffId, set ? kBg : kDim);
    }
    wave.setCues (now);
    wave.repaint();
}

void VinylTracerEditor::openChooser()
{
    chooser = std::make_unique<juce::FileChooser> ("Load sample", juce::File(),
                                                   "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc)
                          {
                              const auto f = fc.getResult();
                              if (f.existsAsFile())
                                  loadFile (f);
                          });
}

void VinylTracerEditor::loadFile (const juce::File& f)
{
    juce::String err;
    if (! proc.loadSample (f, err))
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Vinyl Tracer", err);
}

bool VinylTracerEditor::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& f : files)
        if (f.endsWithIgnoreCase (".wav") || f.endsWithIgnoreCase (".aif") || f.endsWithIgnoreCase (".aiff")
            || f.endsWithIgnoreCase (".flac") || f.endsWithIgnoreCase (".mp3") || f.endsWithIgnoreCase (".ogg"))
            return true;
    return false;
}

void VinylTracerEditor::filesDropped (const juce::StringArray& files, int, int)
{
    if (! files.isEmpty())
        loadFile (juce::File (files[0]));
}
