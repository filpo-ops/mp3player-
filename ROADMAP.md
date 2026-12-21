# Improvement Roadmap

Tracking completed and remaining engineering passes.

---

## Completed Passes

- **Section 1 — Audio & Playback** (shared windowed-sinc resampler, `MP3_PLAYER_AUDIO` backend selector, immediate `audio_drop()`, headless `--replaygain` EBU R128 loudness scanner).
- **Section 2 — Desktop & UX** (single-instance Unix socket forwarding with `--enqueue`/`--new-instance`, playlist reordering/sorting/Play Next queue, extended Unicode pixel fonts for Latin-1/Latin-Ext/Greek/Cyrillic, persisted UI/geometry/speed & per-file resume map, runtime color themes & 4 visualizers + TUI views, metadata inspector overlay, and native Wayland backend with ARGB transparency & fractional scaling).
- **Section 3 — Converter & Encoder** (parallel batch conversion thread pool with atomic progress and collision-free paths, reusable `cue_parse()` and CLI CUE album splitting & multi-file batch conversion, thread-safe MP3 encoder tables, refined Bark-domain spreading / tonality / low-bitrate ATH shaping, and per-granule M/S stereo evaluation with ear-based stereo masking threshold refinement).
- **Section 4 — Ogg Opus Decoder** (shared RFC 3533 Ogg demuxer in `src/ogg.c` used by both Vorbis and Opus; full from-scratch RFC 6716 / RFC 7845 Ogg Opus decoder in `src/opus.c`, `src/opus_celt.c`, and `src/opus_silk.c` covering range coder, SILK NB/MB/WB, CELT NB/WB/SWB/FB, Hybrid, redundancy/transitions, multistream mapping family 1 downmix, pre-skip/end-trimming, output gain, `R128_TRACK_GAIN`/`R128_ALBUM_GAIN` ReplayGain tags, lightweight `opus_probe()`, 80 ms pre-roll seeking, and libFuzzer/ASan/UBSan verification).
- **GitHub Actions CI** (`.github/workflows/ci.yml` running `make`, `make test`, `make test-san`, and libFuzzer smoke checks on pushes and PRs).

---

All planned roadmap passes are complete.
