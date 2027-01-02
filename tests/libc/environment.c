#include <errno.h>
#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool has(const char *name, const char *value) {
    const char *found = getenv(name);
    return found && !strcmp(found, value);
}

int main(void) {
    char bad[] = "MISSING";
    if (setenv("", "x", 1) != -1 || errno != EINVAL || unsetenv("A=B") != -1 || errno != EINVAL ||
        putenv(bad) != -1 || errno != EINVAL)
        return 1;

    char name[] = "A", value[] = "x=y";
    if (setenv(name, value, 1))
        return 2;
    name[0] = value[0] = 'z';
    if (setenv("A", "skip", 0) || !has("A", "x=y") || setenv("A", getenv("A") + 1, -1) ||
        !has("A", "=y"))
        return 3;

    char borrowed[] = "A=1";
    if (putenv(borrowed) || getenv("A") != borrowed + 2)
        return 4;
    borrowed[0] = 'B';
    borrowed[2] = '2';
    if (getenv("A") || !has("B", "2") || setenv("B", "", 1) || !has("B", "") ||
        strcmp(borrowed, "B=2"))
        return 5;

    // An imported vector can retain a libc-owned entry.
    char *bindings[] = {"D=1", environ[0], "D=2", "LC_ALL=bad", nullptr};
    environ = bindings;
    if (unsetenv("D") || unsetenv("missing") || getenv("D") || !has("B", "") ||
        strcmp(bindings[0], "D=1") || setlocale(LC_ALL, ""))
        return 6;
    if (setenv("LC_ALL", "POSIX", 1) || !setlocale(LC_ALL, "") || clearenv() || !environ ||
        *environ || getenv("LC_ALL"))
        return 7;
    return 50;
}
