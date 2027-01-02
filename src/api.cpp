#include "api.hpp"

#include "buffer_timing.hpp"
#include "config.h"
#include "engine.hpp"
#include <reascript_vararg.h>
#include <realtime_check.h>

#include <WDL/wdltypes.h>
#include <ableton/Link.hpp>
#include <cmath>
#include <memory>
#include <reaper_plugin_functions.h>
#include <string>

#define TICK_INTERVAL       12   // ms
#define MAX_LATE_BUFFERS    8    // buffer lengths, as some drivers ask for several buffers in a row
#define DEFAULT_BUFFER_TIME 0.01 // seconds, while no audio runs

// Limits for the numbers that scripts pass
#define MAX_POSITION 1e10 // seconds or beats, so that Link's 64 bit microseconds and microbeats don't overflow
#define MAX_TEMPO    1e10 // BPM, either sign; Link limits it further, to 20 to 999
#define MIN_QUANTUM  1e-6 // beats, Link's resolution
#define MAX_QUANTUM  1e4  // beats; REAPER's longest measure, 255/1, has 1020

// Ends of function descriptions
#define IGNORES_BAD_NUMBERS  " Does nothing when a number is out of range."
#define ZERO_FOR_BAD_NUMBERS " Returns 0 when a number is out of range."

namespace reablink
{
// REAPER's action IDs
enum TransportCommand
{
    COMMAND_PLAY = 1007,
    COMMAND_PAUSE = 1008,
    COMMAND_STOP = 1016,
    COMMAND_PLAY_STOP = 40044,
    COMMAND_PLAY_PAUSE = 40073,
    COMMAND_TEMPO_UP_1_BPM = 41129,
    COMMAND_TEMPO_DOWN_1_BPM = 41130,
    COMMAND_TEMPO_UP_10_PERCENT = 41131,
    COMMAND_TEMPO_DOWN_10_PERCENT = 41132,
    COMMAND_TEMPO_DOUBLE = 41133,
    COMMAND_TEMPO_HALF = 41134,
    COMMAND_TEMPO_UP_10_BPM = 41135,
    COMMAND_TEMPO_DOWN_10_BPM = 41136,
    COMMAND_TEMPO_UP_TENTH_BPM = 41137,
    COMMAND_TEMPO_DOWN_TENTH_BPM = 41138,
};

class LinkSession
{
public:
    LinkSession()
        : link(Master_GetTempo())
    {
    }

