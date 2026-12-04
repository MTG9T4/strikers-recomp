/* SPDX-License-Identifier: GPL-3.0-or-later
 * One include for the host's system API. Windows: <windows.h> as before. macOS and Linux: plat_posix.h, the subset of
 * the Win32 API the runtime uses, on POSIX (pthreads, mmap, dlopen, clock_gettime). Runtime files include "plat.h"
 * in place of <windows.h>. */
#ifndef STRIKERS_PLAT_H
#define STRIKERS_PLAT_H
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define PLAT_WINDOWS 1
#else
#include "plat_posix.h"
#endif
#endif
