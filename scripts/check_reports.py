#!/usr/bin/env python3
"""Check paired JSON/CSV reports. Device and format support can vary by machine."""
import argparse
import csv
import json
import math
from pathlib import Path


def check(file, matrix):
    runs = json.loads(file.read_text(encoding="utf-8"))
    with file.with_suffix(".csv").open(newline="", encoding="utf-8") as stream:
        rows = iter(list(csv.DictReader(stream)))

    def require(ok, message):
        if not ok:
            raise ValueError(f"{file}: {message}")

    require(runs, "empty report")
    if matrix:
        cases = {(r["render"], r["present"], r["width"], r["height"], r["backend"]) for r in runs}
        # cuda-nvlink is absent from matrices recorded before that backend existed.
        backends = {"dmabuf-native", "dmabuf-linear", "dmabuf-buffer", "gbm-dmabuf", "host-visible"}
        backends |= {r["backend"] for r in runs} & {"cuda-nvlink"}
        a, b = runs[0]["render"], runs[0]["present"]
        expected = {(src, dst, w, h, backend)
                    for src, dst in ((a, b), (b, a))
                    for w, h in ((1920, 1080), (2560, 1440), (3840, 2160))
                    for backend in backends}
        require(a != b and len(runs) == len(expected) and cases == expected, "incomplete matrix")
    failures = 0
    for run in runs:
        metrics = run["metrics"]
        if run["error"]:
            failures += 1
        else:
            require(run["frames"] > 0, "zero frames")
            for key in ("end_to_end_ms", "sync_cpu_ms", "completion_interval_ms"):
                require(metrics[key]["count"] == run["frames"], f"incomplete {key}")
            require(("cpu_copy_ms" in metrics) == (run["backend"] == "host-visible"), "unexpected CPU copy")
            require(("present_ms" in metrics) == (run["mode"] == "wayland-fifo"), "unexpected WSI")
            require(("gpu_peer_copy_ms" in metrics) == (run["backend"] == "cuda-nvlink"), "unexpected peer copy")
            if "nvlink_payload_ratio" in metrics:
                require(metrics["nvlink_payload_ratio"]["mean"] >= 0.95, "cuda-nvlink run without NVLink traffic")
            bpp = 8 if run["format"] == "rgba16f" else 4
            rate = run["width"] * run["height"] * bpp * metrics["throughput_fps"]["mean"] / 1e9
            require(math.isclose(rate, metrics["effective_gb_s"]["mean"]), "inconsistent bandwidth")
        for key, stats in (metrics or {"": {}}).items():
            row = next(rows, None)
            require(row and None not in row and row["metric"] == key, f"CSV row {key}")
            for name, value in run.items():
                if name != "metrics":
                    require(str(value) == row[name], f"CSV field {name}")
            if not stats:
                continue
            require(stats["count"] > 0 and all(math.isfinite(v) for v in stats.values()), key)
            quantiles = [stats[k] for k in ("min", "median", "p95", "p99", "max")]
            require(quantiles == sorted(quantiles), f"invalid quantiles for {key}")
            for name, value in stats.items():
                require(float(row[name]) == value, f"CSV metric {key}/{name}")
    require(next(rows, None) is None, "extra CSV rows")
    print(f"{file}: {len(runs)} cases, {failures} recorded failures, consistent JSON/CSV")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="+", type=Path)
    parser.add_argument("--matrix", action="store_true", help="require every backend x 2 directions x 3 sizes")
    args = parser.parse_args()
    for item in args.files:
        check(item, args.matrix)
