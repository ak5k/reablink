if reaper.Blink_GetEnabled() then
    local pos
    if reaper.GetPlayState() & 1 == 1 or reaper.GetPlayState() & 4 == 4 then
        pos = reaper.GetPlayPosition2()
    else
        pos = reaper.GetCursorPosition()
    end
    local _, timesig_denom = reaper.TimeMap_GetTimeSigAtTime(0, pos)
    local beat_length = 4 / timesig_denom
    reaper.Blink_SetQuantum(reaper.Blink_GetQuantum() + beat_length)
end
