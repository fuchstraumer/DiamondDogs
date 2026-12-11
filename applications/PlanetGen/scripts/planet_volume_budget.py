"""Crust volume budget report from a planet_regression.py run (the V1 ledger in planet.telemetry).

Reads regression_report.json and prints, for each interval between checkpoints, the net change of each ledger line
(oceanic and continental, 1e6 km^3), the total volumes, and the closure residual. The ledger is cumulative from the
initial crust, so an interval is the difference of two checkpoints.

Usage: planet_volume_budget.py <run dir or regression_report.json>
"""

from __future__ import annotations

import json
import os
import sys

MKM3 = 1.0e6


def load_checkpoints(path: str) -> list[dict]:
    if os.path.isdir(path):
        path = os.path.join(path, "regression_report.json")

    with open(path, "r", encoding="utf-8") as handle:
        report = json.load(handle)

    checkpoints = report["checkpoints"] if isinstance(report, dict) else report
    return [cp for cp in checkpoints if cp["telemetry"].get("StepsObserved", 0) > 0 or cp.get("age", 0) == 0]


def line_net(telemetry: dict, kind: str) -> list[float]:
    added = telemetry[f"Volume{kind}AddedKm3"]
    removed = telemetry[f"Volume{kind}RemovedKm3"]
    return [a - r for a, r in zip(added, removed)]


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 1

    checkpoints = load_checkpoints(sys.argv[1])
    lines = checkpoints[-1]["telemetry"]["VolumeLines"]
    first = checkpoints[0]["telemetry"]
    print(f"initial: ocean {first['InitialOceanVolumeKm3'] / MKM3:.1f}, continent {first['InitialContVolumeKm3'] / MKM3:.1f} (1e6 km^3)")

    zero = [0.0] * len(lines)
    previous = {"Ocean": zero, "Cont": zero}
    previous_age = 0.0

    for cp in checkpoints:
        telemetry = cp["telemetry"]

        if telemetry.get("StepsObserved", 0) == 0:
            continue

        age = float(telemetry["Time"])
        print(f"\n{previous_age:.0f}-{age:.0f} My   (net change, 1e6 km^3)   ocean      continent")

        for kind_index, name in enumerate(lines):
            ocean = line_net(telemetry, "Ocean")[kind_index] - previous["Ocean"][kind_index]
            cont = line_net(telemetry, "Cont")[kind_index] - previous["Cont"][kind_index]

            if abs(ocean) + abs(cont) > 0.0:
                print(f"  {name:<14}{'':24}{ocean / MKM3:>9.2f}  {cont / MKM3:>9.2f}")

        print(f"  totals now{'':28}{telemetry['OceanVolumeKm3'] / MKM3:>9.1f}  {telemetry['ContVolumeKm3'] / MKM3:>9.1f}"
              f"   residual {telemetry['VolumeBudgetResidualKm3']:.3g} km^3   verdict {telemetry['Verdict']}")
        previous = {"Ocean": line_net(telemetry, "Ocean"), "Cont": line_net(telemetry, "Cont")}
        previous_age = age

    return 0


if __name__ == "__main__":
    sys.exit(main())
