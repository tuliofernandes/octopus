#!/usr/bin/env python3
"""Generate candidate metadata from a separately downloaded searx.space snapshot.

This tool never contacts an instance, and never qualifies one for runtime use.
"""

import argparse
from datetime import datetime, timezone
import hashlib
import ipaddress
import json
import math
from pathlib import Path
from urllib.parse import urlsplit


SOURCE_URL = "https://searx.space/data/instances.json"
MAX_INPUT_BYTES = 32 * 1024 * 1024


def mapping(value):
    return value if isinstance(value, dict) else {}


def number(value):
    return value if isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value) else 0


def public_origin(value):
    if not isinstance(value, str) or len(value) > 2048 or any(ord(char) <= 32 or ord(char) >= 127 for char in value):
        return None
    try:
        parsed = urlsplit(value)
        host = parsed.hostname
        if (parsed.scheme != "https" or not host or parsed.username is not None or
                parsed.password is not None or parsed.port not in (None, 443) or
                parsed.query or parsed.fragment or parsed.path not in ("", "/") or
                host.endswith((".onion", ".local", ".localhost", ".internal")) or
                "." not in host):
            return None
        try:
            ipaddress.ip_address(host)
            return None
        except ValueError:
            pass
        if any(not label or len(label) > 63 or label.startswith("-") or
               label.endswith("-") or not all(char.isalnum() or char == "-" for char in label)
               for label in host.split(".")):
            return None
        return "https://" + host.lower() + "/"
    except ValueError:
        return None


def select(data, limit):
    if not isinstance(data, dict) or not isinstance(data.get("instances"), dict):
        raise ValueError("Expected an instances object from searx.space")
    candidates = []
    for url, raw in data["instances"].items():
        row = mapping(raw)
        origin = public_origin(url)
        http = mapping(row.get("http"))
        if (not origin or row.get("main") is not True or row.get("network_type") != "normal" or
                http.get("status_code") != 200 or http.get("error")):
            continue
        timing = mapping(mapping(row.get("timing")).get("search"))
        success = timing.get("success_percentage")
        if (not isinstance(success, (int, float)) or isinstance(success, bool) or
                not math.isfinite(success)):
            success = None
        uptime = mapping(row.get("uptime"))
        tls = mapping(row.get("tls"))
        record = {
            "origin": origin,
            "operator": None,
            "network_type": row.get("network_type"),
            "version": row.get("version") if isinstance(row.get("version"), str) else None,
            "contact_url": row.get("contact_url") if isinstance(row.get("contact_url"), str) else None,
            "http_status": http.get("status_code"),
            "tls_grade": tls.get("grade") if isinstance(tls.get("grade"), str) else None,
            "uptime": {name: value for name, value in uptime.items()
                       if name in ("uptimeDay", "uptimeWeek", "uptimeMonth", "uptimeYear")
                       and isinstance(value, (int, float)) and not isinstance(value, bool)
                       and math.isfinite(value)},
            "directory_search_success_percentage": success,
            "alternative_origins": sorted({normalized for alias in mapping(row.get("alternativeUrls"))
                                            if (normalized := public_origin(alias))}),
            "qualification": {"status": "candidate", "checked_at": None,
                              "note": "Directory metadata only; JSON API and capabilities not verified."},
        }
        candidates.append(record)
    candidates.sort(key=lambda row: (-number(row["directory_search_success_percentage"]),
                                    -number(row["uptime"].get("uptimeMonth")), row["origin"]))
    selected = []
    seen = set()
    contacts = set()
    for row in candidates:
        origins = {row["origin"], *row["alternative_origins"]}
        contact = row["contact_url"]
        if seen.intersection(origins) or contact and contact in contacts:
            continue
        selected.append(row)
        seen.update(origins)
        if contact:
            contacts.add(contact)
        if len(selected) == limit:
            break
    return selected


def retain_qualification(rows, previous):
    """Keep dated observations for retained origins; refresh never approves new ones."""
    existing = {row.get("origin"): row.get("qualification")
                for row in previous.get("instances", []) if isinstance(row, dict)}
    for row in rows:
        qualification = existing.get(row["origin"])
        if isinstance(qualification, dict) and qualification.get("status") in ("candidate", "qualified", "rejected"):
            row["qualification"] = qualification


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True, help="Already downloaded official instances.json")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--limit", type=int, default=20, choices=range(1, 101))
    parser.add_argument("--collected-at", help="UTC collection time (ISO 8601), defaults to now")
    parser.add_argument("--reset-qualification", action="store_true",
                        help="Explicitly discard previous dated observations in the output file")
    args = parser.parse_args()
    try:
        with args.input.open("rb") as stream:
            raw = stream.read(MAX_INPUT_BYTES + 1)
        if len(raw) > MAX_INPUT_BYTES:
            raise ValueError("Directory exceeds 32 MiB input limit")
        data = json.loads(raw)
        instances = select(data, args.limit)
        if args.output.exists() and not args.reset_qualification:
            with args.output.open("rb") as stream:
                previous_raw = stream.read(MAX_INPUT_BYTES + 1)
            if len(previous_raw) > MAX_INPUT_BYTES:
                raise ValueError("Previous snapshot exceeds 32 MiB input limit")
            previous = json.loads(previous_raw)
            if not isinstance(previous, dict) or not isinstance(previous.get("instances"), list):
                raise ValueError("Previous snapshot is malformed; use --reset-qualification to replace it")
            retain_qualification(instances, previous)
        collected_at = args.collected_at or datetime.now(timezone.utc).isoformat().replace("+00:00", "Z")
        parsed_time = datetime.fromisoformat(collected_at.replace("Z", "+00:00"))
        if parsed_time.tzinfo is None or parsed_time.utcoffset().total_seconds() != 0:
            raise ValueError("Collection timestamp must include UTC timezone")
        result = {
            "schema_version": 1, "generated_at": collected_at, "source_url": SOURCE_URL,
            "source_sha256": hashlib.sha256(raw).hexdigest(),
            "directory_timestamp": mapping(data.get("metadata")).get("timestamp"),
            "selection": "Primary public HTTPS origins with directory HTTP 200; ranked by directory search success and monthly uptime. Known alternative URLs and identical published contact URLs are deduplicated. Distinct origins do not establish independent operators or quotas. No API qualification is implied.",
            "instances": instances,
        }
        args.output.write_text(json.dumps(result, indent=2, ensure_ascii=False, allow_nan=False) + "\n")
        print(f"Wrote {len(result['instances'])} origins; prior observations retained unless reset; none automatically qualified.")
    except (OSError, ValueError, TypeError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
