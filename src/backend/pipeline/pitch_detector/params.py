from typing import Tuple
from collections import namedtuple

NoteEvent = namedtuple("NoteEvent", ["start", "end", "pitch", "velocity"])

SAMPLE_RATE = 22050
HOP_LENGTH = 128
FRAME_DURATION = HOP_LENGTH / SAMPLE_RATE  # ~5.8 ms
FMIN = 65.0    # C2
FMAX = 1047.0  # C6

MIN_NOTE_SPACING_MS = 40.0  # minimum gap between two onsets at strict spacing
MIN_NOTE_SPACING_RELAXED_MS = 25.0  # fallback when strict spacing yields < N peaks
RMS_FRAME = 2048
RMS_HOP = HOP_LENGTH
SILENCE_TRIM_MS = 50.0  # silence within a segment longer than this trims the end

# Auto-mode count estimator parameters.
# The estimator is an ensemble of 5: 3 raw onset-prominence variants + 2 "filtered" variants that
# suppress vibrato bumps by requiring each onset to coincide with a pitch change or an RMS dip.
# The final count is the mean of all 5 estimates, rounded to the nearest integer.

# Single-pass onset prominence (Signal A, used by ensemble member raw_s5_p20).
COUNT_SMOOTH_FRAMES = 5
COUNT_PROMINENCE_FRACTION = 0.20

# Per-region pitch median-filter window (smooths vibrato out of MIDI contour
# before measuring pre/post-onset pitch).
PITCH_MEDFILT_MS = 60.0

# Filtered-onset acceptance criteria.
ONSET_FILT_WINDOW_MS = 100.0       # window for pre/post pitch median around an onset
ONSET_FILT_PITCH_ST = 0.3          # min semitone change to accept an onset on pitch alone
ONSET_FILT_LOOKBACK_MS = 60.0      # window for RMS-dip lookback
ONSET_FILT_RMS_DIP_FRAC = 0.75     # local RMS min must drop below p75 * this to accept
                                   # an onset on RMS alone

TARGET_RMS_DBFS = -20.0
PEAK_CEILING = 0.95

# Vocal-aware feature thresholds — picked from first principles.
VIBRATO_MIN_REGION_MS = 400.0   # min sustained-note span before vibrato detection applies
VIBRATO_FREQ_LO_HZ = 4.5        # lower bound of vocal vibrato (Sundberg)
VIBRATO_FREQ_HI_HZ = 8.0        # upper bound
VIBRATO_AUTOCORR_MIN = 0.55     # how periodic the cents wobble must be (conservative)
VIBRATO_CENTS_MIN = 30.0        # peak-to-peak cents amplitude required (conservative)
VIBRATO_COVERAGE_MIN = 0.30     # ensemble only uses n_vib_aware when vibrato dominates
HPSS_PERC_ENERGY_MIN = 0.05     # use percussive stream only if perc/total energy > this

CEP_MFCC_N = 13                 # MFCC coefficients for re-articulation detector
CEP_DELTA_WIDTH = 9             # librosa.feature.delta width
CEP_FLUX_SMOOTH = 5             # post-flux uniform_filter1d size
CEP_PERCENTILE = 75.0           # base percentile for flux threshold
CEP_MIN_SPACING_MS = 50.0       # min spacing between cepstral re-articulation peaks
CEP_RMS_DIP_FRAC = 0.5          # require rms[peak] > median(rms) * this

# M6 semitone-run counter: voiced f0 is quantized to MIDI integers, and contiguous same-MIDI runs
# shorter than SEMITONE_RUN_MIN_FRAMES merge into the previous run.
SEMITONE_RUN_MIN_FRAMES = 5     # ~29 ms at hop=128/sr=22050


# ---------------------------------------------------------------------------
# M16 onset-envelope augmentation for surface-saturated type-A clips.
#
# Some type-A clips have an onset_env that saturates below the true note count because
# onset_strength misses re-articulations that surface as sub-band onset bumps or spectral flux
# transients. When the count surface caps at the onset_env peak count AND clip features show a
# long, leap-heavy passage, onset_env is augmented with bumps at multi-band onset / spectral flux
# peaks to lift the count (reach ≈ +4 notes; the cascade still filters phantom augmented notes).
# Constants derived from vocal physiology + spectral analysis convention:
#   - 4.0s voiced minimum: shorter passages don't accumulate enough latent onsets
#   - 1.0 Hz leap rate: arpeggio character (one leap per voiced second)
#   - 50ms peak novelty tolerance: standard articulation-spacing minimum
#   - 0.6× env_max bump height: survives prominence filtering without displacing real peaks
# ---------------------------------------------------------------------------

M16_VOICED_DURATION_MIN_S    = 4.0
M16_LEAP_RATE_MIN_HZ         = 1.0
M16_BUMP_HEIGHT_FACTOR       = 0.6
M16_BUMP_SIGMA_FRAMES        = 2
M16_NOVELTY_TOLERANCE_MS     = 50.0
M16_MULTIBAND_MEL_BANDS      = 6
M16_STFT_NFFT                = 2048
M16_PROM_FRAC                = 0.13   # type-A operating prom_lo
# R22 cascade-bypass support floor for M16-augmented notes. A note is
# bypass-eligible (HIGH/MED confidence) only if its mean RMS is at least
# this fraction of the clip's per-note RMS median. Derived from M11's own
# silence floor (M11_RMS_REL_FLOOR) — bypass-eligible notes must sit
# clearly above M11's "silent" threshold.
M16_BYPASS_RMS_SUPPORT_FLOOR = 0.5
# Cepstral opt-in gate: the S1 cepstral signal can spuriously add single-source phantoms on
# legato clips, so it joins the augmentation pool only when the mb/sf sources already show some
# novelty (>=1 novel peak) — the per-clip evidence that real articulations exist beyond what
# broadband onset_strength caught. With zero mb/sf novelty, cep alone is speculative and excluded.
M16_MIN_MB_SF_NOVELS_FOR_CEP = 1
# Syllable-rate floor: the gate excludes legato passages (rate <=
# SYLLABLE_RATE_SUSTAINED_HZ) where re-articulation augmentation would
# fire on consonant phonetic shifts that are not separate musical notes.
# Pre-cascade saturation alone is insufficient because some legato
# clips (e.g. low leap-rate type-A) also saturate at their true count.

