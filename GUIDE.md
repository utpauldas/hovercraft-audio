Hovercraft Audio - User guide
=============================

Hovercraft Audio is a free ASIO driver and audio router for Windows. Several
music apps (Ableton Live, VirtualDJ, FL Studio, REAPER, any ASIO app) can use
the same sound device at the same time, and cables in its window send any
channel of any app anywhere: to the speakers, or into another app.

Website: https://hovercraftaudio.com (a short video, and a guide for each app:
https://hovercraftaudio.com/guides/)
Questions, bugs, ideas: contact@hovercraftaudio.com

You need: Windows 10 (version 1803 or later) or 11, 64-bit. Apps must be 64-bit (the driver is
64-bit only). Bringing in an app's own Windows sound (see below) needs
Windows 10 version 2004 or later.


1. Installing
-------------

1. Run HovercraftAudio-Setup-<version>.exe.
2. Windows may warn first, because the setup is not signed with a paid
   certificate. "Windows protected your PC": click "More info", then "Run
   anyway". "Open File - Security Warning": click "Run".
3. Choose what Hovercraft Audio plays through:
   - "Windows sound": the computer's own speakers and microphone (or whatever
     is chosen in Windows). Other programs keep playing as usual.
   - An interface's own ASIO driver (Focusrite, ASIO4ALL, ...): the smallest
     delay. Every app then runs at that interface's sample rate and buffer.
   This can be changed later in the window.
   On Windows sound, "Use the computer's microphone" sends the microphone into
   the apps' inputs. It is off unless you tick it (the window's Settings tab
   changes it later).
4. Click Install. Windows asks "Yes" once.
5. Click "Open Hovercraft Audio".

The setup puts the programs in C:\Program Files\Hovercraft Audio, adds the
ASIO driver "Hovercraft", and a "Hovercraft Audio" icon on the desktop and in
the Start menu.


2. Starting it
--------------

- The "Hovercraft Audio" icon opens the window. The window starts Hovercraft
  Audio when it is not running; then its icon sits by the clock.
- "Start with Windows" (in the setup, the window's Settings tab, or the menu of
  the icon by the clock) starts it at sign-in. It is off unless you turn it on.
- The ON/OFF switch on the right of the window turns it on and off.
- While Hovercraft Audio is off, apps that chose "Hovercraft" still play:
  straight to the chosen device, without cables between apps.


3. Choosing "Hovercraft" in your apps
-------------------------------------

In each app's audio settings, choose the driver type ASIO and the device
"Hovercraft". For example:

- Ableton Live: Options > Settings (Preferences in older versions) > Audio:
  Driver Type "ASIO", Audio Device "Hovercraft".
- FL Studio: Options > Audio settings: Device "Hovercraft".
- REAPER: Options > Preferences > Audio > Device: ASIO, driver "Hovercraft".
- VirtualDJ: Settings > Audio: ASIO, driver "Hovercraft".
- OBS Studio 33.1 and later: Sources > + > ASIO input, ASIO Drivers "Hovercraft",
  OBS Channel 1 "In 1", OBS Channel 2 "In 2"; then cable an app into OBS's
  in1-in2. (Older OBS versions have no ASIO input of their own.)
- A synth or sampler on its own (its standalone program: Arturia Pigments,
  Kontakt, ...): in its Audio settings choose ASIO and "Hovercraft", like a
  DAW. Its box appears in the window: cable its outputs to Device out, or into
  Live or another app. It needs no input (leave its inputs off), and its MIDI
  keyboard or controller goes to it as before: Hovercraft Audio carries only
  the sound.
- SynthMaster 3 on its own: Edit > I/O Setup: Output Device "Hovercraft",
  Left Output "Out 01", Right Output "Out 02", Sampling Rate the one Hovercraft
  Audio plays at (48 kHz on most computers), OK (if it asks, start it again).
  It sees 16 inputs and outputs, named so its I/O Setup keeps your choice.
- A plug-in inside Live, FL Studio or another app needs nothing more: its
  sound comes out of that app's box.

An app that was already open when Hovercraft Audio was installed may need to
be started again before it lists "Hovercraft".

Each app gets 32 inputs and 32 outputs. Up to 16 apps at once.


4. Cables
---------

In the window every app is a box: its inputs on the left, its outputs on the
right. "Device in" and "Device out" are the sound device itself.

- At first, every app's outputs 1-2 go to the speakers (Device out 1-2), and
  the device's inputs 1-2 go to every app's inputs 1-2 (on Windows sound only
  while the Microphone is on in the Settings tab).
- To connect: drag from an output port to an input port. Or choose ports
  (Ctrl+click, or Ctrl+drag a box around several) and press "Connect cables".
- To disconnect: choose a cable (click it, or right-drag across several) and
  press "Disconnect cables", or use the right-click menu.
- A chosen cable has its own level (in dB): drag the slider, or type a number
  in the box beside it (then Enter); double-click the slider for 0 dB.
