# Plugin state files (committed)

This directory holds small **VST3 plugin state** files that `bin/vst_render`
restores headlessly (via `setStateInformation`) so a plugin auto-loads the right
sample library without a GUI. Unlike `plugins/` (gitignored binaries + samples),
these are tiny and **committed**, so a fresh checkout renders the right sound once
`setup_plugins.sh` has fetched the matching library to its fixed path.

## How to capture `grand_piano.vststate` (one-time, dev machine)

1. Run `scripts/mac/setup_plugins.sh` (downloads Decent Sampler + the
   Pianobook grand into `plugins/`, at the fixed path the state will reference).
2. Open Decent Sampler in any DAW/VST3 host and load that grand library.
3. Save the plugin's VST3 **state** (host "save preset"/export state) here as
   `grand_piano.vststate`.
4. Verify:
   ```
   bin/vst_render --vst plugins/DecentSampler.vst3 \
     --state plugin_state/grand_piano.vststate \
     --midi test.mid --wav /tmp/p.wav -s 44100
   ```
   The WAV should be a recognizable piano.

The registry entry `"Grand Piano (VST)"` (in `backend/pipeline/instruments/catalog.py`)
points at `DecentSampler.vst3` + `grand_piano.vststate`. Until this file exists,
that instrument falls back to the Salamander SFZ grand — the app keeps working.
