#!/usr/bin/env bash
# 生成 CycloneDX 1.5 SBOM（.cdx.json）。
#
# 用法：scripts/sbom.sh <build-dir> <binary> <output.cdx.json>

set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${1:?缺少 build-dir}"
binary="${2:?缺少 binary}"
out="${3:?缺少输出路径}"

info="$(mktemp "${TMPDIR:-/tmp}/pith-build-info-XXXXXX.json")"
trap 'rm -f "$info"' EXIT
"$root/scripts/build_info.sh" "$build_dir" "$info" >/dev/null

mkdir -p "$(dirname "$out")"
python3 - "$info" "$binary" "$out" <<'PY'
import hashlib
import json
import sys
import uuid

info = json.load(open(sys.argv[1], encoding="utf-8"))
binary = sys.argv[2]
out = sys.argv[3]


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


version = info["version"]
arch = info["arch"]
os_name = info["os"]
app_ref = f"pkg:generic/pith@{version}?arch={arch}&os={os_name}"
components = []
refs_by_name = {}


def add(name, version_text, purl, ctype="library"):
    components.append({
        "type": ctype,
        "name": name,
        "version": version_text or "unknown",
        "purl": purl,
        "bom-ref": purl,
    })
    refs_by_name[name] = purl
    return purl


stdexec = info.get("stdexecCommit", "")
if stdexec and stdexec != "unknown":
    add("stdexec", stdexec, f"pkg:github/NVIDIA/stdexec@{stdexec}")
nlohmann = info.get("nlohmannJson", "")
if nlohmann and nlohmann != "unknown":
    add("nlohmann_json", nlohmann, f"pkg:github/nlohmann/json@{nlohmann}")
curl_version = info.get("libcurl", "").replace("libcurl ", "").strip()
if curl_version and curl_version != "unknown":
    add("libcurl", curl_version, f"pkg:github/curl/curl@{curl_version}")

glibc_version = info.get("glibc", "")
if glibc_version and glibc_version != "unknown":
    add("glibc", glibc_version, f"pkg:generic/glibc@{glibc_version}")
libstdcxx = None
if info.get("compilerVersion", ""):
    libstdcxx = add("libstdc++", "static", "pkg:generic/libstdc++@static")

glibc_ref = refs_by_name.get("glibc")
runtime_leaf = [ref for ref in (libstdcxx, glibc_ref) if ref]
dependencies = [{
    "ref": app_ref,
    "dependsOn": list(refs_by_name.values()),
}]
if "libcurl" in refs_by_name:
    dependencies.append({
        "ref": refs_by_name["libcurl"],
        "dependsOn": [ref for ref in (glibc_ref,) if ref],
    })
if libstdcxx:
    dependencies.append({
        "ref": libstdcxx,
        "dependsOn": [ref for ref in (glibc_ref,) if ref],
    })
for name in ("stdexec", "nlohmann_json"):
    if name in refs_by_name:
        dependencies.append({
            "ref": refs_by_name[name],
            "dependsOn": runtime_leaf,
        })

bom = {
    "bomFormat": "CycloneDX",
    "specVersion": "1.5",
    "serialNumber": f"urn:uuid:{uuid.uuid4()}",
    "version": 1,
    "metadata": {
        "timestamp": info.get("builtAt", ""),
        "component": {
            "type": "application",
            "name": "pith",
            "version": version,
            "purl": app_ref,
            "bom-ref": app_ref,
            "hashes": [{"alg": "SHA-256", "content": sha256(binary)}],
        },
        "tools": [{
            "vendor": "pith",
            "name": "scripts/sbom.sh",
            "version": "1",
        }],
        "properties": [
            {"name": "pith:commit", "value": info.get("commit", "")},
            {"name": "pith:compiler", "value": info.get("compilerVersion", "")},
            {"name": "pith:cxxStandard", "value": info.get("cxxStandard", "")},
        ],
    },
    "components": components,
    "dependencies": dependencies,
}

with open(out, "w", encoding="utf-8") as handle:
    json.dump(bom, handle, ensure_ascii=False, indent=2, sort_keys=True)
    handle.write("\n")
print(f"sbom: {out} ({len(components)} components)")
PY
