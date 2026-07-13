# Frontend Reorganization — By-Feature Folders & File Splitting

**Branch:** `refactor/frontend-by-feature` (29 commits on top of `af8220f`)
**Guarantee:** zero behavior change. Only file moves, `#include` path rewrites, and *mechanical* code splitting (whole methods/classes moved between files, bodies byte-identical). No CMakeLists.txt changes were needed or made.

## Why

`src/frontend/` (~40k lines of JUCE C++) had grown organically: the effects **menu UI** and the FX **DSP engine** shared one `fx/` folder, the DAW editor was a single flat `editor/` folder, and a dozen files exceeded 1,000 lines (WaveformComponent.cpp at 3,056; MainComponentEffectsPanel.cpp at 2,194; HomeScreenComponent.cpp at 2,100; ProjectManager.cpp at 2,029; MainComponent.h at 1,543…). The goal: repartition the frontend **by screen (home, DAW editor) and by feature** (clips, effects UI, FX DSP, tempo, notes, fades, envelope…), and split oversized files toward a 300–500-line target so the code is easy to navigate and read.

## The new layout

```
src/frontend/
├── main.cpp
├── app/             ViewManager, MicrophonePermission (.h/.mm/stub)     [unchanged]
├── common/          TitleLogo.h, ColorPalette.h                        [unchanged]
├── audio/           AudioPlayer, AudioRecorder (PortAudio engine)      [unchanged]
├── home/            ── HOME SCREEN ──
│   ├── HomeScreenComponent.{h,cpp}   shell: ctor, paint, resized
│   ├── HomeScreenComponentGrid.cpp   project grid, filtering, empty state
│   ├── HomeScreenComponentActions.cpp  open/rename/trash/context menus, settings IO
│   ├── HomeLookAndFeel.h             the two home LookAndFeel classes
│   ├── HomeSidebar / ProjectCard / QuickStartSection / SearchFilterBar / DAWColors.h
│   ├── panels/      HomeSettingsPanel.cpp, HomeHelpPanel.cpp
│   └── dialogs/     CreateProjectDialog.cpp, RenameProjectDialog.cpp, DialogButton.h
├── editor/          ── DAW SCREEN ──
│   ├── core/        MainComponent.h (+.cpp ctor/dtor), Setup, Layout, Timer,
│   │                Keyboard, Mouse, PlayheadPaint, PlayheadOverlay.h
│   ├── tracks/      TrackInfo.h, TrackControlPanel, TrackLaneComponent,
│   │                TrackOps (CRUD+collisions), ClipResize, ClipDrag,
│   │                TrackState (volume/mute/instrument/split), TrackLayout
│   ├── clips/       AudioClip.{h,cpp}, AudioClipFx.cpp, WaveformComponent.{h,cpp},
│   │                WaveformComponentRender / MouseDown / MouseDrag / MouseUp
│   ├── selection/   Selection (marquee/group move), PlayheadMouse, PlayheadDrag,
│   │                Clipboard (copy/cut), Paste (paste/duplicate)
│   ├── playback/    BpmControl.{h,cpp-TU}, Record, Transport, PlayerRebuild, Undo
│   ├── persistence/ ProjectIO (load/save orchestration), ImportExport, Session
│   ├── fades/       FadeDotOverlay.h, MainComponentFades, FadeUndo (+overlay impl),
│   │                WaveformComponentFades
│   ├── envelope/    EnvelopeDotOverlay.h, MainComponentEnvelope, WaveformComponentEnvelope
│   ├── notes/       NoteShiftToolbar.h, NoteResetBar.h, MainComponentNotes,
│   │                NoteShift, NoteToolbars, WaveformComponentNotes
│   ├── tempo/       TempoPanel.h, MainComponentTempoPanel, MainComponentClipTempo
│   ├── effects/     ── EFFECTS MENU UI ── FLStudioEffectsDialog.h (EffectValueBox/
│   │                EffectSlider/EffectColors), EffectsPanel.h, EffectsPanel /
│   │                EffectsSections / EffectsPaint / EffectsActions / FxRender TUs
│   ├── panels/      ShortcutsPanel.{h,cpp-TU}, EditorSettingsPanel.h + Paint/Controls
│   │                TUs, InstrumentPicker, FxBrowser, ResetBar, EditorSettings
│   ├── widgets/     IconButton.{h,cpp}, EditorWidgets.h
│   └── internal/    EditorColors.h, AudioMath.h, FadeGeometry.h, FxNames.h,
│                    DAWLookAndFeel.h (umbrella) → DAWButton/DAWCombo/DAWContextMenu LNFs
├── fx/              ── FX DSP ONLY ── EffectSystem.h, CppFxChain, LiveFxPreviewProcessor,
│                    EffectRenderProcessor, effects/ (17 per-effect DSP headers)
├── project/         ProjectManager (CRUD/trash/sort) + Serialize + Load + AudioIO
│                    (sidecar ledger) + Cache (LRU preload/thumbnails) TUs, Project.h
└── voice/           VoiceToInstrument.{h,cpp}, VoiceToInstrumentJob.cpp,
                     PersistentPyWorker.h, TrackConversionOverlay.h
```

