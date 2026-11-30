#!/bin/sh
# 把 dist/ 里的正式产物同步到 Gitee Release，使 Gitee 与 GitHub 两端每次发版
# 都有对应的 Release 与完全一致的资产（ARCHITECTURE.md §9.1）。
#
# 用法：
#   GITEE_TOKEN=<个人访问令牌> sh packaging/publish-gitee.sh v0.1.0
#   GITEE_REPO=owner/repo 可覆盖默认仓库（默认 goddog312/rom-hamster-qt）
#   DIST_DIR=... 可覆盖产物目录（默认仓库下 dist/）
#   RH_GITEE_UPLOAD_JOBS=1 可覆盖并发上传数（默认 1 串行，大文件并发会被 Gitee 阻塞）
#
# 幂等：Release 已存在时复用；同名附件先删除再上传，保证重跑后内容最新。
# 只上传正式产物与 SHA256SUMS，任何调试/日志文件都不会被本脚本带上。
set -eu

tag=${1:-${GITHUB_REF_NAME:-}}
if [ -z "$tag" ]; then
    echo "用法: GITEE_TOKEN=... sh packaging/publish-gitee.sh TAG" >&2
    exit 2
fi
token=${GITEE_TOKEN:-}
if [ -z "$token" ]; then
    echo "缺少 GITEE_TOKEN：请在仓库 Settings → Secrets and variables → Actions" >&2
    echo "添加 secret GITEE_TOKEN（Gitee 私人令牌，需 projects 权限）。" >&2
    exit 1
fi
slug=${GITEE_REPO:-goddog312/rom-hamster-qt}
api="${GITEE_API_BASE:-https://gitee.com/api/v5}/repos/$slug"
repo=$(cd "$(dirname "$0")/.." && pwd)
dist=${DIST_DIR:-$repo/dist}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT INT TERM

fail() {
    echo "错误: $*" >&2
    if [ -s "$tmp/body" ]; then
        echo "--- 服务端响应 ---" >&2
        head -c 2000 "$tmp/body" >&2
        echo >&2
    fi
    exit 1
}

json_field() {
    # Gitee 在 Release 不存在时可能返回 HTTP 200 + null，这里统一按空处理。
    python3 -c 'import json,sys
try:
    d = json.load(sys.stdin)
except Exception:
    d = None
print("" if not isinstance(d, dict) else d.get(sys.argv[1], ""))' "$1"
}

[ -d "$dist" ] || fail "dist/ 不存在，先跑打包脚本"

# 与 release.yml 的发布白名单一致：只允许正式产物和校验和。
assets=$(cd "$dist" && {
    ls -1 | grep -E '^rom-hamster[^/]*\.(deb|zip|tar\.gz|tar\.xz|exe|AppImage)$' || true
    if [ -f SHA256SUMS ]; then echo SHA256SUMS; fi
} | sort -u)
[ -n "$assets" ] || fail "dist/ 里没有白名单内的正式产物"
unexpected=$(cd "$dist" && ls -1 | grep -Ev '^rom-hamster[^/]*\.(deb|zip|tar\.gz|tar\.xz|exe|AppImage)$|^SHA256SUMS$' || true)
if [ -n "$unexpected" ]; then
    echo "注意：dist/ 里存在非白名单文件，已跳过不上传：" >&2
    printf '  %s\n' $unexpected >&2
fi

# 发布说明：优先用标签区间的提交标题，拿不到提交历史时退化为一行。
body_file="$tmp/release-body.md"
{
    printf '## 变更\n\n'
    if git -C "$repo" rev-parse -q --verify "refs/tags/$tag" >/dev/null 2>&1; then
        prev=$(git -C "$repo" describe --tags --abbrev=0 "$tag^" 2>/dev/null || true)
        if [ -n "$prev" ]; then
            git -C "$repo" log --pretty='- %s' "$prev..$tag"
        else
            git -C "$repo" log --pretty='- %s' -n 40 "$tag"
        fi
    else
        printf -- '- Release %s\n' "$tag"
    fi
    printf '\n## 校验\n\n下载 `SHA256SUMS` 后运行 `sha256sum -c SHA256SUMS`。\n'
} >"$body_file"

echo "==> 查找 Gitee Release $tag（$slug）"
commit=$(git -C "$repo" rev-parse "$tag^{commit}" 2>/dev/null || true)
[ -n "$commit" ] || commit=main
code=$(curl -sS -o "$tmp/rel.json" -w '%{http_code}' \
    --get "$api/releases/tags/$tag" --data-urlencode "access_token=$token") ||
    fail "无法访问 Gitee API"
