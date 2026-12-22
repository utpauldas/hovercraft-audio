# Hovercraft Audio - Release notes

## 1.2.0

- **A new look:** the window looks like our website now, dark or light (the
  round button at the top right; at first it follows Windows' own setting):
  the tabs at the top beside the name, outlined buttons, the status at the
  right of the device row, thin ink cables.
- **Linked cables:** choose cables (right-drag across them), right-click and
  pick "Link these cables", or press "Link". Each cable keeps its own level,
  and the link gets one more level, at the bottom beside "Save preset", that
  moves them all together (an app's left and right, say). "Unlink" keeps the
  level each cable plays at. Links are kept over a restart, in presets and in
  undo.
- **Boxes in order:** "Device in" half way down the left side of the window,
  "Device out" half way down the right side, the apps one after another
  between them (more rows when the window is narrow), and a new box never
  lands on another one (a box could hide under a moved "Device out"). A box
  you drag stays where you put it; a double-click on its title puts it back.
  The window opens at a zoom where the boxes are easy to read. Places saved
  by 1.0.0 start fresh once, in the new order.
- **Names people know** on the boxes: FL Studio, REAPER, Bitwig Studio (not
  the program files' names FL64, reaper, BitwigAudioEngine).
- **The microphone comes back** by itself when another program had taken it
  for a moment (Mixxx starting did); before, it stayed missing.
- **Sample rate said:** when an app asks for a sample rate Hovercraft Audio is
  not playing at (FL Studio at 44100 Hz on a 48000 Hz device, say), the window
  says so under its top line, and what to do; the Log says it too. Also when
  the app gives up and closes the driver, as FL Studio does. An app that only
  tries rate after rate and then plays (butt) is not taken for one that asks.
- **A hand to move the view:** drag the empty space to move the whole view
  (the cursor shows an open hand there, a closed one while it moves). A box
  that chooses ports is drawn with Ctrl+drag now (Ctrl+Shift adds to the
  choice).
- **Fit to window**, a new button, makes every box fit in the window, as big
  as it can. **Center** now keeps the size and puts the boxes you moved by
  hand in the middle of the window (with many apps it made every box tiny).
- **No more clicks on a quiet laptop:** apps get 90 % of each buffer's time
  (was 80 %), Hovercraft Audio keeps the processor awake while the apps work,
  and Windows no longer slows its audio threads down to save power, the one
  inside each app included (where the app makes its sound). On a laptop with
  little else running, Live was late 16-18 times a minute with 1.0.0; with
  1.2.0 not once, on Windows' own Balanced power plan too. An app open during
  the update gets this when it is started again.
- **SynthMaster on its own** (KV331 Audio's standalone program) plays through
  Hovercraft Audio: it takes whole-number samples only, and said "Unsupported
  ASIO channel type!". It gets those now; every other app as before.
- **The desktop icon** shows the new picture after an update too (it kept the
  old one while the icon by the clock was new).
- **Two copies of one program** (two PowerShell windows, two browser
  profiles): an app's own sound comes from the one playing.
- **Levels by typing:** a cable's or a link's level has a box beside its
  slider to type a number in (it needed Ctrl+click before); the slider no
  longer jumps when pressed, and a double-click on it is 0 dB.
- **About:** the program's logo, and buttons for the website, a short video,
  the YouTube channel, the privacy policy and contact@hovercraftaudio.com.
- The setup says what Hovercraft Audio sends (only the update look) and where
  the privacy policy is. The guide has the new parts, and a broken sentence
  is fixed.

## 1.0.0 - first public release

Hovercraft Audio is a free, open-source (GPLv3) ASIO driver and audio router
for Windows 10 and 11 (64-bit).

- **One sound device, many apps:** up to 16 ASIO apps (Ableton Live,
  VirtualDJ, FL Studio, REAPER, ...) use the driver "Hovercraft" at the same
  time, each with 32 inputs and 32 outputs.
- **Cables:** a window where every app is a box; drag cables from any output to
  any input (another app, or the speakers), each with its own level. Undo,
  presets, and built-in presets for VirtualDJ into Live.
- **Any device underneath:** the computer's own sound (Windows sound, shared
  with other programs) or an interface's own ASIO driver (Focusrite,
  ASIO4ALL, ...), whose sample rate and buffer every app then follows. If the
  interface is unplugged it plays on Windows sound meanwhile and goes back by
  itself.
- **Apps' own sound:** the sound of an app that plays through Windows
  (Chrome, Edge, Spotify, ...) comes in as a box with two outputs, to cable
  into Live or the speakers (into OBS with an ASIO input plugin for OBS). Up
  to 8 at once.
- **Always playing:** while Hovercraft Audio is off, apps that chose
  "Hovercraft" play straight to the device. When it starts, restarts or is
  updated, apps on it wait a moment and carry on.
- **Updates:** the Update button downloads, checks (size and SHA-256) and
  installs a new version, keeping every cable, preset and setting. A weekly
  look sends only a random install number, the version and "windows"; it can
  be turned off.
- **Privacy:** the computer's microphone goes into the apps only when you
  turn it on (in the setup or the window's Settings tab).
- **Settings tab:** the sample rate (Windows converts on Windows sound; an
  interface is set to it), the buffer, the microphone and Start with Windows,
  kept until changed there again.
- **Which version:** shown beside the name in the window, in the tip of the
  icon by the clock, and in every file's Properties.

Known limits: Windows 10 (1803 or later) or 11, 64-bit apps only; one sound
device at a time; app sound needs Windows 10 version 2004 or later; the setup
is not code-signed, so Windows warns once before it runs ("More info > Run
anyway", or "Run").
