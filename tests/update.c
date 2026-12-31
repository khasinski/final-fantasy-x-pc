/* Offline unit tests for version comparison, tag validation, URL building, and GitHub release JSON parsing. */
#include "update.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static int testVersions(void)
{
    CHECK(!updateVersionHasNumber(NULL));
    CHECK(!updateVersionHasNumber(""));
    CHECK(!updateVersionHasNumber("dev"));
    CHECK(!updateVersionHasNumber("main"));
    CHECK(!updateVersionHasNumber("vdev"));
    CHECK(updateVersionHasNumber("0.3.2"));
    CHECK(updateVersionHasNumber("v0.3.2-alpha"));
    CHECK(updateVersionHasNumber("0.3.1-alpha-18-ga093f83c-dirty"));

    CHECK(updateVersionIsRelease("0.3.3-alpha") && updateVersionIsRelease("v1.0"));
    CHECK(!updateVersionIsRelease("dev") && !updateVersionIsRelease("0.3.3-alpha-7-g6e6034b9") && !updateVersionIsRelease("0.3.3-alpha-dirty"));

    /* Numeric ordering */
    CHECK(updateVersionCompare("0.3.10", "0.3.9") > 0);
    CHECK(updateVersionCompare("0.3.9", "0.3.10") < 0);
    CHECK(updateVersionCompare("0.4", "0.3.9") > 0);
    CHECK(updateVersionCompare("1.0.0", "0.99.99") > 0);
    CHECK(updateVersionCompare("v0.3.2", "0.3.2") == 0);
    CHECK(updateVersionCompare("0.3.2.0", "0.3.2") == 0);

    /* Pre-release handling */
    CHECK(updateVersionCompare("0.3.2", "0.3.2-alpha") > 0);
    CHECK(updateVersionCompare("0.3.2-alpha", "0.3.2") < 0);
    CHECK(updateVersionCompare("0.3.2-alpha", "0.3.1-alpha") > 0);
    CHECK(updateVersionCompare("0.3.2-beta", "0.3.2-alpha") > 0);
    CHECK(updateVersionCompare("0.3.2-alpha.10", "0.3.2-alpha.2") > 0);
    CHECK(updateVersionCompare("0.3.2-alpha", "0.3.2-alpha") == 0);

    /* Git-describe local builds */
    CHECK(updateVersionCompare("0.3.2", "0.3.1-alpha-18-ga093f83c-dirty") > 0);
    CHECK(updateVersionCompare("0.3.2-alpha", "0.3.2-alpha-5-g1234abcd") == 0);
    CHECK(updateVersionCompare("0.3.2", "0.3.2-5-g1234abcd-dirty") == 0);
    return 0;
}

