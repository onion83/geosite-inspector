#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#include "cli_path.h"
#include "platform.h"
#include <stdint.h>
#include <string.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif !defined(_WIN32)
#include <unistd.h>
#endif

static char *executable_path(void) {
#ifdef _WIN32
    for (DWORD capacity = 256; capacity <= 65536; capacity *= 2) {
        wchar_t *wide = malloc((size_t)capacity * sizeof(*wide));
        if (!wide)
            return NULL;
        DWORD n = GetModuleFileNameW(NULL, wide, capacity);
        if (!n) {
            free(wide);
            return NULL;
        }
        if (n < capacity) {
            int length =
                WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, NULL, 0, NULL, NULL);
            if (length <= 0) {
                free(wide);
                return NULL;
            }
            char *path = malloc((size_t)length);
            if (path && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, path, length,
                                             NULL, NULL)) {
                free(path);
                path = NULL;
            }
            free(wide);
            return path;
        }
        free(wide);
    }
    return NULL;
#elif defined(__APPLE__)
    uint32_t capacity = 0;
    _NSGetExecutablePath(NULL, &capacity);
    if (!capacity || capacity > 1048576)
        return NULL;
    char *raw = malloc(capacity);
    if (!raw)
        return NULL;
    if (_NSGetExecutablePath(raw, &capacity) != 0) {
        free(raw);
        return NULL;
    }
    char *path = realpath(raw, NULL);
    free(raw);
    return path;
#else
    for (size_t capacity = 256; capacity <= 1048576; capacity *= 2) {
        char *path = malloc(capacity + 1);
        if (!path)
            return NULL;
        ssize_t n = readlink("/proc/self/exe", path, capacity);
        if (n < 0) {
            free(path);
            return NULL;
        }
        if ((size_t)n < capacity) {
            path[n] = 0;
            return path;
        }
        free(path);
    }
    return NULL;
#endif
}
char *cli_default_database(void) {
    char *exe = executable_path();
    if (!exe)
        return NULL;
    char *separator = strrchr(exe, '/');
#ifdef _WIN32
    char *back = strrchr(exe, '\\');
    if (back && (!separator || back > separator))
        separator = back;
#endif
    if (!separator) {
        free(exe);
        return NULL;
    }
    size_t directory = (size_t)(separator - exe) + 1;
    const char filename[] = "geosite.dat";
    char *path = malloc(directory + sizeof(filename));
    if (path) {
        memcpy(path, exe, directory);
        memcpy(path + directory, filename, sizeof(filename));
    }
    free(exe);
    return path;
}
int cli_database_missing(const char *path) {
    FILE *file = gs_fopen_utf8(path);
    if (file) {
        fclose(file);
        return 0;
    }
    return errno == ENOENT || errno == ENOTDIR;
}
