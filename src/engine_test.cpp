#include "engine.hpp"

#include "testing/fake_reaper.hpp"

#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>
#include <memory>
#include <WDL/wdltypes.h>
#include <reaper_plugin_functions.h>

using reablink::Engine;
using reablink::TickInput;
typedef ableton::Link::SessionState SessionState;

static const double TICK = 0.012;
static const double BUFFER = 0.01;

// Every tick runs under the realtime sanitizer in the rtsan build: no allocations, locks or waits.
#if defined(__has_feature)
#if __has_feature(realtime_sanitizer)
#define REALTIME [[clang::nonblocking]]
#endif
#endif
#ifndef REALTIME
#define REALTIME
#endif

static bool Tick(Engine* engine, const TickInput& input, SessionState* session) noexcept REALTIME
{
    return engine->tick(input, session);
}

class EngineTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ResetFakeReaper();
        now = std::chrono::microseconds(1000000);
        connect(0);
    }

    void TearDown() override
    {
        ResetFakeReaper(); // frees its items
    }

    // A session at 120 BPM whose beat 0 is now
    void connect(int peers)
    {
        numPeers = peers;
        ableton::link::ApiState state;
        state.timeline = {ableton::link::Tempo(120.), ableton::link::Beats(0.), now};
        session = std::make_unique<SessionState>(state, peers > 0);
    }

    void run(int ticks)
    {
        for (int i = 0; i < ticks; i++)
        {
            runAfter(12);
        }
    }

    void runAfter(int milliseconds)
    {
        now += std::chrono::milliseconds(milliseconds);
        AdvancePlayback(milliseconds / 1000.);
        double position = fakeReaper.nextBlockPosition + positionError + positionNoise;
        TickInput input = {now, now, BUFFER, position, positionError == 0., numPeers};
        sessionChanged = Tick(&engine, input, session.get());
    }

    void followSession()
    {
        engine.setPuppet(true);
        run(1);
    }

    // Puppet in a playing session, with REAPER ahead of it by offset seconds
    void followPlaying(double offset)
    {
        connect(1);
        session->setIsPlaying(true, now);
        fakeReaper.playState = 1;
        fakeReaper.playPosition = 2. + offset;
        engine.setPuppet(true);
    }

    static void setTwoTempos()
    {
        fakeReaper.markers = {
            {0., 120., 4, 4, false},
            {8.,  90., 4, 4, false},
        };
    }

    void startCountIn()
    {
        session->setIsPlaying(true, now);
        run(10);
        ASSERT_EQ(fakeReaper.regions.size(), 2u);
    }

    // The user presses play or record.
    void startLocally(int playState)
    {
        fakeReaper.playState = playState;
        fakeReaper.playPosition = fakeReaper.cursor;
        run(5);
    }

    Engine engine;
    std::unique_ptr<SessionState> session;
    std::chrono::microseconds now{0};
    int numPeers{0};
    bool sessionChanged{false}; // by the last tick
    double positionNoise{0.};
    double positionError{0.}; // of a position read while REAPER processes a buffer
};

TEST_F(EngineTest, LocalPlaybackStartsTheSession)
{
    followSession();
    fakeReaper.playState = 1;
    run(3);
    EXPECT_TRUE(session->isPlaying());
    EXPECT_EQ(fakeReaper.playState, 1);
}

TEST_F(EngineTest, LocalRecordingKeepsRunning)
{
    followSession();
    fakeReaper.playState = 5;
    run(3);
    EXPECT_TRUE(session->isPlaying());
    EXPECT_EQ(fakeReaper.playState, 5);
}

TEST_F(EngineTest, EnablingPuppetWhilePlayingDoesNotTouchTheTransport)
{
    fakeReaper.playState = 1;
    fakeReaper.playPosition = 3.3;
    followSession();
    run(3);
    EXPECT_EQ(fakeReaper.playState, 1);
    EXPECT_EQ(fakeReaper.playCount, 0);
    EXPECT_NEAR(fakeReaper.playPosition, 3.3 + (3 * TICK) + TICK, 1e-9);
}

TEST_F(EngineTest, EnablingPuppetWhileBothPlayDoesNotRelaunch)
{
    connect(1);
    session->setIsPlaying(true, now);
    fakeReaper.playState = 1;
    followSession();
    EXPECT_EQ(fakeReaper.playCount, 0);
}

TEST_F(EngineTest, LocalStopStopsTheSession)
{
    followSession();
    fakeReaper.playState = 1;
    run(3);
    fakeReaper.playState = 0;
    run(2);
    EXPECT_FALSE(session->isPlaying());
}

TEST_F(EngineTest, SessionStartsAndStopsReaper)
{
    followSession();
    engine.requestStart();
    run(2);
    EXPECT_EQ(fakeReaper.playState, 1);
    engine.requestStop();
    run(5);
    EXPECT_EQ(fakeReaper.playState, 0);
    EXPECT_FALSE(session->isPlaying());
    EXPECT_EQ(fakeReaper.stopCount, 1);
}

TEST_F(EngineTest, WithoutPuppetReaperIsLeftAlone)
{
    session->setIsPlaying(true, now);
    session->setTempo(90., now);
    run(3);
    EXPECT_EQ(fakeReaper.playState, 0);
    EXPECT_EQ(fakeReaper.projectBpm, 120.);
}

TEST_F(EngineTest, DisablingPuppetWhilePlayingLeavesNothingBehind)
{
    followSession();
    fakeReaper.playState = 1;
    run(3);
    engine.setPuppet(false);
    EXPECT_EQ(fakeReaper.playState, 1);

    fakeReaper.projectBpm = 100.;
    run(3);
    EXPECT_NEAR(session->tempo(), 120., 1e-6);

    fakeReaper.playState = 0;
    session->setIsPlaying(false, now);
    followSession();
    run(2);
    EXPECT_EQ(fakeReaper.stopCount, 0);
}

TEST_F(EngineTest, TempoEditWhileStoppedReachesTheSession)
{
    followSession();
    fakeReaper.projectBpm = 100.;
    run(1);
    EXPECT_NEAR(session->tempo(), 100., 1e-3);
}

TEST_F(EngineTest, MovingTheCursorWhileStoppedDoesNotChangeTheSessionTempo)
{
    fakeReaper.markers = {
        {0., 120., 4, 4, false},
        {8.,  90., 4, 4, false},
    };
    followSession();
    fakeReaper.cursor = 9.;
    run(2);
    EXPECT_NEAR(session->tempo(), 120., 1e-3);
}

TEST_F(EngineTest, PlayingIntoAnotherTempoReachesTheSession)
{
    fakeReaper.markers = {
        {0., 120., 4, 4, false},
        {2.,  90., 4, 4, false},
    };
    followSession();
    fakeReaper.playState = 1;
    fakeReaper.playPosition = 1.95;
    run(8);
    EXPECT_NEAR(session->tempo(), 90., 1e-3);
}

TEST_F(EngineTest, StartingInAnotherTempoReachesTheSession)
{
    connect(1);
    setTwoTempos();
    followSession();
    fakeReaper.cursor = 9.;
    run(3);
    startLocally(1);
    EXPECT_NEAR(session->tempo(), 90., 1e-3);
    EXPECT_EQ(fakeReaper.markers[1].bpm, 90.);
}

TEST_F(EngineTest, MasterRecordingInAnotherTempoReachesTheSession)
{
    connect(1);
    setTwoTempos();
    engine.setMaster(true);
    followSession();
    fakeReaper.cursor = 9.;
    run(3);
    startLocally(5);
    EXPECT_NEAR(session->tempo(), 90., 1e-3);
}

TEST_F(EngineTest, StartingWithoutTempoPushKeepsTheSessionTempo)
{
    connect(1);
    setTwoTempos();
    engine.setLocalTempoPush(false);
    followSession();
    fakeReaper.cursor = 9.;
    startLocally(1);
    EXPECT_NEAR(session->tempo(), 120., 1e-3);
}

