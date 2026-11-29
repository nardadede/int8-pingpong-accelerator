#include "Vdot_accel.h"
#include "dot_reference.h"
#include "verilated.h"
#if VM_TRACE
#include "verilated_vcd_c.h"
#endif

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifndef DOT_TILE_SIZE
#define DOT_TILE_SIZE 16
#endif

namespace {

constexpr unsigned tile_size = DOT_TILE_SIZE;
static_assert(tile_size >= 1 && tile_size <= 255);
constexpr unsigned max_length = 65'535;

struct Operands {
    std::vector<int8_t> a;
    std::vector<int8_t> b;

    unsigned length() const { return static_cast<unsigned>(a.size()); }
};

struct MemoryTiming {
    unsigned latency;
    unsigned request_stalls = 0;
    unsigned beat_gap = 0;
};

struct Counters {
    uint32_t cycles;
    uint32_t mac;
    uint32_t wait;
    uint32_t overlap;

    bool operator==(const Counters& other) const
    {
        return cycles == other.cycles && mac == other.mac &&
               wait == other.wait && overlap == other.overlap;
    }
};

struct Result {
    uint32_t value;
    Counters counters;
};

void require(bool condition, const std::string& test, const char* message)
{
    if (!condition) {
        throw std::runtime_error(test + ": " + message);
    }
}

Operands random_operands(unsigned length, std::mt19937& rng)
{
    Operands operands;
    operands.a.resize(length);
    operands.b.resize(length);
    for (unsigned i = 0; i < length; ++i) {
        operands.a[i] = static_cast<int8_t>(static_cast<int>(rng() & 0xffu) - 128);
        operands.b[i] = static_cast<int8_t>(static_cast<int>(rng() & 0xffu) - 128);
    }
    return operands;
}

// Read requests and deliver operand pairs at the documented interface edges.
class BurstMemory {
public:
    BurstMemory(const Operands& operands, MemoryTiming timing, const std::string& test)
        : operands_(operands), timing_(timing), test_(test),
          stalls_left_(timing.request_stalls)
    {
    }

    void drive(Vdot_accel& dut, uint64_t edge)
    {
        dut.mem_req_ready = stalls_left_ == 0;
        dut.mem_rsp_valid = remaining_ > 0 && edge == next_beat_edge_;
        if (dut.mem_rsp_valid) {
            dut.mem_rsp_a = static_cast<uint8_t>(operands_.a[beats_]);
            dut.mem_rsp_b = static_cast<uint8_t>(operands_.b[beats_]);
        }
    }

    void observe(const Vdot_accel& dut, uint64_t edge)
    {
        const std::pair<unsigned, unsigned> request{dut.mem_req_base, dut.mem_req_count};
        if (held_request_) {
            require(dut.mem_req_valid && request == *held_request_, test_,
                    "memory request changed while ready was low");
        }
        if (dut.mem_rsp_valid) {
            --remaining_;
            ++beats_;
            next_beat_edge_ = edge + 1 + timing_.beat_gap;
        }
        if (dut.mem_req_valid && dut.mem_req_ready) {
            require(remaining_ == 0, test_, "accepted two outstanding bursts");
            const auto [base, count] = request;
            require(base == elements_requested_ && base < operands_.length(), test_,
                    "unexpected burst base");
            require(count == std::min(tile_size, operands_.length() - base), test_,
                    "burst count does not match the full tile or tail");
            require(base == beats_, test_, "burst issued before prior beats drained");

            elements_requested_ += count;
            ++requests_;
            remaining_ = count;
            next_beat_edge_ = edge + timing_.latency;
            stalls_left_ = timing_.request_stalls;
        }
        held_request_.reset();
        if (dut.mem_req_valid && !dut.mem_req_ready) {
            held_request_ = request;
            --stalls_left_;
        }
    }

    void check_complete() const
    {
        const unsigned length = operands_.length();
        require(requests_ == (length + tile_size - 1) / tile_size, test_,
                "wrong number of memory requests");
        require(beats_ == length && remaining_ == 0 && !held_request_, test_,
                "job completed without consuming exactly its requested operand pairs");
    }

