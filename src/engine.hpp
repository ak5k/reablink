#pragma once

#include "trimmed_average.hpp"

#include <ableton/Link.hpp>
#include <atomic>
#include <chrono>

class MediaItem;
class ReaProject;

namespace reablink
{
struct TickInput
{
    std::chrono::microseconds now;
    std::chrono::microseconds hostTime; // when the next audio buffer is heard
    double bufferTime;                  // length of one audio buffer in seconds
    double playPosition;                // of the next audio buffer, in seconds
    bool isPlayPositionCurrent;         // false when playPosition may belong to another buffer
    int numPeers;
};

// The tempo marker in effect at a position; index is -1 in a project without markers.
struct ActiveTempo
{
    int index;
    double time;
    double markerBpm;
    double bpm; // at the position itself, which differs from markerBpm on a linear ramp
    int numerator;
    int denominator;
    int markerNumerator; // 0/0 when the marker continues the previous time signature
    int markerDenominator;
    bool linear;
};

// What captured commands and scripts asked for since the last tick
enum TransportRequest
{
    REQUEST_NONE,
    REQUEST_START,
    REQUEST_STOP,
    REQUEST_STOP_THEN_START, // stops in the next tick and starts in the one after it
};

// Keeps REAPER and a Link session in step. The tick is realtime critical although it runs on the main
// thread: no allocations, locks or waits, no work that grows with the project except when a launch
// is prepared or cut short, no tab changes except to restore the play rate of a tab that the user left,
// and nothing slow between reading the time and starting the transport.
//
// Puppet follows the session, Master leads its tempo and beat.
class Engine
{
public:
    Engine();

    // Any thread
    void setMaster(bool enabled);
    bool isMaster() const;
    bool isPuppet() const;
    void setLocalTempoPush(bool enabled);
    void setQuantum(double quantum);
    double quantum() const;
    void setLaunchOffset(double seconds);
    double timelineOffset() const;
    void followSessionTempo(); // the session tempo was set on purpose, so a Puppet or Master adopts it

    // Main thread
    void requestStart();
    void requestStop();
    TransportRequest transportRequest() const;
    void requestTempo(double bpm); // limited to Link's range
    double requestedTempo() const; // 0 when there is no request
    void setPuppet(bool enabled);
    bool isLaunching() const; // counting in or about to; false when REAPER did not start
    bool tick(const TickInput& input, ableton::Link::SessionState* session); // true to commit the session
    void release();       // stop controlling REAPER; its transport keeps running
    void forgetProject(); // another project is being loaded, perhaps into the current tab

private:
    enum LaunchStage
    {
        LAUNCH_NONE,
        LAUNCH_PREPARED, // the pre-roll region exists
        LAUNCH_STARTED,  // playing the pre-roll region, or about to
        LAUNCH_QUEUED,   // the jump to the target region is queued
    };

    void update(const TickInput& input, ableton::Link::SessionState* session);
    void updateProject();
    void leaveProject();
    bool shouldPlay(const TickInput& input, const ableton::Link::SessionState* session);
    void updateTransport(const TickInput& input, ableton::Link::SessionState* session);
    void launch(const TickInput& input, ableton::Link::SessionState* session);
    void startTransport(const TickInput& input);
    void preparePreroll(const TickInput& input, ableton::Link::SessionState* session);
    void startPreroll(const TickInput& input, ableton::Link::SessionState* session);
    void updateLaunch(const TickInput& input, ableton::Link::SessionState* session);
    void abortLaunch();
    void removePreroll();
    void beginPlaying(const TickInput& input);
    bool isPositionValid(const TickInput& input);
    void finishPlaying();
    void updateQuantum(const ActiveTempo& tempo);
    void pushTempo(double bpm, const TickInput& input, ableton::Link::SessionState* session);
    void syncTempo(double position, ActiveTempo host, const TickInput& input, ableton::Link::SessionState* session);
    void syncPhase(const TickInput& input, ableton::Link::SessionState* session);
    void leadPhase(double beats, const TickInput& input, ableton::Link::SessionState* session);
    void followPhase(const TickInput& input);
    double expectedPhaseOffset(std::chrono::microseconds now);
    bool isJump(double sample, std::chrono::microseconds now);
    void restartMeasurement();
    void setPlayRate(double rate);
    double masterRate() const;

    std::atomic<bool> mMaster{false};
    std::atomic<bool> mPuppet{false};
    std::atomic<bool> mLocalTempoPush{true};
    TransportRequest mTransportRequest{REQUEST_NONE};
    std::atomic<bool> mFollowSessionTempo{false};
    double mRequestedTempo{0.};
    std::atomic<double> mQuantum{4.};
    std::atomic<bool> mQuantumSet{false}; // by a script, so the first tick keeps it
    std::atomic<double> mLaunchOffset{0.};
    std::atomic<double> mTimelineOffset{0.};

    // Transport
    ReaProject* mProject{nullptr}; // in the current tab
    bool mProjectReplaced{false};
    ReaProject* mBackgroundProject{nullptr}; // the previous tab, while it plays for the session
    bool mPlaying{false};
    bool mHostWasPlaying{false};
    std::chrono::microseconds mAwaitedTime{0}; // of a start or stop in the future
    bool mPlayPositionValid{false};
    double mStalePlayPosition{0.}; // of the previous playback
    double mStartPosition{0.};     // or 0 when REAPER was started by the user
    LaunchStage mLaunchStage{LAUNCH_NONE};
    int mTargetRegion{0};
    double mTargetStart{0.};
    int mPrerollRegion{0};
    double mPrerollStart{0.};
    double mPrerollQuantum{4.};
    double mPrerollBeatTime{0.5}; // seconds
    MediaItem* mPrerollItem{nullptr};
    bool mFirstMarkerAdded{false}; // at 0 s, by REAPER

    // Tempo and time signature, as seen in the last tick
    bool mTempoKnown{false};
    bool mTempoPending{false};         // REAPER still has to adopt the session's tempo
    bool mTempoPendingAtTarget{false}; // the same for the launch's target
    bool mStartedLocally{false};       // so REAPER's tempo goes to the session
    bool mTempoMapChanged{false};      // the timeline needs a redraw
    double mSessionTempo{0.};
    double mHostTempo{0.};
    double mMasterRate{1.};
    double mMarkerTempo{0.};
    int mMarkerIndex{-1};
    double mTempoPosition{0.}; // seconds
    int mNumerator{0};
    int mDenominator{0};

    // Phase
    bool mPositionKnown{false};
    double mPreviousPosition{0.}; // in quarter notes
    double mJumpOffset{0.};
    double mLandOffset{0.};
    bool mCorrecting{false};
    bool mPlayRateChanged{false};
    double mUserPlayRate{1.};
    TrimmedAverage mPhaseOffsets; // seconds that REAPER is ahead of the session
    int mUnexpectedSamples{0};
    double mCorrectionOffset{0.}; // at the start of the correction
    double mRateCorrection{0.};
    std::chrono::microseconds mCorrectionStart{0};
    std::chrono::microseconds mCorrectionEnd{0};

    int mTickCount{0};
};
} // namespace reablink
