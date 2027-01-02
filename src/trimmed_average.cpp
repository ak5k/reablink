#include "trimmed_average.hpp"

#include <algorithm>

namespace reablink
{
TrimmedAverage::TrimmedAverage(int maxCount)
    : mMaxCount(maxCount)
{
    mValues.reserve(maxCount);
    mSorted.reserve(maxCount);
}

void TrimmedAverage::add(double value)
{
    if ((int)mValues.size() < mMaxCount)
    {
        mValues.push_back(value);
    }
    else
    {
        mValues[mNext] = value;
    }
    mNext = (mNext + 1) % mMaxCount;
}

double TrimmedAverage::average()
{
    if (mValues.empty())
    {
        return 0.;
    }

    mSorted = mValues;
    std::sort(mSorted.begin(), mSorted.end());

    int count = (int)mSorted.size();
    int quarter = count / 4;
    double sum = 0.;
    for (int i = quarter; i < count - quarter; i++)
    {
        sum += mSorted[i];
    }
    return sum / (count - (2 * quarter));
}

int TrimmedAverage::count() const
{
    return (int)mValues.size();
}

void TrimmedAverage::clear()
{
    mValues.clear();
    mNext = 0;
}
} // namespace reablink
