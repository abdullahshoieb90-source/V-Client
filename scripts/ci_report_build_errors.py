#!/usr/bin/env python3
"""Turn a Gradle build log into GitHub Actions annotations.

The complete job log lives on blob storage that is not always reachable (CI
viewers, mirrors and some sandboxed tooling cannot download it). Annotations on
the other hand are served by the regular GitHub REST API, so publishing the
interesting parts of the build output as annotations keeps a failed build
debuggable without downloading the raw log.

Usage: ci_report_build_errors.py <gradle-log> [--tail-lines N]

The script never fails the job on its own: it only reports, and always exits 0.
"""

from __future__ import annotations

import argparse
import os
import re
import sys

ANSI_ESCAPE = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
PROGRESS_LINE = re.compile(r"^\s*(<+|-+|>+|=+|-{10,})\s*$")
DOWNLOAD_LINE = re.compile(r"^\s*(Download|Downloading)\s+")

# A Gradle failure block runs from the banner until the summary line.
FAILURE_START = "FAILURE: Build failed with an exception."
FAILURE_SECTION_END = ("* Try:", "* Exception is:", "* Get more help at")

CAUSE_PATTERNS = (
    re.compile(r"^e: .*"),  # Kotlin compiler errors
    re.compile(r"^w: unable to resolve.*"),
    re.compile(r"^error: .*"),  # javac / clang errors
    re.compile(r"^CMake Error.*"),
    re.compile(r"^CMake Error at .*"),
    re.compile(r"^> Task .* FAILED\s*$"),
    re.compile(r"^Execution failed for task .*"),
    re.compile(r"^A problem occurred (configuring|evaluating) .*"),
    re.compile(r"^BUILD FAILED\b"),
)

MAX_ANNOTATIONS = 8
MAX_ANNOTATION_CHARS = 4000
MAX_CONTEXT_LINES = 4


def clean(raw: str) -> list[str]:
    """Drop ANSI codes, progress bars and download noise."""
    lines = []
    for line in raw.splitlines():
        line = ANSI_ESCAPE.sub("", line).rstrip()
        if not line.strip():
            lines.append("")
            continue
        if PROGRESS_LINE.match(line) or DOWNLOAD_LINE.match(line):
            continue
        lines.append(line)
    # Collapse runs of blank lines.
    cleaned: list[str] = []
    for line in lines:
        if line == "" and (not cleaned or cleaned[-1] == ""):
            continue
        cleaned.append(line)
    while cleaned and cleaned[-1] == "":
        cleaned.pop()
    return cleaned


def failure_blocks(lines: list[str]) -> list[str]:
    """Extract every "* What went wrong:" block from the log."""
    blocks: list[str] = []
    index = 0
    while index < len(lines):
        if lines[index].strip() == FAILURE_START:
            block = [lines[index]]
            index += 1
            # Everything up to the end of the failure report belongs together.
            while index < len(lines):
                line = lines[index]
                block.append(line)
                index += 1
                if line.strip().startswith(FAILURE_SECTION_END):
                    break
                if line.strip() == FAILURE_START:
                    index -= 1
                    break
            blocks.append("\n".join(block).strip())
        else:
            index += 1
    return blocks


def cause_lines(lines: list[str]) -> list[str]:
    """Collect compiler/CMake/task-failure lines with a little context."""
    collected: list[str] = []
    seen: set[int] = set()
    for position, line in enumerate(lines):
        if position in seen:
            continue
        if not any(pattern.match(line.strip()) for pattern in CAUSE_PATTERNS):
            continue
        start = max(0, position - MAX_CONTEXT_LINES)
        end = min(len(lines), position + MAX_CONTEXT_LINES + 1)
        chunk = "\n".join(lines[start:end]).strip()
        if chunk:
            collected.append(chunk)
            seen.update(range(start, end))
    return collected


def escape(message: str) -> str:
    return message.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")


def chunk(message: str, limit: int = MAX_ANNOTATION_CHARS) -> list[str]:
    if len(message) <= limit:
        return [message]
    pieces: list[str] = []
    current: list[str] = []
    current_len = 0
    for line in message.splitlines():
        addition = len(line) + 1
        if current and current_len + addition > limit:
            pieces.append("\n".join(current))
            current = []
            current_len = 0
        current.append(line)
        current_len += addition
    if current:
        pieces.append("\n".join(current))
    return pieces


def emit(title: str, message: str, stream=sys.stdout) -> int:
    count = 0
    for piece in chunk(message):
        if not piece.strip():
            continue
        if count >= MAX_ANNOTATIONS:
            break
        stream.write(f"::error title={escape(title)}::{escape(piece)}\n")
        count += 1
    return count


def write_summary(sections: list[tuple[str, str]]) -> None:
    path = os.environ.get("GITHUB_STEP_SUMMARY")
    if not path:
        return
    with open(path, "a", encoding="utf-8") as handle:
        for title, body in sections:
            handle.write(f"### {title}\n\n```\n{body}\n```\n\n")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", help="Path to the captured Gradle output.")
    parser.add_argument(
        "--tail-lines",
        type=int,
        default=60,
        help="How many trailing log lines to publish as a fallback (default: 60).",
    )
    args = parser.parse_args()

    try:
        with open(args.log, encoding="utf-8", errors="replace") as handle:
            raw = handle.read()
    except OSError as error:
        print(f"::warning::Could not read {args.log}: {error}")
        return 0

    lines = clean(raw)
    if not lines:
        print(f"::warning::{args.log} is empty; no build output was captured.")
        return 0

    sections: list[tuple[str, str]] = []
    blocks = failure_blocks(lines)
    if blocks:
        sections.append(("Gradle failure report", "\n\n".join(blocks)))

    causes = cause_lines(lines)
    if causes:
        sections.append(("Compiler / task errors", "\n\n".join(causes)))

    if not sections:
        tail = "\n".join(lines[-args.tail_lines :])
        sections.append(("Tail of the build log", tail))

    published = 0
    for title, body in sections:
        published += emit(f"V-Client build: {title}", body)

    if published == 0:
        # Nothing structured was found; still surface the tail of the log.
        published += emit(
            "V-Client build: tail of the build log",
            "\n".join(lines[-args.tail_lines :]),
        )

    write_summary(sections)
    print(f"Published {published} annotation(s) from {args.log}.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
