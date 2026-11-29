#include "Vrequantize.h"
#include "requant_reference.h"
#include "verilated.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <stdexcept>
#include <string>

namespace {

constexpr int32_t unit = int32_t{1} << 30;
constexpr unsigned random_count = 4096;
constexpr uint32_t seed = 0xa19f63u;

struct Vector {
    int32_t value, multiplier;
    unsigned shift;
    int8_t zero;
    bool double_round;
};

struct Mismatch : std::runtime_error {
    using std::runtime_error::runtime_error;
};

const char *shift_region(unsigned shift)
{
    if (shift <= 30)
        return "2-30";
    if (shift == 31)
        return "31";
    if (shift == 32)
        return "32";
    return "33-62";
}

std::string cross_id(bool double_round, bool negative, unsigned shift)
{
    return std::string(double_round ? "double/" : "single/") +
           (negative ? "negative/" : "nonnegative/") + shift_region(shift);
}

class Testbench {
public:
    Testbench()
    {
        for (bool double_round : {false, true})
            for (bool negative : {false, true})
                for (unsigned shift : {30u, 31u, 32u, 33u})
                    hits_.emplace(cross_id(double_round, negative, shift), 0);
        for (const auto *bin : {
                 "legal/tie-negative", "legal/tie-positive", "legal/shift-31-double-tie",
                 "legal/shift-32-double-negative-change", "legal/shift-32-double-positive-change",
                 "legal/shift-min", "legal/shift-max", "legal/range-lower-at-shift-31",
                 "legal/range-upper-at-shift-31", "legal/saturate-low", "legal/saturate-high",
                 "legal/zero-point-prevents-clip",
                 "invalid/multiplier-negative", "invalid/shift-low", "invalid/shift-high",
                 "invalid/value-below-min", "invalid/value-at-exclusive-max"})
            hits_.emplace(bin, 0);
    }

    ~Testbench() { dut_.final(); }

    void compare(Vector v)
    {
        const auto expected = requant_reference(v.value, v.multiplier, v.shift, v.zero, v.double_round);
        dut_.value = static_cast<uint32_t>(v.value);
        dut_.multiplier = static_cast<uint32_t>(v.multiplier);
        dut_.shift = v.shift;
        dut_.zero_point = static_cast<uint8_t>(v.zero);
        dut_.double_round = v.double_round;
        dut_.eval();
        if (static_cast<bool>(dut_.error) != expected.error ||
            dut_.result != static_cast<uint8_t>(expected.result)) {
            throw Mismatch("value=" + std::to_string(v.value) +
                           " multiplier=" + std::to_string(v.multiplier) +
                           " shift=" + std::to_string(v.shift) +
                           " zp=" + std::to_string(v.zero) +
                           " double=" + std::to_string(v.double_round) +
                           " expected_byte=" + std::to_string(static_cast<uint8_t>(expected.result)) +
                           " expected_error=" + std::to_string(expected.error) +
                           " actual_byte=" + std::to_string(dut_.result) +
                           " actual_error=" + std::to_string(dut_.error));
        }
        ++compared_;
        if (expected.error) {
            if (v.multiplier < 0)
                hit("invalid/multiplier-negative");
            else if (v.shift < 2)
                hit("invalid/shift-low");
            else if (v.shift > 62)
                hit("invalid/shift-high");
            else if (v.value < 0)
                hit("invalid/value-below-min");
            else if (v.value == (int64_t{1} << (v.shift - 1)))
                hit("invalid/value-at-exclusive-max");
            return;
        }

        hit(cross_id(v.double_round, v.value < 0, v.shift));
        if (expected.tie)
            hit(v.value < 0 ? "legal/tie-negative" : "legal/tie-positive");
        if (expected.tie && v.double_round && v.shift == 31)
            hit("legal/shift-31-double-tie");
        if (v.double_round && v.shift == 32 &&
            expected.result != requant_reference(v.value, v.multiplier, v.shift, v.zero, false).result)
            hit(v.value < 0 ? "legal/shift-32-double-negative-change" : "legal/shift-32-double-positive-change");
        if (v.shift == 2)
            hit("legal/shift-min");
        if (v.shift == 62)
            hit("legal/shift-max");
        if (v.shift == 31 && v.value == -unit)
            hit("legal/range-lower-at-shift-31");
        if (v.shift == 31 && v.value == unit - 1)
            hit("legal/range-upper-at-shift-31");
        if (expected.shifted < -128)
            hit("legal/saturate-low");
        if (expected.shifted > 127)
            hit("legal/saturate-high");
        if ((expected.scaled < -128 || expected.scaled > 127) &&
            expected.shifted >= -128 && expected.shifted <= 127)
            hit("legal/zero-point-prevents-clip");
    }

