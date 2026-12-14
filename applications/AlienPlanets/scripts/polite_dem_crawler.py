#!/usr/bin/env python3
"""
Polite, single-connection, token-bucket rate-limited DEM catalog probe and downloader
for applications/AlienPlanets.

Designed to gather planetary and Earth elevation datasets slowly without sending
concurrent burst traffic to NASA PDS, USGS Astropedia, NOAA, or academic mirrors.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import random
import sys
import time
from dataclasses import asdict, dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Optional

import httpx


SCRIPT_DIR = Path(__file__).resolve().parent
ALIEN_ROOT = SCRIPT_DIR.parent
DEFAULT_MANIFEST_PATH = ALIEN_ROOT / "notes" / "catalog_probe_manifest.json"
DEFAULT_DATA_DIR = ALIEN_ROOT / "data" / "raw"
USER_AGENT = "DiamondDogs-AlienPlanets-PoliteDEMCrawler/1.0 (+single-conn; research)"

TIFF_MAGIC_HEADERS = (
    b"II*\x00",  # Little-endian classic TIFF
    b"MM\x00*",  # Big-endian classic TIFF
    b"II+\x00",  # Little-endian BigTIFF
    b"MM\x00+",  # Big-endian BigTIFF
)


@dataclass(frozen=True)
class DatasetEntry:
    """Metadata describing one planetary or terrestrial DEM dataset source."""

    id: str
    body: str
    name: str
    tier: str
    protocol: str
    url: str
    resolution: str
    approx_size_gb: float
    format_type: str
    notes: str


CATALOG: list[DatasetEntry] = [
    DatasetEntry(
        id="moon_lola_npole_30m",
        body="Moon",
        name="LRO LOLA North Polar DEM (30 m, >75N)",
        tier="planetary-compact",
        protocol="http",
        url="https://asc-astropedia.s3.us-west-2.amazonaws.com/Moon/LRO/LOLA/ancillary/LRO_LOLA_DEM_NPole75_30m.tif",
        resolution="30 m/px (>75N Polar)",
        approx_size_gb=1.95,
        format_type="GeoTIFF",
        notes="Airless silicate cratered world polar corpus on USGS asc-astropedia S3.",
    ),
    DatasetEntry(
        id="moon_lroc_nac_4m_sample",
        body="Moon",
        name="LROC NAC South Polar DTM (4 m, 89S210E)",
        tier="planetary-compact",
        protocol="http",
        url="https://asc-astropedia.s3.us-west-2.amazonaws.com/Moon/LRO/MOON_LRO_NAC_DEM_89S210E_4mp.tif",
        resolution="4 m/px (Targeted Site)",
        approx_size_gb=0.31,
        format_type="GeoTIFF",
        notes="Meter-scale lunar regolith, simple craters, and boulders on asc-astropedia S3.",
    ),
    DatasetEntry(
        id="moon_kaguya_tc_stac_sample",
        body="Moon",
        name="Kaguya TC USGS v2 DTM (STAC Equirectangular Sample)",
        tier="planetary-global",
        protocol="http",
        url="https://astrogeo-ard.s3-us-west-2.amazonaws.com/moon/kaguya/terrain_camera/usgs_dtms_v2/TC2W2B0_01_07463S510E3340__TC1W2B0_01_07463S505E3340/TC2W2B0_01_07463S510E3340__TC1W2B0_01_07463S505E3340-DEM.tif",
        resolution="~7-10 m/px (STAC Tile)",
        approx_size_gb=0.01,
        format_type="GeoTIFF",
        notes="Sample from stac.astrogeology.usgs.gov kaguya_terrain_camera_usgs_dtms_v2_equi (118,379 items on astrogeo-ard S3).",
    ),
    DatasetEntry(
        id="mars_mro_ctx_stac_sample",
        body="Mars",
        name="MRO CTX Controlled USGS DTM (STAC Sample)",
        tier="planetary-compact",
        protocol="http",
        url="https://astrogeo-ard.s3-us-west-2.amazonaws.com/mars/mro/ctx/controlled/usgs/T01_000893_1847_XN_04N191W__N09_065929_1853_XN_05N191W/T01_000893_1847_XN_04N191W__N09_065929_1853_XN_05N191W-DEM-geoid-adj.tif",
        resolution="~18-20 m/px (STAC Tile)",
        approx_size_gb=0.01,
        format_type="GeoTIFF",
        notes="Sample from stac.astrogeology.usgs.gov mro_ctx_controlled_usgs_dtms (44,628 geoid-adjusted DTMs on astrogeo-ard S3).",
    ),
    DatasetEntry(
        id="ceres_dawn_hamo_60ppd",
        body="Ceres",
        name="Dawn FC HAMO Global DTM (60 ppd)",
        tier="planetary-compact",
        protocol="http",
        url="https://asc-astropedia.s3.us-west-2.amazonaws.com/Ceres/Dawn/DLR/FramingCamera/Ceres_Dawn_FC_HAMO_DTM_DLR_Global_60ppd_Oct2016.tif",
        resolution="~135 m/px (Global)",
        approx_size_gb=0.47,
        format_type="GeoTIFF",
        notes="Low-gravity dwarf planet with Ahuna Mons cryovolcanic dome and relaxed craters.",
    ),
    DatasetEntry(
        id="enceladus_cassini_200m",
        body="Enceladus",
        name="Cassini Global Stereo+Shape-from-Shading DEM (200 m, Schenk 2024)",
        tier="planetary-compact",
        protocol="http",
        url="https://asc-astropedia.s3.us-west-2.amazonaws.com/Enceladus/Cassini/Enceladus_Cassini_DEM_global_200m_schenk2024.tif",
        resolution="200 m/px (Global)",
        approx_size_gb=0.13,
        format_type="GeoTIFF",
        notes="Cryogenic icy moon global DEM (tiger stripes, tectonic sulci, ice shell relaxation).",
    ),
    DatasetEntry(
        id="europa_galileo_stac_sample",
        body="Europa",
        name="Galileo Controlled DTM (Yelland Ridges Sample)",
        tier="planetary-compact",
        protocol="http",
        url="https://astrogeo-ard.s3-us-west-2.amazonaws.com/jupiter/europa/galileo_voyager/usgs_controlled_dtms/Yelland_Ridges/Yelland_Ridges.tif",
        resolution="~20-200 m/px (STAC Patch)",
        approx_size_gb=0.001,
        format_type="GeoTIFF",
        notes="Sample (54 KB) from stac.astrogeology.usgs.gov galileo_usgs_photogrammetrically_controlled_dtms (5 Europa patches).",
    ),
    DatasetEntry(
        id="venus_magellan_4641m_v2",
        body="Venus",
        name="Magellan Global Gapfilled Topography v2",
        tier="planetary-compact",
        protocol="http",
        url="https://asc-astropedia.s3.us-west-2.amazonaws.com/Venus/Magellan/RadarProperties/Ancillary/Venus_Magellan_Topography_Global_4641m_gapfilled_v02.tif",
        resolution="~4.6 km/px (Global)",
        approx_size_gb=0.07,
        format_type="GeoTIFF",
        notes="Global Venus macro topography baseline on USGS asc-astropedia S3.",
    ),
    DatasetEntry(
        id="pluto_newhorizons_300m_cub",
        body="Pluto",
        name="New Horizons Global DEM (300 m, 32-bit ISIS3 Cube)",
        tier="planetary-compact",
        protocol="http",
        url="https://asc-astropedia.s3.us-west-2.amazonaws.com/Pluto/NewHorizons/ancillary/Pluto_NewHorizons_Global_DEM_300m_Jul2017_32bit.cub",
        resolution="300 m/px (Encounter Hemisphere)",
        approx_size_gb=1.24,
        format_type="ISIS3 Cube",
        notes="Exotic cryogenic world: Tartarus Dorsa methane-ice blades & Sputnik Planitia.",
    ),
    DatasetEntry(
        id="charon_newhorizons_300m_cub",
        body="Charon",
        name="New Horizons Global DEM (300 m, 32-bit ISIS3 Cube)",
        tier="planetary-compact",
        protocol="http",
        url="https://asc-astropedia.s3.us-west-2.amazonaws.com/Charon/NewHorizons/ancillary/Charon_NewHorizons_Global_DEM_300m_Jul2017_32bit.cub",
        resolution="300 m/px (Encounter Hemisphere)",
        approx_size_gb=0.33,
        format_type="ISIS3 Cube",
        notes="Icy tectonic canyon world (Serenity Chasma, Vulcan Planitia).",
    ),
    DatasetEntry(
        id="earth_copernicus_glo90_list",
        body="Earth",
        name="Copernicus DEM GLO-90 AWS Tile Index",
        tier="earth-s3-index",
        protocol="http",
        url="https://copernicus-dem-90m.s3.eu-central-1.amazonaws.com/tileList.txt",
        resolution="90 m/px (tile index)",
        approx_size_gb=8.5,
        format_type="S3 COG Archive",
        notes="AWS Open Data public mirror (s3://copernicus-dem-90m, --no-sign-request).",
    ),
    DatasetEntry(
        id="earth_copernicus_glo30_list",
        body="Earth",
        name="Copernicus DEM GLO-30 AWS Tile Index",
        tier="earth-s3-index",
        protocol="http",
        url="https://copernicus-dem-30m.s3.eu-central-1.amazonaws.com/tileList.txt",
        resolution="30 m/px (tile index)",
        approx_size_gb=33.0,
        format_type="S3 COG Archive",
        notes="AWS Open Data public mirror (s3://copernicus-dem-30m, ~26,450 tiles).",
    ),
    DatasetEntry(
        id="earth_etopo2022_60s_bed",
        body="Earth",
        name="NOAA ETOPO 2022 60-ArcSec Bedrock Relief",
        tier="earth-bathymetry",
        protocol="http",
        url="https://www.ngdc.noaa.gov/mgg/global/relief/ETOPO2022/data/60s/60s_bed_elev_gtif/ETOPO_2022_v1_60s_N90W180_bed.tif",
        resolution="~1.8 km/px (Global)",
        approx_size_gb=0.48,
        format_type="GeoTIFF",
        notes="Global land+ocean bathymetry macro reference.",
    ),
    DatasetEntry(
        id="earth_usgs_3dep_s3",
        body="Earth",
        name="USGS 3DEP 1m / 10m LiDAR Archive",
        tier="earth-lidar-s3",
        protocol="s3",
        url="s3://prd-tnm/StagedProducts/Elevation/",
        resolution="1 m - 10 m/px (CONUS)",
        approx_size_gb=1200.0,
        format_type="S3 GeoTIFF / COG",
        notes="Access via AWS CLI --no-sign-request; select stratified biome tiles only.",
    ),
]


class TokenBucketLimiter:
    """Simple synchronous token bucket capping download throughput in bytes/sec."""

    def __init__(self, max_bytes_per_sec: float) -> None:
        self.rate = max(1024.0, float(max_bytes_per_sec))
        self.capacity = self.rate
        self.tokens = self.capacity
        self.last_time = time.monotonic()

    def consume(self, n_bytes: int) -> None:
        now = time.monotonic()
        elapsed = max(0.0, now - self.last_time)
        self.last_time = now
        self.tokens = min(self.capacity, self.tokens + elapsed * self.rate)
        if n_bytes > self.tokens:
            wait_sec = (n_bytes - self.tokens) / self.rate
            time.sleep(wait_sec)
            self.tokens = 0.0
            self.last_time = time.monotonic()
        else:
            self.tokens -= n_bytes


def build_polite_client(timeout_sec: float = 30.0) -> httpx.Client:
    """Create a strictly single-connection HTTPX client with custom research User-Agent."""
    limits = httpx.Limits(max_connections=1, max_keepalive_connections=1)
    return httpx.Client(
        headers={"User-Agent": USER_AGENT},
        limits=limits,
        follow_redirects=True,
        timeout=timeout_sec,
    )


def select_entries(tier: Optional[str], ids: Optional[list[str]]) -> list[DatasetEntry]:
    entries = CATALOG
    if tier and tier != "all":
        entries = [e for e in entries if e.tier == tier]
    if ids:
        wanted = set(ids)
        entries = [e for e in entries if e.id in wanted]
    return entries


def cmd_list(args: argparse.Namespace) -> int:
    entries = select_entries(args.tier, args.ids)
    header = f"{'ID':28s} | {'Body':8s} | {'Tier':18s} | {'Res':24s} | {'Size (GB)':9s} | {'Format'}"
    print(header)
    print("-" * len(header))
    total_gb = 0.0
    for e in entries:
        total_gb += e.approx_size_gb
        print(
            f"{e.id:28s} | {e.body:8s} | {e.tier:18s} | {e.resolution:24s} | {e.approx_size_gb:9.2f} | {e.format_type}"
        )
    print("-" * len(header))
    print(f"Total entries shown: {len(entries)} | Combined estimated raw size: {total_gb:.2f} GB")
    return 0


def inspect_magic(prefix: bytes, format_type: str) -> str:
    if any(prefix.startswith(m) for m in TIFF_MAGIC_HEADERS):
        return "valid_tiff_magic"
    if prefix.startswith(b"Object ="):
        return "valid_isis3_cub_magic"
    if "tile index" in format_type.lower() or format_type.lower().startswith("s3"):
        text_preview = prefix.decode("utf-8", errors="ignore").strip()
        if text_preview:
            return "valid_text_index"
    return f"unrecognized_prefix:{prefix[:8].hex()}"


def probe_one_entry(client: httpx.Client, entry: DatasetEntry) -> dict:
    """Run a polite HEAD + 1024-byte Range probe against one HTTP endpoint."""
    record = asdict(entry)
    record["probed_at_utc"] = datetime.now(timezone.utc).isoformat()

    if entry.protocol != "http":
        record["status"] = "skipped_non_http"
        record["http_status"] = None
        record["content_length_bytes"] = None
        record["accept_ranges"] = None
        record["magic_check"] = "s3_cli_required"
        return record

    head_status = None
    content_length = None
    accept_ranges = None
    etag = None
    last_modified = None

    try:
        head_resp = client.head(entry.url)
        head_status = head_resp.status_code
        if "content-length" in head_resp.headers:
            content_length = int(head_resp.headers["content-length"])
        accept_ranges = head_resp.headers.get("accept-ranges")
        etag = head_resp.headers.get("etag")
        last_modified = head_resp.headers.get("last-modified")
    except Exception as exc:
        record["head_error"] = str(exc)

    range_status = None
    magic_check = "not_checked"
    try:
        r_resp = client.get(entry.url, headers={"Range": "bytes=0-1023"})
        range_status = r_resp.status_code
        if range_status in (200, 206):
            magic_check = inspect_magic(r_resp.content[:64], entry.format_type)
            if content_length is None and "content-range" in r_resp.headers:
                # Format: bytes 0-1023/12345678
                cr = r_resp.headers["content-range"]
                if "/" in cr:
                    total_part = cr.split("/")[-1]
                    if total_part.isdigit():
                        content_length = int(total_part)
            if accept_ranges is None:
                accept_ranges = r_resp.headers.get("accept-ranges")
            if etag is None:
                etag = r_resp.headers.get("etag")
    except Exception as exc:
        record["range_error"] = str(exc)

    ok = range_status in (200, 206) and (
        magic_check.startswith("valid_") or head_status == 200
    )
    record.update(
        {
            "status": "ok" if ok else "probe_failed",
            "head_status": head_status,
            "range_status": range_status,
            "content_length_bytes": content_length,
            "content_length_gib": round(content_length / (1024**3), 4) if content_length else None,
            "accept_ranges": accept_ranges,
            "etag": etag,
            "last_modified": last_modified,
            "magic_check": magic_check,
        }
    )
    return record


def cmd_verify_headers(args: argparse.Namespace) -> int:
    entries = select_entries(args.tier, args.ids)
    if not entries:
        print("No matching catalog entries found.", file=sys.stderr)
        return 1

    out_path = Path(args.output)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    results = []
    ok_count = 0

    with build_polite_client(timeout_sec=args.timeout_sec) as client:
        for idx, entry in enumerate(entries):
            if idx > 0:
                delay = args.delay_sec + random.uniform(0.0, args.jitter_sec)
                time.sleep(delay)
            rec = probe_one_entry(client, entry)
            results.append(rec)
            size_str = f"{rec['content_length_gib']} GiB" if rec.get("content_length_gib") else "unknown"
            print(
                f"[{rec['status']:16s}] {entry.id:28s} | HTTP head={rec.get('head_status')} "
                f"range={rec.get('range_status')} | size={size_str} | {rec.get('magic_check')}"
            )
            if rec["status"] in ("ok", "skipped_non_http"):
                ok_count += 1

    payload = {
        "generated_at_utc": datetime.now(timezone.utc).isoformat(),
        "tier_filter": args.tier,
        "delay_sec": args.delay_sec,
        "jitter_sec": args.jitter_sec,
        "entries": results,
    }
    out_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    print(f"\nSaved probe manifest to {out_path} ({ok_count}/{len(results)} OK/skipped).")
    return 0 if ok_count == len(results) else 1


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def polite_download_entry(
    client: httpx.Client,
    entry: DatasetEntry,
    dest_dir: Path,
    limiter: TokenBucketLimiter,
    max_retries: int = 5,
) -> Path:
    """Download one HTTP file sequentially with .part Range resume and Retry-After handling."""
    if entry.protocol != "http":
        raise RuntimeError(f"{entry.id} uses protocol={entry.protocol}; use AWS CLI --no-sign-request.")

    filename = entry.url.rstrip("/").split("/")[-1]
    dest = dest_dir / filename
    part = dest_dir / f"{filename}.part"
    dest_dir.mkdir(parents=True, exist_ok=True)

    for attempt in range(1, max_retries + 1):
        existing_bytes = part.stat().st_size if part.exists() else 0
        req_headers = {"Range": f"bytes={existing_bytes}-"} if existing_bytes > 0 else {}
        try:
            with client.stream("GET", entry.url, headers=req_headers) as resp:
                if resp.status_code in (429, 503):
                    retry_after = int(resp.headers.get("Retry-After", 30 * attempt))
                    print(f"  Server requested backoff ({resp.status_code}); sleeping {retry_after}s...")
                    time.sleep(retry_after)
                    continue
                if resp.status_code == 416 and existing_bytes > 0:
                    part.replace(dest)
                    return dest
                if resp.status_code not in (200, 206):
                    raise RuntimeError(f"Unexpected HTTP {resp.status_code} for {entry.url}")

                mode = "ab" if (existing_bytes > 0 and resp.status_code == 206) else "wb"
                with part.open(mode) as f:
                    for chunk in resp.iter_bytes(chunk_size=128 * 1024):
                        if not chunk:
                            continue
                        limiter.consume(len(chunk))
                        f.write(chunk)
            part.replace(dest)
            return dest
        except Exception as exc:
            wait_sec = min(180.0, 15.0 * (2 ** (attempt - 1)))
            print(f"  Attempt {attempt}/{max_retries} failed ({exc}); sleeping {wait_sec:.0f}s...")
            time.sleep(wait_sec)

    raise RuntimeError(f"Exhausted {max_retries} attempts downloading {entry.id}")


def cmd_download(args: argparse.Namespace) -> int:
    entries = select_entries(args.tier, args.ids)
    if not entries:
        print("No matching catalog entries found.", file=sys.stderr)
        return 1
    if not args.confirm_download:
        print(
            "Refusing bulk download without --confirm-download. Run 'list' or 'verify-headers' first, "
            "or pass --confirm-download --ids <dataset_id>.",
            file=sys.stderr,
        )
        return 2

    dest_dir = Path(args.output_dir)
    limiter = TokenBucketLimiter(max_bytes_per_sec=args.max_mbps * 1024 * 1024)
    receipts = []

    with build_polite_client(timeout_sec=120.0) as client:
        for idx, entry in enumerate(entries):
            if idx > 0:
                delay = args.delay_sec + random.uniform(0.0, args.jitter_sec)
                time.sleep(delay)
            print(f"Downloading {entry.id} -> {dest_dir} (cap {args.max_mbps:.2f} MB/s)...")
            path = polite_download_entry(client, entry, dest_dir, limiter)
            digest = sha256_file(path)
            size_mb = path.stat().st_size / (1024 * 1024)
            print(f"  [DONE] {path.name} ({size_mb:.2f} MB, sha256={digest[:16]}...)")
            receipts.append({"id": entry.id, "path": str(path), "sha256": digest, "bytes": path.stat().st_size})

    receipt_path = dest_dir / "download_receipts.json"
    receipt_path.write_text(json.dumps(receipts, indent=2) + "\n", encoding="utf-8")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Polite single-connection DEM catalog probe and resumable downloader for AlienPlanets."
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_list = sub.add_parser("list", help="List registered DEM datasets, resolutions, and disk estimates.")
    p_list.add_argument("--tier", default="all", help="Filter by tier name (or 'all').")
    p_list.add_argument("--ids", nargs="*", help="Filter by specific dataset IDs.")
    p_list.set_defaults(func=cmd_list)

    p_verify = sub.add_parser(
        "verify-headers",
        help="Politely probe HTTP HEAD and 1 KB Range headers without downloading payloads.",
    )
    p_verify.add_argument("--tier", default="planetary-compact", help="Catalog tier to probe (or 'all').")
    p_verify.add_argument("--ids", nargs="*", help="Specific dataset IDs to probe.")
    p_verify.add_argument("--delay-sec", type=float, default=3.0, help="Base delay between requests (seconds).")
    p_verify.add_argument("--jitter-sec", type=float, default=1.5, help="Max random extra jitter (seconds).")
    p_verify.add_argument("--timeout-sec", type=float, default=30.0, help="Per-request timeout (seconds).")
    p_verify.add_argument("--output", default=str(DEFAULT_MANIFEST_PATH), help="Output JSON manifest path.")
    p_verify.set_defaults(func=cmd_verify_headers)

    p_dl = sub.add_parser(
        "download",
        help="Slowly download selected datasets using single-connection token-bucket throttling and Range resume.",
    )
    p_dl.add_argument("--tier", default="planetary-compact", help="Catalog tier to download.")
    p_dl.add_argument("--ids", nargs="*", help="Specific dataset IDs to download.")
    p_dl.add_argument("--output-dir", default=str(DEFAULT_DATA_DIR), help="Target directory for raw files.")
    p_dl.add_argument("--max-mbps", type=float, default=5.0, help="Bandwidth cap in MB/s (default: 5.0).")
    p_dl.add_argument("--delay-sec", type=float, default=5.0, help="Base inter-file delay (seconds).")
    p_dl.add_argument("--jitter-sec", type=float, default=3.0, help="Max random inter-file jitter (seconds).")
    p_dl.add_argument(
        "--confirm-download",
        action="store_true",
        help="Explicit safeguard required to write multi-GB DEM files to disk.",
    )
    p_dl.set_defaults(func=cmd_download)

    return parser


def main() -> int:
    parser = build_parser()
    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
