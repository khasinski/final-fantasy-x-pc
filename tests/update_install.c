/* The updater without a network: sums, names, folders, and a whole installation in a folder of its own, also when it has to be undone. */
#include "update_install.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#else
#include <sys/stat.h>
#endif

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

#if defined(_WIN32)
#define PROGRAM "ffx.exe"
#define EDITOR "ffx-save-editor.exe"
#define PACK "cd %s && %%SystemRoot%%\\System32\\tar.exe -a -cf %s %s"
#elif defined(__APPLE__)
#define PROGRAM "Final Fantasy X.app/Contents/MacOS/ffx"
#define EDITOR "FFX Save Editor.app/Contents/MacOS/ffx-save-editor"
#define PACK "cd '%s' && ditto -c -k --keepParent '%s' '%s'"
static int s_Signed = 1;

int updateSameSigner(const char *installed, const char *fresh)
{
    CHECK(strstr(installed, ".app") && strstr(fresh, UPDATE_STAGING_DIR));
    return s_Signed;
}
#else
#define PROGRAM "bin/ffx"
#define EDITOR "bin/ffx-save-editor"
#define PACK "cd '%s' && tar -czf '%s' '%s'"
#endif
#define TAG "v9.8.7-alpha"
#define ROOT "update test"      /* a space, as in "Program Files" */

static void put(const char *folder, const char *name, const char *text)
{
    char path[512], *p;
    FILE *f;

    snprintf(path, sizeof(path), "%s/%s", folder, name);
    for (p = path + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(path, 0755);
            *p = '/';
        }
    }
    f = fopen(path, "wb");
    CHECK(f);
    fputs(text, f);
    fclose(f);
}

static int holds(const char *folder, const char *name, const char *text)
{
    char path[512], got[64] = "";
    FILE *f;

    snprintf(path, sizeof(path), "%s/%s", folder, name);
    f = fopen(path, "rb");
    if (!f) {
        return !text;
    }
    got[fread(got, 1, sizeof(got) - 1, f)] = 0;
    fclose(f);
    return text && !strcmp(got, text);
}

static const char *backup(const char *name)
{
    static char path[256];
#ifdef __APPLE__
    snprintf(path, sizeof(path), UPDATE_BACKUP_DIR "/%s", name);
#else
    const char *slash = strrchr(name, '/');

    snprintf(path, sizeof(path), UPDATE_BACKUP_DIR "/%s", slash ? slash + 1 : name);
#endif
    return path;
}

