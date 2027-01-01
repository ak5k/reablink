#include "buffer_timing.hpp"

#include <gtest/gtest.h>
#include <thread>

#define BUFFER_COUNT 200000

using reablink::BufferTiming;
using reablink::BufferTimingFeed;

TEST(BufferTimingTest, HasNoBufferAtFirst)
{
    BufferTimingFeed feed;
    BufferTiming timing = {};
    EXPECT_EQ(feed.read(&timing), 0u);
    EXPECT_EQ(timing.sampleRate, 0.);
}

TEST(BufferTimingTest, ReadsTheLatestBuffer)
{
    BufferTimingFeed feed;
    feed.beginBuffer({256, 44100., 1.});
    feed.endBuffer();
    feed.beginBuffer({512, 48000., 2.});
    BufferTiming timing = {};
    EXPECT_EQ(feed.read(&timing), 2u);
    EXPECT_EQ(timing.length, 512);
    EXPECT_EQ(timing.sampleRate, 48000.);
    EXPECT_EQ(timing.startTime, 2.);
}

TEST(BufferTimingTest, IsFinishedOnlyBetweenBuffers)
{
    BufferTimingFeed feed;
    BufferTiming timing = {512, 48000., 1.};
    feed.beginBuffer(timing);
    unsigned number = feed.read(&timing);
    EXPECT_FALSE(feed.isLatestFinished(number));
    feed.endBuffer();
    EXPECT_TRUE(feed.isLatestFinished(number));
    feed.beginBuffer(timing);
    EXPECT_FALSE(feed.isLatestFinished(number));
    feed.endBuffer();
    EXPECT_FALSE(feed.isLatestFinished(number));
}

TEST(BufferTimingTest, NeverMixesTwoBuffers)
{
    BufferTimingFeed feed;
    std::thread audio(
        [&feed]
        {
            for (int i = 1; i <= BUFFER_COUNT; i++)
            {
                feed.beginBuffer({i, i * 2., i * 3.});
                feed.endBuffer();
            }
        }
    );
    int mixed = 0;
    BufferTiming timing = {};
    while (feed.read(&timing) < (unsigned)BUFFER_COUNT)
    {
        if (timing.sampleRate != timing.length * 2. || timing.startTime != timing.length * 3.)
        {
            mixed++;
        }
    }
    audio.join();
    EXPECT_EQ(mixed, 0);
    EXPECT_EQ(feed.read(&timing), (unsigned)BUFFER_COUNT);
    EXPECT_EQ(timing.length, BUFFER_COUNT);
}