    ableton::Link link;
    Engine engine;
};

// Everything here runs on REAPER's main thread, except OnAudioBuffer(). The first setter that needs the session creates
// it, so an unused ReaBlink starts no threads. Getters return defaults while there is none.
static std::unique_ptr<LinkSession> linkSession;

static bool isRunning{false};
static bool isTicking{false};
static bool isDisablePending{false};   // until the end of a tick
static bool isPuppetOffPending{false}; // the same
static bool isCapturingCommands{false};
static bool isStartStopSyncEnabled{false}; // applies to Link only while it is enabled
static UINT_PTR timerId{0};

static BufferTimingFeed bufferTimingFeed; // written by the audio thread

static const ableton::Link::Clock LINK_CLOCK;

// Link shares its session with threads of its own. So the functions with ALLOW_BLOCKING_HERE() may use its locks and
// the heap, and nothing else that REAPER calls.
static LinkSession* RequireLinkSession()
{
    ALLOW_BLOCKING_HERE();
    if (!linkSession)
    {
        linkSession = std::make_unique<LinkSession>();
    }
    return linkSession.get();
}

static ableton::Link::SessionState CaptureState(LinkSession* session)
{
    ALLOW_BLOCKING_HERE();
    return session->link.captureAppSessionState();
}

static void CommitState(LinkSession* session, const ableton::Link::SessionState& state)
{
    ALLOW_BLOCKING_HERE();
    session->link.commitAppSessionState(state);
}

static void EnableLink(LinkSession* session, bool enable)
{
    ALLOW_BLOCKING_HERE();
    session->link.enable(enable);
}

static void EnableStartStopSync(LinkSession* session, bool enable)
{
    ALLOW_BLOCKING_HERE();
    session->link.enableStartStopSync(enable);
}

static std::chrono::microseconds DoubleToMicros(double time)
{
    return std::chrono::microseconds(llround(time * 1.0e6));
}

static double MicrosToDouble(std::chrono::microseconds time)
{
    return std::chrono::duration<double>(time).count();
}

// Both are false for NaN.
static bool IsPosition(double secondsOrBeats)
{
    return std::fabs(secondsOrBeats) <= MAX_POSITION;
}

static bool IsTempo(double bpm)
{
    return std::fabs(bpm) <= MAX_TEMPO;
}

static bool IsQuantum(double quantum)
{
    return quantum >= MIN_QUANTUM && quantum <= MAX_QUANTUM;
}

static void ApplyPendingChanges();

static void CALLBACK OnTimer(HWND hwnd, UINT message, UINT_PTR id, DWORD time) REALTIME_CHECKED
{
    (void)hwnd;
    (void)message;
    (void)time;
    if (id != timerId || isTicking) // a REAPER call in a tick can run the next timer message
    {
        return;
    }
    isTicking = true;

    BufferTiming timing = {};
    unsigned buffer = bufferTimingFeed.read(&timing);
    // REAPER moves the play position while it processes a buffer, so the position belongs to this
    // timing only when it was read after that and before the next buffer.
    bool wasFinished = bufferTimingFeed.isLatestFinished(buffer);
    double playPosition = GetPlayPosition2();
    bool isPlayPositionCurrent = wasFinished && bufferTimingFeed.isLatestFinished(buffer);

    LinkSession* session = linkSession.get();
    std::chrono::microseconds now = LINK_CLOCK.micros();
    double bufferTime = timing.sampleRate > 0. ? timing.length / timing.sampleRate : 0.;
    double nextBufferTime = timing.startTime + bufferTime;
    if (Audio_IsRunning() == 0 || MicrosToDouble(now) - nextBufferTime >= MAX_LATE_BUFFERS * bufferTime)
    {
        // No audio runs, for example because REAPER closed the device in the background. The session
        // can still change the tempo and start REAPER, which opens the device: schedule for now.
        bufferTime = DEFAULT_BUFFER_TIME;
        nextBufferTime = MicrosToDouble(now);
        isPlayPositionCurrent = false;
    }

    TickInput input = {};
    input.now = now;
    input.bufferTime = bufferTime;
    input.hostTime = DoubleToMicros(nextBufferTime + GetOutputLatency());
    input.playPosition = playPosition;
    input.isPlayPositionCurrent = isPlayPositionCurrent;
    input.numPeers = (int)session->link.numPeers();

    ableton::Link::SessionState state = CaptureState(session);
    if (session->engine.tick(input, &state)) // committing allocates and wakes Link's thread
    {
        CommitState(session, state);
    }
    isTicking = false;
    ApplyPendingChanges();
}

static void OnAudioBuffer(bool isPost, int length, double sampleRate, audio_hook_register_t* hook) REALTIME_CHECKED
{
    (void)hook;
    if (isPost)
    {
        bufferTimingFeed.endBuffer();
    }
    else
    {
        bufferTimingFeed.beginBuffer({length, sampleRate, LINK_CLOCK.micros().count() / 1.0e6});
    }
}

static audio_hook_register_t audioHook{OnAudioBuffer, nullptr, nullptr, 0, 0, nullptr};

static bool StartTicking()
{
    if (Audio_RegHardwareHook(true, &audioHook) <= 0)
    {
        return false;
    }
    timerId = SetTimer(nullptr, 0, TICK_INTERVAL, &OnTimer);
    if (timerId == 0)
    {
        Audio_RegHardwareHook(false, &audioHook);
    }
    return timerId != 0;
}

static void StopTicking()
{
    KillTimer(nullptr, timerId);
    timerId = 0;
    Audio_RegHardwareHook(false, &audioHook);
}

static bool ProcessExtensionLine(
    const char* line,
    ProjectStateContext* context,
    bool isUndo,
    project_config_extension_t* extension
) REALTIME_CHECKED
{
    (void)line;
    (void)context;
    (void)isUndo;
    (void)extension;
    return false;
}

static void
SaveExtensionConfig(ProjectStateContext* context, bool isUndo, project_config_extension_t* extension) REALTIME_CHECKED
{
    (void)context;
    (void)isUndo;
    (void)extension;
}

// REAPER also calls this for a new project.
static void BeginLoadProjectState(bool isUndo, project_config_extension_t* extension) REALTIME_CHECKED
{
    (void)extension;
    LinkSession* session = linkSession.get();
    if (!isUndo && session)
    {
        session->engine.forgetProject();
    }
}

static project_config_extension_t
    projectExtension{ProcessExtensionLine, SaveExtensionConfig, BeginLoadProjectState, nullptr};

/*! @brief Get timeline offset.
 *  Realtime-safe: yes
 */
double GetTimelineOffset() REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    return session ? session->engine.timelineOffset() : 0.;
}

