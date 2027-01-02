#pragma once

#include <vector>

namespace reablink
{
// Averages the middle half of the latest values, so single outliers don't move the result.
class TrimmedAverage
{
public:
    explicit TrimmedAverage(int maxCount);
    void add(double value);
    double average();
    int count() const;
    void clear();

private:
    std::vector<double> mValues;
    std::vector<double> mSorted;
    int mMaxCount{0};
    int mNext{0};
};
} // namespace reablink
