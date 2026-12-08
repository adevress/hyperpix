#!/usr/bin/env python3
"""Validates hyperpix metadata extraction against the reference `exiftool`.

Runs the `hyperpix_metadata_dump` helper on every picture of the test data
directory and compares the JSON it prints with what `exiftool -j -G1 -n`
reports. The test is a no-op when exiftool is not installed, so the normal
build stays free of a Perl/ExifTool dependency.

Usage: test_metadata_exiftool.py <metadata_dump_binary> <test_data_dir>
"""

from __future__ import annotations

import json
import shutil
import subprocess
import sys
from datetime import datetime
from pathlib import Path

PICTURE_SUFFIXES = {".jpg", ".jpeg", ".heic", ".heif", ".png", ".tif", ".tiff", ".webp"}


def exiftool_available() -> bool:
    return shutil.which("exiftool") is not None


def lookup(info: dict, *names: str):
    """Returns the first value whose key is exactly `name` or ends with `:name`."""
    for name in names:
        if name in info:
            return info[name]
        for key, value in info.items():
            if key.endswith(":" + name):
                return value
    return None


def parse_seconds(fraction: str) -> float | None:
    """Parses exiftool's "1/1600" exposure string into seconds."""
    try:
        if "/" in fraction:
            numerator, denominator = fraction.split("/", 1)
            return float(numerator) / float(denominator)
        return float(fraction)
    except (TypeError, ValueError):
        return None


def parse_wall_time(text: str) -> datetime | None:
    try:
        return datetime.strptime(text, "%Y:%m:%d %H:%M:%S")
    except (TypeError, ValueError):
        return None


def parse_gps_time(text: str | None) -> datetime | None:
    if text is None:
        return None
    try:
        return datetime.strptime(text.replace("Z", ""), "%Y:%m:%d %H:%M:%S.%f")
    except (TypeError, ValueError):
        try:
            return datetime.strptime(text.replace("Z", ""), "%Y:%m:%d %H:%M:%S")
        except (TypeError, ValueError):
            return None


def derived_offset(info: dict) -> str | None:
    """Reproduces the GPS-derived zone: local capture time minus GPS UTC."""
    local = parse_wall_time(lookup(info, "DateTimeOriginal"))
    gps = parse_gps_time(lookup(info, "GPSDateTime"))
    if local is None or gps is None:
        return None
    seconds = round((local - gps).total_seconds() / 900.0) * 900
    if abs(seconds) > 14 * 3600:
        return None
    sign = "-" if seconds < 0 else "+"
    magnitude = abs(seconds)
    return f"{sign}{magnitude // 3600:02d}:{magnitude % 3600 // 60:02d}"


def close_enough(actual: float, expected: float, tolerance: float = 1e-6) -> bool:
    """Absolute tolerance, used for coordinates exiftool reports verbatim."""
    return abs(actual - expected) <= tolerance + 1e-6 * abs(expected)


def relatively_close(actual: float, expected: float, tolerance: float = 0.01) -> bool:
    """Relative tolerance, used when hyperpix rounds a value exiftool keeps raw."""
    return abs(actual - expected) <= tolerance * abs(expected) + 1e-9


def check(failures: list[str], name: str, actual, expected) -> None:
    if actual != expected:
        failures.append(f"{name}: hyperpix={actual!r} exiftool={expected!r}")