- "Device in" starts half way down the left side of the window and "Device
  out" half way down the right side; the apps come one after another between
  them, in as many rows as the window needs, and no box lands on another. Any
  box you drag (the device boxes too) stays where you put it; to put it back,
  right-click it and pick "Back to its own place". Cables run under the boxes.
  The window opens at a zoom where the boxes are easy to read.
- Undo and Redo are at the top. Drag the empty space to move the whole view
  (the cursor is a hand there), or middle-drag; the mouse wheel zooms. "Fit to
  window" makes every box fit in the window, as big as it can; "Center" keeps
  the size and puts the boxes you moved in the middle.
- The round button at the top right switches between the dark and the light
  look. Until it is pressed, the window follows Windows' own dark or light
  setting.

A name of your own for a box:

- Double-click a box and type a name, for example "Mixer" for Ableton Live or
  "Mic" for "Device in" (English letters, numbers and signs, up to 40).
  Enter, or a click anywhere else, keeps it; Esc leaves the name as it was. An
  empty name brings the real name back.
- The name changes only what the window shows. Cables and presets work as
  before: inside, every app and device keeps its real name, and the Log uses
  it. The name stays with the box when the app is closed and opened again; it
  is not part of a preset.
- Right-click a box for "Rename...", "Use its real name" and "Back to its own
  place". Point at a renamed box to see its real name.

Linking cables (one level for several, for example an app's left and right):

- Choose the cables (right-drag across them), then right-click and pick "Link
  these cables", or press "Link" in the bottom row.
- Each cable keeps its own level: choose one cable and its slider is its own
  level ("in Link 1" beside it).
- The link gets one more level of its own at the bottom, to the right of "Save
  preset" ("Link 1 (2)": link 1, two cables). It moves all of its cables
  together, added to each cable's own level.
- "Unlink" (beside the link's level, or in a linked cable's right-click menu)
  ends the link. The sound does not jump: each cable keeps the level it plays
  at, as its own.
- Several links at once, each with its own level; a cable is in one link only.
- Links are kept when Hovercraft Audio starts again, saved in presets, and
  Ctrl+Z (Undo) takes a link, an unlink or a level change back.
- An app that is closed: the link's level moves its cables too, so they are
  right when it opens again.
- The first cables (every app's outputs 1-2 to Device out) are one cable for
  every app. Linking one app's cables takes them out of it, as disconnecting
  does: apps opened later then need their cable to Device out drawn by hand.
  The window says so when it happens.

Example - VirtualDJ into Live: connect VirtualDJ's outputs to Live's inputs
3-4, and in Live set an audio track's input to "3/4". The preset
"VirtualDJ -> Live" does this for all 16 of VirtualDJ's outputs.

Presets: type a name at the bottom and press "Save preset"; pick one from the
list to load it. The built-in ones are Default, "VirtualDJ -> Live" and
"VirtualDJ <-> Live".


5. An app's own sound (Chrome, Edge, Spotify, ...)
--------------------------------------------------

Apps that play through Windows sound (a browser, a music player, a video
call) do not use ASIO. Their sound can still come in as a box:

1. Start the app and let it play something.
2. In the window press "App sound..." and pick the app.
3. A box "Sound: <app>" appears with two outputs (left, right). Cable it like
   any other: into Live's inputs, to the speakers, or into OBS (33.1 and later,
   with its own ASIO input).

Up to 8 such boxes. They are remembered and come back when the app runs again.

The app also still plays on its own Windows output. If that is the same
speakers, you hear it twice. To hear it only through Hovercraft Audio, give the
app another output in Windows' Volume mixer ("Volume mixer..." in the same
menu). Muting it there does not help: that silences the copy too.


6. Settings
-----------

The window's "Settings" tab holds the sample rate, the buffer, the microphone
and Start with Windows. Change them, then press "Save": they are kept until you
change them there again. A new rate or buffer restarts the sound for a moment:
Hovercraft Audio asks the apps on it to restart their audio, and most do it by
themselves. An app that does not (some streaming apps) goes silent: see
section 8.

- Device: at the top of the window. "Windows sound" or any ASIO driver on the
  PC. If an interface is unplugged, Hovercraft Audio plays on Windows sound
  meanwhile and goes back to the interface by itself.
- Sample rate: every app on Hovercraft Audio runs at it. "Windows' own" (or
  "The interface's own") keeps the device's own rate. On Windows sound another
  rate is converted by Windows; an interface is set to the rate chosen (if it
  cannot do it, the Settings tab says so and it plays at its own).
