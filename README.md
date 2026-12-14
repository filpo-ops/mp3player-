# MP3 Player

A music player and audio converter for Linux written from scratch in plain C. It
has no third-party libraries: it uses only libc, libm and pthreads. The MP3 and
Vorbis decoders, the MP3 / FLAC / WAV / AIFF encoders, the JPEG and PNG
decoders, the X11 client and the D-Bus client are all in `src/`.

The window is a frameless pixel-art player drawn by the program itself, with a
32-band spectrum, an oscilloscope, a seven-segment clock and procedurally drawn art.

## Features

- **Playback:** MP3 (MPEG-1, 2 and 2.5 Layer III, 8 to 48 kHz), Ogg Vorbis, FLAC,
  WAV and AIFF, with gapless joins between tracks (LAME / Lavc encoder delay
  and padding are trimmed).
- **Playlist:** open a file and its folder becomes the list, or pass several files
  and folders, or open an M3U / M3U8 / PLS playlist. The list has shuffle, repeat
  (off / all / one) and search, and it is saved between runs, along with the
  playing position. SAVE writes it out as an M3U8 file.
- **CUE sheets:** an album ripped to one file plays as its tracks, with their
  names, and runs from one into the next without a seam. A folder's sheet
  stands in for the file it splits, so opening either gives the tracks.
- **Converter:** convert the playing track or a batch of files to MP3, FLAC,
  WAV or AIFF. The output is saved next to the source and the original is never
  changed. MP3s start with an Info frame giving the encoder delay and padding,
  so they play back at exactly their length and join without gaps.
- **Sound:** 24-bit from the decoders to the speakers, so high-resolution files
  play bit for bit and turning the volume down loses nothing; volume on a cubic
  curve, ReplayGain, a 5-band equalizer with presets and a short fade-in after
  seeks. A sound device that only takes 16 bits gets TPDF dither.
- **Covers:** embedded pictures (ID3 APIC, FLAC PICTURE) or a `cover.jpg` /
  `folder.png` beside the track, redrawn as pixel art in the theme's palette.
- **Lyrics:** synced (LRC) or plain, from a `song.lrc` beside `song.mp3` or from
  the tags (ID3 USLT and SYLT, Vorbis `LYRICS`). Synced lyrics keep the line
  being sung in the middle of the panel; plain ones scroll through the song.
- **Desktop integration:** media keys and the desktop media widget through MPRIS,
  drag and drop from the file manager (XDND), and a mini always-on-top bar mode.
- **Fallbacks:** without an X server the player runs in the terminal; without a
  sound server it keeps time with the clock.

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
./mp3_player --convert in.flac out.mp3 [kbps|vbr|V0..V9]  # output format from the extension
./mp3_player --decode in.mp3 out.raw            # headless decode to raw s16le PCM
./mp3_player --replaygain a.flac b.flac         # EBU R128 / ReplayGain 2.0 track & album scan
./mp3_player --help                             # usage summary
```

At run time the player needs:

- an X server (Xorg, or XWayland under a Wayland desktop) for the window;
  otherwise it falls back to a terminal view;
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
`$XDG_CONFIG_HOME/mp3_player/` (normally `~/.config/mp3_player/`).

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
| L | Playlist (Page Up / Down scroll, Delete removes the row under the pointer) |
| / | Search the playlist (Enter plays the first match, Esc clears) |
| E | Equalizer (Left / Right pick a band, Up / Down change it, F flattens) |
| C | Converter |
| A | Big cover view |
| Y | Lyrics (in the mini bar: the line being sung, in place of the title) |
| M | Switch between the player and the mini bar |
| ? or F1 | The keys, over the player (also the ? button in the title bar; any key or click closes them) |
| Esc | Close the open panel, or quit |
| Q | Quit |

With the mouse you can click a playlist row to play it. Right-click a row, or
click its X, to remove it. In the playlist panel, SAVE writes the list to an
M3U8 file: the tracks in that file's folder are named from it, so the folder
can be moved with the list. The wheel scrolls lists, changes the volume over the
volume control and seeks anywhere else. Drag the window by any empty spot.

In the terminal view the keys are Space, A / D or Left / Right (seek), P / N, + / - or Up / Down, V (mute), G (ReplayGain), R, S, Z, B, [ / ], X and Q.

The sleep timer shows in the title bar with the minutes left. When it goes off the
sound fades out over 8 seconds and pauses; set to the end of the track, it
pauses at the start of the next one, so play carries on from there. The A-B
loop's ends show on the seek bar; it ends with the track. A speed other than 1x
is shown in the title bar too, and the desktop's media controls can set it.

## Limitations

- MP3 means Layer III: Layer I and II files are not supported, nor is Opus. The
  converter reads Ogg Vorbis but does not write it.
- Lyrics are drawn in the player's pixel fonts: accented letters lose their
  accents, and other scripts show as `?`.
- The MP3 encoder supports CBR and VBR (`V0` to `V9`), though its
  psychoacoustic model is simpler than LAME's.
