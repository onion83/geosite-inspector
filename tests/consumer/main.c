#include <geosite.h>
#include <stdio.h>
int main(int argc, char **argv) {
    if (argc != 2)
        return 2;
    gs_error error;
    gs_db *db = gs_open(argv[1], &error);
    if (!db) {
        fprintf(stderr, "%s\n", error.message);
        return 2;
    }
    gs_snapshot *snapshot = gs_acquire(db);
    int result = gs_search(snapshot, GS_ALL, "example.com", "google", NULL, NULL, &error);
    gs_release(snapshot);
    gs_close(db);
    return result == 1 ? 0 : 1;
}
