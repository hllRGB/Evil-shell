// vim: set sw=8 ts=8 et:
#include "parser.h"

#include "brace.h"
#include "cond.h"
#include "param.h"

/* ================= lexer ================= */

/* ================= parser ================= */

/* extra tokens a construct accepts while finishing (the keywords it
 * terminates on are expressed through term_mask instead) */

/* keywords the grammar accepts at the start of a command; the rest stay
 * plain WORDs until their construct opts in */
#define TOK_CMD_START                                                       \
        (TOK_IF | TOK_WHILE | TOK_UNTIL | TOK_FOR | TOK_SELECT | TOK_CASE | \
         TOK_LBRACE | TOK_COND_START | TOK_TIME | TOK_BANG | TOK_FUNCTION | \
         TOK_COPROC)

/* positions that only ever hold a word: no keyword is classified there
 * (name, case subject/pattern, heredoc-free redirect target, ...) */
#define TOK_WORD_POS TOK_DEFAULT

static const char* nonnull lx_text(lexer* nonnull lx);

static NORETURN void perror_tok(parser* nonnull p, const token* nonnull t,
                                const char* nonnull fmt, ...) PRINTF_FMT(3, 4);

/* nesting budget (P6): every parse_xxx/lexer entry takes one level when it is
 * entered and gives it back on every return (the cleanup attribute runs on
 * normal returns; longjmp unwinds are repaired by the catch sites). */
typedef struct nest_guard {
        parser* nullable p;
} nest_guard;

static void nest_guard_done(nest_guard* nonnull g)
{
        if (g->p)
                g->p->depth--;
}

static nest_guard nest_guard_enter(parser* nullable p)
{
        if (!p)
                return (nest_guard){NULL};
        if (p->depth >= p->nest_max) {
                p->err.kind = PERR_NESTING;
                perror_tok(p, &p->tok, "maximum nesting level (%d) exceeded", p->nest_max);
        }
        p->depth++;
        return (nest_guard){p};
}

#define NEST_SCOPE(p) \
        __attribute__((cleanup(nest_guard_done))) nest_guard nest_guard_ = nest_guard_enter(p)

/* buffer identities for cached scope ranges: a new id whenever the parser
 * starts on a fresh buffer or alias_splice rewrites one */
static unsigned next_input_id;
static unsigned input_new_id(void)
{
        return ++next_input_id;
}

#if EVIL_ENABLE_DEBUG
/* §8.1 range cache diagnostics (EVIL_DEBUG_SUB) */
static unsigned long sub_scope_kept_n; /* ranges kept across a failed rollback */
static unsigned long sub_scope_hit_n;  /* rescan/refill hits on a cached range */
#endif

/* a speculative-parse checkpoint: rollback the arena, the AST table and
 * (optionally) the scope table (design-intent §8.1; execution-plan §2.5) */
typedef struct parse_checkpoint {
        arena_checkpoint arena;
        size_t subs_n;
        size_t scopes_n;
} parse_checkpoint;

static parse_checkpoint st_checkpoint(parser* nonnull p)
{
        return (parse_checkpoint){
            .arena = arena_save(p->a),
            .subs_n = p->subs ? p->subs->n : 0,
            .scopes_n = p->subs ? p->subs->nscopes : 0,
        };
}

/* Is watermark W at or after the arena checkpoint CP (i.e. was W's
 * allocation discarded by arena_restore(a, CP))?  The arena's block chain is
 * monotonic between resets, so a later block is reachable from cp.blk->next;
 * within the same block, compare the top pointers. */
static int arena_at_or_after(arena_checkpoint cp, arena_checkpoint w)
{
        if (w.blk == cp.blk)
                return w.ptr >= cp.ptr;
        for (STBLOCK_T* nullable b = cp.blk->next; b; b = b->next)
                if (b == w.blk)
                        return 1;
        return 0;
}

/* keep_scopes: §8.1 "failed probe keeps ranges, drops ASTs". The scopes
 * table is heap-allocated so its entries survive arena_restore; keep only
 * ranges still inside the surviving input buffer (an arena-backed fetch may
 * have been rolled back) and clear the AST pointers of entries whose fill
 * watermark falls in the rolled-back arena. Otherwise truncate the table. */
static void st_rewind(parser* nonnull p, parse_checkpoint cp, int keep_scopes)
{
        arena_restore(p->a, cp.arena);
        sub_table* nullable st = p->subs;
        if (!st)
                return;
        if (cp.subs_n <= st->n)
                st->n = cp.subs_n;
        if (!keep_scopes) {
                if (cp.scopes_n <= st->nscopes)
                        st->nscopes = cp.scopes_n;
                return;
        }
        size_t limit = p->lx.src ? p->lx.src->len : 0;
        unsigned src_id = p->lx.src ? p->lx.src->id : 0;
        size_t out = cp.scopes_n;
        for (size_t i = cp.scopes_n; i < st->nscopes; i++) {
                const sub_scope* nonnull sc = &st->scopes[i];
                if (sc->src_id == src_id && sc->end <= limit)
                        st->scopes[out++] = *sc; /* out <= i: in-place compaction */
        }
        st->nscopes = out;
#if EVIL_ENABLE_DEBUG
        sub_scope_kept_n += out - cp.scopes_n;
#endif
        /* Precisely invalidate only ASTs allocated in the rolled-back arena:
         * a refill of an old entry (i < cp.scopes_n) after the checkpoint has
         * a watermark >= cp.arena and must be dropped too. */
        for (size_t i = 0; i < st->nscopes; i++) {
                sub_scope* nonnull sc = &st->scopes[i];
                if (sc->ast && arena_at_or_after(cp.arena, sc->ast_at))
                        sc->ast = NULL;
        }
}

static const char* nullable word_assignment_eq_n(const char* nonnull s, size_t n);

static word* nonnull compile_word(parser* nonnull p, const char* nonnull text, size_t len, int flags);

static size_t sub_table_mark(parser* nonnull p);

static void sub_table_rewind(parser* nonnull p, size_t n);

static void parser_init_common(parser* nonnull p, arena* nonnull a, int base_line, int extglob,
                               sub_table* nullable subs);

static void parser_inherit_nest(parser* nonnull p, const parser* nonnull parent);

static word* nonnull compile_word(parser* nonnull p, const char* nonnull text, size_t len, int flags);

/* scan a nested substitution starting at P's current word (defined after the
 * nested-parse core; the lexer calls it directly, no hook indirection) */
static size_t scan_word_subst(lexer* nonnull lx, size_t start, int funsub);

/* ---------- forward decls ---------- */

/* nested substitution parser results: MORE means more input may help */
enum { SUB_PARSE_MORE = -1,
       SUB_PARSE_ERROR = 0,
       SUB_PARSE_OK = 1 };

static int parse_sub_ast(parser* nonnull p, const char* nonnull text, size_t len, size_t inner_off,
                         size_t* nonnull close_out, int script_mode, command * nullable * nonnull ast_out);
static int parse_sub_ast_funsub(parser* nonnull p, const char* nonnull text, size_t len, size_t inner_off,
                                size_t* nonnull close_out, command * nullable * nonnull ast_out);
static int parse_sub_ast_region(parser* nonnull p, const char* nullable text, size_t text_len,
                                size_t live_start, size_t inner_off, int script_mode, int funsub,
                                size_t* nonnull close_out, command* nullable* nonnull ast_out);
static int scan_shell_subst(parser* nonnull p, const char* nonnull at, const char* nonnull end,
                            const char* nullable* nonnull after);
static int scan_dparen_end(parser* nonnull p, const char* nonnull start, const char* nonnull end,
                           const char* nullable* nonnull close_out);
static int scan_arith_core(parser* nonnull p, const char* nonnull start, const char* nonnull end,
                           int in_dq, int split_semi, const char* nullable* nonnull out);

static command* nullable parse_list(parser* nonnull p, const stopset* nullable stop);

static void parser_init_sub(parser* nonnull p, parser* nonnull parent, size_t start, int extglob);

static command* nonnull parse_and_or(parser* nonnull p);

static command* nonnull parse_pipeline(parser* nonnull p);

static command* nonnull parse_command(parser* nonnull p);

static command* nonnull parse_command_impl(parser* nonnull p);

static int is_assign_arg_builtin(const char* nonnull name)
{
        return !strcmp(name, "eval") || !strcmp(name, "let");
}

static command* nonnull parse_simple_command(parser* nonnull p);

static redirect* nonnull parse_redirect(parser* nonnull p);

static void append_braced_words(parser* nonnull p, word_list * nullable * nonnull * nonnull tailp,
                                const char* nonnull text, const sub_ref* nullable subs,
                                size_t nsubs, int wflags);

static void parse_trailing_redirects(parser* nonnull p, command* nonnull c);

/* ================= word IR compiler ================= */

static void compile_range(cwctx* nonnull c, const char* nonnull s, const char* nonnull end);

/* Characters that end an unquoted word.  Two tiers, one source list:
 * - META_CHAR_LIST: POSIX/bash metacharacters (blank, tab, newline, ; & | ( ) < >)
 *   that can never be part of an unquoted word and are themselves tokens.
 * - OTHER_STOP_LIST: quote/expansion introducers (backslash, quotes, backtick,
 *   dollar).  They ARE part of the word, but the scanner must stop on them to
 *   enter the quoting/expansion sub-scanner, so the fast byte loop treats
 *   them like stops and only pure literal bytes fall through.
 * Both tables are static const (process lifetime, no allocation); deriving
 * word_stop from the same list keeps the two from drifting when a new
 * metacharacter is added. */
#define META_CHAR_LIST \
        X(' ') X('\t') X('\n') X(';') X('&') X('|') X('(') X(')') X('<') X('>')
#define OTHER_STOP_LIST \
        X('\\') X('\'') X('"') X('`') X('$')

#define X(c) [c] = 1,
static const unsigned char meta_char[256] = {META_CHAR_LIST};
static const unsigned char word_stop[256] = {META_CHAR_LIST OTHER_STOP_LIST};
#undef X

/* reserved words, classified only when the current masks ask for them */
static const struct keyword_entry {
        const char* nonnull kw;
        token_type tok;
} keywords[] = {
    {"if", TOK_IF},
    {"then", TOK_THEN},
    {"else", TOK_ELSE},
    {"elif", TOK_ELIF},
    {"fi", TOK_FI},
    {"case", TOK_CASE},
    {"esac", TOK_ESAC},
    {"for", TOK_FOR},
    {"select", TOK_SELECT},
    {"while", TOK_WHILE},
    {"until", TOK_UNTIL},
    {"do", TOK_DO},
    {"done", TOK_DONE},
    {"in", TOK_IN},
    {"function", TOK_FUNCTION},
    {"time", TOK_TIME},
    {"coproc", TOK_COPROC},
    {"{", TOK_LBRACE},
    {"}", TOK_RBRACE},
    {"[[", TOK_COND_START},
    {"]]", TOK_COND_END},
    {"!", TOK_BANG},
};

static int is_meta(char c)
{
        return meta_char[(unsigned char)c];
}

/* did a quoted run starting at P and ending at Q actually close? Q == END
 * happens both when the closing quote is the last byte and when it is
 * missing; the opener itself must not count as the closer. */
static int quote_ended(const char* nonnull p, const char* nonnull q, const char* nonnull end, char close)
{
        return q < end || (end > p + 1 && end[-1] == close);
}

static const char* nullable token_keyword_text(token_type t)
{
        for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++)
                if (keywords[i].tok == t)
                        return keywords[i].kw;
        return NULL;
}

/* Reserved-word comparison shared by NUL-terminated and span text.
 *
 * bash lets a newline escaped by a backslash (line continuation) be removed
 * before a word is recognized, so `i\<newline>f' is still the keyword `if'
 * (bash parse.y: shell_getc / read_token_word skip the pair).  END bounds
 * TEXT so a token slice that is not NUL-terminated never reads past its
 * bytes; the NUL-terminated wrapper passes strlen(text).
 *
 * Resources: pure reader over caller-owned bytes, no allocation. */
static int keyword_span_matches(const char* nonnull text, size_t len, const char* nonnull kw)
{
        const char* nonnull end = text + len;
        while (text < end && *kw) {
                if (*text == '\\' && text + 1 < end && text[1] == '\n') {
                        text += 2;
                        continue;
                }
                if (*text != *kw)
                        return 0;
                text++;
                kw++;
        }
        while (text + 1 < end && text[0] == '\\' && text[1] == '\n')
                text += 2;
        return text == end && *kw == 0;
}

static int keyword_matches(const char* nonnull text, const char* nonnull kw)
{
        return keyword_span_matches(text, strlen(text), kw);
}

/* keyword for TEXT, or TOK_NONE. ACCEPT gates which keywords are live; the
 * first byte picks the candidates so the common word costs one switch. */
static token_type keyword_classify(const char* nonnull text, token_mask accept)
{
        if (text[0] == '\\') {
                /* line continuation first: every keyword is a candidate */
                for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++) {
                        token_type kt = keywords[i].tok;
                        if ((accept & (token_mask)kt) && keyword_matches(text, keywords[i].kw))
                                return kt;
                }
                return TOK_NONE;
        }
        switch (text[0]) {
        case 'i':
                if ((accept & TOK_IF) && keyword_matches(text, "if"))
                        return TOK_IF;
                if ((accept & TOK_IN) && keyword_matches(text, "in"))
                        return TOK_IN;
                break;
        case 't':
                if ((accept & TOK_THEN) && keyword_matches(text, "then"))
                        return TOK_THEN;
                if ((accept & TOK_TIME) && keyword_matches(text, "time"))
                        return TOK_TIME;
                break;
        case 'e':
                if ((accept & TOK_ELSE) && keyword_matches(text, "else"))
                        return TOK_ELSE;
                if ((accept & TOK_ELIF) && keyword_matches(text, "elif"))
                        return TOK_ELIF;
                if ((accept & TOK_ESAC) && keyword_matches(text, "esac"))
                        return TOK_ESAC;
                break;
        case 'f':
                if ((accept & TOK_FI) && keyword_matches(text, "fi"))
                        return TOK_FI;
                if ((accept & TOK_FOR) && keyword_matches(text, "for"))
                        return TOK_FOR;
                if ((accept & TOK_FUNCTION) && keyword_matches(text, "function"))
                        return TOK_FUNCTION;
                break;
        case 'c':
                if ((accept & TOK_CASE) && keyword_matches(text, "case"))
                        return TOK_CASE;
                if ((accept & TOK_COPROC) && keyword_matches(text, "coproc"))
                        return TOK_COPROC;
                break;
        case 'w':
                if ((accept & TOK_WHILE) && keyword_matches(text, "while"))
                        return TOK_WHILE;
                break;
        case 'u':
                if ((accept & TOK_UNTIL) && keyword_matches(text, "until"))
                        return TOK_UNTIL;
                break;
        case 'd':
                if ((accept & TOK_DO) && keyword_matches(text, "do"))
                        return TOK_DO;
                if ((accept & TOK_DONE) && keyword_matches(text, "done"))
                        return TOK_DONE;
                break;
        case 's':
                if ((accept & TOK_SELECT) && keyword_matches(text, "select"))
                        return TOK_SELECT;
                break;
        case '{':
                if ((accept & TOK_LBRACE) && keyword_matches(text, "{"))
                        return TOK_LBRACE;
                break;
        case '}':
                if ((accept & TOK_RBRACE) && keyword_matches(text, "}"))
                        return TOK_RBRACE;
                break;
        case '[':
                if ((accept & TOK_COND_START) && keyword_matches(text, "[["))
                        return TOK_COND_START;
                break;
        case ']':
                if ((accept & TOK_COND_END) && keyword_matches(text, "]]"))
                        return TOK_COND_END;
                break;
        case '!':
                if ((accept & TOK_BANG) && keyword_matches(text, "!"))
                        return TOK_BANG;
                break;
        }
        return TOK_NONE;
}

/* Is T a position where a new command may begin?
 *
 * bash derives two related predicates from the previous token:
 * - assignment prefix: POSIX 2.9.1 recognizes `name=value' as an
 *   assignment word only in command-name position; evil also has to know
 *   this before tokenizing `a[1 + 2]=x' because the subscript may contain
 *   blanks (scan_word_end), hence the narrow set (ALIAS_CTX = 0).
 * - alias lookup: bash reserved_word_acceptable() (parse.y) lets an alias
 *   expand only in command position, which additionally includes tokens
 *   that end a construct or open a reserved-word body (then/do/else/...,
 *   RPAREN, RBRACE, BANG, TIME, ...); that is ALIAS_CTX = 1.
 * The common group is the word separators/operators; the extra group is
 * only accepted in the wider alias context. */
static int cmd_start_after(token_type t, int alias_ctx)
{
        switch (t) {
        case TOK_NONE:
        case TOK_NEWLINE:
        case TOK_SEMI:
        case TOK_AMP:
        case TOK_AND_AND:
        case TOK_OR_OR:
        case TOK_PIPE:
        case TOK_PIPE_AMP:
        case TOK_LPAREN:
        case TOK_LBRACE:
                return 1;
        case TOK_RPAREN:
        case TOK_RBRACE:
        case TOK_BANG:
        case TOK_TIME:
        case TOK_IF:
        case TOK_THEN:
        case TOK_ELSE:
        case TOK_ELIF:
        case TOK_WHILE:
        case TOK_UNTIL:
        case TOK_DO:
        case TOK_DONE:
        case TOK_ESAC:
        case TOK_FI:
        case TOK_COND_END:
        case TOK_COPROC:
                return alias_ctx;
        default:
                return 0;
        }
}

/* assignment-word scan context (see cmd_start_after) */
static int assign_ok_after(token_type t)
{
        return cmd_start_after(t, 0);
}

static const char* nonnull scan_word_end(lexer* nonnull lx, const char* nonnull p, const char* nonnull end)
{
        const char* nonnull wstart = p;
        /* both are fixed for the whole scan; hoisting keeps the byte loop
         * down to a table lookup per character */
        int bracket_ok = assign_ok_after(lx->last_tok);
        int extglob = lx->extglob;
        while (p < end) {
                unsigned char c = (unsigned char)*p;
                if (!word_stop[c]) {
                        if (c == '[' && bracket_ok) {
                                /* name[sub]=: the subscript may contain blanks */
                                int ident = p > wstart &&
                                            (isalpha((unsigned char)*wstart) || *wstart == '_');
                                for (const char* nonnull t = wstart; ident && t < p; t++)
                                        if (!(isalnum((unsigned char)*t) || *t == '_'))
                                                ident = 0;
                                if (ident) {
                                        const char* nonnull q = scan_skip_subscript(p + 1, end);
                                        if (q > p + 1 && q[-1] == ']' && q < end &&
                                            (q[0] == '=' || (q[0] == '+' && q + 1 < end &&
                                                             q[1] == '='))) {
                                                p = q;
                                                continue;
                                        }
                                }
                        }
                        if (extglob && (c == '?' || c == '*' || c == '+' || c == '@' || c == '!') &&
                            p + 1 < end && p[1] == '(') {
                                /* extglob pattern: no '#' comment handling inside */
                                p = scan_skip_group_ex(p + 2, end, '(', ')', 0);
                                continue;
                        }
                        p++;
                        continue;
                }
                if ((c == '<' || c == '>') && p + 1 < end && p[1] == '(') {
                        /* process substitution: let the parser find the real end */
                        size_t start = (size_t)(p - lx_text(lx));
                        size_t r = scan_word_subst(lx, start, 0);
                        if (r == SIZE_MAX)
                                return end; /* need more input: caller refills */
                        if (r > start && r <= lx->len) {
                                p = lx_text(lx) + r;
                                continue;
                        }
                        p = scan_skip_group(p + 2, end, '(', ')');
                        continue;
                }
                if (is_meta(c))
                        break;
                if (c == '\\') {
                        if (p + 1 < end && p[1] == '\n')
                                p += 2;
                        else
                                p += (p + 1 < end) ? 2 : 1;
                } else if (c == '\'') {
                        const char* nonnull q = scan_skip_sq(p, end);
                        if (!quote_ended(p, q, end, '\''))
                                lx->error = 1;
                        p = q;
                } else if (c == '"') {
                        const char* nonnull t = p + 1;
                        int closed = 0;
                        while (t < end) {
                                if (*t == '\\') {
                                        t += (t + 1 < end) ? 2 : 1;
                                        continue;
                                }
                                if (*t == '"') {
                                        t++;
                                        closed = 1;
                                        break;
                                }
                                if (*t == '`') {
                                        t = scan_skip_bt(t, end);
                                        continue;
                                }
                                if (*t == '$' && t + 1 < end) {
                                        if (t[1] == '{' && t + 2 < end &&
                                            funsub_char((unsigned char)t[2])) {
                                                size_t start = (size_t)(t - lx_text(lx));
                                                size_t r = scan_word_subst(lx, start, 1);
                                                if (r == SIZE_MAX)
                                                        return end; /* need more input */
                                                if (r > start && r <= lx->len) {
                                                        t = lx_text(lx) + r;
                                                        continue;
                                                }
                                        }
                                        if (t[1] == '(') {
                                                if (!(t + 2 < end && t[2] == '(')) {
                                                        size_t start = (size_t)(t - lx_text(lx));
                                                        size_t r = scan_word_subst(lx, start, 0);
                                                        if (r == SIZE_MAX)
                                                                return end; /* need more input */
                                                        if (r > start && r <= lx->len) {
                                                                t = lx_text(lx) + r;
                                                                continue;
                                                        }
                                                }
                                                t = scan_skip_group(t + 2, end, '(', ')');
                                                continue;
                                        }
                                        if (t[1] == '{') {
                                                int derr = 0;
                                                t = scan_dolbrace(t + 2, end, &derr);
                                                if (derr)
                                                        lx->error = 1;
                                                continue;
                                        }
                                }
                                t++;
                        }
                        if (!closed)
                                lx->error = 1;
                        p = t;
                } else if (c == '`') {
                        const char* nonnull q = scan_skip_bt(p, end);
                        if (!quote_ended(p, q, end, '`'))
                                lx->error = 1;
                        p = q;
                } else if (c == '$') {
                        if (p + 2 < end && p[1] == '{' && funsub_char((unsigned char)p[2])) {
                                size_t start = (size_t)(p - lx_text(lx));
                                size_t r = scan_word_subst(lx, start, 1);
                                if (r == SIZE_MAX)
                                        return end; /* need more input */
                                if (r > start && r <= lx->len) {
                                        p = lx_text(lx) + r;
                                        continue;
                                }
                        }
                        if (p + 1 < end && p[1] == '(' && !(p + 2 < end && p[2] == '(')) {
                                size_t start = (size_t)(p - lx_text(lx));
                                size_t r = scan_word_subst(lx, start, 0);
                                if (r == SIZE_MAX)
                                        return end; /* need more input */
                                if (r > start && r <= lx->len) {
                                        p = lx_text(lx) + r;
                                        continue;
                                }
                        }
                        if (p + 1 < end && p[1] == '{') {
                                int derr = 0;
                                p = scan_dolbrace(p + 2, end, &derr);
                                if (derr)
                                        lx->error = 1;
                                continue;
                        }
                        const char* nonnull d = scan_skip_dollar(p, end);
                        if (d == end && p + 1 < end) {
                                char k = p[1];
                                char want = k == '('    ? ')'
                                            : k == '{'  ? '}'
                                            : k == '['  ? ']'
                                            : k == '\'' ? '\''
                                            : k == '"'  ? '"'
                                                        : 0;
                                if (want && end[-1] != want)
                                        lx->error = 1;
                        }
                        p = d;
                } else {
                        p++;
                }
        }
        return p;
}

