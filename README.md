# AHRT HDR Terminal Emulator

English | [日本語](README.ja.md)

**AHRT** (pronounced *"art"*) is an **A**nimated **H**DR **T**erminal for Windows and macOS.
Every character you type, every line a program prints, every scroll and every edit is animated —
rendered in high dynamic range, with bloom, lens flares and particle fireworks.
**No HDR display needed:** the light is computed in HDR inside AHRT and tone-mapped to any ordinary monitor.
On an HDR display it simply shines further.
On macOS, [Homebrew builds it from source](#macos).

<p align="center">
  <img src="doc/images/hero4.webp" alt="AHRT: fireworks on each keystroke, ls output lighting up as it appears, and vim pages sliding smoothly" width="512">
</p>

It is a real terminal, not a toy: it runs bash, PowerShell, cmd or WSL through ConPTY (your login shell on macOS), and full-screen apps
like emacs and less work as usual. The animations never change what the terminal shows —
they only change *how* it gets there.

## Why it is different

Animating a single, known scene is relatively simple: you know what is happening in it, so you
implement the motion it calls for. Animation in a GUI framework or widget toolkit is already harder:
the apps built on it are often written with no thought for animation, and the toolkit has to cope.
A terminal knows even less. It only sees a grid of cells being overwritten, sent by programs that
have no idea they are being animated. On Windows, ConPTY makes it worse: it re-encodes everything
as minimal screen diffs, so an insertion arrives as "rewrite the rest of the line", a scroll arrives as
"overwrite these few cells", and the cursor makes brief detours while the screen is redrawn.

AHRT reconstructs **what actually happened** from those diffs, and animates that:

- **Characters have identity.** Every glyph gets an ID when it is written, so the renderer can tell a new
  character from one that merely moved or came back into view.
- **Edits become motion.** When you insert or delete in the middle of a line, the rest of the line
  *slides* instead of flashing as if it were retyped — even inside runs of identical letters,
  where the diff alone cannot tell which one is new.
- **Scrolls are recovered.** When an editor pages down by rewriting only the changed cells, AHRT infers
  the scroll from line hashes and slides lines out of, and into, the scrolled region — the mode line stays put.
- **Typing and output feel different.** A single keystroke, a short line of output and a flood of text
  are told apart by how much changed in one update, and each gets its own effect.
- **The cursor ignores ConPTY's detours** and still follows you smoothly when you hold an arrow key.

## Features

### Typing

Each keystroke pops in at double size, glows in rainbow colors and throws a small firework of sparks.
Sparks are drawn additively in HDR, so where they overlap they burn brighter and bloom.

<p align="center"><img src="doc/images/typing.png" alt="A keystroke firework with bloom" width="640"></p>

One keystroke, frame by frame — the flash, the sparks spreading and fading, the rainbow settling back to white:

<p align="center"><img src="doc/images/keystroke-strip.png" alt="Frames of a single keystroke from 0 to 398 ms: a white flash, purple sparks spreading out, the letter cycling through rainbow colors and returning to white" width="100%"></p>

Prefer it calmer? Rainbow, sparks and lens flare can each be [turned off](doc/MANUAL.md#settings), and you can add your own keywords that light up when you finish typing them.

### Output

A line of output ripples in from left to right, with sparks firing along the wave.
Bulk output flashes white once and settles, with no per-character show, so `ls` and `cat` stay calm.

### Ligatures

<p align="center"><img src="doc/images/ligature-animation.webp" alt="Typing -> and !=: the characters hold apart for a moment, then snap together into a ligature with sparks and rainbow light; a space between them makes them jump apart" width="396"></p>

With a ligature font such as Cascadia Code or Fira Code, `->`, `=>`, `!=`, `===`, `<=` and friends are drawn
as joined shapes. When one forms while you type, the pieces hold apart for a moment, then snap together
in a burst of sparks and rainbow light.

### Editing and scrolling

Inserted text pushes the rest of the line aside; deleted text pulls it back.
Lines scroll in and out of their region instead of blinking into place, and scrollback (mouse wheel or
Shift+PageUp/PageDown) slides the whole screen.
Apps that scroll by redrawing every row (emacs paging, the Csvi CSV editor) slide too, vertically and,
when most rows shift by the same number of columns, sideways. Sideways sliding can be turned off in Settings.

<p align="center"><img src="doc/images/edit.gif" alt="Inserting text in the middle of a line, the rest of the line slides right" width="640"></p>

### The bell

A terminal bell is a burst of light at the cursor that sets off a lens flare, plus a warm,
film-camera-style light leak from a random corner. A blast of air follows: the screen lunges toward you,
warped and seeing double, then settles back (you can turn this off in Settings).

<p align="center"><img src="doc/images/bell-anime2.webp" alt="The bell: a burst of light with lens flares, then a blast warps the screen and it settles back" width="600"></p>

### Emoji that glow

Emoji are drawn in color — and the ones that *are* lights behave like lights. 🌞 💡 🔥 ⭐ ✨ ⚡ flare up
in HDR as they appear, with bloom and lens flare: fire flickers, stars twinkle, lightning flashes once.
✅ and ❌ flash briefly so a test result catches your eye. Then they settle back to their normal colors,
so a prompt full of emoji stays readable. The firework from an emoji takes that emoji's own colors:
🍓 throws red and green sparks, 🌊 blue and white.

<p align="center"><img src="doc/images/emoji-strip.png" alt="A row of emoji over 2.3 seconds: the light-source emoji glow and settle, check and cross marks flash, sparks in each emoji's own colors" width="528"></p>

### Real HDR output (optional)

You don't need an HDR display: every image above is ordinary SDR. But on a display with Windows HDR turned on,
AHRT also sends real HDR to the screen. Ordinary text stays at the
"SDR content brightness" you set in Windows, while bold text, sparks and the bell shine *brighter than white*,
up to the display's peak, and keep their color instead of washing out to white.

<table align="center">
<tr>
<td align="center"><img src="doc/images/hdr-sdr.png" alt="The HDR demo screen rendered in SDR: bold text glows with bloom but its core is clipped at white" width="280"></td>
<td align="center"><img src="doc/images/hdr-ultrahdr.jpg" alt="The same screen in HDR, saved as an Ultra HDR JPEG: on an HDR display the bold text is brighter than white" width="280"></td>
<td align="center"><img src="doc/images/hdr-nits.png" alt="Brightness map of the HDR frame: ordinary text is gray (at or below SDR white), bold text is orange to purple (above white)" width="280"></td>
</tr>
<tr>
<td align="center">SDR</td>
<td align="center">HDR (Ultra HDR JPEG)</td>
<td align="center">Brightness map of the HDR frame</td>
</tr>
</table>

The middle image is an Ultra HDR JPEG: open it in Chrome or Edge on an HDR display and the bold text lights
up above the page's white. In the map on the right, orange, red and purple are brighter than SDR white.

### Bright, but readable

Ordinary text is never touched: only momentary events — a new glyph, sparks, the bell — go past white and glow,
and the frame dims briefly when a lot of light is on screen, like your eyes would.
Everything is mixed in linear light, and **bold is light, not thicker strokes**.
**Ctrl+Shift+mouse wheel** changes the brightness of the light itself, for a dim monitor or a projector mid-talk
([more](doc/MANUAL.md#light-brightness-and-text)).

### Japanese input, on the spot

IME composition is drawn inside the terminal at the cursor, not in a floating window.
The text after the cursor slides aside to make room, the reading has a light running along its underline,
and the clause being converted pulses.

<p align="center"><img src="doc/images/ime.gif" alt="Japanese IME composition drawn inline" width="640"></p>

### And a solid terminal underneath

- 256 colors and true color, bold, italic, five styles of colored underlines, color emoji, full-width characters
- Mouse reporting, bracketed paste, synchronized output, alternate screen; xterm-style modified keys
- 10,000 lines of scrollback with a glowing minimap
- Copy and paste as in mintty, and OSC 52, so copying in emacs, vim or tmux works even over ssh
- Asks before closing while programs are running
- Records sessions as asciicast (`.cast`), plays them back, and exports frames for video
- Hold Right Ctrl for slow motion

Not there yet: combining characters. The [manual](doc/MANUAL.md) has the full list.

## Install

### Windows

1. Download `ahrt-<version>-win-x64.zip` from [Releases](https://github.com/naoya2k/ahrt/releases)
   and extract it anywhere. Nothing needs to be installed; settings go to `%APPDATA%\ahrt\settings.ini`.
2. Run `ahrt.exe`. The exe is not code-signed, so Windows SmartScreen may say "Windows protected your PC":
   click **More info** → **Run anyway**.
3. It starts Cygwin's bash (`C:\cygwin64\bin\bash.exe --login -i`) if Cygwin is installed, and
   PowerShell otherwise. PowerShell works fine, but the animations shine most with Unix-style terminal
   programs — emacs, less, top, rogue and other games — so Cygwin or WSL is worth a try.
   To choose another shell (`pwsh.exe`, `cmd.exe`, `wsl.exe`, …), open the settings window
   (Alt+Space → Settings, the last item), pick it and press Save,
   or pass it on the command line: `ahrt.exe wsl.exe ~`.

Requires Windows 10 1809 or later (64-bit) and a GPU with Direct3D 11. An HDR display is not required.

### macOS

It needs macOS 14 or later and a Mac with Metal. There is no release binary; Homebrew builds it on your Mac:

```bash
brew tap naoya2k/ahrt
brew trust naoya2k/ahrt     # Homebrew only loads third-party taps you trust
brew install ahrt
```

Then start it with `ahrt` in a terminal, or link it into /Applications as Homebrew suggests
(`ln -sf "$(brew --prefix)/opt/ahrt/AHRT.app" /Applications/AHRT.app`). `brew upgrade ahrt` updates it.

## Build

On Windows you need Cygwin's `make` with MinGW-w64 (`x86_64-w64-mingw32-g++`, C++20).
The executable is statically linked, so it needs no MinGW DLLs.

```bash
make          # build bin/ahrt.exe
make run      # build and start
make test     # run the screen logic tests
make dist     # put the exe, license and third-party notices into bin/dist/
```

On macOS you need the Xcode Command Line Tools (`xcode-select --install`, for `clang++` and `make`). The same Makefile detects macOS.

```bash
make                    # build bin/AHRT.app
make test               # run the screen logic tests
open bin/AHRT.app       # start it
make install PREFIX="$HOME/Applications/ahrt"   # put AHRT.app and an `ahrt` launcher (in bin/) there
```

## Documentation

- [Manual](doc/MANUAL.md): settings, keys, command line, recording and video export, HDR captures, macOS differences
- [Design notes](doc/DESIGN.md) (Japanese, with a short summary in English): how it works, how scrolls are recovered, ConPTY quirks, debugging
- [Tuning values](doc/TUNING.md) (Japanese): every knob of every effect
- [Invention notes](doc/INVENTIONS.md) (Japanese): the tricks behind it, written up with dates

## Development Note

AHRT is my daily-driver terminal, built for real work rather than as an experiment. Most of the code was written with AI tools, with some edits of my own. I decide what it should do and how it should look and feel, and I refine it by using it every day: finding what feels wrong, recording it, and tuning until it feels right.

I have reviewed parts of the code, including some checks for security problems, but not all of it. If you find a problem, please open an issue.

## License

[Apache License 2.0](LICENSE). Binary distributions include the MinGW-w64 runtime, winpthreads and the GCC
runtime; their notices are in [`third_party/`](third_party/README.md).
