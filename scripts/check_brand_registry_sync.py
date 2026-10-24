#!/usr/bin/env python3
"""Validate every generated product surface against config/products.json."""
from __future__ import annotations

import json
import re
from pathlib import Path
from gen_hub_manifest import deployment, validate

ROOT = Path(__file__).resolve().parents[1]
CATALOG = ROOT / "config" / "products.json"
BRAND_INC = ROOT / "core/include/sattari_audio_core/SattariProductCatalog.generated.inc"
MANIFEST = ROOT / "apps/sattari-hub/Sources/SattariHub/Resources/sattari-products.json"
WEB = ROOT / "apps/sattari-web/product-catalog.js"
WEB_DETAILS = ROOT / "apps/sattari-web/plugins-data.js"
CI = ROOT / "config/ci-matrix.generated.json"

BRAND_ENTRY = re.compile(
    r'\{\s*"([^"]+)",\s*"([^"]+)",\s*"([^"]+)",\s*(k\w+)\s*\},'
)
ACCENTS = {
    "mint": "kAccent",
    "violet": "kAccentViolet",
    "amber": "kAccentAmber",
    "blue": "kAccentBlue",
}
FORMATS = re.compile(r"^\s*FORMATS\s+([A-Za-z0-9_ ]+)\s*$", re.MULTILINE)
WEB_DETAIL_ID = re.compile(r'(?:\bid\b|"id")\s*:\s*"([^"]+)"')


def main() -> int:
    catalog = json.loads(CATALOG.read_text())
    products = catalog["products"]
    by_id = {p["id"]: p for p in products}
    errors: list[str] = []

    try:
        validate(catalog)
    except ValueError as exc:
        errors.append(str(exc))

    generated_brand = {
        pid: {"name": name, "category": category, "accent": accent}
        for pid, name, category, accent in BRAND_ENTRY.findall(BRAND_INC.read_text())
    }
    if set(generated_brand) != set(by_id):
        errors.append("generated C++ branding ids differ from catalog")
    for pid in set(generated_brand) & set(by_id):
        expected = by_id[pid]
        actual = generated_brand[pid]
        if actual != {
            "name": expected["name"],
            "category": expected["category"],
            "accent": ACCENTS[expected["accent"]],
        }:
            errors.append(f"{pid}: generated C++ branding drift")

    manifest = json.loads(MANIFEST.read_text())
    manifest_by_id = {p["id"]: p for p in manifest["products"]}
    expected_hub_ids = {
        p["id"] for p in products if p["lifecycle"] != "excluded"
    }
    if set(manifest_by_id) != expected_hub_ids:
        errors.append("Hub ids differ from non-excluded catalog ids")
    for pid in set(manifest_by_id) & expected_hub_ids:
        source = by_id[pid]
        built = manifest_by_id[pid]
        for key in ("name", "category", "lifecycle", "shippingProfile", "suite", "suiteRole", "portfolioStatus", "collections"):
            if built.get(key) != source.get(key):
                errors.append(f"{pid}: Hub {key} drift")
        _, _, expected_bundles = deployment(source)
        expected_formats = [bundle["kind"] for bundle in expected_bundles]
        if built.get("bundles") != expected_bundles:
            errors.append(f"{pid}: Hub deployment paths drift")
        actual_formats = [bundle.get("kind") for bundle in built.get("bundles", [])]
        if actual_formats != expected_formats or built.get("formats") != expected_formats:
            errors.append(
                f"{pid}: Hub formats {actual_formats} differ from CMake {expected_formats}"
            )

    # The generated file now carries TWO assignments (catalog + suite), so parse
    # each one by name instead of splitting on the last semicolon in the file.
    web_text = WEB.read_text()

    def web_assignment(name: str):
        match = re.search(rf"window\.{name} = (.*?);\n", web_text, re.S)
        if not match:
            errors.append(f"could not parse {name} from the generated web catalog")
            return None
        try:
            return json.loads(match.group(1))
        except json.JSONDecodeError:
            errors.append(f"{name} in the generated web catalog is not valid JSON")
            return None

    web_data = web_assignment("SATTARI_PRODUCT_CATALOG") or []
    web_suite = web_assignment("SATTARI_SUITE") or []
    if {p["id"] for p in web_data} != set(by_id):
        errors.append("web lifecycle catalog ids differ from product catalog")

    suite_ids = {s["id"] for s in catalog.get("suite", [])}
    if {s["id"] for s in web_suite} != suite_ids:
        errors.append("web suite differs from the catalog suite")
    if web_assignment("SATTARI_COLLECTIONS") != catalog["collections"]:
        errors.append("web collections differ from catalog")
    for entry in web_data:
        if entry["id"] in by_id:
            for key in ("webVisible", "suite", "suiteRole", "portfolioStatus", "collections"):
                if entry.get(key) != by_id[entry["id"]].get(key):
                    errors.append(f"{entry['id']}: web {key} drift")
    orphans = sorted(
        p["id"] for p in products
        if p.get("suite") is None and p["lifecycle"] != "excluded"
    )
    if orphans:
        errors.append(f"plugins belong to no suite product: {orphans}")
    unknown = sorted(
        p["id"] for p in products
        if p.get("suite") is not None and p["suite"] not in suite_ids
    )
    if unknown:
        errors.append(f"plugins reference an unknown suite product: {unknown}")
    for entry in catalog.get("suite", []):
        primaries = [p["id"] for p in products
                     if p.get("suite") == entry["id"] and p.get("suiteRole") == "primary"]
        if primaries != [entry["primary"]]:
            errors.append(
                f"suite {entry['id']}: primary should be [{entry['primary']}], got {primaries}")
    detailed_ids = set(WEB_DETAIL_ID.findall(WEB_DETAILS.read_text()))
    visible_ids = {p["id"] for p in products if p["webVisible"]}
    detail_page_ids = visible_ids - {"modular", "modular-instrument"}
    if detailed_ids & detail_page_ids != detail_page_ids:
        errors.append(
            "website detail data missing visible ids: "
            + str(sorted(detail_page_ids - detailed_ids))
        )

    ci = json.loads(CI.read_text())["include"]
    expected_ci = {p["id"] for p in products if "ci" in p}
    if {p["plugin"] for p in ci} != expected_ci:
        errors.append("generated CI matrix differs from catalog ci entries")
    if "stemdeck" in {p["plugin"] for p in ci}:
        errors.append("StemDeck entered the non-StemDeck CI matrix")

    if errors:
        print("product catalog sync FAILED:")
        for error in errors:
            print("  -", error)
        return 1

    print(
        "product catalog sync ok: "
        f"catalog={len(products)} hub={len(manifest_by_id)} "
        f"web={sum(bool(p['webVisible']) for p in products)} ci={len(ci)}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
