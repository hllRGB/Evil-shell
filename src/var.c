// vim: set sw=8 ts=8 et:
#include "var.h"

#include "exec.h"

/* BASH_ALIASES special associative array <-> alias table */
extern int g_alias_syncing;
extern int sh_alias_define(const char* nonnull name, const char* nonnull val);
/* EVIL_NEST_MAX cached int: recompute when its binding disappears */
void sh_nest_max_recompute(shell* nonnull sh);

#define SCOPE_BUCKETS 64
#define VC_N 64

/* ---- generation cache for raw lookups ----
 * Entries are valid only while their generation matches.  Every operation
 * that can change which var* a name resolves to (creation, removal, scope
 * free) bumps the generation, lazily invalidating the whole table. */

static vcache_ent vcache[VC_N];

static unsigned long var_id_counter;

static unsigned long var_gen = 1; /* 0 is never valid */
static unsigned long vc_gen = 1;  /* vcache generation */

static void var_bump(void)
{
        var_gen++;
}

static void locale_var_touched(const char* nonnull name)
{
        if (name[0] != 'L')
                return;
        shell* nullable sh = sh_current();
        if (sh)
                sh_locale_var_changed(sh, name);
}

/* ---- sparse tail of indexed arrays (indices >= V_DENSE_MAX) ---- */

#define SP_TOMB ((sparse_node*)(uintptr_t)1)

static unsigned long hash_str(const char* nonnull s)
{
        unsigned long h = 5381;
        while (*s)
                h = ((h << 5) + h) ^ (unsigned char)*s++;
        return h;
}

static inline unsigned vcache_slot(unsigned long hh)
{
        return (unsigned)((hh ^ (hh >> 7)) & (VC_N - 1));
}

/* invalidate only cached lookups for one binding name */
static void vcache_drop_name(unsigned long hh, const char* nonnull name)
{
        vcache_ent* nonnull e = &vcache[vcache_slot(hh)];
        if (e->gen == vc_gen && e->v && e->hash == hh &&
            strcmp(e->v->name, name) == 0)
                e->gen = 0;
}

static var_sparse* nullable sparse_get(var* nonnull v, int create)
{
        if (!v->sparse && create)
                v->sparse = xcalloc(1, sizeof(*v->sparse));
        return v->sparse;
}

/* lookup: skip tombstones until the key or a truly empty slot is found */
static size_t sparse_find_slot(sparse_node* nullable* nonnull tab, size_t cap,
                               intmax_t idx, int* nullable found)
{
        size_t i = (size_t)idx & (cap - 1);
        while (tab[i]) {
                if (tab[i] != SP_TOMB && tab[i]->idx == idx) {
                        if (found)
                                *found = 1;
                        return i;
                }
                i = (i + 1) & (cap - 1);
        }
        if (found)
                *found = 0;
        return i;
}

/* insertion: return existing key or the first tombstone, else the empty slot */
static size_t sparse_insert_slot(sparse_node* nullable* nonnull tab, size_t cap, intmax_t idx,
                                 int* nullable exists)
{
        size_t i = (size_t)idx & (cap - 1);
        size_t first_tomb = (size_t)-1;
        while (tab[i]) {
                if (tab[i] == SP_TOMB) {
                        if (first_tomb == (size_t)-1)
                                first_tomb = i;
                } else if (tab[i]->idx == idx) {
                        if (exists)
                                *exists = 1;
                        return i;
                }
                i = (i + 1) & (cap - 1);
        }
        if (exists)
                *exists = 0;
        return first_tomb != (size_t)-1 ? first_tomb : i;
}

static void sparse_rehash(var_sparse* nonnull sp, size_t ncap)
{
        sparse_node* nullable* nonnull nt = xcalloc(ncap, sizeof(*nt));
        for (size_t i = 0; i < sp->cap; i++) {
                sparse_node* nullable nd = sp->hash[i];
                if (!nd || nd == SP_TOMB)
                        continue;
                size_t j = sparse_find_slot(nt, ncap, nd->idx, NULL);
                nt[j] = nd;
        }
        free(sp->hash);
        sp->hash = nt;
        sp->cap = ncap;
        sp->used = sp->count;
}

static sparse_node* nullable sparse_find(const var* nonnull v, intmax_t idx)
{
        var_sparse* nullable sp = v->sparse;
        if (!sp || !sp->cap)
                return NULL;
        int found = 0;
        size_t i = sparse_find_slot(sp->hash, sp->cap, idx, &found);
        return found ? sp->hash[i] : NULL;
}

