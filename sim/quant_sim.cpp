#include "Vquant_accel.h"
#include "dot_reference.h"
#include "quant_driver.h"
#include "verilated.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr unsigned tile = 16;
constexpr uint32_t a_base = 0x100, b_base = 0x5000, destination = 0xa000;

void check(bool condition, const char *message)
{
    if (!condition)
        throw std::runtime_error(message);
}

// Divide and correct truncation toward zero to model an arithmetic right shift.
int8_t reference(int32_t value, int32_t multiplier, unsigned shift,
                 int8_t zero_point, bool double_round)
{
    const int64_t divisor = int64_t{1} << shift;
    int64_t numerator = int64_t{value} * multiplier + divisor / 2;
    if (double_round && shift > 31)
        numerator += value < 0 ? -(int64_t{1} << 30) : (int64_t{1} << 30);
    const int64_t scaled = numerator / divisor - (numerator % divisor < 0);
    return static_cast<int8_t>(std::clamp(scaled + zero_point, int64_t{-128}, int64_t{127}));
}

struct Link {
    unsigned latency = 1;
    unsigned request_stall = 0;
    unsigned response_gap = 0;
    unsigned write_stall = 0;
};

class Simulation {
public:
    explicit Simulation(Link link = {}) : link_(link), memory_(64 * 1024, 0x5a)
    {
        dut_.rst_n = 0;
        tick();
        dut_.rst_n = 1;
        tick();
    }

    ~Simulation() { dut_.final(); }

    const qa_bus bus{this, write, read};

    void set_input(const qa_job &job, std::mt19937 &rng)
    {
        for (unsigned row = 0; row < job.rows; ++row)
            for (unsigned i = 0; i < job.length; ++i) {
                const auto offset = row * job.stride + i;
                memory_.at(job.src_a + offset) = static_cast<uint8_t>(rng());
                memory_.at(job.src_b + offset) = static_cast<uint8_t>(rng());
            }
    }

    void set_pair(unsigned index, int8_t a, int8_t b)
    {
        memory_.at(a_base + index) = static_cast<uint8_t>(a);
        memory_.at(b_base + index) = static_cast<uint8_t>(b);
    }

    enum qa_result run(const qa_job &job, qa_stats &stats, uint32_t max_polls = 100000)
    {
        job_ = job;
        reads_ = writes_ = 0;
        std::fill_n(memory_.begin() + destination, 64, uint8_t{0x5a});
        return qa_run(&bus, &job, max_polls, &stats);
    }

    unsigned writes() const { return writes_; }
    unsigned reads() const { return reads_; }

    void verify(const qa_job &job)
    {
        std::vector<int8_t> a(job.length), b(job.length);
        for (unsigned row = 0; row < job.rows; ++row) {
            for (unsigned i = 0; i < job.length; ++i) {
                const auto offset = row * job.stride + i;
                a[i] = signed_byte(memory_.at(job.src_a + offset));
                b[i] = signed_byte(memory_.at(job.src_b + offset));
            }
            const auto sum = dot_reference(a.data(), b.data(), a.size());
            const auto expected = reference(sum, job.multiplier, job.shift,
                                            job.zero_point, job.double_round);
            check(memory_.at(job.dst + row) == static_cast<uint8_t>(expected),
                  "written result differs from independent reference");
        }
        check(memory_.at(job.dst - 1) == 0x5a && memory_.at(job.dst + job.rows) == 0x5a,
              "output wrote outside its rows");
        check(reads_ == job.rows * ((job.length + tile - 1) / tile),
              "incorrect number of read bursts");
    }

    uint8_t result(unsigned row) const { return memory_.at(destination + row); }

private:
    static int8_t signed_byte(uint8_t value)
    {
        return static_cast<int8_t>(static_cast<int>(value) - (value >= 128 ? 256 : 0));
    }

    static void write(void *context, unsigned address, uint32_t value)
    {
        auto &sim = *static_cast<Simulation *>(context);
        sim.dut_.reg_addr = address;
        sim.dut_.reg_wdata = value;
        sim.dut_.reg_write = 1;
        sim.tick();
        sim.dut_.reg_write = 0;
    }

    static uint32_t read(void *context, unsigned address)
    {
        auto &sim = *static_cast<Simulation *>(context);
        sim.dut_.reg_addr = address;
        sim.dut_.eval();
        const uint32_t value = sim.dut_.reg_rdata;
        sim.tick();
        return value;
    }

