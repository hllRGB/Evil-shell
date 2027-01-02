// vim: set sw=8 ts=8 et:
#include "exec.h"

#include "arith.h"
#include "astcopy.h"
#include "builtins.h"
#include "cond.h"
#include "evil_readline.h"
#include "expand.h"
#include "parser.h"
#include "pattern.h"

static shell* nullable g_sig_shell;

/* stack of active redirect saves, so exception unwinding can restore them.
 * Values are stored by copy: longjmp can leave frames whose locals held the
 * original redir_save, so a pointer into that stack would dangle. */
typedef struct redir_save_entry {
        redir_save sv;
        const redir_save* owner;
} redir_save_entry;

static redir_save_entry* nullable g_save_stack;

static int g_save_cap;

static void rethrow(shell* nonnull sh) NORETURN;

static char* nonnull command_to_text(const command* nullable c);

static void exn_push_child(shell* nonnull sh, exn_frame* nonnull f);

static void child_run(shell* nonnull sh, command* nonnull c, int in_fd, int out_fd,
                      int pipe_element) NORETURN;

/* ================= external commands ================= */

/* ---- command hash table ---- */
static char* nullable search_path_exec(shell* nonnull sh, const char* nonnull cmd);

static void exec_command_vector(shell* nonnull sh, char* nullable* nonnull argv, char* nullable* nonnull envp) NORETURN;

/* ENOEXEC: bash re-executes itself with the file as a script, so the
 * script sees a fresh shell (only the exported environment). */
static void run_script_child(shell* nonnull sh, const char* nonnull path, char* nullable* nonnull argv, char* nullable* nonnull envp) NORETURN;

static int procsub_mark(shell* nonnull sh);

static void procsub_close(shell* nonnull sh, int mark);

/* close an fd stored as text only when it is a valid non-negative integer */
static void close_fd_text(const char* nullable s)
{
        intmax_t v = 0;
        if (s && sh_parse_int(s, 10, 0, INT_MAX, &v))
                close((int)v);
}

/* ================= traps ================= */

static void install_signal_trap(shell* nonnull sh, int sig, const char* nullable action);

static void trap_handler(int sig);

/* DEBUG trap: runs before each simple command with $1 = line number */
static int exec_text_at(shell* nonnull sh, const char* nonnull text, int line_base);

static int run_debug_trap(shell* nonnull sh, int line);

static int exec_simple(shell* nonnull sh, command* nonnull c);

/* restore the scratch arena to CP; with EVIL_DEBUG_ARENA the discarded
 * bytes are poisoned first so stale pointers do not read old data */
static void scratch_restore(shell* nonnull sh, arena_checkpoint cp);

static int exec_node_inner(shell* nonnull sh, command* nonnull c);

/* ================= public entry ================= */

static int exec_text_core(shell* nonnull sh, const char* nonnull text);

static hot_var hv_underscore = {NULL, 0};

static hot_var hv_subshell = {NULL, 0};

/* signals a forked child resets before running its own commands */
static const int child_sigs[] = {SIGINT, SIGQUIT, SIGTERM, SIGPIPE, SIGTSTP, SIGTTIN, SIGTTOU};

static const int fatal_sigs[] = {SIGHUP, SIGINT, SIGQUIT, SIGTERM};

static int g_save_n; /* active redirect-save depth (defined with the stack below) */

/* Hot variable pointers: names touched by every command are resolved once
 * per variable generation instead of hashing and walking the scope chain
 * each time.  var_generation() moves whenever a cached var* may go stale
 * (creation, removal, scope free), so a matching generation means the
 * cached pointer still resolves to the same binding. */

static hot_var hv_pipestatus = {NULL, 0};

static unsigned func_hash_bucket(const char* nonnull name)
{
        unsigned h = 5381;
        for (const unsigned char* p = (const unsigned char*)name; *p; p++)
                h = ((h << 5) + h) ^ *p;
        return h & (FUNC_HASH_BUCKETS - 1);
}

static var* nonnull hot_var_get(var_scope* nonnull scope, hot_var* nonnull hv, const char* nonnull name)
{
        var* nullable v = hv->v;
        if (!v || hv->gen != var_generation() || (v->attrs & V_NAMEREF)) {
                v = var_set(scope, name);
                hv->v = v;
                hv->gen = var_generation();
        }
        return v;
}

/* a registered process-substitution fd is being reused as a redirect target */
static void procsub_forget(shell* nonnull sh, int fd)
{
        for (int i = 0; i < sh->ec.procsub_n; i++) {
                if (sh->ec.procsub_fds[i] == fd) {
                        sh->ec.procsub_fds[i] = sh->ec.procsub_fds[--sh->ec.procsub_n];
                        return;
                }
        }
}

static void rethrow(shell* nonnull sh)
{
        if (!sh->xs.exn)
                exit(sh->xs.exn_kind == EXN_EXIT ? sh->xs.exn_code : (sh->xs.exn_code ? sh->xs.exn_code : 1));
        longjmp(sh->xs.exn->jb, 1);
}

/* Run a trap action through the shared input stack. Exceptions that the
 * action leaves behind are rethrown to the trap's caller, as before. */
static int run_trap_text(shell* nonnull sh, const char* nonnull text)
{
        input_source* nullable limit = sh->ps.input;
        int save_line = sh->ps.current_line;
        /* the action is its own input unit; the ERR trap still reports the
         * triggering line through trap_lineno */
        sh->ps.current_line = 1;
        input_push_string(&sh->ps.input, text, strlen(text));
        int st = sh_run_input(sh, limit);
        while (sh->ps.input != limit)
                input_pop(&sh->ps.input);
        sh->ps.current_line = save_line;
        if (sh->xs.exn_kind != EXN_NONE && sh->xs.exn_kind != EXN_ARITH &&
            sh->xs.exn_kind != EXN_ABORT)
                rethrow(sh);
        return st;
}

static int exn_status(shell* nonnull sh)
{
        switch (sh->xs.exn_kind) {
        case EXN_EXIT:
        case EXN_ERREXIT:
        case EXN_FATAL:
        case EXN_EXPAND:
        case EXN_ARITH:
        case EXN_ABORT:
        case EXN_RETURN:
                return sh->xs.exn_code;
        default:
                return sh->lc.status;
        }
}

/* ================= helpers ================= */

static int status_from_wait(int wstatus)
{
        if (WIFEXITED(wstatus))
                return WEXITSTATUS(wstatus);
        if (WIFSIGNALED(wstatus))
                return 128 + WTERMSIG(wstatus);
        return 1;
}

static int job_running(const job* nonnull j)
{
        return !j->done && !j->stopped;
}

static int job_stopped(const job* nonnull j)
{
        return j->stopped;
}

static job* nullable job_newest_state(shell* nonnull sh, const job* nullable older,
                                      int stopped)
{
        job* nullable best = NULL;
        for (job* nullable j = sh->js.jobs; j; j = j->next) {
                if (j->done || j->stopped != stopped)
                        continue;
                if (older && j->id >= older->id)
                        continue;
                if (!best || j->id > best->id)
                        best = j;
        }
        return best;
}

/* bash set_current_job/reset_current: stopped jobs win the '+' slot */
static void set_current_job(shell* nonnull sh, job* nonnull j)
{
        if (sh->js.current != j) {
                sh->js.previous = sh->js.current;
                sh->js.current = j;
        }
        job* nullable prev = sh->js.previous;
        if (prev && prev != j && job_stopped(prev))
                return;
        if (job_stopped(j)) {
                job* nullable c = job_newest_state(sh, j, 1);
                if (c) {
                        sh->js.previous = c;
                        return;
                }
        }
        job* nullable c = job_newest_state(sh, job_running(j) ? j : NULL, 0);
        if (c) {
                sh->js.previous = c;
                return;
        }
        sh->js.previous = j;
}

static void reset_current(shell* nonnull sh)
{
        job* nullable c = NULL;
        if (sh->js.current && job_stopped(sh->js.current))
                c = sh->js.current;
        else {
                if (sh->js.previous && job_stopped(sh->js.previous))
                        c = sh->js.previous;
                if (!c)
                        c = job_newest_state(sh, NULL, 1);
                if (!c)
                        c = job_newest_state(sh, NULL, 0);
        }
        if (c)
                set_current_job(sh, c);
        else
                sh->js.current = sh->js.previous = NULL;
}

static job* nonnull job_add(shell* nonnull sh, const pid_t* nonnull pids, int n,
                            pid_t pgid, const char* nullable cmd,
                            char* nullable* nullable pcmd, int foreground)
{
        job* nonnull j = xcalloc(1, sizeof(*j));
        int max = 0;
        for (job* nullable k = sh->js.jobs; k; k = k->next)
                if (k->id > max)
                        max = k->id;
        j->id = max + 1;
        j->npids = n;
        j->pids = xmalloc((size_t)n * sizeof(*j->pids));
        j->pstat = xcalloc((size_t)n, sizeof(*j->pstat));
        j->pdone = xcalloc((size_t)n, 1);
        j->pstopped = xcalloc((size_t)n, 1);
        j->pcmd = xcalloc((size_t)n, sizeof(*j->pcmd));
        for (int k = 0; k < n; k++) {
                j->pids[k] = pids[k];
                j->pcmd[k] = xstrdup(pcmd ? pcmd[k] : (cmd ? cmd : ""));
        }
        j->pid = pids[0];
        j->pgid = pgid > 0 ? pgid : j->pid;
        j->cmd = xstrdup(cmd ? cmd : "");
        j->job_control = sh->sess.job_control;
        j->foreground = foreground;
        j->changed = 1;
        j->next = sh->js.jobs;
        sh->js.jobs = j;
        if (!foreground)
                reset_current(sh);
        return j;
}

static void job_recompute(shell* nonnull sh, job* nonnull j)
{
        int was_done = j->done, was_stopped = j->stopped;
        int all_done = 1, any_run = 0, any_stop = 0, stop_sig = 0;
        for (int k = 0; k < j->npids; k++) {
                if (j->pdone[k])
                        continue;
                all_done = 0;
                if (j->pstopped[k]) {
                        any_stop = 1;
                        if (!stop_sig)
                                stop_sig = WSTOPSIG(j->pstat[k]);
                } else {
                        any_run = 1;
                }
        }
        j->done = all_done;
        j->stopped = !all_done && !any_run && any_stop;
        if (j->done)
                j->status = j->pstat[j->npids - 1];
        if (j->stopped) {
                j->stop_sig = stop_sig;
                j->foreground = 0;
        }
        if (j->done != was_done || j->stopped != was_stopped)
                j->changed = 1;
        if (j->stopped && !was_stopped)
                set_current_job(sh, j);
        else if (!j->stopped && was_stopped)
                reset_current(sh);
}

static int job_update_pid(shell* nonnull sh, job* nonnull j, pid_t pid, int st)
{
        for (int k = 0; k < j->npids; k++) {
                if (j->pids[k] != pid)
                        continue;
                j->pstat[k] = st;
                if (WIFSTOPPED(st))
                        j->pstopped[k] = 1;
                else if (WIFCONTINUED(st)) {
                        j->pstopped[k] = 0;
                        j->changed = 1;
                } else {
                        j->pdone[k] = 1;
                        j->pstopped[k] = 0;
                }
                job_recompute(sh, j);
                return 1;
        }
        return 0;
}

static void procsub_update(shell* nonnull sh, pid_t pid, int st)
{
        for (procsub* nullable p = sh->js.procs; p; p = p->next)
                if (p->pid == pid) {
                        p->status = st;
                        if (WIFEXITED(st) || WIFSIGNALED(st))
                                p->done = 1;
                        return;
                }
}

static void record_child_status(shell* nonnull sh, pid_t pid, int st)
{
        if (!sh_job_reaped(sh, pid, st))
                procsub_update(sh, pid, st);
        if (!WIFCONTINUED(st))
                sh_reaped_add(sh, pid, st);
}

static int pending_wait_signal(shell* nonnull sh)
{
        for (int sig = 1; sig <= SH_MAX_SIG; sig++) {
                if (!sh->ts.signal_pending[sig] || sig == SIGCHLD)
                        continue;
                const char* nullable tr = sh_get_trap(sh, sig);
                if (tr && *tr && strcmp(tr, "-"))
                        return sig;
        }
        return 0;
}

/* Publish one reaped child to wait_next_child: account for its status (job
 * table / procsub record) and fill the caller's out-parameters.  bash's
 * wait_for / notify_of_job_status does the same bookkeeping on both the
 * queued-SIGCHLD path and the direct waitpid(2) path.
 *
 * SIGCHLD was blocked around the wait; OLD is the mask saved by
 * wait_next_child (stack-owned there) and is restored before returning.
 * Returns 1 = a child status was consumed.
 *
 * Resources: no allocation; OUT_PID/OUT_ST live in the caller's frame. */
static int take_reaped_child(shell* nonnull sh, pid_t pid, int st, pid_t* nonnull out_pid,
                             int* nonnull out_st, const sigset_t* nonnull old)
{
        record_child_status(sh, pid, st);
        *out_pid = pid;
        *out_st = st;
        sigprocmask(SIG_SETMASK, old, NULL);
        return 1;
}

/* Pop one status or wait for any child.  SIGCHLD is blocked around the
 * blocking wait so the handler cannot steal a status we are about to use. */
static int wait_next_child(shell* nonnull sh, int wait_builtin, pid_t* nonnull out_pid,
                           int* nonnull out_st, int* nullable trap_sig)
{
        for (;;) {
                sigset_t set, old;
                sigemptyset(&set);
                sigaddset(&set, SIGCHLD);
                sigprocmask(SIG_BLOCK, &set, &old);
                int wopts = sh->sess.job_control ? WUNTRACED : 0;
                int st = 0;
                pid_t pid;
                reap_event* nullable q = sh->js.q;
                if (q && sh->js.qhead != sh->js.qtail) {
                        int h = sh->js.qhead;
                        reap_event ev = q[h];
                        sh->js.qhead = (h + 1) % SH_REAPQ_CAP;
                        return take_reaped_child(sh, ev.pid, ev.status, out_pid, out_st, &old);
                }
                pid = waitpid(-1, &st, wopts | WNOHANG);
                if (pid > 0)
                        return take_reaped_child(sh, pid, st, out_pid, out_st, &old);
                if (pid < 0 && errno == ECHILD) {
                        sigprocmask(SIG_SETMASK, &old, NULL);
                        return 0;
                }
                pid = waitpid(-1, &st, wopts);
                if (pid > 0)
                        return take_reaped_child(sh, pid, st, out_pid, out_st, &old);
                int e = errno;
                if (pid < 0 && e == EINTR) {
                        sigprocmask(SIG_SETMASK, &old, NULL);
                        int sig = wait_builtin ? pending_wait_signal(sh) : 0;
                        sh_run_pending_traps(sh);
                        if (sig) {
                                if (trap_sig)
                                        *trap_sig = sig;
                                return -2;
                        }
                        continue;
                }
                sigprocmask(SIG_SETMASK, &old, NULL);
                if (pid < 0 && e == ECHILD)
                        return 0;
                return 0;
        }
}

void sh_update_winsize(shell* nonnull sh)
{
        if (!sh->shopts.checkwinsize)
                return;
        int fd = sh->proc.tty;
        if (fd < 0 || !isatty(fd)) {
                if (isatty(STDERR_FILENO))
                        fd = STDERR_FILENO;
                else if (isatty(STDIN_FILENO))
                        fd = STDIN_FILENO;
                else
                        return;
        }
        struct winsize ws;
        if (ioctl(fd, TIOCGWINSZ, &ws) != 0 || ws.ws_row == 0 || ws.ws_col == 0)
                return;
        char buf[32];
        snprintf(buf, sizeof(buf), "%u", (unsigned)ws.ws_row);
        var* nonnull lv = var_set(sh->scope, "LINES");
        free(lv->value);
        lv->value = xstrdup(buf);
        snprintf(buf, sizeof(buf), "%u", (unsigned)ws.ws_col);
        var* nonnull cv = var_set(sh->scope, "COLUMNS");
        free(cv->value);
        cv->value = xstrdup(buf);
}

static int wait_for_pid(shell* nonnull sh, pid_t pid)
{
        int st = 0;
        if (sh_wait_pid(sh, pid, &st, 0, NULL) != 1)
                return 127;
        sh_update_winsize(sh);
        if (WIFSTOPPED(st)) {
                pid_t pg = getpgid(pid);
                if (pg < 0)
                        pg = pid;
                job* nullable j = NULL;
                for (job* nullable k = sh->js.jobs; k && !j; k = k->next)
                        for (int i = 0; i < k->npids; i++)
                                if (k->pids[i] == pid) {
                                        j = k;
                                        break;
                                }
                if (!j) {
                        const command* nullable c = sh->ec.bc_cmd;
                        char* nullable txt = !c            ? NULL
                                             : c->src_text ? xstrdup(c->src_text)
                                                           : command_to_text(c);
                        job_add(sh, &pid, 1, pg, txt, NULL, 1);
                        free(txt);
                        j = sh->js.jobs;
                }
                job_update_pid(sh, j, pid, st);
                return 128 + WSTOPSIG(st);
        }
        return status_from_wait(st);
}

/* collect dead background children. Stealing a foreground status is
 * harmless: its waiter recovers it from the reaped cache. */
static void reap_children(shell* nonnull sh)
{
        if (sh->ts.sigchld || sh->js.qhead != sh->js.qtail)
                sh_reap_pending(sh);
        if (sh->js.procs)
                sh_procsub_prune(sh);
}

/* render one redirection back to text */
static void render_redirect(strbuf* nonnull b, const redirect* nonnull r)
{
        if (r->fd >= 0)
                sb_printf(b, "%d", r->fd);
        switch (r->type) {
        case REDIR_IN:
                sb_puts(b, "<");
                break;
        case REDIR_OUT:
                sb_puts(b, ">");
                break;
        case REDIR_APPEND:
                sb_puts(b, ">>");
                break;
        case REDIR_RDWR:
                sb_puts(b, "<>");
                break;
        case REDIR_DUP_IN:
                sb_puts(b, "<&");
                break;
        case REDIR_DUP_OUT:
                sb_puts(b, ">&");
                break;
        case REDIR_HEREDOC:
                sb_puts(b, "<<");
                break;
        case REDIR_HERESTR:
                sb_puts(b, "<<<");
                break;
        case REDIR_CLOBBER:
                sb_puts(b, ">|");
                break;
        case REDIR_OUT_ERR:
                sb_puts(b, "&>");
                break;
        case REDIR_APPEND_ERR:
                sb_puts(b, "&>>");
                break;
        }
        if (r->target)
                sb_puts(b, r->target->text);
}

/* render a command back to (approximate) text for job listings */
/* separate two rendered pieces: no space at the start of a line */
static void cmd_sep(strbuf* nonnull b)
{
        if (b->len && b->s[b->len - 1] != '\n' && b->s[b->len - 1] != ' ')
                sb_putc(b, ' ');
}

static void cmd_render(strbuf* nonnull b, const command* nullable c)
{
        if (!c)
                return;
        switch (c->type) {
        case CMD_SIMPLE:
                for (const elem* nullable e = c->u.simple.elems; e; e = e->next) {
                        cmd_sep(b);
                        if (e->type == ELEM_WORD) {
                                if (e->u.w)
                                        sb_puts(b, e->u.w->text);
                        } else {
                                sb_printf(b, "%s=(...)", e->u.arr.name);
                        }
                }
                for (const redirect* nullable r = c->redirs; r; r = r->next) {
                        cmd_sep(b);
                        render_redirect(b, r);
                }
                break;
        case CMD_PIPELINE:
                if (c->u.pipeline.negate)
                        sb_puts(b, "! ");
                for (int i = 0; i < c->u.pipeline.n; i++) {
                        if (i)
                                sb_puts(b, c->u.pipeline.pipe_amp[i - 1] ? " |& " : " | ");
                        cmd_render(b, c->u.pipeline.cmds[i]);
                }
                break;
        case CMD_LIST:
                for (size_t i = 0; i < c->u.list.n; i++) {
                        if (i)
                                sb_puts(b, c->u.list.conns[i - 1] == CONN_AMP
                                               ? " & "
                                           : c->u.list.conns[i - 1] == CONN_NEWLINE
                                               ? "\n"
                                               : "; ");
                        cmd_render(b, c->u.list.cmds[i]);
                }
                if (c->u.list.n && c->u.list.conns[c->u.list.n - 1] == CONN_AMP)
                        sb_puts(b, " &");
                break;
        case CMD_ANDOR:
                for (size_t i = 0; i < c->u.andor.n; i++) {
                        if (i)
                                sb_puts(b, c->u.andor.ops[i - 1] == ANDOR_AND ? " && " : " || ");
                        cmd_render(b, c->u.andor.cmds[i]);
                }
                break;
        case CMD_SUBSHELL:
                sb_puts(b, "( ");
                if (c->u.group.sub)
                        cmd_render(b, c->u.group.sub);
                else
                        sb_puts(b, ":");
                sb_puts(b, " )");
                break;
        case CMD_GROUP:
                sb_puts(b, "{ ");
                if (c->u.group.sub)
                        cmd_render(b, c->u.group.sub);
                else
                        sb_puts(b, ":");
                sb_puts(b, "; }");
                break;
        case CMD_IF:
                sb_puts(b, "if ...; fi");
                break;
        case CMD_WHILE:
                sb_puts(b, "while ...; done");
                break;
        case CMD_UNTIL:
                sb_puts(b, "until ...; done");
                break;
        case CMD_FOR:
                sb_printf(b, "for %s ...; done", c->u.for_cmd.var ? c->u.for_cmd.var : "");
                break;
        case CMD_SELECT:
                sb_printf(b, "select %s ...; done", c->u.for_cmd.var ? c->u.for_cmd.var : "");
                break;
        case CMD_CASE:
                sb_puts(b, "case ...; esac");
                break;
        case CMD_FUNCTION:
                sb_printf(b, "%s () { ...; }", c->u.func.name ? c->u.func.name : "");
                break;
        case CMD_ARITH:
                sb_printf(b, "(( %s ))", c->u.arith.text);
                break;
        case CMD_COND:
                sb_printf(b, "[[ %s ]]", c->u.cond.text);
                break;
        case CMD_NEGATE:
                sb_puts(b, "! ");
                cmd_render(b, c->u.negate.cmd);
                break;
        case CMD_TIME:
                sb_puts(b, "time ");
                cmd_render(b, c->u.time_cmd.cmd);
                break;
        case CMD_COPROC:
                sb_puts(b, "coproc ");
                cmd_render(b, c->u.coproc.body);
                break;
        }
}

static char* nonnull command_to_text(const command* nullable c)
{
        strbuf b;
        sb_init(&b);
        cmd_render(&b, c);
        return sb_finish(&b);
}

/* update BASH_COMMAND before a command runs: only record the AST pointer;
 * rendering is deferred to sh_bash_command() on first read (cached by AST) */
static void set_bash_command(shell* nonnull sh, const command* nullable c)
{
        /* inside a trap action bash keeps the triggering command */
        if (!sh->ec.bc_dynamic || !c || sh->ec.bc_cmd == c || sh->ts.in_trap ||
            sh->ts.in_err_trap || sh->ts.in_exit_trap)
                return;
        sh->ec.bc_cmd = c;
        free(sh->ec.bc_text);
        sh->ec.bc_text = NULL;
}

/* lazily render $BASH_COMMAND from sh->ec.bc_cmd, cached by AST node.
 * Called on read paths; also syncs the BASH_COMMAND var so operators,
 * declare -p, export and set all see the current text. */
const char* nonnull sh_bash_command(shell* nonnull sh)
{
        if (sh->ec.exit_bc_set)
                return sh->ec.exit_bc ? sh->ec.exit_bc : "";
        if (!sh->ec.bc_text && sh->ec.bc_cmd) {
                const command* nullable c = sh->ec.bc_cmd;
                if (c->type == CMD_ARITH || c->type == CMD_COND) {
                        strbuf b;
                        sb_init(&b);
                        int cond = c->type == CMD_COND;
                        sb_puts(&b, cond ? "[[" : "((");
                        sb_puts(&b, cond ? c->u.cond.text : c->u.arith.text);
                        sb_puts(&b, cond ? "]]" : "))");
                        sh->ec.bc_text = sb_finish(&b);
                } else {
                        sh->ec.bc_text = command_to_text(c);
                }
        }
        return sh->ec.bc_text ? sh->ec.bc_text : "";
}

void sh_bash_command_sync(shell* nonnull sh, var* nonnull v)
{
        if (v->hook != VH_BASH_COMMAND || !sh->ec.bc_dynamic)
                return;
        const char* nonnull txt = sh_bash_command(sh);
        if (v->value && !strcmp(v->value, txt))
                return;
        free(v->value);
        v->value = xstrdup(txt);
}

static void sig_dirty_set(trap_state* nonnull ts, int sig, int dirty)
{
        if (sig <= 0 || sig > SH_MAX_SIG)
                return;
        ts->sig_dirty[sig] = dirty ? 1 : 0;
}

static void reset_child_signals(shell* nonnull sh)
{
        /* signals ignored via `trap \"\" SIG' stay ignored in subshells */
        struct sigaction sa;
        for (int sig = 1; sig <= SH_MAX_SIG; sig++) {
                if (!sh->ts.sig_dirty[sig])
                        continue; /* already SIG_DFL: no syscall needed */
                const char* nullable tr = sh_get_trap(sh, sig);
                memset(&sa, 0, sizeof(sa));
                sa.sa_handler = (tr && !*tr) ? SIG_IGN : SIG_DFL;
                sigemptyset(&sa.sa_mask);
                sigaction(sig, &sa, NULL);
                /* the child's own state now reflects the reset */
                sig_dirty_set(&sh->ts, sig, sa.sa_handler != SIG_DFL);
        }
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        sh->js.qhead = sh->js.qtail = 0;
        sh->ts.sigchld = 0;
}

/* bash keeps the job table for a plain `jobs' command in a subshell so
 * that `jobs | grep' still works; every other child starts empty */
static int runs_jobs_builtin(shell* nonnull sh, command* nonnull c)
{
        if (c->type != CMD_SIMPLE || !c->u.simple.elems)
                return 0;
        elem* nonnull e = c->u.simple.elems;
        if (e->type != ELEM_WORD || !e->u.w->text || strcmp(e->u.w->text, "jobs"))
                return 0;
        return sh_find_function(sh, "jobs") == NULL;
}

static void reset_subshell(shell* nonnull sh, int keep_jobs)
{
        /* trapped signals are reset in subshells, but stay visible to
         * `trap -p'; ignored signals stay ignored */
        int keep_debug = sh->opts.functrace || sh->shopts.extdebug;
        for (int i = 0; i < sh->ts.ntrap_entries; i++) {
                if (!sh->ts.traps[i].action || !sh->ts.traps[i].action[0])
                        continue;
                if (sh->ts.traps[i].sig == TRAP_ERR && sh->opts.errtrace)
                        continue;
                if (sh->ts.traps[i].sig == TRAP_DEBUG && keep_debug)
                        continue;
                sh->ts.traps[i].reset = 1;
        }
        sh_reap_reset(sh);
        /* bash gives a subshell an empty job table: inherited jobs are not
         * its children and %N must not shadow jobs created here */
        if (!keep_jobs) {
                while (sh->js.jobs) {
                        job* nonnull j = sh->js.jobs;
                        sh->js.jobs = j->next;
                        job_free(j);
                }
                sh->js.current = sh->js.previous = NULL;
                sh->js.nreaped = 0; /* inherited statuses are not ours either */
        }
        sh->nest.loop = 0;
        sh->ts.exit_trap_armed = 0;
        memset(sh->ts.exit_armed, 0, sizeof(sh->ts.exit_armed));
        sh->sess.job_control = 0; /* bash without_job_control in subshells */
        /* a forked child starts a fresh scratch-arena region: the parent's
         * checkpoint is meaningless here (never restore below it) */
        sh->ec.scratch_depth = 0;
        /* BASH_SUBSHELL counts the subshell nesting level */
        var* nonnull sv = hot_var_get(sh->globals, &hv_subshell, "BASH_SUBSHELL");
        intmax_t lvl = 0;
        if (sv->value && (!sh_parse_int(sv->value, 10, INT_MIN, INT_MAX - 1, &lvl) || lvl < 0))
                lvl = 0;
        char buf[32];
        int n = snprintf(buf, sizeof(buf), "%d", (int)lvl + 1);
        /* reuse the value buffer when the new level fits: no alloc per fork */
        if (sv->value && strlen(sv->value) >= (size_t)n) {
                memcpy(sv->value, buf, (size_t)n + 1);
        } else {
                free(sv->value);
                sv->value = xstrdup(buf);
        }
}

/* run a locally-set EXIT trap before leaving a child process */
static int child_exit_trap(shell* nonnull sh, int st)
{
        const char* nullable et = sh_get_trap(sh, TRAP_EXIT);
        if (!et || !*et || !strcmp(et, "-"))
                return st;
        sh->lc.status = st;
        exn_frame f2;
        exn_frame* nullable save = sh->xs.exn;
        exn_push_child(sh, &f2);
        if (setjmp(f2.jb) == 0)
                sh_run_exit_trap(sh);
        else if (sh->xs.exn_kind == EXN_EXIT)
                st = sh->xs.exn_code;
        sh->xs.exn = save;
        return st;
}

/* Run one command in an already-forked child and terminate the process.
 *
 * Shared tail of all three forked children that execute an AST: child_run
 * (pipeline/command child), capture_output ($(...) / backtick) and
 * spawn_subshell (<( ) / >( )).  bash's subshell_exit runs the command in
 * a child with a fresh exception frame, then lets the EXIT trap run and
 * exits with the low 8 bits of the status; return/break/continue set the
 * flow fields instead of unwinding, so they are converted to a status here
 * (a non-interactive child must not leak its flow control into the parent).
 *
 * Redirections, signal resets and subshell counters differ at each call
 * site and stay there; this only covers the execute + trap + exit part.
 *
 * Resources: the exception frame is stack-local and linked on sh->xs.exn
 * for the duration of the command (longjmp unwinds to it).  Never returns:
 * _exit ends the child process. */
static void child_exec_exit(shell* nonnull sh, command* nonnull c) NORETURN;
static void child_exec_exit(shell* nonnull sh, command* nonnull c)
{
        exn_frame f;
        exn_push_child(sh, &f);
        int st = 0;
        if (setjmp(f.jb) == 0) {
                st = exec_command(sh, c);
                if (sh->xs.flow_kind != EXN_NONE) {
                        st = sh->xs.flow_code;
                        sh->xs.flow_kind = EXN_NONE;
                }
        } else {
                st = exn_status(sh);
        }
        st = child_exit_trap(sh, st);
        fflush(NULL);
        _exit(st & 0xff);
}

static void child_run(shell* nonnull sh, command* nonnull c, int in_fd, int out_fd,
                      int pipe_element)
{
        if (in_fd >= 0) {
                if (in_fd != 0) {
                        dup2(in_fd, 0);
                        close(in_fd);
                }
        }
        if (out_fd >= 0) {
                if (out_fd != 1) {
                        dup2(out_fd, 1);
                        close(out_fd);
                }
        }
        sh->sess.subshell++;
        reset_child_signals(sh);
        if (sh->sess.async_child && !sh->opts.monitor) {
                signal(SIGINT, SIG_IGN);
                signal(SIGQUIT, SIG_IGN);
        }
        /* bash's jobs_hack: only a pipeline element keeps the table */
        reset_subshell(sh, pipe_element && runs_jobs_builtin(sh, c));
        child_exec_exit(sh, c);
}

/* ================= environment ================= */

static int strvec_contains(strvec* nonnull v, const char* nonnull s)
{
        for (size_t i = 0; i < v->len; i++)
                if (!strcmp(v->v[i], s))
                        return 1;
        return 0;
}

