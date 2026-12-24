// --beat-selftest: drives the tempo tracker with material whose tempo and beat
// positions are known, and checks what comes back.
//
// Worth having for the same reason --library-selftest is: the tracker is pure
// signal processing, so it can be checked without a window, a GPU or any music,
// and a wrong answer here is far easier to read than a preset switching half a
// beat late on screen.
//
// The onset model is deliberately crude -- a click lands in whichever frame
// interval contains it -- because that is what the engine's spectral flux
// reduces to for a percussive hit.  What these tests are really checking is the
// estimator, not the onset detector: the period, the phase, the frame-rate
// independence, and the refusal to report a tempo when there is not one.

#include "beat_selftest.h"
#include "beat_tracker.h"

#include <math.h>
#include <vector>

// Provided by main.cpp.
void OpenDiagnosticOutput();
void Out(const wchar_t* fmt, ...);

namespace {

int s_failures = 0;

void Check(bool ok, const wchar_t* what)
{
    if (!ok)
    {
        s_failures++;
        Out(L"  FAILED: %s\r\n", what);
    }
}

// A deterministic uniform generator, so a run that fails fails the same way
// next time.
unsigned int s_rng = 12345;
float s_floor = 0.5f;
float Rand01()
{
    s_rng = s_rng * 1664525u + 1013904223u;
    return (float)((s_rng >> 8) & 0xFFFF) / 65535.0f;
}

struct Pattern
{
    double bpm;
    float  accent[4];      // relative strength of each beat in the bar
    int    subdiv;         // onsets per beat; 2 adds eighths
    float  subAmp;         // strength of those in-between onsets
    float  noise;          // uniform noise added to every frame's onset
    double jitter;         // seconds of random timing slop per onset
    float  floorAmp;       // a wandering floor under everything, as real music has
};

Pattern Plain(double bpm)
{
    Pattern p = { bpm, { 1.0f, 1.0f, 1.0f, 1.0f }, 1, 0.0f, 0.0f, 0.0, 0.0f };
    return p;
}

// Every onset the pattern produces from t=0 onwards, so a prediction can be
// compared against the truth rather than against another estimate.
struct Truth
{
    std::vector<double> onsets;    // all of them
    std::vector<double> beats;     // quarter notes only
    std::vector<double> bars;      // every fourth beat, starting at beat 0
};

Truth Render(const Pattern& p, double duration, std::vector<double>* amps)
{
    Truth tr;
    const double beat = 60.0 / p.bpm;
    const int    sub  = (p.subdiv < 1) ? 1 : p.subdiv;
    const double step = beat / sub;
    int k = 0;
    for (double t = 0.0; t < duration; t += step, k++)
    {
        const bool onBeat = (k % sub) == 0;
        const int  b      = (k / sub) & 3;
        float amp = onBeat ? p.accent[b] : p.subAmp;
        if (amp <= 0.0f)
            continue;
        double at = t;
        if (p.jitter > 0.0)
            at += (Rand01() - 0.5f) * 2.0 * p.jitter;
        tr.onsets.push_back(at);
        if (amps) amps->push_back(amp);
        if (onBeat)
        {
            tr.beats.push_back(at);
            if (b == 0)
                tr.bars.push_back(at);
        }
    }
    return tr;
}

// Feeds a pattern to the tracker the way a render loop would, one frame at a
// time, starting at host time t0.  Returns the host time it stopped at.
double Play(const Pattern& p, double t0, double duration, double fps,
            const Truth& tr, const std::vector<double>& amps)
{
    const double frame = 1.0 / fps;
    size_t next = 0;
    double t = 0.0;
    while (t < duration)
    {
        const double t1 = t + frame;
        float onset = p.noise * Rand01();
        if (p.floorAmp > 0.0f)
        {
            // Sustained instruments, reverb and vibrato change the spectrum
            // continuously, so the engine's flux never returns to zero between
            // hits.  A smooth random walk is a fair stand-in, and it is the
            // thing that broke the first confidence measure.
            s_floor += (Rand01() - 0.5f) * 0.25f;
            if (s_floor < 0.0f) s_floor = 0.0f;
            if (s_floor > 1.0f) s_floor = 1.0f;
            onset += p.floorAmp * (0.4f + 0.6f * s_floor);
        }
        while (next < tr.onsets.size() && tr.onsets[next] < t1)
        {
            if (tr.onsets[next] >= t)
                onset += (float)amps[next];
            next++;
        }
        BeatTracker::Feed(t0 + t1, (float)frame, onset);
        t = t1;
    }
    return t0 + t;
}

// Smallest distance from 'at' to any of the given times.
double NearestError(double at, const std::vector<double>& times, double t0)
{
    double best = 1.0e9;
    for (size_t i = 0; i < times.size(); i++)
    {
        const double d = fabs(at - (t0 + times[i]));
        if (d < best) best = d;
    }
    return best;
}

// Predicts a beat from twenty places in the last few seconds of the material
// and reports the worst distance from a real onset.  One probe could be lucky.
double WorstPhaseError(double tEnd, const std::vector<double>& truth, double t0)
{
    double worst = 0.0;
    for (int i = 0; i < 20; i++)
    {
        const double q = tEnd - 4.0 + 4.0 * i / 20.0;
        const double e = NearestError(BeatTracker::NextBeat(q), truth, t0);
        if (e > worst) worst = e;
    }
    return worst;
}

void TestTempo(double bpm, double fps)
{
    BeatTracker::Reset();
    Pattern p = Plain(bpm);
    std::vector<double> amps;
    Truth tr = Render(p, 21.0, &amps);
    const double tEnd = Play(p, 100.0, 20.0, fps, tr, amps);

    const bool locked = BeatTracker::HasTempo();
    const float got   = BeatTracker::Bpm();
    const double err  = locked ? WorstPhaseError(tEnd, tr.beats, 100.0) : -1.0;

    Out(L"  %6.1f bpm @ %5.1f fps -> %6.2f bpm  conf %.2f  phase err %.1f ms\r\n",
        bpm, fps, got, BeatTracker::Confidence(), err * 1000.0);

    Check(locked, L"did not lock onto a plain click train");
    if (locked)
    {
        Check(fabs(got - bpm) < 1.5, L"tempo off by more than 1.5 bpm");
        Check(err < 0.020, L"predicted beat more than 20 ms from a real one");
    }
}

} // namespace