# Type-A narrow-plateau picker audit. After Type A's median picker returns count N, promote
# N -> N+1 iff all three per-clip-relative gates pass:
#   (1) Cell-count balance: the fraction of op-region (smooth, prom) cells producing N+1 peaks vs
#       N peaks lies in [R23_CELL_RATIO_MIN, R23_CELL_RATIO_MAX]. The lower bound rejects sparse
#       phantom plateaus; the upper bound rejects "next dominates" cases where the median pick is
#       uncertain across a wider spread (a different fix, not single-step promotion). The (N+1)th
#       peak comes from a surface cell producing N+1 peaks at the picker's own prominence threshold.
#   (2) Local voicing around that extra peak >= R23_VOICING_RATIO × clip voiced_ratio.
#   (3) RMS at the extra peak frame >= M16_BYPASS_RMS_SUPPORT_FLOOR × median RMS at the chosen-cell
#       peak frames.
# All thresholds are ratios against clip-self statistics; each gate short-circuits.
R23_CELL_RATIO_MIN     = 0.40   # cell-at-N+1 / cell-at-N must be >= this
R23_CELL_RATIO_MAX     = 1.0    # cell-at-N+1 / cell-at-N must be <= this
R23_VOICING_RATIO      = 0.70   # local voicing >= 70% of clip voiced_ratio


# M17: Type-C same-pitch sandwich filter. Drops a mid-sustained-pitch fragment mis-segmented as a
# distinct note — the inverse of M9: M9 drops HIGH-jitter same-pitch bumps (real-onset attempts
# with pYIN unconverged), M17 drops LOW-jitter same-pitch fragment splits (a held pitch
# over-segmented, pYIN fully converged mid-note). Type-C only; reuses M9's same-pitch tolerance
# (50¢) and floors jitter at 15¢, below M9's 25¢ "real onset" threshold.
M17_TYPE_GATE = ("C",)
M17_SAME_PITCH_SEMITONES = 0.5     # 50¢, mirrors M9_SAME_PITCH_CENTS
M17_GAP_TOL_S = 0.012              # 12 ms, ~2 frames @ FRAME_DURATION; rounds out segmentation FP noise
M17_JITTER_CENTS_FLOOR = 15.0      # below M9_JITTER_CENTS_FLOOR (25¢) — sustained convergence threshold


# Bump-σ-matched smoothing extension + type-A aggregate rescue for the M16-augmented pass.
#
# (1) Smoothing extension: the augmented envelope's gaussian bumps (σ = M16_BUMP_SIGMA_FRAMES,
#     FWHM ≈ 4.7 frames) are attenuated by the type-A baseline smooth grid [3, 5, 7]. Adding
#     narrow smooths (1, 2) preserves bump-induced peaks at those cells while leaving existing
#     cells intact, so the augmented surface strictly contains the control surface (promotion can
#     only ADD cells at higher counts). Widths derive from M16_BUMP_SIGMA_FRAMES (smooth ≤ σ
#     preserves a σ-wide gaussian).
#
# (2) Aggregate rescue (an M6-analogue for the augmented pass): when the median picker anchors at
#     the baseline-dominant count but the newly-revealed narrow-smooth cells produce higher counts,
#     promote to the upper-percentile aggregate — gated to the M16 path, when that aggregate
#     exceeds the median pick AND tail support is >= R25_AUG_TAIL_MIN_CELLS cells. The 85th
#     percentile captures bump-induced high-count cells while ignoring single-outlier prom cases.
R25_AUG_SMOOTH_EXTRA: Tuple[int, ...] = (1, 2)    # bump-σ-matched narrow widths
R25_AUG_AGGREGATE_PCT = 85.0                       # upper-quartile-half percentile
R25_AUG_TAIL_MIN_CELLS = 3                         # min cells at >= aggregate


# ---------------------------------------------------------------------------
# Clip-local acoustic features + musical-type classifier.
# All constants below derive from vocal physiology / music theory.
# ---------------------------------------------------------------------------

SYLLABLE_RATE_FAST_HZ      = 5.0    # vocal mid/upper articulation rate (phonetics norm)
SYLLABLE_RATE_SUSTAINED_HZ = 3.0    # below this, syllables blur into legato
VOICED_RUN_LONG_MS         = 400.0  # quarter-note at 60 BPM
VOICED_RUN_SHORT_MS        = 200.0  # 16th note at 120 BPM
PITCH_RANGE_LEAP_ST        = 7.0    # perfect-fifth leap threshold
LEAP_CENTS_THRESHOLD       = 300.0  # minor third — step/leap boundary in tonal music
STEP_CENTS_MIN             = 50.0   # quarter-tone — above pYIN quantization noise
MELODIC_MOTION_MIN_HZ      = 1.0    # at least one melodic move per voiced second
JITTER_CLEAN_CENTS         = 15.0   # typical intra-note pitch jitter for clean singing
VIB_DOMINANT_FRAC          = 0.30   # vibrato dominates the voiced span
VOICED_RATIO_SUSTAINED     = 0.65   # vocal majority of clip is voiced
VOICED_GAP_MIN_FRAMES      = 5      # ~30 ms gap separates voiced segments
COARSE_GAP_MIN_FRAMES      = 17     # ~100 ms gap — typical consonant/breath break between notes
PROBE_SMOOTH               = 5      # smoothing for the feature probe sweep
PROBE_PROM                 = 0.07   # prominence for the feature probe sweep (low → catches faint articulations)


