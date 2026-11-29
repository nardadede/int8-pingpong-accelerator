"""Measure requantizer functional coverage and run isolated RTL mutants."""

import argparse
import csv
import io
from dataclasses import dataclass
from pathlib import Path
import shlex
import subprocess


@dataclass(frozen=True)
class Mutation:
    name: str
    source: str
    description: str
    replacements: tuple
    end_to_end_failure: str = ""


MUTATIONS = (
    Mutation("round-threshold", "requantize", "Apply double rounding at shift 31",
             (("double_round && shift > 31", "double_round && shift >= 31"),)),
    Mutation("round-sign", "requantize", "Use the positive correction for negative values",
             (("value < 0 ? -HALF_31 : HALF_31", "HALF_31"),)),
    Mutation("logical-shift", "requantize", "Use a logical shift on signed intermediates",
             ((") >>> shift;", ") >> shift;"),)),
    Mutation("clip-order", "requantize", "Clip before applying the output zero point",
             (("shifted_with_zero = scaled + 64'(zero_point);",
               "shifted_with_zero = (scaled > 127 ? 64'sd127 : "
               "scaled < -128 ? -64'sd128 : scaled) + 64'(zero_point);"),)),
    Mutation("upper-bound", "requantize", "Accept the exclusive accumulator upper bound",
             (("widened >= bound", "widened > bound"),)),
    Mutation("negative-multiplier", "requantize", "Omit the negative multiplier check",
             (("error = multiplier < 0 || shift < 2", "error = shift < 2"),)),
    Mutation("full-tail-burst", "dot_accel", "Request a full tile for a partial tail",
             (("remaining > 16'(TILE_SIZE) ? 8'(TILE_SIZE) : 8'(remaining)", "8'(TILE_SIZE)"),),
             "wrong tail count"),
    Mutation("unmasked-tail-lanes", "dot_accel", "Load and compute the padding lanes",
             (("if ({1'b0, load_offset} + 9'(lane) < {1'b0, bank_count[load_bank]})",
               "if (LANES == 4 || ({1'b0, load_offset} + 9'(lane) < {1'b0, bank_count[load_bank]}))"),
              ("if ({1'b0, compute_offset} + 9'(lane) < {1'b0, bank_count[compute_bank]})",
               "if (LANES == 4 || ({1'b0, compute_offset} + 9'(lane) < {1'b0, bank_count[compute_bank]}))")),
             "written result differs from independent reference"),
)
ROOT = Path(__file__).resolve().parents[1]


def execute(command, log=None, timeout=120):
    result = subprocess.run(
        command, cwd=ROOT, capture_output=True, text=True, timeout=timeout, check=False
    )
    if log:
        log.write_text(result.stdout + result.stderr, encoding="utf-8")
    return result


def require_pass(result, purpose):
    if result.returncode:
        raise RuntimeError(f"{purpose} failed (exit {result.returncode})\n{result.stderr or result.stdout}")


def coverage_rows(output):
    metadata, _, rows = output.partition("\n")
    key, count = metadata.split(",", maxsplit=1)
    if key != "vectors" or int(count) <= 0:
        raise ValueError("requantizer report has no vector count")
    bins = {}
    for row in csv.DictReader(io.StringIO(rows)):
        name = row["bin"]
        hits = int(row["hits"])
        if not name or name in bins or not 0 <= hits <= int(count):
            raise ValueError(f"invalid coverage bin {name!r}")
        bins[name] = hits
    if not bins:
        raise ValueError("requantizer report has no coverage bins")
    return int(count), bins


def make_command(args, directory):
    return [
        *shlex.split(args.make), "--no-print-directory", f"BUILD={directory}",
        f"VERILATOR={args.verilator}", f"JOBS={args.jobs}",
    ]


def build_mutant(mutation, args):
    directory = args.build / "mutants" / mutation.name
    directory.mkdir(parents=True, exist_ok=True)
    path = directory / f"{mutation.source}.sv"
    data = (ROOT / "rtl" / path.name).read_text(encoding="utf-8")
    for before, after in mutation.replacements:
        if data.count(before) != 1:
            raise ValueError(f"{mutation.name}: mutation must match exactly one RTL expression")
        data = data.replace(before, after, 1)
    encoded = data.encode("utf-8")
    if not path.is_file() or path.read_bytes() != encoded:
        path.write_bytes(encoded)
    command = make_command(args, directory)
    if mutation.source == "requantize":
        command += ["build-requant", f"REQUANT_RTL={path}"]
        binary = directory / "requant/obj_dir/Vrequantize"
    else:
        command += ["build-quant", f"QUANT_RTL={path} rtl/requantize.sv rtl/quant_accel.sv"]
        binary = directory / "quantized/obj_dir/Vquant_accel"
    require_pass(execute(command, directory / "build.log", timeout=240), mutation.name + " build")
    return binary, directory


def verdict(result, code, diagnostic):
    if result.returncode == 0:
        return "survived"
    if result.returncode == code and result.stderr.startswith(diagnostic):
        return "caught"
    raise RuntimeError(f"unexpected simulator failure (exit {result.returncode})\n{result.stderr}")