/* current slice of the shared input; re-fetch after any refill */
static const char* nonnull lx_text(lexer* nonnull lx)
{
        return lx->src->s ? lx->src->s + lx->start : "";
}

static const char* nonnull p_text(parser* nonnull p)
{
        return lx_text(&p->lx);
}

/* ask the input for more text; returns 1 if the slice grew */
static int lexer_fetch(lexer* nonnull lx)
{
        NEST_SCOPE(lx->owner);
        parse_input* nonnull pi = lx->src;
        if (!pi->fetch)
                return 0;
        size_t before = pi->len;
        if (!pi->fetch(pi, pi->ctx) || pi->len == before) {
                pi->eof = 1; /* the source itself reported the end */
                return 0;
        }
        lx->len = pi->len - lx->start;
        /* cached sub-parse entries are offset-keyed, so growth is harmless */
        return 1;
}

/* refresh a parser's slice length after a nested parse may have fetched */
static void pi_sync(parser* nonnull p)
{
        p->lx.len = p->lx.src->len - p->lx.start;
}

static void update_line(lexer* nonnull lx, size_t tok_start)
{
        if (tok_start < lx->line_pos) {
                /* the input was rewound: uncount the lines we skip back over */
                for (size_t i = tok_start; i < lx->line_pos; i++)
                        if (lx_text(lx)[i] == '\n')
                                lx->line--;
                lx->line_pos = tok_start;
                return;
        }
        for (size_t i = lx->line_pos; i < tok_start; i++)
                if (lx_text(lx)[i] == '\n')
                        lx->line++;
        lx->line_pos = tok_start;
}

static void hd_push(lexer* nonnull lx, heredoc_spec spec)
{
        if (lx->hd.n == lx->hd.cap) {
                size_t nc = lx->hd.cap ? lx->hd.cap * 2 : 4;
                /* arena: the queue dies with the parse, no explicit free */
                heredoc_spec* nonnull nv = arena_alloc(lx->a, nc * sizeof(*nv));
                if (lx->hd.n)
                        memcpy(nv, lx->hd.specs, lx->hd.n * sizeof(*nv));
                lx->hd.specs = nv;
                lx->hd.cap = nc;
        }
        lx->hd.specs[lx->hd.n++] = spec;
}

static void hd_body_push(lexer* nonnull lx, char* nonnull body)
{
        if (lx->hd.bn == lx->hd.bcap) {
                size_t nc = lx->hd.bcap ? lx->hd.bcap * 2 : 4;
                char* nonnull* nonnull nv = arena_alloc(lx->a, nc * sizeof(*nv));
                if (lx->hd.bn)
                        memcpy(nv, lx->hd.bodies, lx->hd.bn * sizeof(*nv));
                lx->hd.bodies = nv;
                lx->hd.bcap = nc;
        }
        lx->hd.bodies[lx->hd.bn++] = body;
}

static char* nonnull quote_remove(arena* nonnull a, const char* nonnull raw)
{
        strbuf b;
        sb_init(&b);
        const char* nonnull p = raw;
        while (*p) {
                if (*p == '\'') {
                        p++;
                        while (*p && *p != '\'')
                                sb_putc(&b, *p++);
                        if (*p)
                                p++;
                } else if (*p == '"') {
                        p++;
                        while (*p && *p != '"') {
                                if (*p == '\\' && p[1] && strchr("$`\"\\\n", p[1]))
                                        p++;
                                sb_putc(&b, *p++);
                        }
                        if (*p)
                                p++;
                } else if (*p == '\\') {
                        p++;
                        if (!*p)
                                break;
                        if (*p == '\n') { /* backslash-newline: line continuation */
                                p++;
                                continue;
                        }
                        sb_putc(&b, *p++);
                } else {
                        sb_putc(&b, *p++);
                }
        }
        char* nonnull r = arena_strdup(a, b.s ? b.s : "");
        sb_free(&b);
        return r;
}

typedef enum {
        HD_EXACT = 0,      /* body ended on a line that is exactly the delimiter */
        HD_COMSUB_EDGE = 1,/* ... or on a delimiter-prefix line carrying the enclosing terminator */
        HD_EOF = 2,        /* input ended before the delimiter (warning, still succeeds) */
} heredoc_stop;

/* Collect the pending heredoc bodies. The scan is linear: it ends on the
 * first line that is exactly the delimiter, or (inside $( )/${ ...; }) on a
 * line that starts with the delimiter and later carries the enclosing
 * terminator (`EOF)` / `EOF )` / `<<\)` + `))`). In the edge case the
 * delimiter is consumed and the cursor is left right after it, so the
 * enclosing parser sees the terminator itself (no ungets, no warning). */
static heredoc_stop read_heredocs(lexer* nonnull lx)
{
        heredoc_stop result = HD_EXACT;
        parser* nullable owner = lx->owner;
        char edge = owner ? (char)owner->subst_term : 0;
        while (lx->hd.n > 0) {
                heredoc_spec* nonnull sp = &lx->hd.specs[0];
                strbuf b;
                sb_init(&b);
                size_t dlen = strlen(sp->delim);
                int found = 0;
                heredoc_stop kind = HD_EOF;
                for (;;) {
                        if (lx->pos >= lx->len) {
                                if (lexer_fetch(lx))
                                        continue;
                                break; /* delimited by EOF */
                        }
                        const char* nonnull ls = lx_text(lx) + lx->pos;
                        const char* nullable le = memchr(ls, '\n', lx->len - lx->pos);
                        size_t linelen;
                        int has_nl;
                        if (le) {
                                linelen = (size_t)(le - ls);
                                has_nl = 1;
                        } else {
                                linelen = lx->len - lx->pos;
                                has_nl = 0;
                        }
                        const char* nonnull cmp = ls;
                        size_t cmplen = linelen;
                        if (sp->strip) {
                                while (cmplen && *cmp == '\t') {
                                        cmp++;
                                        cmplen--;
                                }
                        }
                        if (cmplen == dlen && memcmp(cmp, sp->delim, dlen) == 0) {
                                lx->pos += linelen + (has_nl ? 1 : 0);
                                found = 1;
                                kind = HD_EXACT;
                                break;
                        }
                        if (edge && cmplen > dlen && memcmp(cmp, sp->delim, dlen) == 0 &&
                            memchr(cmp + dlen, edge, cmplen - dlen) != NULL) {
                                /* bash backwards-compat rule: the delimiter is
                                 * consumed, the rest of the line (starting with the
                                 * terminator or blanks before it) stays for the lexer */
                                lx->pos += (size_t)(cmp - ls) + dlen;
                                found = 1;
                                kind = HD_COMSUB_EDGE;
                                break;
                        }
                        /* the body is the line with <<- leading tabs
                         * stripped: same span as the delimiter check */
                        sb_putn(&b, cmp, cmplen);
                        if (has_nl)
                                sb_putc(&b, '\n');
                        else if (cmplen)
                                sb_putc(&b, '\n'); /* bash ends a partial body with \n */
                        lx->pos += linelen + (has_nl ? 1 : 0);
                        if (!has_nl)
                                break;
                }
                if (!found) {
                        kind = HD_EOF;
                        /* bash warns but keeps the partial body. Count the
                         * EOF line locally: update_line() would rewind here */
                        if (owner) {
                                owner->need_more = 1; /* heredoc hit end of input */
                                if (!owner->no_error_output) {
                                        int eof_line = lx->line;
                                        for (size_t i = lx->line_pos; i < lx->pos; i++)
                                                if (lx_text(lx)[i] == '\n')
                                                        eof_line++;
                                        warnx_at_(eof_line,
                                                  "warning: here-document at line %d delimited by "
                                                  "end-of-file (wanted `%s')",
                                                  sp->line, sp->delim);
                                }
                        }
                }
                if (kind == HD_EOF)
                        result = HD_EOF;
                else if (kind == HD_COMSUB_EDGE && result != HD_EOF)
                        result = HD_COMSUB_EDGE;
                char* nonnull body = arena_strdup(lx->a, b.s ? b.s : "");
                sb_free(&b);
                hd_body_push(lx, body);
                memmove(lx->hd.specs, lx->hd.specs + 1, (lx->hd.n - 1) * sizeof(*lx->hd.specs));
                lx->hd.n--;
        }
        return result;
}

static char* nullable lexer_pop_heredoc(lexer* nonnull lx)
{
        NEST_SCOPE(lx->owner);
        if (lx->hd.taken >= lx->hd.bn)
                return NULL;
        return lx->hd.bodies[lx->hd.taken++];
}

static token make_token(lexer* nonnull lx, token_type t, size_t start, size_t end)
{
        update_line(lx, start);
        token tok = {
            .type = t,
            .text = NULL,
            .start = start,
            .end = end,
            .line = lx->line,
            .quoted = 0,
        };
        return tok;
}

static token lexer_next_impl(lexer* nonnull lx, token_mask lexer_mask, token_mask term_mask)
{
        NEST_SCOPE(lx->owner);
        token_mask accept = lexer_mask | term_mask;
        /* nothing was read yet: fetch before giving up */
        if (!lx->src->s) {
                (void)lexer_fetch(lx);
                if (!lx->src->s)
                        return make_token(lx, TOK_EOF, 0, 0);
        }
        for (;;) {
                /* skip blanks, line continuations, comments (no refill
                 * below: the slice pointer stays valid) */
                const char* nonnull text = lx_text(lx);
                for (;;) {
                        while (lx->pos < lx->len &&
                               (text[lx->pos] == ' ' || text[lx->pos] == '\t'))
                                lx->pos++;
                        if (lx->pos + 1 < lx->len && text[lx->pos] == '\\' &&
                            text[lx->pos + 1] == '\n') {
                                lx->pos += 2;
                                continue;
                        }
                        if (!lx->no_comment && lx->pos < lx->len && text[lx->pos] == '#') {
                                while (lx->pos < lx->len && text[lx->pos] != '\n')
                                        lx->pos++;
                                continue;
                        }
                        break;
                }

                if (lx->pos >= lx->len) {
                        if (lexer_fetch(lx))
                                continue;
                        if (lx->hd.n)
                                read_heredocs(lx);
                        return make_token(lx, TOK_EOF, lx->pos, lx->pos);
                }

                size_t start = lx->pos;
                char c = text[lx->pos];

                if (lx->funsub_mode && c == '}') {
                        /* the closing brace of \${ command; } */
                        if (lexer_mask & TOK_RBRACE) {
                                lx->pos++;
                                return make_token(lx, TOK_RBRACE, start, lx->pos);
                        }
                        if (term_mask & TOK_RBRACE)
                                return make_token(lx, TOK_EOF, start, start + 1);
                        /* otherwise it is an ordinary word character */
                }

                if (c == '\n') {
                        lx->pos++;
                        if (lx->hd.n)
                                read_heredocs(lx);
                        return make_token(lx, TOK_NEWLINE, start, lx->pos);
                }

                /* IO number: digits directly before < or >, within INT_MAX */
                if (c >= '0' && c <= '9' && (lexer_mask & TOK_IO_NUMBER)) {
                        size_t q = lx->pos;
                        uintmax_t fdv = 0;
                        int overflow = 0;
                        while (q < lx->len && text[q] >= '0' && text[q] <= '9') {
                                unsigned d = (unsigned)(text[q] - '0');
                                if (fdv > ((uintmax_t)INT_MAX - d) / 10)
                                        overflow = 1;
                                else
                                        fdv = fdv * 10 + d;
                                q++;
                        }
                        if (!overflow && q < lx->len && (text[q] == '<' || text[q] == '>')) {
                                token tok = make_token(lx, TOK_IO_NUMBER, start, q);
                                tok.text = arena_strndup(lx->a, text + start, q - start);
                                lx->pos = q;
                                return tok;
                        }
                }

                /* operators, longest first (but `<(`, `>(` are process substitution words) */
                int procsub = (c == '<' || c == '>') && lx->pos + 1 < lx->len && text[lx->pos + 1] == '(';
                static const struct {
                        const char* nonnull op;
                        token_type t;
                } ops[] = {
                    {"&>>", TOK_AMP_DGREAT},
                    {"&>", TOK_AMP_GREAT},
                    {"&&", TOK_AND_AND},
                    {"&", TOK_AMP},
                    {"|&", TOK_PIPE_AMP},
                    {"||", TOK_OR_OR},
                    {"|", TOK_PIPE},
                    {";;&", TOK_DSEMI_AND},
                    {";;", TOK_DSEMI},
                    {";&", TOK_SEMI_AND},
                    {";", TOK_SEMI},
                    {"<<<", TOK_TLESS},
                    {"<<-", TOK_DLESSDASH},
                    {"<<", TOK_DLESS},
                    {"<&", TOK_LESSAND},
                    {"<>", TOK_LESSGREAT},
                    {"<", TOK_LESS},
                    {">>", TOK_DGREAT},
                    {">&", TOK_GREATAND},
                    {">|", TOK_CLOBBER},
                    {">", TOK_GREAT},
                    {"(", TOK_LPAREN},
                    {")", TOK_RPAREN},
                };
                /* first-char index into ops[]; entries per char are contiguous */
                static size_t op_lo[256], op_cnt[256];
                static int op_indexed;
                if (!op_indexed) {
                        for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
                                unsigned char f = (unsigned char)ops[i].op[0];
                                if (!op_cnt[f])
                                        op_lo[f] = i;
                                op_cnt[f]++;
                        }
                        op_indexed = 1;
                }
                int matched = 0;
                token_type tt = TOK_NONE;
                size_t oplen = 0;
                unsigned char oc = (unsigned char)c;
                /* the longest operator is recognized regardless of the masks;
                 * accepted ones are consumed, anything the caller does not
                 * accept becomes a boundary token: EOF over its span, unconsumed
                 * (the caller re-reads it with its own masks) */
                if (!procsub)
                        for (size_t i = op_lo[oc]; i < op_lo[oc] + op_cnt[oc]; i++) {
                                size_t n = strlen(ops[i].op);
                                if (lx->pos + n > lx->len)
                                        continue;
                                if (memcmp(text + lx->pos, ops[i].op, n) != 0)
                                        continue;
                                tt = ops[i].t;
                                oplen = n;
                                matched = 1;
                                break;
                        }
                if (matched) {
                        if ((lexer_mask & (token_mask)tt) == 0u)
                                return make_token(lx, TOK_EOF, start, start + oplen);
                        lx->pos += oplen;
                        if (tt == TOK_DLESS || tt == TOK_DLESSDASH) {
                                lx->hd.expect = 1;
                                lx->hd.strip = (tt == TOK_DLESSDASH);
                        }
                        return make_token(lx, tt, start, lx->pos);
                }

                /* word: rescan from the start if a refill extended the buffer */
                const char* nonnull wp = text + lx->pos;
                const char* nonnull we;
                parser* nullable owner = lx->owner;
                /* refs of an aborted scan attempt are overwritten in place;
                 * earlier tokens point before ref_base and stay intact */
                size_t ref_base = owner ? owner->sub_npending : 0;
                for (;;) {
                        if (owner)
                                owner->sub_npending = ref_base;
                        we = scan_word_end(lx, wp, lx_text(lx) + lx->len);
                        if ((size_t)(we - wp) + lx->pos < lx->len)
                                break;
                        if (!lexer_fetch(lx))
                                break;
                        lx->error = 0;
                        wp = lx_text(lx) + lx->pos;
                }
                size_t wlen = (size_t)(we - wp);
                if (lx->error) {
                        lx->error = 0;
                        lx->pos = start + wlen;
                        return make_token(lx, TOK_LEX_ERROR, start, start + wlen);
                }
                if (wlen == 0) {
                        /* operators and boundaries were reported above; a zero
                         * length scan can only be a stray byte: consume it so the
                         * lexer always makes progress */
                        lx->pos++;
                        continue;
                }
                token tok = make_token(lx, TOK_WORD, start, start + wlen);
                tok.text = arena_strndup(lx->a, wp, wlen);
                if (owner && owner->sub_npending > ref_base) {
                        tok.subs = owner->sub_pending + ref_base;
                        tok.nsubs = owner->sub_npending - ref_base;
                }
                for (size_t i = 0; i < wlen; i++) {
                        char q = wp[i];
                        if (q == '\'' || q == '"') {
                                tok.quoted = 1;
                                break;
                        }
                        if (q == '\\') {
                                if (i + 1 < wlen && wp[i + 1] == '\n') {
                                        i++;
                                        continue;
                                }
                                tok.quoted = 1;
                                break;
                        }
                }
                lx->pos = start + wlen;
                if (lx->hd.expect) {
                        heredoc_spec sp = {
                            .delim = quote_remove(lx->a, tok.text),
                            .quoted = tok.quoted,
                            .strip = lx->hd.strip,
                            .line = tok.line,
                            .body = NULL,
                        };
                        hd_push(lx, sp);
                        lx->hd.expect = 0;
                        lx->hd.strip = 0;
                        return tok; /* a heredoc delimiter is never a keyword */
                }
                if (lx->alias_check) {
                        /* posix: reserved words win over aliases */
                        parser* nullable o = lx->owner;
                        int kw_first = o && o->posix && !tok.quoted &&
                                       keyword_classify(tok.text, TOK_KEYWORDS) != TOK_NONE;
                        if (!kw_first &&
                            lx->alias_check(lx->owner, start, start + wlen, tok.quoted))
                                continue; /* input rewritten: restart at the same spot */
                }
                if (!tok.quoted && (accept & TOK_KEYWORDS)) {
                        token_type kt = keyword_classify(tok.text, accept);
                        if (kt != TOK_NONE) {
                                if ((term_mask & (token_mask)kt) &&
                                    (lexer_mask & (token_mask)kt) == 0 &&
                                    (term_mask & TOK_EOF)) {
                                        lx->pos = start; /* terminator is not consumed */
                                        return make_token(lx, TOK_EOF, start, start + wlen);
                                }
                                return make_token(lx, kt, start, start + wlen);
                        }
                }
                return tok;
        }
}

static token lexer_next(lexer* nonnull lx, token_mask lexer_mask, token_mask term_mask)
{
        NEST_SCOPE(lx->owner);
        token t = lexer_next_impl(lx, lexer_mask, term_mask);
        lx->last_tok = t.type;
        return t;
}

static void next_token(parser* nonnull p)
{
        if (p->have_peek) {
                p->tok = p->peeked;
                p->have_peek = 0;
        } else {
                p->tok = lexer_next(&p->lx, p->lexer_mask, p->term_mask);
        }
        if (!(p->tok.type == TOK_WORD || (p->tok.type & TOK_KEYWORDS))) {
                /* the flags only carry over to an immediately following word */
                p->al.next = 0;
                p->al.after_redir = 0;
                p->al.after_assign = 0;
        }
}

/* re-read the current token under the current masks and flags */
static void parser_relex(parser* nonnull p)
{
        p->have_peek = 0;
        p->lx.pos = p->tok.start;
        next_token(p);
}

static token peek_token(parser* nonnull p)
{
        if (!p->have_peek) {
                p->peeked = lexer_next(&p->lx, p->lexer_mask, p->term_mask);
                p->have_peek = 1;
        }
        return p->peeked;
}

/* ---------------- alias expansion ---------------- */

/* bash's reserved_word_acceptable: may a word here be an alias?
 * (wider command-position set; see cmd_start_after) */
static int alias_ok_after(token_type t)
{
        return cmd_start_after(t, 1);
}

/* the token text without line continuations */
static char* nonnull alias_name_dup(parser* nonnull p, size_t s, size_t e)
{
        strbuf b;
        sb_init(&b);
        for (size_t i = s; i < e; i++) {
                if (p_text(p)[i] == '\\' && i + 1 < e && p_text(p)[i + 1] == '\n') {
                        i++;
                        continue;
                }
                sb_putc(&b, p_text(p)[i]);
        }
        return sb_finish(&b);
}

static int alias_active(parser* nonnull p, const char* nonnull name)
{
        for (size_t i = 0; i < p->al.n; i++)
                if (!strcmp(p->al.stack[i].name, name))
                        return 1;
        return 0;
}

static void alias_push(parser* nonnull p, char* nonnull name, size_t end, int expand_next)
{
        if (p->al.n == p->al.cap) {
                size_t nc = p->al.cap ? p->al.cap * 2 : 8;
                alias_exp* nonnull nv = arena_alloc(p->a, nc * sizeof(*nv));
                if (p->al.n)
                        memcpy(nv, p->al.stack, p->al.n * sizeof(*nv));
                p->al.stack = nv;
                p->al.cap = nc;
        }
        p->al.stack[p->al.n++] = (alias_exp){name, end, expand_next};
}

/* map an offset in the spliced buffer back to the caller's input */
static size_t alias_original_offset(parser* nonnull p, size_t flat)
{
        ptrdiff_t delta = 0;
        for (size_t i = 0; i < p->al.edit_n; i++) {
                alias_edit* nonnull ed = &p->al.edits[i];
                if (flat <= ed->flat_start)
                        break; /* at the start: the span is not entered yet */
                if (flat < ed->flat_end)
                        return ed->orig_end;
                delta += (ptrdiff_t)(ed->flat_end - ed->flat_start) -
                         (ptrdiff_t)(ed->orig_end - ed->orig_start);
        }
        return (size_t)((ptrdiff_t)flat - delta);
}

