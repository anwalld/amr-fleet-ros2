#!/usr/bin/env python3
"""列出压测中途退出的进程（acceptance-suite-rework specs：压测期间进程不得中途退出）。

用法：scripts/stress_process_exits.py <launch.log>
关栈之前的 "process has died" 和 "process has finished cleanly" 都算中途退出。关栈从压测脚本写的
标记开始；没有标记的旧日志退而用第一条 signal_handler 行，两者都没有时整份日志都算关栈之前。
退出码：0 = 没有，1 = 有（逐行打印进程名与方式），2 = 日志读不到或为空，判断不了。
"""
import re
import sys
from pathlib import Path

STOP_MARKER = "[stress] stopping stack"
SIGNAL_LINE = "signal_handler(SIGINT/SIGTERM)"
LAUNCH_FAILURE = re.compile(r"^\[stress\] ros2 launch (?:exited before shutdown|killed) rc=\d+$")
WRAPPER_KILLED = re.compile(r"\bKilled[ \t]+(?:setsid[ \t]+)?(?:\S*/)?ros2[ \t]+launch(?:\s|$)")
EXIT_LINE = re.compile(
    r"\[([^\[\]]+)\]: process has (died \[.*?exit code (-?\d+)|finished cleanly)")


def early_exits(lines):
    stop = len(lines)
    for mark in (STOP_MARKER, SIGNAL_LINE):
        found = next((i for i, line in enumerate(lines) if mark in line), None)
        if found is not None:
            stop = found
            break
    exits = []
    for line in lines[:stop]:
        match = EXIT_LINE.search(line)
        if match:
            name, _, code = match.groups()
            exits.append(f"{name} exit={code or 0}")
    return exits


def exit_issues(lines, wrapper_lines=()):
    issues = early_exits(lines)
    issues.extend(line for line in lines if LAUNCH_FAILURE.search(line))
    stop = next((i for i, line in enumerate(lines) if STOP_MARKER in line), None)
    if stop is not None and not any(
        "signal_handler" in line or "finished cleanly" in line for line in lines[stop + 1:]
    ):
        issues.append("no clean shutdown acknowledgement after stopping stack")
    issues.extend(line for line in wrapper_lines if WRAPPER_KILLED.search(line))
    return issues


def main():
    try:
        with open(sys.argv[1], errors="replace") as log:
            lines = log.read().split("\n")
    except OSError as error:
        print(f"launch.log unreadable: {error.strerror}")
        return 2
    if not any(lines):
        print("launch.log empty")
        return 2
    wrapper = Path(sys.argv[1]).with_name("wrapper.log")
    try:
        wrapper_lines = wrapper.read_text(errors="replace").splitlines()
    except FileNotFoundError:
        wrapper_lines = []
    except OSError as error:
        print(f"wrapper.log unreadable: {error.strerror}")
        return 2
    exits = exit_issues(lines, wrapper_lines)
    for item in exits:
        print(item)
    return 1 if exits else 0


if __name__ == "__main__":
    sys.exit(main())
