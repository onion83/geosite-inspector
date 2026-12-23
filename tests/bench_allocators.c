#define _GNU_SOURCE
#include "geosite.h"
#include <dlfcn.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

/* Whole-process allocator experiment. Does not change libgeosite's implementation. */
typedef struct {
    char *domain, *tag;
    int expected;
} input;
typedef struct {
    gs_db *db;
    input *queries;
    size_t count, iterations, offset;
    gs_type type;
    uint64_t *latencies, checksum;
    pthread_barrier_t *ready, *start;
} worker;
static void die(const char *s) {
    fprintf(stderr, "%s\n", s);
    exit(2);
}
static uint64_t now(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t))
        die("clock_gettime failed");
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
static long rss(void) {
    FILE *f = fopen("/proc/self/status", "r");
    if (!f)
        die("cannot read process RSS");
    char line[256];
    long value = -1;
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, "VmRSS: %ld kB", &value) == 1)
            break;
    fclose(f);
    if (value < 0)
        die("RSS missing");
    return value;
}
static uint64_t hash = 14695981039346656037ull;
static int fingerprint(const char *name, unsigned mask, void *ctx) {
    (void)ctx;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++)
        hash = (hash ^ *p) * 1099511628211ull;
    hash = (hash ^ mask) * 1099511628211ull;
    return 0;
}
static void one(worker *w, size_t i, int measure) {
    input *q = &w->queries[(i + w->offset) % w->count];
    gs_error error;
    uint64_t begin = measure ? now() : 0;
    gs_snapshot *s = gs_acquire(w->db);
    int n = gs_search(s, w->type, q->domain, q->tag, NULL, NULL, &error);
    gs_release(s);
    if (measure)
        w->latencies[i] = now() - begin;
    if (n < 0)
        die(error.message);
    if (n != q->expected)
        die("query result changed");
    if (measure)
        w->checksum += (uint64_t)n + 1;
}
static void *run(void *arg) {
    worker *w = arg;
    for (size_t i = 0; i < 512; i++)
        one(w, i, 0);
    pthread_barrier_wait(w->ready);
    pthread_barrier_wait(w->start);
    for (size_t i = 0; i < w->iterations; i++)
        one(w, i, 1);
    return NULL;
}
static int compare(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}
int main(int argc, char **argv) {
    if (argc != 8)
        die("Usage: bench DAT CORPUS TYPE THREADS QUERIES_PER_THREAD RELOADS "
            "EXPECTED_ALLOCATOR_PATH");
    int type = atoi(argv[3]), threads = atoi(argv[4]), reloads = atoi(argv[6]);
    size_t iterations = (size_t)strtoull(argv[5], NULL, 10);
    if (type < 0 || type > 4 || threads < 1 || threads > 16 || iterations > 10000000 ||
        reloads < 0 || reloads > 10)
        die("invalid benchmark settings");
    Dl_info binding;
    void *allocator = dlsym(RTLD_DEFAULT, "malloc");
    if (!allocator || !dladdr(allocator, &binding) || !binding.dli_fname)
        die("cannot identify malloc binding");
    if (!strstr(binding.dli_fname, argv[7]))
        die("unexpected malloc provider");
    input *queries = NULL;
    size_t count = 0;
    FILE *f = fopen(argv[2], "r");
    if (!f)
        die("cannot open corpus");
    char *line = NULL;
    size_t capacity = 0;
    while (getline(&line, &capacity, f) > 0) {
        line[strcspn(line, "\r\n")] = 0;
        char *tag = strchr(line, '\t');
        if (tag)
            *tag++ = 0;
        if (!*line)
            continue;
        input *p = realloc(queries, (count + 1) * sizeof(*p));
        if (!p)
            die("out of memory");
        queries = p;
        input *q = &queries[count++];
        q->domain = strdup(line);
        q->tag = tag && *tag ? strdup(tag) : NULL;
        if (!q->domain || (tag && *tag && !q->tag))
            die("out of memory");
    }
    if (ferror(f))
        die("read corpus failed");
    free(line);
    fclose(f);
    if (!count)
        die("empty corpus");
    long before = rss();
    gs_error error;
    uint64_t begin = now();
    gs_db *db = gs_open(argv[1], &error);
    double load_ms = (now() - begin) / 1e6;
    if (!db)
        die(error.message);
    long loaded = rss();
    gs_snapshot *snapshot = gs_acquire(db);
    size_t groups = gs_group_count(snapshot), rules = gs_rule_count(snapshot);
    for (size_t i = 0; i < count; i++) {
        queries[i].expected = gs_search(snapshot, (gs_type)type, queries[i].domain, queries[i].tag,
                                        fingerprint, NULL, &error);
        if (queries[i].expected < 0)
            die(error.message);
        hash = (hash ^ 0xff) * 1099511628211ull;
    }
    gs_release(snapshot);
    double elapsed_ms = 0, p50 = 0, p95 = 0, p99 = 0;
    uint64_t checksum = 0;
    if (iterations) {
        size_t samples = iterations * (size_t)threads;
        uint64_t *latencies = calloc(samples, sizeof(*latencies));
        worker *workers = calloc((size_t)threads, sizeof(*workers));
        pthread_t *ids = calloc((size_t)threads, sizeof(*ids));
        if (!latencies || !workers || !ids)
            die("out of memory");
        pthread_barrier_t ready, start;
        if (pthread_barrier_init(&ready, NULL, (unsigned)threads + 1) ||
            pthread_barrier_init(&start, NULL, (unsigned)threads + 1))
            die("barrier init failed");
        for (int i = 0; i < threads; i++) {
            workers[i] = (worker){.db = db,
                                  .queries = queries,
                                  .count = count,
                                  .iterations = iterations,
                                  .offset = (size_t)i * 17,
                                  .type = (gs_type)type,
                                  .latencies = latencies + (size_t)i * iterations,
                                  .ready = &ready,
                                  .start = &start};
            if (pthread_create(&ids[i], NULL, run, &workers[i]))
                die("pthread_create failed");
        }
        pthread_barrier_wait(&ready);
        begin = now();
        pthread_barrier_wait(&start);
        for (int i = 0; i < threads; i++) {
            if (pthread_join(ids[i], NULL))
                die("pthread_join failed");
            checksum += workers[i].checksum;
        }
        elapsed_ms = (now() - begin) / 1e6;
        qsort(latencies, samples, sizeof(*latencies), compare);
        p50 = latencies[samples / 2] / 1000.0;
        p95 = latencies[samples * 95 / 100] / 1000.0;
        p99 = latencies[samples * 99 / 100] / 1000.0;
        free(ids);
        free(workers);
        free(latencies);
        pthread_barrier_destroy(&ready);
        pthread_barrier_destroy(&start);
    }
    long queried = rss();
    double reload_ms = 0;
    for (int i = 0; i < reloads; i++) {
        snapshot = gs_acquire(db);
        begin = now();
        if (gs_reload(db, argv[1], &error))
            die(error.message);
        reload_ms += (now() - begin) / 1e6;
        /* Query the retained generation after publication, then release it. */
        if (gs_search(snapshot, (gs_type)type, queries[0].domain, queries[0].tag, NULL, NULL,
                      &error) != queries[0].expected)
            die("retained generation changed");
        gs_release(snapshot);
    }
    long after_reload = rss();
    gs_close(db);
    for (size_t i = 0; i < count; i++) {
        free(queries[i].domain);
        free(queries[i].tag);
    }
    free(queries);
    long closed = rss();
    struct rusage usage;
    if (getrusage(RUSAGE_SELF, &usage))
        die("getrusage failed");
    printf("{\"malloc_origin\":\"%s\",\"groups\":%zu,\"rules\":%zu,\"corpus_size\":%zu,"
           "\"signature\":\"%016" PRIx64 "\",\"checksum\":%" PRIu64 ",\"load_ms\":%.6f,"
           "\"rss_before_kib\":%ld,\"rss_loaded_kib\":%ld,\"rss_queried_kib\":%ld,\"rss_reloaded_"
           "kib\":%ld,\"rss_closed_kib\":%ld,\"peak_kib\":%ld,"
           "\"wall_ms\":%.6f,\"qps\":%.3f,\"p50_us\":%.3f,\"p95_us\":%.3f,\"p99_us\":%.3f,\"reload_"
           "ms\":%.6f}\n",
           binding.dli_fname, groups, rules, count, hash, checksum, load_ms, before, loaded,
           queried, after_reload, closed, usage.ru_maxrss, elapsed_ms,
           iterations ? (double)(iterations * (size_t)threads) * 1000.0 / elapsed_ms : 0, p50, p95,
           p99, reloads ? reload_ms / reloads : 0);
    return 0;
}
