#include <WDL/wdltypes.h>
//
#include "api.hpp"

#include <stdio.h>

// The build generates this list of the REAPER API functions that the sources use.
#include "reaper_api_wants.h"
#define REAPERAPI_MINIMAL
#define REAPERAPI_IMPLEMENT
#include <reaper_plugin_functions.h>

// Globals, since REAPERAPI_LoadAPI passes only a name to its callback and returns only the number of failures.
static void* (*getReaperFunction)(const char*) = nullptr;
static const char* missingFunction = nullptr;

static void* ImportFunction(const char* name)
{
    void* function = getReaperFunction(name);
    if (!function && !missingFunction)
        missingFunction = name;
    return function;
}

static bool isInitialized{false};

static bool LoadApi(void* (*getFunction)(const char*))
{
    if (!getFunction)
        return false;

    getReaperFunction = getFunction;
    missingFunction = nullptr;
    if (REAPERAPI_LoadAPI(ImportFunction) != 0)
    {
        char message[256] = {};
        snprintf(
            message,
            sizeof message,
            "ReaBlink needs a newer REAPER: this one has no function %s\n",
            missingFunction
        );
        fputs(message, stderr);
        if (ShowConsoleMsg)
            ShowConsoleMsg(message);
        return false;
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
        // Stays loaded but idle when it can't start: REAPER 7.86 crashes on quit after an entry point returned 0.
        if (rec->caller_version == REAPER_PLUGIN_VERSION && LoadApi(rec->GetFunc))
        {
            reablink::Init();
            isInitialized = true;
        }
        return 1;
    }
}