    void tick()
    {
        dut_.clk = 0;
        dut_.mem_req_ready = !link_.request_stall || edge_ % link_.request_stall == 0;
        dut_.mem_wr_ready = !link_.write_stall || edge_ % link_.write_stall == 0;
        dut_.mem_rsp_valid = remaining_ && edge_ == next_response_;
        dut_.mem_rsp_a = dut_.mem_rsp_b = 0xffffffff;
        if (dut_.mem_rsp_valid) {
            const unsigned count = std::min(remaining_, 4u);
            for (unsigned lane = 0; lane < count; ++lane) {
                const uint32_t mask = ~(0xffu << (8 * lane));
                dut_.mem_rsp_a = (dut_.mem_rsp_a & mask) |
                    (uint32_t{memory_.at(read_a_++)} << (8 * lane));
                dut_.mem_rsp_b = (dut_.mem_rsp_b & mask) |
                    (uint32_t{memory_.at(read_b_++)} << (8 * lane));
            }
            remaining_ -= count;
            next_response_ = edge_ + 1 + link_.response_gap;
        }
        dut_.eval();
        if (dut_.mem_req_valid && dut_.mem_req_ready) {
            check(!remaining_, "multiple outstanding bursts");
            const unsigned tiles_per_row = (job_.length + tile - 1) / tile;
            check(tiles_per_row && reads_ / tiles_per_row < job_.rows, "unexpected read");
            const unsigned row = reads_ / tiles_per_row;
            const unsigned index = reads_ % tiles_per_row * tile;
            const unsigned offset = row * job_.stride + index;
            check(dut_.mem_req_a == job_.src_a + offset && dut_.mem_req_b == job_.src_b + offset,
                  "wrong operand address");
            remaining_ = std::min(tile, unsigned(job_.length) - index);
            check(dut_.mem_req_count == remaining_, "wrong tail count");
            read_a_ = dut_.mem_req_a;
            read_b_ = dut_.mem_req_b;
            next_response_ = edge_ + link_.latency;
            ++reads_;
        }
        if (dut_.mem_wr_valid && dut_.mem_wr_ready) {
            check(writes_ < job_.rows && dut_.mem_wr_addr == job_.dst + writes_,
                  "wrong destination address");
            memory_.at(dut_.mem_wr_addr) = static_cast<uint8_t>(dut_.mem_wr_data);
            ++writes_;
        }
        dut_.clk = 1;
        dut_.eval();
        ++edge_;
    }

    VerilatedContext context_;
    Vquant_accel dut_{&context_};
    Link link_;
    std::vector<uint8_t> memory_;
    qa_job job_{};
    uint64_t edge_ = 0, next_response_ = 0;
    uint32_t read_a_ = 0, read_b_ = 0;
    unsigned remaining_ = 0, reads_ = 0, writes_ = 0;
};

qa_job make_job(uint16_t rows, uint16_t length)
{
    return {a_base, b_base, destination, uint32_t{length} + 7, rows, length,
            1 << 30, 38, 0, false, false};
}

unsigned compute_groups(unsigned length)
{
    return (length / tile) * (tile / 4) + (length % tile + 3) / 4;
}

qa_stats run_and_check(Simulation &sim, const qa_job &job)
{
    qa_stats stats{};
    check(sim.run(job, stats) == QA_OK, "valid job did not complete successfully");
    sim.verify(job);
    check(stats.rows_written == job.rows && sim.writes() == job.rows, "wrong row count");
    check(stats.compute == job.rows * compute_groups(job.length), "wrong four-lane compute count");
    check(stats.overlap <= stats.compute && stats.overlap <= stats.cycles, "invalid overlap");
    check(job.pingpong || stats.overlap == 0, "single mode overlapped memory and compute");
    check(stats.cycles >= stats.compute + stats.wait, "invalid total cycle count");
    return stats;
}

void functional_tests()
{
    Simulation sim({5, 3, 1, 4});
    std::mt19937 rng(0x812c3u);
    for (uint16_t length : {1, 3, 4, 5, 15, 16, 17, 31, 32, 33, 127, 256}) {
        auto job = make_job(3, length);
        sim.set_input(job, rng);
        for (bool pingpong : {false, true}) {
            job.pingpong = pingpong;
            run_and_check(sim, job);
        }
    }
    for (unsigned i = 0; i < 64; ++i) {
        auto job = make_job(1 + rng() % 5, 1 + rng() % 177);
        job.multiplier = static_cast<int32_t>(rng() & 0x7fffffffu);
        job.shift = 28 + rng() % 35;
        job.zero_point = static_cast<int>(rng() & 0xffu) - 128;
        job.pingpong = i & 1u;
        job.double_round = i & 2u;
        sim.set_input(job, rng);
        run_and_check(sim, job);
    }
}