static void sparse_free(var_sparse* nullable sp)
{
        if (!sp)
                return;
        for (size_t i = 0; i < sp->cap; i++) {
                sparse_node* nullable nd = sp->hash[i];
                if (nd && nd != SP_TOMB) {
                        free(nd->val);
                        free(nd);
                }
        }
        free(sp->hash);
        free(sp);
}

static void sparse_recompute_max(var* nonnull v)
{
        var_sparse* nullable sp = v->sparse;
        intmax_t m = -1;
        for (sparse_node* nullable q = sp->pending_head; q; q = q->next)
                if (q->idx > m)
                        m = q->idx;
        if (sp->main_tail && sp->main_tail->idx > m)
                m = sp->main_tail->idx;
        sp->max_idx = m;
}

static void sparse_insert(var* nonnull v, intmax_t idx, const char* nonnull val)
{
        var_sparse* nullable sp = sparse_get(v, 1);
        if (sp->cap == 0) {
                sparse_rehash(sp, 8);
        } else if ((sp->used + 1) * 4 >= sp->cap * 3) {
                size_t ncap =
                    (sp->count + 1) * 4 >= sp->cap * 3 ? sp->cap * 2 : sp->cap;
                sparse_rehash(sp, ncap);
        }
        int exists = 0;
        size_t i = sparse_insert_slot(sp->hash, sp->cap, idx, &exists);
        sparse_node* nullable nd = sp->hash[i];
        if (exists && nd && nd != SP_TOMB) {
                free(nd->val);
                nd->val = xstrdup(val);
                return;
        }
        if (!sp->hash[i])
                sp->used++;
        nd = xcalloc(1, sizeof(*nd));
        nd->idx = idx;
        nd->val = xstrdup(val);
        sp->hash[i] = nd;
        sp->count++;
        nd->next = sp->pending_head;
        sp->pending_head = nd;
        sp->dirty = 1;
        if (idx > sp->max_idx)
                sp->max_idx = idx;
}

static void sparse_delete(var* nonnull v, intmax_t idx)
{
        var_sparse* nullable sp = v->sparse;
        if (!sp || !sp->cap)
                return;
        int found = 0;
        size_t i = sparse_find_slot(sp->hash, sp->cap, idx, &found);
        sparse_node* nullable nd = found ? sp->hash[i] : NULL;
        if (!nd || nd == SP_TOMB)
                return;
        sp->hash[i] = SP_TOMB;
        sp->count--;
        if (sp->pending_head == nd) {
                sp->pending_head = nd->next;
        } else {
                int in_pending = 0;
                for (sparse_node* nullable q = sp->pending_head; q; q = q->next)
                        if (q->next == nd) {
                                q->next = nd->next;
                                in_pending = 1;
                                break;
                        }
                if (!in_pending) {
                        if (nd->prev)
                                nd->prev->next = nd->next;
                        else
                                sp->main_head = nd->next;
                        if (nd->next)
                                nd->next->prev = nd->prev;
                        else
                                sp->main_tail = nd->prev;
                }
        }
        if (idx == sp->max_idx)
                sparse_recompute_max(v);
        free(nd->val);
        free(nd);
}

/* merge sort a singly linked pending list */
static sparse_node* nullable merge_sort_nodes(sparse_node* nullable head)
{
        if (!head || !head->next)
                return head;
        sparse_node *nullable slow = head, *nullable fast = head->next;
        while (fast && fast->next) {
                slow = slow->next;
                fast = fast->next->next;
        }
        sparse_node* nullable b = slow->next;
        slow->next = NULL;
        sparse_node* nullable a = merge_sort_nodes(head);
        b = merge_sort_nodes(b);
        sparse_node dummy = {0};
        sparse_node* nullable t = &dummy;
        while (a && b) {
                if (a->idx <= b->idx) {
                        t->next = a;
                        a = a->next;
                } else {
                        t->next = b;
                        b = b->next;
                }
                t = t->next;
        }
        t->next = a ? a : b;
        return dummy.next;
}

/* merge pending into the sorted main list (doubly linked) */
static void sparse_flush(var* nonnull v)
{
        var_sparse* nullable sp = v->sparse;
        if (!sp || !sp->dirty)
                return;
        sparse_node* nullable p = merge_sort_nodes(sp->pending_head);
        sp->pending_head = NULL;
        sparse_node* nullable m = sp->main_head;
        sparse_node *nullable head = NULL, *nullable tail = NULL;
        while (m || p) {
                sparse_node* nullable nd;
                if (p && (!m || p->idx < m->idx)) {
                        nd = p;
                        p = p->next;
                } else {
                        nd = m;
                        m = m->next;
                }
                nd->prev = tail;
                nd->next = NULL;
                if (tail)
                        tail->next = nd;
                else
                        head = nd;
                tail = nd;
        }
        sp->main_head = head;
        sp->main_tail = tail;
        sp->dirty = 0;
}