    void literal(Vector v, int8_t result, bool error = false)
    {
        const auto expected = requant_reference(v.value, v.multiplier, v.shift, v.zero, v.double_round);
        if (expected.result != result || expected.error != error)
            throw std::runtime_error("software oracle disagrees with hand-calculated fixture");
        compare(v);
    }

    void report() const
    {
        std::cout << "vectors," << compared_ << "\nbin,hits\n";
        for (const auto &[bin, count] : hits_)
            std::cout << bin << ',' << count << '\n';
    }

private:
    void hit(const std::string &name) { ++hits_.at(name); }

    VerilatedContext context_;
    Vrequantize dut_{&context_};
    std::map<std::string, unsigned> hits_;
    unsigned compared_ = 0;
};

void random_legal(Testbench &tb)
{
    std::mt19937 rng(seed);
    for (unsigned i = 0; i < random_count; ++i) {
        const unsigned shift = 2u + rng() % 61u;
        const int64_t bound = std::min(int64_t{1} << (shift - 1), int64_t{1} << 31);
        const auto value = static_cast<int32_t>(static_cast<int64_t>(rng()) % (2 * bound) - bound);
        const auto multiplier = static_cast<int32_t>(rng() & 0x7fffffffu);
        const auto zero = static_cast<int8_t>(static_cast<int>(rng() & 0xffu) - 128);
        tb.compare({value, multiplier, shift, zero, bool(rng() & 1u)});
    }
}

void directed(Testbench &tb)
{
    tb.literal({-1, unit, 31, 0, true}, 0);
    tb.literal({1, unit, 31, 0, true}, 1);
    tb.literal({-2, unit, 32, 0, true}, -1);
    tb.literal({1, unit, 32, 0, true}, 1);
    tb.literal({-4, unit, 33, 0, false}, 0);
    tb.literal({1, 1, 2, 0, false}, 0);
    tb.literal({std::numeric_limits<int32_t>::min(), unit, 62, 0, false}, 0);
    tb.literal({-unit, unit, 31, 0, false}, -128);
    tb.literal({unit - 1, unit, 31, 0, false}, 127);
    tb.literal({200, unit, 30, -100, false}, 100);
    tb.literal({-200, unit, 30, 100, false}, -100);
    tb.literal({20, unit, 30, 120, false}, 127);
    tb.literal({-20, unit, 30, -120, false}, -128);
    tb.literal({0, -1, 30, 0, false}, 0, true);
    tb.literal({0, unit, 1, 0, false}, 0, true);
    tb.literal({0, unit, 63, 0, false}, 0, true);
    tb.literal({-3, unit, 2, 0, false}, 0, true);
    tb.literal({2, unit, 2, 0, false}, 0, true);
}

} // namespace

int main(int argc, char **argv)
{
    const std::string suite = argc == 2 ? argv[1] : "";
    if (suite != "random" && suite != "directed") {
        std::cerr << "usage: Vrequantize random|directed\n";
        return 2;
    }
    try {
        Testbench tb;
        if (suite == "random")
            random_legal(tb);
        else
            directed(tb);
        tb.report();
    } catch (const Mismatch &error) {
        std::cerr << "MISMATCH " << suite << ' ' << error.what() << '\n';
        return 3;
    } catch (const std::exception &error) {
        std::cerr << "ERROR " << error.what() << '\n';
        return 2;
    }
}
