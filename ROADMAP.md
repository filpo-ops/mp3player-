# Improvement Roadmap

Future improvements deferred from the Audio & Playback pass so they can be picked up cleanly later.

---

## Section 2 — Desktop & UX

- **Single-instance mode & CLI forwarding (`src/mpris.c`, `src/main.c`)**
  - Currently, launching `mp3_player song.mp3` (e.g. double-clicking a file via `mp3_player.desktop`) opens a second window instead of handing the track to the running instance.
  - Detect an active instance (via MPRIS `OpenUri` or a Unix socket in `$XDG_RUNTIME_DIR/mp3_player.sock`) and forward paths to it, plus add `--enqueue` / `--new-instance` flags.

- **Playlist power features (`src/playlist.h`, `src/playlist.c`, `src/plpanel.c`, `src/input.c`)**
  - Track reordering via keyboard (`Alt+Up` / `Alt+Down`) and mouse drag.
  - Sorting the playlist by artist, title, duration, or filename.
  - A **"Play Next" queue** so tracks can be queued ahead of the current walk without disturbing shuffle or the rest of the list.

- **Extended pixel font / Unicode support (`src/gui.c`, `src/tags.c`, `src/lyrics.c`)**
  - Currently accented Latin letters lose their diacritics and non-Latin scripts render as `?`.
  - Extend the bitmap font table to cover Latin-1 / Latin Extended (and optionally Cyrillic/Greek or an embedded compact bitmap fallback) so international track titles and lyrics render cleanly.

- **Persist additional UI & playback state (`src/state.c`, `src/main.c`, `src/x11.c`)**
  - Save mini-bar mode, big-cover preference, active theme, playback speed, and window position in `$XDG_CONFIG_HOME/mp3_player/state`.
  - Optional per-file resume position map for long mixes, podcasts, and audiobooks.

- **Color themes & visualizer modes (`src/gui.h`, `src/gui.c`, `src/screen.c`)**
  - Replace the compile-time `C_*` color macros in `src/gui.h` with a runtime palette table (e.g. Space Blue, Amber CRT, Phosphor Green, Synthwave, Monochrome) toggled by hotkey and persisted in `state`.
  - Cycle visualizer modes (32-band spectrum, stereo VU meters, waterfall spectrogram, Lissajous X-Y scope) and add a compact spectrum/playlist view to the ANSI terminal TUI.

- **Native Wayland backend (`src/wayland.c` alongside `src/x11.c`)**
  - Speak raw Wayland (`wl_shm` + `xdg_shell` + `wl_seat`) over `$WAYLAND_DISPLAY` in zero-dependency C, removing the XWayland requirement and enabling native transparency / fractional scaling.

- **Metadata inspector overlay (`src/panels.c`, `src/tags.c`)**
  - Compact read-only info overlay showing full tags (album, track #, year, codec/bit depth, ReplayGain values, cover art dimensions, full path).

---

## Section 3 — Converter & Encoder

- **Parallel batch conversion (`src/convert.c`)**
  - `conv_worker()` currently converts batch files sequentially on a single worker thread.
  - Dispatch files across a small thread pool (e.g. `min(n_files, nproc)`) with atomic progress reporting for 4–8× faster album conversions.

- **CLI CUE splitting & batch conversion (`src/main.c`, `src/convert.c`)**
  - `convert_file_ex()` already supports CUE track ranges and metadata overrides internally.
  - Expose `--convert album.cue out_dir/ [format] [quality]` and multi-file CLI batch conversion so entire albums can be split and tagged from the command line.

- **MP3 encoder psychoacoustic & stereo polish (`src/mp3enc.c`)**
  - Upgrade M/S joint stereo switching from frame-wide (`es < 0.5 * em`) to per-granule decisions with stereo masking threshold refinement.
  - Refine Bark-domain spreading / tonality estimates for cleaner low-bitrate (`96–128 kbps` / `V5–V7`) transparency.

---

## Deferred Codec & Engineering Items

- **Opus decoder (`.opus`, `src/opus.c` / Ogg container shared with `src/vorbis.c`)**
  - Full RFC 6716 Opus decoding (range coder + SILK + CELT + hybrid mode) is a large standalone codec project; share the Ogg page demuxer with `src/vorbis.c` when tackling it.

- **GitHub Actions CI (`.github/workflows/ci.yml`)**
  - Run `make`, `make test`, `make test-san` (ASan + UBSan), and short libFuzzer smoke runs (`tests/fuzz/`) on every push and pull request.