const char* defstring_GetTimelineOffset =
    "double\0\0\0"
    "Get timeline offset. This is the offset between "
    "REAPER timeline and Link session timeline.";

/*! @brief Get audio buffer timing information.
 *  Realtime-safe: yes
 */
void GetAudioBufferTimingInfo(int* lenOut, double* srateOut, double* timeOut) REALTIME_CHECKED
{
    BufferTiming timing = {};
    bufferTimingFeed.read(&timing);
    *lenOut = timing.length;
    *srateOut = timing.sampleRate;
    *timeOut = timing.startTime;
}

const char* defstring_GetAudioBufferTimingInfo =
    "void\0int*,double*,double*\0lenOut,srateOut,timeOut\0"
    "Get audio buffer timing information. This is the length (size) of audio "
    "buffer in samples, sample rate and 'latest audio buffer switch wall clock "
    "time' in seconds.";

/*! @brief Is Link currently enabled?
 *  Realtime-safe: yes
 */
bool GetEnabled() REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    return session && session->link.isEnabled();
}

const char* defstring_GetEnabled =
    "bool\0\0\0"
    "Is Blink currently enabled?";

// Link ignores a start or stop in the same microsecond as the one before, such as one that a tick has just committed.
static void CommitStartStop(LinkSession* session, const ableton::Link::SessionState& state)
{
    std::chrono::microseconds now = LINK_CLOCK.micros();
    while (LINK_CLOCK.micros() == now)
    {
    }
    CommitState(session, state);
}

static void StopLocalSession(LinkSession* session)
{
    ableton::Link::SessionState state = CaptureState(session);
    if (!state.isPlaying())
    {
        return;
    }
    state.setIsPlaying(false, LINK_CLOCK.micros());
    CommitStartStop(session, state);
}

/*! @brief Enable/disable Link.
 *  Realtime-safe: no
 *  Link stays disabled when REAPER refuses the timer or the audio hook.
 */
void SetEnabled(bool enable) REALTIME_CHECKED
{
    isDisablePending = isTicking && !enable;
    if (isDisablePending)
    {
        return;
    }
    if (enable == isRunning)
    {
        return;
    }

    LinkSession* session = RequireLinkSession();
    if (enable)
    {
        // Nothing from before may start REAPER.
        StopLocalSession(session);
        session->engine.release();
        isRunning = StartTicking();
        if (!isRunning)
        {
            return;
        }
        EnableStartStopSync(session, isStartStopSyncEnabled);
        EnableLink(session, true);
    }
    else
    {
        isRunning = false;
        StopTicking();
        session->engine.release();
        // Link leaves the session on another thread, possibly after it has handled this stop, so
        // the peers keep playing only because start/stop sync is off by then.
        EnableStartStopSync(session, false);
        EnableLink(session, false);
        StopLocalSession(session);
    }
}

const char* defstring_SetEnabled =
    "void\0bool\0enable\0"
    "Enable/disable Blink. In Blink methods "
    "transport, tempo and timeline refer "
    "to Link session, not local REAPER instance. "
    "Stays disabled when REAPER refuses the audio "
    "hook or the timer, see Blink_GetEnabled.";

/*! @brief: Is start/stop synchronization enabled?
 *  Realtime-safe: yes
 */
bool GetStartStopSyncEnabled() REALTIME_CHECKED
{
    return isStartStopSyncEnabled;
}

const char* defstring_GetStartStopSyncEnabled =
    "bool\0\0\0"
    "Is start/stop synchronization enabled?";

/*! @brief: Enable start/stop synchronization.
 *  Realtime-safe: no
 */
void SetStartStopSyncEnabled(bool enable) REALTIME_CHECKED
{
    isStartStopSyncEnabled = enable;
    if (isRunning)
    {
        EnableStartStopSync(linkSession.get(), enable);
    }
}

const char* defstring_SetStartStopSyncEnabled =
    "void\0bool\0enable\0"
    "Enable start/stop synchronization.";

/*! @brief How many peers are currently connected
 * in a Link session?
 *  Realtime-safe: yes
 */
int GetNumPeers() REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    return session ? (int)session->link.numPeers() : 0;
}

