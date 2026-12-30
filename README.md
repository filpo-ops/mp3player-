# MP3 Player

A music player and audio converter for Linux written from scratch in plain C. It
has no third-party libraries: it uses only libc, libm and pthreads. The MP3,
Ogg Vorbis, Ogg Opus, ALAC, and AAC decoders, the MP3 / FLAC / WAV / AIFF encoders, the
JPEG and PNG decoders, the Wayland and X11 clients, and the D-Bus client are all
in `src/`.

The window is a frameless pixel-art player drawn by the program itself, with
switchable color themes, 4 visualizers (32-band spectrum, stereo VU meters,
waterfall spectrogram, Lissajous X-Y scope), an oscilloscope, a seven-segment
clock, bitmap fonts that include Japanese, Chinese and Korean, and procedurally drawn art.

## Features

- **Playback:** MP3 (MPEG-1, 2 and 2.5 Layer III, 8 to 48 kHz), Ogg Vorbis,
  Ogg Opus (RFC 6716 / RFC 7845 SILK, CELT, and Hybrid modes, mono/stereo and
  multistream surround downmix, pre-skip, output gain, and `R128_*_GAIN` tags),
  M4A files with AAC-LC (8 to 96 kHz) or ALAC (16 to 32 bits), both up to 7.1 and
  also in files made for streaming, FLAC, WAV and AIFF, with gapless joins between
  tracks (LAME / Lavc encoder delay and padding, and an M4A's edit list or iTunSMPB
  field, are trimmed).
- **Playlist:** open a file and its folder becomes the list, or pass several files
  and folders, or open an M3U / M3U8 / PLS playlist. Supports track reordering
  (`Alt+Up`/`Alt+Down` or mouse drag), sorting by artist/album/title/duration/filename,
  a "Play Next" queue, shuffle, repeat (off / all / one) and search. State, UI
  preferences, and per-file resume positions for long mixes/podcasts are saved
  between runs. SAVE writes out an M3U8 file.
- **New music joins by itself:** the folders the list was made from are watched,
  and files that are copied, moved or downloaded into them go to the end of the
  list, also those that came while the player was not running. Tracks you took out
  stay out, and so do files the converter writes. Renamed files keep their place;
  deleted ones stay listed and are stepped over.
- **Library:** the music in the folders you give it, by artist, album and track,
  with search, favourites, the most played and the newest albums. A folder you
  open or drop on the player joins it; more can be added in the panel. An album's
  tracks stay together when its songs have guests, when it has several discs, and
  when it is a compilation. The files' tags are kept on disk, so thousands of
  tracks have their names at once at the next start. A file that is moved
  or renamed keeps its plays and its heart. Nothing in your folders is changed.
- **CUE sheets:** an album ripped to one file plays as its tracks, with their
  names, and runs from one into the next without a seam. A folder's sheet
  stands in for the file it splits, so opening either gives the tracks.
- **Converter:** convert the playing track or a batch of files in parallel across
  a thread pool (`min(files, nproc)`) to MP3, FLAC, WAV or AIFF, or split and tag
  entire CUE albums from the command line. The output never overwrites existing
  files and the original is never changed. MP3s start with an Info/Xing frame
  giving the encoder delay and padding, so they play back at exactly their length
  and join without gaps. Every format keeps all the tags the player reads: title,
  artist, album and its artist, year, genre, track and disc number with their
  totals, ReplayGain, lyrics and cover. In WAV and AIFF they are in an ID3 tag at
  the end of the file, besides the fields these formats have of their own.
- **Sound:** 24-bit from the decoders to the speakers, so high-resolution files
  play bit for bit and turning the volume down loses nothing; volume on a cubic
  curve, ReplayGain, a 10-band equalizer with four presets and three of your own,
  and a short fade-in after seeks. A sound device that only takes 16 bits gets
  TPDF dither.
- **Covers:** embedded pictures (ID3 APIC, FLAC PICTURE, MP4 `covr`) or a `cover.jpg` /
  `folder.png` beside the track, redrawn as pixel art in the theme's palette.
- **Lyrics:** synced (LRC) or plain, from a `song.lrc` beside `song.mp3` or from
  the tags (ID3 USLT and SYLT, Vorbis `LYRICS`, MP4 `©lyr`). Synced lyrics keep the line
  being sung in the middle of the panel; plain ones scroll through the song.
