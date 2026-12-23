#ifndef GEOSITE_CLI_PATH_H
#define GEOSITE_CLI_PATH_H
/* Caller frees the UTF-8 path. Resolves the actual executable, independent of CWD/PATH. */
char *cli_default_database(void);
int cli_database_missing(const char *path);
#endif
