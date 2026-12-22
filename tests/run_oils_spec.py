#!/usr/bin/env python3
"""Run the oils spec cases differentially: bash vs evil.

usage: run_oils_spec.py <evil-binary> [oils-dir] [spec-file...]

Each case is the shell code following a `#### name` line in
spec/*.test.sh. A case passes when bash and evil produce the same
stdout and exit status. Cases where bash itself times out are skipped.
stderr is ignored (the shells word diagnostics differently).
"""
import glob
import os
import shutil
import subprocess
import sys
import tempfile

TIMEOUT = float(os.environ.get("OILS_TIMEOUT", "5"))


def cases(path):
    name = None
    code = []
    with open(path, errors="replace") as f:
        for line in f:
            if line.startswith("#### "):
                if name and code:
                    yield name, "".join(code)
                name = line[5:].strip()
                code = []
            elif name is not None:
                if line.startswith("## "):
                    if code:
                        yield name, "".join(code)
                        name = None
                        code = []
                else:
                    code.append(line)
    if name and code:
        yield name, "".join(code)


def self_skips_bash(code):
    """Cases that exit early when $SH is bash cannot be compared against it."""
    head = "\n".join(code.splitlines()[:3])
    return "case $SH in" in head and "bash" in head and "exit" in head


def is_terminal_only(path):
    with open(path, errors="replace") as f:
        head = f.read(4096)
    return "## suite: needs-terminal" in head or os.path.basename(path).startswith("ble-")


def is_ysh(path):
    """YSH tests use YSH syntax: not a bash-compatibility target."""
    with open(path, errors="replace") as f:
        head = f.read(4096)
    return "## suite: ysh" in head or os.path.basename(path).startswith("ysh-")


def run(sh, script, cwd, env):
    try:
        p = subprocess.run(
            [sh, script],
            cwd=cwd,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            timeout=TIMEOUT,
        )
        return p.returncode, p.stdout
    except subprocess.TimeoutExpired:
        return None, b""


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    evil = os.path.abspath(sys.argv[1])
    oils = sys.argv[2] if len(sys.argv) > 2 else "/mnt/data/git/oils"
    files = sys.argv[3:] or sorted(glob.glob(os.path.join(oils, "spec", "*.test.sh")))
    bash = shutil.which("bash")
    if not bash:
        sys.exit("bash not found")
    specbin = os.path.join(oils, "spec", "bin")
    work = tempfile.mkdtemp(prefix="oils-spec-")
    npass = nfail = nskip = 0
    fails = []
    per_file = {}
    for path in files:
        if is_terminal_only(path) or is_ysh(path):
            continue
        for name, code in cases(path):
            if self_skips_bash(code):
                nskip += 1
                continue
            d1 = tempfile.mkdtemp(dir=work)
            d2 = tempfile.mkdtemp(dir=work)
            script = os.path.join(d1, "case.sh")
            with open(script, "w") as f:
                f.write(code)
            script2 = os.path.join(d2, "case.sh")
            shutil.copyfile(script, script2)
            base = dict(os.environ)
            base["PATH"] = specbin + ":" + base.get("PATH", "")
            base["REPO_ROOT"] = oils
            base["LC_ALL"] = "C"
            base["LANG"] = "C"
            base["HOME"] = d1
            base["TMP"] = d1
            base["SH"] = bash
            brc, bout = run(bash, script, d1, base)
            if brc is None:
                nskip += 1
                continue
            base["HOME"] = d2
            base["TMP"] = d2
            base["SH"] = evil
            erc, eout = run(evil, script2, d2, base)
            if erc is None:
                nfail += 1
                fails.append((path, name, "timeout"))
            elif brc == erc and bout == eout:
                npass += 1
                per_file[path] = per_file.get(path, (0, 0))
                per_file[path] = (per_file[path][0] + 1, per_file[path][1])
            else:
                nfail += 1
                per_file[path] = per_file.get(path, (0, 0))
                per_file[path] = (per_file[path][0], per_file[path][1] + 1)
                fails.append((path, name, f"status {brc} vs {erc}"))
    shutil.rmtree(work, ignore_errors=True)
    print(f"oils spec: PASS={npass} FAIL={nfail} SKIP={nskip}")
    for path, name, why in fails[:60]:
        print(f"FAIL {os.path.basename(path)} :: {name} ({why})")
    ranked = sorted(per_file.items(), key=lambda kv: -kv[1][1])
    print("-- worst files --")
    for path, (ok, bad) in ranked[:15]:
        print(f"{bad:4d} fail / {ok + bad:4d}  {os.path.basename(path)}")
    strict = os.environ.get("OILS_STRICT", "0") == "1"
    sys.exit(0 if (nfail == 0 or not strict) else 1)


if __name__ == "__main__":
    main()
