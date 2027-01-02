// vim: set sw=8 ts=8 et:
#ifndef SH_VAR_H
#define SH_VAR_H

#include "util.h"

#define V_EXPORT 0x0001
#define V_READONLY 0x0002
#define V_INTEGER 0x0004
#define V_ARRAY 0x0008
#define V_ASSOC 0x0010
#define V_NAMEREF 0x0040
#define V_UPPER 0x0080
#define V_LOWER 0x0100
#define V_TRACE 0x0200
#define V_CAPCASE 0x0400
#define V_NOASSIGN 0x0800

typedef struct assoc_kv {
        char* nonnull key;
        char* nonnull val;
} assoc_kv;

/* up to 1 KiB stays in the dense prefix */
#define V_DENSE_MAX (1024 / sizeof(char*))

typedef struct sparse_node {
        struct sparse_node* nullable next;
        struct sparse_node* nullable prev; /* main (sorted) list only */
        intmax_t idx;
        char* nonnull val;
} sparse_node;

/* sparse tail of an indexed array: hash for access, sorted list for
 * iteration, pending list merged lazily */
typedef struct var_sparse {
        sparse_node * nullable * nullable hash; /* open addressing, tombstoned */
        size_t cap;
        size_t used;
        size_t count;
        sparse_node* nullable main_head;
        sparse_node* nullable main_tail;
        sparse_node* nullable pending_head;
        intmax_t max_idx;
        int dirty;
} var_sparse;

/* special-variable hooks: assigned once at var_create by name, dispatched on
 * every value change without strcmp */
typedef enum {
        VH_NONE = 0,
        VH_RANDOM,     /* reseed PRNG */
        VH_SECONDS,    /* reset start_time */
        VH_DIRSTACK,   /* sync directory stack from array */
        VH_BASH_ARGV0, /* assigning changes $0 */
        VH_LOCALE,     /* LANG / LC_* -> setlocale */
        VH_NEST_MAX,   /* EVIL_NEST_MAX -> cached int in shell */
        VH_BASH_COMMAND, /* unsetting stops BASH_COMMAND auto-refresh */
} var_hook_kind;

typedef struct var {
        char* nonnull name;
        char* nullable value;           /* scalar */
        char* nullable* nullable array; /* indexed array, dense prefix, NULL entries = unset */
        size_t array_len;
        var_sparse* nullable sparse; /* indices >= V_DENSE_MAX */
        assoc_kv* nullable assoc;    /* associative array */
        size_t assoc_len;
        size_t assoc_cap;
        size_t* nullable assoc_hash; /* key -> index+1, open addressing */
        size_t assoc_hcap;
        int attrs;
        int assigned;       /* array/assoc got a compound assignment */
        unsigned long id;   /* unique per var, guards stale pointers */
        unsigned long hash; /* hash_str(name): compare before strcmp */
        unsigned char hook; /* var_hook_kind: special-variable change hook */
        struct var* nullable next;
} var;

typedef struct var_scope {
        var * nullable * nonnull buckets;
        size_t nbuckets;
        size_t count;
        struct var_scope* nullable parent;
        int temporary; /* command-local scope for prefix assignments */
        /* one-entry lookup cache (invalidated on removal) */
        var* nullable cache;
        unsigned long cache_hash;
} var_scope;

var_scope* nonnull scope_new(var_scope* nullable parent);
void scope_free(var_scope* nullable s);
/* monotonically increasing: changes whenever a var* may become stale */
unsigned long var_generation(void);

/* special bash arrays whose values may not be assigned (noassign) */
int var_name_noassign(const char* nonnull name);
var* nullable var_find(var_scope* nullable s, const char* nonnull name);     /* follows namerefs */
var* nullable var_find_raw(var_scope* nullable s, const char* nonnull name); /* does not follow */
var* nullable var_find_local(var_scope* nullable s, const char* nonnull name);
var* nullable var_find_local_raw(var_scope* nullable s, const char* nonnull name);
/* resolve name[sub] through namerefs; *sub_out receives the effective
 * subscript (malloc'ed) or NULL; *conflict is set when the target already
 * had a subscript while the caller supplied one too (invalid reference) */
var* nullable var_resolve(var_scope* nullable s, const char* nonnull name,
                          const char* nullable sub, char* nullable* nullable sub_out,
                          int* nullable conflict);
var* nullable var_resolve_ex(var_scope* nullable s, const char* nonnull name,
                             const char* nullable sub, char* nullable* nullable sub_out,
                             char* nullable* nullable name_out, int* nullable conflict,
                             int* nullable circular);
/* the final target of a nameref chain, formatted as written (name[sub]) */
char* nonnull var_nameref_target(var_scope* nonnull s, const char* nonnull name);
var* nonnull var_create(var_scope* nonnull s, const char* nonnull name);
void var_remove(var_scope* nullable s, const char* nonnull name);

/* find in chain; update if found, else create in global (bottom) scope */
var* nonnull var_set(var_scope* nonnull s, const char* nonnull name);
char* nullable var_get_str(var_scope* nullable s, const char* nonnull name);
int var_is_set(var_scope* nullable s, const char* nonnull name);

void var_array_set(var* nonnull v, size_t idx, const char* nonnull val);
char* nullable var_array_get(const var* nonnull v, intmax_t idx);
void var_array_unset(var* nonnull v, intmax_t idx);
/* drop every element (dense prefix and sparse tail) */
void var_array_clear(var* nonnull v);
intmax_t var_array_max(const var* nonnull v);
size_t var_array_count(const var* nonnull v);

/* iterate set elements in ascending index order */
typedef struct var_array_iter {
        var* nonnull v;
        size_t pos;
        sparse_node* nullable node;
} var_array_iter;
void var_array_iter_init(var_array_iter* nonnull it, var* nonnull v);
int var_array_iter_next(var_array_iter* nonnull it, intmax_t* nonnull idx,
                        char* nonnull* nonnull val);
void var_assoc_set(var* nonnull v, const char* nonnull key, const char* nonnull val);
char* nullable var_assoc_get(const var* nonnull v, const char* nonnull key);
/* remove every element (attributes are kept) */
void var_assoc_clear(var* nonnull v);
/* remove one element by key */
void var_assoc_remove(var* nonnull v, const char* nonnull key);
/* bash's attribute letters, in bash's order (aAf(inrtxclu) */
void var_attr_letters(int attrs, char* nonnull buf, size_t n);
/* collect visible variables (innermost wins, sorted by name); caller frees array */
struct shell;
var* nullable* nullable var_collect_visible(const struct shell* nonnull sh, size_t* nonnull n_out);
void var_clear(var* nonnull v);

/* type definitions */
typedef struct {
        var_scope* nullable scope; /* start of the lookup chain */
        var* nullable v;
        unsigned long hash;
        unsigned long gen;
} vcache_ent;

#endif
