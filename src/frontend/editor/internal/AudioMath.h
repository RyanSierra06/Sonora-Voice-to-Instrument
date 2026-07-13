#pragma once

// Extracted verbatim from MainComponent.cpp (file-scope anonymous namespace).
// Each including TU gets its own internal-linkage copy of these stateless
// helpers/constants — behaviorally identical to the original single-TU definitions.

#include "editor/core/MainComponent.h"
#include "voice/VoiceToInstrument.h"
#include <signalsmith-stretch.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace {
// Active-sample RMS, mirroring the loudness measure in VoiceToInstrument processOneJob:
// the RMS over samples above 5% of the buffer's peak (so rest-heavy clips aren't skewed
// by near-silence). Returns 0 for silence.
float activeRms(const std::vector<float>& buf) {
    float peak = 0.0f;
    for (float s : buf) peak = std::max(peak, std::abs(s));
    if (peak <= 1.0e-4f) return 0.0f;
    const float floor = std::max(peak * 0.05f, 1.0e-4f);
    double sumSq = 0.0;
    size_t n = 0;
    for (float s : buf) {
        if (std::abs(s) > floor) { sumSq += static_cast<double>(s) * s; ++n; }
    }
    return n ? static_cast<float>(std::sqrt(sumSq / static_cast<double>(n))) : 0.0f;
}

// True when a finished note-render's notes still match the clip's current notes. Both
// lists are onset-sorted with identical onsets (same source audio), so an index-aligned
// pitch compare is exact. Used to DROP a render made stale by an undo/redo or a newer
// edit before it can clobber the current audio.
// octaveShiftSemis = the clip's combined global transpose (totalNoteShiftSemis), which
// queueNoteEditRender adds to the RENDERED pitches but NOT to detectedNotes — so the
// current pitch to compare against is midiPitch + that shift (else a shifted render looks
// "stale" and gets dropped, hanging the clip in the converting state forever).
bool renderedNotesMatch(const std::vector<VoiceToInstrumentProcessor::NoteData>& rendered,
                        const std::vector<AudioClip::DetectedNote>& current,
                        int octaveShiftSemis = 0) {
    if (rendered.size() != current.size()) return false;
    for (size_t i = 0; i < rendered.size(); ++i)
        if (juce::jlimit(0, 127, rendered[i].pitch)
            != juce::jlimit(0, 127, current[i].midiPitch + octaveShiftSemis)) return false;
    return true;
}

// Convert pipeline notes (seconds) to clip notes (base-domain sample offsets),
// sorted by onset. Fresh detections carry no edits (midiPitch == detectedPitch).
std::vector<AudioClip::DetectedNote> notesFromPipeline(
        const std::vector<VoiceToInstrumentProcessor::NoteData>& src) {
    std::vector<AudioClip::DetectedNote> out;
    out.reserve(src.size());
    const double sr = static_cast<double>(AudioClip::NOTE_SAMPLE_RATE);
    for (const auto& n : src) {
        AudioClip::DetectedNote d;
        d.startOffset = static_cast<int>(std::lround(n.start * sr));
        d.endOffset = static_cast<int>(std::lround(n.end * sr));
        d.midiPitch = juce::jlimit(0, 127, n.pitch);   // rendered/baseline pitch
        d.detectedPitch = d.midiPitch;                  // unedited: baseline == current
        d.rawPitch = juce::jlimit(0, 127, n.raw);       // raw sung pitch (voice shift base)
        d.velocity = juce::jlimit(1, 127, n.velocity);
        d.edited = false;
        out.push_back(d);
    }
    std::sort(out.begin(), out.end(),
              [](const AudioClip::DetectedNote& a, const AudioClip::DetectedNote& b) {
                  return a.startOffset < b.startOffset;
              });
    return out;
}

