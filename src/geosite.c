#define _POSIX_C_SOURCE 200809L
#define PCRE2_CODE_UNIT_WIDTH 8
#include "geosite.h"
#include <pcre2.h>
#if PCRE2_MAJOR < 10 || (PCRE2_MAJOR == 10 && PCRE2_MINOR < 42)
#error "libgeosite requires PCRE2 10.42 or newer"
#endif
#include "platform.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <limits.h>
#include <errno.h>
#define MAX_FILE (128u * 1024u * 1024u)
#define MAX_RULES 2000000u
#define MAX_GROUPS 100000u
#define MAX_TEXT 8192u
#define MAX_ATTRS 128u
typedef struct {
    const unsigned char *p, *end;
} reader;
typedef struct {
    char *value;
    gs_type type;
    char **attrs;
    size_t nattrs;
    pcre2_code *regex;
} rule;
typedef struct {
    char *name;
    rule *rules;
    size_t count, capacity;
} group;
typedef struct {
    gs_atomic_uint refs, live;
} generations;
typedef struct {
    const rule *value;
    size_t group;
} rule_ref;
struct gs_snapshot {
    generations *owner;
    pcre2_match_context *limits;
    rule_ref *exact, *suffix, *other;
    size_t nexact, nsuffix, nother;
    gs_atomic_uint refs;
    uint64_t generation;
    group *groups;
    size_t count, capacity, rules;
};
struct gs_db {
    generations *owner;
    gs_rwlock lock;
    gs_mutex reload;
    gs_snapshot *current;
    char **selectors;
    size_t selector_count;
    bool filtered;
};
static int fail(gs_error *e, const char *fmt, ...) {
    if (e) {
        va_list a;
        va_start(a, fmt);
        vsnprintf(e->message, sizeof(e->message), fmt, a);
        va_end(a);
    }
    return -1;
}
static void clear(gs_error *e) {
    if (e)
        e->message[0] = 0;
}
static int varint(reader *r, uint64_t *v) {
    *v = 0;
    for (unsigned i = 0; i < 10; i++) {
        if (r->p == r->end)
            return -1;
        unsigned b = *r->p++;
        if (i == 9 && b > 1)
            return -1;
        *v |= (uint64_t)(b & 127) << (7 * i);
        if (!(b & 128))
            return 0;
    }
    return -1;
}
static int bytes(reader *r, reader *sub) {
    uint64_t n;
    if (varint(r, &n) < 0 || n > (uint64_t)(r->end - r->p))
        return -1;
    sub->p = r->p;
    sub->end = r->p + (size_t)n;
    r->p = sub->end;
    return 0;
}
static int skip(reader *r, unsigned wire) {
    uint64_t v;
    reader sub;
    size_t n;
    switch (wire) {
    case 0:
        return varint(r, &v);
    case 1:
        n = 8;
        break;
    case 2:
        return bytes(r, &sub);
    case 5:
        n = 4;
        break;
    default:
        return -1;
    }
    if ((size_t)(r->end - r->p) < n)
        return -1;
    r->p += n;
    return 0;
}
static int key(reader *r, unsigned *field, unsigned *wire) {
    uint64_t k;
    if (varint(r, &k) < 0 || (k >> 3) == 0 || (k >> 3) > 0x1fffffff)
        return -1;
    *field = (unsigned)(k >> 3);
    *wire = (unsigned)(k & 7);
    return 0;
}
static char *string(reader *r) {
    reader sub;
    if (bytes(r, &sub) < 0)
        return NULL;
    size_t n = (size_t)(sub.end - sub.p);
    if (!n || n > MAX_TEXT || memchr(sub.p, 0, n))
        return NULL;
    char *s = malloc(n + 1);
    if (s) {
        memcpy(s, sub.p, n);
        s[n] = 0;
    }
    return s;
}
static void generations_release(generations *g) {
    if (g && gs_atomic_sub(&g->refs) == 1)
        free(g);
}
static void attach(gs_snapshot *s, generations *g) {
    s->owner = g;
    gs_atomic_add(&g->refs);
    gs_atomic_add(&g->live);
}
static void rule_free(rule *r) {
    free(r->value);
    for (size_t i = 0; i < r->nattrs; i++)
        free(r->attrs[i]);
    free(r->attrs);
    pcre2_code_free(r->regex);
}
void GS_CALL gs_release(gs_snapshot *s) {
    if (!s || gs_atomic_sub(&s->refs) != 1)
        return;
    for (size_t i = 0; i < s->count; i++) {
        group *g = &s->groups[i];
        free(g->name);
        for (size_t j = 0; j < g->count; j++)
            rule_free(&g->rules[j]);
        free(g->rules);
    }
    if (s->owner) {
        gs_atomic_sub(&s->owner->live);
        generations_release(s->owner);
    }
    pcre2_match_context_free(s->limits);
    free(s->exact);
    free(s->suffix);
    free(s->other);
    free(s->groups);
    free(s);
}
static pcre2_match_context *create_match_limits(void) {
    pcre2_match_context *mc = pcre2_match_context_create(NULL);
    if (!mc)
        return NULL;
    pcre2_set_match_limit(mc, 100000);
    pcre2_set_depth_limit(mc, 1000);
    pcre2_set_heap_limit(mc, 1024);
    return mc;
}
typedef struct {
    max_align_t align;
    unsigned char buf[512];
} stack_arena_buf;
typedef struct {
    unsigned char *base;
    size_t size, used;
    void *slot0, *slot1;
} stack_arena;
static void *arena_malloc(PCRE2_SIZE size, void *data) {
    stack_arena *a = data;
    size_t align = sizeof(max_align_t);
    size_t offset = (a->used + align - 1) & ~(align - 1);
    if (size <= a->size && offset <= a->size - (size_t)size) {
        void *p = a->base + offset;
        if (!a->slot0) {
            a->used = offset + (size_t)size;
            a->slot0 = p;
            return p;
        }
        if (!a->slot1) {
            a->used = offset + (size_t)size;
            a->slot1 = p;
            return p;
        }
    }
    return malloc((size_t)size);
}
static void arena_free(void *ptr, void *data) {
    stack_arena *a = data;
    if (!ptr || ptr == a->slot0 || ptr == a->slot1)
        return;
    free(ptr);
}
static int parse_selector(const char *selector, size_t *tag_len, const char **attr_out) {
    if (!selector)
        return -1;
    const char *attr = strchr(selector, '@');
    size_t taglen = attr ? (size_t)(attr - selector) : strlen(selector);
    if (!taglen || taglen > MAX_TEXT ||
        (attr && (!*++attr || strchr(attr, '@') || strlen(attr) > MAX_TEXT)))
        return -1;
    if (tag_len)
        *tag_len = taglen;
    if (attr_out)
        *attr_out = attr;
    return 0;
}
static void free_selectors(char **items, size_t count) {
    if (!items)
        return;
    for (size_t i = 0; i < count; i++)
        free(items[i]);
    free(items);
}
static int attribute(reader r, rule *out) {
    char *name = NULL;
    unsigned f, w;
    while (r.p < r.end) {
        if (key(&r, &f, &w) < 0)
            goto bad;
        if (f == 1) {
            if (w != 2 || name || !(name = string(&r)))
                goto bad;
        } else if (skip(&r, w) < 0)
            goto bad;
    }
    if (!name || out->nattrs >= MAX_ATTRS)
        goto bad;
    char **a = realloc(out->attrs, (out->nattrs + 1) * sizeof(*a));
    if (!a)
        goto bad;
    out->attrs = a;
    out->attrs[out->nattrs++] = name;
    return 0;
bad:
    free(name);
    return -1;
}
static int normalize(const char *s, char out[254], size_t *len_out) {
    size_t n = strlen(s);
    if (n && s[n - 1] == '.')
        n--;
    if (!n || n > 253)
        return -1;
    size_t label = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '.') {
            if (!label || label > 63)
                return -1;
            label = 0;
        } else {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_'))
                return -1;
            label++;
        }
        out[i] = (char)((c >= 'A' && c <= 'Z') ? c + 32 : c);
    }
    if (!label || label > 63)
        return -1;
    out[n] = 0;
    if (len_out)
        *len_out = n;
    return 0;
}
static int parse_rule(reader r, rule *out, gs_error *e) {
    unsigned f, w;
    uint64_t type = 0;
    bool seen = false;
    while (r.p < r.end) {
        if (key(&r, &f, &w) < 0)
            goto bad;
        if (f == 1) {
            if (w != 0 || seen || varint(&r, &type) < 0)
                goto bad;
            seen = true;
        } else if (f == 2) {
            if (w != 2 || out->value || !(out->value = string(&r)))
                goto bad;
        } else if (f == 3) {
            reader sub;
            if (w != 2 || bytes(&r, &sub) < 0 || attribute(sub, out) < 0)
                goto bad;
        } else if (skip(&r, w) < 0)
            goto bad;
    }
    if (!out->value || type > 3)
        goto bad;
    out->type = (gs_type)type;
    if (type == GS_REGEXP) {
        int code;
        PCRE2_SIZE offset;
        out->regex = pcre2_compile((PCRE2_SPTR)out->value, PCRE2_ZERO_TERMINATED,
                                   PCRE2_NEVER_UTF | PCRE2_NEVER_UCP, &code, &offset, NULL);
        if (!out->regex)
            return fail(e, "regex compilation failed at offset %zu (code %d)", (size_t)offset,
                        code);
    } else {
        for (char *p = out->value; *p; p++)
            if (*p >= 'A' && *p <= 'Z')
                *p = (char)(*p + 32);
        if (type == GS_FULL || type == GS_DOMAIN) {
            char name[254];
            if (normalize(out->value, name, NULL) < 0)
                goto bad;
            strcpy(out->value, name);
        }
    }
    return 0;
bad:
    return fail(e, "invalid domain rule/attribute or unsupported rule type");
}
static int parse_group(reader r, gs_snapshot *s, gs_error *e) {
    if (s->count >= MAX_GROUPS)
        return fail(e, "group limit exceeded");
    if (s->count == s->capacity) {
        size_t n = s->capacity ? s->capacity * 2 : 32;
        group *p = realloc(s->groups, n * sizeof(*p));
        if (!p)
            return fail(e, "out of memory");
        s->groups = p;
        s->capacity = n;
    }
    group *g = &s->groups[s->count++];
    memset(g, 0, sizeof(*g));
    unsigned f, w;
    while (r.p < r.end) {
        if (key(&r, &f, &w) < 0)
            goto bad;
        if (f == 1) {
            if (w != 2 || g->name || !(g->name = string(&r)))
                goto bad;
        } else if (f == 2) {
            reader sub;
            if (w != 2 || bytes(&r, &sub) < 0 || s->rules >= MAX_RULES)
                goto bad;
            if (g->count == g->capacity) {
                size_t n = g->capacity ? g->capacity * 2 : 32;
                rule *p = realloc(g->rules, n * sizeof(*p));
                if (!p)
                    return fail(e, "out of memory");
                g->rules = p;
                g->capacity = n;
            }
            rule *v = &g->rules[g->count++];
            memset(v, 0, sizeof(*v));
            s->rules++;
            if (parse_rule(sub, v, e) < 0)
                return -1;
        } else if (skip(&r, w) < 0)
            goto bad;
    }
    if (!g->name)
        goto bad;
    for (char *p = g->name; *p; p++) {
        if (*p >= 'A' && *p <= 'Z')
            *p = (char)(*p + 32);
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' ||
              *p == '.' || *p == '!'))
            goto bad;
    }
    return 0;
