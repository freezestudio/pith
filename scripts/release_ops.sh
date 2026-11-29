#!/usr/bin/env bash
# Gitea Release 运维：列出、删除、重传资产、重跑发布 workflow。
#
# 用法：
#   scripts/release_ops.sh list
#   scripts/release_ops.sh status [tag]
#   scripts/release_ops.sh assets <tag>
#   scripts/release_ops.sh download <tag> [dir]
#   scripts/release_ops.sh upload <tag> <dir> [--replace] [--dry-run]
#   scripts/release_ops.sh delete <tag> [--purge-tag] [--yes]
#   scripts/release_ops.sh rebuild <tag> [--dry-run]
#
# 环境变量：
#   PITH_GITEA_URL     Gitea 根地址（默认从 origin 解析，如 https://host/gitea）
#   PITH_GITEA_REPO    owner/repo（默认从 origin 解析）
#   PITH_GITEA_TOKEN   API token；未设置时尝试 git credential fill
#   PITH_GITEA_INSECURE=1  自签证书时传 -k

set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

usage() {
  sed -n '2,20p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

resolve_remote() {
  local remote="${PITH_GITEA_URL:-}"
  remote="${remote%/}"
  local repo="${PITH_GITEA_REPO:-}"
  if [[ -n "$remote" && -n "$repo" ]]; then
    echo "$remote $repo"
    return
  fi
  local origin
  origin="$(git -C "$root" remote get-url origin 2>/dev/null || true)"
  if [[ -z "$origin" ]]; then
    echo "release_ops: 无法解析 origin；请设置 PITH_GITEA_URL/PITH_GITEA_REPO" >&2
    return 1
  fi
  origin="${origin%.git}"
  if [[ "$origin" != http* ]]; then
    echo "release_ops: 仅支持 http(s) remote（当前: $origin）" >&2
    return 1
  fi
  # 末尾两段是 owner/repo，其余是 Gitea 根地址。
  local tail="${origin##*/}"
  local head="${origin%/*}"
  local owner="${head##*/}"
  local base="${head%/*}"
  echo "$base $owner/$tail"
}

token_from_credential() {
  local host path
  host="$(printf '%s' "$1" | sed -E 's#^https?://##; s#/.*$##')"
  path="$(printf '%s' "$1" | sed -E 's#^https?://[^/]+/?##')"
  printf 'protocol=https\nhost=%s\npath=%s\n\n' "$host" "$path" |
    git credential fill 2>/dev/null | sed -n 's/^password=//p'
}

read -r gitea_url gitea_repo <<<"$(resolve_remote)"
token="${PITH_GITEA_TOKEN:-}"
if [[ -z "$token" ]]; then
  token="$(token_from_credential "$gitea_url")"
fi
if [[ -z "$token" ]]; then
  echo "release_ops: 缺少 PITH_GITEA_TOKEN（或 git credential 不可用）" >&2
  exit 2
fi
api_base="$gitea_url/api/v1/repos/$gitea_repo"
curl_opts=(-sS -f)
if [[ "${PITH_GITEA_INSECURE:-0}" == "1" ]]; then
  curl_opts+=(-k)
fi

api() {
  curl "${curl_opts[@]}" -H "Authorization: token $token" "$@"
}

release_id() {
  local tag="$1"
  api "$api_base/releases/tags/$tag" 2>/dev/null |
    python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])'
}

command="${1:-}"
case "$command" in
  list)
    api "$api_base/releases?limit=50" | python3 -c '
import json, sys
releases = json.load(sys.stdin)
if not releases:
    print("没有 Release")
for r in releases:
    assets = r.get("assets") or []
    print("%-16s assets=%-2d draft=%s  %s" % (
        r["tag_name"], len(assets), r.get("draft"), r.get("html_url", "")))
'
    ;;

  status)
    tag="${2:-}"
    api "$api_base/actions/tasks?limit=50" | python3 -c '
import json, sys
tag = sys.argv[1] if len(sys.argv) > 1 else ""
runs = json.load(sys.stdin).get("workflow_runs", [])
for run in runs:
    branch = run.get("head_branch") or ""
    if tag and branch != tag:
        continue
    print("%-10s %-10s %-12s %s" % (
        run.get("id"), run.get("status", "?"),
        run.get("conclusion") or "-", branch))
' "$tag"
    ;;

  assets)
    tag="${2:-}"
    if [[ -z "$tag" ]]; then
      usage
      exit 2
    fi
    id="$(release_id "$tag")"
    api "$api_base/releases/$id/assets" | python3 -c '
import json, sys
for a in json.load(sys.stdin):
    print("%-52s %10d bytes  %s" % (
        a.get("name", ""), a.get("size", 0),
        a.get("browser_download_url", "")))