// Convert a clip's notes to pipeline notes (seconds) for a render-from-notes job.
std::vector<VoiceToInstrumentProcessor::NoteData> notesToPipeline(
        const std::vector<AudioClip::DetectedNote>& src) {
    std::vector<VoiceToInstrumentProcessor::NoteData> out;
    out.reserve(src.size());
    const double sr = static_cast<double>(AudioClip::NOTE_SAMPLE_RATE);
    for (const auto& d : src) {
        VoiceToInstrumentProcessor::NoteData n;
        n.start = d.startOffset / sr;
        n.end = d.endOffset / sr;
        n.pitch = juce::jlimit(0, 127, d.midiPitch);   // target (edited) pitch to render
        n.velocity = juce::jlimit(1, 127, d.velocity);
        n.raw = juce::jlimit(0, 127, d.rawPitch);      // raw sung pitch (voice shift base)
        out.push_back(n);
    }
    return out;
}

// Re-apply user pitch edits onto a freshly detected note list by nearest-onset
// match (within ~50 ms). Onsets are identical across a key change since detection
// runs on the same audio, so matching is robust. The edit is preserved as its
// OFFSET from the snapped pitch (not the absolute pitch) so a manual edit RIDES a
// key change instead of freezing: e.detectedPitch is the snap in effect when the
// edit was made; notes[best].detectedPitch is the fresh snap for the new key.
// Returns true if any edit landed.
bool reapplyEditsByOnset(std::vector<AudioClip::DetectedNote>& notes,
                         const std::vector<AudioClip::DetectedNote>& edited) {
    if (edited.empty() || notes.empty()) return false;
    const int tol = AudioClip::NOTE_SAMPLE_RATE / 20;  // ~50 ms
    bool any = false;
    for (const auto& e : edited) {
        int best = -1;
        int bestDist = tol + 1;
        for (int i = 0; i < static_cast<int>(notes.size()); ++i) {
            const int dist = std::abs(notes[i].startOffset - e.startOffset);
            if (dist < bestDist) { bestDist = dist; best = i; }
        }
        if (best >= 0 && bestDist <= tol) {
            // Carry the user's offset onto the new snap so the edit moves with the key.
            const int delta = e.midiPitch - e.detectedPitch;
            const int np = juce::jlimit(0, 127, notes[best].detectedPitch + delta);
            notes[best].midiPitch = np;
            notes[best].edited = (np != notes[best].detectedPitch);
            any = true;
        }
    }
    return any;
}

