#include "trimmed_average.hpp"

#include <gtest/gtest.h>

using reablink::TrimmedAverage;

TEST(TrimmedAverageTest, EmptyIsZero)
{
    TrimmedAverage average(4);
    EXPECT_EQ(average.average(), 0.);
}

TEST(TrimmedAverageTest, IgnoresOutliers)
{
    TrimmedAverage average(4);
    average.add(1000.);
    average.add(2.);
    average.add(4.);
    average.add(-1000.);
    EXPECT_EQ(average.average(), 3.);
}

TEST(TrimmedAverageTest, ForgetsTheOldestValue)
{
    TrimmedAverage average(2);
    average.add(100.);
    average.add(1.);
    average.add(3.);
    EXPECT_EQ(average.average(), 2.);
}

TEST(TrimmedAverageTest, ClearForgetsEverything)
{
    TrimmedAverage average(2);
    average.add(5.);
    average.add(5.);
    average.clear();
    EXPECT_EQ(average.count(), 0);
    average.add(1.);
    EXPECT_EQ(average.average(), 1.);
}