static void var_free(var* nonnull v)
{
        free(v->name);
        free(v->value);
        for (size_t i = 0; i < v->array_len; i++)
                free(v->array[i]);
        free(v->array);
        sparse_free(v->sparse);
        for (size_t i = 0; i < v->assoc_len; i++) {
                free(v->assoc[i].key);
                free(v->assoc[i].val);
        }
        free(v->assoc);
        free(v->assoc_hash);
        free(v);
}

/* find NAME in one scope; HH is hash_str(NAME), computed once by the caller
 * so a scope-chain walk does not re-hash at every level */
static var* nullable var_find_local_hashed(var_scope* nullable s, const char* nonnull name,
                                           unsigned long hh)
{
        if (!s)
                return NULL;
        if (s->cache && s->cache_hash == hh && strcmp(s->cache->name, name) == 0)
                return s->cache;
        unsigned long h = hh % s->nbuckets;
        for (var* nullable v = s->buckets[h]; v; v = v->next)
                if (v->hash == hh && strcmp(v->name, name) == 0) {
                        s->cache = v;
                        s->cache_hash = hh;
                        return v;
                }
        return NULL;
}

/* Follow a nameref chain starting at NAME. SUB is the caller's subscript.
 * Returns the final variable (NULL when the chain ends at a missing name)
 * and hands back the effective subscript (*SUB_OUT, malloc'ed) and the
 * final name (*NAME_OUT, malloc'ed) when those pointers are given.
 * A reference target that already has a subscript while the caller gave
 * one too is invalid: *CONFLICT is set and NULL returned. */
static var* nullable nameref_walk(var_scope* nullable s, const char* nonnull name,
                                  const char* nullable sub,
                                  char* nullable* nullable sub_out,
                                  char* nullable* nullable name_out, int* nullable conflict,
                                  int* nullable circular)
{
        char* nonnull cur_name = xstrdup(name);
        char* nullable cur_sub = sub ? xstrdup(sub) : NULL;
        char* seen[18];
        int nseen = 0;
        for (;;) {
                for (int i = 0; i < nseen; i++) {
                        if (!strcmp(seen[i], cur_name)) {
                                for (int k = 0; k < nseen; k++)
                                        free(seen[k]);
                                free(cur_name);
                                free(cur_sub);
                                if (circular)
                                        *circular = 1;
                                if (sub_out)
                                        *sub_out = NULL;
                                if (name_out)
                                        *name_out = NULL;
                                return NULL;
                        }
                }
                if (nseen >= 16) {
                        for (int k = 0; k < nseen; k++)
                                free(seen[k]);
                        free(cur_name);
                        free(cur_sub);
                        if (circular)
                                *circular = 1;
                        if (sub_out)
                                *sub_out = NULL;
                        if (name_out)
                                *name_out = NULL;
                        return NULL;
                }
                seen[nseen++] = xstrdup(cur_name);
                var* nullable v = var_find_raw(s, cur_name);
                if (!v || !(v->attrs & V_NAMEREF) || !v->value) {
                        for (int k = 0; k < nseen; k++)
                                free(seen[k]);
                        if (sub_out)
                                *sub_out = cur_sub;
                        else
                                free(cur_sub);
                        if (name_out)
                                *name_out = cur_name;
                        else
                                free(cur_name);
                        return v;
                }
                const char* nullable br = strchr(v->value, '[');
                char* nonnull tname;
                char* nullable tsub = NULL;
                if (br) {
                        tname = xstrndup(v->value, (size_t)(br - v->value));
                        const char* nullable rb = strrchr(br, ']');
                        tsub = rb ? xstrndup(br + 1, (size_t)(rb - br - 1)) : xstrdup("");
                } else {
                        tname = xstrdup(v->value);
                }
                free(cur_name);
                cur_name = tname;
                if (tsub) {
                        if (cur_sub) {
                                /* r[0] where r references a[1]: invalid */
                                free(tsub);
                                free(cur_name);
                                free(cur_sub);
                                for (int k = 0; k < nseen; k++)
                                        free(seen[k]);
                                if (conflict)
                                        *conflict = 1;
                                if (sub_out)
                                        *sub_out = NULL;
                                if (name_out)
                                        *name_out = NULL;
                                return NULL;
                        }
                        cur_sub = tsub;
                }
        }
}