TEST_F(EngineTest, StartFromAPeerInAnotherTempoAdoptsTheSessionTempo)
{
    connect(1);
    setTwoTempos();
    followSession();
    fakeReaper.cursor = 8.;
    run(3);
    session->setIsPlaying(true, now);
    run(200);
    EXPECT_NEAR(session->tempo(), 120., 1e-3);
    EXPECT_NEAR(fakeReaper.markers[1].bpm, 120., 1e-3);
}

TEST_F(EngineTest, UnquantizedStartFromAPeerAdoptsTheSessionTempo)
{
    fakeReaper.toggleStates[40620] = true; // external timecode synchronization
    connect(1);
    setTwoTempos();
    followSession();
    fakeReaper.cursor = 9.;
    run(3);
    session->setIsPlaying(true, now);
    run(5);
    EXPECT_NEAR(session->tempo(), 120., 1e-3);
    EXPECT_NEAR(fakeReaper.markers[1].bpm, 120., 1e-3);
}

TEST_F(EngineTest, StartingAloneInAnotherTempoReachesTheSession)
{
    setTwoTempos();
    followSession();
    fakeReaper.cursor = 9.;
    run(3);
    engine.requestStart();
    run(5);
    EXPECT_NEAR(session->tempo(), 90., 1e-3);
}

TEST_F(EngineTest, StartThatStopsAtOnceDoesNotChangeTheSessionTempo)
{
    connect(1);
    setTwoTempos();
    followSession();
    fakeReaper.cursor = 9.;
    run(3);
    fakeReaper.playState = 1;
    fakeReaper.startDelay = 1.;
    run(1); // no audio has run yet
    fakeReaper.playState = 0;
    run(3);
    EXPECT_NEAR(session->tempo(), 120., 1e-3);
}

TEST_F(EngineTest, InsertingAMarkerAtTheCursorWhileStoppedReachesTheSession)
{
    followSession();
    run(3);
    fakeReaper.markers = {
        {0., 100., 4, 4, false},
    };
    run(1);
    EXPECT_NEAR(session->tempo(), 100., 1e-3);
}

TEST_F(EngineTest, LocalTempoPushCanBeTurnedOff)
{
    engine.setLocalTempoPush(false);
    followSession();
    fakeReaper.projectBpm = 100.;
    run(2);
    EXPECT_NEAR(session->tempo(), 120., 1e-6);
}

TEST_F(EngineTest, SessionTempoChangesOnlyTheActiveMarker)
{
    fakeReaper.markers = {
        { 0., 120., 4, 4, false},
        { 8.,  90., 3, 4,  true},
        {80.,  70., 4, 4, false},
    };
    fakeReaper.cursor = 8.;
    connect(1);
    followSession();
    session->setTempo(140., now);
    run(1);
    ASSERT_EQ(fakeReaper.markers.size(), 3u);
    EXPECT_EQ(fakeReaper.markers[0].bpm, 120.);
    EXPECT_NEAR(fakeReaper.markers[1].bpm, 140., 1e-3);
    EXPECT_NEAR(fakeReaper.markers[1].time, 8., 1e-9);
    EXPECT_EQ(fakeReaper.markers[1].numerator, 3);
    EXPECT_TRUE(fakeReaper.markers[1].linear);
}

TEST_F(EngineTest, ProjectWithoutMarkersGetsNone)
{
    connect(1);
    followSession();
    session->setTempo(140., now);
    run(1);
    EXPECT_NEAR(fakeReaper.projectBpm, 140., 1e-3);
    EXPECT_TRUE(fakeReaper.markers.empty());
}

TEST_F(EngineTest, LaunchInAProjectWithoutMarkersLeavesNone)
{
    connect(1);
    fakeReaper.projectNumerator = 3;
    followSession();
    session->setTempo(140., now);
    session->setIsPlaying(true, now);
    run(20);
    EXPECT_EQ(fakeReaper.markers.size(), 2u);
    session->setTempo(150., now); // during the count-in
    run(180);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_TRUE(fakeReaper.markers.empty());
    EXPECT_NEAR(fakeReaper.projectBpm, 150., 1e-3);
    EXPECT_EQ(engine.quantum(), 3.);
}

TEST_F(EngineTest, LaunchKeepsAMarkerAddedDuringTheCountIn)
{
    connect(1);
    followSession();
    startCountIn();
    fakeReaper.markers.insert(fakeReaper.markers.begin() + 1, {1., 100., 4, 4, false});
    run(200);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_EQ(fakeReaper.markers.size(), 2u); // with the one at 0 s, whose tempo still counts
}

TEST_F(EngineTest, LoadingAProjectKeepsTheSessionTempo)
{
    connect(1);
    followSession();
    engine.forgetProject();
    fakeReaper.projectBpm = 100.;
    run(2);
    EXPECT_NEAR(session->tempo(), 120., 1e-6);
    EXPECT_NEAR(fakeReaper.projectBpm, 120., 1e-3);
}

TEST_F(EngineTest, EnablingAloneKeepsTheProjectTempo)
{
    fakeReaper.projectBpm = 97.;
    followSession();
    EXPECT_EQ(fakeReaper.projectBpm, 97.);
    EXPECT_NEAR(session->tempo(), 97., 1e-3);
}

TEST_F(EngineTest, ScriptedSessionTempoWinsOverTheProject)
{
    engine.setPuppet(true);
    session->setTempo(140., now);
    engine.followSessionTempo();
    run(1);
    EXPECT_NEAR(fakeReaper.projectBpm, 140., 1e-3);
    EXPECT_NEAR(session->tempo(), 140., 1e-3);
}

TEST_F(EngineTest, ScriptedTempoWithoutPuppetDoesNotAffectALaterMaster)
{
    connect(1);
    engine.followSessionTempo();
    run(5);
    session->setTempo(90., now); // by a peer
    engine.setMaster(true);
    followSession();
    EXPECT_EQ(fakeReaper.projectBpm, 120.);
    EXPECT_NEAR(session->tempo(), 120., 1e-3);
}

TEST_F(EngineTest, ScriptedTempoWithoutPuppetDoesNotAffectALaterPuppet)
{
    session->setTempo(90., now);
    engine.followSessionTempo();
    followSession();
    EXPECT_EQ(fakeReaper.projectBpm, 120.); // nobody to follow
}

TEST_F(EngineTest, TempoRampSurvivesPlayback)
{
    fakeReaper.markers = {
        {0., 120., 4, 4,  true},
        {4.,  60., 4, 4, false},
    };
    followSession();
    fakeReaper.playState = 1;
    run(100);
    EXPECT_TRUE(fakeReaper.markers[0].linear);
    EXPECT_EQ(fakeReaper.markers[0].bpm, 120.);
    EXPECT_LT(session->tempo(), 105.);
}

TEST_F(EngineTest, TempoChangeInTheLastLoopBeatIsAppliedAfterIt)
{
    fakeReaper.repeat = true;
    fakeReaper.loopEnd = 4.;
    connect(1);
    followSession();
    fakeReaper.playState = 1;
    fakeReaper.playPosition = 3.7;
    run(2);
    session->setTempo(130., now);
    run(2);
    EXPECT_NEAR(session->tempo(), 130., 1e-3);
    EXPECT_EQ(fakeReaper.projectBpm, 120.);
    fakeReaper.playPosition = 0.1;
    run(1);
    EXPECT_NEAR(session->tempo(), 130., 1e-3);
    EXPECT_NEAR(fakeReaper.projectBpm, 130., 1e-3);
}

// The loop points need not be linked to the time selection.
TEST_F(EngineTest, TimeSelectionIsNoLoop)
{
    fakeReaper.repeat = true;
    fakeReaper.loopEnd = 8.;
    fakeReaper.selectionEnd = 4.;
    connect(1);
    followSession();
    fakeReaper.playState = 1;
    fakeReaper.playPosition = 3.5;
    run(2);
    session->setTempo(130., now);
    run(2);
    EXPECT_NEAR(fakeReaper.projectBpm, 130., 1e-3); // at once, as the loop goes on
}

