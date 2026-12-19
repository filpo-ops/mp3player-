# Improvement Roadmap

Tracking completed and remaining engineering passes.

---

## Completed Passes

- **Section 1 — Audio & Playback** (shared windowed-sinc resampler, `MP3_PLAYER_AUDIO` backend selector, immediate `audio_drop()`, headless `--replaygain` EBU R128 loudness scanner).
- **Section 2 — Desktop & UX** (single-instance Unix socket forwarding with `--enqueue`/`--new-instance`, playlist reordering/sorting/Play Next queue, extended Unicode pixel fonts for Latin-1/Latin-Ext/Greek/Cyrillic, persisted UI/geometry/speed & per-file resume map, runtime color themes & 4 visualizers + TUI views, metadata inspector overlay, and native Wayland backend with ARGB transparency & fractional scaling).
- **Section 3 — Converter & Encoder** (parallel batch conversion thread pool with atomic progress and collision-free paths, reusable `cue_parse()` and CLI CUE album splitting & multi-file batch conversion, thread-safe MP3 encoder tables, refined Bark-domain spreading / tonality / low-bitrate ATH shaping, and per-granule M/S stereo evaluation with ear-based stereo masking threshold refinement).
- **GitHub Actions CI** (`.github/workflows/ci.yml` running `make`, `make test`, `make test-san`, and libFuzzer smoke checks on pushes and PRs).

---

## Deferred Codec & Engineering Items

- **Opus decoder (`.opus`, `src/opus.c` / Ogg container shared with `src/vorbis.c`)**
  - Full RFC 6716 Opus decoding (range coder + SILK + CELT + hybrid mode) is a large standalone codec project; share the Ogg page demuxer with `src/vorbis.c` when tackling it.