static void sums(void)
{
    char hex[65], text[200];
    static const char a[] = "abc", b[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    static const char *const lengths[] = {      /* 55, 56, 64 and 119 letters "a" */
        "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318", "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a",
        "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb", "31eba51c313a5c08226adf18d4a359cfdfd8d2e816b13f4af952f7ea6584dcfb",
    };
    static const int sizes[] = { 55, 56, 64, 119 };
    int i;

    updateSha256("", 0, hex);
    CHECK(!strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    updateSha256(a, 3, hex);
    CHECK(!strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    updateSha256(b, sizeof(b) - 1, hex);
    CHECK(!strcmp(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    memset(text, 'a', sizeof(text));
    for (i = 0; i < 4; i++) {
        updateSha256(text, sizes[i], hex);
        CHECK(!strcmp(hex, lengths[i]));
    }
}

static void sumFile(void)
{
#define D "0123456789abcdef0123456789abcdef0123456789abcdef0123456789ABCDEF"
    static const char file[] = D "  ffx-b.zip\r\n" D " *ffx-c.zip\n" D "  dir/ffx-d.zip\nx" D "  ffx-e.zip\n" D "  ffx-f.zip";
    char hex[65];
    size_t n = sizeof(file) - 1;

    CHECK(updateFindSum(file, n, "ffx-b.zip", hex) == 0 && !strcmp(hex, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
    CHECK(updateFindSum(file, n, "ffx-c.zip", hex) == 0);
    CHECK(updateFindSum(file, n, "ffx-f.zip", hex) == 0);
    CHECK(updateFindSum(file, n, "ffx-d.zip", hex) != 0);
    CHECK(updateFindSum(file, n, "ffx-e.zip", hex) != 0);
    CHECK(updateFindSum(file, n, "b.zip", hex) != 0);
    CHECK(updateFindSum(file, 20, "ffx-b.zip", hex) != 0);
    CHECK(updateFindSum("", 0, "ffx-b.zip", hex) != 0);
}

static void layouts(void)
{
    UpdateLayout l;
    char name[128];

    CHECK(updatePackageName("v0.3.4-alpha", name, sizeof(name)) == 0 && !strncmp(name, "ffx-", 4) && strstr(name, "-0.3.4-alpha."));
    CHECK(updatePackageName("../../x", name, sizeof(name)) != 0);
    CHECK(updateLayout(0, &l) != 0);
#if defined(__APPLE__)
    CHECK(updateLayout("/Applications/Final Fantasy X.app/Contents/Resources/", &l) == 0 && !strcmp(l.root, "/Applications") && l.count == 2);
    CHECK(updateLayout("/Games/FFX.app/Contents/Resources/", &l) == 0 && !strcmp(l.items[0].to, "FFX.app"));
    CHECK(updateLayout("/private/var/folders/x/AppTranslocation/y/d/Final Fantasy X.app/Contents/Resources/", &l) != 0);
    CHECK(updateLayout("/src/build/", &l) != 0);
#elif defined(_WIN32)
    CHECK(updateLayout("C:\\Games\\FFX\\", &l) == 0 && !strcmp(l.root, "C:\\Games\\FFX"));
#else
    CHECK(updateLayout("/home/x/ffx-linux-x86_64-0.3.3-alpha/bin/", &l) == 0 && !strcmp(l.root, "/home/x/ffx-linux-x86_64-0.3.3-alpha"));
    CHECK(updateLayout("/src/build/", &l) != 0);
#endif
}

static char *pack(size_t *size, int whole)
{
    char name[128], folder[128], inside[256], command[512], *data;
    FILE *f;
    long n;

    CHECK(updatePackageName(TAG, name, sizeof(name)) == 0);
    strcpy(folder, name);
    *strstr(folder, "-alpha.") = 0;
    strcat(folder, "-alpha");
    snprintf(inside, sizeof(inside), "%s/%s", whole ? "update_whole" : "update_part", folder);
    if (whole) {
        put(inside, PROGRAM, "new game");
    }
    put(inside, EDITOR, "new editor");
    put(inside, "README.md", "new readme");
#ifdef __APPLE__
    snprintf(command, sizeof(command), PACK, whole ? "update_whole" : "update_part", folder, name);
#else
    snprintf(command, sizeof(command), PACK, whole ? "update_whole" : "update_part", name, folder);
#endif
    CHECK(system(command) == 0);
    snprintf(inside, sizeof(inside), "%s/%s", whole ? "update_whole" : "update_part", name);
    f = fopen(inside, "rb");
    CHECK(f);
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    data = malloc(n);
    CHECK(data && fread(data, 1, n, f) == (size_t)n);
    fclose(f);
    *size = n;
    return data;
}

static void oldVersion(void)
{
    put(ROOT, PROGRAM, "old game");
    put(ROOT, EDITOR, "old editor");
    put(ROOT, "card.ps2", "the save");
}

static void installs(void)
{
    UpdateLayout l;
    char why[UPDATE_ERROR_MAX], *whole, *part;
    size_t wholeSize, partSize;

    whole = pack(&wholeSize, 1);
    part = pack(&partSize, 0);
    oldVersion();
#if defined(__APPLE__)
    CHECK(updateLayout(ROOT "/Final Fantasy X.app/Contents/Resources/", &l) == 0);
#elif defined(_WIN32)
    CHECK(updateLayout(ROOT "\\", &l) == 0);
#else
    CHECK(updateLayout(ROOT "/bin/", &l) == 0);
#endif

    /* What is no package, and one without the game, change nothing. */
    CHECK(updateInstallPackage(&l, TAG, "garbage", 7, why) != 0 && *why);
    CHECK(updateInstallPackage(&l, TAG, part, partSize, why) != 0);
    CHECK(holds(ROOT, PROGRAM, "old game") && holds(ROOT, EDITOR, "old editor") && holds(ROOT, UPDATE_STAGING_DIR "/README.md", 0));
#ifdef __APPLE__
    s_Signed = 0;
    CHECK(updateInstallPackage(&l, TAG, whole, wholeSize, why) != 0 && strstr(why, "signature") && holds(ROOT, PROGRAM, "old game"));
    s_Signed = 1;
#endif

    /* Someone else's folder with our name is left alone. */
    put(ROOT, UPDATE_STAGING_DIR "/mine.txt", "mine");
    CHECK(updateInstallPackage(&l, TAG, whole, wholeSize, why) != 0 && holds(ROOT, UPDATE_STAGING_DIR "/mine.txt", "mine"));
    CHECK(remove(ROOT "/" UPDATE_STAGING_DIR "/mine.txt") == 0);
#ifdef _WIN32
    _rmdir(ROOT "/" UPDATE_STAGING_DIR);
#else
    remove(ROOT "/" UPDATE_STAGING_DIR);
#endif

    /* The last item cannot be replaced: the others go back. */
    {
        UpdateLayout broken = l;
        int last = broken.count < UPDATE_ITEMS_MAX ? broken.count++ : UPDATE_ITEMS_MAX - 1;

        strcpy(broken.items[last].from, "README.md");
        strcpy(broken.items[last].to, "not there.md");
        broken.items[last].needed = 1;
        CHECK(updateInstallPackage(&broken, TAG, whole, wholeSize, why) != 0 && strstr(why, "Nothing was changed"));
        CHECK(holds(ROOT, PROGRAM, "old game") && holds(ROOT, EDITOR, "old editor"));
    }

    CHECK(updateInstallPackage(&l, TAG, whole, wholeSize, why) == 0);
    CHECK(holds(ROOT, PROGRAM, "new game") && holds(ROOT, EDITOR, "new editor") && holds(ROOT, "card.ps2", "the save"));
    CHECK(holds(ROOT, backup(PROGRAM), "old game") && holds(ROOT, backup(EDITOR), "old editor"));

    /* Again: the backup is replaced too. A player who removed the editor does not get it back. */
    CHECK(remove(ROOT "/" EDITOR) == 0);
#ifdef __APPLE__
    CHECK(system("rm -r '" ROOT "/FFX Save Editor.app'") == 0);
#endif
    CHECK(updateInstallPackage(&l, TAG, whole, wholeSize, why) == 0);
    CHECK(holds(ROOT, backup(PROGRAM), "new game") && holds(ROOT, backup(EDITOR), 0) && holds(ROOT, EDITOR, 0));
    free(whole);
    free(part);
}

int main(void)
{
    sums();
    sumFile();
    layouts();
    installs();
    puts("update_install: ok");
    return 0;
}
