#include "quant_driver.h"

enum qa_result qa_run(const struct qa_bus *bus, const struct qa_job *job,
                      uint32_t max_polls, struct qa_stats *stats)
{
    void *context = bus->context;
    uint32_t status;

    if (stats)
        *stats = (struct qa_stats){0};
    if (bus->read(context, QA_STATUS) & QA_BUSY)
        return QA_IN_USE;

    bus->write(context, QA_SRC_A, job->src_a);
    bus->write(context, QA_SRC_B, job->src_b);
    bus->write(context, QA_DST, job->dst);
    bus->write(context, QA_SHAPE, ((uint32_t)job->rows << 16) | job->length);
    bus->write(context, QA_STRIDE, job->stride);
    bus->write(context, QA_MULTIPLIER, (uint32_t)job->multiplier);
    bus->write(context, QA_QUANT, ((uint32_t)(uint8_t)job->zero_point << 8) | job->shift);
    bus->write(context, QA_CONTROL,
               1u | (job->pingpong ? 2u : 0u) | (job->double_round ? 4u : 0u));

    for (uint32_t poll = 0; poll < max_polls; ++poll) {
        status = bus->read(context, QA_STATUS);
        if (status & QA_DONE) {
            if (stats) {
                stats->cycles       = bus->read(context, QA_CYCLES);
                stats->compute      = bus->read(context, QA_COMPUTE);
                stats->wait         = bus->read(context, QA_WAIT);
                stats->overlap      = bus->read(context, QA_OVERLAP);
                stats->rows_written = bus->read(context, QA_ROWS_WRITTEN);
            }
            return (status & QA_ERROR) ? QA_INVALID : QA_OK;
        }
    }
    return QA_TIMEOUT;
}