int RunBeatSelfTest()
{
    OpenDiagnosticOutput();
    s_failures = 0;

    Out(L"beat tracker self-test\r\n\r\n");

    // 1. Does it find the period, and does it find where the beats are?
    Out(L"plain click trains:\r\n");
    const double tempi[] = { 72.0, 90.0, 120.0, 128.0, 140.0, 174.0 };
    for (int i = 0; i < 6; i++)
        TestTempo(tempi[i], 60.0);

    // 2. The whole point of resampling the onset envelope: the answer must not
    //    depend on how fast the host happens to be rendering.
    Out(L"\r\nframe-rate independence (same material, 60 / 144 / 240 fps):\r\n");
    {
        float bpms[3] = { 0, 0, 0 };
        const double rates[3] = { 60.0, 144.0, 240.0 };
        for (int i = 0; i < 3; i++)
        {
            TestTempo(128.0, rates[i]);
            bpms[i] = BeatTracker::Bpm();
        }
        float lo = bpms[0], hi = bpms[0];
        for (int i = 1; i < 3; i++)
        {
            if (bpms[i] < lo) lo = bpms[i];
            if (bpms[i] > hi) hi = bpms[i];
        }
        Out(L"  spread across frame rates: %.2f bpm\r\n", hi - lo);
        Check(hi - lo < 1.0f, L"frame rate changes the reported tempo");
    }

    // 3. Downbeats.  A kick-on-one pattern should put the bar line on one.
    Out(L"\r\ndownbeat from a 4-beat accent pattern:\r\n");
    {
        BeatTracker::Reset();
        Pattern p = Plain(120.0);
        p.accent[0] = 2.2f;
        p.accent[1] = 0.8f;
        p.accent[2] = 1.3f;
        p.accent[3] = 0.8f;
        std::vector<double> amps;
        Truth tr = Render(p, 21.0, &amps);
        const double tEnd = Play(p, 200.0, 20.0, 60.0, tr, amps);

        double worst = 0.0;
        for (int i = 0; i < 12; i++)
        {
            const double q = tEnd - 8.0 + 8.0 * i / 12.0;
            const double e = NearestError(BeatTracker::NextBar(q), tr.bars, 200.0);
            if (e > worst) worst = e;
        }
        Out(L"  bar conf %.2f, worst distance from a real bar line %.1f ms\r\n",
            BeatTracker::BarConfidence(), worst * 1000.0);
        Check(BeatTracker::HasTempo(), L"accented pattern did not lock");
        Check(worst < 0.030, L"bar line is not on the accented beat");
    }

    // 4. The same phasor, on material with no 4-beat pattern at all, has to
    //    report that -- otherwise bar sync would be guessing silently.
    Out(L"\r\nunaccented train (there is no downbeat to find):\r\n");
    {
        BeatTracker::Reset();
        Pattern p = Plain(120.0);
        std::vector<double> amps;
        Truth tr = Render(p, 21.0, &amps);
        Play(p, 300.0, 20.0, 60.0, tr, amps);
        Out(L"  beat conf %.2f, bar conf %.2f\r\n",
            BeatTracker::Confidence(), BeatTracker::BarConfidence());
        Check(BeatTracker::BarConfidence() < BeatTracker::Confidence() * 0.5f,
              L"claims a downbeat in material that has none");
    }

    // 5. Noise is not a tempo.  This is the check that keeps beat sync from
    //    holding a switch against a number it invented.
    Out(L"\r\nnoise only:\r\n");
    {
        BeatTracker::Reset();
        for (int i = 0; i < 1200; i++)
            BeatTracker::Feed(400.0 + i / 60.0, 1.0f / 60.0f, Rand01() * 0.1f);
        Out(L"  conf %.2f, HasTempo %d, bpm %.1f\r\n",
            BeatTracker::Confidence(), BeatTracker::HasTempo() ? 1 : 0,
            BeatTracker::Bpm());
        Check(!BeatTracker::HasTempo(), L"reports a tempo for white noise");
    }

    Out(L"\r\nsilence:\r\n");
    {
        BeatTracker::Reset();
        for (int i = 0; i < 1200; i++)
            BeatTracker::Feed(500.0 + i / 60.0, 1.0f / 60.0f, 0.0f);
        Out(L"  conf %.2f, HasTempo %d\r\n",
            BeatTracker::Confidence(), BeatTracker::HasTempo() ? 1 : 0);
        Check(!BeatTracker::HasTempo(), L"reports a tempo for silence");
    }

    // 6. Music with noise and slop in it, which is what real onset detection
    //    actually hands over.
    Out(L"\r\nnoisy, slightly loose playing (120 bpm, eighths, +-12 ms):\r\n");
    {
        BeatTracker::Reset();
        Pattern p = Plain(120.0);
        p.accent[0] = 2.0f; p.accent[1] = 0.9f;
        p.accent[2] = 1.4f; p.accent[3] = 0.9f;
        p.subdiv = 2;
        p.subAmp = 0.45f;
        p.noise  = 0.5f;
        p.jitter = 0.012;
        std::vector<double> amps;
        Truth tr = Render(p, 21.0, &amps);
        const double tEnd = Play(p, 600.0, 20.0, 60.0, tr, amps);

        // The honest property here is not "it reports 120": a 120 bpm track
        // played in eighths is genuinely 240 as well, and either answer puts a
        // beat on every quarter note.  What has to hold is that a predicted
        // beat lands on something that was actually played.
        const double err = WorstPhaseError(tEnd, tr.onsets, 600.0);
        Out(L"  %.2f bpm  conf %.2f  worst distance from a played onset %.1f ms\r\n",
            BeatTracker::Bpm(), BeatTracker::Confidence(), err * 1000.0);
        Check(BeatTracker::HasTempo(), L"did not lock onto noisy material");
        Check(err < 0.035, L"predicted beat is not near anything played");
    }

    // 7. The pattern the index pass feeds the engine, as its onset envelope
    //    looks after banding: a hat on every eighth, a kick on every beat, a
    //    snare on two and four.  This is the case that exposed the banded
    //    onset weighting, and it is kept because the dominant periodicity in
    //    it -- the hat, at 240 bpm -- is outside the search range, which is
    //    the hardest thing to get right.
    Out(L"\r\nfour-on-the-floor with hats on every eighth (120 bpm):\r\n");
    {
        for (int r = 0; r < 2; r++)
        {
            const double fps = r ? 60.0 : 30.0;
            BeatTracker::Reset();
            Pattern p = Plain(120.0);
            p.accent[0] = 0.75f; p.accent[1] = 1.5f;
            p.accent[2] = 0.75f; p.accent[3] = 1.5f;
            p.subdiv = 2;
            p.subAmp = 0.5f;
            std::vector<double> amps;
            Truth tr = Render(p, 21.0, &amps);
            const double tEnd = Play(p, 800.0 + r * 100.0, 20.0, fps, tr, amps);

            // Two numbers, and the second is the one that matters.  The period
            // can be a couple of percent out while the next beat is still
            // predicted accurately, because the grid is anchored at the newest
            // onset and the error only accumulates going backwards.
            const double err = WorstPhaseError(tEnd, tr.beats, 800.0 + r * 100.0);
            Out(L"  @ %5.1f fps -> %6.2f bpm  conf %.2f  next-beat err %.1f ms\r\n",
                fps, BeatTracker::Bpm(), BeatTracker::Confidence(), err * 1000.0);
            Check(BeatTracker::HasTempo(), L"did not lock onto four-on-the-floor");

            // 30 fps is held to a looser bound on purpose.  A frame that long
            // says only "a hit happened somewhere in these 33 ms", so about
            // half a frame of error is in the input and no estimator can
            // remove it.  It is listed because the offline index pass runs a
            // virtual 30 fps -- nothing there reads the tempo, but the number
            // is worth being able to see.
            Check(err < (fps < 50.0 ? 0.040 : 0.020),
                  L"predicted beat is not on a real beat");
        }
    }

    // 8. Beats sitting on a continuous floor, which is what real music hands
    //    over and what the first version of the confidence measure could not
    //    tell apart from noise.  The floor here is twice the height of the
    //    hits, so if the envelope is not flattened locally first there is
    //    almost nothing coherent left to find.
    Out(L"\r\nbeats on a wandering floor (the shape real music has):\r\n");
    {
        BeatTracker::Reset();
        Pattern p = Plain(118.0);
        p.accent[0] = 1.3f; p.accent[1] = 0.8f;
        p.accent[2] = 1.0f; p.accent[3] = 0.8f;
        p.subdiv   = 2;
        p.subAmp   = 0.5f;
        p.noise    = 0.3f;
        p.jitter   = 0.010;
        p.floorAmp = 2.0f;
        std::vector<double> amps;
        Truth tr = Render(p, 21.0, &amps);
        const double tEnd = Play(p, 900.0, 20.0, 60.0, tr, amps);

        const float conf = BeatTracker::Confidence();
        const double err = WorstPhaseError(tEnd, tr.onsets, 900.0);
        Out(L"  %.2f bpm  conf %.2f  locked %d  worst distance from an onset %.1f ms\r\n",
            BeatTracker::RawBpm(), conf, BeatTracker::HasTempo() ? 1 : 0, err * 1000.0);
        Check(BeatTracker::HasTempo(), L"a beat buried in a floor is not found");
        Check(fabs(BeatTracker::RawBpm() - 118.0f) < 2.0f ||
              fabs(BeatTracker::RawBpm() - 236.0f) < 4.0f,
              L"locked onto neither the beat nor the eighth");
        Check(err < 0.035, L"predicted beat is not near anything played");
    }

    // 9. Tempo changes happen -- a new track starts, or a DJ mixes.  The
    //    tracker has to follow within a few seconds rather than hold the old
    //    number.
    Out(L"\r\ntempo change 120 -> 150 bpm:\r\n");
    {
        BeatTracker::Reset();
        Pattern a = Plain(120.0);
        std::vector<double> ampsA;
        Truth trA = Render(a, 16.0, &ampsA);
        double t = Play(a, 700.0, 15.0, 60.0, trA, ampsA);
        const float before = BeatTracker::Bpm();

        Pattern b = Plain(150.0);
        std::vector<double> ampsB;
        Truth trB = Render(b, 13.0, &ampsB);
        t = Play(b, t, 6.0, 60.0, trB, ampsB);
        const float after6 = BeatTracker::Bpm();
        t = Play(b, t, 6.0, 60.0, trB, ampsB);
        const float after12 = BeatTracker::Bpm();

        Out(L"  before %.1f, 6 s after the change %.1f, 12 s after %.1f\r\n",
            before, after6, after12);
        Check(fabs(before - 120.0f) < 1.5f, L"did not have the first tempo");
        Check(fabs(after12 - 150.0f) < 2.0f, L"did not follow the tempo change");
    }

    Out(L"\r\n%s\r\n", s_failures ? L"BEAT SELF-TEST FAILED" : L"beat self-test passed");
    return s_failures ? 3 : 0;
}
