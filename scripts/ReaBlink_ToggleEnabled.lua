if reaper.Blink_GetEnabled() then
    reaper.Blink_SetEnabled(false)
else
    reaper.Blink_SetEnabled(true)
end
state = reaper.Blink_GetEnabled() and 1 or 0 -- REAPER can refuse to enable it
is_new_value, filename, sectionID, cmdID, mode, resolution, val =
    reaper.get_action_context()
reaper.SetToggleCommandState(sectionID, cmdID, state)
reaper.RefreshToolbar2(sectionID, cmdID)
