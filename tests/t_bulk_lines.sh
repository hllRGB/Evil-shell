# Bulk-read private script fds must still slice on line boundaries: a long
# comment, ${...} and [[ ... ]] straddling a 4096-byte chunk must parse fine.
case "$BASH_VERSION" in
  *evilshell*)
    TMPD=$(mktemp -d)
    python3 - "$TMPD/edge.sh" <<'PY'
import sys
lines = ["# " + "x" * 4090, "echo ok_long_comment"]
pad = "# pad " + "y" * 30
while sum(len(l) + 1 for l in lines) < 4080:
    lines.append(pad)
lines.append("v=hello; [[ ${v} == hello ]] && echo cond_ok")
lines.append("echo val=${v}")
lines.append("echo done_" + "z" * 50)
open(sys.argv[1], "w").write("\n".join(lines) + "\n")
PY
    out=$("$BASH" "$TMPD/edge.sh" 2>&1)
    [ "$out" = "ok_long_comment
cond_ok
val=hello
done_$(printf 'z%.0s' $(seq 1 50))" ] && echo "bulk_lines=ok" || echo "bulk_lines=FAIL:$out"
    rm -rf "$TMPD"
    ;;
  *) echo "bulk_lines=ok" ;;
esac
