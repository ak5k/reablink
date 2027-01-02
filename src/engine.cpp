#include "engine.hpp"

#include <WDL/wdltypes.h>
#include <algorithm>
#include <cmath>
#include <reaper_plugin_functions.h>
#include <string.h>

#define ACTION_EXTERNAL_TIMECODE_SYNC 40620

#define PREROLL_NAME "reablink pre-roll"
#define TARGET_NAME  "reablink target"

#define TEMPO_TOLERANCE       1e-6 // BPM
#define PLAY_RATE_TOLERANCE   1e-6
#define LINK_MIN_TEMPO        20.
#define LINK_MAX_TEMPO        999.
#define MARKER_TIME_TOLERANCE 1e-3  // seconds, also for regions, items and play positions
#define BEAT_TOLERANCE        1e-6  // beats
#define TRANSPORT_START_TIME  0.003 // seconds that OnPlayButton takes, as measured in REAPER 7.86
#define MIN_COUNT_IN_TIME     0.1   // seconds, a few ticks
#define MIN_AWAITED_TIME      0.1   // seconds, more than the buffer that peers start and stop ahead
#define QUANTUM_TOLERANCE     1e-3  // beats, covers a start time that a peer rounded to microseconds

// Phase correction
#define PHASE_AVERAGE_COUNT 32 // ticks, half a second
#define MIN_FOLLOW_SAMPLES  16
#define MIN_LEAD_SAMPLES    4
#define PHASE_TOLERANCE     0.002  // seconds
#define JUMP_TOLERANCE      0.004  // seconds
#define JUMP_SAMPLES        3      // in a row, so a single outlier is not a jump
#define CORRECTION_TIME     2.     // seconds, longer when the rate reaches its limit
#define MAX_RATE_CORRECTION 0.0116 // 20 cents

#define TIMELINE_UPDATE_TICKS 12

