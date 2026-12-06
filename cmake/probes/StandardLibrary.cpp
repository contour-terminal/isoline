// SPDX-License-Identifier: Apache-2.0
//
// The C++ standard library the build compiles against, for the build identity
// (cmake/IsolineBuildIdentity.cmake): compiled, never run, by the build's own compiler and flags, and read
// back from the executable by its marker, ISOLINE_STANDARD_LIBRARY[<library>:<version macros>]. A probe
// detects the platform, so it tests the libraries' own macros, as no source of the engine may.

#include <version>

#define ISOLINE_TEXT_OF(value) #value
#define ISOLINE_TEXT(value)    ISOLINE_TEXT_OF(value)

#if defined(_LIBCPP_VERSION)
    #define ISOLINE_STANDARD_LIBRARY "libc++:" ISOLINE_TEXT(_LIBCPP_VERSION)
#elif defined(__GLIBCXX__)
    #define ISOLINE_STANDARD_LIBRARY "libstdc++:" ISOLINE_TEXT(_GLIBCXX_RELEASE) ":" ISOLINE_TEXT(__GLIBCXX__)
#elif defined(_MSVC_STL_VERSION)
    #define ISOLINE_STANDARD_LIBRARY \
        "msvc-stl:" ISOLINE_TEXT(_MSVC_STL_VERSION) ":" ISOLINE_TEXT(_MSVC_STL_UPDATE)
#else
    #define ISOLINE_STANDARD_LIBRARY "unknown"
#endif

/// The marker the configure reads back.
char const isolineStandardLibraryMarker[] = "ISOLINE_STANDARD_LIBRARY[" ISOLINE_STANDARD_LIBRARY "]";

int main(int argc, char**)
{
    // Read, so that no linker drops the marker.
    return isolineStandardLibraryMarker[argc % sizeof(isolineStandardLibraryMarker)];
}
