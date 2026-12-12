"""CDC assertion checks: assertion ids against sync_stages, then optional
Verilator execution of the generated assertions.

The id checks need only svlens; `--labels-only` stops after them (ctest runs
that form). The full run also needs Verilator.
"""

import argparse
import json
import re
import resource
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SVLENS = ROOT / "build" / "svlens"
FIXTURES = ROOT / "tests" / "cdc" / "basic"
CASES = (
    ("two_ff_sync", "03_two_ff_sync.sv", "two_ff_sva_tb.sv", "two_ff_sva_tb",
     "SVLENS_SVA_MUTATE", "_2ff"),
    ("nff_sva_top", "nff_sva.sv", "nff_sva_tb.sv", "nff_sva_tb",
     "SVLENS_NFF_SVA_MUTATE", "_4ff"),
    ("fifo_transfer_sva_top", "fifo_transfer_sva.sv", "fifo_transfer_sva_tb.sv",
     "fifo_transfer_sva_tb", "SVLENS_FIFO_SVA_MUTATE", "_fifo_no_step"),
    ("reqack_data_forward_sva_top", "reqack_data_sva.sv", "reqack_data_sva_tb.sv",
     "reqack_data_sva_tb", "SVLENS_REQACK_SVA_MUTATE", "_data_hold_src2dst"),
    # Stages under a synchronous clear / a shared synchronous reset: checked
    # on the edges where it is inactive, with one-cycle pulses in the bench.
    ("sync_clear_tail_sva", "57_sync_clear_tail_sva.sv", "sync_clear_tail_sva_tb.sv",
     "sync_clear_tail_sva_tb", "SVLENS_CLEAR_SVA_MUTATE", "_3ff"),
    ("shared_sync_reset_sva", "59_shared_sync_reset_sva.sv", "shared_sync_reset_sva_tb.sv",
     "shared_sync_reset_sva_tb", "SVLENS_SRST_SVA_MUTATE", "_3ff"),
)
# (top, source, suffix) checked for ids only: a shortened assertion (stage 3
# is cleared on a multi-bit condition, stage 3 copies through a case item)
# still names the chain's stages.
LABEL_CASES = (
    ("sync_clear_unstated_sva", "58_sync_clear_unstated_sva.sv", "_3ff"),
    ("case_loop_sync_chain", "61_case_loop_sync_chain.sv", "_4ff"),
)


def require_success(command: list[str], timeout: int) -> None:
    result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True,
                            timeout=timeout, check=False)
    if result.returncode:
        raise RuntimeError(f"command failed ({result.returncode}): {command[0]}\n"
                           + (result.stdout + result.stderr)[-2000:])


def check_labels(top: str, report: dict, suffix: str) -> None:
    ids = [label for crossing in report["crossings"]
           for label in crossing.get("sva_assertion_ids",
                                     [crossing["sva_assertion_id"]]
                                     if "sva_assertion_id" in crossing else [])]
    if not any(label.endswith(suffix) for label in ids):
        raise RuntimeError(f"{top} did not link a {suffix} assertion")
    # A flop-chain id's _<N>ff names the chain's sync_stages, never the
    # (possibly shorter) prefix the assertion checks.
    for crossing in report["crossings"]:
        stages = crossing.get("sync_stages")
        labels = crossing.get("sva_assertion_ids", [crossing.get("sva_assertion_id", "")])
        for label in labels:
            match = re.fullmatch(r"cdc_\w+?_(\d+)ff", label or "")
            if match and stages is not None and int(match.group(1)) != stages:
                raise RuntimeError(f"{top}: {label} contradicts sync_stages {stages}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--svlens", type=Path, default=SVLENS, help="svlens binary (default: build/svlens)")
    parser.add_argument("--labels-only", action="store_true",
                        help="check assertion ids against sync_stages and stop (no Verilator needed)")
    args = parser.parse_args()
    if not args.svlens.is_file():
        raise SystemExit("Build svlens before running the SVA checks")

    with tempfile.TemporaryDirectory(prefix="svlens-sva-sim-") as directory:
        for top, source, suffix in [(case[0], case[1], case[5]) for case in CASES] + list(LABEL_CASES):
            case_dir = Path(directory) / top
            case_dir.mkdir()
            require_success([str(args.svlens), "cdc", str(FIXTURES / source), "--top", top,
                             "--format", "json", "-o", str(case_dir),
                             "--emit-sva", str(case_dir / "cdc_assertions.sva")], 30)
            check_labels(top, json.loads((case_dir / "cdc_report.json").read_text()), suffix)
            print(f"{top}: {suffix} assertion linked; ids match sync_stages")
        if args.labels_only:
            return

        verilator = shutil.which("verilator")
        if not verilator:
            raise SystemExit("Verilator is required for the optional SVA simulation "
                             "(assertion ids were checked)")
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
        for top, source, testbench, bench_top, mutation, suffix in CASES:
            case_dir = Path(directory) / top
            sva_path = case_dir / "cdc_assertions.sva"
            source_path = FIXTURES / source
            for mutated in (False, True):
                obj_dir = case_dir / ("mutated" if mutated else "normal")
                command = [verilator, "--binary", "--timing", "--assert", "-Wno-fatal",
                           "--top-module", bench_top, "--Mdir", str(obj_dir)]
                if mutated:
                    command.append(f"-D{mutation}")
                command.extend([str(source_path), str(sva_path), str(FIXTURES / testbench)])
                require_success(command, 120)
                simulation = subprocess.run([str(obj_dir / f"V{bench_top}")], cwd=ROOT,
                                            capture_output=True, text=True, timeout=30, check=False)
                output = simulation.stdout + simulation.stderr
                if mutated:
                    if simulation.returncode == 0 or "Assertion failed" not in output or suffix not in output:
                        raise RuntimeError(f"{top} mutation did not trigger {suffix}:\n{output[-2000:]}")
                elif simulation.returncode or "Verilog $finish" not in output:
                    raise RuntimeError(f"{top} valid simulation failed:\n{output[-2000:]}")
            print(f"{top}: valid run passed; {suffix} mutation detected")


if __name__ == "__main__":
    main()
