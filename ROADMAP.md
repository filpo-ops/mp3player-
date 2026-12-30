# Improvement Roadmap

Tracking completed and remaining engineering passes.

---

## Completed Passes

- **Section 1 — Audio & Playback** (shared windowed-sinc resampler, `MP3_PLAYER_AUDIO` backend selector, immediate `audio_drop()`, headless `--replaygain` EBU R128 loudness scanner).
- **Section 2 — Desktop & UX** (single-instance Unix socket forwarding with `--enqueue`/`--new-instance`, playlist reordering/sorting/Play Next queue, extended Unicode pixel fonts for Latin-1/Latin-Ext/Greek/Cyrillic, persisted UI/geometry/speed & per-file resume map, runtime color themes & 4 visualizers + TUI views, metadata inspector overlay, and native Wayland backend with ARGB transparency & fractional scaling).
- **Section 3 — Converter & Encoder** (parallel batch conversion thread pool with atomic progress and collision-free paths, reusable `cue_parse()` and CLI CUE album splitting & multi-file batch conversion, thread-safe MP3 encoder tables, refined Bark-domain spreading / tonality / low-bitrate ATH shaping, and per-granule M/S stereo evaluation with ear-based stereo masking threshold refinement).
- **Section 4 — Ogg Opus Decoder** (shared RFC 3533 Ogg demuxer in `src/ogg.c` used by both Vorbis and Opus; full from-scratch RFC 6716 / RFC 7845 Ogg Opus decoder in `src/opus.c`, `src/opus_celt.c`, and `src/opus_silk.c` covering range coder, SILK NB/MB/WB, CELT NB/WB/SWB/FB, Hybrid, redundancy/transitions, multistream mapping family 1 downmix, pre-skip/end-trimming, output gain, `R128_TRACK_GAIN`/`R128_ALBUM_GAIN` ReplayGain tags, lightweight `opus_probe()`, 80 ms pre-roll seeking, and libFuzzer/ASan/UBSan verification).
- **Section 5 — Smaller things** (ten-band equalizer an octave apart, with three presets of one's own; Japanese, Chinese and Korean text from a 12-pixel font baked in as C data, in the window and in the terminal view; the list's folders watched through inotify in `src/watch.c`, so new music joins the list by itself, also what came between two runs).
- **Section 6 — Sound output, messages and tags** (a sound output that dies in the middle of a track is opened again; file lists of up to 16 MB reach the running player whole; the converter keeps every tag it reads through every pair of formats, with genre, album artist, disc number and totals now read, shown in the info panel and written, and WAV and AIFF carrying them in an ID3 chunk).
- **Section 7 — Music library** (tags kept on disk by path, size and time of change in `src/library.c`, so big lists have their names at once and are not read again; a panel in `src/libpanel.c` by artist, album and track, with favourites, most played, newest albums, folders and search; albums put together across guests, discs and compilations; the playlist sorted by album and track number).
- **Section 8 — M4A with ALAC and AAC** (the MP4 container in `src/mp4.c`: sample tables, streaming fragments, edit lists, iTunSMPB, and iTunes tags with cover and lyrics; a from-scratch ALAC decoder in `src/alac.c` for 16 to 32 bits and up to 7.1, bit for bit the same as ffmpeg's; a from-scratch AAC-LC decoder in `src/aac.c` with noise substitution, intensity stereo, TNS and pulses, up to 7.1, the same as ffmpeg's but for rounding and the noise, which is random).
- **GitHub Actions CI** (`.github/workflows/ci.yml` running `make`, `make test`, `make test-san`, and libFuzzer smoke checks on pushes and PRs).

---

## Next

### M4A

- [x] The MP4 container: sample tables, tags, cover, gapless information.
- [x] ALAC first: small, lossless, easy to check bit for bit.
- [x] AAC-LC after it.
- [ ] HE-AAC: the highs that are stored as a description of them (SBR), and the stereo
      (PS). Now only the AAC-LC part in it is played, without the highs.
