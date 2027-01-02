#include <chrono>
#include <WDL/wdltypes.h>
//
#include "fake_reaper.hpp"

#include <algorithm>
#include <string.h>

#define REAPERAPI_IMPLEMENT
#include <reaper_plugin_functions.h>

#if defined(__has_feature)
#if __has_feature(realtime_sanitizer)
#include <sanitizer/rtsan_interface.h>
#define ALLOW_BLOCKING __rtsan::ScopedDisabler allowBlocking;
#endif
#endif
#ifndef ALLOW_BLOCKING
#define ALLOW_BLOCKING
#endif

FakeReaper fakeReaper;

// The realtime sanitizer checks our code, not the fakes.
template <auto function>
struct Unchecked;

template <typename Result, typename... Args, Result (*function)(Args...)>
struct Unchecked<function>
{
    static Result call(Args... args)
    {
        ALLOW_BLOCKING
        return function(args...);
    }
};

static ReaProject* ToHandle(int projectId)
{
    return (ReaProject*)(INT_PTR)projectId; // NOLINT(performance-no-int-to-ptr): only a handle
}

// A null handle means the current tab.
static int ToProjectId(void* handle)
{
    return handle ? (int)(INT_PTR)handle : fakeReaper.projectId;
}

static FakeProject* GetProject(ReaProject* handle)
{
    int id = ToProjectId(handle);
    if (id == fakeReaper.projectId)
    {
        return &fakeReaper;
    }
    return &fakeReaper.otherProjects.at(id);
}

struct Signature
{
    int numerator;
    int denominator;
};

// The tempo map as segments that start at 0 and at each marker
static std::vector<FakeMarker> GetSegments(const FakeProject* project)
{
    std::vector<FakeMarker> segments;
    Signature signature = {project->projectNumerator, project->projectDenominator};
    if (project->markers.empty() || project->markers[0].time > 0.)
    {
        segments.push_back({0., project->projectBpm, signature.numerator, signature.denominator, false});
    }
    for (const FakeMarker& marker : project->markers)
    {
        if (marker.numerator > 0)
        {
            signature = {marker.numerator, marker.denominator};
        }
        segments.push_back({marker.time, marker.bpm, signature.numerator, signature.denominator, marker.linear});
    }
    return segments;
}

static int FindSegment(const std::vector<FakeMarker>& segments, double time)
{
    int found = 0;
    for (int i = 0; i < (int)segments.size(); i++)
    {
        if (segments[i].time <= time + 1e-9)
        {
            found = i;
        }
    }
    return found;
}

static double ToQuarterNotes(const FakeProject* project, double time)
{
    std::vector<FakeMarker> segments = GetSegments(project);
    int last = FindSegment(segments, time);
    double quarterNotes = 0.;
    for (int i = 0; i < last; i++)
    {
        quarterNotes += (segments[i + 1].time - segments[i].time) * segments[i].bpm / 60.;
    }
    return quarterNotes + ((time - segments[last].time) * segments[last].bpm / 60.);
}

static double ToTime(const FakeProject* project, double quarterNotes)
{
    std::vector<FakeMarker> segments = GetSegments(project);
    double start = 0.;
    for (int i = 0; i < (int)segments.size(); i++)
    {
        bool isLast = i + 1 == (int)segments.size();
        double next = isLast ? 0. : start + ((segments[i + 1].time - segments[i].time) * segments[i].bpm / 60.);
        if (isLast || quarterNotes < next - 1e-9)
        {
            return segments[i].time + ((quarterNotes - start) * 60. / segments[i].bpm);
        }
        start = next;
    }
    return 0.;
}

