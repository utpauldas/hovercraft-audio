Hovercraft Audio - User guide
=============================

Hovercraft Audio is a free ASIO driver and audio router for Windows. Several
music apps (Ableton Live, VirtualDJ, FL Studio, REAPER, any ASIO app) can use
the same sound device at the same time, and cables in its window send any
channel of any app anywhere: to the speakers, or into another app.

Website: https://hovercraftaudio.com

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
- OBS Studio: OBS has no ASIO input of its own; an ASIO input plugin for OBS
  can open "Hovercraft".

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
  (Ctrl+click, or draw a box around several) and press "Connect cables".
- To disconnect: choose a cable (click it, or right-drag across several) and
  press "Disconnect cables", or use the right-click menu.
- A chosen cable has its own level (in dB).
- Undo and Redo are at the top. Middle-drag (or Space + drag) moves the view;
  the mouse wheel zooms.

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
   any other: into Live's inputs, to the speakers (or into OBS, with an ASIO
   input plugin for OBS).

Up to 8 such boxes. They are remembered and come back when the app runs again.

The app also still plays on its own Windows output. If that is the same
speakers, you hear it twice. To hear it only through Hovercraft Audio, give the
app another output in Windows' Volume mixer ("Volume mixer..." in the same
menu). Muting it there does not help: that silences the copy too.


6. Settings
-----------

The window's "Settings" tab holds the sample rate, the buffer, the microphone
and Start with Windows. Change them, then press "Save": they are kept until you
change them there again. A new rate or buffer restarts the sound for a moment
(apps on Hovercraft Audio restart their audio by themselves).

- Device: at the top of the window. "Windows sound" or any ASIO driver on the
  PC. If an interface is unplugged, Hovercraft Audio plays on Windows sound
  meanwhile and goes back to the interface by itself.
- Sample rate: every app on Hovercraft Audio runs at it. "Windows' own" (or
  "The interface's own") keeps the device's own rate. On Windows sound another
  rate is converted by Windows; an interface is set to the rate chosen (if it
  cannot do it, the Settings tab says so and it plays at its own).
- Buffer: smaller is less delay, larger is safer against crackles. On Windows
  sound about 10 ms is the least.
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
- An app says the sample rate cannot be set: set the app to the rate the
  Settings tab shows, or choose the app's rate there.
- No microphone in the apps: turn the Microphone on in the Settings tab,
  and allow desktop apps to use the microphone in Windows' Privacy settings.
- A program is missing or the setup says it could not write a file: an
  antivirus may have removed or blocked it; run the setup again.
- Crackles: a larger Buffer. The top line of the window shows the CPU and load.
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
option. The window's About box has the full notices.

ASIO is a registered trademark of Steinberg Media Technologies GmbH. Ableton
Live, VirtualDJ, FL Studio, REAPER, OBS Studio, Focusrite and the other names
here are trademarks of their owners; Hovercraft Audio is not affiliated with
them.
