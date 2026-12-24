# AHRT HDR Terminal Emulator

English | [日本語](README.ja.md)

**AHRT** (pronounced *"art"*) is an **A**nimated **H**DR **T**erminal for Windows and macOS.
Every character you type, every line a program prints, every scroll and every edit is animated —
rendered in high dynamic range, with bloom, lens flares and particle fireworks.
**No HDR display needed:** the light is computed in HDR inside AHRT and tone-mapped to any ordinary monitor.
On an HDR display it simply shines further.
The macOS version is [built from source](#building-on-macos) for now.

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

Prefer it calmer? Untick **Rainbow on typed text** in Settings (`typedRainbow=0`): typed characters then glow softly
in their own color, and only finished keywords turn rainbow. Built-in keywords light up when your editor's syntax highlighting colors them.
Add your own in the `[settings]` section of settings.ini, separated by spaces or commas; those light up the moment you finish typing them,
even in a plain shell (case-sensitive, ASCII, two characters or more):

```ini
keywords=TODO, sudo, apt-get
```

<p align="center"><img src="doc/images/typing.png" alt="A keystroke firework with bloom" width="640"></p>

One keystroke, frame by frame — the flash, the sparks spreading and fading, the rainbow settling back to white:

<p align="center"><img src="doc/images/keystroke-strip.png" alt="Frames of a single keystroke from 0 to 398 ms: a white flash, purple sparks spreading out, the letter cycling through rainbow colors and returning to white" width="100%"></p>

### Output

A line of output ripples in from left to right, with sparks firing along the wave.
The wave takes longer for longer lines, but never drags (its length grows with the square root of the
character count). Bulk output flashes white once and settles, with no
per-character show, so `ls` and `cat` stay calm. (Still too much? `bulk.intensity=0` and `bulk.white=0` under `[tuning]` turn the flash off.)

### Ligatures

<p align="center"><img src="doc/images/ligature-animation.webp" alt="Typing -> and !=: the characters hold apart for a moment, then snap together into a ligature with sparks and rainbow light" width="288"></p>

With a ligature font such as Cascadia Code or Fira Code, `->`, `=>`, `!=`, `===`, `<=` and friends are drawn
as joined shapes. When one forms while you type (`-` then `>`), AHRT shows what joined: the `-` and the `>`
hold their own shapes at 1.5× size a little apart for a moment, then snap together and peak as they touch
(the `>` you typed skips its usual 2× pop and firework). At the moment they touch, the arrow
shape appears, big rainbow sparks shoot up and down from the seam, and the whole ligature swells and flashes
through the rainbow as one shape (the whole ligature the same color at each moment). A ligature falling apart does the reverse, more quietly: sparks first,
then the pieces jump apart and settle back, with a small swell and a short glow in the text's own color. Joining and splitting each have their own `[tuning]` values
(`ligature.rainbow=0`, or unticking **Rainbow on typed text**, glows in the text's color instead of a rainbow).

### Editing and scrolling

Inserted text pushes the rest of the line aside; deleted text pulls it back.
Lines scroll in and out of their region instead of blinking into place, and scrollback (mouse wheel or
Shift+PageUp/PageDown) slides the whole screen.
Apps that scroll by redrawing every row (emacs paging, the Csvi CSV editor) slide too, vertically and,
when most rows shift by the same number of columns, sideways. Sideways sliding can be turned off in Settings.

<p align="center"><img src="doc/images/edit.gif" alt="Inserting text in the middle of a line, the rest of the line slides right" width="640"></p>

### The bell

A terminal bell is a burst of light at the cursor that sets off a lens flare, plus a warm,
film-camera-style light leak from a random corner.

<p align="center"><img src="doc/images/bell.gif" alt="The bell: lens flare ghosts and a warm light leak" width="600"></p>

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
up above the page's white (elsewhere it looks like the SDR one). The map on the right shows how far each
pixel goes. Gray is at or below SDR white (160 nit here), and orange, red and purple go above it. On this
591-nit display, ordinary text stays at 160 nit and bold text reaches 506 nit.
These come straight from **Ctrl+Shift+F12** with [`tools/hdr-demo.sh`](tools/hdr-demo.sh) on screen.
The difference is easiest to see with a lower SDR content brightness, which leaves more room above white.

### HDR without hurting readability

Ordinary text is never touched: tone mapping leaves everything below 0.8 exactly as it was, and bloom only
picks up values above 1.0. Only momentary events — a new glyph, sparks, the bell — go past white and glow.
An auto-exposure pass dims the frame briefly when a lot of light is on screen, like your eyes would.

Because the frame is rendered in HDR and tone-mapped at the end, brightness is a single knob:
**Ctrl+Shift+mouse wheel** scales the light itself (20–300 %), in linear light and before bloom, lifting text without
lifting the black background. Above 100 % ordinary text starts to glow, so it reads as brighter than white:
an orange line that clips to white at its core keeps its orange halo. Moving the window to a dimmer monitor or a
projector mid-talk is one flick of the wheel, and anti-aliased edges brighten cleanly instead of fattening.

The whole pipeline works in linear light: glyph anti-aliasing, fades, additive sparks and the cursor, bloom,
lens flare and exposure all mix as light, and sRGB gamma is applied once at the end. Glyphs are rasterized
with DirectWrite's gamma correction off (gamma 1.0, no contrast boost), because blending is already linear and
the default correction would thicken every edge a second time. Effect brightness is
"times the light of that color", so a glowing orange stays orange. Untick *linear light* in the settings to
compare with the 0.2.0 gamma-space rendering.
**Bold is light, not thicker strokes**: a bold glyph is drawn with three times its contrast against its own cell
background, so bright bold text glows. Dark bold text on a light background goes below black — negative light —
and that darkness bleeds out like ink, absorbing the light around it. Some programs never switch bold off
(emacs-w32 in a console window, for one), which would make the whole screen glow; for those, set *Bold text* in
the settings to *Heavy* (a bold font) or *Bright* (the basic 8 colors turn bright, like Windows Terminal).
Bold and italic glyphs may overflow their cell rather than being squeezed.
Underlines come in five styles — single, double (`21`), curly, dotted and dashed (`4:1`–`4:5`) — with their own
color (`58`), and are drawn under blanks too.
**Ctrl+mouse wheel** changes the font size (the window resizes, columns × rows stay).
High-DPI screens are drawn sharp: the font size is the size at 100% scaling, and on a 150% screen the text is
rendered at 1.5× the pixels (effects follow, as they scale with the cell). Dragging the window to a screen with
a different scale keeps columns × rows and resizes the window.

### Japanese input, on the spot

IME composition is drawn inside the terminal at the cursor, not in a floating window.
The text after the cursor slides aside to make room, the reading has a light running along its underline,
and the clause being converted pulses.
While there is text in the composition, keys the IME lets through (such as Ctrl+B, which MS-IME doesn't use)
are dropped instead of moving the shell's cursor out from under it.

<p align="center"><img src="doc/images/ime.gif" alt="Japanese IME composition drawn inline" width="640"></p>

### Slow motion

Hold Right Ctrl to slow every animation down (to 20 % by default), to see what is going on.
Sparks, lens flare and the new-text effect can each be switched on or off. Speed, brightness, spark brightness, how strongly new text changes color, flare strength, exposure, fonts and the startup size are all in the settings window
(system menu → Settings, or Alt+Space); it opens with its top edge level with the terminal's and shows the AHRT version at the bottom of the *Terminal* tab.
Changes apply immediately and are written to disk only when you press Save. The system menu and the right-click menu also have *Reset terminal…*.
The settings window, menus and messages are in English, or in Japanese when Windows' display language is Japanese;
*Language* at the top of the settings window switches it.

### Terminal basics

- ConPTY with bash (Cygwin), PowerShell, cmd or WSL; xterm-256color, 256 colors and true color
- The shell gets `TERM_PROGRAM=ahrt` and `TERM_PROGRAM_VERSION` (such as `0.12.0`), so `.bashrc` and other scripts can tell they run inside AHRT
- Alternate screen, scroll regions, bracketed paste, application cursor keys
- Mouse reporting for apps that ask for it: clicks, drags, hover and the wheel (`?1000` / `?1002` / `?1003`, SGR `?1006`).
  A click sent to the app throws a few small sparks. Hold Shift to select text instead; nothing is sent while the IME is composing
- Synchronized output (`CSI ? 2026 h/l`): a screen the app wraps in it animates as one update, not in pieces
- Full-width (CJK) characters, surrogate pairs and color emoji
- Character widths follow one of two rules, both built from Unicode data (`src/unicode_width.h`, regenerated with `tools/gen_unicode_width.py`): the **Unicode rule** (East Asian Width W/F = 2 cells, combining and format characters = 0, else 1; like wcwidth on Linux and macOS, used to play asciinema recordings) and the **ConPTY rule** (exactly what Windows ConPTY puts in its buffer: measured over every character, it differs from the Unicode rule only in that nothing is zero-width and the flag letters 🇦–🇿 take 2 cells; used for ConPTY output and AHRT's own recordings). 🕯 🌡 🖥 and other text-style emoji are 1 cell
- Bold (three ways, see above), italic, and underlines: single, double, curly, dotted, dashed, with their own color
  (`58`; colon forms like `4:3` and `58:2::r:g:b`)
- Programming-font ligatures (on by default; untick *Use ligatures* in the settings window, or `ligatures=0`).
  These fonts keep one glyph per cell and swap in contextual forms (OpenType `calt`), so AHRT shapes each run of
  same-style half-width text with DirectWrite and draws each cell with the glyph it gets; every character still
  slides, glows and fades on its own. Colors do not break a ligature; bold/italic boundaries and wide characters do
- Modifier combinations for arrows, editing keys and F1–F12, encoded the way xterm does
- Ctrl+Alt+letter sends ESC + control character (C-M-a is `ESC ^A`), even on keyboard layouts where Windows makes no character for Ctrl+Alt.
  Keys with no traditional encoding, such as Ctrl+Alt+% or Ctrl+;, send nothing by default; tick the modifyOtherKeys box in the settings window
  (`modifyOtherKeys=1` in `[settings]` of settings.ini) to send them in xterm's modifyOtherKeys form (`ESC [ 27 ; mod ; code ~`), which emacs reads (C-M-% for query-replace-regexp).
  ConPTY does not pass on the app's request for this form (`CSI > 4 ; 1 m`), so it is a setting; in bash those keys would type stray text
- Selection and copy/paste, with the same mouse defaults as mintty: selecting copies, middle click pastes,
  right click opens a menu (also Ctrl+Shift+C / V, or the system menu). Double-click selects a word,
  triple-click a whole line (a wrapped line as one)
- Closing the window while programs are running in the shell (background jobs too) asks first and names them; an idle shell
  closes at once. Programs detached from the terminal (`ssh-agent`, `setsid`) survive closing, so they don't count.
  Untick *Ask before closing while programs are running* in the settings (`confirmClose=0`) to turn it off
- Apps can write to the clipboard with OSC 52 (`ESC ] 52 ; c ; base64 BEL`), so copying in emacs, vim or tmux — even over ssh — puts the
  real text on the Windows clipboard, without the `\` continuation marks you get by selecting on screen. A tip shows how many characters
  were copied. Reading the clipboard is never answered (ConPTY does not pass the request on anyway), as in most terminals.
  Turn writing off on the Terminal tab of the settings window (`clipboardWrite=0`). For `emacs -nw`, add
  `(setq xterm-extra-capabilities '(setSelection))` to `~/.emacs`, since ConPTY answers emacs's capability query itself
- Apps can set the window title with OSC 0 / 2. The title bar is built from two formats on the Terminal tab of the settings window:
  one while the app has set a title (`titleFormat`, default `{title}{hdr}`) and one while it has not (`titleFormatEmpty`, default `{app}{hdr}`).
  `{title}` is the app's title, `{size}` cols×rows, `{app}` `AHRT`, `{hdr}` the HDR brightness while in HDR. Set both to `{app}` to keep the title fixed.
  Reading the title back (`CSI 21 t`) is never answered
- 10,000 lines of scrollback, with a minimap of the whole scrollback on the right while you scroll back (colored text such as prompts, errors and diffs glows through the bloom, the viewed range is a band of light, and the minimap fades in and out; click or drag on it to jump around)

Not there yet: combining characters, mouse reporting in pixels (`?1016`).
See the [Japanese README](README.ja.md) for the full list and the design notes.

## Download and run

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

## Build and run

Requires Windows 10 1809 or later (ConPTY), and Cygwin's `make` with MinGW-w64
(`x86_64-w64-mingw32-g++`, C++20).

```bash
make          # build bin/ahrt.exe
make run      # build and start
make test     # run the screen logic tests
make dist     # put the exe, license and third-party notices into bin/dist/
```

The default shell is `C:\cygwin64\bin\bash.exe --login -i` if it exists, otherwise `powershell.exe -NoLogo`.
Change it in the settings window, or pass a command line: `bin/ahrt.exe pwsh.exe -NoLogo`.
Put `--defaults` first (`bin/ahrt.exe --defaults`, or `bin/ahrt.exe --defaults wsl.exe ~`) to start with the default settings:
the settings file is neither read nor written, which is handy for comparing looks or taking screenshots.
Put `--settings <file>` first (`bin/ahrt.exe --settings try.ini`) to read and write that file instead of `%APPDATA%\ahrt\settings.ini`;
if it does not exist, AHRT starts with the defaults and creates it when you save. Use it to try settings without touching your own.
Fine-grained effect values (spark shape and light, bloom, lens flare and more) are not in the settings window: write them in the `[tuning]` section of settings.ini (listed in [doc/TUNING.md](doc/TUNING.md), in Japanese).
**Ctrl+Shift+F5** reloads settings.ini and applies it at once.
**Ctrl+Shift+F11** shows or hides a frame graph in the bottom-right corner (or start with `AHRT_FRAMEGRAPH=1`).
It scrolls through the last 300 frames, drawn additively over the text: the cyan line is the frame interval and the orange bars are
the time each frame took to update and draw (0–50 ms, with marks at 60 and 30 fps). It stops when nothing is animating.

On a display with Windows HDR turned on (Win+Alt+B toggles it), AHRT outputs HDR automatically. Ordinary text keeps the \"SDR content brightness\", while the bell, sparks, bold light and bloom cores glow brighter than white. At startup, on a switch and on reload, a badge such as \"HDR 591 nit\" shows in the top-right corner for a few seconds (in HDR its letters light up from white to the peak brightness), and the title shows it while HDR is on. The `hdr.*` tuning keys set the peak brightness and more.

**Ctrl+Shift+F12** saves the window as it is shown (to Pictures\AHRT by default; `--capture-dir <folder>` at startup changes it). In HDR it keeps the HDR: `.jxr` (the raw HDR values), `-ultrahdr.jpg` (an Ultra HDR JPEG: HDR in Chrome, Edge and other HDR-aware viewers, an ordinary JPEG elsewhere, so you can share it or put it in a README), `-white.png` (an ordinary screenshot with SDR white as white), `-peak.png` (the display peak as white), `-nits.png` (a brightness map: yellow, red, purple above SDR white) and `.txt` (peak brightness and other numbers). In SDR it saves a `.png`. The bundled `jxr2uhdr.exe` converts any HDR `.jxr` (such as an Xbox Game Bar Win+Alt+PrtScn capture) to an Ultra HDR JPEG: `jxr2uhdr input.jxr [output.jpg] [--white <SDR white nits>] [--crop x,y,w,h]`. `--crop` cuts out a part, and an output name ending in `.jxr` writes a cropped HDR `.jxr` instead.

**Recording:** "Start recording" in the system menu (right-click the title bar, or Alt+Space) or the right-click menu writes the shell output and window size changes, with times, to a file; choose it again to stop. It goes to the same folder as captures (Pictures\AHRT or `--capture-dir`) as a dated `.cast` file, and `--record <file>` at startup records from the start. The format is [asciicast v2](https://docs.asciinema.org/manual/asciicast/v2/) (asciinema's), so `asciinema play` can replay it too. AHRT-only events (when Enter was pressed, IME composition and commits, how far you scrolled back with the wheel and the like, cell size, terminal reset) are written as `"ahrt"` events, which asciinema ignores. Keystrokes themselves are not written, but everything that reached the screen is (IME commits included). While recording, the title starts with "● REC". A recording started midway begins with the screen as it was (without the scrollback). `ahrt.exe --play <file>` plays a recording back at its original timing, with no shell. It draws with your current settings and font, so you can watch the same session again with different effects (the motion will be close to, not exactly, what you saw). The window fits the recorded columns and rows; **Space** pauses and resumes, the slow-motion key slows playback too, and Shift+PageUp scrolls back. The title starts with "▶ Playing", "⏸ Paused" or "■ Ended". v2 recordings made with asciinema play as well.

**Exporting frames for video:** `ahrt.exe --play <file> --export <folder>` writes the playback one frame at a time as PNG files (`frame00000.png` on) into the folder, then tells you and closes. The clock advances exactly 1/60 s per frame, so every frame is evenly spaced however long drawing takes (`--fps <n>` changes the rate). On an HDR window the frames map SDR white to white. `--ss <time>` starts partway into the recording and `--t <length>` exports only that long (seconds or `1:30`; `-ss` / `-t` work too, and both also apply to plain `--play`). The folder also gets a `make-mp4.cmd` that turns the frames into `out.mp4` with ffmpeg. To keep thin terminal lines sharp it doubles the size without interpolation (the usual MP4 format, yuv420p, stores color at half resolution in each direction), raises the quality, and fixes the color conversion to BT.709. While exporting, the title starts with "⏺ Exporting" and the progress.

The executable is statically linked, so it needs no MinGW DLLs.

### macOS

The macOS version is built from source (there is no release binary). It needs macOS 14 or later and a Mac with Metal.
The easiest way is Homebrew, which builds it on your Mac (so no code signing is needed):

```bash
brew tap naoya2k/ahrt
brew trust naoya2k/ahrt     # Homebrew only loads third-party taps you trust
brew install ahrt
```

Then start it with `ahrt` in a terminal, or link it into /Applications as Homebrew suggests
(`ln -sf "$(brew --prefix)/opt/ahrt/AHRT.app" /Applications/AHRT.app`). `brew upgrade ahrt` updates it.

To build it yourself you need the Xcode Command Line Tools (`xcode-select --install`, for `clang++` and `make`).
The same Makefile detects macOS.

```bash
make                    # build bin/AHRT.app
make test               # run the screen logic tests
open bin/AHRT.app       # start it
make install PREFIX="$HOME/Applications/ahrt"   # put AHRT.app and an `ahrt` launcher (in bin/) there
```

The Homebrew formula lives in the [naoya2k/homebrew-ahrt](https://github.com/naoya2k/homebrew-ahrt) tap;
`tools/homebrew/ahrt.rb` is a copy of it.

- It starts your login shell (the one set for your account, such as `/bin/zsh`) as a login shell, so `PATH` is set up
  even when started from the Finder. To use another one, pick it in the settings or pass it on the command line:
  `bin/AHRT.app/Contents/MacOS/ahrt /opt/homebrew/bin/fish`.
- The command-line options are the same as on Windows (`--defaults`, `--settings`, `--record`, `--play`, `--export`,
  `--fps`, `--ss`, `--t`, `--capture-dir`); run `bin/AHRT.app/Contents/MacOS/ahrt` with them.
  `--export` draws without a window and writes a `make-mp4.sh` instead of `make-mp4.cmd`.
- Settings are saved in `~/Library/Application Support/ahrt/settings.ini` (same format as on Windows).
  **Cmd+,** opens the settings window (also in the right-click menu), and **Cmd+R** reloads the file.
- Keys: **Option** is Meta (for emacs) by default. In the settings you can make only the left or the right Option Meta,
  or neither, so that Option types symbols as usual on macOS (Option+¥ for a backslash, and so on). The ¥ key on
  Japanese keyboards sends a backslash (also a setting). **Cmd+C / Cmd+V** copy and paste, **Cmd+wheel** (or **Cmd++ / Cmd+-**) changes the
  font size and **Cmd+Shift+wheel** the screen brightness. Holding a letter key repeats it instead of showing the accent menu.
- On a display that can show brighter than white (EDR, such as a MacBook Pro or a Pro Display XDR), AHRT outputs HDR
  automatically. The badge and the title show the headroom as a multiple of SDR white (such as "HDR ×2.0").
- **Cmd+Shift+S** (or **Ctrl+Shift+F12**) saves the window to `~/Pictures/AHRT`. In HDR it writes `.exr` (the raw HDR values)
  instead of `.jxr`, plus the `-white`, `-peak` and `-nits` PNGs and the `.txt`. Recordings go to `~/Movies/AHRT`
  (Terminal menu → Start Recording).
- Not on macOS yet: the frame graph.

## Under the hood

```text
shell ─(ConPTY)→ reader thread → VT parser → TerminalScreen   (the truth: cells, each with a glyph ID)
                                                    │
                          VisualTerminal::Tick      (match IDs, classify events, run effects)
                                                    │
               Direct2D + DirectWrite → FP16 render target → Direct3D 11 bloom, lens flare, tone mapping
```

The terminal state and the visual state are kept strictly apart: effects change only how glyphs are drawn,
never what the terminal contains. Rendering is paced by the swap chain, and nothing is drawn while
nothing changes.

## License

[Apache License 2.0](LICENSE). Binary distributions include the MinGW-w64 runtime, winpthreads and the GCC
runtime; their notices are in [`third_party/`](third_party/README.md).