/* body part of a saved function definition: skip [function] name [()] */
static const char* nonnull func_body_text(const char* nonnull src, const char* nonnull name)
{
        const char* nonnull p = src;
        while (*p == ' ' || *p == '\t' || *p == '\n')
                p++;
        if (!strncmp(p, "function", 8) &&
            (p[8] == ' ' || p[8] == '\t' || p[8] == '\n')) {
                p += 8;
                while (*p == ' ' || *p == '\t' || *p == '\n')
                        p++;
        }
        size_t nl = strlen(name);
        if (!strncmp(p, name, nl))
                p += nl;
        while (*p == ' ' || *p == '\t' || *p == '\n')
                p++;
        if (*p == '(') {
                p++;
                while (*p == ' ' || *p == '\t' || *p == '\n')
                        p++;
                if (*p == ')')
                        p++;
                while (*p == ' ' || *p == '\t' || *p == '\n')
                        p++;
        }
        return p;
}

static char* nullable* nonnull build_env(shell* nonnull sh)
{
        strvec env, seen;
        sv_init(&env);
        sv_init(&seen);
        for (var_scope* nullable s = sh->scope; s; s = s->parent) {
                for (size_t i = 0; i < s->nbuckets; i++) {
                        for (var* nullable v = s->buckets[i]; v; v = v->next) {
                                if (!(v->attrs & V_EXPORT))
                                        continue;
                                if (strvec_contains(&seen, v->name))
                                        continue;
                                sv_push(&seen, xstrdup(v->name));
                                if (v->attrs & (V_ARRAY | V_ASSOC))
                                        continue; /* bash never exports arrays */
                                if (!v->value)
                                        continue; /* unset variables are not in the environment */
                                const char* nonnull val = v->value;
                                strbuf b;
                                sb_init(&b);
                                sb_printf(&b, "%s=%s", v->name, val);
                                sv_push_owned(&env, sb_finish(&b));
                        }
                }
        }
        for (func_entry* nullable f = sh->cmds.functions; f; f = f->next) {
                if (!(f->attrs & V_EXPORT))
                        continue;
                /* prefer the original body text: sh_command_to_text()
                 * abbreviates compounds ("if ...; fi") and is not valid
                 * shell input */
                const char* nullable bt = f->body_text;
                if (!bt && f->source_text)
                        bt = func_body_text(f->source_text, f->name);
                char* nonnull body = bt ? xstrdup(bt) : sh_command_to_text(f->body->cmd);
                strbuf b;
                sb_init(&b);
                sb_printf(&b, "BASH_FUNC_%s%%%%=() %s", f->name,
                          body ? body : "");
                sv_push_owned(&env, sb_finish(&b));
                free(body);
        }
        sv_free(&seen);
        if (!env.v)
                env.v = xcalloc(1, sizeof(char*)); /* empty envp is still an array */
        return env.v;
}

static hashed_cmd* nullable hash_find(shell* nonnull sh, const char* nonnull name)
{
        for (hashed_cmd* nullable h = sh->cmds.hashed; h; h = h->next)
                if (!strcmp(h->name, name))
                        return h;
        return NULL;
}

/* parent-side PATH search used to fill the hash table */
static char* nullable search_path_exec(shell* nonnull sh, const char* nonnull cmd) /* NOLINT */
{
        const char* nullable path = var_get_str(sh->scope, "PATH");
        if (!path)
                path = SH_DEFAULT_PATH;
        const char* nonnull cur = path;
        char* nullable cand;
        while ((cand = path_search_next(path, &cur, cmd))) {
                struct stat st;
                if (stat(cand, &st) == 0 && S_ISREG(st.st_mode) &&
                    access(cand, X_OK) == 0)
                        return cand;
                free(cand);
        }
        return NULL;
}

static void run_script_child(shell* nonnull sh, const char* nonnull path, char* nullable* nonnull argv, char* nullable* nonnull envp)
{
        int ac = 0;
        while (argv[ac])
                ac++;
        char* nullable* nonnull nargv = xmalloc(((size_t)ac + 2) * sizeof(char*));
        nargv[0] = (char*)"evil";
        nargv[1] = (char*)path;
        for (int i = 1; i < ac; i++)
                nargv[i + 1] = argv[i];
        nargv[ac + 1] = NULL;
        execve("/proc/self/exe", nargv, envp);
        /* no /proc: run it in this process as a last resort */
        int fd = open(path, O_RDONLY);
        if (fd < 0) {
                warnx_("%s: %s", path, strerror(errno));
                _exit(126);
        }
        strbuf b;
        sb_init(&b);
        char buf[4096];
        ssize_t n;
        while ((n = read(fd, buf, sizeof(buf))) > 0)
                sb_putn(&b, buf, (size_t)n);
        close(fd);
        char* nonnull text = sb_finish(&b);
        sh->cf.argv0 = xstrdup(path);
        sh->cf.argv = ac > 1 ? argv + 1 : NULL;
        sh->cf.argc = ac - 1;
        sh->sess.interactive = 0;
        sh->ps.script_mode = 1;
        int st = sh_exec_text(sh, text);
        free(text);
        _exit(st & 0xff);
}

/* Try to replace the current process with CMD using ARGV/ENVP.
 *
 * bash's shell_execve (execute_cmd.c): a cmd containing `/' is exec'd
 * directly; otherwise the command hash table is consulted first (when
 * USE_HASH is set, i.e. normal command execution), then PATH is scanned
 * left to right.  An ENOEXEC result is returned to the caller through
 * *ENOEXEC_OUT so it can run the file as a shell script (the ENOEXEC
 * interpreter fallback in bash); the first other errno wins over later
 * ENOENT/ENOTDIR misses.  Returns 0 only if execve succeeded (never in a
 * successful call); on failure returns the errno to report.
 *
 * Resources: *ENOEXEC_OUT is NULL or an xmalloc'd path owned by the
 * caller (freed or handed to run_script_child); temporary candidates from
 * path_search_next are freed here except the one kept as *ENOEXEC_OUT. */
static int exec_search_path(shell* nonnull sh, const char* nonnull cmd,
                            char* nullable* nonnull argv, char* nullable* nonnull envp,
                            int use_hash, char* nullable* nonnull enoexec_out)
{
        int e = ENOENT;
        *enoexec_out = NULL;
        if (strchr(cmd, '/')) {
                execve(cmd, argv, envp);
                e = errno;
                if (e == ENOEXEC)
                        *enoexec_out = xstrdup(cmd);
                return e;
        }
        if (use_hash) {
                const char* nullable hp = sh_hash_get(sh, cmd, 0);
                if (hp) {
                        execve(hp, argv, envp);
                        e = errno; /* fall back to the PATH scan */
                }
        }
        const char* nullable path = var_get_str(sh->scope, "PATH");
        if (!path)
                path = SH_DEFAULT_PATH;
        const char* nonnull cur = path;
        char* nullable cand;
        while ((cand = path_search_next(path, &cur, cmd))) {
                execve(cand, argv, envp);
                int ee = errno;
                if (ee == ENOEXEC) {
                        e = ee;
                        *enoexec_out = cand;
                        break;
                }
                free(cand);
                if (ee != ENOENT && ee != ENOTDIR && e == ENOENT)
                        e = ee;
        }
        return e;
}

static void exec_command_vector(shell* nonnull sh, char* nullable* nonnull argv, char* nullable* nonnull envp)
{
        const char* nullable cmd = argv[0];
        if (!cmd || !*cmd) {
                warnx_(": command not found");
                _exit(127);
        }
        if (sh->opts.restricted && strchr(cmd, '/')) {
                warnx_("%s: restricted: cannot specify `/' in command names", cmd);
                _exit(1);
        }
        char* nullable enoexec = NULL;
        int e = exec_search_path(sh, cmd, argv, envp, 1, &enoexec);
        if (e == ENOEXEC && enoexec)
                run_script_child(sh, enoexec, argv, envp);
        free(enoexec);
        if (e == ENOENT && !strchr(cmd, '/'))
                warnx_("%s: command not found", cmd);
        else
                warnx_("%s: %s", cmd, strerror(e));
        _exit(e == ENOENT ? 127 : 126);
}

/* ---- job control ---- */

static void job_pgid_set(shell* nonnull sh, pid_t pid, pid_t pgid, int is_child)
{
        if (!sh->sess.job_control)
                return;
        if (is_child) {
                sigset_t set, old;
                sigemptyset(&set);
                sigaddset(&set, SIGTTOU);
                sigprocmask(SIG_BLOCK, &set, &old);
                setpgid(0, pgid);
                sigprocmask(SIG_SETMASK, &old, NULL);
        } else {
                setpgid(pid, pgid);
        }
}

static void terminal_give(shell* nonnull sh, pid_t pgid)
{
        if (!sh->sess.job_control || !sh->sess.interactive)
                return;
        signal(SIGTTOU, SIG_IGN);
        sig_dirty_set(&sh->ts, SIGTTOU, 1);
        tcsetpgrp(sh->proc.tty, pgid);
}

static void terminal_take(shell* nonnull sh)
{
        if (!sh->sess.job_control || !sh->sess.interactive)
                return;
        signal(SIGTTOU, SIG_IGN);
        sig_dirty_set(&sh->ts, SIGTTOU, 1);
        tcsetpgrp(sh->proc.tty, sh->proc.pgid);
}

static void job_signal(shell* nonnull sh, job* nonnull j, int sig)
{
        if (j->job_control && j->pgid > 0 && kill(-j->pgid, sig) == 0)
                return;
        for (int k = 0; k < j->npids; k++)
                if (!j->pdone[k])
                        kill(j->pids[k], sig);
}

static int wait_fg_job(shell* nonnull sh, job* nonnull j)
{
        for (;;) {
                sh_reap_pending(sh);
                if (j->done || j->stopped)
                        break;
                pid_t pid = 0;
                int st = 0;
                int r = wait_next_child(sh, 0, &pid, &st, NULL);
                if (r == 0)
                        break;
        }
        if (j->stopped)
                return 128 + j->stop_sig;
        if (j->done)
                return status_from_wait(j->status);
        return 1;
}

static int exec_external(shell* nonnull sh, char* nullable* nonnull argv)
{
        if (sh->opts.restricted && argv[0] && strchr(argv[0], '/')) {
                warnx_("%s: restricted: cannot specify `/' in command names", argv[0]);
                return 1;
        }
        /* resolve through the hash table, filling it on a PATH hit */
        char* nullable resolved = NULL;
        if (argv[0] && argv[0][0] && !strchr(argv[0], '/')) {
                const char* nullable hp = sh_hash_get(sh, argv[0], 1);
                if (hp) {
                        resolved = xstrdup(hp);
                } else if (sh->opts.hashall) {
                        resolved = search_path_exec(sh, argv[0]);
                        if (resolved) {
                                sh_hash_insert(sh, argv[0], resolved);
                                sh_hash_get(sh, argv[0], 1); /* count this run */
                        }
                }
        }
        fflush(NULL);
        pid_t pid = fork();
        if (pid < 0) {
                warnx_("fork: %s", strerror(errno));
                free(resolved);
                return 1;
        }
        if (pid == 0) {
                job_pgid_set(sh, 0, 0, 1);
                reset_child_signals(sh);
                char* nullable* nonnull envp = build_env(sh);
                if (resolved) {
                        execve(resolved, argv, envp);
                        /* fall back for the proper error message */
                }
                exec_command_vector(sh, argv, envp);
        }
        free(resolved);
        job_pgid_set(sh, pid, pid, 0);
        terminal_give(sh, pid);
        int st = wait_for_pid(sh, pid);
        terminal_take(sh);
        return st;
}

/* ================= redirections ================= */

static void save_fd(redir_save* nullable sv, int fd)
{
        if (!sv)
                return;
        for (size_t i = 0; i < sv->n; i++)
                if (sv->v[i].fd == fd)
                        return;
        int saved = fcntl(fd, F_DUPFD_CLOEXEC, 10);
        if (sv->n == sv->cap) {
                sv->cap = sv->cap ? sv->cap * 2 : 8;
                sv->v = xrealloc(sv->v, sv->cap * sizeof(*sv->v));
        }
        sv->v[sv->n].fd = fd;
        sv->v[sv->n].saved = saved;
        sv->n++;
}

static void restore_fds(redir_save* nonnull sv)
{
        fflush(NULL);
        for (size_t i = sv->n; i-- > 0;) {
                if (sv->v[i].saved >= 0) {
                        dup2(sv->v[i].saved, sv->v[i].fd);
                        close(sv->v[i].saved);
                } else {
                        close(sv->v[i].fd);
                }
        }
        free(sv->v);
        sv->v = NULL;
        sv->n = sv->cap = 0;
}

static void save_stack_push(redir_save* nonnull sv)
{
        if (g_save_n == g_save_cap) {
                g_save_cap = g_save_cap ? g_save_cap * 2 : 16;
                g_save_stack = xrealloc(g_save_stack, (size_t)g_save_cap * sizeof(*g_save_stack));
        }
        g_save_stack[g_save_n].sv = *sv;
        g_save_stack[g_save_n].owner = sv;
        g_save_n++;
        *sv = (redir_save){0};
}

static void save_stack_restore(redir_save* nonnull sv)
{
        for (int i = g_save_n - 1; i >= 0; i--) {
                if (g_save_stack[i].owner == sv) {
                        restore_fds(&g_save_stack[i].sv);
                        if (i != g_save_n - 1)
                                memmove(&g_save_stack[i], &g_save_stack[i + 1],
                                        (size_t)(g_save_n - i - 1) * sizeof(*g_save_stack));
                        g_save_n--;
                        return;
                }
        }
        /* already restored by an earlier exception unwind */
}

static void unwind_redirects(int depth)
{
        while (g_save_n > depth)
                restore_fds(&g_save_stack[--g_save_n].sv);
}

/* enter a protected frame: snapshot everything the exception path restores */
static void exn_push(shell* nonnull sh, exn_frame* nonnull f)
{
        f->prev = sh->xs.exn;
        f->redir_depth = g_save_n;
        f->exec_depth = sh->nest.exec;
        f->arena_depth = sh->ec.scratch_depth;
        f->in_err_trap = sh->ts.in_err_trap;
        sh->xs.exn = f;
}

/* root frame for a forked child: ignore inherited handlers, but keep the
 * inherited redirect depth so only redirects opened in the child unwind */
static void exn_push_child(shell* nonnull sh, exn_frame* nonnull f)
{
        sh->xs.exn = NULL;
        exn_push(sh, f);
        f->prev = NULL;
}

/* after a longjmp: restore the snapshot and unlink the frame */
static void exn_unwind(shell* nonnull sh, exn_frame* nonnull f)
{
        unwind_redirects(f->redir_depth);
        sh->nest.exec = f->exec_depth;
        sh->ec.scratch_depth = f->arena_depth;
        sh->ts.in_err_trap = f->in_err_trap;
        sh->xs.exn = f->prev;
}

static int redirect_to(shell* nonnull sh, redir_save* nullable sv, int from, int to)
{
        save_fd(sv, to);
        if (from == to) {
                /* opened directly on the target: drop O_CLOEXEC */
                fcntl(to, F_SETFD, 0);
                return 0;
        }
        procsub_forget(sh, to);
        if (dup2(from, to) < 0)
                return -1;
        return 0;
}

static char* nullable expand_redirect_target(shell* nonnull sh, word* nonnull w, int split)
{
        strvec v;
        sv_init(&v);
        v.a = sh_scratch_arena(sh);
        v.elems_in_arena = v.a != NULL;
        int flags = XF_TILDE;
        if (split)
                flags |= XF_SPLIT | XF_GLOB;
        for (word* nullable alt = w; alt; alt = alt->alt_next)
                expand_word_ir(sh, alt, flags, &v);
        if (v.len > 1) {
                sv_free(&v);
                warnx_("%s: ambiguous redirect", w ? w->text : "");
                return NULL;
        }
        char* nonnull r = xstrdup(v.len ? v.v[0] : "");
        sv_free(&v);
        return r;
}

static int memfd_content(const char* nonnull content)
{
        int fd = memfd_create("evil-hd", MFD_CLOEXEC);
        if (fd < 0)
                return -1;
        size_t len = strlen(content);
        size_t off = 0;
        while (off < len) {
                ssize_t n = write(fd, content + off, len - off);
                if (n < 0) {
                        if (errno == EINTR)
                                continue;
                        close(fd);
                        return -1;
                }
                off += (size_t)n;
        }
        lseek(fd, 0, SEEK_SET);
        return fd;
}

static int noclobber_check(shell* nonnull sh, const char* nonnull name)
{
        if (!sh->opts.noclobber)
                return 0;
        struct stat st;
        if (stat(name, &st) == 0 && S_ISREG(st.st_mode)) {
                warnx_("%s: cannot overwrite existing file", name);
                return -1;
        }
        return 0;
}

static int redir_file_spec_lookup(redir_type type, redir_file_spec* nonnull spec)
{
        switch (type) {
        case REDIR_IN:
                *spec = (redir_file_spec){O_RDONLY, 0, 0};
                return 1;
        case REDIR_OUT:
        case REDIR_OUT_ERR:
                *spec = (redir_file_spec){O_WRONLY | O_CREAT | O_TRUNC, 1, 1};
                return 1;
        case REDIR_APPEND:
        case REDIR_APPEND_ERR:
                *spec = (redir_file_spec){O_WRONLY | O_CREAT | O_APPEND, 1, 0};
                return 1;
        case REDIR_RDWR:
                *spec = (redir_file_spec){O_RDWR | O_CREAT, 0, 0};
                return 1;
        case REDIR_CLOBBER:
                *spec = (redir_file_spec){O_WRONLY | O_CREAT | O_TRUNC, 1, 0};
                return 1;
        default:
                return 0;
        }
}

static int redir_install_memfd(shell* nonnull sh, redir_save* nullable sv, int target,
                               char* nonnull content)
{
        target = target < 0 ? 0 : target;
        save_fd(sv, target);
        int fd = memfd_content(content);
        free(content);
        if (fd < 0)
                return -1;
        if (redirect_to(sh, sv, fd, target) < 0) {
                close(fd);
                return -1;
        }
        if (fd != target)
                close(fd);
        return 0;
}