def assess_mutants(args):
    matrix = []
    for mutation in MUTATIONS:
        print(f"Checking {mutation.name}", flush=True)
        binary, directory = build_mutant(mutation, args)
        if mutation.end_to_end_failure:
            result = execute([str(binary)], directory / "end-to-end.log")
            end_to_end = verdict(result, 1, "FAIL: " + mutation.end_to_end_failure)
            matrix.append((mutation, "n/a", "n/a", end_to_end))
        else:
            outcomes = []
            for suite in ("random", "directed"):
                result = execute([str(binary), suite], directory / f"{suite}.log")
                outcomes.append(verdict(result, 3, f"MISMATCH {suite} "))
            matrix.append((mutation, *outcomes, "n/a"))
    return matrix


def render_report(random_count, random_bins, directed_count, directed_bins, matrix):
    profiles = {
        "Legal arithmetic": [name for name in random_bins if not name.startswith("invalid/")],
        "Rejected inputs": [name for name in random_bins if name.startswith("invalid/")],
    }
    lines = [
        "# Verification results", "",
        f"The scoreboard passed on {random_count:,} seeded legal random inputs and "
        f"{directed_count} hand-calculated directed inputs. The end-to-end accelerator test also passed.",
        "",
        "| Functional coverage | Defined | Random only | Directed only | Combined |",
        "| --- | ---: | ---: | ---: | ---: |",
    ]
    for label, names in profiles.items():
        random_hits = sum(random_bins[name] > 0 for name in names)
        directed_hits = sum(directed_bins[name] > 0 for name in names)
        combined_hits = sum(random_bins[name] + directed_bins[name] > 0 for name in names)
        lines.append(f"| {label} | {len(names)} | {random_hits} | {directed_hits} | {combined_hits} |")
    lines += [
        "", "Random generation uses legal inputs. The rejected-input rows measure the separate negative tests.",
        "", "## Coverage bins", "",
        "| Bin | Random hits | Directed hits |", "| --- | ---: | ---: |",
    ]
    lines.extend(f"| `{name}` | {count} | {directed_bins[name]} |" for name, count in random_bins.items())
    caught = sum("caught" in outcomes for _, *outcomes in matrix)
    lines += [
        "", "## Mutation results", "",
        f"At least one test caught **{caught}/{len(matrix)}** deliberately introduced RTL faults.",
        "A fault is caught when its isolated build succeeds and a test reports a recognized "
        "scoreboard or protocol mismatch. Build errors and other simulator failures invalidate the run.",
        "", "| Mutation | Fault | Random | Directed | End to end |",
        "| --- | --- | --- | --- | --- |",
    ]
    lines.extend(
        f"| `{mutation.name}` | {mutation.description} | {random} | {directed} | {end_to_end} |"
        for mutation, random, directed, end_to_end in matrix
    )
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--jobs", required=True)
    parser.add_argument("--verilator", required=True)
    parser.add_argument("--make", required=True)
    args = parser.parse_args()
    args.build = args.build.resolve()
    report_path = args.build / "verification.md"

    try:
        args.build.mkdir(parents=True, exist_ok=True)
        report_path.unlink(missing_ok=True)
        command = make_command(args, args.build) + ["build-requant", "build-quant"]
        require_pass(execute(command, args.build / "verification-build.log", timeout=240),
                     "clean RTL build")
        binary = args.build / "requant/obj_dir/Vrequantize"
        suites = {}
        for suite in ("random", "directed"):
            result = execute([str(binary), suite], args.build / f"requant-{suite}.log")
            require_pass(result, "clean " + suite)
            suites[suite] = coverage_rows(result.stdout)
        require_pass(execute([str(args.build / "quantized/obj_dir/Vquant_accel")],
                             args.build / "verification-end-to-end.log"), "clean end-to-end")
        random_count, random_bins = suites["random"]
        directed_count, directed_bins = suites["directed"]
        if random_bins.keys() != directed_bins.keys():
            raise ValueError("coverage suites disagree on bin definitions")
        matrix = assess_mutants(args)
        report = render_report(random_count, random_bins, directed_count, directed_bins, matrix)
        witness = (args.build / "mutants/round-threshold/directed.log").read_text(encoding="utf-8").strip()
        if witness.startswith("MISMATCH directed "):
            report += "\n### Shift-31 counterexample\n\n"
            report += "The directed scoreboard captured this mismatch. Byte 255 represents signed −1.\n\n"
            report += f"```text\n{witness}\n```\n"
        missed = [name for name in random_bins if not (random_bins[name] or directed_bins[name])]
        survivors = [mutation.name for mutation, *outcomes in matrix if "caught" not in outcomes]
        if missed or survivors:
            raise RuntimeError(f"coverage holes: {missed}; surviving mutants: {survivors}")
        temporary = report_path.with_suffix(".md.tmp")
        temporary.write_text(report, encoding="utf-8")
        temporary.replace(report_path)
    except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as error:
        parser.exit(1, f"verification failed: {error}\n")
    print(f"PASS: coverage and mutation report written to {report_path}")


if __name__ == "__main__":
    main()
