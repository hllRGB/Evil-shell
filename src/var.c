// vim: set sw=8 ts=8 et:
#include "var.h"

#define SCOPE_BUCKETS 64

static unsigned long hash_str(const char* s)
{
        unsigned long h = 5381;
        while (*s)
                h = ((h << 5) + h) ^ (unsigned char)*s++;
        return h;
}

var_scope* scope_new(var_scope* parent)
{
        var_scope* s = xcalloc(1, sizeof(*s));
        s->buckets = xcalloc(SCOPE_BUCKETS, sizeof(var*));
        s->nbuckets = SCOPE_BUCKETS;
        s->parent = parent;
        return s;
}

static void var_free(var* v)
{
        free(v->name);
        free(v->value);
        for (size_t i = 0; i < v->array_len; i++)
                free(v->array[i]);
        free(v->array);
        for (size_t i = 0; i < v->assoc_len; i++) {
                free(v->assoc[i].key);
                free(v->assoc[i].val);
        }
        free(v->assoc);
        free(v);
}

void scope_free(var_scope* s)
{
        if (!s)
                return;
        for (size_t i = 0; i < s->nbuckets; i++) {
                var* v = s->buckets[i];
                while (v) {
                        var* next = v->next;
                        var_free(v);
                        v = next;
                }
        }
        free(s->buckets);
        free(s);
}

var* var_find_local_raw(var_scope* s, const char* name)
{
        if (!s)
                return NULL;
        unsigned long hh = hash_str(name);
        if (s->cache && s->cache_hash == hh && strcmp(s->cache->name, name) == 0)
                return s->cache;
        unsigned long h = hh % s->nbuckets;
        for (var* v = s->buckets[h]; v; v = v->next)
                if (strcmp(v->name, name) == 0) {
                        s->cache = v;
                        s->cache_hash = hh;
                        return v;
                }
        return NULL;
}

var* var_find_raw(var_scope* s, const char* name)
{
        for (; s; s = s->parent) {
                var* v = var_find_local_raw(s, name);
                if (v)
                        return v;
        }
        return NULL;
}

/* follow nameref chains, starting from v */
static var* var_deref(var_scope* s, var* v)
{
        int guard = 0;
        while (v && (v->attrs & V_NAMEREF) && v->value && guard++ < 16) {
                var* t = var_find_raw(s, v->value);
                if (!t || t == v)
                        break;
                v = t;
        }
        return v;
}

var* var_find(var_scope* s, const char* name)
{
        return var_deref(s, var_find_raw(s, name));
}

static int g_ref_conflict;

int var_nameref_conflict(void)
{
        return g_ref_conflict;
}

var* var_resolve(var_scope* s, const char* name, const char* sub, char** sub_out)
{
        g_ref_conflict = 0;
        /* common case: no nameref -> no allocation */
        var* fv = var_find_raw(s, name);
        if (!fv || !(fv->attrs & V_NAMEREF) || !fv->value) {
                if (sub_out)
                        *sub_out = sub ? xstrdup(sub) : NULL;
                return fv;
        }
        char* cur_name = xstrdup(name);
        char* cur_sub = sub ? xstrdup(sub) : NULL;
        int guard = 0;
        for (;;) {
                var* v = var_find_raw(s, cur_name);
                if (!v || !(v->attrs & V_NAMEREF) || !v->value || guard++ > 16) {
                        free(cur_name);
                        if (sub_out)
                                *sub_out = cur_sub;
                        else
                                free(cur_sub);
                        return v;
                }
                const char* br = strchr(v->value, '[');
                char* tname;
                char* tsub = NULL;
                if (br) {
                        tname = xstrndup(v->value, (size_t)(br - v->value));
                        const char* rb = strrchr(br, ']');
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
                                g_ref_conflict = 1;
                                if (sub_out)
                                        *sub_out = NULL;
                                return NULL;
                        }
                        cur_sub = tsub;
                }
        }
}

var* var_find_local(var_scope* s, const char* name)
{
        return var_deref(s, var_find_local_raw(s, name));
}

static unsigned long var_id_counter;

var* var_create(var_scope* s, const char* name)
{
        var* v = var_find_local(s, name);
        if (v)
                return v;
        unsigned long h = hash_str(name) % s->nbuckets;
        v = xcalloc(1, sizeof(*v));
        v->name = xstrdup(name);
        v->id = ++var_id_counter;
        v->next = s->buckets[h];
        s->buckets[h] = v;
        s->count++;
        return v;
}