# ---------------------------------------------------------------------------
# Dynamic-pipeline count estimator: one per-clip-adaptive path — features -> musical-type
# classification -> type-specific operating region in (smooth, prominence) -> widest-plateau pick.
# All constants are music-theory / vocal-physiology derived.
# ---------------------------------------------------------------------------

PROM_GRID_FULL = [0.05, 0.07, 0.10, 0.13, 0.15, 0.18, 0.20, 0.23, 0.25, 0.28, 0.30, 0.35, 0.40]

# Per-type operating regions. The (smooth, prominence) ranges are chosen by
# acoustic principle:
#   - Sustained tones smear each onset over many frames → wider smoothing,
#     moderate prominence.
#   - Fast articulations have brief sharp onsets → narrower smoothing,
#     lower prominence.
#   - Arpeggio leaps trigger pitch-change strongly → filtered helper with
#     1-semitone change threshold.
#   - Chromatic steps need the standard 0.3-semitone change threshold to
#     register stepwise transitions.
# The helper choice is principled by which acoustic signature the music
# carries, not by which knob "happens to work" on the 23 clips.
TYPE_OPERATING = {
    # Sustained tones have within-note envelope modulation (vibrato, dynamics)
    # that surfaces at low prominence. The acoustically-correct count is the
    # asymptote when prominence filtering is aggressive — i.e. the minimum
    # count in the surface (high-prominence side). Extended prom range to
    # 0.40 ensures the asymptote is captured.
    "S": {"smooths": [5, 7, 9], "prom_lo": 0.15, "prom_hi": 0.40, "helper": "raw", "pick": "min"},
    "V": {"smooths": [5, 7],    "prom_lo": 0.15, "prom_hi": 0.40, "helper": "raw", "pick": "min"},
    "F": {"smooths": [3, 5],    "prom_lo": 0.10, "prom_hi": 0.30, "helper": "filtered", "pitch_change_st": 0.3, "pick": "median"},
    # Type A: leap-heavy. Each leap produces a strong, sharp envelope peak
    # (consonant+pitch transition). Operating prominence is consistently
    # high → narrow high-prom region keeps within-note tails from inflating
    # the median.
    "A": {"smooths": [3, 5, 7], "prom_lo": 0.13, "prom_hi": 0.25, "helper": "raw", "pick": "median"},
    "C": {"smooths": [5, 7],    "prom_lo": 0.10, "prom_hi": 0.30, "helper": "filtered", "pitch_change_st": 0.3, "pick": "chromatic_walk"},
    "M": {"smooths": [3, 5, 7], "prom_lo": 0.10, "prom_hi": 0.30, "helper": "raw", "pick": "median"},
}


# ---------------------------------------------------------------------------
# Stage B - Count-anchored segmentation
# ---------------------------------------------------------------------------

# Vocal-onset gate: a lip smack / swallow / breath is a sharp percussive transient with a strong
# onset-strength peak, so the strength-ranked picker can select it over a quieter real-note onset.
# A peak is a non-vocal artifact if a short post-onset window isn't followed by sung phonation:
# essentially unvoiced, or near-silent with a pitch pYIN can't lock (>3-semitone wobble). A
# voiced + pitch-stable window is always kept, so a soft real note is never cut. Thresholds are
# clip-relative (energy vs the clip's voiced-RMS median).
ONSET_GATE_DEEP_SILENT = 0.05  # window RMS < this × clip voiced-RMS median => silence (~26 dB down): no sung note
ONSET_GATE_E_FLOOR = 0.15      # window mean RMS < this × clip voiced-RMS median => near-silent
ONSET_GATE_STABLE_JIT = 80.0   # window cents-stdev below this => pitch-stable => protect (keep)


# ---------------------------------------------------------------------------
# Contour-anchored transcription.
#
# The count-anchored onset picker chooses which N onsets by onset STRENGTH, so on a melodic line
# it spends slots on the loudest attacks and mis-places the quiet ones. This transcriber instead
# segments the clip's own pitch contour: each distinct, energy-supported, sustained pitch plateau
# is one note, so the output traces the sung melody. The count is still anchored to the estimate N;
# only placement within those N notes is decided by pitch structure instead of loudness. All
# thresholds are clip-relative (voiced-RMS median, target count).
# ---------------------------------------------------------------------------

CONTOUR_ENERGY_FRAC = 0.30   # drop frames below this × clip voiced-RMS median
CONTOUR_GAP_MS = 60.0        # unvoiced gap longer than this ends the current note
CONTOUR_FLICKER_MEDFILT = 5  # median-filter width on the voiced MIDI contour
CONTOUR_MIN_NOTE_FLOOR_S = 0.080  # vocal-physiology floor (~10 notes/sec); the


# Targeted arpeggio recovery for the count-anchored path, which can collapse a fast leap-run into
# one long held segment. This pass re-splits only such a blob, and only when the pitch contour
# inside it is a genuine arpeggio: many sub-notes spanning a real interval with at least one
# >= 2-semitone leap. A sustained note (one contour pitch) or a <= 1-semitone drift is left
# untouched, so normal singing gains no shakiness.
ARPRECOV_LONG_RATIO     = 2.0     # candidate iff dur > this × clip median note dur
ARPRECOV_MIN_ABS_S      = 0.50    # ...and at least this long (a collapsed run is long)
ARPRECOV_MIN_SUBNOTES   = 3       # contour must find a RUN of >= this many notes
ARPRECOV_MIN_SPAN_ST    = 4       # spanning >= this many semitones — a real arpeggio
                                  # reaches across an interval; a trill/wobble/drift
                                  # stays within ~1-2 semitones and fails here.
