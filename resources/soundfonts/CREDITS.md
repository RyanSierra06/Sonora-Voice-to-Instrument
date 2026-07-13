# Sound Assets — Credits & Licenses

Sonora renders instruments through three engines (see `backend/pipeline/instruments/catalog.py`),
then bakes a per-instrument "wet" reverb/space profile into the render
(`backend/instrument_fx.py`, built on `pedalboard`):

- **VST3 plugins** via `bin/vst_render` (a headless JUCE host) — real producer
  plugins + their sample libraries. Downloaded by `scripts/mac/setup_plugins.sh` into
  `../plugins/` (gitignored); a tiny committed state file in `../plugin_state/`
  makes the plugin load its library headlessly. Falls back to the SFZ/SF2 path.
- **SFZ multisamples** via `bin/sfizz_render` — the high-quality, modern
  genre-focused instruments. Downloaded by `scripts/mac/setup_instruments.sh` (FreePats)
  and `scripts/mac/setup_instruments_hq.sh` (jRhodes, Salamander) into `../instruments/`
  (gitignored).
- **SoundFonts** via FluidSynth — drums, plus GM patches (strings, choir, harp,
  celesta, organ, …) that have no free SFZ yet and are instead elevated by the
  baked wet profile. Downloaded by `scripts/mac/setup_soundfont.sh` into this folder
  (gitignored).

## SFZ instruments (`instruments/freepats/…`)

All are **FreePats** SFZ instruments under **Creative Commons Zero v1.0 (CC0 /
public domain)** — free to use and redistribute, including commercially.
Source: <https://github.com/orgs/freepats/repositories>

| Sonora name(s) | FreePats repo |
|---|---|
| Wurlitzer 200A, DX7 Electric Piano, Detuned Keys | fm-piano1 / fm-piano2 |
| Upright Piano, Lo-Fi Keys | old-piano-FB |
| Juno Pad, Air Pad, Ambient Pad | synth-pad-bowed |
| (Smooth Bass alias) | lately-bass |
| Spinz/Clean/Distorted/Saturated 808, Analog Synth Bass | synth-bass-1 |
| Sine Sub Bass, Reese Bass, Sub Drone | synth-bass-2 |
| Digital Bell | tubular-bells1 |
| Soft Pluck, Analog Pluck, Square Lead | synth-square |
| Saw/Supersaw Lead, Moog Bass | synth-bass-lead |
| Analog Lead, Mono Synth Lead, Ambient Lead | synth-fifths |
| FM/Glass Bell, Wavetable Pluck, Digital Lead, Arpeggiated Synth | synth-crystal |
| Analog/Prophet/Dream/Tape/Warm Vintage Pad | sweep-pad |
| Electric Bass | electric-bass-YR |
| Vintage Synth, Filtered Synth | synth-soundtrack |
| Granular Pad | new-age |
| Clean Strat/Tele, Fingerpicked/Ambient/Lo-Fi/Dream Guitar | e-guitar-FSBS-clean |

## High-quality SFZ instruments (`instruments/…`, via `setup_instruments_hq.sh`)

| Sonora name(s) | Library | Source | License |
|---|---|---|---|
| Rhodes Mk I, Rhodes Suitcase, Neo Soul Electric Piano | jRhodes3c (1977 Rhodes Mark I Stage 73) | Jeff Learman, via <https://github.com/sfzinstruments/jlearman.jRhodes3c> | Free for any use (attribution appreciated) |
| Steinway Grand Piano, Yamaha C7 Piano, Felt Piano, Tape Piano, Reverse Piano | Salamander Grand Piano V3 (Yamaha C5) | Alexander Holm, via <https://github.com/sfzinstruments/SalamanderGrandPiano> | **CC-BY 3.0 — attribution required** |

## Harvested sampled instruments (`instruments/sampled/…`, via `setup_instruments_sampled.sh`)

These are **Decent Sampler libraries converted to SFZ** by `tools/dspreset2sfz.py` (the
note-map XML → SFZ; the recorded WAV clips are played by `bin/sfizz_render`). No plugin is
used — only the open samples + a generated config. Harvested for **personal use**; verify the
source's terms before any redistribution.

