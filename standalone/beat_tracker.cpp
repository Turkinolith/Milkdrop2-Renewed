// Tempo tracking.  See beat_tracker.h for what this is for.

#include "beat_tracker.h"

#include <math.h>
#include <string.h>

namespace {

const double kPi = 3.14159265358979323846;

// --- the onset envelope ----------------------------------------------------
//
// Resampled to a fixed rate so the estimate does not depend on the frame rate.
// 50 Hz is deliberately below the slowest frame rate this runs at (60), so
// samples are always built by combining frames and never by stretching one --
// and it is well below the 92 Hz the FFT's 480-sample window can resolve
// anyway, so nothing real is lost.  20 ms of timing resolution would matter if
// beats were read off this grid directly, but they are not: the phasor below
// returns a continuous phase.
const int    kRate    = 50;
const double kStep    = 1.0 / (double)kRate;
const int    kHistory = 512;          // 10.24 s

// 60 to 200 BPM.  Outside that, what is heard as the beat is usually a
// multiple of what the onsets actually repeat at.
const int kMinLag = 15;               // 200 BPM
const int kMaxLag = 50;               //  60 BPM

const int kBeatsPerBar = 4;

// The estimate costs a few tens of thousands of operations, so it does not
// need to run per frame; four times a second keeps up with any real tempo
// change and costs nothing measurable.
const double kEstimateEvery = 0.25;
const double kMinHistory    = 4.0;    // seconds before a first estimate

// Recency: what the music did six seconds ago says less about where the next
// beat falls than what it did a moment ago.  This was 4 s, which turned out to
// be too short to choose between two candidate tempi an octave apart on real
// music -- the estimate flapped between 63 and 189 BPM on a track whose beat
// was perfectly clear in the onset envelope.
const double kPhasorTau = 6.0;

// Below this there is no tempo worth acting on.  This is the normalised
// autocorrelation at the chosen period, which is a far better test of "is
// there a beat here" than the phasor's coherence: measured on real music the
// autocorrelation reads 0.25 to 0.50 at the true period where white noise
// reads under 0.10, while the phasor's coherence runs 0.05 to 0.25 on music
// and 0.12 on noise -- overlapping, and so useless as a gate.
const float kConfidenceFloor = 0.15f;

// How much better a new tempo has to look before the tracker abandons the one
// it is on.  Real music throws up near-ties between a tempo and half of it
// four times a second; without hysteresis the answer alternates.
const double kSwitchMargin = 1.25;

// Half-width of the window the onset envelope is flattened against, in
// samples: +-4 is 180 ms.  Long enough to measure the floor a sustained
// instrument puts under everything, short enough not to flatten the beat
// itself at 200 BPM, where one beat is 300 ms.
const int kLocalMeanHalf = 4;

float  s_hist[kHistory];
int    s_count    = 0;                // samples ever pushed
int    s_binIndex = 0;                // the bin currently being filled
float  s_binAcc   = 0.0f;
double s_origin   = 0.0;              // host time of the first bin's start
bool   s_started  = false;
double s_lastFeed = 0.0;

double s_lastEstimate = -1.0e9;
float  s_bpm          = 0.0f;
double s_period       = 0.0;          // seconds
float  s_conf         = 0.0f;         // normalised autocorrelation at that period
float  s_phaseConf    = 0.0f;         // how tightly the onsets sit on the grid
float  s_barConf      = 0.0f;
double s_beatPhase    = 0.0;          // host time of some beat
double s_barPhase     = 0.0;          // host time of some bar line

void Push(float v)
{
    s_hist[s_count % kHistory] = v;
    s_count++;
}

// How ordinary a tempo this is.  A log-normal prior centred on 120 BPM: weak
// enough that a genuine 75 or 170 BPM still wins on the evidence, strong enough
// to break a tie the evidence cannot.
double Prior(double lag)
{
    const double bpm = 60.0 * kRate / lag;
    const double oct = log(bpm / 120.0) / log(2.0);
    return exp(-0.5 * (oct / 0.9) * (oct / 0.9));
}

// Autocorrelation peak.  This only has to land within a lag step, and only has
// to land on *some* metrical level; the phasor does the precision work and the
// octave check below sorts out which level.
//
// An earlier version interpolated this peak to get the period and came out
// 0.9 BPM high at 128 -- which sounds negligible and is not, because a period
// error accumulates: it moved the predicted beat 25 ms across a four-second
// window.
int CoarseLag(const float* acf)
{
    int   best    = 0;
    float bestVal = 0.0f;
    for (int lag = kMinLag; lag <= kMaxLag; lag++)
    {
        if (acf[lag] > bestVal)
        {
            bestVal = acf[lag];
            best    = lag;
        }
    }
    return best;
}

// The onsets worth summing, with their recency weight folded in.  Built once
// per estimate, because the period search below walks them two dozen times.
int    s_nz = 0;
double s_nzT[kHistory];      // seconds relative to the newest sample, so <= 0
double s_nzV[kHistory];      // weighted onset strength
double s_nzSum = 0.0;

// How sharply the onsets line up with a beat grid of this period, and where
// that grid sits.  This is the estimator in one function: sum the onsets as
// unit vectors spun at the candidate period, and if they fall on a grid the
// vectors add instead of cancelling.
double Phasor(double period, double* outRe, double* outIm)
{
    double zr = 0.0, zi = 0.0;
    const double k = 2.0 * kPi / period;
    for (int m = 0; m < s_nz; m++)
    {
        const double a = k * s_nzT[m];
        zr += s_nzV[m] * cos(a);
        zi -= s_nzV[m] * sin(a);
    }
    if (outRe) *outRe = zr;
    if (outIm) *outIm = zi;
    return sqrt(zr * zr + zi * zi);
}

// Mean onset strength at the grid points of a given period -- how *occupied*
// this grid is, as opposed to how well the onsets on it line up.
//
// This replaces multiplying the score by the period.  Both of them penalise a
// grid with half its points empty, which is what stops a 72 bpm click train
// being read as 144; but the period also rewards slowness for its own sake,
// and that is what dropped a 136 bpm track to 68 for seconds at a time.
// Measured on that track, swapping one for the other took half-tempo readings
// from 52 of 372 estimates to 45, and the rest of the gap closed once the
// onset bands were weighted (see CPlugin::UpdateBeatTracker).
//
// The grid phase is not known yet at this point -- it comes from the phasor,
// and only for the period finally chosen -- so this sweeps eight offsets and
// takes the best, which is what a correctly phased grid would see.
double Fill(const float* x, int n, double period)
{
    const double pb = period / kStep;
    const int    span = (int)pb;
    if (span < 1)
        return 0.0;
    int half = (int)(0.25 * pb);
    if (half < 1) half = 1;
    int offStep = span / 8;
    if (offStep < 1) offStep = 1;

    double best = 0.0;
    for (int off = 0; off < span; off += offStep)
    {
        double tot = 0.0;
        int    cnt = 0;
        for (double pos = (double)off; pos < (double)n; pos += pb)
        {
            int i0 = (int)pos - half; if (i0 < 0)     i0 = 0;
            int i1 = (int)pos + half; if (i1 > n - 1) i1 = n - 1;
            double peak = 0.0;
            for (int i = i0; i <= i1; i++)
                if (x[i] > peak) peak = x[i];
            tot += peak;
            cnt++;
        }
        if (cnt > 0 && tot / (double)cnt > best)
            best = tot / (double)cnt;
    }
    return best;
}

// The correlation at a lag between two of the ones measured.
double AcfAt(const float* acf, double lag)
{
    if (lag <= kMinLag) return acf[kMinLag];
    if (lag >= kMaxLag) return acf[kMaxLag];
    const int    i = (int)lag;
    const double f = lag - (double)i;
    return acf[i] * (1.0 - f) + acf[i + 1] * f;
}

// The strongest grid within about a lag step of this one, which is as far out as
// the autocorrelation can be.  With 'steps' large enough the peak is also
// interpolated, giving a period good to a fraction of a BPM.
double ScanAround(double lag, int steps, double* bestPeriod)
{
    const double lo = (lag - 1.3) * kStep;
    const double hi = (lag + 1.3) * kStep;
    double mag[33];
    if (steps > 33) steps = 33;
    int    at   = 0;
    double best = -1.0;
    for (int k = 0; k < steps; k++)
    {
        const double p = lo + (hi - lo) * k / (double)(steps - 1);
        mag[k] = Phasor(p, NULL, NULL);
        if (mag[k] > best) { best = mag[k]; at = k; }
    }

    double period = lo + (hi - lo) * at / (double)(steps - 1);
    if (at > 0 && at < steps - 1)
    {
        const double y0 = mag[at - 1], y1 = mag[at], y2 = mag[at + 1];
        const double den = y0 - 2.0 * y1 + y2;
        if (den < -1.0e-20)
        {
            const double d = (y0 - y2) / (2.0 * den);
            if (d > -1.0 && d < 1.0)
                period += d * (hi - lo) / (double)(steps - 1);
        }
    }
    if (bestPeriod) *bestPeriod = period;
    return best;
}

// Which of the four beats in the bar carries the accent.
//
// The obvious approach -- a second phasor at four times the beat period -- does
// not work, and it is worth saying why: the recency weight varies by 65% across
// a two-second bar, so the four terms of an unaccented bar no longer cancel and
// the leftover sets the answer.  Measured, it reported the same 0.10 confidence
// for a strongly accented pattern and for a completely flat one.
//
// So instead: read the onset strength at each of the last J beats, J a multiple
// of four, and take one bin of a four-point DFT across them.  A flat window
// over a whole number of bars cancels exactly, which is what makes a low answer
// mean "no downbeat here" rather than "the window got in the way".
void FindDownbeat(const float* x, int base, int n, double newest)
{
    // Smoothed over a few seconds, unlike everything else here.  On real music
    // this reading swings between 0.02 and 0.20 from one estimate to the next,
    // and the only thing it is used for is a yes/no decision -- align to bars
    // or only to beats -- which should not change four times a second.
    const float decay = 0.90f;
    s_barPhase = s_beatPhase;

    const double period = s_period;
    if (period <= 0.0)
    {
        s_barConf *= decay;
        return;
    }

    // As many whole bars as the history holds, up to five.
    int beats = (int)(((double)n * kStep) / period) - 1;
    if (beats > kBeatsPerBar * 5) beats = kBeatsPerBar * 5;
    beats -= beats % kBeatsPerBar;
    if (beats < kBeatsPerBar * 2)
    {
        s_barConf *= decay;
        return;
    }

    // Beat indices are counted off s_beatPhase, so the answer is an index
    // modulo four and stays meaningful as the grid slides forward.
    const long  mLast = (long)floor((newest - 0.5 * period - s_beatPhase) / period);
    const int   half  = (int)(0.25 * period / kStep + 0.5);   // +- a quarter beat
    double br = 0.0, bi = 0.0, bsum = 0.0;

    for (int k = 0; k < beats; k++)
    {
        const long m = mLast - beats + 1 + k;
        const double t = s_beatPhase + (double)m * period;
        const int at = (int)floor((t - s_origin) / kStep + 0.5) - base;

        // Strongest onset near the beat, not the value exactly on it: a hit a
        // bin either side is the same hit.
        double v = 0.0;
        for (int d = -half; d <= half; d++)
        {
            const int j = at + d;
            if (j < 0 || j >= n) continue;
            if (x[j] > v) v = x[j];
        }

        const double a = 2.0 * kPi * (double)(m & 3) / (double)kBeatsPerBar;
        br += v * cos(a);
        bi -= v * sin(a);
        bsum += v;
    }

    if (bsum < 1.0e-9)
    {
        s_barConf *= decay;
        return;
    }

    const float now = (float)(sqrt(br * br + bi * bi) / bsum);
    s_barConf = s_barConf * decay + now * (1.0f - decay);

    // arg(B) = -2.pi.d/4 for an accent on beat index d.
    double d = -atan2(bi, br) * (double)kBeatsPerBar / (2.0 * kPi);
    long   di = (long)floor(d + 0.5) & 3;

    // Put the bar line on the most recent beat whose index matches.
    long m0 = mLast - ((mLast - di) & 3);
    s_barPhase = s_beatPhase + (double)m0 * period;
}

void Estimate()
{
    const int n = (s_count < kHistory) ? s_count : kHistory;
    if (n < (int)(kMinHistory * kRate))
    {
        s_conf      = 0.0f;
        s_phaseConf = 0.0f;
        s_bpm       = 0.0f;
        return;
    }

    // Flatten the ring, oldest first.
    static float raw[kHistory];
    static float x[kHistory];
    const int base = s_count - n;
    for (int i = 0; i < n; i++)
        raw[i] = s_hist[(base + i) % kHistory];

    // Take out the *local* mean, not the global one, and rectify.
    //
    // This is the step that makes the tracker work on music rather than on
    // click trains.  Sustained instruments, reverb and vibrato change the
    // spectrum continuously, so real onset envelopes are peaks sitting on a
    // wandering floor; subtracting one number for the whole ten seconds leaves
    // the floor in, and the floor is what the confidence measure then mostly
    // sees.  Measured before this change: real music never scored above 0.21
    // where white noise scored 0.12 -- the two were not distinguishable.
    for (int i = 0; i < n; i++)
    {
        int lo = i - kLocalMeanHalf; if (lo < 0) lo = 0;
        int hi = i + kLocalMeanHalf; if (hi > n - 1) hi = n - 1;
        double local = 0.0;
        for (int j = lo; j <= hi; j++)
            local += raw[j];
        local /= (double)(hi - lo + 1);
        const double d = raw[i] - local;
        x[i] = (d > 0.0) ? (float)d : 0.0f;
    }

    // The autocorrelation still wants its own mean out, or every lag correlates
    // equally well with the part of the signal that is just "there is music".
    double mean = 0.0;
    for (int i = 0; i < n; i++)
        mean += x[i];
    mean /= (double)n;

    double var = 0.0;
    for (int i = 0; i < n; i++)
    {
        x[i] -= (float)mean;
        var += (double)x[i] * x[i];
    }
    var /= (double)n;

    // Silence, or a signal so flat there is nothing to correlate.  The absolute
    // threshold is safe because the onset function is a log-magnitude
    // difference: its scale does not follow how loud the music is.
    if (var < 1.0e-12)
    {
        s_conf      = 0.0f;
        s_phaseConf = 0.0f;
        s_bpm       = 0.0f;
        return;
    }

    // Two copies: the plain correlation, which is the evidence, and the same
    // thing weighted by the prior, which is only used to choose a starting
    // point.  Reporting a prior-weighted number as the confidence would be
    // reporting the assumption back as a measurement.
    float acf[kMaxLag + 1];
    float acfW[kMaxLag + 1];
    memset(acf, 0, sizeof(acf));
    memset(acfW, 0, sizeof(acfW));
    for (int lag = kMinLag; lag <= kMaxLag; lag++)
    {
        double s = 0.0;
        for (int i = lag; i < n; i++)
            s += (double)x[i] * x[i - lag];
        s /= (double)(n - lag);

        acf[lag]  = (float)(s / var);               // normalised: 1 would be perfect
        acfW[lag] = (float)(s / var * Prior((double)lag));
    }

    const int coarse = CoarseLag(acfW);
    if (coarse == 0)
    {
        s_conf      = 0.0f;
        s_phaseConf = 0.0f;
        s_bpm       = 0.0f;
        return;
    }

    // Collect the onsets once: newest at t = 0, older ones negative, each
    // weighted for recency, because what the music did four seconds ago says
    // less about where the next beat falls than what it did a moment ago.
    const double newest = s_origin + ((double)s_count - 0.5) * kStep;
    s_nz    = 0;
    s_nzSum = 0.0;
    for (int i = 0; i < n; i++)
    {
        const float v = x[i];
        if (v <= 0.0f)
            continue;                 // rectified: onsets, not the gaps
        const double t = s_origin + ((double)(base + i) + 0.5) * kStep - newest;
        const double w = exp(t / kPhasorTau);     // t is zero or negative
        s_nzT[s_nz] = t;
        s_nzV[s_nz] = w * v;
        s_nzSum += s_nzV[s_nz];
        s_nz++;
    }

    if (s_nzSum < 1.0e-9 || s_nz < 4)
    {
        s_conf      = 0.0f;
        s_phaseConf = 0.0f;
        s_bpm       = 0.0f;
        return;
    }

    // Which metrical level.  Autocorrelation cannot tell a period from twice or
    // half that period -- an impulse train correlates with itself just as well
    // at every multiple -- and the 120 BPM prior on its own gets it wrong: a
    // 174 BPM click train was being reported as 87, because 87 is the more
    // ordinary number.
    //
    // The phasor settles the too-slow readings: half the onsets land between
    // the points of a 2P grid and cancel, so coherence there collapses.  It
    // says nothing about the too-fast ones, because onsets on a grid of period
    // P sit on a P/2 grid too -- just with every other point empty.  So the
    // score also carries the period itself, which is the same as asking how
    // much onset energy each grid point holds: at P/2 the same energy is spread
    // over twice as many points.  Without that term a 72 BPM click train came
    // back as 144, the prior preferring the more ordinary number.
    double lags[4];
    int    nLags = 0;
    lags[nLags++] = (double)coarse;
    if (coarse * 0.5 >= kMinLag) lags[nLags++] = coarse * 0.5;
    if (coarse * 2.0 <= kMaxLag) lags[nLags++] = coarse * 2.0;

    // The tempo already being tracked is a candidate in its own right, so that
    // staying put is a decision the evidence can support rather than something
    // that has to be re-derived from scratch four times a second.
    const double prevLag = (s_period > 0.0) ? (s_period / kStep) : 0.0;
    if (prevLag >= kMinLag && prevLag <= kMaxLag)
        lags[nLags++] = prevLag;

    // Three things have to agree before a period is believed, and the score is
    // their product so that any one of them failing rules the candidate out:
    //
    //   r      -- the plain correlation at that period, over the whole ten
    //             seconds.  This is the slow, robust evidence that there is
    //             a beat at all.  Clamped at zero, so a period the correlation
    //             positively contradicts scores nothing and can never be held.
    //   coh    -- how tightly the onsets sit *on* this grid rather than between
    //             its points, from the phasor.  This is what rules out the
    //             too-slow readings: half the onsets of a P train land between
    //             the points of a 2P grid and cancel.
    //   fill   -- how occupied the grid is.  This rules out the too-fast ones,
    //             which coherence cannot: onsets on a P grid sit on a P/2 grid
    //             too, just with every other point empty.
    //   Prior  -- plausibility, to settle what is still a tie.
    //
    // Leaving r out of this was a real bug, not a refinement: the score and the
    // confidence then measured different things, so hysteresis would hold a
    // tempo that was being reported at confidence 0.00, and the reading flipped
    // between 136 and 68 BPM on a track that was steadily one of them.
    double bestLag   = (double)coarse;
    double bestScore = -1.0;
    double prevScore = -1.0;
    for (int c = 0; c < nLags; c++)
    {
        double p = 0.0;
        const double mag = ScanAround(lags[c], 9, &p);
        double r = AcfAt(acf, p / kStep);
        if (r < 0.0) r = 0.0;
        const double score = r * (mag / s_nzSum) * Fill(x, n, p) * Prior(p / kStep);
        if (lags[c] == prevLag)
            prevScore = score;
        if (score > bestScore)
        {
            bestScore = score;
            bestLag   = lags[c];
        }
    }

    // Hysteresis: hold the current tempo unless something is clearly better.
    if (prevScore > 0.0 && bestScore < prevScore * kSwitchMargin)
        bestLag = prevLag;

    double period = 0.0;
    ScanAround(bestLag, 25, &period);

    double zr = 0.0, zi = 0.0;
    const double zmag = Phasor(period, &zr, &zi);

    s_period = period;
    s_bpm    = (float)(60.0 / period);

    // Confidence is the plain correlation at the period settled on -- the same
    // quantity the score above weighed, so the two cannot disagree.
    s_conf = (float)AcfAt(acf, period / kStep);
    if (s_conf < 0.0f) s_conf = 0.0f;
    if (s_conf > 1.0f) s_conf = 1.0f;
    s_phaseConf = (float)(zmag / s_nzSum);

    // exp(-i.2.pi.t/P) is what was summed, so a grid sitting at phase p
    // produces an argument of -2.pi.p/P.
    const double phase = -atan2(zi, zr) * period / (2.0 * kPi);
    s_beatPhase = newest + phase;

    FindDownbeat(x, base, n, newest);
}

} // namespace

