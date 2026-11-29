#include "dot_reference.h"

int32_t dot_reference(const int8_t *a, const int8_t *b, size_t length)
{
    int32_t sum = 0;
    for (size_t i = 0; i < length; ++i) {
        sum += (int32_t)a[i] * (int32_t)b[i];
    }
    return sum;
}