| Sonora names | Library | Source | License |
|---|---|---|---|
| Super EP, Stereo Keys, Digital Piano, Fat Piano, Ice/Java/Lunar Bells, Big Swell Pad, New Worlds Pad, Layer Synth, Full Strings, String Machine, Choir Vox, Analog Bass | Korg X5D (90s rompler) Decent Sampler pack | J0rgeSerran0, via <https://github.com/J0rgeSerran0/Decent-Sampler-Samples> | Free download; personal-use harvest (verify before redistributing) |

## SFZ-native libraries (`instruments/sampled/…`, via `setup_instruments_sampled.sh`)

Real recorded instruments already in SFZ form — installed verbatim (no conversion), all **CC0**
(public domain), from the `sfzinstruments` GitHub org.

| Sonora names | Library | Source | License |
|---|---|---|---|
| Wurlitzer 200A, CP-80, Pianet | GregSullivan's E-Pianos (real Wurlitzer EP200 / CP-80 / Pianet T) | <https://github.com/sfzinstruments/GregSullivan.E-Pianos> | CC0 |
| Concert Grand | Splendid Grand Piano | <https://github.com/sfzinstruments/SplendidGrandPiano> | CC0 |
| Violin, Viola, Cello, String Bass, French Horn, Trumpet, Trombone, Tuba, Euphonium*, Flute, Clarinet | Virtual Playing Orchestra 3 (strings + brass + woodwinds; built from VSCO2 CE / Sonatina / Univ. of Iowa / Philharmonia) | Paul Battersby, mirror <https://github.com/open-soundfonts/Virtual_Playing_Orchestra_3> · <https://virtualplaying.com> | Free for any use (see VPO docs) |
| Saxophone | MTG Solo Saxophones (Alto) | <https://github.com/sfzinstruments/MTG.SoloSax> | CC0 |

(The VSCO2 CE brass from `instruments/sampled/VSCO2/` is installed but no longer wired — brass was
reverted to VPO by user preference.)
| Vapor Pad | Karoryfer cowsynth (analog/lo-fi character synth) | <https://github.com/sfzinstruments/karoryfer.cowsynth> | CC0 |

## Neo-Soul / R&B pack (`instruments/sampled/…`)

| Sonora name | Library | Source | License |
|---|---|---|---|
| Suitcase Rhodes | jRhodes3d (1977 Rhodes; `prefix_sfz_path`→`default_path` patched for sfizz) | <https://github.com/sfzinstruments/jlearman.jRhodes3d> | Free for any use |
| Wonky Piano | Salamander grand + detune/lo-fi fx (Frank-Ocean-"Blonde" style) | (fx-variant) | CC-BY 3.0 |
| DX Piano, Clavinet | VCSL TX81Z (FM Piano / Clavisynth) — `wav2sfz.py` | <https://github.com/sgossner/VCSL> | CC0 |
| Vibraphone, Glockenspiel, Tubular Bells, Kalimba, Balafon | VCSL idiophones — `wav2sfz.py` | <https://github.com/sgossner/VCSL> | CC0 |
| Mellotron Flute / Strings / Choir | Mellotron-SFZ (MkII Flute, MkII Violins, Combined Choir) | <https://github.com/ExistentiaVirae/Mellotron-SFZ> | Free, **non-commercial** |
| Harp | Picked Lap Harp | <https://github.com/sfzinstruments/PickedLapharp> | CC0 |
| Soul Organ | FreePats Drawbar Organ Emulation (Hammond) | <https://freepats.zenvoid.org/Organ/electric-organ.html> | CC0 |
| Lately Bass, Soul Bass, Soul Guitar | FreePats lately-bass / electric-bass-YR / e-guitar-FSBS-clean | <https://github.com/orgs/freepats/repositories> | CC0 |
| Acoustic Guitar | Ovation 12-string Guitar | <https://github.com/sfzinstruments/OvationGuitar> | CC0 |