namespace BeatTracker {

void Reset()
{
    memset(s_hist, 0, sizeof(s_hist));
    s_count    = 0;
    s_binIndex = 0;
    s_binAcc   = 0.0f;
    s_started  = false;
    s_origin   = 0.0;
    s_lastFeed = 0.0;

    s_lastEstimate = -1.0e9;
    s_bpm       = 0.0f;
    s_period    = 0.0;
    s_conf      = 0.0f;
    s_phaseConf = 0.0f;
    s_barConf   = 0.0f;
    s_beatPhase = 0.0;
    s_barPhase  = 0.0;
}

void Feed(double now, float dt, float onset)
{
    if (dt <= 0.0f || !(onset == onset))      // NaN guard: the FFT can produce one
        return;

    if (!s_started)
    {
        s_started  = true;
        s_origin   = now - dt;
        s_binIndex = 0;
        s_binAcc   = 0.0f;
    }
    else if (now - s_lastFeed > 1.0)
    {
        // The host stopped rendering for a second or more.  Whatever the music
        // did in the meantime is not in the history, so the phase is worthless
        // and a stale one is worse than none.
        Reset();
        s_started = true;
        s_origin  = now - dt;
    }
    s_lastFeed = now;

    // Onset strength is an amount of change spread over dt, so it is laid down
    // across the bins that interval overlaps in proportion to the overlap.
    // That is what makes the result the same at any frame rate.
    const double density = (double)onset / (double)dt;
    const double end     = now;
    double       t       = now - dt;

    const double openStart = s_origin + (double)s_binIndex * kStep;
    if (t < openStart)
        t = openStart;                        // never write behind the open bin

    // A long jump would otherwise push thousands of empty bins one at a time.
    if (end - openStart > (double)kHistory * kStep)
    {
        Reset();
        s_started  = true;
        s_origin   = end - dt;
        s_binIndex = 0;
        t          = s_origin;
    }

    while (t < end - 1.0e-12)
    {
        const double binEnd = s_origin + (double)(s_binIndex + 1) * kStep;
        if (binEnd <= end)
        {
            s_binAcc += (float)(density * (binEnd - t));
            Push(s_binAcc);
            s_binAcc = 0.0f;
            s_binIndex++;
            t = binEnd;
        }
        else
        {
            s_binAcc += (float)(density * (end - t));
            t = end;
        }
    }

    if (now - s_lastEstimate >= kEstimateEvery)
    {
        s_lastEstimate = now;
        Estimate();
    }
}

bool  HasTempo()      { return s_conf >= kConfidenceFloor && s_bpm > 0.0f; }
float Bpm()           { return HasTempo() ? s_bpm : 0.0f; }
float Period()        { return HasTempo() ? (float)s_period : 0.0f; }
float RawBpm()        { return s_bpm; }
float PhaseConfidence() { return s_phaseConf; }
float Confidence()    { return s_conf; }
float BarConfidence() { return s_barConf; }
int   BeatsPerBar()   { return kBeatsPerBar; }

double NextBeat(double after)
{
    if (!HasTempo())
        return after;
    const double k = ceil((after - s_beatPhase) / s_period - 1.0e-9);
    return s_beatPhase + k * s_period;
}

double NextBar(double after)
{
    if (!HasTempo())
        return after;
    const double bar = s_period * kBeatsPerBar;
    const double k   = ceil((after - s_barPhase) / bar - 1.0e-9);
    return s_barPhase + k * bar;
}

} // namespace BeatTracker
