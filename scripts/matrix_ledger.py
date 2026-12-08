#!/usr/bin/env python3
"""matrix_ledger.py — 用 STATE-MATRIX 的表头与场景里的 covers 标注，生成并校验覆盖台账。

台账是"一行一格"的清单：事件 × 状态。每格的结论只有四类：
  覆盖：<场景名>           场景里的 covers 标注声称覆盖了这一格
  尚未覆盖：事件未实现      src/ 里没有 case KEEL_EV_<事件>
  尚未覆盖：来源不可区分    START_REQ(timer) 这一行代码里分不出来源
  未覆盖：待补              事件已实现，但没有场景声称这一格

用法：
  python3 scripts/matrix_ledger.py --write   重写 docs/TEST-MATRIX.md
  python3 scripts/matrix_ledger.py --check   CI 门：台账与矩阵/标注不同步即 exit 1
  python3 scripts/matrix_ledger.py --report  只打印统计

为什么要有 --check：只写一份台账，很快就会和代码各走各的。这里让台账变成
"矩阵 + 标注"的纯函数，CI 比较它与磁盘上的文件，任何人改了矩阵、加了场景却没更新
台账，构建就会红。
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MATRIX = ROOT / "docs" / "STATE-MATRIX.md"
LEDGER = ROOT / "docs" / "TEST-MATRIX.md"
TESTS = ROOT / "tests" / "lifecycle"
SRC = ROOT / "src"

STATES = ["STOPPED", "STARTING", "RUNNING", "STOPPING", "F(term)", "F(settled)"]


def strip_cell(text):
    return text.replace("`", "").strip()


def parse_matrix():
    """返回 [(事件键, 矩阵原文事件名)]，按表格顺序。"""
    rows = []
    inside = False
    for line in MATRIX.read_text(encoding="utf-8").splitlines():
        if line.startswith("|") and "| 事件 |" in line:
            inside = True        # 只认 §4 那张转换矩阵
            continue
        if inside and not line.startswith("|"):
            inside = False
        if not inside:
            continue
        cell = strip_cell(line.split("|")[1])
        if not cell or cell == "事件" or set(cell) <= {"-", " "}:
            continue
        token = re.match(r"[A-Z_]+", cell)
        if not token:
            continue
        base = token.group(0)
        key = base + "(timer)" if "timer" in cell else base
        rows.append((key, cell))
    return rows


def implemented_events():
    """src/*.c 里真正有 case 的事件名。"""
    names = set()
    for path in sorted(SRC.glob("*.c")):
        for m in re.finditer(r"case\s+KEEL_EV_([A-Z_]+)", path.read_text(encoding="utf-8")):
            names.add(m.group(1))
    return names


def enum_events():
    """keel_lifecycle.h 里声明的事件枚举名。"""
    text = (SRC / "keel_lifecycle.h").read_text(encoding="utf-8")
    block = re.search(r"typedef enum\s*\{([^}]*)\}\s*keel_event", text)
    if not block:
        return set()
    return set(re.findall(r"KEEL_EV_([A-Z_]+)", block.group(1)))


def parse_covers():
    """扫场景文件里的 covers 标注，返回 {(事件键, 状态): [场景名]}。"""
    claimed = {}
    for path in sorted(TESTS.glob("*.c")):
        text = path.read_text(encoding="utf-8")
        for m in re.finditer(r"covers:([^*]*)\*/\s*(?:static\s+)?void\s+(t_\w+)\s*\(", text):
            body, fn = m.group(1), m.group(2)
            for item in body.split(","):
                item = item.strip()
                if not item or item == "none":
                    continue
                if "+" not in item:
                    raise SystemExit("%s: covers 标注格式错（应为 状态+事件）：%r" % (path.name, item))
                state, event = [x.strip() for x in item.split("+", 1)]
                if state not in STATES:
                    raise SystemExit("%s: 未知状态列 %r（%s）" % (path.name, state, fn))
                claimed.setdefault((event, state), []).append(fn)
    return claimed


def build_text():
    rows = parse_matrix()
    impl = implemented_events()
    enums = enum_events()
    claimed = parse_covers()

    out = []
    out.append("# TEST-MATRIX.md — 覆盖台账（自动生成，勿手改）")
    out.append("")
    out.append("由 `scripts/matrix_ledger.py --write` 从 `docs/STATE-MATRIX.md` 的表头与")
    out.append("`tests/lifecycle/*.c` 里的 `/* covers: 状态+事件 */` 标注生成。语义权威是")
    out.append("`STATE.md`，矩阵权威是 `STATE-MATRIX.md`；本文件只回答“这一格有没有人管”。")
    out.append("它读的是 `covers` 注释，**不执行测试**：“覆盖”= 有场景声明了这一格且该场景")
    out.append("在测试里被执行，既不是形式化证明，也不是分支覆盖率。")
    out.append("")
    out.append("四类结论：`覆盖` / `未覆盖：待补` / `尚未覆盖：事件未实现` / `尚未覆盖：来源不可区分`。")
    out.append("")
    out.append("| 事件 | 状态 | 结论 |")
    out.append("|---|---|---|")

    counts = {"覆盖": 0, "待补": 0, "未实现": 0, "来源不可区分": 0}
    for key, _ in rows:
        base = key.replace("(timer)", "")
        for state in STATES:
            who = claimed.get((key, state), [])
            if key.endswith("(timer)"):
                verdict = "尚未覆盖：来源不可区分"
                counts["来源不可区分"] += 1
            elif base not in impl:
                verdict = "尚未覆盖：事件未实现"
                counts["未实现"] += 1
            elif who:
                verdict = "覆盖：" + ", ".join(sorted(who))
                counts["覆盖"] += 1
            else:
                verdict = "未覆盖：待补"
                counts["待补"] += 1
            out.append("| `%s` | `%s` | %s |" % (key, state, verdict))

    total = sum(counts.values())
    out.append("")
    out.append("## 统计")
    out.append("")
    out.append("格子总数 %d：覆盖 %d、待补 %d、事件未实现 %d、来源不可区分 %d。"
               % (total, counts["覆盖"], counts["待补"], counts["未实现"], counts["来源不可区分"]))
    out.append("")

    keys = {k.replace("(timer)", "") for k, _ in rows}
    extra_case = sorted(impl - keys)
    no_case = sorted(enums - impl)
    out.append("## 矩阵未登记、但代码里有 case 的事件")
    out.append("")
    if extra_case:
        out.append("这些事件在 `src/` 里有处理分支，但 `STATE-MATRIX.md` §2/§4 没有对应行，"
                   "所以没有格子可挂。要么补矩阵行，要么明确它们不是生命周期事件：")
        out.append("")
        for name in extra_case:
            out.append("- `%s`" % name)
    else:
        out.append("- 无")
    out.append("")
    out.append("## 枚举存在、但没有任何 case 的事件")
    out.append("")
    if no_case:
        for name in no_case:
            out.append("- `%s`（矩阵有定义，代码未实现，其格子一律记为“事件未实现”）" % name)
    else:
        out.append("- 无")
    out.append("")
    return "\n".join(out)


def main(argv):
    mode = argv[1] if len(argv) > 1 else "--report"
    if mode not in ("--write", "--check", "--report"):
        raise SystemExit("用法：matrix_ledger.py [--write|--check|--report]")
    text = build_text()
    if mode == "--write":
        LEDGER.write_text(text, encoding="utf-8")
        print("wrote %s" % LEDGER.relative_to(ROOT))
        return 0
    if mode == "--report":
        for line in text.splitlines():
            if line.startswith(("格子总数", "- `", "## ")):
                print(line)
        return 0

    disk = LEDGER.read_text(encoding="utf-8") if LEDGER.exists() else ""
    if disk == text:
        print("ledger: 与矩阵和场景标注一致")
        return 0
    import difflib
    diff = list(difflib.unified_diff(disk.splitlines(), text.splitlines(),
                                     "docs/TEST-MATRIX.md", "regenerated", lineterm="", n=1))
    print("\n".join(diff[:40]))
    print("ledger: 台账与矩阵/标注不同步，跑 python3 scripts/matrix_ledger.py --write")
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
