// vim: set sw=8 ts=8 et:
#include "astcopy.h"

static char* nullable copy_str(const char* nullable s)
{
        return s ? xstrdup(s) : NULL;
}

static int param_op_uses_word(param_op op)
{
        switch (op) {
        case POP_DEFAULT:
        case POP_DEFAULT_COLON:
        case POP_ASSIGN:
        case POP_ASSIGN_COLON:
        case POP_ERROR:
        case POP_ERROR_COLON:
        case POP_ALT:
        case POP_ALT_COLON:
        case POP_STRIP_PREFIX:
        case POP_STRIP_PREFIX_LONG:
        case POP_STRIP_SUFFIX:
        case POP_STRIP_SUFFIX_LONG:
        case POP_UPPER_1:
        case POP_UPPER_ALL:
        case POP_LOWER_1:
        case POP_LOWER_ALL:
                return 1;
        default:
                return 0;
        }
}

static char* nonnull copy_param_target(const param* nonnull p)
{
        size_t nl = strlen(p->target);
        if (!p->has_sub)
                return xstrndup(p->target, nl);
        const char* nonnull sub = p->target + nl + 1;
        size_t sl = strlen(sub);
        char* nonnull t = xmalloc(nl + 1 + sl + 1);
        memcpy(t, p->target, nl + 1);
        memcpy(t + nl + 1, sub, sl + 1);
        return t;
}

static command* nullable copy_command(const command* nullable c);
static word* nullable copy_word(const word* nullable w);
static word_list* nullable copy_word_list(const word_list* nullable wl);
static cond_node* nullable copy_cond(const cond_node* nullable n);
static redirect* nullable copy_redirect(const redirect* nullable r);
static case_clause* nullable copy_case_clause(const case_clause* nullable cl);

static void free_command(command* nullable c);
static void free_word(word* nullable w);
static void free_word_list(word_list* nullable wl);
static void free_word_part(word_part* nullable p);
static void free_cond(cond_node* nullable n);
static void free_redirect(redirect* nullable r);
static void free_case_clause(case_clause* nullable cl);
static void free_elem(elem* nullable e);

static word_part* nullable copy_word_part(const word_part* nullable p)
{
        word_part* head = NULL;
        word_part** nonnull tail = &head;
        for (; p; p = p->next) {
                word_part* nonnull d = xmalloc(sizeof(*d));
                *d = *p;
                d->next = NULL;
                *tail = d;
                tail = &d->next;
                switch (p->type) {
                case WE_LITERAL:
                        d->u.lit.text = xstrndup(p->u.lit.text, p->u.lit.len);
                        break;
                case WE_PARAM: {
                        const param* nonnull src = &p->u.param;
                        param* nonnull dst = &d->u.param;
                        dst->op = src->op;
                        dst->has_sub = src->has_sub;
                        dst->length = src->length;
                        dst->indirect = src->indirect;
                        dst->at_char = src->at_char;
                        dst->target = copy_param_target(src);
                        dst->u.word = NULL;
                        if (param_op_uses_word(src->op)) {
                                dst->u.word = copy_word(src->u.word);
                        } else if (src->op == POP_SUBST || src->op == POP_SUBST_ALL ||
                                   src->op == POP_SUBST_PREFIX || src->op == POP_SUBST_SUFFIX) {
                                param_subst* nonnull s = xmalloc(sizeof(*s));
                                s->pat = copy_word(src->u.subst->pat);
                                s->repl = copy_word(src->u.subst->repl);
                                dst->u.subst = s;
                        } else if (src->op == POP_SLICE) {
                                param_slice* nonnull s = xmalloc(sizeof(*s));
                                s->off = xstrdup(src->u.slice->off);
                                s->len = copy_str(src->u.slice->len);
                                s->ir_off = copy_word(src->u.slice->ir_off);
                                s->ir_len = copy_word(src->u.slice->ir_len);
                                dst->u.slice = s;
                        }
                        break;
                }
                case WE_ARITH:
                        d->u.arith.text = xstrndup(p->u.arith.text, p->u.arith.len);
                        d->u.arith.ir = copy_word(p->u.arith.ir);
                        break;
                case WE_CMDSUB:
                case WE_BACKTICK:
                        d->u.cmdsub.ast = copy_command(p->u.cmdsub.ast);
                        break;
                case WE_PROCSUB:
                        d->u.procsub.ast = copy_command(p->u.procsub.ast);
                        break;
                case WE_ANSI_C:
                        d->u.ansi_c.text = copy_str(p->u.ansi_c.text);
                        break;
                case WE_TILDE:
                        d->u.tilde.text = copy_str(p->u.tilde.text);
                        break;
                }
        }
        return head;
}