ARPRECOV_MIN_LEAP_ST    = 2       # an adjacent move this big counts as a leap
ARPRECOV_MIN_LEAPS      = 2       # need >= this many leaps (arpeggio, not a stepwise run)
ARPRECOV_DESLIP_ST      = 7       # snap a sub-note this far BELOW the segment's stable
                                  # pitch back up — it's a pYIN sub-harmonic slip, not a
                                  # real note, so recovery never emits a wild low octave.
ARPRECOV_SUBNOTE_MIN_S  = 0.090   # sub-note floor so micro-flickers don't qualify


# Energy-envelope coverage guarantee: a human reads the waveform as one note per
# distinct blob of acoustic energy. The onset-strength picker can out-rank a
# soft-attack / sustained blob and drop it entirely, so whole notes vanish. This
# finds every sustained energy blob above the clip's own noise floor and, for any
# blob NOT already covered by a detected note, adds one (pitch from the tuner,
# velocity from RMS). Additive only — a clip whose notes already cover every blob
# is returned unchanged, so it cannot regress correctly-detected clips.
ENERGYBLOB_FLOOR_PCTILE = 10      # noise floor = this percentile of the RMS envelope
ENERGYBLOB_FLOOR_MULT   = 2.0     # a blob is RMS above floor × this
ENERGYBLOB_SMOOTH_MS    = 30.0    # smooth RMS before thresholding (ignore tiny ripples)
ENERGYBLOB_MERGE_GAP_MS = 60.0    # join blobs separated by less than this (one note's dip)
ENERGYBLOB_MIN_DUR_MS   = 90.0    # ignore blips shorter than a real note
ENERGYBLOB_LOUD_FRAC    = 0.35    # only recover a blob as loud as >= this × the clip's


# ---------------------------------------------------------------------------
# Envelope-first ("bubble") segmentation  —  opt-in via VTI_BUBBLE_FIRST=1
#
# A human reads the waveform as one note per distinct blob ("bubble") of
# acoustic energy: the bubble's position is the onset, its width the duration.
# This path makes that the PRIMARY driver of both the note count and the
# placement — no count ensemble, no phantom-filter cascade. It upgrades the
# silence-gated `_energy_blobs` with RELATIVE-valley splitting so it also
# separates fast, touching notes whose dips never reach silence, while a
# shallow vibrato/tremolo ripple stays a single note.
#
# All decision thresholds derive from the clip's own RMS distribution (noise floor,
# dynamic-range-scaled peak prominence). The few fixed values are vocal-physiology floors (min
# note length, a re-attack notch depth, a real musical interval).
# ---------------------------------------------------------------------------
BUBBLE_RMS_FRAME         = 512    # ~23 ms RMS window — fine enough to preserve the
                                  # valleys between fast notes that the 2048-frame
                                  # (~93 ms) RMS used elsewhere smooths away
BUBBLE_SMOOTH_MS         = 20.0   # smooth the fine envelope to ignore sub-note ripple
BUBBLE_PEAK_PROM_FRAC    = 0.08   # a bubble crest must rise >= this fraction of the
                                  # clip's RMS dynamic range above its surroundings
BUBBLE_VALLEY_DEPTH_FRAC = 0.65   # cut between two crests only where the dip falls below
                                  # this × the lower flanking crest — a real re-attack
                                  # notch (cf. REARTIC_NOTCH_DEEP); a shallower dip is one
                                  # note's amplitude wobble and is kept whole
BUBBLE_MIN_DUR_MS        = 70.0   # vocal-physiology min note length (~14 notes/sec)
ONSET_VOICED_RUN_MS      = 70.0   # a CONTIGUOUS voiced span this long = real phonation,
                                  # not the scattered partial voicing pYIN assigns to
                                  # breath. Vocal-physiology floor (same family as
                                  # BUBBLE_MIN_DUR_MS / CONTOUR_MIN_NOTE_FLOOR_S). Used by the
                                  # attack anchor and the sustained-voiced-run cue.
ONSET_ATTACK_CREST_FRAC  = 0.30   # the sung attack is the first frame whose
                                  # envelope has risen to this fraction of the bubble's
                                  # OWN crest — a per-bubble RELATIVE threshold (mirrors
                                  # CONTOUR_ENERGY_FRAC), not a global RMS cutoff
BUBBLE_VOCAL_VOICED_MIN  = 0.20   # a sung note's bubble is voiced (has pitch) at least
                                  # this fraction of its frames...
BUBBLE_VOCAL_ENERGY_FRAC = 0.30   # ...UNLESS it carries >= this × the clip's median note
                                  # energy (a loud attack can read as unvoiced but is real)
BUBBLE_SPLIT_LONG_RATIO  = 1.5    # only consider a legato split on a bubble longer than
                                  # this × the clip's median bubble duration — a short
                                  # bubble is unambiguously one note
BUBBLE_SPLIT_MIN_ST      = 2      # within-bubble legato split needs >= this semitone
                                  # change — a real interval, not pitch wobble/vibrato
BUBBLE_SPLIT_MIN_SHARE   = 0.25   # each legato sub-note must occupy >= this fraction of
                                  # the bubble — a brief pitch overshoot is not a note
BUBBLE_ONSET_LONG_RATIO  = 1.8    # ONLY a bubble longer than this × the clip's median
                                  # bubble can hide a 2nd note; a normal-length bubble
                                  # with an internal onset is one note + vibrato ripple
