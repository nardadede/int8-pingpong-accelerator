# Verification results

The scoreboard passed on 4,096 seeded legal random inputs and 18 hand-calculated directed inputs. The end-to-end accelerator test also passed.

| Functional coverage | Defined | Random only | Directed only | Combined |
| --- | ---: | ---: | ---: | ---: |
| Legal arithmetic | 28 | 23 | 21 | 28 |
| Rejected inputs | 5 | 0 | 5 | 5 |

Random generation uses legal inputs. The rejected-input rows measure the separate negative tests.

## Coverage bins

| Bin | Random hits | Directed hits |
| --- | ---: | ---: |
| `double/negative/2-30` | 506 | 0 |
| `double/negative/31` | 16 | 1 |
| `double/negative/32` | 19 | 1 |
| `double/negative/33-62` | 472 | 0 |
| `double/nonnegative/2-30` | 534 | 0 |
| `double/nonnegative/31` | 10 | 1 |
| `double/nonnegative/32` | 14 | 1 |
| `double/nonnegative/33-62` | 501 | 0 |
| `invalid/multiplier-negative` | 0 | 1 |
| `invalid/shift-high` | 0 | 1 |
| `invalid/shift-low` | 0 | 1 |
| `invalid/value-at-exclusive-max` | 0 | 1 |
| `invalid/value-below-min` | 0 | 1 |
| `legal/range-lower-at-shift-31` | 0 | 1 |
| `legal/range-upper-at-shift-31` | 0 | 1 |
| `legal/saturate-high` | 1655 | 2 |
| `legal/saturate-low` | 1705 | 2 |
| `legal/shift-31-double-tie` | 0 | 2 |
| `legal/shift-32-double-negative-change` | 0 | 1 |
| `legal/shift-32-double-positive-change` | 0 | 1 |
| `legal/shift-max` | 68 | 1 |
| `legal/shift-min` | 67 | 1 |
| `legal/tie-negative` | 32 | 4 |
| `legal/tie-positive` | 22 | 2 |
| `legal/zero-point-prevents-clip` | 16 | 2 |
| `single/negative/2-30` | 503 | 2 |
| `single/negative/31` | 16 | 1 |
| `single/negative/32` | 18 | 0 |
| `single/negative/33-62` | 498 | 2 |
| `single/nonnegative/2-30` | 466 | 3 |
| `single/nonnegative/31` | 11 | 1 |
| `single/nonnegative/32` | 17 | 0 |
| `single/nonnegative/33-62` | 495 | 0 |

## Mutation results

At least one test caught **8/8** deliberately introduced RTL faults.
A fault is caught when its isolated build succeeds and a test reports a recognized scoreboard or protocol mismatch. Build errors and other simulator failures invalidate the run.

| Mutation | Fault | Random | Directed | End to end |
| --- | --- | --- | --- | --- |
| `round-threshold` | Apply double rounding at shift 31 | survived | caught | n/a |
| `round-sign` | Use the positive correction for negative values | survived | caught | n/a |
| `logical-shift` | Use a logical shift on signed intermediates | caught | caught | n/a |
| `clip-order` | Clip before applying the output zero point | caught | caught | n/a |
| `upper-bound` | Accept the exclusive accumulator upper bound | survived | caught | n/a |
| `negative-multiplier` | Omit the negative multiplier check | survived | caught | n/a |
| `full-tail-burst` | Request a full tile for a partial tail | n/a | n/a | caught |
| `unmasked-tail-lanes` | Load and compute the padding lanes | n/a | n/a | caught |

### Shift-31 counterexample

The directed scoreboard captured this mismatch. Byte 255 represents signed −1.

```text
MISMATCH directed value=-1 multiplier=1073741824 shift=31 zp=0 double=1 expected_byte=0 expected_error=0 actual_byte=255 actual_error=0
```
