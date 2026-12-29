#!/usr/bin/env python3
"""read -s interrupted by a control-flow trap must restore terminal echo."""

import os
import signal
import sys
import time

from pty_harness import Session


def main():
    if len(sys.argv) != 2:
        return 2
    session = Session(sys.argv[1])
    try:
        session.command("f(){ trap 'return 0' USR1; read -s x; echo after=$?; }")
        session.sendline("f")
        time.sleep(0.2)
        os.kill(session.child.pid, signal.SIGUSR1)
        session.expect_prompt(timeout=5)
        out = session.marked_output(
            'printf "$PTY_BEGIN%s$PTY_END" "$(stty -a | tr \' \' \'\\n\' | grep -qx echo && echo ECHO_ON || echo ECHO_OFF)"'
        )
        status = session.exit(0)
    finally:
        session.cleanup()
    if out.strip() != "ECHO_ON" or status != 0:
        print(f"FAIL t_fix_read_s_flow.py out={out!r} status={status}")
        return 1
    print("PASS t_fix_read_s_flow.py")
    return 0


if __name__ == "__main__":
    sys.exit(main())