// Changes one tempo and keeps everything else at its musical position.
static void ChangeTempo(FakeProject* project, double* bpm, double value)
{
    std::vector<double*> times = {&project->cursor, &project->length, &project->loopStart, &project->loopEnd};
    for (FakeMarker& marker : project->markers)
    {
        times.push_back(&marker.time);
    }
    for (FakeRegion& region : project->regions)
    {
        times.push_back(&region.start);
        times.push_back(&region.end);
    }
    std::vector<double> positions;
    positions.reserve(times.size());
    for (double* time : times)
    {
        positions.push_back(ToQuarterNotes(project, *time));
    }
    *bpm = value;
    // Ascending, so each marker is placed after the ones before it.
    std::vector<int> order;
    order.reserve((int)times.size());
    for (int i = 0; i < (int)times.size(); i++)
    {
        order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [&](int a, int b) { return positions[a] < positions[b]; });
    std::vector<double> results(times.size());
    for (int i : order)
    {
        if (i >= 4 && i < 4 + (int)project->markers.size())
        {
            *times[i] = ToTime(project, positions[i]);
        }
    }
    for (int i : order)
    {
        *times[i] = ToTime(project, positions[i]);
    }
}

static ReaProject* FakeEnumProjects(int, char*, int)
{
    return ToHandle(fakeReaper.projectId);
}

static int FakeGetPlayState()
{
    return fakeReaper.playState;
}

static double FakeGetPlayPosition()
{
    double lag = std::max(fakeReaper.outputLatency, 0.01) * fakeReaper.playRate; // at least one buffer
    if (fakeReaper.sinceJump < lag)
    {
        return fakeReaper.jumpEnd - (lag - fakeReaper.sinceJump);
    }
    return fakeReaper.playPosition - lag;
}

static double FakeGetPlayPosition2()
{
    return fakeReaper.nextBlockPosition;
}

static double FakeGetCursorPosition()
{
    return fakeReaper.cursor;
}

static void FakeSetEditCurPos(double time, bool, bool)
{
    fakeReaper.cursor = time;
}

static void FakeOnPlayButton()
{
    fakeReaper.playState = 1;
    fakeReaper.playPosition = fakeReaper.cursor;
    fakeReaper.startDelay = 0.01; // one buffer in the engine tests
    fakeReaper.reportDelay = 0.02;
    fakeReaper.stalePosition = fakeReaper.nextBlockPosition;
    fakeReaper.playCount++;
}

static void FakeOnStopButton()
{
    fakeReaper.playState = 0;
    fakeReaper.stopCount++;
}

static int FakeGetPlayStateEx(ReaProject* handle)
{
    return GetProject(handle)->playState;
}

static void FakeOnStopButtonEx(ReaProject* handle)
{
    GetProject(handle)->playState = 0;
    fakeReaper.stopCount++;
}

static void FakeSetEditCurPos2(ReaProject* handle, double time, bool, bool seekPlay)
{
    FakeProject* project = GetProject(handle);
    project->cursor = time;
    if (!seekPlay || (project->playState & 1) == 0)
    {
        return;
    }
    project->playPosition = time;
    project->nextBlockPosition = time;
    project->queuedRegion = 0;
}

static void FakeSelectProjectInstance(ReaProject* handle)
{
    ShowProject(ToProjectId(handle));
}

static double FakeMaster_GetPlayRate(ReaProject* handle)
{
    FakeProject* project = GetProject(handle);
    return project->playRate;
}

static void FakeCSurf_OnPlayRateChange(double rate)
{
    fakeReaper.playRate = rate;
    fakeReaper.playRateChangeCount++;
}

static double FakeMaster_GetTempo()
{
    return fakeReaper.projectBpm;
}

static void FakeSetCurrentBPM(ReaProject* handle, double bpm, bool)
{
    FakeProject* project = GetProject(handle);
    ChangeTempo(project, &project->projectBpm, bpm);
}

static int FakeFindTempoTimeSigMarker(ReaProject* handle, double time)
{
    FakeProject* project = GetProject(handle);
    int found = -1;
    for (int i = 0; i < (int)project->markers.size(); i++)
    {
        if (project->markers[i].time <= time + 1e-9)
        {
            found = i;
        }
    }
    return found;
}

