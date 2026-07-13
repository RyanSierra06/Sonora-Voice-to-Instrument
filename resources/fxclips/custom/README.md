# Imported FX — drop-in folder

Drop **`.wav` files** into this folder and they appear in the app's FX browser
(the FX button in the transport bar) under an **"Imported"** section at the bottom
of the list. The section only shows up when at least one WAV is here — with the
folder empty, the FX menu is exactly the stock list.

- **WAV only.** Other file types (including this README) are ignored.
- Any sample rate / channel count works — clips are converted to mono 44.1 kHz
  when loaded.
- File names become display names: `neon_riser.wav` → **Neon Riser**
  (underscores to spaces, Title Case).
- Subfolders work too and keep their grouping: `custom/glitches/tape_stop.wav`
  shows under an **"Imported - glitches"** section.
- After adding files, re-run the build/launch script (`scripts/mac/run.sh`) once — the
  build copies `resources/` into the app bundle. From then on the FX browser
  rescans every time it opens.
- Clips you insert into a project are copied into the project itself, so
  deleting a WAV here never breaks an existing project.