The key separation the user asked for: **`editor/effects/` is the effects *menu* (UI)** — the dialog controls, the slide-out panel, its sliders and paint code — while **`fx/` is now purely the DSP engine** (the effect chain, the live C++ preview thread, the Python-subprocess render thread, and the per-effect DSP headers).

## What was done, stage by stage (one commit per step, build verified green at every one)

1. **Deleted dead code:** `fx/EffectEditorPanel.h` (1,030 lines) had **zero includers** and none of its classes were referenced anywhere. Removed in its own commit (recoverable from git history).
2. **Pure moves** (`git mv` only + `#include` path rewrites, 65 changed include lines across 35 files). CMake collects sources with `file(GLOB_RECURSE ... CONFIGURE_DEPENDS)`, so no build-file edits were needed.
3. **Header extractions:**
   - `DAWLookAndFeel.h` (632) → three per-class headers + a 8-line umbrella so its 23 includers needed zero edits.
   - The 12 nested panel/overlay classes inside `MainComponent.h` (BpmControl, PlayheadOverlay, FadeDotOverlay, EnvelopeDotOverlay, ShortcutsPanel, SettingsPanel, EffectsPanel, TempoPanel, NoteShiftToolbar, NoteResetBar, InstrumentPickerPanel, FXClipBrowserPanel) became **out-of-line nested-class definitions** (`class MainComponent::EffectsPanel : … { … }`) in per-feature headers, bottom-included from `MainComponent.h` after the class's closing brace. This preserves access semantics and implicit-inline status exactly; all 26 includers of MainComponent.h kept compiling unchanged. `MainComponent.h`: 1,543 → 881 lines. (`ClipResetBar` stays in the header — its nested `Mode` enum is used in a MainComponent member declaration, so a forward declaration can't replace it.)
   - `PersistentPyWorker` (POSIX warm-Python-worker struct + its Windows stub, both `#if` branches intact) → `voice/PersistentPyWorker.h`.
   - HomeScreen's three file-local classes → `home/HomeLookAndFeel.h`, `home/dialogs/DialogButton.h`.
4. **TU splits.** Every oversized `.cpp` was carved into feature TUs by moving **whole top-level definitions** (functions, file-scope statics, anonymous namespaces, `#if` groups). Every new TU starts with a byte-copy of its source TU's include block (path rewrites only) — this is what guarantees the two same-named `DAWColors` palettes (home vs editor) can never leak into the wrong TU, and it preserves all transitive-include dependencies. 14 source files became 45 focused TUs; the biggest examples:
   - `WaveformComponent.cpp` (3,056) → 8 TUs: core, Render, MouseDown/MouseDrag/MouseUp, plus its envelope/fade/note geometry+drawing moved into `envelope/`, `fades/`, `notes/`.
   - `MainComponentEffectsPanel.cpp` (2,194) → Panel / Sections / Paint / Actions.
   - `HomeScreenComponent.cpp` (2,100) → 7 TUs (shell, grid, actions, 2 panels, 2 dialogs).
   - `ProjectManager.cpp` (2,029) → 5 TUs. The anonymous-namespace **sidecar write-skip ledger** (file-static state shared by the load *and* save paths) lives whole in `ProjectManagerAudioIO.cpp` — splitting its users across TUs would have silently forked the ledger.
   - File-scope statics were assigned to the one TU containing **all** their callers (verified by audit): `extractNoteSegment`→notes, `detectKeyChroma`→FxRender, `neutralizeEffectParams`→EffectsActions, `fxPlusButtonArea`→FxBrowser, note-label statics→WaveformComponentNotes, `computeTracksAudioBytes`→Cache.
