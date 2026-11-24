/*
 * apexwine - starts Wine on ApexOS (px64, Milestone 39). It sits at the top of a Wine tree
 * (bin/, lib/wine/, share/wine/) and runs the loader there with the arguments it was given,
 * after setting WINEPREFIX (the "prefix" folder beside it, unless set already) and whatever
 * apexwine.env beside it says (NAME=value lines, e.g. WINEDEBUG=+apexdrv). ApexOS's Run box and
 * shell start it like a program; there's no shell script to do this on ApexOS.
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    char self[PATH_MAX], loader[PATH_MAX + 64], prefix[PATH_MAX + 16];
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n <= 0) { fprintf(stderr, "apexwine: can't tell where it is\n"); return 1; }
    self[n] = 0;
    char *slash = strrchr(self, '/');
    if (slash) *slash = 0;
    snprintf(loader, sizeof(loader), "%s/lib/wine/x86_64-unix/wine", self);
    snprintf(prefix, sizeof(prefix), "%s/prefix", self);
    setenv("WINEPREFIX", prefix, 0);
    char envfile[PATH_MAX + 16], line[1024];
    snprintf(envfile, sizeof(envfile), "%s/apexwine.env", self);
    FILE *f = fopen(envfile, "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = 0;
            char *eq = strchr(line, '=');
            if (line[0] == '#' || !eq) continue;
            *eq = 0;
            setenv(line, eq + 1, 0);
        }
        fclose(f);
    }
    char **args = calloc(argc + 1, sizeof(char *));
    args[0] = loader;
    for (int i = 1; i < argc; i++) args[i] = argv[i];
    execv(loader, args);
    perror("apexwine: execv");
    return 127;
}