static void free_word_part(word_part* nullable p)
{
        while (p) {
                word_part* nonnull next = p->next;
                switch (p->type) {
                case WE_LITERAL:
                        free(p->u.lit.text);
                        break;
                case WE_PARAM:
                        free(p->u.param.target);
                        if (param_op_uses_word(p->u.param.op)) {
                                free_word(p->u.param.u.word);
                        } else if (p->u.param.op == POP_SUBST || p->u.param.op == POP_SUBST_ALL ||
                                   p->u.param.op == POP_SUBST_PREFIX ||
                                   p->u.param.op == POP_SUBST_SUFFIX) {
                                free_word(p->u.param.u.subst->pat);
                                free_word(p->u.param.u.subst->repl);
                                free(p->u.param.u.subst);
                        } else if (p->u.param.op == POP_SLICE) {
                                free(p->u.param.u.slice->off);
                                free(p->u.param.u.slice->len);
                                free_word(p->u.param.u.slice->ir_off);
                                free_word(p->u.param.u.slice->ir_len);
                                free(p->u.param.u.slice);
                        }
                        break;
                case WE_ARITH:
                        free(p->u.arith.text);
                        free_word(p->u.arith.ir);
                        break;
                case WE_CMDSUB:
                case WE_BACKTICK:
                        free_command(p->u.cmdsub.ast);
                        break;
                case WE_PROCSUB:
                        free_command(p->u.procsub.ast);
                        break;
                case WE_ANSI_C:
                        free(p->u.ansi_c.text);
                        break;
                case WE_TILDE:
                        free(p->u.tilde.text);
                        break;
                }
                free(p);
                p = next;
        }
}

static word* nullable copy_word(const word* nullable w)
{
        word* head = NULL;
        word** nonnull tail = &head;
        for (; w; w = w->alt_next) {
                word* nonnull d = xmalloc(sizeof(*d));
                *d = *w;
                d->text = xstrdup(w->text);
                d->alt_next = NULL;
                d->parts = copy_word_part(w->parts);
                d->assign_rhs = copy_word(w->assign_rhs);
                *tail = d;
                tail = &d->alt_next;
        }
        return head;
}

static void free_word(word* nullable w)
{
        while (w) {
                word* nonnull next = w->alt_next;
                free(w->text);
                free_word_part(w->parts);
                free_word(w->assign_rhs);
                free(w);
                w = next;
        }
}

static word_list* nullable copy_word_list(const word_list* nullable wl)
{
        word_list* head = NULL;
        word_list** nonnull tail = &head;
        for (; wl; wl = wl->next) {
                word_list* nonnull d = xmalloc(sizeof(*d));
                d->w = copy_word(wl->w);
                d->next = NULL;
                *tail = d;
                tail = &d->next;
        }
        return head;
}

static void free_word_list(word_list* nullable wl)
{
        while (wl) {
                word_list* nonnull next = wl->next;
                free_word(wl->w);
                free(wl);
                wl = next;
        }
}

