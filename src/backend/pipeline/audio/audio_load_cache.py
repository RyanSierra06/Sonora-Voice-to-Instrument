"""Process-local memo for repeated librosa.load calls.

One conversion loads the SAME wav at the SAME sample rate several times (pitch
detection, style analysis, envelope gating). The decode+resample dominates; the
memo returns an exact byte copy of what a fresh librosa.load would produce, so
results are bit-identical by construction:

- librosa.load is deterministic for identical (file bytes, sr, mono);
- the key includes st_mtime_ns + st_size, so a recycled temp path can never
  serve stale audio;
- callers always receive a fresh .copy(), so in-place mutation by one stage
  can never leak into another.

Holds at most ONE entry (the whole point is the same-file re-load within a
single request), so memory stays bounded. The persistent worker clears it
between requests; the one-shot CLI exits anyway.
"""

import os

import librosa

_cache = {}  # (abspath, sr, mono, st_mtime_ns, st_size) -> master np.ndarray

# Kill switch: VTI_LOAD_CACHE=0 makes every call a plain librosa.load (baseline path).
_ENABLED = os.environ.get("VTI_LOAD_CACHE", "1") != "0"


def load_audio(path, sr, mono=True):
    """Drop-in for `y, _ = librosa.load(path, sr=sr, mono=mono)` (sr must not be None)."""
    if not _ENABLED:
        y, _ = librosa.load(path, sr=sr, mono=mono)
        return y, sr
    st = os.stat(path)
    key = (os.path.abspath(path), sr, mono, st.st_mtime_ns, st.st_size)
    hit = _cache.get(key)
    if hit is None:
        hit, _ = librosa.load(path, sr=sr, mono=mono)
        _cache.clear()
        _cache[key] = hit
    return hit.copy(), sr


def clear():
    _cache.clear()
