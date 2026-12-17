"""Checks strata.py (the numpy twin) against geo::EvaluateStrata on the samples that StrataGpuTest dumps.

Run StrataGpuTest --dump=<folder> first. Both sides are double, so they must agree to rounding: the datum within
1e-6 m, the noise and the bedding normal within 1e-9, and the layer everywhere except within 1e-6 m of a contact
or a fault plane.
"""

import argparse
import json
import os
import sys

import numpy as np

import strata

DATUM_TOLERANCE_M = 1.0e-6
NOISE_TOLERANCE = 1.0e-9
NORMAL_TOLERANCE = 1.0e-9
EDGE_MARGIN_M = 1.0e-6
NOISE_SCALE = np.float32(0.001)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dump", required=True, help="the folder that StrataGpuTest --dump wrote")
    args = parser.parse_args()

    with open(os.path.join(args.dump, "strata_models.json"), "r", encoding="utf-8") as handle:
        models = [strata.model_from_dict(record) for record in json.load(handle)]

    points = np.fromfile(os.path.join(args.dump, "strata_points.f32"), dtype=np.float32).reshape(-1, 4)
    cpu = np.fromfile(os.path.join(args.dump, "strata_cpu.f64"), dtype=np.float64).reshape(-1, 8)
    model_index = points[:, 3].view(np.uint32)
    failures = 0

    for index, model in enumerate(models):
        rows = model_index == index
        ux = points[rows, 0].astype(np.float64)
        uy = points[rows, 1].astype(np.float64)
        z = points[rows, 2].astype(np.float64)
        result = strata.evaluate(model, ux, uy, z)

        # the same float products as the test's kernel and its CPU side
        noise_x = (points[rows, 0] * NOISE_SCALE).astype(np.float64)
        noise_y = (points[rows, 1] * NOISE_SCALE).astype(np.float64)
        noise = strata.noise(noise_x, noise_y, model.seed)

        reference = cpu[rows]
        away = (result["fault_m"] >= EDGE_MARGIN_M)
        datum_error = np.max(np.abs(result["datum_m"][away] - reference[away, 0]))
        noise_error = np.max(np.abs(noise - reference[:, 3]))
        clear = away & (result["contact_m"] >= EDGE_MARGIN_M)
        mismatches = int(np.count_nonzero(result["layer"][clear] != reference[clear, 2].astype(np.int64)))
        normal_error = np.max(np.abs(result["normal"] - reference[:, 4:7]))
        passed = (datum_error <= DATUM_TOLERANCE_M and noise_error <= NOISE_TOLERANCE and mismatches == 0
                  and normal_error <= NORMAL_TOLERANCE)
        failures += 0 if passed else 1
        print(f"[{'pass' if passed else 'FAIL'}] model {index}: datum within {datum_error:.2e} m, "
              f"noise within {noise_error:.2e}, normal within {normal_error:.2e}, {mismatches} layer mismatches, "
              f"{np.count_nonzero(~clear)} at an edge")

    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
