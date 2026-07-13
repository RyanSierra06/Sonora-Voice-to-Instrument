from typing import List, Optional, Tuple

import librosa
import numpy as np
from scipy.signal import find_peaks

from .params import (
    FMAX,
    FMIN,
    FRAME_DURATION,
    HOP_LENGTH,
    M16_BYPASS_RMS_SUPPORT_FLOOR,
    M6_AGGREGATE_PERCENTILE,
    M6_SPREAD_FRAC,
    M6_S_RATIO_MAX,
    MIN_NOTE_SPACING_MS,
    ONSET_FILT_RMS_DIP_FRAC,
    PROM_GRID_FULL,
    R23_CELL_RATIO_MAX,
    R23_CELL_RATIO_MIN,
    R23_VOICING_RATIO,
    R25_AUG_AGGREGATE_PCT,
    R25_AUG_TAIL_MIN_CELLS,
    TYPE_OPERATING,
)
from .clip_features import ClipFeatures, _classify_type, _extract_clip_features
from .count_ensemble import _onset_count_filtered, _onset_count_raw
from .multiband import _R23_LAST_AUDIT_FRAME
from .vocal_features import _detect_vibrato_regions

def _pick_widest_plateau(
    surface: dict, smooths_pref: List[int], strategy: str = "median"
) -> Tuple[int, int, int, float, float]:
    """Pick the representative count from the (smooth, prom) operating-region surface.

    Strategies (selected per-type by acoustic principle):
      - "median": median count across the surface — the central tendency
        for music where typical (mid-prom) settings reflect the true count.
        Used for A, F, M types.
      - "min":    minimum count in the surface — the asymptotic count when
        prominence filtering is aggressive. Used for S/V types because
        sustained tones have within-note envelope modulation that surfaces
        at low prominence; the right count is what survives aggressive
        filtering.
      - "max":    maximum count in the surface — the count when filtering
        is most permissive. Useful for fast-articulation rescue paths
        when truth is at the low-prom edge.
      - "chromatic_walk": median pick + narrow-valley-aware right-walk.
        Used for type C. Type-C clips are step-rate-dominated (chromatic
        passages), where soft consecutive onsets emerge at lower prominence.
        When the median falls into a STRICT narrow valley between two wider
        flanking plateaus (i.e. w[c-1] > w[c] AND w[c+1] > w[c]), truth
        typically sits on the higher-count side because chromatic surfaces
        right-skew at the supported-plateau tail. The rule: walk right from
        the median while plateau width >= 2, stopping at the rightmost
        count whose plateau is still supported. For type-C surfaces without
        the strict-valley signature this falls through to plain median —
        a no-op when the median pick is already correct.

    Returns (count, plateau_width, smooth, prom_lo, prom_hi).
    """
    if not surface:
        return (1, 0, 0, 0.0, 0.0)

    all_counts = list(surface.values())
    if strategy == "min":
        chosen = int(min(all_counts))
    elif strategy == "max":
        chosen = int(max(all_counts))
    else:  # "median" or "chromatic_walk" (derives walk from median anchor)
        chosen = int(round(float(np.median(all_counts))))

    # chromatic_walk: detect strict-narrow-valley around the chosen count;
    # if present, walk right while plateau width >= 2. See docstring for
    # the acoustic principle (chromatic right-skew). For non-valley
    # surfaces, `chosen` is left unchanged and the rest of the picker
    # reports its plateau identically to plain "median".
    if strategy == "chromatic_walk":
        wbc: dict = {}
        for smooth in smooths_pref:
            proms_at = sorted(p for (s, p) in surface if s == smooth)
            if not proms_at:
                continue
            counts_at = [surface[(smooth, p)] for p in proms_at]
            i = 0
            while i < len(counts_at):
                j = i + 1
                while j < len(counts_at) and counts_at[j] == counts_at[i]:
                    j += 1
                c = counts_at[i]
                w = j - i
                if w > wbc.get(c, 0):
                    wbc[c] = w
                i = j
        w_chosen = wbc.get(chosen, 0)
        if wbc.get(chosen - 1, 0) > w_chosen and wbc.get(chosen + 1, 0) > w_chosen:
            cur = chosen
            while wbc.get(cur + 1, 0) >= 2:
                cur += 1
            chosen = cur

    # Report the widest plateau matching `chosen` (for diagnostics).
    best_width = 0
    best_smooth = smooths_pref[0] if smooths_pref else 0
    best_lo = 0.0
    best_hi = 0.0
    for smooth in smooths_pref:
        proms = sorted(p for (s, p) in surface if s == smooth)
        if not proms:
            continue
        counts = [surface[(smooth, p)] for p in proms]
        i = 0
        while i < len(counts):
            j = i + 1
            while j < len(counts) and counts[j] == counts[i]:
                j += 1
            if counts[i] == chosen and (j - i) > best_width:
                best_width = j - i
                best_smooth = smooth
                best_lo = proms[i]
                best_hi = proms[j - 1]
            i = j

    return (chosen, best_width, best_smooth, best_lo, best_hi)