- Buffer: smaller is less delay, larger is safer against crackles.
  On Windows sound the list marks with a tick the buffers at which Windows
  shares the device with your other programs: on most built-in sound chips
  that is one buffer, 480 frames (10 ms). The buffers below it are smaller
  ones the device can run at (often down to 3 ms). At those, Hovercraft Audio
  takes the device for itself alone: other programs (your browser, a video,
  Windows' own sounds) are silent on it, and an app's own sound cannot come in
  as a box, while the apps on Hovercraft Audio play together as before. The
  window asks before such a buffer is taken. A buffer with a tick shares the
  device again.
  If Windows does not give the device alone, Hovercraft Audio plays on
  shared and Settings says why. Most often its box is off: Windows' Sound
  settings > More sound settings > your device > Properties > Advanced >
  "Allow applications to take exclusive control of this device"; tick it and
  press "Try again" in Settings.
  Not every device keeps time at the small buffers it offers (an audio
  interface played through Windows sound often does not). Settings then says
  that the device loses periods at this buffer, each one a click: choose a
  bigger one, or the one with a tick. With an interface, its own ASIO driver
  under "Device" is the way to a small buffer.
  With an interface, the buffers are the interface's own; some set them in
  their own window ("Device settings").
- Microphone (Windows sound only): sends the computer's microphone (Windows'
  default input) into the apps' inputs 1-2. Off unless you turn it on.
- Start with Windows: Hovercraft Audio starts when you sign in.
- Windows sound follows the default device chosen in Windows: plug in
  headphones and Hovercraft Audio moves to them too.
- Bluetooth headphones work through Windows sound, with more delay.


7. Updates
----------

When "Look for updates once a week" is on, Hovercraft Audio asks our update
server once a week whether a newer version is out. The "Update" button then
blinks; "Update now" downloads it, checks it, and installs it (Windows asks
"Yes" once), keeping every cable, preset and setting.

Windows does not ask when Hovercraft Audio itself runs as administrator: it
was started with "Run as administrator", or Windows' User Account Control is
turned off. Then the update installs right after "Update now", with no
question from Windows.

A look sends only a random number made for this install, the program's name,
its version and "windows". Nothing else, no name, no address is kept. Turn it
off in the Update panel or the icon's menu.

Which version you have: beside the name at the top of the window.


8. When something is wrong
--------------------------

- No sound: is Hovercraft Audio on (its icon by the clock, "ON" lit in the
  window)? Does a cable go from the app's outputs to "Device out"? Is the
  app's output set to channels 1-2?
- An app does not list "Hovercraft": it is a 32-bit app, or it was open during
  the install (start it again).
- An app says the sample rate cannot be set (FL Studio at 44100 Hz while
  Hovercraft Audio plays at 48000 Hz, say): the window says so in orange under
  its top line. Set the app to the rate the window shows, or choose the app's
  rate in the Settings tab (then every app plays at it).
- An app went silent after the device, the sample rate or the buffer changed
  (some streaming apps): it did not restart its audio when Hovercraft Audio
  asked. It stays silent while Hovercraft Audio's sample rate or buffer is not
  the app's own. From version 1.2.1 it plays again by itself as soon as the
  rate and the buffer are the app's own again (the interface is back, or the
  Settings tab is set back). Otherwise stop and start the app's stream, or
  start the app again.
- No microphone in the apps: turn the Microphone on in the Settings tab,
  and allow desktop apps to use the microphone in Windows' Privacy settings.
- A program is missing or the setup says it could not write a file: an
  antivirus may have removed or blocked it; run the setup again.
- Crackles: a larger Buffer. The top line of the window shows the CPU and load;
  the Log says which app was late.
- Crackles after an update, and the Log says an app was "late": start that app
  again (it gets the new driver only then).
- Crackles on a laptop that still come (the Log says an app was "late"):
  Windows may be slowing the processor down. In Control Panel > Power Options
  > Change plan settings > Change advanced power settings > Processor power
  management > Minimum processor state, set "Plugged in" to 100 %.
- An app says "Unsupported ASIO channel type" (or sample type): it may take
  whole-number samples only. Write to contact@hovercraftaudio.com with its
  name: SynthMaster gets those already.
- Heard twice: see section 5.
- The window's "Log" tab says what Hovercraft Audio did, with problems in red
  and what to do. "Copy all" puts it on the clipboard to send to whoever helps.


9. Removing it
--------------

Windows Settings > Apps > Installed apps > Hovercraft Audio > Uninstall.
"Keep my routes and presets" keeps your cables and presets for a later install.
Close Live, VirtualDJ and the like first.


10. Licence
-----------

Hovercraft Audio is free software under the GNU General Public License
version 3: you may use, share and change it. Its source code:
https://github.com/utpauldas/hovercraft-audio

Made by Samz Paul. Its window is drawn with Dear ImGui (MIT licence,
(c) Omar Cornut); the driver uses the Steinberg ASIO SDK under its GPLv3
option. The window's About box has their notices. THIRD-PARTY.md, in the
program's folder (C:\Program Files\Hovercraft Audio), has every notice, also
the one of the compiler's runtime that is inside the programs (mingw-w64).

ASIO is a registered trademark of Steinberg Media Technologies GmbH. Ableton
Live, VirtualDJ, FL Studio, REAPER, OBS Studio, Focusrite and the other names
here are trademarks of their owners; Hovercraft Audio is not affiliated with
them.