const char* defstring_GetNumPeers =
    "int\0\0\0"
    "How many peers are currently connected in "
    "Link session?";

/*! @brief The clock used by Link.
 *  Realtime-safe: yes
 *
 *  @discussion The Clock type is a
 * platform-dependent representation of the system
 * clock.
 */
double GetClockNow() REALTIME_CHECKED
{
    return MicrosToDouble(LINK_CLOCK.micros());
}

const char* defstring_GetClockNow =
    "double\0\0\0"
    "Clock used by Blink.";

/*! @brief: The tempo of the timeline, in Beats
 * Per Minute.
 *
 *  @discussion This is a stable value that is
 * appropriate for display to the user. Beat time
 * progress will not necessarily match this tempo
 * exactly because of clock drift compensation.
 * Without a session this is REAPER's tempo, with
 * which a session would begin; only the main
 * thread may ask for that.
 */
double GetTempo() REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    return session ? CaptureState(session).tempo() : Master_GetTempo();
}

const char* defstring_GetTempo =
    "double\0\0\0"
    "Tempo of timeline, in quarter note Beats Per "
    "Minute.";

/*! @brief: Set the timeline tempo to the given
 * bpm value, taking effect at the given time.
 */
void SetTempoAtTime(double bpm, double time) REALTIME_CHECKED
{
    if (!IsTempo(bpm) || !IsPosition(time))
    {
        return;
    }
    LinkSession* session = RequireLinkSession();
    ableton::Link::SessionState state = CaptureState(session);
    state.setTempo(bpm, DoubleToMicros(time));
    CommitState(session, state);
    session->engine.followSessionTempo();
}

const char* defstring_SetTempoAtTime =
    "void\0double,double\0bpm,time\0"
    "Set tempo to given bpm value, taking effect (heard from speakers) "
    "at given wall clock time." IGNORES_BAD_NUMBERS;

/*! @brief: Set the timeline tempo to the given
 * bpm value.
 */
void SetTempo(double bpm) REALTIME_CHECKED
{
    SetTempoAtTime(bpm, GetClockNow());
}

const char* defstring_SetTempo =
    "void\0double\0bpm\0"
    "Set timeline tempo to given bpm value." IGNORES_BAD_NUMBERS;

/*! @brief: Get the beat value corresponding to
 * the given time for the given quantum.
 *
 *  @discussion: The magnitude of the resulting
 * beat value is unique to this Link instance, but
 * its phase with respect to the provided quantum
 * is shared among all session peers. For
 * non-negative beat values, the following
 * property holds: fmod(beatAtTime(t, q), q) ==
 * phaseAtTime(t, q)
 */
double GetBeatAtTime(double time, double quantum) REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    if (!session || !IsPosition(time) || !IsQuantum(quantum))
    {
        return 0.;
    }
    return CaptureState(session).beatAtTime(DoubleToMicros(time), quantum);
}

const char* defstring_GetBeatAtTime =
    "double\0double,double\0time,quantum\0"
    "Get session beat value corresponding to given "
    "time for given quantum." ZERO_FOR_BAD_NUMBERS;

/*! @brief: Get the session phase at the given
 * time for the given quantum.
 *
 *  @discussion: The result is in the interval [0,
 * quantum). The result is equivalent to
 * fmod(beatAtTime(t, q), q) for non-negative beat
 * values. This method is convenient if the client
 * is only interested in the phase and not the
 * beat magnitude. Also, unlike fmod, it handles
 * negative beat values correctly.
 */
double GetPhaseAtTime(double time, double quantum) REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    if (!session || !IsPosition(time) || !IsQuantum(quantum))
    {
        return 0.;
    }
    return CaptureState(session).phaseAtTime(DoubleToMicros(time), quantum);
}

const char* defstring_GetPhaseAtTime =
    "double\0double,double\0time,quantum\0"
    "Get session phase at given time for given "
    "quantum." ZERO_FOR_BAD_NUMBERS;

/*! @brief: Get the time at which the given beat
 * occurs for the given quantum.
 *
 *  @discussion: The inverse of beatAtTime,
 * assuming a constant tempo.
 * beatAtTime(timeAtBeat(b, q), q) === b.
 */
double GetTimeAtBeat(double beat, double quantum) REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    if (!session || !IsPosition(beat) || !IsQuantum(quantum))
    {
        return 0.;
    }
    return MicrosToDouble(CaptureState(session).timeAtBeat(beat, quantum));
}