def _picker_narrow_plateau_audit(
    *,
    chosen_count: int,
    surface: dict,
    onset_env: np.ndarray,
    voiced: np.ndarray,
    rms: np.ndarray,
    clip_voiced_ratio: float,
    min_spacing_frames: int,
) -> Tuple[bool, str, int]:
    """R23 — return (promote, reason, frame_extra). Type-A only audit.

    Promote chosen_count → chosen_count+1 iff all three per-clip-relative
    gates pass. Each gate short-circuits with a reason string so the
    verifier can log which gate blocked promotion per clip.

    Strategy: identify the "extra" peak the way `_pick_top_n_onsets`
    would — find_peaks on raw onset_env at min_spacing, ranked by raw
    onset_env value, take rank-N+1. This guarantees the audited frame
    matches the one downstream segmentation will use.

    `frame_extra` is -1 when promotion is denied.
    """
    if chosen_count <= 0:
        return False, "no_chosen_count", -1

    # Gate 1: operating-region cell-count balance for N vs N+1.
    cell_at_chosen = sum(1 for v in surface.values() if v == chosen_count)
    cell_at_next = sum(1 for v in surface.values() if v == chosen_count + 1)
    if cell_at_chosen == 0:
        return False, "no_cells_at_chosen", -1
    cell_ratio = cell_at_next / cell_at_chosen
    if cell_ratio < R23_CELL_RATIO_MIN:
        return False, f"cell_min(ratio={cell_ratio:.2f},next={cell_at_next},chosen={cell_at_chosen})", -1
    if cell_ratio > R23_CELL_RATIO_MAX:
        return False, f"cell_max(ratio={cell_ratio:.2f},next={cell_at_next},chosen={cell_at_chosen})", -1

    # Identify the "extra" peak by matching the production picker
    # `_pick_top_n_onsets`: find_peaks on raw onset_env at min_spacing,
    # rank by onset_env value, take rank-N+1. This guarantees the audited
    # frame is the same one segmentation will actually use if promotion
    # proceeds — no divergence between audit evidence and downstream
    # processing.
    if onset_env.size == 0:
        return False, "empty_onset_env", -1
    peaks_raw, _ = find_peaks(onset_env, distance=max(1, min_spacing_frames))
    if peaks_raw.size < chosen_count + 1:
        return False, f"insufficient_raw_peaks({peaks_raw.size})", -1
    safe_peaks = np.minimum(peaks_raw, max(0, onset_env.size - 1))
    order = np.argsort(onset_env[safe_peaks])[::-1]
    chosen_frames = peaks_raw[order[:chosen_count]]
    frame_extra = int(peaks_raw[order[chosen_count]])

    # Gate 2: local voicing fraction around the extra peak.
    if voiced.size == 0 or clip_voiced_ratio <= 0:
        return False, "no_voicing_signal", -1
    vw = max(1, int(round(MIN_NOTE_SPACING_MS / 1000.0 / FRAME_DURATION)))
    lo = max(0, frame_extra - vw)
    hi = min(int(voiced.size), frame_extra + vw + 1)
    local_voiced = float(np.mean(voiced[lo:hi])) if hi > lo else 0.0
    if local_voiced < R23_VOICING_RATIO * clip_voiced_ratio:
        return False, f"voicing_gate(local={local_voiced:.2f},need>={R23_VOICING_RATIO * clip_voiced_ratio:.2f})", -1

    # Gate 3: RMS support — extra peak's RMS vs median RMS at the chosen
    # top-N peak frames (per-clip-relative reference set, no fixed
    # magnitude).
    if rms.size == 0:
        return False, "empty_rms", -1
    valid_chosen_frames = chosen_frames[(chosen_frames >= 0) & (chosen_frames < rms.size)]
    if valid_chosen_frames.size == 0:
        return False, "no_valid_chosen_frames", -1
    rms_med_chosen = float(np.median(rms[valid_chosen_frames]))
    if rms_med_chosen <= 0 or frame_extra < 0 or frame_extra >= rms.size:
        return False, "rms_ref_invalid", -1
    rms_support = rms[int(frame_extra)] / rms_med_chosen
    if rms_support < M16_BYPASS_RMS_SUPPORT_FLOOR:
        return False, f"rms_gate(support={rms_support:.2f})", -1

    return True, f"PROMOTE(cell={cell_at_next}/{cell_at_chosen}={cell_ratio:.2f},frame={frame_extra},voic={local_voiced:.2f},rms={rms_support:.2f})", frame_extra