static int apply_redirects(shell* nonnull sh, redirect* nullable r, redir_save* nullable sv)
{
        if (r)
                fflush(NULL); /* nothing to redirect: nothing to flush for */
        for (; r; r = r->next) {
                if (sh->opts.restricted) {
                        /* bash: no output redirection in a restricted shell */
                        switch (r->type) {
                        case REDIR_OUT:
                        case REDIR_APPEND:
                        case REDIR_RDWR:
                        case REDIR_CLOBBER:
                        case REDIR_OUT_ERR:
                        case REDIR_APPEND_ERR:
                        case REDIR_DUP_OUT:
                                warnx_("%s: restricted: cannot redirect output",
                                       r->target && r->target->text ? r->target->text : "");
                                return -1;
                        default:
                                break;
                        }
                }
                int target = r->fd;
                redir_file_spec spec;
                if (redir_file_spec_lookup(r->type, &spec)) {
                        char* nullable name = expand_redirect_target(sh, r->target, 1);
                        if (!name)
                                return -1;
                        if (spec.noclobber && noclobber_check(sh, name) < 0) {
                                free(name);
                                return -1;
                        }
                        int out_err = r->type == REDIR_OUT_ERR || r->type == REDIR_APPEND_ERR;
                        if (out_err) {
                                save_fd(sv, 1);
                                save_fd(sv, 2);
                        } else {
                                target = target < 0 ? spec.def_fd : target;
                                /* save before open: open may return the target fd itself */
                                save_fd(sv, target);
                        }
                        int fd = open(name, spec.flags | O_CLOEXEC, 0666);
                        if (fd < 0) {
                                warnx_("%s: %s", name, strerror(errno));
                                free(name);
                                return -1;
                        }
                        free(name);
                        if (out_err) {
                                if (redirect_to(sh, sv, fd, 1) < 0 ||
                                    redirect_to(sh, sv, fd == 1 ? 1 : fd, 2) < 0) {
                                        close(fd);
                                        return -1;
                                }
                                if (fd != 1 && fd != 2)
                                        close(fd);
                                continue;
                        }
                        if (r->fd_var) {
                                int nfd = fcntl(fd, F_DUPFD_CLOEXEC, 10);
                                close(fd);
                                if (nfd < 0)
                                        return -1;
                                char nbuf[16];
                                snprintf(nbuf, sizeof(nbuf), "%d", nfd);
                                if (assign_name_value(sh, r->fd_var, nbuf) != 0) {
                                        close(nfd);
                                        return -1;
                                }
                                continue;
                        }
                        if (redirect_to(sh, sv, fd, target) < 0) {
                                close(fd);
                                return -1;
                        }
                        if (fd != target)
                                close(fd);
                        continue;
                }
                switch (r->type) {
                case REDIR_DUP_OUT:
                case REDIR_DUP_IN: {
                        char* nullable name = expand_redirect_target(sh, r->target, 1);
                        if (!name)
                                return -1;
                        target = target < 0 ? (r->type == REDIR_DUP_IN ? 0 : 1) : target;
                        if (!strcmp(name, "-")) {
                                if (r->fd_var) {
                                        /* bash closes the fd but keeps the variable */
                                        char* nullable old = var_get_str(sh->scope, r->fd_var);
                                        close_fd_text(old);
                                } else {
                                        save_fd(sv, target);
                                        close(target);
                                }
                        } else if (name[0] && strspn(name, "0123456789") == strlen(name)) {
                                intmax_t fdv = 0;
                                int from;
                                if (!sh_parse_int(name, 10, 0, INT_MAX, &fdv)) {
                                        warnx_("%s: bad file descriptor", name);
                                        free(name);
                                        return -1;
                                }
                                from = (int)fdv;
                                if (r->fd_var) {
                                        int nfd = fcntl(from, F_DUPFD_CLOEXEC, 10);
                                        if (nfd < 0) {
                                                warnx_("%d: bad file descriptor", from);
                                                free(name);
                                                return -1;
                                        }
                                        char nbuf[16];
                                        snprintf(nbuf, sizeof(nbuf), "%d", nfd);
                                        if (assign_name_value(sh, r->fd_var, nbuf) != 0) {
                                                close(nfd);
                                                free(name);
                                                return -1;
                                        }
                                } else if (redirect_to(sh, sv, from, target) < 0) {
                                        warnx_("%d: bad file descriptor", from);
                                        free(name);
                                        return -1;
                                }
                        } else if (r->type == REDIR_DUP_OUT) {
                                /* bash: >&file == >file 2>&1 */
                                if (noclobber_check(sh, name) < 0) {
                                        free(name);
                                        return -1;
                                }
                                int ofd = open(name, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
                                if (ofd < 0) {
                                        warnx_("%s: %s", name, strerror(errno));
                                        free(name);
                                        return -1;
                                }
                                if (redirect_to(sh, sv, ofd, 1) < 0 || redirect_to(sh, sv, ofd == 1 ? 1 : ofd, 2) < 0) {
                                        close(ofd);
                                        free(name);
                                        return -1;
                                }
                                if (ofd != 1 && ofd != 2)
                                        close(ofd);
                        } else {
                                warnx_("%s: ambiguous redirect", name);
                                free(name);
                                return -1;
                        }
                        free(name);
                        break;
                }
                case REDIR_HEREDOC: {
                        char* nonnull body;
                        if (!r->hdoc_expand)
                                body = xstrdup(r->hdoc_body ? r->hdoc_body : "");
                        else if (r->hdoc_err) {
                                warnx_("%s", r->hdoc_err);
                                return -1;
                        } else if (r->hdoc_ir)
                                body = expand_word_to_string_ir(sh, r->hdoc_ir);
                        else
                                body = xstrdup(""); /* resolve always sets IR or error */
                        if (redir_install_memfd(sh, sv, target, body) < 0)
                                return -1;
                        break;
                }
                case REDIR_HERESTR: {
                        strvec v;
                        sv_init(&v);
                        v.a = sh_scratch_arena(sh);
                        v.elems_in_arena = v.a != NULL;
                        expand_word_ir(sh, r->target, XF_TILDE, &v);
                        strbuf b;
                        sb_init(&b);
                        for (size_t i = 0; i < v.len; i++) {
                                if (i)
                                        sb_putc(&b, ' ');
                                sb_puts(&b, v.v[i]);
                        }
                        sb_putc(&b, '\n');
                        sv_free(&v);
                        char* nonnull content = sb_finish(&b);
                        if (redir_install_memfd(sh, sv, target, content) < 0)
                                return -1;
                        break;
                }
                default:
                        break;
                }
        }
        return 0;
}

/* ================= assignments ================= */

static void assign_item_materialize(shell* nonnull sh, assign_item* nonnull ai)
{
        if (!ai->value) {
                if (ai->rhs)
                        ai->value = expand_word_to_string_ir(sh, ai->rhs);
                else
                        ai->value = expand_assignment_value(sh, ai->rhs_text);
        }
}

static const char* nullable assignment_eq(const char* nonnull s)
{
        if (!(isalpha((unsigned char)*s) || *s == '_'))
                return NULL;
        while (isalnum((unsigned char)*s) || *s == '_')
                s++;
        if (*s == '[')
                s = scan_skip_subscript(s + 1, NULL);
        if (*s == '+')
                s++;
        if (*s == '=')
                return s;
        return NULL;
}

static assign_item* nullable make_assign_item(shell* nonnull sh, word* nonnull w)
{
        const char* nonnull text = w->text;
        assign_item* nonnull ai = xcalloc(1, sizeof(*ai));
        const char* nullable eq = assignment_eq(text);
        if (!eq) {
                free(ai);
                return NULL;
        }
        char* nonnull lhs = xstrndup(text, (size_t)(eq - text));
        size_t llen = strlen(lhs);
        if (llen && lhs[llen - 1] == '+') {
                ai->append = 1;
                lhs[llen - 1] = 0;
        }
        char* nullable lb = strchr(lhs, '[');
        if (lb) {
                *lb = 0;
                char* nullable rb = strrchr(lb + 1, ']');
                if (rb) {
                        *rb = 0;
                        ai->sub = xstrdup(lb + 1);
                }
        }
        ai->name = lhs;
        ai->rhs = w->assign_rhs;
        ai->rhs_text = xstrdup(eq + 1);
        return ai;
}

static void free_assigns(assign_item* nullable a)
{
        while (a) {
                assign_item* nullable n = a->next;
                free(a->name);
                free(a->sub);
                free(a->value);
                free(a->rhs_text);
                free(a);
                a = n;
        }
}

static char* nonnull str_concat(const char* nullable a, const char* nullable b)
{
        strbuf s;
        sb_init(&s);
        sb_puts(&s, a ? a : "");
        sb_puts(&s, b ? b : "");
        return sb_finish(&s);
}

/* arithmetic old += val: evaluate both operands separately like bash */
static intmax_t arith_int_add(shell* nonnull sh, const char* nullable old, const char* nonnull val)
{
        int err = 0;
        intmax_t lv = (old && *old) ? arith_eval(sh, old, &err) : 0;
        if (err)
                sh_arith_error(sh, "%s: %s", old, arith_err_text(err));
        err = 0;
        intmax_t rv = *val ? arith_eval(sh, val, &err) : 0;
        if (err)
                sh_arith_error(sh, "%s: %s", val, arith_err_text(err));
        return (intmax_t)((uintmax_t)lv + (uintmax_t)rv);
}

/* old + val for +=, arithmetic on integer variables */
static char* nonnull element_append(shell* nonnull sh, var* nonnull v, const char* nullable old, const char* nonnull val)
{
        if (v->attrs & V_INTEGER) {
                intmax_t iv = arith_int_add(sh, old, val);
                char nb[32];
                snprintf(nb, sizeof(nb), "%jd", iv);
                return xstrdup(nb);
        }
        return str_concat(old, val);
}

/* Seed a freshly created scope variable from the caller's value for `+='.
 *
 * bash's temp environment (~ assignment through a nameref or a temporary
 * command prefix) starts a new local variable; for `name+=...' it first
 * copies the old value into the temporary (element 0 for arrays, scalar
 * otherwise; associative arrays are not copied) together with the value-
 * conversion attributes (integer/case), so the append and conversion see
 * the caller's value while the final variable keeps only the export flag.
 *
 * Resources: V is the new variable owned by its scope (its value is set by
 * this call or stays NULL); PARENT is borrowed from an outer scope and is
 * never modified.  NULL PARENT means nothing to seed. */
static void assign_seed_append(var* nonnull v, var* nullable parent)
{
        if (!parent)
                return;
        if (parent->attrs & V_ARRAY) {
                char* nullable ov = var_array_get(parent, 0);
                if (ov)
                        v->value = xstrdup(ov);
        } else if (!(parent->attrs & V_ASSOC) && parent->value) {
                v->value = xstrdup(parent->value);
        }
        v->attrs |= parent->attrs & (V_INTEGER | V_UPPER | V_LOWER | V_CAPCASE);
}

/* Store VAL into V at an optional subscript, following bash's assignment
 * semantics for both plain assignments and ${name[...]=...}.
 *
 * - No subscript: sh_element_set(has_idx=0) stores a scalar or element 0
 *   depending on V's attributes (arrays/assoc conversions live there).
 * - Associative array: the subscript is the key, expanded as a word first;
 *   an empty key is rejected as a bad subscript (bash assoc.c).
 * - Indexed array/scalar: the subscript is an arithmetic expression
 *   evaluated after expansion; negative indices count from max+1
 *   (bash array.c: array_variable_part); an empty subscript is a bad
 *   subscript and an arithmetic syntax error is fatal to the current
 *   arithmetic context (sh_arith_error, no return).
 * DIAG_NAME supplies the variable name used in diagnostics.  Returns 0 on
 * success, 1 after a reported bad subscript.
 *
 * Resources: temporary key strings are freed here; VAL is borrowed (the
 * caller frees it); V is owned by its scope and mutated in place. */
int sh_store_assignment(shell* nonnull sh, var* nonnull v, const char* nullable eff_sub,
                        const char* nonnull diag_name, int append, const char* nonnull val)
{
        int ret = 0;
        if (eff_sub) {
                if (v->attrs & V_ASSOC) {
                        char* nonnull key = expand_to_string(sh, eff_sub);
                        if (!*key) {
                                warnx_("%s[%s]: bad array subscript", diag_name, eff_sub);
                                ret = 1;
                        } else {
                                sh_element_set(sh, v, 1, key, 0, append, val);
                        }
                        free(key);
                } else {
                        intmax_t idx = 0;
                        int er = sh_eval_subscript(sh, eff_sub, &idx);
                        if (er == 2) {
                                warnx_("%s[]: bad array subscript", diag_name);
                                ret = 1;
                        } else if (er == 1) {
                                /* no return: the error unwinds the caller's context */
                                sh_arith_error(sh, "%s: arithmetic syntax error: operand expected",
                                               eff_sub);
                        } else {
                                if (idx < 0) {
                                        intmax_t max = (v->attrs & (V_ARRAY | V_ASSOC))
                                                           ? var_array_max(v)
                                                           : 0;
                                        idx += max + 1;
                                }
                                if (idx < 0) {
                                        warnx_("%s[%s]: bad array subscript", diag_name, eff_sub);
                                        ret = 1;
                                } else {
                                        sh_element_set(sh, v, 1, NULL, idx, append, val);
                                }
                        }
                }
        } else {
                sh_element_set(sh, v, 0, NULL, 0, append, val);
        }
        return ret;
}

static int apply_assign(shell* nonnull sh, assign_item* nonnull ai, var_scope* nullable scope)
{
        if (sh_restricted_name(sh, ai->name)) {
                warnx_("%s: readonly variable", ai->name);
                return 1;
        }
        if (!strcmp(ai->name, "BASHOPTS") || !strcmp(ai->name, "SHELLOPTS") ||
            !strcmp(ai->name, "UID") || !strcmp(ai->name, "EUID") ||
            !strcmp(ai->name, "PPID") || !strcmp(ai->name, "BASH_VERSINFO")) {
                /* dynamic and readonly (bash) */
                warnx_("%s: readonly variable", ai->name);
                if (scope)
                        return 1;
                sh_throw(sh, EXN_ABORT, 1, 0);
        }
        if (scope && ai->sub) {
                strbuf nb;
                sb_init(&nb);
                sb_printf(&nb, "%s[%s]", ai->name, ai->sub);
                char* nonnull full = sb_finish(&nb);
                warnx_("`%s': not a valid identifier", full);
                free(full);
                return 0;
        }
        /* bash's OPTIND hook: any assignment restarts getopts */
        if (!strcmp(ai->name, "OPTIND"))
                sh->getopts.assigned = 1;
        /* expand the RHS now: earlier assignments on the same command line
         * are already visible (bash expands and assigns left to right) */
        assign_item_materialize(sh, ai);
        char* nullable rsub = NULL;
        char* nullable final_name = NULL;
        const char* nullable eff_sub = ai->sub;
        var* nullable v = NULL;
        var* nullable via_parent = NULL;
        int via_ref = 0;
        int ref_conflict = 0;
        int circular = 0;
        int temp_new = 0;
        var* nullable raw = var_find_raw(sh->scope, ai->name);
        if (raw && (raw->attrs & V_NAMEREF)) {
                via_ref = 1;
                var* nullable target = var_resolve_ex(sh->scope, ai->name, ai->sub,
                                                      &rsub, &final_name, &ref_conflict,
                                                      &circular);
                if (circular) {
                        warnx_("warning: %s: circular name reference", ai->name);
                        free(final_name);
                        free(rsub);
                        return 1;
                }
                if (!target && ref_conflict) {
                        warnx_("`%s': not a valid identifier", ai->name);
                        free(final_name);
                        free(rsub);
                        return 1;
                }
                if (rsub)
                        eff_sub = rsub;
                if (scope) {
                        /* temporary assignment through a nameref shadows the
                         * target name inside the command scope */
                        const char* nullable tname = final_name ? final_name : ai->name;
                        if (sh_var_noassign(sh, tname)) {
                                free(final_name);
                                free(rsub);
                                return 0;
                        }
                        if (target && (target->attrs & V_READONLY)) {
                                warnx_("%s: readonly variable", target->name);
                                free(final_name);
                                free(rsub);
                                return 0;
                        }
                        v = var_find_local(scope, tname);
                        if (!v) {
                                via_parent = target;
                                v = var_create(scope, tname);
                                temp_new = 1;
                                if (ai->append)
                                        assign_seed_append(v, via_parent);
                        }
                        v->attrs |= V_EXPORT;
                } else {
                        v = target;
                }
        } else {
                v = scope ? var_find_local(scope, ai->name) : var_find(sh->scope, ai->name);
                if (scope && !v)
                        via_parent = raw;
        }
        if (!strcmp(ai->name, "DIRSTACK")) {
                if (scope || !eff_sub) {
                        free(final_name);
                        free(rsub);
                        return 0;
                }
                intmax_t didx = 0;
                int der = sh_eval_subscript(sh, eff_sub, &didx);
                if (der == 0 && didx == 0) {
                        free(final_name);
                        free(rsub);
                        return 0;
                }
        }
        if ((v && (v->attrs & V_READONLY)) ||
            (scope && !v && raw && (raw->attrs & V_READONLY))) {
                warnx_("%s: readonly variable", ai->name);
                free(final_name);
                free(rsub);
                /* a temporary assignment is skipped, the command still runs */
                if (scope)
                        return 0;
                /* an assignment error discards the current input unit;
                 * file-like input resumes at the next command (bash) */
                sh_throw(sh, EXN_ABORT, 1, 0);
        }
        if (sh_var_noassign(sh, ai->name) ||
            (final_name && sh_var_noassign(sh, final_name))) {
                free(final_name);
                free(rsub);
                return 0;
        }
        if (via_ref) {
                if (!v) {
                        if (ref_conflict)
                                sh_error(sh, 1, "%s: not a valid identifier", ai->name);
                        v = var_set(sh->scope, final_name ? final_name : ai->name);
                }
                if (scope)
                        v->attrs |= V_EXPORT;
        } else if (scope) {
                if (!v) {
                        v = var_create(scope, ai->name);
                        temp_new = 1;
                        if (ai->append)
                                /* bash builds a temporary scalar from the old
                                 * value and conversion attrs, then keeps only x */
                                assign_seed_append(v, via_parent);
                }
                v->attrs |= V_EXPORT;
        } else {
                v = var_set(sh->scope, ai->name);
        }

        int append = ai->append;
        char* nonnull val = sh_convert_value(sh, v, ai->value, &append);
        if (temp_new)
                v->attrs &= ~(V_INTEGER | V_UPPER | V_LOWER | V_CAPCASE);

        int ret = sh_store_assignment(sh, v, eff_sub, ai->name, append, val);
        if (!ret && sh->opts.allexport && v)
                v->attrs |= V_EXPORT; /* set -a */
        free(val);
        free(final_name);
        free(rsub);
        return ret;
}

static const char* nullable array_elem_split(const char* nonnull s,
                                             const char* nullable* nonnull key_end,
                                             int* nonnull eappend)
{
        if (s[0] != '[')
                return NULL;
        for (const char* nonnull p = s + 1; *p; p++) {
                if (*p != ']')
                        continue;
                if (p[1] == '=') {
                        *key_end = p;
                        *eappend = 0;
                        return p + 2; /* points at value */
                }
                if (p[1] == '+' && p[2] == '=') {
                        *key_end = p;
                        *eappend = 1;
                        return p + 3; /* points at value */
                }
        }
        return NULL;
}

static void expand_array_values(shell* nonnull sh, word_list* nullable values,
                                strvec* nonnull vals, unsigned char* nullable* nullable forms_out)
{
        sv_init(vals);
        unsigned char* nullable forms = NULL;
        size_t nforms = 0;
        for (word_list* nullable w = values; w; w = w->next) {
                const char* nonnull raw = w->w->text;
                const char* nullable ke = NULL;
                int eapp = 0;
                int assign_form = raw[0] == '[' &&
                                  array_elem_split(raw, &ke, &eapp) != NULL;
                size_t before = vals->len;
                if (assign_form) {
                        /* [key]=value elements expand as assignment words:
                         * no field splitting, no pathname expansion */
                        char* nonnull s = expand_word_to_string_ir(sh, w->w);
                        sv_push_owned(vals, s);
                } else {
                        expand_word_ir(sh, w->w, XF_SPLIT | XF_GLOB | XF_TILDE, vals);
                }
                if (vals->len > nforms) {
                        forms = xrealloc(forms, vals->len);
                        memset(forms + nforms, 0, vals->len - nforms);
                        for (size_t i = before; i < vals->len; i++)
                                forms[i] = (unsigned char)assign_form;
                        nforms = vals->len;
                }
        }
        if (forms_out)
                *forms_out = forms;
        else
                free(forms);
}

static char* nonnull convert_array_value(shell* nonnull sh, var* nonnull v,
                                         const char* nonnull value, int* nonnull append)
{
        return sh_convert_value(sh, v, value, append);
}

static int apply_expanded_array_values(shell* nonnull sh, var* nonnull v,
                                       const strvec* nonnull vals,
                                       const unsigned char* nullable forms, int append)
{
        if (!append) {
                /* compound assignment replaces the whole value */
                if (v->attrs & V_ASSOC) {
                        var_assoc_clear(v);
                } else if (v->attrs & V_ARRAY) {
                        var_array_clear(v);
                } else if (v->value) {
                        free(v->value);
                        v->value = NULL;
                        v->attrs |= V_ARRAY;
                }
        }
        if (!(v->attrs & (V_ARRAY | V_ASSOC)))
                v->attrs |= V_ARRAY; /* even an empty compound assignment is an array */
        if (!append)
                v->assigned = 1;

        size_t next = 0;
        if (append) {
                if (v->attrs & V_ASSOC)
                        next = v->assoc_len;
                else if (v->attrs & V_ARRAY)
                        next = (size_t)(var_array_max(v) + 1);
        }

        if (v->attrs & V_ASSOC) {
                int any_explicit = 0;
                for (size_t i = 0; i < vals->len; i++) {
                        const char* nonnull s = vals->v[i];
                        const char* nullable ke = NULL;
                        int eapp = 0;
                        if ((!forms || forms[i]) && array_elem_split(s, &ke, &eapp)) {
                                any_explicit = 1;
                                break;
                        }
                }
                if (!any_explicit) {
                        /* bare key/value pairs: a=(k1 v1 k2 v2) */
                        for (size_t i = 0; i < vals->len; i += 2) {
                                const char* nonnull key = vals->v[i];
                                const char* nonnull value = (i + 1 < vals->len) ? vals->v[i + 1] : "";
                                int eapp = 0;
                                char* nonnull cv = convert_array_value(sh, v, value, &eapp);
                                var_assoc_set(v, key, cv);
                                free(cv);
                        }
                } else {
                        for (size_t i = 0; i < vals->len; i++) {
                                const char* nonnull s = vals->v[i];
                                const char* nullable ke = NULL;
                                int eapp = 0;
                                const char* nullable eq = array_elem_split(s, &ke, &eapp);
                                if (!eq) {
                                        warnx_("must use subscript when assigning associative array");
                                        sh_throw(sh, EXN_ABORT, 1, 0);
                                }
                                char* nonnull key = xstrndup(s + 1, (size_t)(ke - s - 1));
                                if (!*key) {
                                        warnx_("%s[\"\"]: bad array subscript", v->name);
                                        free(key);
                                        return 1;
                                }
                                char* nonnull cv = convert_array_value(sh, v, eq, &eapp);
                                sh_element_set(sh, v, 1, key, 0, eapp, cv);
                                free(cv);
                                free(key);
                        }
                }
        } else {
                for (size_t i = 0; i < vals->len; i++) {
                        const char* nonnull s = vals->v[i];
                        size_t idx = next;
                        int eapp = 0;
                        const char* nonnull value = s;
                        const char* nullable ke = NULL;
                        const char* nullable eq =
                            (!forms || forms[i]) ? array_elem_split(s, &ke, &eapp) : NULL;
                        if (eq) {
                                char* nonnull subtext = xstrndup(s + 1, (size_t)(ke - s - 1));
                                if (!*subtext) {
                                        free(subtext);
                                        warnx_("%s: bad array subscript", s);
                                        return 1;
                                }
                                if (!strcmp(subtext, "*") || !strcmp(subtext, "@")) {
                                        free(subtext);
                                        warnx_("%s: cannot assign to non-numeric index", s);
                                        return 1;
                                }
                                intmax_t explicit_idx = 0;
                                int er = sh_eval_subscript(sh, subtext, &explicit_idx);
                                free(subtext);
                                if (er) {
                                        warnx_("%s: bad array subscript", s);
                                        return 1;
                                }
                                if (explicit_idx < 0)
                                        explicit_idx += var_array_max(v) + 1;
                                if (explicit_idx < 0) {
                                        warnx_("%s: bad array subscript", s);
                                        return 1;
                                }
                                idx = (size_t)explicit_idx;
                                char* nullable cv = convert_array_value(sh, v, eq, &eapp);
                                sh_element_set(sh, v, 1, NULL, explicit_idx, eapp, cv);
                                free(cv);
                                next = idx + 1;
                                continue;
                        }
                        int capp = 0;
                        char* nonnull cv = convert_array_value(sh, v, value, &capp);
                        sh_element_set(sh, v, 1, NULL, (intmax_t)idx, 0, cv);
                        free(cv);
                        next = idx + 1;
                }
        }
        return 0;
}

static int apply_array_item(shell* nonnull sh, array_item* nonnull ai, var_scope* nullable scope)
{
        if (!strcmp(ai->name, "DIRSTACK"))
                return 0; /* bash ignores whole-array DIRSTACK assignments */
        if (strchr(ai->name, '[')) {
                warnx_("%s: cannot assign list to array member", ai->name);
                return 1;
        }
        if (sh_restricted_name(sh, ai->name)) {
                warnx_("%s: readonly variable", ai->name);
                return 1;
        }
        var* nullable v = scope ? var_find_local(scope, ai->name) : var_find(sh->scope, ai->name);
        if (v && (v->attrs & V_READONLY) && !ai->allow_ro) {
                warnx_("%s: readonly variable", ai->name);
                if (scope)
                        return 1;
                sh_throw(sh, EXN_ABORT, 1, 0);
        }
        if (ai->after_command && ai->attr_hint && v) {
                if (ai->attr_hint & V_ASSOC) {
                        if (!(v->attrs & V_ASSOC)) {
                                char* nullable old = v->value;
                                v->value = NULL;
                                v->attrs |= V_ASSOC;
                                v->attrs &= ~V_ARRAY;
                                if (old) {
                                        var_assoc_set(v, "0", old);
                                        free(old);
                                }
                        }
                }
                if (ai->attr_hint & V_ARRAY)
                        v->attrs |= V_ARRAY;
        }
        if (sh_var_noassign(sh, ai->name)) {
                if (!ai->has_expanded) {
                        strvec tmp;
                        expand_array_values(sh, ai->values, &tmp, NULL);
                        sv_free(&tmp);
                }
                return 0;
        }
        if (v && (v->attrs & V_NAMEREF)) {
                /* unresolved nameref target: create it instead of writing to the
                 * nameref itself (bash: ref+=(x) creates the target array) */
                v = var_set(sh->scope, ai->name);
        } else if (scope) {
                if (!v)
                        v = var_create(scope, ai->name);
                v->attrs |= V_EXPORT;
        } else if (!v) {
                v = var_set(sh->scope, ai->name);
        }

        if (ai->has_expanded)
                return apply_expanded_array_values(sh, v, &ai->expanded,
                                                   ai->expanded_form, ai->append);
        return sh_apply_array_values(sh, v, ai->values, ai->append);
}

static void free_array_items(array_item* nullable a)
{
        while (a) {
                array_item* nullable n = a->next;
                free(a->name);
                if (a->has_expanded)
                        sv_free(&a->expanded);
                free(a->expanded_form);
                free(a);
                a = n;
        }
}

static func_body* nonnull func_body_new(const char* nonnull name, const char* nullable source,
                                        int line, command* nonnull cmd, redirect* nullable redirs)
{
        func_body* nonnull fb = xmalloc(sizeof(*fb));
        fb->refs = 1; /* owned by the hash table until replaced/unset */
        fb->name = xstrdup(name);
        fb->source = source ? xstrdup(source) : NULL;
        fb->line = line;
        fb->cmd = astcopy_command(cmd);
        fb->redirs = astcopy_redirects(redirs);
        return fb;
}

static void func_body_ref(func_body* nonnull fb)
{
        fb->refs++;
}

static void func_body_unref(func_body* nonnull fb)
{
        if (--fb->refs == 0) {
                free(fb->name);
                free(fb->source);
                astfree_command(fb->cmd);
                astfree_redirects(fb->redirs);
                free(fb);
        }
}

static unsigned next_func_id = 1;

/* bash valid_function_word: default mode allows almost any unquoted word
 * without `$' (or a process-substitution word); posix mode additionally
 * requires a shell identifier. */
static int func_name_ok(shell* nonnull sh, const char* nonnull name)
{
        if (!*name)
                return 0;
        if (sh->opts.posix)
                return sh_is_valid_name(name);
        if (strstr(name, "$") || strstr(name, "<(") || strstr(name, ">("))
                return 0;
        for (const char* nonnull p = name; *p; p++) {
                unsigned char c = (unsigned char)*p;
                if (c <= ' ' || c == 0x7f || strchr("'\"\\;|&<>()", c))
                        return 0;
        }
        return 1;
}

static int define_function(shell* nonnull sh, const char* nonnull name, command* nonnull body, redirect* nullable redirs,
                           const char* nullable src_text, const char* nullable body_text, int line)
{
        if (!func_name_ok(sh, name)) {
                warnx_("`%s': not a valid identifier", name);
                return 1;
        }
        func_entry* nullable f = sh_find_function(sh, name);
        if (f && (f->attrs & V_READONLY)) {
                warnx_("%s: readonly function", name);
                return 1;
        }
        const char* nullable src = var_get_str(sh->scope, "BASH_SOURCE");
        if (!src || !*src)
                src = sh->cf.argv0; /* -c functions come from $0 (bash) */
        func_body* nonnull nb = func_body_new(name, src ? src : "", line, body, redirs);
        if (!f) {
                f = xcalloc(1, sizeof(*f));
                f->id = next_func_id++;
                f->name = xstrdup(name);
                f->next = sh->cmds.functions;
                sh->cmds.functions = f;
                unsigned b = func_hash_bucket(name);
                f->hnext = sh->cmds.func_hash[b];
                sh->cmds.func_hash[b] = f;
        } else {
                func_body_unref(f->body);
        }
        f->body = nb;
        f->line = line;
        free(f->source_text);
        f->source_text = src_text ? xstrdup(src_text) : NULL;
        free(f->body_text);
        f->body_text = body_text ? xstrdup(body_text) : NULL;
        free(f->source);
        f->source = xstrdup(src ? src : "");
        return 0;
}

/* push/pop an array element for function frames (BASH_SOURCE, FUNCNAME) */

/* detach the current contents of V into SV, leaving V empty */
static void arr_detach(arr_save* nonnull sv, var* nonnull v)
{
        sv->arr = v->array;
        sv->len = v->array_len;
        sv->sparse = v->sparse;
        v->array = NULL;
        v->array_len = 0;
        v->sparse = NULL;
}

/* iterate the detached contents saved in SV */
static int arr_saved_next(arr_save* nonnull sv, var_array_iter* nonnull it, intmax_t* nonnull idx, char* nonnull* nonnull val)
{
        if (!it->v) {
                sv->view.array = sv->arr;
                sv->view.array_len = sv->len;
                sv->view.sparse = sv->sparse;
                var_array_iter_init(it, &sv->view);
        }
        return var_array_iter_next(it, idx, val);
}

static arr_save arr_push(shell* nonnull sh, const char* nonnull varname, const char* nonnull value)
{
        arr_save sv = {0};
        /* unset FUNCNAME disables it for good (bash) */
        if (!strcmp(varname, "FUNCNAME") && sh->cf.funcname_disabled)
                return sv;
        var* nullable bsv = var_find(sh->scope, varname);
        if (!bsv)
                bsv = var_set(sh->scope, varname);
        bsv->attrs |= V_ARRAY;
        if (var_name_noassign(varname))
                bsv->attrs |= V_NOASSIGN;
        arr_detach(&sv, bsv);
        var_array_set(bsv, 0, value ? value : "");
        var_array_iter it = {0};
        intmax_t idx;
        char* nonnull val;
        while (arr_saved_next(&sv, &it, &idx, &val))
                var_array_set(bsv, (size_t)idx + 1, val);
        sv.v = bsv;
        sv.name = varname;
        sv.id = bsv->id;
        return sv;
}

/* BASH_ARGC/BASH_ARGV are a stack with the newest frame at index 0.
 * Frames are pushed and popped in place (bash's push_args/pop_args), never
 * detached: a main frame seeded while a frame is active must survive that
 * frame's pop. */
static var* nonnull arg_array(shell* nonnull sh, const char* nonnull name)
{
        var* nonnull v = var_find(sh->scope, name);
        if (!v)
                v = var_set(sh->scope, name);
        v->attrs |= V_ARRAY | V_NOASSIGN;
        return v;
}

static void arr_shift_right(var* nonnull v, size_t n)
{
        if (n == 0)
                return;
        intmax_t max = var_array_max(v);
        for (intmax_t i = max; i >= 0; i--) {
                char* nullable val = var_array_get(v, i);
                if (val)
                        var_array_set(v, (size_t)i + n, val);
                else
                        var_array_unset(v, i + (intmax_t)n);
        }
}

static void arr_shift_left(var* nonnull v)
{
        intmax_t max = var_array_max(v);
        if (max < 0)
                return;
        for (intmax_t i = 1; i <= max; i++) {
                char* nullable val = var_array_get(v, i);
                if (val)
                        var_array_set(v, (size_t)(i - 1), val);
                else
                        var_array_unset(v, i - 1);
        }
        var_array_unset(v, max);
}

/* push one call frame: ARGC entry plus its ARGV block, both at index 0 */
static void args_frame_push(shell* nonnull sh, int argc, char* nullable* nullable argv)
{
        var* nonnull av = arg_array(sh, "BASH_ARGC");
        var* nonnull vv = arg_array(sh, "BASH_ARGV");
        arr_shift_right(av, 1);
        arr_shift_right(vv, (size_t)argc);
        char buf[32];
        snprintf(buf, sizeof(buf), "%d", argc);
        var_array_set(av, 0, buf);
        for (int i = 0; i < argc; i++)
                var_array_set(vv, (size_t)i, argv[argc - 1 - i] ? argv[argc - 1 - i] : "");
}

static void args_frame_pop(shell* nonnull sh)
{
        var* nullable av = var_find_raw(sh->scope, "BASH_ARGC");
        if (!av || !(av->attrs & V_ARRAY))
                return;
        char* nullable top = var_array_get(av, 0);
        intmax_t count = 0;
        if (top && !sh_parse_int(top, 10, 0, INT_MAX, &count))
                count = 0;
        arr_shift_left(av);
        var* nullable vv = var_find_raw(sh->scope, "BASH_ARGV");
        if (!vv || !(vv->attrs & V_ARRAY))
                return;
        for (int i = 0; i < (int)count; i++)
                arr_shift_left(vv);
}

static void arr_pop(shell* nonnull sh, arr_save* nonnull sv)
{
        if (!sv->v)
                return;
        /* the variable may have been unset or rebound since: never touch a
         * stale pointer, and never free an array someone else owns */
        var* nullable cur = var_find_raw(sh->scope, sv->name);
        if (!cur || cur != sv->v || cur->id != sv->id)
                return;
        var_array_clear(cur);
        cur->array = sv->arr;
        cur->array_len = sv->len;
        cur->sparse = sv->sparse;
}

/* restore positional parameters saved around a function/source/trap; an
 * allocation made inside is freed unless it is the saved one */
static void positional_restore(shell* nonnull sh, char* nullable* nullable argv, int argc, char* nullable* nullable alloc, size_t cap)
{
        if (sh->cf.argv_alloc && sh->cf.argv_alloc != alloc) {
                for (size_t i = 0; i < sh->cf.argv_alloc_len; i++)
                        free(sh->cf.argv_alloc[i]);
                free(sh->cf.argv_alloc);
        }
        sh->cf.argv = argv;
        sh->cf.argc = argc;
        sh->cf.argv_alloc = alloc;
        sh->cf.argv_alloc_len = cap;
}

/* Restore the caller's execution context after a function body returns or
 * unwinds.  bash executes a function in a new variable context and restores
 * the caller's positional parameters, options, loop nesting and name on
 * every exit path (execute_cmd.c: execute_function); because errors longjmp
 * out, the same restoration is needed on normal return, redirect setup
 * failure and exception unwinding.
 *
 * FNScope is the scope created for this call and is freed here.  The
 * OPTIND/getopts state is only restored when the function created a local
 * OPTIND (bash getopts.c: getopts_save/getopts_restore).  Saved argv is a
 * borrowed pointer restored by positional_restore.
 *
 * Resources: frees FNScope (and its locals) last; must not be called
 * twice for the same call (func_depth/scope would be restored twice). */
static void function_context_leave(shell* nonnull sh, var_scope* nonnull fnscope,
                                   char* nullable* nullable save_argv, int save_argc,
                                   char* nullable* nullable save_aalloc, size_t save_acap,
                                   var_scope* nonnull save_scope, var_scope* nullable save_fscope,
                                   int save_loop, const char* nullable save_fn, getopts_state gs)
{
        sh->nest.loop = save_loop;
        sh->cf.funcname = save_fn;
        sh_restore_options(sh);
        sh->cf.func_depth--;
        sh->scope = save_scope;
        sh->function_scope = save_fscope;
        positional_restore(sh, save_argv, save_argc, save_aalloc, save_acap);
        if (var_find_local_raw(fnscope, "OPTIND"))
                sh_getopts_restore(sh, gs);
        scope_free(fnscope);
}

static int exec_function_call(shell* nonnull sh, func_entry* nonnull fn, int argc, char* nullable* nonnull argv)
{
        char* nullable* nullable save_argv = sh->cf.argv;
        int save_argc = sh->cf.argc;
        char* nullable* nullable save_aalloc = sh->cf.argv_alloc;
        size_t save_acap = sh->cf.argv_alloc_len;
        var_scope* nonnull save_scope = sh->scope;
        var_scope* nullable save_fscope = sh->function_scope;
        int save_loop = sh->nest.loop;
        const char* nullable save_fn = sh->cf.funcname;
        /* a function with its own OPTIND must not disturb the caller's
         * getopts state (bash restores it on return) */
        getopts_state gs = sh_getopts_save(sh);

        const char* nullable fnc = var_get_str(sh->scope, "FUNCNEST");
        if (fnc && *fnc) {
                intmax_t lim = 0;
                if (sh_parse_int(fnc, 10, 1, INT_MAX, &lim) &&
                    sh->cf.func_depth >= lim) {
                        warnx_("%s: maximum function nesting level exceeded (%jd)",
                               fn->name, lim);
                        sh_throw(sh, EXN_FATAL, 1, 0);
                }
        }

        func_body* nonnull fb = fn->body;
        func_body_ref(fb);

        var_scope* nonnull fnscope = scope_new(sh->scope);
        sh->cf.argv = argc > 1 ? &argv[1] : NULL;
        sh->cf.argc = argc - 1;
        sh->cf.argv_alloc = NULL; /* the caller owns this list */
        sh->cf.argv_alloc_len = 0;
        sh->scope = fnscope;
        sh->function_scope = fnscope;
        sh->cf.func_depth++;
        sh->nest.loop = 0;
        /* funcname borrows from fb, held by this call until leave */
        sh->cf.funcname = fb->name;

        int pmark = procsub_mark(sh);
        redir_save fsv = {0};
        int fsaved = 0;
        arr_save ssv = {0};
        arr_save fnsv = {0};
        arr_save lsv = {0};
        int args_frame = 0;
        int save_main = sh->cf.main_frames;
        int st = 0;
        exn_frame f = {0};
        if (setjmp(f.jb) == 0) {
                exn_push(sh, &f);
                if (fb->redirs) {
                        if (apply_redirects(sh, fb->redirs, &fsv) < 0) {
                                exn_unwind(sh, &f);
                                restore_fds(&fsv);
                                function_context_leave(sh, fnscope, save_argv, save_argc,
                                                       save_aalloc, save_acap, save_scope,
                                                       save_fscope, save_loop, save_fn, gs);
                                procsub_close(sh, pmark);
                                func_body_unref(fb);
                                return 1;
                        }
                        save_stack_push(&fsv);
                        fsaved = 1;
                }
                ssv = arr_push(sh, "BASH_SOURCE", fb->source ? fb->source : "");
                fnsv = arr_push(sh, "FUNCNAME", fb->name);
                char lbuf[32];
                snprintf(lbuf, sizeof(lbuf), "%d", sh->ps.current_line);
                lsv = arr_push(sh, "BASH_LINENO", lbuf);
                if (sh->shopts.extdebug) {
                        args_frame_push(sh, argc > 0 ? argc - 1 : 0, argc > 0 ? argv + 1 : NULL);
                        args_frame = 1;
                }
                /* script files have an implicit "main" frame at the bottom; it is
                 * appended after the first function's frame, whose pop restores
                 * the array without it */
                if (sh->ps.script_mode && sh->cf.main_frames == 0 && !sh->cf.funcname_disabled) {
                        var* nonnull mfv = var_set(sh->scope, "FUNCNAME");
                        var_array_set(mfv, (size_t)(var_array_max(mfv) + 1), "main");
                        sh->cf.main_frames = 1;
                }
                int entry_skip = 0;
                if (sh->ts.ntrap_entries) {
                        int dbgst = run_debug_trap(sh, fb->line > 0 ? fb->line : sh->ps.current_line);
                        if (sh->xs.flow_kind != EXN_NONE) {
                                entry_skip = 1;
                                st = sh->xs.flow_code;
                        } else if (sh->shopts.extdebug && dbgst != 0) {
                                entry_skip = 1;
                                st = dbgst;
                        }
                }
                if (!entry_skip)
                        st = exec_command(sh, fb->cmd);
                if (sh->xs.flow_kind == EXN_RETURN) {
                        st = sh->xs.flow_code;
                        sh->xs.flow_kind = EXN_NONE; /* returned from this function */
                }
        } else {
                exn_unwind(sh, &f);
                fsaved = 0;
                restore_fds(&fsv);
                if (sh->xs.exn_kind == EXN_RETURN) {
                        st = sh->xs.exn_code;
                        sh->xs.exn_kind = EXN_NONE; /* handled by this frame */
                } else {
                        sh->xs.exn = f.prev;
                        function_context_leave(sh, fnscope, save_argv, save_argc, save_aalloc,
                                               save_acap, save_scope, save_fscope, save_loop,
                                               save_fn, gs);
                        procsub_close(sh, pmark);
                        arr_pop(sh, &ssv);
                        arr_pop(sh, &fnsv);
                        arr_pop(sh, &lsv);
                        if (args_frame)
                                args_frame_pop(sh);
                        sh->cf.main_frames = save_main;
                        func_body_unref(fb);
                        rethrow(sh);
                }
        }
        sh->xs.exn = f.prev;
        arr_pop(sh, &ssv);
        arr_pop(sh, &fnsv);
        arr_pop(sh, &lsv);
        if (args_frame)
                args_frame_pop(sh);
        sh->cf.main_frames = save_main;
        if (fsaved)
                save_stack_restore(&fsv);
        procsub_close(sh, pmark);

        /* RETURN only runs in the scope where it was set (or with -T),
         * and never recursively from inside a trap action */
        const char* nullable rt = sh_get_trap(sh, TRAP_RETURN);
        if (rt && *rt && strcmp(rt, "-") && !sh->ts.in_trap &&
            (sh_trap_set_depth(sh, TRAP_RETURN) == sh->cf.func_depth ||
             sh->opts.functrace || sh->shopts.extdebug)) {
                sh->ts.in_trap = 1;
                run_trap_text(sh, rt);
                sh->ts.in_trap = 0;
        }

        function_context_leave(sh, fnscope, save_argv, save_argc, save_aalloc, save_acap,
                               save_scope, save_fscope, save_loop, save_fn, gs);
        func_body_unref(fb);
        return st;
}

/* when an EXIT trap exists, catch fatal signals so it can run first.
 * Only take over signals still at SIG_DFL, and restore only those. */
static void arm_exit_trap_signals(shell* nonnull sh, int arm)
{
        struct sigaction sa;
        sigemptyset(&sa.sa_mask);
        for (size_t i = 0; i < sizeof(fatal_sigs) / sizeof(fatal_sigs[0]); i++) {
                int sig = fatal_sigs[i];
                if (arm) {
                        struct sigaction cur;
                        if (sh->ts.exit_armed[sig] || sigaction(sig, NULL, &cur) != 0)
                                continue;
                        if (cur.sa_handler != SIG_DFL)
                                continue;
                        memset(&sa, 0, sizeof(sa));
                        sa.sa_handler = trap_handler;
                        sigaction(sig, &sa, NULL);
                        sh->ts.exit_armed[sig] = 1;
                        sig_dirty_set(&sh->ts, sig, 1);
                } else {
                        if (!sh->ts.exit_armed[sig])
                                continue;
                        sh->ts.exit_armed[sig] = 0;
                        const char* nullable tr = sh_get_trap(sh, sig);
                        if (tr && *tr && strcmp(tr, "-"))
                                continue; /* an explicit trap owns it now */
                        struct sigaction cur;
                        if (sigaction(sig, NULL, &cur) == 0 && cur.sa_handler == trap_handler) {
                                memset(&sa, 0, sizeof(sa));
                                sa.sa_handler = SIG_DFL;
                                sigaction(sig, &sa, NULL);
                                sig_dirty_set(&sh->ts, sig, 0);
                        }
                }
        }
        sh->ts.exit_trap_armed = arm;
}

static void trap_handler(int sig)
{
        if (g_sig_shell && sig >= 0 && sig <= SH_MAX_SIG) {
                shell* nonnull sh = g_sig_shell;
                sh->ts.signal_pending[sig] = 1;
                sh->ts.signal_any = 1;
                sh->ts.last_signal = sig;
                if (sig == SIGCHLD) {
                        sh->ts.sigchld = 1;
                        reap_event* nullable q = sh->js.q;
                        if (!q)
                                return;
                        int save_errno = errno;
                        int wopts = WNOHANG | (sh->sess.job_control ? WUNTRACED | WCONTINUED : 0);
                        for (;;) {
                                int tail = sh->js.qtail;
                                int next = (tail + 1) % SH_REAPQ_CAP;
                                if (next == sh->js.qhead)
                                        break; /* full: main drains later */
                                int st = 0;
                                pid_t pid = waitpid(-1, &st, wopts);
                                if (pid <= 0 && errno == EINVAL && (wopts & WCONTINUED)) {
                                        wopts &= ~WCONTINUED;
                                        pid = waitpid(-1, &st, wopts);
                                }
                                if (pid <= 0)
                                        break;
                                q[tail].pid = pid;
                                q[tail].status = st;
                                sh->js.qtail = next;
                        }
                        errno = save_errno;
                }
        }
}

static void install_signal_trap(shell* nonnull sh, int sig, const char* nullable action)
{
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        if (!action || !strcmp(action, "-")) {
                sa.sa_handler = SIG_DFL;
        } else if (!*action) {
                sa.sa_handler = SIG_IGN;
        } else {
                sa.sa_handler = trap_handler;
                /* no SA_RESTART: blocking reads must be interruptible so the
                 * pending trap (e.g. SIGINT -> quitting=1) can run */
        }
        /* keep child notifications even after `trap - CHLD' */
        if (sig == SIGCHLD && sa.sa_handler == SIG_DFL)
                sa.sa_handler = trap_handler;
        if (sig == SIGCHLD && sa.sa_handler == trap_handler)
                sa.sa_flags |= SA_RESTART; /* do not EINTR unrelated waits */
        sigemptyset(&sa.sa_mask);
        sigaction(sig, &sa, NULL);
        sig_dirty_set(&sh->ts, sig, sa.sa_handler != SIG_DFL);
}

static void run_err_trap(shell* nonnull sh)
{
        int err_depth = 0;
        for (int i = 0; i < sh->ts.ntrap_entries; i++)
                if (sh->ts.traps[i].sig == TRAP_ERR)
                        err_depth = sh->ts.traps[i].set_depth;
        /* the ERR trap is visible only at the depth where it was set
         * (or deeper with errtrace) */
        if (sh->cf.func_depth != err_depth && !sh->opts.errtrace)
                return;
        const char* nullable action = sh_get_trap(sh, TRAP_ERR);
        if (!action || !*action || !strcmp(action, "-"))
                return;
        int save = sh->lc.status;
        int save_ignore = sh->xs.errexit_ignore;
        int save_line = sh->ps.trap_lineno;
        int save_et = sh->ts.in_err_trap;
        sh->xs.errexit_ignore++;
        sh->ts.in_err_trap++;
        sh->ps.trap_lineno = sh->ps.current_line;
        run_trap_text(sh, action);
        sh->ps.trap_lineno = save_line;
        sh->ts.in_err_trap = save_et;
        sh->xs.errexit_ignore = save_ignore;
        sh->lc.status = save;
}

/* ================= dispatch ================= */

static void autocd_echo(int argc, char* nullable* nonnull argv)
{
        fputs("cd --", stderr);
        for (int i = 0; i < argc; i++) {
                const char* nonnull s = argv[i];
                int need = !*s;
                for (const char* nonnull p = s; !need && *p; p++)
                        if (!(isalnum((unsigned char)*p) || strchr("_./:@%+=,~#-", *p)))
                                need = 1;
                fputc(' ', stderr);
                if (!need) {
                        fputs(s, stderr);
                        continue;
                }
                fputc('\'', stderr);
                for (const char* nonnull p = s; *p; p++) {
                        if (*p == '\'')
                                fputs("'\\''", stderr);
                        else
                                fputc(*p, stderr);
                }
                fputc('\'', stderr);
        }
        fputc('\n', stderr);
}

static int run_command_argv_bi(shell* nonnull sh, int argc, char* nullable* nonnull argv, int bypass_functions,
                               const builtin* nullable bi)
{
        if (argc == 0)
                return 0;
        if (!bypass_functions && !(bi && bi->special && sh->opts.posix)) {
                func_entry* nullable fn = sh_find_function(sh, argv[0]);
                if (fn)
                        return exec_function_call(sh, fn, argc, argv);
        }
        if (bi)
                return bi->fn(sh, argc, argv);
        if (sh->sess.interactive && sh->shopts.autocd && argv[0][0]) {
                int is_dir = 0;
                if (strchr(argv[0], '/')) {
                        struct stat st;
                        is_dir = stat(argv[0], &st) == 0 && S_ISDIR(st.st_mode);
                } else {
                        char* nullable sp = search_path_exec(sh, argv[0]);
                        if (sp)
                                free(sp);
                        else {
                                struct stat st;
                                is_dir = stat(argv[0], &st) == 0 && S_ISDIR(st.st_mode);
                        }
                }
                if (is_dir) {
                        autocd_echo(argc, argv);
                        char* nullable* nullable cdv =
                            xmalloc(((size_t)argc + 3) * sizeof(*cdv));
                        cdv[0] = (char*)"cd";
                        cdv[1] = (char*)"--";
                        for (int i = 0; i < argc; i++)
                                cdv[i + 2] = argv[i];
                        cdv[argc + 2] = NULL;
                        int st;
                        func_entry* nullable cdfn = sh_find_function(sh, "cd");
                        const builtin* nullable cdbi = find_builtin(sh, "cd");
                        if (cdfn)
                                st = exec_function_call(sh, cdfn, argc + 2, cdv);
                        else if (cdbi)
                                st = cdbi->fn(sh, argc + 2, cdv);
                        else
                                st = exec_external(sh, cdv);
                        free(cdv);
                        return st;
                }
        }
        return exec_external(sh, argv);
}

static int run_command_argv(shell* nonnull sh, int argc, char* nullable* nonnull argv, int bypass_functions)
{
        if (argc == 0)
                return 0;
        return run_command_argv_bi(sh, argc, argv, bypass_functions, find_builtin(sh, argv[0]));
}

static int run_debug_trap(shell* nonnull sh, int line)
{
        const char* nullable action = sh_get_trap(sh, TRAP_DEBUG);
        if (!action || !*action || !strcmp(action, "-") || sh->ts.in_trap)
                return 0;
        if (!sh_debug_trap_active(sh))
                return 0;
        int save = sh->lc.status;
        sh->ts.in_trap = 1;
        sh->sess.xtrace_level++;
        int st = exec_text_at(sh, action, line > 0 ? line : 1);
        sh->sess.xtrace_level--;
        sh->ts.in_trap = 0;
        sh->lc.status = save;
        return st;
}

/* bash runs DEBUG for fork-backed simple commands in the parent, before
 * make_child(), so trap side effects stay in the parent */
static void debug_pre_fork(shell* nonnull sh, command* nullable c, int* nonnull ran,
                           int* nonnull st)
{
        *ran = 0;
        *st = 0;
        if (!c || c->type != CMD_SIMPLE || !sh->ts.ntrap_entries)
                return;
        set_bash_command(sh, c);
        *ran = 1;
        *st = run_debug_trap(sh, c->line);
}

static int exec_argv_redirected(shell* nonnull sh, int argc, char* nullable* nonnull argv, redirect* nullable redirs,
                                const builtin* nullable bi)
{
        int is_exec = argc > 0 && argv[0][0] == 'e' && !strcmp(argv[0], "exec");
        redir_save sv = {0};
        int saved = 0;
        if (apply_redirects(sh, redirs, &sv) < 0) {
                /* bash rolls back everything on a failed redirect list */
                restore_fds(&sv);
                return 1;
        }
        if (sh->ec.pipe_amp) {
                /* |& redirects stderr after the command's own redirections */
                dup2(1, 2);
                sh->ec.pipe_amp = 0;
        }
        if (!is_exec && redirs) {
                save_stack_push(&sv);
                saved = 1;
        }
        int st = run_command_argv_bi(sh, argc, argv, 0, bi);
        if (saved) {
                save_stack_restore(&sv);
        } else if (sv.v) {
                /* exec kept the redirects: drop the saved originals */
                for (size_t i = 0; i < sv.n; i++)
                        if (sv.v[i].saved >= 0)
                                close(sv.v[i].saved);
                free(sv.v);
        }
        return st;
}

/* Set up a forked pipeline element child and run its command.
 *
 * bash's execute_pipeline forks each element and in the child connects the
 * pipe ends (prev_read -> stdin, fds[1] -> stdout unless last), joins the
 * process group, carries the DEBUG-pre-trap state, and executes the element
 * (preserving the jobs table for pipeline elements).  ASYNC is the `&'
 * form built by exec_async, which additionally marks async_child and records
 * job_pgid so the child knows it is a background job; the synchronous
 * pipeline path leaves those alone.
 *
 * Resources: consumes/dups and closes the child's copies of the pipe fds
 * (caller's fds array stays stack-owned in the parent); never returns --
 * child_run ends in child_exec_exit/_exit. */
static void pipeline_child_run(shell* nonnull sh, command* nonnull c, int i, int n,
                               int prev_read, int* nonnull fds, pid_t pgid,
                               int pre_ran, int pre_st, int async_child)
{
        job_pgid_set(sh, 0, pgid < 0 ? 0 : pgid, 1);
        if (async_child) {
                sh->sess.async_child = 1;
                if (sh->sess.job_control)
                        sh->sess.job_pgid = getpgrp();
        }
        if (pre_ran) {
                sh->ec.debug_pre_trap = 1;
                sh->ec.debug_pre_status = pre_st;
        }
        if (prev_read >= 0 && prev_read != 0) {
                dup2(prev_read, 0);
                close(prev_read);
        }
        if (i < n - 1) {
                if (fds[1] != 1) {
                        dup2(fds[1], 1);
                        close(fds[1]);
                }
                /* the read end may already be fd 0/1: keep it then */
                if (fds[0] != 0 && fds[0] != 1)
                        close(fds[0]);
                if (c->u.pipeline.pipe_amp[i])
                        sh->ec.pipe_amp = 1;
        }
        child_run(sh, c->u.pipeline.cmds[i], -1, -1, 1);
}

static int exec_async(shell* nonnull sh, command* nonnull c)
{
        if (c->type == CMD_PIPELINE && c->u.pipeline.n > 1 &&
            !c->u.pipeline.negate && !c->redirs) {
                int n = c->u.pipeline.n;
                pid_t* nonnull pids = xmalloc((size_t)n * sizeof(pid_t));
                char* nullable* nonnull cmds = xcalloc((size_t)n, sizeof(*cmds));
                int prev_read = -1;
                int made = 0;
                pid_t pgid = -1;
                for (int i = 0; i < n; i++) {
                        int fds[2] = {-1, -1};
                        if (i < n - 1 && pipe(fds) < 0) {
                                warnx_("pipe: %s", strerror(errno));
                                break;
                        }
                        int pre_ran = 0, pre_st = 0;
                        debug_pre_fork(sh, c->u.pipeline.cmds[i], &pre_ran, &pre_st);
                        if (sh->xs.flow_kind != EXN_NONE) {
                                if (i < n - 1) {
                                        close(fds[0]);
                                        close(fds[1]);
                                }
                                if (prev_read >= 0)
                                        close(prev_read);
                                for (int k = 0; k < made; k++)
                                        free(cmds[k]);
                                free(cmds);
                                free(pids);
                                return sh->xs.flow_code;
                        }
                        fflush(NULL);
                        pid_t pid = fork();
                        if (pid < 0) {
                                warnx_("fork: %s", strerror(errno));
                                if (i < n - 1) {
                                        close(fds[0]);
                                        close(fds[1]);
                                }
                                break;
                        }
                        if (pid == 0)
                                pipeline_child_run(sh, c, i, n, prev_read, fds, pgid,
                                                   pre_ran, pre_st, 1);
                        pids[i] = pid;
                        cmds[i] = command_to_text(c->u.pipeline.cmds[i]);
                        made++;
                        job_pgid_set(sh, pid, pgid < 0 ? pid : pgid, 0);
                        if (pgid < 0)
                                pgid = pid;
                        if (prev_read >= 0)
                                close(prev_read);
                        if (i < n - 1) {
                                close(fds[1]);
                                prev_read = fds[0];
                        }
                }
                if (prev_read >= 0)
                        close(prev_read);
                if (made != n) {
                        if (pgid > 0 && sh->sess.job_control)
                                kill(-pgid, SIGTERM);
                        for (int i = 0; i < made; i++) {
                                wait_for_pid(sh, pids[i]);
                                free(cmds[i]);
                        }
                        free(cmds);
                        free(pids);
                        return 1;
                }
                char* nonnull full = c->src_text ? xstrdup(c->src_text)
                                                 : command_to_text(c);
                job_add(sh, pids, n, pgid, full, cmds, 0);
                sh->lc.bg_pid = pids[n - 1];
                for (int i = 0; i < n; i++)
                        free(cmds[i]);
                free(cmds);
                free(full);
                free(pids);
                return 0;
        }
        int pre_ran = 0, pre_st = 0;
        debug_pre_fork(sh, c, &pre_ran, &pre_st);
        if (sh->xs.flow_kind != EXN_NONE)
                return sh->xs.flow_code;
        fflush(NULL);
        pid_t pid = fork();
        if (pid < 0) {
                warnx_("fork: %s", strerror(errno));
                return 1;
        }
        if (pid == 0) {
                job_pgid_set(sh, 0, 0, 1);
                sh->sess.async_child = 1;
                if (sh->sess.job_control)
                        sh->sess.job_pgid = getpgrp();
                if (pre_ran) {
                        sh->ec.debug_pre_trap = 1;
                        sh->ec.debug_pre_status = pre_st;
                }
                child_run(sh, c, -1, -1, 0);
        }
        job_pgid_set(sh, pid, pid, 0);
        char* nonnull txt = !c            ? xstrdup("")
                            : c->src_text ? xstrdup(c->src_text)
                                          : command_to_text(c);
        job_add(sh, &pid, 1, pid, txt, NULL, 0);
        free(txt);
        sh->lc.bg_pid = pid;
        return 0;
}

/* ================= pipelines ================= */

/* decimal form of a status; BUF needs 25 bytes. avoids snprintf per command */
static const char* nonnull status_text(char* nonnull buf, int st)
{
        char* nonnull p = buf + 24;
        *p = 0;
        unsigned u = st < 0 ? (unsigned)-st : (unsigned)st;
        do {
                *--p = (char)('0' + u % 10);
                u /= 10;
        } while (u);
        if (st < 0)
                *--p = '-';
        return p;
}

/* PIPESTATUS=(status of each pipeline element) */
static void set_pipestatus(shell* nonnull sh, const int* nonnull sts, int n)
{
        var* nonnull v = hot_var_get(sh->scope, &hv_pipestatus, "PIPESTATUS");
        char buf[32];
        /* common case: one-element array, update the string in place */
        if (n == 1 && (v->attrs & V_ARRAY) && !(v->attrs & (V_ASSOC | V_READONLY)) &&
            v->array_len == 1 && !v->sparse && v->array[0]) {
                const char* nonnull ns = status_text(buf, sts[0]);
                char* nonnull old = v->array[0];
                if (strcmp(old, ns) == 0)
                        return;
                size_t nl = strlen(ns);
                if (nl <= strlen(old)) {
                        memcpy(old, ns, nl + 1);
                } else {
                        v->array[0] = xstrdup(ns);
                        free(old);
                }
                v->assigned = 1;
                return;
        }
        if (v->attrs & V_ARRAY) {
                var_array_clear(v);
        } else if (v->attrs & V_ASSOC) {
                var_assoc_clear(v);
                v->attrs &= ~V_ASSOC;
        } else {
                free(v->value);
                v->value = NULL;
        }
        v->attrs |= V_ARRAY;
        for (int i = 0; i < n; i++)
                var_array_set(v, (size_t)i, status_text(buf, sts[i]));
}

static int exec_pipeline(shell* nonnull sh, command* nonnull c)
{
        int n = c->u.pipeline.n;
        int negate = c->u.pipeline.negate;
        if (n == 1) {
                int st;
                if (negate) {
                        sh->xs.errexit_ignore++;
                        st = exec_command(sh, c->u.pipeline.cmds[0]);
                        sh->xs.errexit_ignore--;
                } else {
                        st = exec_command(sh, c->u.pipeline.cmds[0]);
                }
                if (sh->xs.flow_kind != EXN_NONE)
                        return sh->xs.flow_code;
                set_pipestatus(sh, &st, 1);
                return negate ? !st : st;
        }
        pid_t* nonnull pids = xmalloc((size_t)n * sizeof(pid_t));
        int prev_read = -1;
        int last_here = 0;
        pid_t pgid = sh->sess.async_child && sh->sess.job_control && sh->sess.job_pgid > 0
                         ? sh->sess.job_pgid
                         : -1;
        for (int i = 0; i < n; i++) {
                int fds[2] = {-1, -1};
                if (i < n - 1 && pipe(fds) < 0) {
                        warnx_("pipe: %s", strerror(errno));
                        if (prev_read >= 0)
                                close(prev_read);
                        for (int k = 0; k < i; k++)
                                if (pids[k] > 0)
                                        wait_for_pid(sh, pids[k]);
                        free(pids);
                        return 1;
                }
                if (sh->shopts.lastpipe && !sh->sess.job_control && i == n - 1) {
                        /* lastpipe: run the last element in the current shell */
                        redir_save sv = {0};
                        int saved = 0;
                        if (prev_read >= 0) {
                                save_fd(&sv, 0);
                                if (prev_read != 0) {
                                        dup2(prev_read, 0);
                                        close(prev_read);
                                }
                                prev_read = -1;
                                saved = 1;
                        }
                        if (saved)
                                save_stack_push(&sv);
                        last_here = exec_command(sh, c->u.pipeline.cmds[i]);
                        if (saved)
                                save_stack_restore(&sv);
                        pids[i] = 0;
                        continue;
                }
                int pre_ran = 0, pre_st = 0;
                debug_pre_fork(sh, c->u.pipeline.cmds[i], &pre_ran, &pre_st);
                if (sh->xs.flow_kind != EXN_NONE) {
                        if (prev_read >= 0)
                                close(prev_read);
                        if (i < n - 1) {
                                close(fds[0]);
                                close(fds[1]);
                        }
                        for (int k = 0; k < i; k++)
                                if (pids[k] > 0)
                                        wait_for_pid(sh, pids[k]);
                        free(pids);
                        return sh->xs.flow_code;
                }
                fflush(NULL);
                pid_t pid = fork();
                if (pid < 0) {
                        warnx_("fork: %s", strerror(errno));
                        if (prev_read >= 0)
                                close(prev_read);
                        if (i < n - 1) {
                                close(fds[0]);
                                close(fds[1]);
                        }
                        for (int k = 0; k < i; k++)
                                if (pids[k] > 0)
                                        wait_for_pid(sh, pids[k]);
                        free(pids);
                        return 1;
                }
                if (pid == 0)
                        pipeline_child_run(sh, c, i, n, prev_read, fds, pgid, pre_ran,
                                           pre_st, 0);
                pids[i] = pid;
                job_pgid_set(sh, pid, pgid < 0 ? pid : pgid, 0);
                if (pgid < 0)
                        pgid = pid;
                if (prev_read >= 0)
                        close(prev_read);
                if (i < n - 1) {
                        close(fds[1]);
                        prev_read = fds[0];
                }
        }
        int st = 0;
        int last = 0;
        int* nonnull sts = xmalloc((size_t)n * sizeof(int));
        if (pgid > 0)
                terminal_give(sh, pgid);
        if (sh->sess.job_control) {
                char* nullable* nonnull cmds = xcalloc((size_t)n, sizeof(*cmds));
                for (int i = 0; i < n; i++)
                        cmds[i] = command_to_text(c->u.pipeline.cmds[i]);
                char* nonnull full = c->src_text ? xstrdup(c->src_text)
                                                 : command_to_text(c);
                job* nonnull j = job_add(sh, pids, n, pgid, full, cmds, 1);
                for (int i = 0; i < n; i++)
                        free(cmds[i]);
                free(cmds);
                free(full);
                wait_fg_job(sh, j);
                if (j->stopped) {
                        st = 128 + j->stop_sig;
                        for (int i = 0; i < n; i++)
                                sts[i] = j->pdone[i] ? status_from_wait(j->pstat[i])
                                                     : 128 + j->stop_sig;
                } else {
                        for (int i = 0; i < n; i++)
                                sts[i] = j->pdone[i] ? status_from_wait(j->pstat[i]) : 1;
                        st = sts[n - 1];
                        if (sh->opts.pipefail)
                                for (int i = 0; i < n; i++)
                                        if (sts[i] != 0)
                                                st = sts[i];
                        sh_job_remove(sh, j);
                }
        } else {
                for (int i = 0; i < n; i++) {
                        int s;
                        if (pids[i] == 0) {
                                s = last_here;
                        } else {
                                int raw = 0;
                                int r = sh_wait_pid(sh, pids[i], &raw, 0, NULL);
                                s = r == 1 ? status_from_wait(raw) : 127;
                        }
                        sts[i] = s;
                        if (i == n - 1)
                                last = s;
                        if (sh->opts.pipefail && s != 0)
                                st = s;
                }
                if (!sh->opts.pipefail)
                        st = last;
        }
        terminal_take(sh);
        set_pipestatus(sh, sts, n);
        free(sts);
        free(pids);
        if (sh->xs.flow_kind != EXN_NONE)
                return sh->xs.flow_code;
        if (negate)
                st = !st;
        return st;
}

/* ================= compound commands ================= */

/* Run a command in a "tested" context: an arithmetic error becomes
 * status 1 and execution continues (bash if/while/&&/|| behavior). */
static int exec_catching_arith(shell* nonnull sh, command* nonnull c)
{
        exn_frame f;
        exn_push(sh, &f);
        int st;
        if (setjmp(f.jb) == 0) {
                st = exec_command(sh, c);
        } else {
                exn_unwind(sh, &f);
                sh->xs.exn = f.prev;
                if (sh->xs.exn_kind != EXN_ARITH && sh->xs.exn_kind != EXN_ABORT)
                        rethrow(sh);
                st = 1;
        }
        sh->xs.exn = f.prev;
        return st;
}

/* Run a condition with errexit suppressed, restoring the suppression
 * depth even when it exits non-locally (return/break/continue). */
static int exec_cond(shell* nonnull sh, command* nonnull c)
{
        exn_frame f;
        exn_push(sh, &f);
        int save_ei = sh->xs.errexit_ignore++;
        int st = 0;
        if (setjmp(f.jb) == 0) {
                st = exec_catching_arith(sh, c);
        } else {
                exn_unwind(sh, &f);
                sh->xs.errexit_ignore = save_ei;
                rethrow(sh);
        }
        sh->xs.errexit_ignore = save_ei;
        sh->xs.exn = f.prev;
        return st;
}

static int exec_if(shell* nonnull sh, command* nonnull c)
{
        int st = exec_cond(sh, c->u.if_cmd.cond);
        if (sh->xs.flow_kind != EXN_NONE)
                return sh->xs.flow_code;
        if (st == 0)
                return exec_command(sh, c->u.if_cmd.then_part);
        if (c->u.if_cmd.else_part)
                return exec_command(sh, c->u.if_cmd.else_part);
        return 0;
}

/* run a loop body, catching break/continue.
 * returns 0 for normal completion, 1 for break, 2 for continue */
static int run_loop_body(shell* nonnull sh, command* nonnull body, int* nonnull st, int catch_arith)
{
        /* A loop is a single outermost command that can run unbounded
         * iterations, so the shared scratch region would grow with the
         * iteration count. Trim it back to the iteration start: everything
         * the body allocated is dead once it returns (values that must
         * survive are copied into variables). */
        arena* nullable scratch = sh_scratch_arena(sh);
        arena_checkpoint scratch_cp = {0};
        if (scratch)
                scratch_cp = arena_save(scratch);
        exn_frame f;
        exn_push(sh, &f);
        int save_ei = sh->xs.errexit_ignore;
        if (catch_arith)
                sh->xs.errexit_ignore++; /* condition is exempt from errexit */
        int res = 0;
        if (setjmp(f.jb) == 0) {
                *st = catch_arith ? exec_catching_arith(sh, body)
                                  : exec_command(sh, body);
        } else {
                exn_unwind(sh, &f);
                sh->xs.errexit_ignore = save_ei;
                if (sh->xs.exn_kind == EXN_BREAK) {
                        /* break N with fewer than N loops breaks out of all of
                         * them and continues after the outermost one */
                        if (--sh->xs.exn_count > 0 && sh->nest.loop > 1) {
                                sh->xs.exn = f.prev;
                                rethrow(sh);
                        }
                        *st = sh->xs.exn_code; /* break/continue status (bash) */
                        res = 1;
                } else if (sh->xs.exn_kind == EXN_CONTINUE) {
                        if (--sh->xs.exn_count > 0 && sh->nest.loop > 1) {
                                sh->xs.exn = f.prev;
                                rethrow(sh);
                        }
                        res = 2;
                } else {
                        sh->xs.exn = f.prev;
                        rethrow(sh);
                }
        }
        sh->xs.exn_kind = EXN_NONE; /* break/continue fully handled here */
        sh->xs.errexit_ignore = save_ei;
        sh->xs.exn = f.prev;
        if (sh->xs.flow_kind == EXN_BREAK || sh->xs.flow_kind == EXN_CONTINUE) {
                int kind = sh->xs.flow_kind;
                int code = sh->xs.flow_code;
                int count = --sh->xs.flow_count;
                if (count > 0 && sh->nest.loop > 1) {
                        /* leave pending for the enclosing loop level */
                } else {
                        sh->xs.flow_kind = EXN_NONE;
                        sh->xs.flow_count = 0;
                        if (kind == EXN_BREAK) {
                                *st = code;
                                res = 1;
                        } else {
                                res = 2;
                        }
                }
        }
        if (scratch)
                scratch_restore(sh, scratch_cp);
        return res;
}

/* run one loop command level; a rethrow skips the decrement */
static int run_loop_cmd(shell* nonnull sh, command* nonnull body, int* nonnull st, int catch_arith)
{
        int save = sh->nest.loop;
        sh->nest.loop++;
        int res = run_loop_body(sh, body, st, catch_arith);
        sh->nest.loop = save;
        return res;
}

static int exec_loop(shell* nonnull sh, command* nonnull c, int until)
{
        int st = 0;
        for (;;) {
                /* the condition is part of the loop: break/continue work
                 * there too (bash increments loop_level for the test) */
                int cs = 0;
                int lr = run_loop_cmd(sh, c->u.loop.cond, &cs, 1);
                if (sh->xs.flow_kind != EXN_NONE)
                        return sh->xs.flow_code;
                if (lr == 1)
                        break;
                if (until ? (cs == 0) : (cs != 0))
                        break;
                if (lr == 2)
                        continue; /* continue in the test skips the body (bash) */
                if (!c->u.loop.body)
                        continue;
                lr = run_loop_cmd(sh, c->u.loop.body, &st, 0);
                if (sh->xs.flow_kind != EXN_NONE)
                        return sh->xs.flow_code;
                if (lr == 1)
                        break;
        }
        return st;
}

static int number_len(size_t s)
{
        return s < 10 ? 1 : s < 100  ? 2
                        : s < 1000   ? 3
                        : s < 10000  ? 4
                        : s < 100000 ? 5
                                     : 6;
}

/* bash's multi-column select menu (print_select_list) */
static void select_print_menu(shell* nonnull sh, strvec* nonnull words)
{
        int COLS = 80;
        const char* nullable cs = var_get_str(sh->scope, "COLUMNS");
        if (cs && *cs) {
                intmax_t v = 0;
                if (sh_parse_int(cs, 10, 1, INT_MAX, &v))
                        COLS = (int)v;
        }
        size_t list_len = words->len;
        int indices_len = number_len(list_len);
        int max_elem_len = 0;
        for (size_t i = 0; i < list_len; i++) {
                int l = (int)strlen(words->v[i]);
                if (l > max_elem_len)
                        max_elem_len = l;
        }
        max_elem_len += indices_len + 2 + 2;
        int cols = max_elem_len ? COLS / max_elem_len : 1;
        if (cols == 0)
                cols = 1;
        int rows = list_len ? (int)list_len / cols + ((int)list_len % cols != 0) : 1;
        cols = list_len ? (int)list_len / rows + ((int)list_len % rows != 0) : 1;
        if (rows == 1) {
                rows = cols;
        }
        int first_indices_len = number_len((size_t)rows);
        for (int row = 0; row < rows; row++) {
                int ind = row;
                int pos = 0;
                for (;;) {
                        int ilen = pos == 0 ? first_indices_len : indices_len;
                        fprintf(stderr, "%*d) %s", ilen, ind + 1, words->v[ind]);
                        int elem_len = (int)strlen(words->v[ind]) + ilen + 2;
                        ind += rows;
                        if (ind >= (int)list_len)
                                break;
                        int from = pos + elem_len, to = pos + max_elem_len;
                        while (from < to) {
                                if (to / 8 > from / 8) {
                                        fputc('\t', stderr);
                                        from += 8 - from % 8;
                                } else {
                                        fputc(' ', stderr);
                                        from++;
                                }
                        }
                        pos += max_elem_len;
                }
                fputc('\n', stderr);
        }
}

/* evaluate one C-style for header expression */
static intmax_t for_arith(shell* nonnull sh, const word* nullable ir, const char* nonnull text,
                          int line, int* nonnull err)
{
        (void)line; /* bash's own $LINENO here is quirky; do not pin it */
        arena* nullable scratch = sh_scratch_arena(sh);
        arena_checkpoint scratch_cp = {0};
        if (scratch)
                scratch_cp = arena_save(scratch);
        char* nullable tmp = NULL;
        const char* nonnull src = text;
        if (ir) {
                tmp = expand_arith_word(sh, ir);
                src = tmp;
        } else if (expand_text_needs_pass(text)) {
                tmp = expand_arith_string(sh, text);
                src = tmp;
        }
        const char* nonnull q = src;
        while (*q == ' ' || *q == '\t' || *q == '\n')
                q++;
        /* an empty condition is true (bash) */
        intmax_t v = *q ? arith_eval(sh, src, err) : 1;
        if (*err)
                warnx_("%s: %s", arith_err_text(*err), src);
        if (scratch)
                scratch_restore(sh, scratch_cp);
        free(tmp);
        return v;
}

/* Run one iteration of for/select: assign VALUE to the loop variable,
 * then execute the body if present.
 *
 * bash's for_command executes by assigning each expanded word to the loop
 * variable and running the body (execute_cmd.c: execute_for_command); a
 * readonly variable is diagnosed and ends the loop with status 1 while the
 * rest of the script continues.  select uses the same iteration step with
 * a chosen menu entry (or "" for an invalid reply).  `break'/`continue' are
 * represented as flow state; an escaping flow (return or N>1 counts) makes
 * the caller return immediately.
 *
 * Returns 0 = next iteration, 1 = stop the loop, 2 = caller must return
 * sh->xs.flow_code.  *ST is updated with the iteration status.
 * Resources: VALUE is borrowed for this call (word list entry or ""); the
 * variable's old value is reused in place when long enough, otherwise
 * replaced (owned by its scope).  No other allocation. */
static int for_iterate(shell* nonnull sh, command* nonnull c, const char* nonnull value, int* nonnull st)
{
        /* re-fetch each time: the body may unset the variable */
        var* nonnull lv = var_set(sh->scope, c->u.for_cmd.var);
        if (lv->attrs & V_READONLY) {
                warnx_("%s: readonly variable", c->u.for_cmd.var);
                *st = 1;
                return 1;
        }
        size_t nl = strlen(value);
        if (lv->value && strlen(lv->value) >= nl)
                memcpy(lv->value, value, nl + 1);
        else {
                free(lv->value);
                lv->value = xstrdup(value);
        }
        if (lv->name[0] == 'L')
                sh_locale_var_changed(sh, lv->name);
        if (!c->u.for_cmd.body)
                return 0;
        int brk = run_loop_cmd(sh, c->u.for_cmd.body, st, 0);
        if (sh->xs.flow_kind != EXN_NONE)
                return 2;
        return brk == 1;
}

static int exec_for(shell* nonnull sh, command* nonnull c)
{
        int st = 0;
        if (c->u.for_cmd.arith) {
                int err = 0;
                int for_line = sh->ps.current_line;
                if (c->u.for_cmd.arith_init && *c->u.for_cmd.arith_init)
                        for_arith(sh, c->u.for_cmd.arith_ir_init, c->u.for_cmd.arith_init, for_line, &err);
                if (err)
                        return 1;
                for (;;) {
                        if (c->u.for_cmd.arith_cond) {
                                int err2 = 0;
                                intmax_t cv =
                                    for_arith(sh, c->u.for_cmd.arith_ir_cond, c->u.for_cmd.arith_cond, for_line, &err2);
                                if (err2) {
                                        st = 1;
                                        break;
                                }
                                if (!cv)
                                        break;
                        }
                        if (c->u.for_cmd.body) {
                                int brk = run_loop_cmd(sh, c->u.for_cmd.body, &st, 0);
                                if (sh->xs.flow_kind != EXN_NONE)
                                        return sh->xs.flow_code;
                                if (brk == 1)
                                        break;
                        }
                        if (c->u.for_cmd.arith_step && *c->u.for_cmd.arith_step) {
                                err = 0;
                                for_arith(sh, c->u.for_cmd.arith_ir_step, c->u.for_cmd.arith_step, for_line, &err);
                                if (err) {
                                        st = 1;
                                        break;
                                }
                        }
                }
                return st;
        }

        if (!sh_is_valid_name(c->u.for_cmd.var)) {
                warnx_("`%s': not a valid identifier", c->u.for_cmd.var);
                return 1; /* bash skips the loop but keeps going */
        }
        strvec words;
        sv_init(&words);
        words.a = sh_scratch_arena(sh);
        words.elems_in_arena = words.a != NULL;
        if (c->u.for_cmd.has_in) {
                for (word_list* nullable w = c->u.for_cmd.words; w; w = w->next)
                        expand_word_ir(sh, w->w, XF_SPLIT | XF_GLOB | XF_TILDE, &words);
        } else {
                for (int i = 0; i < sh->cf.argc; i++) {
                        const char* nonnull av = sh->cf.argv[i] ? sh->cf.argv[i] : "";
                        sv_push(&words, words.a ? arena_strdup(words.a, av) : xstrdup(av));
                }
        }
        if (sh_var_noassign(sh, c->u.for_cmd.var)) {
                sv_free(&words);
                return 1;
        }
        if (c->type == CMD_SELECT) {
                if (words.len == 0) {
                        sv_free(&words);
                        return 0; /* nothing to select from (bash) */
                }
                int menu = 1;
                st = 0;
                for (;;) {
                        if (menu)
                                select_print_menu(sh, &words);
                        /* PS3 is read for each prompt */
                        const char* nullable ps3 = var_get_str(sh->scope, "PS3");
                        if (!ps3)
                                ps3 = "#? ";
                        fputs(ps3, stderr);
                        fflush(stderr);
                        char* nullable line = NULL;
                        size_t cap = 0;
                        ssize_t rd = getline(&line, &cap, stdin);
                        if (rd < 0) {
                                free(line);
                                putchar('\n'); /* bash emits a newline on EOF */
                                st = 1;        /* EOF is a failure (bash) */
                                break;
                        }
                        int partial = rd > 0 && line[rd - 1] != '\n';
                        if (!partial)
                                while (rd > 0 && line[rd - 1] == '\n')
                                        line[--rd] = 0;
                        /* re-fetch each time: the body may unset these */
                        var* nonnull rv = var_set(sh->scope, "REPLY");
                        free(rv->value);
                        rv->value = xstrdup(line);
                        if (partial) {
                                /* an unterminated line at EOF is a read failure */
                                free(line);
                                putchar('\n');
                                st = 1;
                                break;
                        }
                        if (rd == 0) {
                                free(line);
                                menu = 1;
                                continue; /* empty reply reprints the menu */
                        }
                        menu = 0;
                        intmax_t sel = 0;
                        int sel_ok = sh_parse_int(line, 10, INT_MIN, INT_MAX, &sel);
                        free(line);
                        const char* nonnull chosen =
                            (sel_ok && sel >= 1 && (size_t)sel <= words.len) ? words.v[sel - 1] : "";
                        int fr = for_iterate(sh, c, chosen, &st);
                        if (fr == 2) {
                                sv_free(&words);
                                return sh->xs.flow_code;
                        }
                        if (fr == 1)
                                break;
                }
                sv_free(&words);
                return st;
        }
        for (size_t i = 0; i < words.len; i++) {
                int fr = for_iterate(sh, c, words.v[i], &st);
                if (fr == 2) {
                        sv_free(&words);
                        return sh->xs.flow_code;
                }
                if (fr == 1)
                        break;
        }
        sv_free(&words);
        return st;
}

static int exec_case(shell* nonnull sh, command* nonnull c)
{
        strvec wv;
        sv_init(&wv);
        wv.a = sh_scratch_arena(sh);
        wv.elems_in_arena = wv.a != NULL;
        expand_word_ir(sh, c->u.case_cmd.word, XF_TILDE | XF_CASE, &wv);
        /* multiple words (e.g. $@) are joined with spaces (bash) */
        strbuf subj;
        sb_init(&subj);
        for (size_t i = 0; i < wv.len; i++) {
                if (i)
                        sb_putc(&subj, ' ');
                sb_puts(&subj, wv.v[i]);
        }
        char* nonnull subject_s = sb_finish(&subj);
        const char* nonnull subject = subject_s;
        int st = 0;
        int executing = 0;
        for (case_clause* nullable cl = c->u.case_cmd.clauses; cl; cl = cl->next) {
                int matched = executing;
                if (!matched) {
                        for (word_list* nullable pw = cl->patterns; pw; pw = pw->next) {
                                unsigned char* nullable q = NULL;
                                char* nonnull pat = expand_pattern_word(sh, pw->w, &q);
                                char* nullable pat_l = NULL;
                                char* nullable subj_l = NULL;
                                unsigned char* nullable q_l = NULL;
                                const char* nonnull pat_use = pat;
                                const char* nonnull subj_use = subject;
                                if (sh->shopts.nocasematch) {
                                        pat_l = str_tolower_dup(pat);
                                        subj_l = str_tolower_dup(subject);
                                        q_l = sh_lower_qmask(pat, q, pat_l);
                                        pat_use = pat_l;
                                        subj_use = subj_l;
                                }
                                int m = sh->shopts.extglob
                                            ? sh_match_extglob(pat_use, q_l ? q_l : q, subj_use)
                                            : sh_match(pat_use, q_l ? q_l : q, subj_use);
#if EVIL_ENABLE_DEBUG
                                if (sh->dbg.case_trace && !strcmp(subject, "arch"))
                                        fprintf(stderr, "CASE pat=[%s] subj=[%s] m=%d executing=%d\n",
                                                pat, subject, m, executing);
#endif
                                free(pat);
                                free(q);
                                free(q_l);
                                free(pat_l);
                                free(subj_l);
                                if (m) {
                                        matched = 1;
                                        break;
                                }
                        }
                }
                if (!matched)
                        continue;
                if (cl->body)
                        st = exec_command(sh, cl->body);
                if (sh->xs.flow_kind != EXN_NONE)
                        break;
                if (cl->term == 0) {
                        break;
                } else if (cl->term == 1) {
                        executing = 1; /* ;& fall through */
                } else {
                        executing = 0; /* ;;& test next patterns */
                }
        }
        sv_free(&wv);
        free(subject_s);
        if (sh->xs.flow_kind != EXN_NONE)
                return sh->xs.flow_code;
        return st;
}

static int procsub_mark(shell* nonnull sh)
{
        return sh->ec.procsub_n;
}

static void procsub_close(shell* nonnull sh, int mark)
{
        while (sh->ec.procsub_n > mark)
                close(sh->ec.procsub_fds[--sh->ec.procsub_n]);
}

static int exec_compound(shell* nonnull sh, command* nonnull c)
{
        int pmark = procsub_mark(sh);
        redir_save sv = {0};
        int saved = 0;
        if (c->redirs) {
                if (apply_redirects(sh, c->redirs, &sv) < 0) {
                        restore_fds(&sv);
                        procsub_close(sh, pmark);
                        /* no inner command ran, so the compound itself
                         * triggers the ERR trap / errexit (bash) */
                        if (!sh->xs.errexit_ignore) {
                                run_err_trap(sh);
                                if (sh->opts.errexit)
                                        sh_throw(sh, EXN_ERREXIT, 1, 0);
                        }
                        return 1;
                }
                save_stack_push(&sv);
                saved = 1;
        }
        int st;
        switch (c->type) {
        case CMD_IF:
                st = exec_if(sh, c);
                break;
        case CMD_WHILE:
                st = exec_loop(sh, c, 0);
                break;
        case CMD_UNTIL:
                st = exec_loop(sh, c, 1);
                break;
        case CMD_FOR:
        case CMD_SELECT:
                st = exec_for(sh, c);
                break;
        case CMD_CASE:
                st = exec_case(sh, c);
                break;
        default:
                st = 0;
                break;
        }
        if (saved)
                save_stack_restore(&sv);
        procsub_close(sh, pmark);
        return st;
}

/* ================= coproc ================= */

static int exec_coproc(shell* nonnull sh, command* nonnull c)
{
        const char* nonnull nm = c->u.coproc.name;
        int ok = nm[0] == '_' || isalpha((unsigned char)nm[0]);
        for (const char* nonnull q = nm + 1; ok && *q; q++)
                if (!(*q == '_' || isalnum((unsigned char)*q)))
                        ok = 0;
        if (!ok) {
                warnx_("`%s': not a valid identifier", nm);
                return 1;
        }
        int to_child[2] = {-1, -1};
        int from_child[2] = {-1, -1};
        if (pipe(to_child) < 0 || pipe(from_child) < 0) {
                warnx_("coproc: pipe: %s", strerror(errno));
                if (to_child[0] >= 0) {
                        close(to_child[0]);
                        close(to_child[1]);
                }
                return 1;
        }
        fflush(NULL);
        pid_t pid = fork();
        if (pid < 0) {
                warnx_("coproc: fork: %s", strerror(errno));
                close(to_child[0]);
                close(to_child[1]);
                close(from_child[0]);
                close(from_child[1]);
                return 1;
        }
        if (pid == 0) {
                job_pgid_set(sh, 0, 0, 1);
                close(to_child[1]);
                close(from_child[0]);
                if (to_child[0] != 0) {
                        dup2(to_child[0], 0);
                        close(to_child[0]);
                }
                if (from_child[1] != 1) {
                        dup2(from_child[1], 1);
                        close(from_child[1]);
                }
                sh->sess.async_child = 1;
                if (sh->sess.job_control)
                        sh->sess.job_pgid = getpgrp();
                child_run(sh, c->u.coproc.body, -1, -1, 0);
        }
        job_pgid_set(sh, pid, pid, 0);
        close(to_child[0]);
        close(from_child[1]);
        /* close-on-exec: unrelated children must not inherit the coproc
         * pipe (an explicit redirection still works, dup2 clears it) */
        int wfd = fcntl(to_child[1], F_DUPFD_CLOEXEC, 10);
        int rfd = fcntl(from_child[0], F_DUPFD_CLOEXEC, 10);
        close(to_child[1]);
        close(from_child[0]);
        if (wfd < 0 || rfd < 0) {
                warnx_("coproc: dup: %s", strerror(errno));
                if (wfd >= 0)
                        close(wfd);
                if (rfd >= 0)
                        close(rfd);
                kill(pid, SIGTERM);
                int wst = 0;
                sh_wait_pid(sh, pid, &wst, 0, NULL);
                return 1;
        }
        var* nullable v = var_find(sh->scope, c->u.coproc.name);
        if (!v)
                v = var_create(sh->globals, c->u.coproc.name);
        var_clear(v);
        v->attrs |= V_ARRAY;
        v->attrs &= ~V_ASSOC;
        char buf[32];
        snprintf(buf, sizeof(buf), "%d", rfd);
        var_array_set(v, 0, buf);
        snprintf(buf, sizeof(buf), "%d", wfd);
        var_array_set(v, 1, buf);

        char pname[512];
        snprintf(pname, sizeof(pname), "%s_PID", c->u.coproc.name);
        var* nonnull pv = var_set(sh->scope, pname);
        free(pv->value);
        pv->value = xmalloc(32);
        snprintf(pv->value, 32, "%d", (int)pid);

        strbuf cb;
        sb_init(&cb);
        sb_puts(&cb, "coproc ");
        if (c->u.coproc.body->type != CMD_SIMPLE) {
                sb_puts(&cb, c->u.coproc.name);
                sb_putc(&cb, ' ');
        }
        char* nonnull bodytxt = command_to_text(c->u.coproc.body);
        sb_puts(&cb, bodytxt);
        free(bodytxt);
        char* nonnull ctxt = sb_finish(&cb);
        job_add(sh, &pid, 1, pid, ctxt, NULL, 0);
        free(ctxt);
        sh->js.jobs->coproc_name = xstrdup(c->u.coproc.name);
        sh->js.jobs->coproc_fds[0] = rfd;
        sh->js.jobs->coproc_fds[1] = wfd;
        sh->js.jobs->ncoproc_fds = 2;
        sh->lc.bg_pid = pid;
        return 0;
}

/* ================= time ================= */

static void timeval_add(struct timeval* nonnull a, const struct timeval* nonnull b)
{
        a->tv_sec += b->tv_sec;
        a->tv_usec += b->tv_usec;
        if (a->tv_usec >= 1000000) {
                a->tv_sec++;
                a->tv_usec -= 1000000;
        }
}

static void timeval_sub(struct timeval* nonnull a, const struct timeval* nonnull b)
{
        a->tv_sec -= b->tv_sec;
        a->tv_usec -= b->tv_usec;
        if (a->tv_usec < 0) {
                a->tv_sec--;
                a->tv_usec += 1000000;
        }
}

static double tv_seconds(const struct timeval* nonnull tv)
{
        return (double)tv->tv_sec + (double)tv->tv_usec / 1e6;
}

static void get_shell_times(struct timeval* nonnull user, struct timeval* nonnull sys)
{
        struct rusage ru;
        memset(user, 0, sizeof(*user));
        memset(sys, 0, sizeof(*sys));
        if (getrusage(RUSAGE_SELF, &ru) == 0) {
                *user = ru.ru_utime;
                *sys = ru.ru_stime;
        }
        if (getrusage(RUSAGE_CHILDREN, &ru) == 0) {
                timeval_add(user, &ru.ru_utime);
                timeval_add(sys, &ru.ru_stime);
        }
}

static void mkfmt(char* nonnull buf, int prec, int lng, const struct timeval* nonnull tv)
{
        double val = (double)tv->tv_sec + (double)tv->tv_usec / 1e6;
        if (lng) {
                long min = (long)(val / 60);
                snprintf(buf, 64, "%ldm%.*fs", min, prec, val - min * 60);
        } else {
                snprintf(buf, 64, "%.*f", prec, val);
        }
}

static void print_formatted_time(shell* nonnull sh, const char* nonnull format,
                                 const struct timeval* nonnull real,
                                 const struct timeval* nonnull user,
                                 const struct timeval* nonnull sys)
{
        long long r = (long long)real->tv_sec * 1000000 + real->tv_usec;
        long long u = (long long)user->tv_sec * 1000000 + user->tv_usec;
        long long s = (long long)sys->tv_sec * 1000000 + sys->tv_usec;
        long cpu = r ? (long)(((u + s) * 10000) / r) : 0;
        char ts[64];
        for (const char* nonnull p = format; *p; p++) {
                if (*p != '%' || !p[1]) {
                        fputc(*p, stderr);
                        continue;
                }
                if (p[1] == '%') {
                        fputc('%', stderr);
                        p++;
                        continue;
                }
                if (p[1] == 'P') {
                        struct timeval tv = {cpu / 100, (cpu % 100) * 10};
                        mkfmt(ts, 2, 0, &tv);
                        fputs(ts, stderr);
                        p++;
                        continue;
                }
                int prec = 3, lng = 0;
                p++;
                if (isdigit((unsigned char)*p)) {
                        prec = *p++ - '0';
                        if (prec > 6)
                                prec = 6;
                }
                if (*p == 'l') {
                        lng = 1;
                        p++;
                }
                if (*p == 'R' || *p == 'E')
                        mkfmt(ts, prec, lng, real);
                else if (*p == 'U')
                        mkfmt(ts, prec, lng, user);
                else if (*p == 'S')
                        mkfmt(ts, prec, lng, sys);
                else {
                        fputc('%', stderr);
                        if (*p)
                                fputc(*p, stderr);
                        continue;
                }
                fputs(ts, stderr);
        }
        fputc('\n', stderr); /* bash appends a newline */
}

static void print_times(shell* nonnull sh, int posix, const struct timeval* nonnull real,
                        const struct timeval* nonnull user, const struct timeval* nonnull sys)
{
        if (posix) {
                fprintf(stderr, "real %.2f\nuser %.2f\nsys %.2f\n", tv_seconds(real),
                        tv_seconds(user), tv_seconds(sys));
                return;
        }
        const char* nullable tf = var_get_str(sh->scope, "TIMEFORMAT");
        if (tf) {
                if (*tf)
                        print_formatted_time(sh, tf, real, user, sys);
                return;
        }
        fprintf(stderr, "\nreal\t%ldm%.3fs\nuser\t%ldm%.3fs\nsys\t%ldm%.3fs\n",
                (long)real->tv_sec / 60, (double)(real->tv_sec % 60) + (double)real->tv_usec / 1e6,
                (long)user->tv_sec / 60, (double)(user->tv_sec % 60) + (double)user->tv_usec / 1e6,
                (long)sys->tv_sec / 60, (double)(sys->tv_sec % 60) + (double)sys->tv_usec / 1e6);
}

static int exec_time(shell* nonnull sh, command* nonnull c)
{
        struct timeval t0, t1, u0, s0, u1, s1;
        gettimeofday(&t0, NULL);
        get_shell_times(&u0, &s0);
        int st = c->u.time_cmd.cmd ? exec_command(sh, c->u.time_cmd.cmd) : 0;
        gettimeofday(&t1, NULL);
        get_shell_times(&u1, &s1);
        timeval_sub(&t1, &t0);
        timeval_sub(&u1, &u0);
        timeval_sub(&s1, &s0);
        print_times(sh, c->u.time_cmd.posix, &t1, &u1, &s1);
        if (sh->xs.flow_kind != EXN_NONE)
                return sh->xs.flow_code;
        return st;
}

/* restore the scratch arena to CP; with EVIL_DEBUG_ARENA the discarded
 * bytes are poisoned first so stale pointers do not read old data */
static void scratch_restore(shell* nonnull sh, arena_checkpoint cp)
{
#if EVIL_ENABLE_DEBUG
        if (sh->dbg.scratch_poison)
                stpoison(&sh->ec.scratch, cp, 0xDD);
#endif
        arena_restore(&sh->ec.scratch, cp);
}

/* run the left side of a top-level list, resuming after arithmetic or
 * assignment-abort errors (bash file/source semantics) */
static int exec_list_resume(shell* nonnull sh, command* nonnull left)
{
        int st;
        exn_frame f;
        exn_push(sh, &f);
        if (setjmp(f.jb) == 0) {
                st = exec_command(sh, left);
        } else {
                exn_unwind(sh, &f);
                sh->xs.exn = f.prev;
                if (!((sh->xs.exn_kind == EXN_ARITH && sh->xs.resume_top) ||
                      (sh->xs.exn_kind == EXN_ABORT && sh->xs.resume_abort)))
                        rethrow(sh);
                st = sh->xs.exn_code;
                sh->lc.status = st;
        }
        sh->xs.exn = f.prev;
        return st;
}

/* ---- xtrace support (PS4 expansion, quoting, BASH_XTRACEFD) ---- */

static void xtrace_prefix(shell* nonnull sh, strbuf* nonnull b)
{
        const char* nullable raw = var_get_str(sh->scope, "PS4");
        if (!raw || !*raw)
                return;
        int save = sh->opts.xtrace;
        sh->opts.xtrace = 0;
        char* nullable ps4 = sh_prompt_expand_ex(sh, raw, 0);
        sh->opts.xtrace = save;
        if (!ps4 || !*ps4) {
                free(ps4);
                return;
        }
        size_t clen = mb_char_bytes(ps4);
        if (clen == 0 || clen > strlen(ps4))
                clen = 1;
        for (int i = 0; i <= sh->sess.xtrace_level; i++)
                sb_putn(b, ps4, clen);
        sb_puts(b, ps4 + clen);
        free(ps4);
}

static int xtrace_has_control(const char* nonnull s)
{
        for (const unsigned char* nonnull p = (const unsigned char*)s; *p; p++)
                if (*p < 0x20 || *p == 0x7f)
                        return 1;
        return 0;
}

static int xtrace_meta_char(unsigned char c)
{
        return strchr(" \t\n'\"\\$`&|;<>(){}[]*?~!#", c) != NULL;
}

static void xtrace_quote_append(strbuf* nonnull b, const char* nullable s)
{
        if (!s || !*s) {
                sb_puts(b, "''");
                return;
        }
        if (xtrace_has_control(s)) {
                sb_puts(b, "$'");
                for (const unsigned char* nonnull p = (const unsigned char*)s; *p; p++) {
                        switch (*p) {
                        case '\a':
                                sb_puts(b, "\\a");
                                break;
                        case '\b':
                                sb_puts(b, "\\b");
                                break;
                        case 0x1b:
                                sb_puts(b, "\\E");
                                break;
                        case '\f':
                                sb_puts(b, "\\f");
                                break;
                        case '\n':
                                sb_puts(b, "\\n");
                                break;
                        case '\r':
                                sb_puts(b, "\\r");
                                break;
                        case '\t':
                                sb_puts(b, "\\t");
                                break;
                        case '\v':
                                sb_puts(b, "\\v");
                                break;
                        case '\\':
                                sb_puts(b, "\\\\");
                                break;
                        case '\'':
                                sb_puts(b, "\\'");
                                break;
                        default:
                                if (*p < 0x20 || *p == 0x7f)
                                        sb_printf(b, "\\x%02x", *p);
                                else
                                        sb_putc(b, *p);
                        }
                }
                sb_putc(b, '\'');
                return;
        }
        int meta = 0;
        for (const unsigned char* nonnull p = (const unsigned char*)s; *p; p++)
                if (xtrace_meta_char(*p)) {
                        meta = 1;
                        break;
                }
        if (!meta) {
                sb_puts(b, s);
                return;
        }
        sb_putc(b, '\'');
        for (const char* nonnull p = s; *p; p++) {
                if (*p == '\'')
                        sb_puts(b, "'\\''");
                else
                        sb_putc(b, *p);
        }
        sb_putc(b, '\'');
}

static void xtrace_emit(shell* nonnull sh, const strbuf* nonnull b)
{
        int fd = 2;
        const char* nullable xfd = var_get_str(sh->scope, "BASH_XTRACEFD");
        if (xfd && *xfd) {
                intmax_t n = 0;
                if (sh_parse_int(xfd, 10, 0, INT_MAX, &n) && fcntl((int)n, F_GETFD) >= 0)
                        fd = (int)n;
        }
        fflush(stdout);
        if (fd == 2)
                fflush(stderr);
        const char* nonnull p = b->s ? b->s : "";
        size_t left = b->len;
        while (left > 0) {
                ssize_t n = write(fd, p, left);
                if (n < 0) {
                        if (errno == EINTR)
                                continue;
                        break;
                }
                p += (size_t)n;
                left -= (size_t)n;
        }
}

/* Redirection scope around a compound command body.
 *
 * (( )) and [[ ]] are compound commands (bash execute_cmd.c:
 * execute_arith_command / execute_cond_command); redirections attached to
 * them apply for the whole command and are undone afterwards, and process
 * substitutions created while setting them up are closed at command end.
 * On an apply failure everything done so far is rolled back and the
 * command fails with status 1.  The saved descriptors are also pushed on
 * the unwinding save stack because sh_throw may longjmp out of the body
 * (e.g. arithmetic errors); the longjmp path restores them independently.
 *
 * Resources: RS is caller-owned stack storage; its redir_save is copied
 * into the save stack on push, so it need not outlive the scope.  The mark
 * is a process-substitution table watermark (integer), valid until leave. */
typedef struct redir_scope {
        int pmark;
        redir_save sv;
        int saved;
} redir_scope;

static int redir_scope_enter(shell* nonnull sh, command* nonnull c, redir_scope* nonnull rs)
{
        rs->pmark = procsub_mark(sh);
        memset(&rs->sv, 0, sizeof(rs->sv));
        rs->saved = 0;
        if (c->redirs) {
                if (apply_redirects(sh, c->redirs, &rs->sv) < 0) {
                        restore_fds(&rs->sv);
                        procsub_close(sh, rs->pmark);
                        return 0;
                }
                save_stack_push(&rs->sv);
                rs->saved = 1;
        }
        return 1;
}

static void redir_scope_leave(shell* nonnull sh, redir_scope* nonnull rs)
{
        if (rs->saved)
                save_stack_restore(&rs->sv);
        procsub_close(sh, rs->pmark);
}

static int exec_arith_cmd(shell* nonnull sh, command* nonnull c)
{
        set_bash_command(sh, c);
        if (sh->opts.xtrace) {
                strbuf tb;
                sb_init(&tb);
                xtrace_prefix(sh, &tb);
                sb_puts(&tb, "(( ");
                sb_puts(&tb, c->u.arith.text);
                sb_puts(&tb, " ))\n");
                xtrace_emit(sh, &tb);
                sb_free(&tb);
        }
        redir_scope rs;
        if (!redir_scope_enter(sh, c, &rs))
                return 1;
        char* nullable exp_owned = NULL;
        const char* nonnull exp = c->u.arith.text;
        if (c->u.arith.ir) {
                exp_owned = expand_arith_word(sh, c->u.arith.ir);
                exp = exp_owned;
        } else if (expand_text_needs_pass(exp)) {
                exp_owned = expand_arith_string(sh, exp);
                exp = exp_owned;
        }
        int err = 0;
        intmax_t v = arith_eval(sh, exp, &err);
        if (err == 3)
                warnx_("attempted assignment to non-variable: %s", exp);
        else if (err && err != 4) /* 4: already reported (readonly) */
                warnx_("%s: %s", arith_err_text(err), exp);
        free(exp_owned);
        redir_scope_leave(sh, &rs);
        if (sh->xs.flow_kind != EXN_NONE)
                return sh->xs.flow_code;
        if (err == 6) /* array subscript error aborts this command */
                sh_throw(sh, EXN_ARITH, 1, 0);
        if (err)
                return 1; /* (( )) errors are not fatal (bash) */
        return v == 0 ? 1 : 0;
}

static int exec_cond_cmd(shell* nonnull sh, command* nonnull c)
{
        set_bash_command(sh, c);
        if (sh->opts.xtrace) {
                strbuf tb;
                sb_init(&tb);
                xtrace_prefix(sh, &tb);
                const char* text = c->u.cond.text;
                while (*text == ' ' || *text == '\t')
                        text++;
                size_t tlen = strlen(text);
                while (tlen > 0 && (text[tlen - 1] == ' ' || text[tlen - 1] == '\t'))
                        tlen--;
                sb_puts(&tb, "[[ ");
                sb_putn(&tb, text, tlen);
                sb_puts(&tb, " ]]\n");
                xtrace_emit(sh, &tb);
                sb_free(&tb);
        }
        redir_scope rs;
        if (!redir_scope_enter(sh, c, &rs))
                return 1;
        int r = cond_eval_node(sh, c->u.cond.expr);
        redir_scope_leave(sh, &rs);
        if (sh->xs.flow_kind != EXN_NONE)
                return sh->xs.flow_code;
        if (r == -2)
                sh_error(sh, 2, "syntax error in conditional expression");
        if (r == 2)
                return 2;
        return r ? 0 : 1;
}

static int exec_node_inner(shell* nonnull sh, command* nonnull c)
{
        switch (c->type) {
        case CMD_SIMPLE:
                return exec_simple(sh, c);
        case CMD_PIPELINE:
                return exec_pipeline(sh, c);
        case CMD_ANDOR: {
                int st = 0;
                int skip = 0;
                size_t n = c->u.andor.n;
                for (size_t i = 0; i < n; i++) {
                        if (!skip) {
                                if (i + 1 < n) {
                                        /* tested context: errexit is suppressed */
                                        sh->xs.errexit_ignore++;
                                        st = exec_catching_arith(sh, c->u.andor.cmds[i]);
                                        sh->xs.errexit_ignore--;
                                } else {
                                        st = exec_command(sh, c->u.andor.cmds[i]);
                                }
                                if (sh->xs.flow_kind != EXN_NONE)
                                        return sh->xs.flow_code;
                        }
                        skip = 0;
                        if (i + 1 < n) {
                                if (c->u.andor.ops[i] == ANDOR_AND && st != 0)
                                        skip = 1;
                                else if (c->u.andor.ops[i] == ANDOR_OR && st == 0)
                                        skip = 1;
                        }
                }
                return st;
        }
        case CMD_LIST: {
                int st = 0;
                for (size_t i = 0; i < c->u.list.n; i++) {
                        if (c->u.list.conns[i] == CONN_AMP) {
                                st = exec_async(sh, c->u.list.cmds[i]);
                                continue;
                        }
                        if (c->top_list && sh->xs.resume_top)
                                st = exec_list_resume(sh, c->u.list.cmds[i]);
                        else
                                st = exec_command(sh, c->u.list.cmds[i]);
                        if (sh->xs.flow_kind != EXN_NONE)
                                return sh->xs.flow_code;
                }
                return st;
        }
        case CMD_SUBSHELL: {
                fflush(NULL);
                pid_t pid = fork();
                if (pid < 0) {
                        warnx_("fork: %s", strerror(errno));
                        return 1;
                }
                if (pid == 0) {
                        if (apply_redirects(sh, c->redirs, NULL) < 0)
                                _exit(1);
                        child_run(sh, c->u.group.sub, -1, -1, 0);
                }
                return wait_for_pid(sh, pid);
        }
        case CMD_GROUP: {
                int pmark = procsub_mark(sh);
                if (c->redirs) {
                        redir_save sv = {0};
                        if (apply_redirects(sh, c->redirs, &sv) < 0) {
                                restore_fds(&sv);
                                procsub_close(sh, pmark);
                                /* no inner command ran: report the ERR trap,
                                 * with bash's stale line number */
                                int save = sh->ps.current_line;
                                sh->ps.current_line = sh->ps.last_cmd_line;
                                if (!sh->xs.errexit_ignore) {
                                        run_err_trap(sh);
                                        if (sh->opts.errexit) {
                                                sh->ps.current_line = save;
                                                sh_throw(sh, EXN_ERREXIT, 1, 0);
                                        }
                                }
                                sh->ps.current_line = save;
                                return 1;
                        }
                        save_stack_push(&sv);
                        int st = exec_command(sh, c->u.group.sub);
                        save_stack_restore(&sv);
                        procsub_close(sh, pmark);
                        return st;
                }
                int st = exec_command(sh, c->u.group.sub);
                procsub_close(sh, pmark);
                return st;
        }
        case CMD_IF:
        case CMD_WHILE:
        case CMD_UNTIL:
        case CMD_FOR:
        case CMD_SELECT:
        case CMD_CASE:
                return exec_compound(sh, c);
        case CMD_FUNCTION:
                return define_function(sh, c->u.func.name, c->u.func.body, c->redirs,
                                       c->u.func.src_text, c->u.func.body_text, c->line);
        case CMD_ARITH:
                return exec_arith_cmd(sh, c);
        case CMD_COND:
                return exec_cond_cmd(sh, c);
        case CMD_NEGATE: {
                sh->xs.errexit_ignore++;
                int st = exec_command(sh, c->u.negate.cmd);
                sh->xs.errexit_ignore--;
                if (sh->xs.flow_kind != EXN_NONE)
                        return sh->xs.flow_code;
                return !st;
        }
        case CMD_TIME:
                return exec_time(sh, c);
        case CMD_COPROC:
                return exec_coproc(sh, c);
        }
        return 0;
}

/* ================= simple command ================= */

static void sv_push_take(strvec* nonnull sv, char* nonnull s)
{
        if (sv->a) {
                char* nonnull r = arena_strdup(sv->a, s);
                free(s);
                sv_push_owned(sv, r);
        } else {
                sv_push_owned(sv, s);
        }
}

static job* nullable job_find_stopped(shell* nonnull sh, const char* nonnull name)
{
        const char* nullable mode = var_get_str(sh->scope, "auto_resume");
        if (!mode || !*mode)
                return NULL;
        size_t nl = strlen(name);
        job* nullable best = NULL;
        for (job* nullable j = sh->js.jobs; j; j = j->next) {
                if (!j->stopped || (best && j->id <= best->id))
                        continue;
                int match = 0;
                for (int k = 0; k < j->npids && !match; k++) {
                        const char* nonnull s = j->pcmd && j->pcmd[k] ? j->pcmd[k]
                                                : j->cmd              ? j->cmd
                                                                      : "";
                        if (!strcmp(mode, "exact"))
                                match = !strcmp(s, name);
                        else if (!strcmp(mode, "substring"))
                                match = strstr(s, name) != NULL;
                        else
                                match = !strncmp(s, name, nl);
                }
                if (match)
                        best = j;
        }
        return best;
}

static int exec_simple(shell* nonnull sh, command* nonnull c)
{
        int pmark = procsub_mark(sh);
        set_bash_command(sh, c);
        if (sh->ec.debug_pre_trap) {
                int dbgst = sh->ec.debug_pre_status;
                sh->ec.debug_pre_trap = 0;
                sh->ec.debug_pre_status = 0;
                if (sh->shopts.extdebug && dbgst != 0) {
                        procsub_close(sh, pmark);
                        return dbgst;
                }
        } else if (sh->ts.ntrap_entries) {
                int dbgst = run_debug_trap(sh, c->line);
                if (sh->xs.flow_kind != EXN_NONE) {
                        procsub_close(sh, pmark);
                        return sh->xs.flow_code;
                }
                if (sh->shopts.extdebug && dbgst != 0) {
                        procsub_close(sh, pmark);
                        return dbgst;
                }
        }
        char* nullable words_small[8];
        strvec words;
        sv_init(&words);
        words.a = sh_scratch_arena(sh);
        words.elems_in_arena = words.a != NULL;
        if (words.a) {
                words.v = words_small;
                words.cap = sizeof(words_small) / sizeof(words_small[0]);
        }
        redirect* nullable redirs = c->redirs;
        assign_item *nullable assigns = NULL, *nullable *nonnull atail = &assigns;
        array_item *nullable arrays = NULL, *nullable *nonnull artail = &arrays;
        int cmd_seen = 0;

        sh->lc.subst = -1;

        for (elem* nullable e = c->u.simple.elems; e; e = e->next) {
                if (e->type == ELEM_ARRAY) {
                        array_item* nonnull ai = xcalloc(1, sizeof(*ai));
                        ai->name = xstrdup(e->u.arr.name);
                        ai->append = e->u.arr.append;
                        ai->values = e->u.arr.values;
                        /* declaration builtins set the attributes on the name
                         * first; the value is applied once the command is done
                         * (allow_ro covers `declare -r a=(...)`) */
                        ai->after_command = cmd_seen;
                        *artail = ai;
                        artail = &ai->next;
                        if (c->assign_ok) {
                                /* bash warns once for the function-local array
                                 * assignment itself, then the builtin warns */
                                if (ai->after_command && sh->cf.func_depth > 0 &&
                                    sh_var_noassign(sh, ai->name) && words.len &&
                                    words.v[0] &&
                                    (!strcmp(words.v[0], "declare") ||
                                     !strcmp(words.v[0], "typeset") ||
                                     !strcmp(words.v[0], "local"))) {
                                        int has_g = 0;
                                        for (size_t wi = 1; wi < words.len; wi++) {
                                                const char* nonnull warg = words.v[wi];
                                                if (!strcmp(warg, "--"))
                                                        break;
                                                if (warg[0] != '-' && warg[0] != '+')
                                                        break;
                                                if (strchr(warg + 1, 'g'))
                                                        has_g = 1;
                                        }
                                        if (!has_g)
                                                warnx_("%s: %s: variable may not be assigned value",
                                                       sh->cf.funcname ? sh->cf.funcname : "",
                                                       ai->name);
                                }
                                /* let the declaration builtin see the name so
                                 * attributes (-a/-A/...) are applied first */
                                sv_push_take(&words, xstrdup(ai->name));
                                if (ai->after_command) {
                                        /* bash expands the RHS before the new
                                         * local shadows a same-named variable */
                                        expand_array_values(sh, ai->values, &ai->expanded,
                                                            &ai->expanded_form);
                                        ai->has_expanded = 1;
                                }
                        }
                        continue;
                }
                for (word* nullable w = e->u.w; w; w = w->alt_next) {
                        if ((!cmd_seen || sh->opts.keyword) && assignment_eq(w->text)) {
                                assign_item* nonnull ai = make_assign_item(sh, w);
                                *atail = ai;
                                atail = &ai->next;
                                continue;
                        }
                        if (c->assign_ok && assignment_eq(w->text)) {
                                /* assignment arguments to declaration builtins:
                                 * no field splitting / globbing */
                                const char* nonnull eq = assignment_eq(w->text);
                                char* nonnull rhs = expand_assignment_value(sh, eq + 1);
                                strbuf b;
                                sb_init(&b);
                                sb_putn(&b, w->text, (size_t)(eq - w->text) + 1);
                                sb_puts(&b, rhs);
                                sv_push_take(&words, sb_finish(&b));
                                free(rhs);
                                continue;
                        }
                        cmd_seen = 1;
                        int wflags = XF_TILDE;
                        if (!w->no_split)
                                wflags |= XF_SPLIT | XF_GLOB;
                        expand_word_ir(sh, w, wflags, &words);
                }
        }

        if (arrays && words.len && words.v[0] &&
            (!strcmp(words.v[0], "readonly") || !strcmp(words.v[0], "export"))) {
                int hint = 0;
                for (size_t i = 1; i < words.len; i++) {
                        const char* nonnull a = words.v[i];
                        if (!strcmp(a, "--"))
                                break;
                        if (a[0] != '-' && a[0] != '+')
                                break;
                        if (a[0] == '-') {
                                if (strchr(a + 1, 'a'))
                                        hint |= V_ARRAY;
                                if (strchr(a + 1, 'A'))
                                        hint |= V_ASSOC;
                        }
                }
                if (hint)
                        for (array_item* nullable ai = arrays; ai; ai = ai->next)
                                if (ai->after_command)
                                        ai->attr_hint = hint;
        }

        if (sh->opts.xtrace) {
                for (assign_item* nullable ai = assigns; ai; ai = ai->next) {
                        /* materialize before printing the command trace; nested
                         * substitutions emit their own trace lines first */
                        assign_item_materialize(sh, ai);
                }
                strbuf tb;
                sb_init(&tb);
                xtrace_prefix(sh, &tb);
                int first = 1;
                for (assign_item* nullable ai = assigns; ai; ai = ai->next) {
                        if (!first)
                                sb_putc(&tb, ' ');
                        sb_puts(&tb, ai->name);
                        sb_putc(&tb, '=');
                        xtrace_quote_append(&tb, ai->value);
                        first = 0;
                }
                for (size_t i = 0; i < words.len; i++) {
                        if (!first)
                                sb_putc(&tb, ' ');
                        xtrace_quote_append(&tb, words.v[i]);
                        first = 0;
                }
                sb_putc(&tb, '\n');
                xtrace_emit(sh, &tb);
                sb_free(&tb);
        }

        if (sh->opts.restricted && words.len > 0 && strchr(words.v[0], '/')) {
                warnx_("%s: restricted: cannot specify `/' in command names", words.v[0]);
                sv_free(&words);
                free_assigns(assigns);
                free_array_items(arrays);
                procsub_close(sh, pmark);
                return 1;
        }

        if (sh->opts.monitor && !sh->sess.subshell && words.len == 1 &&
            !redirs && !assigns && !arrays && !sh->ec.pipe_amp) {
                int shortcut = words.v[0][0] == '%';
                job* nullable aj = shortcut ? NULL : job_find_stopped(sh, words.v[0]);
                if (shortcut || aj) {
                        int st;
                        if (aj)
                                st = sh_job_fg_run(sh, aj);
                        else {
                                const builtin* nullable fb = find_builtin(sh, "fg");
                                char* nullable av[2] = {(char*)"fg", words.v[0]};
                                st = fb ? fb->fn(sh, 2, av) : 1;
                        }
                        if (!words.a)
                                sv_free(&words);
                        free_assigns(assigns);
                        free_array_items(arrays);
                        procsub_close(sh, pmark);
                        return st;
                }
        }

        int st = 0;
        if (words.len == 0) {
                int assign_st = 0;
                for (assign_item* nullable ai = assigns; ai; ai = ai->next)
                        assign_st |= apply_assign(sh, ai, NULL);
                int arr_st = 0;
                for (array_item* nullable ai = arrays; ai; ai = ai->next)
                        if (!ai->after_command)
                                arr_st |= apply_array_item(sh, ai, NULL);
                redir_save sv = {0};
                int saved = 0;
                if (redirs) {
                        if (apply_redirects(sh, redirs, &sv) < 0) {
                                /* bash rolls back everything on a failed
                                 * redirect list */
                                restore_fds(&sv);
                                st = 1;
                        } else {
                                save_stack_push(&sv);
                                saved = 1;
                                st = sh->lc.subst >= 0 ? sh->lc.subst : 0;
                        }
                } else {
                        st = sh->lc.subst >= 0 ? sh->lc.subst : 0;
                }
                if (assign_st)
                        st = 1;
                if (arr_st)
                        st = arr_st;
                if (saved)
                        save_stack_restore(&sv);
        } else {
                const builtin* nullable bi = find_builtin(sh, words.v[0]);
                int special = bi && bi->special;
                var_scope* nullable temp = NULL;
                /* assignments before a special builtin persist only in
                 * posix mode (bash) */
                if ((assigns || arrays) && (!special || !sh->opts.posix)) {
                        temp = scope_new(sh->scope);
                        temp->temporary = 1;
                        sh->scope = temp;
                }
                for (assign_item* nullable ai = assigns; ai; ai = ai->next)
                        apply_assign(sh, ai, temp);
                int arr_st = 0;
                for (array_item* nullable ai = arrays; ai; ai = ai->next) {
                        if (!ai->after_command) {
                                arr_st |= apply_array_item(sh, ai, temp);
                                continue;
                        }
                        /* a readonly variable may still be written when the
                         * declaration builtin sets the attribute in this very
                         * command; remember the state from before it runs */
                        var* nullable v = var_find(sh->scope, ai->name);
                        ai->allow_ro = !(v && (v->attrs & V_READONLY));
                }
                if (!redirs && !sh->ec.pipe_amp)
                        st = run_command_argv_bi(sh, (int)words.len, words.v, 0, bi);
                else
                        st = exec_argv_redirected(sh, (int)words.len, words.v, redirs, bi);
                for (array_item* nullable ai = arrays; ai; ai = ai->next)
                        if (ai->after_command)
                                arr_st |= apply_array_item(sh, ai, NULL);
                if (arr_st)
                        st = arr_st;
                if (temp) {
                        if (special && !strcmp(words.v[0], "export")) {
                                /* export makes a temporary assignment
                                 * permanent when the name is exported (bash) */
                                var_scope* nonnull par = temp->parent;
                                for (size_t k = 0; k < temp->nbuckets; k++) {
                                        for (var* nullable tv = temp->buckets[k]; tv; tv = tv->next) {
                                                if (!(tv->attrs & V_EXPORT))
                                                        continue;
                                                int named = 0;
                                                for (size_t w = 1; w < words.len; w++) {
                                                        size_t nl = strcspn(words.v[w], "=[");
                                                        if (strlen(tv->name) == nl &&
                                                            !strncmp(tv->name, words.v[w], nl)) {
                                                                named = 1;
                                                                break;
                                                        }
                                                }
                                                if (!named)
                                                        continue;
                                                var* nonnull gv = var_set(par, tv->name);
                                                free(gv->value);
                                                gv->value = tv->value ? xstrdup(tv->value) : NULL;
                                                gv->attrs |= tv->attrs & V_EXPORT;
                                        }
                                }
                        }
                        sh->scope = temp->parent;
                        scope_free(temp);
                }
        }
        /* $_ is the last argument, or empty for an assignment-only command */
        const char* nonnull na = words.len ? words.v[words.len - 1] : "";
        if (!sh->lc.arg || strcmp(sh->lc.arg, na)) {
                size_t nl = strlen(na);
                if (sh->lc.arg && strlen(sh->lc.arg) >= nl)
                        memcpy(sh->lc.arg, na, nl + 1);
                else {
                        free(sh->lc.arg);
                        sh->lc.arg = xstrdup(na);
                }
        }
        {
                var* nonnull uv = hot_var_get(sh->scope, &hv_underscore, "_");
                if (!uv->value || strcmp(uv->value, na)) {
                        size_t nl = strlen(na);
                        /* reuse the buffer when the new argument fits */
                        if (uv->value && strlen(uv->value) >= nl) {
                                memcpy(uv->value, na, nl + 1);
                        } else {
                                free(uv->value);
                                uv->value = xstrdup(na);
                        }
                }
        }
        if (!words.a)
                sv_free(&words);
        if (assigns)
                free_assigns(assigns);
        if (arrays)
                free_array_items(arrays);
        if (sh->ec.procsub_n > pmark)
                procsub_close(sh, pmark);
        if (sh->xs.flow_kind != EXN_NONE)
                return sh->xs.flow_code;
        return st;
}

static char* nonnull capture_output(shell* nonnull sh, command* nonnull ast)
{
        int fds[2];
        if (pipe(fds) < 0)
                return xstrdup("");
        fflush(NULL);
        pid_t pid = fork();
        if (pid < 0) {
                warnx_("fork: %s", strerror(errno));
                close(fds[0]);
                close(fds[1]);
                return xstrdup("");
        }
        if (pid == 0) {
                close(fds[0]);
                if (fds[1] != 1) {
                        dup2(fds[1], 1);
                        close(fds[1]);
                }
                if (!sh->shopts.inherit_errexit)
                        sh->opts.errexit = 0;
                sh->sess.subshell++;
                sh->sess.xtrace_level++;
                reset_subshell(sh, 0);
                reset_child_signals(sh);
                child_exec_exit(sh, ast);
        }
        close(fds[1]);
        char* nonnull r = read_fd_strip_newlines(fds[0], 1);
        close(fds[0]);
        int wst = 0;
        if (sh_wait_pid(sh, pid, &wst, 0, NULL) != 1)
                wst = 127 << 8;
        sh->lc.subst = status_from_wait(wst);
        return r;
}

/* ${ cmd; }: run the AST in the current shell with stdout on a temporary
 * file, then read back what it printed (bash function_substitute). Variable
 * changes persist; the substitution value is the captured output. */
static char* nonnull read_captured_output(int fd)
{
        strbuf b;
        sb_init(&b);
        char buf[8192];
        int nullbyte = 0;
        for (;;) {
                ssize_t n = read(fd, buf, sizeof(buf));
                if (n < 0 && errno == EINTR)
                        continue;
                if (n <= 0)
                        break;
                ssize_t run = 0;
                for (ssize_t i = 0; i < n; i++) {
                        if (buf[i] != 0) {
                                run++;
                                continue;
                        }
                        if (run) {
                                sb_putn(&b, buf + i - run, (size_t)run);
                                run = 0;
                        }
                        nullbyte = 1;
                }
                if (run)
                        sb_putn(&b, buf + n - run, (size_t)run);
        }
        if (nullbyte)
                warnx_("warning: command substitution: ignored null byte in input");
        char* nonnull r = sb_finish(&b);
        size_t len = strlen(r);
        while (len && r[len - 1] == '\n')
                r[--len] = 0;
        return r;
}

static int run_ast_stdout(shell* nonnull sh, command* nonnull ast, char* nullable* nonnull out)
{
        fflush(NULL);
        FILE* nullable tf = tmpfile();
        int fd = -1;
        if (tf) {
                int tfd = fileno(tf);
                if (tfd >= 0)
                        fd = fcntl(tfd, F_DUPFD_CLOEXEC, 10);
                fclose(tf);
        }
        int saved = fd >= 0 ? fcntl(1, F_DUPFD_CLOEXEC, 10) : -1;
        int saved_errno = errno;
        if (fd < 0 || (saved < 0 && saved_errno != EBADF) || dup2(fd, 1) < 0) {
                warnx_("cannot capture standard output: %s", strerror(errno));
                if (saved >= 0)
                        close(saved);
                if (fd >= 0)
                        close(fd);
                *out = xstrdup("");
                sh->lc.subst = 1;
                return 1;
        }
        int save_errexit = sh->opts.errexit;
        /* -e is off inside the funsub unless inherit_errexit (bash) */
        if (!sh->shopts.inherit_errexit)
                sh->opts.errexit = 0;
        sh->nest.funsub++; /* `return' is in scope (bash pushes a context) */
        exn_frame f;
        exn_push(sh, &f);
        int st = 0;
        if (setjmp(f.jb) == 0) {
                st = exec_command(sh, ast);
                if (sh->xs.flow_kind == EXN_RETURN) {
                        st = sh->xs.flow_code;
                        sh->xs.flow_kind = EXN_NONE;
                }
                sh->nest.funsub--;
                fflush(NULL);
                if (saved >= 0) {
                        dup2(saved, 1);
                        close(saved);
                } else {
                        close(1);
                }
                sh->opts.errexit = save_errexit;
                sh->xs.exn = f.prev;
        } else {
                sh->nest.funsub--;
                exn_unwind(sh, &f);
                if (sh->xs.exn_kind == EXN_EXIT) {
                        /* bash leaves stdout captured while the EXIT trap runs;
                         * the process is leaving anyway */
                        close(fd);
                        rethrow(sh);
                }
                fflush(NULL);
                if (saved >= 0) {
                        dup2(saved, 1);
                        close(saved);
                } else {
                        close(1);
                }
                sh->opts.errexit = save_errexit;
                if (sh->xs.exn_kind == EXN_RETURN) {
                        st = sh->xs.exn_code;
                        sh->xs.exn_kind = EXN_NONE; /* handled by this frame */
                } else {
                        close(fd);
                        rethrow(sh);
                }
        }
        if (lseek(fd, 0, SEEK_SET) < 0)
                warnx_("capture: %s", strerror(errno));
        *out = read_captured_output(fd);
        close(fd);
        sh->lc.subst = st;
        return st;
}

/* ${| cmd; }: run in the current shell; the result is REPLY (bash).
 * REPLY is an initially-unset local variable for the duration. */
static int run_ast_capture(shell* nonnull sh, command* nonnull ast, int valsub,
                           char* nullable* nonnull out)
{
        if (!valsub)
                return run_ast_stdout(sh, ast, out);
        var* nullable rv = var_find(sh->scope, "REPLY");
        char* nullable saved = (rv && rv->value) ? xstrdup(rv->value) : NULL;
        if (rv) {
                free(rv->value);
                rv->value = NULL;
        }
        int st = exec_command(sh, ast);
        if (sh->xs.flow_kind == EXN_RETURN) {
                st = sh->xs.flow_code;
                sh->xs.flow_kind = EXN_NONE;
        }
        const char* nullable rep = var_get_str(sh->scope, "REPLY");
        *out = xstrdup(rep ? rep : "");
        /* restore REPLY */
        rv = var_find(sh->scope, "REPLY");
        if (rv) {
                free(rv->value);
                rv->value = saved;
                saved = NULL;
        } else if (saved) {
                var* nonnull nv = var_set(sh->scope, "REPLY");
                free(nv->value);
                nv->value = saved;
                saved = NULL;
        }
        free(saved);
        sh->lc.subst = st;
        return st;
}

static pid_t spawn_subshell(shell* nonnull sh, command* nonnull ast, int in_fd, int out_fd)
{
        fflush(NULL);
        pid_t pid = fork();
        if (pid < 0) {
                warnx_("fork: %s", strerror(errno));
                if (in_fd >= 0)
                        close(in_fd);
                if (out_fd >= 0)
                        close(out_fd);
                return -1;
        }
        if (pid == 0) {
                if (in_fd >= 0 && in_fd != 0) {
                        dup2(in_fd, 0);
                        close(in_fd);
                }
                if (out_fd >= 0 && out_fd != 1) {
                        dup2(out_fd, 1);
                        close(out_fd);
                }
                /* the substitution child needs only its own pipe end: any
                 * inherited parent-side descriptor would keep the pipe open
                 * and the reader would never see end-of-file */
                for (int k = 0; k < sh->ec.procsub_n; k++)
                        if (sh->ec.procsub_fds[k] != in_fd && sh->ec.procsub_fds[k] != out_fd)
                                close(sh->ec.procsub_fds[k]);
                sh->sess.subshell++;
                sh->sess.xtrace_level++;
                reset_subshell(sh, 0);
                reset_child_signals(sh);
                child_exec_exit(sh, ast);
        }
        if (in_fd >= 0)
                close(in_fd);
        if (out_fd >= 0)
                close(out_fd);
        sh_procsub_add(sh, pid);
        return pid;
}

/* set -t: run the top-level commands one at a time, stopping after the
 * first one when onecmd is on (only for scripts, like bash) */
/* EVIL_NEST_MAX: nesting limit shared by the parser and the executor */
static int nest_limit(shell* nonnull sh)
{
        return sh->nest_max_cfg;
}

void sh_nest_max_recompute(shell* nonnull sh)
{
        const char* nullable v = var_get_str(sh->scope, "EVIL_NEST_MAX");
        intmax_t n = 0;
        sh->nest_max_cfg = (v && *v && sh_parse_int(v, 10, 1, 1000000, &n))
                               ? (int)n
                               : 5000;
}

static int exec_onecmd(shell* nonnull sh, command* nullable c)
{
        if (!c)
                return 0;
        if (c->type == CMD_LIST && c->u.list.n > 0 && c->u.list.conns[0] != CONN_AMP)
                return exec_onecmd(sh, c->u.list.cmds[0]);
        return exec_command(sh, c);
}

/* setjmp in its own frame: the parser and its counters stay defined after
 * a longjmp out of parse_one (C11 7.13.2.1p3) */
static command* nullable parse_one_catch(parser* nonnull q)
{
        if (setjmp(q->jb) == 0)
                return parse_one(q);
        /* the longjmp skipped the depth guards of the aborted frames */
        q->depth = 0;
        q->word_depth = 0;
        return NULL;
}

static int exec_text_core_arena(shell* nonnull sh, const char* nullable text, arena* nullable reuse, int resume_mode,
                                int line_base)
{
        if (!text)
                return 0;
        if (sh->opts.verbose && resume_mode == 0) {
                /* set -v: echo the input */
                fflush(stdout);
                fputs(text, stderr);
                if (*text && text[strlen(text) - 1] != '\n')
                        fputc('\n', stderr);
        }
        arena local;
        arena* nullable a = reuse;
        if (!a) {
                arena_init(&local);
                a = &local;
        }
        arena* nullable save_arena = sh->ar.cur;
        int save_resume = sh->xs.resume_top;
        int save_abort = sh->xs.resume_abort;
        sh->ar.cur = a;
        sh->xs.resume_top = resume_mode >= 1;
        sh->xs.resume_abort = resume_mode >= 2;

        int st = 0;
        if (resume_mode >= 2) {
                /* file-like input: parse and execute one line-unit at a time,
                 * so earlier commands take effect even if a later one has a
                 * syntax error (bash reads incrementally) */
                size_t len = strlen(text);
                size_t pos = 0;
                int line = line_base;
                while (pos < len) {
                        sub_table subs = {0};
                        parser q;
                        /* parse-time extglob: a later shopt only affects
                         * input parsed afterwards (bash) */
                        parser_init_at(&q, a, text + pos, len - pos, line, sh->shopts.extglob, &subs);
                        q.posix = sh->opts.posix;
                        parser_enable_alias(&q, sh->shopts.expand_aliases, sh_alias_lookup);
                        q.nest_max = nest_limit(sh);
                        sh->ps.nest_max = q.nest_max;
                        q.braceexpand = sh->opts.braceexpand;
                        q.shell_braceexpand = sh->opts.braceexpand;
                        size_t used = 0;
                        int failed = 0;
                        for (;;) {
                                command* nullable c = parse_one_catch(&q);
                                used = q.consumed;
                                if (used > len - pos)
                                        used = len - pos;
                                if (!c) {
                                        if (q.err.msg[0]) {
                                                warnx_at_(q.err.line, "%s", parser_error(&q));
                                                st = 2;
                                        }
                                        failed = 1;
                                        break;
                                }
#if EVIL_ENABLE_DEBUG
                                if (sh->dbg.ast_dump) {
                                        fflush(stdout);
                                        ast_dump(c, stderr);
                                }
#endif
                                st = exec_list_resume(sh, c);
                                /* an alias may inject several commands: keep
                                 * reading from the same (rewritten) input */
                                if (sh->xs.flow_kind != EXN_NONE ||
                                    !parser_alias_pending(&q))
                                        break;
                        }
                        sub_table_destroy(&subs); /* only needed while parsing/compiling */
                        if (failed)
                                break;
                        for (size_t k = pos; k < pos + used; k++)
                                if (text[k] == '\n')
                                        line++;
                        pos += used;
                        if (sh->opts.onecmd && sh->ps.script_mode)
                                break;
                        if (sh->xs.flow_kind != EXN_NONE)
                                break;
                }
        } else {
                parser p;
                sub_table subs = {0};
                parser_init_at(&p, a, text, strlen(text), line_base, sh->shopts.extglob, &subs);
                p.posix = sh->opts.posix;
                parser_enable_alias(&p, sh->shopts.expand_aliases, sh_alias_lookup);
                p.nest_max = nest_limit(sh);
                sh->ps.nest_max = p.nest_max;
                p.braceexpand = sh->opts.braceexpand;
                p.shell_braceexpand = sh->opts.braceexpand;
                command* nullable c = parse_script(&p);
                sub_table_destroy(&subs);
#if EVIL_ENABLE_DEBUG
                if (c && sh->dbg.ast_dump) {
                        fflush(stdout);
                        ast_dump(c, stderr);
                }
#endif
                if (c && c->type == CMD_LIST)
                        c->top_list = 1;
                if (!c) {
                        if (p.err.msg[0]) {
                                warnx_at_(p.err.line, "%s", parser_error(&p));
                                st = 2;
                        }
                } else if (sh->opts.onecmd && sh->ps.script_mode) {
                        st = exec_onecmd(sh, c);
                } else {
                        st = exec_command(sh, c);
                }
        }
        if (reuse)
                arena_reset(reuse); /* stflush: keep blocks for the next input */
        else
                arena_destroy(a);
        sh->ar.cur = save_arena;
        sh->xs.resume_top = save_resume;
        sh->xs.resume_abort = save_abort;
        sh->ec.bc_cmd = NULL;
        return st;
}

static int exec_text_core(shell* nonnull sh, const char* nonnull text)
{
        return exec_text_core_arena(sh, text, NULL, 0, 1);
}

static int exec_text_at(shell* nonnull sh, const char* nonnull text, int line_base)
{
        return exec_text_core_arena(sh, text, NULL, 0, line_base);
}

/* fetch callback for the reader: append the next line from the input
 * stack to the parser buffer */

static int reader_fetch(parse_input* nonnull pi, void* nonnull ctx)
{
        reader_ctx* nonnull rc = ctx;
        if (rc->eof)
                return 0;
        for (;;) {
                sb_free(&rc->chunk);
                sb_init(&rc->chunk);
                ssize_t n = input_getchunk_until(&rc->sh->ps.input, rc->limit, &rc->chunk);
                if (n < 0) {
                        rc->eof = 1;
                        return 0;
                }
                if (rc->chunk.len == 0)
                        continue;
                parse_input_append(pi, rc->chunk.s, rc->chunk.len);
                return 1;
        }
}

/* Advance the line counter over what a unit consumed. After an alias
 * splice the parser's flat buffer holds the lines fetched to finish the
 * unit; the caller's PI only has the prefix before the splice. */
static void count_unit_lines(parser* nonnull q, parse_input* nonnull pi, size_t pos, size_t used,
                             int* nonnull line)
{
        if (q->local_src.s) {
                for (size_t k = 0; k < q->consumed_flat && k < q->local_src.len; k++)
                        if (q->local_src.s[k] == '\n')
                                (*line)++;
        } else {
                for (size_t k = pos; k < pos + used; k++)
                        if (pi->s[k] == '\n')
                                (*line)++;
        }
}

/* Parse and run one unit from PI at *POS. The parser fetches more text
 * while a construct is incomplete, so its stack is never unwound to the
 * reader. Sets *END when the input is exhausted or a syntax error stops
 * the reader. */
static int reader_unit(shell* nonnull sh, parse_input* nonnull pi, size_t* nonnull pos,
                       int* nonnull line, int* nonnull end, int* nonnull ran)
{
        int st = 0;
        *ran = 0;
        sub_table subs = {0};
        parser q;
        sh->ps.last_parse_error_kind = PERR_NONE;

        /* a command boundary: collect dead background children */
        reap_children(sh);

        /* a nested reader (eval/source) must not reset the arena the
         * enclosing command is still executing from */
        int top = sh->xs.exn == NULL;
        arena local;
        arena* nonnull a = &sh->ar.main;
        if (!top) {
                arena_init(&local);
                a = &local;
        }
        arena* nullable save_arena = sh->ar.cur;
        sh->ar.cur = a;

        exn_frame f;
        exn_push(sh, &f);
        int save_resume = sh->xs.resume_top;
        int save_abort = sh->xs.resume_abort;
        sh->xs.resume_top = 1;
        sh->xs.resume_abort = 1;
        /* how much of PI the current unit took; survives the longjmp so an
         * exception that discards the unit still advances the reader */
        volatile size_t used_last = 0;
        if (setjmp(f.jb) == 0) {
                parser_init_pi(&q, a, pi, *pos, *line, sh->shopts.extglob, &subs);
                q.posix = sh->opts.posix;
                parser_enable_alias(&q, sh->shopts.expand_aliases, sh_alias_lookup);
                q.nest_max = nest_limit(sh);
                sh->ps.nest_max = q.nest_max;
                q.braceexpand = sh->opts.braceexpand;
                q.shell_braceexpand = sh->opts.braceexpand;
                for (;;) {
                        command* nullable c = parse_one_catch(&q);
                        size_t used = q.consumed;
                        if (used > pi->len - *pos)
                                used = pi->len - *pos;
                        used_last = used;
                        if (!c) {
                                if (q.err.msg[0]) {
                                        warnx_at_(q.err.line, "%s", parser_error(&q));
                                        sh->ps.last_parse_error_kind = (int)q.err.kind;
                                        st = 2;
                                        *ran = 1;
                                        /* bash discards a malformed compound
                                         * array assignment line and continues
                                         * with the next input line */
                                        int recover = q.err.kind == PERR_ARRAY_ASSIGN;
                                        size_t nl = pi->len;
                                        if (recover) {
                                                size_t at = *pos + q.err.start;
                                                if (at > pi->len)
                                                        at = pi->len;
                                                nl = at;
                                                while (nl < pi->len && pi->s[nl] != '\n')
                                                        nl++;
                                        }
                                        if (recover && nl < pi->len) {
                                                for (size_t k = *pos; k <= nl && k < pi->len; k++)
                                                        if (pi->s[k] == '\n')
                                                                (*line)++;
                                                *pos = nl + 1;
                                                st = 1;
                                                sh->lc.status = 1;
                                        } else {
                                                *end = 1;
                                        }
                                } else if (used == 0) {
                                        *end = 1; /* end of input */
                                } else {
                                        /* blank or comment: skip it */
                                        count_unit_lines(&q, pi, *pos, used, line);
                                        *pos += used;
                                }
                                break;
                        }
#if EVIL_ENABLE_DEBUG
                        if (sh->dbg.ast_dump) {
                                fflush(stdout);
                                ast_dump(c, stderr);
                        }
#endif
                        input_sync(sh->ps.input);
                        sh->ps.current_line = *line;
                        st = sh->opts.noexec ? 0 : exec_list_resume(sh, c);
                        *ran = 1;
                        if (!parser_alias_pending(&q) || sh->xs.flow_kind != EXN_NONE) {
                                count_unit_lines(&q, pi, *pos, used, line);
                                *pos += used;
                                break;
                        }
                        /* an alias may inject several commands: keep
                         * reading from the same (rewritten) input */
                }
        } else {
                *ran = 1;
                /* the unit is gone even if its execution threw */
                if (used_last) {
                        for (size_t k = *pos; k < *pos + used_last && k < pi->len; k++)
                                if (pi->s[k] == '\n')
                                        (*line)++;
                        *pos += used_last;
                }
                exn_unwind(sh, &f);
                switch (sh->xs.exn_kind) {
                case EXN_EXIT:
                case EXN_RETURN:
                case EXN_ERREXIT:
                case EXN_FATAL:
                case EXN_EXPAND:
                case EXN_ARITH:
                case EXN_ABORT:
                        st = sh->xs.exn_code;
                        break;
                default:
                        st = sh->lc.status;
                        break;
                }
        }
        sh->xs.exn = f.prev;
        sh->xs.resume_top = save_resume;
        sh->xs.resume_abort = save_abort;
        sub_table_destroy(&subs);
        if (top)
                arena_reset(&sh->ar.main);
        else
                arena_destroy(&local);
        sh->ar.cur = save_arena;
        sh->ec.bc_cmd = NULL;
        return st;
}

shell* nullable sh_current(void)
{
        return g_sig_shell;
}

/* ================= exceptions ================= */

void sh_throw(shell* nonnull sh, int kind, int code, int count)
{
        if (kind == EXN_RETURN || kind == EXN_BREAK || kind == EXN_CONTINUE) {
                sh->xs.flow_kind = kind;
                sh->xs.flow_code = code;
                sh->xs.flow_count = count;
                return;
        }
        sh->xs.exn_kind = kind;
        sh->xs.exn_code = code;
        sh->xs.exn_count = count;
        /* capture BASH_COMMAND once while the AST is still alive: exit-type
         * throws are the diagnostic cases that need it in the EXIT trap */
        if (sh->ec.bc_dynamic && !sh->ec.exit_bc_set && sh->ec.bc_cmd &&
            !sh->ts.in_exit_trap &&
            (kind == EXN_EXIT || kind == EXN_ERREXIT || kind == EXN_FATAL)) {
                sh->ec.exit_bc = xstrdup(sh_bash_command(sh));
                sh->ec.exit_bc_set = 1;
        }
        if (!sh->xs.exn) {
                evil_readline_restore_terminal();
                exit(kind == EXN_EXIT ? code : (code ? code : 1));
        }
        longjmp(sh->xs.exn->jb, 1);
}

/* Shared body for the three fatal diagnostics below.
 *
 * Bash distinguishes the classes by what they abort:
 * - a shell error (sh_error) is fatal to the current input unit;
 * - an expansion error such as "bad substitution" (sh_expand_error) aborts
 *   only the command being expanded, so a non-interactive shell sets $? and
 *   continues (top-level sh_run_input discards the command);
 * - an arithmetic error (sh_arith_error) aborts the current evaluation.
 * All three print identically first -- flush stdout so redirected output
 * keeps its order, print the shell prefix, then the message and newline --
 * and only the exception kind/status handed to sh_throw differ.
 *
 * Resources: writes to stderr; never returns (longjmps to the nearest
 * exception frame, or exits when no frame is active).  The caller owns the
 * va_list it started; no va_end is needed because this call unwinds. */
static void sh_verror(shell* nonnull sh, int kind, int status, const char* nonnull fmt, va_list ap) NORETURN;
static void sh_verror(shell* nonnull sh, int kind, int status, const char* nonnull fmt, va_list ap)
{
        fflush(stdout);
        sh_error_prefix();
        vfprintf(stderr, fmt, ap);
        fputc('\n', stderr);
        sh_throw(sh, kind, status, 0);
        __builtin_unreachable();
}

void sh_error(shell* nonnull sh, int status, const char* nonnull fmt, ...)
{
        va_list ap;
        va_start(ap, fmt);
        sh_verror(sh, EXN_FATAL, status, fmt, ap);
}

void sh_expand_error(shell* nonnull sh, int status, const char* nonnull fmt, ...)
{
        va_list ap;
        va_start(ap, fmt);
        sh_verror(sh, EXN_EXPAND, status, fmt, ap);
}

void sh_arith_error(shell* nonnull sh, const char* nonnull fmt, ...)
{
        va_list ap;
        va_start(ap, fmt);
        sh_verror(sh, EXN_ARITH, 1, fmt, ap);
}

int sh_random_next(shell* nonnull sh)
{
        unsigned int ret = sh->rand_state;
        if (!ret)
                ret = 123459876u;
        int32_t h = (int32_t)(ret / 127773u);
        int32_t l = (int32_t)(ret % 127773u);
        int32_t t = 16807 * l - 2836 * h;
        ret = (unsigned int)(t < 0 ? t + 0x7fffffff : t);
        sh->rand_state = ret;
        unsigned int rv = ((ret >> 16) ^ (ret & 0xffffu)) & 0x7fffu;
        if ((int)rv == sh->last_random)
                return sh_random_next(sh);
        sh->last_random = (int)rv;
        return (int)rv;
}

void sh_random_seed(shell* nonnull sh, intmax_t seed)
{
        sh->rand_state = (unsigned int)seed;
        sh->last_random = 0;
}

/* dispatch the hook installed on V at var_create time.  Called whenever a
 * value is written through sh_element_set, so no name comparison is needed. */
void sh_var_hook(shell* nonnull sh, var* nonnull v)
{
        switch (v->hook) {
        case VH_RANDOM:
                sh_random_seed(sh, strtoll(v->value ? v->value : "", NULL, 10));
                break;
        case VH_SECONDS:
                sh->start_time = time(NULL) - (time_t)strtoll(v->value ? v->value : "", NULL, 10);
                break;
        case VH_DIRSTACK:
                sh_dirstack_from_array(sh);
                break;
        case VH_BASH_ARGV0:
                free(sh->cf.argv0);
                sh->cf.argv0 = xstrdup(v->value ? v->value : "");
                break;
        case VH_LOCALE:
                sh_locale_var_changed(sh, v->name);
                break;
        case VH_NEST_MAX: {
                intmax_t n = 0;
                sh->nest_max_cfg = (v->value && *v->value &&
                                    sh_parse_int(v->value, 10, 1, 1000000, &n))
                                       ? (int)n
                                       : 5000;
                break;
        }
        default:
                break;
        }
}

void sh_locale_var_changed(shell* nonnull sh, const char* nonnull name)
{
        if (name[0] != 'L')
                return;
        if (strcmp(name, "LANG") != 0 && strncmp(name, "LC_", 3) != 0)
                return;
        static const struct {
                const char* name;
                int category;
        } cats[] = {
            {"LC_CTYPE", LC_CTYPE},
            {"LC_NUMERIC", LC_NUMERIC},
            {"LC_TIME", LC_TIME},
            {"LC_COLLATE", LC_COLLATE},
            {"LC_MONETARY", LC_MONETARY},
            {"LC_MESSAGES", LC_MESSAGES},
            {"LC_PAPER", LC_PAPER},
            {"LC_NAME", LC_NAME},
            {"LC_ADDRESS", LC_ADDRESS},
            {"LC_TELEPHONE", LC_TELEPHONE},
            {"LC_MEASUREMENT", LC_MEASUREMENT},
            {"LC_IDENTIFICATION", LC_IDENTIFICATION},
            {"LC_ALL", LC_ALL},
        };
        int known = !strcmp(name, "LANG");
        for (size_t i = 0; !known && i < sizeof(cats) / sizeof(cats[0]); i++)
                if (!strcmp(name, cats[i].name))
                        known = 1;
        if (!known)
                return;
        const char* nullable lc_all = var_get_str(sh->scope, "LC_ALL");
        if (lc_all && *lc_all) {
                setlocale(LC_ALL, lc_all);
                return;
        }
        const char* nullable lang = var_get_str(sh->scope, "LANG");
        for (size_t i = 0; i < sizeof(cats) / sizeof(cats[0]); i++) {
                if (cats[i].category == LC_ALL)
                        continue;
                const char* nullable val = var_get_str(sh->scope, cats[i].name);
                if (!val || !*val)
                        val = lang;
                if (!val || !*val)
                        val = "C";
                setlocale(cats[i].category, val);
        }
}

void sh_sync_special_var(shell* nonnull sh, var* nonnull v)
{
        char buf[32];
        const char* nonnull src = NULL;
        if (!strcmp(v->name, "RANDOM")) {
                snprintf(buf, sizeof(buf), "%d", sh_random_next(sh));
                src = buf;
        } else if (!strcmp(v->name, "SECONDS")) {
                snprintf(buf, sizeof(buf), "%jd", (intmax_t)(time(NULL) - sh->start_time));
                src = buf;
        } else if (v->hook == VH_BASH_COMMAND && sh->ec.bc_dynamic) {
                sh_bash_command_sync(sh, v);
                return;
        }
        if (src) {
                free(v->value);
                v->value = xstrdup(src);
        }
}

int sh_job_reaped(shell* nonnull sh, pid_t pid, int st)
{
        for (job* nullable j = sh->js.jobs; j; j = j->next)
                if (job_update_pid(sh, j, pid, st))
                        return 1;
        return 0;
}

void sh_procsub_add(shell* nonnull sh, pid_t pid)
{
        procsub* nonnull p = xcalloc(1, sizeof(*p));
        p->pid = pid;
        procsub* nullable* nonnull pp = &sh->js.procs;
        while (*pp)
                pp = &(*pp)->next;
        *pp = p;
}

void sh_procsub_delete(shell* nonnull sh, pid_t pid)
{
        procsub* nullable* nonnull pp = &sh->js.procs;
        while (*pp) {
                procsub* nonnull p = *pp;
                if (p->pid == pid) {
                        *pp = p->next;
                        free(p);
                        return;
                }
                pp = &p->next;
        }
}

void sh_procsub_prune(shell* nonnull sh)
{
        procsub* nullable* nonnull pp = &sh->js.procs;
        while (*pp) {
                procsub* nonnull p = *pp;
                if (p->done) {
                        *pp = p->next;
                        free(p);
                } else {
                        pp = &p->next;
                }
        }
}

void sh_reap_pending(shell* nonnull sh)
{
        sigset_t set, old;
        sigemptyset(&set);
        sigaddset(&set, SIGCHLD);
        sigprocmask(SIG_BLOCK, &set, &old);
        reap_event* nullable q = sh->js.q;
        while (q && sh->js.qhead != sh->js.qtail) {
                int h = sh->js.qhead;
                reap_event ev = q[h];
                sh->js.qhead = (h + 1) % SH_REAPQ_CAP;
                record_child_status(sh, ev.pid, ev.status);
        }
        int wopts = WNOHANG | (sh->sess.job_control ? WUNTRACED | WCONTINUED : 0);
        int st = 0;
        pid_t pid;
        for (;;) {
                pid = waitpid(-1, &st, wopts);
                if (pid > 0) {
                        record_child_status(sh, pid, st);
                        continue;
                }
                if (pid < 0 && errno == EINVAL && (wopts & WCONTINUED)) {
                        wopts &= ~WCONTINUED;
                        continue;
                }
                break;
        }
        sh->ts.sigchld = 0;
        sigprocmask(SIG_SETMASK, &old, NULL);
}

void sh_reap_reset(shell* nonnull sh)
{
        sh->js.qhead = sh->js.qtail = 0;
        sh->ts.sigchld = 0;
        while (sh->js.procs) {
                procsub* nonnull p = sh->js.procs;
                sh->js.procs = p->next;
                free(p);
        }
        sh->js.nreaped = 0;
        sh->js.reaped_head = 0;
}

void sh_job_poll(shell* nonnull sh)
{
        sh_reap_pending(sh);
        sh_procsub_prune(sh);
}

void sh_job_remove(shell* nonnull sh, job* nonnull j)
{
        int affected = sh->js.current == j || sh->js.previous == j;
        job* nullable* nonnull pp = &sh->js.jobs;
        while (*pp) {
                if (*pp == j) {
                        *pp = j->next;
                        break;
                }
                pp = &(*pp)->next;
        }
        if (sh->js.current == j)
                sh->js.current = NULL;
        if (sh->js.previous == j)
                sh->js.previous = NULL;
        if (affected)
                reset_current(sh);
        job_free(j);
}

int sh_wait_any_child(shell* nonnull sh, int wait_builtin, pid_t* nonnull out_pid,
                      int* nonnull out_st, int* nullable trap_sig)
{
        return wait_next_child(sh, wait_builtin, out_pid, out_st, trap_sig);
}

int sh_wait_pid(shell* nonnull sh, pid_t pid, int* nonnull out_st, int wait_builtin,
                int* nullable trap_sig)
{
        for (;;) {
                sh_reap_pending(sh);
                int st = 0;
                if (sh_reaped_lookup(sh, pid, &st)) {
                        *out_st = st;
                        return 1;
                }
                pid_t p = 0;
                int r = wait_next_child(sh, wait_builtin, &p, &st, trap_sig);
                if (r <= 0) {
                        if (sh_reaped_lookup(sh, pid, &st)) {
                                *out_st = st;
                                return 1;
                        }
                        return r;
                }
                if (p == pid) {
                        *out_st = st;
                        return 1;
                }
        }
}

/* resolve a job spec: %N, %+, %-, %%, %?string, %string (the % is
 * optional). Returns NULL if nothing matches. */
job* nullable sh_job_by_spec(const shell* nonnull sh, const char* nonnull spec)
{
        if (!spec)
                return NULL;
        if (*spec == '%')
                spec++;
        if (!*spec || !strcmp(spec, "+") || !strcmp(spec, "%"))
                return sh->js.current;
        if (!strcmp(spec, "-"))
                return sh->js.previous ? sh->js.previous : sh->js.current;
        if (*spec == '?') {
                const char* nonnull s = spec + 1;
                for (job* nullable j = sh->js.jobs; j; j = j->next)
                        if (j->cmd && strstr(j->cmd, s))
                                return j;
                return NULL;
        }
        if (isdigit((unsigned char)*spec)) {
                intmax_t n = 0;
                if (!sh_parse_int(spec, 10, 0, INT_MAX, &n))
                        return NULL;
                return sh_job_by_number(sh, (int)n);
        }
        for (job* nullable j = sh->js.jobs; j; j = j->next)
                if (j->cmd && !strncmp(j->cmd, spec, strlen(spec)))
                        return j;
        return NULL;
}

job* nullable sh_job_by_number(const shell* nonnull sh, int n)
{
        for (job* nullable j = sh->js.jobs; j; j = j->next)
                if (j->id == n)
                        return j;
        return NULL;
}

int sh_job_number(const shell* nonnull sh, const job* nonnull target)
{
        (void)sh;
        return target->id;
}

char* nullable sh_hash_get(shell* nonnull sh, const char* nonnull name, int bump)
{
        hashed_cmd* nullable h = hash_find(sh, name);
        if (!h)
                return NULL;
        if (bump)
                h->hits++;
        return h->path;
}

void sh_hash_insert(shell* nonnull sh, const char* nonnull name, const char* nonnull path)
{
        hashed_cmd* nullable h = hash_find(sh, name);
        if (h) {
                free(h->path);
        } else {
                h = xcalloc(1, sizeof(*h));
                h->name = xstrdup(name);
                h->next = sh->cmds.hashed;
                sh->cmds.hashed = h;
        }
        h->path = xstrdup(path);
}

int sh_hash_remove(shell* nonnull sh, const char* nonnull name)
{
        hashed_cmd* nullable* nonnull pp = &sh->cmds.hashed;
        while (*pp) {
                hashed_cmd* nonnull h = *pp;
                if (!strcmp(h->name, name)) {
                        *pp = h->next;
                        free(h->name);
                        free(h->path);
                        free(h);
                        return 0;
                }
                pp = &h->next;
        }
        return 1;
}

void sh_hash_clear(shell* nonnull sh)
{
        while (sh->cmds.hashed) {
                hashed_cmd* nullable n = sh->cmds.hashed->next;
                free(sh->cmds.hashed->name);
                free(sh->cmds.hashed->path);
                free(sh->cmds.hashed);
                sh->cmds.hashed = n;
        }
}

hashed_cmd* nullable sh_hash_list(const shell* nonnull sh)
{
        return sh->cmds.hashed;
}

int sh_hash_path(shell* nonnull sh, const char* nonnull name)
{
        char* nullable p = search_path_exec(sh, name);
        if (!p)
                return 1;
        sh_hash_insert(sh, name, p);
        free(p);
        return 0;
}

void sh_save_options(shell* nonnull sh)
{
        sh_opt_save* nonnull s = xmalloc(sizeof(*s));
        s->depth = sh->cf.func_depth;
        s->errexit = sh->opts.errexit;
        s->errtrace = sh->opts.errtrace;
        s->nounset = sh->opts.nounset;
        s->xtrace = sh->opts.xtrace;
        s->verbose = sh->opts.verbose;
        s->noglob = sh->opts.noglob;
        s->noexec = sh->opts.noexec;
        s->allexport = sh->opts.allexport;
        s->monitor = sh->opts.monitor;
        s->notify = sh->opts.notify;
        s->noclobber = sh->opts.noclobber;
        s->physical = sh->opts.physical;
        s->pipefail = sh->opts.pipefail;
        s->onecmd = sh->opts.onecmd;
        s->posix = sh->opts.posix;
        s->keyword = sh->opts.keyword;
        s->next = sh->opts.saves;
        sh->opts.saves = s;
}

void sh_restore_options(shell* nonnull sh)
{
        while (sh->opts.saves && sh->opts.saves->depth >= sh->cf.func_depth) {
                sh_opt_save* nullable s = sh->opts.saves;
                sh->opts.saves = s->next;
                sh->opts.errexit = s->errexit;
                sh->opts.errtrace = s->errtrace;
                sh->opts.nounset = s->nounset;
                sh->opts.xtrace = s->xtrace;
                sh->opts.verbose = s->verbose;
                sh->opts.noglob = s->noglob;
                sh->opts.noexec = s->noexec;
                sh->opts.allexport = s->allexport;
                sh->opts.monitor = s->monitor;
                sh->opts.notify = s->notify;
                sh->opts.noclobber = s->noclobber;
                sh->opts.physical = s->physical;
                sh->opts.pipefail = s->pipefail;
                sh->opts.onecmd = s->onecmd;
                sh->opts.posix = s->posix;
                sh->opts.keyword = s->keyword;
                free(s);
        }
}

int sh_job_bg(shell* nonnull sh, job* nonnull j)
{
        for (int k = 0; k < j->npids; k++)
                if (!j->pdone[k])
                        j->pstopped[k] = 0;
        j->stopped = 0;
        j->foreground = 0;
        j->stop_sig = 0;
        j->changed = 1;
        job_signal(sh, j, SIGCONT);
        reset_current(sh);
        return 0;
}

int sh_job_fg_run(shell* nonnull sh, job* nonnull j)
{
        if (j->cmd)
                puts(j->cmd);
        set_current_job(sh, j);
        j->foreground = 1;
        j->changed = 1;
        if (j->done) {
                int st = status_from_wait(j->status);
                sh_coproc_reap(sh, j);
                sh_job_remove(sh, j);
                return st;
        }
        for (int k = 0; k < j->npids; k++)
                if (!j->pdone[k])
                        j->pstopped[k] = 0;
        j->stopped = 0;
        j->stop_sig = 0;
        pid_t pg = j->pgid > 0 ? j->pgid : j->pid;
        terminal_give(sh, pg);
        job_signal(sh, j, SIGCONT);
        int st = wait_fg_job(sh, j);
        terminal_take(sh);
        if (!j->stopped) {
                sh_coproc_reap(sh, j);
                sh_job_remove(sh, j);
        }
        return st;
}

int sh_job_fg(shell* nonnull sh, job* nonnull j)
{
        return sh_job_fg_run(sh, j);
}

void sh_job_hangup_all(shell* nonnull sh)
{
        for (job* nullable j = sh->js.jobs; j; j = j->next) {
                if (j->done || j->nohup)
                        continue;
                job_signal(sh, j, SIGHUP);
                if (j->stopped)
                        job_signal(sh, j, SIGCONT);
        }
}

void sh_job_init_control(shell* nonnull sh)
{
        if (sh->sess.interactive) {
                static const int ign[] = {SIGQUIT, SIGTERM, SIGTSTP, SIGTTIN};
                for (size_t i = 0; i < sizeof(ign) / sizeof(ign[0]); i++) {
                        signal(ign[i], SIG_IGN);
                        sig_dirty_set(&sh->ts, ign[i], 1);
                }
        }
        if (!sh->sess.interactive || !sh->opts.monitor) {
                sh->sess.job_control = 0;
                return;
        }
        sh->sess.job_control = 1;
        int tty = isatty(STDIN_FILENO)    ? STDIN_FILENO
                  : isatty(STDERR_FILENO) ? STDERR_FILENO
                                          : -1;
        if (tty < 0)
                return;
        sh->proc.tty = tty;
        sh_update_winsize(sh);
        pid_t pid = getpid(), pg = getpgrp();
        if (pg != pid && setpgid(0, pid) == 0)
                pg = pid;
        sh->proc.pgid = pg;
        if (pg == pid) {
                signal(SIGTTOU, SIG_IGN);
                sig_dirty_set(&sh->ts, SIGTTOU, 1);
                tcsetpgrp(tty, pg);
        }
}

int sh_exec_replace(shell* nonnull sh, int argc, char* nullable* nonnull argv, int clear_env,
                    const char* nullable exe)
{
        if (argc == 0)
                return 0;
        char* nullable empty_env[] = {NULL};
        char* nullable* nonnull envp = clear_env ? empty_env : build_env(sh);
        /* exe is the resolved program; argv[0] may have been renamed */
        const char* nullable cmd = exe ? exe : argv[0];
        char* nullable enoexec = NULL;
        int e = exec_search_path(sh, cmd, argv, envp, 0, &enoexec);
        if (e == ENOEXEC && enoexec)
                run_script_child(sh, enoexec, argv, envp);
        free(enoexec);
        if (e == ENOENT && !strchr(cmd, '/'))
                warnx_("%s: command not found", cmd);
        else
                warnx_("%s: %s", cmd, strerror(e));
        return e == ENOENT ? 127 : 126;
}

/* Convert VAL for storage in V: integer evaluation (with the arithmetic
 * form of += on a scalar) and case conversion. APPEND is cleared when the
 * integer arithmetic consumed it. Returns a malloc'ed value. */
char* nonnull sh_convert_value(shell* nonnull sh, var* nonnull v, const char* nonnull val, int* nonnull append)
{
        char* nonnull out;
        if ((v->attrs & V_INTEGER) && *append && !(v->attrs & (V_ARRAY | V_ASSOC)) &&
            strcmp(v->name, "SECONDS") != 0) {
                /* integer += is arithmetic: old += expr */
                intmax_t iv = arith_int_add(sh, v->value, val);
                char buf[32];
                snprintf(buf, sizeof(buf), "%jd", iv);
                out = xstrdup(buf);
                *append = 0;
        } else if (v->attrs & V_INTEGER) {
                int err = 0;
                intmax_t iv = arith_eval(sh, val, &err);
                if (err)
                        sh_arith_error(sh, "%s: %s", val, arith_err_text(err));
                char buf[32];
                snprintf(buf, sizeof(buf), "%jd", iv);
                out = xstrdup(buf);
        } else {
                out = xstrdup(val);
        }
        if (v->attrs & V_UPPER) {
                for (char* nonnull p = out; *p; p++)
                        *p = (char)toupper((unsigned char)*p);
        } else if (v->attrs & V_LOWER) {
                for (char* nonnull p = out; *p; p++)
                        *p = (char)tolower((unsigned char)*p);
        }
        if (v->attrs & V_CAPCASE) {
                for (char* nonnull p = out; *p; p++)
                        *p = (char)tolower((unsigned char)*p);
                if (out[0] && (!*append || !v->value || !*v->value))
                        out[0] = (char)toupper((unsigned char)out[0]);
        }
        return out;
}

/* Store VAL in V: element KEY of an associative array, element IDX of an
 * indexed one (HAS_IDX), or the scalar value. APPEND is the += form. The
 * caller has already resolved V. Returns 0. */
int sh_element_set(shell* nonnull sh, var* nonnull v, int has_idx, const char* nullable key, intmax_t idx,
                   int append, const char* nonnull val)
{
        if (v->attrs & V_ASSOC) {
                if (!key)
                        key = "0";
                if (append) {
                        char* nullable old = var_assoc_get(v, key);
                        char* nonnull nv = element_append(sh, v, old, val);
                        var_assoc_set(v, key, nv);
                        free(nv);
                } else {
                        var_assoc_set(v, key, val);
                }
        } else if ((v->attrs & V_ARRAY) || has_idx) {
                if (append) {
                        char* nullable old = var_array_get(v, idx);
                        char* nonnull nv = element_append(sh, v, old, val);
                        var_array_set(v, (size_t)idx, nv);
                        free(nv);
                } else {
                        var_array_set(v, (size_t)idx, val);
                }
        } else if (append) {
                char* nonnull nv = str_concat(v->value, val);
                free(v->value);
                v->value = nv;
        } else {
                free(v->value);
                v->value = xstrdup(val);
        }
        if (v->hook)
                sh_var_hook(sh, v);
        return 0;
}

/* names a restricted shell refuses to assign or unset (bash) */
int sh_restricted_name(const shell* nonnull sh, const char* nonnull name)
{
        if (!sh->opts.restricted)
                return 0;
        return !strcmp(name, "PATH") || !strcmp(name, "SHELL") ||
               !strcmp(name, "ENV") || !strcmp(name, "BASH_ENV");
}

int sh_var_noassign(const shell* nonnull sh, const char* nonnull name)
{
        char base[64];
        size_t n = strcspn(name, "[");
        if (n < strlen(name)) {
                if (n >= sizeof(base))
                        return 0;
                memcpy(base, name, n);
                base[n] = 0;
                name = base;
        }
        var* nullable v = var_find(sh->scope, name);
        if (v)
                return (v->attrs & V_NOASSIGN) != 0;
        if (!var_name_noassign(name))
                return 0;
        if (!strcmp(name, "FUNCNAME") && sh->cf.funcname_disabled)
                return 0;
        if (!strcmp(name, "GROUPS"))
                return 0; /* bash: after unset, GROUPS is ordinary */
        return 1;
}

int sh_apply_array_values(shell* nonnull sh, var* nonnull v, word_list* nullable values, int append)
{
        strvec vals;
        unsigned char* nullable forms = NULL;
        expand_array_values(sh, values, &vals, &forms);
        int r = apply_expanded_array_values(sh, v, &vals, forms, append);
        free(forms);
        sv_free(&vals);
        return r;
}

/* ================= functions ================= */

func_entry* nullable sh_find_function(const shell* nonnull sh, const char* nonnull name)
{
        unsigned b = func_hash_bucket(name);
        for (func_entry* nullable f = sh->cmds.func_hash[b]; f; f = f->hnext)
                if (!strcmp(f->name, name))
                        return f;
        return NULL;
}

int sh_unset_function(shell* nonnull sh, const char* nonnull name)
{
        func_entry* nullable* nonnull pp = &sh->cmds.functions;
        while (*pp) {
                if (!strcmp((*pp)->name, name)) {
                        func_entry* nonnull d = *pp;
                        if (d->attrs & V_READONLY) {
                                warnx_("%s: cannot unset: readonly function", name);
                                return 1;
                        }
                        *pp = d->next;
                        unsigned b = func_hash_bucket(d->name);
                        for (func_entry* nullable* nonnull hp = &sh->cmds.func_hash[b];
                             *hp; hp = &(*hp)->hnext) {
                                if (*hp == d) {
                                        *hp = d->hnext;
                                        break;
                                }
                        }
                        func_body_unref(d->body);
                        free(d->name);
                        free(d->source);
                        free(d->source_text);
                        free(d->body_text);
                        free(d);
                        return 0;
                }
                pp = &(*pp)->next;
        }
        return 0;
}

/* seed the main frame at the bottom (never popped) */
void sh_args_init(shell* nonnull sh)
{
        var* nonnull av = arg_array(sh, "BASH_ARGC");
        var* nonnull vv = arg_array(sh, "BASH_ARGV");
        char buf[32];
        snprintf(buf, sizeof(buf), "%d", sh->cf.argc);
        var_array_set(av, (size_t)(var_array_max(av) + 1), buf);
        intmax_t base = var_array_max(vv) + 1;
        for (int i = 0; i < sh->cf.argc; i++)
                var_array_set(vv, (size_t)(base + i),
                              sh->cf.argv[sh->cf.argc - 1 - i] ? sh->cf.argv[sh->cf.argc - 1 - i] : "");
        vv->assigned = 1;
        sh->cf.args_seeded = 1;
}

void sh_set_trap(shell* nonnull sh, int sig, const char* nullable action)
{
        if (action && !strcmp(action, "-"))
                action = NULL;
        if (sig < TRAP_RETURN || sig > SH_MAX_SIG) {
                warnx_("trap: %d: invalid signal number", sig);
                return;
        }
        int i;
        for (i = 0; i < sh->ts.ntrap_entries; i++)
                if (sh->ts.traps[i].sig == sig)
                        break;
        if (i == sh->ts.ntrap_entries) {
                if (!action)
                        return;
                if (sh->ts.ntrap_entries >= SH_MAX_SIG + 8) {
                        warnx_("trap: too many traps");
                        return;
                }
                sh->ts.traps[i].sig = sig;
                sh->ts.traps[i].action = NULL;
                sh->ts.ntrap_entries++;
        }
        sh->ts.traps[i].set_depth = sh->cf.func_depth;
        func_entry* nullable cf =
            sh->cf.funcname ? sh_find_function(sh, sh->cf.funcname) : NULL;
        sh->ts.traps[i].set_func_id = cf ? cf->id : 0;
        sh->ts.traps[i].reset = 0;
        free(sh->ts.traps[i].action);
        sh->ts.traps[i].action = action ? xstrdup(action) : NULL;
        /* setting a trap in a subshell discards inherited ones (bash) */
        for (int k = 0; k < sh->ts.ntrap_entries; k++) {
                if (!sh->ts.traps[k].reset)
                        continue;
                free(sh->ts.traps[k].action);
                memmove(&sh->ts.traps[k], &sh->ts.traps[k + 1],
                        (size_t)(sh->ts.ntrap_entries - k - 1) * sizeof(sh->ts.traps[0]));
                sh->ts.ntrap_entries--;
                k--;
        }
        if (sig > 0)
                install_signal_trap(sh, sig, action);
        if (sig == TRAP_EXIT)
                arm_exit_trap_signals(sh, action && *action && strcmp(action, "-"));
}

/* whether DEBUG trap executes in the current frame (bash semantics) */
int sh_debug_trap_active(const shell* nonnull sh)
{
        if (sh->cf.func_depth == 0)
                return 1;
        if (sh->opts.functrace || sh->shopts.extdebug)
                return 1;
        func_entry* nullable fn =
            sh->cf.funcname ? sh_find_function(sh, sh->cf.funcname) : NULL;
        if (!fn)
                return 0;
        if (fn->attrs & V_TRACE)
                return 1;
        for (int i = 0; i < sh->ts.ntrap_entries; i++)
                if (sh->ts.traps[i].sig == TRAP_DEBUG &&
                    sh->ts.traps[i].set_func_id == fn->id)
                        return 1;
        return 0;
}

/* Find the trap entry for SIG, or NULL.
 *
 * bash keeps one handler per signal plus the pseudo-signals EXIT/ERR/DEBUG/
 * RETURN in a fixed table (bash trap.c: trap_list[]), so lookup is a linear
 * scan over the active entries; inherited-but-reset entries stay visible
 * and are found here too.  Shared by trap listing (builtins.c) and the
 * set-depth query below.
 *
 * Resources: returns a borrowed pointer into sh->ts.traps (owned by the
 * shell's trap state); valid only until the next trap mutation or trap-state
 * restore, so callers must not keep it across trap changes. */
const trap_entry* nullable sh_trap_find(const shell* nonnull sh, int sig)
{
        for (int i = 0; i < sh->ts.ntrap_entries; i++)
                if (sh->ts.traps[i].sig == sig)
                        return &sh->ts.traps[i];
        return NULL;
}

/* function depth at which SIG's trap was set (-1 if none) */
int sh_trap_set_depth(const shell* nonnull sh, int sig)
{
        const trap_entry* nullable te = sh_trap_find(sh, sig);
        return te ? te->set_depth : -1;
}

const char* nullable sh_get_trap(const shell* nonnull sh, int sig)
{
        for (int i = 0; i < sh->ts.ntrap_entries; i++)
                if (sh->ts.traps[i].sig == sig && !sh->ts.traps[i].reset)
                        return sh->ts.traps[i].action;
        return NULL;
}

void sh_run_pending_traps(shell* nonnull sh)
{
        if (sh->ts.in_trap || !sh->ts.signal_any)
                return;
        sh->ts.in_trap = 1;
        sh->ts.signal_any = 0;
        for (int sig = 1; sig <= SH_MAX_SIG; sig++) {
                if (!sh->ts.signal_pending[sig])
                        continue;
                sh->ts.signal_pending[sig] = 0;
                const char* nullable action = sh_get_trap(sh, sig);
                if (!action || !*action || !strcmp(action, "-")) {
                        if (sig == SIGCHLD)
                                continue; /* drives reaping, never terminates */
                        if (sh->ts.exit_trap_armed && (!action || !strcmp(action, "-"))) {
                                sh_run_exit_trap(sh);
                                /* re-raise with the default action */
                                struct sigaction sa;
                                memset(&sa, 0, sizeof(sa));
                                sa.sa_handler = SIG_DFL;
                                sigemptyset(&sa.sa_mask);
                                sigaction(sig, &sa, NULL);
                                sigset_t set;
                                sigemptyset(&set);
                                sigaddset(&set, sig);
                                sigprocmask(SIG_UNBLOCK, &set, NULL);
                                raise(sig);
                                _exit(128 + sig);
                        }
                        continue;
                }
                run_trap_text(sh, action);
                if (sh->xs.flow_kind != EXN_NONE)
                        break;
        }
        sh->ts.in_trap = 0;
}

void sh_run_exit_trap(shell* nonnull sh)
{
        const char* nullable action = sh_get_trap(sh, TRAP_EXIT);
        if (!action || !*action || !strcmp(action, "-"))
                return;
        /* normal EOF never throws, so no command was captured: let the EXIT
         * trap see an explicit notice rather than a stale/empty value */
        if (sh->ec.bc_dynamic && !sh->ec.exit_bc_set) {
                sh->ec.exit_bc = xstrdup("<BASH_COMMAND in EXIT trap on normal EOF is not supported>");
                sh->ec.exit_bc_set = 1;
        }
        char* nonnull copy = xstrdup(action);
        sh_set_trap(sh, TRAP_EXIT, NULL);
        int save_in = sh->ts.in_exit_trap;
        int save_st = sh->ts.exit_trap_status;
        sh->ts.in_exit_trap = 1;
        sh->ts.exit_trap_status = sh->lc.status;
        run_trap_text(sh, copy);
        sh->xs.flow_kind = EXN_NONE;
        sh->xs.flow_count = 0;
        sh->ts.in_exit_trap = save_in;
        sh->ts.exit_trap_status = save_st;
        free(copy);
        free(sh->ec.exit_bc);
        sh->ec.exit_bc = NULL;
        sh->ec.exit_bc_set = 0;
}

void shell_shutdown(void)
{
        g_sig_shell = NULL;
}

int sh_run_argv(shell* nonnull sh, int argc, char* nullable* nonnull argv, int bypass_functions)
{
        return run_command_argv(sh, argc, argv, bypass_functions);
}

int sh_run_builtin_argv(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (argc == 0)
                return 0;
        const builtin* nullable bi = find_builtin(sh, argv[0]);
        if (!bi) {
                warnx_("%s: not a shell builtin", argv[0]);
                return 1;
        }
        return bi->fn(sh, argc, argv);
}

/* a coprocess was reaped: close its fds and unset NAME/NAME_PID (bash) */
void sh_coproc_reap(shell* nonnull sh, job* nonnull j)
{
        if (!j || !j->coproc_name)
                return;
        for (int i = 0; i < j->ncoproc_fds; i++)
                if (j->coproc_fds[i] >= 0)
                        close(j->coproc_fds[i]);
        j->ncoproc_fds = 0;
        var* nullable v = var_find_raw(sh->scope, j->coproc_name);
        if (v && (v->attrs & V_ARRAY)) {
                var_clear(v);
                v->attrs = 0;
        }
        char pname[512];
        snprintf(pname, sizeof(pname), "%s_PID", j->coproc_name);
        var* nullable pv = var_find_raw(sh->scope, pname);
        if (pv) {
                var_clear(pv);
                pv->attrs = 0;
        }
}

int exec_command(shell* nonnull sh, command* nullable c)
{
        if (sh->xs.flow_kind != EXN_NONE)
                return sh->xs.flow_code;
        if (!c)
                return 0;
        if (sh->ts.sigchld || sh->js.qhead != sh->js.qtail || sh->js.procs)
                reap_children(sh);
        if (sh->opts.noexec)
                return 0; /* -n: parse only, never execute */
        sh->ps.current_line = c->line;
        /* the outermost command owns one scratch-arena region; nested
         * commands reuse it and must leave the restore to this frame */
        int scratch_outer = sh->ec.scratch_depth == 0;
        arena_checkpoint scratch_cp = {0};
        arena_checkpoint xf_cp = {0};
        if (scratch_outer) {
                scratch_cp = arena_save(&sh->ec.scratch);
                xf_cp = arena_save(&sh->ec.xf_arena);
        }
        exn_frame f;
        exn_push(sh, &f);
        sh->ec.scratch_depth++;
        int st = 0;
        if (setjmp(f.jb) == 0) {
                if (sh->nest.exec > sh->ps.nest_max)
                        sh_error(sh, 1, "maximum nesting level (%d) exceeded", sh->ps.nest_max);
                sh->nest.exec++;
                st = exec_node_inner(sh, c);
                sh->nest.exec--;
        } else {
                sh->nest.exec = f.exec_depth;
                sh->ts.in_err_trap = f.in_err_trap;
                sh->ec.scratch_depth = f.arena_depth;
                if (f.arena_depth == 0) {
                        scratch_restore(sh, scratch_cp);
                        arena_restore(&sh->ec.xf_arena, xf_cp);
                }
                sh->xs.exn = f.prev;
                rethrow(sh);
        }
        sh->ec.scratch_depth--;
        if (scratch_outer) {
                scratch_restore(sh, scratch_cp);
                arena_restore(&sh->ec.xf_arena, xf_cp);
        }
        sh->xs.exn = f.prev;
        if (sh->xs.flow_kind != EXN_NONE)
                return sh->xs.flow_code;
        int check = c->type != CMD_ANDOR && c->type != CMD_LIST &&
                    c->type != CMD_NEGATE;
        if (c->type == CMD_PIPELINE && c->u.pipeline.negate)
                check = 0; /* `! pipeline' is exempt from errexit */
        if (c->type == CMD_PIPELINE && c->u.pipeline.n == 1)
                check = 0; /* the element's own exec_command already checked */
        /* bash runs the ERR trap only for simple commands, pipelines,
         * subshells, arithmetic/conditional commands and function
         * definitions; compound commands report through their internals */
        int err_check = check && c->type != CMD_IF && c->type != CMD_WHILE &&
                        c->type != CMD_FOR && c->type != CMD_CASE &&
                        c->type != CMD_SELECT && c->type != CMD_TIME &&
                        c->type != CMD_COPROC && c->type != CMD_GROUP;
        sh->lc.status = st;
        /* bash refreshes PIPESTATUS for simple commands, subshells and
         * arithmetic/conditional commands (pipelines set it themselves) */
        if (c->type == CMD_SIMPLE || c->type == CMD_SUBSHELL ||
            c->type == CMD_ARITH || c->type == CMD_COND)
                set_pipestatus(sh, &st, 1);
        /* inside the ERR trap errexit still applies (bash), but the trap
         * itself is not re-entered */
        if (check && st != 0 && (!sh->xs.errexit_ignore || sh->ts.in_err_trap)) {
                /* the ERR trap sees this command's line, not the line of
                 * the last command executed inside it (bash) */
                sh->ps.current_line = c->line;
                if (err_check && !sh->ts.in_err_trap) {
                        run_err_trap(sh);
                        if (sh->xs.flow_kind != EXN_NONE)
                                return sh->xs.flow_code;
                }
                if (sh->opts.errexit && sh->xs.exn)
                        sh_throw(sh, EXN_ERREXIT, st, 0);
        }
        sh_run_pending_traps(sh);
        if (sh->xs.flow_kind != EXN_NONE)
                return sh->xs.flow_code;
        sh->ps.last_cmd_line = c->line;
        return st;
}

int sh_exec_text_reuse(shell* nonnull sh, const char* nonnull text, int resume_mode)
{
        int base = sh->ps.current_line > 0 ? sh->ps.current_line : 1;
        return exec_text_core_arena(sh, text, &sh->ar.main, resume_mode ? 2 : 0, base);
}

int sh_run_top(shell* nonnull sh, const char* nonnull text, int resume_top_level)
{
        exn_frame f;
        exn_push(sh, &f);
        int status = 0;
        if (setjmp(f.jb) == 0) {
                if (f.prev == NULL) {
                        status = sh_exec_text_reuse(sh, text, resume_top_level);
                } else {
                        /* nested (eval/source/trap): never reset the arena the
                         * outer command is still executing from */
                        int base = sh->ps.current_line > 0 ? sh->ps.current_line : 1;
                        status = exec_text_core_arena(sh, text, NULL,
                                                      resume_top_level ? 2 : 0, base);
                }
        } else {
                exn_unwind(sh, &f);
                switch (sh->xs.exn_kind) {
                case EXN_EXIT:
                case EXN_RETURN:
                case EXN_ERREXIT:
                case EXN_FATAL:
                case EXN_EXPAND:
                case EXN_ARITH:
                case EXN_ABORT:
                        status = sh->xs.exn_code;
                        break;
                default:
                        status = sh->lc.status;
                        break;
                }
        }
        sh->xs.exn = f.prev;
        return status;
}

/* Read and run commands from the input stack until LIMIT is reached. */
int sh_run_input(shell* nonnull sh, const input_source* nullable limit)
{
        reader_ctx rc = {.sh = sh, .limit = limit};
        sb_init(&rc.chunk);
        parse_input pi = {.fetch = reader_fetch, .ctx = &rc};
        int status = 0;
        int line = sh->ps.current_line > 0 ? sh->ps.current_line : 1;
        int input_is_fd = sh->ps.input && sh->ps.input != limit && sh->ps.input->kind == INPUT_FD;
        size_t pos = 0;
        for (;;) {
                if (sh->xs.flow_kind != EXN_NONE)
                        break;
                int end = 0;
                int ran = 0;
                int st = reader_unit(sh, &pi, &pos, &line, &end, &ran);
                if (ran)
                        status = st;
                if (sh->xs.flow_kind != EXN_NONE)
                        break;
                /* an expansion error discards the current top-level command
                 * and the reader continues with the next one, but only when
                 * reading a real file: for eval, -c or trap text it aborts
                 * the unit (bash) */
                if (sh->xs.exn_kind == EXN_EXPAND && input_is_fd && !sh->opts.errexit) {
                        sh->lc.status = sh->xs.exn_code;
                        sh->xs.exn_kind = EXN_NONE;
                        continue;
                }
                /* stop on exceptions the caller has to see; `return' only
                 * matters inside a function or sourced file */
                int stop = sh->xs.exn_kind == EXN_EXIT || sh->xs.exn_kind == EXN_ERREXIT ||
                           sh->xs.exn_kind == EXN_FATAL || sh->xs.exn_kind == EXN_EXPAND ||
                           (sh->xs.exn_kind == EXN_RETURN &&
                            (sh->cf.func_depth > 0 || sh->cf.source_depth > 0));
                if (stop || end)
                        break;
                if (ran && sh->opts.onecmd && sh->ps.script_mode)
                        break;
                /* drop the consumed prefix now and then */
                if (pos > 65536) {
                        memmove(pi.s, pi.s + pos, pi.len - pos);
                        pi.len -= pos;
                        pos = 0;
                }
        }
        free(pi.s);
        sb_free(&rc.chunk);
        return status;
}

int sh_run_string_input(shell* nonnull sh, const char* nonnull text)
{
        input_source* nullable limit = sh->ps.input;
        input_push_string(&sh->ps.input, text, strlen(text));
        int st = sh_run_input(sh, limit);
        while (sh->ps.input != limit)
                input_pop(&sh->ps.input);
        /* eval propagates the same exceptions as before */
        if (sh->xs.exn_kind != EXN_NONE && sh->xs.exn_kind != EXN_ARITH &&
            sh->xs.exn_kind != EXN_ABORT)
                rethrow(sh);
        return st;
}

int sh_exec_text(shell* nonnull sh, const char* nonnull text)
{
        return exec_text_core(sh, text);
}

int sh_parse_and_exec(shell* nonnull sh, const char* nonnull text, int interactive_mode)
{
        (void)interactive_mode;
        return exec_text_core(sh, text);
}

int sh_source(shell* nonnull sh, const char* nonnull path, int argc, char* nullable* nullable argv)
{
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
                warnx_("%s: %s", path, strerror(errno));
                return 1;
        }

        char* nullable* nullable save_argv = sh->cf.argv;
        int save_argc = sh->cf.argc;
        char* nullable* nullable save_aalloc = sh->cf.argv_alloc;
        size_t save_acap = sh->cf.argv_alloc_len;
        if (argc > 0) {
                sh->cf.argv = argv;
                sh->cf.argc = argc;
                sh->cf.argv_alloc = NULL; /* borrowed */
                sh->cf.argv_alloc_len = 0;
        }
        /* push BASH_SOURCE[0] = path and FUNCNAME[0] = source */
        arr_save ssv = arr_push(sh, "BASH_SOURCE", path);
        arr_save fnsv = arr_push(sh, "FUNCNAME", "source");
        char lbuf[32];
        snprintf(lbuf, sizeof(lbuf), "%d", sh->ps.current_line);
        arr_save lsv = arr_push(sh, "BASH_LINENO", lbuf);
        /* BASH_ARGC/BASH_ARGV: the source frame holds its arguments, or the
         * filename itself when none were given (bash) */
        if (argc > 0) {
                args_frame_push(sh, argc, argv);
        } else {
                char* nullable src_argv[1] = {(char*)path};
                args_frame_push(sh, 1, src_argv);
        }

        sh->cf.source_depth++;
        sh->sess.xtrace_level++;
        int save_line = sh->ps.current_line;
        sh->ps.current_line = 1; /* line numbers are relative to the sourced file */
        input_source* nullable limit = sh->ps.input;
        input_push_fd(&sh->ps.input, fd);
        int st = sh_run_input(sh, limit);
        while (sh->ps.input != limit)
                input_pop(&sh->ps.input);
        close(fd);
        sh->ps.current_line = save_line;
        sh->sess.xtrace_level--;
        sh->cf.source_depth--;
        if (sh->xs.flow_kind == EXN_RETURN) {
                st = sh->xs.flow_code;
                sh->xs.flow_kind = EXN_NONE; /* return only leaves the sourced file */
        }
        if (sh->xs.exn_kind == EXN_RETURN) {
                st = sh->xs.exn_code;
                sh->xs.exn_kind = EXN_NONE; /* return only leaves the sourced file */
        } else if (sh->xs.exn_kind != EXN_NONE && sh->xs.exn_kind != EXN_ARITH &&
                   sh->xs.exn_kind != EXN_ABORT) {
                if (argc > 0) {
                        positional_restore(sh, save_argv, save_argc, save_aalloc, save_acap);
                }
                arr_pop(sh, &ssv);
                arr_pop(sh, &fnsv);
                arr_pop(sh, &lsv);
                args_frame_pop(sh);
                rethrow(sh);
        }
        if (argc > 0) {
                positional_restore(sh, save_argv, save_argc, save_aalloc, save_acap);
        }
        arr_pop(sh, &ssv);
        arr_pop(sh, &fnsv);
        arr_pop(sh, &lsv);
        args_frame_pop(sh);
        /* RETURN trap after a sourced file, when in scope (bash) */
        const char* nullable rt = sh_get_trap(sh, TRAP_RETURN);
        if (rt && *rt && strcmp(rt, "-") && !sh->ts.in_trap &&
            (sh_trap_set_depth(sh, TRAP_RETURN) == sh->cf.func_depth ||
             sh->opts.functrace || sh->shopts.extdebug)) {
                sh->ts.in_trap = 1;
                run_trap_text(sh, rt);
                sh->ts.in_trap = 0;
        }
        return st;
}

