# ReaBlink

## Ableton Link REAPER plug-in extension

REAPER plug-in extension providing ReaScript bindings for an [Ableton Link](https://www.ableton.com/link/) session, and two sync modes for REAPER:

- **Puppet** follows the session: tempo, start/stop and beat phase. It follows the [Ableton Link Test Plan](https://github.com/Ableton/link/blob/master/TEST-PLAN.md), except for its audio alignment tolerance of 3 ms.
- **Master** also makes the session follow REAPER's tempo and beat, and overrides tempo changes made by others. That is deliberately not Link compliant, so use at most one Master in a session.

REAPER renders its own audio, and an extension can only start its transport and nudge its play rate. Sync is therefore close, but neither sample accurate nor guaranteed to the millisecond.

[Install from ReaPack](https://reapack.com) or
[download latest release](https://github.com/ak5k/reablink/releases/latest)<br/>
[Quick start user guide](https://github.com/ak5k/reablink/wiki/Quick-start-user-guide)<br/>
[More information](https://forum.cockos.com/showthread.php?t=254027)

![ReaBlink Monitor next to another Link application](https://i.imgur.com/Q8PZUIk.gif)

## API notes

The published `Blink_*` functions don't change, so a few quirks stay:

- `Blink_SetBeatAtTimeRequest` and `Blink_SetBeatAtTimeForce` call their first parameter `bpm`; it is a beat.
- `Blink_SetCaptureTransportCommands` without Puppet sends play, pause and stop only to the Link session. REAPER's own transport doesn't react, so a script can start it in time.
- `Blink_SetQuantum` lasts until the project's time signature changes.

## Build and test

Needs CMake 3.28 or later. The presets are `windows`, `macos` and `linux`:

```sh
cmake --preset linux
cmake --build --preset linux
ctest --preset linux -j
```
