/* XZ Embedded, a decoder of .xz streams, as one source of the runtime library:
 * the launcher's patch decoder (ps2xLauncher/src/install/vcdiff.cpp) reads the
 * sections xdelta3 compresses with it. The copy is in third_party/xz-embedded
 * (0BSD, its COPYING is there; VERSION says which release), the files the
 * project's README names for use outside Linux, untouched and side by side,
 * and is reached from here by its place in the tree: its own files find each
 * other in their folder, and a user of it names that folder for xz.h
 * (CMakeLists.txt).
 *
 * Built as its xz_config.h has it: LZMA2, the checks None (what xdelta3
 * writes) and CRC32, no BCJ filters, no concatenated streams. */

#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif

#include "../../third_party/xz-embedded/xz_crc32.c"
#include "../../third_party/xz-embedded/xz_dec_lzma2.c"
#include "../../third_party/xz-embedded/xz_dec_stream.c"

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
