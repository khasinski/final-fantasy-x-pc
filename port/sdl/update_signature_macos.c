/* Is an update signed by whoever signed the installed program? For update_install.c. */
#include <Security/Security.h>
#include <string.h>
#include "update_install.h"

static SecStaticCodeRef codeAt(const char *path)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)path, (CFIndex)strlen(path), true);
    SecStaticCodeRef code = 0;

    if (url) {
        if (SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code) != errSecSuccess) {
            code = 0;
        }
        CFRelease(url);
    }
    return code;
}

int updateSameSigner(const char *installed, const char *fresh)
{
    SecStaticCodeRef old = codeAt(installed), new = codeAt(fresh);
    SecRequirementRef who = 0;
    int same = 0;

    /* The requirement of a signed program names its identifier and the team; that of a local build only its own hash. */
    if (old && new && SecCodeCopyDesignatedRequirement(old, kSecCSDefaultFlags, &who) == errSecSuccess) {
        same = SecStaticCodeCheckValidity(new, kSecCSCheckAllArchitectures | kSecCSCheckNestedCode | kSecCSStrictValidate, who) == errSecSuccess;
        CFRelease(who);
    }
    if (old) {
        CFRelease(old);
    }
    if (new) {
        CFRelease(new);
    }
    return same;
}