/* follow nameref chains, starting from v */
static var* nullable var_deref(var_scope* nullable s, var* nullable v)
{
        if (!v || !(v->attrs & V_NAMEREF) || !v->value)
                return v;
        int circular = 0;
        return nameref_walk(s, v->name, NULL, NULL, NULL, NULL, &circular);
}

static var_scope* nonnull scope_root(var_scope* nonnull s)
{
        while (s->parent)
                s = s->parent;
        return s;
}

/* ---- associative array hash index (the array order is canonical) ---- */

/* slot of KEY: the existing entry or the first empty one */
static size_t assoc_hash_slot(const var* nonnull v, const char* nonnull key)
{
        size_t i = hash_str(key) & (v->assoc_hcap - 1);
        while (v->assoc_hash[i]) {
                size_t e = v->assoc_hash[i] - 1;
                if (!strcmp(v->assoc[e].key, key))
                        return i;
                i = (i + 1) & (v->assoc_hcap - 1);
        }
        return i;
}

static void assoc_hash_rebuild(var* nonnull v)
{
        size_t ncap = 16;
        while (ncap < v->assoc_len * 2)
                ncap *= 2;
        free(v->assoc_hash);
        v->assoc_hash = xcalloc(ncap, sizeof(*v->assoc_hash));
        v->assoc_hcap = ncap;
        for (size_t i = 0; i < v->assoc_len; i++)
                v->assoc_hash[assoc_hash_slot(v, v->assoc[i].key)] = i + 1;
}

unsigned long var_generation(void)
{
        return var_gen;
}

static intmax_t resolve_neg_idx(const var* nonnull v, intmax_t idx)
{
        if (idx >= 0)
                return idx;
        intmax_t max = var_array_max(v);
        if (max == INTMAX_MAX)
                return INTMAX_MAX + (idx + 1);
        if (idx < -(max + 1))
                return -1;
        return idx + max + 1;
}

char* nullable var_array_get(const var* nonnull v, intmax_t idx)
{
        idx = resolve_neg_idx(v, idx);
        if (idx < 0)
                return NULL;
        if (idx < (intmax_t)v->array_len && idx < (intmax_t)V_DENSE_MAX)
                return v->array[idx];
        sparse_node* nullable nd = sparse_find(v, idx);
        return nd ? nd->val : NULL;
}

void var_array_unset(var* nonnull v, intmax_t idx)
{
        idx = resolve_neg_idx(v, idx);
        if (idx < 0)
                return;
        if (idx < (intmax_t)V_DENSE_MAX) {
                if ((size_t)idx < v->array_len) {
                        free(v->array[idx]);
                        v->array[idx] = NULL;
                        while (v->array_len && !v->array[v->array_len - 1])
                                v->array_len--;
                }
                return;
        }
        sparse_delete(v, idx);
}

void var_array_clear(var* nonnull v)
{
        for (size_t i = 0; i < v->array_len; i++)
                free(v->array[i]);
        free(v->array);
        v->array = NULL;
        v->array_len = 0;
        sparse_free(v->sparse);
        v->sparse = NULL;
}

intmax_t var_array_max(const var* nonnull v)
{
        intmax_t m = v->array_len ? (intmax_t)v->array_len - 1 : -1;
        if (v->sparse && v->sparse->max_idx > m)
                m = v->sparse->max_idx;
        return m;
}

size_t var_array_count(const var* nonnull v)
{
        size_t n = 0;
        for (size_t i = 0; i < v->array_len; i++)
                if (v->array[i])
                        n++;
        return n + (v->sparse ? v->sparse->count : 0);
}

void var_array_iter_init(var_array_iter* nonnull it, var* nonnull v)
{
        it->v = v;
        it->pos = 0;
        sparse_flush(v);
        it->node = v->sparse ? v->sparse->main_head : NULL;
}

int var_array_iter_next(var_array_iter* nonnull it, intmax_t* nonnull idx, char* nonnull* nonnull val)
{
        var* nonnull v = it->v;
        while (it->pos < v->array_len) {
                size_t i = it->pos++;
                if (v->array[i]) {
                        *idx = (intmax_t)i;
                        *val = v->array[i];
                        return 1;
                }
        }
        if (it->node) {
                sparse_node* nullable nd = it->node;
                it->node = nd->next;
                *idx = nd->idx;
                *val = nd->val;
                return 1;
        }
        return 0;
}