def _build_count_surface(
    onset_env: np.ndarray,
    rms: np.ndarray,
    feat: ClipFeatures,
    voiced: np.ndarray,
    op: dict,
    min_spacing_frames: int,
    smooth_override: Optional[Tuple[int, ...]] = None,
) -> dict:
    """Evaluate the count surface across (smooth, prom) inside an operating region.

    R25 — when smooth_override is provided, the surface adds cells at the
    override smooths in addition to op["smooths"]. The union preserves every
    baseline cell (smooth_override is additive, never replacing); the M16
    augmented pass uses this to add bump-σ-matched narrow cells where the
    augmented bumps survive.
    """
    surface: dict = {}
    if smooth_override:
        smooths_iter = sorted(set(op["smooths"]) | set(int(s) for s in smooth_override))
    else:
        smooths_iter = list(op["smooths"])
    for smooth in smooths_iter:
        for prom in PROM_GRID_FULL:
            if not (op["prom_lo"] <= prom <= op["prom_hi"] + 1e-9):
                continue
            if op["helper"] == "raw":
                c = _onset_count_raw(onset_env, smooth, prom, min_spacing_frames)
            elif op["helper"] == "filtered":
                c = _onset_count_filtered(
                    onset_env, rms, feat.midi_smooth, voiced,
                    smooth=smooth,
                    prominence_frac=prom,
                    min_spacing_frames=min_spacing_frames,
                    window_frames=feat.window_frames,
                    pitch_change_st=op["pitch_change_st"],
                    lookback_frames=feat.lookback_frames,
                    rms_dip_frac=ONSET_FILT_RMS_DIP_FRAC,
                )
            else:
                c = _onset_count_raw(onset_env, smooth, prom, min_spacing_frames)
            surface[(smooth, prom)] = c
    return surface