void rounding_and_errors()
{
    Simulation sim({2, 2, 1, 3});
    auto job = make_job(1, 1);
    // +1 and -1 are half-way values for multiplier 2^30 and shift 31.
    job.shift = 31;
    job.double_round = true;
    sim.set_pair(0, -1, 1);
    run_and_check(sim, job);
    check(sim.result(0) == 0, "shift=31 must not apply the double-round correction");
    job.shift = 32;
    sim.set_pair(0, -2, 1);
    run_and_check(sim, job);
    check(sim.result(0) == 255, "shift=32 must apply the signed double-round correction");

    job.shift = 30;
    job.zero_point = 120;
    sim.set_pair(0, 20, 1);
    run_and_check(sim, job);
    check(sim.result(0) == 127, "positive saturation must follow zero-point addition");
    job.zero_point = -120;
    sim.set_pair(0, -20, 1);
    run_and_check(sim, job);
    check(sim.result(0) == 128, "negative saturation must follow zero-point addition");
    job.zero_point = -100;
    sim.set_pair(0, 100, 2);
    run_and_check(sim, job);
    check(sim.result(0) == 100, "unclamped value must receive the zero point");
    job.zero_point = 0;
    sim.set_pair(0, 0, 1);
    run_and_check(sim, job);
    check(sim.result(0) == 0, "unused response lanes contributed to the result");

    qa_stats stats{};
    job.shift = 1;
    check(sim.run(job, stats) == QA_INVALID, "invalid shift was not visible to the C driver");
    check(!sim.writes() && !sim.reads() && !stats.rows_written, "invalid config touched memory");
    job.shift = 2;
    job.rows = 3;
    sim.set_pair(job.stride, 2, 1);
    check(sim.run(job, stats) == QA_INVALID, "out-of-range accumulator was not reported");
    check(sim.reads() == 2 && sim.writes() == 1 && stats.rows_written == 1,
          "a bad row or a subsequent row was written");
    check(sim.result(0) == 0 && sim.result(1) == 0x5a && sim.result(2) == 0x5a,
          "partial failure did not preserve only the earlier valid output");
    job.shift = 30;
    job.src_a = 0xffffffffu;
    job.length = 2;
    check(sim.run(job, stats) == QA_INVALID && !sim.reads(), "overflowing address accepted");
    job = make_job(2, 1);
    job.stride = 1;
    job.dst = job.src_a + 1;
    sim.set_pair(0, 2, 1);
    sim.set_pair(1, 3, 1);
    check(sim.run(job, stats) == QA_INVALID && !sim.reads() && !sim.writes(),
          "output aliasing an unread input was accepted");
    job = make_job(1, 1);
    check(sim.run(job, stats, 0) == QA_TIMEOUT && !stats.rows_written, "driver ignored timeout");
    check(qa_run(&sim.bus, &job, 0, nullptr) == QA_IN_USE, "driver started a job while busy");
    uint32_t status = 0;
    for (unsigned i = 0; i < 256; ++i) {
        status = sim.bus.read(sim.bus.context, QA_STATUS);
        if (!(status & QA_BUSY))
            break;
    }
    check(status == QA_DONE, "timed-out job did not finish independently");
    run_and_check(sim, job);
}

void benchmark(bool print)
{
    if (print)
        std::cout << "rows,length,latency,mode,cycles,compute_cycles,core_wait_cycles,overlap_cycles\n";
    for (unsigned latency : {1, 4, 16, 64}) {
        Simulation sim({latency});
        auto job = make_job(16, 256);
        std::mt19937 rng(0x1931);
        sim.set_input(job, rng);
        const auto single = run_and_check(sim, job);
        job.pingpong = true;
        const auto dual = run_and_check(sim, job);
        check(dual.cycles < single.cycles, "double buffering did not save cycles");
        if (print) {
            const auto row = [latency](const char *mode, const qa_stats &stats) {
                std::cout << "16,256," << latency << ',' << mode << ',' << stats.cycles
                          << ',' << stats.compute << ',' << stats.wait << ',' << stats.overlap << '\n';
            };
            row("single", single);
            row("pingpong", dual);
        }
    }
}

} // namespace

int main(int argc, char **argv)
{
    try {
        const bool bench = argc == 2 && std::string(argv[1]) == "--bench";
        if (argc != 1 && !bench)
            throw std::runtime_error("usage: Vquant_accel [--bench]");
        if (!bench) {
            rounding_and_errors();
            functional_tests();
        }
        benchmark(bench);
        if (!bench)
            std::cout << "PASS: C driver, four lanes, strided rows, requantization, errors and 64 random jobs\n";
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
