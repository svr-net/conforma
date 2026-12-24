"""The reports of the docker target `coverage`, from what gcovr measured.

    python3 tests/coverage_report.py <gcovr --json> <gcovr --json-summary> <repository> <out dir> <gcovr version>

Writes into <out dir>:
  summary.txt     lines, functions and branches of src/ and include/, with counts
  totals.txt      the same counts, one line each (`lines <covered> <total>`), for tests/coverage_floor.sh
  files.txt       each file: lines, functions and branches, with counts and percent, most lines missing first
  missing.txt     each file: the lines no run reached, and the functions no run called
  exclusions.txt  each GCOVR_EXCL_LINE and GCOVR_EXCL_START ... GCOVR_EXCL_STOP of src/ and include/, with its reason

A function is counted once, where the sources define it (its file and first line), as a line is: it is
called when any of what the compiler made of it ran. A template is made once for each type it is used
with - a ParMap's code for each map of a program, a box for each struct - and a program that uses a type
in a way its test never takes leaves those copies uncalled while the code they are made from ran; the
copies are counted too, in summary.txt, and are not a floor.

A percent is rounded down to a tenth, so that 99.96% is not shown as 100.0%.
"""

import json
import math
import os
import re
import sys
import textwrap


def percent(covered, total):
    if total == 0:
        return "-"
    return "%.1f" % (math.floor(1000 * covered / total) / 10)


def ranges(missing, counted):
    """The missing lines as ranges: lines that are not counted (blank, comments) do not break a range."""
    out = []
    order = sorted(counted)
    position = {line: k for k, line in enumerate(order)}
    start = previous = None
    for line in sorted(missing):
        if previous is not None and position[line] == position[previous] + 1:
            previous = line
            continue
        if start is not None:
            out.append(str(start) if start == previous else "%d-%d" % (start, previous))
        start = previous = line
    if start is not None:
        out.append(str(start) if start == previous else "%d-%d" % (start, previous))
    return out


def wrap(items, indent):
    return textwrap.wrap(", ".join(items), width=100, initial_indent=indent, subsequent_indent=indent,
                         break_long_words=False, break_on_hyphens=False)


MARKER = re.compile(r"GCOVR_EXCL_(LINE|START|STOP|BR_LINE|BR_START|BR_STOP)\b[\s:.-]*(.*)")


def exclusions(repository):
    """Each exclusion marker of src/ and include/: (file, first line, last line, kind, reason)."""
    found = []
    for top in ("include", "src"):
        for directory, _, names in sorted(os.walk(os.path.join(repository, top))):
            for name in sorted(names):
                path = os.path.join(directory, name)
                relative = os.path.relpath(path, repository)
                try:
                    with open(path, encoding="utf-8") as f:
                        text = f.read().split("\n")
                except (UnicodeDecodeError, OSError):
                    continue
                open_at = None
                for number, line in enumerate(text, 1):
                    m = MARKER.search(line)
                    if not m:
                        continue
                    kind = m.group(1)
                    reason = m.group(2).strip().rstrip("*/").strip()
                    if kind in ("LINE", "BR_LINE"):
                        found.append((relative, number, number, kind, reason))
                    elif kind in ("START", "BR_START"):
                        open_at = (number, kind, reason)
                    elif open_at is not None:
                        found.append((relative, open_at[0], number, open_at[1], open_at[2]))
                        open_at = None
                if open_at is not None:
                    found.append((relative, open_at[0], len(text), open_at[1] + " (never stopped)", open_at[2]))
    return found


