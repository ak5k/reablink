if reaper.Blink_GetEnabled() then
    local pos
    if reaper.GetPlayState() & 1 == 1 or reaper.GetPlayState() & 4 == 4 then
        pos = reaper.GetPlayPosition2()
    else
        pos = reaper.GetCursorPosition()
    end
    local _, timesig_denom = reaper.TimeMap_GetTimeSigAtTime(0, pos)
    local beat_length = 4 / timesig_denom
    local quantum = reaper.Blink_GetQuantum()
    if quantum > beat_length then
        reaper.Blink_SetQuantum(quantum - beat_length)
    end
end