case "$code" in
200 | 404) ;;
*)
    cp "$tmp/rel.json" "$tmp/body"
    fail "查询 Gitee Release 失败（HTTP $code）"
    ;;
esac

rid=""
if [ "$code" = 200 ]; then
    rid=$(json_field id <"$tmp/rel.json")
fi

if [ -n "$rid" ]; then
    echo "    已存在，复用 release id=$rid"
    # 说明文字随提交历史更新；失败不影响上传，仅提示。
    # Gitee 的更新接口要求 JSON，表单编码会返回 HTTP 400。
    python3 - "$tag" "$body_file" "$token" >"$tmp/update-request.json" <<'PY'
import json, sys
tag, body_path, token = sys.argv[1:4]
with open(body_path, encoding="utf-8") as fh:
    body = fh.read()
json.dump({"access_token": token, "tag_name": tag, "name": tag, "body": body},
          sys.stdout, ensure_ascii=False)
PY
    ucode=$(curl -sS -o "$tmp/rel-update.json" -w '%{http_code}' -X PATCH \
        -H 'Content-Type: application/json' --data-binary @"$tmp/update-request.json" \
        "$api/releases/$rid") || ucode=000
    if [ "$ucode" != 200 ]; then
        echo "    注意：更新发布说明失败（HTTP $ucode），继续上传资产" >&2
        head -c 500 "$tmp/rel-update.json" >&2 || true
        echo >&2
    fi
else
    echo "    不存在，创建"
    ccode=$(curl -sS -o "$tmp/rel.json" -w '%{http_code}' -X POST "$api/releases" \
        -d "access_token=$token" --data-urlencode "tag_name=$tag" \
        --data-urlencode "name=$tag" --data-urlencode "body@$body_file" \
        --data-urlencode "target_commitish=$commit") || ccode=000
    case "$ccode" in
    200 | 201) rid=$(json_field id <"$tmp/rel.json") ;;
    *) cp "$tmp/rel.json" "$tmp/body"; fail "创建 Gitee Release 失败（HTTP $ccode）" ;;
    esac
    [ -n "$rid" ] || fail "创建 Gitee Release 后没有拿到 id"
fi

echo "==> 读取已有附件"
xcode=$(curl -sS -o "$tmp/attach.json" -w '%{http_code}' \
    --get "$api/releases/$rid/attach_files" --data-urlencode "access_token=$token") ||
    fail "读取 Gitee Release 附件失败"
[ "$xcode" = 200 ] || fail "读取 Gitee Release 附件失败（HTTP $xcode）"
python3 - "$tmp/attach.json" <<'PY' >"$tmp/existing.txt"
import json, sys
data = json.load(open(sys.argv[1]))
if not isinstance(data, list):
    data = []
for item in data:
    print("%s\t%s\t%s" % (item.get("id"), item.get("name"), item.get("size", "")))
PY

printf '%s\n' "$assets" | sed '/^$/d' | sort -u >"$tmp/expected.txt"

# 自愈：删除任何不在本次发布清单里的旧附件（例如历史误传的调试日志）。
echo "==> 清理非本次发布清单的附件"
while IFS="$(printf '\t')" read -r fid fname _fsize; do
    [ -n "$fid" ] || continue
    grep -qxF "$fname" "$tmp/expected.txt" && continue
    echo "    删除 $fname（id=$fid，不在本次发布清单内）"
    ccode=$(curl -sS -o /dev/null -w '%{http_code}' -X DELETE \
        "$api/releases/$rid/attach_files/$fid?access_token=$token") || ccode=000
    [ "$ccode" = 204 ] || [ "$ccode" = 200 ] ||
        fail "删除非白名单附件 $fname 失败（HTTP $ccode）"
done <"$tmp/existing.txt"

