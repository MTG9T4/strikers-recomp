/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _XOPEN_SOURCE 700
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#define SCRIPT "../Resources/project/tools/posix/recomplauncher.py"
#else
#define SCRIPT "project/tools/posix/recomplauncher.py"
#endif

int main(int argc, char **argv) {
    char path[PATH_MAX], real_path[PATH_MAX], script[PATH_MAX];
#ifdef __APPLE__
    uint32_t size = sizeof path;
    if (_NSGetExecutablePath(path, &size) != 0) {
        fputs("Strikers Recomp: executable path is too long\n", stderr);
        return 1;
    }
#else
    ssize_t size = readlink("/proc/self/exe", path, sizeof path - 1);
    if (size < 0 || size >= (ssize_t)sizeof path - 1) {
        fputs("Strikers Recomp: can't find the installed executable\n", stderr);
        return 1;
    }
    path[size] = '\0';
#endif
    if (!realpath(path, real_path)) {
        perror("Strikers Recomp");
        return 1;
    }
    char *separator = strrchr(real_path, '/');
    if (!separator) return 1;
    *separator = '\0';
    if (snprintf(script, sizeof script, "%s/%s", real_path, SCRIPT) >= (int)sizeof script) return 1;
    char **command = calloc((size_t)argc + 3, sizeof *command);
    if (!command) return 1;
    command[1] = "-IB";
    command[2] = script;
    for (int i = 1; i < argc; ++i) command[i + 2] = argv[i];
    char *interpreters[] = {
        "python3.14", "python3.13", "python3.12",
#ifdef __APPLE__
        "/opt/homebrew/bin/python3.14", "/opt/homebrew/bin/python3.13", "/opt/homebrew/bin/python3.12",
        "/usr/local/bin/python3.14", "/usr/local/bin/python3.13", "/usr/local/bin/python3.12",
#endif
        "python3", NULL
    };
    for (char **python = interpreters; *python; ++python) {
        command[0] = *python;
        execvp(*python, command);
    }
    perror("Strikers Recomp: install Python 3.12 or newer");
    return 1;
}
