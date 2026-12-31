#include <WDL/wdltypes.h>
//
#include "api.hpp"

#include <stdio.h>

#define REAPERAPI_IMPLEMENT
#include <reaper_plugin_functions.h>

#define REQUIRED_API(name) {(void**)&name, #name}

struct ApiImport
{
    void** pointer;
    const char* name;
};

static bool isInitialized{false};

static bool LoadApi(void* (*getFunction)(const char*))
{
    if (!getFunction)
        return false;

    // reaperapi-funcs.sh lists the functions that the sources use.
    const ApiImport imports[] = {
        REQUIRED_API(AddProjectMarker2),
        REQUIRED_API(AddRemoveReaScript),
        REQUIRED_API(Audio_IsRunning),
        REQUIRED_API(Audio_RegHardwareHook),
        REQUIRED_API(CSurf_OnPlayRateChange),
        REQUIRED_API(CountProjectMarkers),
        REQUIRED_API(CountTakes),
        REQUIRED_API(CountTempoTimeSigMarkers),
        REQUIRED_API(CountTrackMediaItems),
        REQUIRED_API(CreateNewMIDIItemInProj),
        REQUIRED_API(DeleteProjectMarker),
        REQUIRED_API(DeleteProjectMarkerByIndex),
        REQUIRED_API(DeleteTempoTimeSigMarker),
        REQUIRED_API(DeleteTrackMediaItem),
        REQUIRED_API(EnumProjectMarkers2),
        REQUIRED_API(EnumProjects),
        REQUIRED_API(FindTempoTimeSigMarker),
        REQUIRED_API(GetActiveTake),
        REQUIRED_API(GetCursorPosition),
        REQUIRED_API(GetExtState),
        REQUIRED_API(GetLastMarkerAndCurRegion),
        REQUIRED_API(GetMediaItemInfo_Value),
        REQUIRED_API(GetMediaItem_Track),
        REQUIRED_API(GetOutputLatency),
        REQUIRED_API(GetPlayPosition2),
        REQUIRED_API(GetPlayState),
        REQUIRED_API(GetPlayStateEx),
        REQUIRED_API(GetProjectLength),
        REQUIRED_API(GetResourcePath),
        REQUIRED_API(GetSetRepeat),
        REQUIRED_API(GetSet_LoopTimeRange),
        REQUIRED_API(GetTempoTimeSigMarker),
        REQUIRED_API(GetToggleCommandState),
        REQUIRED_API(GetTrack),
        REQUIRED_API(GetTrackMediaItem),
        REQUIRED_API(GoToRegion),
        REQUIRED_API(MIDI_CountEvts),
        REQUIRED_API(Master_GetPlayRate),
        REQUIRED_API(Master_GetTempo),
        REQUIRED_API(OnPlayButton),
        REQUIRED_API(OnStopButton),
        REQUIRED_API(OnStopButtonEx),
        REQUIRED_API(PreventUIRefresh),
        REQUIRED_API(SelectProjectInstance),
        REQUIRED_API(SetCurrentBPM),
        REQUIRED_API(SetEditCurPos),
        REQUIRED_API(SetEditCurPos2),
        REQUIRED_API(SetExtState),
        REQUIRED_API(SetTempoTimeSigMarker),
        REQUIRED_API(ShowConsoleMsg),
        REQUIRED_API(TakeIsMIDI),
        REQUIRED_API(TimeMap2_beatsToTime),
        REQUIRED_API(TimeMap2_timeToBeats),
        REQUIRED_API(TimeMap2_timeToQN),
        REQUIRED_API(TimeMap_GetTimeSigAtTime),
        REQUIRED_API(UpdateTimeline),
        REQUIRED_API(ValidatePtr2),
        REQUIRED_API(file_exists),
        REQUIRED_API(plugin_register),
    };

    for (const ApiImport& import : imports)
    {
        *import.pointer = getFunction(import.name);
        if (!*import.pointer)
        {
            char message[256] = {};
            snprintf(
                message,
                sizeof message,
                "ReaBlink needs a newer REAPER: this one has no function %s\n",
                import.name
            );
            fputs(message, stderr);
            *(void**)&ShowConsoleMsg = getFunction("ShowConsoleMsg");
            if (ShowConsoleMsg)
                ShowConsoleMsg(message);
            return false;
        }
    }
    return true;
}

extern "C"
{
    REAPER_PLUGIN_DLL_EXPORT int REAPER_PLUGIN_ENTRYPOINT(REAPER_PLUGIN_HINSTANCE instance, reaper_plugin_info_t* rec)
    {
        (void)instance;
        if (!rec) // unloading
        {
            if (isInitialized)
                reablink::Shutdown();
            isInitialized = false;
            return 0;
        }
        if (rec->caller_version != REAPER_PLUGIN_VERSION || !LoadApi(rec->GetFunc))
            return 0;
        reablink::Init();
        isInitialized = true;
        return 1;
    }
}