    unsigned requests() const { return requests_; }
    unsigned beats() const { return beats_; }
    bool in_flight() const { return remaining_ != 0; }

private:
    const Operands& operands_;
    MemoryTiming timing_;
    const std::string& test_;
    unsigned stalls_left_;
    unsigned elements_requested_ = 0;
    unsigned requests_ = 0;
    unsigned remaining_ = 0;
    unsigned beats_ = 0;
    uint64_t next_beat_edge_ = 0;
    std::optional<std::pair<unsigned, unsigned>> held_request_;
};

class Simulation {
public:
    explicit Simulation(const char* trace_path = nullptr)
    {
        if (trace_path) {
#if VM_TRACE
            context_.traceEverOn(true);
            trace_ = std::make_unique<VerilatedVcdC>();
            dut_.trace(trace_.get(), 5);
            trace_->open(trace_path);
            require(trace_->isOpen(), "trace", "could not open waveform output");
#else
            throw std::runtime_error("trace: rebuild the simulator with tracing enabled");
#endif
        }
        reset();
    }

    ~Simulation()
    {
        dut_.final();
#if VM_TRACE
        if (trace_) {
            trace_->close();
        }
#endif
    }

    void reset()
    {
        dut_.rst_n = 0;
        dut_.job_valid = 0;
        dut_.job_len = 0;
        dut_.job_pingpong = 0;
        dut_.result_ready = 0;
        tick();
        dut_.rst_n = 1;
        tick();
    }

    void check_idle(const std::string& test)
    {
        // Keep clocking after reset so stale compute or requests have time to surface.
        for (unsigned i = 0; i < tile_size + 16; ++i) {
            require(dut_.job_ready && !dut_.result_valid && !dut_.mem_req_valid &&
                        counters() == Counters{},
                    test, "reset left a pending job, result, request or counter");
            tick();
        }
    }

    Result run(const Operands& operands, bool pingpong, MemoryTiming timing,
               const std::string& test, unsigned hold = 0)
    {
        BurstMemory memory(operands, timing, test);
        accept_job(operands.length(), pingpong, memory, test);
        const Result result = await_result(operands, pingpong, memory, timing, test);
        consume_result(result, memory, test, hold);
        return result;
    }

    void run_queued(const Operands& first, const Operands& second)
    {
        const std::string test = "blocked result with a queued job";
        const std::string next_test = "queued job after prior result consumption";
        const MemoryTiming timing{2, 1, 1};
        BurstMemory memory(first, timing, test);
        accept_job(first.length(), true, memory, test);
        const Result result = await_result(first, true, memory, timing, test);

        // Present the next command continuously until its own handshake.
        drive_job(second.length(), false);
        consume_result(result, memory, test, 13);

        BurstMemory next_memory(second, timing, next_test);
        accept_job(second.length(), false, next_memory, next_test);
        const Result next_result = await_result(second, false, next_memory, timing, next_test);
        consume_result(next_result, next_memory, next_test, 0);
    }

    void cancel_burst(const Operands& operands, bool pingpong, const std::string& test)
    {
        const bool want_overlap = pingpong && tile_size >= 4;
        const MemoryTiming timing = want_overlap ? MemoryTiming{1} : MemoryTiming{7, 2, 1};
        BurstMemory memory(operands, timing, test);
        accept_job(operands.length(), pingpong, memory, test);
        for (unsigned i = 0; i < 2 * tile_size + 64; ++i) {
            const bool reached_target = want_overlap ? counters().overlap != 0
                                                    : tile_size == 1 || memory.beats() != 0;
            if (memory.in_flight() && reached_target) {
                reset();
                check_idle(test);
                return;
            }
            tick(&memory);
        }
        throw std::runtime_error(test + ": no outstanding burst to cancel");
    }