static bool FakeGetTempoTimeSigMarker(
    ReaProject* handle,
    int index,
    double* time,
    int*,
    double*,
    double* bpm,
    int* numerator,
    int* denominator,
    bool* linear
)
{
    FakeProject* project = GetProject(handle);
    if (index < 0 || index >= (int)project->markers.size())
    {
        return false;
    }
    const FakeMarker& marker = project->markers[index];
    if (time)
    {
        *time = marker.time;
    }
    if (bpm)
    {
        *bpm = marker.bpm;
    }
    if (numerator)
    {
        *numerator = marker.numerator > 0 ? marker.numerator : -1;
    }
    if (denominator)
    {
        *denominator = marker.numerator > 0 ? marker.denominator : -1;
    }
    if (linear)
    {
        *linear = marker.linear;
    }
    return true;
}

static bool FakeSetTempoTimeSigMarker(
    ReaProject* handle,
    int index,
    double time,
    int measure,
    double beat,
    double bpm,
    int numerator,
    int denominator,
    bool linear
)
{
    FakeProject* project = GetProject(handle);
    if (measure != -1 || beat != -1.) // the SDK requires both when a time is given
    {
        return false;
    }
    if (index >= 0)
    {
        FakeMarker& marker = project->markers[index];
        marker.time = time;
        marker.linear = linear;
        marker.numerator = numerator;
        marker.denominator = denominator;
        ChangeTempo(project, &marker.bpm, bpm);
        return true;
    }
    if (project->markers.empty() && time > 0.)
    {
        project->markers.push_back(GetSegments(project)[0]);
    }
    FakeMarker marker = {time, bpm, numerator, denominator, linear};
    int position = FakeFindTempoTimeSigMarker(handle, time) + 1;
    project->markers.insert(project->markers.begin() + position, marker);
    return true;
}

static int FakeCountTempoTimeSigMarkers(ReaProject* handle)
{
    return (int)GetProject(handle)->markers.size();
}

static bool FakeDeleteTempoTimeSigMarker(ReaProject* handle, int index)
{
    FakeProject* project = GetProject(handle);
    project->markers.erase(project->markers.begin() + index);
    return true;
}

static void FakeTimeMap_GetTimeSigAtTime(ReaProject* handle, double time, int* numerator, int* denominator, double* bpm)
{
    fakeReaper.tempoReadCount++;
    FakeProject* project = GetProject(handle);
    std::vector<FakeMarker> segments = GetSegments(project);
    int index = FindSegment(segments, time);
    *numerator = segments[index].numerator;
    *denominator = segments[index].denominator;
    *bpm = segments[index].bpm;
    if (segments[index].linear && index + 1 < (int)segments.size())
    {
        double span = segments[index + 1].time - segments[index].time;
        *bpm += (segments[index + 1].bpm - *bpm) * (time - segments[index].time) / span;
    }
}

static double FakeTimeMap2_timeToQN(ReaProject* handle, double time)
{
    FakeProject* project = GetProject(handle);
    return ToQuarterNotes(project, time);
}

static double FakeTimeMap2_timeToBeats(
    ReaProject* handle,
    double time,
    int* measure,
    int* length,
    double* fullBeats,
    int* denominator
)
{
    FakeProject* project = GetProject(handle);
    std::vector<FakeMarker> segments = GetSegments(project);
    int index = FindSegment(segments, time);
    double beats = 0.;
    int measures = 0;
    for (int i = 0; i < index; i++)
    {
        double count = (segments[i + 1].time - segments[i].time) * segments[i].bpm / 60. * segments[i].denominator / 4.;
        beats += count;
        measures += (int)((count / segments[i].numerator) + 1e-6);
    }
    const FakeMarker& segment = segments[index];
    double inSegment = (time - segment.time) * segment.bpm / 60. * segment.denominator / 4.;
    int inSegmentMeasures = (int)((inSegment / segment.numerator) + 1e-9);
    if (length)
    {
        *length = segment.numerator;
    }
    if (denominator)
    {
        *denominator = segment.denominator;
    }
    if (fullBeats)
    {
        *fullBeats = beats + inSegment;
    }
    if (!measure)
    {
        return beats + inSegment;
    }
    *measure = measures + inSegmentMeasures;
    return inSegment - (inSegmentMeasures * segment.numerator);
}

