# Hovercraft Audio

A free, open-source ASIO driver and audio router for Windows. Up to 16 music
apps (first Ableton Live and VirtualDJ) open the same driver at the same time,
each with 32 inputs and 32 outputs, and routes send any channel anywhere, with
a level for each route. Underneath, the router drives one real sound device:
the computer's own sound (Windows sound, always shared, so other programs keep
playing) or any ASIO driver on the PC (a USB interface's own, such as
Focusrite's, or ASIO4ALL). On an ASIO driver the router takes the driver's own
sample rate and buffer size, and every app on Hovercraft Audio runs at them (a
change in the interface's own settings window reaches every app at once).
The window's **Settings** tab chooses another sample rate or buffer for all of
them (on Windows sound, Windows converts to its own rate; an interface is set
to the rate chosen, if it takes it), and Start with Windows. If the interface is unplugged or not
ready, it plays on Windows sound meanwhile and goes back to the interface by
itself as soon as it can start.

Windows 10 (version 1803 or later) or Windows 11, 64-bit; the driver is for
64-bit apps.

**Website:** https://hovercraftaudio.com

**Download:** the setup is on Hovercraft Audio's Gumroad page (free):
https://djsamzpaulz.gumroad.com/l/hovercraft-audio. It is
not signed with a paid certificate: the browser may ask to keep the file, and
Windows may warn before it runs ("Windows protected your PC": click "More
info", then "Run anyway"; "Open File - Security Warning": click "Run").

The ASIO driver it puts on the PC is called **Hovercraft**. How to use it:
[GUIDE.md](GUIDE.md) (it also comes with the program, as Guide.txt). What is
new in each version: [RELEASE-NOTES.md](RELEASE-NOTES.md).

## Apps' own sound (Chrome, Edge, any app on Windows sound)

An app that plays through Windows sound (a browser, Spotify, a video call)
does not use ASIO, but its own sound can come in as a box with two outputs
(left, right) and be cabled like any other source: into Live's inputs, into
OBS Studio (33.1 and later, with its own ASIO input, driver "Hovercraft"), to the
device's outputs. In the
window: **App sound...** lists the apps that have sound in Windows now; pick
one. Its cables are written `sound:<program>/out/1-2`, for example
`sound:chrome/out/1-2 -> Ableton Live 12 Suite/in/3-4`. Up to 8 apps' sound at
once; they take none of the 16 places of the apps on the driver. The chosen
apps are kept (`sounds.txt`) and come back when the app runs again.

Windows 10 (2004) or later is needed. The app still plays on its own Windows
output too: if Hovercraft Audio plays to the same speakers, it is heard twice.
To hear it only through Hovercraft Audio, give the app another output in
Windows' Volume mixer (Settings > System > Sound > Volume mixer). Muting it
there does not help: that silences the copy too.

## Limits

| | |
|---|---|
| Apps on the driver at once | 16 |
| Channels for each app | 32 in, 32 out |
| The sound device underneath | one at a time, up to 32 in and 32 out |
| Apps' own sound boxes | 8 |
| Routes (cables) | no limit; each up to 32 channels |
| Buffer | up to 4096 frames |

## Installing

`HovercraftAudio-Setup-<version>.exe` (made by `dev\package.ps1`) installs Hovercraft
Audio like any ASIO driver: the programs into `C:\Program Files\Hovercraft Audio`,
the driver into Windows' list of ASIO drivers, a **Hovercraft Audio** icon on the
desktop and in the Start menu and an entry in Windows' Apps list (to remove
it). The setup asks what Hovercraft Audio plays
through: Windows sound or one of the ASIO drivers on the PC, and, on Windows
sound, whether the computer's microphone goes into the apps (off unless
ticked; the window's **Settings** tab changes it later). In Live,
VirtualDJ or any 64-bit ASIO app, choose the ASIO driver "Hovercraft".

For scripts: `/S [/device="Focusrite USB ASIO"|/device=wasapi] [/inputs|/noinputs]
[/autostart] [/noupdates]` installs without a window ("Start with Windows" is
off unless `/autostart`). `/inputs` turns the computer's microphone into the
apps' inputs on and `/noinputs` turns it off; with neither it is off on a new
install and stays as it was over an install. `/S /update` updates keeping
every choice (the device, Start with Windows, updates) and starts Hovercraft
Audio again only if it was running; `/uninstall /S [/purge]` removes it
(`/purge` also deletes the routes and presets). What was done goes to
`%TEMP%\HovercraftAudioSetup.log` (the TEMP folder of the account that ran it).

`/S` takes away the setup's own window, not Windows' question. Started without
administrator rights, the setup still makes Windows ask "Yes" (User Account
Control) for the part that writes to Program Files, and waits for the answer.
For an install with no question at all, start it as administrator (a command
prompt opened with "Run as administrator", or a deployment tool that runs it
as SYSTEM). Only `/S` means "no window": a switch the setup does not know is
left out without a word, so `/silent` or `/quiet` opens the window.

The setup's exit code says how it went:

| Exit code | What it means |
|---|---|
| 0 | Done. |
| 1 | Failed, or "No" was the answer to Windows' question. The log says why. |
| 2 | Installed, but there is no ASIO driver of the name given in `/device=` on this PC: it plays through Windows sound. |
| 3 | The setup's window was closed before it was done (never with `/S`). |
| 4 | Another Hovercraft Audio setup was running. Nothing was done. |
| 5 | Windows is older than Windows 10 version 1803. Nothing was installed. |
| 6 | A newer version is installed and this setup is the older one. Nothing was changed (with `/S` or `/update`; the window asks instead). |


## Starting it, and while it is off

- **Hovercraft Audio starts from its icon** (desktop or Start menu): the icon opens
  the window, and the window starts Hovercraft Audio (its icon by the clock) when
  it is not running. It stays by the clock until it is quit there. The setup
  does not start it.
- **The ON/OFF switch** at the window's top right, under Update: the top half
  turns Hovercraft Audio on, the bottom half off (it asks first while apps play
  through it); the half that holds is lit.
- **"Start with Windows"** is off by default. It can be turned on or off in the
  menu of the icon by the clock and in the window.
- **While Hovercraft Audio is off**, apps keep "Hovercraft" chosen and play
  straight to the device chosen for it, as if they had opened that device
  themselves (no cables between apps then). An ASIO interface that takes one
  program at a time (most do) plays the first app; the next one plays on
  Windows sound. The window says which apps play straight to the device.
- **Starting Hovercraft Audio** asks those apps to restart: they let go of the
  device and come back through Hovercraft Audio (1-3 s without sound).
- **Quitting it (or a crash)** asks the apps on it to restart: they play
  straight to the device again.

## Updates

Which version is here: it is shown small beside the name at the top of the
window, on the first line of the tip of the icon by the clock, and in every
program's Properties (the driver's too). Apps on the driver are given it as a
number (1.0.0 is 10000).

The window's **Update** button (and the icon by the clock) keeps Hovercraft Audio
up to date. Once a week, and at once after it was updated, the router asks the
owner's Update server whether a newer version is out. When one is, the button
blinks and the icon by the clock says so once. **Update now** downloads the new
setup, checks that its size and SHA-256 fingerprint are exactly the ones the
server gave (only from the Update server's own address), and starts it: Windows
asks "Yes" once, and it installs keeping every cable, preset and setting, then
starts Hovercraft Audio again. Apps on Hovercraft Audio wait for it (a few seconds
without sound) instead of going straight to the device, and get the new driver
when they are started again.

Windows does not ask when Hovercraft Audio itself runs as administrator: it
was started with "Run as administrator", or Windows' User Account Control is
turned off. The update then installs as administrator with no question from
Windows (the Log says so). On such a PC nothing asks again after **Update
now** is pressed, or after `hovercraft_audio_ctl update install`.

**What a look sends, and nothing else:** a random number made for this install,
the app's name (`hovercraft-audio`), `program`, its version and `windows`. No name,
no address is kept. It is on by default; "Look for updates once a week" (in
the setup, the Update panel or the icon's menu) turns it off, and off sends
nothing and forgets the number. A deployment's `/S /noupdates` (run as SYSTEM or by
an administrator) turns it off for every user (`updates-off.txt` in the program
folder) until a user turns it on. `AR_UPDATE_SERVER=off` never asks; the dev
build asks only a server named there (the tests run their own on this computer).

The installed version and the dev build have different names everywhere
("Hovercraft" and "Hovercraft (dev)"), so both can be on one PC.

## Parts

| Part | Where | What it is |
|---|---|---|
| Driver | `src/driver` | A 64-bit ASIO driver (DLL). Gives each app a slot in the router's shared memory and calls the app every cycle. While no router runs, it plays the app straight to the chosen device itself. |
| Router | `src/router` | A background program with an icon by the clock. Owns the real sound device (Windows sound, or any ASIO driver: `asio_device.cpp`) and its clock; moves audio between apps every buffer. Remembers the chosen device in `device.txt`. Looks for updates and installs them (`updater.cpp`, rules in `src/common/update_logic.h`). |
| Setup | `src/setup` | `hovercraft_audio_setup.exe`: one file with every program inside; installs, updates, removes (see Installing). |
| Window | `src/gui` | `hovercraft_audio_gui.exe` (the desktop and Start menu icon): starts the router when it is not running; a cable patchbay like QjackCtl's Graph. Every app is a box with only the channels it has turned on, inputs left, outputs right; drag cables, or choose ports (Ctrl+press, or Ctrl+drag a box around several) and drag one of them or press Connect cables / Disconnect cables; drag the empty space to move the view; Fit to window and Center bring the boxes back into sight; the ON/OFF switch at its top right, under Update, turns Hovercraft Audio on and off; right-drag across cables to choose several; a chosen cable's level; linked cables (one more level for several cables together); a name of your own for any box (double-click it; only the window shows it); undo; presets; the router's CPU, load and lost periods; a Log tab with problems in red and what to do; two looks, dark and light (Windows' own setting until the round button at the top right picks one). |
| Control | `src/tools/ctl.cpp` | `hovercraft_audio_ctl.exe`: asks the running Hovercraft Audio from the command line (see Commands). |
| Tests | `src/tests`, `tests/` | A test host that opens the driver like a music app and checks every sample. |

How one cycle works is written at the top of `src/common/protocol.h`; the
route syntax at the top of `src/common/routes.h`.

## Commands

`hovercraft_audio_ctl <command>` (in the program folder) asks the running
Hovercraft Audio and prints its answer. An answer that begins with `error`
says what was wrong. Exit code 0: done; 2: the answer was an error; 1:
Hovercraft Audio is not running or did not answer; 64: no command was given.

| Command | What it does |
|---|---|
| `status` | What runs now: the device, its rate and buffer, the Settings, the apps and their channels. |
| `devices` | What it can play through: Windows sound and every ASIO driver on the PC. |
| `device wasapi` | Plays through Windows sound. |
| `device asio <name>` | Plays through that ASIO driver (the name as `devices` gives it). |
| `panel` | Opens the settings window of the ASIO driver it plays through. |
| `routes` | The cables, numbered. |
| `add "<route>"` | One more cable, for example `add "VirtualDJ/out/1-2 -> dev/out/1-2 -6"`. |
| `del <n>` | Takes out cable `<n>` (its number in `routes`). |
| `routes set <file>` | Puts the cables of that file (one a line) in place of every cable there is. Piped in works too: `routes set < routes.txt`. |
| `routes default` | Back to the first cables: every app's outputs 1-2 to the device's outputs 1-2, and the device's inputs 1-2 to every app's inputs 1-2. |
| `config frames=128` | The buffer, 16 to 4096 frames; `frames=0` is the device's own. |
| `config rate=48000` | The sample rate; `rate=0` is the device's own. |
| `config capture=0\|1` | The computer's microphone into the apps' inputs, on Windows sound. |
| `config mode=auto\|shared` | Windows sound: `auto` takes the device for Hovercraft Audio alone when the buffer asked for is smaller than Windows shares (other programs are silent on it then; shared when Windows does not give it), `shared` shares it again. The window's Settings send it with the buffer (`config frames=144 mode=auto`). |
| `sounds` | The apps that have sound in Windows now (what `capture add` can take). |
| `capture` | The apps whose own sound is a box. |
| `capture add <program>` | An app's own sound becomes a box (`capture add chrome`). |
| `capture del <program>` | Takes that box away. |
| `log <n>` | The log's lines after line `<n>`. Every line begins with its number, so asking again with the last number seen gives only what is new. `log 0` gives every line it keeps (the last 500). It is not "the last `<n>` lines": `log 50` on a log of 40 lines answers `log none 40`. |
| `autostart` | Says whether "Start with Windows" is on; `autostart on` and `autostart off` set it. |
| `update` | Says what is known about updates; `update check` looks now, `update on` and `update off` turn the weekly look on and off, `update install` downloads and installs a newer version (see Updates). |
| `quit` | Quits Hovercraft Audio: the apps on it play straight to the device. `quit restart` is for the setup: the apps wait up to 15 s for a new Hovercraft Audio to start. |

Several `config` settings can go in one command (`config rate=48000 frames=256`).
They are the window's Settings: they are kept, and the sound restarts for a
moment.

The window and the driver use a few more, of no use by hand: `peaks`, `rates`,
`asked`, `update seen` and `update noticed`.

## Building (no admin, nothing installed)

This works on any PC with 64-bit Windows 10 or 11, from this source alone. In
a PowerShell window opened in this folder:

```powershell
.\dev\fetch.ps1        # compiler, CMake, Ninja, the ASIO SDK and Dear ImGui, into this folder
.\dev\build.ps1        # -> build\bin
.\build\bin\ar_unit_tests.exe
.\tests\run-tests.ps1  # router on a silent test clock + test hosts
```

- **"Running scripts is disabled on this system"**: Windows does not run
  PowerShell scripts until it is told to. Type this first; it holds only for
  that one PowerShell window:
  `Set-ExecutionPolicy -Scope Process Bypass`
- `fetch.ps1` downloads once (about 1.2 GB on the disk when unpacked) with
  Windows' own `curl.exe` and `tar.exe`, and checks every download's SHA-256
  fingerprint. Nothing is installed: deleting this folder removes all of it.
- Run the tests as an ordinary user, not "as administrator": the Update tests
  fail there, because a Hovercraft Audio run as administrator refuses, on
  purpose, to update from a folder a user can write to. The Update tests also
  need Node.js; without it they are left out and the rest runs.
- To try the build in a music app, `.\dev\switch.ps1 on` puts its driver,
  "Hovercraft (dev)", on this PC (Windows asks "Yes" once; see "While in
  development" below).

Two more scripts are the maintainer's release tools. Nobody needs them to
build, test or try the programs:

- `.\dev\package.ps1` builds the release in `build-release\` and the setup in
  `dist\`. It then has Windows Defender look at the setup, and stops on a PC
  where Windows Defender is not there or cannot check the file (another
  antivirus in its place, for example).
- `.\dev\release.ps1` sends a new version out (next section). It needs the
  Update server's folder and a private list, which are not in this source.

## Releasing (maintainers)

`.\dev\release.ps1 -Version x.y.z` builds, tests and makes the setup with its
fingerprint. It starts only when the source that goes into the programs has
no change that is not committed, and writes a stamp beside the setup: the
commit it was built from, when, the setup's SHA-256, and whether the tests
passed. The setups are kept on the Update server (a Cloudflare worker),
not on GitHub. `-Test -NoBuild` offers that very setup only to the
maintainers' test computers (their install numbers, kept as a secret on the
server): try the Update button there. `-Publish -NoBuild` then offers the
same file, and only a file that went through `-Test`, to every installed copy.
Both check the setup first (its stamp: the same file, built with every test
passed; names that must never be in it; Windows Defender), store it, check
the public download, add the line to the server's list and publish the
server. Run again with `-NoBuild` after a step that failed.

## While in development: one switch

Everything the dev build puts on a PC goes on and off with one script:

```powershell
.\dev\switch.ps1 status
.\dev\switch.ps1 off      # back to the PC's normal sound
.\dev\switch.ps1 on
.\dev\switch.ps1 remove   # off, then delete build, tools, downloads, state
```

See the script's header for exactly what it touches.

## Privacy

The program sends only its update check, which can be turned off (see Updates).
Privacy policy: https://hovercraftaudio.com/privacy/

## Security

A security problem is reported in private, not as a public issue. How:
[SECURITY.md](SECURITY.md), in the source
(https://github.com/utpauldas/hovercraft-audio/security/policy).

## Licence

GPLv3, using the GPLv3 option of the Steinberg ASIO SDK. See
[THIRD-PARTY.md](THIRD-PARTY.md).

ASIO is a registered trademark of Steinberg Media Technologies GmbH.