bad:
    return fail(e, "invalid group or resource limit exceeded");
}
static int compare_group(const void *a, const void *b) {
    return strcmp(((const group *)a)->name, ((const group *)b)->name);
}
static int compare_ref(const void *a, const void *b) {
    return strcmp(((const rule_ref *)a)->value->value, ((const rule_ref *)b)->value->value);
}
static int build_indexes(gs_snapshot *s, gs_error *e) {
    for (size_t i = 0; i < s->count; i++)
        for (size_t j = 0; j < s->groups[i].count; j++) {
            gs_type t = s->groups[i].rules[j].type;
            if (t == GS_FULL)
                s->nexact++;
            else if (t == GS_DOMAIN)
                s->nsuffix++;
            else
                s->nother++;
        }
    s->exact = calloc(s->nexact ? s->nexact : 1, sizeof(rule_ref));
    s->suffix = calloc(s->nsuffix ? s->nsuffix : 1, sizeof(rule_ref));
    s->other = calloc(s->nother ? s->nother : 1, sizeof(rule_ref));
    if (!s->exact || !s->suffix || !s->other)
        return fail(e, "out of memory building indexes");
    size_t a = 0, b = 0, c = 0;
    for (size_t i = 0; i < s->count; i++)
        for (size_t j = 0; j < s->groups[i].count; j++) {
            const rule *r = &s->groups[i].rules[j];
            rule_ref v = {r, i};
            if (r->type == GS_FULL)
                s->exact[a++] = v;
            else if (r->type == GS_DOMAIN)
                s->suffix[b++] = v;
            else
                s->other[c++] = v;
        }
    qsort(s->exact, s->nexact, sizeof(rule_ref), compare_ref);
    qsort(s->suffix, s->nsuffix, sizeof(rule_ref), compare_ref);
    return 0;
}
static int group_selected(reader group_data, const char *const *selectors, size_t count,
                          bool *selected, gs_error *e) {
    const unsigned char *name = NULL;
    size_t name_len = 0;
    unsigned field, wire;
    while (group_data.p < group_data.end) {
        if (key(&group_data, &field, &wire) < 0)
            return fail(e, "invalid protobuf group key");
        if (field == 1) {
            reader value;
            if (wire != 2 || name || bytes(&group_data, &value) < 0)
                return fail(e, "invalid protobuf category name");
            name = value.p;
            name_len = (size_t)(value.end - value.p);
            if (!name_len || name_len > MAX_TEXT || memchr(name, 0, name_len))
                return fail(e, "invalid protobuf category name");
        } else if (skip(&group_data, wire) < 0)
            return fail(e, "invalid protobuf group field");
    }
    if (!name)
        return fail(e, "missing protobuf category name");
    for (size_t i = 0; i < name_len; i++) {
        unsigned char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '!'))
            return fail(e, "invalid protobuf category name");
    }
    *selected = false;
    for (size_t i = 0; i < count; i++) {
        const char *tag = selectors[i];
        size_t length = strcspn(tag, "@");
        if (length != name_len)
            continue;
        size_t j = 0;
        for (; j < length; j++) {
            unsigned char a = name[j], b = (unsigned char)tag[j];
            if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
            if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
            if (a != b) break;
        }
        if (j == length) { *selected = true; break; }
    }
    return 0;
}
static gs_snapshot *load(const char *path, const char *const *selectors, size_t selector_count, gs_error *e) {
    clear(e);
    if (!path || (selector_count && !selectors)) {
        fail(e, "missing database path or selectors");
        return NULL;
    }
    FILE *f = gs_fopen_utf8(path);
    if (!f) {
        fail(e, "cannot open database %s: %s", path, strerror(errno));
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        fail(e, "cannot seek database");
        return NULL;
    }
    long length = ftell(f);
    if (length <= 0 || length > (long)MAX_FILE || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        fail(e, "empty or oversized database");
        return NULL;
    }
    size_t n = (size_t)length;
    unsigned char *data = malloc(n);
    if (!data) {
        fclose(f);
        fail(e, "out of memory");
        return NULL;
    }
    bool ok = fread(data, 1, n, f) == n;
    int extra = fgetc(f);
    if (extra != EOF || ferror(f))
        ok = false;
    fclose(f);
    if (!ok) {
        free(data);
        fail(e, "database changed or read failed");
        return NULL;
    }
    gs_snapshot *s = calloc(1, sizeof(*s));
    if (!s) {
        free(data);
        fail(e, "out of memory");
        return NULL;
    }
    gs_atomic_init(&s->refs, 1);
    s->limits = create_match_limits();
    if (!s->limits) {
        fail(e, "out of memory");
        goto bad;
    }
    reader r = {data, data + n};
    unsigned field, wire;
    size_t groups_seen = 0;
    while (r.p < r.end) {
        reader sub;
        if (key(&r, &field, &wire) < 0)
            goto bad;
        if (field == 1) {
            if (wire != 2 || bytes(&r, &sub) < 0 || ++groups_seen > MAX_GROUPS)
                goto bad;
            if (selectors) {
                bool selected = false;
                if (group_selected(sub, selectors, selector_count, &selected, e) < 0)
                    goto bad;
                if (!selected) continue;
            }
            if (parse_group(sub, s, e) < 0)
                goto bad;
        } else if (skip(&r, wire) < 0)
            goto bad;
    }
    if (!groups_seen || (!selectors && !s->count))
        goto bad;
    if (s->count > 1)
        qsort(s->groups, s->count, sizeof(*s->groups), compare_group);
    for (size_t i = 1; i < s->count; i++)
        if (!strcmp(s->groups[i - 1].name, s->groups[i].name)) {
            fail(e, "duplicate category");
            goto bad;
        }
    if (build_indexes(s, e) < 0)
        goto bad;
    free(data);
    return s;
bad:
    free(data);
    if (!e || !e->message[0])
        fail(e, "invalid protobuf database");
    gs_release(s);
    return NULL;
}
gs_db *GS_CALL gs_open_selected(const char *path, const char *const *selectors,
                                size_t selector_count, gs_error *e) {
    if (selector_count > MAX_GROUPS)
        return (fail(e, "selector limit exceeded"), (gs_db *)NULL);
    if (selector_count && !selectors)
        return (fail(e, "invalid category selector"), (gs_db *)NULL);
    for (size_t i = 0; i < selector_count; i++)
        if (parse_selector(selectors[i], NULL, NULL) < 0)
            return (fail(e, "invalid category selector"), (gs_db *)NULL);
    char **copied = NULL;
    if (selector_count) {
        copied = calloc(selector_count, sizeof(*copied));
        if (!copied)
            return (fail(e, "out of memory"), (gs_db *)NULL);
        for (size_t i = 0; i < selector_count; i++) {
            size_t len = strlen(selectors[i]) + 1;
            copied[i] = malloc(len);
            if (!copied[i]) {
                free_selectors(copied, selector_count);
                return (fail(e, "out of memory"), (gs_db *)NULL);
            }
            memcpy(copied[i], selectors[i], len);
        }
    }
    gs_snapshot *s = load(path, selectors, selector_count, e);
    if (!s) {
        free_selectors(copied, selector_count);
        return NULL;
    }
    gs_db *d = calloc(1, sizeof(*d));
    if (!d) {
        free_selectors(copied, selector_count);
        gs_release(s);
        fail(e, "out of memory");
        return NULL;
    }
    if (gs_rwlock_init(&d->lock) != 0) {
        free_selectors(copied, selector_count);
        free(d);
        gs_release(s);
        fail(e, "lock initialization failed");
        return NULL;
    }
    if (gs_mutex_init(&d->reload) != 0) {
        free_selectors(copied, selector_count);
        gs_rwlock_destroy(&d->lock);
        free(d);
        gs_release(s);
        fail(e, "lock initialization failed");
        return NULL;
    }
    d->owner = calloc(1, sizeof(*d->owner));
    if (!d->owner) {
        free_selectors(copied, selector_count);
        gs_rwlock_destroy(&d->lock);
        gs_mutex_destroy(&d->reload);
        free(d);
        gs_release(s);
        fail(e, "out of memory");
        return NULL;
    }
    gs_atomic_init(&d->owner->refs, 1);
    gs_atomic_init(&d->owner->live, 0);
    attach(s, d->owner);
    s->generation = 1;
    d->current = s;
    d->selectors = copied;
    d->selector_count = selector_count;
    d->filtered = selectors != NULL;
    return d;
}
gs_db *GS_CALL gs_open(const char *path, gs_error *e) {
    return gs_open_selected(path, NULL, 0, e);
}
gs_snapshot *GS_CALL gs_acquire(gs_db *d) {
    if (!d)
        return NULL;
    gs_rwlock_read(&d->lock);
    gs_snapshot *s = d->current;
    gs_atomic_add(&s->refs);
    gs_rwlock_read_unlock(&d->lock);
    return s;
}
int GS_CALL gs_reload(gs_db *d, const char *path, gs_error *e) {
    if (!d)
        return fail(e, "missing database");
    gs_mutex_lock(&d->reload);
    if (gs_atomic_load(&d->owner->live) >= 4) {
        gs_mutex_unlock(&d->reload);
        return fail(e, "retained snapshot limit (4) reached; release old snapshots before retry");
    }
    const char *empty_selector = NULL;
    const char *const *active_selectors =
        d->filtered ? (d->selector_count ? (const char *const *)d->selectors : &empty_selector)
                    : NULL;
    gs_snapshot *s = load(path, active_selectors, d->selector_count, e);
    if (!s) {
        gs_mutex_unlock(&d->reload);
        return -1;
    }
    attach(s, d->owner);
    gs_rwlock_write(&d->lock);
    gs_snapshot *old = d->current;
    s->generation = old->generation + 1;
    d->current = s;
    gs_rwlock_write_unlock(&d->lock);
    gs_release(old);
    gs_mutex_unlock(&d->reload);
    return 0;
}
void GS_CALL gs_close(gs_db *d) {
    if (!d)
        return;
    gs_release(d->current);
    generations_release(d->owner);
    free_selectors(d->selectors, d->selector_count);
    gs_rwlock_destroy(&d->lock);
    gs_mutex_destroy(&d->reload);
    free(d);
}
uint64_t GS_CALL gs_generation(const gs_snapshot *s) { return s ? s->generation : 0; }
size_t GS_CALL gs_group_count(const gs_snapshot *s) { return s ? s->count : 0; }
size_t GS_CALL gs_rule_count(const gs_snapshot *s) { return s ? s->rules : 0; }
const char *GS_CALL gs_group_name(const gs_snapshot *s, size_t i) {
    return s && i < s->count ? s->groups[i].name : NULL;
}
static bool has_attribute(const rule *r, const char *attr) {
    if (!attr)
        return true;
    for (size_t i = 0; i < r->nattrs; i++)
        if (!strcmp(attr, r->attrs[i]))
            return true;
    return false;
}
static void lookup(const rule_ref *index, size_t count, const char *key, size_t selected,
                   const char *attr, unsigned *masks) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(index[mid].value->value, key) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (size_t i = lo; i < count && !strcmp(index[i].value->value, key); i++) {
        const rule_ref *v = &index[i];
        if ((selected == SIZE_MAX || selected == v->group) && has_attribute(v->value, attr))
            masks[v->group] |= 1u << v->value->type;
    }
}
static int select_group(const gs_snapshot *s, const char *selector, size_t *group_index,
                        const char **attribute_name, gs_error *e) {
    const char *attr = NULL;
    size_t selected = SIZE_MAX;
    if (selector) {
        size_t taglen;
        if (parse_selector(selector, &taglen, &attr) < 0)
            return fail(e, "invalid tag selector");
        char tag[MAX_TEXT + 1];
        memcpy(tag, selector, taglen);
        tag[taglen] = 0;
        for (size_t i = 0; i < taglen; i++)
            if (tag[i] >= 'A' && tag[i] <= 'Z')
                tag[i] = (char)(tag[i] + 32);
        size_t lo = 0, hi = s->count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (strcmp(s->groups[mid].name, tag) < 0)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo == s->count || strcmp(s->groups[lo].name, tag))
            return fail(e, "unknown category: %s", tag);
        selected = lo;
        if (attr) {
            bool found = false;
            for (size_t j = 0; j < s->groups[lo].count; j++)
                if (has_attribute(&s->groups[lo].rules[j], attr)) {
                    found = true;
                    break;
                }
            if (!found)
                return fail(e, "unknown attribute: %s", attr);
        }
    }
    *group_index = selected;
    *attribute_name = attr;
    return 0;
}
struct gs_selector {
    gs_snapshot *snapshot;
    rule_ref *exact, *suffix;
    const rule **other;
    size_t nexact, nsuffix, nother;
};
void GS_CALL gs_selector_free(gs_selector *q) {
    if (!q)
        return;
    gs_release(q->snapshot);
    free(q->exact);
    free(q->suffix);
    free(q->other);
    free(q);
}
gs_selector *GS_CALL gs_selector_compile(gs_snapshot *s, const char *selector, gs_error *e) {
    clear(e);
    size_t selected;
    const char *attr;
    if (!s || !selector || select_group(s, selector, &selected, &attr, e) < 0) {
        if (!s || !selector)
            fail(e, "missing snapshot or category selector");
        return NULL;
    }
    gs_selector *q = calloc(1, sizeof(*q));
    if (!q) {
        fail(e, "out of memory");
        return NULL;
    }
    q->snapshot = s;
    gs_atomic_add(&s->refs);
    const group *g = &s->groups[selected];
    for (size_t i = 0; i < g->count; i++) {
        const rule *r = &g->rules[i];
        if (!has_attribute(r, attr))
            continue;
        if (r->type == GS_FULL)
            q->nexact++;
        else if (r->type == GS_DOMAIN)
            q->nsuffix++;
        else
            q->nother++;
    }
    if (q->nexact)
        q->exact = calloc(q->nexact, sizeof(*q->exact));
    if (q->nsuffix)
        q->suffix = calloc(q->nsuffix, sizeof(*q->suffix));
    if (q->nother)
        q->other = calloc(q->nother, sizeof(*q->other));
    if ((q->nexact && !q->exact) || (q->nsuffix && !q->suffix) || (q->nother && !q->other)) {
        gs_selector_free(q);
        fail(e, "out of memory");
        return NULL;
    }
    size_t exact = 0, suffix = 0, other = 0;
    /* Build only this category's pointer indices; no string or regex copies. */
    for (size_t i = 0; i < g->count; i++) {
        const rule *r = &g->rules[i];
        if (!has_attribute(r, attr))
            continue;
        if (r->type == GS_FULL)
            q->exact[exact++] = (rule_ref){r, selected};
        else if (r->type == GS_DOMAIN)
            q->suffix[suffix++] = (rule_ref){r, selected};
        else
            q->other[other++] = r;
    }
    if (q->nexact > 1)
        qsort(q->exact, q->nexact, sizeof(*q->exact), compare_ref);
    if (q->nsuffix > 1)
        qsort(q->suffix, q->nsuffix, sizeof(*q->suffix), compare_ref);
    return q;
}
static int selector_lookup(const rule_ref *index, size_t count, const char *key) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int order = strcmp(index[mid].value->value, key);
        if (!order)
            return 1;
        if (order < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}
