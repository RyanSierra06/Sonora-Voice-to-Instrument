"""M7 — Tri-tracker consensus note counter.

Runs three independent pitch trackers — pYIN (passed in, already computed by
the classical pipeline), torchcrepe (tiny model, CPU), and torchfcpe (CPU) —
on the same preprocessed audio. Each tracker's f0 contour is median-filtered
and quantized to MIDI integers; "transitions" between consecutive distinct
voiced MIDI ints are counted.

Per-clip adaptation lives in the consensus rule: the tolerance is derived
from the existing classical ensemble's own spread on the clip, so tight
clips demand tight tracker agreement and ambiguous clips accept looser
agreement. There is no global constant tuned on a calibration set.

Models are loaded lazily via singletons and pre-warmed by importing this
module from `pipeline.py` so the audio path never pays cold-start.
All tracker code is wrapped in try/except — on any failure the consensus
slot returns None and `detect_notes` proceeds with the classical-only count.
"""

from __future__ import annotations

from typing import Optional, Tuple

import numpy as np

_FCPE_MODEL = None
_TORCHCREPE_AVAILABLE: Optional[bool] = None
_TORCHFCPE_AVAILABLE: Optional[bool] = None
_TORCH = None


def _ensure_torch():
    global _TORCH
    if _TORCH is None:
        import torch  # noqa: PLC0415

        _TORCH = torch
    return _TORCH


def _check_torchcrepe() -> bool:
    global _TORCHCREPE_AVAILABLE
    if _TORCHCREPE_AVAILABLE is None:
        try:
            import torchcrepe  # noqa: F401,PLC0415

            _TORCHCREPE_AVAILABLE = True
        except Exception:  # noqa: BLE001
            _TORCHCREPE_AVAILABLE = False
    return _TORCHCREPE_AVAILABLE


def _get_fcpe_model():
    global _FCPE_MODEL, _TORCHFCPE_AVAILABLE
    if _FCPE_MODEL is not None:
        return _FCPE_MODEL
    if _TORCHFCPE_AVAILABLE is False:
        return None
    try:
        import torchfcpe  # noqa: PLC0415

        _FCPE_MODEL = torchfcpe.spawn_bundled_infer_model(device="cpu")
        _TORCHFCPE_AVAILABLE = True
        return _FCPE_MODEL
    except Exception:  # noqa: BLE001
        _TORCHFCPE_AVAILABLE = False
        return None


def warmup() -> None:
    """Pre-load tracker models off the audio path. Never raises."""
    try:
        _check_torchcrepe()
        _get_fcpe_model()
    except Exception:  # noqa: BLE001
        pass


def _run_torchcrepe(y: np.ndarray, sr: int, hop_length: int) -> Optional[np.ndarray]:
    if not _check_torchcrepe():
        return None
    try:
        import torchcrepe  # noqa: PLC0415

        torch = _ensure_torch()
        audio_t = torch.from_numpy(y.astype(np.float32)).unsqueeze(0)
        f0_t, periodicity = torchcrepe.predict(
            audio_t,
            sr,
            hop_length=hop_length,
            fmin=65.0,
            fmax=1047.0,
            model="tiny",
            return_periodicity=True,
            device="cpu",
            pad=True,
        )
        f0 = f0_t.squeeze(0).cpu().numpy().astype(np.float64)
        per = periodicity.squeeze(0).cpu().numpy().astype(np.float64)
        # Per-clip adaptive voicing: use the median periodicity as the floor
        # (frames noticeably below the clip's own typical periodicity = unvoiced).
        # This avoids a fixed "periodicity > 0.21" gate.
        floor = float(np.median(per[per > 0.0])) * 0.5 if np.any(per > 0.0) else 0.0
        f0 = np.where(per > floor, f0, 0.0)
        return f0
    except Exception:  # noqa: BLE001
        return None


def _run_torchfcpe(y: np.ndarray, sr: int, target_length: int) -> Optional[np.ndarray]:
    model = _get_fcpe_model()
    if model is None:
        return None
    try:
        torch = _ensure_torch()
        wav = torch.from_numpy(y.astype(np.float32)).unsqueeze(0)
        with torch.no_grad():
            out = model.infer(
                wav=wav,
                sr=int(sr),
                decoder_mode="local_argmax",
                threshold=0.006,
                f0_min=65.0,
                f0_max=1047.0,
                interp_uv=False,
                output_interp_target_length=target_length,
                retur_uv=True,
            )
        if isinstance(out, tuple) and len(out) == 2:
            f0_t, uv_t = out
            f0 = f0_t.squeeze().cpu().numpy().astype(np.float64)
            uv = uv_t.squeeze().cpu().numpy().astype(bool)
            f0 = np.where(uv, 0.0, f0)
        else:
            f0 = out.squeeze().cpu().numpy().astype(np.float64)
        if f0.ndim != 1:
            f0 = f0.reshape(-1)
        if f0.size != target_length:
            xp = np.linspace(0.0, 1.0, f0.size)
            xi = np.linspace(0.0, 1.0, target_length)
            f0 = np.interp(xi, xp, f0)
        return f0
    except Exception:  # noqa: BLE001
        return None


