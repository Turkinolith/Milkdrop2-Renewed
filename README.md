# Milkdrop2 Renewed

A standalone music visualizer for Windows. Start it, play something in any
program, and the picture reacts to whatever is coming out of your speakers.

It is based on the original MilkDrop 2 source code (v2.25c), which was released
as open source in 2013. That version was a plug-in and needed a media player to
run. This one is a single program that needs neither a media player nor the old
DirectX SDK.

**No presets are included.** A preset is the small file that describes one
visual. See [Presets](#presets) for how to make or add your own.

## What is new

- Runs on its own and listens to the Windows default output device.
- Runs at your monitor's full refresh rate, with motion at the speed the preset
  was designed for.
- Fills ultrawide monitors without stretching.
- A preset browser with thumbnails, a filter box and groups.
- Can choose presets that suit the energy of the music, and switch on the beat.
- A separate `sub` audio variable, so presets can react to the kick drum alone.
- Compiles preset shaders in the background, so fewer hitches on a change.

## Build

You need:

- Windows 10 or 11
- Visual Studio 2022, or its free Build Tools, with **Desktop development with
  C++** selected
- CMake 3.20 or newer
- Git

```powershell
git clone https://github.com/Turkinolith/Milkdrop2-Renewed.git
cd Milkdrop2-Renewed
cmake -S . -B build -A Win32
cmake --build build --config Release
```

`-A Win32` is required. The part that runs preset equations generates 32-bit x86
machine code, so there is no 64-bit build. The result runs normally on 64-bit
Windows.

The build puts everything needed to run into `dist`:

```
dist/
  milkdrop2.exe
  LICENSE.txt
  Milkdrop2/
    data/        shader templates (required)
    presets/     your .milk files go here
    textures/    images that your presets use, if any
```

You can move or copy the `dist` folder anywhere you have permission to write.
Settings are saved beside the program in `milk2.ini`.

## Use

1. Run `dist\milkdrop2.exe`.
2. Play some audio in any program.
3. Right-click the picture for the menu, or press `F1` for a list of keys.

With no presets installed you will see a simple waveform and an empty **Load
which preset?** list. Press `Esc` to close the list.

### Keys

| Key | Action |
|---|---|
| `Space` / `H` | Next preset, blended / instant |
| `Backspace` | Previous preset |
| `L` | Pick a preset from a list |
| `Scroll Lock` | Lock the current preset, so it stops changing |
| `R` | Random or sequential order |
| `M` | Edit the current preset |
| `S` | Save the current preset |
| `Alt+Enter` | Fullscreen |
| `Alt+D` | Desktop mode |
| `Esc` | Close a menu, or leave fullscreen or desktop mode |
| `Alt+K` | Settings |
| `F1` / `F4` / `F5` | Help / preset name / frame rate and tempo |
| `Z` `X` `C` `V` `B` | Previous, play, pause, stop, next, in whatever is playing |
| Up / Down | Volume |

### Desktop mode

Desktop mode draws behind your other windows, like a moving wallpaper. It covers
your desktop icons while it is on. To leave, press `Esc` or `Alt+D`, or
right-click the picture and choose **Exit Desktop Mode**. If the keys do nothing,
click the picture first so that it has the keyboard.

On an ultrawide monitor, **Desktop Mode Area** in the right-click menu chooses
between the whole screen, a 16:9 area in the centre, and the left or right half.

### Audio

The program captures the default Windows output device and follows it if you
switch devices. If the picture barely moves, raise **Audio Gain** in the
right-click menu. To check that sound is being picked up:

```powershell
cd dist
cmd /c ".\milkdrop2.exe --selftest-audio > audio.log"
type audio.log
```

## Presets

Presets are text files ending in `.milk`. They are creative work, and copyright
in them normally belongs to whoever wrote them. That is why none are included.

### Make your own

1. Start the program. If the preset list is open, press `Esc`.
2. Press `M` to open the editor. Move with the arrow keys, `Enter` or Right to
   open an item, Left or `Esc` to go back.
3. Change motion, waves, shapes, borders or colours and watch the result live.
   Items in `[ brackets ]` open a text editor for equations or shaders; press
   `Ctrl+Enter` there to apply your changes.
4. Close the editor and press `S`. Delete the suggested name, type your own and
   press `Enter`. The file is saved in the preset folder.

A good first experiment is **edit per_frame equations**. These lines run once
per frame:

```
zoom = 1.0 + 0.03*bass_att;
rot = 0.02*sin(time*0.4);
wave_r = 0.5 + 0.5*sin(time*0.7);
```

The audio variables are:

| Variable | Range |
|---|---|
| `sub` | 43 - 215 Hz |
| `bass` | 0 - 1,830 Hz |
| `mid` | 1,830 - 3,660 Hz |
| `treb` | 3,660 - 5,512 Hz |

A value of 1 is the song's own recent average. Adding `_att` (`bass_att`, for
example) gives a smoothed version. `sub` is specific to this project, so presets
that use it will not respond to it in other programs.

