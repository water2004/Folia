"""Build a bootstrap multiline dataset from authored Markdown source.

Selects source positions whose smallest known continuation spans one line or
several lines. This is a structural proxy, not recorded acceptance data.
Writes private excerpts to an explicitly external JSONL file.
"""
import argparse
import json
from pathlib import Path
import re

from train_multiline import features


DISPLAY = re.compile(r"^[ \t]*(\$\$|\\\[|\\\])[ \t]*$")
ENVIRONMENT = re.compile(r"\\begin\{(align\*?|aligned|gather\*?|gathered|cases|[bBpPvV]?matrix|split|array)\}")
FENCE = re.compile(r"^[ \t]*(\x60{3,}|~{3,})")
BODY_BREAK = re.compile(r"(?<=[。！？.!?；;])(?=\S|\s+\S)")
LIST = re.compile(r"^[ \t]*(?:[-*+] |\d+[.)] )")
UNSUPPORTED = re.compile(r"/mypdf/|<[/!]?[\w-]+[ >]|!\[|^\s*---\s*$", re.M)


def clip(text, limit, from_end=False):
    data = text.encode("utf-8")
    return (data[-limit:] if from_end else data[:limit]).decode("utf-8", errors="ignore")


def example(document, lines, line, typed, resume, block, multiline, has_closer=False):
    prefix = "\n".join((*lines[max(0, line - 24):line], typed))
    suffix = "\n".join(lines[resume:resume + 12])
    if UNSUPPORTED.search("\n".join(lines[max(line - 2, 0):min(resume + 2, len(lines))])):
        return None
    depth = 1 if block in ("list", "quote") else 0
    return {
        "document": document, "prefix": clip(prefix, 5950, from_end=True),
        "suffix": clip(suffix, 1050), "block": block, "depth": depth,
        "has_closer": has_closer, "multiline": multiline,
    }


def file_examples(document, lines):
    displayed = False
    in_code = None
    for index, line in enumerate(lines):
        fence = FENCE.match(line)
        if fence:
            marker = fence[1][0]
            if in_code is None:
                in_code = marker
            elif in_code == marker:
                in_code = None
            continue
        if in_code is not None:
            continue
        if DISPLAY.fullmatch(line):
            displayed = not displayed
            continue
        if not line.strip():
            continue

        if displayed:
            if match := ENVIRONMENT.search(line):
                end = next((i for i in range(index + 1, min(index + 14, len(lines)))
                            if f"\\end{{{match[1]}}}" in lines[i]), None)
                if end is not None and end >= index + 2:
                    yield example(document, lines, index, line[:match.end()], end + 1, "math", True, True)
            elif not line.lstrip().startswith("\\end") and len(line) >= 12 and index + 1 < len(lines):
                pivot = line.find("=") + 1
                if 4 <= pivot < len(line) - 3 and not line.rstrip().endswith("\\\\"):
                    yield example(document, lines, index, line[:pivot], index + 1, "math", False, True)
            continue

        if line.lstrip().startswith(("#", "|", "%")) or len(line.strip()) < 20:
            continue
        role = "quote" if line.lstrip().startswith(">") else "list" if LIST.match(line) else "prose"
        if line.rstrip().endswith((":", "：")):
            last, items = index + 1, 0
            while last < len(lines) and last <= index + 6:
                if LIST.match(lines[last]):
                    items += 1
                elif lines[last].strip():
                    break
                last += 1
            if items >= 2:
                yield example(document, lines, index, line, last, role, True)
        units = BODY_BREAK.split(line)
        if len(units) > 1 and len(units[0]) >= 8:
            typed = units[0].rstrip()
        elif len(line.strip()) >= 32:
            typed = line[:len(line) // 2]
        else:
            continue
        if 5 <= len(typed) < len(line):
            yield example(document, lines, index, typed, index + 1, role, False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--corpus", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    project = Path(__file__).resolve().parents[2]
    if args.output.resolve().is_relative_to(project):
        raise ValueError("Keep the generated dataset outside the repository")
    examples = []
    for path in sorted(args.corpus.rglob("*.md")):
        text = path.read_text(encoding="utf-8-sig")
        if "\x00" in text or "\ufffd" in text:
            continue
        lines = text.splitlines()
        if lines and lines[0].strip() == "---":
            end = next((i for i, line in enumerate(lines[1:], 1) if line.strip() == "---"), None)
            if end is None:
                continue
            lines = lines[end + 1:]
        records = [row for row in file_examples(path.relative_to(args.corpus).as_posix(), lines) if row]
        positive = [row for row in records if row["multiline"]]
        negative = [row for row in records if not row["multiline"]]
        keep = max(8, len(positive))
        step = max(1, len(negative) // keep)
        examples.extend(positive)
        examples.extend(negative[::step][:keep])
    with args.output.open("w", encoding="utf-8", newline="\n") as output:
        for record in examples:
            if len(features(record)) != 23:
                raise ValueError("Feature schema changed")
            output.write(json.dumps(record, ensure_ascii=False) + "\n")
    print(f"Prepared {len(examples)} examples from {len({row['document'] for row in examples})} documents")


if __name__ == "__main__":
    main()