const char* defstring_GetTimeAtBeat =
    "double\0double,double\0beat,quantum\0"
    "Get time at which given beat occurs for given "
    "quantum." ZERO_FOR_BAD_NUMBERS;

/*! @brief: Attempt to map the given beat to the
 * given time in the context of the given quantum.
 *
 *  @discussion: This method behaves differently
 * depending on the state of the session. If no
 * other peers are connected, then this instance
 * is in a session by itself and is free to re-map
 * the beat/time relationship whenever it pleases.
 * In this case, beatAtTime(time, quantum) == beat
 * after this method has been called.
 *
 *  If there are other peers in the session, this
 * instance should not abruptly re-map the
 * beat/time relationship in the session because
 * that would lead to beat discontinuities among
 * the other peers. In this case, the given beat
 * will be mapped to the next time value greater
 * than the given time with the same phase as the
 * given beat.
 *
 *  This method is specifically designed to enable
 * the concept of "quantized launch" in client
 * applications. If there are no other peers in
 * the session, then an event (such as starting
 * transport) happens immediately when it is
 * requested. If there are other peers, however,
 * we wait until the next time at which the
 * session phase matches the phase of the event,
 * thereby executing the event in-phase with the
 * other peers in the session. The client only
 * needs to invoke this method to achieve this
 * behavior and should not need to explicitly
 * check the number of peers.
 */
void SetBeatAtTimeRequest(double beat, double time, double quantum) REALTIME_CHECKED
{
    if (!IsPosition(beat) || !IsPosition(time) || !IsQuantum(quantum))
    {
        return;
    }
    LinkSession* session = RequireLinkSession();
    ableton::Link::SessionState state = CaptureState(session);
    state.requestBeatAtTime(beat, DoubleToMicros(time), quantum);
    CommitState(session, state);
}

const char* defstring_SetBeatAtTimeRequest =
    "void\0double,double,double\0beat,time,quantum\0"
    "Attempt to map given beat to given time in "
    "context of given quantum." IGNORES_BAD_NUMBERS;

/*! @brief: Rudely re-map the beat/time
 * relationship for all peers in a session.
 *
 *  @discussion: DANGER: This method should only
 * be needed in certain special circumstances.
 * Most applications should not use it. It is very
 * similar to requestBeatAtTime except that it
 * does not fall back to the quantizing behavior
 * when it is in a session with other peers.
 * Calling this method will unconditionally map
 * the given beat to the given time and broadcast
 * the result to the session. This is very
 * anti-social behavior and should be avoided.
 *
 *  One of the few legitimate uses of this method
 * is to synchronize a Link session with an
 * external clock source. By periodically forcing
 * the beat/time mapping according to an external
 * clock source, a peer can effectively bridge
 * that clock into a Link session. Much care must
 * be taken at the application layer when
 * implementing such a feature so that users do
 * not accidentally disrupt Link sessions that
 * they may join.
 */
void SetBeatAtTimeForce(double beat, double time, double quantum) REALTIME_CHECKED
{
    if (!IsPosition(beat) || !IsPosition(time) || !IsQuantum(quantum))
    {
        return;
    }
    LinkSession* session = RequireLinkSession();
    ableton::Link::SessionState state = CaptureState(session);
    state.forceBeatAtTime(beat, DoubleToMicros(time), quantum);
    CommitState(session, state);
}

const char* defstring_SetBeatAtTimeForce =
    "void\0double,double,double\0beat,time,quantum\0"
    "Rudely re-map beat/time relationship for all "
    "peers in Link session." IGNORES_BAD_NUMBERS;

/*! @brief: Set if transport should be playing or
 * stopped, taking effect at the given time.
 */
void SetPlaying(bool playing, double time) REALTIME_CHECKED
{
    if (!IsPosition(time))
    {
        return;
    }
    LinkSession* session = RequireLinkSession();
    ableton::Link::SessionState state = CaptureState(session);
    state.setIsPlaying(playing, DoubleToMicros(time));
    CommitStartStop(session, state);
}

const char* defstring_SetPlaying =
    "void\0bool,double\0playing,time\0"
    "Set if transport should be playing or "
    "stopped, taking effect at given time." IGNORES_BAD_NUMBERS;

/*! @brief: Is transport playing? */
bool GetPlaying() REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    return session && CaptureState(session).isPlaying();
}

const char* defstring_GetPlaying =
    "bool\0\0\0"
    "Is transport playing?";