static void alias_edit_note(parser* nonnull p, size_t start, size_t end, size_t vlen)
{
        for (size_t i = 0; i < p->al.edit_n; i++) {
                alias_edit* nonnull ed = &p->al.edits[i];
                if (start >= ed->flat_start && start < ed->flat_end) {
                        /* nested expansion stays part of the outer span */
                        ed->flat_end = (size_t)((ptrdiff_t)ed->flat_end +
                                                ((ptrdiff_t)vlen - (ptrdiff_t)(end - start)));
                        return;
                }
        }
        size_t os = alias_original_offset(p, start);
        size_t oe = alias_original_offset(p, end);
        if (p->al.edit_n == p->al.edit_cap) {
                size_t nc = p->al.edit_cap ? p->al.edit_cap * 2 : 8;
                alias_edit* nonnull nv = arena_alloc(p->a, nc * sizeof(*nv));
                if (p->al.edit_n)
                        memcpy(nv, p->al.edits, p->al.edit_n * sizeof(*nv));
                p->al.edits = nv;
                p->al.edit_cap = nc;
        }
        p->al.edits[p->al.edit_n++] = (alias_edit){start, start + vlen, os, oe};
}

static void alias_splice(parser* nonnull p, size_t start, size_t end, const char* nonnull val,
                         size_t vlen, const char* nonnull name)
{
        alias_edit_note(p, start, end, vlen);
        size_t delta = vlen - (end - start);
        size_t nlen = p->lx.len + delta;
        char* nonnull buf = arena_alloc(p->a, nlen + 1);
        memcpy(buf, p_text(p), start);
        memcpy(buf + start, val, vlen);
        memcpy(buf + start + vlen, p_text(p) + end, p->lx.len - end);
        buf[nlen] = 0;
        p->local_src.s = buf;
        p->local_src.len = nlen;
        p->local_src.cap = nlen;
        p->local_src.a = p->a;
        p->local_src.id = input_new_id();
        p->local_src.eof = p->lx.src->eof;
        /* keep the reader hooked: an inserted compound command may only be
         * finished by input units after the alias text (`for ... do` here,
         * body and `done` on later lines). The fetch appends to whichever
         * buffer it is handed, so it grows this copy; the caller's offset
         * bookkeeping maps back through the edit list. Speculative scans
         * disable fetch on the source first, so the copy inherits NULL. */
        p->local_src.fetch = p->lx.src->fetch;
        p->local_src.ctx = p->lx.src->ctx;
        p->lx.src = &p->local_src;
        p->lx.start = 0;
        p->lx.len = nlen;
        p->lx.pos = start;
        p->lx.line_pos = start;
        for (size_t i = 0; i < p->al.n; i++)
                if (p->al.stack[i].end >= start)
                        p->al.stack[i].end += delta;
        int expand_next =
            vlen > 0 && (val[vlen - 1] == ' ' || val[vlen - 1] == '\t');
        alias_push(p, arena_strdup(p->a, name), start + vlen, expand_next);
        /* the first word of the replacement inherits the alias position, so
         * it may itself be an alias (recursive expansion) */
        if (vlen)
                p->al.next = 1;
}

/* called by the lexer after it scans a word; 1 = input rewritten */
static int alias_try(parser* nonnull p, size_t start, size_t end, int quoted)
{
        while (p->al.n && p->al.stack[p->al.n - 1].end <= start) {
                alias_exp* nonnull ae = &p->al.stack[--p->al.n];
                if (ae->expand_next)
                        p->al.next = 1;
        }
        if (!p->al.enabled || !p->al.lookup)
                return 0;
        /* bash: command_token_position() && !PST_CASEPAT. A quoted word
         * never runs alias_expand_token, so PST_ALEXPNEXT survives it. */
        int cmdpos = !p->al.casepat &&
                     (p->al.after_assign || p->al.after_redir ||
                      alias_ok_after(p->lx.last_tok));
        int assign_pos =
            start < end && cmdpos && word_assignment_eq_n(p_text(p) + start, end - start);
        if (quoted || start >= end) {
                p->al.after_redir = 0;
                p->al.after_assign = assign_pos;
                return 0;
        }
        int eligible = p->al.next || cmdpos;
        p->al.next = 0;
        p->al.after_redir = 0;
        p->al.after_assign = assign_pos;
        if (!eligible)
                return 0;
        char* nonnull name = alias_name_dup(p, start, end);
        int expanded = 0;
        if (!alias_active(p, name)) {
                const char* nullable val = p->al.lookup(name);
                if (val) {
                        alias_splice(p, start, end, val, strlen(val), name);
                        expanded = 1;
                }
        }
        free(name);
        return expanded;
}

/* The setjmp lives in this frame: objects local to the caller stay defined
 * after a longjmp (C11 7.13.2.1p3). */
static word* nullable compile_heredoc_word(parser* nonnull hp, const char* nonnull body, size_t blen)
{
        if (setjmp(hp->jb) == 0)
                return compile_word(hp, body, blen, WCF_HEREDOC);
        return NULL;
}

/* Heredoc bodies are known at parse time: compile them with heredoc
 * semantics. On a syntax error keep the raw body for the runtime path
 * (bash reports it at run time and continues). */
static word* nullable compile_heredoc_body(parser* nonnull p, const char* nonnull body, char* nullable* nonnull errmsg)
{
        arena_checkpoint cp = arena_save(p->a);
        size_t table_n = sub_table_mark(p);
        size_t blen = strlen(body);
        /* a fresh parser for the body: it is one WORD, not tokenized as code */
        parser hp;
        parser_init_common(&hp, p->a, 1, p->lx.extglob, p->subs);
        parser_inherit_nest(&hp, p);
        hp.local_src = (parse_input){.s = (char*)body, .len = blen, .cap = blen, .a = p->a,
                                     .id = input_new_id(), .eof = 1};
        hp.lx.src = &hp.local_src;
        hp.lx.start = 0;
        hp.lx.len = blen;
        hp.braceexpand = 0;
        hp.shell_braceexpand = p->shell_braceexpand;
        /* aliases inside $( ) in the body expand with the caller's state */
        hp.al.enabled = p->al.enabled;
        hp.al.lookup = p->al.lookup;
        hp.lx.alias_check = p->lx.alias_check;
        hp.no_error_output = 1; /* errors surface through *errmsg */
        hp.tok = (token){.type = TOK_WORD,
                         .text = (char*)body,
                         .start = 0,
                         .end = blen,
                         .line = 1,
                         .quoted = 0};
        *errmsg = NULL;
        word* nullable w = compile_heredoc_word(&hp, body, hp.lx.len);
        sub_table_rewind(p, table_n);
        if (!w) {
                arena_restore(p->a, cp);
                *errmsg = arena_strdup(p->a, hp.err.msg[0] ? hp.err.msg : "bad substitution");
        }
        return w;
}

static void resolve_heredocs(parser* nonnull p)
{
        int had = p->hdq_len != 0;
        while (p->hdq_len) {
                char* nullable body = lexer_pop_heredoc(&p->lx);
                if (!body)
                        body = "";
                p->hdq[0]->hdoc_body = body;
                if (p->hdq[0]->hdoc_expand) {
                        char* nullable em = NULL;
                        p->hdq[0]->hdoc_ir = compile_heredoc_body(p, body, &em);
                        p->hdq[0]->hdoc_err = em;
                }
                memmove(p->hdq, p->hdq + 1, (p->hdq_len - 1) * sizeof(*p->hdq));
                p->hdq_len--;
        }
        if (had)
                p->read_ahead = p->lx.pos; /* bodies were read past the newline */
}

static void advance(parser* nonnull p)
{
        if (p->tok.type == TOK_NEWLINE)
                resolve_heredocs(p);
        next_token(p);
}

static void skip_newlines(parser* nonnull p)
{
        while (p->tok.type == TOK_NEWLINE)
                advance(p);
}

/* compare a raw word with a keyword, ignoring line continuations
 * (backslash-newline is removed before tokenization in bash) */
static int word_is(const char* nonnull text, const char* nonnull s)
{
        const char* nonnull p = text;
        while (*s) {
                while (*p == '\\' && p[1] == '\n')
                        p += 2;
                if (*p != *s)
                        return 0;
                p++;
                s++;
        }
        while (*p == '\\' && p[1] == '\n')
                p += 2;
        return *p == 0;
}

/* does the N-byte span contain C? (the text is NUL-terminated at N, but a
 * bounded scan beats a strchr call for short words) */
static int span_has(const char* nonnull s, size_t n, char c)
{
        for (size_t i = 0; i < n; i++)
                if (s[i] == c)
                        return 1;
        return 0;
}

static int is_word(const token* nonnull t, const char* nonnull s)
{
        return t->type == TOK_WORD && word_is(t->text, s);
}

static const char* nonnull tok_name(const token* nonnull t)
{
        /* rotating buffers: several names can be live in one message */
        static char bufs[4][512];
        static unsigned next;
        char* nonnull buf = bufs[next++ % 4];
        switch (t->type) {
        case TOK_LEX_ERROR:
                return "end of file";
        case TOK_NONE:
                return "none";
        case TOK_EOF:
                return "end of file";
        case TOK_NEWLINE:
                return "newline";
        case TOK_WORD:
                snprintf(buf, sizeof(bufs[0]), "`%s'", t->text);
                return buf;
        case TOK_IO_NUMBER:
                snprintf(buf, sizeof(bufs[0]), "`%s'", t->text);
                return buf;
        case TOK_SEMI:
                return "`;'";
        case TOK_AMP:
                return "`&'";
        case TOK_AND_AND:
                return "`&&'";
        case TOK_OR_OR:
                return "`||'";
        case TOK_PIPE:
                return "`|'";
        case TOK_PIPE_AMP:
                return "`|&'";
        case TOK_LPAREN:
                return "`('";
        case TOK_RPAREN:
                return "`)'";
        case TOK_LESS:
                return "`<'";
        case TOK_GREAT:
                return "`>'";
        case TOK_DLESS:
                return "`<<'";
        case TOK_DGREAT:
                return "`>>'";
        case TOK_LESSAND:
                return "`<&'";
        case TOK_GREATAND:
                return "`>&'";
        case TOK_LESSGREAT:
                return "`<>'";
        case TOK_DLESSDASH:
                return "`<<-'";
        case TOK_TLESS:
                return "`<<<'";
        case TOK_CLOBBER:
                return "`>|'";
        case TOK_AMP_GREAT:
                return "`&>'";
        case TOK_AMP_DGREAT:
                return "`&>>'";
        case TOK_DSEMI:
                return "`;;'";
        case TOK_SEMI_AND:
                return "`;&'";
        case TOK_DSEMI_AND:
                return "`;;&'";
        default:
                break;
        }
        const char* nullable kw = token_keyword_text(t->type);
        if (kw) {
                snprintf(buf, sizeof(bufs[0]), "`%s'", kw);
                return buf;
        }
        return "token";
}

int parser_needs_more(const parser* nonnull p)
{
        /* P7: fetch decides whether more input is possible (eof==0); the
         * parser only notes that it stopped at the end of available input */
        return p->need_more && p->lx.src && !p->lx.src->eof;
}

static NORETURN void perror_tok(parser* nonnull p, const token* nonnull t, const char* nonnull fmt, ...)
{
        va_list ap;
        char buf[300];
        va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        parse_error* nonnull e = &p->err;
        if (e->kind == PERR_NONE)
                e->kind = PERR_SYNTAX;
        /* hitting EOF / a lex error while reading means more input could
         * complete this construct; fetch decides if any can arrive */
        if (t->type == TOK_EOF || t->type == TOK_LEX_ERROR)
                p->need_more = 1;
        e->start = t->start;
        e->end = t->end;
        e->line = t->line;
        e->column = 1;
        if (p->lx.src->s && t->start <= p->lx.len) {
                const char* nonnull in = p_text(p);
                size_t ls = t->start;
                while (ls > 0 && in[ls - 1] != '\n')
                        ls--;
                e->column = (int)(t->start - ls) + 1;
        }
        snprintf(e->msg, sizeof(e->msg), "%s", buf);
        /* show the preceding, current and following line, with a caret
         * under the error position (compiler style) */
        if (!p->no_error_output && p->lx.src->s && p->lx.len) {
                const char* nonnull in = p_text(p);
                size_t at = t->start;
                if (at > p->lx.len)
                        at = p->lx.len;
                size_t ls = at;
                while (ls > 0 && in[ls - 1] != '\n')
                        ls--;
                size_t le = at;
                while (le < p->lx.len && in[le] != '\n')
                        le++;
                if (ls > 0) {
                        size_t pe = ls - 1; /* the newline ending the prev line */
                        size_t ps = pe;
                        while (ps > 0 && in[ps - 1] != '\n')
                                ps--;
                        fwrite(in + ps, 1, pe - ps, stderr);
                        fputc('\n', stderr);
                }
                fwrite(in + ls, 1, le - ls, stderr);
                fputc('\n', stderr);
                for (size_t i = ls; i < at; i++)
                        fputc(in[i] == '\t' ? '\t' : ' ', stderr);
                fputs("^\n", stderr);
                if (le + 1 < p->lx.len) {
                        size_t ns = le + 1;
                        size_t ne = ns;
                        while (ne < p->lx.len && in[ne] != '\n')
                                ne++;
                        fwrite(in + ns, 1, ne - ns, stderr);
                        fputc('\n', stderr);
                }
        }
        longjmp(*p->jb_cur, 1);
}

static int at_stop(parser* nonnull p, const stopset* nullable s)
{
        if (p->tok.type == TOK_EOF)
                return 1;
        if (!s)
                return 0;
        return (*s & (token_mask)p->tok.type) != 0;
}

static void expect_word(parser* nonnull p, const char* nonnull w)
{
        if (!is_word(&p->tok, w))
                perror_tok(p, &p->tok, "expected `%s' but got %s", w, tok_name(&p->tok));
        advance(p);
}

/* open keywords as terminators: the lexer may report them as EOF */
static void term_open(parser* nonnull p, token_mask kws)
{
        p->term_mask |= kws;
        p->lexer_mask &= ~kws;
}

/* is the current token one of the expected terminators? (word or EOF span) */
static int term_is(parser* nonnull p, const char* nonnull w)
{
        if (p->tok.type == TOK_WORD)
                return word_is(p->tok.text, w);
        if (p->tok.type != TOK_EOF || p->tok.end <= p->tok.start)
                return 0;
        return keyword_span_matches(p_text(p) + p->tok.start, p->tok.end - p->tok.start, w);
}

/* consume the terminator and read the next token (masks already set) */
static void term_consume(parser* nonnull p)
{
        if (p->tok.type == TOK_EOF && p->tok.end > p->tok.start) {
                p->lx.pos = p->tok.end;
                next_token(p);
        } else {
                advance(p);
        }
}

/* ---------- AST constructors ---------- */

static command* nonnull new_cmd(parser* nonnull p, cmd_type t)
{
        command* nonnull c = arena_alloc(p->a, sizeof(*c));
        memset(c, 0, sizeof(*c));
        c->type = t;
        c->line = p->tok.line;
        return c;
}

static word* nonnull new_word(parser* nonnull p, const char* nonnull text)
{
        word* nonnull w = arena_alloc(p->a, sizeof(*w));
        w->text = arena_strdup(p->a, text);
        w->alt_next = NULL;
        w->parts = NULL;
        w->assign_rhs = NULL;
        w->explicit_empty = 0;
        w->no_split = 0;
        return w;
}

/* brace-expanded alternatives of one word (context decides whether
 * brace expansion applies at all) */
static word* nullable new_word_braced(parser* nonnull p, const char* nonnull text,
                                      const sub_ref* nullable subs, size_t nsubs, int wflags)
{
        size_t tlen = strlen(text);
        if (!p->braceexpand || !memchr(text, '{', tlen))
                return compile_word(p, text, tlen, wflags);
        brace_span* nullable spans = NULL;
        if (subs && nsubs) {
                spans = arena_alloc(p->a, nsubs * sizeof(*spans));
                for (size_t i = 0; i < nsubs; i++) {
                        spans[i].start = subs[i].start;
                        spans[i].end = subs[i].end;
                }
        }
        size_t n = 0;
        char* nonnull* nonnull alts =
            brace_expand_ex(p->a, text, tlen, spans, subs ? nsubs : 0, &n);
        word *nullable head = NULL, *nullable *nonnull tail = &head;
        for (size_t i = 0; i < n; i++) {
                word* nonnull w = compile_word(p, alts[i], strlen(alts[i]), wflags);
                *tail = w;
                tail = &w->alt_next;
        }
        return head;
}

/* one word, no brace expansion */
static word* nonnull new_word_ir(parser* nonnull p, const char* nonnull text, int wflags)
{
        return compile_word(p, text, strlen(text), wflags);
}

static word_list* nonnull new_word_list(parser* nonnull p, word* nonnull w)
{
        word_list* nonnull wl = arena_alloc(p->a, sizeof(*wl));
        wl->w = w;
        wl->next = NULL;
        return wl;
}

static command* nonnull new_pipeline(parser* nonnull p, command * nonnull * nonnull cmds, int n, unsigned char* nonnull amp, int negate)
{
        command* nonnull c = new_cmd(p, CMD_PIPELINE);
        c->u.pipeline.cmds = arena_alloc(p->a, (size_t)n * sizeof(*cmds));
        memcpy(c->u.pipeline.cmds, cmds, (size_t)n * sizeof(*cmds));
        c->u.pipeline.pipe_amp = arena_alloc(p->a, (size_t)n);
        memcpy(c->u.pipeline.pipe_amp, amp, (size_t)n);
        c->u.pipeline.n = n;
        c->u.pipeline.negate = negate;
        return c;
}

static command* nonnull new_andor(parser* nonnull p, command * nonnull * nonnull cmds, andor_type* nonnull ops, size_t n)
{
        command* nonnull c = new_cmd(p, CMD_ANDOR);
        c->u.andor.cmds = arena_alloc(p->a, n * sizeof(*cmds));
        memcpy(c->u.andor.cmds, cmds, n * sizeof(*cmds));
        c->u.andor.ops = arena_alloc(p->a, (n - 1) * sizeof(*ops));
        memcpy(c->u.andor.ops, ops, (n - 1) * sizeof(*ops));
        c->u.andor.n = n;
        return c;
}

static command* nonnull new_list(parser* nonnull p, command * nonnull * nonnull cmds, conn_type* nonnull conns, size_t n)
{
        command* nonnull c = new_cmd(p, CMD_LIST);
        c->u.list.cmds = arena_alloc(p->a, n * sizeof(*cmds));
        memcpy(c->u.list.cmds, cmds, n * sizeof(*cmds));
        c->u.list.conns = arena_alloc(p->a, n * sizeof(*conns));
        memcpy(c->u.list.conns, conns, n * sizeof(*conns));
        c->u.list.n = n;
        return c;
}

static command* nonnull new_negate(parser* nonnull p, command* nullable sub)
{
        command* nonnull c = new_cmd(p, CMD_NEGATE);
        c->u.negate.cmd = sub;
        return c;
}

/* ---------- redirects ---------- */

static int is_redirect_tok(token_type t)
{
        switch (t) {
        case TOK_LESS:
        case TOK_GREAT:
        case TOK_DGREAT:
        case TOK_LESSAND:
        case TOK_GREATAND:
        case TOK_LESSGREAT:
        case TOK_DLESS:
        case TOK_DLESSDASH:
        case TOK_TLESS:
        case TOK_CLOBBER:
        case TOK_AMP_GREAT:
        case TOK_AMP_DGREAT:
                return 1;
        default:
                return 0;
        }
}

static redirect* nonnull parse_redirect(parser* nonnull p)
{
        NEST_SCOPE(p);
        int fd = -1;
        if (p->tok.type == TOK_IO_NUMBER) {
                intmax_t fdv = 0;
                if (!sh_parse_int(p->tok.text, 10, 0, INT_MAX, &fdv))
                        perror_tok(p, &p->tok, "file descriptor out of range");
                fd = (int)fdv;
                advance(p);
        }
        redirect* nonnull r = arena_alloc(p->a, sizeof(*r));
        memset(r, 0, sizeof(*r));
        r->fd = fd;
        token op = p->tok;
        switch (op.type) {
        case TOK_LESS:
                r->type = REDIR_IN;
                break;
        case TOK_GREAT:
                r->type = REDIR_OUT;
                break;
        case TOK_DGREAT:
                r->type = REDIR_APPEND;
                break;
        case TOK_LESSAND:
                r->type = REDIR_DUP_IN;
                break;
        case TOK_GREATAND:
                r->type = REDIR_DUP_OUT;
                break;
        case TOK_LESSGREAT:
                r->type = REDIR_RDWR;
                break;
        case TOK_DLESS:
        case TOK_DLESSDASH:
                r->type = REDIR_HEREDOC;
                break;
        case TOK_TLESS:
                r->type = REDIR_HERESTR;
                break;
        case TOK_CLOBBER:
                r->type = REDIR_CLOBBER;
                break;
        case TOK_AMP_GREAT:
                r->type = REDIR_OUT_ERR;
                break;
        case TOK_AMP_DGREAT:
                r->type = REDIR_APPEND_ERR;
                break;
        default:
                perror_tok(p, &p->tok, "unexpected %s", tok_name(&p->tok));
        }
        token_mask save_lex = p->lexer_mask;
        token_mask save_term = p->term_mask;
        p->lexer_mask = TOK_WORD_POS & ~(token_mask)TOK_IO_NUMBER;
        p->term_mask = TOK_EOF;
        advance(p);
        if (p->tok.type != TOK_WORD) {
                p->err.kind = PERR_REDIRECT;
                perror_tok(p, &p->tok, "expected word after redirection, got %s",
                           tok_name(&p->tok));
        }
        /* heredoc delimiters and here-strings are not brace-expanded */
        if (r->type == REDIR_HEREDOC)
                r->target = new_word(p, p->tok.text);
        else if (r->type == REDIR_HERESTR)
                r->target = new_word_ir(p, p->tok.text, WCF_TILDE);
        else
                r->target = new_word_braced(p, p->tok.text, p->tok.subs, p->tok.nsubs,
                                            WCF_PROCSUB | WCF_TILDE);
        if (r->type == REDIR_HEREDOC) {
                r->hdoc_expand = !p->tok.quoted;
                if (p->hdq_len == p->hdq_cap) {
                        size_t nc = p->hdq_cap ? p->hdq_cap * 2 : 8;
                        /* arena: the queue dies with the parse */
                        redirect* nonnull* nonnull nv = arena_alloc(p->a, nc * sizeof(*nv));
                        if (p->hdq_len)
                                memcpy(nv, p->hdq, p->hdq_len * sizeof(*nv));
                        p->hdq = nv;
                        p->hdq_cap = nc;
                }
                p->hdq[p->hdq_len++] = r;
        }
        p->lexer_mask = save_lex;
        p->term_mask = save_term;
        /* a command word may follow only while this is a leading redirect list */
        p->al.after_redir = p->al.redir_list;
        p->al.after_assign = 0;
        advance(p);
        return r;
}

