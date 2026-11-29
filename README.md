# Quantized INT8 accelerator with ping-pong buffering

A C driver submits strided rows through a simple register interface. The SystemVerilog core computes up to four signed INT8 products per cycle. A requantization stage scales each INT32 sum back to INT8, applies the output zero point, saturates the result and writes one byte per row.

```text
C driver -> job registers -> ping-pong buffers -> four-lane dot product
                                    ^                         |
                                    |                         v
                           packed memory reads          INT8 requantizer
                                                              |
                                                              v
                                                        byte writeback
```

For **16 rows × 256 elements** with a one-cycle first-beat latency, double buffering reduced total simulated cycles from **2,352 to 1,392 (40.8% fewer)**. The modes share the same compute and requantization logic, data and memory timing. At higher latency the same 960-cycle saving is a smaller share of the total. The memory model supplies up to four operand pairs per beat and permits one outstanding burst. [Integrated benchmark CSV](docs/quantized-results.csv)

```sh
sudo apt install verilator make g++ python3
make lint-quant test-quant
make verify-quant
```

`test-quant` drives the RTL through the C11 driver, checks addresses and compares the written results with independent software calculations. It covers partial blocks, strided rows, request and write backpressure, signed rounding boundaries, saturation, propagation of arithmetic errors, and 64 seeded random jobs. [Register, memory, and arithmetic contract](docs/quantized-interface.md)

## Verification

The verification experiment measures which requantizer conditions the seeded random suite reaches, fills coverage gaps with directed vectors and builds eight intentionally faulty RTL variants to measure which tests detect each defect. Run `make verify-coverage` to reproduce the [coverage and mutation report](docs/verification-results.md). [Verification methodology](docs/verification.md)

## Standalone buffering experiment

How many simulated cycles can a second tile buffer save on a signed INT8 dot product? This SystemVerilog accelerator runs the same vectors through the same one-MAC-per-cycle datapath in two modes. Single-buffer mode loads and computes each tile in turn. Ping-pong mode can load the next tile while the current one is being computed. The benchmark varies vector length and memory response latency and counts clock edges in Verilator.

### Measured results

For 256 operand pairs and a one-cycle first-beat latency, ping-pong buffering reduced total simulated cycles from **528 to 288 (45.5% fewer)** and wait cycles from **272 to 32**. Both modes performed 256 MACs. The 16-element, one-tile control had identical timings in both modes at all four tested latencies.

![Grouped bars comparing total and wait cycles for 256 operand pairs at first-beat latencies of 1, 4, 16, and 64 cycles](docs/benchmark.svg)

At a 64-cycle memory latency, the 256-element case still dropped from 1,536 to 1,296 cycles even though no response beat shared a cycle with a MAC. Issuing the next request during computation hid part of the time before its first beat. The [raw CSV](docs/results.csv) includes all 20 paired comparisons. These are cycle-level results for the simulated burst memory model.

### Architecture

```text
 Job (length, mode) --> Burst loader <--> Burst memory
                              |
                              v
                        Bank 0 / Bank 1
                              |
                              v
                         Signed MAC --> INT32 result + counters
```

The loader requests up to 16 operand pairs per tile by default and truncates the final request to the remaining length. The datapath starts a tile once its bank is full and frees the bank after its last pair. A single tile is the benchmark control because there is no next tile to prefetch. With multiple tiles, the opportunity to overlap depends on when the next tile arrives. See the [interface and counter definitions](docs/interface.md).

### Reproduce on Linux

```sh
sudo apt install verilator make g++ python3
make test
make lint
make benchmark
make verify-experiment
make trace
make test TILE_SIZE=7
```

`make test` checks both modes against an independent C11 reference using a C++17 transaction harness. It exercises signed extrema, empty vectors, tile boundaries, request and result backpressure, response gaps, reset, and deterministic randomized transactions. The `TILE_SIZE=7` run exercises the same interface with a different tile size.

Use a separate build directory when changing simulator versions, for example `make test VERILATOR=/path/to/verilator BUILD=build/alternate`.

`make benchmark` writes `build/benchmark.csv` and `build/benchmark.svg`. For a given length, the same operand vectors are used at every latency and in both modes. The simulated memory is always ready to accept a request, then delivers one pair per edge from the first beat onward. Latency is the number of edges from request acceptance to the first beat. A latency of 1 places that beat on the following edge. The CSV reports total, MAC, wait, and overlap cycles.

`make verify-experiment` regenerates and compares the CSV and SVG to the committed results using the default tile size. The published results were reproduced locally with Verilator 5.020 on Ubuntu 24.04.

`make trace` writes `build/pingpong.vcd` with a short multi-tile transaction in each mode. The waveform shows request acceptance, memory beats, and result delivery on the same clock.