TEST_F(EngineTest, ScriptedQuantumLastsUntilTheTimeSignatureChanges)
{
    engine.setQuantum(8.);
    run(3);
    EXPECT_EQ(engine.quantum(), 8.);
    engine.setQuantum(5.);
    run(3);
    EXPECT_EQ(engine.quantum(), 5.);
    fakeReaper.markers = {
        {0., 120., 6, 8, false},
    };
    run(1);
    EXPECT_EQ(engine.quantum(), 3.);
}

TEST_F(EngineTest, QuantumFollowsTheProjectByDefault)
{
    fakeReaper.markers = {
        {0., 120., 3, 4, false},
    };
    run(1);
    EXPECT_EQ(engine.quantum(), 3.);
}

TEST_F(EngineTest, QuantumMustBePositive)
{
    engine.setQuantum(0.);
    engine.setQuantum(-1.);
    EXPECT_EQ(engine.quantum(), 4.);
}

TEST_F(EngineTest, QuantizedLaunchCountsInFromTheSessionPhase)
{
    connect(1);
    fakeReaper.length = 8.;
    followSession();
    run(82); // 83 ticks of 12 ms: 0.996 s, almost beat 2 of 4
    session->setIsPlaying(true, now);
    run(2);
    ASSERT_EQ(fakeReaper.regions.size(), 2u);
    double preroll = fakeReaper.regions[1].start;
    EXPECT_NEAR(fakeReaper.regions[1].end - preroll, 2., 1e-6);
    EXPECT_NEAR(fakeReaper.playPosition - preroll, (85 * TICK) + BUFFER, 1e-4);
}

TEST_F(EngineTest, QuantizedLaunchInSixEightCountsInQuarterNotes)
{
    connect(1);
    fakeReaper.markers = {
        {0., 120., 6, 8, false},
    };
    followSession();
    run(82);
    session->setIsPlaying(true, now);
    run(2);
    ASSERT_EQ(fakeReaper.regions.size(), 2u);
    double preroll = fakeReaper.regions[1].start;
    EXPECT_NEAR(fakeReaper.regions[1].end - preroll, 1.5, 1e-6);
    EXPECT_NEAR(fakeReaper.playPosition - preroll, (85 * TICK) + BUFFER, 1e-4);
}

TEST_F(EngineTest, IsLaunchingUntilTheLanding)
{
    connect(1);
    followSession();
    EXPECT_FALSE(engine.isLaunching());
    session->setIsPlaying(true, now);
    run(1); // prepared, but not started yet
    EXPECT_EQ(fakeReaper.playState, 0);
    EXPECT_TRUE(engine.isLaunching());
    run(100);
    EXPECT_TRUE(engine.isLaunching());
    run(100);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_FALSE(engine.isLaunching());
}

static void IgnorePlay()
{
}

TEST_F(EngineTest, IsNotLaunchingWhenReaperDidNotStart)
{
    connect(1);
    followSession();
    OnPlayButton = IgnorePlay; // for example, while another program uses the audio device
    session->setIsPlaying(true, now);
    run(3);
    EXPECT_FALSE(engine.isLaunching());
}

TEST_F(EngineTest, SlowPreparationDoesNotDelayTheLaunch)
{
    connect(1);
    followSession();
    session->setIsPlaying(true, now);
    run(1);
    now += std::chrono::microseconds(40000); // the project edits took this long
    run(1);
    ASSERT_EQ(fakeReaper.regions.size(), 2u);
    EXPECT_EQ(fakeReaper.playState, 1);
    EXPECT_NEAR(fakeReaper.playPosition - fakeReaper.regions[1].start, (3 * TICK) + 0.04 + BUFFER, 1e-4);
}

TEST_F(EngineTest, UsersPlayRateDoesNotDisturbTheCountIn)
{
    fakeReaper.playRate = 1.05;
    connect(1);
    followSession();
    session->setIsPlaying(true, now);
    run(175); // just after landing
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_NEAR(std::fmod(fakeReaper.playPosition * 2., 4.), session->phaseAtTime(now, 4.), 0.01);
    session->setIsPlaying(false, now);
    run(1);
    EXPECT_EQ(fakeReaper.playRate, 1.05);
}

TEST_F(EngineTest, StoppingBeforeThePreparedLaunchCleansUp)
{
    connect(1);
    followSession();
    session->setIsPlaying(true, now);
    run(1);
    session->setIsPlaying(false, now);
    run(2);
    EXPECT_EQ(fakeReaper.playState, 0);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_TRUE(fakeReaper.markers.empty());
}

TEST_F(EngineTest, LaunchWaitsForTheNextQuantumWhenItsEndIsTooClose)
{
    connect(1);
    followSession();
    run(158); // 1.908 s of the 2 s quantum
    session->setIsPlaying(true, now);
    run(2);
    EXPECT_EQ(fakeReaper.playState, 0);
    run(6);
    ASSERT_EQ(fakeReaper.regions.size(), 2u);
    EXPECT_EQ(fakeReaper.playState, 1);
    EXPECT_LT(fakeReaper.playPosition - fakeReaper.regions[1].start, 0.1);
    run(200);
    EXPECT_NEAR(std::fmod(fakeReaper.playPosition * 2., 4.), session->phaseAtTime(now, 4.), 0.01);
}

TEST_F(EngineTest, FutureStartCountsInAndLandsOnItsTime)
{
    connect(1); // beat 0 is now, so a quantum begins every 2 s
    std::chrono::microseconds startTime = now + std::chrono::seconds(10);
    followSession();
    session->setIsPlaying(true, startTime);
    while (now < startTime - std::chrono::milliseconds(2015))
    {
        run(1);
        ASSERT_EQ(fakeReaper.playState, 0);
        ASSERT_TRUE(fakeReaper.regions.empty());
    }
    run(5);
    EXPECT_EQ(fakeReaper.playState, 1);
    EXPECT_EQ(fakeReaper.regions.size(), 2u);
    while (now < startTime + std::chrono::milliseconds(100))
    {
        run(1);
    }
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_NEAR(fakeReaper.playPosition, (now - startTime).count() / 1e6, 1e-3);
}

TEST_F(EngineTest, FutureStartInsideAQuantumLandsAtItsEnd)
{
    connect(1);
    std::chrono::microseconds startTime = now + std::chrono::seconds(9);
    followSession();
    session->setIsPlaying(true, startTime);
    while (now < startTime + std::chrono::milliseconds(1100))
    {
        run(1);
    }
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_NEAR(fakeReaper.playPosition, ((now - startTime).count() / 1e6) - 1., 1e-3);
}

TEST_F(EngineTest, FutureStartWithoutPeersIsOnTime)
{
    followSession();
    session->setIsPlaying(true, now + std::chrono::milliseconds(240)); // 20 ticks
    run(19);
    EXPECT_EQ(fakeReaper.playState, 0);
    run(1);
    EXPECT_EQ(fakeReaper.playState, 1);
}

TEST_F(EngineTest, FutureStartCanBeCancelled)
{
    connect(1);
    followSession();
    session->setIsPlaying(true, now + std::chrono::seconds(1));
    session->setIsPlaying(false, now);
    run(200);
    EXPECT_EQ(fakeReaper.playState, 0);
    EXPECT_EQ(fakeReaper.stopCount, 0);
}

TEST_F(EngineTest, LocalStartDoesNotWaitForAFutureOne)
{
    connect(1);
    followSession();
    session->setIsPlaying(true, now + std::chrono::seconds(10));
    run(5);
    startLocally(1);
    EXPECT_EQ(fakeReaper.playState, 1);
    EXPECT_TRUE(session->isPlaying());
    EXPECT_LE(session->timeForIsPlaying(), now);
}

TEST_F(EngineTest, FutureStopIsOnTime)
{
    followPlaying(0.);
    run(50);
    session->setIsPlaying(false, now + std::chrono::milliseconds(240));
    run(19);
    EXPECT_EQ(fakeReaper.playState, 1);
    run(1);
    EXPECT_EQ(fakeReaper.playState, 0);
}