static void parse_trailing_redirects(parser* nonnull p, command* nonnull c)
{
        NEST_SCOPE(p);
        redirect* nullable* nonnull tail = &c->redirs;
        int save_redir_list = p->al.redir_list;
        p->al.redir_list = 0; /* trailing redirects do not start a command */
        for (;;) {
                if (p->tok.type == TOK_LEX_ERROR)
                        perror_tok(p, &p->tok, "syntax error near unexpected end of file");
                if (p->tok.type == TOK_IO_NUMBER || is_redirect_tok(p->tok.type)) {
                        redirect* nonnull r = parse_redirect(p);
                        *tail = r;
                        tail = &r->next;
                } else if (p->tok.type == TOK_WORD) {
                        token cur = p->tok;
                        token pk = peek_token(p);
                        size_t curlen = cur.end - cur.start; /* == strlen(cur.text) */
                        if (curlen > 2 && cur.text[0] == '{' &&
                            cur.text[curlen - 1] == '}' && pk.start == cur.end &&
                            is_redirect_tok(pk.type)) {
                                /* {varname}> redirect on a compound */
                                advance(p);
                                redirect* nonnull r = parse_redirect(p);
                                r->fd_var = arena_strndup(p->a, cur.text + 1, curlen - 2);
                                *tail = r;
                                tail = &r->next;
                        } else {
                                break;
                        }
                } else {
                        break;
                }
        }
        p->al.redir_list = save_redir_list;
}

/* ---------- arithmetic / conditional raw scans ---------- */

/* Command-position (( ): the collector scans from just after the second `(`
 * to the matching top-level `)`. Two adjacent closing parens make it an
 * arithmetic command; otherwise the inner `)` is not followed by `)` and the
 * caller falls back to a nested subshell (cursor untouched). */
static command* nullable parse_arith_cmd(parser* nonnull p)
{
        NEST_SCOPE(p);
        /* current tok is first '(', peek is second '(' adjacent */
        token t2 = peek_token(p);
        size_t start = t2.end;
        for (;;) {
                const char* nonnull in = p_text(p);
                const char* nullable out = NULL;
                int r = scan_arith_core(p, in + start, in + p->lx.len, 0, 0, &out);
                if (r == SUB_PARSE_MORE) {
                        if (!lexer_fetch(&p->lx)) {
                                p->err.kind = PERR_ARITH;
                                perror_tok(p, &p->tok, "unterminated arithmetic command");
                        }
                        continue;
                }
                if (r != SUB_PARSE_OK) {
                        p->err.kind = PERR_ARITH;
                        perror_tok(p, &p->tok, "unterminated arithmetic command");
                }
                size_t close = (size_t)(out - in);
                if (close + 1 >= p->lx.len) {
                        if (lexer_fetch(&p->lx))
                                continue;
                        p->err.kind = PERR_ARITH;
                        perror_tok(p, &p->tok, "unterminated arithmetic command");
                }
                if (p_text(p)[close + 1] != ')')
                        return NULL; /* not arithmetic: nested subshell */
                command* nonnull c = new_cmd(p, CMD_ARITH);
                c->u.arith.text = arena_strndup(p->a, p_text(p) + start, close - start);
                c->u.arith.ir = compile_word(p, p_text(p) + start, close - start, WCF_ARITH);
                p->have_peek = 0;
                p->lx.pos = close + 2;
                next_token(p);
                parse_trailing_redirects(p, c);
                return c;
        }
}

/* ---------- compound commands ---------- */

/* a command list with no actual command: NULL, `{ }', `( )' ... */
static int null_list(const command* nullable c)
{
        if (!c)
                return 1;
        if (c->type == CMD_GROUP || c->type == CMD_SUBSHELL)
                return null_list(c->u.group.sub);
        return 0;
}

static command* nonnull parse_subshell(parser* nonnull p)
{
        NEST_SCOPE(p);
        advance(p); /* ( */
        token_mask save_lex = p->lexer_mask;
        token_mask save_term = p->term_mask;
        p->lexer_mask &= ~(token_mask)TOK_RPAREN;
        p->term_mask = TOK_RPAREN | TOK_EOF;
        /* the first token was read before the masks were set, so the stop
         * set still has to accept a leading ')' */
        stopset ss = TOK_RPAREN;
        command* nullable sub = parse_list(p, &ss);
        p->lexer_mask = save_lex;
        p->term_mask = save_term;
        if (null_list(sub))
                perror_tok(p, &p->tok, "syntax error near unexpected token %s",
                           tok_name(&p->tok));
        if (p->tok.type == TOK_RPAREN) {
                advance(p); /* the ) was already consumed */
        } else if (p->tok.type == TOK_EOF && p->tok.end > p->tok.start) {
                term_consume(p); /* boundary EOF spanning the ) */
        } else {
                perror_tok(p, &p->tok, "expected `)' but got %s", tok_name(&p->tok));
        }
        command* nonnull c = new_cmd(p, CMD_SUBSHELL);
        c->u.group.sub = sub;
        parse_trailing_redirects(p, c);
        return c;
}

static command* nonnull parse_group(parser* nonnull p)
{
        NEST_SCOPE(p);
        token_mask save_lex = p->lexer_mask;
        token_mask save_term = p->term_mask;
        term_open(p, TOK_RBRACE);
        advance(p); /* { */
        command* nullable sub = parse_list(p, NULL);
        if (null_list(sub))
                perror_tok(p, &p->tok, "syntax error near unexpected token %s",
                           tok_name(&p->tok));
        if (!term_is(p, "}"))
                perror_tok(p, &p->tok, "expected `}' but got %s", tok_name(&p->tok));
        p->lexer_mask = save_lex;
        p->term_mask = save_term;
        term_consume(p); /* } */
        command* nonnull c = new_cmd(p, CMD_GROUP);
        c->u.group.sub = sub;
        parse_trailing_redirects(p, c);
        return c;
}

static command* nonnull parse_if_impl(parser* nonnull p, int top, int after_kw)
{
        NEST_SCOPE(p);
        token_mask save_lex = p->lexer_mask;
        token_mask save_term = p->term_mask;
        term_open(p, TOK_THEN);
        if (!after_kw) {
                advance(p); /* if */
        } else {
                /* the first token of the elif condition was read under the
                 * parent's masks: re-read it with `then' as a terminator */
                p->have_peek = 0;
                if (p->tok.type == TOK_NEWLINE &&
                    p->lx.hd.taken < p->lx.hd.bn) {
                        /* the lookahead already gathered heredoc bodies past
                         * this newline: rewinding would reparse them as code */
                        resolve_heredocs(p);
                        next_token(p);
                } else {
                        parser_relex(p);
                }
        }
        command* nullable cond = parse_list(p, NULL);
        if (!term_is(p, "then"))
                perror_tok(p, &p->tok, "expected `then' but got %s", tok_name(&p->tok));
        p->term_mask &= ~(token_mask)TOK_THEN;
        term_open(p, TOK_ELIF | TOK_ELSE | TOK_FI);
        term_consume(p); /* then */
        command* nullable then_part = parse_list(p, NULL);
        command* nonnull c = new_cmd(p, CMD_IF);
        c->u.if_cmd.cond = cond;
        c->u.if_cmd.then_part = then_part;
        c->u.if_cmd.else_part = NULL;
        if (term_is(p, "elif")) {
                /* the redirects after the shared fi belong to the whole if,
                 * so only the outermost call takes them */
                int lim = p->nest_max < 512 ? p->nest_max : 512;
                if (p->depth >= lim) {
                        p->err.kind = PERR_NESTING;
                        perror_tok(p, &p->tok, "maximum nesting level (%d) exceeded", lim);
                }
                if (p->tok.type == TOK_EOF) {
                        p->lexer_mask = save_lex;
                        p->term_mask = save_term;
                        term_consume(p);
                        c->u.if_cmd.else_part = parse_if_impl(p, 0, 1);
                } else {
                        c->u.if_cmd.else_part = parse_if_impl(p, 0, 0);
                }
                if (top)
                        parse_trailing_redirects(p, c);
                p->lexer_mask = save_lex;
                p->term_mask = save_term;
                return c;
        }
        if (term_is(p, "else")) {
                p->term_mask &= ~(token_mask)TOK_ELSE;
                term_open(p, TOK_FI);
                term_consume(p);
                c->u.if_cmd.else_part = parse_list(p, NULL);
        }
        if (!term_is(p, "fi"))
                perror_tok(p, &p->tok, "expected `fi' but got %s", tok_name(&p->tok));
        p->lexer_mask = save_lex;
        p->term_mask = save_term;
        term_consume(p); /* fi */
        if (top)
                parse_trailing_redirects(p, c);
        return c;
}

static command* nonnull parse_if(parser* nonnull p)
{
        NEST_SCOPE(p);
        return parse_if_impl(p, 1, 0);
}

static command* nonnull parse_loop(parser* nonnull p, int until)
{
        NEST_SCOPE(p);
        token_mask save_lex = p->lexer_mask;
        token_mask save_term = p->term_mask;
        term_open(p, TOK_DO);
        advance(p); /* while/until */
        command* nullable cond = parse_list(p, NULL);
        if (null_list(cond))
                perror_tok(p, &p->tok, "syntax error near unexpected token %s",
                           tok_name(&p->tok));
        if (!term_is(p, "do"))
                perror_tok(p, &p->tok, "expected `do' but got %s", tok_name(&p->tok));
        p->term_mask &= ~(token_mask)TOK_DO;
        term_open(p, TOK_DONE);
        term_consume(p); /* do */
        command* nullable body = parse_list(p, NULL);
        if (null_list(body))
                perror_tok(p, &p->tok, "syntax error near unexpected token %s",
                           tok_name(&p->tok));
        if (!term_is(p, "done"))
                perror_tok(p, &p->tok, "expected `done' but got %s", tok_name(&p->tok));
        p->lexer_mask = save_lex;
        p->term_mask = save_term;
        term_consume(p); /* done */
        command* nonnull c = new_cmd(p, until ? CMD_UNTIL : CMD_WHILE);
        c->u.loop.cond = cond;
        c->u.loop.body = body;
        parse_trailing_redirects(p, c);
        return c;
}

static word_list* nullable parse_word_items(parser* nonnull p)
{
        NEST_SCOPE(p);
        word_list *nullable head = NULL, *nullable *nonnull tail = &head;
        while (p->tok.type == TOK_WORD) {
                append_braced_words(p, &tail, p->tok.text, p->tok.subs, p->tok.nsubs,
                                    WCF_PROCSUB | WCF_TILDE);
                advance(p);
        }
        return head;
}

static command* nullable parse_loop_body(parser* nonnull p)
{
        NEST_SCOPE(p);
        if (p->tok.type == TOK_SEMI)
                advance(p);
        skip_newlines(p);
        token_mask save_lex = p->lexer_mask;
        token_mask save_term = p->term_mask;
        if (is_word(&p->tok, "do")) {
                term_open(p, TOK_DONE);
                advance(p);
                command* nullable body = parse_list(p, NULL);
                if (!term_is(p, "done"))
                        perror_tok(p, &p->tok, "expected `done' but got %s",
                                   tok_name(&p->tok));
                p->lexer_mask = save_lex;
                p->term_mask = save_term;
                term_consume(p); /* done */
                return body;
        }
        if (p->tok.type == TOK_LBRACE || is_word(&p->tok, "{")) {
                term_open(p, TOK_RBRACE);
                advance(p);
                command* nullable body = parse_list(p, NULL);
                if (!term_is(p, "}"))
                        perror_tok(p, &p->tok, "expected `}' but got %s",
                                   tok_name(&p->tok));
                p->lexer_mask = save_lex;
                p->term_mask = save_term;
                term_consume(p); /* } */
                return body;
        }
        perror_tok(p, &p->tok, "expected `do' or `{' but got %s", tok_name(&p->tok));
        return NULL;
}

static command* nonnull parse_for(parser* nonnull p, int is_select)
{
        NEST_SCOPE(p);
        /* the loop variable and the in-list are pure word positions */
        token_mask save_lex = p->lexer_mask;
        token_mask save_term = p->term_mask;
        p->lexer_mask = TOK_WORD_POS;
        p->term_mask = TOK_EOF;
        advance(p); /* for/select */
        if (!is_select && p->tok.type == TOK_LPAREN) {
                token t2 = peek_token(p);
                if (t2.type == TOK_LPAREN && t2.start == p->tok.end) {
                        /* for (( ARITH ; ARITH ; ARITH )): the collector stops at
                         * a top-level `;` or `)`, the syntax consumes them */
                        size_t pos = t2.end;
                        char* nonnull parts[3] = {NULL, NULL, NULL};
                        for (int i = 0; i < 3; i++) {
                                for (;;) {
                                        const char* nonnull in = p_text(p);
                                        const char* nullable stop = NULL;
                                        int r = scan_arith_core(p, in + pos, in + p->lx.len, 0, 1,
                                                               &stop);
                                        if (r == SUB_PARSE_MORE) {
                                                if (lexer_fetch(&p->lx))
                                                        continue;
                                                p->err.kind = PERR_ARITH;
                                                perror_tok(p, &p->tok,
                                                           "unterminated arithmetic for");
                                        }
                                        if (r != SUB_PARSE_OK) {
                                                p->err.kind = PERR_ARITH;
                                                perror_tok(p, &p->tok,
                                                           "syntax error: arithmetic expression required");
                                        }
                                        size_t at = (size_t)(stop - in);
                                        if (i < 2) {
                                                if (p_text(p)[at] != ';') {
                                                        p->err.kind = PERR_ARITH;
                                                        perror_tok(p, &p->tok,
                                                                   "syntax error: arithmetic expression required");
                                                }
                                                parts[i] = arena_strndup(p->a, p_text(p) + pos,
                                                                         at - pos);
                                                pos = at + 1;
                                                break;
                                        }
                                        if (p_text(p)[at] == ';') {
                                                p->err.kind = PERR_ARITH;
                                                perror_tok(p, &p->tok,
                                                           "syntax error: `;' unexpected");
                                        }
                                        if (at + 1 >= p->lx.len) {
                                                if (lexer_fetch(&p->lx))
                                                        continue;
                                                p->err.kind = PERR_ARITH;
                                                perror_tok(p, &p->tok,
                                                           "unterminated arithmetic for");
                                        }
                                        if (p_text(p)[at + 1] != ')') {
                                                p->err.kind = PERR_ARITH;
                                                perror_tok(p, &p->tok, "syntax error near `)'");
                                        }
                                        parts[2] = arena_strndup(p->a, p_text(p) + pos, at - pos);
                                        pos = at + 2;
                                        break;
                                }
                        }
                        word* nonnull ir_init = compile_word(p, parts[0], strlen(parts[0]), WCF_ARITH);
                        word* nonnull ir_cond = compile_word(p, parts[1], strlen(parts[1]), WCF_ARITH);
                        word* nonnull ir_step = compile_word(p, parts[2], strlen(parts[2]), WCF_ARITH);
                        p->have_peek = 0;
                        p->lx.pos = pos;
                        next_token(p);
                        p->lexer_mask = save_lex;
                        p->term_mask = save_term;
                        command* nullable body = parse_loop_body(p);
                        command* nonnull c = new_cmd(p, CMD_FOR);
                        c->u.for_cmd.arith = 1;
                        c->u.for_cmd.arith_init = parts[0];
                        c->u.for_cmd.arith_cond = parts[1];
                        c->u.for_cmd.arith_step = parts[2];
                        c->u.for_cmd.arith_ir_init = ir_init;
                        c->u.for_cmd.arith_ir_cond = ir_cond;
                        c->u.for_cmd.arith_ir_step = ir_step;
                        c->u.for_cmd.body = body;
                        parse_trailing_redirects(p, c);
                        return c;
                }
        }
        if (p->tok.type != TOK_WORD)
                perror_tok(p, &p->tok, "expected name after `for'");
        command* nonnull c = new_cmd(p, is_select ? CMD_SELECT : CMD_FOR);
        c->u.for_cmd.var = arena_strdup(p->a, p->tok.text);
        advance(p);
        skip_newlines(p);
        if (is_word(&p->tok, "in")) {
                c->u.for_cmd.has_in = 1;
                advance(p);
                c->u.for_cmd.words = parse_word_items(p);
                if (p->tok.type == TOK_SEMI)
                        advance(p);
                skip_newlines(p);
        }
        if (p->tok.type == TOK_SEMI)
                advance(p);
        skip_newlines(p);
        p->lexer_mask = save_lex;
        p->term_mask = save_term;
        c->u.for_cmd.body = parse_loop_body(p);
        parse_trailing_redirects(p, c);
        return c;
}

static word_list* nullable parse_case_patterns(parser* nonnull p)
{
        NEST_SCOPE(p);
        token_mask save_lex = p->lexer_mask;
        token_mask save_term = p->term_mask;
        p->lexer_mask = TOK_WORD | TOK_LPAREN | TOK_PIPE | TOK_RPAREN | TOK_NEWLINE;
        p->term_mask = 0;
        p->al.casepat = 1; /* patterns never expand aliases (bash) */
        if (p->tok.type != TOK_WORD && p->tok.type != TOK_LPAREN) {
                /* the pattern start was read under the caller's masks */
                parser_relex(p);
        }
        if (p->tok.type == TOK_LPAREN)
                advance(p); /* optional leading ( */
        word_list *nullable head = NULL, *nullable *nonnull tail = &head;
        for (;;) {
                if (p->tok.type != TOK_WORD)
                        perror_tok(p, &p->tok, "expected case pattern");
                word_list* nonnull wl = new_word_list(p, new_word_ir(p, p->tok.text, WCF_TILDE));
                *tail = wl;
                tail = &wl->next;
                advance(p);
                while (p->tok.type == TOK_NEWLINE)
                        advance(p);
                if (p->tok.type == TOK_PIPE) {
                        advance(p);
                        while (p->tok.type == TOK_NEWLINE)
                                advance(p);
                        continue;
                }
                if (p->tok.type == TOK_RPAREN) {
                        p->lexer_mask = save_lex;
                        p->term_mask = save_term;
                        p->al.casepat = 0; /* the clause body is normal code */
                        advance(p);        /* closing ) */
                        break;
                }
                perror_tok(p, &p->tok, "expected `|' or `)' in case pattern");
        }
        return head;
}

static command* nonnull parse_case(parser* nonnull p)
{
        NEST_SCOPE(p);
        /* the subject is a pure word position */
        token_mask subj_lex = p->lexer_mask;
        token_mask subj_term = p->term_mask;
        int save_casepat = p->al.casepat;
        p->lexer_mask = TOK_WORD_POS;
        p->term_mask = TOK_EOF;
        advance(p); /* case */
        if (p->tok.type != TOK_WORD)
                perror_tok(p, &p->tok, "expected word after `case'");
        command* nonnull c = new_cmd(p, CMD_CASE);
        c->u.case_cmd.word = new_word_ir(p, p->tok.text, WCF_TILDE);
        advance(p);
        skip_newlines(p);
        expect_word(p, "in");
        p->al.casepat = 1;
        skip_newlines(p);
        p->lexer_mask = subj_lex;
        p->term_mask = subj_term;

        case_clause *nullable head = NULL, *nullable *nonnull tail = &head;
        token_mask stopt = TOK_DSEMI | TOK_SEMI_AND | TOK_DSEMI_AND;
        token_mask save_lex = p->lexer_mask;
        token_mask save_term = p->term_mask;
        term_open(p, TOK_ESAC);
        while (!term_is(p, "esac")) {
                if (p->tok.type == TOK_EOF && p->tok.end == p->tok.start)
                        perror_tok(p, &p->tok, "unexpected end of file in case");
                word_list* nullable pats = parse_case_patterns(p);

                case_clause* nonnull cl = arena_alloc(p->a, sizeof(*cl));
                memset(cl, 0, sizeof(*cl));
                cl->patterns = pats;
                stopset ss = stopt;
                cl->body = parse_list(p, &ss);
                if (p->tok.type == TOK_DSEMI) {
                        cl->term = 0;
                        p->al.casepat = 1; /* the next pattern is read now */
                        advance(p);
                } else if (p->tok.type == TOK_SEMI_AND) {
                        cl->term = 1;
                        p->al.casepat = 1;
                        advance(p);
                } else if (p->tok.type == TOK_DSEMI_AND) {
                        cl->term = 2;
                        p->al.casepat = 1;
                        advance(p);
                } else {
                        cl->term = 0;
                }
                skip_newlines(p);
                *tail = cl;
                tail = &cl->next;
        }
        p->lexer_mask = save_lex;
        p->term_mask = save_term;
        term_consume(p); /* esac */
        c->u.case_cmd.clauses = head;
        parse_trailing_redirects(p, c);
        p->al.casepat = save_casepat;
        return c;
}

/* cond operand -> word IR (no brace expansion, has tilde/procsub) */
static word* nonnull cond_compile_operand(void* nonnull owner, const char* nonnull s, size_t n)
{
        return compile_word((parser*)owner, s, n, WCF_PROCSUB | WCF_TILDE);
}

static void cond_report(parser* nonnull p, size_t start, size_t at)
{
        token t = p->tok;
        t.start = t.end = at;
        for (size_t i = start; i < at && i < p->lx.len; i++)
                if (p_text(p)[i] == '\n')
                        t.line++;
        if (at >= p->lx.len)
                t.type = TOK_EOF;
        p->err.kind = PERR_COND;
        perror_tok(p, &t, "syntax error in conditional expression");
}