static var_scope* scope_root(var_scope* s)
{
        while (s->parent)
                s = s->parent;
        return s;
}

var* var_set(var_scope* s, const char* name)
{
        var* v = var_find(s, name);
        if (v && !(v->attrs & V_NAMEREF))
                return v;
        /* unresolved nameref: create its target in the global scope */
        var* r = var_find_raw(s, name);
        int guard = 0;
        while (r && (r->attrs & V_NAMEREF) && r->value && guard++ < 16) {
                var* t = var_find_raw(s, r->value);
                if (!t)
                        return var_create(scope_root(s), r->value);
                r = t;
        }
        if (v)
                return v;
        return var_create(scope_root(s), name);
}

void var_remove(var_scope* s, const char* name)
{
        if (!s)
                return;
        unsigned long h = hash_str(name) % s->nbuckets;
        var** pp = &s->buckets[h];
        while (*pp) {
                if (strcmp((*pp)->name, name) == 0) {
                        var* v = *pp;
                        *pp = v->next;
                        if (s->cache == v)
                                s->cache = NULL;
                        var_free(v);
                        s->count--;
                        return;
                }
                pp = &(*pp)->next;
        }
}

char* var_get_str(var_scope* s, const char* name)
{
        var* v = var_find(s, name);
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

int var_is_set(var_scope* s, const char* name)
{
        var* v = var_find(s, name);
        if (!v)
                return 0;
        if (v->attrs & V_NAMEREF)
                return 0; /* unresolved reference */
        if (v->attrs & V_ARRAY)
                return v->array_len > 0;
        if (v->attrs & V_ASSOC)
                return v->assoc_len > 0;
        return v->value != NULL;
}

void var_array_set(var* v, size_t idx, const char* val)
{
        v->assigned = 1;
        if (!(v->attrs & V_ARRAY)) {
                /* convert scalar to array */
                char* old = v->value;
                v->attrs |= V_ARRAY;
                v->attrs &= ~V_ASSOC;
                v->value = NULL;
                v->array = NULL;
                v->array_len = 0;
                if (old) {
                        v->array_len = 1;
                        v->array = xcalloc(1, sizeof(char*));
                        v->array[0] = old;
                }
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

char* var_assoc_get(var* v, const char* key)
{
        for (size_t i = 0; i < v->assoc_len; i++)
                if (strcmp(v->assoc[i].key, key) == 0)
                        return v->assoc[i].val;
        return NULL;
}

void var_assoc_set(var* v, const char* key, const char* val)
{
        v->assigned = 1;
        if (!(v->attrs & V_ASSOC)) {
                /* convert to assoc: drop scalar/array contents */
                free(v->value);
                v->value = NULL;
                for (size_t i = 0; i < v->array_len; i++)
                        free(v->array[i]);
                free(v->array);
                v->array = NULL;
                v->array_len = 0;
                v->attrs |= V_ASSOC;
                v->attrs &= ~V_ARRAY;
        }
        for (size_t i = 0; i < v->assoc_len; i++) {
                if (strcmp(v->assoc[i].key, key) == 0) {
                        free(v->assoc[i].val);
                        v->assoc[i].val = xstrdup(val);
                        return;
                }
        }
        if (v->assoc_len == v->assoc_cap) {
                v->assoc_cap = v->assoc_cap ? v->assoc_cap * 2 : 8;
                v->assoc = xrealloc(v->assoc, v->assoc_cap * sizeof(*v->assoc));
        }
        v->assoc[v->assoc_len].key = xstrdup(key);
        v->assoc[v->assoc_len].val = xstrdup(val);
        v->assoc_len++;
}

void var_clear(var* v)
{
        free(v->value);
        v->value = NULL;
        for (size_t i = 0; i < v->array_len; i++)
                free(v->array[i]);
        free(v->array);
        v->array = NULL;
        v->array_len = 0;
        for (size_t i = 0; i < v->assoc_len; i++) {
                free(v->assoc[i].key);
                free(v->assoc[i].val);
        }
        free(v->assoc);
        v->assoc = NULL;
        v->assoc_len = 0;
        v->assoc_cap = 0;
}
