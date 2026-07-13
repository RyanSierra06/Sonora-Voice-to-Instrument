"""Engine/asset resolution for the instrument catalog — every resolve_* the pipeline calls to
route an instrument name to its render engine, files, program, key range, wet profile, and FX."""

import json
import os

from .catalog import (
    CUSTOM_DIR,
    CUSTOM_PREFIX,
    DEFAULT_SOUNDFONT,
    INSTRUMENTS_DIR,
    PLUGINS_DIR,
    PLUGIN_STATE_DIR,
    REGISTRY,
    RenderSpec,
    SOUNDFONTS_DIR,
)


def _pick_sfz(folder, base):
    """SFZ filename inside a custom instrument folder: ``<Folder>.sfz`` if present,
    else the first ``*.sfz`` alphabetically, else None. Mirrors the C++ scanner
    (``customInstrumentSection`` in MainComponent.cpp)."""
    preferred = base + ".sfz"
    if os.path.isfile(os.path.join(folder, preferred)):
        return preferred
    sfzs = sorted(f for f in os.listdir(folder) if f.lower().endswith(".sfz"))
    return sfzs[0] if sfzs else None


def _custom_spec(instrument_name):
    """RenderSpec for a ``custom:<Name>`` user drop-in instrument, scanned on the
    fly from instruments/custom/ — the same folder the C++ "Your Instruments" menu
    scans. A subfolder with an .sfz (plus an optional instrument.json for
    overrides) or a loose ``<Name>.sf2``; the folder wins a name collision.
    Returns None when the name no longer resolves — callers then use the GM
    fallback, identical to any unknown key."""
    base = instrument_name[len(CUSTOM_PREFIX):]
    folder = os.path.join(CUSTOM_DIR, base)
    if os.path.isdir(folder):
        manifest = {}
        mpath = os.path.join(folder, "instrument.json")
        if os.path.isfile(mpath):
            try:
                with open(mpath) as f:
                    manifest = json.load(f) or {}
            except Exception:
                manifest = {}  # a bad manifest never breaks a render
        sfz = manifest.get("sfz")
        if not (isinstance(sfz, str) and os.path.isfile(os.path.join(folder, sfz))):
            sfz = _pick_sfz(folder, base)
        if not sfz:
            return None
        instrument_file = os.path.join("custom", base, sfz)
        try:
            return RenderSpec(
                engine="sfz",
                instrument_file=instrument_file,
                program=int(manifest.get("program", 0)),
                lokey=int(manifest.get("lokey", 0)),
                hikey=int(manifest.get("hikey", 127)),
                wet_profile=str(manifest.get("wet_profile", "")),
                fx=tuple(manifest.get("fx", ()) or ()),
            )
        except (TypeError, ValueError):
            return RenderSpec(engine="sfz", instrument_file=instrument_file, program=0)
    sf2 = os.path.join(CUSTOM_DIR, base + ".sf2")
    if os.path.isfile(sf2):
        # Absolute path: resolve_soundfont's join(SOUNDFONTS_DIR, abs) passes it through.
        return RenderSpec(engine="sf2", soundfont=sf2, program=0)
    return None


def _spec_for(instrument_name):
    """RenderSpec for a (possibly prefixed) instrument string, or None.

    Tries the full key first (so ``drum:trap_kit`` / ``chord:Soft Pad`` match a
    drum/chord entry), then the ``custom:`` drop-in scan, then the bare name after
    stripping a ``drum:`` / ``chord:`` prefix (so ``chord:Rhodes EP`` reuses the
    melodic ``Rhodes EP`` SFZ)."""
    if instrument_name in REGISTRY:
        return REGISTRY[instrument_name]
    if instrument_name.startswith(CUSTOM_PREFIX):
        return _custom_spec(instrument_name)
    for prefix in ("drum:", "chord:"):
        if instrument_name.startswith(prefix):
            bare = instrument_name[len(prefix):]
            if bare in REGISTRY:
                return REGISTRY[bare]
    return None


def _default_soundfont_path():
    return os.path.join(SOUNDFONTS_DIR, DEFAULT_SOUNDFONT)


def resolve_engine(instrument_name):
    """Best engine present on disk for this instrument: "vst" -> "sfz" -> "sf2".

    A vst entry resolves to "vst" only when its .vst3 is installed; otherwise it
    degrades to its SFZ fallback (if present) and finally to SF2 — the same
    graceful chain sfz entries already use."""
    spec = _spec_for(instrument_name)
    if spec is None:
        return "sf2"
    if spec.engine == "vst" and spec.plugin \
            and os.path.exists(os.path.join(PLUGINS_DIR, spec.plugin)):
        return "vst"
    if spec.instrument_file \
            and os.path.exists(os.path.join(INSTRUMENTS_DIR, spec.instrument_file)):
        return "sfz"
    return "sf2"


def resolve_instrument_file(instrument_name):
    """Absolute path to the .sfz for this instrument, or None (use SF2).

    Returns the file for any spec that carries one — including a vst entry's SFZ
    fallback — so synthesize_midi_to_wav can degrade vst -> sfz -> sf2."""
    spec = _spec_for(instrument_name)
    if spec is None or not spec.instrument_file:
        return None
    path = os.path.join(INSTRUMENTS_DIR, spec.instrument_file)
    return path if os.path.exists(path) else None


def resolve_plugin(instrument_name):
    """Absolute path to the .vst3 for this instrument, or None (no VST install)."""
    spec = _spec_for(instrument_name)
    if spec is None or spec.engine != "vst" or not spec.plugin:
        return None
    path = os.path.join(PLUGINS_DIR, spec.plugin)
    return path if os.path.exists(path) else None


def resolve_plugin_state(instrument_name):
    """Absolute path to the committed plugin state file, or None if unset/missing."""
    spec = _spec_for(instrument_name)
    if spec is None or not spec.state:
        return None
    path = os.path.join(PLUGIN_STATE_DIR, spec.state)
    return path if os.path.exists(path) else None


def resolve_soundfont(instrument_name):
    """Absolute path to the SoundFont for the SF2 path / fallback.

    Falls back to FluidR3 when unregistered or the mapped .sf2 is missing."""
    spec = _spec_for(instrument_name)
    if spec is None or not spec.soundfont:
        return _default_soundfont_path()
    path = os.path.join(SOUNDFONTS_DIR, spec.soundfont)
    return path if os.path.exists(path) else _default_soundfont_path()


def resolve_program(instrument_name):
    """GM program for the SF2 fallback path, or None to use GM-name resolution.

    Programs are returned even when the SFZ is present (sfizz ignores MIDI
    program); they only affect rendering if we fall back to SF2."""
    spec = _spec_for(instrument_name)
    if spec is None or spec.program is None:
        return None
    return spec.program


def resolve_keyrange(instrument_name):
    """(lokey, hikey) playable range for this instrument; (0, 127) if unset."""
    spec = _spec_for(instrument_name)
    if spec is None:
        return (0, 127)
    return (spec.lokey, spec.hikey)


def resolve_wet_profile(instrument_name):
    """instrument_fx profile name baked into the render, or "" for dry."""
    spec = _spec_for(instrument_name)
    if spec is None:
        return ""
    return spec.wet_profile


def resolve_fx(instrument_name):
    """Extra instrument_fx modifiers (reverse/sat/lofi/tape/detune/filter), or ()."""
    spec = _spec_for(instrument_name)
    if spec is None:
        return ()
    return spec.fx