var_scope* nonnull scope_new(var_scope* nullable parent)
{
        var_scope* nonnull s = xcalloc(1, sizeof(*s));
        s->buckets = xcalloc(SCOPE_BUCKETS, sizeof(var*));
        s->nbuckets = SCOPE_BUCKETS;
        s->parent = parent;
        return s;
}

void scope_free(var_scope* nullable s)
{
        if (!s)
                return;
        vc_gen++;   /* cached vars in this scope may disappear */
        var_bump(); /* bindings in this scope disappear */
        int locale_touched = 0;
        int nest_max_touched = 0;
        for (size_t i = 0; i < s->nbuckets; i++) {
                var* nullable v = s->buckets[i];
                while (v) {
                        var* nullable next = v->next;
                        if (v->name[0] == 'L')
                                locale_touched = 1;
                        if (v->hook == VH_NEST_MAX)
                                nest_max_touched = 1;
                        var_free(v);
                        v = next;
                }
        }
        free(s->buckets);
        free(s);
        if (locale_touched)
                locale_var_touched("LANG");
        if (nest_max_touched) {
                shell* nullable sh = sh_current();
                if (sh)
                        sh_nest_max_recompute(sh);
        }
}

var* nullable var_find_local_raw(var_scope* nullable s, const char* nonnull name)
{
        if (!s)
                return NULL;
        return var_find_local_hashed(s, name, hash_str(name));
}

var* nullable var_find_raw(var_scope* nullable s, const char* nonnull name)
{
        if (!s)
                return NULL;
        unsigned long hh = hash_str(name);
        vcache_ent* nonnull e = &vcache[vcache_slot(hh)];
        if (e->gen == vc_gen && e->scope == s && e->hash == hh && e->v &&
            strcmp(e->v->name, name) == 0)
                return e->v;
        for (var_scope* q = s; q; q = q->parent) {
                var* nullable v = var_find_local_hashed(q, name, hh);
                if (v) {
                        *e = (vcache_ent){s, v, hh, vc_gen};
                        return v;
                }
        }
        return NULL;
}

var* nullable var_find(var_scope* nullable s, const char* nonnull name)
{
        return var_deref(s, var_find_raw(s, name));
}

/* the final target of a nameref chain, formatted as written (name[sub]) */
char* nonnull var_nameref_target(var_scope* nonnull s, const char* nonnull name)
{
        char* nullable n = NULL;
        char* nullable sub = NULL;
        nameref_walk(s, name, NULL, &sub, &n, NULL, NULL);
        if (sub && *sub) {
                strbuf b;
                sb_init(&b);
                sb_puts(&b, n ? n : "");
                sb_putc(&b, '[');
                sb_puts(&b, sub);
                sb_putc(&b, ']');
                free(n);
                free(sub);
                return sb_finish(&b);
        }
        free(sub);
        return n ? n : xstrdup("");
}

var* nullable var_resolve_ex(var_scope* nullable s, const char* nonnull name,
                             const char* nullable sub, char* nullable* nullable sub_out,
                             char* nullable* nullable name_out, int* nullable conflict,
                             int* nullable circular)
{
        if (conflict)
                *conflict = 0;
        if (circular)
                *circular = 0;
        /* common case: no nameref -> no allocation */
        var* nullable fv = var_find_raw(s, name);
        if (!fv || !(fv->attrs & V_NAMEREF) || !fv->value) {
                if (name_out)
                        *name_out = xstrdup(name);
                if (sub_out)
                        *sub_out = sub ? xstrdup(sub) : NULL;
                return fv;
        }
        return nameref_walk(s, name, sub, sub_out, name_out, conflict, circular);
}

var* nullable var_resolve(var_scope* nullable s, const char* nonnull name,
                          const char* nullable sub, char* nullable* nullable sub_out,
                          int* nullable conflict)
{
        return var_resolve_ex(s, name, sub, sub_out, NULL, conflict, NULL);
}

var* nullable var_find_local(var_scope* nullable s, const char* nonnull name)
{
        return var_deref(s, var_find_local_raw(s, name));
}

/* classify special variables once at creation; first char prunes the common
 * case before any strcmp */