namespace reablink
{
struct Measure
{
    double start; // seconds
    double end;
    bool isStart; // the position is on the first beat
};

static bool Differs(double a, double b, double tolerance)
{
    return std::fabs(a - b) > tolerance;
}

// Link sends tempo as whole microseconds per beat, so a smaller difference is only rounding.
static bool IsSameTempo(double a, double b)
{
    return std::fabs((60.0e6 / a) - (60.0e6 / b)) < 1.;
}

static double ClampToLinkRange(double bpm)
{
    return std::min(std::max(bpm, LINK_MIN_TEMPO), LINK_MAX_TEMPO);
}

static bool IsHostPlaying()
{
    return (GetPlayState() & 1) != 0;
}

static bool IsLaunchQuantized(int numPeers)
{
    return numPeers > 0 && GetToggleCommandState(ACTION_EXTERNAL_TIMECODE_SYNC) == 0;
}

static double GetHostPosition(const TickInput& input)
{
    return IsHostPlaying() ? input.playPosition : GetCursorPosition();
}

static Measure GetMeasureAt(double time)
{
    int measure = 0;
    int length = 0;
    double beat = TimeMap2_timeToBeats(nullptr, time, &measure, &length, nullptr, nullptr);
    if (length - beat < BEAT_TOLERANCE)
    {
        measure++;
        beat = 0.;
    }
    int next = measure + 1;
    Measure result = {};
    result.start = TimeMap2_beatsToTime(nullptr, 0., &measure);
    result.end = TimeMap2_beatsToTime(nullptr, 0., &next);
    result.isStart = beat < BEAT_TOLERANCE;
    return result;
}

static double GetLaunchTarget()
{
    double cursor = GetCursorPosition();
    Measure measure = GetMeasureAt(cursor);
    return measure.isStart ? measure.start : measure.end;
}

static ActiveTempo GetActiveTempo(ReaProject* project, double time)
{
    ActiveTempo tempo = {};
    TimeMap_GetTimeSigAtTime(project, time, &tempo.numerator, &tempo.denominator, &tempo.bpm);
    tempo.markerBpm = tempo.bpm;
    tempo.index = FindTempoTimeSigMarker(project, time);
    if (tempo.index >= 0)
    {
        GetTempoTimeSigMarker(
            project,
            tempo.index,
            &tempo.time,
            nullptr,
            nullptr,
            &tempo.markerBpm,
            &tempo.markerNumerator,
            &tempo.markerDenominator,
            &tempo.linear
        );
    }
    if (tempo.markerNumerator <= 0 || tempo.markerDenominator <= 0) // REAPER reports -1/-1
    {
        tempo.markerNumerator = 0;
        tempo.markerDenominator = 0;
    }
    return tempo;
}

// Changes the tempo in effect at a position without moving its marker.
static bool SetActiveTempo(ReaProject* project, double time, double bpm)
{
    ActiveTempo tempo = GetActiveTempo(project, time);
    if (IsSameTempo(tempo.bpm, bpm))
    {
        return false;
    }
    if (tempo.index < 0)
    {
        SetCurrentBPM(project, bpm, false);
    }
    else
    {
        SetTempoTimeSigMarker(
            project,
            tempo.index,
            tempo.time,
            -1,
            -1.,
            bpm,
            tempo.markerNumerator,
            tempo.markerDenominator,
            tempo.linear
        );
    }
    return true;
}

static bool DeleteTempoMarkerAt(ReaProject* project, double time)
{
    ActiveTempo tempo = GetActiveTempo(project, time + MARKER_TIME_TOLERANCE);
    if (tempo.index < 0 || Differs(tempo.time, time, MARKER_TIME_TOLERANCE))
    {
        return false;
    }
    return DeleteTempoTimeSigMarker(project, tempo.index);
}

// Deletes the item that preparePreroll created. An item with content or a different length is the user's.
static void DeletePrerollItem(ReaProject* project, double start, double end)
{
    MediaTrack* track = GetTrack(project, 0);
    if (!track)
    {
        return;
    }
    for (int i = CountTrackMediaItems(track) - 1; i >= 0; i--)
    {
        MediaItem* item = GetTrackMediaItem(track, i);
        if (Differs(GetMediaItemInfo_Value(item, "D_POSITION"), start, MARKER_TIME_TOLERANCE)
            || Differs(GetMediaItemInfo_Value(item, "D_LENGTH"), end - start, MARKER_TIME_TOLERANCE)
            || CountTakes(item) != 1)
        {
            continue;
        }
        MediaItem_Take* take = GetActiveTake(item);
        int notes = 0;
        int controls = 0;
        int texts = 0;
        if (!take || !TakeIsMIDI(take))
        {
            continue;
        }
        MIDI_CountEvts(take, &notes, &controls, &texts);
        if (notes + controls + texts == 0)
        {
            DeleteTrackMediaItem(track, item);
        }
    }
}

// Finds a launch's regions by name: after a project was saved in the middle of one, or when the
// count-in was moved. Looks at every marker in the project, and at every item on the first track.
static void RemoveLaunchLeftovers(ReaProject* project)
{
    for (int i = CountProjectMarkers(project, nullptr, nullptr) - 1; i >= 0; i--)
    {
        bool isRegion = false;
        double start = 0.;
        double end = 0.;
        const char* name = nullptr;
        if (!EnumProjectMarkers2(project, i, &isRegion, &start, &end, &name, nullptr) || !isRegion || !name)
        {
            continue;
        }
        bool isPreroll = strcmp(name, PREROLL_NAME) == 0;
        if (!isPreroll && strcmp(name, TARGET_NAME) != 0)
        {
            continue;
        }
        DeleteProjectMarkerByIndex(project, i);
        if (!isPreroll)
        {
            continue;
        }
        DeletePrerollItem(project, start, end);
        DeleteTempoMarkerAt(project, start);
    }
}

// REAPER sets the play rate only in the current tab, so this shows the project for a moment.
static void SetPlayRateInTab(ReaProject* project, double rate)
{
    ReaProject* current = EnumProjects(-1, nullptr, 0);
    PreventUIRefresh(1);
    SelectProjectInstance(project);
    CSurf_OnPlayRateChange(rate);
    SelectProjectInstance(current);
    PreventUIRefresh(-1);
}

static bool IsPlayingInTab(ReaProject* project)
{
    return ValidatePtr2(nullptr, project, "ReaProject*") && (GetPlayStateEx(project) & 1) != 0;
}

static bool IsSameSession(
    const ableton::Link::SessionState& a,
    const ableton::Link::SessionState& b,
    std::chrono::microseconds time
)
{
    return a.isPlaying() == b.isPlaying()
        && a.timeForIsPlaying() == b.timeForIsPlaying()
        && a.tempo() == b.tempo()
        && a.beatAtTime(time, 1.) == b.beatAtTime(time, 1.);
}

// Near the end of a loop, a new tempo would move the loop end past the play position.
static bool IsInLastLoopBeat(double time)
{
    if (GetSetRepeat(-1) != 1)
    {
        return false;
    }
    double start = 0.;
    double end = 0.;
    GetSet_LoopTimeRange(false, true, &start, &end, false);
    if (time <= start || time >= end)
    {
        return false;
    }
    double beat = TimeMap2_timeToBeats(nullptr, time, nullptr, nullptr, nullptr, nullptr);
    double endBeat = TimeMap2_timeToBeats(nullptr, end, nullptr, nullptr, nullptr, nullptr);
    return endBeat - beat < 1.;
}

Engine::Engine()
    : mPhaseOffsets(PHASE_AVERAGE_COUNT)
{
}

void Engine::setMaster(bool enabled)
{
    mMaster = enabled;
}

bool Engine::isMaster() const
{
    return mMaster;
}

bool Engine::isPuppet() const
{
    return mPuppet;
}

void Engine::setLocalTempoPush(bool enabled)
{
    mLocalTempoPush = enabled;
}

void Engine::setQuantum(double quantum)
{
    if (!(quantum > 0.))
    {
        return;
    }
    mQuantum = quantum;
    mQuantumSet = true;
}

double Engine::quantum() const
{
    return mQuantum;
}

void Engine::setLaunchOffset(double seconds)
{
    mLaunchOffset = seconds;
}

double Engine::timelineOffset() const
{
    return mTimelineOffset;
}

void Engine::requestStart()
{
    bool isAfterStop = mTransportRequest == REQUEST_STOP || mTransportRequest == REQUEST_STOP_THEN_START;
    mTransportRequest = isAfterStop ? REQUEST_STOP_THEN_START : REQUEST_START;
}

void Engine::requestStop()
{
    mTransportRequest = REQUEST_STOP;
}

TransportRequest Engine::transportRequest() const
{
    return mTransportRequest;
}

void Engine::requestTempo(double bpm)
{
    mRequestedTempo = ClampToLinkRange(bpm);
}

double Engine::requestedTempo() const
{
    return mRequestedTempo;
}

void Engine::followSessionTempo()
{
    if (mPuppet) // otherwise it would wait for a later Puppet or Master
    {
        mFollowSessionTempo = true;
    }
}

void Engine::setPuppet(bool enabled)
{
    if (!enabled && mPuppet)
    {
        release();
    }
    mPuppet = enabled;
}

bool Engine::isLaunching() const
{
    return mLaunchStage == LAUNCH_PREPARED || (mLaunchStage != LAUNCH_NONE && IsHostPlaying());
}

void Engine::release()
{
    updateProject();
    if (mPlaying)
    {
        finishPlaying();
    }
    mBackgroundProject = nullptr;
    mHostWasPlaying = false;
    mTempoKnown = false;
    mTempoPending = false;
    mTransportRequest = REQUEST_NONE;
    mFollowSessionTempo = false;
    mRequestedTempo = 0.;
}

void Engine::forgetProject()
{
    mProjectReplaced = true;
}

void Engine::updateProject()
{
    ReaProject* project = EnumProjects(-1, nullptr, 0);
    if (project == mProject && !mProjectReplaced)
    {
        return;
    }
    if (project != mProject && mPlaying)
    {
        leaveProject();
    }
    mProject = project;
    mProjectReplaced = false;
    mLaunchStage = LAUNCH_NONE;
    mPrerollItem = nullptr;
    mPlayRateChanged = false;
    mTempoKnown = false;
    mTempoPending = false;
    mTempoPendingAtTarget = false;
    mPositionKnown = false;
}

// Undoes in the previous tab what ReaBlink did there. REAPER can keep playing it in the background.
void Engine::leaveProject()
{
    if (ValidatePtr2(nullptr, mProject, "ReaProject*")) // not closed
    {
        abortLaunch();
        if (mPlayRateChanged && Master_GetPlayRate(mProject) != mUserPlayRate)
        {
            SetPlayRateInTab(mProject, mUserPlayRate);
        }
    }
    if (mHostWasPlaying)
    {
        mBackgroundProject = mProject;
    }
    mHostWasPlaying = false;
    mCorrecting = false;
    mPlaying = false;
    mStartedLocally = false;
    mTimelineOffset = 0.;
}

bool Engine::tick(const TickInput& input, ableton::Link::SessionState* session)
{
    ableton::Link::SessionState before = *session;
    update(input, session);
    return !IsSameSession(before, *session, input.hostTime);
}

void Engine::update(const TickInput& input, ableton::Link::SessionState* session)
{
    updateProject();

    if (mTransportRequest != REQUEST_NONE)
    {
        session->setIsPlaying(mTransportRequest == REQUEST_START, input.hostTime);
    }
    mTransportRequest = mTransportRequest == REQUEST_STOP_THEN_START ? REQUEST_START : REQUEST_NONE;
    double requestedTempo = mRequestedTempo;
    mRequestedTempo = 0.;
    if (requestedTempo > 0.)
    {
        session->setTempo(requestedTempo, input.hostTime);
    }

    if (!mPuppet)
    {
        updateQuantum(GetActiveTempo(nullptr, GetHostPosition(input)));
        return;
    }

    bool followsSession = mFollowSessionTempo || requestedTempo > 0.;
    mFollowSessionTempo = false;
    if (followsSession)
    {
        mTempoPending = true;
    }
    updateTransport(input, session);
    if (!isPositionValid(input))
    {
        return;
    }
    double position = GetHostPosition(input);
    ActiveTempo tempo = GetActiveTempo(nullptr, position);
    if (mLaunchStage == LAUNCH_NONE)
    {
        updateQuantum(tempo);
    }
    syncTempo(position, tempo, input, session);
    if (mPlaying)
    {
        syncPhase(input, session);
    }

    mTickCount++;
    if (mTempoMapChanged && mTickCount % TIMELINE_UPDATE_TICKS == 0)
    {
        UpdateTimeline();
        mTempoMapChanged = false;
    }
}

// Whether REAPER should play for the session by now. A start or stop well ahead waits for its time;
// a quantized start counts in during the quantum before it.
bool Engine::shouldPlay(const TickInput& input, const ableton::Link::SessionState* session)
{
    bool isPlaying = session->isPlaying();
    if (isPlaying == (mPlaying || mBackgroundProject))
    {
        return isPlaying;
    }
    std::chrono::microseconds time = session->timeForIsPlaying();
    if ((time - input.hostTime).count() / 1.0e6 > MIN_AWAITED_TIME)
    {
        mAwaitedTime = time;
    }
    if (time != mAwaitedTime)
    {
        return isPlaying;
    }

    if (isPlaying && IsLaunchQuantized(input.numPeers))
    {
        double quantum = mQuantum;
        double countIn = session->phaseAtTime(time, quantum);
        if (countIn < QUANTUM_TOLERANCE)
        {
            countIn = quantum;
        }
        time -= std::chrono::microseconds(llround(countIn * 60.0e6 / session->tempo()));
    }
    return input.hostTime >= time ? isPlaying : !isPlaying;
}

void Engine::updateTransport(const TickInput& input, ableton::Link::SessionState* session)
{
    bool hostPlaying = IsHostPlaying();
    bool shouldHostPlay = shouldPlay(input, session);

    bool takesOver = hostPlaying && mBackgroundProject && mBackgroundProject != mProject;
    if (hostPlaying)
    {
        mBackgroundProject = nullptr;
    }
    if (mBackgroundProject)
    {
        bool isBackgroundPlaying = IsPlayingInTab(mBackgroundProject);
        if (shouldHostPlay && isBackgroundPlaying)
        {
            return;
        }
        if (shouldHostPlay)
        {
            session->setIsPlaying(false, input.hostTime);
        }
        else if (isBackgroundPlaying)
        {
            OnStopButtonEx(mBackgroundProject);
        }
        mBackgroundProject = nullptr;
        shouldHostPlay = false;
    }

    if (!mPlaying && shouldHostPlay)
    {
        if (hostPlaying) // both already run, for example when Puppet is enabled mid-song
        {
            beginPlaying(input);
            mStartedLocally = takesOver;
        }
        else
        {
            launch(input, session);
        }
    }
    else if (!mPlaying && hostPlaying && !mHostWasPlaying)
    {
        session->setIsPlaying(true, input.hostTime);
        beginPlaying(input);
        mStartedLocally = true;
    }
    else if (mPlaying && !shouldHostPlay)
    {
        OnStopButton();
        finishPlaying();
    }
    else if (mPlaying && !hostPlaying && mHostWasPlaying)
    {
        session->setIsPlaying(false, input.hostTime);
        finishPlaying();
    }
    else if (mPlaying)
    {
        updateLaunch(input, session);
    }

    mHostWasPlaying = IsHostPlaying();
}

// For up to about 20 ms after a start, the tick's position is still the previous playback's, which even
// moves on by a buffer (measured in REAPER 7.86).
bool Engine::isPositionValid(const TickInput& input)
{
    if (mPlaying && !mPlayPositionValid)
    {
        double staleEnd = mStalePlayPosition + (input.bufferTime * std::max(1., mUserPlayRate)) + MARKER_TIME_TOLERANCE;
        bool isStale = input.playPosition >= mStalePlayPosition && input.playPosition <= staleEnd;
        mPlayPositionValid = !isStale && input.playPosition >= mStartPosition - MARKER_TIME_TOLERANCE;
    }
    return !mPlaying || mPlayPositionValid;
}

void Engine::beginPlaying(const TickInput& input)
{
    mStalePlayPosition = input.playPosition;
    mStartPosition = 0.;
    mPlayPositionValid = false;
    mPlaying = true;
    mUserPlayRate = Master_GetPlayRate(nullptr);
    mPlayRateChanged = false;
    mCorrecting = false;
    mPositionKnown = false;
    mJumpOffset = 0.;
    mLandOffset = 0.;
    mPhaseOffsets.clear();
    mUnexpectedSamples = 0;
}

void Engine::finishPlaying()
{
    abortLaunch();
    if (mPlayRateChanged)
    {
        CSurf_OnPlayRateChange(mUserPlayRate);
    }
    mPlayRateChanged = false;
    mCorrecting = false;
    mPlaying = false;
    mStartedLocally = false;
    mTimelineOffset = 0.;
}

void Engine::startTransport(const TickInput& input)
{
    mStalePlayPosition = input.playPosition;
    mStartPosition = GetCursorPosition();
    mPlayPositionValid = false;
    OnPlayButton();
}

void Engine::launch(const TickInput& input, ableton::Link::SessionState* session)
{
    beginPlaying(input);
    mTempoKnown = false; // the cursor may have moved to another tempo
    if (IsLaunchQuantized(input.numPeers))
    {
        preparePreroll(input, session);
    }
    else
    {
        startTransport(input);
    }
}

// Quantized launch: play the rest of the session's current quantum in a temporary region after the
// project's end, then let REAPER jump seamlessly to the launch position.
//
//   | project ... target ... | ... |  pre-roll region  |
//                 ^                      ^ start here  |
//                 +------------ jump at its end -------+
//
// Editing the project takes milliseconds, so the start waits for the next tick and its fresh time.
void Engine::preparePreroll(const TickInput& input, ableton::Link::SessionState* session)
{
    PreventUIRefresh(3);
    RemoveLaunchLeftovers(nullptr);

    bool isLeading = mMaster && !mTempoPending;
    double rate = masterRate();
    if (isLeading)
    {
        pushTempo(GetActiveTempo(nullptr, GetLaunchTarget()).bpm * rate, input, session);
    }
    double bpm = session->tempo() / rate;
    mPrerollQuantum = mQuantum;
    mPrerollBeatTime = 60. / session->tempo();
    double regionLength = 60. / bpm * mPrerollQuantum;

    // A tempo change moves the measures after it, so find the target again.
    if (!isLeading)
    {
        SetActiveTempo(nullptr, GetLaunchTarget(), bpm);
    }
    double target = GetLaunchTarget();
    ActiveTempo targetTempo = GetActiveTempo(nullptr, target);
    mTargetStart = target;
    mTargetRegion = AddProjectMarker2(nullptr, true, target, target + regionLength, TARGET_NAME, -1, 0);

    // The first marker of a project makes REAPER add another one at 0 s.
    mFirstMarkerAdded = CountTempoTimeSigMarkers(nullptr) == 0;
    double start = GetMeasureAt(GetProjectLength(nullptr)).end;
    SetTempoTimeSigMarker(nullptr, -1, start, -1, -1., bpm, targetTempo.numerator, targetTempo.denominator, false);
    mPrerollRegion = AddProjectMarker2(nullptr, true, start, start + regionLength, PREROLL_NAME, -1, 0);
    MediaTrack* track = GetTrack(nullptr, 0);
    if (track) // the item keeps REAPER from stopping at the end of the project
    {
        mPrerollItem = CreateNewMIDIItemInProj(track, start, start + regionLength, nullptr);
    }
    mPrerollStart = start;
    PreventUIRefresh(-3);

    session->requestBeatAtStartPlayingTime(0., mPrerollQuantum);
    mLaunchStage = LAUNCH_PREPARED;
    mTempoMapChanged = true;
}

void Engine::startPreroll(const TickInput& input, ableton::Link::SessionState* session)
{
    // REAPER starts in the first buffer that begins once OnPlayButton has done its work.
    double nextBuffer = ((input.hostTime - input.now).count() / 1.0e6) - GetOutputLatency();
    double missedBuffers = std::max(0., std::ceil((TRANSPORT_START_TIME - nextBuffer) / input.bufferTime));
    std::chrono::microseconds heardTime =
        input.hostTime + std::chrono::microseconds(llround(missedBuffers * input.bufferTime * 1.0e6));

    double elapsedTime = session->phaseAtTime(heardTime, mPrerollQuantum) * mPrerollBeatTime;
    double remainingTime = (mPrerollQuantum * mPrerollBeatTime) - elapsedTime;
    if (remainingTime < MIN_COUNT_IN_TIME && mPrerollQuantum * mPrerollBeatTime > 2. * MIN_COUNT_IN_TIME)
    {
        return; // too late to queue the jump, so start with the next quantum
    }

    if (!mMaster && Master_GetPlayRate(nullptr) != 1.)
    {
        setPlayRate(1.); // the count-in runs at the session's speed
    }
    SetEditCurPos(mPrerollStart + ((elapsedTime + mLaunchOffset) * masterRate()), false, false);
    startTransport(input);
    mLaunchStage = LAUNCH_STARTED;
}

void Engine::updateLaunch(const TickInput& input, ableton::Link::SessionState* session)
{
    if (mLaunchStage == LAUNCH_PREPARED)
    {
        startPreroll(input, session);
    }
    else if (mLaunchStage == LAUNCH_STARTED)
    {
        // REAPER jumps at once when the play position is not in a region yet, or not any more.
        if (!isPositionValid(input) || input.playPosition < mPrerollStart)
        {
            return;
        }
        GoToRegion(nullptr, mTargetRegion, false);
        mLaunchStage = LAUNCH_QUEUED;
    }
    else if (mLaunchStage == LAUNCH_QUEUED)
    {
        // The position that syncTempo uses as well, so both see the landing in the same tick.
        // GetPlayPosition, which is what is heard, gets there later.
        int index = -1;
        GetLastMarkerAndCurRegion(nullptr, input.playPosition, nullptr, &index);
        int id = 0;
        if (index >= 0)
        {
            EnumProjectMarkers2(nullptr, index, nullptr, nullptr, nullptr, nullptr, &id);
        }
        // A tick can come after the target region, and a tempo edit can move the pre-roll region.
        bool isPastTarget = input.playPosition < mPrerollStart && (index < 0 || id != mPrerollRegion);
        if (isPastTarget || (index >= 0 && id == mTargetRegion))
        {
            removePreroll();
        }
    }
}

// Moves REAPER from the count-in to the target, whether it plays on or not.
void Engine::abortLaunch()
{
    if (mLaunchStage == LAUNCH_NONE)
    {
        return;
    }
    bool isCountingIn = mLaunchStage != LAUNCH_PREPARED;
    removePreroll();
    if (isCountingIn)
    {
        SetEditCurPos2(mProject, mTargetStart, false, true);
    }
}

void Engine::removePreroll()
{
    PreventUIRefresh(3);
    if (mPrerollItem && ValidatePtr2(mProject, mPrerollItem, "MediaItem*"))
    {
        DeleteTrackMediaItem(GetMediaItem_Track(mPrerollItem), mPrerollItem);
    }
    mPrerollItem = nullptr;

    if (DeleteTempoMarkerAt(mProject, mPrerollStart))
    {
        DeleteProjectMarker(mProject, mTargetRegion, true);
        DeleteProjectMarker(mProject, mPrerollRegion, true);
    }
    else // a tempo edit before it moved the count-in
    {
        RemoveLaunchLeftovers(mProject);
    }
    if (mFirstMarkerAdded && CountTempoTimeSigMarkers(mProject) == 1)
    {
        double bpm = GetActiveTempo(mProject, 0.).bpm;
        DeleteTempoMarkerAt(mProject, 0.);
        SetActiveTempo(mProject, 0., bpm);
    }
    PreventUIRefresh(-3);

    mLaunchStage = LAUNCH_NONE;
    mTempoKnown = false;
    mTempoPending = mTempoPending || mTempoPendingAtTarget;
    mTempoPendingAtTarget = false;
    mTempoMapChanged = true;
}

void Engine::updateQuantum(const ActiveTempo& tempo)
{
    if (tempo.numerator == mNumerator && tempo.denominator == mDenominator)
    {
        return;
    }
    bool isFirst = mDenominator == 0;
    mNumerator = tempo.numerator;
    mDenominator = tempo.denominator;
    if (isFirst && mQuantumSet)
    {
        return;
    }
    mQuantum = 4. * tempo.numerator / tempo.denominator;
    mQuantumSet = false;
}

void Engine::pushTempo(double bpm, const TickInput& input, ableton::Link::SessionState* session) const
{
    bpm = ClampToLinkRange(bpm);
    if (mLocalTempoPush && !IsSameTempo(bpm, session->tempo()))
    {
        session->setTempo(bpm, input.hostTime);
    }
}

// Whichever side changed since the last tick passes its tempo to the other. While REAPER is stopped,
// only an edit counts as its change; moving the cursor into another tempo does not. The tempo that it
// then starts in does: a local start brings it to the session, while a Puppet that a peer starts adopts
// the session's. A Master overrides the peers' tempo with the tempo that it is heard at, its play rate
// included; only a request made through ReaBlink changes it. While another tab plays for the session,
// this one's tempo is not heard and stays out of it.
void Engine::syncTempo(double position, ActiveTempo host, const TickInput& input, ableton::Link::SessionState* session)
{
    bool isInLaunch = mLaunchStage != LAUNCH_NONE;
    // When Master is turned off, its count-in goes on at the same speed until it lands.
    double rate = isInLaunch && !mMaster ? mMasterRate : masterRate();
    // A stopped Puppet that was Master keeps its tempo and play rate.
    if (Differs(rate, mMasterRate, PLAY_RATE_TOLERANCE) && (mMaster || mPlaying))
    {
        mTempoKnown = false;
    }

    // Without peers there is no session to join, so REAPER's tempo wins at first.
    bool sessionChanged = mTempoKnown ? !IsSameTempo(session->tempo(), mSessionTempo) : input.numPeers > 0;
    bool hostChanged = !mTempoKnown || mStartedLocally;
    if (!hostChanged && mPlaying)
    {
        hostChanged = Differs(host.bpm, mHostTempo, TEMPO_TOLERANCE);
    }
    else if (!hostChanged && (host.index == mMarkerIndex || position == mTempoPosition))
    {
        hostChanged = Differs(host.markerBpm, mMarkerTempo, TEMPO_TOLERANCE);
    }

    if (mTempoPending || (sessionChanged && !mMaster))
    {
        mTempoPendingAtTarget = mTempoPendingAtTarget || (isInLaunch && mTempoPending);
        mTempoPending = mPlaying && IsInLastLoopBeat(position);
        if (!mTempoPending && SetActiveTempo(nullptr, position, session->tempo() / rate))
        {
            mTempoMapChanged = true;
            host = GetActiveTempo(nullptr, position);
        }
    }
    else if (!mBackgroundProject && (mMaster ? sessionChanged || hostChanged : hostChanged && !isInLaunch))
    {
        pushTempo(host.bpm * rate, input, session);
    }

    mSessionTempo = session->tempo();
    mHostTempo = host.bpm;
    mMasterRate = rate;
    mMarkerTempo = host.markerBpm;
    mMarkerIndex = host.index;
    mTempoPosition = position;
    mTempoKnown = true;
    mStartedLocally = false;
}

void Engine::syncPhase(const TickInput& input, ableton::Link::SessionState* session)
{
    if (!input.isPlayPositionCurrent)
    {
        return;
    }

    double position = input.playPosition;
    int measure = 0;
    int measureLength = 4;
    int denominator = 4;
    double beat = TimeMap2_timeToBeats(nullptr, position, &measure, &measureLength, nullptr, &denominator);
    double beatLength = 4. / denominator; // in quarter notes, as Link counts
    double sessionBeat = session->beatAtTime(input.hostTime, mQuantum);

    bool isLeading = mMaster || input.numPeers == 0;
    double quarterNotes = TimeMap2_timeToQN(nullptr, position);
    bool jumped = mPositionKnown && std::fabs(quarterNotes - mPreviousPosition) > 0.5 && sessionBeat > 1.;
    mPreviousPosition = quarterNotes;
    mPositionKnown = true;
    bool looped = false;
    if (jumped && GetSetRepeat(-1) == 1)
    {
        double loopStart = 0.;
        double loopEnd = 0.;
        GetSet_LoopTimeRange(false, true, &loopStart, &loopEnd, false);
        looped = position > loopStart && position < loopEnd;
        if (looped)
        {
            double startBeat = TimeMap2_timeToBeats(nullptr, loopStart, &measure, nullptr, nullptr, nullptr);
            double endBeat = TimeMap2_timeToBeats(nullptr, loopEnd, &measure, nullptr, nullptr, nullptr);
            mJumpOffset = std::fmod(mJumpOffset + endBeat, 1.);
            mLandOffset = std::fmod(mLandOffset + startBeat, 1.);
        }
    }
    if (jumped && !looped)
    {
        session->requestBeatAtTime(std::fmod(beat, 1.) * beatLength, input.hostTime, beatLength);
        if (isLeading) // the session goes along, so the earlier loops no longer count
        {
            mJumpOffset = 0.;
            mLandOffset = 0.;
        }
    }

    beat += mJumpOffset - mLandOffset;
    double hostPhase = std::fmod(beat, 1.);
    double sessionPhase = session->phaseAtTime(input.hostTime, beatLength) / beatLength;
    double phaseOffset = hostPhase - sessionPhase;
    phaseOffset -= std::round(phaseOffset); // the shorter way round the beat
    double sample = phaseOffset * 60. / session->tempo() * beatLength;

    if (jumped || isJump(sample, input.now))
    {
        restartMeasurement();
    }
    mPhaseOffsets.add(sample);
    mTimelineOffset = mPhaseOffsets.average();
    if (mLaunchStage != LAUNCH_NONE)
    {
        return;
    }

    if (isLeading)
    {
        // Like the project's quarter notes, but in phase with the measure: the one after a 7/8 measure starts
        // at 3.5 quarter notes.
        double phase = beat * beatLength;
        leadPhase(quarterNotes + std::remainder(phase - quarterNotes, measureLength * beatLength), input, session);
    }
    else if (GetToggleCommandState(ACTION_EXTERNAL_TIMECODE_SYNC) == 0)
    {
        followPhase(input);
    }
}

double Engine::expectedPhaseOffset(std::chrono::microseconds now)
{
    if (!mCorrecting)
    {
        return mPhaseOffsets.average();
    }
    double elapsed = (now - mCorrectionStart).count() / 1.0e6;
    return mCorrectionOffset + (mRateCorrection * elapsed);
}

// The session or REAPER moved, so earlier samples and a running correction no longer apply.
bool Engine::isJump(double sample, std::chrono::microseconds now)
{
    if (mPhaseOffsets.count() > 0 && Differs(sample, expectedPhaseOffset(now), JUMP_TOLERANCE))
    {
        mUnexpectedSamples++;
    }
    else
    {
        mUnexpectedSamples = 0;
    }
    return mUnexpectedSamples >= JUMP_SAMPLES;
}

void Engine::restartMeasurement()
{
    mPhaseOffsets.clear();
    mUnexpectedSamples = 0;
    if (mCorrecting)
    {
        setPlayRate(1.);
    }
    mCorrecting = false;
}

void Engine::leadPhase(double beats, const TickInput& input, ableton::Link::SessionState* session)
{
    if (mCorrecting) // Master was turned on meanwhile
    {
        restartMeasurement();
    }
    if (mPhaseOffsets.count() < MIN_LEAD_SAMPLES || std::fabs(mTimelineOffset) <= PHASE_TOLERANCE)
    {
        return;
    }
    session->forceBeatAtTime(beats, input.hostTime, mQuantum);
    restartMeasurement();
}

// REAPER applies a play rate exactly and from the next buffer on, so the rate and the time that
// remove an offset can be calculated: measure at rate 1, correct, then measure again.
void Engine::followPhase(const TickInput& input)
{
    if (mCorrecting)
    {
        if (input.now >= mCorrectionEnd)
        {
            restartMeasurement();
        }
        return;
    }
    if (Master_GetPlayRate(nullptr) != 1.)
    {
        setPlayRate(1.);
        restartMeasurement();
        return;
    }
    double offset = mTimelineOffset;
    if (mPhaseOffsets.count() < MIN_FOLLOW_SAMPLES || std::fabs(offset) <= PHASE_TOLERANCE)
    {
        return;
    }

    double correction = std::min(std::fabs(offset) / CORRECTION_TIME, MAX_RATE_CORRECTION);
    mRateCorrection = offset > 0. ? -correction : correction;
    mCorrectionOffset = offset;
    mCorrectionStart = input.now;
    mCorrectionEnd = input.now + std::chrono::microseconds(llround(std::fabs(offset) / correction * 1.0e6));
    mCorrecting = true;
    setPlayRate(1. + mRateCorrection);
}

// Project time runs this much faster than the session's. A Puppet follows at rate 1, and the few cents
// of its corrections are no change of tempo.
double Engine::masterRate() const
{
    return mMaster && !mCorrecting ? Master_GetPlayRate(nullptr) : 1.;
}

void Engine::setPlayRate(double rate)
{
    mPlayRateChanged = true;
    CSurf_OnPlayRateChange(rate);
}
} // namespace reablink
