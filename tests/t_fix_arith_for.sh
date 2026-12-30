# Arith-for requires exactly three semicolon-separated fields.

"$BASH" -c 'for ((i=0; i<2; i++)); do echo ok$i; done'
echo "valid=$?"
"$BASH" -c 'for ((i=0; ; )); do echo empty; break; done'
echo "empty=$?"
"$BASH" -c 'for ((i=0; "i < 2"; i++)); do echo q$i; done'
echo "quoted=$?"

"$BASH" -c 'for ((i=0)); do echo bad; break; done'; echo "one=$?"
"$BASH" -c 'for ((i=0; i<2)); do echo bad; done'; echo "two=$?"
"$BASH" -c 'for ((i=0; "i < 2")); do echo bad; done'; echo "quoted_two=$?"
"$BASH" -c 'for ((i=0; i<1; i++; )); do echo bad; done'; echo "extra=$?"

# Arithmetic errors in init/cond/step stop the loop with status 1.
"$BASH" -c 'for ((i=2/0; i<4; i++)); do echo bad; done; echo "init_err=$?"'
"$BASH" -c 'for ((j=; ;)); do echo bad; done; echo "empty_init=$?"'
"$BASH" -c 'for ((i=0; 4/0; i++)); do echo bad; done; echo "cond_err=$?"'
"$BASH" -c 'for ((i=0; i<2; 7++)); do echo $i; done; echo "step_err=$?"'

# Nested shell constructs hide ')' from the arithmetic-for header scan.
"$BASH" -c 'for (( $(case x in x) esac);; )); do break; done; echo "cmdsub=$?"'
"$BASH" -c 'for (( ${ case x in x) esac; };; )); do break; done; echo "funsub=$?"'
"$BASH" -c 'for (( $(case x in x) echo ";" >/dev/null;; esac);; )); do break; done; echo "sub_semi=$?"'

# Header expansion must not accumulate scratch memory across iterations.
rss_kb() {
  local k v rest
  while read -r k v rest; do
    if [ "$k" = "VmRSS:" ]; then
      printf '%s\n' "$v"
      return
    fi
  done < "/proc/$$/status"
}
if [ -n "${ASAN_OPTIONS-}" ] || grep -q 'libclang_rt.asan\|libasan' "/proc/$$/maps"; then
  # ASan quarantine retains the per-iteration heap string frees.
  echo "header_rss_leak=no"
else
  before=$(rss_kb)
  for ((i=0; "i < 100000"; i++)); do :; done
  after=$(rss_kb)
  if [ $((after - before)) -gt 8192 ]; then
    echo "header_rss_leak=yes"
  else
    echo "header_rss_leak=no"
  fi
fi

echo "Execution finish:t_fix_arith_for.sh"
