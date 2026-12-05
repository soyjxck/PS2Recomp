#ifndef PS2_CRASH_REPORT_H
#define PS2_CRASH_REPORT_H

// What a program that dies leaves in its log.
//
// A program that ends on an access violation, an illegal instruction, a
// stack overflow, a corrupted heap, an exception nothing caught or abort()
// says nothing by itself, and a bug report then has nothing to go by. With
// the report installed it writes, where its errors go (the log a windowed
// program keeps, else the terminal), lines that all begin with "[crash]":
// what happened and at which address, the thread, the stack as
// module+offset, and whatever the program has to add (addCrashNote: the
// runtime adds where the emulated CPU was). It then ends with the exit code
// it would have had.
//
//   [crash] access violation (0xC0000005) writing address 0x0000000000000000, at 0x00007ff6c0aa2b3c on thread 1234
//   [crash] at game.exe+0x1a2b3c, thread "GameThread"
//   [crash] game.exe: time stamp 0x67512345, size 0x1c94000
//   [crash] stack:
//   [crash]    0  game.exe+0x1a2b3c
//   [crash]    1  game.exe+0x1a2a00
//   [crash]    2  KERNEL32.DLL+0x2dda7
//   [crash] guest pc=0x001a2b3c ra=0x001a2a00 sp=0x01fffe00 (the emulated CPU, on the game thread)
//   [crash] names, where the system has them (...):
//   [crash]    2  BaseThreadInitThunk+0x17
//   [crash] end of the report: the program ends with code 0xC0000005
//
// module+offset is the part to rely on: a release has no symbols, and the
// offset is resolved against the symbols or the map of the same build (the
// time stamp and size are the program file's, to tell which build that is).
// Frame 0 is the instruction itself; the frames after it are return
// addresses, the instruction after each call; "..." ends a stack that goes
// on. Of a stack overflow the outermost frames are written too, further
// down, since what began it is there. A name is added where the system can
// give one: right with the build's symbols beside the program, and
// otherwise the nearest function a library exports, which is a guess.
//
// Windows: an unhandled exception filter, a vectored handler for the one
// exception the system keeps from that filter (a corrupted heap), the abort
// signal, std::terminate and the C runtime's invalid-argument check. The
// report is written without the heap, a line at a time, straight to the
// handle; a fault in one of its steps leaves that step out, and a report
// that has not ended in ten seconds is cut short. Windows' own handling of
// the crash (error reporting, a just-in-time debugger's question) is not
// started. An end by fast fail other than abort()'s goes past every handler
// and leaves no report.
// macOS and Linux: handlers for SIGSEGV, SIGBUS, SIGILL, SIGFPE and SIGABRT,
// which write the same kind of lines with backtrace() and raise the signal
// again with its default action. A stack overflow leaves no report there
// (the handler has no stack to run on).
// Elsewhere there is no report.
//
// PS2X_CRASH_REPORT=0 leaves the program as the system made it, for a
// debugger that is to be asked in when it crashes. (One that is attached
// already is asked first in any case: on Windows the report stands down
// under it.)

#include <cstddef>

namespace ps2x
{
    // Installs the report, once for the process: call it first thing.
    // False where there is none (PS2X_CRASH_REPORT=0, or a platform without).
    bool installCrashReport();

    // A line of the report that only the program can write. `note` is called
    // while the report is written, on the thread that crashed or on the
    // report's own, with a buffer to put one line in, without its "[crash] "
    // and without a line end; leaving it empty writes nothing. It must not
    // take a lock or allocate. Up to eight notes, each written once.
    using CrashNote = void (*)(char *text, size_t size);
    void addCrashNote(CrashNote note);

    // Crashes on purpose, to see the report: `kind` is "null" (a write
    // through a null pointer, also for anything else), "terminate" (an
    // exception that nothing may catch), "overflow" (a function that calls
    // itself without end) or "abort". PS2X_CRASH_TEST=<emulated seconds>[:kind]
    // has the runtime's game thread call it at that time.
    [[noreturn]] void crashForTest(const char *kind);
}

#endif
