#include "geosite.h"
#include "cli_path.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static const char *type_names[] = {"keyword", "regexp", "domain", "full", "all"};
static void usage(FILE *out, const char *program) {
    fprintf(out,
            "Usage: %s search QUERY [--file PATH] [--tag TAG[@ATTR]] [--type MODE]\n"
            "       %s info|check [--file PATH]\n\n",
            program, program);
    fputs("Commands:\n"
          "  search   Find matching categories or search stored rule texts.\n"
          "  info     Show database statistics and category names.\n"
          "  check    Load and validate the complete database.\n\n"
          "Default file: geosite.dat beside the executable (not the working directory).\n"
          "Use --file PATH to select another database, including dlc.dat.\n\n"
          "Search modes (--type):\n"
          "  all      Match a DNS name using all database rule types (default). QUERY: google.com\n"
          "  domain   Match only domain/suffix rules. QUERY: google.com\n"
          "  full     Match only full/exact rules. QUERY: www.google.com\n"
          "  keyword  Search all stored rule texts for a substring, ignoring ASCII case. QUERY: "
          "google\n"
          "  regexp   Search all stored rule texts with a regular expression. QUERY: '^google'\n\n"
          "Options:\n"
          "  --file PATH       Database path; relative paths use the working directory.\n"
          "  --tag TAG[@ATTR]  Restrict categories, e.g. --tag cn or --tag steam@cn.\n"
          "  --type MODE       Search mode: full, domain, keyword, regexp. Default: all.\n"
          "  -h, --help        Show this help.\n\n",
          out);
    fprintf(out,
            "Examples:\n"
            "  %s search google.com\n"
            "  %s search google.com --file geosite.dat --tag gfw --type all\n"
            "  %s search baidu.com --tag cn --type domain\n"
            "  %s search www.google.com --type full\n"
            "  %s search google --tag gfw --type keyword\n"
            "  %s search '^google' --tag gfw --type regexp\n"
            "  %s search steamchina.com --tag steam@cn\n"
            "  %s info --file dlc.dat\n"
            "  %s check --file geosite.dat\n\n",
            program, program, program, program, program, program, program, program, program);
    fputs("all/domain/full return matching categories; keyword/regexp return stored rules.\n"
          "In text searches, --type is the input search mode, not a stored rule-type filter.\n"
          "Use -- before a QUERY that starts with '-'; quote regular expressions in your shell.\n"
          "No database is downloaded automatically.\n"
          "Aliases: inspect = info, validate = check.\n"
          "Exit codes: 0 success/match, 1 no match, 2 usage/database/search error.\n",
          out);
}
static int argument_error(const char *program, const char *message) {
    fprintf(stderr, "%s\n", message);
    usage(stderr, program);
    return 2;
}
static int GS_CALL show(const char *name, unsigned mask, void *context) {
    (void)context;
    printf("%s\ttypes=", name);
    const char *separator = "";
    for (unsigned i = 0; i < 4; i++)
        if (mask & (1u << i)) {
            printf("%s%s", separator, type_names[i]);
            separator = ",";
        }
    putchar('\n');
    return 0;
}
static void print_text(const char *text) {
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p < 32 || *p > 126)
            printf("\\x%02x", (unsigned)*p);
        else
            putchar(*p);
    }
}
static int GS_CALL scan_rule(const gs_rule_view *rule, void *context) {
    (void)context;
    printf("%s\t%s:", rule->group, type_names[rule->type]);
    print_text(rule->value);
    if (rule->attribute_count) {
        fputs("\tattributes=", stdout);
        for (size_t i = 0; i < rule->attribute_count; i++) {
            if (i)
                putchar(',');
            print_text(rule->attributes[i]);
        }
    }
    putchar('\n');
    return 0;
}
static void download_hint(const char *file) {
    fprintf(
        stderr,
        "Database not found: %s\nDownload a GeoSite database from either URL:\n"
        "  https://github.com/Loyalsoldier/v2ray-rules-dat/releases/latest/download/geosite.dat\n"
        "  https://github.com/v2fly/domain-list-community/releases/latest/download/dlc.dat\n"
        "Save it as %s, or select it with --file PATH (dlc.dat is supported).\n",
        file, file);
}
static int cli_main(int argc, char **argv) {
    if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        usage(stdout, argv[0]);
        return 0;
    }
    if (argc < 2) {
        usage(stderr, argv[0]);
        return 2;
    }
    int search = !strcmp(argv[1], "search");
    int inspect = !strcmp(argv[1], "info") || !strcmp(argv[1], "inspect");
    int check = !strcmp(argv[1], "check") || !strcmp(argv[1], "validate");
    if (!search && !inspect && !check)
        return argument_error(argv[0], "unknown command");
    const char *file = NULL, *query = NULL, *tag = NULL;
    gs_type type = GS_ALL;
    int type_seen = 0, options = 1;
    for (int i = 2; i < argc; i++) {
        const char *arg = argv[i];
        if (options && (!strcmp(arg, "--help") || !strcmp(arg, "-h"))) {
            usage(stdout, argv[0]);
            return 0;
        }
        if (options && !strcmp(arg, "--")) {
            options = 0;
            continue;
        }
        if (options && arg[0] == '-') {
            int is_file = !strcmp(arg, "--file"), is_tag = !strcmp(arg, "--tag"),
                is_type = !strcmp(arg, "--type");
            if (!is_file && !is_tag && !is_type)
                return argument_error(argv[0], "unknown option");
            if (!search && !is_file)
                return argument_error(argv[0], "--tag and --type are search options");
            if (i + 1 >= argc || !argv[i + 1][0] || !strncmp(argv[i + 1], "--", 2))
                return argument_error(argv[0], "option requires a value");
            const char *value = argv[++i];
            if (is_file) {
                if (file)
                    return argument_error(argv[0], "duplicate database file");
                file = value;
            } else if (is_tag) {
                if (tag)
                    return argument_error(argv[0], "duplicate --tag");
                tag = value;
            } else {
                if (type_seen++)
                    return argument_error(argv[0], "duplicate --type");
                unsigned t;
                for (t = 0; t < 5; t++)
                    if (!strcmp(value, type_names[t]))
                        break;
                if (t == 5)
                    return argument_error(argv[0], "unknown search mode");
                type = (gs_type)t;
            }
        } else if (search) {
            if (query)
                return argument_error(argv[0],
                                      "search takes one QUERY; use --file PATH for the database");
            query = arg;
        } else {
            /* Retain positional FILE shorthand for info/check and their old aliases. */
            if (file)
                return argument_error(argv[0], "duplicate database file");
            file = arg;
        }
    }
    if (search && (!query || !*query))
        return argument_error(argv[0], "search requires a nonempty QUERY");
    int text_search = search && (type == GS_KEYWORD || type == GS_REGEXP);
    char *default_file = NULL;
    if (!file) {
        default_file = cli_default_database();
        file = default_file;
    }
    if (!file) {
        fputs("Cannot determine executable directory; use --file PATH.\n", stderr);
        return 2;
    }
    gs_error error;
    gs_db *db = gs_open(file, &error);
    if (!db) {
        fprintf(stderr, "%s\n", error.message);
        if (cli_database_missing(file))
            download_hint(file);
        free(default_file);
        return 2;
    }
    free(default_file);
    gs_snapshot *snapshot = gs_acquire(db);
    int status = 0;
    if (search) {
        int n;
        if (text_search) {
            n = gs_search_rules(snapshot, type, query, tag, scan_rule, NULL, &error);
        } else
            n = gs_search(snapshot, type, query, tag, show, NULL, &error);
        if (n < 0) {
            fprintf(stderr, "%s\n", error.message);
            status = 2;
        } else if (!n) {
            puts("false");
            status = 1;
        }
    } else {
        printf("generation=%" PRIu64 " groups=%zu rules=%zu\n", gs_generation(snapshot),
               gs_group_count(snapshot), gs_rule_count(snapshot));
        if (inspect)
            for (size_t i = 0; i < gs_group_count(snapshot); i++)
                puts(gs_group_name(snapshot, i));
    }
    gs_release(snapshot);
    gs_close(db);
    if (ferror(stdout) || fflush(stdout) == EOF) {
        fputs("output failed\n", stderr);
        return 2;
    }
    return status;
}
#ifdef _WIN32
/* main's narrow argv uses the active code page; convert native UTF-16 explicitly. */
int wmain(int argc, wchar_t **wide_argv) {
    char **argv = calloc((size_t)argc + 1, sizeof(*argv));
    if (!argv) {
        fputs("out of memory\n", stderr);
        return 2;
    }
    int result = 2;
    for (int i = 0; i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide_argv[i], -1, NULL, 0, NULL,
                                    NULL);
        if (n <= 0) {
            fputs("invalid command line encoding\n", stderr);
            goto done;
        }
        argv[i] = malloc((size_t)n);
        if (!argv[i]) {
            fputs("out of memory\n", stderr);
            goto done;
        }
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide_argv[i], -1, argv[i], n, NULL,
                                 NULL)) {
            fputs("invalid command line encoding\n", stderr);
            goto done;
        }
    }
    result = cli_main(argc, argv);
done:
    for (int i = 0; i < argc; i++)
        free(argv[i]);
    free(argv);
    return result;
}
#else
int main(int argc, char **argv) { return cli_main(argc, argv); }
#endif
