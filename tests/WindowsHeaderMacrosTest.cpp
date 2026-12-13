#include <algorithm>
#include <limits>
#include <windows.h>

#ifndef min
#define min(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) (((a) > (b)) ? (a) : (b))
#endif

#include <Document/DocumentEditor.h>
#include <Timeline/TimelineEditor.h>

#if !defined(min) || !defined(max)
#error "iiSharedCanvas public headers must preserve the consuming application's macros"
#endif
static_assert(min(3, 7) == 3 && max(3, 7) == 7,
              "iiSharedCanvas public headers must preserve macro behavior");
