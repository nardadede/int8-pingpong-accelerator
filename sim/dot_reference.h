#ifndef DOT_REFERENCE_H
#define DOT_REFERENCE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Length is at most 65,535. Both arrays may be null when length is zero. */
int32_t dot_reference(const int8_t *a, const int8_t *b, size_t length);

#ifdef __cplusplus
}
#endif

#endif