- **Desktop integration:** single-instance CLI forwarding (`--enqueue`,
  `--new-instance`), native Wayland (`wl_shm` + `xdg_shell` + fractional scale)
  and X11 backends, media keys and desktop media widget through MPRIS, drag and
  drop (XDND), and a mini always-on-top bar mode.
- **Fallbacks:** without Wayland or X11 the player runs in an ANSI terminal view
  (with spectrum/VU meters and compact playlist view); without a sound server it
  keeps time with the clock.

## Building

You need a C compiler and the Linux headers; there are no other dependencies.

```sh
make
# or by hand:
gcc -O2 -pthread src/*.c -o mp3_player -lm
```

`make test` builds and runs the tests in `tests/`: round trips through every
encoder and decoder, the tag reader, the picture decoders and the playlist.

## Running

```sh
./mp3_player                          # the last track, paused where it stopped
./mp3_player song.flac                # that file, with its folder as the playlist
./mp3_player a.mp3 b.flac some/folder # a playlist of exactly these
./mp3_player album.m3u8               # the tracks a playlist file lists
./mp3_player --enqueue extra.mp3                # forward & append to the running instance
./mp3_player --new-instance song.mp3            # open a separate window
./mp3_player --convert in.flac out.mp3 [kbps|vbr|V0..V9]  # output format from the extension
./mp3_player --convert album.cue out_dir/ [flac|mp3|wav|aiff] [quality]  # parallel CUE split & tag
./mp3_player --convert a.wav b.flac out_dir/ mp3 V2       # parallel multi-file batch convert
./mp3_player --decode in.mp3 out.raw            # headless decode to raw s16le PCM
./mp3_player --replaygain a.flac b.flac         # EBU R128 / ReplayGain 2.0 track & album scan
./mp3_player --help                             # usage summary
```

At run time the player needs:

- a Wayland compositor or X server for the window (`MP3_PLAYER_BACKEND=wayland|x11|tui`
  overrides auto-detection); otherwise it falls back to a terminal view;
- `pw-cat`, `pacat` or `aplay` for sound (OSS `/dev/dsp` also works; `MP3_PLAYER_AUDIO=pipewire|pulse|alsa|oss|none` overrides auto-detection);
- optionally `kdialog` or `zenity`, for the converter's file chooser and the
  OPEN button of the mini bar;
- optionally a D-Bus session bus, for media keys and the desktop media widget.

On a high-DPI screen the window is drawn 2x (or 3x, 4x) bigger, pixel for pixel,
following the desktop's scale (`GDK_SCALE`, or `Xft.dpi` in the X resources);
never bigger than the largest monitor. `MP3_PLAYER_SCALE=1` to `4` sets it:

```sh
MP3_PLAYER_SCALE=2 ./mp3_player
```

The volume, modes, equalizer, last track and playlist are saved in
`$XDG_CONFIG_HOME/mp3_player/` (normally `~/.config/mp3_player/`), and so are the
library's folders, favourites and plays, in the text file `library` there. The
tags it has read are in `$XDG_CACHE_HOME/mp3_player/tags` (normally under
`~/.cache/`), which can be deleted: they are read again.

## Keys

| Key | Action |
| --- | --- |
| Space | Play / pause |
| Left / Right | Seek 5 s back / forward |
| P / N | Previous / next track (P first goes back to the start of the track) |
| Up / Down, + / - | Volume |
| V | Mute / unmute |
| G | ReplayGain mode: off, track, album |
| R / S | Repeat mode / shuffle |
| Z | Sleep timer: 15, 30, 45, 60, 90 or 120 minutes, or the end of the track, then off |
| B | A-B loop: mark A, then B (it loops between them), then off |
| [ / ] | Slower / faster: 0.5, 0.75, 0.9, 1, 1.1, 1.25, 1.5, 1.75 or 2 times, at the same pitch |
| X | Crossfade between tracks: off, 2, 4, 6 or 8 seconds (kept between runs) |
| O | Open the file browser |
| L | Playlist (Alt+Up/Down or drag to reorder, F to sort, U or middle-click for Play Next, Delete removes) |
| J | Library (Enter goes into a row or plays it, Left goes back, Tab or 1-7 changes the view, / searches it, U plays a row next) |
| H | Favourite, or no longer: the playing track, or the row selected in the playlist or library |
| / | Search the playlist (Enter plays the first match, Esc clears) |
| I | Metadata inspector overlay (tags, year, genre, disc, codec/depth, ReplayGain, cover size, full path) |
| E | Equalizer (Left / Right pick a band, Up / Down change it, F flattens, 1-4 are the presets, 5-7 your own; S then 5-7 saves one) |
| C | Converter |
| A | Big cover view |
| Y | Lyrics (in the mini bar: the line being sung, in place of the title) |
| T | Cycle color theme (Space Blue, Amber CRT, Phosphor Green, Synthwave, Monochrome) |
| W | Cycle visualizer mode (Spectrum, Stereo VU, Waterfall, Lissajous X-Y scope) |
| M | Switch between the player and the mini bar |
| ? or F1 | The keys, over the player (also the ? button in the title bar; any key or click closes them) |
| Esc | Close the open panel, or quit |
| Q | Quit |

