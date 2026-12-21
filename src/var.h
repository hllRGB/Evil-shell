// vim: set sw=8 ts=8 et:
#ifndef SH_VAR_H
#define SH_VAR_H

#include "util.h"

#define V_EXPORT 0x0001
#define V_READONLY 0x0002
#define V_INTEGER 0x0004
#define V_ARRAY 0x0008
#define V_ASSOC 0x0010
#define V_LOCAL 0x0020
#define V_NAMEREF 0x0040
#define V_UPPER 0x0080
#define V_LOWER 0x0100
#define V_TRACE 0x0200
#define V_CAPCASE 0x0400

typedef struct assoc_kv {
        char* key;
        char* val;
} assoc_kv;

typedef struct var {
        char* name;
        char* value;  /* scalar */
        char** array; /* indexed array, NULL entries = unset */
        size_t array_len;
        assoc_kv* assoc; /* associative array */
        size_t assoc_len;
        size_t assoc_cap;
        int attrs;
        int assigned;     /* array/assoc got a compound assignment */
        unsigned long id; /* unique per var, guards stale pointers */
        struct var* next;
} var;

typedef struct var_scope {
        var** buckets;
        size_t nbuckets;
        size_t count;
        struct var_scope* parent;
        /* one-entry lookup cache (invalidated on removal) */
        var* cache;
        unsigned long cache_hash;
} var_scope;

var_scope* nonnull scope_new(var_scope* nullable parent);
void scope_free(var_scope* nullable s);

var* nullable var_find(var_scope* nullable s, const char* nonnull name);     /* follows namerefs */
var* nullable var_find_raw(var_scope* nullable s, const char* nonnull name); /* does not follow */
var* nullable var_find_local(var_scope* nullable s, const char* nonnull name);
var* nullable var_find_local_raw(var_scope* nullable s, const char* nonnull name);
/* resolve name[sub] through namerefs; *sub_out receives the effective
 * subscript (malloc'ed) or NULL */
var* nullable var_resolve(var_scope* nullable s, const char* nonnull name,
                          const char* nullable sub, char** nullable sub_out);
/* set when the last var_resolve hit a nameref whose target already had a
 * subscript while the caller supplied one too (invalid reference) */
int var_nameref_conflict(void);
var* nonnull var_create(var_scope* nonnull s, const char* nonnull name);
void var_remove(var_scope* nullable s, const char* nonnull name);

/* find in chain; update if found, else create in global (bottom) scope */
var* nonnull var_set(var_scope* nonnull s, const char* nonnull name);
char* nullable var_get_str(var_scope* nullable s, const char* nonnull name);
int var_is_set(var_scope* nullable s, const char* nonnull name);

void var_array_set(var* nonnull v, size_t idx, const char* nonnull val);
void var_assoc_set(var* nonnull v, const char* nonnull key, const char* nonnull val);
char* nullable var_assoc_get(var* nonnull v, const char* nonnull key);
void var_clear(var* nonnull v);

#endif