(Dropped from the menu: dsmolken double-bass [pizz slapped], Damiens funk guitar [too staccato], Korg
Rock Organ, Mbira [non-chromatic/too quiet] — installed copies may remain but aren't wired.)

The "cool modern / underground" menu entries (Lo-Fi Piano, Tape Rhodes, Wide Pad, Lo-Fi Keys,
Detuned Keys, Distorted 808, Reverse Bell/Piano, the Analog-Lead family, etc.) are **fx-variants**
of the sources already credited above (Salamander, jRhodes, FreePats) — the same samples run through
the `instrument_fx` chain (lo-fi / tape / detune / reverse / saturation). No new libraries.

\* Euphonium has no good free library — it currently uses the VPO **trombone** as the closest
tenor-brass stand-in. (`Marimba` from Terkelsen — <https://github.com/sfzinstruments/Terkelsen.Marimba>, CC0 — is installed but no longer in the menu.)

### What "(VST)" means in the instrument menu
Every instrument is badged **"(VST)"** in the UI because each is **sourced from a real
VST/sampler library** (the Decent Sampler ecosystem, CC0 SFZ libraries, or the Salamander/jRhodes
multisamples) and rendered headlessly by `bin/sfizz_render`. **"Surge Synth"** is the one that
**runs a real VST plugin live** (Surge XT). The badge denotes plugin/sampler-library-grade source,
not that a plugin executes at render time (only Surge does).

## VST3 plugins (`plugins/…`, via `setup_plugins.sh`)

| Sonora name | Plugin | Source | License |
|---|---|---|---|
| Surge Synth (VST) | Surge XT (default patch) | <https://surge-synthesizer.github.io/> | **GPL-3.0** (free OSS synth). Using it in music is unrestricted; binary redistribution carries GPL-3.0 source-offer obligations — `setup_plugins.sh` *fetches* it rather than bundling. |

This is the one **real VST3** in the catalog: a sung line → MIDI → Surge XT →
audio, proven end-to-end through `bin/vst_render`. The rest of the curated catalog
is high-quality **SFZ multisamples** (above) — that engine loads any curated sound
headlessly and deterministically, whereas Surge/Decent-Sampler restore a *specific*
patch via their editor/message thread, which an offline renderer can't drive (so
per-patch curated VST sounds aren't used). `"Grand Piano (VST)"` likewise renders
through the Salamander SFZ grand (CC-BY 3.0, above) — its `DecentSampler.vst3`/state
are optional and unused unless installed.

## GM-elevated instruments (FluidR3 + baked wet profile)

Where no free SFZ exists yet, the instrument renders from `FluidR3_GM.sf2` with a
lush `instrument_fx` profile doing the production lifting (see the `_gm(...)`
entries in `pipeline/instruments/catalog.py`): strings, choir, harp, celesta, music box,
organ, clavinet, fretless bass, synth brass, CP-70, Jazz/Nylon/Steel guitars.
These can be swapped to real SFZ later (e.g. VSCO 2 CE, CC0) without UI changes.

## SoundFonts (`*.sf2`)

| File | Purpose | Source | License |
|------|---------|--------|---------|
| `FluidR3_GM.sf2` | GM fallback + GM-elevated instruments | FluidR3 (Frank Wen), via PianoBooster | MIT-style |
| `trap_kit.sf2` | `drum:*` — authentic Roland TR-808 kit (GM ch-10 layout) | "TR-808 Drums" by Thomas Hammer & Jeremy Arsenault (HammerSound), via github.com/vigliensoni/soundfonts | MIT |

## Engine & post-FX

`bin/sfizz_render` is built from **sfizz** (<https://github.com/sfztools/sfizz>,
BSD-2-Clause / LGPL) by `scripts/mac/setup_engine.sh`. It is invoked as a standalone
subprocess (arm's-length), like the `fluidsynth` CLI.

The baked "wet" stage uses **pedalboard** (Spotify, GPL-3.0;
<https://github.com/spotify/pedalboard>) as a Python library — see
`backend/instrument_fx.py`. If it is unavailable the stage degrades to a small
built-in Schroeder reverb so renders are still wet.