// High-quality offline sample-rate conversion (imported files and recordings whose
// device rate isn't 44.1 kHz). Polyphase Blackman-windowed sinc, 32 taps per side,
// with the cutoff tracking the LOWER of the two Nyquists so downsampling (e.g.
// 48k -> 44.1k) is anti-aliased and upsampling is image-free. Each kernel row is
// normalized to unity DC gain; fractional phases lerp between adjacent rows. O(n·taps)
// with a per-call table build — offline use only, never the audio thread.
std::vector<float> resampleAudio(const std::vector<float>& input, double sourceRate, double targetRate) {
    if (input.empty()) return {};
    if (sourceRate <= 0.0 || targetRate <= 0.0 || std::abs(sourceRate - targetRate) < 1.0) {
        return input;
    }

    const double ratio = targetRate / sourceRate;            // > 1 upsample, < 1 downsample
    const double cutoff = std::min(1.0, ratio) * 0.95;       // fraction of source Nyquist (small guard band)
    constexpr int kTapsPerSide = 32;
    constexpr int kTaps = kTapsPerSide * 2;
    constexpr int kPhases = 512;
    constexpr double kPi = 3.14159265358979323846;

    // Row p holds the kernel for fractional offset p/kPhases; row kPhases (offset 1.0)
    // exists so every lookup can lerp between rows p and p+1.
    std::vector<float> kernel(static_cast<size_t>(kPhases + 1) * kTaps);
    for (int p = 0; p <= kPhases; ++p) {
        const double frac = static_cast<double>(p) / kPhases;
        double row[kTaps];
        double sum = 0.0;
        for (int t = 0; t < kTaps; ++t) {
            // Distance from the interpolation point to input sample (base - side + 1 + t).
            const double d = (kTapsPerSide - 1 - t) + frac;
            const double x = cutoff * d;
            const double sinc = (std::abs(x) < 1.0e-9) ? 1.0 : std::sin(kPi * x) / (kPi * x);
            const double u = d / kTapsPerSide;               // window argument in [-1, 1]
            const double window = 0.42 + 0.5 * std::cos(kPi * u) + 0.08 * std::cos(2.0 * kPi * u);
            row[t] = sinc * window;
            sum += row[t];
        }
        float* out = &kernel[static_cast<size_t>(p) * kTaps];
        for (int t = 0; t < kTaps; ++t) out[t] = static_cast<float>(row[t] / sum);
    }

    const size_t outputSize = std::max<size_t>(1, static_cast<size_t>(std::llround(input.size() * ratio)));
    std::vector<float> output(outputSize, 0.0f);
    const int inLen = static_cast<int>(input.size());

    for (size_t i = 0; i < outputSize; ++i) {
        const double srcPos = static_cast<double>(i) / ratio;
        const int base = static_cast<int>(std::floor(srcPos));
        const double phasePos = (srcPos - base) * kPhases;
        const int p0 = std::min(static_cast<int>(phasePos), kPhases - 1);
        const float pf = static_cast<float>(phasePos - p0);
        const float* k0 = &kernel[static_cast<size_t>(p0) * kTaps];
        const float* k1 = k0 + kTaps;

        double acc = 0.0;
        const int kStart = base - kTapsPerSide + 1;
        const int tBegin = std::max(0, -kStart);
        const int tEnd = std::min(kTaps, inLen - kStart);
        for (int t = tBegin; t < tEnd; ++t) {
            const float c = k0[t] + (k1[t] - k0[t]) * pf;
            acc += static_cast<double>(input[static_cast<size_t>(kStart + t)]) * c;
        }
        output[i] = static_cast<float>(acc);
    }

    return output;
}

// Offline, pitch-preserving time-stretch of a whole clip buffer using Signalsmith
// Stretch. `speed` > 1 makes the clip shorter (faster); < 1 makes it longer (slower).
// Returns exactly round(in.size() / speed) samples, at the same pitch.
//
// Recipe: a single process() call with a uniform ratio. We pad the input tail with
// zeros (padIn = tOut * inLen / outLen) and request outLen + tOut output so the call's
// rate is exactly outLen/inLen everywhere AND the stretcher's analysis window can slide
// fully past the real audio. We then drop the leading `outputLatency()` pre-roll samples.
std::vector<float> timeStretchPreservePitch(const std::vector<float>& in, float speed) {
    if (in.empty()) return {};
    if (std::abs(speed - 1.0f) < 1e-4f) return in;
    speed = std::clamp(speed, 0.25f, 4.0f);

    const int inLen = static_cast<int>(in.size());
    int outLen = static_cast<int>(std::lround(inLen / static_cast<double>(speed)));
    if (outLen < 1) outLen = 1;

    signalsmith::stretch::SignalsmithStretch<float> stretch;

    // Cheaper preset (larger hop -> fewer FFTs -> faster); quality is fine for the modest
    // tempo changes this is used for. splitComputation=false keeps the simple one-shot path.
    stretch.presetCheaper(1, 44100.0f, false);
    stretch.setTransposeFactor(1.0f);  // preserve pitch (time-stretch only)
    stretch.reset();

    const int tOut = stretch.outputLatency();
    const int padIn = static_cast<int>(std::lround(static_cast<double>(tOut) * inLen / outLen));

    std::vector<float> inPad = in;
    inPad.resize(static_cast<size_t>(inLen) + static_cast<size_t>(std::max(0, padIn)), 0.0f);

    std::vector<float> out(static_cast<size_t>(outLen) + static_cast<size_t>(tOut), 0.0f);

    const float* inPtrs[1]  = { inPad.data() };
    float*       outPtrs[1] = { out.data() };
    stretch.process(inPtrs, static_cast<int>(inPad.size()), outPtrs, static_cast<int>(out.size()));

    // Drop the leading output latency; keep exactly outLen aligned samples.
    std::vector<float> result(static_cast<size_t>(outLen), 0.0f);
    for (int i = 0; i < outLen; ++i) {
        const int src = i + tOut;
        if (src < static_cast<int>(out.size())) result[i] = out[src];
    }
    return result;
}

