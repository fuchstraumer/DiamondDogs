"""Checks the GPU FFT self-test files against numpy.

Usage: python fft_check.py <folder written by PlanetErosionPatch --fft-selftest>

Each file is float32 of shape (N, 2N): complex64 values of shape (N, N), real and imaginary interleaved.
Forward error: max |fwd - fft2(in)| / max |fft2(in)|.
Roundtrip error: max |roundtrip - in| / max |in|.
"""

import sys
from pathlib import Path

import numpy as np

SIZES = (256, 512, 1024)
CASES = ("random", "real")
FORWARD_LIMIT = 1.0e-5
ROUNDTRIP_LIMIT = 1.0e-5


def load_complex(path: Path, size: int) -> np.ndarray:
    raw = np.load(path)

    if raw.dtype != np.float32 or raw.shape != (size, 2 * size):
        raise ValueError(f"{path}: expected float32 {(size, 2 * size)}, got {raw.dtype} {raw.shape}")

    return np.ascontiguousarray(raw).view(np.complex64).reshape(size, size)


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2

    folder = Path(sys.argv[1])
    failed = False
    print(f"{'case':<8}{'size':>6}{'fwd rel err':>14}{'roundtrip err':>16}  result")

    for case in CASES:
        for size in SIZES:
            stem = f"{case}_{size}"
            source = load_complex(folder / f"{stem}_in.npy", size)
            forward = load_complex(folder / f"{stem}_fwd.npy", size)
            roundtrip = load_complex(folder / f"{stem}_roundtrip.npy", size)

            reference = np.fft.fft2(source.astype(np.complex128))
            forward_error = np.max(np.abs(forward - reference)) / np.max(np.abs(reference))
            roundtrip_error = np.max(np.abs(roundtrip - source)) / np.max(np.abs(source))
            finite = np.isfinite(forward).all() and np.isfinite(roundtrip).all()
            passed = finite and forward_error < FORWARD_LIMIT and roundtrip_error < ROUNDTRIP_LIMIT
            failed = failed or not passed
            print(f"{case:<8}{size:>6}{forward_error:>14.3e}{roundtrip_error:>16.3e}  {'PASS' if passed else 'FAIL'}")

    print("FFT check:", "FAIL" if failed else "PASS")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