def _estimate_count_dynamic(
    y: np.ndarray,
    sr: int,
    onset_env: np.ndarray,
    rms: np.ndarray,
    min_spacing_frames: int,
    f0: np.ndarray,
    voiced: np.ndarray,
    vibrato_regions: List[Tuple[int, int]],
    cep_peaks: Optional[np.ndarray] = None,
    smooth_override: Optional[Tuple[int, ...]] = None,
) -> Tuple[int, str, int, int, float, float, "ClipFeatures"]:
    """Single dynamic pipeline. Returns (count, type, plateau_width, smooth, prom_lo, prom_hi, feat).

    R25 — when smooth_override is provided, the count surface includes
    additional narrow-smooth cells (M16-augmented pass only). The
    `smooths_pref` passed to the picker is the union so chromatic_walk/
    median behave consistently across all cells.
    """
    feat = _extract_clip_features(y, sr, onset_env, rms, f0, voiced, vibrato_regions)
    ctype = _classify_type(feat)
    op = TYPE_OPERATING[ctype]

    surface = _build_count_surface(
        onset_env, rms, feat, voiced, op, min_spacing_frames,
        smooth_override=smooth_override,
    )
    if smooth_override:
        smooths_pref_union = sorted(set(op["smooths"]) | set(int(s) for s in smooth_override))
    else:
        smooths_pref_union = list(op["smooths"])
    count, width, smooth_chosen, prom_lo, prom_hi = _pick_widest_plateau(
        surface, smooths_pref=smooths_pref_union, strategy=op.get("pick", "median"),
    )

    # Type-M cliff rescue: for ambiguous-character clips, when the picker
    # lands far below the surface max, the count surface has a cliff
    # (low prominence catches many onsets, high prominence misses most).
    # The type classifier already failed to commit (hence M); when in doubt
    # the high-articulation interpretation is principled — under-counting
    # is musically worse than over-counting for transient material.
    if ctype == "M" and surface:
        surf_max = max(surface.values())
        if count < 0.5 * surf_max:
            count = surf_max
            # Re-locate plateau info for the new chosen count
            for sm in op["smooths"]:
                proms_at = sorted(p for (s, p) in surface if s == sm)
                if not proms_at:
                    continue
                counts_at = [surface[(sm, p)] for p in proms_at]
                i = 0
                while i < len(counts_at):
                    j = i + 1
                    while j < len(counts_at) and counts_at[j] == counts_at[i]:
                        j += 1
                    if counts_at[i] == count and (j - i) > width:
                        width = j - i
                        smooth_chosen = sm
                        prom_lo = proms_at[i]
                        prom_hi = proms_at[j - 1]
                    i = j

    # M6: wide-surface upper-quartile rescue.
    # Mutually exclusive with the M-cliff above.
    if surface:
        surf_vals = list(surface.values())
        surf_max = int(max(surf_vals))
        surf_min = int(min(surf_vals))
        spread_frac = (surf_max - surf_min) / max(surf_max, 1)
        ratio = surf_max / max(surf_min, 1)
        aggregate = int(round(float(np.percentile(surf_vals, M6_AGGREGATE_PERCENTILE))))
        # M-branch: cliff didn't fire (count was already >= 0.5*surf_max from picker)
        m_branch = (
            ctype == "M"
            and spread_frac > M6_SPREAD_FRAC
            and count >= 0.5 * surf_max   # cliff branch above already handled the opposite
            and aggregate > count
        )
        # S-branch: ratio gate ensures it's not a truly-modulated sustained tone
        s_branch = (
            ctype == "S"
            and spread_frac > M6_SPREAD_FRAC
            and ratio < M6_S_RATIO_MAX
            and aggregate > count
        )
        if m_branch or s_branch:
            count = aggregate
            # Re-locate plateau info for the new chosen count
            for sm in op["smooths"]:
                proms_at = sorted(p for (s, p) in surface if s == sm)
                if not proms_at:
                    continue
                counts_at = [surface[(sm, p)] for p in proms_at]
                i = 0
                while i < len(counts_at):
                    j = i + 1
                    while j < len(counts_at) and counts_at[j] == counts_at[i]:
                        j += 1
                    if counts_at[i] == count and (j - i) > width:
                        width = j - i
                        smooth_chosen = sm
                        prom_lo = proms_at[i]
                        prom_hi = proms_at[j - 1]
                    i = j

    # R23 — Type-A narrow-plateau picker audit. Promote N → N+1 only when
    # all three per-clip-relative evidence gates pass (op-region cell-
    # count balance, voicing, RMS). The extra peak is identified directly
    # from a surface op-region cell that produces N+1 peaks — the same
    # prominence threshold the picker uses. Restricted to Type A; for
    # Type C, chromatic_walk already handles the analogous case.
    # Always reset the audit channel at the start of each call so callers
    # see a clean per-call result via _r23_audit_consume().
    _R23_LAST_AUDIT_FRAME[0] = -1
    if ctype == "A" and surface:
        promote, _audit_reason, audit_frame = _picker_narrow_plateau_audit(
            chosen_count=count,
            surface=surface,
            onset_env=onset_env,
            voiced=voiced,
            rms=rms,
            clip_voiced_ratio=feat.voiced_ratio,
            min_spacing_frames=min_spacing_frames,
        )
        if promote:
            count += 1
            # Surface the audit-promoted frame so detect_notes can mark
            # the resulting note for cascade bypass.
            _R23_LAST_AUDIT_FRAME[0] = int(audit_frame)
            # Re-locate plateau info for the new chosen count
            for sm in op["smooths"]:
                proms_at = sorted(p for (s, p) in surface if s == sm)
                if not proms_at:
                    continue
                counts_at = [surface[(sm, p)] for p in proms_at]
                i = 0
                while i < len(counts_at):
                    j = i + 1
                    while j < len(counts_at) and counts_at[j] == counts_at[i]:
                        j += 1
                    if counts_at[i] == count and (j - i) > width:
                        width = j - i
                        smooth_chosen = sm
                        prom_lo = proms_at[i]
                        prom_hi = proms_at[j - 1]
                    i = j

    # R25 — type-A augmented-pass aggregate rescue (M6 analogue, gated to
    # smooth_override-bearing calls). The median picker anchors at the
    # baseline-dominant count even when bump-induced narrow-smooth cells
    # consistently produce higher counts. When the smooth_override signals
    # we are inside the M16 augmented pass (the only caller) AND the
    # upper-percentile aggregate exceeds the current count AND the tail
    # support is at least R25_AUG_TAIL_MIN_CELLS, promote to the aggregate. Per-clip-adaptive:
    # rests on M16's per-clip feature gate (required for smooth_override to be set) and the
    # surface's own tail cell distribution.
    if ctype == "A" and surface and smooth_override:
        surf_vals_r25 = list(surface.values())
        aggregate = int(round(float(np.percentile(surf_vals_r25, R25_AUG_AGGREGATE_PCT))))
        if aggregate > count:
            tail_cells = sum(1 for v in surf_vals_r25 if v >= aggregate)
            if tail_cells >= R25_AUG_TAIL_MIN_CELLS:
                count = aggregate
                # Re-locate plateau info for the new chosen count
                for sm in smooths_pref_union:
                    proms_at = sorted(p for (s, p) in surface if s == sm)
                    if not proms_at:
                        continue
                    counts_at = [surface[(sm, p)] for p in proms_at]
                    i = 0
                    while i < len(counts_at):
                        j = i + 1
                        while j < len(counts_at) and counts_at[j] == counts_at[i]:
                            j += 1
                        if counts_at[i] == count and (j - i) > width:
                            width = j - i
                            smooth_chosen = sm
                            prom_lo = proms_at[i]
                            prom_hi = proms_at[j - 1]
                        i = j

    # Ceiling sanity clamp: human vocal articulation tops out around 10 syllables/sec.
    # No floor clamp at this stage — voiced_segment_count is too sensitive (one note
    # often spans multiple voiced segments due to breath/consonant gaps), so using it
    # as a floor would over-count chronically. Sanity floor work can come later if
    # an under-count failure mode emerges.
    ceiling = max(1, int(feat.voiced_duration_s * 10))
    count = int(np.clip(count, 1, ceiling))

    return count, ctype, width, smooth_chosen, prom_lo, prom_hi, feat