// Offline, length-preserving PITCH shift of a buffer using Signalsmith Stretch — the
// mirror of timeStretchPreservePitch (same recipe, but transpose instead of time-stretch).
// Rate is 1.0 (equal in/out length) so only the pitch moves; the note keeps its length.
// Used by the per-note editor to audition a dragged pitch in the clip's own timbre.
std::vector<float> pitchShiftPreserveLength(const std::vector<float>& in, float semitones) {
    if (in.empty()) return {};
    if (std::abs(semitones) < 0.01f) return in;

    const int len = static_cast<int>(in.size());

    signalsmith::stretch::SignalsmithStretch<float> stretch;
    stretch.presetCheaper(1, 44100.0f, false);      // fast; fine for a short live preview
    stretch.setTransposeSemitones(semitones);       // pitch only (time unchanged)
    stretch.reset();

    // Rate 1.0 -> pad the input tail by exactly the output latency so the analysis window
    // slides fully past the real audio, then drop the leading latency for aligned output.
    const int tOut = stretch.outputLatency();
    std::vector<float> inPad = in;
    inPad.resize(static_cast<size_t>(len) + static_cast<size_t>(std::max(0, tOut)), 0.0f);
    std::vector<float> out(static_cast<size_t>(len) + static_cast<size_t>(tOut), 0.0f);

    const float* inPtrs[1]  = { inPad.data() };
    float*       outPtrs[1] = { out.data() };
    stretch.process(inPtrs, static_cast<int>(inPad.size()), outPtrs, static_cast<int>(out.size()));

    std::vector<float> result(static_cast<size_t>(len), 0.0f);
    for (int i = 0; i < len; ++i) {
        const int src = i + tOut;
        if (src < static_cast<int>(out.size())) result[i] = out[src];
    }
    return result;
}

// Cheap, fast resample of `in` to exactly `outLen` samples via linear interpolation.
// Changes pitch with duration (varispeed), but is O(n) with no FFT — used as the instant
// playback fallback while the HQ pitch-preserving stretch is computed in the background.
std::vector<float> linearResampleToLength(const std::vector<float>& in, int outLen) {
    if (in.empty() || outLen <= 0) return {};
    const int inLen = static_cast<int>(in.size());
    if (outLen == inLen) return in;
    std::vector<float> out(static_cast<size_t>(outLen));
    const double ratio = static_cast<double>(inLen) / static_cast<double>(outLen);
    for (int i = 0; i < outLen; ++i) {
        const double srcPos = i * ratio;
        int left = static_cast<int>(std::floor(srcPos));
        const double frac = srcPos - left;
        if (left > inLen - 1) left = inLen - 1;
        const int right = std::min(left + 1, inLen - 1);
        out[static_cast<size_t>(i)] =
            static_cast<float>(in[(size_t)left] * (1.0 - frac) + in[(size_t)right] * frac);
    }
    return out;
}

