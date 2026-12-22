// vim: set sw=8 ts=8 et:
#include "lexer.h"

#define skip_sq scan_skip_sq
#define skip_dq scan_skip_dq
#define skip_bt scan_skip_bt
#define skip_dollar scan_skip_dollar
#define skip_group scan_skip_group

static int is_meta(char c)
{
        return c == ' ' || c == '\t' || c == '\n' || c == ';' || c == '&' ||
               c == '|' || c == '(' || c == ')' || c == '<' || c == '>';
}

/* did a quoted run starting at P and ending at Q actually close? Q == END
 * happens both when the closing quote is the last byte and when it is
 * missing; the opener itself must not count as the closer. */
static int quote_ended(const char* p, const char* q, const char* end, char close)
{
        return q < end || (end > p + 1 && end[-1] == close);
}

/* bytes that end the ordinary fast path of a word */
static const unsigned char word_stop[256] = {
    [' '] = 1,
    ['\t'] = 1,
    ['\n'] = 1,
    [';'] = 1,
    ['&'] = 1,
    ['|'] = 1,
    ['('] = 1,
    [')'] = 1,
    ['<'] = 1,
    ['>'] = 1,
    ['\\'] = 1,
    ['\''] = 1,
    ['"'] = 1,
    ['`'] = 1,
    ['$'] = 1,
};

/* reserved words, classified only when the current masks ask for them */
static const struct keyword_entry {
        const char* kw;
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

const char* token_keyword_text(token_type t)
{
        for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++)
                if (keywords[i].tok == t)
                        return keywords[i].kw;
        return NULL;
}

/* keyword comparison ignoring \\<newline> continuations */
static int keyword_matches(const char* text, const char* kw)
{
        while (*text && *kw) {
                if (*text == '\\' && text[1] == '\n') {
                        text += 2;
                        continue;
                }
                if (*text != *kw)
                        return 0;
                text++;
                kw++;
        }
        while (*text == '\\' && text[1] == '\n')
                text += 2;
        return *text == 0 && *kw == 0;
}

/* same comparison for a span that is not NUL-terminated */
int keyword_span_matches(const char* text, size_t len, const char* kw)
{
        const char* end = text + len;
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

/* is an assignment word acceptable after T? (subset of bash's rule) */
static int assign_ok_after(token_type t)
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
        default:
                return 0;
        }
}