static cond_node* nullable copy_cond(const cond_node* nullable n)
{
        if (!n)
                return NULL;
        cond_node* nonnull d = xmalloc(sizeof(*d));
        *d = *n;
        switch (n->type) {
        case COND_AND:
        case COND_OR:
                d->u.chain.v = xmalloc(n->u.chain.n * sizeof(*d->u.chain.v));
                for (size_t i = 0; i < n->u.chain.n; i++)
                        d->u.chain.v[i] = copy_cond(n->u.chain.v[i]);
                break;
        case COND_NOT:
                d->u.not_.kid = copy_cond(n->u.not_.kid);
                break;
        case COND_WORD:
                d->u.word.w = copy_word(n->u.word.w);
                break;
        case COND_UNARY:
                d->u.unary.op = xstrdup(n->u.unary.op);
                d->u.unary.arg = copy_word(n->u.unary.arg);
                break;
        case COND_BINARY:
                d->u.binary.lhs = copy_word(n->u.binary.lhs);
                d->u.binary.op = xstrdup(n->u.binary.op);
                d->u.binary.rhs = copy_word(n->u.binary.rhs);
                break;
        }
        return d;
}

static void free_cond(cond_node* nullable n)
{
        if (!n)
                return;
        switch (n->type) {
        case COND_AND:
        case COND_OR:
                for (size_t i = 0; i < n->u.chain.n; i++)
                        free_cond(n->u.chain.v[i]);
                free(n->u.chain.v);
                break;
        case COND_NOT:
                free_cond(n->u.not_.kid);
                break;
        case COND_WORD:
                free_word(n->u.word.w);
                break;
        case COND_UNARY:
                free(n->u.unary.op);
                free_word(n->u.unary.arg);
                break;
        case COND_BINARY:
                free_word(n->u.binary.lhs);
                free(n->u.binary.op);
                free_word(n->u.binary.rhs);
                break;
        }
        free(n);
}

static redirect* nullable copy_redirect(const redirect* nullable r)
{
        redirect* head = NULL;
        redirect** nonnull tail = &head;
        for (; r; r = r->next) {
                redirect* nonnull d = xmalloc(sizeof(*d));
                *d = *r;
                d->fd_var = copy_str(r->fd_var);
                d->target = copy_word(r->target);
                d->hdoc_body = copy_str(r->hdoc_body);
                d->hdoc_ir = copy_word(r->hdoc_ir);
                d->hdoc_err = copy_str(r->hdoc_err);
                d->next = NULL;
                *tail = d;
                tail = &d->next;
        }
        return head;
}

static void free_redirect(redirect* nullable r)
{
        while (r) {
                redirect* nonnull next = r->next;
                free(r->fd_var);
                free_word(r->target);
                free(r->hdoc_body);
                free_word(r->hdoc_ir);
                free(r->hdoc_err);
                free(r);
                r = next;
        }
}

redirect* nullable astcopy_redirects(const redirect* nullable r)
{
        return copy_redirect(r);
}

void astfree_redirects(redirect* nullable r)
{
        free_redirect(r);
}

static elem* nullable copy_elem(const elem* nullable e)
{
        elem* head = NULL;
        elem** nonnull tail = &head;
        for (; e; e = e->next) {
                elem* nonnull d = xmalloc(sizeof(*d));
                *d = *e;
                if (e->type == ELEM_WORD) {
                        d->u.w = copy_word(e->u.w);
                } else {
                        d->u.arr.name = xstrdup(e->u.arr.name);
                        d->u.arr.values = copy_word_list(e->u.arr.values);
                }
                d->next = NULL;
                *tail = d;
                tail = &d->next;
        }
        return head;
}

static void free_elem(elem* nullable e)
{
        while (e) {
                elem* nonnull next = e->next;
                if (e->type == ELEM_WORD) {
                        free_word(e->u.w);
                } else {
                        free(e->u.arr.name);
                        free_word_list(e->u.arr.values);
                }
                free(e);
                e = next;
        }
}

static case_clause* nullable copy_case_clause(const case_clause* nullable cl)
{
        case_clause* head = NULL;
        case_clause** nonnull tail = &head;
        for (; cl; cl = cl->next) {
                case_clause* nonnull d = xmalloc(sizeof(*d));
                *d = *cl;
                d->patterns = copy_word_list(cl->patterns);
                d->body = copy_command(cl->body);
                d->next = NULL;
                *tail = d;
                tail = &d->next;
        }
        return head;
}

