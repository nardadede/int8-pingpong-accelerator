#ifndef QUANT_DRIVER_H
#define QUANT_DRIVER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum qa_register {
    QA_CONTROL = 0x00, QA_STATUS = 0x04, QA_SRC_A = 0x08,
    QA_SRC_B = 0x0c, QA_DST = 0x10, QA_SHAPE = 0x14,
    QA_STRIDE = 0x18, QA_MULTIPLIER = 0x1c, QA_QUANT = 0x20,
    QA_CYCLES = 0x24, QA_COMPUTE = 0x28, QA_WAIT = 0x2c,
    QA_OVERLAP = 0x30, QA_ROWS_WRITTEN = 0x34
};

enum qa_status {
    QA_BUSY = 1, QA_DONE = 2, QA_ERROR = 4
};

enum qa_result {
    QA_OK, QA_INVALID, QA_TIMEOUT, QA_IN_USE
};

struct qa_bus {
    void *context;
    void (*write)(void *context, unsigned address, uint32_t value);
    uint32_t (*read)(void *context, unsigned address);
};

struct qa_job {
    uint32_t src_a, src_b, dst, stride;
    uint16_t rows, length;
    int32_t multiplier;
    uint8_t shift;
    int8_t zero_point;
    bool pingpong, double_round;
};

struct qa_stats {
    uint32_t cycles, compute, wait, overlap, rows_written;
};

/* Serialize access to the bus. A polling timeout leaves the hardware job active. */
enum qa_result qa_run(const struct qa_bus *bus, const struct qa_job *job,
                      uint32_t max_polls, struct qa_stats *stats);

#ifdef __cplusplus
}
#endif
#endif
