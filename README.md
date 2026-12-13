<div align="center">

<img src="packaging/icons/sonero-128.png" width="96" alt="Sonero">

# Sonero


Per-application mixing, routing, equalization and device control — for *any*
sound hardware you own, built directly on PipeWire.
No PulseAudio shims, no Wine, no vendor lock-in.

<sub>SteelSeries Sonar was the inspiration. Sonero is not a clone of it:
it is not tied to one brand's headset, and it works with every output PipeWire
can see.</sub>

[![CI](https://github.com/Tatsu21/sonero/actions/workflows/ci.yml/badge.svg)](https://github.com/Tatsu21/sonero/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)
![Qt6](https://img.shields.io/badge/Qt-6-41CD52.svg)
![PipeWire](https://img.shields.io/badge/PipeWire-0.3%2B-1A1A1A.svg)
![Built with AI assistance](https://img.shields.io/badge/built%20with-AI%20assistance-8A63D2.svg)

<img src="docs/images/mixer.png" alt="Sonero mixer" width="900">

</div>

---

## What it does

Sonero creates a set of **virtual sound cards** on PipeWire and lets you send each
application to whichever one you like. Your game, your Discord call, your music and
your browser then get their own volume, their own equalizer and their own output
device — live, without restarting anything.

Where a vendor tool stops at that vendor's headset, Sonero treats **every output as a
first-class device**: USB interfaces, Bluetooth headphones, HDMI, S/PDIF and onboard
analog outputs are all detected, badged and routable the same way, each with its own
transmission format — sample rate and bit depth for wired devices, codec for
Bluetooth — and battery wherever the hardware reports one. Two channels can even play
to two different devices at once.

The processing is Sonero's own, which is why it is not tied to anyone's hardware: each
channel runs an equalizer, a harmonic bass stage and a limiter inside a node this
application owns. And the interface is yours to repaint — a theme is a small JSON file,
and the built-in one is compiled in, so nothing you write can leave the app unusable.

|  | Feature |
|---|---|
| 🎚️ | **Six output channels** — Master (System), Game, Chat, Media, Browser, Aux. Volume, mute, solo, balance and live VU meters per channel. |
| 🧲 | **Drag-and-drop app routing** — every playing app shows up as a chip; drop it on a channel and it moves there without a gap in playback. The choice is remembered by application name, so it is put back the next time the app starts. |
| 🎛️ | **Equalizer per channel** in 10, 15 or 31 bands, with 24 built-in presets (music, gaming, voice, movie) plus save / import / export of your own. |
| 🧠 | **Harmonic bass synthesis, per channel** — a small driver cannot move enough air to reproduce 40 Hz, and boosting 40 Hz only spends excursion distorting everything else. Sonero synthesises the *harmonics* of the bass instead, in the range the driver does reproduce, and your hearing supplies the fundamental that is not there. Crossover, level, how many orders and the even/odd balance are all yours, with an option to replace the lows rather than add to them. |
| 🔊 | **Per-channel gain, set automatically on request** — it holds the highest gain (up to +6 dB) that keeps the channel's real output clear of full scale: quiet material climbs, a peak that overshoots is taken back by exactly what it overshot. Slow up, immediate down, so nothing breathes. |
| 🎥 | **Streaming mix for OBS** — a `Sonero Stream` input source with an independent send level per channel, so your viewers hear a different balance than you do. |
| 🎤 | **A microphone chain, not just a level** — the `Sonero Microphone` source your apps select runs a full voice chain: high-pass, learned noise suppression (RNNoise), gate, de-esser, 10-band voice equalizer, compressor and a brick-wall limiter, with presets for podcasting, streaming and meetings and a control for every stage. Choose which microphone feeds it and switch from the page or the tray; a device you unplug is picked up again when it returns. Every application recording from Sonero hears the processed voice, and "hear myself" lets you hear it too. On speakers, echo cancellation takes whatever the desktop plays back out of the microphone. |
| 🎧 | **Any output device** — USB, Bluetooth, HDMI, S/PDIF and analog, each detected and badged automatically, each with its own output selection per channel. |
| 💿 | **Per-device transmission format** — sample rate and bit depth up to 24-bit / 96 kHz, written as a per-device WirePlumber drop-in, so changing one device never disturbs the others. |
| 📶 | **Bluetooth done properly** — automatic switch to the best A2DP codec the headset offers, ranked from LDAC (untested — see below) and aptX down to SBC, plus battery level through BlueZ. |
| 🔋 | **Battery, without a list of blessed products** — read from the kernel's own `power_supply` class, which covers any device whose driver reports a level, plus BlueZ for Bluetooth. A vendor protocol is one more source behind the same interface, not the feature itself; SteelSeries base stations use that path because they report battery no other way. |
| 🎨 | **Themes you can write** — thirteen colours and a font in a JSON file, with the shades in between derived from them, so a coherent interface costs thirteen decisions rather than thirty-six. An optional style-sheet block covers what colours cannot say. The built-in theme is compiled into the binary and is only ever applied *over*, so there is always a way back. Import, export and switch from the Profiles page. |
| 💾 | **Everything persists** — first launch gives you sane defaults; every change you make is remembered for the next session. |
| 🖥️ | **A real desktop app** — tray icon, desktop notifications, autostart at login and background operation so your channels stay alive when the window is closed. The tray menu shows the battery of every connected device and opens a compact volume window for the channels. |
| 🪟 | **Windows too** — the same app on Windows 10 and 11, with no driver to install. It works on each application's own Windows session instead of virtual devices; see [Windows](#windows) for what that changes. |

<div align="center">
<img src="docs/images/microphone.png" alt="The microphone page: input levels, the voice equalizer and noise suppression" width="860">
</div>

<div align="center">
<img src="docs/images/profiles.png" alt="The Profiles page: the theme picker, with import and export" width="860">
<br><sub>Themes are files. Import one, pick it, and the whole interface follows — including
the parts that are painted rather than styled, like the equalizer curve and the meters.</sub>
</div>

<details>
<summary><b>Not there yet</b></summary>

Nothing in the app pretends to work. What is missing or unproven:

- **Configuration profiles** — the Profiles page holds themes today. Saving a whole audio
  setup (mixer, routing, equalizers) as a named profile to switch between is not
  implemented.
- **SteelSeries hardware EQ** — the dock accepts the HID writes and nothing audible changes.
  Unsolved, so the app does not offer it; the SteelSeries card shows battery only. Use the
  per-channel equalizer instead, which runs in software and works with any headset.
- **LDAC** — ranked first by the codec picker, but never run on real hardware (see
  [Tested hardware](#tested-hardware)).
- **Noise suppression on Windows** — the Windows build carries no RNNoise yet, so that one
  stage of the microphone chain reports itself unavailable there.

</details>

---

## Why this exists

I built Sonero for two reasons, and neither of them is money.

The first is that I wanted to **learn**. Building it meant working with PipeWire's
module system, biquad filters, Qt6, USB HID and Debian packaging — things I had read
about but never actually used.

The second is that I wanted **to use it**. This is the tool I run on my own machine
every day; every feature exists because something annoyed me first. That is also why
there is no telemetry, no account, no "pro" tier and nothing that phones home — the
app opens a single local socket so a second launch reuses the running window, and
that is the whole of its networking unless you switch on the update check, which is off
by default.

It is not a commercial product and it is not trying to become one. It is a personal
project, released openly in the hope that it is **useful to someone else too** — if
you have a headset, a Linux desktop and the same frustration, take it, change it, or
tell me what broke. Bug reports and pull requests are welcome; just keep in mind it
is built in spare time, by one person, and it will move at that pace.

---

## Install

Download from the **[Releases page](https://github.com/Tatsu21/sonero/releases)** — every
release carries all of the packages below. Pushes to `main` also refresh a `dev`
prerelease there if you would rather run what is being worked on; it is rebuilt from
whatever the branch holds and is not a release.

<details>
<summary>Debian, Ubuntu, Linux Mint (`.deb`)</summary>

The best experience: apt pulls in Qt for you, and the package installs the udev rule
that grants SteelSeries HID access, so headset battery works with no extra steps.

```sh
sudo apt install ./sonero_<version>-ubuntu2404_amd64.deb
```

| File | For |
|---|---|
| `sonero_<version>-ubuntu2204_amd64.deb` | Ubuntu 22.04, Linux Mint 21.x |
| `sonero_<version>-ubuntu2404_amd64.deb` | Ubuntu 24.04, Linux Mint 22.x |
| `sonero_<version>-ubuntu2604_amd64.deb` | Ubuntu 26.04, Linux Mint 23.x |
| `sonero_<version>-debian13_amd64.deb` | Debian 13 (trixie) |

> A `.deb` links against the distribution's own Qt, so one built on Ubuntu 24.04 will
> not install on Mint 21. Build for another target with
> `./packaging/deb/build-deb-docker.sh ubuntu:22.04` — see [docs/INSTALL.md](docs/INSTALL.md).

</details>


<details>
<summary>Arch, Manjaro, EndeavourOS (yay, .AppImage)</summary>

```sh
git clone https://github.com/Tatsu21/sonero.git
yay -B sonero/packaging/aur/sonero
```

`yay -B` builds a `PKGBUILD` straight from a directory: it fetches the release
tarball, pulls in the build dependencies, compiles against *your* Qt and PipeWire,
runs the test suite, and hands the result to pacman. What you get is an ordinary
package — `pacman -Qi sonero`, `pacman -R sonero` — including the udev rule that
makes SteelSeries headset battery work.

| Directory | Builds |
|---|---|
| `packaging/aur/sonero` | the newest release |
| `packaging/aur/sonero-git` | `main` as it stands |

Without an AUR helper, the same thing: `makepkg -si -D packaging/aur/sonero`.
To update, `git pull` and run the command again.

> **Why not `yay -S sonero`?** Because it is not on the AUR yet — registrations
> there are closed at the time of writing, so it cannot be uploaded. The
> `PKGBUILD`s are finished and CI builds them on every push; the day registrations
> reopen, publishing is one approved release away. See
> [packaging/aur/README.md](packaging/aur/README.md).

</details>



<details>
<summary>openSUSE, Fedora (the openSUSE Build Service)</summary>

Every green push to `main` also rebuilds the package on the
[openSUSE Build Service](https://build.opensuse.org/package/show/home:Tatsu21/Sonero)
(`home:Tatsu21/Sonero`), which produces native packages from the recipes in
[`packaging/obs/`](packaging/obs/). These follow `main`, not releases — the version
reads like `0.1.6+git12.abc1234`. Add the repository for your distribution from that page
if you would rather have your package manager handle updates; otherwise use the
AppImage below.

</details>

<details>
<summary>Snap</summary>

[`snap/snapcraft.yaml`](snap/snapcraft.yaml) builds a classic-confinement snap, and CI
builds it on every push. It is **not in the Snap Store yet**: a mixer has to see every
other application's streams, which strict confinement does not allow, and classic
confinement waits on the store's approval. Until then, the `.snap` from a CI run
installs with `sudo snap install --classic --dangerous sonero_*.snap`.

</details>

<details>
<summary>Anything else — the AppImage</summary>

One portable file that carries its own Qt. Nothing is written outside your home
directory unless you explicitly approve it.

```sh
chmod +x Sonero-*-x86_64.AppImage
./Sonero-*-x86_64.AppImage
```

| File | For |
|---|---|
| `Sonero-<version>-x86_64.AppImage` | **take this one** — built on the oldest glibc, so it runs almost anywhere |
| `Sonero-<version>-arch-x86_64.AppImage` | Arch, if you would rather not build — otherwise the package above |
| `Sonero-<version>-fedora-x86_64.AppImage` | Fedora, or a distribution at least as new |

The last two exist because CI builds on those distributions to catch bundling
regressions; they link a newer glibc and offer nothing the portable one does not.

It needs FUSE 2 (`libfuse2` / `fuse2`), or run it with `--appimage-extract-and-run`.

**On first run it adds itself to your application menu — and deletes the AppImage it
replaces.** Updating means downloading a new file, so without that every version you
ever ran would pile up in `~/Downloads`. It only ever removes a bundle a previous run
recorded, never a file it went looking for, and never the one you just started. If you
keep two versions side by side on purpose, running one deletes the other.

Or build one yourself:

```sh
./packaging/appimage/build-appimage.sh dist
```

</details>


### Staying up to date

**Settings → Updates** has a switch — off until you turn it on — that asks GitHub
once a day whether a newer release exists, and tells you when there is one. Nothing
is ever installed behind your back, and what the button does depends on how you
installed Sonero:

| Installed as | What Sonero does |
|---|---|
| `.deb` | Downloads the package built for your release, checks it against the SHA-256 GitHub published for it, and has `apt-get` install it through `pkexec` — your desktop asks for your password — then restarts. |
| AppImage | Downloads the new bundle next to the current one, checks it the same way, and restarts into it when you say so. The old bundle removes itself on the new one's first run. |
| pacman | Shows `yay -Syu sonero`. It writes nothing — those files belong to pacman. |
| Snap | Nothing to do: snapd refreshes on its own. It shows `sudo snap refresh sonero` for the impatient. |
| Any other package, or a build tree | Tells you, and links the release page. |
| Windows | Tells you, and links the release page; the new `.msi` replaces the old one. |

The check sends no identity and no telemetry — it is one HTTPS request to
`api.github.com`. See [SECURITY.md](SECURITY.md#the-update-check) for what is and is
not trusted.

### Or build from source

See [Building](#building) below — the recommended route on Fedora and anywhere
else without a package, where compiling against the system Qt is quick and leaves
you with a small binary that follows your distribution's own Qt updates instead of
freezing a copy of them. On Arch the `PKGBUILD` above does exactly this for you.

### Windows

Sonero also runs on Windows 10 and 11, with no driver to install. Download
`Sonero-<version>-windows-x64.msi` from the
[Releases page](https://github.com/Tatsu21/sonero/releases) (or the portable `.zip`).

**On Windows there are no virtual channels.** On Linux every channel is a virtual
output that applications play into and Sonero processes. Windows offers no such
device without a driver of its own, so Sonero creates none: it works **directly on
the output signal**, through WASAPI and the Windows audio session API. Each app keeps
playing to its real output device, and a channel is simply the group of apps you put
in it — Sonero controls their own Windows volume, mute and balance, and reads their
level straight from the stream. Nothing new appears in Windows' sound settings, and
there is no "Sonero" device to pick in your apps.

That is why a few things work differently:

| | On Windows |
|---|---|
| Channels, app routing, volume, mute, solo, balance, meters | No virtual channel in between: every app keeps playing straight to its output, and its channel drives the app's own Windows volume. Gain stops at 0 dB, since nothing is amplified on the way. |
| A channel's output device | Moves the channel's apps to that device, as Windows' own per-app output setting does. |
| Equalizer, harmonic bass, limiter | Optional, because processing a signal means taking it off its direct path. Needs Windows 11 and a **processing device** (Devices page): a silent output — an unused HDMI or S/PDIF jack, or a virtual cable. Apps are moved there, captured one by one, run through their channel's chain and played on the channel's output. Off by default. |
| Microphone chain | The full chain on the real input, played to the output you pick under **Send to** — there is no virtual "Sonero Microphone". For apps to record it, send it into a virtual cable (VB-CABLE, for example) and select the cable's recording end in the app. |
| Not available | Echo cancellation, the OBS stream mix, transmission format, Bluetooth codecs, battery levels, and — in the released build, which carries no RNNoise — the microphone's noise suppression. |

Windows remembers an app's volume and output per executable. Sonero puts both back
when it exits, and an app that was not running then is fixed the next time Sonero
sees it; **Devices → Processing device → Put every application back** resets all
outputs at once.


<details>
<summary>Build it from a *x64 Native Tools* prompt (Visual Studio 2022 or later with C++, and
Qt 6 for `msvc2022_64`):</summary>

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:\Qt\6.8.3\msvc2022_64
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix dist\Sonero
```

`dist\Sonero\bin\Sonero.exe` is then self-contained: the install step copies the Qt
and Visual C++ runtime it needs next to it.

For an installer, add the WiX Toolset once and run CPack from the build folder:

```bat
dotnet tool install --global wix --version 5.0.2
wix extension add -g WixToolset.UI.wixext/5.0.2
cd build && cpack -G WIX
```

That gives `Sonero-<version>-windows-x64.msi`: it installs into Program Files with a
Start menu entry, shows in *Apps & features*, and a newer .msi replaces an older one.
CI builds both on every push and attaches them to every release.

</details>

---

## Requirements

| | Minimum | Notes |
|---|---|---|
| **PipeWire** | 0.3 | Plus WirePlumber as the session manager. Already running on every current desktop. |
| **Qt** | 6.2 | Widgets, D-Bus and Network modules. |
| **RNNoise** | 0.2 | Optional, and only for the microphone's noise suppression. Packaged on Arch; built by `packaging/build-rnnoise.sh` everywhere else. Without it that one stage reports itself unavailable. |
| **CPU** | x86-64 | Nothing exotic. Per channel: 31 biquads a side, plus the bass stage's eight and a limiter — a few microseconds a block. |
| **Windows** | 10 | Instead of PipeWire and the rest. The optional equalizer path needs Windows 11, for per-process audio capture. |

PipeWire is a *recommended*, not a hard, dependency of the `.deb` — installing Sonero
will never drag in an audio server you did not ask for.

---

## Device support

If PipeWire can see it, Sonero can route to it. Detection is automatic; the extras
depend on what the hardware exposes.

| Device class | Routing | Format control | Battery |
|---|---|---|---|
| USB headsets, DACs and interfaces | ✅ | rate + bit depth | ✅ wherever the kernel reports one |
| Bluetooth headphones and speakers | ✅ | codec selection | ✅ via BlueZ |
| SteelSeries wireless (Arctis Nova Pro & relatives) | ✅ | rate + bit depth | ✅ vendor HID, since it reports no other way |
| HDMI / DisplayPort outputs | ✅ | rate + bit depth | — |
| S/PDIF and optical | ✅ | rate + bit depth | — |
| Onboard analog | ✅ | rate + bit depth | — |

No device is privileged over another, and each channel picks its own output — send
Chat to your headset while Media keeps playing on the speakers.

<div align="center">
<img src="docs/images/devices.png" alt="The Devices page: every detected output with its type badge, format and battery" width="860">
</div>

Battery is read from `/sys/class/power_supply`, which is where the kernel publishes a
charge level for any HID device whose driver knows one. Nothing vendor-specific is
involved and no product list exists. Devices behind a receiver are handled too: for
those the USB descriptors describe the dongle rather than the headset, so the power
supply's own model name is matched as well.

Two honest caveats about format control: a rate is only honoured up to what the
hardware advertises (ask a 48 kHz headset for 96 kHz and ALSA clamps it back), and
because ALSA fixes the format when the PCM is opened, a change lands the next time
WirePlumber loads its config — Sonero will not restart it behind your back, since
that would drop every Bluetooth link.

### Tested hardware

The headsets I have on hand, and therefore the ones Sonero has been tested against:

| Device | Connection | Notes |
|---|---|---|
| **SteelSeries Arctis Nova Pro Wireless** | USB base station | Battery is read directly from the dock over USB HID. |
| **Sennheiser MOMENTUM 4 Wireless** | Bluetooth, and wired over USB | |
| **Sony WH-CH720N** | Bluetooth | |

Nothing else is excluded — detection is generic, so any output PipeWire exposes should
work the same way. These three are simply the ones I can vouch for.

**LDAC is untested.** The codec picker ranks whatever A2DP profiles BlueZ reports and
puts LDAC at the top of that ranking, but none of the headsets above offers it, so that
path has never run on real hardware. Note also that which codecs you are offered at all
depends on how your distribution built PipeWire: SBC is always there, while AAC, aptX,
aptX HD and LDAC appear only when the matching encoder libraries were compiled in.

### Adding your own headset — without reading the code

Most wireless headsets need nothing: if the kernel reports a charge level for yours, the
generic path above already finds it. This section is for the ones that report battery
*only* over a vendor HID protocol of their own, which differs per model — the Arctis
Nova Pro Wireless is the implemented example. Everything else still plays audio normally
either way; it is only the percentage that can be model-specific.

If you want yours supported and you do not write C++, you do not have to.
[`hid/SKILL.md`](hid/SKILL.md) is a written procedure meant to be handed to an **AI
assistant** — Claude Code, or any model that can read a repository — so it can do the
work for you: identifying the device, granting it access, sourcing the protocol from an
existing implementation, writing a new device class beside the existing one, and proving
the result is real instead of merely plausible. In Claude Code it is registered as a
skill, so `/add-hid-headset` starts it.

It deliberately stops at battery level. Sonero once wrote an equalizer to the Arctis's
onboard DSP — the device accepted the write and nothing audible changed, and that is
unsolved — so the procedure tells an assistant not to attempt onboard EQ,
sidetone or ANC for a new model. There is no working example to copy, and no way to tell
a correct implementation from a broken one.

Your part is the half no assistant can do: plug the headset in, turn it off and on when
asked, and say whether the number it produces matches what your headset really reports.
If it works, send a pull request. See [docs/INSTALL.md](docs/INSTALL.md) for the same
thing at more length.

---

## Building

Sonero is a plain CMake project. Install the dependencies for your distribution, then
run the same three commands everywhere.

#### Debian · Ubuntu · Mint

```sh
sudo apt install build-essential cmake ninja-build pkg-config dpkg-dev \
    qt6-base-dev qt6-base-dev-tools qt6-wayland qt6-wayland-dev \
    libpipewire-0.3-dev libgl-dev libegl-dev
```

`libgl-dev` and `libegl-dev` matter: Qt6's CMake config needs them, and
`--no-install-recommends` will otherwise skip them. `libspdlog-dev` is optional.

**Noise suppression needs RNNoise, and Debian and Ubuntu do not package it** (it is
in Debian sid and forky, not in trixie; Ubuntu has none). Without it the microphone's
noise suppression reports itself unavailable and the audio passes through untouched.
To build it:

```sh
sudo apt install autoconf automake libtool
./packaging/build-rnnoise.sh
```

It installs a static library under `/usr/local`, so nothing links against a shared
library the distribution cannot supply. CI runs the same script.

#### Arch · Manjaro · EndeavourOS

```sh
sudo pacman -S --needed base-devel cmake ninja qt6-base qt6-wayland pipewire rnnoise
```

Arch ships headers in the main packages, so there is no `-dev` split — `pipewire`
already provides `libpipewire-0.3.pc`. Add `spdlog` for richer logs.

Arch is the one distribution that packages RNNoise, so `rnnoise` above is all the
microphone's noise suppression needs — everywhere else it has to be built, see the
Debian section.

To build a package instead of a loose binary, the `PKGBUILD` that does all of this
is in [packaging/aur/sonero/](packaging/aur/sonero/): `makepkg -si` there, or
`yay -B packaging/aur/sonero`.

#### Fedora · RHEL · Nobara

```sh
sudo dnf install gcc-c++ cmake ninja-build pkgconf-pkg-config \
    qt6-qtbase-devel qt6-qtwayland-devel pipewire-devel
```

`qt6-qtbase-devel` pulls in the Mesa GL/EGL development packages Qt6 needs.
Add `spdlog-devel` for richer logs.

Fedora packages no RNNoise in any release, so the microphone's noise suppression
needs `sudo dnf install autoconf automake libtool` and then
`./packaging/build-rnnoise.sh`, exactly as on Debian.

#### openSUSE Tumbleweed · Leap

```sh
sudo zypper install gcc-c++ cmake ninja pkgconf-pkg-config \
    qt6-base-devel qt6-wayland-devel pipewire-devel
```

#### Then, on any of them

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/Sonero
```

Run the test suite (seventeen QtTest suites, no audio hardware required — the
backend suite is the PipeWire one on Linux and the WASAPI one on Windows):

```sh
ctest --test-dir build --output-on-failure
```

<details>
<summary><b>Installing system-wide from source</b></summary>

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build --parallel
sudo cmake --install build
```

This places the binary, desktop entry, icons and the SteelSeries udev rule under
`/usr`. If you install to `/usr/local` instead, udev may not read the rule from
there — install it from **Settings → System integration** inside the app, which shows
you the exact commands before running them.

</details>

<details>
<summary><b>Build options</b></summary>

| Option | Default | Effect |
|---|---|---|
| `SONAR_USE_RNNOISE` | `ON` | Use RNNoise for the microphone's noise suppression when it is found. Without it the stage reports itself unavailable. |
| `SONAR_USE_SPDLOG` | `ON` | Log through spdlog when it is installed. Packaged builds set `OFF`: spdlog's Debian package name encodes both its own and libfmt's ABI version, which exists on no other distribution. The built-in logger costs nothing. |
| `BUILD_TESTING` | `ON` | Build the QtTest suites. |
| `CMAKE_BUILD_TYPE` | `RelWithDebInfo` | Set explicitly for release builds. |

**Where the version comes from.** The number is the latest `git tag` that looks like
`x.y.z` (a leading `v` is fine), so cutting a release is one tag and not a tag plus an
edit somewhere. A build with no readable tag — a source tarball, a clone without tags —
falls back to `SONERO_FALLBACK_VERSION` in `CMakeLists.txt` and says so loudly in the
configure output. That fallback is a cache variable, so a packager building a tarball can
pass the version the package is named after: `-DSONERO_FALLBACK_VERSION=0.1.3`, which is
what the `PKGBUILD` does. The app shows the exact commit too: **Settings → About** reads
`0.1.6 (main@1a2b3c)`, or the tag alone on a release build.

</details>

> **A note on CI coverage:** the pipeline builds and tests on Ubuntu 22.04, 24.04 and 26.04,
> Debian 13, in Arch and Fedora containers — rolling distributions carry the newest
> toolchains, so they break a build long before an LTS runner notices — and on Windows
> with MSVC. It also builds the pacman package with `makepkg`, since that one is compiled
> on the user's machine rather than shipped, and the snap. After a green push to `main` it
> asks the openSUSE Build Service to rebuild, which is where the openSUSE and Fedora
> recipes are exercised; the `zypper` list above is not built by CI itself, so open an
> issue if a package name drifts.

---

## Hardware features that need permission

Two optional capabilities touch system files. Open **Settings → System integration**:
each row shows its state, and clicking *Set up…* prints the exact commands before your
desktop asks for a password. Nothing runs if you cancel.

- **SteelSeries headset access** — installs a udev rule granting your user access to
  SteelSeries HID devices only, so battery level can be read from `/dev/hidraw*`.
- **Bluetooth battery reporting** — BlueZ only exposes battery level with its
  experimental interfaces on; the fix adds a systemd drop-in rather than editing your
  distribution's own unit.

Both are reversible by deleting a single file. Details in [docs/INSTALL.md](docs/INSTALL.md).

---

## Where your settings live

```
~/.config/Sonero/Sonero/settings.json   mixer, EQ, harmonic bass, routing, microphone, preferences
~/.config/Sonero/Sonero/presets/        saved equalizer presets
~/.config/Sonero/Sonero/themes/         imported themes (*.json)
```

On Windows the same files live under `%LOCALAPPDATA%\Sonero\Sonero\`.

Two things are written outside that directory, both on Linux: a transmission format you
pick becomes a per-device drop-in under `~/.config/wireplumber/wireplumber.conf.d/`, and
autostart is `~/.config/autostart/Sonero.desktop` (on Windows, a value under the user's
`Run` key).

The update check keeps its switch and the time of the last check in the same file,
under `updates`. Removing that section turns it back off.

Delete that directory to return to factory defaults.

---

## Architecture

Sonero keeps the audio engine free of Qt, so it can be tested headlessly and reused.

```
sonero/
├── app/       Composition root: main, Application, single-instance guard, autostart,
│              system integration checks, the update check
├── ui/        Qt6 Widgets — pages (Dashboard, Mixer, Channels, Microphone, Devices,
│   │           Profiles, Settings), the theme engine, notifications and the
│   │           tray's compact volume window
│   └── widgets/   ChannelStrip, AppChip, EqCurve, VuMeter, FlowLayout
├── audio/     Backend interfaces + PipeWireManager, the per-channel node pairs
│   │          (ChannelProcessor), the microphone node (MicProcessor), Mixer,
│   │          device formats
│   └── win/   The Windows backend: WASAPI, audio sessions, per-process capture
├── dsp/       The channel chain (equalizer, harmonic bass, limiter, AutoGain) and the
│              microphone chain (noise suppression, gate, de-esser, compressor…)
├── hid/       Battery sources — the kernel's power_supply class, and a vendor
│              HID protocol behind the same interface
├── core/      Logging, version string, a std::format stand-in for older toolchains
├── config/    Debounced JSON settings store
├── themes/    Example themes and the format they are written in
├── packaging/ .deb, AppImage, AUR, openSUSE Build Service, Windows resources,
│              icons, udev rules, CI helper scripts
├── snap/      The snapcraft recipe
├── docs/      Install guide, app-routing walkthrough, and the project website
└── tests/     QtTest suites
```

**How the audio path works.** Every output channel is a pair of native PipeWire nodes
that Sonero owns: an `Audio/Sink` applications play into, and an output stream feeding
the device you picked. Between them runs one chain —

```
trim → 31-band equalizer → harmonic bass → brick-wall limiter → fader
```

— which is why the bass stage can exist at all. It synthesises frequencies that were
not in the input, and no arrangement of the daemon's builtin biquads can do that, since
a filter graph is linear by construction. A `module-loopback` taps the same sink at its
own send level to feed the `Sonero Stream` source OBS records. Applications move between
channels by rewriting their `target.object` metadata, which PipeWire applies without
interrupting playback. A channel's node pair only runs while something is linked into its
sink, so an idle channel costs nothing. The whole path from a new application appearing to
it playing through a channel is walked through in
[docs/APP_ROUTING.md](docs/APP_ROUTING.md).

The order in that chain is not a preference. The equalizer comes first because the bass
stage's crossover should see the signal as it will be heard. The limiter follows the
bass because it is the only thing between what those two produce and a driver. The fader
is last, so pulling a channel down never changes what the limiter was protecting
against — a channel at 10% is the same sound, quieter, rather than a differently
limited one. Ahead of the filters the signal is attenuated by exactly what the curve
boosts, so a raised band cannot clip on the way out.

<div align="center">
<img src="docs/images/channels.png" alt="Per-channel equalizer" width="820">
</div>

---

## Development

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

- `SONAR_PAGE=<n>` opens the app straight on a page, so a UI change can be checked
  without clicking through to it.
- `./build/hidprobe` dumps the SteelSeries base-station HID conversation.
- The project targets GCC 11 and up. `core/Format` exists precisely because
  `std::format` is not available there, and packaged builds must run on distributions
  whose libstdc++ predates it.

---

## How this was built

I wrote Sonero with **AI assistance** — Anthropic's Claude, used as a pair programmer
through Claude Code. A large share of the C++ was drafted in that conversation:
PipeWire module wiring, the biquad equalizer and auto-gain, the Qt widgets, the
packaging scripts and the test suites.

What the AI did not do is decide anything on its own. Every feature started as
something I asked for, every change was read before it was kept, and the parts that
matter — gain staging, EQ headroom, the SteelSeries HID protocol, Bluetooth codec
behaviour — were checked against real hardware and real recordings rather than
against a model's confidence. Several early versions of the auto-gain and the
equalizer were wrong in ways only listening could reveal, and they were rewritten
until they were not. Learning to tell those two situations apart was a good part of
the point.

I am saying this openly because the project is open: you should know how it was made.
The code is the same code either way — read it, test it, and judge it on its own
terms.

---

## License

[MIT](LICENSE) — do what you like with it, including commercially; just keep the
copyright notice. Copyright © 2026 Luci ([@Tatsu21](https://github.com/Tatsu21)).

### Third-party components

| Component | License | How it is used |
|---|---|---|
| [Qt 6](https://www.qt.io/) | LGPL-3.0 | Dynamically linked. The AppImage ships Qt's shared libraries unmodified, which LGPL-3.0 permits; the `.deb` uses your distribution's Qt. |
| [PipeWire](https://pipewire.org/) | MIT | Dynamically linked, never bundled — Sonero always talks to the PipeWire already running on your system. |
| [spdlog](https://github.com/gabime/spdlog) | MIT | Optional at build time. Packaged builds leave it out and use the built-in logger. |

Icons and artwork under `packaging/icons/` are original work and fall under the same
MIT license as the rest of the project.

### On the name

SteelSeries Sonar showed what a per-application mixer should feel like, and Sonero
takes that idea further: no vendor requirement, every PipeWire device treated equally,
and the whole audio path open to read. Sonero shares no code with it and is not
affiliated with, endorsed by, or derived from SteelSeries; "Sonar" is a trademark of
its respective owner, named here only to credit the inspiration.

