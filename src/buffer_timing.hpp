#pragma once

#include <atomic>

namespace reablink
{
struct BufferTiming
{
    int length; // samples
    double sampleRate;
    double startTime; // seconds on Link's clock
};

// Hands the timing of the latest audio buffer from the audio thread to other threads. Neither side
// waits: the audio thread fills one slot while readers use the other.
class BufferTimingFeed
{
public:
    // Audio thread, before and after REAPER processes a buffer
    void beginBuffer(const BufferTiming& timing);
    void endBuffer();

    // Any thread
    unsigned read(BufferTiming* timing) const;    // returns the buffer's number, 0 before the first one
    bool isLatestFinished(unsigned number) const; // processed, and no newer buffer has begun

private:
    struct Slot
    {
        std::atomic<int> length{0};
        std::atomic<double> sampleRate{0.};
        std::atomic<double> startTime{0.};
    };

    Slot mSlots[2];
    std::atomic<unsigned> mBegun{0};
    std::atomic<unsigned> mFinished{0};
};
} // namespace reablink