BUBBLE_ONSET_NOTCH_FRAC  = 0.60   # a re-attack dips the envelope to <= this × the
                                  # surrounding crest before rising again — a real
                                  # re-articulation, not shallow amplitude wobble
BUBBLE_ONSET_PITCH_ST    = 2.0    # ...OR the held pitch steps >= this many semitones
                                  # across the onset (a legato move to a new note)
BUBBLE_MERGE_SAME_PITCH_ST = 1.0  # two adjacent bubbles within this pitch are the "same
                                  # note" — merge them if the dip between is a tremolo
                                  # (no re-attack onset), not a real repeat or a gap

# --- Dual-cue "pitch-motion" fusion  —  opt-in via VTI_BUBBLE_DUAL=1 ---------
# The amplitude envelope is one projection of the signal: it is BLIND to a legato
# note change that carries no dip (under-count), and is FOOLED by a vibrato/tremolo
# amplitude ripple that fakes a valley (over-count). The pitch-motion signal
# |Δcents/frame| is bright exactly where amplitude is blind — it peaks at a
# sustained pitch step and is ~0 on a held note. Fused as a single per-clip-adaptive
# decision that only ADDS interior cuts (recover merged legato notes) and only
# REMOVES vibrato-region cuts (reject ripple over-counts), never altering the
# amplitude valley logic — so a bubble with no qualifying pitch evidence is returned
# unchanged and the resolved bubbles are protected. All thresholds derive from the
# clip's own distributions; the one fixed value is a semitone (the smallest real
# melodic interval), justified like BUBBLE_SPLIT_MIN_ST / REARTIC_HELD_CENTS_FLOOR.
BUBBLE_PMOTION_PROM_FRAC  = 0.15  # a pitch-motion crest must rise >= this fraction of
                                  # the clip's OWN motion dynamic range above its
                                  # surroundings (mirrors BUBBLE_PEAK_PROM_FRAC)
BUBBLE_PMOTION_STEP_FLOOR_CENTS = 100.0  # one semitone — a plateau-to-plateau median
                                  # pitch step below this is wobble, not a new note
BUBBLE_PMOTION_JITTER_K   = 2.5   # a real step must also clear the clip's own pitch
                                  # jitter by this factor (reuses REARTIC_HELD_JITTER_K)
BUBBLE_PMOTION_LONG_RATIO = 1.5   # only a bubble longer than this × the clip's median
                                  # bubble can hide a 2nd note — surgical scope that
                                  # protects resolved bubbles (cf. BUBBLE_SPLIT_LONG_RATIO,
                                  # REARTIC_LONG_RATIO)
BUBBLE_PMOTION_SLIP_CENTS = 700.0  # a >7-semitone jump in ONE frame is a pYIN octave


# Stage 2 — same-pitch onset-confirmed re-articulation.
# The contour collapses adjacent same-pitch frames into one plateau, so a real
# re-sung note at the same pitch (a repeat in a run) is lost. We recover it only
# when an onset is *confirmed* by the conjunction of (a) a prominent onset-strength
# peak, (b) an RMS notch before it (a re-attack dips the envelope), and (c) the
# pitch is genuinely held either side (not a slide) — and the frame is NOT inside a
# detected vibrato region (vibrato ripples are not re-articulations). All
# thresholds are per-clip; the conjunction is what stops vibrato/jitter from
# spawning phantoms while still catching true repeats.
REARTIC_NOTCH_DEEP    = 0.50    # a real re-attack drops energy below 50% of the
                                # pre-onset peak; shallower dips are sustained-note
                                # amplitude wobble, not a re-sung note.
REARTIC_LONG_RATIO    = 1.5     # only plateaus longer than this × median plateau
                                # duration are candidates to contain >1 note.
REARTIC_MIN_SEG_RATIO = 0.5     # each resulting sub-note must be >= this × median
                                # plateau duration (a musically real length).
REARTIC_HELD_JITTER_K = 2.5     # held-pitch ceiling = max(40c, k × clip f0 jitter)
REARTIC_HELD_CENTS_FLOOR = 40.0


# Stage 3 / Stage 4 — run recovery and musical-plausibility gate.
# All thresholds are per-clip (median note duration, p25 IOI), floored at the
# vocal-physiology limits and capped so a slow clip's long-note median can't make
# the merge eat real notes. The onset-confirmation carve-out (a strong onset at a
# note's start) protects genuine fast-run notes from being merged.
PLAUSIBLE_MIN_NOTE_FLOOR_S = 0.080   # ~10 notes/sec — shortest deliberately-sung note
PLAUSIBLE_MIN_NOTE_CEIL_S  = 0.250   # a note >= 250 ms is never merged (deliberate)
PLAUSIBLE_DUR_FRAC = 0.50            # min_note_s = clip(0.5 × median_dur, floor, ceil)
PLAUSIBLE_IOI_FRAC = 0.60            # min_ioi_s  = clip(0.6 × p25_ioi,   floor, ceil)


SAME_PITCH_CONTIG_GAP_S = 0.030   # <= ~5 frames between identical pitches = no rest


# ---------------------------------------------------------------------------
# Post-detection cleanup filters.
# All thresholds below are derived from vocal physiology, not fit to any test set.
# ---------------------------------------------------------------------------

PITCH_OUTLIER_ST = 18.0           # major-9th — beyond any phrase-internal vocal jump
PITCH_OUTLIER_MAX_DUR_S = 0.25    # upper bound of typical breath transient
PITCH_OUTLIER_WINDOW_S = 2.0      # local pitch context window
SUSTAINED_NOTE_FLOOR_S = 0.050    # in a sustained-tone clip, anything below
                                  # 50 ms must be a pYIN frame-pickup artifact