// Peers announce a start or stop about one buffer ahead.
TEST_F(EngineTest, StartAndStopInTheNextBufferActAtOnce)
{
    int offsets[] = {-5000, 0, 20, 90}; // ms
    for (int offset : offsets)
    {
        SCOPED_TRACE(offset);
        connect(1);
        followSession();
        session->setIsPlaying(true, now + std::chrono::milliseconds(offset));
        run(2);
        EXPECT_EQ(fakeReaper.playState, 1);
        EXPECT_EQ(fakeReaper.regions.size(), 2u);
        session->setIsPlaying(false, now + std::chrono::milliseconds(offset));
        run(1);
        EXPECT_EQ(fakeReaper.playState, 0);
        EXPECT_TRUE(fakeReaper.regions.empty());
    }
}

TEST_F(EngineTest, LandingDoesNotSearchTheProject)
{
    connect(1);
    for (int i = 0; i < 400; i++)
    {
        fakeReaper.regions.push_back({1000 + i, 0., 1., "region"});
    }
    fakeReaper.cursor = 2.;
    followSession();
    session->setIsPlaying(true, now);
    run(2);
    fakeReaper.enumeratedCount = 0;
    run(200);
    EXPECT_EQ(fakeReaper.regions.size(), 400u);
    EXPECT_LE(fakeReaper.enumeratedCount, 200); // at most one per tick
}

TEST_F(EngineTest, LeftoversOfASavedLaunchAreRemoved)
{
    connect(1);
    fakeReaper.markers = {
        {0., 120., 4, 4, false},
        {8.,  90., 4, 4, false},
    };
    fakeReaper.regions = {
        {5, 0.,  2.,   "reablink target"},
        {6, 8., 10., "reablink pre-roll"},
    };
    fakeReaper.nextRegionId = 7;
    followSession();
    session->setIsPlaying(true, now);
    run(300);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_EQ(fakeReaper.markers.size(), 1u);
}

TEST_F(EngineTest, OnlyTheItemOfASavedLaunchIsRemoved)
{
    connect(1);
    fakeReaper.trackCount = 2;
    fakeReaper.markers = {
        {0., 120., 4, 4, false},
        {8., 120., 4, 4, false},
    };
    fakeReaper.regions = {
        {5, 0.,  2.,   "reablink target"},
        {6, 8., 10., "reablink pre-roll"},
    };
    fakeReaper.nextRegionId = 7;
    MediaTrack* first = GetTrack(nullptr, 0);
    fakeReaper.items = {
        new FakeItem{8., 10., first, 0, true}, // the count-in's
        new FakeItem{8., 10., first, 1, true}, // the rest is the user's
        new FakeItem{8., 10., first, 0, false},
        new FakeItem{8., 11., first, 0, true},
        new FakeItem{0., 2., first, 0, true},
        new FakeItem{8., 10., first, 0, true, 2},
        new FakeItem{8., 10., GetTrack(nullptr, 1), 0, true},
    };
    std::vector<FakeItem*> users(fakeReaper.items.begin() + 1, fakeReaper.items.end());
    followSession();
    session->setIsPlaying(true, now);
    run(300);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_EQ(fakeReaper.items, users);
}

TEST_F(EngineTest, OnlyRealChangesNeedACommit)
{
    connect(1);
    followSession();
    run(5);
    EXPECT_FALSE(sessionChanged);
    engine.requestTempo(130.);
    run(1);
    EXPECT_TRUE(sessionChanged);
    run(1);
    EXPECT_FALSE(sessionChanged);
    engine.requestStart();
    run(1);
    EXPECT_TRUE(sessionChanged);
}

TEST_F(EngineTest, TempoIsReadOncePerTick)
{
    connect(1);
    followSession();
    run(5);
    fakeReaper.tempoReadCount = 0;
    run(10);
    EXPECT_EQ(fakeReaper.tempoReadCount, 10);
}

TEST_F(EngineTest, TimelineIsRedrawnOnlyAfterATempoChange)
{
    connect(1);
    followSession();
    run(100);
    EXPECT_EQ(fakeReaper.redrawCount, 0);
    session->setTempo(130., now);
    run(100);
    EXPECT_EQ(fakeReaper.redrawCount, 1);
}

TEST_F(EngineTest, LaunchOffsetMovesTheStart)
{
    connect(1);
    engine.setLaunchOffset(0.05);
    followSession();
    run(82);
    session->setIsPlaying(true, now);
    run(2);
    ASSERT_EQ(fakeReaper.regions.size(), 2u);
    EXPECT_NEAR(fakeReaper.playPosition - fakeReaper.regions[1].start, (85 * TICK) + BUFFER + 0.05, 1e-4);
}

TEST_F(EngineTest, QuantizedLaunchLandsInPhaseAndCleansUp)
{
    connect(1);
    fakeReaper.markers = {
        { 0., 100., 4, 4, false},
        {4.8, 110., 4, 4, false},
    };
    fakeReaper.regions = {
        {70, 0., 2., "my reablink take"},
    };
    fakeReaper.nextRegionId = 71;
    fakeReaper.cursor = 9.2; // inside the second marker's section
    followSession();
    session->setIsPlaying(true, now);
    run(200);

    ASSERT_EQ(fakeReaper.markers.size(), 2u);
    EXPECT_NEAR(fakeReaper.markers[0].bpm, 100., 1e-6);
    EXPECT_NEAR(fakeReaper.markers[1].time, 4.8, 1e-6);
    EXPECT_NEAR(fakeReaper.markers[1].bpm, 120., 1e-3);
    ASSERT_EQ(fakeReaper.regions.size(), 1u);
    EXPECT_EQ(fakeReaper.regions[0].name, "my reablink take");
    EXPECT_TRUE(fakeReaper.items.empty());

    double hostBeat = (fakeReaper.playPosition - 4.8) * 2.;
    double sessionPhase = session->phaseAtTime(now, 4.);
    EXPECT_GT(hostBeat, 0.);
    EXPECT_NEAR(std::fmod(hostBeat, 4.), sessionPhase, 0.05);
}

TEST_F(EngineTest, StoppingDuringTheCountInCleansUp)
{
    connect(1);
    followSession();
    session->setIsPlaying(true, now);
    run(5);
    session->setIsPlaying(false, now);
    run(1);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_TRUE(fakeReaper.items.empty());
    EXPECT_TRUE(fakeReaper.markers.empty());
}

TEST_F(EngineTest, SwitchingTabsDuringTheCountInRestoresTheOldProject)
{
    connect(1);
    fakeReaper.playRate = 1.25;
    fakeReaper.cursor = 4.;
    followSession();
    startCountIn();
    ShowProject(2);
    run(1);

    const FakeProject& old = fakeReaper.otherProjects[1];
    EXPECT_EQ(fakeReaper.projectId, 2);
    EXPECT_TRUE(old.regions.empty());
    EXPECT_TRUE(old.markers.empty());
    EXPECT_TRUE(old.items.empty());
    EXPECT_EQ(old.playRate, 1.25);
    EXPECT_EQ(old.playState, 1);
    EXPECT_NEAR(old.playPosition, 4., 0.02); // at the target
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_EQ(fakeReaper.playRate, 1.);
}

TEST_F(EngineTest, OpeningAProjectInANewTabRestoresTheOldOne)
{
    connect(1);
    followSession();
    startCountIn();
    engine.forgetProject(); // REAPER announces the load first
    ShowProject(2);
    run(1);
    EXPECT_TRUE(fakeReaper.otherProjects[1].regions.empty());
    EXPECT_TRUE(fakeReaper.otherProjects[1].items.empty());
}

TEST_F(EngineTest, SwitchingTabsDuringACorrectionRestoresTheUsersPlayRate)
{
    fakeReaper.playRate = 1.25;
    followPlaying(0.1);
    run(100);
    EXPECT_LT(fakeReaper.playRate, 1.);
    ShowProject(2);
    run(1);
    EXPECT_EQ(fakeReaper.otherProjects[1].playRate, 1.25);
    EXPECT_EQ(fakeReaper.playRate, 1.);
}

