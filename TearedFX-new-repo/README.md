# TearedFX (by TearedTech)

## Get your plugin (nothing to install)
1. On github.com, create a new **private** repository.
2. Unzip this download. In the new repo click **uploading an existing file** and drag in everything from the unzipped folder, **including the .github folder**. Commit.
   - Can't see .github? In Windows Explorer turn on View > Show > Hidden items.
3. Open the **Actions** tab and wait for "Build TearedFX" to get a green check (first build is roughly 10 minutes).
   - Nothing listed? The .github folder didn't upload. Use Add file > Create new file, name it `.github/workflows/build.yml`, and paste the contents of that file.
4. Click the finished run and download **TearedFX-VST3-Windows** under Artifacts. Unzip it.
5. Copy the whole **TearedFX.vst3** folder to `C:\Program Files\Common Files\VST3`.
6. In FL Studio: Options > Manage plugins > Find installed plugins. Add TearedFX to a mixer insert.

If the build fails, open the red step, copy the error, and paste it back to me.

## Mac version (VST3 + AU, Apple Silicon and Intel, macOS 11 or newer)
The same Actions run has a second job that builds it.
1. Download **TearedFX-macOS** under Artifacts and double-click until you see `TearedFX.vst3` and `TearedFX.component` (there is a zip inside the zip).
2. In Finder press Cmd+Shift+G and copy:
   - `TearedFX.vst3` to `/Library/Audio/Plug-Ins/VST3`
   - `TearedFX.component` to `/Library/Audio/Plug-Ins/Components`
3. The plugin is not notarized by Apple, so macOS will block it. Open **Terminal** (already on your Mac), paste these two lines, press Return and type your Mac password:
   ```
   sudo xattr -cr /Library/Audio/Plug-Ins/VST3/TearedFX.vst3
   sudo xattr -cr /Library/Audio/Plug-Ins/Components/TearedFX.component
   ```
4. Restart FL Studio, then Options > Manage plugins > Find installed plugins. Try the VST3 first.

Private repos have limited free build minutes and Mac minutes use them up much faster than Windows, so avoid lots of repeat builds.

## Using it
- Left rack: click the dot to turn a module on, drag a row to reorder (top runs first).
- Draw in the big window. Shift = straight line. The buttons under it load shapes; SMOOTH softens edges.
- 3-BAND SPLIT gives LOW / MID / HIGH their own curve and amount.
- Curve meaning: Volume = level. Time = speed (Tape Stop), position (Scratch), on above the middle (Stutter), depth (Half-Time).
  Pitch = how much of the semitone knob. Filter = cutoff. Pan = left/right (middle = centre). Others = effect amount or sweep.
- Triggers: Tempo Sync, Audio Hit, MIDI Note, Env Follow.
- Pitch "Vocal" mode is for single voices. Use "Drum" mode on 808s and full mixes.

## FL Studio routing
- **Sidechain from a kick:** select the kick's mixer track, right-click the send arrow of the TearedFX track > "Sidechain to this track".
  In the plugin wrapper (gear) > Processing/Connections, set the sidechain input to that track. Turn on EXT SIDECHAIN and set Trigger to Audio Hit.
- **MIDI trigger:** in the wrapper settings set a MIDI **Input port** number, then send a MIDI Out channel to the same port.

## Changing the splash image
Replace `Assets/splash.png` (transparent PNG) and commit. It rebuilds by itself.

Fonts: Archivo Black, Anton, Poppins (SIL Open Font License, see Assets/licenses).

## What is and isn't tested
- Tested offline (`tests/dsp_test.cpp`): the audio engine only. Bypass transparency, flat 3-band split, every module and mode for
  invalid/over-range output, pitch accuracy, filter, volume gate, compressor, CPU load.
- NOT tested: compiling against JUCE, the Windows and Mac builds, anything in FL Studio, the interface and animations, saving/reloading projects,
  sidechain and MIDI routing, and how it sounds to a human ear.

## Limits of version 1
- Each of the 11 modules appears once (reorderable, not duplicated).
- Independent formant shifting is Vocal mode only; in Drum/Vintage that knob is a tone tilt.
- Pitch and the flanger add a few milliseconds (Vocal pitch: up to about 30 ms) that FL Studio is not told to compensate.
- Turning a module on can cause a tiny click or blip.