static command* nonnull parse_cond(parser* nonnull p)
{
        NEST_SCOPE(p);
        /* current tok is COND_START; the cond sub-parser reads the raw
         * input directly and stops at the matching ]] */
        size_t start = p->tok.end;
        int save_depth = p->depth;
        int save_word_depth = p->word_depth;
        const char* nullable next = NULL;
        const char* nullable err = NULL;
        cond_node* nullable expr = NULL;
        for (;;) {
                parse_checkpoint cp = st_checkpoint(p);
                p->err = (parse_error){0};
                next = NULL;
                err = NULL;
                /* a nested compile error (e.g. an unfinished $( ) operand)
                 * must not abort the whole parse: catch it, and retry when
                 * the fragment only stopped at the end of the buffer */
                jmp_buf cond_jb;
                jmp_buf* nonnull save_jb = p->jb_cur;
                int save_noerr = p->no_error_output;
                int jumped = 0;
                if (setjmp(cond_jb) == 0) {
                        p->jb_cur = &cond_jb;
                        p->no_error_output = 1; /* speculative: print nothing yet */
                        expr = cond_parse(p->a, p_text(p) + start, p_text(p) + p->lx.len,
                                          p->lx.extglob, p->lx.no_comment, cond_compile_operand, p,
                                          &next, &err);
                        p->no_error_output = save_noerr;
                        p->jb_cur = save_jb;
                } else {
                        p->no_error_output = save_noerr;
                        p->jb_cur = save_jb;
                        jumped = 1;
                }
                if (jumped) {
                        p->depth = save_depth;
                        p->word_depth = save_word_depth;
                        if (!parser_needs_more(p))
                                longjmp(*p->jb_cur, 1);
                        st_rewind(p, cp, 1); /* before the fetch; keep ranges */
                        if (!lexer_fetch(&p->lx))
                                longjmp(*p->jb_cur, 1);
                        continue;
                }
                if (expr)
                        break;
                size_t at = err ? (size_t)(err - p_text(p)) : start;
                /* the expression stopped at the end of the buffer: more
                 * input may complete it */
                if (at < p->lx.len)
                        cond_report(p, start, at);
                st_rewind(p, cp, 1); /* before the fetch; keep ranges */
                if (!lexer_fetch(&p->lx))
                        cond_report(p, start, at);
        }
        size_t end = (size_t)(next - p_text(p)) - 2; /* before the closing ]] */
        command* nonnull c = new_cmd(p, CMD_COND);
        c->u.cond.text = arena_strndup(p->a, p_text(p) + start, end - start);
        c->u.cond.expr = expr;
        p->have_peek = 0;
        p->lx.pos = (size_t)(next - p_text(p));
        next_token(p);
        parse_trailing_redirects(p, c);
        return c;
}

static int is_compound_cmd(const command* nonnull c)
{
        switch (c->type) {
        case CMD_SUBSHELL:
        case CMD_GROUP:
        case CMD_IF:
        case CMD_WHILE:
        case CMD_UNTIL:
        case CMD_FOR:
        case CMD_SELECT:
        case CMD_CASE:
        case CMD_ARITH:
        case CMD_COND:
                return 1;
        default:
                return 0;
        }
}

/* original source text of [start, end), trailing blanks trimmed (arena) */
static char* nonnull capture_span(parser* nonnull p, size_t start, size_t end)
{
        while (end > start && (p_text(p)[end - 1] == ' ' || p_text(p)[end - 1] == '\t' ||
                               p_text(p)[end - 1] == '\n' || p_text(p)[end - 1] == '\r'))
                end--;
        return arena_strndup(p->a, p_text(p) + start, end - start);
}

static command* nonnull parse_function_keyword(parser* nonnull p)
{
        NEST_SCOPE(p);
        size_t fstart = p->tok.start;
        token_mask name_lex = p->lexer_mask;
        token_mask name_term = p->term_mask;
        p->lexer_mask = TOK_WORD_POS;
        p->term_mask = TOK_EOF;
        advance(p); /* function */
        if (p->tok.type != TOK_WORD)
                perror_tok(p, &p->tok, "expected function name");
        command* nonnull c = new_cmd(p, CMD_FUNCTION);
        c->u.func.name = arena_strdup(p->a, p->tok.text);
        p->lexer_mask = name_lex;
        p->term_mask = name_term;
        token_mask save_lex = p->lexer_mask;
        p->lexer_mask |= TOK_RPAREN; /* `()' of the definition */
        advance(p);
        if (p->tok.type == TOK_LPAREN) {
                /* only `()' belongs to the definition; `( ... )' is the body */
                token t2 = peek_token(p);
                if (t2.type == TOK_RPAREN) {
                        advance(p); /* ( */
                        advance(p); /* ) */
                }
        }
        p->lexer_mask = save_lex;
        skip_newlines(p);
        size_t bstart = p->tok.start;
        command* nonnull body = parse_command(p);
        if (!is_compound_cmd(body))
                perror_tok(p, &p->tok, "function body must be a compound command");
        c->u.func.body = body;
        c->u.func.src_text = capture_span(p, fstart, p->tok.start);
        c->u.func.body_text = capture_span(p, bstart, p->tok.start);
        return c;
}

/* ---------- command ---------- */

static command* nonnull parse_coproc(parser* nonnull p)
{
        NEST_SCOPE(p);
        advance(p); /* coproc */
        skip_newlines(p);
        char* nullable name = NULL;
        if (p->tok.type == TOK_WORD) {
                token pk = peek_token(p);
                if (pk.type == TOK_LPAREN || pk.type == TOK_LBRACE || is_word(&pk, "{")) {
                        name = arena_strdup(p->a, p->tok.text);
                        advance(p);
                        skip_newlines(p);
                }
        }
        command* nonnull body = parse_command(p);
        command* nonnull c = new_cmd(p, CMD_COPROC);
        c->u.coproc.name = name ? name : arena_strdup(p->a, "COPROC");
        c->u.coproc.body = body;
        return c;
}

static command* nonnull parse_time(parser* nonnull p)
{
        NEST_SCOPE(p);
        advance(p); /* time */
        int posix = 0;
        int time_opt = 0;
        for (;;) {
                if (is_word(&p->tok, "-p") && !time_opt) {
                        posix = 1;
                        time_opt = 1;
                        p->al.next = 1; /* the timed command word follows */
                        advance(p);
                        continue;
                }
                if (is_word(&p->tok, "--")) {
                        /* bash: -- also selects posix format */
                        posix = 1;
                        p->al.next = 1;
                        advance(p);
                        break;
                }
                break;
        }
        /* repeated time prefixes time the pipeline once */
        while (p->tok.type == TOK_TIME)
                advance(p);
        command* nonnull c = new_cmd(p, CMD_TIME);
        c->u.time_cmd.posix = posix;
        if (p->tok.type == TOK_NEWLINE || p->tok.type == TOK_SEMI ||
            p->tok.type == TOK_AMP || p->tok.type == TOK_EOF)
                c->u.time_cmd.cmd = NULL;
        else
                c->u.time_cmd.cmd = parse_pipeline(p);
        return c;
}

static command* nonnull parse_command(parser* nonnull p)
{
        NEST_SCOPE(p);
        if (p->tok.type == TOK_LEX_ERROR)
                perror_tok(p, &p->tok, "syntax error near unexpected end of file");
        return parse_command_impl(p);
}

static command* nonnull parse_command_impl(parser* nonnull p)
{
        NEST_SCOPE(p);
        switch (p->tok.type) {
        case TOK_EOF:
                perror_tok(p, &p->tok, "unexpected end of file");
        case TOK_LPAREN: {
                token t2 = peek_token(p);
                if (t2.type == TOK_LPAREN && t2.start == p->tok.end) {
                        /* arithmetic only when the matching `)` is followed by
                         * another `)`; otherwise fall back to a nested subshell */
                        command* nullable ac = parse_arith_cmd(p);
                        if (ac)
                                return ac;
                }
                return parse_subshell(p);
        }
        case TOK_IF:
                return parse_if(p);
        case TOK_WHILE:
                return parse_loop(p, 0);
        case TOK_UNTIL:
                return parse_loop(p, 1);
        case TOK_FOR:
                return parse_for(p, 0);
        case TOK_SELECT:
                return parse_for(p, 1);
        case TOK_CASE:
                return parse_case(p);
        case TOK_LBRACE:
                return parse_group(p);
        case TOK_COND_START:
                return parse_cond(p);
        case TOK_TIME:
                return parse_time(p);
        case TOK_FUNCTION:
                return parse_function_keyword(p);
        case TOK_COPROC:
                return parse_coproc(p);
        case TOK_WORD: {
                const char* nonnull w = p->tok.text;
                int bad;
                switch (w[0]) {
                case 't':
                        bad = word_is(w, "then");
                        break;
                case 'e':
                        bad = word_is(w, "else") || word_is(w, "elif") || word_is(w, "esac");
                        break;
                case 'f':
                        bad = word_is(w, "fi");
                        break;
                case 'd':
                        bad = word_is(w, "do") || word_is(w, "done");
                        break;
                case '}':
                        bad = word_is(w, "}");
                        break;
                case '\\': /* line continuation: any keyword may follow */
                        bad = word_is(w, "then") || word_is(w, "else") || word_is(w, "elif") ||
                              word_is(w, "fi") || word_is(w, "do") || word_is(w, "done") ||
                              word_is(w, "esac") || word_is(w, "}");
                        break;
                default:
                        bad = 0;
                        break;
                }
                if (bad)
                        perror_tok(p, &p->tok, "syntax error near unexpected %s", tok_name(&p->tok));
                /* function definition: name ( ): look ahead without keyword
                 * classification and without the enclosing terminators, so a
                 * keyword argument (`echo fi') is still a plain WORD */
                token_mask save_lex = p->lexer_mask;
                token_mask save_term = p->term_mask;
                p->lexer_mask = TOK_WORD_POS;
                p->term_mask = 0;
                token t2 = peek_token(p);
                if (t2.type == TOK_LPAREN && !span_has(w, p->tok.end - p->tok.start, '=')) {
                        /* bash accepts any WORD token as a function name; the
                         * identifier check happens when the function is defined */
                        if (*w != '\0') {
                                size_t fstart = p->tok.start;
                                command* nonnull c = new_cmd(p, CMD_FUNCTION);
                                c->u.func.name = arena_strdup(p->a, w);
                                advance(p); /* name */
                                advance(p); /* ( */
                                if (p->tok.type != TOK_RPAREN)
                                        perror_tok(p, &p->tok, "unexpected %s after function name", tok_name(&p->tok));
                                p->lexer_mask = save_lex;
                                p->term_mask = save_term;
                                advance(p);
                                skip_newlines(p);
                                size_t bstart = p->tok.start;
                                command* nonnull body = parse_command(p);
                                if (!is_compound_cmd(body))
                                        perror_tok(p, &p->tok,
                                                   "function body must be a compound command");
                                c->u.func.body = body;
                                c->u.func.src_text = capture_span(p, fstart, p->tok.start);
                                c->u.func.body_text = capture_span(p, bstart, p->tok.start);
                                return c;
                        }
                }
                p->lexer_mask = save_lex;
                p->term_mask = save_term;
                return parse_simple_command(p);
        }
        default:
                return parse_simple_command(p);
        }
}

static command* nonnull parse_pipeline(parser* nonnull p)
{
        NEST_SCOPE(p);
        int negate = 0, bangs = 0;
        while (p->tok.type == TOK_BANG) {
                negate = !negate;
                bangs++;
                advance(p);
        }
        if (p->tok.type == TOK_NEWLINE || p->tok.type == TOK_SEMI ||
            p->tok.type == TOK_AMP || p->tok.type == TOK_EOF) {
                /* `!' (or `! !') by itself: null command */
                if (bangs) {
                        if (negate)
                                return new_negate(p, NULL);
                        command* nonnull g = new_cmd(p, CMD_GROUP);
                        g->u.group.sub = NULL;
                        return g;
                }
                perror_tok(p, &p->tok, "syntax error near unexpected token %s",
                           tok_name(&p->tok));
        }
        command* nonnull first = parse_command(p);
        if (p->tok.type != TOK_PIPE && p->tok.type != TOK_PIPE_AMP) {
                if (negate)
                        first = new_negate(p, first);
                return first;
        }
        command* nonnull* nullable cmds = NULL;
        unsigned char* nullable amp = NULL;
        int n = 0, cap = 0;
        for (;;) {
                if (n == cap) {
                        cap = cap ? cap * 2 : 4;
                        cmds = xrealloc(cmds, cap * sizeof(*cmds));
                        amp = xrealloc(amp, cap);
                }
                cmds[n] = first;
                amp[n] = 0;
                n++;
                if (p->tok.type != TOK_PIPE && p->tok.type != TOK_PIPE_AMP)
                        break;
                int is_amp = p->tok.type == TOK_PIPE_AMP;
                amp[n - 1] = (unsigned char)is_amp;
                advance(p);
                skip_newlines(p);
                if (p->tok.type == TOK_BANG)
                        perror_tok(p, &p->tok,
                                   "syntax error near unexpected token %s",
                                   tok_name(&p->tok));
                first = parse_command(p);
        }
        command* nonnull r = new_pipeline(p, cmds, n, amp, negate);
        free(cmds);
        free(amp);
        return r;
}

static command* nonnull parse_and_or(parser* nonnull p)
{
        NEST_SCOPE(p);
        command* nonnull c = parse_pipeline(p);
        if (p->tok.type != TOK_AND_AND && p->tok.type != TOK_OR_OR)
                return c; /* one command: no temporary arrays */
        command* nonnull* nullable cmds = NULL;
        andor_type* nullable ops = NULL;
        size_t n = 0, cap = 0;
        for (;;) {
                if (n == cap) {
                        cap = cap ? cap * 2 : 8;
                        cmds = xrealloc(cmds, cap * sizeof(*cmds));
                        ops = xrealloc(ops, cap * sizeof(*ops));
                }
                cmds[n++] = c;
                if (p->tok.type != TOK_AND_AND && p->tok.type != TOK_OR_OR)
                        break;
                ops[n - 1] = p->tok.type == TOK_AND_AND ? ANDOR_AND : ANDOR_OR;
                advance(p);
                skip_newlines(p);
                c = parse_pipeline(p);
        }
        command* nonnull r = new_andor(p, cmds, ops, n);
        free(cmds);
        free(ops);
        return r;
}

static command* nullable parse_list_ex(parser* nonnull p, const stopset* nullable stop, int one_line)
{
        NEST_SCOPE(p);
        skip_newlines(p);
        if (at_stop(p, stop))
                return NULL;
        size_t cmd_start = p->tok.start;
        command* nonnull c = parse_and_or(p);
        /* the common incremental case: exactly one command, ended by the
         * newline (one-line mode) or by end of input. No list node and no
         * temporary arrays are needed then. */
        if (p->tok.type == TOK_EOF)
                return c;
        if (one_line && p->tok.type == TOK_NEWLINE) {
                resolve_heredocs(p); /* the newline was read */
                return c;
        }
        command* nonnull* nullable cmds = NULL;
        conn_type* nullable conns = NULL;
        size_t n = 0, cap = 0;
        for (;;) {
                if (n == cap) {
                        cap = cap ? cap * 2 : 8;
                        cmds = xrealloc(cmds, cap * sizeof(*cmds));
                        conns = xrealloc(conns, cap * sizeof(*conns));
                }
                cmds[n] = c;
                conn_type conn = CONN_SEMI;
                if (p->tok.type == TOK_SEMI) {
                        conn = CONN_SEMI;
                        advance(p);
                } else if (p->tok.type == TOK_AMP) {
                        conn = CONN_AMP;
                        /* jobs show the command as written */
                        c->src_text = capture_span(p, cmd_start, p->tok.start);
                        advance(p);
                } else if (p->tok.type == TOK_NEWLINE) {
                        conn = CONN_NEWLINE;
                        /* in one-line mode stop *at* the newline: reading the
                         * next line's first token here would expand aliases
                         * before the current command has run */
                        if (!one_line)
                                advance(p);
                } else {
                        conns[n++] = CONN_SEMI;
                        if (one_line && p->tok.type != TOK_EOF)
                                perror_tok(p, &p->tok,
                                           "syntax error near unexpected token %s",
                                           tok_name(&p->tok));
                        break;
                }
                conns[n++] = conn;
                if (one_line) {
                        if (conn == CONN_NEWLINE || p->tok.type == TOK_NEWLINE) {
                                resolve_heredocs(p); /* the newline was read */
                                break;
                        }
                }
                skip_newlines(p);
                if (at_stop(p, stop))
                        break;
                cmd_start = p->tok.start;
                c = parse_and_or(p);
        }
        command* nonnull r;
        if (n == 1 && conns[0] != CONN_AMP) {
                r = cmds[0];
        } else {
                r = new_list(p, cmds, conns, n);
        }
        free(cmds);
        free(conns);
        return r;
}

static command* nullable parse_list(parser* nonnull p, const stopset* nullable stop)
{
        NEST_SCOPE(p);
        return parse_list_ex(p, stop, 0);
}

/* ---------- simple command ---------- */

static int is_array_assign_word(const char* nonnull text)
{
        /* name=, name+=, name[sub]= or name[sub]+= exactly */
        const char* nonnull q = text;
        if (!(isalpha((unsigned char)*q) || *q == '_'))
                return 0;
        while (isalnum((unsigned char)*q) || *q == '_')
                q++;
        if (*q == '[') {
                const char* nonnull e = scan_skip_subscript(q + 1, NULL);
                if (!(e > q + 1 && e[-1] == ']'))
                        return 0;
                q = e;
        }
        if (*q == '+')
                q++;
        return q[0] == '=' && q[1] == '\0';
}

/* name=, name+=, name[sub]= ... (prefix assignment shape); returns the '=' */
/* length-bounded form: points at the '=' of NAME[+]= or returns NULL */
static const char* nullable word_assignment_eq_n(const char* nonnull s, size_t n)
{
        size_t i = 0;
        if (i >= n || !(isalpha((unsigned char)s[i]) || s[i] == '_'))
                return NULL;
        while (i < n && (isalnum((unsigned char)s[i]) || s[i] == '_'))
                i++;
        if (i < n && s[i] == '[') {
                const char* nonnull e = scan_skip_subscript(s + i + 1, s + n);
                i = (size_t)(e - s);
        }
        if (i < n && s[i] == '+')
                i++;
        return i < n && s[i] == '=' ? s + i : NULL;
}

/* append each brace alternative as its own word_list node */
static void append_braced_words(parser* nonnull p, word_list * nullable * nonnull * nonnull tailp,
                                const char* nonnull text, const sub_ref* nullable subs,
                                size_t nsubs, int wflags)
{
        word* nullable chain = new_word_braced(p, text, subs, nsubs, wflags);
        while (chain) {
                word* nullable next = chain->alt_next;
                chain->alt_next = NULL;
                word_list* nonnull wl = new_word_list(p, chain);
                **tailp = wl;
                *tailp = &wl->next;
                chain = next;
        }
}

static elem* nonnull parse_array_assign(parser* nonnull p)
{
        NEST_SCOPE(p);
        token_mask save_lex = p->lexer_mask;
        parse_error_kind save_kind = p->err.kind;
        p->err.kind = PERR_ARRAY_ASSIGN;
        p->lexer_mask |= TOK_RPAREN; /* the `)' of the compound assignment */
        char* nonnull name = arena_strdup(p->a, p->tok.text);
        int append = 0;
        char* nullable eq = strchr(name, '=');
        if (eq && eq > name && eq[-1] == '+') {
                append = 1;
                eq[-1] = '\0';
        } else if (eq) {
                *eq = '\0';
        }
        advance(p); /* word */
        advance(p); /* ( */
        word_list *nullable vals = NULL, *nullable *nonnull tail = &vals;
        while (p->tok.type != TOK_RPAREN) {
                if (p->tok.type == TOK_EOF && p->tok.end == p->tok.start)
                        perror_tok(p, &p->tok, "unexpected end of file in array assignment");
                if (p->tok.type == TOK_NEWLINE) {
                        advance(p);
                        continue;
                }
                if (p->tok.type == TOK_EOF && p->tok.end > p->tok.start) {
                        /* boundary token this array assignment does not accept */
                        char term = p->tok.start < p->lx.len ? p_text(p)[p->tok.start] : '\0';
                        perror_tok(p, &p->tok, "syntax error near unexpected token `%c'",
                                   term ? term : ' ');
                }
                if (p->tok.type != TOK_WORD)
                        perror_tok(p, &p->tok, "unexpected %s in array assignment", tok_name(&p->tok));
                append_braced_words(p, &tail, p->tok.text, p->tok.subs, p->tok.nsubs,
                                    WCF_PROCSUB | WCF_TILDE);
                advance(p);
        }
        advance(p); /* ) */
        elem* nonnull e = arena_alloc(p->a, sizeof(*e));
        memset(e, 0, sizeof(*e));
        e->type = ELEM_ARRAY;
        e->u.arr.name = name;
        e->u.arr.append = append;
        e->u.arr.values = vals;
        p->lexer_mask = save_lex;
        p->err.kind = save_kind;
        return e;
}

static int is_assign_builtin(const char* nonnull name)
{
        /* first byte decides, so an ordinary command word costs one switch */
        switch (name[0]) {
        case 'd':
                return !strcmp(name, "declare");
        case 't':
                return !strcmp(name, "typeset");
        case 'l':
                return !strcmp(name, "local");
        case 'e':
                return !strcmp(name, "export");
        case 'r':
                return !strcmp(name, "readonly");
        default:
                return 0;
        }
}

