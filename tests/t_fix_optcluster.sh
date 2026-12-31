# Targeted regression tests for builtin option-cluster parsing (opt_next):
# combined clusters, `--' terminator, lone `-', invalid options, and
# option arguments consumed from the following word.

command -- echo cmd_dashdash
command -v echo
command -pv true >/dev/null && echo cmd_pv_ok
command -Z 2>/dev/null; echo command_bad=$?

type -- echo >/dev/null && echo type_dashdash_ok
type -tf echo >/dev/null 2>&1; echo type_tf=$?
type -Z 2>/dev/null; echo type_bad=$?

shopt -q login_shell; echo shopt_q=$?
shopt -su expand_aliases 2>/dev/null; echo shopt_su=$?
shopt -Z 2>/dev/null; echo shopt_bad=$?
shopt -s expand_aliases
shopt -q expand_aliases; echo shopt_set=$?
shopt -u expand_aliases
shopt -q expand_aliases; echo shopt_unset=$?

hash -r
hash -p /bin/true my_true
hash -t my_true
hash -Z 2>/dev/null; echo hash_bad=$?

cd -- . && echo cd_dashdash_ok
cd -L -P -- . && echo cd_cluster_ok
cd -Z 2>/dev/null; echo cd_bad=$?

disown -Z 2>/dev/null; echo disown_bad=$?
enable -Z 2>/dev/null; echo enable_bad=$?
help -Z 2>/dev/null; echo help_bad=$?
suspend -Z 2>/dev/null; echo suspend_bad=$?
jobs -Z 2>/dev/null; echo jobs_bad=$?
wait -Z 2>/dev/null; echo wait_bad=$?

# `-n' and `-f' combined around a job: wait -f is accepted, -n picks the job.
(exit 3) &
wait -nf; echo wait_nf=$?

# exec -a consumes the next word and continues scanning the same cluster.
(exec -a custom_name true); echo exec_a=$?
(exec -la custom_name true); echo exec_la=$?
(exec -Z true 2>/dev/null); echo exec_bad=$?

# A lone `-' is an operand, not an option cluster (cd - uses OLDPWD).
cd - >/dev/null 2>&1; echo cd_lone_operand=$?
echo done