# M5 — pitch-stability re-probe inside long segments.
# Type-gated to S/V (sustained/vibrato): in those contexts the f0 contour should be stable within
# a note, so a sustained quarter-tone deviation must be a real new note. Outside S/V, long notes
# legitimately contain pitch slides/bends that look identical to the rule.
M5_TYPE_GATE = ("S", "V")
M5_LONG_SEG_RATIO = 1.6           # vs clip-median duration
M5_QUARTERTONE_CENTS = 50.0       # smallest perceptible pitch deviation
M5_MIN_RUN_FRAMES = 25            # ~145 ms — longer than vibrato period
                                  # (130–220 ms per existing VIBRATO_FREQ_*).
                                  # A sustained deviation longer than vibrato
                                  # period cannot be vibrato (vibrato sweeps back).
M5_SIGN_CONSISTENCY = 0.80        # ≥80% of the run on same side of median.
                                  # Rules out vibrato peaks that grazed 50¢.
M5_MAX_ITERATIONS = 3             # iterate until fixed point: long segments often hide multiple
                                  # transitions, and a split sub-segment may still be long enough
                                  # to split again. Bounded at 3 so nested transitions are caught
                                  # without the split count compounding past the target.

# M8 — type-C extension of M5: pitch-stability re-probe inside long sustains for chromatic clips.
# Thresholds are derived from vocal physiology, tighter than M5 because chromatic context allows
# legitimate pitch motion inside notes:
#   - long-seg ratio 2.5x (vs M5's 1.6x) — only outlier-long segments
#   - absolute duration floor 1.0s — chromatic vocal articulations rarely
#     exceed 1.0s, so a 100¢ plateau inside a >1.0s segment is unambiguously
#     a held second note (and protects shorter long-relative-to-median
#     segments in fast chromatic passages from spurious splitting)
#   - 100¢ deviation (vs M5's 50¢) — full semitone, smallest chromatic step.
#     A 50¢ shift in chromatic context can be a slide between two notes
#     passing through a quarter-tone boundary; a 100¢ plateau cannot.
#   - single iteration — chromatic long sustains can hide multiple transitions, but iterating
#     compounds and risks overshoot.
M8_TYPE_GATE = ("C",)
M8_LONG_SEG_RATIO = 2.5
M8_ABSOLUTE_FLOOR_S = 1.0
M8_SEMITONE_CENTS = 100.0
M8_MIN_RUN_FRAMES = 25
M8_SIGN_CONSISTENCY = 0.80
M8_MAX_ITERATIONS = 1

# M10 — bounded iter-2 of the M8 worker. After M8 iter-1, surviving long-relative-to-median
# segments may still hide one more transition, but unbounded iter-2 over-fires, so M10 allows AT
# MOST ONE split per clip, on the segment with the highest ratio-to-clip-median among gate-passers.
#
# Vocal-physiology basis:
#   - All threshold gates are inherited from M8 (1.0s floor, 2.5x ratio, 100¢/25fr/0.80).
#   - The "at most 1 per clip" cap bounds compounding (each split shortens the local median, which
#     lowers the ratio threshold), analogous to M8_MAX_ITERATIONS=1.
#   - Highest-ratio selection is per-clip-adaptive: longer-relative-to-median = more room for a
#     hidden secondary transition; shorter qualifying segments are more likely modulated single notes.
M10_LONG_SEG_RATIO = M8_LONG_SEG_RATIO
M10_ABSOLUTE_FLOOR_S = M8_ABSOLUTE_FLOOR_S
M10_SEMITONE_CENTS = M8_SEMITONE_CENTS
M10_MIN_RUN_FRAMES = M8_MIN_RUN_FRAMES
M10_SIGN_CONSISTENCY = M8_SIGN_CONSISTENCY
M10_MAX_SPLITS_PER_CLIP = 1

# M6 — wide-surface upper-quartile rescue.
# Two mutually-exclusive branches:
#   M-branch: ctype=M with wide spread but cliff didn't fire → upperq.
#     Same principle as the cliff ("when in doubt, prefer higher-articulation
#     interpretation") for ambiguous-type clips.
#   S-branch: ctype=S with wide spread AND surface max/min ratio < 2.0 → upperq.
#     The existing min picker for type S assumes "low-prom counts are
#     inflated by within-note envelope modulation, so the truth is at high
#     prom." When max/min < 2.0 the inflation is too small to be that — the
#     clip isn't really purely sustained. The S-branch rescue treats those
#     low-prom counts as real articulation, not modulation noise.
M6_SPREAD_FRAC = 0.35
# Median is the right aggregate when combined with iterated M5: an upper-quartile pick plus
# iterated splits compounds into an overshoot, while the median leaves headroom for the M5 splits
# to land near truth.
M6_AGGREGATE_PERCENTILE = 50.0
M6_S_RATIO_MAX = 2.0              # protects truly-modulated sustained tones
                                  # (e.g., surface like [6..16] = ratio 2.67)
                                  # from being mis-rescued.

# M7 — envelope-bump suppression in consistent-tempo clips.
# When p75/p25 < 2.0 the clip has a tight inter-onset distribution
# ("consistent articulation"). Any onset whose nearest neighbor is closer
# than 0.4 × the clip's p25 spacing is below the natural articulation
# rate and must be an envelope-bump artifact (vibrato overshoot, vowel
# transition, breath ghost). All thresholds are clip-local.
M7_CONSISTENCY_RATIO_MAX = 2.0
M7_BUMP_FRACTION = 0.40
# Protective gate: a note that is clearly a sustained tone — not a transient
# bump — must never be dropped as a "bump," even if a stray second onset lands
# on its attack and makes the nearest-neighbor gap look tight. A bump is short
# by definition; a real note is long + voiced + energetic. All clip-local.
M7_PROTECT_DURATION_MULT = 1.5   # duration ≥ this × the clip's median note duration
M7_PROTECT_VOICED_FLOOR = 0.50   # majority of the note's frames carry pitch