static unsigned char var_hook_of(const char* nonnull name)
{
        switch (name[0]) {
        case 'B':
                if (!strcmp(name, "BASH_ARGV0"))
                        return VH_BASH_ARGV0;
                if (!strcmp(name, "BASH_COMMAND"))
                        return VH_BASH_COMMAND;
                return VH_NONE;
        case 'D': return !strcmp(name, "DIRSTACK") ? VH_DIRSTACK : VH_NONE;
        case 'E': return !strcmp(name, "EVIL_NEST_MAX") ? VH_NEST_MAX : VH_NONE;
        case 'L': return (!strcmp(name, "LANG") || !strncmp(name, "LC_", 3)) ? VH_LOCALE : VH_NONE;
        case 'R': return !strcmp(name, "RANDOM") ? VH_RANDOM : VH_NONE;
        case 'S': return !strcmp(name, "SECONDS") ? VH_SECONDS : VH_NONE;
        default: return VH_NONE;
        }
}

var* nonnull var_create(var_scope* nonnull s, const char* nonnull name)
{
        unsigned long hh = hash_str(name);
        /* raw: a nameref already present in s is the variable to return,
         * not its target in some other scope */
        var* nullable v = var_find_local_hashed(s, name, hh);
        if (v)
                return v;
        unsigned long h = hh % s->nbuckets;
        v = xcalloc(1, sizeof(*v));
        v->name = xstrdup(name);
        v->hash = hh;
        v->hook = var_hook_of(name);
        v->id = ++var_id_counter;
        v->next = s->buckets[h];
        s->buckets[h] = v;
        s->count++;
        vcache_drop_name(hh, name); /* a new binding may shadow a cached one */
        var_bump();
        locale_var_touched(name);
        return v;
}

int var_name_noassign(const char* nonnull name)
{
        size_t n = strcspn(name, "[");
#define NOASSIGN_IS(s) (sizeof(s) - 1 == n && !strncmp(name, s, n))
        return NOASSIGN_IS("BASH_SOURCE") || NOASSIGN_IS("BASH_LINENO") ||
               NOASSIGN_IS("BASH_ARGC") || NOASSIGN_IS("BASH_ARGV") ||
               NOASSIGN_IS("FUNCNAME") || NOASSIGN_IS("GROUPS");
#undef NOASSIGN_IS
}

var* nonnull var_set(var_scope* nonnull s, const char* nonnull name)
{
        /* one raw lookup: v is its nameref resolution */
        var* nullable v = var_deref(s, var_find_raw(s, name));
        if (v && !(v->attrs & V_NAMEREF))
                return v;
        /* unresolved nameref: create its target in the global scope */
        char* nullable final_name = NULL;
        int circular = 0;
        var* nullable r = nameref_walk(s, name, NULL, NULL, &final_name, NULL, &circular);
        if (r) {
                free(final_name);
                return v ? v : r;
        }
        if (circular) {
                var* nullable raw = var_find_raw(s, name);
                if (raw)
                        return raw;
                return var_create(scope_root(s), name);
        }
        if (!final_name)
                return var_create(scope_root(s), name); /* conflicting nameref subscript */
        var* nonnull created = var_create(scope_root(s), final_name);
        free(final_name);
        return created;
}

void var_remove(var_scope* nullable s, const char* nonnull name)
{
        if (!s)
                return;
        unsigned long hh = hash_str(name);
        var* nullable* nonnull pp = &s->buckets[hh % s->nbuckets];
        while (*pp) {
                if ((*pp)->hash == hh && strcmp((*pp)->name, name) == 0) {
                        var* nullable v = *pp;
                        *pp = v->next;
                        if (s->cache == v)
                                s->cache = NULL;
                        vcache_drop_name(hh, name); /* a cached binding was removed */
                        s->count--;
                        var_bump();
                        /* name may point into v->name (unset of a nameref) */
                        locale_var_touched(name);
                        int nest_max = (v->hook == VH_NEST_MAX);
                        var_free(v);
                        if (nest_max) {
                                shell* nullable sh = sh_current();
                                if (sh)
                                        sh_nest_max_recompute(sh);
                        }
                        return;
                }
                pp = &(*pp)->next;
        }
}

char* nullable var_get_str(var_scope* nullable s, const char* nonnull name)
{
        var* nullable v = var_find(s, name);
        if (!v)
                return NULL;
        if (v->attrs & V_NAMEREF)
                return NULL; /* unresolved reference */
        if (v->attrs & V_ARRAY)
                return v->array_len && v->array[0] ? v->array[0] : NULL;
        if (v->attrs & V_ASSOC)
                return var_assoc_get(v, "0");
        return v->value;
}

int var_is_set(var_scope* nullable s, const char* nonnull name)
{
        var* nullable v = var_find(s, name);
        if (!v)
                return 0;
        if (v->attrs & V_NAMEREF)
                return 0; /* unresolved reference */
        if (v->attrs & V_ARRAY)
                return var_array_get(v, 0) != NULL;
        if (v->attrs & V_ASSOC)
                return var_assoc_get(v, "0") != NULL;
        return v->value != NULL;
}