    void cancel_result(const Operands& operands, bool pingpong, const std::string& test)
    {
        const MemoryTiming timing{2};
        BurstMemory memory(operands, timing, test);
        accept_job(operands.length(), pingpong, memory, test);
        const Result result = await_result(operands, pingpong, memory, timing, test);
        tick(&memory);
        require(dut_.result_valid && dut_.result_value == result.value &&
                    counters() == result.counters && !dut_.job_ready,
                test, "result vanished before reset");
        reset();
        check_idle(test);
    }

private:
    Counters counters() const
    {
        return {dut_.cycles, dut_.mac_cycles, dut_.wait_cycles, dut_.overlap_cycles};
    }

    void set_clock(bool high)
    {
        dut_.clk = high;
        dut_.eval();
#if VM_TRACE
        if (trace_) {
            trace_->dump(context_.time());
        }
#endif
        context_.timeInc(1);
    }

    void tick(BurstMemory* memory = nullptr)
    {
        dut_.mem_req_ready = memory == nullptr;
        dut_.mem_rsp_valid = 0;
        dut_.mem_rsp_a = 0;
        dut_.mem_rsp_b = 0;
        if (memory) {
            memory->drive(dut_, edge_);
        }
        set_clock(false);
        if (memory) {
            memory->observe(dut_, edge_);
        } else if (dut_.rst_n) {
            require(!dut_.mem_req_valid, "idle", "unexpected burst outside a job");
        }
        set_clock(true);
        ++edge_;
    }

    void drive_job(unsigned length, bool pingpong)
    {
        dut_.job_valid = 1;
        dut_.job_len = static_cast<uint16_t>(length);
        dut_.job_pingpong = pingpong;
    }

    void accept_job(unsigned length, bool pingpong, BurstMemory& memory,
                    const std::string& test)
    {
        require(dut_.job_ready && !dut_.result_valid, test, "accelerator is not ready for a job");
        drive_job(length, pingpong);
        tick(&memory);
        dut_.job_valid = 0;
        dut_.job_len = 0;
        dut_.job_pingpong = !pingpong;
        require(counters() == Counters{}, test, "job counters did not begin at zero");
    }

    Result await_result(const Operands& operands, bool pingpong, BurstMemory& memory,
                        MemoryTiming timing, const std::string& test)
    {
        const unsigned length = operands.length();
        // Budget covers a worst case of one burst per element plus control edges.
        const uint64_t edge_limit = 16 + static_cast<uint64_t>(length) *
            (16 + timing.latency + timing.request_stalls + timing.beat_gap);
        uint32_t elapsed = 0;
        uint32_t observed_overlap = 0;
        if (length == 0) {
            for (unsigned i = 0; i < edge_limit && !dut_.result_valid; ++i) {
                require(!dut_.job_ready, test, "empty job was lost before returning its result");
                tick(&memory);
                require(counters() == Counters{}, test, "empty job advanced a counter");
            }
            require(dut_.result_valid, test, "empty result did not become valid");
        }
        while (!dut_.result_valid && elapsed < edge_limit) {
            require(!dut_.job_ready, test, "job readiness asserted before result consumption");
            const unsigned beats_before = memory.beats();
            const unsigned requests_before = memory.requests();
            const Counters before = counters();
            tick(&memory);
            const Counters after = counters();
            ++elapsed;

            require(after.mac >= before.mac && after.mac - before.mac <= 1, test,
                    "MAC counter must advance by one per compute edge");
            const bool did_mac = after.mac != before.mac;
            if (did_mac) {
                const unsigned tile_end = std::min(length, (before.mac / tile_size + 1) * tile_size);
                require(after.mac <= length && beats_before >= tile_end, test,
                        "compute advanced before its full tile arrived");
                observed_overlap += memory.beats() > beats_before;
            }
            if (memory.requests() > requests_before) {
                const unsigned usable_banks = pingpong ? 2 : 1;
                const unsigned requested_tile = requests_before;
                if (requested_tile >= usable_banks) {
                    const unsigned freed_elements = (requested_tile - usable_banks + 1) * tile_size;
                    require(after.mac >= freed_elements, test, "request exceeds available tile banks");
                }
            }
            require(after.cycles == elapsed && after.wait == elapsed - after.mac, test,
                    "cycle or wait counter disagrees with observed edges");
            require(after.overlap == observed_overlap, test,
                    "overlap counter disagrees with simultaneous MAC and memory beats");
            require((after.mac == length) == static_cast<bool>(dut_.result_valid), test,
                    "result was not presented on the final MAC edge");
        }
        require(dut_.result_valid && !dut_.job_ready, test, "result did not become valid");
        const Counters stats = counters();
        require(stats.cycles == elapsed && stats.mac == length && stats.wait + stats.mac == stats.cycles,
                test, "final cycle accounting is incorrect");
        const int32_t expected = dot_reference(operands.a.data(), operands.b.data(), length);
        require(dut_.result_value == static_cast<uint32_t>(expected), test,
                "dot product disagrees with the C11 reference");
        memory.check_complete();
        return {dut_.result_value, stats};
    }

