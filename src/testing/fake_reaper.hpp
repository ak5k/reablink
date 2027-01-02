#pragma once

#include <map>
#include <string>
#include <vector>

struct FakeMarker
{
    double time;
    double bpm;
    int numerator; // 0 continues the previous time signature
    int denominator;
    bool linear;
};

struct FakeRegion
{
    int id;
    double start;
    double end;
    std::string name;
};

struct FakeItem
{
    double start;
    double end;
    class MediaTrack* track;
    int eventCount;
    bool isMidi;
    int takeCount = 1;
};

struct FakeProject
{
    double projectBpm = 120.;
    int projectNumerator = 4;
    int projectDenominator = 4;
    std::vector<FakeMarker> markers;
    std::vector<FakeRegion> regions;
    std::vector<FakeItem*> items;
    int trackCount = 1;
    int nextRegionId = 1;

    int playState = 0;
    double playPosition = 0.;
    double nextBlockPosition = 0.; // stays at the previous playback's value until audio runs
    double cursor = 0.;
    double jumpEnd = 0.;     // of the region that playback left last
    double sinceJump = 1.;   // in project time
    double startDelay = 0.;  // until the first buffer that begins after OnPlayButton
    double reportDelay = 0.; // until GetPlayPosition2 shows the start
    double stalePosition = 0.;
    double playRate = 1.;
    double length = 0.;
    bool repeat = false;
    double loopStart = 0.; // the loop points, which repeat uses
    double loopEnd = 0.;
    double selectionStart = 0.; // the time selection; REAPER keeps both the same only while they are linked
    double selectionEnd = 0.;
    int queuedRegion = 0;
};

// Models what REAPER 7.86 was measured to do: OnPlayButton and OnStopButton take effect at once,
// playback starts in the next audio buffer, GetPlayPosition2 shows the previous playback for about
// 20 ms after a start and moves one more buffer there, GoToRegion waits for the end of the region at that position and
// jumps at once when there is none,
// GetPlayPosition follows it by the output latency, also across a jump between regions, a 0/0 time signature removes
// the marker's own one, the first marker of a project brings one with the project's tempo at 0 s, a tempo change keeps
// the cursor and later markers and regions at their musical position, and a project keeps playing when another tab is
// shown. The project in the current tab is the base, so tests reach it directly.
struct FakeReaper : FakeProject
{
    int projectId = 1;
    std::map<int, FakeProject> otherProjects; // open in other tabs, by id

    int playRateChangeCount = 0;
    double outputLatency = 0.;
    std::map<int, bool> toggleStates; // by action
    int stopCount = 0;
    int playCount = 0;
    int redrawCount = 0;
    int enumeratedCount = 0; // markers and regions looked at
    int tempoReadCount = 0;

    std::map<std::string, void*> registered;
    int registerCount = 0;
    bool registerFails = false;
    std::string console;
    int audioHookCount = 0;
    bool audioHookFails = false;
    bool isAudioRunning = true;
    // NOLINTNEXTLINE(readability-identifier-naming): a name of the REAPER SDK
    struct audio_hook_register_t* audioHook = nullptr;
    int timerCount = 0;
    bool timerFails = false;
    void* timerCallback = nullptr;
    unsigned timerId = 0; // of the latest timer
};

extern FakeReaper fakeReaper;

void ResetFakeReaper();
void AdvancePlayback(double seconds);
// REAPER's timer runs every few milliseconds, and its calls take a while. Link counts microseconds, and ignores a start
// or stop that is not later than the last one, so the clock has to move between two of them.
void PassTime();
void RunTimer();          // one tick, when a timer is set
void ShowProject(int id); // switches tabs, and opens a new project for a new id
void CloseProject(int id);