static int testTagsAndUrls(void)
{
    char url[UPDATE_URL_MAX];

    CHECK(updateTagValid("v0.3.2"));
    CHECK(updateTagValid("0.3.10-alpha"));
    CHECK(updateTagValid("0.4.0-rc.1"));

    /* Invalid / unsafe tags */
    CHECK(!updateTagValid(""));
    CHECK(!updateTagValid("dev"));
    CHECK(!updateTagValid("../0.3.2"));
    CHECK(!updateTagValid("0.3.2/evil"));
    CHECK(!updateTagValid("0.3.2?x=1"));
    CHECK(!updateTagValid("0.3.2#frag"));
    CHECK(!updateTagValid("0.3.2 space"));
    CHECK(!updateTagValid("0.3.2\"quote"));
    CHECK(!updateTagValid(".0.3.2"));
    CHECK(!updateTagValid("-0.3.2"));
    CHECK(!updateTagValid("0.3..2"));
    CHECK(!updateTagValid("0.3.2-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));

    /* Local URL construction */
    CHECK(updateBuildReleaseUrl("v0.3.3-alpha", url, sizeof(url)) == 0);
    CHECK(strcmp(url, "https://github.com/khasinski/final-fantasy-x-pc/releases/tag/v0.3.3-alpha") == 0);
    CHECK(updateBuildReleaseUrl("v0.3.3/evil", url, sizeof(url)) != 0);
    return 0;
}

static int testJsonParsing(void)
{
    char tag[UPDATE_TAG_MAX];
    const char *good =
        "{\"url\":\"https://evil.example/x\",\"html_url\":\"https://evil.example/redirect\","
        "\"author\":{\"tag_name\":\"v9.9.9\"},\"tag_name\":\"v0.3.10-alpha\",\"draft\":false}";
    const char *nestedOnly = "{\"assets\":[{\"tag_name\":\"v9.9.9\"}]}";
    const char *badTag = "{\"tag_name\":\"v0.3.10?evil=1\"}";
    const char *truncated = "{\"tag_name\":\"v0.3.10";
    const char *notJson = "<html>error</html>";
    char *huge;

    /* Extracts top-level tag_name, ignores nested tag_name and untrusted html_url */
    CHECK(updateParseReleaseJson(good, strlen(good), tag, sizeof(tag)) == 0);
    CHECK(strcmp(tag, "v0.3.10-alpha") == 0);

    CHECK(updateParseReleaseJson(nestedOnly, strlen(nestedOnly), tag, sizeof(tag)) != 0);
    CHECK(updateParseReleaseJson(badTag, strlen(badTag), tag, sizeof(tag)) != 0);
    CHECK(updateParseReleaseJson(truncated, strlen(truncated), tag, sizeof(tag)) != 0);
    CHECK(updateParseReleaseJson(notJson, strlen(notJson), tag, sizeof(tag)) != 0);
    CHECK(updateParseReleaseJson("", 0, tag, sizeof(tag)) != 0);

    /* Oversized body (> UPDATE_MAX_BODY) must be rejected */
    huge = (char *)malloc(UPDATE_MAX_BODY + 64);
    CHECK(huge != NULL);
    memset(huge, ' ', UPDATE_MAX_BODY + 64);
    memcpy(huge, "{\"tag_name\":\"v0.3.10\"}", 22);
    CHECK(updateParseReleaseJson(huge, UPDATE_MAX_BODY + 1, tag, sizeof(tag)) != 0);
    free(huge);
    return 0;
}

static int testScheduleAndCache(void)
{
    const int64_t now = 1767312000;
    char cached[UPDATE_TAG_MAX];
    int64_t ts;

    /* Missing, expired, or future timestamps must allow checking */
    CHECK(updateShouldCheck(now, 0));
    CHECK(updateShouldCheck(now, -10));
    CHECK(!updateShouldCheck(now, now - UPDATE_CHECK_INTERVAL_SEC + 1));
    CHECK(updateShouldCheck(now, now - UPDATE_CHECK_INTERVAL_SEC));
    CHECK(updateShouldCheck(now, now + 60));

    /* Success waits 24h; failure retries after 1h */
    ts = updateNextCheckTimestamp(now, 1);
    CHECK(!updateShouldCheck(now + UPDATE_RETRY_INTERVAL_SEC, ts));
    CHECK(updateShouldCheck(now + UPDATE_CHECK_INTERVAL_SEC, ts));
    ts = updateNextCheckTimestamp(now, 0);
    CHECK(!updateShouldCheck(now + UPDATE_RETRY_INTERVAL_SEC - 1, ts));
    CHECK(updateShouldCheck(now + UPDATE_RETRY_INTERVAL_SEC, ts));

    /* Cached tag: keep when valid & newer; clear when upgraded, equal, invalid, or local dev */
    strcpy(cached, "v0.3.3-alpha");
    CHECK(updateApplyCachedTag("0.3.2-alpha", cached, sizeof(cached)) == 1);
    CHECK(strcmp(cached, "v0.3.3-alpha") == 0);

    strcpy(cached, "v0.3.2");
    CHECK(updateApplyCachedTag("0.3.2", cached, sizeof(cached)) == -1);
    CHECK(cached[0] == '\0');

    strcpy(cached, "v0.3.1");
    CHECK(updateApplyCachedTag("0.3.2", cached, sizeof(cached)) == -1);
    CHECK(cached[0] == '\0');

    strcpy(cached, "v0.3.9/evil");
    CHECK(updateApplyCachedTag("0.3.2", cached, sizeof(cached)) == -1);
    CHECK(cached[0] == '\0');

    strcpy(cached, "v0.3.9");
    CHECK(updateApplyCachedTag("dev", cached, sizeof(cached)) == -1);
    CHECK(cached[0] == '\0');

    cached[0] = '\0';
    CHECK(updateApplyCachedTag("0.3.2", cached, sizeof(cached)) == 0);
    return 0;
}

int main(void)
{
    if (testVersions() || testTagsAndUrls() || testJsonParsing() || testScheduleAndCache()) {
        return 1;
    }
    printf("passed\n");
    return 0;
}
