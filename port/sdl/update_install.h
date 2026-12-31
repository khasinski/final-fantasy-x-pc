#ifndef FFX_UPDATE_INSTALL_H
#define FFX_UPDATE_INSTALL_H

/* Downloads a release from GitHub, checks it and puts it in the place of the running program. Saves and settings lie elsewhere and
 * are not touched. The replaced version stays beside the new one in UPDATE_BACKUP_DIR. */
#include <stddef.h>
#include <stdint.h>

#define UPDATE_BACKUP_DIR "ffx-previous-version"
#define UPDATE_STAGING_DIR "ffx-update"

enum { UPDATE_PATH_MAX = 1024, UPDATE_ITEMS_MAX = 4, UPDATE_ERROR_MAX = 160, UPDATE_MAX_PACKAGE = 128 << 20 };

/* A file or bundle of the package and the one it replaces, both relative to their folder */
typedef struct UpdateItem {
    char from[128], to[256];
    int needed;                 /* 0: replaced only if it is there */
} UpdateItem;

typedef struct UpdateLayout {
    char root[UPDATE_PATH_MAX];     /* the folder of the release */
    UpdateItem items[UPDATE_ITEMS_MAX];
    int count;
} UpdateLayout;

/* ---- without network and SDL, see tests/update_install.c ---- */
void updateSha256(const void *data, size_t size, char hex[65]);
/* The sum of the file with exactly this name in a SHA256SUMS file; 0 if it has one */
int updateFindSum(const char *sums, size_t size, const char *name, char hex[65]);
/* "ffx-windows-x86_64-0.3.4-alpha.zip" for the tag "v0.3.4-alpha"; the folder in it has the same name without the ending */
int updatePackageName(const char *tag, char *out, size_t size);
/* From SDL_GetBasePath(). -1 if the program does not lie in the folders of a release. */
int updateLayout(const char *basePath, UpdateLayout *out);
/* Unpacks and replaces. On an error everything is as before, and why holds the reason. */
int updateInstallPackage(const UpdateLayout *layout, const char *tag, const void *package, size_t size, char why[UPDATE_ERROR_MAX]);

/* ---- system ---- */
/* HTTPS only, also after a redirect. sink returns 0 to go on. total is 0 if the server does not tell. */
typedef int (*UpdateSink)(void *context, const void *data, size_t size, uint64_t total);
int updateHttpsFetch(const char *url, const char *userAgent, UpdateSink sink, void *context);
#ifdef __APPLE__
/* Is the new bundle whole and signed by whoever signed the installed one? A build without a real signature never matches. */
int updateSameSigner(const char *installed, const char *fresh);
#endif

/* ---- for the menu ---- */
enum { UPDATE_IDLE, UPDATE_DOWNLOADING, UPDATE_INSTALLING, UPDATE_INSTALLED, UPDATE_FAILED };

int updateInstallPossible(const char *localVersion);
int updateInstallStart(const char *tag);                /* 0: a thread works on it */
int updateInstallState(int *percent, char *why, size_t size);
#endif
