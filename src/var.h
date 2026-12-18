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

typedef struct assoc_kv {
	char *key;
	char *val;
} assoc_kv;

typedef struct var {
	char *name;
	char *value;	 /* scalar */
	char **array;	 /* indexed array, NULL entries = unset */
	size_t array_len;
	assoc_kv *assoc; /* associative array */
	size_t assoc_len;
	size_t assoc_cap;
	int attrs;
	struct var *next;
} var;

typedef struct var_scope {
	var **buckets;
	size_t nbuckets;
	size_t count;
	struct var_scope *parent;
} var_scope;

var_scope *scope_new(var_scope *parent);
void scope_free(var_scope *s);

var *var_find(var_scope *s, const char *name);	   /* follows namerefs */
var *var_find_raw(var_scope *s, const char *name);  /* does not follow */
var *var_find_local(var_scope *s, const char *name);
var *var_find_local_raw(var_scope *s, const char *name);
/* resolve name[sub] through namerefs; *sub_out receives the effective
 * subscript (malloc'ed) or NULL */
var *var_resolve(var_scope *s, const char *name, const char *sub, char **sub_out);
var *var_create(var_scope *s, const char *name);
void var_remove(var_scope *s, const char *name);

/* find in chain; update if found, else create in global (bottom) scope */
var *var_set(var_scope *s, const char *name);
char *var_get_str(var_scope *s, const char *name);
int var_is_set(var_scope *s, const char *name);

void var_array_set(var *v, size_t idx, const char *val);
void var_assoc_set(var *v, const char *key, const char *val);
char *var_assoc_get(var *v, const char *key);
void var_clear(var *v);

#endif
