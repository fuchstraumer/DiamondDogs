"""usage: planet_old_ocean.py AGES RUN_DIR...  (AGES: comma-separated My, e.g. 200,300,400)

Prints, for each run dir and checkpoint age: ocean > 150 My and > 180 My (% of ocean), and ocean age p95."""
import sys
import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
from planet_healpix_analysis import load_pghp
ages = [int(a) for a in sys.argv[1].split(",")]
for run in sys.argv[2:]:
    parts = []
    for age in ages:
        _, cells = load_pghp(f"{run}/state_{age:04d}.pghp")
        ocean = cells["crust_age_my"][(cells["flags"] & 2) == 0].astype(np.float64)
        parts.append(f"{age}My >150 {100*np.mean(ocean>150):5.2f}% >180 {100*np.mean(ocean>180):5.2f}% p95 {np.quantile(ocean,0.95):6.1f}")
    print(f"{run:16s} " + " | ".join(parts))
