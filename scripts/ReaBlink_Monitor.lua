gfx.init("ReaBlink Monitor", 770, 32)

header =
    "enabled | num peers | quantum | start stop sync | tempo   | beats(QN) | offset(ms) | metro\n"

local was_enabled = reaper.Blink_GetEnabled()
local was_start_stop_sync = reaper.Blink_GetStartStopSyncEnabled()
local was_puppet = reaper.Blink_GetPuppet()
local was_master = reaper.Blink_GetMaster()

if not was_enabled then reaper.Blink_SetEnabled(true) end
reaper.Blink_SetStartStopSyncEnabled(true)
reaper.Blink_SetCaptureTransportCommands(true)

-- Preserve pitch when changing the play rate; each project has its own setting.
local project = reaper.EnumProjects(-1)
local was_preserving_pitch = reaper.GetToggleCommandState(40671) == 1
if not was_preserving_pitch then reaper.Main_OnCommand(40671, 0) end
if not was_puppet then reaper.Blink_SetPuppet(true) end

local function main()
 
    if reaper.GetPlayState() & 1 == 1 or reaper.GetPlayState() & 4 == 4 then
        pos = reaper.GetPlayPosition2()
    else
        pos = reaper.GetCursorPosition()
    end
    bpmDiv = reaper.TimeMap_GetDividedBpmAtTime(pos)
    _, _, bpm = reaper.TimeMap_GetTimeSigAtTime(0, pos)
    bpmRate = bpmDiv / bpm
    str = ""
    phaseStr = ""
    time = reaper.Blink_GetClockNow()
    linkEnabled = reaper.Blink_GetEnabled()
    numPeers = reaper.Blink_GetNumPeers()
    quantum = reaper.Blink_GetQuantum()
    startStopSyncOn = reaper.Blink_GetStartStopSyncEnabled()
    if linkEnabled then
        enable = "yes"
    else
        enable = "no"
    end
    beats = reaper.Blink_GetBeatAtTime(time, quantum)
    phase = reaper.Blink_GetPhaseAtTime(time, quantum) * bpmRate
    if startStopSyncOn then
        startStop = "yes"
    else
        startStop = "no"
    end
    if reaper.Blink_GetPlaying() then
        isPlaying = "[playing]"
    else
        isPlaying = "[stopped]"
    end
    phaseStr = ""
    for i = 0, math.ceil(quantum * bpmRate - 1) do
        if i < phase then
            phaseStr = phaseStr .. "X"
        else
            phaseStr = phaseStr .. "0"
        end
    end
    str = string.format("%7s | ", enable)
    str = str .. string.format("%9d | ", numPeers)
    str = str .. string.format("%7g | ", quantum * bpmRate)
    str = str .. string.format("%3s ", startStop)
    str = str .. string.format("%11s | ", isPlaying)
    str = str .. string.format("%7.2f | ", reaper.Blink_GetTempo())
    str = str .. string.format("%9.2f | ", beats)
    str = str .. string.format("%10.1f | ", reaper.Blink_GetTimelineOffset()*1000)
    str = str .. phaseStr .. "\n"

    gfx.x, gfx.y = 0, 0
    gfx.drawstr(header .. str)
    gfx.update()
    if gfx.getchar() >= 0 then reaper.defer(main) end -- until the window is closed
end

is_new_value, filename, sectionID, cmdID, mode, resolution, val =
    reaper.get_action_context()
reaper.SetToggleCommandState(sectionID, cmdID, 1)
reaper.RefreshToolbar2(sectionID, cmdID)

main()

-- Leaves on what was on before. Nothing tells whether the commands were captured.
local function shutdown()
    if not was_start_stop_sync then reaper.Blink_SetStartStopSyncEnabled(false) end
    if not was_master then reaper.Blink_SetMaster(false) end
    if not was_puppet then reaper.Blink_SetPuppet(false) end
    reaper.Blink_SetCaptureTransportCommands(false)
    if not was_enabled then reaper.Blink_SetEnabled(false) end
    reaper.SetToggleCommandState(sectionID, cmdID, 0)
    reaper.RefreshToolbar2(sectionID, cmdID)
    if not was_preserving_pitch and reaper.ValidatePtr(project, "ReaProject*") then
        local current = reaper.EnumProjects(-1)
        reaper.SelectProjectInstance(project)
        if reaper.GetToggleCommandState(40671) == 1 then reaper.Main_OnCommand(40671, 0) end
        reaper.SelectProjectInstance(current)
    end
end

reaper.atexit(shutdown)