static double FakeTimeMap2_beatsToTime(ReaProject* handle, double beats, const int* measure)
{
    FakeProject* project = GetProject(handle);
    std::vector<FakeMarker> segments = GetSegments(project);
    int measures = 0;
    for (int i = 0;; i++)
    {
        const FakeMarker& segment = segments[i];
        double beatTime = 60. / segment.bpm * 4. / segment.denominator;
        if (i + 1 < (int)segments.size())
        {
            int count = (int)(((segments[i + 1].time - segment.time) / beatTime / segment.numerator) + 1e-6);
            if (*measure >= measures + count)
            {
                measures += count;
                continue;
            }
        }
        return segment.time + ((((*measure - measures) * segment.numerator) + beats) * beatTime);
    }
}

static double FakeGetProjectLength(ReaProject* handle)
{
    FakeProject* project = GetProject(handle);
    double length = project->length;
    for (const FakeRegion& region : project->regions)
    {
        length = std::max(length, region.end);
    }
    for (const FakeMarker& marker : project->markers)
    {
        length = std::max(length, marker.time);
    }
    return length;
}

static int FakeAddProjectMarker2(ReaProject* handle, bool, double start, double end, const char* name, int, int)
{
    FakeProject* project = GetProject(handle);
    project->regions.push_back({project->nextRegionId, start, end, name});
    return project->nextRegionId++;
}

static int FakeCountProjectMarkers(ReaProject* handle, int*, int*)
{
    FakeProject* project = GetProject(handle);
    return (int)project->regions.size();
}

static int FakeEnumProjectMarkers2(
    ReaProject* handle,
    int index,
    bool* isRegion,
    double* start,
    double* end,
    const char** name,
    int* id
)
{
    FakeProject* project = GetProject(handle);
    fakeReaper.enumeratedCount++;
    if (index < 0 || index >= (int)project->regions.size())
    {
        return 0;
    }
    const FakeRegion& region = project->regions[index];
    if (isRegion)
    {
        *isRegion = true;
    }
    if (start)
    {
        *start = region.start;
    }
    if (end)
    {
        *end = region.end;
    }
    if (name)
    {
        *name = region.name.c_str();
    }
    if (id)
    {
        *id = region.id;
    }
    return index + 1;
}

static bool FakeDeleteProjectMarkerByIndex(ReaProject* handle, int index)
{
    FakeProject* project = GetProject(handle);
    project->regions.erase(project->regions.begin() + index);
    return true;
}

static bool FakeDeleteProjectMarker(ReaProject* handle, int id, bool)
{
    FakeProject* project = GetProject(handle);
    for (int i = 0; i < (int)project->regions.size(); i++)
    {
        if (project->regions[i].id == id)
        {
            return FakeDeleteProjectMarkerByIndex(handle, i);
        }
    }
    return false;
}

static void FakeGetLastMarkerAndCurRegion(ReaProject* handle, double time, int*, int* region)
{
    FakeProject* project = GetProject(handle);
    *region = -1;
    for (int i = 0; i < (int)project->regions.size(); i++)
    {
        if (time >= project->regions[i].start && time < project->regions[i].end)
        {
            *region = i;
        }
    }
}

static void FakeGoToRegion(ReaProject* handle, int id, bool)
{
    FakeProject* project = GetProject(handle);
    project->queuedRegion = id;
    if ((project->playState & 1) == 0)
    {
        return;
    }
    for (const FakeRegion& region : project->regions)
    {
        if (project->nextBlockPosition >= region.start && project->nextBlockPosition < region.end)
        {
            return;
        }
    }
    for (const FakeRegion& region : project->regions)
    {
        if (region.id == id)
        {
            project->playPosition = region.start;
        }
    }
    project->queuedRegion = 0;
}