TEST_F(EngineTest, LaunchIsForgottenWhenItsProjectIsReplaced)
{
    connect(1);
    followSession();
    startCountIn();
    engine.forgetProject();
    for (FakeRegion& region : fakeReaper.regions) // the loaded project happens to use the same ids
    {
        region.name = "verse";
    }
    engine.setPuppet(false);
    EXPECT_EQ(fakeReaper.regions.size(), 2u);
}

TEST_F(EngineTest, ClosingTheProjectDuringTheCountInIsHarmless)
{
    connect(1);
    followSession();
    startCountIn();
    ShowProject(2);
    CloseProject(1);
    run(3);
    EXPECT_EQ(fakeReaper.playState, 0);
    EXPECT_FALSE(session->isPlaying());
}

TEST_F(EngineTest, SessionKeepsPlayingWhileTheOldTabDoes)
{
    followPlaying(0.);
    run(20);
    ShowProject(2);
    run(100);
    EXPECT_TRUE(session->isPlaying());
    EXPECT_EQ(fakeReaper.playState, 0);
    EXPECT_EQ(fakeReaper.otherProjects[1].playState, 1);

    ShowProject(1); // and back
    run(200);
    EXPECT_TRUE(session->isPlaying());
    EXPECT_EQ(fakeReaper.playState, 1);
    EXPECT_EQ(fakeReaper.playCount, 0);
    EXPECT_NEAR(engine.timelineOffset(), 0., 2e-3);
}

TEST_F(EngineTest, SessionStopsTheOldTab)
{
    followPlaying(0.);
    run(20);
    ShowProject(2);
    run(5);
    session->setIsPlaying(false, now);
    run(3);
    EXPECT_EQ(fakeReaper.otherProjects[1].playState, 0);
    EXPECT_EQ(fakeReaper.stopCount, 1);
}

TEST_F(EngineTest, StoppingTheOldTabStopsTheSession)
{
    followPlaying(0.);
    run(20);
    ShowProject(2);
    run(5);
    fakeReaper.otherProjects[1].playState = 0;
    run(2);
    EXPECT_FALSE(session->isPlaying());
    EXPECT_EQ(fakeReaper.playState, 0);
}

TEST_F(EngineTest, PlayingInTheNewTabTakesOver)
{
    followPlaying(0.);
    run(20);
    ShowProject(2);
    run(5);
    fakeReaper.playState = 1;
    run(20);
    EXPECT_TRUE(session->isPlaying());
    fakeReaper.playState = 0;
    run(2);
    EXPECT_FALSE(session->isPlaying());
}

TEST_F(EngineTest, PlayingInTheNewTabBringsItsTempo)
{
    followPlaying(0.);
    run(20);
    ShowProject(2);
    setTwoTempos();
    run(5);
    fakeReaper.cursor = 9.;
    run(3);
    startLocally(1);
    EXPECT_NEAR(session->tempo(), 90., 1e-3);
}

TEST_F(EngineTest, StoppedTabDoesNotLeadWhileTheOldOnePlays)
{
    engine.setMaster(true);
    followPlaying(0.);
    run(20);
    ShowProject(2);
    fakeReaper.projectBpm = 90.;
    run(5);
    EXPECT_NEAR(session->tempo(), 120., 1e-3);
}

TEST_F(EngineTest, QuantizedLaunchWorksWithoutTracks)
{
    fakeReaper.trackCount = 0;
    connect(1);
    followSession();
    session->setIsPlaying(true, now);
    run(2);
    EXPECT_EQ(fakeReaper.playState, 1);
    EXPECT_TRUE(fakeReaper.items.empty());
}

TEST_F(EngineTest, PuppetRestoresTheUsersPlayRate)
{
    fakeReaper.playRate = 1.25;
    followPlaying(0.1);
    run(100);
    EXPECT_LT(fakeReaper.playRate, 1.);
    session->setIsPlaying(false, now);
    run(1);
    EXPECT_EQ(fakeReaper.playRate, 1.25);
}

TEST_F(EngineTest, OneCorrectionRemovesTheOffset)
{
    followPlaying(-0.05);
    run(450); // 5.4 s
    EXPECT_EQ(fakeReaper.playRate, 1.);
    EXPECT_EQ(fakeReaper.playRateChangeCount, 2);
    run(50);
    EXPECT_NEAR(engine.timelineOffset(), 0., 1e-3);
}

TEST_F(EngineTest, SmallOffsetGetsAGentleCorrection)
{
    followPlaying(0.005);
    double lowest = 1.;
    for (int i = 0; i < 250; i++)
    {
        run(1);
        lowest = std::min(lowest, fakeReaper.playRate);
    }
    EXPECT_LT(lowest, 1.);
    EXPECT_GT(lowest, 0.997);
    EXPECT_EQ(fakeReaper.playRateChangeCount, 2);
    EXPECT_NEAR(engine.timelineOffset(), 0., 1e-3);
}

TEST_F(EngineTest, TinyOffsetIsLeftAlone)
{
    followPlaying(0.0015);
    run(300);
    EXPECT_EQ(fakeReaper.playRateChangeCount, 0);
}

TEST_F(EngineTest, HighOutputLatencyDoesNotPreventCorrections)
{
    fakeReaper.outputLatency = 0.04;
    followPlaying(0.02);
    run(300);
    EXPECT_EQ(fakeReaper.playRate, 1.);
    EXPECT_NEAR(engine.timelineOffset(), 0., 1e-3);
}

TEST_F(EngineTest, SingleOutlierIsNotCorrected)
{
    followPlaying(0.);
    run(40);
    positionNoise = 0.03;
    run(1);
    positionNoise = 0.;
    run(100);
    EXPECT_EQ(fakeReaper.playRateChangeCount, 0);
}

TEST_F(EngineTest, JumpDuringACorrectionReplansIt)
{
    followPlaying(0.2); // 17 s of correction
    run(100);
    EXPECT_LT(fakeReaper.playRate, 1.);
    session->forceBeatAtTime(fakeReaper.nextBlockPosition * 2., now, 4.);
    run(200);
    EXPECT_EQ(fakeReaper.playRate, 1.);
    EXPECT_NEAR(engine.timelineOffset(), 0., 0.002);
}

TEST_F(EngineTest, HighOutputLatencyDoesNotStopMaster)
{
    fakeReaper.outputLatency = 0.04;
    engine.setMaster(true);
    followPlaying(0.02);
    run(50);
    EXPECT_EQ(fakeReaper.playRateChangeCount, 0);
    EXPECT_NEAR(session->phaseAtTime(now, 4.), std::fmod(fakeReaper.playPosition * 2., 4.), 1e-3);
}

TEST_F(EngineTest, MasterMovesTheSessionInstead)
{
    connect(1);
    engine.setMaster(true);
    session->setIsPlaying(true, now);
    fakeReaper.playState = 1;
    fakeReaper.playPosition = 0.1;
    engine.setPuppet(true);
    run(50);
    EXPECT_EQ(fakeReaper.playRate, 1.);
    EXPECT_NEAR(session->phaseAtTime(now, 4.), std::fmod(fakeReaper.playPosition * 2., 4.), 0.01);
}

