# Verification methodology

The requantizer testbench compares every RTL output byte and error bit with an independent integer reference. It uses integer division with a correction for negative remainders, while the RTL uses an arithmetic right shift. Hand-calculated vectors also check the reference before it is used on the directed transactions.

## Random and directed tests

The random suite generates 4,096 valid transactions from a fixed seed. It samples legal shifts, accumulator values, multipliers, zero points and rounding modes. It naturally exercises many ordinary combinations. The directed suite targets exact halfway products, shift 31/32 and the endpoints of the valid accumulator range, plus cases where the zero point brings a value back into range before clipping. Separate negative vectors exercise invalid multipliers, shifts and accumulator values.

The report counts a named bin when a transaction exercises the condition and the DUT agrees with the scoreboard. The legal cross covers rounding mode × sign × shift region. Named boundary bins measure specific behaviors within those regions. Rejected-input bins are reported separately because the random generator produces legal transactions. A fully hit bin list describes this functional coverage plan. Code coverage and formal exhaustiveness are outside its scope.

## Mutation testing

The runner builds one altered copy of the RTL per fault under the build directory. The original RTL is used for the clean run. The six requantizer mutations run against both suites. Two accelerator mutations run the complete C driver-to-memory test, checking whether it catches an oversized tail request and invalid arithmetic from unmasked lanes.

A mutation counts as caught after a successful build and an expected scoreboard or protocol mismatch. Build errors, unexpected exits and timeouts fail the experiment. Every mutant has its own build and run logs under `build/mutants/`.

## Reproduce

```sh
make coverage
make verify-coverage
```

`coverage` generates `build/verification.md`. `verify-coverage` also compares it to the [committed report](verification-results.md). Both commands fail if a defined bin remains empty after both suites or if a mutant survives all applicable tests.