// A track is a handle made of its project and index.
static MediaTrack* ToTrack(int projectId, int index)
{
    return (MediaTrack*)(INT_PTR)((projectId * 1000) + index); // NOLINT(performance-no-int-to-ptr): only a handle
}

static MediaTrack* FakeGetTrack(ReaProject* handle, int index)
{
    int projectId = ToProjectId(handle);
    return index < GetProject(handle)->trackCount ? ToTrack(projectId, index) : nullptr;
}

static FakeProject* GetTrackProject(MediaTrack* track)
{
    return GetProject(ToHandle((int)(INT_PTR)track / 1000));
}

static MediaTrack* FakeGetMediaItem_Track(MediaItem* item)
{
    return ((FakeItem*)item)->track;
}

static MediaItem* FakeCreateNewMIDIItemInProj(MediaTrack* track, double start, double end, const bool*)
{
    std::vector<FakeItem*>& items = GetTrackProject(track)->items;
    items.push_back(new FakeItem{start, end, track, 0, true});
    return (MediaItem*)items.back();
}

static std::vector<FakeItem*> GetTrackItems(MediaTrack* track)
{
    std::vector<FakeItem*> items;
    for (FakeItem* item : GetTrackProject(track)->items)
    {
        if (item->track == track)
        {
            items.push_back(item);
        }
    }
    return items;
}

static int FakeCountTrackMediaItems(MediaTrack* track)
{
    return (int)GetTrackItems(track).size();
}

static MediaItem* FakeGetTrackMediaItem(MediaTrack* track, int index)
{
    return (MediaItem*)GetTrackItems(track)[index];
}

static double FakeGetMediaItemInfo_Value(MediaItem* item, const char* name)
{
    const FakeItem* fake = (FakeItem*)item;
    if (strcmp(name, "D_POSITION") == 0)
    {
        return fake->start;
    }
    return strcmp(name, "D_LENGTH") == 0 ? fake->end - fake->start : 0.;
}

static int FakeCountTakes(MediaItem* item)
{
    return ((FakeItem*)item)->takeCount;
}

// The active take is the item itself.
static MediaItem_Take* FakeGetActiveTake(MediaItem* item)
{
    return (MediaItem_Take*)item;
}

static bool FakeTakeIsMIDI(MediaItem_Take* take)
{
    return ((FakeItem*)take)->isMidi;
}

static int FakeMIDI_CountEvts(MediaItem_Take* take, int* notes, int* controls, int* texts)
{
    int count = ((FakeItem*)take)->eventCount;
    *notes = count;
    *controls = 0;
    *texts = 0;
    return count;
}

static bool FakeValidatePtr2(ReaProject* handle, void* pointer, const char* type)
{
    if (strcmp(type, "ReaProject*") == 0)
    {
        int id = ToProjectId(pointer);
        return id == fakeReaper.projectId || fakeReaper.otherProjects.count(id) > 0;
    }
    const std::vector<FakeItem*>& items = GetProject(handle)->items;
    return std::find(items.begin(), items.end(), (FakeItem*)pointer) != items.end();
}

static bool FakeDeleteTrackMediaItem(MediaTrack* track, MediaItem* item)
{
    std::vector<FakeItem*>& items = GetTrackProject(track)->items;
    items.erase(std::remove(items.begin(), items.end(), (FakeItem*)item), items.end());
    delete (FakeItem*)item;
    return true;
}

static int FakeGetSetRepeat(int)
{
    return fakeReaper.repeat ? 1 : 0;
}

static void FakeGetSet_LoopTimeRange(bool, bool isLoop, double* start, double* end, bool)
{
    *start = isLoop ? fakeReaper.loopStart : fakeReaper.selectionStart;
    *end = isLoop ? fakeReaper.loopEnd : fakeReaper.selectionEnd;
}

