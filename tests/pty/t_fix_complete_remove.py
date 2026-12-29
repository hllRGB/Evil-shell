#!/usr/bin/env python3
"""Removing a completion spec from its function must not crash completion."""

import sys

from pty_harness import Session


def main():
    if len(sys.argv) != 2:
        return 2
    session = Session(sys.argv[1])
    try:
        session.command("_f(){ complete -r cmd; COMPREPLY=(hello); }")
        session.command("complete -F _f -C 'printf x' cmd")
        session.send("cmd h\t")
        session.sendline("")
        session.expect_prompt(timeout=5)
        out = session.marked_output('printf "$PTY_BEGIN%s$PTY_END" "ok"')
        status = session.exit(0)
    finally:
        session.cleanup()
    if out.strip() != "ok" or status != 0:
        print(f"FAIL t_fix_complete_remove.py out={out!r} status={status}")
        return 1
    print("PASS t_fix_complete_remove.py")
    return 0


if __name__ == "__main__":
    sys.exit(main())
