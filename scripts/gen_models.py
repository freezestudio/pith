#!/usr/bin/env python3
"""从 pi 的 provider 目录生成 pith 内置 data/models.json。

用法：
    scripts/gen_models.py                 # 自动定位已安装的 pi
    scripts/gen_models.py --pi-data DIR   # 指定 pi-ai/dist/providers/data
    scripts/gen_models.py --check         # 只校验仓库内数据是否最新

生成规则：
- 只保留 pith 支持的 api：openai-completions / anthropic-messages /
  openai-responses / google-generative-ai，且 type == "chat"。
- 字段白名单与 models.json 解析器保持一致，丢掉 type 等运行时字段。
- data/models.extra.json 提供 pi 目录中没有的 provider（Ollama / LM Studio /
  Mistral 等），同 provider/id 以 pi 目录为准。
"""

from __future__ import annotations

import argparse
import glob
import json
import os
import sys
from pathlib import Path

SUPPORTED_APIS = {
    "openai-completions",
    "anthropic-messages",
    "openai-responses",
    "google-generative-ai",
    "bedrock-converse-stream",
}

# models.json 解析器认识的字段；其余（type/headers 之外的运行时字段）丢弃。
MODEL_FIELDS = (
    "provider",
    "id",
    "name",
    "api",
    "baseUrl",
    "reasoning",
    "input",
    "cost",
    "contextWindow",
    "maxTokens",
    "promptCache",
    "thinkingLevelMap",
    "compat",
    "samplingParams",
    "samplingParamsByThinkingLevel",
    "inputLimits",
    "headers",
)

ROOT = Path(__file__).resolve().parent.parent
OUT_PATH = ROOT / "data" / "models.json"
EXTRA_PATH = ROOT / "data" / "models.extra.json"


def find_pi_data() -> Path:
    candidates: list[str] = []
    env = os.environ.get("PITH_PI_PROVIDER_DATA")
    if env:
        candidates.append(env)
    patterns = [
        "~/.vite-plus/packages/@earendil-works/pi-coding-agent/*/lib/node_modules/"
        "@earendil-works/pi-coding-agent/node_modules/@earendil-works/pi-ai/dist/providers/data",
        "~/.npm-global/lib/node_modules/@earendil-works/pi-coding-agent/node_modules/"
        "@earendil-works/pi-ai/dist/providers/data",
        "/usr/local/lib/node_modules/@earendil-works/pi-coding-agent/node_modules/"
        "@earendil-works/pi-ai/dist/providers/data",
        "/opt/homebrew/lib/node_modules/@earendil-works/pi-coding-agent/node_modules/"
        "@earendil-works/pi-ai/dist/providers/data",
    ]
    for pattern in patterns:
        candidates.extend(sorted(glob.glob(os.path.expanduser(pattern))))
    for candidate in reversed(candidates):
        path = Path(candidate)
        if path.is_dir():
            return path
    raise SystemExit(
        "找不到 pi 的 provider 目录；请用 --pi-data 或 PITH_PI_PROVIDER_DATA 指定"
    )


def pick_model(entry: dict) -> dict | None:
    api = entry.get("api", "")
    if api not in SUPPORTED_APIS:
        return None
    if entry.get("type", "chat") != "chat":
        return None
    model = {field: entry[field] for field in MODEL_FIELDS if field in entry}
    if not model.get("provider") or not model.get("id"):
        return None
    # 没有 baseUrl 的条目（如 azure 占位）pith 无法推断端点，直接跳过。
    if not model.get("baseUrl"):
        return None
    return model


def load_pi_models(data_dir: Path) -> list[dict]:
    models: list[dict] = []
    for path in sorted(data_dir.glob("*.json")):
        try:
            payload = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as error:
            print(f"警告：跳过 {path.name}: {error}", file=sys.stderr)
            continue
        if not isinstance(payload, dict):
            continue
        for api, entries in payload.items():
            if api not in SUPPORTED_APIS or not isinstance(entries, dict):
                continue
            for entry in entries.values():
                if not isinstance(entry, dict):
                    continue
                model = pick_model(entry)
                if model is not None:
                    models.append(model)
    return models


def load_extras() -> list[dict]:
    if not EXTRA_PATH.is_file():
        return []
    payload = json.loads(EXTRA_PATH.read_text(encoding="utf-8"))
    models = payload.get("models", [])
    if not isinstance(models, list):
        raise SystemExit(f"{EXTRA_PATH} 的 models 必须是数组")
    return [model for model in models if isinstance(model, dict)]


def build_catalog(data_dir: Path) -> dict:
    merged: dict[tuple[str, str], dict] = {}
    for model in load_extras():
        merged[(model["provider"], model["id"])] = model
    for model in load_pi_models(data_dir):
        merged[(model["provider"], model["id"])] = model
    models = [merged[key] for key in sorted(merged)]
    return {
        "_comment": "由 scripts/gen_models.py 从 pi provider 目录生成；额外条目见 data/models.extra.json。",
        "models": models,
    }


def render(catalog: dict) -> str:
    return json.dumps(catalog, ensure_ascii=False, indent=1) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pi-data", type=Path, help="pi-ai 的 providers/data 目录")
    parser.add_argument("--out", type=Path, default=OUT_PATH, help="输出文件")
    parser.add_argument("--check", action="store_true", help="只校验输出是否最新")
    args = parser.parse_args()

    data_dir = args.pi_data or find_pi_data()
    catalog = build_catalog(data_dir)
    text = render(catalog)
    if args.check:
        current = args.out.read_text(encoding="utf-8") if args.out.is_file() else ""
        if current != text:
            print(f"{args.out} 不是最新；请运行 scripts/gen_models.py", file=sys.stderr)
            return 1
        print(f"{args.out} 已是最新")
        return 0
    args.out.write_text(text, encoding="utf-8")
    print(f"已写入 {args.out}（{len(catalog['models'])} 个模型）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