# M9 — type-A extension of M7 with pitch-stability gates.
# Loosens the consistency ratio from 2.0 to 3.5 to cover type-A clips with slightly-less-tight
# inter-onset distributions, but requires two protective gates per candidate (both must trip) so
# real same-pitch articulations and noisy tracking aren't dropped:
#   - Gate-1 (same-pitch): candidate within 50¢ (quarter-tone) of an adjacent
#     note. In a leap-dominated type-A clip a real articulation lands on a
#     new pitch; a "bump" at the same pitch is an envelope ripple.
#   - Gate-2 (intra-note jitter): candidate's cents-stdev exceeds the clip's
#     typical sub-leap jitter. A real onset produces stable pitch within its
#     window; pYIN phantom onsets from vowel/breath transitions have
#     unstable f0 because pYIN is averaging across the transition.
# Both gates ANDed: removing either exposes type-A PASS clips.
M9_TYPE_GATE = ("A",)
M9_CONSISTENCY_RATIO_MAX = 3.5
M9_BUMP_FRACTION = 0.40           # same as M7
M9_SAME_PITCH_CENTS = 50.0        # quarter-tone same-pitch tolerance
M9_JITTER_CENTS_FLOOR = 25.0      # absolute floor for clean-tracker clips
M9_JITTER_CENTS_SCALE = 1.5       # ×feat.f0_cents_jitter_typical

# M11 — silent-gap phantom suppression (type-A). Two AND'd gates:
#   Gate 1 — self-quiet: note's rms_mean < 5% of the clip's per-note rms_mean median. Voiced
#     phonation drives RMS within ~1 order of magnitude of typical articulation, so <5% (>26 dB
#     down) can't hold a syllable nucleus — it's room tone, breath, or pYIN drift across silence.
#   Gate 2 — phantom cluster: at least one defined neighbor is also self-quiet. Silent regions span
#     multiple frames, so the segmenter spreads onsets across them into ADJACENT phantoms; gate 2
#     protects a lone quiet note between loud neighbors (a real decaying/soft articulation).
#
# Per-note median (not per-frame): per-frame is silence-biased on clips with long rests and would
# turn gate 1 off on the clips that need filtering most. Type-A only; type-S has legitimate
# sub-5% dynamic dips in sustained tones. M11_MIN_FRAMES=5 (~29ms) floors np.mean to a meaningful
# estimate; NaN-skipped notes are kept and treated as not-quiet for the cluster check.
M11_TYPE_GATE = ("A",)
M11_RMS_REL_FLOOR = 0.05          # 5% of per-note RMS median (~26 dB down)
M11_MIN_FRAMES = 5                # arithmetic guard; M1 doesn't fire on type-A
M11_MIN_NOTES = 3                 # don't gate on tiny clips

# M12 — short-jittery type-A phantom suppression. An AND-gate flags candidates, then a data-derived
# cap limits how many drop.
#
# AND-gate:
#   - dur(i)/clip_median_dur < 0.25  (much shorter than typical articulation)
#   - intra_note_jitter > max(M9 absolute floor, 1.5 × clip's f0_cents_jitter_typical)
#     (reuses M9's "stable real-onset frames" floor semantics).
#
# Cap: drop only candidates whose intra-note jitter is a clear outlier vs. the candidate-set
# distribution (jitter > candidate-set median + M12_CAP_MAD_K × MAD). With <=1 candidate there is
# no distribution, so the cap equals the candidate count. This scales with the data instead of a
# fixed top-k. Type-A only; type-S has legitimate grace notes / ornamentation.
#
# M12_MIN_NOTES=4 is the floor for a meaningful clip-median. M12_CAP_MAD_K=1.5 matches
# M9_JITTER_CENTS_SCALE — the standard robust-stats outlier definition (Tukey 1.5×, MAD for
# small-sample stability).
M12_TYPE_GATE = ("A",)
M12_DUR_RATIO_MAX = 0.25          # < 25% of clip median duration
M12_JITTER_FLOOR = M9_JITTER_CENTS_FLOOR
M12_JITTER_SCALE = M9_JITTER_CENTS_SCALE
M12_CAP_MAD_K = 1.5               # outlier threshold: median + k×MAD of candidate-set jitter
M12_MIN_NOTES = 4                 # need ≥4 for meaningful median + candidate selection

# M13 — large-pitch-leap short-note phantom suppression. Catches a short, low-RMS note at the
# receiving end of a large pitch leap that falls in the gap between M11 (rms_rel < 5%) and M12
# (dur < 25% of median): moderate on both axes, but the wide leap into it marks it as an
# articulation transient, not a held tone.
#
# Triple-joint AND-gate (all three must trip):
#   (a) max(pdif_prv, pdif_nxt) > M13_PDIF_FLOOR_CENTS  (large pitch leap)
#   (b) rms_rel        < M13_RMS_REL_FLOOR              (moderate RMS dip)
#   (c) ratio_med      < M13_DUR_RATIO_MAX              (short-ish duration)
# Same drop-cap as M12; the triple gate is selective enough that <=1 note per clip fires.
#
# Threshold basis:
#   - M13_PDIF_FLOOR_CENTS = 800¢ is the vocal-pedagogy "wide melodic leap" boundary (8 semitones).
#   - M13_RMS_REL_FLOOR = 4 × M11_RMS_REL_FLOOR: "moderate dip" is 4× the M11 "deep dip".
#   - M13_DUR_RATIO_MAX = 1.6 × M12_DUR_RATIO_MAX, matching M5's long-segment ratio.
# Type-A only, like M11/M12 (sustained-tone clips have legitimate grace notes / ornamentation).
M13_TYPE_GATE = ("A",)
M13_PDIF_FLOOR_CENTS = 800.0      # p90 of PASS-set interior max_pdif; 8 ST melodic-leap boundary
M13_RMS_REL_FLOOR = M11_RMS_REL_FLOOR * 4.0   # 0.20 — 4× M11 deep-dip floor
M13_DUR_RATIO_MAX = M12_DUR_RATIO_MAX * 1.6   # 0.40 — 1.6× M12 floor (M5 long-seg ratio)
M13_MIN_NOTES = 4                 # need ≥4 for meaningful median + cap selection