// The measures after a 7/8 or a 3/4 one don't start on multiples of 4 quarter notes.
TEST_F(EngineTest, LeadingBringsTheMeasureAfterAnOddOne)
{
    FakeMarker oddMeasures[] = {
        {0., 120., 7, 8, false},
        {0., 120., 3, 4, false},
    };
    for (const FakeMarker& oddMeasure : oddMeasures)
    {
        for (int peers = 0; peers < 2; peers++)
        {
            SCOPED_TRACE((oddMeasure.numerator * 10) + peers);
            ResetFakeReaper();
            double start = 0.5 * oddMeasure.numerator * 4. / oddMeasure.denominator;
            fakeReaper.markers = {
                oddMeasure,
                {start, 120., 4, 4, false},
            };
            connect(peers);
            Engine leader;
            leader.setMaster(peers > 0); // a Puppet leads as well while it is alone
            leader.setPuppet(true);
            session->setIsPlaying(true, now);
            fakeReaper.playState = 1;
            fakeReaper.playPosition = start + 0.1;
            for (int i = 0; i < 100; i++)
            {
                now += std::chrono::milliseconds(12);
                AdvancePlayback(0.012);
                TickInput input = {now, now, BUFFER, fakeReaper.nextBlockPosition, true, peers};
                Tick(&leader, input, session.get());
            }
            double beat = (fakeReaper.playPosition - start) * 2.;
            EXPECT_NEAR(session->phaseAtTime(now, 4.), std::fmod(beat, 4.), 1e-3);
            EXPECT_NEAR(leader.timelineOffset(), 0., 1e-3); // otherwise it moves the session again and again
        }
    }
}

TEST_F(EngineTest, LeadingKeepsAQuantumOfTwoMeasures)
{
    engine.setMaster(true);
    engine.setQuantum(8.);
    followPlaying(0.1); // in the second measure
    run(50);
    EXPECT_NEAR(session->phaseAtTime(now, 8.), std::fmod(fakeReaper.playPosition * 2., 8.), 1e-3);
}

TEST_F(EngineTest, MasterSettlesInALoopOfOneAndAHalfBeats)
{
    fakeReaper.repeat = true;
    fakeReaper.loopEnd = 0.75;
    connect(1);
    engine.setMaster(true);
    session->setIsPlaying(true, now);
    fakeReaper.playState = 1;
    engine.setPuppet(true);
    run(70); // once round the loop
    ASSERT_LT(fakeReaper.playPosition, 0.2);
    fakeReaper.playPosition += 0.01; // a drift
    run(30);
    EXPECT_NEAR(engine.timelineOffset(), 0., 1e-3);
}

TEST_F(EngineTest, SeekingOutOfAFractionalLoopBringsTheProjectsBeat)
{
    for (int peers = 0; peers < 2; peers++)
    {
        SCOPED_TRACE(peers);
        ResetFakeReaper();
        engine.setPuppet(false);
        fakeReaper.repeat = true;
        fakeReaper.loopEnd = 0.75;
        connect(peers);
        engine.setMaster(peers > 0);
        session->setIsPlaying(true, now);
        fakeReaper.playState = 1;
        engine.setPuppet(true);
        run(70);
        fakeReaper.playPosition = 5.1;
        run(50);
        EXPECT_NEAR(session->phaseAtTime(now, 1.), std::fmod(fakeReaper.playPosition * 2., 1.), 1e-3);
        EXPECT_NEAR(engine.timelineOffset(), 0., 1e-3);
    }
}

TEST_F(EngineTest, MasterOverridesThePeersTempoWhileStopped)
{
    connect(1);
    engine.setMaster(true);
    followSession();
    session->setTempo(90., now);
    run(1);
    EXPECT_NEAR(session->tempo(), 120., 1e-3);
    EXPECT_EQ(fakeReaper.projectBpm, 120.);
}

TEST_F(EngineTest, MasterOverridesThePeersTempoWhilePlaying)
{
    connect(1);
    engine.setMaster(true);
    session->setIsPlaying(true, now);
    fakeReaper.playState = 1;
    engine.setPuppet(true);
    run(5);
    session->setTempo(90., now);
    run(1);
    EXPECT_NEAR(session->tempo(), 120., 1e-3);
    EXPECT_EQ(fakeReaper.projectBpm, 120.);
}

TEST_F(EngineTest, MasterBringsItsTempoToTheSession)
{
    connect(1);
    fakeReaper.projectBpm = 97.;
    engine.setMaster(true);
    followSession();
    EXPECT_NEAR(session->tempo(), 97., 1e-3);
    EXPECT_EQ(fakeReaper.projectBpm, 97.);
}

TEST_F(EngineTest, MasterStillFollowsItsOwnTempoRequests)
{
    connect(1);
    engine.setMaster(true);
    followSession();
    engine.requestTempo(130.);
    run(2);
    EXPECT_NEAR(session->tempo(), 130., 1e-3);
    EXPECT_NEAR(fakeReaper.projectBpm, 130., 1e-3);
}

TEST_F(EngineTest, MasterLaunchesAtItsOwnTempo)
{
    connect(1);
    fakeReaper.markers = {
        { 0., 100., 4, 4, false},
        {4.8, 110., 4, 4, false},
    };
    engine.setMaster(true);
    followSession();
    fakeReaper.cursor = 4.8;
    session->setIsPlaying(true, now);
    run(3);
    session->setTempo(90., now); // during the count-in
    run(200);
    ASSERT_EQ(fakeReaper.markers.size(), 2u);
    EXPECT_NEAR(fakeReaper.markers[0].bpm, 100., 1e-6);
    EXPECT_NEAR(fakeReaper.markers[1].bpm, 110., 1e-6);
    EXPECT_NEAR(session->tempo(), 110., 1e-3);
}

TEST_F(EngineTest, TempoRequestDuringMastersCountInHolds)
{
    connect(1);
    engine.setMaster(true);
    followSession();
    startCountIn();
    engine.requestTempo(130.);
    run(20);
    session->setTempo(90., now); // a peer's change is still overridden
    run(250);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_NEAR(session->tempo(), 130., 1e-3);
    EXPECT_NEAR(fakeReaper.projectBpm, 130., 1e-3);
}

TEST_F(EngineTest, TempoRequestDuringMastersCountInHoldsAtHighOutputLatency)
{
    fakeReaper.outputLatency = 0.04;
    connect(1);
    engine.setMaster(true);
    followSession();
    startCountIn();
    engine.requestTempo(130.);
    run(250);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_NEAR(session->tempo(), 130., 1e-3);
    EXPECT_NEAR(fakeReaper.projectBpm, 130., 1e-3);
}

// The next buffer is already at the target, while the end of the count-in is still heard.
TEST_F(EngineTest, TempoChangesWhileLandingAreHandledAsAfterIt)
{
    bool requests[] = {true, false};
    for (bool isRequest : requests)
    {
        SCOPED_TRACE(isRequest);
        fakeReaper.outputLatency = 0.04;
        connect(1);
        engine.setMaster(true);
        followSession();
        startCountIn();
        while (GetPlayPosition2() > 2.)
        {
            run(1);
        }
        ASSERT_GT(GetPlayPosition(), 2.);
        double expected = isRequest ? 130. : session->tempo();
        if (isRequest)
        {
            engine.requestTempo(130.);
        }
        else
        {
            session->setTempo(90., now); // by a peer
        }
        run(50);
        EXPECT_NEAR(session->tempo(), expected, 1e-3);
        EXPECT_NEAR(fakeReaper.projectBpm, expected, 1e-3);
        session->setIsPlaying(false, now);
        run(1);
        fakeReaper.cursor = 0.;
    }
}

TEST_F(EngineTest, PuppetAdoptsAPeersTempoWhileLanding)
{
    fakeReaper.outputLatency = 0.04;
    connect(1);
    followSession();
    startCountIn();
    while (GetPlayPosition2() > 2.)
    {
        run(1);
    }
    session->setTempo(90., now);
    run(50);
    EXPECT_NEAR(session->tempo(), 90., 1e-3);
    EXPECT_NEAR(fakeReaper.projectBpm, 90., 1e-3);
}

TEST_F(EngineTest, PreviousPlayPositionInTheTargetIsNoLanding)
{
    connect(1);
    followSession();
    fakeReaper.nextBlockPosition = 0.5; // where the previous playback stopped
    session->setIsPlaying(true, now);
    run(2);
    ASSERT_EQ(fakeReaper.playState, 1);
    fakeReaper.startDelay = 0.05; // audio takes a while to start
    run(3);
    EXPECT_EQ(fakeReaper.regions.size(), 2u);
}

