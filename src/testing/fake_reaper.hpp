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
};

// Models what REAPER 7.86 was measured to do: OnPlayButton and OnStopButton take effect at once,
// playback starts in the next audio buffer, GetPlayPosition2 lags behind a start, a 0/0 time signature removes the
// marker's own one, and a tempo change keeps the cursor and later markers and regions at their musical position.
struct FakeReaper
{
    double projectBpm = 120.;
    std::vector<FakeMarker> markers;
    std::vector<FakeRegion> regions;
    std::vector<FakeItem*> items;
    int trackCount = 1;
    int nextRegionId = 1;

    int playState = 0;
    double playPosition = 0.;
    double nextBlockPosition = 0.; // stays at the previous playback's value until audio runs
    double cursor = 0.;
    double startDelay = 0.; // until the first buffer that begins after OnPlayButton
    double playRate = 1.;
    int playRateChangeCount = 0;
    double outputLatency = 0.;
    double length = 0.;
    bool repeat = false;
    double loopStart = 0.;
    double loopEnd = 0.;
    std::map<int, bool> toggleStates; // by action
    int queuedRegion = 0;
    int stopCount = 0;
    int playCount = 0;
    int redrawCount = 0;
    int enumeratedCount = 0; // markers and regions looked at

    std::map<std::string, void*> registered;
    int registerCount = 0;
    int audioHookCount = 0;
    bool audioHookFails = false;
    bool isAudioRunning = true;
    struct audio_hook_register_t* audioHook = nullptr;
    int timerCount = 0;
    bool timerFails = false;
    void* timerCallback = nullptr;
    unsigned timerId = 0; // of the latest timer
};

extern FakeReaper fakeReaper;

void ResetFakeReaper();
void AdvancePlayback(double seconds);
void RunTimer(); // one tick, when a timer is set
