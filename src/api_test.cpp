#include "api.hpp"

#include "testing/fake_reaper.hpp"

#include <WDL/wdltypes.h>
#include <reaper_plugin.h>
#include <reaper_plugin_functions.h>
#include <gtest/gtest.h>
#include <chrono>
#include <limits>
#include <locale.h>
#include <math.h>
#include <string.h>
#include <thread>

struct PublishedFunction
{
    const char* name;
    const char* returnType;
    const char* parameterTypes;
    const char* parameterNames;
};

// The ReaScript API as released in v0.5.7. Scripts depend on it: add functions, never change these.
// Only a misleading parameter name may be corrected: scripts pass arguments by position. Keep suffixes such as Out,
// which REAPER gives a meaning.
static const PublishedFunction PUBLISHED_FUNCTIONS[] = {
    {        "GetAudioBufferTimingInfo",   "void",      "int*,double*,double*",                "lenOut,srateOut,timeOut"},
    {                   "GetBeatAtTime", "double",             "double,double",                           "time,quantum"},
    {                     "GetClockNow", "double",                          "",                                       ""},
    {                      "GetEnabled",   "bool",                          "",                                       ""},
    {                       "GetMaster",   "bool",                          "",                                       ""},
    {                     "GetNumPeers",    "int",                          "",                                       ""},
    {                  "GetPhaseAtTime", "double",             "double,double",                           "time,quantum"},
    {                      "GetPlaying",   "bool",                          "",                                       ""},
    {                       "GetPuppet",   "bool",                          "",                                       ""},
    {                      "GetQuantum", "double",                          "",                                       ""},
    {         "GetStartStopSyncEnabled",   "bool",                          "",                                       ""},
    {                        "GetTempo", "double",                          "",                                       ""},
    {                   "GetTimeAtBeat", "double",             "double,double",                           "beat,quantum"},
    {               "GetTimeForPlaying", "double",                          "",                                       ""},
    {               "GetTimelineOffset", "double",                          "",                                       ""},
    {                      "GetVersion", "double",                          "",                                       ""},
    {"SetBeatAtStartPlayingTimeRequest",   "void",             "double,double",                           "beat,quantum"},
    {              "SetBeatAtTimeForce",   "void",      "double,double,double",                      "beat,time,quantum"},
    {            "SetBeatAtTimeRequest",   "void",      "double,double,double",                      "beat,time,quantum"},
    {     "SetCaptureTransportCommands",   "void",                      "bool",                                 "enable"},
    {                      "SetEnabled",   "void",                      "bool",                                 "enable"},
    {                 "SetLaunchOffset",   "void",                    "double",                                 "offset"},
    {                       "SetMaster",   "void",                      "bool",                                 "enable"},
    {                      "SetPlaying",   "void",               "bool,double",                           "playing,time"},
    {  "SetPlayingAndBeatAtTimeRequest",   "void", "bool,double,double,double",              "playing,time,beat,quantum"},
    {                       "SetPuppet",   "void",                "bool,bool*", "enable,localTempoPushEnabledInOptional"},
    {                      "SetQuantum",   "void",                    "double",                                "quantum"},
    {         "SetStartStopSyncEnabled",   "void",                      "bool",                                 "enable"},
    {                        "SetTempo",   "void",                    "double",                                    "bpm"},
    {                  "SetTempoAtTime",   "void",             "double,double",                               "bpm,time"},
    {                       "StartStop",   "void",                          "",                                       ""},
};

// The audio callback runs under the realtime sanitizer in the rtsan build: no allocations, locks or waits.
#if defined(__has_feature)
#if __has_feature(realtime_sanitizer)
#define REALTIME [[clang::nonblocking]]
#endif
#endif
#ifndef REALTIME
#define REALTIME
#endif

static void RunAudioHook(audio_hook_register_t* hook, bool isPost, int length) noexcept REALTIME
{
    hook->OnAudioBuffer(isPost, length, 48000., hook);
}

class ApiTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ResetFakeReaper();
        reablink::Init();
    }

    void TearDown() override
    {
        reablink::Shutdown();
    }

    template <typename Function>
    Function* get(const char* name)
    {
        return (Function*)fakeReaper.registered[std::string("API_Blink_") + name];
    }

    static void runBuffer(int length)
    {
        audio_hook_register_t* hook = fakeReaper.audioHook;
        ASSERT_NE(hook, nullptr);
        RunAudioHook(hook, false, length);
        RunAudioHook(hook, true, length);
    }

    static bool runCommand(int command)
    {
        return ((bool (*)(int, int))fakeReaper.registered["hookcommand"])(command, 0);
    }

    // Link's thread starts a new session after it was enabled, which brings the old tempo back for a moment.
    double waitForTempo(double bpm)
    {
        double tempo = get<double()>("GetTempo")();
        for (int i = 0; i < 5000 && fabs(tempo - bpm) > 1e-3; i++)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            tempo = get<double()>("GetTempo")();
        }
        return tempo;
    }

    // Waits until the last buffer, one sample long, is old.
    static void stopAudio()
    {
        runBuffer(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
};

TEST_F(ApiTest, PublishedFunctionsAreUnchanged)
{
    for (const PublishedFunction& published : PUBLISHED_FUNCTIONS)
    {
        SCOPED_TRACE(published.name);
        std::string name = published.name;
        EXPECT_NE(fakeReaper.registered["API_Blink_" + name], nullptr);
        EXPECT_NE(fakeReaper.registered["APIvararg_Blink_" + name], nullptr);
        const char* definition = (const char*)fakeReaper.registered["APIdef_Blink_" + name];
        ASSERT_NE(definition, nullptr);
        EXPECT_STREQ(definition, published.returnType);
        definition += strlen(definition) + 1;
        EXPECT_STREQ(definition, published.parameterTypes);
        definition += strlen(definition) + 1;
        EXPECT_STREQ(definition, published.parameterNames);
        definition += strlen(definition) + 1;
        EXPECT_GT(strlen(definition), 0u);
    }
}

// A comma as the decimal separator must not change the number: 0.4.0 is 0.4 everywhere.
TEST_F(ApiTest, VersionDoesNotDependOnTheDecimalSeparator)
{
    double version = get<double()>("GetVersion")();
    EXPECT_GT(version, 0.) << "The build found no version tag.";
    // NOLINTBEGIN(concurrency-mt-unsafe): nothing else runs here
    if (!setlocale(LC_NUMERIC, "fi-FI") && !setlocale(LC_NUMERIC, "fi_FI.UTF-8"))
    {
        GTEST_SKIP() << "This system has no locale with a decimal comma.";
    }
    double versionWithComma = get<double()>("GetVersion")();
    setlocale(LC_NUMERIC, "C");
    // NOLINTEND(concurrency-mt-unsafe)
    EXPECT_EQ(versionWithComma, version);
}

TEST_F(ApiTest, FailedRegistrationsAreReported)
{
    EXPECT_EQ(fakeReaper.console, "");
    reablink::Shutdown();
    fakeReaper.registerFails = true;
    reablink::Init();
    EXPECT_NE(fakeReaper.console.find("Blink_GetTempo"), std::string::npos);
    EXPECT_NE(fakeReaper.console.find("projectconfig"), std::string::npos);
}

TEST_F(ApiTest, CapturingCanBeTriedAgain)
{
    fakeReaper.registerFails = true;
    get<void(bool)>("SetCaptureTransportCommands")(true);
    fakeReaper.registerFails = false;
    get<void(bool)>("SetCaptureTransportCommands")(true);
    EXPECT_NE(fakeReaper.registered["hookcommand"], nullptr);
}

TEST_F(ApiTest, ShutdownUnregistersEverything)
{
    get<void(bool)>("SetCaptureTransportCommands")(true);
    get<void(bool)>("SetEnabled")(true);
    reablink::Shutdown();
    EXPECT_TRUE(fakeReaper.registered.empty());
    EXPECT_EQ(fakeReaper.audioHookCount, 0);
    EXPECT_EQ(fakeReaper.timerCount, 0);
}

TEST_F(ApiTest, TimerRunsOnlyWhileEnabled)
{
    get<void(bool)>("SetEnabled")(true);
    EXPECT_EQ(fakeReaper.timerCount, 1);
    runBuffer(48000);
    get<void()>("StartStop")();
    EXPECT_FALSE(get<bool()>("GetPlaying")());
    RunTimer();
    EXPECT_TRUE(get<bool()>("GetPlaying")());

    get<void(bool)>("SetEnabled")(false);
    EXPECT_EQ(fakeReaper.timerCount, 0);
}

static int tickCount = 0;

static double RunMessagesInTick()
{
    tickCount++;
    if (tickCount == 1)
    {
        RunTimer();
    }
    return 0.;
}

TEST_F(ApiTest, TickInsideATickIsSkipped)
{
    get<void(bool)>("SetEnabled")(true);
    GetOutputLatency = RunMessagesInTick;
    tickCount = 0;
    RunTimer();
    EXPECT_EQ(tickCount, 1);
    RunTimer();
    EXPECT_EQ(tickCount, 2);
}

// REAPER tells control surfaces about a start before OnPlayButton returns, and they can call us.
static void PlayAndDisable()
{
    fakeReaper.playState = 1;
    PassTime();
    ((void (*)(bool))fakeReaper.registered["API_Blink_SetEnabled"])(false);
}

static void PlayAndTurnPuppetOff()
{
    fakeReaper.playState = 1;
    PassTime();
    ((void (*)(bool, bool*))fakeReaper.registered["API_Blink_SetPuppet"])(false, nullptr);
}

// Link counts microseconds, and ignores a start or stop that is not later than the one before.
TEST_F(ApiTest, NoStartOrStopGetsLostWhenTheyComeAtOnce)
{
    void (*setPlaying)(bool, double) = get<void(bool, double)>("SetPlaying");
    bool (*getPlaying)() = get<bool()>("GetPlaying");
    int lostCount = 0;
    for (int i = 0; i < 1000; i++)
    {
        bool isPlaying = i % 2 == 0;
        setPlaying(isPlaying, 1.);
        if (getPlaying() != isPlaying)
        {
            lostCount++;
        }
    }
    EXPECT_EQ(lostCount, 0);
}

TEST_F(ApiTest, DisablingInsideATickWaitsForItsEnd)
{
    get<void(bool, bool*)>("SetPuppet")(true, nullptr);
    get<void(bool)>("SetEnabled")(true);
    get<void()>("StartStop")();
    OnPlayButton = PlayAndDisable;
    RunTimer();
    EXPECT_FALSE(get<bool()>("GetEnabled")());
    EXPECT_FALSE(get<bool()>("GetPlaying")()); // the tick's session state must not come after the stop
    EXPECT_EQ(fakeReaper.timerCount, 0);
    EXPECT_EQ(fakeReaper.playState, 1); // REAPER's transport keeps running
}

TEST_F(ApiTest, TurningPuppetOffInsideATickWaitsForItsEnd)
{
    get<void(bool, bool*)>("SetPuppet")(true, nullptr);
    get<void(bool)>("SetEnabled")(true);
    get<void()>("StartStop")();
    OnPlayButton = PlayAndTurnPuppetOff;
    RunTimer();
    EXPECT_FALSE(get<bool()>("GetPuppet")());

    get<void(bool, double)>("SetPlaying")(false, get<double()>("GetClockNow")());
    RunTimer();
    get<void(bool, bool*)>("SetPuppet")(true, nullptr);
    RunTimer();
    EXPECT_TRUE(get<bool()>("GetPlaying")()); // REAPER still plays, which a new Puppet notices
}

TEST_F(ApiTest, TickSchedulesForTheNextBuffer)
{
    get<void(bool)>("SetEnabled")(true);
    fakeReaper.outputLatency = 0.5;
    runBuffer(48000); // long, but the latest one
    int length = 0;
    double sampleRate = 0.;
    double startTime = 0.;
    get<void(int*, double*, double*)>("GetAudioBufferTimingInfo")(&length, &sampleRate, &startTime);
    get<void()>("StartStop")();
    RunTimer();
    EXPECT_NEAR(get<double()>("GetTimeForPlaying")(), startTime + 1. + 0.5, 1e-5);
}

TEST_F(ApiTest, TickUsesTheClockOnceAudioStops)
{
    get<void(bool)>("SetEnabled")(true);
    stopAudio();
    double time = get<double()>("GetClockNow")();
    get<void()>("StartStop")();
    RunTimer();
    EXPECT_GE(get<double()>("GetTimeForPlaying")(), time);
    EXPECT_LE(get<double()>("GetTimeForPlaying")(), get<double()>("GetClockNow")());
}

TEST_F(ApiTest, TickUsesTheClockAsSoonAsReaperClosesAudio)
{
    get<void(bool)>("SetEnabled")(true);
    runBuffer(48000);
    fakeReaper.isAudioRunning = false;
    get<void()>("StartStop")();
    RunTimer();
    EXPECT_LE(get<double()>("GetTimeForPlaying")(), get<double()>("GetClockNow")());
}

TEST_F(ApiTest, PhaseIsMeasuredOnlyWhileAudioRuns)
{
    get<void(bool, bool*)>("SetPuppet")(true, nullptr);
    get<void(bool)>("SetEnabled")(true);
    fakeReaper.playState = 1;
    stopAudio();
    for (int i = 0; i < 3; i++)
    {
        fakeReaper.nextBlockPosition += 0.1;
        RunTimer();
    }
    EXPECT_EQ(get<double()>("GetTimelineOffset")(), 0.);
    runBuffer(48000);
    fakeReaper.nextBlockPosition += 0.1;
    RunTimer();
    EXPECT_NE(get<double()>("GetTimelineOffset")(), 0.);
}

TEST_F(ApiTest, EnablingTwiceIsTheSameAsOnce)
{
    get<void(bool)>("SetEnabled")(true);
    get<void(bool)>("SetEnabled")(true);
    EXPECT_TRUE(get<bool()>("GetEnabled")());
    EXPECT_EQ(fakeReaper.audioHookCount, 1);
    EXPECT_EQ(fakeReaper.timerCount, 1);
    get<void(bool)>("SetEnabled")(false);
    EXPECT_FALSE(get<bool()>("GetEnabled")());
    EXPECT_EQ(fakeReaper.audioHookCount, 0);
    EXPECT_EQ(fakeReaper.timerCount, 0);
}

TEST_F(ApiTest, LinkStaysOffWithoutTheAudioHook)
{
    fakeReaper.audioHookFails = true;
    get<void(bool)>("SetEnabled")(true);
    EXPECT_FALSE(get<bool()>("GetEnabled")());
    EXPECT_EQ(fakeReaper.audioHookCount, 0);
    EXPECT_EQ(fakeReaper.timerCount, 0);

    fakeReaper.audioHookFails = false;
    get<void(bool)>("SetEnabled")(true);
    EXPECT_TRUE(get<bool()>("GetEnabled")());
}

TEST_F(ApiTest, LinkStaysOffWithoutTheTimer)
{
    fakeReaper.timerFails = true;
    get<void(bool)>("SetEnabled")(true);
    EXPECT_FALSE(get<bool()>("GetEnabled")());
    EXPECT_EQ(fakeReaper.audioHookCount, 0);

    fakeReaper.timerFails = false;
    get<void(bool)>("SetEnabled")(true);
    EXPECT_TRUE(get<bool()>("GetEnabled")());
}

TEST_F(ApiTest, DisablingStopsTheLocalSession)
{
    get<void(bool)>("SetEnabled")(true);
    get<void(bool, double)>("SetPlaying")(true, get<double()>("GetClockNow")());
    get<void(bool)>("SetEnabled")(false);
    EXPECT_FALSE(get<bool()>("GetPlaying")());
}

TEST_F(ApiTest, EnablingDropsWhatWasRequestedBefore)
{
    get<void(bool, bool*)>("SetPuppet")(true, nullptr);
    get<void()>("StartStop")();
    get<void(bool, double)>("SetPlaying")(true, get<double()>("GetClockNow")());
    get<void(bool)>("SetEnabled")(true);
    EXPECT_FALSE(get<bool()>("GetPlaying")());
    RunTimer();
    EXPECT_FALSE(get<bool()>("GetPlaying")());
    EXPECT_EQ(fakeReaper.playCount, 0);
}

TEST_F(ApiTest, StartStopSyncIsKeptWhileDisabled)
{
    EXPECT_FALSE(get<bool()>("GetStartStopSyncEnabled")());
    get<void(bool)>("SetStartStopSyncEnabled")(true);
    EXPECT_TRUE(get<bool()>("GetStartStopSyncEnabled")());
}

TEST_F(ApiTest, CapturingTwiceRegistersOneHook)
{
    int count = fakeReaper.registerCount;
    get<void(bool)>("SetCaptureTransportCommands")(true);
    get<void(bool)>("SetCaptureTransportCommands")(true);
    EXPECT_EQ(fakeReaper.registerCount, count + 1);
}

TEST_F(ApiTest, CommandsAreCapturedOnlyWhileEnabled)
{
    get<void(bool)>("SetCaptureTransportCommands")(true);
    EXPECT_FALSE(runCommand(40044));
    get<void(bool)>("SetEnabled")(true);
    EXPECT_TRUE(runCommand(40044)); // play/stop
    EXPECT_TRUE(runCommand(1016));  // stop
    EXPECT_TRUE(runCommand(41129)); // tempo up
    EXPECT_FALSE(runCommand(1013)); // record
}

TEST_F(ApiTest, CapturedCommandsWorkWithoutAudio)
{
    get<void(bool)>("SetCaptureTransportCommands")(true);
    get<void(bool, bool*)>("SetPuppet")(true, nullptr);
    get<void(bool)>("SetEnabled")(true);
    RunTimer();

    EXPECT_TRUE(runCommand(1007)); // play
    RunTimer();
    EXPECT_EQ(fakeReaper.playState, 1);
    EXPECT_EQ(fakeReaper.playCount, 1); // opens the audio device
    EXPECT_TRUE(runCommand(1016));      // stop
    RunTimer();
    EXPECT_EQ(fakeReaper.playState, 0);
    EXPECT_TRUE(runCommand(41135)); // tempo up by 10
    RunTimer();
    EXPECT_NEAR(fakeReaper.projectBpm, 130., 1e-9);
}

TEST_F(ApiTest, PlayWhilePlayingIsLeftToReaper)
{
    get<void(bool)>("SetCaptureTransportCommands")(true);
    get<void(bool, bool*)>("SetPuppet")(true, nullptr);
    get<void(bool)>("SetEnabled")(true);
    get<void(bool, double)>("SetPlaying")(true, get<double()>("GetClockNow")());
    fakeReaper.playState = 1;
    EXPECT_FALSE(runCommand(1007)); // REAPER restarts from the edit cursor
}

// The steps of a custom action all run before the next tick.
TEST_F(ApiTest, StopAndPlayInOneActionPlaysFromTheCursor)
{
    get<void(bool)>("SetCaptureTransportCommands")(true);
    get<void(bool, bool*)>("SetPuppet")(true, nullptr);
    get<void(bool)>("SetEnabled")(true);
    for (int playCount = 1; playCount <= 2; playCount++) // first while stopped, then while playing
    {
        SCOPED_TRACE(playCount);
        EXPECT_TRUE(runCommand(1016)); // stop
        fakeReaper.cursor = playCount;
        EXPECT_TRUE(runCommand(1007)); // play
        RunTimer();
        RunTimer();
        EXPECT_TRUE(get<bool()>("GetPlaying")());
        EXPECT_EQ(fakeReaper.playState, 1);
        EXPECT_EQ(fakeReaper.playCount, playCount);
        EXPECT_EQ(fakeReaper.playPosition, playCount);
    }
    EXPECT_EQ(fakeReaper.stopCount, 1);
}

TEST_F(ApiTest, LastTransportCommandOfAnActionWins)
{
    get<void(bool)>("SetCaptureTransportCommands")(true);
    get<void(bool)>("SetEnabled")(true);
    runCommand(1007); // play
    runCommand(1016); // stop
    RunTimer();
    RunTimer();
    EXPECT_FALSE(get<bool()>("GetPlaying")());
    runCommand(40044); // play/stop
    runCommand(40044);
    RunTimer();
    RunTimer();
    EXPECT_FALSE(get<bool()>("GetPlaying")());
    runCommand(1016);
    runCommand(40044);
    RunTimer();
    RunTimer();
    EXPECT_TRUE(get<bool()>("GetPlaying")());
}

TEST_F(ApiTest, TempoCommandsOfAnActionAddUp)
{
    get<void(bool)>("SetCaptureTransportCommands")(true);
    get<void(bool)>("SetEnabled")(true);
    runCommand(41135); // up by 10
    runCommand(41135);
    runCommand(41129); // up by 1
    RunTimer();
    EXPECT_NEAR(waitForTempo(141.), 141., 1e-3);

    for (int i = 0; i < 20; i++)
    {
        runCommand(41136); // down by 10, to Link's lowest tempo
    }
    runCommand(41135);
    RunTimer();
    EXPECT_NEAR(waitForTempo(30.), 30., 1e-3);
}

// The session has no pause, so a paused REAPER is already stopped for it.
TEST_F(ApiTest, StopReachesAPausedReaper)
{
    get<void(bool)>("SetCaptureTransportCommands")(true);
    get<void(bool)>("SetEnabled")(true);
    fakeReaper.playState = 2;
    EXPECT_TRUE(runCommand(1016)); // without Puppet, REAPER is left alone
    get<void(bool, bool*)>("SetPuppet")(true, nullptr);
    EXPECT_FALSE(runCommand(1016));
    fakeReaper.playState = 6; // a paused recording
    EXPECT_FALSE(runCommand(1016));
    fakeReaper.playState = 1;
    EXPECT_TRUE(runCommand(1016));
}

// For example, while another program uses the audio device
static void IgnorePlay()
{
}

TEST_F(ApiTest, PlayStartsAReaperThatDidNotLaunch)
{
    get<void(bool)>("SetCaptureTransportCommands")(true);
    get<void(bool, bool*)>("SetPuppet")(true, nullptr);
    get<void(bool)>("SetEnabled")(true);
    get<void(bool, double)>("SetPlaying")(true, get<double()>("GetClockNow")());
    OnPlayButton = IgnorePlay;
    RunTimer();
    RunTimer();
    EXPECT_TRUE(get<bool()>("GetPlaying")());
    EXPECT_FALSE(runCommand(1007));
}

TEST_F(ApiTest, PlayWithoutPuppetNeverReachesReaper)
{
    get<void(bool)>("SetCaptureTransportCommands")(true);
    get<void(bool)>("SetEnabled")(true);
    double startTime = get<double()>("GetClockNow")();
    get<void(bool, double)>("SetPlaying")(true, startTime);
    EXPECT_TRUE(runCommand(1007));
    fakeReaper.playState = 1; // started by a script
    EXPECT_TRUE(runCommand(1007));
    RunTimer();
    EXPECT_TRUE(get<bool()>("GetPlaying")());
    EXPECT_NEAR(get<double()>("GetTimeForPlaying")(), startTime, 1e-5); // the session doesn't restart
}

TEST_F(ApiTest, BufferTimingStaysReadableAfterDisabling)
{
    get<void(bool)>("SetEnabled")(true);
    runBuffer(480);
    get<void(bool)>("SetEnabled")(false);

    int length = 0;
    double sampleRate = 0.;
    double startTime = 0.;
    get<void(int*, double*, double*)>("GetAudioBufferTimingInfo")(&length, &sampleRate, &startTime);
    EXPECT_EQ(length, 480);
    EXPECT_EQ(sampleRate, 48000.);
    EXPECT_GT(startTime, 0.);
}

TEST_F(ApiTest, ModesAndQuantumRoundTrip)
{
    get<void(bool, bool*)>("SetPuppet")(true, nullptr);
    EXPECT_TRUE(get<bool()>("GetPuppet")());
    get<void(bool)>("SetMaster")(true);
    EXPECT_TRUE(get<bool()>("GetMaster")());
    get<void(double)>("SetQuantum")(3.);
    EXPECT_EQ(get<double()>("GetQuantum")(), 3.);
}

// Numbers that a script can pass by mistake
static const double ODD_NUMBERS[] = {
    std::numeric_limits<double>::quiet_NaN(),
    std::numeric_limits<double>::infinity(),
    -std::numeric_limits<double>::infinity(),
    1e300,
    -1e300,
    1e13, // seconds, more than 64 bits of microseconds hold
};

static const double ODD_QUANTUMS[] = {
    std::numeric_limits<double>::quiet_NaN(),
    std::numeric_limits<double>::infinity(),
    1e300,
    1e9,
    1e-9, // less than Link's resolution
    0.,
    -4.,
};

TEST_F(ApiTest, OddTemposChangeNothing)
{
    get<void(double)>("SetQuantum")(4.); // begins the session
    double tempo = get<double()>("GetTempo")();
    double infinity = std::numeric_limits<double>::infinity();
    for (double number : {std::numeric_limits<double>::quiet_NaN(), infinity, -infinity, 1e300, -1e300})
    {
        SCOPED_TRACE(number);
        get<void(double)>("SetTempo")(number);
        get<void(double, double)>("SetTempoAtTime")(number, 1.);
        EXPECT_EQ(get<double()>("GetTempo")(), tempo);
    }
}

TEST_F(ApiTest, TempoIsLimitedToLinksRange)
{
    double tempos[][2] = {
        {5000., 999.},
        {  1e9, 999.},
        {   1.,  20.},
        {   0.,  20.},
        {  -1.,  20.},
    };
    for (double* tempo : tempos)
    {
        SCOPED_TRACE(tempo[0]);
        reablink::Shutdown(); // Link repeats an earlier tempo for a moment, so each one gets its own session
        reablink::Init();
        get<void(double)>("SetTempo")(tempo[0]);
        EXPECT_EQ(get<double()>("GetTempo")(), tempo[1]);
    }
}

TEST_F(ApiTest, OddTimesBeatsAndQuantumsChangeNothing)
{
    get<void(double)>("SetQuantum")(4.); // begins the session
    double tempo = get<double()>("GetTempo")();
    double beat = get<double(double, double)>("GetBeatAtTime")(10., 4.);
    auto expectNoChange = [&]
    {
        EXPECT_EQ(get<double()>("GetTempo")(), tempo);
        EXPECT_EQ(get<double(double, double)>("GetBeatAtTime")(10., 4.), beat);
        EXPECT_FALSE(get<bool()>("GetPlaying")());
    };
    for (double number : ODD_NUMBERS)
    {
        SCOPED_TRACE(number);
        get<void(double, double)>("SetTempoAtTime")(90., number);
        get<void(double, double, double)>("SetBeatAtTimeRequest")(number, 1., 4.);
        get<void(double, double, double)>("SetBeatAtTimeRequest")(1., number, 4.);
        get<void(double, double, double)>("SetBeatAtTimeForce")(number, 1., 4.);
        get<void(double, double, double)>("SetBeatAtTimeForce")(1., number, 4.);
        get<void(bool, double)>("SetPlaying")(true, number);
        get<void(bool, double, double, double)>("SetPlayingAndBeatAtTimeRequest")(true, number, 1., 4.);
        get<void(bool, double, double, double)>("SetPlayingAndBeatAtTimeRequest")(true, 1., number, 4.);
        expectNoChange();
    }
    for (double quantum : ODD_QUANTUMS)
    {
        SCOPED_TRACE(quantum);
        get<void(double, double, double)>("SetBeatAtTimeRequest")(1., 1., quantum);
        get<void(double, double, double)>("SetBeatAtTimeForce")(1., 1., quantum);
        get<void(bool, double, double, double)>("SetPlayingAndBeatAtTimeRequest")(true, 1., 1., quantum);
        expectNoChange();
    }
    get<void(bool, double)>("SetPlaying")(true, 1.);
    for (double number : ODD_NUMBERS)
    {
        get<void(double, double)>("SetBeatAtStartPlayingTimeRequest")(number, 4.);
    }
    for (double quantum : ODD_QUANTUMS)
    {
        get<void(double, double)>("SetBeatAtStartPlayingTimeRequest")(1., quantum);
    }
    EXPECT_EQ(get<double(double, double)>("GetBeatAtTime")(10., 4.), beat);
}

TEST_F(ApiTest, GettersReturnZeroForOddNumbers)
{
    get<void(double, double, double)>("SetBeatAtTimeForce")(1., 1., 4.);
    for (double number : ODD_NUMBERS)
    {
        SCOPED_TRACE(number);
        EXPECT_EQ(get<double(double, double)>("GetBeatAtTime")(number, 4.), 0.);
        EXPECT_EQ(get<double(double, double)>("GetPhaseAtTime")(number, 4.), 0.);
        EXPECT_EQ(get<double(double, double)>("GetTimeAtBeat")(number, 4.), 0.);
    }
    for (double quantum : ODD_QUANTUMS)
    {
        SCOPED_TRACE(quantum);
        EXPECT_EQ(get<double(double, double)>("GetBeatAtTime")(1.1, quantum), 0.);
        EXPECT_EQ(get<double(double, double)>("GetPhaseAtTime")(1.1, quantum), 0.);
        EXPECT_EQ(get<double(double, double)>("GetTimeAtBeat")(1.1, quantum), 0.);
    }
    EXPECT_NE(get<double(double, double)>("GetBeatAtTime")(1.1, 4.), 0.);
    EXPECT_NE(get<double(double, double)>("GetPhaseAtTime")(1.1, 4.), 0.);
    EXPECT_NE(get<double(double, double)>("GetTimeAtBeat")(1.1, 4.), 0.);
}

TEST_F(ApiTest, OddQuantumsAreIgnored)
{
    get<void(double)>("SetQuantum")(3.);
    for (double quantum : ODD_QUANTUMS)
    {
        SCOPED_TRACE(quantum);
        get<void(double)>("SetQuantum")(quantum);
        EXPECT_EQ(get<double()>("GetQuantum")(), 3.);
    }
}

TEST_F(ApiTest, LargestNumbersStillWork)
{
    get<void(double, double, double)>("SetBeatAtTimeForce")(-1e10, 1e10, 1e4);
    EXPECT_NEAR(get<double(double, double)>("GetBeatAtTime")(1e10, 1e4), -1e10, 1e-3);
    EXPECT_NEAR(get<double(double, double)>("GetTimeAtBeat")(-1e10, 1e4), 1e10, 1e-3);
}

TEST_F(ApiTest, GettersDontCreateTheSession)
{
    fakeReaper.projectBpm = 90.;
    int length = 0;
    double sampleRate = 0.;
    double startTime = 0.;
    get<void(int*, double*, double*)>("GetAudioBufferTimingInfo")(&length, &sampleRate, &startTime);
    EXPECT_EQ(get<double(double, double)>("GetBeatAtTime")(1., 4.), 0.);
    EXPECT_GT(get<double()>("GetClockNow")(), 0.);
    EXPECT_FALSE(get<bool()>("GetEnabled")());
    EXPECT_FALSE(get<bool()>("GetMaster")());
    EXPECT_EQ(get<int()>("GetNumPeers")(), 0);
    EXPECT_EQ(get<double(double, double)>("GetPhaseAtTime")(1., 4.), 0.);
    EXPECT_FALSE(get<bool()>("GetPlaying")());
    EXPECT_FALSE(get<bool()>("GetPuppet")());
    EXPECT_EQ(get<double()>("GetQuantum")(), 4.);
    EXPECT_FALSE(get<bool()>("GetStartStopSyncEnabled")());
    EXPECT_EQ(get<double()>("GetTempo")(), 90.);
    EXPECT_EQ(get<double(double, double)>("GetTimeAtBeat")(1., 4.), 0.);
    EXPECT_EQ(get<double()>("GetTimeForPlaying")(), 0.);
    EXPECT_EQ(get<double()>("GetTimelineOffset")(), 0.);
    get<void()>("StartStop")(); // nothing to start yet

    fakeReaper.projectBpm = 100.;
    get<void(double)>("SetQuantum")(3.);
    fakeReaper.projectBpm = 110.;
    EXPECT_EQ(get<double()>("GetTempo")(), 100.); // the session began with the setter
}