### Add presets made by other people

Only use presets that you have permission to use. In practice that means:

- the author gave them to you, or
- they come with a licence or a statement from the author that allows your use.

Being free to download is not the same as being free to use. If no licence is
stated, ask the author. A collection may hold work by many people, so check that
its terms really cover the files in it. The same goes for textures. If you want
to share a preset or a modified version, check that the licence allows that too,
and keep any credit it asks for.

Then copy the `.milk` files into `dist\Milkdrop2\presets` (subfolders are fine),
and any images they need into `dist\Milkdrop2\textures`. To keep them somewhere
else, start the program with `--presetdir "D:\My presets"`.

### Browse, match and group

Build an index once, and again whenever you add presets:

```powershell
cd dist
.\milkdrop2.exe --index
```

This renders each preset briefly, saves a thumbnail and measures how lively it
is. Expect a few presets per second. Everything it writes goes in
`Milkdrop2\cache`. With an index in place:

- **Browse Presets...** in the right-click menu shows them all as thumbnails.
  Type to filter; `Enter` or double-click to load.
- Select presets with `Ctrl` or `Shift`, then right-click to put them in groups.
- The program picks each next preset to suit the energy of the music, instead of
  at random.

## Settings

Most settings are in the **Settings...** window. These are set in the
`[settings]` section of `milk2.ini`, with the program closed:

| Key | Default | Meaning |
|---|---|---|
| `preset_match` | 1 | Choose presets that suit the music. 0 = random |
| `preset_match_group` | *(empty)* | Only choose from this group |
| `preset_match_spread_pct` | 18 | How far from the best match to stray |
| `beat_sync` | 2 | Switch on the next bar (2), the next beat (1), or right away (0) |
| `beat_sync_max_wait_ms` | 5000 | Longest time to wait for that beat |
| `sub_bass_emphasis_pct` | 0 | Adds kick drum to `bass` for every preset, up to 400 |
| `time_normalize` | 1 | Same motion speed at any frame rate. 0 = original behaviour |

Frame-rate, adapter and font settings are only read after you have pressed OK in
the Settings window once.

## Command line

| Option | Effect |
|---|---|
| `--fullscreen` / `--windowed` | Choose how to start |
| `--monitor N` | Use display adapter N |
| `--presetdir <folder>` | Use another preset folder |
| `--preset <file>` | Start with this preset |
| `--gain <x>` | Input gain |
| `--config` | Open the settings window only |
| `--index [folder]` | Build the preset index |
| `--soak [folder]` | Load every preset once and write a report of any that fail |
| `--selftest-audio` | Report the audio level, then exit |
| `--beat-selftest` | Check the beat tracker |
| `--library-selftest` | Check preset matching. Needs an index of many varied presets |

This is a windowed program, so send its text output to a file as in the example
under [Audio](#audio).

## Known limitations

- 32-bit only.
- Preset paths longer than 1,023 characters cannot be opened.
- The shader compiler is stricter than the one older presets were written for, so
  a few older presets may not compile.
- The tempo shown with `F5` is sometimes half the real one. Switches still land
  on a beat.
- Features that depended on a media player's playlist have been removed.

## How it is put together

| Folder | Contents |
|---|---|
| `vis_milk2/` | The original visualizer, with fixes and additions |
| `standalone/` | New: the program itself, audio capture, preset index and browser, beat tracking |
| `standalone/compat/` | New: replacements for the DirectX helper library and the plug-in host |
| `ns-eel2/` | The equation compiler |
| `assets/data/` | The original shader templates |
| `nu/`, `Wasabi/`, `Winamp/` | Small headers the original code depends on |

## Licence

The original code and the changes made here are available under the three-clause
BSD licence. The equation compiler and one of the headers use the zlib licence.
See [LICENSE.txt](LICENSE.txt) and [NOTICE.md](NOTICE.md).

This is an independent project. It is not affiliated with or endorsed by the
original authors or by any company named in the licence notices.