int GS_CALL gs_selector_match(const gs_selector *q, const char *domain, gs_error *e) {
    clear(e);
    char name[254];
    size_t name_len = 0;
    if (!q || !domain || normalize(domain, name, &name_len) < 0)
        return fail(e, "invalid selector or DNS name");
    if (selector_lookup(q->exact, q->nexact, name))
        return 1;
    const char *suffix = name;
    do {
        if (selector_lookup(q->suffix, q->nsuffix, suffix))
            return 1;
        suffix = strchr(suffix, '.');
        if (suffix)
            suffix++;
    } while (suffix);
    stack_arena_buf raw;
    stack_arena arena = {raw.buf, sizeof(raw.buf), 0, NULL, NULL};
    pcre2_general_context *gctx = NULL;
    pcre2_match_data *md = NULL;
    int result = 0;
    for (size_t i = 0; i < q->nother; i++) {
        const rule *r = q->other[i];
        if (r->type == GS_KEYWORD) {
            if (strstr(name, r->value)) {
                result = 1;
                break;
            }
            continue;
        }
        if (!md) {
            gctx = pcre2_general_context_create(arena_malloc, arena_free, &arena);
            md = gctx ? pcre2_match_data_create(1, gctx) : NULL;
            if (!md) {
                result = fail(e, "out of memory");
                break;
            }
        }
        int hit = pcre2_match(r->regex, (PCRE2_SPTR)name, name_len, 0, 0, md, q->snapshot->limits);
        if (hit >= 0) {
            result = 1;
            break;
        }
        if (hit != PCRE2_ERROR_NOMATCH) {
            result = fail(e, "regex matching failed (code %d)", hit);
            break;
        }
    }
    pcre2_match_data_free(md);
    pcre2_general_context_free(gctx);
    return result;
}
int GS_CALL gs_visit_rules(const gs_snapshot *s, const char *selector, gs_rule_fn callback,
                           void *context, gs_error *e) {
    clear(e);
    if (!s || !callback)
        return fail(e, "missing snapshot or rule visitor");
    size_t selected;
    const char *attr;
    if (select_group(s, selector, &selected, &attr, e) < 0)
        return -1;
    int count = 0;
    size_t begin = selected == SIZE_MAX ? 0 : selected;
    size_t end = selected == SIZE_MAX ? s->count : selected + 1;
    for (size_t i = begin; i < end; i++) {
        const group *g = &s->groups[i];
        for (size_t j = 0; j < g->count; j++) {
            const rule *r = &g->rules[j];
            if (!has_attribute(r, attr))
                continue;
            gs_rule_view view = {g->name, r->type, r->value, (const char *const *)r->attrs,
                                 r->nattrs};
            count++;
            if (callback(&view, context))
                return count;
        }
    }
    return count;
}
int GS_CALL gs_search(const gs_snapshot *s, gs_type type, const char *domain, const char *selector,
                      gs_match_fn cb, void *ctx, gs_error *e) {
    clear(e);
    char name[254];
    size_t name_len = 0;
    if (!s || !domain || (unsigned)type > GS_ALL || normalize(domain, name, &name_len) < 0)
        return fail(e, "invalid DNS name or match type");
    const char *attr;
    size_t selected;
    if (select_group(s, selector, &selected, &attr, e) < 0)
        return -1;
    unsigned *masks = calloc(s->count ? s->count : 1, sizeof(*masks));
    if (!masks)
        return fail(e, "out of memory");
    stack_arena_buf raw;
    stack_arena arena = {raw.buf, sizeof(raw.buf), 0, NULL, NULL};
    pcre2_general_context *gctx = NULL;
    pcre2_match_data *md = NULL;
    if (type == GS_ALL || type == GS_FULL)
        lookup(s->exact, s->nexact, name, selected, attr, masks);
    if (type == GS_ALL || type == GS_DOMAIN) {
        const char *suffix = name;
        do {
            lookup(s->suffix, s->nsuffix, suffix, selected, attr, masks);
            suffix = strchr(suffix, '.');
            if (suffix)
                suffix++;
        } while (suffix);
    }
    for (size_t i = 0; i < s->nother; i++) {
        const rule_ref *v = &s->other[i];
        const rule *r = v->value;
        if ((selected != SIZE_MAX && selected != v->group) || (type != GS_ALL && type != r->type) ||
            !has_attribute(r, attr))
            continue;
        int hit = 0;
        if (r->type == GS_KEYWORD)
            hit = strstr(name, r->value) != NULL;
        else {
            if (!md) {
                gctx = pcre2_general_context_create(arena_malloc, arena_free, &arena);
                md = gctx ? pcre2_match_data_create(1, gctx) : NULL;
                if (!md) {
                    fail(e, "out of memory");
                    goto error;
                }
            }
            hit = pcre2_match(r->regex, (PCRE2_SPTR)name, name_len, 0, 0, md, s->limits);
            if (hit < 0 && hit != PCRE2_ERROR_NOMATCH) {
                fail(e, "regex matching failed (code %d)", hit);
                goto error;
            }
            hit = hit >= 0;
        }
        if (hit)
            masks[v->group] |= 1u << r->type;
    }
    int count = 0;
    for (size_t i = 0; i < s->count; i++)
        if (masks[i]) {
            count++;
            if (cb && cb(s->groups[i].name, masks[i], ctx))
                break;
        }
    free(masks);
    pcre2_match_data_free(md);
    pcre2_general_context_free(gctx);
    return count;
error:
    free(masks);
    pcre2_match_data_free(md);
    pcre2_general_context_free(gctx);
    return -1;
}