void var_array_set(var* nonnull v, size_t idx, const char* nonnull val)
{
        v->assigned = 1;
        if (!(v->attrs & V_ARRAY)) {
                /* convert scalar/assoc to array */
                char* nullable old = v->value;
                if (v->attrs & V_ASSOC) {
                        /* the assoc contents are replaced: free them now */
                        var_assoc_clear(v);
                        free(v->assoc);
                        v->assoc = NULL;
                        v->assoc_cap = 0;
                }
                v->attrs |= V_ARRAY;
                v->attrs &= ~V_ASSOC;
                v->value = NULL;
                v->array = NULL;
                v->array_len = 0;
                sparse_free(v->sparse);
                v->sparse = NULL;
                if (old) {
                        v->array_len = 1;
                        v->array = xcalloc(1, sizeof(char*));
                        v->array[0] = old;
                }
        }
        if (idx >= V_DENSE_MAX) {
                sparse_insert(v, (intmax_t)idx, val);
                return;
        }
        if (idx >= v->array_len) {
                size_t n = idx + 1;
                v->array = xrealloc(v->array, n * sizeof(char*));
                for (size_t i = v->array_len; i < n; i++)
                        v->array[i] = NULL;
                v->array_len = n;
        }
        free(v->array[idx]);
        v->array[idx] = xstrdup(val);
}

char* nullable var_assoc_get(const var* nonnull v, const char* nonnull key)
{
        if (v->assoc_hash) {
                size_t i = assoc_hash_slot(v, key);
                if (!v->assoc_hash[i])
                        return NULL;
                return v->assoc[v->assoc_hash[i] - 1].val;
        }
        for (size_t i = 0; i < v->assoc_len; i++)
                if (strcmp(v->assoc[i].key, key) == 0)
                        return v->assoc[i].val;
        return NULL;
}

void var_assoc_clear(var* nonnull v)
{
        for (size_t i = 0; i < v->assoc_len; i++) {
                free(v->assoc[i].key);
                free(v->assoc[i].val);
        }
        v->assoc_len = 0;
        free(v->assoc_hash);
        v->assoc_hash = NULL;
        v->assoc_hcap = 0;
}

void var_assoc_remove(var* nonnull v, const char* nonnull key)
{
        size_t at = SIZE_MAX;
        if (v->assoc_hash) {
                size_t i = assoc_hash_slot(v, key);
                if (v->assoc_hash[i])
                        at = v->assoc_hash[i] - 1;
        } else {
                for (size_t i = 0; i < v->assoc_len; i++)
                        if (!strcmp(v->assoc[i].key, key)) {
                                at = i;
                                break;
                        }
        }
        if (at == SIZE_MAX)
                return;
        free(v->assoc[at].key);
        free(v->assoc[at].val);
        memmove(&v->assoc[at], &v->assoc[at + 1],
                (v->assoc_len - at - 1) * sizeof(*v->assoc));
        v->assoc_len--;
        if (v->assoc_hash)
                assoc_hash_rebuild(v);
}

/* bash's attribute letters, in bash's order (a A f i n r t x c l u) */
void var_attr_letters(int attrs, char* nonnull buf, size_t n)
{
        size_t k = 0;
        if (n == 0)
                return;
#define ATTR_PUT(ch)                     \
        do {                             \
                if (k + 1 < n)           \
                        buf[k++] = (ch); \
        } while (0)
        if (attrs & V_ARRAY)
                ATTR_PUT('a');
        if (attrs & V_ASSOC)
                ATTR_PUT('A');
        if (attrs & V_INTEGER)
                ATTR_PUT('i');
        if (attrs & V_NAMEREF)
                ATTR_PUT('n');
        if (attrs & V_READONLY)
                ATTR_PUT('r');
        if (attrs & V_TRACE)
                ATTR_PUT('t');
        if (attrs & V_EXPORT)
                ATTR_PUT('x');
        if (attrs & V_CAPCASE)
                ATTR_PUT('c');
        if (attrs & V_LOWER)
                ATTR_PUT('l');
        if (attrs & V_UPPER)
                ATTR_PUT('u');
#undef ATTR_PUT
        buf[k] = 0;
}

/* Release the scalar/indexed-array storage of V without touching attrs.
 *
 * bash discards previous contents when a variable changes type (declaring
 * it associative, or assigning with a key) and when it is cleared, so both
 * paths free the scalar value, dense indexed elements and the sparse tail.
 *
 * Resources: frees v->value, every v->array[i], v->array and v->sparse and
 * resets them to empty; v itself stays owned by its scope. */