static command* nonnull parse_simple_command(parser* nonnull p)
{
        NEST_SCOPE(p);
        /* termchar model: separators are not in lexer_mask, so the lexer
         * returns a boundary EOF spanning the terminator without consuming it */
        token_mask save_lex = p->lexer_mask;
        token_mask save_term = p->term_mask;
        p->lexer_mask = TOK_WORD | TOK_IO_NUMBER | TOK_NEWLINE | TOK_LPAREN |
                        TOK_LESS | TOK_GREAT | TOK_DLESS | TOK_DGREAT |
                        TOK_LESSAND | TOK_GREATAND | TOK_LESSGREAT |
                        TOK_DLESSDASH | TOK_TLESS | TOK_CLOBBER |
                        TOK_AMP_GREAT | TOK_AMP_DGREAT;
        p->term_mask = 0;
        elem *nullable head = NULL, *nullable *nonnull tail = &head;
        int have_cmd = 0;
        const char* nullable cmdtext = NULL;
        command* nonnull c = new_cmd(p, CMD_SIMPLE);
        redirect* nullable* nonnull rtail = &c->redirs;
        int save_redir_list = p->al.redir_list;
        p->al.redir_list = 1; /* leading redirects: a command word may follow */
        for (;;) {
                if (p->tok.type == TOK_LEX_ERROR)
                        perror_tok(p, &p->tok, "syntax error near unexpected end of file");
                if (p->tok.type == TOK_IO_NUMBER || is_redirect_tok(p->tok.type)) {
                        redirect* nonnull r = parse_redirect(p);
                        *rtail = r;
                        rtail = &r->next;
                        continue;
                }
                if (p->tok.type == TOK_WORD) {
                        token cur = p->tok;
                        size_t curlen = cur.end - cur.start; /* == strlen(cur.text) */
                        /* `{var}>' needs a peeked token to classify the
                         * redirect operator, but only '{'-leading words can
                         * match it */
                        if (curlen > 2 && cur.text[0] == '{' && cur.text[curlen - 1] == '}') {
                                token pk = peek_token(p);
                                if (pk.start == cur.end && is_redirect_tok(pk.type)) {
                                        /* {varname}> redirect: allocate an fd */
                                        advance(p);
                                        redirect* nonnull r = parse_redirect(p);
                                        r->fd_var = arena_strndup(p->a, cur.text + 1, curlen - 2);
                                        *rtail = r;
                                        rtail = &r->next;
                                        continue;
                                }
                        }
                        /* NAME=(...): scan_word_end stops at '(' (a meta
                         * char), so the WORD's end already points at that '('
                         * -- test that byte directly instead of lexing a
                         * throwaway peek token.  If the slice ends at NAME=,
                         * fetch/peek to see whether '(' follows. */
                        int compound = 0;
                        if (is_array_assign_word(cur.text) &&
                            (!have_cmd || is_assign_builtin(cmdtext) ||
                             is_assign_arg_builtin(cmdtext))) {
                                if (cur.end < p->lx.len)
                                        compound = p_text(p)[cur.end] == '(';
                                else if (p->lx.src->fetch) {
                                        token pk = peek_token(p);
                                        compound = pk.type == TOK_LPAREN && pk.start == cur.end;
                                }
                        }
                        if (compound) {
                                const char* nonnull base0 = p_text(p);
                                const char* nonnull lim0 = base0 + p->lx.len;
                                const char* nonnull close0 =
                                    scan_skip_group(base0 + cur.end + 1, lim0, '(', ')');
                                int compound =
                                    !(close0 > base0 + cur.end + 1 &&
                                      close0[-1] == ')' && close0 < lim0 &&
                                      !strchr(" \t\n;&|<>()", *close0));
                                if (!compound &&
                                    (!cmdtext || (!is_assign_builtin(cmdtext) &&
                                                  !is_assign_arg_builtin(cmdtext)))) {
                                        /* NAME=(...) immediately followed by
                                         * more word chars is a scalar
                                         * assignment, not a compound array */
                                        size_t wstart = cur.start;
                                        const char* nonnull wend = close0;
                                        while (wend < lim0 &&
                                               !strchr(" \t\n;&|<>()", *wend))
                                                wend++;
                                        size_t wlen = (size_t)(wend - (base0 + wstart));
                                        size_t wend_off = (size_t)(wend - base0);
                                        p->have_peek = 0;
                                        update_line(&p->lx, wend_off);
                                        p->lx.pos = wend_off;
                                        next_token(p);
                                        char* nonnull txt =
                                            arena_strndup(p->a, base0 + wstart, wlen);
                                        const char* nonnull eq =
                                            word_assignment_eq_n(txt, wlen);
                                        word* nonnull w = new_word(p, txt);
                                        if (eq)
                                                w->assign_rhs =
                                                    compile_word(p, eq + 1, strlen(eq + 1),
                                                                 WCF_ASSIGN | WCF_TILDE |
                                                                     WCF_PROCSUB);
                                        elem* nonnull e = arena_alloc(p->a, sizeof(*e));
                                        memset(e, 0, sizeof(*e));
                                        e->type = ELEM_WORD;
                                        e->u.w = w;
                                        *tail = e;
                                        tail = &e->next;
                                        p->al.redir_list = 0;
                                        continue;
                                }
                                if (have_cmd && is_assign_arg_builtin(cmdtext)) {
                                        /* eval/let receive NAME=(...) as one
                                         * word argument, not an assignment to
                                         * perform now */
                                        size_t wstart = cur.start;
                                        size_t open = cur.end;
                                        (void)parse_array_assign(p);
                                        const char* nonnull base = p_text(p);
                                        const char* nonnull lim = base + p->lx.len;
                                        const char* nonnull close =
                                            scan_skip_group(base + open + 1, lim, '(', ')');
                                        if (!(close > base + open + 1 && close[-1] == ')'))
                                                perror_tok(p, &p->tok,
                                                           "unexpected end of file in array assignment");
                                        const char* nonnull wend = close;
                                        while (wend < lim && !strchr(" \t\n;&|<>", *wend) &&
                                               *wend != '(' && *wend != ')')
                                                wend++;
                                        size_t wlen = (size_t)(wend - (base + wstart));
                                        size_t wend_off = (size_t)(wend - base);
                                        p->have_peek = 0;
                                        update_line(&p->lx, wend_off);
                                        p->lx.pos = wend_off;
                                        next_token(p);
                                        word* nonnull w =
                                            compile_word(p, base + wstart, wlen,
                                                         WCF_PROCSUB | WCF_TILDE);
                                        w->no_split = 1;
                                        elem* nonnull e = arena_alloc(p->a, sizeof(*e));
                                        memset(e, 0, sizeof(*e));
                                        e->type = ELEM_WORD;
                                        e->u.w = w;
                                        *tail = e;
                                        tail = &e->next;
                                        p->al.redir_list = 0;
                                        continue;
                                }
                                elem* nonnull e = parse_array_assign(p);
                                *tail = e;
                                tail = &e->next;
                                p->al.redir_list = 0; /* a word element was read */
                                continue;
                        }
                        const char* nullable aeq =
                            !have_cmd ? word_assignment_eq_n(cur.text, curlen) : NULL;
                        int is_assign = aeq != NULL;
                        word* nullable w;
                        if (is_assign) {
                                w = new_word(p, cur.text);
                                w->assign_rhs =
                                    compile_word(p, aeq + 1, strlen(aeq + 1),
                                                 WCF_ASSIGN | WCF_TILDE | WCF_PROCSUB);
                        } else {
                                w = new_word_braced(p, cur.text, cur.subs, cur.nsubs,
                                                    WCF_PROCSUB | WCF_TILDE);
                                if (!have_cmd)
                                        cmdtext = cur.text;
                                have_cmd = 1;
                        }
                        advance(p);
                        p->al.redir_list = 0; /* a word element was read */
                        elem* nonnull e = arena_alloc(p->a, sizeof(*e));
                        memset(e, 0, sizeof(*e));
                        e->type = ELEM_WORD;
                        e->u.w = w;
                        *tail = e;
                        tail = &e->next;
                        continue;
                }
                break;
        }
        p->lexer_mask = save_lex;
        p->term_mask = save_term;
        p->al.redir_list = save_redir_list;
        if (p->tok.type == TOK_EOF && p->tok.end > p->tok.start)
                parser_relex(p); /* re-read the boundary token with the caller's masks */
        if (!head && !c->redirs)
                perror_tok(p, &p->tok, "syntax error near unexpected %s", tok_name(&p->tok));
        c->u.simple.elems = head;
        c->assign_ok = cmdtext && is_assign_builtin(cmdtext);
        return c;
}

static void cw_flush(cwctx* nonnull c)
{
        if (c->lit.len == 0) {
                sb_free(&c->lit);
                sb_init(&c->lit);
                return;
        }
        word_part* nonnull part = arena_alloc(c->p->a, sizeof(*part));
        memset(part, 0, sizeof(*part));
        part->type = WE_LITERAL;
        part->quoted = (unsigned)c->lit_quoted;
        part->u.lit.len = c->lit.len;
        part->u.lit.text = arena_strndup(c->p->a, c->lit.s, c->lit.len);
        *c->tail = part;
        c->tail = &part->next;
        sb_free(&c->lit);
        sb_init(&c->lit);
}

static void cw_lit(cwctx* nonnull c, const char* nonnull s, size_t n, int quoted)
{
        if (n == 0)
                return;
        if (c->lit.len && c->lit_quoted != quoted)
                cw_flush(c);
        c->lit_quoted = quoted;
        sb_putn(&c->lit, s, n);
}

static word_part* nonnull cw_emit(cwctx* nonnull c, we_type t)
{
        cw_flush(c);
        word_part* nonnull part = arena_alloc(c->p->a, sizeof(*part));
        memset(part, 0, sizeof(*part));
        part->type = t;
        part->quoted = (unsigned)c->in_dq;
        *c->tail = part;
        c->tail = &part->next;
        return part;
}

/* append N bytes to the shared input */
int parse_input_append(parse_input* nonnull pi, const char* nonnull data, size_t n)
{
        if (n == 0)
                return 1;
        if (pi->len + n > pi->cap) {
                size_t nc = pi->cap ? pi->cap : 4096;
                while (nc < pi->len + n)
                        nc *= 2;
                if (pi->a) {
                        char* nonnull ns = arena_alloc(pi->a, nc);
                        if (pi->s && pi->len)
                                memcpy(ns, pi->s, pi->len);
                        pi->s = ns;
                } else {
                        pi->s = xrealloc(pi->s, nc);
                }
                pi->cap = nc;
        }
        memcpy(pi->s + pi->len, data, n);
        pi->len += n;
        return 1;
}

/* one line's worth of commands (a compound may span lines); used by the
 * incremental executor */
command* nullable parse_one(parser* nonnull p)
{
        NEST_SCOPE(p);
        command* nullable c = parse_list_ex(p, NULL, 1);
        /* the caller advances its own input by this many original bytes;
         * heredoc bodies were read past the current token */
        size_t flat = p->tok.start;
        /* the newline that ended the one-line unit belongs to it: consuming
         * it here keeps the next unit from lexing the same byte again */
        if (p->tok.type == TOK_NEWLINE && p->tok.end > flat)
                flat = p->tok.end;
        if (p->read_ahead > flat)
                flat = p->read_ahead;
        p->consumed_flat = flat;
        p->consumed = alias_original_offset(p, flat);
        p->read_ahead = 0;
        return c;
}

/* ---- sub-AST table (shared by nested parsers) ---- */

#if EVIL_ENABLE_DEBUG
/* EVIL_DEBUG_SUB: parse statistics at exit (diagnostics only) */
static int sub_dbg = -1;
static unsigned long sub_parse_n;

static void sub_report(void)
{
        fprintf(stderr, "EVIL_DEBUG_SUB: parse=%lu kept=%lu hit=%lu\n",
                sub_parse_n, sub_scope_kept_n, sub_scope_hit_n);
}

static int sub_debug(void)
{
        if (sub_dbg < 0) {
                sub_dbg = getenv("EVIL_DEBUG_SUB") != NULL;
                if (sub_dbg)
                        atexit(sub_report);
        }
        return sub_dbg;
}
#endif

/* superset of compile_special(): any of these forces the general path */
static const unsigned char cw_special_tbl[256] = {
    ['\\'] = 1,
    ['\''] = 1,
    ['"'] = 1,
    ['`'] = 1,
    ['$'] = 1,
    ['<'] = 1,
    ['>'] = 1,
    ['~'] = 1,
    [':'] = 1,
    ['='] = 1,
};

static size_t sub_table_mark(parser* nonnull p)
{
        return p->subs ? p->subs->n : 0;
}

/* drop the entries of a speculative attempt. Tokens that could still point
 * at them were allocated in the rolled-back arena region and are never
 * consumed afterwards. */
static void sub_table_rewind(parser* nonnull p, size_t n)
{
        if (p->subs && n <= p->subs->n)
                p->subs->n = n;
}

void sub_table_destroy(sub_table* nonnull st)
{
        free(st->v);
        free(st->scopes);
        memset(st, 0, sizeof(*st));
}

static size_t sub_table_add(parser* nonnull p, command* nullable ast)
{
        sub_table* nonnull st = p->subs;
        if (st->n == st->cap) {
                st->cap = st->cap ? st->cap * 2 : 64;
                st->v = xrealloc(st->v, st->cap * sizeof(*st->v));
        }
        st->v[st->n] = ast;
        return st->n++;
}

/* find a cached substitution region by buffer/range/kind */
static size_t sub_scope_find(parser* nonnull p, unsigned src_id, size_t start, size_t end,
                             unsigned kind)
{
        sub_table* nullable st = p->subs;
        if (!st)
                return SIZE_MAX;
        for (size_t i = 0; i < st->nscopes; i++) {
                const sub_scope* nonnull sc = &st->scopes[i];
                if (sc->src_id == src_id && sc->start == start && sc->end == end && sc->kind == kind)
                        return i;
        }
        return SIZE_MAX;
}

/* find a cached substitution region by its start and kind (end is stored) */
static size_t sub_scope_find_start(parser* nonnull p, unsigned src_id, size_t start, unsigned kind)
{
        sub_table* nullable st = p->subs;
        if (!st)
                return SIZE_MAX;
        for (size_t i = 0; i < st->nscopes; i++) {
                const sub_scope* nonnull sc = &st->scopes[i];
                if (sc->src_id == src_id && sc->start == start && sc->kind == kind)
                        return i;
        }
        return SIZE_MAX;
}

/* record a cached substitution region (deduplicated by buffer/range/kind);
 * a later parse of the same region fills AST back into the existing entry */
static size_t sub_scope_add(parser* nonnull p, unsigned src_id, size_t start, size_t end,
                            unsigned kind, command* nullable ast)
{
        sub_table* nullable st = p->subs;
        if (!st)
                return SIZE_MAX;
        size_t i = sub_scope_find(p, src_id, start, end, kind);
        if (i != SIZE_MAX) {
                if (ast) {
                        if (!st->scopes[i].ast) {
#if EVIL_ENABLE_DEBUG
                                sub_scope_hit_n++; /* rescan refilled a kept range */
#endif
                        }
                        st->scopes[i].ast = ast;
                        st->scopes[i].ast_at = arena_save(p->a);
                }
                return i;
        }
        if (st->nscopes == st->scopes_cap) {
                st->scopes_cap = st->scopes_cap ? st->scopes_cap * 2 : 16;
                st->scopes = xrealloc(st->scopes, st->scopes_cap * sizeof(*st->scopes));
        }
        st->scopes[st->nscopes] = (sub_scope){src_id, start, end, kind, ast, arena_save(p->a)};
        return st->nscopes++;
}

/* refs of one token: appended while its word is scanned. Growth never moves
 * earlier entries (old chunks stay alive in the arena), so a saved token's
 * slice remains valid. */
static void sub_ref_push(parser* nonnull p, size_t start, size_t end, unsigned kind, size_t index)
{
        if (p->sub_npending == p->sub_pending_cap) {
                size_t ncap = p->sub_pending_cap ? p->sub_pending_cap * 2 : 8;
                sub_ref* nonnull nv = arena_alloc(p->a, ncap * sizeof(*nv));
                if (p->sub_npending)
                        memcpy(nv, p->sub_pending, p->sub_npending * sizeof(*nv));
                p->sub_pending = nv;
                p->sub_pending_cap = ncap;
        }
        p->sub_pending[p->sub_npending++] =
            (sub_ref){.start = start, .end = end, .index = index, .kind = kind};
}

/* More input can only fix a region that stopped at the end of its current
 * input, and only when the input source itself has not reported EOF. */
static int sub_parse_result(const parser* nonnull sp, int can_grow)
{
        if (sp->tok.type == TOK_EOF && sp->tok.end == sp->tok.start &&
            sp->lx.pos >= sp->lx.len)
                return can_grow ? SUB_PARSE_MORE : SUB_PARSE_ERROR;
        return SUB_PARSE_ERROR;
}

/* nested parses share the parent's nesting budget */
static void parser_inherit_nest(parser* nonnull p, const parser* nonnull parent)
{
        p->depth = parent->depth + 1;   /* the nested input is one level deeper */
        p->nest_max = parent->nest_max; /* EVIL_NEST_MAX */
}

/* parse a list under SP's error target; 0 when an exception was caught.
 * The setjmp lives in this frame so SP stays defined after a longjmp. */
static int parse_list_catch(parser* nonnull sp, const stopset* nullable ss,
                            command * nullable * nonnull out)
{
        NEST_SCOPE(sp);
        if (setjmp(sp->jb) == 0) {
                *out = parse_list(sp, ss);
                return 1;
        }
        return 0;
}

/* Parse a nested shell fragment ($(...), <(...), ${ cmd; }, `...`) with the
 * real parser in a fresh speculative sub-parser.  One entry for both input
 * kinds: TEXT (a self-contained buffer; SCRIPT_MODE parses a whole script
 * with no closing-delimiter check) or TEXT==NULL (a live slice of P's
 * fetchable input starting at LIVE_START).  FUNSUB selects ${ ...; }.
 * On failure the arena, the AST table and the scope table are rewound to the
 * checkpoint; *CLOSE_OUT is the closing delimiter offset (relative to TEXT,
 * or to P's slice when live); *AST_OUT is arena-borrowed. */
static int parse_sub_ast_region(parser* nonnull p, const char* nullable text, size_t text_len,
                                size_t live_start, size_t inner_off, int script_mode, int funsub,
                                size_t* nonnull close_out, command* nullable* nonnull ast_out)
{
        NEST_SCOPE(p);
#if EVIL_ENABLE_DEBUG
        if (sub_debug())
                sub_parse_n++;
#endif
        parse_checkpoint cp = st_checkpoint(p);
        parser sp;
        if (text) {
                parser_init_at(&sp, p->a, text + inner_off, text_len - inner_off, 1, p->lx.extglob,
                               p->subs);
                parser_inherit_nest(&sp, p);
                sp.no_error_output = 1;
                sp.braceexpand = p->shell_braceexpand;
                sp.shell_braceexpand = p->shell_braceexpand;
                parser_enable_alias(&sp, p->al.enabled, p->al.lookup);
        } else {
                parser_init_sub(&sp, p, live_start + inner_off, p->lx.extglob);
                sp.no_error_output = 1;
                sp.braceexpand = p->shell_braceexpand;
                sp.shell_braceexpand = p->shell_braceexpand;
        }
        sp.subst_term = script_mode ? 0 : (funsub ? '}' : ')');
        command* nullable ast = NULL;

        if (script_mode) {
                ast = parse_script(&sp);
                if (!ast && sp.err.msg[0]) {
                        st_rewind(p, cp, 0);
                        return SUB_PARSE_ERROR;
                }
                *close_out = text_len;
                *ast_out = ast;
                return SUB_PARSE_OK;
        }

        stopset ss = TOK_RPAREN;
        if (funsub) {
                sp.lx.funsub_mode = 1;
                sp.lexer_mask &= ~(token_mask)TOK_RBRACE;
                sp.term_mask = TOK_RBRACE | TOK_EOF;
                /* the first token was read before the masks were set */
                parser_relex(&sp);
        } else {
                sp.lexer_mask &= ~(token_mask)TOK_RPAREN;
                sp.term_mask = TOK_RPAREN | TOK_EOF;
                /* the first token was read before the masks were set, so the
                 * stop set still has to accept a leading ')' */
        }
        if (!parse_list_catch(&sp, funsub ? NULL : &ss, &ast)) {
                int res = sub_parse_result(&sp, p->lx.src && !p->lx.src->eof);
                if (!text)
                        pi_sync(p);
                st_rewind(p, cp, 1);
                return res;
        }
        int boundary = sp.tok.type == TOK_EOF && sp.tok.end > sp.tok.start;
        int closed = funsub ? boundary : (sp.tok.type == TOK_RPAREN || boundary);
        if (!closed) {
                int res = sub_parse_result(&sp, p->lx.src && !p->lx.src->eof);
                if (!text)
                        pi_sync(p);
                st_rewind(p, cp, 1);
                return res;
        }
        *close_out = inner_off + alias_original_offset(&sp, sp.tok.start);
        *ast_out = ast;
        if (!text)
                pi_sync(p);
        return SUB_PARSE_OK;
}

static int parse_sub_ast(parser* nonnull p, const char* nonnull text, size_t len, size_t inner_off,
                         size_t* nonnull close_out, int script_mode, command * nullable * nonnull ast_out)
{
        NEST_SCOPE(p);
        return parse_sub_ast_region(p, text, len, 0, inner_off, script_mode, 0, close_out, ast_out);
}

/* parse a ${ command; } funsub body; stops at the closing } */
static int parse_sub_ast_funsub(parser* nonnull p, const char* nonnull text, size_t len, size_t inner_off,
                                size_t* nonnull close_out, command * nullable * nonnull ast_out)
{
        NEST_SCOPE(p);
        return parse_sub_ast_region(p, text, len, 0, inner_off, 0, 1, close_out, ast_out);
}

/* Speculatively find the end of a $(...) or ${ ...; } substitution using the
 * real parser, then roll back all allocations and sub-table entries. */
static int scan_shell_subst(parser* nonnull p, const char* nonnull at, const char* nonnull end,
                            const char* nullable* nonnull after)
{
        if (at + 1 >= end)
                return SUB_PARSE_ERROR;
        if (at[1] == '(' && at + 2 < end && at[2] == '(')
                return SUB_PARSE_ERROR; /* caller handles arithmetic expansion */
        parse_checkpoint cp = st_checkpoint(p);
        size_t close = 0;
        command* nullable ast = NULL;
        int ok;
        if (at[1] == '(') {
                ok = parse_sub_ast(p, at, (size_t)(end - at), 2, &close, 0, &ast);
        } else if (at[1] == '{' && at + 2 < end &&
                   funsub_char((unsigned char)at[2])) {
                size_t inner = at[2] == '|' ? 3 : 2;
                ok = parse_sub_ast_funsub(p, at, (size_t)(end - at), inner, &close, &ast);
        } else {
                return SUB_PARSE_ERROR;
        }
        st_rewind(p, cp, 1);
        if (ok == SUB_PARSE_OK) {
                if (close >= (size_t)(end - at))
                        return SUB_PARSE_MORE;
                *after = at + close + 1;
        }
        return ok;
}

