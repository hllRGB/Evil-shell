#!/usr/bin/env python3
"""fc must quote the temporary path and not execute TMPDIR metacharacters."""

import sys

from pty_harness import Session


def main():
    if len(sys.argv) != 2:
        return 2
    session = Session(sys.argv[1])
    try:
        session.command('mkdir -p "$HOME/x; touch pwned ;#"')
        session.command('TMPDIR="$HOME/x; touch pwned ;#"')
        session.command("echo history-entry")
        session.command("fc -e true -1 >/dev/null 2>&1")
        out = session.marked_output(
            'printf "$PTY_BEGIN%s$PTY_END" "$(test -e pwned && echo PWNED || echo SAFE)"'
        )
        status = session.exit(0)
    finally:
        session.cleanup()
    if out.strip() != "SAFE" or status != 0:
        print(f"FAIL t_fix_fc_tmpdir.py out={out!r} status={status}")
        return 1
    print("PASS t_fix_fc_tmpdir.py")
    return 0


if __name__ == "__main__":
    sys.exit(main())