5. **AudioClip.h body moves** (1,070 → 712): cold, edit/save-time methods moved to `.cpp` TUs — `effectsJson` + `deepCopyEffects` → `clips/AudioClipFx.cpp` (with explicit `fx/effects/*.h` includes), the fade clamp/migration cluster + `resourceDataKeepingTrim` → `clips/AudioClip.cpp`. **Per-sample/per-paint hot paths stayed inline** (`getPlaybackData`, envelope/fade gain functions, fingerprints, one-line accessors) so playback render performance is untouched.

## What deliberately did NOT change

- **CMakeLists.txt** — untouched. The glob picks up all moves; the `src/frontend/fx` include dir and the `MicrophonePermission_stub.cpp` Apple-side REMOVE_ITEM still point at their (unmoved) paths.
- **Backend contracts** — `VoiceToInstrument.cpp` and `EffectRenderProcessor.cpp` resolve `src/backend` by walking up from `__FILE__` (up to 6 hops); neither file moved deeper, and `resolveBackendDir` stayed in `voice/`. `cli_apply_fx.py` / `cli_convert.py` anchoring unchanged.
- **The two `DAWColors` namespaces** — `home/DAWColors.h` (home palette) and `editor/internal/EditorColors.h` (editor palette) intentionally share a namespace name with different values. They were kept strictly apart (audited: no editor/fx/project TU includes the home palette and vice versa).
- **`fx/effects/*.h`** — the 17 DSP headers didn't move; their `"../EffectSystem.h"` includes still resolve file-relatively.
- **Platform-gated code** — all `#if _WIN32 / JUCE_WINDOWS / __APPLE__ / JUCE_MAC` blocks moved intact (line counts identical before/after).

## Accepted stragglers (mechanical splitting can't shrink a single function/class declaration)

| File | Lines | Why it stays |
|---|---|---|
| `editor/effects/MainComponentEffectsSections.cpp` | 956 | `rebuildSections()` is one 925-line function — the largest in the codebase |
| `editor/core/MainComponent.h` | 881 | a single class declaration can't span headers (down from 1,543) |
| `editor/clips/AudioClip.h` | 712 | remaining members + hot-path inline methods (down from 1,070) |
| `editor/core/MainComponent.cpp` | 682 | the constructor alone is ~610 lines |
| `editor/core/MainComponentTimer.cpp` | 648 | `timerCallback()` is one 615-line function |
| `editor/tracks/MainComponentClipDrag.cpp` | 603 | `onClipDrag` (371) + `onMoveClip` (200) |
| `editor/clips/WaveformComponentMouseDrag.cpp` | 580 | `mouseDrag()` is one 549-line function |
| `audio/AudioPlayer.cpp` / `AudioRecorder.cpp` | 670 / 514 | linear PortAudio wrappers, left untouched by design |
| `fx/effects/ReverbEffect.h` | 504 | one DSP class with private nested structs |

Result: **0 files over 1,000 lines** (was 12, max 3,056); everything else is in or near the 300–500 band across 154 files.

## How it was verified

- **Green build at every commit** (29 commits), plus a full `rm -rf build` clean rebuild at the end: exit 0, and the compiler-warning multiset is *identical* to the pre-refactor baseline (one pre-existing deprecation warning in `tools/vst_render`).
- **Content-preservation diff**: all sources from before and after were normalized (whitespace-trimmed, `#include`/`#pragma once`/blank lines dropped) and diffed as sorted multisets. Every difference is one of the expected mechanical transformations — the deleted dead file, `class X` → `class MainComponent::X` heads, in-class definitions → declaration + `AudioClip::`-qualified definition pairs, added forward declarations and guard comments, and a handful of decorative `// ====` banner lines that dissolved with their sections. **Zero statements changed.**
- **Audits**: no TU mixes the two `DAWColors` palettes; every file-scope static has exactly one definition; platform-gate line counts identical.
- **App smoke test**: the rebuilt `Sonora.app` launches and runs.
- Windows compilation of the `_WIN32` paths (MicrophonePermission_stub, PersistentPyWorker stub) is exercised by CI on push.

## Notes for future work

- Use `git log --follow <file>` to trace history through the renames; splits keep the majority chunk under the original blob where possible.
- New code should follow the include convention: quoted, root-relative from `src/frontend` (e.g. `#include "editor/tempo/TempoPanel.h"`).
- The extracted nested-class headers (e.g. `editor/effects/EffectsPanel.h`) are included **only** from the bottom of `editor/core/MainComponent.h` — never include them directly.
- If `rebuildSections()` ever needs to shrink, that's a real refactor (per-effect section builders), not a mechanical split — it was intentionally left whole to honor the zero-behavior-change guarantee.