'
    ;;

  download)
    tag="${2:-}"
    dir="${3:-$root/dist-release-$tag}"
    if [[ -z "$tag" ]]; then
      usage
      exit 2
    fi
    mkdir -p "$dir"
    id="$(release_id "$tag")"
    api "$api_base/releases/$id/assets" | python3 -c '
import json, sys
for a in json.load(sys.stdin):
    print(a.get("name", ""), a.get("browser_download_url", ""))
' | while read -r name url; do
      [[ -n "$name" && -n "$url" ]] || continue
      echo "download $name"
      api -L -o "$dir/$name" "$url"
    done
    echo "release_ops: 已下载到 $dir"
    ;;

  upload)
    tag="${2:-}"
    dir="${3:-}"
    replace=false
    dry_run=false
    shift 3 2>/dev/null || true
    for arg in "$@"; do
      case "$arg" in
        --replace) replace=true ;;
        --dry-run) dry_run=true ;;
        *) echo "release_ops: 未知参数 $arg" >&2; exit 2 ;;
      esac
    done
    if [[ -z "$tag" || -z "$dir" ]]; then
      usage
      exit 2
    fi
    id="$(release_id "$tag")"
    mapfile -t files < <(find "$dir" -maxdepth 1 -type f \
      \( -name 'pith-*.tar.gz' -o -name 'pith-*.sha256' -o -name 'pith-*.sig.json' \
         -o -name 'pith-*.build-info.json' -o -name 'pith-*.cdx.json' \) | sort)
    if [[ ${#files[@]} -eq 0 ]]; then
      echo "release_ops: $dir 下没有发布资产" >&2
      exit 1
    fi
    existing="$(api "$api_base/releases/$id/assets" | python3 -c '
import json, sys
for a in json.load(sys.stdin):
    print(a["name"], a["id"])
')"
    for file in "${files[@]}"; do
      name="$(basename "$file")"
      match="$(printf '%s\n' "$existing" | awk -v n="$name" '$1 == n {print $2}')"
      if [[ -n "$match" && "$replace" != true ]]; then
        echo "release_ops: 资产已存在: $name（加 --replace 覆盖）" >&2
        exit 1
      fi
      if [[ -n "$match" ]]; then
        if [[ "$dry_run" == true ]]; then
          echo "[dry-run] delete $name"
        else
          api -X DELETE "$api_base/releases/$id/assets/$match"
          echo "deleted $name"
        fi
      fi
      if [[ "$dry_run" == true ]]; then
        echo "[dry-run] upload $name"
      else
        api -X POST -F "attachment=@$file" "$api_base/releases/$id/assets?name=$name" >/dev/null
        echo "uploaded $name"
      fi
    done
    ;;

  delete)
    tag="${2:-}"
    purge=false
    yes=false
    shift 2 2>/dev/null || true
    for arg in "$@"; do
      case "$arg" in
        --purge-tag) purge=true ;;
        --yes) yes=true ;;
        *) echo "release_ops: 未知参数 $arg" >&2; exit 2 ;;
      esac
    done
    if [[ -z "$tag" ]]; then
      usage
      exit 2
    fi
    if [[ "$yes" != true ]]; then
      echo "release_ops: 删除 Release $tag 需要 --yes" >&2
      exit 2
    fi
    id="$(release_id "$tag")"
    api -X DELETE "$api_base/releases/$id"
    echo "deleted release $tag"
    if [[ "$purge" == true ]]; then
      git -C "$root" push origin ":refs/tags/$tag"
      echo "deleted tag $tag"
    fi
    ;;

  rebuild)
    tag="${2:-}"
    dry_run=false
    shift 2 2>/dev/null || true
    for arg in "$@"; do
      case "$arg" in
        --dry-run) dry_run=true ;;
        *) echo "release_ops: 未知参数 $arg" >&2; exit 2 ;;
      esac
    done
    if [[ -z "$tag" ]]; then
      usage
      exit 2
    fi
    run_id="$(api "$api_base/actions/tasks?limit=50" | python3 -c '
import json, sys
tag = sys.argv[1]
runs = json.load(sys.stdin).get("workflow_runs", [])
for run in runs:
    if "release.yml" in (run.get("workflow_id") or "") and run.get("head_branch") == tag:
        print(run["id"])
        break
' "$tag")"
    if [[ -z "$run_id" ]]; then
      echo "release_ops: 没有找到 $tag 的 release workflow 运行记录" >&2
      exit 1
    fi
    if [[ "$dry_run" == true ]]; then
      echo "[dry-run] rerun $run_id (tag $tag)"
    else
      api -X POST "$api_base/actions/runs/$run_id/rerun" >/dev/null
      echo "rerun $run_id (tag $tag)"
    fi
    ;;

  ""|-h|--help|help)
    usage
    ;;

  *)
    echo "release_ops: 未知命令 $command" >&2
    usage
    exit 2
    ;;
esac