def _estimate_count_fused(
    y: np.ndarray,
    sr: int,
    onset_env: np.ndarray,
    rms: np.ndarray,
    min_spacing_frames: int,
    f0: Optional[np.ndarray] = None,
    voiced: Optional[np.ndarray] = None,
    vibrato_regions: Optional[List[Tuple[int, int]]] = None,
    cep_peaks: Optional[np.ndarray] = None,
    smooth_override: Optional[Tuple[int, ...]] = None,
) -> Tuple[int, str, np.ndarray, np.ndarray, "ClipFeatures"]:
    """Single dynamic-pipeline count estimator.

    Replaces the prior 5-fixed-member classical ensemble. Classifies the clip
    by musical character (sustained / vibrato / fast / arpeggio / chromatic
    / mixed) from clip-local acoustic features, then picks the widest count
    plateau inside the type's operating region of (smooth, prominence).

    Returns (count, ctype, f0, voiced, feat). The latter three are surfaced
    so post-detection filters (M5 pitch-stability re-probe; M7 envelope-bump
    suppression) can reuse them without re-running pYIN or recomputing
    clip features.
    """
    if f0 is None or voiced is None:
        f0_local, _, _ = librosa.pyin(
            y, fmin=FMIN, fmax=FMAX, sr=sr, hop_length=HOP_LENGTH, fill_na=0.0,
        )
        voiced_local = (f0_local > 0) & np.isfinite(f0_local)
        f0 = f0_local
        voiced = voiced_local
    if vibrato_regions is None:
        vibrato_regions = _detect_vibrato_regions(f0, voiced, sr, HOP_LENGTH)

    count, ctype, _, _, _, _, feat = _estimate_count_dynamic(
        y, sr, onset_env, rms, min_spacing_frames,
        f0, voiced, vibrato_regions, cep_peaks,
        smooth_override=smooth_override,
    )
    return count, ctype, f0, voiced, feat
