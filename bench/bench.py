#!/usr/bin/env python3
import json, os, statistics, subprocess, sys, time

BASE = os.path.dirname(os.path.abspath(__file__))
EVIL = os.environ.get("EVIL", os.path.join(BASE, "..", "build", "pgo", "use", "evil"))
BASH = os.environ.get("BASH", "/usr/bin/bash")

# (name, arg-count, iterations)
WORKLOADS = {
    "startup":       (["-c", ":"], 150),
    "parse_noop":    (["parse_noop.sh"], 9),
    "loop_colon":    (["loop_colon.sh"], 7),
    "while_test":    (["while_test.sh"], 7),
    "arith":         (["arith.sh"], 1),
    "brace_seq":     (["brace_seq.sh"], 3),
    "brace_combo":   (["brace_combo.sh"], 4),
    "param":         (["param.sh"], 4),
    "pattern":       (["pattern.sh"], 4),
    "cond":          (["cond.sh"], 2),
    "printf":        (["printf.sh"], 2),
    "echo_var":      (["echo_var.sh"], 1),
    "array":         (["array.sh"], 2),
    "assoc":         (["assoc.sh"], 4),
    "func":          (["func.sh"], 4),
    "subst":         (["subst.sh"], 1),
    "subshell":      (["subshell.sh"], 1),
    "read":          (["read.sh"], 4),
    "redir":         (["redir.sh"], 4),
}

def cmd(shell, args):
    out = [shell]
    for a in args:
        out.append(os.path.join(BASE, "workloads", a) if a.endswith(".sh") else a)
    return out

CORES = {EVIL: os.environ.get("EVIL_CORE", "2"),
         BASH: os.environ.get("BASH_CORE", "0")}  # keep the two shells on separate cores

def run(shell, args):
    t0 = time.perf_counter_ns()
    p = subprocess.run(["taskset", "-c", CORES.get(shell, "2")] + cmd(shell, args), stdin=subprocess.DEVNULL,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    dt = (time.perf_counter_ns() - t0) / 1e6
    if p.returncode != 0:
        raise RuntimeError(f"{shell} {args}: rc={p.returncode} stderr={p.stderr[:300]!r}")
    return dt

def bench_one(name, shell, args, iters):
    run(shell, args)  # warmup
    one = run(shell, args)
    if 0.5 < one < 10:  # short workload: more samples for a stable median
        iters = min(max(iters, int(iters * 10 / one)), 60)
    samples = [run(shell, args) for _ in range(iters)]
    return {
        "min_ms": min(samples),
        "median_ms": statistics.median(samples),
        "mean_ms": statistics.mean(samples),
        "samples_ms": samples,
    }

def startup_ms(shell):
    """median cost of `shell -c :`: the floor every workload pays."""
    args = WORKLOADS["startup"][0]
    run(shell, args)  # warmup
    return statistics.median(run(shell, args) for _ in range(30))

def main():
    args = sys.argv[1:]
    save = True
    if "--no-save" in args:
        save = False
        args = [a for a in args if a != "--no-save"]
    only = args or list(WORKLOADS)
    e0 = startup_ms(EVIL)
    b0 = startup_ms(BASH)
    print(f"startup baseline evil={e0:.2f}ms bash={b0:.2f}ms", flush=True)
    out = {}
    for name in only:
        args_, iters = WORKLOADS[name]
        e = bench_one(name, EVIL, args_, iters)
        b = bench_one(name, BASH, args_, iters)
        ratio = e["median_ms"] / b["median_ms"]
        adj_e = max(e["median_ms"] - e0, 0.0)
        adj_b = max(b["median_ms"] - b0, 0.0)
        aratio = adj_e / adj_b if adj_b > 0 else float("inf")
        if name == "startup":
                aratio = ratio  # it is the baseline itself
        out[name] = {"evil": e, "bash": b, "ratio": ratio, "adjusted_ratio": aratio}
        print(f"{name:12s} evil={e['median_ms']:8.2f}ms bash={b['median_ms']:8.2f}ms "
              f"ratio={ratio:5.2f}x adj={aratio:5.2f}x "
              f"({'evil slower' if ratio > 1 else 'evil faster'})", flush=True)
    if not save:
        return
    # os.makedirs(os.path.join(BASE, "results"), exist_ok=True)
    # path = os.path.join(BASE, "results", "timing.json")
    # json.dump(out, open(path, "w"), indent=2)
    # print("saved", path)

if __name__ == "__main__":
    main()
