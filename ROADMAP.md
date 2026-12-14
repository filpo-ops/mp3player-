# Improvement Roadmap

Tracking completed and remaining engineering passes.

---

## Completed Passes

- **Section 1 — Audio & Playback** (shared windowed-sinc resampler, `MP3_PLAYER_AUDIO` backend selector, immediate `audio_drop()`, headless `--replaygain` EBU R128 loudness scanner).
- **Section 2 — Desktop & UX** (single-instance Unix socket forwarding with `--enqueue`/`--new-instance`, playlist reordering/sorting/Play Next queue, extended Unicode pixel fonts for Latin-1/Latin-Ext/Greek/Cyrillic, persisted UI/geometry/speed & per-file resume map, runtime color themes & 4 visualizers + TUI views, metadata inspector overlay, and native Wayland backend with ARGB transparency & fractional scaling).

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
