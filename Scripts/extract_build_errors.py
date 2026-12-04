import argparse
import locale
import os
import re
import sys


ANSI_ESCAPE_RE = re.compile(r"\x1b\[[0-?]*[ -/]*[@-~]")
ERROR_GENERATED_RE = re.compile(
    r"\b\d+\s+(?:warnings?\s+and\s+)?\d+\s+errors?\s+generated\.",
    re.IGNORECASE,
)
DIAGNOSTIC_RE = re.compile(
    r"(?:^|:)\s*(?:fatal\s+)?error:\s",
    re.IGNORECASE,
)
DIAGNOSTIC_START_RE = re.compile(
    r"^.+?:\d+(?::\d+)?:\s+(?:fatal\s+)?(?:error|warning|note):",
    re.IGNORECASE,
)
MAKE_ERROR_RE = re.compile(r"(?:mingw32-)?make(?:\[\d+\])?:\s+\*\*\*.*\bError\b")


def extract_error_sections(text):
    """Return compiler error blocks and the trailing error-generated summary."""
    lines = [ANSI_ESCAPE_RE.sub("", line).rstrip() for line in text.splitlines()]
    summary_indexes = [
        index for index, line in enumerate(lines) if ERROR_GENERATED_RE.search(line)
    ]
    if not summary_indexes:
        return ""

    blocks = []
    for index, line in enumerate(lines):
        if not DIAGNOSTIC_RE.search(line):
            continue

        end = len(lines)
        for candidate in range(index + 1, len(lines)):
            if DIAGNOSTIC_START_RE.match(lines[candidate]):
                end = candidate
                break
            if ERROR_GENERATED_RE.search(lines[candidate]):
                end = candidate
                break
        blocks.append("\n".join(lines[index:end]).rstrip())

    make_errors = [
        line for line in lines if MAKE_ERROR_RE.search(line)
    ]
    summary_lines = [lines[index] for index in summary_indexes]
    sections = blocks + summary_lines + make_errors
    return "\n\n".join(section for section in sections if section)


def read_log(path):
    with open(path, "rb") as log_file:
        data = log_file.read()

    encodings = []
    if data.startswith((b"\xff\xfe", b"\xfe\xff")):
        encodings.append("utf-16")
    if not encodings:
        encodings.extend(("utf-8-sig", locale.getpreferredencoding(False)))
    encodings.append("utf-8")

    for encoding in dict.fromkeys(encodings):
        try:
            return data.decode(encoding)
        except UnicodeDecodeError:
            continue
    return data.decode("utf-8", errors="replace")


def main():
    parser = argparse.ArgumentParser(
        description="Extract compiler error diagnostics ending in 'error generated.'"
    )
    parser.add_argument("input", nargs="?", help="Log file (default: standard input)")
    parser.add_argument(
        "-o",
        "--output",
        default="build-errors.tmp",
        help="Output .tmp file (default: build-errors.tmp)",
    )
    args = parser.parse_args()

    text = read_log(args.input) if args.input else sys.stdin.read()
    extracted = extract_error_sections(text)
    if not extracted:
        print("No 'error generated.' diagnostic was found.", file=sys.stderr)
        return 1

    output_path = os.path.abspath(args.output)
    with open(output_path, "w", encoding="utf-8", newline="\n") as output_file:
        output_file.write(extracted + "\n")
    print(output_path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