/* ================= init ================= */

/* Import one exported function from the environment. Accept exactly one
 * function definition; reject trailing commands and other definitions. */
static int import_env_function(shell* nonnull sh, const char* nonnull fn,
                               const char* nonnull definition)
{
        if (!sh_is_valid_name(fn))
                return -1;
        strbuf b;
        sb_init(&b);
        sb_puts(&b, fn);
        sb_puts(&b, definition);
        char* nonnull text = sb_finish(&b);
        arena a;
        arena_init(&a);
        sub_table subs = {0};
        parser p;
        parser_init_at(&p, &a, text, strlen(text), 1, sh->shopts.extglob, &subs);
        parser_enable_alias(&p, 0, NULL);
        p.nest_max = sh->ps.nest_max;
        p.posix = sh->opts.posix;
        p.braceexpand = sh->opts.braceexpand;
        p.shell_braceexpand = sh->opts.braceexpand;
        command* nullable c = parse_script(&p);
        int ok = !p.err.msg[0] && c && c->type == CMD_FUNCTION &&
                 c->u.func.name && !strcmp(c->u.func.name, fn);
        if (ok) {
                if (define_function(sh, c->u.func.name, c->u.func.body, c->redirs,
                                    c->u.func.src_text, c->u.func.body_text, c->line) != 0)
                        ok = 0;
                else {
                        func_entry* nullable fe = sh_find_function(sh, fn);
                        if (fe)
                                fe->attrs |= V_EXPORT;
                }
        }
        sub_table_destroy(&subs);
        arena_destroy(&a);
        free(text);
        return ok ? 0 : -1;
}

