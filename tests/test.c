#define _POSIX_C_SOURCE 200809L
#include "geosite.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include "threads.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char base[1024];
static void path(char *out, size_t size, const char *name) {
    int n = snprintf(out, size, "%s/%s.dat", base, name);
    assert(n > 0 && (size_t)n < size);
}
static int count_cb(const char *g, unsigned mask, void *ctx) {
    assert(g && mask);
    (*(int *)ctx)++;
    return 0;
}
static void check(gs_snapshot *s, gs_type t, const char *q, const char *tag, int expected) {
    gs_error e;
    int delivered = 0;
    int n = gs_search(s, t, q, tag, count_cb, &delivered, &e);
    if (n != expected) {
        fprintf(stderr, "query %s tag %s got %d expected %d: %s\n", q, tag ? tag : "*", n, expected,
                e.message);
        abort();
    }
    if (n >= 0)
        assert(n == delivered);
}
static int GS_CALL inspect_rule(const gs_rule_view *view, void *ctx) {
    int *count = ctx;
    assert(view && view->group && view->value && (unsigned)view->type < GS_ALL);
    if (view->attribute_count)
        assert(view->attributes && view->attributes[0]);
    (*count)++;
    return 0;
}
static int GS_CALL first_rule(const gs_rule_view *view, void *ctx) {
    inspect_rule(view, ctx);
    return 1;
}
typedef struct {
    gs_db *db;
    gs_atomic_uint *stop;
} worker_arg;
static void *query(void *arg) {
    worker_arg *a = arg;
    while (!gs_atomic_load(a->stop)) {
        gs_snapshot *s = gs_acquire(a->db);
        assert(s);
        check(s, GS_ALL, "www.example.com", NULL, 2);
        check(s, GS_ALL, "anything.invalid", NULL, 0);
        gs_release(s);
    }
    return NULL;
}
int main(int argc, char **argv) {
    assert(argc == 2);
    assert(strlen(argv[1]) < sizeof(base));
    strcpy(base, argv[1]);
    char p[1200];
    path(p, sizeof(p), "test");
    gs_error e;
    gs_db *d = gs_open(p, &e);
    assert(d);
    gs_snapshot *s = gs_acquire(d);
    assert(gs_generation(s) == 1 && gs_group_count(s) == 2 && gs_rule_count(s) == 6);
    int visited = 0;
    assert(gs_visit_rules(s, NULL, inspect_rule, &visited, &e) == 6 && visited == 6);
    visited = 0;
    assert(gs_visit_rules(s, "steam@cn", inspect_rule, &visited, &e) == 1 && visited == 1);
    visited = 0;
    assert(gs_visit_rules(s, "GOOGLE", inspect_rule, &visited, &e) == 4 && visited == 4);
    visited = 0;
    assert(gs_visit_rules(s, NULL, first_rule, &visited, &e) == 1 && visited == 1);
    visited = 0;
    assert(gs_visit_rules(s, "steam@missing", inspect_rule, &visited, &e) == -1 && visited == 0);
    assert(gs_visit_rules(s, "absent", inspect_rule, &visited, &e) == -1 && visited == 0);
    assert(gs_visit_rules(s, NULL, NULL, NULL, &e) == -1);
    check(s, GS_ALL, "EXAMPLE.COM.", NULL, 2);
    check(s, GS_ALL, "www.example.com", "google", 1);
    check(s, GS_ALL, "notexample.com", NULL, 0);
    check(s, GS_ALL, "example.com.evil", NULL, 0);
    check(s, GS_ALL, "exact.test", NULL, 1);
    check(s, GS_ALL, "sub.exact.test", NULL, 0);
    check(s, GS_ALL, "myapple.test", NULL, 1);
    check(s, GS_KEYWORD, "example.com", NULL, 0);
    check(s, GS_REGEXP, "facebook42.com", NULL, 1);
    check(s, GS_REGEXP, "xfacebook42.com", NULL, 0);
    check(s, GS_ALL, "example.com", "steam@cn", 1);
    check(s, GS_ALL, "elsewhere.test", "steam@cn", 0);
    check(s, GS_ALL, "elsewhere.test", "steam@us", 1);
    check(s, GS_ALL, "example.com", "missing", -1);
    check(s, GS_ALL, "example.com", "steam@missing", -1);
    check(s, GS_ALL, "example.com", "steam@", -1);
    check(s, GS_ALL, "https://example.com", NULL, -1);
    check(s, GS_ALL, "a..b", NULL, -1);
    check(s, GS_ALL, "a/b", NULL, -1);
    check(s, GS_ALL, "a:80", NULL, -1);
    gs_selector *google = gs_selector_compile(s, "GOOGLE", &e);
    gs_selector *steam = gs_selector_compile(s, "steam@cn", &e);
    assert(google && steam);
    assert(gs_selector_match(google, "WWW.EXAMPLE.COM.", &e) == 1);
    assert(gs_selector_match(google, "notexample.com", &e) == 0);
    assert(gs_selector_match(google, "exact.test", &e) == 1);
    assert(gs_selector_match(google, "sub.exact.test", &e) == 0);
    assert(gs_selector_match(google, "myapple.test", &e) == 1);
    assert(gs_selector_match(google, "facebook42.com", &e) == 1);
    assert(gs_selector_match(google, "xfacebook42.com", &e) == 0);
    assert(gs_selector_match(steam, "example.com", &e) == 1);
    assert(gs_selector_match(steam, "elsewhere.test", &e) == 0);
    assert(gs_selector_match(google, "https://example.com", &e) == -1);
    assert(!gs_selector_compile(s, "missing", &e));
    assert(!gs_selector_compile(s, "steam@missing", &e));
    assert(!gs_selector_compile(s, NULL, &e));
    assert(!gs_selector_compile(NULL, "google", &e));
    assert(gs_selector_match(NULL, "example.com", &e) == -1);
    gs_selector_free(NULL);
    const char *empty_tags[1] = {"unused"};
    gs_db *empty_filtered = gs_open_selected(p, empty_tags, 0, &e);
    assert(empty_filtered);
    gs_snapshot *empty_snapshot = gs_acquire(empty_filtered);
    assert(gs_group_count(empty_snapshot) == 0 && gs_rule_count(empty_snapshot) == 0);
    check(empty_snapshot, GS_ALL, "example.com", NULL, 0);
    gs_release(empty_snapshot);
    assert(gs_reload(empty_filtered, p, &e) == 0);
    empty_snapshot = gs_acquire(empty_filtered);
    assert(gs_generation(empty_snapshot) == 2 && gs_group_count(empty_snapshot) == 0 &&
           gs_rule_count(empty_snapshot) == 0);
    check(empty_snapshot, GS_ALL, "example.com", NULL, 0);
    gs_release(empty_snapshot);
    gs_close(empty_filtered);
    const char *selected_tags[] = {"GOOGLE", "steam@cn", "google"};
    gs_db *filtered = gs_open_selected(p, selected_tags, 3, &e);
    assert(filtered);
    gs_snapshot *filtered_snapshot = gs_acquire(filtered);
    assert(gs_group_count(filtered_snapshot) == 2 && gs_rule_count(filtered_snapshot) == 6);
    check(filtered_snapshot, GS_ALL, "example.com", "steam@cn", 1);
    gs_release(filtered_snapshot);
    gs_close(filtered);
    const char *one_tag[] = {"steam@cn"};
    filtered = gs_open_selected(p, one_tag, 1, &e);
    assert(filtered);
    filtered_snapshot = gs_acquire(filtered);
    assert(gs_group_count(filtered_snapshot) == 1 && gs_rule_count(filtered_snapshot) == 2);
    check(filtered_snapshot, GS_ALL, "example.com", "steam@cn", 1);
    assert(!gs_selector_compile(filtered_snapshot, "google", &e));
    gs_release(filtered_snapshot);
    assert(gs_reload(filtered, p, &e) == 0);
    filtered_snapshot = gs_acquire(filtered);
    assert(gs_generation(filtered_snapshot) == 2 && gs_group_count(filtered_snapshot) == 1 &&
           gs_rule_count(filtered_snapshot) == 2);
    check(filtered_snapshot, GS_ALL, "example.com", "steam@cn", 1);
    assert(!gs_selector_compile(filtered_snapshot, "google", &e));
    gs_release(filtered_snapshot);
    gs_close(filtered);
    assert(!gs_open_selected(p, NULL, 1, &e));
    const char *bad_tag[] = {NULL};
    assert(!gs_open_selected(p, bad_tag, 1, &e));
    const char *bad_syntax_tags[][1] = {{""}, {"google@"}, {"@cn"}, {"google@a@b"}};
    for (size_t i = 0; i < sizeof(bad_syntax_tags) / sizeof(bad_syntax_tags[0]); i++)
        assert(!gs_open_selected(p, bad_syntax_tags[i], 1, &e));
    const char *bad[] = {"truncated",       "empty", "unknown-type",   "bad-regex", "duplicate",
                         "overlong-varint", "nul",   "invalid-domain", "bad-wire"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        path(p, sizeof(p), bad[i]);
        assert(gs_reload(d, p, &e) < 0 && e.message[0]);
        gs_snapshot *v = gs_acquire(d);
        assert(gs_generation(v) == 1);
        gs_release(v);
    }
    path(p, sizeof(p), "unknown-field");
    assert(gs_reload(d, p, &e) == 0);
    gs_snapshot *u = gs_acquire(d);
    assert(gs_generation(u) == 2);
    gs_release(u);
    gs_atomic_uint stop;
    gs_atomic_init(&stop, 0);
    worker_arg a = {d, &stop};
    test_thread workers[4];
    for (size_t i = 0; i < 4; i++)
        assert(!test_thread_start(&workers[i], query, &a));
    path(p, sizeof(p), "test");
    for (int i = 0; i < 100; i++) {
        int result = gs_reload(d, p, &e);
        assert(result == 0 || strstr(e.message, "retained snapshot limit"));
    }
    gs_atomic_store(&stop, 1);
    for (size_t i = 0; i < 4; i++)
        assert(!test_thread_join(&workers[i]));
    path(p, sizeof(p), "new");
    assert(gs_reload(d, p, &e) == 0);
    gs_snapshot *v = gs_acquire(d);
    check(v, GS_ALL, "new.test", NULL, 1);
    check(v, GS_ALL, "example.com", NULL, 0);
    gs_release(v);
    check(s, GS_ALL, "example.com", NULL, 2);
    gs_close(d);
    visited = 0;
    assert(gs_visit_rules(s, NULL, inspect_rule, &visited, &e) == 6 && visited == 6);
    check(s, GS_ALL, "example.com", NULL, 2);
    gs_release(s);
    /* Selectors retain their original generation after both reload and close. */
    assert(gs_selector_match(google, "example.com", &e) == 1);
    assert(gs_selector_match(google, "new.test", &e) == 0);
    assert(gs_selector_match(steam, "example.com", &e) == 1);
    gs_selector_free(google);
    gs_selector_free(steam);
    path(p, sizeof(p), "test");
    d = gs_open(p, &e);
    assert(d);
    gs_snapshot *pins[3];
    for (int i = 0; i < 3; i++) {
        pins[i] = gs_acquire(d);
        assert(gs_reload(d, p, &e) == 0);
    }
    assert(gs_reload(d, p, &e) < 0 && strstr(e.message, "limit"));
    gs_release(pins[0]);
    assert(gs_reload(d, p, &e) == 0);
    gs_release(pins[1]);
    gs_release(pins[2]);
    gs_close(d);
    path(p, sizeof(p), "tag-punctuation");
    d = gs_open(p, &e);
    assert(d);
    s = gs_acquire(d);
    check(s, GS_ALL, "example.com", "GEOLOCATION-!CN", 1);
    gs_release(s);
    gs_close(d);
    path(p, sizeof(p), "\xe6\x95\xb0\xe6\x8d\xae\xe5\xba\x93");
    d = gs_open(p, &e);
    assert(d);
    gs_close(d);
    path(p, sizeof(p), "nonexistent-geosite");
    assert(!gs_open(p, &e));
    puts("all library tests passed");
    return 0;
}
