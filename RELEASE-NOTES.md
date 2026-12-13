# Hovercraft Audio - Release notes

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