/* Scanner shared by arithmetic bodies and double-quoted strings in them.
 *
 * bash parses `$(( ... ))' with its own arithmetic lexer (parse.y:
 * parse_dparen -> read_token), and inside arithmetic a quoted string hides
 * parentheses from the nesting count: `$(( ")" ))' is one arithmetic
 * command, not a closed `))'.  Quotes inside arithmetic follow Q_ARITH
 * (double quotes strip backslash escapes; single quotes stay literal),
 * and `$(...)', `${...}', `$[...]' and backticks are skipped with the
 * normal sub-scanners because they can contain the delimiters too.
 * The two entry points differ only in what terminates them:
 * - IN_DQ=1: a double-quoted operand; stop after the closing `"' (OUT is
 *   the position just past it), single quotes and brackets are plain text;
 * - IN_DQ=0: an arithmetic body; count `('/')' and stop at the first `))'
 *   at depth 0 (OUT points at that first `)'), also skip `...' runs and
 *   array subscripts `[...]' where quotes/escapes hide a `]'.
 *
 * Returns SUB_PARSE_OK, SUB_PARSE_MORE (input exhausted: caller refetches
 * and retries) or SUB_PARSE_ERROR.  *OUT aliases P's input buffer and is
 * valid only until the next refill/subparse.  Resources: no allocation,
 * pure reader over the parser's buffer. */
static int scan_arith_core(parser* nonnull p, const char* nonnull start, const char* nonnull end,
                           int in_dq, int split_semi, const char* nullable* nonnull out)
{
        int depth = 0;
        const char* nonnull q = start;
        while (q < end) {
                char c = *q;
                if (c == '\\') {
                        q += (q + 1 < end) ? 2 : 1;
                        continue;
                }
                if (c == '"') {
                        if (in_dq) {
                                *out = q + 1;
                                return SUB_PARSE_OK;
                        }
                        const char* nullable a = NULL;
                        int r = scan_arith_core(p, q + 1, end, 1, split_semi, &a);
                        if (r != SUB_PARSE_OK)
                                return r;
                        q = a;
                        continue;
                }
                if (!in_dq && c == '\'') {
                        const char* nonnull e = scan_skip_sq(q, end);
                        if (!(e > q + 1 && e[-1] == '\''))
                                return SUB_PARSE_MORE;
                        q = e;
                        continue;
                }
                if (c == '`') {
                        const char* nonnull e = scan_skip_bt(q, end);
                        if (!(e > q + 1 && e[-1] == '`'))
                                return SUB_PARSE_MORE;
                        q = e;
                        continue;
                }
                if (c == '$' && q + 1 < end) {
                        if (q[1] == '(' && q + 2 < end && q[2] == '(') {
                                const char* nullable close = NULL;
                                int r = scan_dparen_end(p, q + 3, end, &close);
                                if (r != SUB_PARSE_OK)
                                        return r;
                                q = close + 2;
                                continue;
                        }
                        if (q[1] == '(') {
                                const char* nullable a = NULL;
                                int r = scan_shell_subst(p, q, end, &a);
                                if (r != SUB_PARSE_OK)
                                        return r;
                                q = a;
                                continue;
                        }
                        if (q[1] == '{') {
                                if (q + 2 < end &&
                                    funsub_char((unsigned char)q[2])) {
                                        const char* nullable a = NULL;
                                        int r = scan_shell_subst(p, q, end, &a);
                                        if (r != SUB_PARSE_OK)
                                                return r;
                                        q = a;
                                        continue;
                                }
                                int derr = 0;
                                const char* nonnull e = scan_dolbrace(q + 2, end, &derr);
                                if (derr)
                                        return e >= end ? SUB_PARSE_MORE : SUB_PARSE_ERROR;
                                q = e;
                                continue;
                        }
                        if (q[1] == '[') {
                                const char* nonnull e = scan_skip_group(q + 2, end, '[', ']');
                                if (e == end && (e == q + 2 || e[-1] != ']'))
                                        return SUB_PARSE_MORE;
                                q = e;
                                continue;
                        }
                        if (q[1] == '\'') {
                                q = scan_skip_dollar(q, end);
                                continue;
                        }
                }
                if (!in_dq && c == '[') {
                        /* array subscript: brackets balanced, but quotes and
                         * escapes inside it still hide a ']' */
                        int bd = 0;
                        while (q < end) {
                                char d = *q;
                                if (d == '\\' && q + 1 < end) {
                                        q += 2;
                                        continue;
                                }
                                if (d == '\'' || d == '"') {
                                        q = (d == '\'') ? scan_skip_sq(q, end)
                                                        : scan_skip_dq(q, end);
                                        continue;
                                }
                                if (d == '[')
                                        bd++;
                                else if (d == ']') {
                                        bd--;
                                        if (bd == 0) {
                                                q++;
                                                break;
                                        }
                                }
                                q++;
                        }
                        continue;
                }
                if (!in_dq && c == '(') {
                        depth++;
                        q++;
                        continue;
                }
                if (!in_dq && c == ';' && split_semi && depth == 0) {
                        *out = q;
                        return SUB_PARSE_OK;
                }
                if (!in_dq && c == ')') {
                        if (depth == 0) {
                                *out = q;
                                return SUB_PARSE_OK;
                        }
                        depth--;
                        q++;
                        continue;
                }
                q++;
        }
        return SUB_PARSE_MORE;
}

/* parser-aware scan for the closing `))` of an arithmetic context. */
static int scan_dparen_end(parser* nonnull p, const char* nonnull start, const char* nonnull end,
                           const char* nullable* nonnull close_out)
{
        const char* nullable out = NULL;
        int r = scan_arith_core(p, start, end, 0, 0, &out);
        if (r != SUB_PARSE_OK)
                return r;
        if (out + 1 < end && out[1] == ')') {
                *close_out = out;
                return SUB_PARSE_OK;
        }
        if (out + 1 >= end)
                return SUB_PARSE_MORE;
        return SUB_PARSE_ERROR;
}

/* Lexer-side direct call: parse the nested substitution at P's current word
 * as soon as the scanner reaches it (the word is scanned once; no separate
 * boundary pre-scan hook). The AST is committed to the shared table and the
 * region to the scope cache, and a sub_ref is attached to the word token.
 * Returns the offset just past the closing delimiter, SIZE_MAX when more
 * input may complete it, or 0 when the region is not a valid substitution. */
static size_t scan_word_subst(lexer* nonnull lx, size_t start, int funsub)
{
        parser* nullable owner = lx->owner;
        if (!owner)
                return 0;
        parser* nonnull p = owner;
        size_t inner = 2;
        if (funsub && start + 2 < p->lx.len && p_text(p)[start + 2] == '|')
                inner = 3;
        unsigned kind = funsub ? 3 : (p_text(p)[start] == '$' ? 0 : (p_text(p)[start] == '<' ? 1 : 2));
        if (p->subs) {
                size_t si = sub_scope_find_start(p, p->lx.src->id, p->lx.start + start, kind);
                if (si != SIZE_MAX) {
                        const sub_scope* nonnull sc = &p->subs->scopes[si];
                        if (sc->ast && sc->end > p->lx.start + start &&
                            sc->end <= p->lx.start + p->lx.len) {
                                /* cached from an earlier scan of this buffer */
                                size_t rlen = sc->end - (p->lx.start + start);
                                size_t index = sub_table_add(p, sc->ast);
                                size_t wstart = p->lx.pos;
                                sub_ref_push(p, start - wstart, start + rlen - wstart, kind, index);
                                return start + rlen;
                        }
                }
        }
        parse_checkpoint cp = st_checkpoint(p);
        size_t close = 0;
        command* nullable ast = NULL;
        /* no fetch inside the word scan: a refill could move the buffer
         * under the scanner's pointers. the outer scan retries instead. */
        int (*nullable save_fetch)(parse_input* nonnull, void* nonnull) = p->lx.src->fetch;
        p->lx.src->fetch = NULL;
        int ok = parse_sub_ast_region(p, NULL, 0, start, inner, 0, funsub, &close, &ast);
        p->lx.src->fetch = save_fetch;
        if (ok != SUB_PARSE_OK) {
                st_rewind(p, cp, 1); /* failed probe: keep ranges for rescan */
                return ok == SUB_PARSE_MORE ? SIZE_MAX : 0;
        }
        if (!p->subs) {
                /* no shared table: keep the throw-away behavior */
                st_rewind(p, cp, 0);
                return start + close + 1;
        }
        size_t index = sub_table_add(p, ast);
        sub_scope_add(p, p->lx.src->id, p->lx.start + start, p->lx.start + start + close + 1,
                      kind, ast);
        size_t wstart = p->lx.pos;
        sub_ref_push(p, start - wstart, start + close + 1 - wstart, kind, index);
        return start + close + 1;
}

static int param_op_takes_word(const char* nonnull op)
{
        if (!op[0])
                return 0;
        if (op[0] == '/' || op[0] == '#' || op[0] == '%' || op[0] == '^' || op[0] == ',')
                return 1;
        if (op[0] == ':' && op[1] && strchr("-=?+", op[1]))
                return 1;
        if (strchr("-=?+", op[0]))
                return 1;
        return 0;
}

/* the scanned/cached substitution at offset OFF of the compiled text.
 * Token refs are in text order, so one cursor suffices; when no token ref
 * matches, look in the scope cache by the source buffer position. */
static int sub_ref_at(cwctx* nonnull c, size_t off, unsigned kind, size_t* nonnull len_out,
                      command* nullable* nonnull ast_out)
{
        parser* nonnull p = c->p;
        if (c->sub_base != SIZE_MAX && p->subs) {
                size_t at = c->sub_base + off;
                while (c->sub_i < c->nsubs && c->subs[c->sub_i].start < at)
                        c->sub_i++;
                if (c->sub_i < c->nsubs && c->subs[c->sub_i].start == at &&
                    c->subs[c->sub_i].kind == kind && c->subs[c->sub_i].index < p->subs->n) {
                        *len_out = c->subs[c->sub_i].end - c->subs[c->sub_i].start;
                        *ast_out = p->subs->v[c->subs[c->sub_i].index];
                        c->sub_i++;
                        return 1;
                }
        }
        if (c->src_base == SIZE_MAX || !p->subs || !p->lx.src || p->lx.src->id != c->src_id)
                return 0;
        size_t si = sub_scope_find_start(p, c->src_id, c->src_base + off, kind);
        if (si == SIZE_MAX)
                return 0;
        const sub_scope* nonnull sc = &p->subs->scopes[si];
        if (!sc->ast || sc->start != c->src_base + off || sc->end <= sc->start ||
            sc->end - sc->start > c->wlen - off)
                return 0;
        *len_out = sc->end - sc->start;
        *ast_out = sc->ast;
        return 1;
}

static const char* nonnull compile_dollar(cwctx* nonnull c, const char* nonnull s, const char* nonnull end)
{
        parser* nonnull p = c->p;
        if (s + 1 >= end) {
                cw_lit(c, "$", 1, c->in_dq);
                return s + 1;
        }
        char n = s[1];

        if (n == '[') {
                /* $[expr]: the old arithmetic expansion syntax */
                const char* nonnull close = scan_skip_group(s + 2, end, '[', ']');
                if (close == end && end[-1] != ']') {
                        cw_lit(c, "$", 1, c->in_dq);
                        return s + 1;
                }
                word_part* nonnull part = cw_emit(c, WE_ARITH);
                part->u.arith.len = (size_t)(close - s - 3);
                part->u.arith.text = arena_strndup(p->a, s + 2, part->u.arith.len);
                part->u.arith.ir = compile_word(p, s + 2, part->u.arith.len, WCF_ARITH);
                return close;
        }
        if (n == '(') {
                if (s + 2 < end && s[2] == '(') {
                        const char* nullable close = NULL;
                        int r = scan_dparen_end(p, s + 3, end, &close);
                        if (r != SUB_PARSE_OK) {
                                cw_lit(c, "$", 1, c->in_dq);
                                return s + 1;
                        }
                        word_part* nonnull part = cw_emit(c, WE_ARITH);
                        part->u.arith.len = (size_t)(close - (s + 3));
                        part->u.arith.text = arena_strndup(p->a, s + 3, part->u.arith.len);
                        part->u.arith.ir = compile_word(p, s + 3, part->u.arith.len, WCF_ARITH);
                        return close + 2;
                }
                size_t close = 0;
                command* nullable ast = NULL;
                /* reuse the AST from the boundary scan / scope cache */
                size_t rlen = 0;
                command* nullable rast = NULL;
                if (sub_ref_at(c, (size_t)(s - c->wbase), 0, &rlen, &rast)) {
                        word_part* nonnull part = cw_emit(c, WE_CMDSUB);
                        part->u.cmdsub.ast = rast;
                        return s + rlen;
                }
                int ok = parse_sub_ast(p, s, (size_t)(end - s), 2, &close, 0, &ast);
                if (ok == SUB_PARSE_OK) {
                        word_part* nonnull part = cw_emit(c, WE_CMDSUB);
                        part->u.cmdsub.ast = ast;
                        return s + close + 1;
                }
                token t = p->tok;
                if (ok == SUB_PARSE_MORE)
                        t.type = TOK_EOF; /* mark it incomplete */
                perror_tok(p, &t, "syntax error near unexpected end of file");
        }

        if (n == '{' && s + 2 < end && funsub_char((unsigned char)s[2])) {
                /* ${ command; }: command substitution */
                size_t inner = s[2] == '|' ? 3 : 2;
                size_t close = 0;
                command* nullable ast = NULL;
                /* reuse the AST from the boundary scan / scope cache */
                size_t rlen = 0;
                command* nullable rast = NULL;
                if (sub_ref_at(c, (size_t)(s - c->wbase), 3, &rlen, &rast)) {
                        word_part* nonnull part = cw_emit(c, WE_CMDSUB);
                        part->u.cmdsub.ast = rast;
                        part->nofork = 1;
                        if (s[2] == '|')
                                part->valsub = 1;
                        return s + rlen;
                }
                if (parse_sub_ast_funsub(p, s, (size_t)(end - s), inner, &close, &ast) ==
                    SUB_PARSE_OK) {
                        word_part* nonnull part = cw_emit(c, WE_CMDSUB);
                        part->u.cmdsub.ast = ast;
                        part->nofork = 1;
                        if (s[2] == '|')
                                part->valsub = 1;
                        return s + close + 1;
                }
        }
        if (n == '{') {
                int derr = 0;
                const char* nonnull close = scan_dolbrace(s + 2, end, &derr);
                if (derr)
                        perror_tok(p, &p->tok, "bad substitution: no closing '}'");
                size_t inner_len = (size_t)((close - 1) - (s + 2));
                word_part* nonnull part = cw_emit(c, WE_PARAM);
                char* nonnull text = arena_strndup(p->a, s + 2, inner_len);
                SH_PARAM_REF pr;
                sh_param_parse(text, inner_len, &pr);
                if (pr.overflow)
                        perror_tok(p, &p->tok, "bad substitution: ${%s}", text);
                char op[3] = {0};
                size_t ai = sh_param_op(text, inner_len, pr.op_start, op);
                int op_pos = pr.op_start < inner_len;
                int names = pr.indirect && !pr.has_sub && op_pos && pr.op_start + 1 == inner_len &&
                            (text[pr.op_start] == '@' || text[pr.op_start] == '*');
                int bad = inner_len == 0 || !pr.name[0] || (op_pos && !op[0] && !names) ||
                          (pr.length && op_pos);
                param_op pop = POP_NONE;
                unsigned at_char = 0;
                if (names) {
                        pop = text[pr.op_start] == '@' ? POP_NAMES_AT : POP_NAMES_STAR;
                } else if (!bad && op[0]) {
                        if (!strcmp(op, ":-"))
                                pop = POP_DEFAULT_COLON;
                        else if (!strcmp(op, "-"))
                                pop = POP_DEFAULT;
                        else if (!strcmp(op, ":="))
                                pop = POP_ASSIGN_COLON;
                        else if (!strcmp(op, "="))
                                pop = POP_ASSIGN;
                        else if (!strcmp(op, ":?"))
                                pop = POP_ERROR_COLON;
                        else if (!strcmp(op, "?"))
                                pop = POP_ERROR;
                        else if (!strcmp(op, ":+"))
                                pop = POP_ALT_COLON;
                        else if (!strcmp(op, "+"))
                                pop = POP_ALT;
                        else if (!strcmp(op, "##"))
                                pop = POP_STRIP_PREFIX_LONG;
                        else if (!strcmp(op, "#"))
                                pop = POP_STRIP_PREFIX;
                        else if (!strcmp(op, "%%"))
                                pop = POP_STRIP_SUFFIX_LONG;
                        else if (!strcmp(op, "%"))
                                pop = POP_STRIP_SUFFIX;
                        else if (!strcmp(op, "//"))
                                pop = POP_SUBST_ALL;
                        else if (!strcmp(op, "/#"))
                                pop = POP_SUBST_PREFIX;
                        else if (!strcmp(op, "/%"))
                                pop = POP_SUBST_SUFFIX;
                        else if (!strcmp(op, "/"))
                                pop = POP_SUBST;
                        else if (!strcmp(op, ":"))
                                pop = POP_SLICE;
                        else if (!strcmp(op, "^^"))
                                pop = POP_UPPER_ALL;
                        else if (!strcmp(op, "^"))
                                pop = POP_UPPER_1;
                        else if (!strcmp(op, ",,"))
                                pop = POP_LOWER_ALL;
                        else if (!strcmp(op, ","))
                                pop = POP_LOWER_1;
                        else if (op[0] == '@') {
                                pop = POP_AT_TRANSFORM;
                                at_char = (unsigned char)op[1];
                        } else
                                bad = 1;
                }
                if (bad) {
                        part->u.param.op = POP_BAD;
                        part->u.param.target = text;
                        part->u.param.u.word = NULL;
                        return close;
                }
                part->u.param.op = pop;
                part->u.param.has_sub = (unsigned)pr.has_sub;
                part->u.param.length = (unsigned)pr.length;
                part->u.param.indirect = (unsigned)pr.indirect;
                part->u.param.at_char = at_char;
                if (pr.has_sub) {
                        size_t nl = strlen(pr.name);
                        size_t sl = strlen(pr.sub);
                        char* nonnull t = arena_alloc(p->a, nl + 1 + sl + 1);
                        memcpy(t, pr.name, nl + 1);
                        memcpy(t + nl + 1, pr.sub, sl + 1);
                        part->u.param.target = t;
                } else {
                        part->u.param.target = arena_strdup(p->a, pr.name);
                }
                part->u.param.u.word = NULL;
                if (op[0]) {
                        const char* nonnull arg = text + ai;
                        size_t arglen = inner_len - ai;
                        int wflags = WCF_TILDE | WCF_PROCSUB | WCF_PARAM_ARG;
                        /* inside double quotes single quotes stay literal
                         * in a ${...} word, but not in a pattern or the
                         * '?' error message (bash keeps them in - = +) */
                        char which = (op[0] == ':' && op[1]) ? op[1] : op[0];
                        if (c->in_dq && strchr("-=+", which))
                                wflags |= WCF_PARAM_DQWORD;
                        if (pop == POP_SLICE) {
                                int colon = sh_param_slice_colon(text, inner_len, ai);
                                param_slice* nonnull sl = arena_alloc(p->a, sizeof(*sl));
                                if (colon < 0) {
                                        sl->off = arena_strndup(p->a, arg, arglen);
                                        sl->len = NULL;
                                        sl->ir_off = compile_word(p, sl->off, strlen(sl->off), WCF_ARITH);
                                        sl->ir_len = NULL;
                                } else {
                                        sl->off = arena_strndup(p->a, arg, (size_t)colon - ai);
                                        sl->len = arena_strndup(p->a, text + colon + 1,
                                                                inner_len - (size_t)colon - 1);
                                        sl->ir_off = compile_word(p, sl->off, strlen(sl->off), WCF_ARITH);
                                        sl->ir_len = compile_word(p, sl->len, strlen(sl->len), WCF_ARITH);
                                }
                                part->u.param.u.slice = sl;
                        } else if (op[0] == '/') {
                                size_t split = SIZE_MAX;
                                int depth2 = 0;
                                const char* nonnull aend = arg + arglen;
                                for (const char* nullable t = arg; t < aend;) {
                                        char ch2 = *t;
                                        if (ch2 == '\\' && t + 1 < aend) {
                                                t += 2;
                                                continue;
                                        }
                                        if (ch2 == '\'') {
                                                t = scan_skip_sq(t, aend);
                                                continue;
                                        }
                                        if (ch2 == '"') {
                                                t = scan_skip_dq(t, aend);
                                                continue;
                                        }
                                        if (ch2 == '`') {
                                                t = scan_skip_bt(t, aend);
                                                continue;
                                        }
                                        if (ch2 == '$') {
                                                const char* nonnull q2 = scan_skip_dollar(t, aend);
                                                if (q2 > t) {
                                                        t = q2;
                                                        continue;
                                                }
                                        }
                                        if (ch2 == '[') {
                                                depth2++;
                                        } else if (ch2 == ']') {
                                                depth2--;
                                        } else if (ch2 == '/' && depth2 == 0) {
                                                split = (size_t)(t - arg);
                                                break;
                                        }
                                        t++;
                                }
                                size_t plen = split == SIZE_MAX ? arglen : split;
                                param_subst* nonnull ps = arena_alloc(p->a, sizeof(*ps));
                                ps->pat = compile_word(p, arg, plen, WCF_TILDE | WCF_PROCSUB | WCF_PARAM_ARG);
                                ps->repl = split == SIZE_MAX
                                               ? NULL
                                               : compile_word(p, arg + split + 1, arglen - split - 1,
                                                              WCF_TILDE | WCF_PROCSUB | WCF_REPL);
                                part->u.param.u.subst = ps;
                        } else if (param_op_takes_word(op)) {
                                if ((op[0] == '^' || op[0] == ',') && arglen == 0)
                                        part->u.param.u.word = NULL;
                                else
                                        part->u.param.u.word = compile_word(p, arg, arglen, wflags);
                        }
                }
                return close;
        }

        if (n == '\'' && !(c->flags & WCF_ARITH) && (!c->in_dq || (c->flags & WCF_PARAM_DQWORD))) {
                const char* nullable q = NULL;
                char* nonnull dec = ansi_c_decode(s + 2, end, &q);
                word_part* nonnull part = cw_emit(c, WE_ANSI_C);
                part->quoted = 1;
                part->u.ansi_c.text = arena_strdup(p->a, dec);
                if (!dec[0])
                        c->w->explicit_empty = 1;
                free(dec);
                return q;
        }

        if (n == '"' && !c->in_dq) {
                const char* nonnull q = scan_skip_dq(s + 1, end);
                const char* nonnull ce = (q > s + 2 && q <= end && q[-1] == '"') ? q - 1 : q;
                int save = c->in_dq;
                c->in_dq = 1;
                compile_range(c, s + 2, ce);
                c->in_dq = save;
                return q;
        }

        if (isdigit((unsigned char)n) || strchr("@*#?-$!", n) ||
            isalpha((unsigned char)n) || n == '_') {
                const char* nonnull q = s + 1;
                if (isalpha((unsigned char)n) || n == '_') {
                        while (q < end && (isalnum((unsigned char)*q) || *q == '_'))
                                q++;
                } else {
                        q = s + 2;
                }
                word_part* nonnull part = cw_emit(c, WE_PARAM);
                size_t nlen = (size_t)(q - (s + 1));
                part->u.param.op = POP_NONE;
                part->u.param.target = arena_strndup(p->a, s + 1, nlen);
                part->u.param.u.word = NULL;
                return q;
        }

        cw_lit(c, "$", 1, c->in_dq);
        return s + 1;
}

