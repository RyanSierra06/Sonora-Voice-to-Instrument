"""
Instrument registry — single source of truth mapping each frontend instrument
choice to its render parameters.

Three render engines:
  * ``vst``  — a real VST3 instrument plugin rendered offline by ``bin/vst_render``
               (a headless JUCE host). The "producer" sound source. Falls back to
               this entry's ``sfz``/``sf2`` spec if the plugin or its binary is
               missing, so it always makes a sound.
  * ``sfz``  — high-quality multisampled instruments rendered by sfizz
               (``bin/sfizz_render``). This is where the modern, pro-grade,
               genre-focused sounds live (Rhodes, 808s, supersaws, pads, ...).
  * ``sf2``  — the original FluidSynth + SoundFont path. Used for drums
               (authentic TR-808 kit) and as a graceful fallback for any
               instrument whose SFZ (or the sfizz binary) is missing.

Contract:
  * REGISTRY keys are the EXACT string the JUCE UI sends (including any
    ``drum:`` / ``chord:`` prefix). These MUST stay in sync with the C++
    instrument list in ``src/frontend/editor/TrackControlPanel.cpp``
    (``instrumentCatalog`` / ``populateInstrumentCombo``).
  * Anything unregistered, or whose instrument file is missing on disk, resolves
    to FluidR3_GM.sf2 + GM-name program — i.e. it still makes a sound.
"""

import os
from dataclasses import dataclass

_PIPELINE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))  # .../src/backend/pipeline
_BACKEND_DIR = os.path.dirname(_PIPELINE_DIR)                # .../src/backend
_REPO_ROOT = os.path.dirname(os.path.dirname(_BACKEND_DIR))  # repo root
_RESOURCES_DIR = os.path.join(_REPO_ROOT, "resources")

SOUNDFONTS_DIR = os.path.join(_RESOURCES_DIR, "soundfonts")
INSTRUMENTS_DIR = os.path.join(_RESOURCES_DIR, "instruments")
PLUGINS_DIR = os.path.join(_RESOURCES_DIR, "plugins")            # gitignored; scripts/mac/setup_plugins.sh fills it
PLUGIN_STATE_DIR = os.path.join(_RESOURCES_DIR, "plugin_state")  # committed plugin state/preset files

CUSTOM_DIR = os.path.join(INSTRUMENTS_DIR, "custom")  # user drop-in instruments
CUSTOM_PREFIX = "custom:"

DEFAULT_SOUNDFONT = "FluidR3_GM.sf2"   # GM fallback (always present)
TRAP_DRUM_SOUNDFONT = "trap_kit.sf2"   # authentic Roland TR-808 kit (GM ch-10 layout)


@dataclass(frozen=True)
class RenderSpec:
    """How one instrument choice should be rendered.

    engine:          "vst" (VST3 plugin via bin/vst_render), "sfz" (sfizz
                     multisample) or "sf2" (FluidSynth SoundFont).
    plugin:          .vst3 path relative to PLUGINS_DIR (engine="vst").
    state:           plugin state/preset filename in PLUGIN_STATE_DIR (engine="vst",
                     optional) — restored headlessly so the right library auto-loads.
    instrument_file: .sfz path relative to INSTRUMENTS_DIR (engine="sfz", or the
                     high-quality fallback for an engine="vst" entry).
    soundfont:       .sf2 filename in SOUNDFONTS_DIR (engine="sf2" / fallback).
    program:         GM program for the SF2 fallback path, or None. sfizz/vst ignore
                     MIDI program, so this only matters when we fall back to SF2.
    is_drum:         True for channel-10 percussion choices.
    """

    engine: str = "sf2"
    instrument_file: str = ""
    soundfont: str = ""
    plugin: str = ""
    state: str = ""
    program: int = None
    bank: int = 0
    is_drum: bool = False
    lokey: int = 0     # playable key range of the instrument; (0, 127) = full range
    hikey: int = 127   # narrow ranges trigger octave-fit in the MIDI builder
    wet_profile: str = ""  # instrument_fx profile baked into the render (space/resonance)
    fx: tuple = ()         # extra instrument_fx modifiers (reverse/sat/lofi/tape/detune/filter)


