#include "buffer_timing.hpp"

namespace reablink
{
void BufferTimingFeed::beginBuffer(const BufferTiming& timing)
{
    unsigned number = mBegun + 1;
    Slot& slot = mSlots[number % 2];
    slot.length = timing.length;
    slot.sampleRate = timing.sampleRate;
    slot.startTime = timing.startTime;
    mBegun = number;
}

void BufferTimingFeed::endBuffer()
{
    mFinished = mBegun.load();
}

unsigned BufferTimingFeed::read(BufferTiming* timing) const
{
    // Repeats only when a whole new buffer begins during the copy.
    for (;;)
    {
        unsigned number = mBegun;
        const Slot& slot = mSlots[number % 2];
        timing->length = slot.length;
        timing->sampleRate = slot.sampleRate;
        timing->startTime = slot.startTime;
        if (mBegun == number)
        {
            return number;
        }
    }
}

bool BufferTimingFeed::isLatestFinished(unsigned number) const
{
    return mFinished == number && mBegun == number;
}
} // namespace reablink