def compare_picture(dump: dict, info: dict, label: str) -> list[str]:
    failures: list[str] = []

    check(failures, "make", dump["make"], lookup(info, "Make") or "")
    check(failures, "model", dump["model"], lookup(info, "Model") or "")
    check(failures, "width", dump["width"], lookup(info, "ImageWidth", "ExifImageWidth"))
    check(failures, "height", dump["height"], lookup(info, "ImageHeight", "ExifImageHeight"))

    exif_created = lookup(info, "DateTimeOriginal")
    if exif_created is not None:
        expected_created = exif_created.replace(":", "-", 2)
        check(failures, "createdAt", dump["createdAt"], expected_created)

    # The time zone is either an OffsetTime tag or derived from the GPS clock.
    exif_offset = lookup(info, "OffsetTimeOriginal", "OffsetTime")
    expected_offset = exif_offset if exif_offset is not None else derived_offset(info)
    if expected_offset is not None:
        check(failures, "createdOffset", dump["createdOffset"], expected_offset)

    # GPS coordinates, in signed decimal degrees.
    exif_latitude = lookup(info, "GPSLatitude")
    if exif_latitude is not None:
        exif_longitude = lookup(info, "GPSLongitude")
        if not dump["gpsValid"]:
            failures.append("gpsValid: hyperpix=False exiftool=True")
        elif not close_enough(dump["gpsLatitude"], exif_latitude) or not close_enough(
            dump["gpsLongitude"], exif_longitude
        ):
            failures.append(
                f"gps: hyperpix=({dump['gpsLatitude']}, {dump['gpsLongitude']}) "
                f"exiftool=({exif_latitude}, {exif_longitude})"
            )
    elif dump["gpsValid"]:
        failures.append("gpsValid: hyperpix=True exiftool=False")

    # Focus distance: standard SubjectDistance or the Apple range.
    subject = lookup(info, "SubjectDistance")
    apple_range = lookup(info, "FocusDistanceRange")
    if subject is not None:
        if not dump["focusValid"] or not close_enough(dump["focusMin"], subject) or not close_enough(
            dump["focusMax"], subject
        ):
            failures.append(f"focus: hyperpix=({dump['focusMin']}, {dump['focusMax']}) exiftool={subject}")
    elif apple_range is not None:
        values = [float(part) for part in apple_range.split()]
        expected_min, expected_max = min(values), max(values)
        if not dump["focusValid"] or not close_enough(dump["focusMin"], expected_min) or not close_enough(
            dump["focusMax"], expected_max
        ):
            failures.append(
                f"focus: hyperpix=({dump['focusMin']}, {dump['focusMax']}) exiftool=({expected_min}, {expected_max})"
            )
    elif dump["focusValid"]:
        failures.append("focusValid: hyperpix=True exiftool=False")

    # Shutter speed: compare the two representations as seconds. hyperpix
    # rounds the raw rational the way exiftool displays it (1/1600 for
    # 312587/500000000), so a small relative tolerance absorbs the rounding.
    exif_exposure = lookup(info, "ExposureTime")
    if exif_exposure is not None:
        seconds = parse_seconds(dump["shutterSpeed"])
        if seconds is None or not relatively_close(seconds, exif_exposure, tolerance=0.01):
            failures.append(f"shutterSpeed: hyperpix={dump['shutterSpeed']!r} exiftool={exif_exposure}")

    for key, tag in (("fNumber", "FNumber"), ("focalLength", "FocalLength")):
        expected = lookup(info, tag)
        if expected is not None and not relatively_close(dump[key], expected, tolerance=0.01):
            failures.append(f"{key}: hyperpix={dump[key]} exiftool={expected}")

    exif_iso = lookup(info, "ISO")
    if exif_iso is not None:
        check(failures, "iso", dump["iso"], exif_iso)

    return [f"{label}: {failure}" for failure in failures]


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    dump_binary, data_dir = sys.argv[1], Path(sys.argv[2])

    if not exiftool_available():
        print("exiftool not found: skipping the metadata reference comparison")
        return 0

    pictures = sorted(
        path for path in data_dir.iterdir() if path.is_file() and path.suffix.lower() in PICTURE_SUFFIXES
    )
    if not pictures:
        print(f"no reference picture in {data_dir}")
        return 1

    output = subprocess.check_output([dump_binary, *[str(path) for path in pictures]])
    dumps = {}
    for line in output.decode().splitlines():
        if line.strip():
            record = json.loads(line)
            dumps[Path(record["file"]).name] = record

    failures: list[str] = []
    for picture in pictures:
        info = json.loads(subprocess.check_output(["exiftool", "-j", "-G1", "-n", str(picture)]))[0]
        if picture.name not in dumps:
            failures.append(f"{picture.name}: no metadata produced")
            continue
        failures.extend(compare_picture(dumps[picture.name], info, picture.name))

    if failures:
        print(f"{len(failures)} metadata mismatch(es) against exiftool:")
        for failure in failures:
            print(f"  - {failure}")
        return 1
    print(f"metadata matches exiftool for {len(pictures)} picture(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