    void consume_result(const Result& result, BurstMemory& memory, const std::string& test,
                        unsigned hold)
    {
        for (unsigned i = 0; i < hold; ++i) {
            tick(&memory);
            require(dut_.result_valid && dut_.result_value == result.value &&
                        counters() == result.counters && !dut_.job_ready,
                    test, "result or job availability changed under backpressure");
        }
        dut_.result_ready = 1;
        tick(&memory);
        dut_.result_ready = 0;
        require(!dut_.result_valid, test, "result remained valid after consumption");
        memory.check_complete();
    }

    VerilatedContext context_;
    Vdot_accel dut_{&context_};
#if VM_TRACE
    std::unique_ptr<VerilatedVcdC> trace_;
#endif
    uint64_t edge_ = 0;
};

std::pair<Counters, Counters> compare_modes(Simulation& sim, const Operands& operands,
                                          MemoryTiming timing, const std::string& test,
                                          unsigned hold = 0)
{
    const Result single = sim.run(operands, false, timing, test + " [single]", hold);
    const Result pingpong = sim.run(operands, true, timing, test + " [pingpong]", hold);
    require(single.value == pingpong.value, test, "buffer modes disagree");
    require(single.counters.overlap == 0, test, "single buffer overlapped loading and compute");
    if (operands.length() <= tile_size) {
        require(single.counters == pingpong.counters, test,
                "two buffers changed timing for a one-tile job");
    }
    return {single.counters, pingpong.counters};
}

void test_oracle()
{
    const int8_t a[] = {-128, -128, 127, 127, -1, 0, 1};
    const int8_t b[] = {-128, 127, -128, 127, -128, 127, -128};
    require(dot_reference(nullptr, nullptr, 0) == 0, "C11 oracle", "empty dot product is nonzero");
    require(dot_reference(a, b, 7) == 1, "C11 oracle", "signed products did not sum to one");
    require(dot_reference(a + 1, b + 1, 1) == -16'256, "C11 oracle", "negative product is incorrect");
}

void run_tests()
{
    Simulation sim;
    std::mt19937 rng(0x4c8080u);
    compare_modes(sim, {}, {1}, "empty vector", 4);
    test_oracle();
    compare_modes(sim, {{-128}, {127}}, {1}, "negative result");
    compare_modes(sim, {{-128, -128, 127, 127, -1, 0, 1},
                        {-128, 127, -128, 127, -128, 127, -128}},
                  {2}, "signed extrema and cancellation");

    for (unsigned length : {tile_size - 1, tile_size + 1,
                            2 * tile_size, 2 * tile_size + 1, 4 * tile_size - 1}) {
        compare_modes(sim, random_operands(length, rng), {4},
                      "tile boundary length " + std::to_string(length));
    }
    const auto one_tile = compare_modes(sim, random_operands(tile_size, rng), {4}, "one tile");
    require(one_tile.first == Counters{4 + 2 * tile_size, tile_size, 4 + tile_size, 0},
            "one tile", "counter totals disagree with one request followed by fill and compute");

    const Operands max_positive{std::vector<int8_t>(max_length, -128),
                                std::vector<int8_t>(max_length, -128)};
    require(dot_reference(max_positive.a.data(), max_positive.b.data(), max_length) == 1'073'725'440,
            "C11 oracle", "maximum positive vector produced the wrong sum");
    compare_modes(sim, max_positive, {1}, "maximum-length positive sum");

    const Operands stalled = random_operands(2 * tile_size + 1, rng);
    compare_modes(sim, stalled, {7, 4, 2}, "request and response stalls with a blocked result", 13);
    const Operands follow_up = random_operands(2 * tile_size + 3, rng);
    sim.run_queued(stalled, follow_up);
    for (bool pingpong : {false, true}) {
        const std::string mode = pingpong ? " [pingpong]" : " [single]";
        sim.cancel_burst(stalled, pingpong, "reset during burst" + mode);
        sim.run(follow_up, pingpong, {1}, "fresh multi-tile job after burst reset" + mode);
        sim.cancel_result(stalled, pingpong, "reset with an unconsumed result" + mode);
        sim.run({{-128}, {1}}, pingpong, {2}, "fresh job after result reset" + mode);
    }

    const auto [single, pingpong] = compare_modes(
        sim, random_operands(4 * tile_size, rng), {tile_size == 16 ? 4u : 1u}, "multi-tile overlap");
    if (tile_size >= 4) {
        require(pingpong.overlap > 0 && pingpong.cycles < single.cycles,
                "multi-tile overlap", "two buffers did not overlap or improve timing");
    }
    if (tile_size == 16) {
        // The next load starts with the prior tile's first MAC. Its first beat
        // follows four edges later, so 12 beats overlap each of three prior tiles.
        require(single == Counters{144, 64, 80, 0} && pingpong == Counters{96, 64, 32, 36},
                "multi-tile overlap", "counter totals disagree with the four-tile schedule");
    }

    for (unsigned i = 0; i < 96; ++i) {
        const unsigned length = static_cast<unsigned>(rng() % (8 * tile_size + 1));
        const MemoryTiming timing{
            1 + static_cast<unsigned>(rng() % 24),
            static_cast<unsigned>(rng() % 6),
            static_cast<unsigned>(rng() % 4),
        };
        const unsigned hold = static_cast<unsigned>(rng() % 8);
        compare_modes(sim, random_operands(length, rng), timing,
                      "random case " + std::to_string(i) + ", length " + std::to_string(length), hold);
    }

    std::cout << "PASS: signed dot products, tile boundaries, protocol, resets and 96 random cases\n";
}

void print_benchmark_row(unsigned length, unsigned latency, const char* mode, const Counters& c)
{
    std::cout << length << ',' << latency << ',' << mode << ','
              << c.cycles << ',' << c.mac << ',' << c.wait << ',' << c.overlap << '\n';
}

void run_benchmark()
{
    Simulation sim;
    std::mt19937 rng(0xb3c0128u);
    std::cout << "length,latency,mode,cycles,mac_cycles,wait_cycles,overlap_cycles\n";
    for (unsigned length : {16u, 17u, 64u, 127u, 256u}) {
        const Operands operands = random_operands(length, rng);
        for (unsigned latency : {1u, 4u, 16u, 64u}) {
            const auto [single, pingpong] = compare_modes(
                sim, operands, {latency},
                "benchmark length " + std::to_string(length) + ", latency " + std::to_string(latency));
            print_benchmark_row(length, latency, "single", single);
            print_benchmark_row(length, latency, "pingpong", pingpong);
        }
    }
}

void run_trace(const char* path)
{
    Simulation sim(path);
    std::mt19937 rng(0xb3c0128u);
    compare_modes(sim, random_operands(3 * tile_size + 1, rng), {4}, "waveform example", 2);
}

}  // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 2 && std::string(argv[1]) == "--test") {
            run_tests();
        } else if (argc == 2 && std::string(argv[1]) == "--bench") {
            run_benchmark();
        } else if (argc == 3 && std::string(argv[1]) == "--trace") {
            run_trace(argv[2]);
        } else {
            std::cerr << "usage: dot_sim --test | --bench | --trace <filepath>\n";
            return 2;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