def main():
    full_path, summary_path, repository, out, version = sys.argv[1:6]
    with open(full_path, encoding="utf-8") as f:
        full = json.load(f)
    with open(summary_path, encoding="utf-8") as f:
        summary = json.load(f)

    # What no run reached, by file: the lines gcovr counts with a count of 0, and the functions
    # it counts that were never called.
    missing_lines = {}
    counted_lines = {}
    uncalled = {}
    # Each function by where the sources define it: (file, first line) -> (called, a name of it).
    defined = {}
    for entry in full["files"]:
        name = entry["file"]
        counted = set()
        missing = set()
        for line in entry["lines"]:
            if line.get("gcovr/excluded") or line.get("gcovr/noncode"):
                continue
            counted.add(line["line_number"])
            if line["count"] == 0:
                missing.add(line["line_number"])
        for function in entry["functions"]:
            if function.get("gcovr/excluded"):
                continue
            key = (name, function["lineno"])
            called, first = defined.get(key, (False, function["name"]))
            defined[key] = (called or function["execution_count"] > 0, first)
        counted_lines[name] = counted_lines.get(name, set()) | counted
        missing_lines[name] = missing_lines.get(name, set()) | missing
    by_file = {}
    for (name, lineno), (called, first) in defined.items():
        covered, total = by_file.get(name, (0, 0))
        by_file[name] = (covered + (1 if called else 0), total + 1)
        if not called:
            uncalled.setdefault(name, []).append((lineno, first))

    rows = []
    for f in summary["files"]:
        name = f["filename"]
        rows.append({
            "file": name,
            "lines": (f["line_covered"], f["line_total"]),
            "functions": by_file.get(name, (0, 0)),
            "branches": (f["branch_covered"], f["branch_total"]),
        })
    rows.sort(key=lambda r: (-(r["lines"][1] - r["lines"][0]), -(r["functions"][1] - r["functions"][0]), r["file"]))

    totals = {
        "lines": (summary["line_covered"], summary["line_total"]),
        "functions": (sum(c for c, _ in by_file.values()), sum(t for _, t in by_file.values())),
        "branches": (summary["branch_covered"], summary["branch_total"]),
    }
    copies = (summary["function_covered"], summary["function_total"])

    with open(os.path.join(out, "totals.txt"), "w", encoding="utf-8") as f:
        for metric in ("lines", "functions", "branches"):
            f.write("%s %d %d\n" % (metric, totals[metric][0], totals[metric][1]))

    marked = exclusions(repository)

    with open(os.path.join(out, "summary.txt"), "w", encoding="utf-8") as f:
        f.write("Coverage of src/ and include/, measured by %s over the unit tests, tests/cli.sh, tests/native.sh and tests/site.sh\n" % version)
        f.write("(lines that hold code: --exclude-noncode-lines; branches other than an exception's:\n")
        f.write("--exclude-throw-branches --exclude-unreachable-branches; branches are measured, not a target)\n\n")
        for metric in ("lines", "functions", "branches"):
            covered, total = totals[metric]
            f.write("%-10s %6s%%  %6d of %6d covered, %6d missing\n" % (metric, percent(covered, total), covered, total, total - covered))
        f.write("\nfunctions: each once, where the sources define it; called when any copy the compiler made of it ran.\n")
        f.write("The copies, each type a template is made for on its own (measured, not a floor):\n")
        f.write("%-10s %6s%%  %6d of %6d called,  %6d never\n" % ("copies", percent(*copies), copies[0], copies[1], copies[1] - copies[0]))
        f.write("\n%d files; %d exclusion(s) marked in the sources (exclusions.txt)\n" % (len(rows), len(marked)))
        f.write("files.txt: each file; missing.txt: the lines and functions no run reached\n\n")

    header = "%-34s %8s %15s %6s   %8s %13s %6s   %15s %6s\n" % (
        "file", "lines", "covered/total", "%", "funcs", "covered/total", "%", "branches", "%")
    header2 = "%-34s %8s %15s %6s   %8s %13s %6s   %15s %6s\n" % (
        "", "missing", "", "", "missing", "", "", "covered/total", "")
    rule = "-" * (len(header) - 1) + "\n"
    with open(os.path.join(out, "files.txt"), "w", encoding="utf-8") as f:
        f.write("Coverage of each file of src/ and include/, most lines missing first (%s)\n\n" % version)
        f.write(header)
        f.write(header2)
        f.write(rule)
        for r in rows + [{"file": "TOTAL", **totals}]:
            if r["file"] == "TOTAL":
                f.write(rule)
            lc, lt = r["lines"]
            fc, ft = r["functions"]
            bc, bt = r["branches"]
            f.write("%-34s %8d %15s %6s   %8d %13s %6s   %15s %6s\n" % (
                r["file"], lt - lc, "%d/%d" % (lc, lt), percent(lc, lt),
                ft - fc, "%d/%d" % (fc, ft), percent(fc, ft),
                "%d/%d" % (bc, bt), percent(bc, bt)))

    with open(os.path.join(out, "missing.txt"), "w", encoding="utf-8") as f:
        f.write("What no run reached in src/ and include/, by file, most lines missing first (%s)\n" % version)
        f.write("Lines: line numbers, a range a-b holds no line that ran (lines that hold no code are not counted).\n")
        f.write("Functions: the first line, and a name of it (no copy of it was called).\n")
        for r in rows:
            name = r["file"]
            lines = missing_lines.get(name, set())
            functions = sorted(set(uncalled.get(name, [])))
            lc, lt = r["lines"]
            fc, ft = r["functions"]
            if not lines and not functions and lc == lt and fc == ft:
                continue
            f.write("\n%s: %d line(s) and %d function(s) missing\n" % (name, lt - lc, ft - fc))
            if len(lines) != lt - lc:
                f.write("  (gcovr's summary counts %d lines missing, its lines %d)\n" % (lt - lc, len(lines)))
            if lines:
                f.write("  lines:\n")
                for text in wrap(ranges(lines, counted_lines.get(name, set())), "    "):
                    f.write(text + "\n")
            if functions:
                f.write("  functions never called:\n")
                for lineno, function in functions:
                    f.write("    %5d  %s\n" % (lineno, function))

    with open(os.path.join(out, "exclusions.txt"), "w", encoding="utf-8") as f:
        f.write("Lines of src/ and include/ left out of the coverage, each with its reason\n\n")
        f.write("For every file: lines that hold no code (gcovr --exclude-noncode-lines), among them a line\n")
        f.write("that is only a brace, where g++ puts clean-up that only an exception runs.\n")
        f.write("For the branches only: the edges an exception takes (--exclude-throw-branches) and those\n")
        f.write("gcc marks as never taken (--exclude-unreachable-branches).\n\n")
        if not marked:
            f.write("Marked in the sources (GCOVR_EXCL_LINE, GCOVR_EXCL_START ... GCOVR_EXCL_STOP): none\n")
        else:
            f.write("Marked in the sources (GCOVR_EXCL_LINE, GCOVR_EXCL_START ... GCOVR_EXCL_STOP): %d\n" % len(marked))
            for relative, first, last, kind, reason in marked:
                where = "%s:%d" % (relative, first) if first == last else "%s:%d-%d" % (relative, first, last)
                what = {"LINE": "line", "START": "lines", "BR_LINE": "branches", "BR_START": "branches"}.get(kind, kind)
                f.write("  %-40s %-9s %s\n" % (where, what, reason or "(no reason given)"))


if __name__ == "__main__":
    main()
