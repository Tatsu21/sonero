# How an application gets a channel

This walks through what happens between an application starting to play and its
audio coming out of a Sonero channel: how the channels are built, how a new stream
is noticed, how it is moved, and how the choice survives a restart. It describes
the Linux (PipeWire) backend; [Windows](#on-windows) works differently and is
summarised at the end.

Everything here lives in [`audio/PipeWireManager.cpp`](../audio/PipeWireManager.cpp),
[`audio/ChannelProcessor.cpp`](../audio/ChannelProcessor.cpp) and
[`ui/MixerPage.cpp`](../ui/MixerPage.cpp).

## Contents

1. [The channels](#the-channels)
2. [Start-up: building the graph](#start-up-building-the-graph)
3. [Noticing a new application](#noticing-a-new-application)
4. [Moving it to a channel](#moving-it-to-a-channel)
5. [Remembering the choice](#remembering-the-choice)
6. [Where a channel's output goes](#where-a-channels-output-goes)
7. [Checking it by hand](#checking-it-by-hand)
8. [Troubleshooting](#troubleshooting)
9. [On Windows](#on-windows)

## The channels

[`audio/Channel.h`](../audio/Channel.h) defines seven channel ids. Six are outputs
that applications play into; the seventh is the microphone, which is a source and
is never a routing target.

| Channel | PipeWire node | Kind |
|---|---|---|
| System | `sonero_system` | output — where an application without a saved channel goes |
| Game | `sonero_game` | output |
| Chat | `sonero_chat` | output |
| Media | `sonero_media` | output |
| Browser | `sonero_browser` | output |
| Aux | `sonero_aux` | output |
| Microphone | `sonero_microphone` | source — the processed voice apps record from |

Node names come from `PipeWireManager::nodeNameFor()`: `sonero_` plus the lower-cased
channel name. The `sonero_` prefix is how Sonero recognises its own nodes everywhere
else in the code, so it never mistakes one of them for an application or a device.

## Start-up: building the graph

`PipeWireManager::initialize()` starts a `pw_thread_loop`, connects to the PipeWire
daemon and waits for a round trip. If no daemon answers, the backend reports itself
unavailable and the UI says so; nothing else in this document happens.

`setupGraph()` then:

1. **Listens to the registry.** Every object in the graph — nodes, links, metadata —
   is announced to `onGlobal()` and withdrawn through `onGlobalRemove()`.
2. **Enumerates before creating anything.** Two round trips let the registry deliver
   what already exists, which binds the `default` metadata store and learns the real
   default output *before* Sonero's own sinks appear.
3. **Creates the channels** (`createVirtualSinks()`):
   - Each output channel is a `ChannelProcessor`: a pair of native PipeWire streams
     owned by the process. `sonero_<channel>` is an `Audio/Sink` applications play
     into; `sonero_<channel>.out` is a passive playback stream that feeds the real
     device. Between them runs `dsp::ChannelChain` —
     `trim → equalizer → harmonic bass → limiter → fader`. No `module-filter-chain`
     is involved: the bass stage creates frequencies that were not in the input, and
     a linear filter graph cannot do that.
   - The microphone is a `MicProcessor`: it captures the real input, runs the voice
     chain, and exposes `sonero_microphone` as an `Audio/Source`.
   - A null sink, `Sonero Stream`, with one `module-loopback` send per output channel
     and one more loopback that presents the mix as a source for OBS. These loopback
     modules are the only modules Sonero loads.

The log reports both steps:

```
PipeWire: connected to 'pipewire-0' (version 1.4.x, user@host)
PipeWire: 6 output channels up, each with its own DSP chain
PipeWire: stream mix up (7 loopback modules)
```

A channel's node pair is paused until something is linked into its sink
(`updateChannelActivityLocked()`), so an idle channel costs no CPU and does not keep
its output device awake.

### Keeping the system default real

Because the channels are ordinary `Audio/Sink`s, a desktop's sound settings may offer
them as the default output. `onMetaProperty()` watches `default.audio.sink` and
`default.configured.audio.sink` in the `default` metadata: if one of them becomes a
`sonero_*` node, Sonero puts the last real device back (or clears the choice and lets
WirePlumber pick one). Otherwise every unrouted application would play into a Sonero
channel, and a saved `sonero_*` default would come back at every login.

## Noticing a new application

When an application opens a playback stream, PipeWire creates a node with
`media.class = "Stream/Output/Audio"`. `onGlobal()` sees it and:

- ignores it if its `node.name` starts with `sonero_` — those are Sonero's own
  `.out` streams, which are tracked separately so their output can be retargeted;
- otherwise records it in `apps_`, keyed by the node id, under a display name taken
  from `application.name`, falling back to `media.name`, then `node.name`, then
  `Stream <id>`;
- bumps `revision_`.

`applications()` returns a snapshot of `apps_`, each entry with the channel it was
assigned to, or none while it still plays straight to a device. When the stream goes away,
`onGlobalRemove()` drops both the application and its assignment and bumps the
revision again.

The UI never subscribes to anything. `MixerPage` polls on its meter timer, compares
`revision()` with the last value it drew, and only when it changed does it restore
saved routes and rebuild the application chips. Chips are not rebuilt while one is
being dragged — deleting the chip inside `QDrag::exec()` would crash.

## Moving it to a channel

Every application appears as a chip in its channel's column, or in the pool when it is
on none. Dropping a chip on a channel strip emits `appDropped`,
and `MixerPage` calls `IAppRouter::assign(appId, channel)` — deferred by one event-loop
turn so the drag has finished first.

`PipeWireManager::assign()`:

1. Looks up the object serial of `sonero_<channel>` in `sinkSerials_`, which
   `onGlobal()` filled in when the sink appeared. If the sink is not in the graph yet,
   it logs `Router: virtual sink '…' is not ready yet` and returns false.
2. Records the choice in `assignments_`.
3. Sets `target.object` on the application's node in the `default` metadata to that
   serial:

   ```cpp
   pw_metadata_set_property(metadata_, appId, "target.object", nullptr, serial.c_str());
   ```

4. Bumps the revision and logs `Router: routed app <id> to channel <name>`.

WirePlumber reacts to the metadata change by relinking the stream to the new sink.
Playback is not interrupted, and the application does not need to know anything
happened. The new link wakes the channel's node pair.

## Remembering the choice

Node ids are reused and change every time an application starts, so a route is saved
by **display name**: `saveAppRouting()` writes it to the `appRouting` section of
`settings.json`:

```json
"appRouting": {
    "Firefox": "Browser",
    "spotify": "Media"
}
```

On every revision change `restoreAppRouting()` walks the current applications and,
for any it has not placed yet whose name has a saved channel, calls `assign()`. Each
stream is placed **once**: after that you are free to move it, and re-asserting the
saved route on every refresh would drag it back. An application with no saved channel is
placed on System the same way, even if it asked for a device itself (Discord does):
otherwise it would play around the mixer. A stream with no `application.name` is another
program's filter or loopback, and stays in the pool until you move it. Ids that have disappeared are
forgotten, so an application that restarts is placed again.

## Where a channel's output goes

Each channel's `.out` stream follows the system default output unless the channel is
pinned to a device on the Channels page. `setChannelOutput()` stores the device name,
and `applyChannelRouteLocked()` sets `target.object` on the `.out` node to that
device's serial — or clears it to follow the default again.

All channels are re-resolved (`applyAllRoutesLocked()`) whenever a hardware sink
appears or disappears: a channel pinned to a headset falls back to the default when
the headset is unplugged and returns to it when it reconnects. That is also how two
channels can play to two different devices at once.

### Outputs behind another card profile

A sound card exposes only the sinks of its active profile, so an onboard S/PDIF jack has
no node while the card is on its analog profile. `inactiveOutputs()` reads the profiles
of each ALSA card; the Devices page lists what they would add, with an **Activate**
button, and the Channels page offers them as outputs marked "off". `activateOutput()` switches the profile (saved, so it survives a reboot) and moves
along the channels pinned to the output that goes away, and the system default.

## Checking it by hand

Sonero logs at debug level to the terminal it was started from:

```sh
./build/Sonero          # or Sonero, if installed
```

Useful lines: `PipeWire: connected to …`, `PipeWire: 6 output channels up …`,
`Router: routed app <id> to channel <name>`, `Router: channel <name> output -> <device>`,
`Mixer: restored '<app>' to <channel>`.

With PipeWire's own tools:

```sh
# Sonero's channel sinks and their output streams
pw-cli ls Node | grep -A3 'sonero_'

# Where each stream has been sent: target.object entries in the default metadata
pw-metadata -n default | grep target.object

# The graph as WirePlumber sees it
wpctl status

# Which application is linked into which sink
pw-link -l | grep -B1 -A1 sonero_
```

`target.object` holds an **object serial**, not a node id; `pw-cli info <id>` shows a
node's `object.serial` when you need to match the two.

## Troubleshooting

### The application does not appear

| Cause | What to do |
|---|---|
| It is not playing anything | Many applications only open a stream while sound is playing. Start playback. |
| PipeWire is not running, or Sonero started before it | The Mixer page says routing is unavailable. `systemctl --user status pipewire wireplumber`, then restart Sonero. |
| It talks to ALSA directly | It bypasses PipeWire and cannot be routed. Configure it to use PulseAudio or PipeWire output. |

### Dropping the chip does nothing

| Cause | What to do |
|---|---|
| The channel's sink is not in the graph | The log says `virtual sink '…' is not ready yet`. Check that `sonero_<channel>` exists with `pw-cli ls Node`. |
| No `default` metadata | The log says `default metadata not available`. WirePlumber is not running or not the session manager. |

### The chip moved, but the sound did not

| Cause | What to do |
|---|---|
| The application pins its own output device | Some applications set `target.object` themselves or link explicitly. Choose "default" as the output inside the application. |
| Another tool rewrote `target.object` | Check with `pw-metadata -n default`, then drop the chip again. |
| The channel is muted, at zero, or another channel is soloed | Check the Mixer strip. |

### The channels do not appear at all

Nothing to install: the channels are created by Sonero itself, not by a PipeWire
module. If `PipeWire: … output channels up` is missing from the log, look for
`channel '…' could not be created` just above it and for errors in
`journalctl --user -u pipewire -u wireplumber`.

## On Windows

There are no virtual devices on Windows, so none of the above exists there.
[`audio/win/WasapiManager`](../audio/win/WasapiManager.h) enumerates audio sessions
through the Windows audio session API, and `assign()` simply records which channel
an application belongs to. By default the channel then drives that application's own
Windows session — its volume, mute and balance — and moving the channel to another
output moves the application there, the way Windows' per-app output setting does.

With a **processing device** chosen on the Devices page (Windows 11), the channel's
applications are moved to that silent output instead, captured from it one by one,
run through the channel's chain and played on the channel's real output. See
[`audio/IDirectRouting.h`](../audio/IDirectRouting.h) and the
[README](../README.md#windows) for the user-facing side.
