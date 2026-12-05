/* rcheevos, the part of it that checks rules against memory, as one source of
 * the runtime library: runtime/ps2_achievements.h is built on it, and
 * ps2_achievements.cpp is the one file that calls it. The copy is in
 * third_party/rcheevos (MIT, its LICENSE is there; VERSION says which
 * revision), untouched, and is reached from here by its place in the tree, so
 * that the library needs no other include folder than rcheevos' own two
 * (CMakeLists.txt names them for this file alone).
 *
 * Only src/runtime and src/util are in the copy, and only they are compiled:
 * no network, no hashing of discs, no client. */

/* No mutexes: one thread checks the rules. */
#define RC_NO_THREADS 1
/* Older revisions took Lua for rules written in it; this one has none, and the
 * word is kept for a copy that does. */
#define RC_DISABLE_LUA 1
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS 1
#endif

#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif

#include "../../third_party/rcheevos/src/runtime/rc_alloc.c"
#include "../../third_party/rcheevos/src/runtime/rc_condition.c"
#include "../../third_party/rcheevos/src/runtime/rc_condset.c"
#include "../../third_party/rcheevos/src/runtime/rc_consoleinfo.c"
#include "../../third_party/rcheevos/src/runtime/rc_format.c"
#include "../../third_party/rcheevos/src/runtime/rc_lboard.c"
#include "../../third_party/rcheevos/src/runtime/rc_memref.c"
#include "../../third_party/rcheevos/src/runtime/rc_operand.c"
#include "../../third_party/rcheevos/src/runtime/rc_richpresence.c"
#include "../../third_party/rcheevos/src/runtime/rc_runtime.c"
#include "../../third_party/rcheevos/src/runtime/rc_runtime_progress.c"
#include "../../third_party/rcheevos/src/runtime/rc_trigger.c"
#include "../../third_party/rcheevos/src/runtime/rc_typed_value.c"
#include "../../third_party/rcheevos/src/runtime/rc_validate.c"
#include "../../third_party/rcheevos/src/runtime/rc_value.c"
#include "../../third_party/rcheevos/src/util/md5.c"
#include "../../third_party/rcheevos/src/util/rc_compat.c"
#include "../../third_party/rcheevos/src/util/rc_util.c"
#include "../../third_party/rcheevos/src/util/rc_version.c"

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
