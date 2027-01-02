#include <load_reaper_api.h>

#include "api.hpp"

static bool isInitialized{false};

extern "C"
{
REAPER_PLUGIN_DLL_EXPORT int REAPER_PLUGIN_ENTRYPOINT(REAPER_PLUGIN_HINSTANCE instance, reaper_plugin_info_t* rec)
{
    (void)instance;
    if (!rec) // unloading
    {
        if (isInitialized)
        {
            reablink::Shutdown();
        }
        isInitialized = false;
        return 0;
    }
    // Stays loaded but idle when it can't start: REAPER 7.86 crashes on quit after an entry point returned 0.
    if (rec->caller_version == REAPER_PLUGIN_VERSION && LoadReaperApi("ReaBlink", rec->GetFunc))
    {
        reablink::Init();
        isInitialized = true;
    }
    return 1;
}
}