static void var_clear_scalar_storage(var* nonnull v)
{
        free(v->value);
        v->value = NULL;
        for (size_t i = 0; i < v->array_len; i++)
                free(v->array[i]);
        free(v->array);
        v->array = NULL;
        v->array_len = 0;
        sparse_free(v->sparse);
        v->sparse = NULL;
}

void var_assoc_set(var* nonnull v, const char* nonnull key, const char* nonnull val)
{
        if (!g_alias_syncing && !strcmp(v->name, "BASH_ALIASES")) {
                if (sh_alias_define(key, val) != 0)
                        return; /* invalid alias name: reject the assignment */
        }
        v->assigned = 1;
        if (!(v->attrs & V_ASSOC)) {
                /* convert to assoc: drop scalar/array contents */
                var_clear_scalar_storage(v);
                v->attrs |= V_ASSOC;
                v->attrs &= ~V_ARRAY;
        }
        if (v->assoc_hash) {
                size_t i = assoc_hash_slot(v, key);
                if (v->assoc_hash[i]) {
                        size_t e = v->assoc_hash[i] - 1;
                        free(v->assoc[e].val);
                        v->assoc[e].val = xstrdup(val);
                        return;
                }
        } else {
                for (size_t i = 0; i < v->assoc_len; i++) {
                        if (strcmp(v->assoc[i].key, key) == 0) {
                                free(v->assoc[i].val);
                                v->assoc[i].val = xstrdup(val);
                                return;
                        }
                }
        }
        if (v->assoc_len == v->assoc_cap) {
                v->assoc_cap = v->assoc_cap ? v->assoc_cap * 2 : 8;
                v->assoc = xrealloc(v->assoc, v->assoc_cap * sizeof(*v->assoc));
        }
        v->assoc[v->assoc_len].key = xstrdup(key);
        v->assoc[v->assoc_len].val = xstrdup(val);
        v->assoc_len++;
        if (!v->assoc_hash || v->assoc_len * 2 >= v->assoc_hcap)
                assoc_hash_rebuild(v);
        else
                v->assoc_hash[assoc_hash_slot(v, key)] = v->assoc_len;
}

static int var_cmp_name(const void* nonnull a, const void* nonnull b)
{
        return strcmp((*(var* const*)a)->name, (*(var* const*)b)->name);
}

/* Collect every variable visible from SH's scope chain, innermost first.
 *
 * Shadowed names appear once (the inner variable wins), temporary command
 * scopes are skipped, and the result is sorted by name for deterministic
 * `set' / `declare -p' output (bash variables.c: all_variables sorts).
 * Shared by builtins.c:bi_set and bdeclare.c:decl_list.
 *
 * Resources: returns an xmalloc'd array of borrowed var* (caller frees the
 * array; elements remain owned by their scopes and are valid until the scope
 * or variable changes); *N_OUT receives the element count.  NULL when empty. */
var* nullable* nullable var_collect_visible(const shell* nonnull sh, size_t* nonnull n_out)
{
        strvec seen;
        sv_init(&seen);
        var* nullable* nullable list = NULL;
        size_t n = 0, cap = 0;
        for (var_scope* nullable s = sh->scope; s; s = s->parent) {
                if (s->temporary)
                        continue;
                for (size_t i = 0; i < s->nbuckets; i++) {
                        for (var* nullable v = s->buckets[i]; v; v = v->next) {
                                int dup = 0;
                                for (size_t k = 0; k < seen.len; k++)
                                        if (!strcmp(seen.v[k], v->name)) {
                                                dup = 1;
                                                break;
                                        }
                                if (dup)
                                        continue;
                                sv_push(&seen, xstrdup(v->name));
                                if (n == cap) {
                                        cap = cap ? cap * 2 : 64;
                                        list = xrealloc(list, cap * sizeof(*list));
                                }
                                list[n++] = v;
                        }
                }
        }
        sv_free(&seen);
        if (n > 1)
                sh_qsort(list, n, sizeof(*list), var_cmp_name);
        *n_out = n;
        return list;
}

void var_clear(var* nonnull v)
{
        var_clear_scalar_storage(v);
        var_assoc_clear(v);
        free(v->assoc);
        v->assoc = NULL;
        v->assoc_cap = 0;
        locale_var_touched(v->name);
        if (v->hook == VH_NEST_MAX) {
                shell* nullable sh = sh_current();
                if (sh)
                        sh_nest_max_recompute(sh);
        }
}
