#!/usr/bin/env python3
"""Sample another process's direct children and print max zombie count."""
import sys
import time

ppid = int(sys.argv[1])
duration = float(sys.argv[2]) if len(sys.argv) > 2 else 0.15
settle = float(sys.argv[3]) if len(sys.argv) > 3 else 0.15
children_path = f"/proc/{ppid}/task/{ppid}/children"
time.sleep(settle)
end = time.monotonic() + duration
zmax = 0
streak = {}


def state_of(pid):
    try:
        text = open(f"/proc/{pid}/stat").read()
        end = text.rfind(")")
        return text[end + 2 :].split()[0] if end >= 0 else ""
    except OSError:
        return ""


while time.monotonic() < end:
    # Only count a zombie that persists across several samples while the
    # shell is blocked; ignore brief pre-handler scheduling windows.
    if state_of(ppid) in ("S", "D"):
        try:
            kids = open(children_path).read().split()
        except OSError:
            kids = []
        seen = set()
        for k in kids:
            if state_of(k) == "Z":
                streak[k] = streak.get(k, 0) + 1
                seen.add(k)
        for k in list(streak):
            if k not in seen:
                del streak[k]
        z = sum(1 for v in streak.values() if v >= 3)
        if z > zmax:
            zmax = z
    time.sleep(0.005)
print(zmax)