def _sfz(path, fallback_program, lokey=0, hikey=127, wet="", fx=()):
    """An SFZ instrument with a GM program for the SF2-fallback case.

    lokey/hikey are the instrument's playable range; set them for narrow/high
    instruments (e.g. bells) so the MIDI builder octave-shifts a low vocal melody
    into the instrument's range instead of rendering silence.
    wet/fx select the baked post-FX treatment (see instrument_fx.py)."""
    return RenderSpec(engine="sfz", instrument_file=path, program=fallback_program,
                      lokey=lokey, hikey=hikey, wet_profile=wet, fx=tuple(fx))


def _gm(program, wet="", lokey=0, hikey=127, fx=()):
    """A General-MIDI instrument rendered via the FluidR3 SoundFont + baked wet FX.

    Used where no high-quality free SFZ exists yet (strings, choir, harp, celesta,
    organ, …). The GM patch carries the timbre; the wet profile in instrument_fx
    does the production lifting so it still arrives lush and resonant rather than
    the thin, dry GM sound. Swap to a real SFZ later by switching _gm() -> _sfz()."""
    return RenderSpec(engine="sf2", soundfont="", program=program,
                      lokey=lokey, hikey=hikey, wet_profile=wet, fx=tuple(fx))


def _vst(plugin, state="", fallback_sfz="", fallback_program=0,
         lokey=0, hikey=127, wet="", fx=()):
    """A real VST3 instrument rendered offline by bin/vst_render.

    plugin/state point at the .vst3 (under plugins/, fetched by setup_plugins.sh)
    and an optional committed state file (under plugin_state/) that makes the
    plugin load the right library headlessly. fallback_sfz/fallback_program carry
    a high-quality SFZ (and GM program) so a missing plugin degrades to the sfizz
    grand rather than bare GM. wet defaults to "" (dry): sampled plugins usually
    ship their own space, so this avoids double reverb."""
    return RenderSpec(engine="vst", plugin=plugin, state=state,
                      instrument_file=fallback_sfz, program=fallback_program,
                      lokey=lokey, hikey=hikey, wet_profile=wet, fx=tuple(fx))


# High-quality SFZ multisamples fetched by setup_instruments_hq.sh.
JRHODES = "jrhodes/jRhodes3c-looped-flac-sfz/_jRhodes-stereo-looped.sfz"  # real 1977 Rhodes Mk I
GRAND = "salamander/Salamander Grand Piano V3.sfz"                        # real Yamaha C5 grand