static int FakeGetToggleCommandState(int command)
{
    return fakeReaper.toggleStates[command] ? 1 : 0;
}

static double FakeGetOutputLatency()
{
    return fakeReaper.outputLatency;
}

static void FakePreventUIRefresh(int)
{
}

static void FakeUpdateTimeline()
{
    fakeReaper.redrawCount++;
}

static int Fakeplugin_register(const char* name, void* pointer)
{
    fakeReaper.registerCount++;
    if (fakeReaper.registerFails)
    {
        return 0;
    }
    if (name[0] == '-')
    {
        fakeReaper.registered.erase(name + 1);
    }
    else
    {
        fakeReaper.registered[name] = pointer;
    }
    return 1;
}

static int FakeAudio_IsRunning()
{
    return fakeReaper.isAudioRunning ? 1 : 0;
}

static int FakeAudio_RegHardwareHook(bool isAdd, audio_hook_register_t* hook)
{
    if (isAdd && fakeReaper.audioHookFails)
    {
        return 0;
    }
    fakeReaper.audioHook = isAdd ? hook : nullptr;
    fakeReaper.audioHookCount += isAdd ? 1 : -1;
    return 1;
}

static void FakeShowConsoleMsg(const char* message)
{
    fakeReaper.console += message;
}

static UINT_PTR WINAPI FakeSetTimer(HWND, UINT_PTR, UINT, TIMERPROC callback)
{
    if (fakeReaper.timerFails)
    {
        return 0;
    }
    fakeReaper.timerCallback = (void*)callback;
    fakeReaper.timerCount++;
    return ++fakeReaper.timerId;
}

static BOOL WINAPI FakeKillTimer(HWND, UINT_PTR id)
{
    if (id != fakeReaper.timerId || !fakeReaper.timerCallback)
    {
        return FALSE;
    }
    fakeReaper.timerCallback = nullptr;
    fakeReaper.timerCount--;
    return TRUE;
}

#ifdef _WIN32
// Calls to a DLL go through these pointers. The linker takes them from here instead of from user32.lib.
extern "C"
{
void* __imp_SetTimer = (void*)FakeSetTimer;
void* __imp_KillTimer = (void*)FakeKillTimer;
}
#endif

void PassTime()
{
    std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::microseconds(5);
    while (std::chrono::steady_clock::now() < end)
    {
    }
}

void RunTimer()
{
    PassTime();
    if (fakeReaper.timerCallback)
    {
        ((TIMERPROC)fakeReaper.timerCallback)(nullptr, WM_TIMER, fakeReaper.timerId, 0);
    }
}