static const char* scan_word_end(lexer* lx, const char* p, const char* end)
{
        const char* wstart = p;
        while (p < end) {
                unsigned char c = (unsigned char)*p;
                if (!word_stop[c]) {
                        if (c == '[' && assign_ok_after(lx->last_tok)) {
                                /* name[sub]=: the subscript may contain blanks */
                                int ident = p > wstart &&
                                            (isalpha((unsigned char)*wstart) || *wstart == '_');
                                for (const char* t = wstart; ident && t < p; t++)
                                        if (!(isalnum((unsigned char)*t) || *t == '_'))
                                                ident = 0;
                                if (ident) {
                                        const char* q = p + 1;
                                        int depth = 1;
                                        while (q < end && depth > 0) {
                                                char d = *q;
                                                if (d == '\\' && q + 1 < end) {
                                                        q += 2;
                                                        continue;
                                                }
                                                if (d == '\'') {
                                                        q = scan_skip_sq(q, end);
                                                        continue;
                                                }
                                                if (d == '"') {
                                                        q = scan_skip_dq(q, end);
                                                        continue;
                                                }
                                                if (d == '[')
                                                        depth++;
                                                else if (d == ']')
                                                        depth--;
                                                if (depth > 0)
                                                        q++;
                                        }
                                        if (depth == 0 && q + 1 < end &&
                                            (q[1] == '=' || (q[1] == '+' && q + 2 < end &&
                                                             q[2] == '='))) {
                                                p = q + 1;
                                                continue;
                                        }
                                }
                        }
                        if (lx->extglob && (c == '?' || c == '*' || c == '+' || c == '@' || c == '!') &&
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
                        size_t start = (size_t)(p - lx->input);
                        size_t r = lx->scan_cmdsub ? lx->scan_cmdsub(lx->owner, start) : 0;
                        if (r > start && r <= lx->len) {
                                p = lx->input + r;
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
                        const char* q = scan_skip_sq(p, end);
                        if (!quote_ended(p, q, end, '\''))
                                lx->error = 1;
                        p = q;
                } else if (c == '"') {
                        const char* q = scan_skip_dq(p, end);
                        /* register command substitutions inside the quotes:
                         * the dq scanner finds the end without the hook */
                        for (const char* t = p + 1; t + 1 < q;) {
                                if (*t == '\\') {
                                        t += 2;
                                        continue;
                                }
                                if (*t == '$' && t[1] == '(' &&
                                    !(t + 2 < q && t[2] == '(') && lx->scan_cmdsub) {
                                        size_t start = (size_t)(t - lx->input);
                                        size_t r = lx->scan_cmdsub(lx->owner, start);
                                        if (r > start && r <= lx->len) {
                                                t = lx->input + r;
                                                continue;
                                        }
                                }
                                if (*t == '`') {
                                        t = scan_skip_bt(t, q);
                                        continue;
                                }
                                t++;
                        }
                        if (!quote_ended(p, q, end, '"'))
                                lx->error = 1;
                        p = q;
                } else if (c == '`') {
                        const char* q = scan_skip_bt(p, end);
                        if (!quote_ended(p, q, end, '`'))
                                lx->error = 1;
                        p = q;
                } else if (c == '$') {
                        if (p + 2 < end && p[1] == '{' && funsub_char((unsigned char)p[2]) &&
                            lx->scan_funsub) {
                                size_t start = (size_t)(p - lx->input);
                                size_t r = lx->scan_funsub(lx->owner, start);
                                if (r > start && r <= lx->len) {
                                        p = lx->input + r;
                                        continue;
                                }
                        }
                        if (p + 1 < end && p[1] == '(' && !(p + 2 < end && p[2] == '(') &&
                            lx->scan_cmdsub) {
                                size_t start = (size_t)(p - lx->input);
                                size_t r = lx->scan_cmdsub(lx->owner, start);
                                if (r > start && r <= lx->len) {
                                        p = lx->input + r;
                                        continue;
                                }
                        }
                        const char* d = scan_skip_dollar(p, end);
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

void lexer_init(lexer* lx, arena* a, const char* input, size_t len)
{
        memset(lx, 0, sizeof(*lx));
        lx->a = a;
        lx->input = input;
        lx->len = len;
        lx->line = 1;
}

static void update_line(lexer* lx, size_t tok_start)
{
        for (size_t i = lx->line_pos; i < tok_start; i++)
                if (lx->input[i] == '\n')
                        lx->line++;
        lx->line_pos = tok_start;
}

static void hd_push(lexer* lx, heredoc_spec spec)
{
        if (lx->hd_len == lx->hd_cap) {
                lx->hd_cap = lx->hd_cap ? lx->hd_cap * 2 : 4;
                lx->hd = xrealloc(lx->hd, lx->hd_cap * sizeof(*lx->hd));
        }
        lx->hd[lx->hd_len++] = spec;
}

static void hd_body_push(lexer* lx, char* body)
{
        if (lx->hd_bodies_len == lx->hd_bodies_cap) {
                lx->hd_bodies_cap = lx->hd_bodies_cap ? lx->hd_bodies_cap * 2 : 4;
                lx->hd_bodies = xrealloc(lx->hd_bodies, lx->hd_bodies_cap * sizeof(char*));
        }
        lx->hd_bodies[lx->hd_bodies_len++] = body;
}

static char* quote_remove(arena* a, const char* raw)
{
        strbuf b;
        sb_init(&b);
        const char* p = raw;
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
                        if (*p)
                                sb_putc(&b, *p++);
                } else {
                        sb_putc(&b, *p++);
                }
        }
        char* r = arena_strdup(a, b.s ? b.s : "");
        sb_free(&b);
        return r;
}

static void read_heredocs(lexer* lx)
{
        int incomplete = 0;
        while (lx->hd_len > 0) {
                heredoc_spec* sp = &lx->hd[0];
                strbuf b;
                sb_init(&b);
                size_t dlen = strlen(sp->delim);
                int found = 0;
                for (;;) {
                        if (lx->pos >= lx->len)
                                break; /* delimited by EOF */
                        const char* ls = lx->input + lx->pos;
                        const char* le = memchr(ls, '\n', lx->len - lx->pos);
                        size_t linelen;
                        int has_nl;
                        if (le) {
                                linelen = (size_t)(le - ls);
                                has_nl = 1;
                        } else {
                                linelen = lx->len - lx->pos;
                                has_nl = 0;
                        }
                        const char* cmp = ls;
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
                                break;
                        }
                        const char* ap = ls;
                        size_t aplen = linelen;
                        if (sp->strip) {
                                while (aplen && *ap == '\t') {
                                        ap++;
                                        aplen--;
                                }
                        }
                        sb_putn(&b, ap, aplen);
                        if (has_nl)
                                sb_putc(&b, '\n');
                        lx->pos += linelen + (has_nl ? 1 : 0);
                        if (!has_nl)
                                break;
                }
                if (!found)
                        incomplete = 1;
                char* body = arena_strdup(lx->a, b.s ? b.s : "");
                sb_free(&b);
                hd_body_push(lx, body);
                memmove(lx->hd, lx->hd + 1, (lx->hd_len - 1) * sizeof(*lx->hd));
                lx->hd_len--;
        }
        /* sticky for this parser: a later read with an empty queue must not
         * clear it (the completeness check looks after the whole parse) */
        if (incomplete)
                lx->hd_incomplete = 1;
}

char* lexer_pop_heredoc(lexer* lx)
{
        if (lx->hd_bodies_taken >= lx->hd_bodies_len)
                return NULL;
        return lx->hd_bodies[lx->hd_bodies_taken++];
}

int lexer_has_heredocs(lexer* lx)
{
        return lx->hd_bodies_taken < lx->hd_bodies_len;
}

static token make_token(lexer* lx, token_type t, size_t start, size_t end)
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

static token lexer_next_impl(lexer* lx, token_mask lexer_mask, token_mask term_mask)
{
        token_mask accept = lexer_mask | term_mask;
        for (;;) {
                /* skip blanks, line continuations, comments */
                for (;;) {
                        while (lx->pos < lx->len &&
                               (lx->input[lx->pos] == ' ' || lx->input[lx->pos] == '\t'))
                                lx->pos++;
                        if (lx->pos + 1 < lx->len && lx->input[lx->pos] == '\\' &&
                            lx->input[lx->pos + 1] == '\n') {
                                lx->pos += 2;
                                continue;
                        }
                        if (!lx->no_comment && lx->pos < lx->len && lx->input[lx->pos] == '#') {
                                while (lx->pos < lx->len && lx->input[lx->pos] != '\n')
                                        lx->pos++;
                                continue;
                        }
                        break;
                }

                if (lx->pos >= lx->len) {
                        read_heredocs(lx);
                        return make_token(lx, TOK_EOF, lx->pos, lx->pos);
                }

                size_t start = lx->pos;
                char c = lx->input[lx->pos];

                if (lx->funsub_mode && c == '}') {
                        /* the closing brace of \${ command; } */
                        if (lexer_mask & TOK_RBRACE) {
                                lx->pos++;
                                return make_token(lx, TOK_RBRACE, start, lx->pos);
                        }
                        if (term_mask & TOK_RBRACE)
                                return make_token(lx, TOK_EOF, start, start);
                        /* otherwise it is an ordinary word character */
                }

                if (c == '\n') {
                        lx->pos++;
                        read_heredocs(lx);
                        return make_token(lx, TOK_NEWLINE, start, lx->pos);
                }

                /* IO number: digits directly before < or > */
                if (c >= '0' && c <= '9') {
                        size_t q = lx->pos;
                        while (q < lx->len && lx->input[q] >= '0' && lx->input[q] <= '9')
                                q++;
                        if (q < lx->len && (lx->input[q] == '<' || lx->input[q] == '>')) {
                                token tok = make_token(lx, TOK_IO_NUMBER, start, q);
                                tok.text = arena_strndup(lx->a, lx->input + start, q - start);
                                lx->pos = q;
                                return tok;
                        }
                }

                /* operators, longest first (but `<(`, `>(` are process substitution words) */
                int procsub = (c == '<' || c == '>') && lx->pos + 1 < lx->len && lx->input[lx->pos + 1] == '(';
                static const struct {
                        const char* op;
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
                int matched = 0;
                token_type tt = TOK_NONE;
                size_t oplen = 0;
                if (!procsub)
                        for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
                                if ((accept & (token_mask)ops[i].t) == 0u)
                                        continue;
                                size_t n = strlen(ops[i].op);
                                if (lx->pos + n > lx->len)
                                        continue;
                                if (memcmp(lx->input + lx->pos, ops[i].op, n) != 0)
                                        continue;
                                tt = ops[i].t;
                                oplen = n;
                                matched = 1;
                                break;
                        }
                if (matched) {
                        /* a terminator the caller did not ask for: report EOF
                         * without consuming it (the caller skips it) */
                        if ((term_mask & (token_mask)tt) &&
                            (lexer_mask & (token_mask)tt) == 0u && (term_mask & TOK_EOF))
                                return make_token(lx, TOK_EOF, start, start);
                        lx->pos += oplen;
                        if (tt == TOK_DLESS || tt == TOK_DLESSDASH) {
                                lx->expect_hd = 1;
                                lx->expect_hd_strip = (tt == TOK_DLESSDASH);
                        }
                        return make_token(lx, tt, start, lx->pos);
                }

                /* word */
                const char* wp = lx->input + lx->pos;
                const char* we = scan_word_end(lx, wp, lx->input + lx->len);
                size_t wlen = (size_t)(we - wp);
                if (lx->error) {
                        lx->error = 0;
                        lx->pos = start + wlen;
                        return make_token(lx, TOK_LEX_ERROR, start, start + wlen);
                }
                if (wlen == 0) {
                        if (lexer_mask & TOK_WORD) {
                                /* empty WORD: *end is the terminator */
                                token tok = make_token(lx, TOK_WORD, start, start);
                                tok.text = arena_strndup(lx->a, "", 0);
                                return tok;
                        }
                        /* stray byte we don't understand: consume it */
                        lx->pos++;
                        continue;
                }
                token tok = make_token(lx, TOK_WORD, start, start + wlen);
                tok.text = arena_strndup(lx->a, wp, wlen);
                for (size_t i = 0; i < wlen; i++) {
                        char q = wp[i];
                        if (q == '\'' || q == '"' || q == '\\') {
                                tok.quoted = 1;
                                break;
                        }
                }
                lx->pos = start + wlen;
                if (lx->expect_hd) {
                        heredoc_spec sp = {
                            .delim = quote_remove(lx->a, tok.text),
                            .quoted = tok.quoted,
                            .strip = lx->expect_hd_strip,
                            .body = NULL,
                        };
                        hd_push(lx, sp);
                        lx->expect_hd = 0;
                        lx->expect_hd_strip = 0;
                        return tok; /* a heredoc delimiter is never a keyword */
                }
                if (lx->alias_check &&
                    lx->alias_check(lx->owner, start, start + wlen, tok.quoted))
                        continue; /* input rewritten: restart at the same spot */
                if (!tok.quoted) {
                        for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++) {
                                token_type kt = keywords[i].tok;
                                if ((accept & (token_mask)kt) == 0)
                                        continue;
                                if (!keyword_matches(tok.text, keywords[i].kw))
                                        continue;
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

token lexer_next(lexer* lx, token_mask lexer_mask, token_mask term_mask)
{
        token t = lexer_next_impl(lx, lexer_mask, term_mask);
        lx->last_tok = t.type;
        return t;
}