TEST_F(EngineTest, LocalStartIsNotJudgedByThePreviousPosition)
{
    connect(1);
    setTwoTempos();
    followSession();
    fakeReaper.nextBlockPosition = 9.; // where the previous playback stopped, at 90 BPM
    fakeReaper.cursor = 1.;
    run(3);
    OnPlayButton(); // by the user
    runAfter(1);    // a tick at each position that REAPER shows
    for (int i = 0; i < 10; i++)
    {
        run(1);
        EXPECT_NEAR(session->tempo(), 120., 1e-3);
    }
}

TEST_F(EngineTest, JumpWaitsUntilTheCountInHasStarted)
{
    connect(1);
    followSession();
    fakeReaper.nextBlockPosition = 100.; // where the previous playback stopped, outside any region
    startCountIn();
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_GT(GetPlayPosition2(), fakeReaper.regions[1].start);
    run(250);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_EQ(fakeReaper.playRateChangeCount, 0); // nothing to correct
    EXPECT_NEAR(std::fmod(fakeReaper.playPosition * 2., 4.), session->phaseAtTime(now, 4.), 0.01);
}

TEST_F(EngineTest, RelaunchFromTheSameCountInLandsInPhase)
{
    double stops[] = {0.05, 0.5, 1., 1.9}; // seconds into the first count-in
    for (double stop : stops)
    {
        SCOPED_TRACE(stop);
        connect(1);
        followSession();
        startCountIn();
        ASSERT_FALSE(HasFatalFailure());
        double start = fakeReaper.regions[1].start;
        while (GetPlayPosition2() < start + stop)
        {
            run(1);
        }
        session->setIsPlaying(false, now);
        run(1);
        EXPECT_TRUE(fakeReaper.regions.empty());

        session->setIsPlaying(true, now);
        run(400);
        EXPECT_TRUE(fakeReaper.regions.empty());
        EXPECT_EQ(fakeReaper.playRateChangeCount, 0);
        EXPECT_NEAR(std::fmod(fakeReaper.playPosition * 2., 4.), session->phaseAtTime(now, 4.), 0.01);
        session->setIsPlaying(false, now);
        run(1);
        fakeReaper.cursor = 0.;
    }
}

TEST_F(EngineTest, MasterRelaunchesInPhaseAtItsPlayRate)
{
    connect(1);
    engine.setMaster(true);
    fakeReaper.playRate = 1.25;
    followSession();
    startCountIn();
    session->setIsPlaying(false, now);
    run(1);
    session->setIsPlaying(true, now);
    run(2);
    ASSERT_EQ(fakeReaper.regions.size(), 2u);
    for (int i = 0; i < 300; i++)
    {
        run(1);
        ASSERT_FALSE(sessionChanged); // the beat need not be forced
    }
    EXPECT_TRUE(fakeReaper.regions.empty());
}

TEST_F(EngineTest, NegativeLaunchOffsetStillCountsIn)
{
    connect(1);
    engine.setLaunchOffset(-0.1);
    followSession();
    session->setIsPlaying(true, now);
    run(2);
    ASSERT_EQ(fakeReaper.regions.size(), 2u);
    EXPECT_LT(fakeReaper.playPosition, fakeReaper.regions[1].start);
    run(100);
    EXPECT_EQ(fakeReaper.regions.size(), 2u);
    run(100);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_LT(fakeReaper.playPosition, 1.);
}

TEST_F(EngineTest, StallPastTheCountInStillLands)
{
    int ticks[] = {2, 4}; // before and after the jump is queued
    for (int tick : ticks)
    {
        SCOPED_TRACE(tick);
        connect(1);
        followSession();
        session->setIsPlaying(true, now);
        run(tick);
        ASSERT_EQ(fakeReaper.regions.size(), 2u);
        now += std::chrono::milliseconds(2100);
        AdvancePlayback(2.1);
        run(5);
        EXPECT_TRUE(fakeReaper.regions.empty());
        EXPECT_TRUE(fakeReaper.markers.empty());
        EXPECT_LT(fakeReaper.playPosition, 1.);
        session->setIsPlaying(false, now);
        run(1);
        fakeReaper.cursor = 0.;
    }
}

TEST_F(EngineTest, StallPastTheTargetRegionStillCleansUp)
{
    connect(1);
    followSession();
    startCountIn();
    now += std::chrono::milliseconds(2000);
    AdvancePlayback(2.);
    now += std::chrono::milliseconds(2100);
    AdvancePlayback(2.1);
    run(1);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_TRUE(fakeReaper.markers.empty());
}

TEST_F(EngineTest, LeavingBeforeTheJumpIsQueuedCleansUp)
{
    bool switches[] = {false, true};
    for (bool isSwitch : switches)
    {
        SCOPED_TRACE(isSwitch);
        connect(1);
        followSession();
        session->setIsPlaying(true, now);
        run(2); // REAPER has just started
        ASSERT_EQ(fakeReaper.playState, 1);
        if (isSwitch)
        {
            ShowProject(2);
        }
        else
        {
            session->setIsPlaying(false, now);
        }
        run(3);
        const FakeProject& left = isSwitch ? fakeReaper.otherProjects[1] : fakeReaper;
        EXPECT_TRUE(left.regions.empty());
        EXPECT_TRUE(left.markers.empty());
        EXPECT_TRUE(left.items.empty());
        EXPECT_EQ(left.cursor, 0.);
        EXPECT_EQ(left.playState, isSwitch ? 1 : 0);
        EXPECT_LT(left.playPosition, isSwitch ? 0.1 : 5.);
    }
}

TEST_F(EngineTest, TempoRequestTogetherWithMastersStartHolds)
{
    connect(1);
    engine.setMaster(true);
    followSession();
    engine.requestTempo(130.);
    engine.requestStart();
    run(250);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_NEAR(session->tempo(), 130., 1e-3);
    EXPECT_NEAR(fakeReaper.projectBpm, 130., 1e-3);
}

TEST_F(EngineTest, TempoRequestHoldsWhenMastersCountInIsStopped)
{
    connect(1);
    engine.setMaster(true);
    followSession();
    startCountIn();
    engine.requestTempo(130.);
    run(3);
    session->setIsPlaying(false, now);
    run(3);
    EXPECT_NEAR(session->tempo(), 130., 1e-3);
    EXPECT_NEAR(fakeReaper.projectBpm, 130., 1e-3);
}

TEST_F(EngineTest, MasterAnnouncesTheTempoThatIsHeard)
{
    connect(1);
    engine.setMaster(true);
    fakeReaper.playRate = 1.25;
    session->setIsPlaying(true, now);
    fakeReaper.playState = 1;
    engine.setPuppet(true);
    run(20);
    EXPECT_NEAR(session->tempo(), 150., 1e-3);
    EXPECT_EQ(fakeReaper.projectBpm, 120.);
    for (int i = 0; i < 200; i++)
    {
        run(1);
        ASSERT_FALSE(sessionChanged); // the beat is not forced again and again
    }
    EXPECT_NEAR(session->phaseAtTime(now, 4.), std::fmod(fakeReaper.playPosition * 2., 4.), 0.01);

    fakeReaper.playRate = 0.5;
    run(1);
    EXPECT_NEAR(session->tempo(), 60., 1e-3);
}

TEST_F(EngineTest, MastersHeardTempoStaysInLinksRange)
{
    connect(1);
    engine.setMaster(true);
    fakeReaper.projectBpm = 300.;
    fakeReaper.playRate = 4.;
    followSession();
    EXPECT_NEAR(session->tempo(), 999., 0.02);
}

TEST_F(EngineTest, TempoRequestSetsMastersHeardTempo)
{
    connect(1);
    engine.setMaster(true);
    fakeReaper.playRate = 1.25;
    followSession();
    EXPECT_NEAR(session->tempo(), 150., 1e-3);
    engine.requestTempo(100.);
    run(5);
    EXPECT_NEAR(session->tempo(), 100., 1e-3);
    EXPECT_NEAR(fakeReaper.projectBpm, 80., 1e-3);
    EXPECT_EQ(fakeReaper.playRate, 1.25);
}

