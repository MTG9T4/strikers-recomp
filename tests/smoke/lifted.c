/* Stands in for lifted game code: built by clang 9 into a DLL with no C runtime, like ssbu-recomp's RECOMP_NOCRT build. */
#ifndef _WIN32
#define __declspec(x) __attribute__((visibility("default")))      /* macOS / Linux: tools/posix/build.py --smoke */
#endif
__declspec(dllexport) int lifted_add(int a, int b) { return a + b; }