static void free_case_clause(case_clause* nullable cl)
{
        while (cl) {
                case_clause* nonnull next = cl->next;
                free_word_list(cl->patterns);
                free_command(cl->body);
                free(cl);
                cl = next;
        }
}

static command* nullable copy_command(const command* nullable c)
{
        if (!c)
                return NULL;
        command* nonnull d = xmalloc(sizeof(*d));
        *d = *c;
        d->src_text = copy_str(c->src_text);
        d->redirs = copy_redirect(c->redirs);
        switch (c->type) {
        case CMD_SIMPLE:
                d->u.simple.elems = copy_elem(c->u.simple.elems);
                break;
        case CMD_PIPELINE: {
                int n = c->u.pipeline.n;
                d->u.pipeline.cmds = xmalloc((size_t)n * sizeof(*d->u.pipeline.cmds));
                for (int i = 0; i < n; i++)
                        d->u.pipeline.cmds[i] = copy_command(c->u.pipeline.cmds[i]);
                d->u.pipeline.pipe_amp = xmalloc((size_t)n);
                memcpy(d->u.pipeline.pipe_amp, c->u.pipeline.pipe_amp, (size_t)n);
                break;
        }
        case CMD_ANDOR:
                d->u.andor.cmds = xmalloc(c->u.andor.n * sizeof(*d->u.andor.cmds));
                for (size_t i = 0; i < c->u.andor.n; i++)
                        d->u.andor.cmds[i] = copy_command(c->u.andor.cmds[i]);
                d->u.andor.ops = xmalloc((c->u.andor.n - 1) * sizeof(*d->u.andor.ops));
                memcpy(d->u.andor.ops, c->u.andor.ops,
                       (c->u.andor.n - 1) * sizeof(*d->u.andor.ops));
                break;
        case CMD_LIST:
                d->u.list.cmds = xmalloc(c->u.list.n * sizeof(*d->u.list.cmds));
                for (size_t i = 0; i < c->u.list.n; i++)
                        d->u.list.cmds[i] = copy_command(c->u.list.cmds[i]);
                d->u.list.conns = xmalloc(c->u.list.n * sizeof(*d->u.list.conns));
                memcpy(d->u.list.conns, c->u.list.conns,
                       c->u.list.n * sizeof(*d->u.list.conns));
                break;
        case CMD_SUBSHELL:
        case CMD_GROUP:
                d->u.group.sub = copy_command(c->u.group.sub);
                break;
        case CMD_IF:
                d->u.if_cmd.cond = copy_command(c->u.if_cmd.cond);
                d->u.if_cmd.then_part = copy_command(c->u.if_cmd.then_part);
                d->u.if_cmd.else_part = copy_command(c->u.if_cmd.else_part);
                break;
        case CMD_WHILE:
        case CMD_UNTIL:
                d->u.loop.cond = copy_command(c->u.loop.cond);
                d->u.loop.body = copy_command(c->u.loop.body);
                break;
        case CMD_FOR:
        case CMD_SELECT:
                d->u.for_cmd.var = copy_str(c->u.for_cmd.var);
                d->u.for_cmd.words = copy_word_list(c->u.for_cmd.words);
                d->u.for_cmd.arith_init = copy_str(c->u.for_cmd.arith_init);
                d->u.for_cmd.arith_cond = copy_str(c->u.for_cmd.arith_cond);
                d->u.for_cmd.arith_step = copy_str(c->u.for_cmd.arith_step);
                d->u.for_cmd.arith_ir_init = copy_word(c->u.for_cmd.arith_ir_init);
                d->u.for_cmd.arith_ir_cond = copy_word(c->u.for_cmd.arith_ir_cond);
                d->u.for_cmd.arith_ir_step = copy_word(c->u.for_cmd.arith_ir_step);
                d->u.for_cmd.body = copy_command(c->u.for_cmd.body);
                break;
        case CMD_CASE:
                d->u.case_cmd.word = copy_word(c->u.case_cmd.word);
                d->u.case_cmd.clauses = copy_case_clause(c->u.case_cmd.clauses);
                break;
        case CMD_FUNCTION:
                d->u.func.name = xstrdup(c->u.func.name);
                d->u.func.body = copy_command(c->u.func.body);
                d->u.func.src_text = xstrdup(c->u.func.src_text);
                d->u.func.body_text = xstrdup(c->u.func.body_text);
                break;
        case CMD_ARITH:
                d->u.arith.text = xstrdup(c->u.arith.text);
                d->u.arith.ir = copy_word(c->u.arith.ir);
                break;
        case CMD_COND:
                d->u.cond.text = xstrdup(c->u.cond.text);
                d->u.cond.expr = copy_cond(c->u.cond.expr);
                break;
        case CMD_NEGATE:
                d->u.negate.cmd = copy_command(c->u.negate.cmd);
                break;
        case CMD_TIME:
                d->u.time_cmd.cmd = copy_command(c->u.time_cmd.cmd);
                break;
        case CMD_COPROC:
                d->u.coproc.name = xstrdup(c->u.coproc.name);
                d->u.coproc.body = copy_command(c->u.coproc.body);
                break;
        }
        return d;
}