/*! @brief: Get the time at which a transport
 * start/stop occurs */
double GetTimeForPlaying() REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    return session ? MicrosToDouble(CaptureState(session).timeForIsPlaying()) : 0.;
}

const char* defstring_GetTimeForPlaying =
    "double\0\0\0"
    "Get time at which transport start/stop "
    "occurs.";

/*! @brief: Convenience function to attempt to map
 * the given beat to the time when transport is
 * starting to play in context of the given
 * quantum. This function evaluates to a no-op if
 * GetPlaying() equals false.
 */
void SetBeatAtStartPlayingTimeRequest(double beat, double quantum) REALTIME_CHECKED
{
    if (!IsPosition(beat) || !IsQuantum(quantum))
    {
        return;
    }
    LinkSession* session = RequireLinkSession();
    ableton::Link::SessionState state = CaptureState(session);
    state.requestBeatAtStartPlayingTime(beat, quantum);
    CommitState(session, state);
}

const char* defstring_SetBeatAtStartPlayingTimeRequest =
    "void\0double,double\0beat,quantum\0"
    "Convenience function to attempt to map "
    "given beat to time when transport is "
    "starting to play in context of given "
    "quantum. This function evaluates to a "
    "no-op if GetPlaying() equals false." IGNORES_BAD_NUMBERS;

/*! @brief: Convenience function to start or stop
 * transport at a given time and attempt to map
 * the given beat to this time in context of the
 * given quantum.
 */
void SetPlayingAndBeatAtTimeRequest(bool playing, double time, double beat, double quantum) REALTIME_CHECKED
{
    if (!IsPosition(time) || !IsPosition(beat) || !IsQuantum(quantum))
    {
        return;
    }
    LinkSession* session = RequireLinkSession();
    ableton::Link::SessionState state = CaptureState(session);
    state.setIsPlayingAndRequestBeatAtTime(playing, DoubleToMicros(time), beat, quantum);
    CommitStartStop(session, state);
}

const char* defstring_SetPlayingAndBeatAtTimeRequest =
    "void\0bool,double,double,double\0playing,"
    "time,beat,"
    "quantum\0"
    "Convenience function to start or stop "
    "transport at given time and attempt "
    "to map given beat to this time in context "
    "of given quantum." IGNORES_BAD_NUMBERS;

void StartStop() REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    if (!session) // enabling would drop the request anyway
    {
        return;
    }
    TransportRequest request = session->engine.transportRequest();
    bool isPlaying = request == REQUEST_NONE ? GetPlaying() : request != REQUEST_STOP;
    if (isPlaying)
    {
        session->engine.requestStop();
    }
    else
    {
        session->engine.requestStart();
    }
}

const char* defstring_StartStop =
    "void\0\0\0"
    "Transport start/stop.";

void SetQuantum(double quantum) REALTIME_CHECKED
{
    if (!IsQuantum(quantum))
    {
        return;
    }
    RequireLinkSession()->engine.setQuantum(quantum);
}

const char* defstring_SetQuantum =
    "void\0double\0quantum\0"
    "Set quantum. Usually this is set to length "
    "of one measure/bar in quarter notes. "
    "Follows the project again when the time "
    "signature at the play position or edit "
    "cursor changes." IGNORES_BAD_NUMBERS;

double GetQuantum() REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    return session ? session->engine.quantum() : 4.;
}

const char* defstring_GetQuantum =
    "double\0\0\0"
    "Get quantum.";

void SetLaunchOffset(double offset) REALTIME_CHECKED
{
    if (!IsPosition(offset))
    {
        return;
    }
    RequireLinkSession()->engine.setLaunchOffset(offset);
}

const char* defstring_SetLaunchOffset =
    "void\0double\0offset\0"
    "Set launch offset. This is used to compensate for possible constant REAPER "
    "transport launch delay, if such exists." IGNORES_BAD_NUMBERS;

void SetMaster(bool enable) REALTIME_CHECKED
{
    RequireLinkSession()->engine.setMaster(enable);
}

const char* defstring_SetMaster =
    "void\0bool\0enable\0"
    "Set Blink as Master. Puppet needs to be "
    "enabled first. Same as Puppet, but "
    "possible beat offset is broadcast to Link "
    "session, effectively forcing "
    "local REAPER timeline on peers. Tempo changes "
    "made by peers are ignored and overridden. Only one, if "
    "any, Blink should be Master in "
    "Link session.";