/* Rule inspection shares one bounded text matcher between CLI and FFI users. */
typedef struct {
    const char *query;
    pcre2_code *regex;
    pcre2_match_data *matches;
    pcre2_match_context *limits;
    gs_rule_fn callback;
    void *context;
    gs_error *error;
    int count, failed;
} text_query;
static unsigned char text_lower(unsigned char c) {
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + 32) : c;
}
static int text_contains(const char *value, const char *query) {
    size_t n = strlen(query);
    for (; *value; value++) {
        size_t i = 0;
        while (i < n && value[i] &&
               text_lower((unsigned char)value[i]) == text_lower((unsigned char)query[i]))
            i++;
        if (i == n)
            return 1;
    }
    return 0;
}
static int GS_CALL text_visit(const gs_rule_view *rule, void *context) {
    text_query *q = context;
    int hit;
    if (q->regex) {
        hit = pcre2_match(q->regex, (PCRE2_SPTR)rule->value, strlen(rule->value), 0, 0, q->matches,
                          q->limits);
        if (hit < 0 && hit != PCRE2_ERROR_NOMATCH) {
            fail(q->error, "regexp matching failed (code %d)", hit);
            q->failed = 1;
            return 1;
        }
        hit = hit >= 0;
    } else
        hit = text_contains(rule->value, q->query);
    if (!hit)
        return 0;
    q->count++;
    return q->callback ? q->callback(rule, q->context) : 0;
}
int GS_CALL gs_search_rules(const gs_snapshot *s, gs_type type, const char *query,
                            const char *selector, gs_rule_fn callback, void *context, gs_error *e) {
    clear(e);
    if (!s || !query || !*query || strlen(query) > MAX_TEXT ||
        (type != GS_KEYWORD && type != GS_REGEXP))
        return fail(e, "invalid text search expression or mode");
    text_query q = {0};
    q.query = query;
    q.callback = callback;
    q.context = context;
    q.error = e;
    if (type == GS_REGEXP) {
        int code;
        PCRE2_SIZE offset;
        q.regex = pcre2_compile((PCRE2_SPTR)query, PCRE2_ZERO_TERMINATED,
                                PCRE2_NEVER_UTF | PCRE2_NEVER_UCP, &code, &offset, NULL);
        if (!q.regex) {
            PCRE2_UCHAR detail[160] = {0};
            if (pcre2_get_error_message(code, detail, sizeof(detail)) < 0)
                snprintf((char *)detail, sizeof(detail), "PCRE2 error %d", code);
            return fail(e, "invalid regexp at offset %zu: %s", (size_t)offset,
                        (const char *)detail);
        }
        q.matches = pcre2_match_data_create(1, NULL);
        q.limits = pcre2_match_context_create(NULL);
        if (!q.matches || !q.limits) {
            q.failed = 1;
            fail(e, "out of memory");
        } else {
            pcre2_set_match_limit(q.limits, 100000);
            pcre2_set_depth_limit(q.limits, 1000);
            pcre2_set_heap_limit(q.limits, 1024);
        }
    }
    int n = -1;
    if (!q.failed)
        n = gs_visit_rules(s, selector, text_visit, &q, e);
    pcre2_match_data_free(q.matches);
    pcre2_match_context_free(q.limits);
    pcre2_code_free(q.regex);
    return q.failed || n < 0 ? -1 : q.count;
}