static void free_command(command* nullable c)
{
        if (!c)
                return;
        free(c->src_text);
        free_redirect(c->redirs);
        switch (c->type) {
        case CMD_SIMPLE:
                free_elem(c->u.simple.elems);
                break;
        case CMD_PIPELINE:
                for (int i = 0; i < c->u.pipeline.n; i++)
                        free_command(c->u.pipeline.cmds[i]);
                free(c->u.pipeline.cmds);
                free(c->u.pipeline.pipe_amp);
                break;
        case CMD_ANDOR:
                for (size_t i = 0; i < c->u.andor.n; i++)
                        free_command(c->u.andor.cmds[i]);
                free(c->u.andor.cmds);
                free(c->u.andor.ops);
                break;
        case CMD_LIST:
                for (size_t i = 0; i < c->u.list.n; i++)
                        free_command(c->u.list.cmds[i]);
                free(c->u.list.cmds);
                free(c->u.list.conns);
                break;
        case CMD_SUBSHELL:
        case CMD_GROUP:
                free_command(c->u.group.sub);
                break;
        case CMD_IF:
                free_command(c->u.if_cmd.cond);
                free_command(c->u.if_cmd.then_part);
                free_command(c->u.if_cmd.else_part);
                break;
        case CMD_WHILE:
        case CMD_UNTIL:
                free_command(c->u.loop.cond);
                free_command(c->u.loop.body);
                break;
        case CMD_FOR:
        case CMD_SELECT:
                free(c->u.for_cmd.var);
                free_word_list(c->u.for_cmd.words);
                free(c->u.for_cmd.arith_init);
                free(c->u.for_cmd.arith_cond);
                free(c->u.for_cmd.arith_step);
                free_word(c->u.for_cmd.arith_ir_init);
                free_word(c->u.for_cmd.arith_ir_cond);
                free_word(c->u.for_cmd.arith_ir_step);
                free_command(c->u.for_cmd.body);
                break;
        case CMD_CASE:
                free_word(c->u.case_cmd.word);
                free_case_clause(c->u.case_cmd.clauses);
                break;
        case CMD_FUNCTION:
                free(c->u.func.name);
                free_command(c->u.func.body);
                free(c->u.func.src_text);
                free(c->u.func.body_text);
                break;
        case CMD_ARITH:
                free(c->u.arith.text);
                free_word(c->u.arith.ir);
                break;
        case CMD_COND:
                free(c->u.cond.text);
                free_cond(c->u.cond.expr);
                break;
        case CMD_NEGATE:
                free_command(c->u.negate.cmd);
                break;
        case CMD_TIME:
                free_command(c->u.time_cmd.cmd);
                break;
        case CMD_COPROC:
                free(c->u.coproc.name);
                free_command(c->u.coproc.body);
                break;
        }
        free(c);
}

command* nonnull astcopy_command(const command* nonnull c)
{
        command* nonnull d = copy_command(c);
        return d;
}

void astfree_command(command* nullable c)
{
        free_command(c);
}
