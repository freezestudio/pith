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
import re
import subprocess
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


def command(args):
    try:
        result = subprocess.run(args, capture_output=True, text=True, timeout=10)
        return result.stdout.strip()
    except Exception:
        return ""


version = info["version"]
arch = info["arch"]
os_name = info["os"]
app_ref = f"pkg:generic/pith@{version}?arch={arch}&os={os_name}"
components = []


def add(name, version_text, purl, ctype="library"):
    ref = purl
    components.append({
        "type": ctype,
        "name": name,
        "version": version_text or "unknown",
        "purl": ref,
    })
    return ref


refs = []
stdexec = info.get("stdexecCommit", "")
if stdexec and stdexec != "unknown":
    refs.append(add("stdexec", stdexec, f"pkg:github/NVIDIA/stdexec@{stdexec}"))
nlohmann = info.get("nlohmannJson", "")
if nlohmann and nlohmann != "unknown":
    refs.append(add("nlohmann_json", nlohmann, f"pkg:github/nlohmann/json@{nlohmann}"))
curl_version = info.get("libcurl", "").replace("libcurl ", "").strip()
if curl_version and curl_version != "unknown":
    refs.append(add("libcurl", curl_version, f"pkg:github/curl/curl@{curl_version}"))

ldd = command(["ldd", "--version"]).splitlines()
glibc_version = ""
if ldd:
    match = re.search(r"(\d+\.\d+)$", ldd[0])
    if match:
        glibc_version = match.group(1)
if glibc_version:
    refs.append(add("glibc", glibc_version, f"pkg:generic/glibc@{glibc_version}"))
if info.get("compilerVersion", ""):
    refs.append(add("libstdc++", "static", "pkg:generic/libstdc++@static"))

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
    "dependencies": [{
        "ref": app_ref,
        "dependsOn": refs,
    }],
}

with open(out, "w", encoding="utf-8") as handle:
    json.dump(bom, handle, ensure_ascii=False, indent=2, sort_keys=True)
    handle.write("\n")
print(f"sbom: {out} ({len(components)} components)")
PY