echo "==> 上传资产"
# 单个资产的跳过/替换/上传逻辑；在 worker 子 shell 里执行，失败返回 1 由外层汇总。
upload_one() {
    name=$1
    fid=$(awk -F '\t' -v n="$name" '$2 == n {print $1; exit}' "$tmp/existing.txt")
    fsize=$(awk -F '\t' -v n="$name" '$2 == n {print $3; exit}' "$tmp/existing.txt")
    local_size=$(wc -c <"$dist/$name" | tr -d ' ')
    # 重跑时同名同大小直接复用，避免再次上传大文件。
    if [ -n "$fsize" ] && [ "$fsize" = "$local_size" ]; then
        echo "    跳过 $name（已存在且大小一致，$local_size 字节）"
        return 0
    fi
    if [ -n "$fid" ]; then
        echo "    替换 $name（删除旧附件 id=$fid）"
        dcode=$(curl -sS -o /dev/null -w '%{http_code}' -X DELETE \
            "$api/releases/$rid/attach_files/$fid?access_token=$token") || dcode=000
        [ "$dcode" = 204 ] || [ "$dcode" = 200 ] ||
            echo "    注意：删除旧附件失败（HTTP $dcode），继续尝试上传" >&2
    fi
    echo "    上传 $name（$local_size 字节）"
    safe=$(printf '%s' "$name" | tr -c 'A-Za-z0-9._-' '_')
    upjson="$tmp/up-$safe.json"
    # 关闭 Expect: 100-continue，否则大文件在部分网关下会一直挂起。
    # 单次最多 15 分钟；失败后最多再试 2 次，避免整轮空等数小时。
    upcode=$(curl -sS -o "$upjson" -w '%{http_code}' -X POST \
        -H 'Expect:' --connect-timeout 30 --max-time 900 \
        --speed-limit 10240 --speed-time 60 \
        --retry 2 --retry-delay 15 --retry-all-errors \
        "$api/releases/$rid/attach_files?access_token=$token" \
        -F "file=@$dist/$name") || upcode=000
    case "$upcode" in
    200 | 201) return 0 ;;
    *)
        echo "错误：上传 $name 失败（HTTP $upcode）" >&2
        head -c 500 "$upjson" >&2 || true
        echo >&2
        return 1
        ;;
    esac
}

# 小文件优先：即使大文件重试失败，其余资产也已经上传完成，重跑只需补大文件。
: >"$tmp/upload-list.txt"
printf '%s\n' "$assets" | sed '/^$/d' | sort -u |
    while IFS= read -r name; do
        size=$(wc -c <"$dist/$name" | tr -d ' ')
        printf '%s\t%s\n' "$size" "$name"
    done |
    sort -n -k1,1 | cut -f2- >"$tmp/upload-list.txt"
# Gitee 附件接口在大文件并发时会互相阻塞（0 字节挂起），默认串行，
# 与 v0.1.0 已验证的发布方式保持一致；确认网络条件好时再手动调高。
jobs=${RH_GITEE_UPLOAD_JOBS:-1}
case "$jobs" in '' | *[!0-9]*) jobs=1 ;; esac
[ "$jobs" -ge 1 ] 2>/dev/null || jobs=1
echo "    并发数：$jobs"

# 按行号取模分给 N 个 worker；每个 worker 串行处理自己的清单。
pids=""
k=1
while [ "$k" -le "$jobs" ]; do
    (
        awk -v k="$k" -v n="$jobs" 'NR % n == (k % n)' "$tmp/upload-list.txt" |
            while IFS= read -r name; do
                [ -n "$name" ] || continue
                upload_one "$name" || exit 1
            done
    ) &
    pids="$pids $!"
    k=$((k + 1))
done

failed=0
for pid in $pids; do
    wait "$pid" || failed=1
done
[ "$failed" -eq 0 ] || fail "有资产上传失败；重新运行会跳过已上传且大小一致的文件"

echo "==> 校验附件清单"
final=$(curl -sS --get "$api/releases/$rid/attach_files" \
    --data-urlencode "access_token=$token") || fail "读取最终附件清单失败"
printf '%s' "$final" | python3 -c '
import json, sys
data = json.load(sys.stdin)
if not isinstance(data, list):
    data = []
names = sorted(item.get("name") for item in data)
expected = sorted(line.strip() for line in open(sys.argv[2]) if line.strip())
print("    Gitee Release %s 共 %d 个附件：" % (sys.argv[1], len(names)))
for name in names:
    print("      - %s" % name)
missing = [x for x in expected if x not in names]
extra = [x for x in names if x not in expected]
if missing:
    print("    缺少附件：%s" % ", ".join(missing), file=sys.stderr)
if extra:
    print("    多出附件：%s" % ", ".join(extra), file=sys.stderr)
if missing or extra:
    sys.exit(1)
' "$tag" "$tmp/expected.txt" || fail "Gitee 附件清单与预期不一致"

echo "完成：Gitee Release $tag 已与 GitHub 对齐"