TEST_F(EngineTest, MasterLaunchesAtTheHeardTempo)
{
    connect(1);
    engine.setMaster(true);
    fakeReaper.playRate = 1.25;
    followSession();
    run(40);
    session->setIsPlaying(true, now);
    run(2);
    ASSERT_EQ(fakeReaper.regions.size(), 2u);
    EXPECT_NEAR(session->tempo(), 150., 1e-3);
    bool wasForced = false;
    for (int i = 0; i < 300; i++)
    {
        run(1);
        wasForced = wasForced || sessionChanged;
    }
    EXPECT_FALSE(wasForced); // it landed on the session's beat
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_NEAR(session->tempo(), 150., 1e-3);
    EXPECT_EQ(fakeReaper.projectBpm, 120.);
    EXPECT_NEAR(session->phaseAtTime(now, 4.), std::fmod(fakeReaper.playPosition * 2., 4.), 0.01);
}

TEST_F(EngineTest, TurningMasterOnDuringACorrectionKeepsTheSessionTempo)
{
    followPlaying(0.1);
    run(100);
    ASSERT_LT(fakeReaper.playRate, 1.);
    engine.setMaster(true);
    run(1);
    EXPECT_NEAR(session->tempo(), 120., 1e-3);
    run(100);
    EXPECT_NEAR(session->tempo(), 120., 1e-3);
}

TEST_F(EngineTest, MasterAnnouncesTheUsersPlayRateAfterACorrection)
{
    fakeReaper.playRate = 1.25;
    followPlaying(0.1);
    run(100);
    ASSERT_LT(fakeReaper.playRate, 1.);
    session->setIsPlaying(false, now); // which brings back the user's play rate
    run(1);
    engine.setMaster(true);
    run(1);
    EXPECT_NEAR(session->tempo(), 150., 1e-3);
}

TEST_F(EngineTest, TurningMasterOffKeepsTheHeardTempo)
{
    connect(1);
    engine.setMaster(true);
    fakeReaper.playRate = 1.25;
    session->setIsPlaying(true, now);
    fakeReaper.playState = 1;
    engine.setPuppet(true);
    run(20);
    engine.setMaster(false);
    run(3);
    EXPECT_NEAR(session->tempo(), 150., 1e-3);
    EXPECT_NEAR(fakeReaper.projectBpm, 150., 1e-3);
    EXPECT_EQ(fakeReaper.playRate, 1.);
}

TEST_F(EngineTest, TogglingMasterWhileStoppedChangesNoTempo)
{
    connect(1);
    engine.setMaster(true);
    fakeReaper.playRate = 1.25;
    followSession();
    for (int i = 0; i < 3; i++)
    {
        engine.setMaster(false);
        run(2);
        engine.setMaster(true);
        run(2);
    }
    EXPECT_NEAR(session->tempo(), 150., 1e-3);
    EXPECT_EQ(fakeReaper.projectBpm, 120.);
}

TEST_F(EngineTest, TurningMasterOffDuringTheCountInStillLandsInPhase)
{
    connect(1);
    engine.setMaster(true);
    fakeReaper.playRate = 1.25;
    followSession();
    startCountIn();
    engine.setMaster(false);
    run(200);
    EXPECT_TRUE(fakeReaper.regions.empty());
    EXPECT_NEAR(session->tempo(), 150., 1e-3);
    EXPECT_NEAR(std::fmod(fakeReaper.playPosition * 2.5, 4.), session->phaseAtTime(now, 4.), 0.03);
}

TEST_F(EngineTest, StoppingTheCountInLeavesOtherMarkersAlone)
{
    connect(1);
    setTwoTempos();
    engine.setMaster(true);
    followSession();
    startCountIn();
    engine.requestTempo(130.);
    run(3);
    session->setIsPlaying(false, now);
    run(3);
    ASSERT_EQ(fakeReaper.markers.size(), 2u);
    EXPECT_NEAR(fakeReaper.markers[0].bpm, 130., 1e-3);
    EXPECT_EQ(fakeReaper.markers[1].bpm, 90.);
    EXPECT_EQ(fakeReaper.cursor, 0.); // back from the count-in, at the target
}

TEST_F(EngineTest, MasterWithoutTempoPushStillIgnoresPeers)
{
    connect(1);
    engine.setMaster(true);
    engine.setLocalTempoPush(false);
    followSession();
    session->setTempo(90., now);
    run(2);
    EXPECT_NEAR(session->tempo(), 90., 1e-3);
    EXPECT_EQ(fakeReaper.projectBpm, 120.);
}

TEST_F(EngineTest, TempoOutsideLinksRangeSettles)
{
    connect(1);
    fakeReaper.projectBpm = 10.;
    engine.setMaster(true);
    followSession();
    EXPECT_NEAR(session->tempo(), 20., 1e-3); // Link's minimum
    EXPECT_EQ(fakeReaper.projectBpm, 10.);
}

TEST_F(EngineTest, LinksTempoRoundingIsNotAChange)
{
    connect(1);
    fakeReaper.projectBpm = 118.;
    engine.setMaster(true);
    followSession();
    engine.setMaster(false);
    session->setTempo(60e6 / std::round(60e6 / 118.), now); // as peers send it: whole microseconds per beat
    run(2);
    EXPECT_EQ(fakeReaper.projectBpm, 118.);
}

TEST_F(EngineTest, TimelineOffsetIsInSecondsInEveryMeter)
{
    connect(1);
    fakeReaper.markers = {
        {0., 120., 6, 8, false},
    };
    session->setIsPlaying(true, now);
    fakeReaper.playState = 1;
    fakeReaper.playPosition = 0.05;
    engine.setPuppet(true);
    run(8);
    EXPECT_NEAR(engine.timelineOffset(), 0.05, 0.002);
}

TEST_F(EngineTest, PositionFromAnotherBufferDoesNotCount)
{
    connect(1);
    session->setIsPlaying(true, now);
    fakeReaper.playState = 1;
    engine.setPuppet(true);
    run(200);
    EXPECT_NEAR(engine.timelineOffset(), 0., 1e-3);
    for (int i = 0; i < 20; i++)
    {
        positionError = -0.05;
        run(3);
        EXPECT_NEAR(engine.timelineOffset(), 0., 1e-3);
        positionError = 0.;
        run(1);
        EXPECT_NEAR(engine.timelineOffset(), 0., 1e-3);
    }
    EXPECT_EQ(fakeReaper.playRate, 1.);
}

TEST_F(EngineTest, TimelineOffsetIsZeroWhileNothingPlays)
{
    followPlaying(0.02);
    run(10);
    EXPECT_NEAR(engine.timelineOffset(), 0.02, 2e-3);
    ShowProject(2); // the old tab plays on, without corrections
    run(1);
    EXPECT_EQ(engine.timelineOffset(), 0.);

    ShowProject(1);
    run(10);
    EXPECT_NE(engine.timelineOffset(), 0.);
    session->setIsPlaying(false, now);
    run(2);
    EXPECT_EQ(engine.timelineOffset(), 0.);

    fakeReaper.playState = 1;
    run(20);
    session->forceBeatAtTime(0.5, now, 4.);
    run(10);
    EXPECT_NE(engine.timelineOffset(), 0.);
    engine.setPuppet(false);
    EXPECT_EQ(engine.timelineOffset(), 0.);
}

TEST_F(EngineTest, TimelineOffsetIsSteadyAcrossTheBeat)
{
    connect(1);
    session->setIsPlaying(true, now);
    fakeReaper.playState = 1;
    fakeReaper.playPosition = 0.2; // 0.4 beats ahead
    engine.setPuppet(true);
    run(1);
    for (int i = 0; i < 60; i++)
    {
        run(1);
        EXPECT_NEAR(engine.timelineOffset(), 0.2, 0.01); // slowly corrected meanwhile
    }
}
