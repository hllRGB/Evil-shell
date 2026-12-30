#!/usr/bin/env python3
"""Run the oils spec cases differentially: bash vs evil.

usage: run_oils_spec.py <evil-binary> [oils-dir] [spec-file...]

Each case is the shell code following a `#### name` line in
spec/*.test.sh. A case passes when bash and evil produce the same
stdout and exit status. Cases where bash itself times out are skipped.
stderr is ignored (the shells word diagnostics differently).

Cases run in parallel (OILS_JOBS overrides the worker count).
"""
import concurrent.futures
import glob
import os
import shutil
import subprocess
import sys
import tempfile

TIMEOUT = float(os.environ.get("OILS_TIMEOUT", "5"))
JOBS = int(os.environ.get("OILS_JOBS", os.cpu_count() or 4))
TOP = int(os.environ.get("OILS_TOP", "15"))

# Adapted cases for behavior we deliberately do not match. The original
# oils tree is never modified: tests/adapted/<spec>/<case>.sh replaces the
# case body at run time.
ADAPTED_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "adapted")


def adapted_code(path, name):
    f = os.path.join(ADAPTED_DIR, os.path.basename(path), name.replace("/", "_") + ".sh")
    if not os.path.exists(f):
        return None
    with open(f) as h:
        return h.read()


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


def run_case(job):
    """Returns (path, name, kind, reason, adapted); kind is pass/skip/fail."""
    path, name, code, evil, bash, specbin, oils, work, adapted = job
    if self_skips_bash(code):
        return path, name, "skip", None, adapted
    # both shells run the same script path (the cases may print $0)
    d = tempfile.mkdtemp(dir=work)
    script = os.path.join(d, "case.sh")
    with open(script, "w") as f:
        f.write(code)
    base = dict(os.environ)
    base["PATH"] = specbin + ":" + base.get("PATH", "")
    base["REPO_ROOT"] = oils
    base["LC_ALL"] = "C"
    base["LANG"] = "C"
    base["HOME"] = d
    base["TMP"] = d
    base["SH"] = bash
    brc, bout = run(bash, script, d, base)
    if brc is None:
        return path, name, "skip", None, adapted
    shutil.rmtree(d)
    os.makedirs(d)
    with open(script, "w") as f:
        f.write(code)
    base["SH"] = evil
    erc, eout = run(evil, script, d, base)
    if erc is None:
        return path, name, "fail", "timeout", adapted
    if brc == erc and bout == eout:
        return path, name, "pass", None, adapted
    return path, name, "fail", f"status {brc} vs {erc}", adapted


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    evil = os.path.abspath(sys.argv[1])
    if len(sys.argv) > 2:
        oils = sys.argv[2]
    else:
        oils = os.path.join(os.path.dirname(os.path.abspath(__file__)), "oils")
    files = sys.argv[3:] or sorted(glob.glob(os.path.join(oils, "spec", "*.test.sh")))
    bash = shutil.which("bash")
    if not bash:
        sys.exit("bash not found")
    specbin = os.path.join(oils, "spec", "bin")
    work = tempfile.mkdtemp(prefix="oils-spec-")

    jobs = []
    for path in files:
        if is_terminal_only(path) or is_ysh(path):
            continue
        for name, code in cases(path):
            ad = adapted_code(path, name)
            jobs.append(
                (path, name, ad if ad is not None else code,
                 evil, bash, specbin, oils, work, ad is not None)
            )

    npass = nfail = nskip = nadapt = 0
    fails = []
    per_file = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=JOBS) as ex:
        for path, name, kind, why, adapted in ex.map(run_case, jobs):
            if adapted:
                nadapt += 1
            if kind == "skip":
                nskip += 1
            elif kind == "pass":
                npass += 1
                ok, bad = per_file.get(path, (0, 0))
                per_file[path] = (ok + 1, bad)
            else:
                nfail += 1
                ok, bad = per_file.get(path, (0, 0))
                per_file[path] = (ok, bad + 1)
                fails.append((path, name, why))
    shutil.rmtree(work, ignore_errors=True)
    adapted_note = f" ADAPTED={nadapt}" if nadapt else ""
    print(f"oils spec: PASS={npass} FAIL={nfail} SKIP={nskip}{adapted_note}")
    for path, name, why in fails[:60]:
        print(f"FAIL {os.path.basename(path)} :: {name} ({why})")
    ranked = sorted(per_file.items(), key=lambda kv: -kv[1][1])
    print("-- worst files --")
    for path, (ok, bad) in ranked[:TOP]:
        print(f"{bad:4d} fail / {ok + bad:4d}  {os.path.basename(path)}")
    strict = os.environ.get("OILS_STRICT", "0") == "1"
    sys.exit(0 if (nfail == 0 or not strict) else 1)


if __name__ == "__main__":
    main()
