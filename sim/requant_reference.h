#ifndef REQUANT_REFERENCE_H
#define REQUANT_REFERENCE_H

#include <algorithm>
#include <cstdint>

struct RequantReference {
    bool error;
    int8_t result;
    int64_t scaled;
    int64_t shifted;
    bool tie;
};

inline RequantReference requant_reference(int32_t value, int32_t multiplier,
                                         unsigned shift, int8_t zero_point, bool double_round)
{
    if (multiplier < 0 || shift < 2 || shift > 62)
        return {true, 0, 0, 0, false};

    const int64_t divisor = int64_t{1} << shift;
    const int64_t half = divisor / 2;
    if (value < -half || value >= half)
        return {true, 0, 0, 0, false};

    const int64_t product = int64_t{value} * multiplier;
    const int64_t remainder = product % divisor;
    int64_t numerator = product + half;
    if (double_round && shift > 31)
        numerator += value < 0 ? -(int64_t{1} << 30) : (int64_t{1} << 30);
    // C++ division truncates toward zero. Correct negative remainders to floor.
    const int64_t scaled = numerator / divisor - (numerator % divisor < 0);
    const int64_t shifted = scaled + zero_point;
    return {false, static_cast<int8_t>(std::clamp(shifted, int64_t{-128}, int64_t{127})),
            scaled, shifted, remainder == half || remainder == -half};
}

#endif