With the mouse you can click a playlist row to play it. Right-click a row, or
click its X, to remove it. In the playlist panel, SAVE writes the list to an
M3U8 file: the tracks in that file's folder are named from it, so the folder
can be moved with the list. The wheel scrolls lists, changes the volume over the
volume control and seeks anywhere else. Drag the window by any empty spot.

In the library, playing a track makes the tracks shown around it the playlist.
ADD ALL puts them at the end of the playlist instead, and a middle click plays a
row next. A right click goes back. Under FOLDERS, ADD FOLDER opens the browser: go
to the folder and choose ADD THIS. The X of a folder's row, or Delete, takes it
out of the library.

In the terminal view the keys are Space, A / D or Left / Right (seek), P / N, + / - or Up / Down, V (mute), G (ReplayGain), L (compact playlist), W (spectrum / VU meters), R, S, Z, B, [ / ], X and Q.

The sleep timer shows in the title bar with the minutes left. When it goes off the
sound fades out over 8 seconds and pauses; set to the end of the track, it
pauses at the start of the next one, so play carries on from there. The A-B
loop's ends show on the seek bar; it ends with the track. A speed other than 1x
is shown in the title bar too, and the desktop's media controls can set it.

## Font

The Japanese, Chinese and Korean characters are those of
[Fusion Pixel Font](https://github.com/TakWolf/fusion-pixel-font) (12 px,
monospaced, Japanese shapes), under the SIL Open Font License 1.1; its licence
and those of the fonts it is made from are in `licenses/fusion-pixel-font/`.
`src/cjk_font.h` is that font as C data, written by `tools/cjkfont.c`
(`make build/cjkfont`). It makes the program about 0.8 MB larger.

## Limitations

- MP3 means Layer III: Layer I and II files are not supported. The converter
  reads Ogg Vorbis, Ogg Opus and M4A but does not write them.
- Of HE-AAC, which low-bitrate M4A files and streams use, only the AAC-LC part in it is
  played: right in pitch and length, but without the highs (nothing above some 8 to
  11 kHz), and in mono where the stereo is stored apart (version 2). The panel says
  HE-AAC (CORE) when the file does. M4A files with other kinds of AAC (Main, LTP,
  xHE-AAC) are listed, and stepped over, as are protected ones. Films (`.mp4`) and bare
  `.aac` files are not listed.
- Tags other than those listed under Converter (composer, comments and the like)
  are not carried over. Several genres become one, joined with "; ".
- The bitmap pixel fonts cover ASCII, Latin-1, Latin Extended-A, Greek, Cyrillic,
  common symbols, Japanese, Chinese and Korean; other scripts (e.g. Arabic, Thai,
  emoji) render as a placeholder box. Characters that Chinese and Japanese write
  differently have their Japanese shape.
- The library's folders are looked through each time its panel is opened. While it
  is open, only the folders the playlist was made from are watched.
- The terminal view has no library panel. It counts plays like the window.
- Folders on network drives are not watched for what other computers put there;
  that shows up the next time the player starts.
- The MP3 encoder supports CBR and VBR (`V0` to `V9`) with Bark-domain
  psychoacoustic masking and per-granule M/S stereo evaluation, though its
  psychoacoustic model is still simpler than LAME's.