bool GetMaster() REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    return session && session->engine.isMaster();
}

const char* defstring_GetMaster =
    "bool\0\0\0"
    "Is Blink Master?";

// NOLINTNEXTLINE(readability-non-const-parameter): the type is part of the published function
void SetPuppet(bool enable, bool* localTempoPushEnabled = nullptr) REALTIME_CHECKED
{
    LinkSession* session = RequireLinkSession();
    session->engine.setLocalTempoPush(localTempoPushEnabled ? *localTempoPushEnabled : true);
    isPuppetOffPending = isTicking && !enable;
    if (!isPuppetOffPending)
    {
        session->engine.setPuppet(enable);
    }
}

// A REAPER call in a tick can run a script or a control surface that turns ReaBlink off.
static void ApplyPendingChanges()
{
    if (isPuppetOffPending)
    {
        linkSession->engine.setPuppet(false);
    }
    isPuppetOffPending = false;
    if (isDisablePending)
    {
        SetEnabled(false);
    }
}

const char* defstring_SetPuppet =
    "void\0bool,bool*\0enable,localTempoPushEnabledInOptional\0"
    "Set Blink as Puppet. When enabled, Blink "
    "attempts to synchronize local "
    "REAPER tempo to Link session tempo by "
    "adjusting current active tempo/time "
    "signature marker, or broadcasts local REAPER "
    "tempo changes into Link "
    "session, and attempts to correct possible "
    "offset by adjusting REAPER "
    "playrate. Based on cumulative single beat "
    "phase since Link session "
    "transport start, regardless of quantum.";

bool GetPuppet() REALTIME_CHECKED
{
    LinkSession* session = linkSession.get();
    return session && session->engine.isPuppet();
}

const char* defstring_GetPuppet =
    "bool\0\0\0"
    "Is Blink Puppet?";

// Returns true when REAPER should not run the command itself.
static bool OnCommand(int command, int flag) REALTIME_CHECKED
{
    (void)flag;
    if (!GetEnabled())
    {
        return false;
    }

    LinkSession* session = linkSession.get();
    double tempo = 0.;
    if (command >= COMMAND_TEMPO_UP_1_BPM && command <= COMMAND_TEMPO_DOWN_TENTH_BPM)
    {
        tempo = session->engine.requestedTempo(); // an earlier command in the same custom action
        if (tempo == 0.)
        {
            tempo = GetTempo();
        }
    }
    switch (command)
    {
    case COMMAND_PLAY:
        if (session->engine.transportRequest() != REQUEST_NONE) // such as "Stop" just before in a custom action
        {
            session->engine.requestStart();
            return true;
        }
        if (session->engine.isLaunching()) // REAPER would leave the count-in
        {
            return true;
        }
        // With Puppet, a playing REAPER restarts from the edit cursor. One that is stopped although
        // the session plays failed to launch, and only its own command can still start it.
        if (GetPuppet() && (GetPlaying() || (GetPlayState() & 1) != 0))
        {
            return false;
        }
        if (!GetPlaying())
        {
            session->engine.requestStart();
        }
        return true;
    case COMMAND_PLAY_STOP:
    case COMMAND_PLAY_PAUSE:
    case COMMAND_PAUSE: // Link has no pause
        StartStop();
        return true;
    case COMMAND_STOP:
        session->engine.requestStop();
        // The session has no pause, so its stop does not reach a paused REAPER.
        return !GetPuppet() || (GetPlayState() & 2) == 0;
    case COMMAND_TEMPO_UP_1_BPM:
        tempo += 1.;
        break;
    case COMMAND_TEMPO_DOWN_1_BPM:
        tempo -= 1.;
        break;
    case COMMAND_TEMPO_UP_10_PERCENT:
        tempo *= 1.1;
        break;
    case COMMAND_TEMPO_DOWN_10_PERCENT:
        tempo *= 0.9;
        break;
    case COMMAND_TEMPO_DOUBLE:
        tempo *= 2.;
        break;
    case COMMAND_TEMPO_HALF:
        tempo /= 2.;
        break;
    case COMMAND_TEMPO_UP_10_BPM:
        tempo += 10.;
        break;
    case COMMAND_TEMPO_DOWN_10_BPM:
        tempo -= 10.;
        break;
    case COMMAND_TEMPO_UP_TENTH_BPM:
        tempo += 0.1;
        break;
    case COMMAND_TEMPO_DOWN_TENTH_BPM:
        tempo -= 0.1;
        break;
    default:
        return false;
    }
    session->engine.requestTempo(tempo);
    return true;
}