def _midi_transition_count(f0: np.ndarray, median_win: int) -> int:
    """Count distinct semitone-quantized transitions in a voiced contour.

    1. Median-filter the f0 contour (per voiced span) with `median_win` frames
       to suppress pYIN/crepe/fcpe sub-frame jitter.
    2. Round voiced frames to nearest MIDI int.
    3. Count voiced->voiced transitions where consecutive MIDI ints differ.
       Each voiced span starts at +1 (the first sustained pitch in the span
       counts as a note).

    Per-clip adaptation: `median_win` should be passed by the caller as a
    clip-local value (e.g. derived from typical jitter timescale). When in
    doubt callers pass `5` (~29 ms at hop=128/sr=22050) which is just below
    typical vibrato cycle length — enough to suppress pYIN's per-frame
    flutter without erasing legitimate note transitions.
    """
    if f0.size == 0:
        return 1
    voiced = (f0 > 0) & np.isfinite(f0)
    if not bool(np.any(voiced)):
        return 1

    midi = np.full(f0.shape, -1, dtype=np.int64)
    valid_idx = np.where(voiced)[0]
    if valid_idx.size == 0:
        return 1
    raw_midi = np.rint(12.0 * np.log2(f0[valid_idx] / 440.0) + 69.0).astype(np.int64)

    # Median filter per contiguous voiced span (preserves boundary structure).
    out = raw_midi.copy()
    breaks = np.where(np.diff(valid_idx) > 1)[0]
    span_starts = np.concatenate(([0], breaks + 1))
    span_ends = np.concatenate((breaks + 1, [valid_idx.size]))
    win = max(3, int(median_win))
    half = win // 2
    for s, e in zip(span_starts, span_ends):
        if e - s < 3:
            continue
        seg = raw_midi[s:e]
        for k in range(seg.size):
            lo = max(0, k - half)
            hi = min(seg.size, k + half + 1)
            out[s + k] = int(np.median(seg[lo:hi]))
    midi[valid_idx] = out

    # Count distinct MIDI plateaus across voiced regions; treat unvoiced gaps
    # as resets (re-attack on the next voiced frame counts as a new note).
    transitions = 0
    last_midi: Optional[int] = None
    last_voiced = False
    for i in range(midi.size):
        m = int(midi[i])
        if m == -1:
            last_voiced = False
            continue
        if not last_voiced:
            transitions += 1
            last_midi = m
            last_voiced = True
            continue
        if last_midi is not None and m != last_midi:
            transitions += 1
            last_midi = m
    return max(1, transitions)


def tri_tracker_transitions(
    y: np.ndarray,
    sr: int,
    f0_pyin: np.ndarray,
    hop_length: int = 128,
    median_win: int = 5,
    classical_spread: Optional[int] = None,
) -> Tuple[Optional[int], Optional[int], Optional[int], Optional[int]]:
    """M7: per-tracker MIDI-int transition counts + clip-adaptive consensus.

    Returns `(consensus, n_pyin, n_crepe, n_fcpe)`.

    Each tracker contributes a MIDI-int transition count under the same
    median-filter width (small, just suppressing per-frame jitter). The
    consensus rule is clip-adaptive: tolerance = max(2, classical_spread // 2)
    so when the classical 5-member ensemble is tight on a clip, the trackers
    must also be tight to override; when classical is uncertain, looser
    tracker agreement is accepted. `classical_spread = None` falls back to
    a tolerance of 2.

    If fewer than two of the three trackers produced an f0 contour, the
    consensus slot is None.
    """
    target_len = int(f0_pyin.size)
    f0_crepe = _run_torchcrepe(y, sr, hop_length)
    f0_fcpe = _run_torchfcpe(y, sr, target_len)

    n_pyin = _midi_transition_count(f0_pyin, median_win)
    n_crepe = _midi_transition_count(f0_crepe, median_win) if f0_crepe is not None else None
    n_fcpe = _midi_transition_count(f0_fcpe, median_win) if f0_fcpe is not None else None

    avail = [c for c in (n_pyin, n_crepe, n_fcpe) if c is not None]
    if len(avail) < 3:
        return None, n_pyin, n_crepe, n_fcpe

    tolerance = max(2, int(classical_spread) // 2) if classical_spread is not None else 2
    counts = sorted(int(c) for c in avail)
    spread = counts[-1] - counts[0]
    if spread <= tolerance:
        return int(counts[1]), n_pyin, n_crepe, n_fcpe
    return None, n_pyin, n_crepe, n_fcpe
