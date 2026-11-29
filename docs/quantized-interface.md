# Register-controlled quantized accelerator

`quant_accel` processes two equally shaped, strided arrays of signed INT8 operands. For each row, it computes a signed INT32 dot product, requantizes it and stores one signed INT8 result at `dst + row`. Jobs use a common multiplier, shift and output zero point for all rows.

## Register and memory interfaces

Register writes are sampled on rising clock edges while idle and reads are combinational. All tables use byte offsets and unsigned addresses. Reserved control bits are ignored.

| Offset | Access | Register |
| --- | --- | --- |
| 0x00 | W | Control. Bit 0 starts a job, bit 1 selects ping-pong buffering and bit 2 enables double rounding. |
| 0x04 | R | Status. Bits 0, 1 and 2 are busy, done and error. Done and error hold until the next start or reset. |
| 0x08 | W | Source A byte address |
| 0x0c | W | Source B byte address |
| 0x10 | W | Destination byte address |
| 0x14 | W | Shape. Row count in bits 31:16 and row length in bits 15:0. Both must be nonzero. |
| 0x18 | W | Shared source row stride in bytes. Must be at least the row length. |
| 0x1c | W | Nonnegative signed INT32 multiplier |
| 0x20 | W | Signed INT8 output zero point in bits 15:8 and shift in bits 7:0 |
| 0x24 | R | Total job cycles |
| 0x28 | R | Core compute cycles |
| 0x2c | R | Core wait cycles |
| 0x30 | R | Core cycles with concurrent compute and response |
| 0x34 | R | Successfully written row count |

The C11 driver in `sw/quant_driver.c` uses supplied register read and write callbacks. Callers serialize access to a device. A polling timeout leaves the running job alone. A subsequent call while busy returns `QA_IN_USE`.

A read burst presents the two source byte addresses and the number of operand **pairs** expected, up to 16. At most one burst is outstanding. After acceptance, the first response can arrive from the next edge onward. Each response carries up to four consecutive bytes from each source, starting in the low byte of each 32-bit port. Unused high bytes in a final response are ignored. Gaps between responses are allowed. The write port holds each output address and byte stable until ready. Shared synchronous active-low reset cancels an in-flight exchange, and the memory partner discards pending beats on reset.

## Arithmetic and errors

The requantizer implements the signed INT32-to-INT8, scale32 subset of [TOSA 1.0 RESCALE](https://www.mlplatform.org/tosa/tosa_spec_1_0_0.html#_rescale), with zero input point and single or double rounding. It adds the signed output zero point before saturating to the INT8 range. Accepted shifts are 2 through 62. The dot product must be at least −2^(shift−1) and less than 2^(shift−1).

Bad dimensions, stride, scale parameters, or address ranges set done and error before any memory access. The destination must be disjoint from each input's address span, including inter-row padding. If a row value violates the arithmetic range, the accelerator stops without writing that row. Earlier writes remain visible and the completed-row register reports their count. The C driver returns `QA_INVALID` for either hardware error.

## Counters

Total cycles start on the first edge after start and include the final write or row error. This includes row dispatch, requantization and output backpressure. Per-core counters are sums of the row counters, including the completed dot product of a rejected row. One compute cycle processes up to four pairs. Overlap counts edges where a core compute group and a response beat occur together. The 32-bit counters wrap modulo 2³².
