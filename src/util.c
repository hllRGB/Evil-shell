#include "util.h"

#include <wchar.h>

char *xstrdup(const char *s)
{
	char *p = strdup(s);
	if (!p)
		die("out of memory");
	return p;
}

char *xstrndup(const char *s, size_t n)
{
	char *p = strndup(s, n);
	if (!p)
		die("out of memory");
	return p;
}

void die(const char *fmt, ...)
{
	va_list ap;
	fflush(stdout);
	fputs("evsh: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(2);
}

void warnx_(const char *fmt, ...)
{
	va_list ap;
	fflush(stdout);
	fputs("evsh: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

/* ---- arena (memm-backed) ---- */

void arena_init(arena *a)
{
	stinit(a);
}

void *arena_alloc(arena *a, size_t n)
{
	return stalignalloc(a, n, (uint8_t)_Alignof(max_align_t));
}

char *arena_strdup(arena *a, const char *s)
{
	return arena_strndup(a, s, strlen(s));
}

char *arena_strndup(arena *a, const char *s, size_t n)
{
	char *p = stalloc(a, n + 1);
	memcpy(p, s, n);
	p[n] = '\0';
	return p;
}

void arena_reset(arena *a)
{
	stflush(a);
}

void arena_destroy(arena *a)
{
	stclear(a);
}

arena_checkpoint arena_save(arena *a)
{
	return stcheckpoint(a);
}

void arena_restore(arena *a, arena_checkpoint cp)
{
	strewind(a, cp);
}

/* ---- string buffer ---- */

void sb_init(strbuf *b)
{
	b->s = NULL;
	b->len = 0;
	b->cap = 0;
}

static void sb_grow(strbuf *b, size_t extra)
{
	if (b->len + extra + 1 <= b->cap)
		return;
	size_t nc = b->cap ? b->cap : 64;
	while (nc < b->len + extra + 1)
		nc *= 2;
	b->s = xrealloc(b->s, nc);
	b->cap = nc;
}

void sb_putc(strbuf *b, int c)
{
	sb_grow(b, 1);
	b->s[b->len++] = (char)c;
	b->s[b->len] = '\0';
}

void sb_putn(strbuf *b, const char *s, size_t n)
{
	sb_grow(b, n);
	memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = '\0';
}

void sb_puts(strbuf *b, const char *s)
{
	sb_putn(b, s, strlen(s));
}

void sb_printf(strbuf *b, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	va_list ap2;
	va_copy(ap2, ap);
	int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n < 0) {
		va_end(ap2);
		return;
	}
	sb_grow(b, (size_t)n);
	vsnprintf(b->s + b->len, (size_t)n + 1, fmt, ap2);
	va_end(ap2);
	b->len += (size_t)n;
}

char *sb_finish(strbuf *b)
{
	if (!b->s)
		return xstrdup("");
	char *s = b->s;
	b->s = NULL;
	b->len = b->cap = 0;
	return s;
}

void sb_free(strbuf *b)
{
	free(b->s);
	sb_init(b);
}

/* ---- string vector ---- */

void sv_init(strvec *sv)
{
	sv->v = NULL;
	sv->len = 0;
	sv->cap = 0;
}

void sv_push(strvec *sv, char *s)
{
	/* keep one trailing NULL slot so the vector doubles as a C array */
	if (sv->len + 1 >= sv->cap) {
		sv->cap = sv->cap ? sv->cap * 2 : 8;
		sv->v = xrealloc(sv->v, sv->cap * sizeof(char *));
	}
	sv->v[sv->len++] = s;
	sv->v[sv->len] = NULL;
}

void sv_push_owned(strvec *sv, char *s)
{
	sv_push(sv, s);
}

void sv_free(strvec *sv)
{
	for (size_t i = 0; i < sv->len; i++)
		free(sv->v[i]);
	free(sv->v);
	sv_init(sv);
}

/* ---- quote-aware scanning ---- */

static const char *to_end(const char *p, const char *end)
{
	return end ? end : p + strlen(p);
}

const char *scan_skip_sq(const char *p, const char *end)
{
	end = to_end(p, end);
	p++; /* opening ' */
	while (p < end && *p != '\'')
		p++;
	return p < end ? p + 1 : end;
}

static const char *ansi_c_end(const char *p, const char *end)
{
	p++;
	while (p < end) {
		if (*p == '\\') {
			p += (p + 1 < end) ? 2 : 1;
			continue;
		}
		if (*p == '\'')
			return p + 1;
		p++;
	}
	return end;
}

const char *scan_skip_bt(const char *p, const char *end)
{
	end = to_end(p, end);
	p++;
	while (p < end) {
		if (*p == '\\')
			p += (p + 1 < end) ? 2 : 1;
		else if (*p == '`')
			return p + 1;
		else
			p++;
	}
	return end;
}

const char *scan_skip_group(const char *p, const char *end, int open, int close);

const char *scan_skip_dq(const char *p, const char *end)
{
	end = to_end(p, end);
	p++;
	while (p < end) {
		char c = *p;
		if (c == '\\')
			p += (p + 1 < end) ? 2 : 1;
		else if (c == '"')
			return p + 1;
		else if (c == '`')
			p = scan_skip_bt(p, end);
		else if (c == '$' && p + 1 < end && p[1] == '(')
			p = scan_skip_group(p + 2, end, '(', ')');
		else if (c == '$' && p + 1 < end && p[1] == '{')
			p = scan_skip_group(p + 2, end, '{', '}');
		else
			p++;
	}
	return end;
}

const char *scan_skip_dollar(const char *p, const char *end)
{
	if (p + 1 >= end)
		return p + 1;
	char n = p[1];
	if (n == '(')
		return scan_skip_group(p + 2, end, '(', ')');
	if (n == '{')
		return scan_skip_group(p + 2, end, '{', '}');
	if (n == '\'')
		return ansi_c_end(p + 1, end);
	if (n == '"')
		return scan_skip_dq(p + 1, end);
	return p + 1;
}

const char *scan_skip_group(const char *p, const char *end, int open, int close)
{
	end = to_end(p, end);
	int depth = 1;
	while (p < end) {
		char c = *p;
		if (c == '\\') {
			p += (p + 1 < end) ? 2 : 1;
			continue;
		}
		if (c == '\'') {
			p = scan_skip_sq(p, end);
			continue;
		}
		if (c == '"') {
			p = scan_skip_dq(p, end);
			continue;
		}
		if (c == '`') {
			p = scan_skip_bt(p, end);
			continue;
		}
		if (c == '$' && p + 1 < end && (p[1] == '(' || p[1] == '{')) {
			p = scan_skip_dollar(p, end);
			continue;
		}
		if (c == open)
			depth++;
		else if (c == close) {
			depth--;
			if (depth == 0)
				return p + 1;
		}
		p++;
	}
	return end;
}

const char *scan_dparen_end(const char *p, const char *end)
{
	int depth = 0;
	while (p < end) {
		char c = *p;
		if (c == '\\' && p + 1 < end) {
			p += 2;
			continue;
		}
		if (c == '\'' || c == '"') {
			p = (c == '\'') ? scan_skip_sq(p, end) : scan_skip_dq(p, end);
			continue;
		}
		if (c == '[') {
			/* array subscript: brackets balanced */
			int bd = 0;
			while (p < end) {
				if (*p == '[')
					bd++;
				else if (*p == ']') {
					bd--;
					if (bd == 0) {
						p++;
						break;
					}
				}
				p++;
			}
			continue;
		}
		if (c == '(') {
			depth++;
			p++;
			continue;
		}
		if (c == ')') {
			if (depth == 0) {
				if (p + 1 < end && p[1] == ')')
					return p;
				p++;
				continue;
			}
			depth--;
			p++;
			continue;
		}
		p++;
	}
	return NULL;
}

/* ---- multibyte ---- */

size_t mb_char_bytes(const char *s)
{
	if (!*s || !MB_CUR_MAX)
		return *s ? 1 : 0;
	mbstate_t st;
	memset(&st, 0, sizeof(st));
	size_t r = mbrlen(s, MB_CUR_MAX, &st);
	if (r == (size_t)-1 || r == (size_t)-2 || r == 0)
		return 1; /* invalid or incomplete: treat as one byte */
	return r;
}

size_t mb_str_len(const char *s)
{
	size_t n = 0;
	if (!s)
		return 0;
	while (*s) {
		s += mb_char_bytes(s);
		n++;
	}
	return n;
}

size_t mb_byte_off(const char *s, size_t char_idx)
{
	size_t off = 0;
	while (char_idx-- && s[off])
		off += mb_char_bytes(s + off);
	return off;
}
