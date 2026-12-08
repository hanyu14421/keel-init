#!/bin/sh
# 任何文件（含文档）不得超过 700 行。CI 与本地共用同一份判定。
set -u
LIMIT=700
fail=0
if git rev-parse --git-dir >/dev/null 2>&1; then
  list=$(git ls-files | grep -v -e '^build/' -e '^dist/' || true)
else
  list=$(find . -type f ! -path './build/*' ! -path './.git/*' | sed 's|^\./||')
fi
for f in $list; do
  [ -f "$f" ] || continue
  n=$(wc -l < "$f")
  if [ "$n" -gt "$LIMIT" ]; then
    echo "FAIL: $f 有 $n 行，超过 $LIMIT"
    fail=1
  fi
done
if [ "$fail" -eq 0 ]; then
  echo "ok: 所有文件都在 $LIMIT 行以内"
fi
exit "$fail"
