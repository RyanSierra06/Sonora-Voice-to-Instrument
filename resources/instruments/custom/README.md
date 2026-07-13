# Imported instruments — drop-in folder

Put instruments here and they appear in the app's instrument dropdown under an
**"Imported"** section at the bottom. The section only shows up when at
least one valid instrument is here — with the folder empty, the menu is exactly
the stock list. **No rebuild needed:** the list rescans every time you open the
instrument dropdown.

## Two ways to add an instrument

### 1. SFZ multisample (recommended — this is what the built-in instruments use)

One subfolder per instrument, containing an `.sfz` file plus the samples it
references (sample paths inside the `.sfz` must be relative, e.g.
`sample=samples/C4.flac`):

```
custom/
└── My Warm Keys/
    ├── My Warm Keys.sfz      ← named after the folder (preferred), or any .sfz
    └── samples/
        ├── C2.flac
        └── ...
```

The folder name is the display name and must be unique. If several `.sfz`
files exist, the one matching the folder name wins, else the first
alphabetically. Free, high-quality SFZ instruments: https://freepats.zenvoid.org
and https://sfzinstruments.github.io

### 2. SoundFont

Drop a `.sf2` file directly into `custom/` — `My Organ.sf2` shows up as
**My Organ**. (If a folder and an .sf2 share a name, the folder wins.)

## Optional `instrument.json` (SFZ folders only)

Add an `instrument.json` next to the `.sfz` to override defaults. Every field
is optional; a malformed file is simply ignored:

```json
{
  "label": "Warm Tape Keys",
  "sfz": "main.sfz",
  "program": 4,
  "lokey": 36,
  "hikey": 96,
  "wet_profile": "ep_warm",
  "fx": ["tape", "detune"]
}
```

- `label` — display name in the menu (default: folder name).
- `sfz` — which .sfz to use (default: folder-name match, else first).
- `program` — General MIDI program 0–127 used only if the SFZ can't render
  (default 0, grand piano).
- `lokey` / `hikey` — playable MIDI range; notes outside are clamped
  (default 0/127).
- `wet_profile` — baked effect chain. One of: `keys_grand`, `keys_felt`,
  `ep_warm`, `pad_lush`, `choir_ethereal`, `strings_hall`, `bell_air`,
  `pluck_bright`, `guitar_clean`, `dream`, `lead_bright`, `bass_warm`,
  `808_clean`, `drums_room` (default: dry).
- `fx` — extra character modifiers, any of: `reverse`, `sat`, `filter`,
  `lofi`, `tape`, `detune` (default: none).

## Notes

- A broken/invalid `.sfz` never crashes a render — it falls back to a General
  MIDI sound.
- If you **replace the samples** of an instrument but keep the same folder
  name, delete `~/Library/Application Support/Sonora/note_banks/` so the
  note editor's cached audition notes re-render with the new sound.
- Projects saved with a custom instrument keep their rendered audio even if
  you later remove the instrument; re-converting then falls back to a General
  MIDI sound.
