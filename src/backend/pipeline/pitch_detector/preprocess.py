import librosa
import numpy as np
from scipy.signal import butter, sosfiltfilt

from .params import (
    PEAK_CEILING,
    TARGET_RMS_DBFS,
)

# ---------------------------------------------------------------------------
# Audio preprocessing
# ---------------------------------------------------------------------------

def _normalize_loudness(y: np.ndarray) -> np.ndarray:
    if y.size == 0:
        return y
    y = y - float(np.mean(y))
    rms = librosa.feature.rms(y=y, frame_length=2048, hop_length=512)[0]
    if rms.size == 0:
        return y
    voiced = rms[rms > np.percentile(rms, 30)]
    if voiced.size == 0:
        return y
    avg = float(np.mean(voiced))
    if avg < 1e-6:
        return y
    target = 10.0 ** (TARGET_RMS_DBFS / 20.0)
    gain = target / avg
    peak = float(np.max(np.abs(y))) * gain
    if peak > PEAK_CEILING:
        gain *= PEAK_CEILING / peak
    return (y * gain).astype(y.dtype)


def _highpass(y: np.ndarray, sr: int, cutoff: float = 60.0) -> np.ndarray:
    if y.size < 16:
        return y
    sos = butter(4, cutoff, btype="highpass", fs=sr, output="sos")
    return sosfiltfilt(sos, y).astype(y.dtype)
