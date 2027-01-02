# ReaBlink

## Ableton Link REAPER plug-in extension

REAPER plug-in extension providing ReaScript bindings for an [Ableton Link](https://www.ableton.com/link/) session, and two sync modes for REAPER:

- **Puppet** follows the session: tempo, start/stop and beat phase. It follows the [Ableton Link Test Plan](https://github.com/Ableton/link/blob/master/TEST-PLAN.md), except that:
  - the audio alignment can be off by more than the allowed 3 ms
  - recording begins at once instead of at the next quantum, and so does playback that REAPER starts by itself, without captured transport commands (STARTSTOPSTATE-2)
  - REAPER limits its tempo to 960 BPM, while Link allows 999 (TEMPO-4)
- **Master** also makes the session follow REAPER's tempo and beat, and overrides tempo changes made by others. That is deliberately not Link compliant, so use at most one Master in a session.
  - After a time signature change in the project, the beats stay together, but the first beat of the bar can be whole beats off in the session. Master does not correct that, because the first beat would then jump for everyone else.

REAPER renders its own audio, and an extension can only start its transport and nudge its play rate. Sync is therefore close, but neither sample accurate nor guaranteed to the millisecond.

[Install from ReaPack](https://reapack.com) or
[download latest release](https://github.com/ak5k/reablink/releases/latest)<br/>
[Quick start user guide](https://github.com/ak5k/reablink/wiki/Quick-start-user-guide)<br/>
[More information](https://forum.cockos.com/showthread.php?t=254027)

ReaBlink Monitor turns on Link, Puppet and the captured transport commands while its window is open. To add it, open REAPER's action list, choose New action > Load ReaScript, and pick `ReaBlink_Monitor.lua` from the latest release. The other scripts in `scripts/` load the same way.

![ReaBlink Monitor next to another Link application](https://i.imgur.com/Q8PZUIk.gif)

## Build and test

Needs CMake 4.2 or later. The build system is in [reaper-common](https://github.com/ak5k/reaper-common), a submodule. The presets are `windows` (Visual Studio), `macos` (Xcode) and `linux`:

```sh
git clone --recurse-submodules https://github.com/ak5k/reablink
cd reablink
cmake --preset linux
cmake --build --preset linux
ctest --preset linux -j
```

## System requirements

See the [system requirements](https://github.com/ak5k/reaper-common/blob/main/docs/system-requirements.md) of the released files.