// ===== Persistent note-audition bank cache =====
// A note-editor audition note is a pure function of (instrument, absolute MIDI pitch): fixed
// velocity (100), fixed length (1.5 s), rendered by the deterministic sfizz+gate+FX pipeline.
// So each rendered note is written to disk ONCE (raw mono float32, PRE-edge-fade, exactly as
// sliced from the pipeline output) and every later audition — including after quit/relaunch —
// is a pure disk read + lookup. Banks are keyed by ABSOLUTE pitch (the caller folds in the
// clip's transpose S), so octave/semitone shifts are a lookup offset, never a re-render.
constexpr int kNoteBankSampleRate = 44100;
constexpr int kNoteBankDurSamples = 66150;  // 1.5 s held sfizz note = the audition sustain
constexpr int kNoteBankGapSamples = 5292;   // 0.12 s inter-note gap in the bake layout
constexpr int kNoteBankEdgeFade   = 441;    // ~10 ms edge fades so crossfades/retriggers don't click

// Bump when the SFZ libraries, FX profiles, note length/velocity, or sample rate change so
// stale banks re-render instead of replaying outdated audio.
const char* const kNoteBankVersionDir = "v1-44100-d1500-g120-vel100";

juce::File noteBankDir(const std::string& instrument) {
    // Sanitize registry keys for the filesystem ("drum:kick" -> "drum_kick").
    const juce::String key = juce::String(instrument).replaceCharacters(":/\\", "___");
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("Application Support").getChildFile("Sonora")
        .getChildFile("note_banks").getChildFile(kNoteBankVersionDir).getChildFile(key);
}

juce::File noteBankFile(const std::string& instrument, int pitch) {
    return noteBankDir(instrument).getChildFile(juce::String(pitch) + ".f32");
}

bool readNoteBankFile(const std::string& instrument, int pitch, std::vector<float>& out) {
    juce::MemoryBlock mb;
    if (!noteBankFile(instrument, pitch).loadFileAsData(mb)) return false;
    const size_t n = mb.getSize() / sizeof(float);
    if (n < static_cast<size_t>(kNoteBankEdgeFade) * 2) return false;  // empty/undersized file
    out.resize(n);
    mb.copyTo(out.data(), 0, n * sizeof(float));
    return true;
}

void writeNoteBankFile(const std::string& instrument, int pitch, const std::vector<float>& seg) {
    const juce::File f = noteBankFile(instrument, pitch);
    f.getParentDirectory().createDirectory();

    // Write-then-rename so a concurrent reader (or a crash) never sees a torn file.
    const juce::File tmp = f.getSiblingFile(f.getFileName() + ".tmp");
    tmp.deleteFile();
    {
        juce::FileOutputStream os(tmp);
        if (!os.openedOk()) return;
        os.write(seg.data(), seg.size() * sizeof(float));
    }
    tmp.moveFileTo(f);
}

// The edge fades every in-memory bank note carries. Applied when a slice enters the bank
// (fresh from a render or read back from disk) — disk holds the PRE-fade slice, so a fade
// tweak only needs a reload, not a re-render.
void applyNoteBankEdgeFades(std::vector<float>& seg) {
    const int n = static_cast<int>(seg.size());
    const int fade = std::min(kNoteBankEdgeFade, n / 2);
    for (int k = 0; k < fade; ++k) {
        const float g = static_cast<float>(k) / static_cast<float>(fade);
        seg[static_cast<size_t>(k)] *= g;
        seg[static_cast<size_t>(n - 1 - k)] *= g;
    }
}

// Slice a bank render (note i occupies [i*stride, i*stride + dur]) into per-pitch segments.
std::map<int, std::vector<float>> sliceNoteBankResult(const std::vector<float>& result,
                                                      const std::vector<int>& pitches) {
    std::map<int, std::vector<float>> out;
    const int stride = kNoteBankDurSamples + kNoteBankGapSamples;
    const int total = static_cast<int>(result.size());
    for (int i = 0; i < static_cast<int>(pitches.size()); ++i) {
        const int s0 = i * stride;
        if (s0 >= total) break;
        const int s1 = std::min(s0 + kNoteBankDurSamples, total);
        if (s1 - s0 < kNoteBankEdgeFade * 2) continue;
        out[pitches[static_cast<size_t>(i)]] =
            std::vector<float>(result.begin() + s0, result.begin() + s1);
    }
    return out;
}

}  // namespace