# ---------------------------------------------------------------------------
# Curated, production-ready instrument set. Keys == exact JUCE UI strings and
# MUST stay in sync with src/MainComponent.cpp::populateInstrumentCombo.
#   _sfz(...) = real multisample (FreePats CC0, or jRhodes/Salamander via
#               setup_instruments_hq.sh). _gm(...) = FluidR3 GM patch elevated by
#               a baked wet profile. Every entry carries a wet_profile so nothing
#               renders dry; see instrument_fx.py for the profile definitions.
# ---------------------------------------------------------------------------
REGISTRY = {
    # === Keys & Pianos ===
    "Rhodes Mk I":            _sfz(JRHODES, 4, wet="ep_warm"),
    "Rhodes Suitcase":        _sfz(JRHODES, 4, wet="ep_warm"),
    "Wurlitzer 200A":         _sfz("sampled/GregSullivan.E-Pianos/Wurlitzer EP200/Wurlitzer EP200.sfz", 5, wet="ep_warm"),
    "Steinway Grand Piano":   _sfz(GRAND, 0, wet="keys_grand"),
    "Yamaha C7 Piano":        _sfz(GRAND, 0, wet="keys_grand"),
    "Upright Piano":          _sfz("freepats/old-piano-FB/PianoFB 20200401.sfz", 0, wet="keys_grand"),
    "Felt Piano":             _sfz(GRAND, 0, wet="keys_felt"),
    "CP-70 Electric Grand":   _gm(2, wet="keys_grand"),
    "Clavinet D6":            _gm(7, wet="pluck_bright"),
    "Hammond B3 Organ":       _gm(16, wet="ep_warm"),
    "Neo Soul Electric Piano":_sfz(JRHODES, 4, wet="ep_warm"),
    "Tape Piano":             _sfz(GRAND, 0, wet="keys_grand", fx=("tape",)),
    # Grand piano — the Salamander SFZ multisample (a real recorded Yamaha C5). The
    # menu badges it "(VST)" (sourced from a real sampler library); the optional
    # DecentSampler.vst3 + state are used only if installed, else this SFZ renders.
    "Grand Piano":            _vst("DecentSampler.vst3", state="grand_piano.vststate",
                                   fallback_sfz=GRAND, fallback_program=0, wet="keys_grand"),
    # PROVEN real VST (Surge XT, GPL-3.0, fetched by setup_plugins.sh). Runs live;
    # no state = the plugin's default patch. Falls back to a FreePats synth SFZ.
    "Surge Synth":            _vst("Surge XT.vst3",
                                   fallback_sfz="freepats/synth-fifths/SynthFifths 20200519.sfz",
                                   fallback_program=81, wet=""),

    # === Guitars ===
    "Clean Stratocaster":     _sfz("freepats/e-guitar-FSBS-clean/EGuitarFSBS-bridge-clean-20220911.sfz", 27, lokey=40, hikey=86, wet="guitar_clean"),
    "Clean Telecaster":       _sfz("freepats/e-guitar-FSBS-clean/EGuitarFSBS-bridge-clean-20220911.sfz", 27, lokey=40, hikey=86, wet="guitar_clean"),
    "Jazz Guitar":            _gm(26, wet="guitar_clean", lokey=40, hikey=84),
    "Nylon Acoustic Guitar":  _gm(24, wet="guitar_clean", lokey=40, hikey=84),
    "Steel String Acoustic":  _gm(25, wet="guitar_clean", lokey=40, hikey=84),
    "Fingerpicked Acoustic":  _gm(25, wet="guitar_clean", lokey=40, hikey=84),
    "Fingerpicked Electric":  _sfz("freepats/e-guitar-FSBS-clean/EGuitarFSBS-bridge-clean-20220911.sfz", 27, lokey=40, hikey=86, wet="guitar_clean"),
    "Ambient Guitar":         _sfz("freepats/e-guitar-FSBS-clean/EGuitarFSBS-bridge-clean-20220911.sfz", 27, lokey=40, hikey=86, wet="dream"),
    "Lo-Fi Guitar":           _sfz("freepats/e-guitar-FSBS-clean/EGuitarFSBS-bridge-clean-20220911.sfz", 27, lokey=40, hikey=86, wet="guitar_clean", fx=("lofi",)),
    "Dream Guitar":           _sfz("freepats/e-guitar-FSBS-clean/EGuitarFSBS-bridge-clean-20220911.sfz", 27, lokey=40, hikey=86, wet="dream"),

    # === Bass ===
    "Spinz 808":              _sfz("freepats/synth-bass-1/SynthBass1 20190723.sfz", 38, wet="808_clean"),
    "Clean 808":              _sfz("freepats/synth-bass-1/SynthBass1 20190723.sfz", 38, wet="808_clean"),
    "Distorted 808":          _sfz("freepats/synth-bass-1/SynthBass1 20190723.sfz", 38, wet="808_clean", fx=("sat",)),
    "Saturated 808":          _sfz("freepats/synth-bass-1/SynthBass1 20190723.sfz", 38, wet="808_clean", fx=("sat",)),
    "Reese Bass":             _sfz("freepats/synth-bass-2/SynthBass2 20210405.sfz", 38, wet="808_clean", fx=("detune",)),
    "Sine Sub Bass":          _sfz("freepats/synth-bass-2/SynthBass2 20210405.sfz", 38, wet="808_clean"),
    "Moog Bass":              _sfz("freepats/synth-bass-lead/SynthBassLead 20200522.sfz", 38, wet="bass_warm"),
    "Analog Synth Bass":      _sfz("freepats/synth-bass-1/SynthBass1 20190723.sfz", 38, wet="bass_warm"),
    "Electric Bass":          _sfz("freepats/electric-bass-YR/FingerBassYR 20190930.sfz", 33, lokey=28, hikey=55, wet="bass_warm"),
    "Fretless Bass":          _gm(35, wet="bass_warm", lokey=28, hikey=60),

    # === Pads ===
    "Analog Pad":             _sfz("freepats/sweep-pad/SweepPad 20190813.sfz", 95, wet="pad_lush"),
    "Juno Pad":               _sfz("freepats/synth-pad-bowed/SynthPadBowed 20190719.sfz", 89, wet="pad_lush"),
    "Prophet Pad":            _sfz("freepats/sweep-pad/SweepPad 20190813.sfz", 90, wet="pad_lush"),
    "Choir Pad":              _gm(52, wet="choir_ethereal"),
    "Air Pad":                _sfz("freepats/synth-pad-bowed/SynthPadBowed 20190719.sfz", 89, wet="pad_lush"),
    "Dream Pad":              _sfz("freepats/sweep-pad/SweepPad 20190813.sfz", 95, wet="dream"),
    "Ambient Pad":            _sfz("freepats/synth-pad-bowed/SynthPadBowed 20190719.sfz", 89, wet="dream"),
    "Tape Pad":               _sfz("freepats/sweep-pad/SweepPad 20190813.sfz", 95, wet="pad_lush", fx=("tape",)),
    "Warm Vintage Pad":       _sfz("freepats/sweep-pad/SweepPad 20190813.sfz", 89, wet="pad_lush"),
    "Granular Pad":           _sfz("freepats/new-age/NewAge 20190730.sfz", 88, wet="dream"),

    # === Bells & Plucks ===
    "FM Bell":                _sfz("freepats/synth-crystal/SynthCrystal 20190812.sfz", 98, lokey=60, hikey=96, wet="bell_air"),
    "Music Box":              _gm(10, wet="bell_air", lokey=60, hikey=96),
    "Mallet Bell":            _gm(11, wet="bell_air", lokey=53, hikey=89),
    "Glass Bell":             _sfz("freepats/synth-crystal/SynthCrystal 20190812.sfz", 98, lokey=60, hikey=96, wet="bell_air"),
    "Digital Bell":           _sfz("freepats/tubular-bells1/TubularBells 20241130.sfz", 14, lokey=57, hikey=85, wet="bell_air"),
    "Kalimba":                _gm(108, wet="pluck_bright", lokey=53, hikey=89),
    "Soft Pluck":             _sfz("freepats/synth-square/SynthSquare 20200512.sfz", 80, wet="pluck_bright"),
    "Wavetable Pluck":        _sfz("freepats/synth-crystal/SynthCrystal 20190812.sfz", 98, wet="pluck_bright"),
    "Analog Pluck":           _sfz("freepats/synth-square/SynthSquare 20200512.sfz", 80, wet="pluck_bright"),
    "Harp Pluck":             _gm(46, wet="bell_air"),
    "Celesta":                _gm(8, wet="bell_air", lokey=60, hikey=96),
    "Bell Piano":             _gm(8, wet="bell_air", lokey=48, hikey=84),

    # === Strings & Choir (GM patches elevated by lush wet profiles) ===
    "Chamber Strings":        _gm(48, wet="strings_hall"),
    "Legato Strings":         _gm(49, wet="strings_hall"),
    "Staccato Strings":       _gm(48, wet="strings_hall"),
    "String Ensemble":        _gm(48, wet="strings_hall"),
    "Solo Violin":            _gm(40, wet="strings_hall"),
    "Solo Cello":             _gm(42, wet="strings_hall", lokey=36, hikey=72),
    "Boys Choir":             _gm(52, wet="choir_ethereal"),
    "Mixed Choir":            _gm(52, wet="choir_ethereal"),
    "Vocal Pad":              _gm(54, wet="choir_ethereal"),
    "Ethereal Choir":         _gm(53, wet="choir_ethereal"),
    "Mellotron Strings":      _gm(48, wet="strings_hall", fx=("tape",)),
    "Mellotron Choir":        _gm(52, wet="choir_ethereal", fx=("tape",)),

    # === Leads ===
    "Analog Lead":            _sfz("freepats/synth-fifths/SynthFifths 20200519.sfz", 86, wet="lead_bright"),
    "Saw Lead":               _sfz("freepats/synth-bass-lead/SynthBassLead 20200522.sfz", 81, wet="lead_bright"),
    "Supersaw Lead":          _sfz("freepats/synth-bass-lead/SynthBassLead 20200522.sfz", 81, wet="lead_bright", fx=("detune",)),
    "Square Lead":            _sfz("freepats/synth-square/SynthSquare 20200512.sfz", 80, wet="lead_bright"),
    "Mono Synth Lead":        _sfz("freepats/synth-fifths/SynthFifths 20200519.sfz", 86, wet="lead_bright"),
    "Digital Lead":           _sfz("freepats/synth-crystal/SynthCrystal 20190812.sfz", 98, wet="lead_bright"),
    "Ambient Lead":           _sfz("freepats/synth-fifths/SynthFifths 20200519.sfz", 86, wet="dream"),

    # === Modern Trap/R&B staples (incl. processed FX variants) ===
    # synth-soundtrack renders a fifth sharp (MIDI 60 -> G4), out of tune with the
    # other synths — repointed to C4-correct FreePats sources for pitch consistency.
    "Vintage Synth":          _sfz("freepats/synth-bass-lead/SynthBassLead 20200522.sfz", 90, wet="pad_lush"),
    "DX7 Electric Piano":     _gm(5, wet="ep_warm"),
    "DX7 Bell":               _sfz("freepats/synth-crystal/SynthCrystal 20190812.sfz", 98, lokey=60, hikey=96, wet="bell_air"),
    "Synth Brass":            _gm(62, wet="lead_bright"),
    "Arpeggiated Synth":      _sfz("freepats/synth-crystal/SynthCrystal 20190812.sfz", 98, wet="pluck_bright"),
    "Reverse Piano":          _sfz(GRAND, 0, wet="keys_grand", fx=("reverse",)),
    "Reverse Bell":           _sfz("freepats/synth-crystal/SynthCrystal 20190812.sfz", 98, lokey=60, hikey=96, wet="bell_air", fx=("reverse",)),
    "Filtered Synth":         _sfz("freepats/synth-square/SynthSquare 20200512.sfz", 80, wet="pad_lush", fx=("filter",)),
    "Detuned Keys":           _sfz("freepats/fm-piano1/FM-Piano1 20190916.sfz", 4, wet="ep_warm", fx=("detune",)),
    "Detuned Pad":            _sfz("freepats/sweep-pad/SweepPad 20190813.sfz", 95, wet="pad_lush", fx=("detune",)),
    "Sub Drone":              _sfz("freepats/synth-bass-2/SynthBass2 20210405.sfz", 38, wet="pad_lush"),

    # === Drums (authentic TR-808 via SoundFont, GM channel-10 layout; kept dry/punchy) ===
    "drum:trap_kit":  RenderSpec(engine="sf2", soundfont=TRAP_DRUM_SOUNDFONT, is_drum=True),
    "drum:full_kit":  RenderSpec(engine="sf2", soundfont=TRAP_DRUM_SOUNDFONT, is_drum=True),
    "drum:kick":      RenderSpec(engine="sf2", soundfont=TRAP_DRUM_SOUNDFONT, is_drum=True),
    "drum:snare":     RenderSpec(engine="sf2", soundfont=TRAP_DRUM_SOUNDFONT, is_drum=True),
    "drum:hihat":     RenderSpec(engine="sf2", soundfont=TRAP_DRUM_SOUNDFONT, is_drum=True),
    "drum:hihat_open":RenderSpec(engine="sf2", soundfont=TRAP_DRUM_SOUNDFONT, is_drum=True),
    "drum:clap":      RenderSpec(engine="sf2", soundfont=TRAP_DRUM_SOUNDFONT, is_drum=True),

    # === Harvested sampled instruments (Decent Sampler libraries -> SFZ via
    # tools/dspreset2sfz.py; installed by setup_instruments_sampled.sh into
    # instruments/sampled/). Real recorded clips played by sfizz — no plugin, no
    # headless-state problem. Source: Korg X5D rompler (J0rgeSerran0 on GitHub). ===
    "Super EP":        _sfz("sampled/Super EP/Super EP.sfz", 5, wet="ep_warm"),
    "Stereo Keys":     _sfz("sampled/Stereo Keys/Stereo Keys.sfz", 5, wet="ep_warm"),
    "Digital Piano":   _sfz("sampled/Digital Piano/Digital Piano.sfz", 5, wet="keys_grand"),
    "Fat Piano":       _sfz("sampled/Fat Piano/Fat Piano.sfz", 0, wet="keys_grand"),
    "Ice Bells":       _sfz("sampled/Ice Bells/Ice Bells.sfz", 11, lokey=60, hikey=96, wet="bell_air"),
    "Java Bells":      _sfz("sampled/Java Bells/Java Bells.sfz", 14, lokey=60, hikey=96, wet="bell_air"),
    "Lunar Bells":     _sfz("sampled/Lunar Bells/Lunar Bells.sfz", 98, lokey=60, hikey=96, wet="bell_air"),
    "Big Swell Pad":   _sfz("sampled/Big Swell Pad/Big Swell Pad.sfz", 89, wet="pad_lush"),
    "New Worlds Pad":  _sfz("sampled/New Worlds Pad/New Worlds Pad.sfz", 95, wet="dream"),
    "Layer Synth":     _sfz("sampled/Layer Synth/Layer Synth.sfz", 90, wet="pad_lush"),
    "Full Strings":    _sfz("sampled/Full Strings/Full Strings.sfz", 48, wet="strings_hall"),
    "String Machine":  _sfz("sampled/String Machine/String Machine.sfz", 48, wet="strings_hall"),
    "Choir Vox":       _sfz("sampled/Choir Vox/Choir Vox.sfz", 52, wet="choir_ethereal"),
    "Analog Bass":     _sfz("sampled/Analog Bass/Analog Bass.sfz", 38, wet="bass_warm"),

    # === SFZ-native CC0 libraries (real recordings) from the sfzinstruments org,
    # installed verbatim by setup_instruments_sampled.sh. No conversion. ===
    "Concert Grand":   _sfz("sampled/SplendidGrandPiano/Splendid Grand Piano.sfz", 0, wet="keys_grand"),
    "CP-80":           _sfz("sampled/GregSullivan.E-Pianos/CP80/CP80.sfz", 2, wet="ep_warm"),
    "Pianet":          _sfz("sampled/GregSullivan.E-Pianos/Pianet T/Pianet T.sfz", 4, wet="ep_warm"),
    "Marimba":         _sfz("sampled/Terkelsen.Marimba/Terkelsen's Marimba.sfz", 12, wet="bell_air"),

    # === Orchestra & band — real recordings via Virtual Playing Orchestra (SFZ)
    # and MTG Solo Sax. lokey/hikey = each instrument's range so a vocal melody is
    # octave-fit into it by the MIDI builder. Euphonium approximates with the VPO
    # trombone (no good free euphonium library). ===
    "Violin":          _sfz("sampled/VPO/Strings/1st-violin-SOLO-sustain.sfz", 40, lokey=55, hikey=100, wet="strings_hall"),
    "Viola":           _sfz("sampled/VPO/Strings/viola-SOLO-sustain.sfz", 41, lokey=48, hikey=88, wet="strings_hall"),
    "Cello":           _sfz("sampled/VPO/Strings/cello-SOLO-sustain.sfz", 42, lokey=36, hikey=80, wet="strings_hall"),
    "String Bass":     _sfz("sampled/VPO/Strings/bass-SOLO-sustain.sfz", 43, lokey=28, hikey=58, wet="strings_hall"),
    # Brass — reverted to VPO (user preferred it to VSCO2) with the lush strings_hall
    # reverb (like the woodwinds). Free brass ceiling; user chose VPO as lesser evil.
    "French Horn":     _sfz("sampled/VPO/Brass/french-horn-SOLO-sustain.sfz", 60, lokey=40, hikey=77, wet="strings_hall"),
    "Trumpet":         _sfz("sampled/VPO/Brass/trumpet-SOLO-sustain.sfz", 56, lokey=54, hikey=84, wet="strings_hall"),
    "Trombone":        _sfz("sampled/VPO/Brass/trombone-SOLO-sustain.sfz", 57, lokey=40, hikey=72, wet="strings_hall"),
    "Tuba":            _sfz("sampled/VPO/Brass/tuba-SOLO-sustain.sfz", 58, lokey=28, hikey=60, wet="strings_hall"),
    "Euphonium":       _sfz("sampled/VPO/Brass/trombone-SOLO-sustain.sfz", 57, lokey=34, hikey=70, wet="strings_hall"),
    "Flute":           _sfz("sampled/VPO/Woodwinds/flute-SOLO-sustain.sfz", 73, lokey=60, hikey=92, wet="strings_hall"),
    "Clarinet":        _sfz("sampled/VPO/Woodwinds/clarinet-SOLO-sustain.sfz", 71, lokey=50, hikey=84, wet="strings_hall"),
    "Saxophone":       _sfz("sampled/MTG.SoloSax/MTG Solo Saxophones/MTG Alto Sax.sfz", 65, lokey=49, hikey=80, wet="strings_hall"),

    # === More synths (Korg X5D rompler patches, harvested via dspreset2sfz.py) ===
    "Megatron":        _sfz("sampled/Megatron/Megatron.sfz", 90, wet="pad_lush"),
    "Moonstone":       _sfz("sampled/Moonstone/Moonstone.sfz", 95, wet="dream"),
    # Karoryfer cowsynth (CC0, SFZ-native) — a different, analog/lo-fi character synth.
    "Vapor Pad":       _sfz("sampled/cowsynth/cowsynth_shifty_pad.sfz", 89, wet="pad_lush"),

    # === Cool modern / underground beat fx-variants on the best sources ===
    "Lo-Fi Piano":     _sfz(GRAND, 0, wet="keys_grand", fx=("lofi",)),
    "Tape Rhodes":     _sfz(JRHODES, 4, wet="ep_warm", fx=("tape",)),
    "Wide Pad":        _sfz("freepats/synth-pad-bowed/SynthPadBowed 20190719.sfz", 89, wet="dream", fx=("detune",)),
    "Lo-Fi Rhodes":    _sfz(JRHODES, 4, wet="ep_warm", fx=("lofi",)),
    "Lo-Fi Pad":       _sfz("freepats/sweep-pad/SweepPad 20190813.sfz", 89, wet="pad_lush", fx=("lofi",)),

    # === Neo-Soul / Contemporary R&B / Avant-Soul pack (real recordings) ===
    "Suitcase Rhodes": _sfz("sampled/jlearman.jRhodes3d/jRhodes3d-st.sfz", 4, lokey=28, hikey=96, wet="ep_warm"),
    "Wonky Piano":     _sfz(GRAND, 0, wet="keys_felt", fx=("detune", "lofi")),
    "DX Piano":        _sfz("sampled/DX Piano/DX Piano.sfz", 5, lokey=36, hikey=96, wet="ep_warm"),
    "Clavinet":        _sfz("sampled/Clavinet/Clavinet.sfz", 7, lokey=36, hikey=96, wet="pluck_bright"),
    "Soul Organ":      _sfz("freepats/DrawbarOrgan/DrawbarOrganEmulation-20190712.sfz", 16, wet="ep_warm"),
    "Vibraphone":      _sfz("sampled/Vibraphone/Vibraphone.sfz", 11, lokey=53, hikey=89, wet="bell_air"),
    "Glockenspiel":    _sfz("sampled/Glockenspiel/Glockenspiel.sfz", 9, lokey=72, hikey=96, wet="bell_air"),
    "Tubular Bells":   _sfz("sampled/Tubular Bells/Tubular Bells.sfz", 14, lokey=53, hikey=77, wet="bell_air"),
    "Kalimba":         _sfz("sampled/Kalimba/Kalimba.sfz", 108, lokey=53, hikey=84, wet="bell_air"),
    "Balafon":         _sfz("sampled/Balafon/Balafon.sfz", 12, lokey=48, hikey=84, wet="bell_air"),
    "Mellotron Flute": _sfz("sampled/Mellotron Flute/Mellotron Flute.sfz", 73, lokey=55, hikey=84, wet="strings_hall"),
    "Mellotron Strings":_sfz("sampled/Mellotron Strings/Mellotron Strings.sfz", 48, lokey=48, hikey=84, wet="strings_hall"),
    "Mellotron Choir": _sfz("sampled/Mellotron Choir/Mellotron Choir.sfz", 52, lokey=48, hikey=84, wet="choir_ethereal"),
    "Harp":            _sfz("sampled/Harp/Lapharppick.sfz", 46, lokey=36, hikey=84, wet="bell_air"),
    "Lately Bass":     _sfz("freepats/lately-bass/LatelyBass 20240409.sfz", 39, lokey=28, hikey=55, wet="bass_warm"),
    "Soul Bass":       _sfz("freepats/electric-bass-YR/FingerBassYR 20190930.sfz", 33, lokey=28, hikey=55, wet="bass_warm"),
    "Soul Guitar":     _sfz("freepats/e-guitar-FSBS-clean/EGuitarFSBS-bridge-clean-20220911.sfz", 27, lokey=40, hikey=84, wet="guitar_clean"),
    "Acoustic Guitar": _sfz("sampled/OvationGuitar/Ovation Guitar (mw1 for 12-string).sfz", 25, lokey=48, hikey=88, wet="guitar_clean"),

    # === Back-compat aliases (not shown in the menu): saved projects reference these names,
    # so they must keep resolving, each with a wet profile. ===
    "Rhodes EP":      _sfz("freepats/fm-piano1/FM-Piano1 20190916.sfz", 4, wet="ep_warm"),
    "Wurli EP":       _sfz("freepats/fm-piano2/FM-Piano2 20161112.sfz", 5, wet="ep_warm"),
    "Warm Keys":      _sfz("freepats/old-piano-FB/PianoFB 20200401.sfz", 0, wet="keys_grand"),
    "Soft Pad":       _sfz("freepats/synth-pad-bowed/SynthPadBowed 20190719.sfz", 89, wet="pad_lush"),
    "Smooth Bass":    _sfz("freepats/lately-bass/LatelyBass 20240409.sfz", 39, wet="bass_warm"),
    "808 Bass":       _sfz("freepats/synth-bass-1/SynthBass1 20190723.sfz", 38, wet="808_clean"),
    "Trap Keys":      _sfz("freepats/fm-piano1/FM-Piano1 20190916.sfz", 4, wet="ep_warm"),
    "Bells":          _sfz("freepats/tubular-bells1/TubularBells 20241130.sfz", 14, lokey=57, hikey=85, wet="bell_air"),
    "Dark Pluck":     _sfz("freepats/synth-square/SynthSquare 20200512.sfz", 80, wet="pluck_bright"),
    "EDM Pluck":      _sfz("freepats/synth-crystal/SynthCrystal 20190812.sfz", 98, wet="pluck_bright"),
    "Big Pad":        _sfz("freepats/sweep-pad/SweepPad 20190813.sfz", 95, wet="pad_lush"),
    "House Bass":     _sfz("freepats/electric-bass-YR/FingerBassYR 20190930.sfz", 33, lokey=26, hikey=46, wet="bass_warm"),
    "Electric Piano": _sfz("freepats/fm-piano2/FM-Piano2 20161112.sfz", 5, wet="ep_warm"),
    "Dreamy Keys":    _sfz("freepats/new-age/NewAge 20190730.sfz", 88, wet="pad_lush"),
    "Electric Guitar":_sfz("freepats/e-guitar-FSBS-clean/EGuitarFSBS-bridge-clean-20220911.sfz", 27, lokey=40, hikey=86, wet="guitar_clean"),
    "Lo-Fi Keys":     _sfz("freepats/old-piano-FB/PianoFB 20200401.sfz", 0, wet="keys_grand", fx=("lofi",)),
}

# Sub Bass kept as both a curated name and an alias-compatible key.
REGISTRY.setdefault("Sub Bass", _sfz("freepats/synth-bass-2/SynthBass2 20210405.sfz", 38, wet="808_clean"))

# Back-compat: the menu badges names "(VST)" in the UI but sends the bare key.
# The suffixed keys must keep resolving for saved projects that stored them.
REGISTRY.setdefault("Grand Piano (VST)", REGISTRY["Grand Piano"])
REGISTRY.setdefault("Surge Synth (VST)", REGISTRY["Surge Synth"])

# Chord stabs reuse any melodic entry via chord:-prefix stripping in _spec_for.