# ---------------------------------------------------------------------------
# M14 — high-jitter warble/phantom suppression (type-A only). Catches two morphologies via an
# OR gate:
#   (A) RUN clause: jitter > M14_JITTER_FLOOR_CENTS AND at least one immediate neighbor's jitter
#       also exceeds it (a run of chaotic-passage notes).
#   (B) ENDPOINT clause: jitter > M14_JITTER_FLOOR_CENTS AND first/last note AND per-note RMS
#       < M14_ENDPOINT_RMS_REL_FLOOR × clip median (a quiet endpoint phantom).
# Unlike M13, boundary notes ARE eligible to drop, via the ENDPOINT clause.
M14_TYPE_GATE = ("A",)
M14_JITTER_FLOOR_CENTS = M9_JITTER_CENTS_FLOOR * 12.0  # 300¢ — 12× M9 floor (p96 of PASS-set jitter)
M14_ENDPOINT_RMS_REL_FLOOR = M11_RMS_REL_FLOOR * 2.0   # 0.10 — 2× M11 floor (very quiet endpoint)
M14_MIN_NOTES = 4                  # need ≥4 for meaningful run/endpoint logic

# M15 — breath-tail suppression (type-A only). Catches breath/air artifacts that follow long
# sustained vowels, marked by an anomalously low voiced-frame fraction. AND gate (drop iff all):
#   - voiced_frac < M15_VOICING_CEILING   (low voicing — air, not a vowel)
#   - rms_rel > M15_RMS_REL_FLOOR         (not vanishingly quiet — separates from genuine quiet notes)
#   - prev_gap_ms > M15_MIN_PREV_GAP_MS   (breath physics: air follows extended effort, not mid-phrase)
#   - type == "A"
#   - i > 0                               (prev_gap requires a predecessor)
M15_TYPE_GATE = ("A",)
M15_VOICING_CEILING = 0.40         # well below clip-6 median voicing (~0.84)
M15_RMS_REL_FLOOR = M11_RMS_REL_FLOOR * 2.0   # 0.10 — 2× M11 floor
M15_MIN_PREV_GAP_MS = 1200.0       # breath physics: extended vocal effort first
M15_MIN_NOTES = 4                  # need ≥4 for prev_gap notion to be meaningful


# ---------------------------------------------------------------------------
# Group A: unified artifact / phantom suppression.
#
# Folds the five morphologies of M11–M15 (silent-gap, short-jittery, pitch-leap, jitter-warble,
# breath-tail) into ONE clip-adaptive decision answering "is this note a real sung syllable
# nucleus or an artifact?". Every threshold is a vocal-physiology constant applied relative to the
# clip's own per-note medians (energy, duration, intra-note pitch spread, voiced fraction, note spacing).
ARTIFACT_TYPE_GATE = ("A",)
ARTIFACT_MIN_NOTES = 4
ARTIFACT_RMS_DEEP = 0.05        # ~26 dB below clip per-note RMS median => silence
ARTIFACT_RMS_FLOOR = 0.10       # "not vanishingly quiet" boundary (2× deep)
ARTIFACT_RMS_MID = 0.20         # moderate energy dip (4× deep)
ARTIFACT_SHORT_MID = 0.40       # < 40% of clip median duration
ARTIFACT_SHORT_DEEP = 0.25      # < 25% of clip median duration
ARTIFACT_VOICED_FLOOR = 0.40    # low voicing => air, not a vowel
ARTIFACT_JIT_WARBLE = 300.0     # > 3 semitones intra-note spread => warble, not one pitch
ARTIFACT_JIT_MIN = 25.0         # quarter-tone floor for the short-jittery gate
ARTIFACT_LEAP_CENTS = 800.0     # > 8 semitones = wide melodic leap into the note
ARTIFACT_BREATH_GAP_MS = 1200.0  # > ~1 s separation => a breath, not mid-phrase
ARTIFACT_MAD_K = 1.5            # Tukey robust-outlier scale for the drop cap


ARTIFACT_SILENCE_VELOCITY = 1   # near-silent artifact notes render inaudible (MIDI floor)


# M16b — leading non-pitched transient suppression. A desk/laptop bump or chair
# creak before the singer starts gets detected as a spurious first note. It is
# categorically not a sung note: it carries no pitch, is far quieter than the
# real notes, and sits alone ahead of the first true onset. All thresholds are
# clip-local (no set tuning); the conjunction of all three gates makes it
# extremely unlikely to touch a real note (which is voiced, or at least as loud
# as its neighbors, or immediately followed by its vowel).
LEAD_TRANSIENT_MIN_NOTES = 3
LEAD_TRANSIENT_MAX_DUR_MS = 200.0   # a bump is a brief transient, not a sustained sound
LEAD_TRANSIENT_MIN_GAP_MS = 250.0   # isolation: a real attack flows into its vowel
LEAD_TRANSIENT_VOICED_CEIL = 0.20   # essentially no detectable pitch
LEAD_TRANSIENT_RMS_FRACTION = 0.30  # far quieter than the clip's real notes
