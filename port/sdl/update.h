#ifndef FFX_UPDATE_H
#define FFX_UPDATE_H

/* Asynchronous GitHub release update check for the Escape menu.
 * Stage 1 only: notifies the player and opens the official release page in their browser. */
#include <stddef.h>
#include <stdint.h>

enum {
    UPDATE_TAG_MAX = 64,
    UPDATE_URL_MAX = 160,
    UPDATE_MAX_BODY = 65536,
    UPDATE_CHECK_INTERVAL_SEC = 86400
};

/* Pure version & JSON helpers (offline-testable without network or SDL). */
int updateVersionHasNumber(const char *ver);
int updateTagValid(const char *tag);
int updateVersionCompare(const char *a, const char *b);
int updateParseReleaseJson(const char *body, size_t len, char *tagOut, size_t tagOutSize);
int updateBuildReleaseUrl(const char *tag, char *urlOut, size_t urlOutSize);

#ifndef FFX_UPDATE_NO_NET
/* Platform TLS GET (system TLS on macOS/Windows, dlopen libcurl on Linux).
 * Returns 0 on HTTP 200 with body <= cap, -1 on any error. */
int updateHttpsGet(const char *url, const char *userAgent, char *buf, size_t cap, size_t *outLen);

/* Launch background check if localVersion has a numeric version and >= 24h elapsed.
 * Returns 1 if a background check was started (updating *lastCheckInOut), 0 otherwise. */
int updateStartCheck(const char *localVersion, int64_t *lastCheckInOut);

/* Copy validated newer release tag into tagOut if one was found; returns 1 if available, 0 otherwise. */
int updateGetAvailable(char *tagOut, size_t tagOutSize);
#endif

#endif