void ResetFakeReaper()
{
    for (FakeItem* item : fakeReaper.items)
    {
        delete item;
    }
    for (std::pair<const int, FakeProject>& other : fakeReaper.otherProjects)
    {
        for (FakeItem* item : other.second.items)
        {
            delete item;
        }
    }
    fakeReaper = FakeReaper();

#define FAKE(name) name = Unchecked<Fake##name>::call
    FAKE(AddProjectMarker2);
    FAKE(Audio_IsRunning);
    FAKE(Audio_RegHardwareHook);
    FAKE(CSurf_OnPlayRateChange);
    FAKE(CountProjectMarkers);
    FAKE(CountTakes);
    FAKE(CountTempoTimeSigMarkers);
    FAKE(CountTrackMediaItems);
    FAKE(CreateNewMIDIItemInProj);
    FAKE(DeleteProjectMarker);
    FAKE(DeleteProjectMarkerByIndex);
    FAKE(DeleteTempoTimeSigMarker);
    FAKE(DeleteTrackMediaItem);
    FAKE(EnumProjectMarkers2);
    FAKE(EnumProjects);
    FAKE(FindTempoTimeSigMarker);
    FAKE(GetActiveTake);
    FAKE(GetCursorPosition);
    FAKE(GetLastMarkerAndCurRegion);
    FAKE(GetMediaItemInfo_Value);
    FAKE(GetMediaItem_Track);
    FAKE(GetOutputLatency);
    FAKE(GetPlayPosition);
    FAKE(GetPlayPosition2);
    FAKE(GetPlayState);
    FAKE(GetPlayStateEx);
    FAKE(GetProjectLength);
    FAKE(GetSetRepeat);
    FAKE(GetSet_LoopTimeRange);
    FAKE(GetTempoTimeSigMarker);
    FAKE(GetToggleCommandState);
    FAKE(GetTrack);
    FAKE(GetTrackMediaItem);
    FAKE(GoToRegion);
    FAKE(MIDI_CountEvts);
    FAKE(Master_GetPlayRate);
    FAKE(Master_GetTempo);
    FAKE(OnPlayButton);
    FAKE(OnStopButton);
    FAKE(OnStopButtonEx);
    FAKE(PreventUIRefresh);
    FAKE(SelectProjectInstance);
    FAKE(SetCurrentBPM);
    FAKE(SetEditCurPos);
    FAKE(SetEditCurPos2);
    FAKE(SetTempoTimeSigMarker);
    FAKE(ShowConsoleMsg);
    FAKE(TakeIsMIDI);
    FAKE(TimeMap2_beatsToTime);
    FAKE(TimeMap2_timeToBeats);
    FAKE(TimeMap2_timeToQN);
    FAKE(TimeMap_GetTimeSigAtTime);
    FAKE(UpdateTimeline);
    FAKE(ValidatePtr2);
    FAKE(plugin_register);
#ifndef _WIN32
    FAKE(SetTimer);
    FAKE(KillTimer);
#endif
#undef FAKE
}

static void Advance(FakeProject* project, double seconds)
{
    if ((project->playState & 1) == 0)
    {
        return;
    }
    double previous = project->playPosition;
    double wait = std::min(seconds, project->startDelay);
    project->startDelay -= wait;
    project->reportDelay = std::max(0., project->reportDelay - seconds);
    seconds -= wait;
    if (seconds <= 0.) // no audio yet
    {
        return;
    }
    project->playPosition += seconds * project->playRate;
    if (project->repeat && previous < project->loopEnd && project->playPosition >= project->loopEnd)
    {
        project->playPosition -= project->loopEnd - project->loopStart;
    }
    project->sinceJump += seconds * project->playRate;
    bool isReported = project->reportDelay == 0.;
    project->nextBlockPosition =
        isReported ? project->playPosition : project->stalePosition + (0.01 * project->playRate);
    if (project->queuedRegion == 0)
    {
        return;
    }
    for (const FakeRegion& current : project->regions)
    {
        if (previous < current.start - 1e-9 || previous >= current.end || project->playPosition < current.end)
        {
            continue;
        }
        for (const FakeRegion& target : project->regions)
        {
            if (target.id == project->queuedRegion)
            {
                project->sinceJump = project->playPosition - current.end;
                project->jumpEnd = current.end;
                project->playPosition = target.start + project->sinceJump;
            }
        }
        project->nextBlockPosition = project->playPosition;
        project->queuedRegion = 0;
        return;
    }
}

void AdvancePlayback(double seconds)
{
    Advance(&fakeReaper, seconds);
    for (std::pair<const int, FakeProject>& other : fakeReaper.otherProjects)
    {
        Advance(&other.second, seconds);
    }
}

void ShowProject(int id)
{
    if (id == fakeReaper.projectId)
    {
        return;
    }
    FakeProject* current = &fakeReaper;
    fakeReaper.otherProjects[fakeReaper.projectId] = *current;
    *current = fakeReaper.otherProjects[id];
    fakeReaper.otherProjects.erase(id);
    fakeReaper.projectId = id;
}

void CloseProject(int id)
{
    for (FakeItem* item : fakeReaper.otherProjects.at(id).items)
    {
        delete item;
    }
    fakeReaper.otherProjects.erase(id);
}