void shell_init(shell* nonnull sh, char* nullable* nonnull envp)
{
        memset(sh, 0, sizeof(*sh));
        g_sig_shell = sh;
        sh->js.q = xcalloc(SH_REAPQ_CAP, sizeof(*sh->js.q));
        sh->js.reaped = xcalloc(SH_REAPED_CAP, sizeof(*sh->js.reaped));
        sh->js.reaped_cap = SH_REAPED_CAP;
        /* reap dead children; only take over the default disposition */
        struct sigaction old_sa;
        if (sigaction(SIGCHLD, NULL, &old_sa) == 0 && old_sa.sa_handler == SIG_DFL) {
                struct sigaction sa;
                memset(&sa, 0, sizeof(sa));
                sa.sa_handler = trap_handler;
                sa.sa_flags = SA_RESTART; /* do not EINTR unrelated waits */
                sigemptyset(&sa.sa_mask);
                sigaction(SIGCHLD, &sa, NULL);
        }
        /* remember which child-reset signals are non-default already
         * (inherited ignores plus the SIGCHLD handler above): a fork only
         * has to reset those */
        for (size_t i = 0; i < sizeof(child_sigs) / sizeof(child_sigs[0]); i++)
                if (sigaction(child_sigs[i], NULL, &old_sa) == 0 && old_sa.sa_handler != SIG_DFL)
                        sig_dirty_set(&sh->ts, child_sigs[i], 1);
        sh->nest_max_cfg = 5000; /* EVIL_NEST_MAX default */
        sh->ec.bc_dynamic = 1;   /* BASH_COMMAND dynamic until unset */
        sh->proc.pid = getpid();
        sh->proc.pgid = getpgrp();
        sh->proc.tty = 0;
        sh->globals = scope_new(NULL);
        sh->scope = sh->globals;
        sh->cf.argv0 = xstrdup("evil");
        sh->sess.cmd_number = 1;
        sh->ps.nest_max = 5000;
        sh->rand_state = (unsigned)time(NULL) ^ ((unsigned)getpid() << 16);
        sh->start_time = time(NULL);
        sh->hooks.cmdsub_ast = capture_output;
        sh->hooks.spawn_ast = spawn_subshell;
        sh->hooks.run_ast_capture = run_ast_capture;
        stinit(&sh->ar.main);
        stinit(&sh->ec.scratch);
        stinit_size(&sh->ec.xf_arena, 512);
        sh->shopts.globskipdots = 1; /* bash default */
        sh->opts.braceexpand = 1;    /* bash default */
        sh->opts.hashall = 1;        /* bash default */
        shopt_init_defaults(sh);
        /* bash honors inherited BASHOPTS/SHELLOPTS at startup */
        const char* nullable bo = getenv("BASHOPTS");
        if (bo) {
                char* nonnull cp = xstrdup(bo);
                char* nullable sv = NULL;
                for (char* nullable t = strtok_r(cp, ":", &sv); t; t = strtok_r(NULL, ":", &sv))
                        shopt_set_by_name(sh, t, 1);
                free(cp);
        }
        const char* nullable so = getenv("SHELLOPTS");
        if (so) {
                char* nonnull cp = xstrdup(so);
                char* nullable sv = NULL;
                for (char* nullable t = strtok_r(cp, ":", &sv); t; t = strtok_r(NULL, ":", &sv))
                        setopt_set_by_name(sh, t, 1);
                free(cp);
        }
        sh->lc.subst = -1;
        for (char* nullable* nonnull e = envp; e && *e; e++) {
                const char* nullable eq = strchr(*e, '=');
                if (!eq)
                        continue;
                char* nonnull name = xstrndup(*e, (size_t)(eq - *e));
                if (strncmp(name, "BASH_FUNC_", 10) == 0) {
                        /* imported function: BASH_FUNC_name%%=() { ... } */
                        char* nonnull fn = name + 10;
                        size_t fl = strlen(fn);
                        if (fl > 2 && !strcmp(fn + fl - 2, "%%")) {
                                fn[fl - 2] = 0;
                                (void)import_env_function(sh, fn, eq + 1);
                        }
                        free(name);
                        continue;
                }
                var* nonnull v = var_create(sh->globals, name);
                free(v->value);
                v->value = xstrdup(eq + 1);
                v->attrs |= V_EXPORT;
                if (v->hook)
                        sh_var_hook(sh, v);
                free(name);
        }
        sh_locale_var_changed(sh, "LANG");
        /* defaults */
        struct {
                const char* nonnull name;
                const char* nullable val;
        } defs[] = {
            {"IFS", " \t\n"},
            {"PS2", "> "},
            {"PS4", "+ "},
            {"PPID", NULL},
            {"BASH_SUBSHELL", "0"},
            {"OPTIND", "1"},
            {"RANDOM", "0"},
            {"SECONDS", "0"},
            {"OSTYPE", "linux-gnu"},
            {"HOSTTYPE", "x86_64"},
            {"MACHTYPE", "x86_64-pc-linux-gnu"},
        };
        for (size_t i = 0; i < sizeof(defs) / sizeof(defs[0]); i++) {
                if (!var_find(sh->globals, defs[i].name)) {
                        var* nonnull v = var_create(sh->globals, defs[i].name);
                        v->value = xstrdup(defs[i].val ? defs[i].val : "");
                }
        }
        {
                var* nullable v = var_find(sh->globals, "PPID");
                if (v) {
                        char buf[32];
                        snprintf(buf, sizeof(buf), "%d", getppid());
                        free(v->value);
                        v->value = xstrdup(buf);
                }
                const char* nonnull ints[] = {"OPTIND", "RANDOM", "SECONDS", NULL};
                for (int i = 0; ints[i]; i++) {
                        var* nullable iv = var_find(sh->globals, ints[i]);
                        if (iv)
                                iv->attrs |= V_INTEGER;
                }
        }
        if (!var_find(sh->globals, "HOSTNAME")) {
                char h[256] = "";
                gethostname(h, sizeof(h) - 1);
                var* nonnull v = var_create(sh->globals, "HOSTNAME");
                v->value = xstrdup(h);
        }

#if EVIL_ENABLE_DEBUG
        /* debug switches are read once, not on every command */
        sh->dbg.case_trace = getenv("EVIL_DEBUG_CASE") != NULL;
        sh->dbg.ast_dump = getenv("EVIL_DUMP_AST") != NULL;
        sh->dbg.scratch_poison = getenv("EVIL_DEBUG_ARENA") != NULL;
#endif

        /* keep an inherited logical PWD when it names the current directory */
        const char* nullable env_pwd = var_get_str(sh->globals, "PWD");
        struct stat pst, cst;
        char* nullable pwd = NULL;
        if (env_pwd && env_pwd[0] == '/' && stat(env_pwd, &pst) == 0 &&
            stat(".", &cst) == 0 && pst.st_dev == cst.st_dev &&
            pst.st_ino == cst.st_ino)
                pwd = xstrdup(env_pwd);
        else
                pwd = getcwd(NULL, 0);
        if (pwd) {
                var* nonnull v = var_set(sh->globals, "PWD");
                free(v->value);
                v->value = pwd;
                v->attrs |= V_EXPORT;
                sh->logical_pwd = xstrdup(v->value);
        }
        {
                var* nonnull dsv = var_set(sh->globals, "DIRSTACK");
                dsv->attrs |= V_ARRAY;
                dsv->assigned = 1; /* populated lazily on first use/cd */
        }
        /* GROUPS: current group list, primary gid first (bash order) */
        {
                long mg = sysconf(_SC_NGROUPS_MAX);
                if (mg < 32)
                        mg = 32;
                gid_t* nonnull gs = xmalloc((size_t)mg * sizeof(gid_t));
                int ng = getgroups((int)mg, gs);
                if (ng < 0)
                        ng = 0;
                gid_t primary = getgid();
                int found = -1;
                for (int i = 0; i < ng; i++)
                        if (gs[i] == primary) {
                                found = i;
                                break;
                        }
                if (found < 0 && ng < mg) {
                        for (int i = ng; i > 0; i--)
                                gs[i] = gs[i - 1];
                        gs[0] = primary;
                        ng++;
                        found = 0;
                }
                if (found > 0) {
                        gs[found] = gs[0];
                        gs[0] = primary;
                }
                var_remove(sh->globals, "GROUPS");
                var* nonnull gv = var_create(sh->globals, "GROUPS");
                gv->attrs |= V_ARRAY | V_NOASSIGN;
                char gbuf[32];
                for (int i = 0; i < ng; i++) {
                        snprintf(gbuf, sizeof(gbuf), "%u", (unsigned)gs[i]);
                        var_array_set(gv, (size_t)i, gbuf);
                }
                free(gs);
        }
        var* nullable shlvl = var_find(sh->globals, "SHLVL");
        intmax_t oldlvl = 0;
        if (shlvl && shlvl->value &&
            sh_parse_int(shlvl->value, 10, INT_MIN, INT_MAX - 1, &oldlvl) &&
            oldlvl >= 0)
                oldlvl++;
        else
                oldlvl = 1;
        shlvl = var_set(sh->globals, "SHLVL");
        free(shlvl->value);
        shlvl->value = xmalloc(16);
        snprintf(shlvl->value, 16, "%d", (int)oldlvl);
        shlvl->attrs |= V_EXPORT;
        if (!var_find(sh->globals, "PATH")) {
                var* nonnull v = var_set(sh->globals, "PATH");
                v->value = xstrdup(SH_DEFAULT_PATH);
                v->attrs |= V_EXPORT;
        }
        /* $BASH: path of this shell, exported (used by ebuilds) */
        {
                char exe[PATH_MAX];
                ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
                var* nonnull v = var_create(sh->globals, "BASH");
                if (n > 0) {
                        exe[n] = 0;
                        v->value = xstrdup(exe);
                } else {
                        v->value = xstrdup("evil");
                }
        }
        /* bash compatibility identity: many scripts gate on these */
        {
                var* nonnull v = var_create(sh->globals, "BASH_VERSION");
                v->value = xstrdup("5.3.0(1)-evilshell");
                v = var_create(sh->globals, "BASH_VERSINFO");
                v->attrs |= V_ARRAY | V_READONLY;
                var_array_set(v, 0, "5");
                var_array_set(v, 1, "3");
                var_array_set(v, 2, "0");
                var_array_set(v, 3, "1");
                var_array_set(v, 4, "evilshell");
                var_array_set(v, 5, "x86_64-pc-linux-gnu");
        }
        /* BASH_COMMAND: dynamic var, rendered lazily on read */
        {
                var* nonnull v = var_create(sh->globals, "BASH_COMMAND");
                v->value = xstrdup("");
        }
        /* BASH_ALIASES: special associative view of the alias table */
        sh_alias_sync(sh);
}

char* nonnull sh_command_to_text(const command* nullable c)
{
        return command_to_text(c);
}
