#ifndef FFX_UPDATE_H
#define FFX_UPDATE_H

/* Asynchronous GitHub release update check for the Escape menu.
 * update_install.h puts the new release in place; where it cannot, the menu opens the release page in the browser. */
#include <stddef.h>
#include <stdint.h>

enum {
    UPDATE_TAG_MAX = 64,
    UPDATE_URL_MAX = 160,
    UPDATE_MAX_BODY = 65536,
    UPDATE_CHECK_INTERVAL_SEC = 86400,
    UPDATE_RETRY_INTERVAL_SEC = 3600
};

/* Pure version, cache, schedule & JSON helpers (offline-testable without network or SDL). */
int updateVersionHasNumber(const char *ver);
int updateTagValid(const char *tag);
/* A version as a release has it, not that of a build between two ("0.3.3-alpha-7-g6e6034b9", "-dirty", "dev") */
int updateVersionIsRelease(const char *ver);
int updateVersionCompare(const char *a, const char *b);
int updateParseReleaseJson(const char *body, size_t len, char *tagOut, size_t tagOutSize);
int updateBuildReleaseUrl(const char *tag, char *urlOut, size_t urlOutSize);
int updateShouldCheck(int64_t now, int64_t lastCheck);
int64_t updateNextCheckTimestamp(int64_t now, int succeeded);
/* Validate cachedTag against localVersion: returns 1 if valid & newer, 0 if already empty,
 * -1 if invalid or no longer newer (clearing cachedTag[0] = '\0'). */
int updateApplyCachedTag(const char *localVersion, char *cachedTag, size_t cachedTagCap);

#ifndef FFX_UPDATE_NO_NET
/* Platform TLS GET (system TLS on macOS/Windows, dlopen libcurl on Linux).
 * Returns 0 on HTTP 200 with body <= cap, -1 on any error. */
int updateHttpsGet(const char *url, const char *userAgent, char *buf, size_t cap, size_t *outLen);

/* Seed any valid cached tag and launch a background check if due.
 * Returns 1 if a background check was started, 0 otherwise. */
int updateStartCheck(const char *localVersion, int64_t lastCheck, const char *cachedTag);

/* Poll from the main thread for a finished background check.
 * Returns 1 when a check completed and updated *lastCheckOut (and tagOut if successful), 0 otherwise. */
int updatePollResult(int64_t *lastCheckOut, char *tagOut, size_t tagOutSize);

/* Copy validated newer release tag into tagOut if one is available; returns 1 if available, 0 otherwise. */
int updateGetAvailable(char *tagOut, size_t tagOutSize);
#endif

#endif