static const char* nonnull compile_backtick(cwctx* nonnull c, const char* nonnull s, const char* nonnull end)
{
        const char* nonnull q = scan_skip_bt(s, end);
        if (!(q > s + 1 && q <= end && q[-1] == '`'))
                perror_tok(c->p, &c->p->tok, "unexpected EOF while looking for matching ``'");
        const char* nonnull ce = q - 1;
        int strip_quote = c->in_dq && !(c->flags & (WCF_HEREDOC | WCF_PARAM_DQWORD));
        strbuf b;
        sb_init(&b);
        for (const char* nonnull t = s + 1; t < ce; t++) {
                if (*t == '\\' && t + 1 < ce &&
                    (t[1] == '$' || t[1] == '`' || t[1] == '\\' ||
                     (strip_quote && t[1] == '"'))) {
                        sb_putc(&b, t[1]);
                        t++;
                } else {
                        sb_putc(&b, *t);
                }
        }
        char* nonnull code = sb_finish(&b);
        size_t close = 0;
        command* nullable ast = NULL;
        if (parse_sub_ast(c->p, code, strlen(code), 0, &close, 1, &ast) != SUB_PARSE_OK)
                perror_tok(c->p, &c->p->tok, "syntax error near unexpected end of file");
        word_part* nonnull part = cw_emit(c, WE_BACKTICK);
        part->u.cmdsub.ast = ast;
        free(code);
        return q;
}

static const char* nonnull compile_procsub(cwctx* nonnull c, const char* nonnull s, const char* nonnull end)
{
        int dir = *s == '>' ? 1 : 0;
        size_t close = 0;
        command* nullable ast = NULL;
        /* reuse the AST from the boundary scan / scope cache */
        size_t rlen = 0;
        command* nullable rast = NULL;
        if (sub_ref_at(c, (size_t)(s - c->wbase), dir ? 2 : 1, &rlen, &rast)) {
                word_part* nonnull part = cw_emit(c, WE_PROCSUB);
                part->u.procsub.direction = dir;
                part->u.procsub.ast = rast;
                return s + rlen;
        }
        int ok = parse_sub_ast(c->p, s, (size_t)(end - s), 2, &close, 0, &ast);
        if (ok == SUB_PARSE_OK) {
                word_part* nonnull part = cw_emit(c, WE_PROCSUB);
                part->u.procsub.direction = dir;
                part->u.procsub.ast = ast;
                return s + close + 1;
        }
        token t = c->p->tok;
        if (ok == SUB_PARSE_MORE)
                t.type = TOK_EOF;
        perror_tok(c->p, &t, "syntax error near unexpected end of file");
}

/* bytes compile_range handles outside of its ordinary run: expansions,
 * quotes and escapes, plus the context-sensitive ones. Conservative: a
 * byte that is only sometimes special still stops the run. */
static int compile_special(unsigned char ch, int flags, int in_dq)
{
        if (ch == '\\' || ch == '\'' || ch == '"' || ch == '`' || ch == '$')
                return 1;
        if (!in_dq && (flags & WCF_PROCSUB) && (ch == '<' || ch == '>'))
                return 1;
        if (!in_dq && (flags & WCF_TILDE) && ch == '~')
                return 1;
        if ((flags & (WCF_ASSIGN | WCF_LIKELY_ASSIGN)) && (ch == ':' || ch == '='))
                return 1;
        return 0;
}

static void compile_range_impl(cwctx* nonnull c, const char* nonnull s, const char* nonnull end);

static void compile_range(cwctx* nonnull c, const char* nonnull s, const char* nonnull end)
{
        if (c->rec >= 512) {
                c->p->err.kind = PERR_NESTING;
                perror_tok(c->p, &c->p->tok, "maximum nesting level (512) exceeded");
        }
        c->rec++;
        compile_range_impl(c, s, end);
        c->rec--;
}

static void compile_range_impl(cwctx* nonnull c, const char* nonnull s, const char* nonnull end)
{
        while (s < end) {
                char ch = *s;
                if ((c->flags & WCF_HEREDOC) && ch == '\\') {
                        /* only $, `, \ and newline are escapable here */
                        if (s + 1 >= end) {
                                cw_lit(c, "\\", 1, 1);
                                s++;
                        } else {
                                char n = s[1];
                                if (n == '$' || n == '`' || n == '\\') {
                                        cw_lit(c, &n, 1, 1);
                                        s += 2;
                                } else if (n == '\n') {
                                        s += 2;
                                } else {
                                        cw_lit(c, "\\", 1, 1);
                                        s++;
                                }
                        }
                        c->tilde_next = 0;
                        continue;
                }
                if (ch == '\\') {
                        if (s + 1 >= end) {
                                cw_lit(c, "\\", 1, c->in_dq);
                                s++;
                                continue;
                        }
                        char n = s[1];
                        if (n == '\n') {
                                s += 2;
                                continue;
                        }
                        if (c->flags & WCF_REPL) {
                                /* replacement: expanded like a word, then
                                 * strcreplace() handles \& and \\ */
                                if (n == '&' || n == '\\') {
                                        cw_lit(c, "\\", 1, 0);
                                        cw_lit(c, &n, 1, 0);
                                } else {
                                        cw_lit(c, &n, 1, 0);
                                }
                                s += 2;
                                c->tilde_next = 0;
                                continue;
                        }
                        if ((c->flags & WCF_PARAM_ARG) && n == '}') {
                                /* a backslash escaping '}' inside ${...} is removed
                                 * (bash Q_DOLBRACE), quoted or not */
                                cw_lit(c, &n, 1, 1);
                                s += 2;
                                c->tilde_next = 0;
                                continue;
                        }
                        if (!c->in_dq && (c->flags & WCF_PARAM_ARG) && !strchr("$`\\}", n)) {
                                /* inside ${...} a backslash is literal unless it
                                 * quotes one of $ ` \ } (to be consumed later,
                                 * e.g. by printf %b or pattern matching) */
                                cw_lit(c, "\\", 1, 0);
                                cw_lit(c, &n, 1, 0);
                                s += 2;
                                c->tilde_next = 0;
                                continue;
                        }
                        if (c->in_dq || (c->flags & WCF_ARITH)) {
                                if (n == '$' || n == '`' || n == '"' || n == '\\') {
                                        cw_lit(c, &n, 1, 1);
                                        s += 2;
                                } else {
                                        cw_lit(c, "\\", 1, 1);
                                        s++;
                                }
                        } else {
                                cw_lit(c, &n, 1, 1);
                                s += 2;
                        }
                        c->tilde_next = 0;
                        continue;
                }
                if (!c->in_dq && ch == '\'' && !(c->flags & WCF_ARITH)) {
                        const char* nonnull q = scan_skip_sq(s, end);
                        const char* nonnull ce = (q > s + 1 && q <= end && q[-1] == '\'') ? q - 1 : q;
                        cw_lit(c, s + 1, (size_t)(ce - (s + 1)), 1);
                        if (ce == s + 1)
                                c->w->explicit_empty = 1;
                        s = q;
                        c->tilde_next = 0;
                        continue;
                }
                if (ch == '"' && !(c->flags & WCF_HEREDOC)) {
                        const char* nonnull q = scan_skip_dq(s, end);
                        const char* nonnull ce = (q > s + 2 && q <= end && q[-1] == '"') ? q - 1 : q;
                        int save = c->in_dq;
                        c->in_dq = 1;
                        compile_range(c, s + 1, ce);
                        c->in_dq = save;
                        if (ce == s + 1)
                                c->w->explicit_empty = 1;
                        s = q;
                        c->tilde_next = 0;
                        continue;
                }
                if (ch == '`') {
                        s = compile_backtick(c, s, end);
                        c->tilde_next = 0;
                        continue;
                }
                if (ch == '$') {
                        s = compile_dollar(c, s, end);
                        c->tilde_next = 0;
                        continue;
                }
                if (!c->in_dq && (c->flags & WCF_PROCSUB) && (ch == '<' || ch == '>') &&
                    s + 1 < end && s[1] == '(') {
                        s = compile_procsub(c, s, end);
                        c->tilde_next = 0;
                        continue;
                }
                if (!c->in_dq && ch == '~' && c->tilde_next && (c->flags & WCF_TILDE)) {
                        const char* nonnull q = s + 1;
                        int like = (c->flags & WCF_LIKELY_ASSIGN) != 0;
                        while (q < end && *q != '/' && *q != ':' &&
                               !(like && *q == '=' && q + 1 < end && q[1] == '~'))
                                q++;
                        int plain = 1;
                        for (const char* r = s + 1; r < q; r++)
                                if (strchr("\\'\"$`", *r)) {
                                        plain = 0;
                                        break;
                                }
                        if (!plain) {
                                /* quoted/expanded tilde prefix: not a tilde */
                                cw_lit(c, "~", 1, c->in_dq);
                                s++;
                                c->tilde_next = 0;
                                continue;
                        }
                        word_part* nonnull part = cw_emit(c, WE_TILDE);
                        part->u.tilde.text = arena_strndup(c->p->a, s, (size_t)(q - s));
                        c->tilde_eq_next = like && q < end && *q == '=' && q + 1 < end && q[1] == '~';
                        s = q;
                        c->tilde_next = 0;
                        continue;
                }
                /* ordinary run: consecutive literal bytes merge in the
                 * literal buffer anyway, so emit them in one call */
                const char* nonnull run = s;
                while (s < end && !compile_special((unsigned char)*s, c->flags, c->in_dq))
                        s++;
                if (s > run) {
                        cw_lit(c, run, (size_t)(s - run), c->in_dq);
                        c->tilde_next = 0;
                        continue;
                }
                /* a byte the cases above left over: ':' / '=' (assignment
                 * tilde context) or a quote-like byte that is ordinary here
                 * (e.g. '"' in a heredoc) */
                cw_lit(c, s, 1, c->in_dq);
                if (c->flags & WCF_ASSIGN) {
                        c->tilde_next = (ch == ':' || ch == '=');
                } else if (c->flags & WCF_LIKELY_ASSIGN) {
                        if (ch == ':') {
                                c->tilde_next = 1;
                        } else if (ch == '=') {
                                if (c->tilde_eq_next) {
                                        c->tilde_next = 1;
                                } else if (!c->assign_eq_seen) {
                                        c->assign_eq_seen = 1;
                                        c->tilde_next = 1;
                                } else {
                                        c->tilde_next = 0;
                                }
                                c->tilde_eq_next = 0;
                        } else {
                                c->tilde_next = 0;
                        }
                } else {
                        c->tilde_next = 0;
                }
                s++;
        }
}

static word* nonnull compile_word_impl(parser* nonnull p, const char* nonnull text, size_t len, int flags)
{
        int in_dq = (flags & (WCF_HEREDOC | WCF_PARAM_DQWORD)) ? 1 : 0;
        if (len > 0) {
                size_t i = 0;
                while (i < len && !cw_special_tbl[(unsigned char)text[i]])
                        i++;
                if (i == len) {
                        /* one literal part in a single arena allocation */
                        size_t poff = (sizeof(word) + _Alignof(word_part) - 1) &
                                      ~(_Alignof(word_part) - 1);
                        size_t toff = poff + sizeof(word_part);
                        unsigned char* nonnull mem = arena_alloc(p->a, toff + len + 1);
                        word* nonnull w = (word*)(void*)mem;
                        memset(w, 0, sizeof(*w));
                        word_part* nonnull part = (word_part*)(void*)(mem + poff);
                        memset(part, 0, sizeof(*part));
                        char* nonnull txt = (char*)(void*)(mem + toff);
                        memcpy(txt, text, len);
                        txt[len] = '\0';
                        w->text = txt;
                        part->type = WE_LITERAL;
                        part->quoted = (unsigned)in_dq;
                        part->u.lit.text = txt;
                        part->u.lit.len = len;
                        w->parts = part;
                        return w;
                }
        }
        if ((flags & WCF_TILDE) && !(flags & (WCF_ASSIGN | WCF_PARAM_ARG | WCF_HEREDOC | WCF_REPL)) &&
            word_assignment_eq_n(text, len))
                flags |= WCF_LIKELY_ASSIGN;
        word* nonnull w = arena_alloc(p->a, sizeof(*w));
        memset(w, 0, sizeof(*w));
        w->text = arena_strndup(p->a, text, len);
        size_t i = 0;
        while (i < len && !compile_special((unsigned char)text[i], flags, in_dq))
                i++;
        if (i == len && len > 0) {
                /* nothing to expand, split or unquote: one literal part
                 * (the text copy serves both the word and the part) */
                word_part* nonnull part = arena_alloc(p->a, sizeof(*part));
                memset(part, 0, sizeof(*part));
                part->type = WE_LITERAL;
                part->quoted = (unsigned)in_dq;
                part->u.lit.text = w->text;
                part->u.lit.len = len;
                w->parts = part;
                return w;
        }
        cwctx c = {
            .p = p,
            .w = w,
            .tail = &w->parts,
            .in_dq = in_dq,
            .flags = flags,
            .tilde_next = (flags & WCF_TILDE) ? 1 : 0,
            .assign_eq_seen = 0,
            .tilde_eq_next = 0,
            .wbase = text,
            .wlen = len,
            .sub_base = SIZE_MAX,
            .src_id = 0,
            .src_base = SIZE_MAX,
        };
        /* token refs/scope entries only apply to spans of the token text
         * itself: brace alternatives, ${...} arguments and heredoc bodies
         * are copies */
        if (p->tok.text) {
                uintptr_t tb = (uintptr_t)p->tok.text;
                uintptr_t q = (uintptr_t)text;
                size_t tl = strlen(p->tok.text);
                if (q >= tb && q <= tb + tl && len <= tb + tl - q) {
                        if (p->tok.nsubs) {
                                c.subs = p->tok.subs;
                                c.nsubs = p->tok.nsubs;
                                c.sub_base = (size_t)(q - tb);
                        }
                        if (p->lx.src) {
                                c.src_id = p->lx.src->id;
                                c.src_base = p->lx.start + p->tok.start + (size_t)(q - tb);
                        }
                }
        }
        sb_init(&c.lit);
        compile_range(&c, text, text + len);
        cw_flush(&c);
        sb_free(&c.lit);
        return w;
}

static word* nonnull compile_word(parser* nonnull p, const char* nonnull text, size_t len, int flags)
{
        int lim = p->nest_max < 512 ? p->nest_max : 512;
        if (p->word_depth >= lim) {
                p->err.kind = PERR_NESTING;
                perror_tok(p, &p->tok, "maximum nesting level (%d) exceeded", lim);
        }
        p->word_depth++;
        word* nonnull w = compile_word_impl(p, text, len, flags);
        p->word_depth--;
        return w;
}

/* ---------- entry ---------- */

/* shared init: the caller sets the input slice and starts lexing */
static void parser_init_common(parser* nonnull p, arena* nonnull a, int base_line, int extglob,
                               sub_table* nullable subs)
{
        memset(p, 0, sizeof(*p));
        p->a = a;
        p->jb_cur = &p->jb;
        p->subs = subs; /* before the first token is read */
        p->braceexpand = 1;
        p->shell_braceexpand = 1;
        p->nest_max = 5000;
        p->lexer_mask = TOK_DEFAULT | TOK_CMD_START;
        p->term_mask = TOK_DEFAULT;
        p->lx.a = a;
        p->lx.line = base_line > 1 ? base_line : 1; /* line numbers inherit from the caller */
        p->lx.extglob = extglob;
        p->lx.owner = p;
}

/* nested parser on P's live input, starting at START */
static void parser_init_sub(parser* nonnull p, parser* nonnull parent, size_t start, int extglob)
{
        parser_init_common(p, parent->a, 1, extglob, parent->subs);
        p->lx.src = parent->lx.src;
        p->lx.start = parent->lx.start + start;
        p->lx.len = parent->lx.len - start;
        p->braceexpand = parent->shell_braceexpand;
        p->shell_braceexpand = parent->shell_braceexpand;
        p->al.enabled = parent->al.enabled;
        p->al.lookup = parent->al.lookup;
        p->lx.alias_check = parent->lx.alias_check;
        p->subst_term = parent->subst_term;
        p->posix = parent->posix;
        parser_inherit_nest(p, parent);
        next_token(p);
}

/* setjmp in its own frame: P and OK stay defined after a longjmp */
static word* nullable compile_word_catch(parser* nonnull p, const char* nonnull text, size_t len, int flags,
                                         int* nonnull ok)
{
        if (setjmp(p->jb) == 0) {
                *ok = 1;
                return compile_word(p, text, len, flags);
        }
        return NULL;
}

void parser_init_at(parser* nonnull p, arena* nonnull a, const char* nonnull input, size_t len, int base_line,
                    int extglob, sub_table* nullable subs)
{
        parser_init_common(p, a, base_line, extglob, subs);
        p->local_src = (parse_input){.s = (char*)input, .len = len, .cap = len, .a = a,
                                     .id = input_new_id(), .eof = 1};
        p->lx.src = &p->local_src;
        p->lx.start = 0;
        p->lx.len = len;
        next_token(p);
}

void parser_init_pi(parser* nonnull p, arena* nonnull a, parse_input* nonnull src,
                    size_t start, int base_line, int extglob, sub_table* nullable subs)
{
        parser_init_common(p, a, base_line, extglob, subs);
        if (!src->id)
                src->id = input_new_id();
        if (!src->fetch)
                src->eof = 1;
        p->lx.src = src;
        p->lx.start = start;
        p->lx.len = src->len - start;
        next_token(p);
}

int parser_alias_pending(const parser* nonnull p)
{
        return p->al.n > 0 && p->al.stack[p->al.n - 1].end > p->tok.start;
}

void parser_enable_alias(parser* nonnull p, int expand, const char* nullable (*nullable lookup)(const char* nonnull name))
{
        p->al.enabled = expand;
        p->al.lookup = lookup;
        p->lx.alias_check = expand && lookup ? alias_try : NULL;
        if (!expand || !lookup || p->tok.type == TOK_EOF || p->tok.type == TOK_NONE)
                return;
        /* the first token was read before the alias state existed */
        p->have_peek = 0;
        p->lx.pos = p->tok.start;
        p->lx.line_pos = p->tok.start;
        p->lx.last_tok = TOK_NONE;
        next_token(p);
}

word* nullable parser_compile_string_word(arena* nonnull a, const char* nonnull text, size_t len, int extglob,
                                          int shell_braceexpand, int flags, int* nonnull ok)
{
        arena_checkpoint cp = arena_save(a);
        sub_table subs = {0};
        parser p;
        parser_init_at(&p, a, text, len, 1, extglob, &subs);
        p.no_error_output = 1;
        p.braceexpand = 0;
        p.shell_braceexpand = shell_braceexpand;
        /* the whole text is one word */
        p.tok.type = TOK_WORD;
        p.tok.text = (char*)text;
        p.tok.start = 0;
        p.tok.end = len;
        p.tok.line = 1;
        p.tok.quoted = 0;
        p.tok.subs = NULL;
        p.tok.nsubs = 0;
        p.have_peek = 0;
        *ok = 0;
        word* nullable w = compile_word_catch(&p, text, len, flags, ok);
        sub_table_destroy(&subs); /* only needed while compiling */
        if (!*ok)
                arena_restore(a, cp);
        return w;
}

word_list* nullable parser_parse_array_rhs(arena* nonnull a, const char* nonnull rhs,
                                           size_t len, int extglob, int* nonnull ok)
{
        arena_checkpoint cp = arena_save(a);
        size_t plen = len + 2;
        char* nonnull buf = xmalloc(plen + 1);
        memcpy(buf, "x=", 2);
        memcpy(buf + 2, rhs, len);
        buf[plen] = '\0';
        sub_table subs = {0};
        parser p;
        parser_init_at(&p, a, buf, plen, 1, extglob, &subs);
        p.no_error_output = 1;
        command* nullable c = parse_script(&p);
        sub_table_destroy(&subs);
        int good = c && c->type == CMD_SIMPLE && !c->redirs && c->u.simple.elems &&
                   !c->u.simple.elems->next && c->u.simple.elems->type == ELEM_ARRAY &&
                   c->u.simple.elems->u.arr.name && !strcmp(c->u.simple.elems->u.arr.name, "x") &&
                   !c->u.simple.elems->u.arr.append;
        word_list* nullable vals = good ? c->u.simple.elems->u.arr.values : NULL;
        free(buf);
        *ok = good ? 1 : 0;
        if (!good) {
                arena_restore(a, cp);
                return NULL;
        }
        return vals;
}

command* nullable parse_script(parser* nonnull p)
{
        NEST_SCOPE(p);
        if (setjmp(p->jb))
                return NULL;
        command* nullable c = parse_list(p, NULL);
        if (p->tok.type != TOK_EOF)
                perror_tok(p, &p->tok, "syntax error near unexpected %s", tok_name(&p->tok));
        resolve_heredocs(p);
        return c;
}

const char* nonnull parser_error(const parser* nonnull p)
{
        return p->err.msg[0] ? p->err.msg : "syntax error";
}