void SetCaptureTransportCommands(bool enable) REALTIME_CHECKED
{
    if (enable == isCapturingCommands)
    {
        return;
    }
    if (plugin_register(enable ? "hookcommand" : "-hookcommand", (void*)OnCommand) == 0 && enable)
    {
        return;
    }
    isCapturingCommands = enable;
}

const char* defstring_SetCaptureTransportCommands =
    "void\0bool\0enable\0"
    "Captures REAPER Transport commands and "
    "'Tempo: Increase/Decrease current "
    "project tempo by' commands and "
    "broadcasts them into Link session. "
    "When used with Master or Puppet mode "
    "enabled, provides better integration "
    "between REAPER and Link session transport "
    "and tempos. Without Puppet, captured "
    "commands change only the Link session, not "
    "REAPER, so that a script can start REAPER "
    "in time itself.";

double GetVersion() REALTIME_CHECKED
{
    return PROJECT_VERSION_NUMBER;
}

const char* defstring_GetVersion =
    "double\0\0\0"
    "Get Blink version.";

struct ApiFunction
{
    // Each name starts with "-", which unregisters; one character further it registers.
    const char* functionName;
    const char* definitionName;
    const char* varargName;
    void* function;
    void* definition;
    void* vararg;
};

#define API_FUNCTION(name)      \
    {"-API_Blink_" #name,       \
     "-APIdef_Blink_" #name,    \
     "-APIvararg_Blink_" #name, \
     (void*)(name),             \
     (void*)defstring_##name,   \
     (void*)REASCRIPT_CALL(name)}

static const ApiFunction API_FUNCTIONS[] = {
    API_FUNCTION(GetTimelineOffset),
    API_FUNCTION(SetLaunchOffset),
    API_FUNCTION(GetAudioBufferTimingInfo),
    API_FUNCTION(GetVersion),
    API_FUNCTION(SetEnabled),
    API_FUNCTION(GetEnabled),
    API_FUNCTION(GetMaster),
    API_FUNCTION(SetMaster),
    API_FUNCTION(GetPuppet),
    API_FUNCTION(SetPuppet),
    API_FUNCTION(GetStartStopSyncEnabled),
    API_FUNCTION(SetStartStopSyncEnabled),
    API_FUNCTION(GetNumPeers),
    API_FUNCTION(GetClockNow),
    API_FUNCTION(GetTempo),
    API_FUNCTION(GetBeatAtTime),
    API_FUNCTION(GetPhaseAtTime),
    API_FUNCTION(GetTimeAtBeat),
    API_FUNCTION(GetTimeForPlaying),
    API_FUNCTION(GetPlaying),
    API_FUNCTION(SetPlaying),
    API_FUNCTION(StartStop),
    API_FUNCTION(SetTempo),
    API_FUNCTION(SetTempoAtTime),
    API_FUNCTION(SetBeatAtTimeRequest),
    API_FUNCTION(SetQuantum),
    API_FUNCTION(GetQuantum),
    API_FUNCTION(SetBeatAtTimeForce),
    API_FUNCTION(SetPlayingAndBeatAtTimeRequest),
    API_FUNCTION(SetBeatAtStartPlayingTimeRequest),
    API_FUNCTION(SetCaptureTransportCommands),
};

static void Register(const char* name, void* pointer)
{
    if (plugin_register(name, pointer) == 0 && name[0] != '-')
    {
        ShowConsoleMsg((std::string("ReaBlink could not register ") + name + "\n").c_str());
    }
}

static void RegisterApi(bool isRegistering)
{
    int skip = isRegistering ? 1 : 0;
    for (const ApiFunction& api : API_FUNCTIONS)
    {
        Register(api.functionName + skip, api.function);
        Register(api.definitionName + skip, api.definition);
        Register(api.varargName + skip, api.vararg);
    }
}

void Init()
{
    RegisterApi(true);
    Register("projectconfig", &projectExtension);
}

// REAPER is closing, so this leaves the project alone.
void Shutdown()
{
    SetCaptureTransportCommands(false);
    if (isRunning)
    {
        StopTicking();
    }
    isRunning = false;
    isStartStopSyncEnabled = false;
    plugin_register("-projectconfig", &projectExtension);
    RegisterApi(false);
    linkSession.reset();
}
} // namespace reablink
