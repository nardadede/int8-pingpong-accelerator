# RTL interface and counters

`dot_accel` in `rtl/dot_accel.sv` computes `sum(a[i] * b[i])` for one job at a time. This page describes the default `LANES=1` interface, which reads a pair of signed 8-bit operands per memory response beat and returns one signed 32-bit scalar. `TILE_SIZE` is an integer parameter from 1 through 255 and defaults to 16. The [register-controlled version](quantized-interface.md) uses `LANES=4` with packed responses and one counter increment per compute group.

## Signals and transfers

All transfers and state changes occur on rising `clk` edges. A ready/valid transfer occurs when both signals and `rst_n` are high on that edge.

| Interface | Inputs to `dot_accel` | Outputs from `dot_accel` |
| --- | --- | --- |
| Clock and reset | `clk`, `rst_n` | |
| Job | `job_valid`, `job_pingpong`, `job_len[15:0]` | `job_ready` |
| Memory request | `mem_req_ready` | `mem_req_valid`, `mem_req_base[15:0]`, `mem_req_count[7:0]` |
| Memory response | `mem_rsp_valid`, `mem_rsp_a[7:0]`, `mem_rsp_b[7:0]` | |
| Result and counters | `result_ready` | `result_valid`, `result_value[31:0]`, `cycles[31:0]`, `mac_cycles[31:0]`, `wait_cycles[31:0]`, `overlap_cycles[31:0]` |

The job source holds `job_valid`, `job_len`, and `job_pingpong` stable until the accelerator accepts the job. `job_len` is the number of operand pairs and ranges from 0 through 65,535. Mode `0` uses bank 0. Mode `1` alternates banks and can fill one bank during computation on the other. Each bank moves from empty to filling to full. The datapath consumes full banks in tile order and returns each bank to empty after its last MAC.

Each job starts at element index zero. A memory request gives the base element index and a positive count up to `TILE_SIZE`, bounded by the remaining length. For a job of length 17 with 16-element tiles, the requests have `(base, count)` values of `(0, 16)` and `(16, 1)` in both modes. The accelerator holds an unaccepted request and its fields stable.

There is at most one outstanding burst. For each accepted request, memory sends exactly `mem_req_count` pairs in increasing index order. Its first beat arrives at least one rising edge after request acceptance, and gaps between response beats are allowed. The accelerator takes every valid beat of the outstanding burst, so the response channel has no ready signal.

`result_valid` presents the completed sum and counters as a unit. The accelerator holds that unit stable until `result_ready` accepts it, then becomes available for another job. A job of length zero returns zero with all four counters at zero and issues no memory request.

`rst_n` is synchronous and active low. A rising edge with `rst_n` low clears the in-progress job, any outstanding result, and the accelerator’s burst state. The simulated memory shares reset and drops any queued beats from the canceled burst.

## Signed arithmetic

Each operand ranges from −128 through 127. The smallest product is `−128 × 127 = −16,256` and the largest is `−128 × −128 = 16,384`. At the maximum length of 65,535, the sum ranges from −1,065,336,960 through 1,073,725,440, which fits in a signed 32-bit result. Every intermediate sum fits as well.

## Counter boundaries

For a nonempty job, counting starts on the first rising edge after job acceptance and includes the final MAC edge. Result backpressure occurs after that interval.

| Counter | Edge counted |
| --- | --- |
| `cycles` | Every edge in the measured interval. |
| `mac_cycles` | An operand pair is multiplied and accumulated. |
| `wait_cycles` | The datapath performs no MAC. This includes memory waits and controller scheduling. |
| `overlap_cycles` | A MAC and a valid memory response beat occur on the same edge. |

For each completed job, `cycles = mac_cycles + wait_cycles` modulo 2³², `mac_cycles = job_len`, and `overlap_cycles ≤ mac_cycles`. Overlap is a subset of MAC cycles. The change in `cycles` between modes is the end-to-end cycle difference under the simulated memory timing.
