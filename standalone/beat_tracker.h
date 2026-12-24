// -----------------------------------------------------------------------------
// Tempo tracking, so a preset switch can be placed on a beat instead of
// wherever the clock happens to land.
//
// Everything here is signal processing on one scalar onset series: no DirectX,
// no engine types, nothing from the renderer.  That is what lets
// --beat-selftest drive it with synthetic material whose answers are known, and
// it keeps the engine's only job the measurement of onset strength.
//
// The method is the conventional one: autocorrelation of the onset envelope to
// find the beat period, then a phasor at that period to find where the beats
// actually fall.  The phasor is what makes this usable for placing a switch --
// it gives a continuous phase rather than a list of past beat times, so the
// next beat can be predicted a second ahead.
//
// See docs/PLAN-preset-library.md.
// -----------------------------------------------------------------------------
#ifndef __MILKDROP_STANDALONE_BEAT_TRACKER_H__
#define __MILKDROP_STANDALONE_BEAT_TRACKER_H__

namespace BeatTracker
{
    // Throws away the onset history and the current estimate.
    void Reset();

    // Feed one onset-strength measurement.  'now' is the host clock in seconds
    // and 'dt' is the interval that measurement covers, so the same music lands
    // the same energy on the same part of the timeline whether the caller runs
    // at 60 fps or 240.  Onset strength is an amount of change over that
    // interval, not a level, which is why dt has to come with it.
    //
    // A gap longer than a second is treated as a discontinuity and resets the
    // tracker: the host was not rendering, so there is no telling what the
    // music did meanwhile.
    void Feed(double now, float dt, float onset);

    // True when the estimate is worth acting on.  False in silence, in
    // unmetered music, and for the first few seconds after a reset.
    bool HasTempo();

    float Bpm();            // 0 when unlocked
    float Period();         // seconds per beat, 0 when unlocked
    // 0..1.  How strongly the onset envelope correlates with itself one beat
    // later -- that is, how much of a beat there is at all.  Real music reads
    // 0.25 to 0.50; white noise reads under 0.10.
    float Confidence();

    // 0..1.  How tightly the onsets sit on the predicted grid, as opposed to
    // merely repeating at that period.  Lower than Confidence on real music,
    // and not a usable lock test on its own; kept because it is what says
    // whether a *prediction* is sharp.
    float PhaseConfidence();

    float BarConfidence();  // 0..1: how clearly a 4-beat accent pattern shows

    // The current estimate whether or not it passed the confidence test.  For
    // diagnostics only: a reading that is being rejected is still worth being
    // able to look at, because a stable rejected tempo and a wandering one mean
    // very different things.
    float RawBpm();

    // Host-clock time of the first beat, or bar line, at or after 'after'.
    // Returns 'after' itself when there is no usable estimate, so a caller that
    // ignores HasTempo() simply gets no delay rather than a wrong one.
    //
    // Bars are assumed to be four beats.  Which of the four is the downbeat
    // comes from where the accents fall, so it is a guess -- but a wrong guess
    // still lands the switch on a beat, which is the bulk of the benefit.
    double NextBeat(double after);
    double NextBar(double after);

    // Beats per bar, as assumed above.
    int BeatsPerBar();
}

#endif // __MILKDROP_STANDALONE_BEAT_TRACKER_H__
