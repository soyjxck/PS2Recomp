// What a program that dies leaves in its log: see ps2_crash_report.h.
#include "ps2_crash_report.h"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <stdexcept>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#define PS2X_CRASH_WINDOWS 1
#elif (defined(__APPLE__) || defined(__linux__)) && !defined(__ANDROID__)
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#if defined(__linux__)
#include <ucontext.h>
#endif
#if defined(__APPLE__) || defined(__GLIBC__)
#include <execinfo.h>
#define PS2X_CRASH_BACKTRACE 1
#endif
#define PS2X_CRASH_POSIX 1
#endif

namespace
{
    constexpr int kMaxNotes = 8;
    std::atomic<ps2x::CrashNote> g_notes[kMaxNotes];
    std::atomic<int> g_nextNote{0};

    // Set by the first crash: there is one report, whoever else arrives.
    [[maybe_unused]] std::atomic<bool> g_claimed{false};

    // Where the errors of the program go: the log, or the terminal.
    void writeOut(const char *text, size_t size);

    // The report is put together a line at a time in a buffer of its own and
    // each line is written with one call, straight to the handle: no heap,
    // and no stream of the C runtime, whose lock the program may have died
    // holding. Only the thread that writes the report uses these.
    char g_line[768];
    size_t g_lineSize = 0;

    void put(const char *text)
    {
        if (g_lineSize == 0)
        {
            std::memcpy(g_line, "[crash] ", 8);
            g_lineSize = 8;
        }
        for (; *text != '\0' && g_lineSize < sizeof(g_line) - 2; ++text)
            g_line[g_lineSize++] = static_cast<unsigned char>(*text) < 0x20 ? ' ' : *text;
    }

    void putDigits(uint64_t value, int digits, const char *alphabet)
    {
        char text[19] = "0x";
        int length = 0;
        for (uint64_t rest = value; rest != 0; rest >>= 4)
            ++length;
        if (length < digits)
            length = digits;
        for (int i = 0; i < length; ++i)
            text[2 + i] = alphabet[(value >> (4 * (length - 1 - i))) & 0xFu];
        text[2 + length] = '\0';
        put(text);
    }

    // An address or an offset, and a code as the system's documents write them.
    [[maybe_unused]] void putHex(uint64_t value, int digits = 1)
    {
        putDigits(value, digits, "0123456789abcdef");
    }

    [[maybe_unused]] void putCode(uint32_t code)
    {
        putDigits(code, 8, "0123456789ABCDEF");
    }

    void putNumber(uint64_t value)
    {
        char text[21];
        int at = 20;
        text[at] = '\0';
        do
        {
            text[--at] = static_cast<char>('0' + value % 10u);
            value /= 10u;
        } while (value != 0);
        put(text + at);
    }

    [[maybe_unused]] void putFrameNumber(uint64_t frame)
    {
        put(frame < 10 ? "   " : "  ");
        putNumber(frame);
        put("  ");
    }

    void endLine()
    {
        if (g_lineSize == 0)
            return;
#if defined(_WIN32)
        g_line[g_lineSize++] = '\r'; // as the C runtime ends the lines of a text stream
#endif
        g_line[g_lineSize++] = '\n';
        writeOut(g_line, g_lineSize);
        g_lineSize = 0;
    }

    // What the program has to add. The count moves on before a note is
    // called, so that one that faults is not called again.
    [[maybe_unused]] void writeNotes()
    {
        static char text[512];
        for (;;)
        {
            const int index = g_nextNote.fetch_add(1);
            if (index >= kMaxNotes)
                return;
            const ps2x::CrashNote note = g_notes[index].load();
            if (note == nullptr)
                return;
            text[0] = '\0';
            note(text, sizeof(text));
            text[sizeof(text) - 1] = '\0';
            if (text[0] != '\0')
            {
                put(text);
                endLine();
            }
        }
    }

    // An end that is no fault of the processor's, in words: `how` it came
    // (std::terminate, abort()) and, when an exception is in flight, what it
    // says.
    [[maybe_unused]] void describeEnd(char *text, size_t size, const char *how)
    {
        try
        {
            if (const std::exception_ptr thrown = std::current_exception())
                std::rethrow_exception(thrown);
            std::snprintf(text, size, "%s", how);
        }
        catch (const std::exception &e)
        {
            std::snprintf(text, size, "an exception nothing caught: %s (%s)", e.what(), how);
        }
        catch (...)
        {
            std::snprintf(text, size, "an exception nothing caught, of no standard type (%s)", how);
        }
    }

    // ---- crashForTest ----

#if defined(_MSC_VER)
#define PS2X_CRASH_NOINLINE __declspec(noinline)
#else
#define PS2X_CRASH_NOINLINE __attribute__((noinline))
#endif

    // Through pointers the compiler cannot see through: it must not make
    // something else of code that has no defined meaning.
    volatile int *volatile g_nowhere = nullptr;
    volatile int g_depth = 0;

    PS2X_CRASH_NOINLINE void writeNowhere()
    {
        *g_nowhere = 1;
    }

    PS2X_CRASH_NOINLINE int callSelf(int depth)
    {
        volatile char room[512];
        room[0] = static_cast<char>(depth);
        g_depth = depth;
        if (g_depth < 0) // never: the compiler is not to see that
            return 0;
        return callSelf(depth + 1) + room[0];
    }

    PS2X_CRASH_NOINLINE void throwTest()
    {
        throw std::runtime_error("PS2X_CRASH_TEST");
    }

    PS2X_CRASH_NOINLINE void throwWhereNothingCatches() noexcept
    {
        throwTest();
    }
}

#if defined(PS2X_CRASH_WINDOWS)
namespace
{
    constexpr DWORD kCppException = 0xE06D7363u; // what a throw raises
    constexpr DWORD kHeapCorruption = 0xC0000374u;
    // What abort() ends a program with on Windows 8 and later: the code of
    // the fast fail it finishes on (STATUS_STACK_BUFFER_OVERRUN, whatever
    // the name says).
    constexpr DWORD kAbortExitCode = 0xC0000409u;
    constexpr int kExceptionFrames = 32;
    // An end that came through abort() or std::terminate starts its stack in
    // the handler: the first frames are the way there.
    constexpr int kEndFrames = 48;
    // Of a stack overflow, the frames written from the far end of the stack,
    // and how long the walk to there may take.
    constexpr int kOutermostFrames = 8;
    constexpr ULONGLONG kDeepWalkMs = 3000;
    constexpr DWORD kPatienceMs = 10000;
    // The stack the report wants on the thread that writes it (the system's
    // symbol library is the deep part).
    constexpr uintptr_t kStackWanted = 192u * 1024u;

    struct Module
    {
        uintptr_t base = 0;
        char name[64] = "?";
    };

    // What the report is about, filled in by the thread that crashed.
    struct Crash
    {
        bool isException = false;
        EXCEPTION_RECORD record{};
        const char *what = ""; // an end that is not an exception
        CONTEXT context{};     // where the thread was: the stack is walked from here
        DWORD thread = 0;
        DWORD exitCode = 0;
    };
    Crash g_crash;

    // The program itself, noted when the report is installed.
    Module g_program;
    uint32_t g_programTimeStamp = 0;
    uint32_t g_programSize = 0;
    wchar_t g_programFolder[MAX_PATH];

    Module g_modules[24]; // those of the frames so far
    int g_moduleCount = 0;
    uintptr_t g_frames[kEndFrames]; // the frames written, and which of the stack each is
    uint64_t g_frameNumbers[kEndFrames];
    int g_frameCount = 0;

    // The report is written by the thread that crashed, where the locks it
    // died holding can be taken again, unless it has no stack left to do it
    // on: then by a thread that waits for nothing else. That thread also
    // sees that a report the crashed thread writes comes to an end.
    HANDLE g_helper = nullptr;
    HANDLE g_wake = nullptr;
    std::atomic<bool> g_helperWrites{false};
    std::atomic<DWORD> g_reporter{0};

    LPTOP_LEVEL_EXCEPTION_FILTER g_previousFilter = nullptr;
    // The thread a C++ exception left with nothing to catch it, and where it
    // was thrown: the C runtime ends such a thread through std::terminate,
    // whose handler has only its own stack to show.
    std::atomic<DWORD> g_thrownBy{0};
    CONTEXT g_thrownAt{};

    // NtQueryInformationThread, for a thread's name (below).
    using QueryThread = LONG(NTAPI *)(HANDLE, int, void *, ULONG, ULONG *);
    QueryThread g_queryThread = nullptr;

#if defined(_M_X64)
#define PS2X_CRASH_PC(context) ((context).Rip)
#define PS2X_CRASH_SP(context) ((context).Rsp)
#elif defined(_M_ARM64)
#define PS2X_CRASH_PC(context) ((context).Pc)
#define PS2X_CRASH_SP(context) ((context).Sp)
#endif

    void writeOut(const char *text, size_t size)
    {
        const HANDLE log = GetStdHandle(STD_ERROR_HANDLE);
        if (log == nullptr || log == INVALID_HANDLE_VALUE)
            return;
        DWORD written = 0;
        WriteFile(log, text, static_cast<DWORD>(size), &written, nullptr);
    }

    [[noreturn]] void endProcess()
    {
        TerminateProcess(GetCurrentProcess(), g_crash.exitCode);
        for (;;)
            Sleep(INFINITE);
    }

    const char *exceptionName(DWORD code)
    {
        switch (code)
        {
        case EXCEPTION_ACCESS_VIOLATION:
            return "access violation";
        case EXCEPTION_IN_PAGE_ERROR:
            return "page of memory that could not be brought in";
        case EXCEPTION_STACK_OVERFLOW:
            return "stack overflow";
        case EXCEPTION_ILLEGAL_INSTRUCTION:
            return "illegal instruction";
        case EXCEPTION_PRIV_INSTRUCTION:
            return "privileged instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
            return "integer division by zero";
        case EXCEPTION_INT_OVERFLOW:
            return "integer overflow";
        case EXCEPTION_FLT_DENORMAL_OPERAND:
        case EXCEPTION_FLT_DIVIDE_BY_ZERO:
        case EXCEPTION_FLT_INEXACT_RESULT:
        case EXCEPTION_FLT_INVALID_OPERATION:
        case EXCEPTION_FLT_OVERFLOW:
        case EXCEPTION_FLT_STACK_CHECK:
        case EXCEPTION_FLT_UNDERFLOW:
            return "floating-point exception";
        case EXCEPTION_DATATYPE_MISALIGNMENT:
            return "misaligned access";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
            return "array bounds exceeded";
        case EXCEPTION_BREAKPOINT:
            return "breakpoint";
        case EXCEPTION_NONCONTINUABLE_EXCEPTION:
            return "exception that could not be continued from";
        case kHeapCorruption:
            return "heap corruption";
        case kCppException:
            return "C++ exception nothing caught";
        case 0xC06D007Eu:
            return "library that could not be loaded when first called";
        case 0xC06D007Fu:
            return "function missing from a library loaded when first called";
        default:
            return "exception";
        }
    }

    // The name the runtime gave a thread (ThreadNaming.h, SetThreadDescription).
    // Asked of the system directly, into a buffer of ours:
    // GetThreadDescription hands out a copy from the heap.
    void threadName(DWORD id, char *name, size_t size)
    {
        name[0] = '\0';
        if (g_queryThread == nullptr)
            return;
        const HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
        if (thread == nullptr)
            return;
        struct
        {
            USHORT length, capacity; // in bytes: a UNICODE_STRING, and its text after it
            wchar_t *text;
            wchar_t room[64];
        } described{};
        constexpr int kThreadNameInformation = 38;
        if (g_queryThread(thread, kThreadNameInformation, &described, sizeof(described), nullptr) >= 0 &&
            described.text != nullptr)
        {
            size_t out = 0;
            for (size_t i = 0; i < described.length / sizeof(wchar_t) && out + 1 < size; ++i)
                name[out++] = described.text[i] >= 0x20 && described.text[i] < 0x7F ? static_cast<char>(described.text[i]) : '?';
            name[out] = '\0';
        }
        CloseHandle(thread);
    }

    // The file name of the module loaded at `base`, without its folders.
    void moduleName(uintptr_t base, char *name, size_t size)
    {
        static wchar_t path[MAX_PATH];
        const DWORD length = GetModuleFileNameW(reinterpret_cast<HMODULE>(base), path, MAX_PATH);
        DWORD start = 0;
        for (DWORD i = 0; i < length; ++i)
            if (path[i] == L'\\' || path[i] == L'/')
                start = i + 1;
        if (start >= length)
            return;
        size_t out = 0;
        for (DWORD i = start; i < length && out + 1 < size; ++i)
            name[out++] = path[i] >= 0x20 && path[i] < 0x7F ? static_cast<char>(path[i]) : '?';
        name[out] = '\0';
    }

    const Module *moduleAt(uintptr_t address)
    {
        PVOID found = nullptr;
        if (RtlPcToFileHeader(reinterpret_cast<PVOID>(address), &found) == nullptr || found == nullptr)
            return nullptr;
        const uintptr_t base = reinterpret_cast<uintptr_t>(found);
        if (base == g_program.base)
            return &g_program;
        for (int i = 0; i < g_moduleCount; ++i)
            if (g_modules[i].base == base)
                return &g_modules[i];
        constexpr int kModules = static_cast<int>(sizeof(g_modules) / sizeof(g_modules[0]));
        Module &module = g_modules[g_moduleCount < kModules ? g_moduleCount++ : kModules - 1];
        module.base = base;
        module.name[0] = '?';
        module.name[1] = '\0';
        moduleName(base, module.name, sizeof(module.name));
        return &module;
    }

    // An address as the module it is in and the offset from where that is
    // loaded: what a map or the symbols of the same build resolve.
    void putPlace(uintptr_t address)
    {
        if (const Module *module = moduleAt(address))
        {
            put(module->name);
            put("+");
            putHex(address - module->base);
        }
        else
        {
            putHex(address, 16);
            put(" (in no module)");
        }
    }

#if defined(PS2X_CRASH_PC)
    // One frame up, with the function tables of the images (RtlVirtualUnwind)
    // and not the symbol library's StackWalk64, which takes locks and the
    // heap. Code with no entry in a table is a leaf, or no code at all (a
    // call through a null pointer): its caller's address is on top of the
    // stack, in the link register on ARM. The unwinder reads the stack it is
    // told of, so a stack pointer that points nowhere faults in it: the walk
    // ends there.
    bool unwindOne(CONTEXT *context, bool first)
    {
#if defined(_MSC_VER)
        __try
        {
#endif
            DWORD64 base = 0;
            if (const PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(PS2X_CRASH_PC(*context), &base, nullptr))
            {
                PVOID handlerData = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, PS2X_CRASH_PC(*context), entry, context, &handlerData,
                                 &establisher, nullptr);
                return true;
            }
#if defined(_M_X64)
            (void)first;
            DWORD64 caller = 0;
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(context->Rsp), &caller, sizeof(caller),
                                   &got) ||
                got != sizeof(caller))
                return false;
            context->Rip = caller;
            context->Rsp += sizeof(caller);
            return true;
#else
            if (!first)
                return false;
            context->Pc = context->Lr;
            return true;
#endif
#if defined(_MSC_VER)
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
#endif
    }
#endif

    void writeHeader()
    {
        if (g_crash.isException)
        {
            const EXCEPTION_RECORD &record = g_crash.record;
            put(exceptionName(record.ExceptionCode));
            put(" (");
            putCode(record.ExceptionCode);
            put(")");
            if ((record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || record.ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
                record.NumberParameters >= 2)
            {
                const ULONG_PTR access = record.ExceptionInformation[0];
                put(access == 0 ? " reading address " : access == 1 ? " writing address " : " executing address ");
                putHex(record.ExceptionInformation[1], 16);
            }
            put(", at ");
            putHex(reinterpret_cast<uintptr_t>(record.ExceptionAddress), 16);
            put(" on thread ");
        }
        else
        {
            put(g_crash.what);
            put(", thread ");
        }
        putNumber(g_crash.thread);
        endLine();
    }

    void writeWhere()
    {
        static char name[64];
        threadName(g_crash.thread, name, sizeof(name));
        if (g_crash.isException)
        {
            put("at ");
            putPlace(reinterpret_cast<uintptr_t>(g_crash.record.ExceptionAddress));
        }
        if (name[0] != '\0')
        {
            put(g_crash.isException ? ", thread \"" : "thread \"");
            put(name);
            put("\"");
        }
        endLine();
        // Which build the offsets are of.
        put(g_program.name);
        put(": time stamp ");
        putHex(g_programTimeStamp, 8);
        put(", size ");
        putHex(g_programSize);
        endLine();
    }

#if defined(PS2X_CRASH_PC)
    // The walk of the stack: where it has got to, how many frames that is,
    // and whether there are more than were written.
    CONTEXT g_walk{};
    uint64_t g_walked = 0;
    bool g_walkGoesOn = false;

    // From the frame at `address`, the one g_walk is at, to the one above
    // it; false when there is none.
    bool frameAbove(uintptr_t address)
    {
        const uintptr_t stack = static_cast<uintptr_t>(PS2X_CRASH_SP(g_walk));
        // An address in no module after the first is the stack read wrongly:
        // nothing above it would be right.
        if (g_walked > 1 && moduleAt(address) == nullptr)
            return false;
        if (!unwindOne(&g_walk, g_walked == 1) || PS2X_CRASH_PC(g_walk) == 0)
            return false;
        // The stack only unwinds upward.
        return static_cast<uintptr_t>(PS2X_CRASH_SP(g_walk)) >= stack;
    }

    void writeFrame(uint64_t number, uintptr_t address)
    {
        if (g_frameCount < kEndFrames)
        {
            g_frames[g_frameCount] = address;
            g_frameNumbers[g_frameCount] = number;
            ++g_frameCount;
        }
        putFrameNumber(number);
        putPlace(address);
        endLine();
    }
#endif

    // Each frame is written as it is found: a walk that ends badly leaves
    // the frames before it in the log.
    void writeStack()
    {
        put("stack:");
        endLine();
#if defined(PS2X_CRASH_PC)
        g_walk = g_crash.context;
        const uint64_t limit = g_crash.isException ? kExceptionFrames : kEndFrames;
        for (;;)
        {
            const uintptr_t address = static_cast<uintptr_t>(PS2X_CRASH_PC(g_walk));
            writeFrame(g_walked, address);
            ++g_walked;
            if (!frameAbove(address))
                return;
            if (g_walked >= limit)
                break;
        }
        g_walkGoesOn = true;
        put("  ...");
        endLine();
#else
        if (g_crash.isException)
        {
            putFrameNumber(0);
            putPlace(reinterpret_cast<uintptr_t>(g_crash.record.ExceptionAddress));
            endLine();
        }
#endif
    }

    // A stack overflow is the same few functions all the way down, and what
    // began it is at the other end: the walk goes on to there, for as long
    // as it is given, and the last frames it reached are written.
    void writeOutermost()
    {
#if defined(PS2X_CRASH_PC)
        if (!g_walkGoesOn || !g_crash.isException || g_crash.record.ExceptionCode != EXCEPTION_STACK_OVERFLOW)
            return;
        static uintptr_t last[kOutermostFrames];
        const uint64_t written = g_walked;
        const ULONGLONG began = GetTickCount64();
        bool ended = false;
        for (;;)
        {
            const uintptr_t address = static_cast<uintptr_t>(PS2X_CRASH_PC(g_walk));
            last[g_walked % kOutermostFrames] = address;
            ++g_walked;
            if (!frameAbove(address))
            {
                ended = true;
                break;
            }
            if ((g_walked & 0x3FFu) == 0 && GetTickCount64() - began > kDeepWalkMs)
                break;
        }
        put(ended ? "the outermost frames of the stack:" : "the stack goes on further than was walked; the last frames reached:");
        endLine();
        for (uint64_t frame = g_walked - written > kOutermostFrames ? g_walked - kOutermostFrames : written; frame < g_walked; ++frame)
            writeFrame(frame, last[frame % kOutermostFrames]);
#endif
    }

    // Names for the frames, from the system's symbol library, loaded only
    // now. It finds the symbols of a build that has them beside it, and
    // otherwise knows the functions a library exports. It uses the heap and
    // locks of its own, which is why it comes last: everything above is in
    // the log by then.
    void writeNames()
    {
        const HMODULE library = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (library == nullptr)
            return;
        const auto setOptions = reinterpret_cast<DWORD(WINAPI *)(DWORD)>(GetProcAddress(library, "SymSetOptions"));
        const auto initialize =
            reinterpret_cast<BOOL(WINAPI *)(HANDLE, PCWSTR, BOOL)>(GetProcAddress(library, "SymInitializeW"));
        const auto fromAddress = reinterpret_cast<BOOL(WINAPI *)(HANDLE, DWORD64, PDWORD64, PSYMBOL_INFO)>(
            GetProcAddress(library, "SymFromAddr"));
        if (setOptions == nullptr || initialize == nullptr || fromAddress == nullptr)
            return;
        setOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
        // Symbols are looked for beside the program and nowhere else: not on
        // a symbol server a developer's environment may name.
        if (!initialize(GetCurrentProcess(), g_programFolder, TRUE))
            return;
        static union
        {
            SYMBOL_INFO symbol;
            char room[sizeof(SYMBOL_INFO) + 256];
        } found;
        bool headed = false;
        for (int frame = 0; frame < g_frameCount; ++frame)
        {
            // A return address is the instruction after the call, which may
            // be the next function's first: the call itself is asked for.
            const uintptr_t back = g_frameNumbers[frame] > 0 ? 1u : 0u;
            std::memset(&found, 0, sizeof(found));
            found.symbol.SizeOfStruct = sizeof(SYMBOL_INFO);
            found.symbol.MaxNameLen = 255;
            DWORD64 offset = 0;
            if (!fromAddress(GetCurrentProcess(), g_frames[frame] - back, &offset, &found.symbol) ||
                found.symbol.Name[0] == '\0' || offset >= 0x10000u)
                continue;
            if (!headed)
            {
                put("names, where the system has them (without the build's symbols, the nearest function a library exports):");
                endLine();
                headed = true;
            }
            putFrameNumber(g_frameNumbers[frame]);
            put(found.symbol.Name);
            put("+");
            putHex(offset + back);
            endLine();
        }
    }

    enum Step : int
    {
        kFlush,
        kHeader,
        kWhere,
        kStack,
        kNotes,
        kOutermost,
        kNames,
        kEnd,
        kSteps
    };

    void writeStep(int step)
    {
        switch (step)
        {
        case kFlush:
            // What the program printed before it died comes first. On the
            // thread that crashed only: another would wait for a lock on
            // the stream that the crashed one may hold.
            if (!g_helperWrites.load())
                std::fflush(stdout);
            break;
        case kHeader:
            writeHeader();
            break;
        case kWhere:
            writeWhere();
            break;
        case kStack:
            writeStack();
            break;
        case kNotes:
            writeNotes();
            break;
        case kOutermost:
            writeOutermost();
            break;
        case kNames:
            writeNames();
            break;
        case kEnd:
            if (g_helperWrites.load())
                std::fflush(stdout);
            put("end of the report: the program ends with code ");
            putCode(g_crash.exitCode);
            endLine();
            break;
        }
    }

    // The report, most needed first. A fault in one of its steps (a note
    // that reads what is no longer there, a heap the symbol library cannot
    // use) leaves that step out, and not the ones after it.
    void writeReport()
    {
        for (int step = 0; step < kSteps; ++step)
        {
            g_lineSize = 0;
#if defined(_MSC_VER)
            __try
            {
                writeStep(step);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                g_lineSize = 0;
                put("(a step of the report failed, ");
                putCode(GetExceptionCode());
                put(": left out)");
                endLine();
            }
#else
            writeStep(step);
#endif
        }
    }

    const char kCutShort[] = "[crash] (the report did not come to its end: cut short)\r\n";

    // Arrived when there is a report already.
    [[noreturn]] void arriveAgain()
    {
        if (GetCurrentThreadId() == g_reporter.load())
        {
            // A fault of the report's own that nothing above caught: no more
            // of it.
            writeOut(kCutShort, sizeof(kCutShort) - 1);
            endProcess();
        }
        // Another thread, crashing as well: it waits for the report to end
        // the program, and ends it if that does not happen.
        Sleep(kPatienceMs);
        endProcess();
    }

    bool stackHasRoom()
    {
        MEMORY_BASIC_INFORMATION region;
        if (VirtualQuery(&region, &region, sizeof(region)) != sizeof(region))
            return true;
        return reinterpret_cast<uintptr_t>(&region) - reinterpret_cast<uintptr_t>(region.AllocationBase) > kStackWanted;
    }

    // g_crash is filled in: the report, and the end.
    [[noreturn]] void reportAndEnd(bool littleStack)
    {
        const bool helper = g_helper != nullptr && WaitForSingleObject(g_helper, 0) == WAIT_TIMEOUT;
        if (helper && littleStack)
        {
            g_helperWrites.store(true);
            SetEvent(g_wake);
            Sleep(kPatienceMs);
            writeOut(kCutShort, sizeof(kCutShort) - 1);
            endProcess();
        }
        g_reporter.store(GetCurrentThreadId());
        if (helper)
            SetEvent(g_wake);
        writeReport();
        endProcess();
    }

    DWORD WINAPI helperThread(LPVOID)
    {
        if (const HMODULE kernel = GetModuleHandleW(L"kernel32.dll"))
        {
            using Describe = HRESULT(WINAPI *)(HANDLE, PCWSTR);
            if (const auto describe = reinterpret_cast<Describe>(GetProcAddress(kernel, "SetThreadDescription")))
                describe(GetCurrentThread(), L"CrashReport");
        }
        WaitForSingleObject(g_wake, INFINITE);
        if (g_helperWrites.load())
        {
            g_reporter.store(GetCurrentThreadId());
            writeReport();
            endProcess();
        }
        // The crashed thread is writing the report. One that has not ended
        // by now is stuck: a lock that will not be let go of.
        Sleep(kPatienceMs);
        writeOut(kCutShort, sizeof(kCutShort) - 1);
        endProcess();
    }

    LONG WINAPI onUnhandledException(EXCEPTION_POINTERS *pointers)
    {
        const DWORD code = pointers->ExceptionRecord->ExceptionCode;
        if (code == kCppException && !g_claimed.load())
        {
            // The C runtime's filter, the one before ours, ends the program
            // through std::terminate, where what the exception says can be
            // asked: it gets it, with a note of where the throw was.
            DWORD nobody = 0;
            if (g_thrownBy.compare_exchange_strong(nobody, GetCurrentThreadId()))
                g_thrownAt = *pointers->ContextRecord;
            if (g_previousFilter != nullptr)
            {
                const LONG answer = g_previousFilter(pointers);
                if (answer != EXCEPTION_CONTINUE_SEARCH)
                    return answer;
            }
        }
        if (g_claimed.exchange(true))
            arriveAgain();
        g_crash.isException = true;
        g_crash.record = *pointers->ExceptionRecord;
        g_crash.context = *pointers->ContextRecord;
        g_crash.thread = GetCurrentThreadId();
        g_crash.exitCode = code;
        reportAndEnd(code == EXCEPTION_STACK_OVERFLOW || !stackHasRoom());
    }

    // The heap, when it finds its own data overwritten, raises an exception
    // that the system keeps from the filter above: it ends the program
    // itself, and nothing is said. A vectored handler is asked first, of
    // every exception raised, the ones that are caught too: this one answers
    // to that code alone, and not when the report itself met it (a step of
    // the report is left out for it, as for any other fault).
    //
    // A debugger that is attached is asked instead, as it is without the
    // report: the system does not call the filter above under one, and this
    // handler and the ones below stand down the same way.
    LONG WINAPI onFirstChance(EXCEPTION_POINTERS *pointers)
    {
        if (pointers->ExceptionRecord->ExceptionCode != kHeapCorruption || IsDebuggerPresent() ||
            (g_claimed.load() && GetCurrentThreadId() == g_reporter.load()))
            return EXCEPTION_CONTINUE_SEARCH;
        return onUnhandledException(pointers);
    }

    // An end that raises no exception the filter sees.
    [[noreturn]] void endedBy(const char *how)
    {
        if (g_claimed.exchange(true))
            arriveAgain();
        static char what[384];
        describeEnd(what, sizeof(what), how);
        g_crash.isException = false;
        g_crash.what = what;
        g_crash.thread = GetCurrentThreadId();
        g_crash.exitCode = kAbortExitCode;
        if (g_thrownBy.load() == g_crash.thread)
            g_crash.context = g_thrownAt;
        else
            RtlCaptureContext(&g_crash.context);
        reportAndEnd(!stackHasRoom());
    }

    void onAbort(int)
    {
        if (!IsDebuggerPresent())
            endedBy("abort()");
    }

    void onTerminate()
    {
        if (!IsDebuggerPresent())
            endedBy("std::terminate");
        // Back to std::terminate, which goes on to abort().
    }

#if defined(_MSC_VER)
    void onInvalidParameter(const wchar_t *, const wchar_t *, const wchar_t *, unsigned, uintptr_t)
    {
        if (IsDebuggerPresent())
            RaiseFailFastException(nullptr, nullptr, 0); // as the C runtime ends it when nobody asked to be told
        endedBy("an invalid argument to a function of the C runtime");
    }
#endif

    bool install()
    {
        // The program: its name, where it is loaded, and what tells one
        // build of it from another.
        const HMODULE program = GetModuleHandleW(nullptr);
        g_program.base = reinterpret_cast<uintptr_t>(program);
        moduleName(g_program.base, g_program.name, sizeof(g_program.name));
        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(program);
        const auto *headers = reinterpret_cast<const IMAGE_NT_HEADERS *>(reinterpret_cast<const char *>(program) + dos->e_lfanew);
        g_programTimeStamp = headers->FileHeader.TimeDateStamp;
        g_programSize = headers->OptionalHeader.SizeOfImage;
        DWORD length = GetModuleFileNameW(nullptr, g_programFolder, MAX_PATH);
        while (length > 0 && g_programFolder[length - 1] != L'\\' && g_programFolder[length - 1] != L'/')
            --length;
        g_programFolder[length > 0 ? length - 1 : 0] = L'\0';

        if (const HMODULE system = GetModuleHandleW(L"ntdll.dll"))
            g_queryThread = reinterpret_cast<QueryThread>(GetProcAddress(system, "NtQueryInformationThread"));

        g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (g_wake != nullptr)
            g_helper = CreateThread(nullptr, 0, helperThread, nullptr, 0, nullptr);

        g_previousFilter = SetUnhandledExceptionFilter(onUnhandledException);
        AddVectoredExceptionHandler(0, onFirstChance);
        // abort() is everyone's; std::terminate's handler is each thread's
        // own with this C runtime, so this is the calling thread's, and the
        // others get to abort() by themselves.
        std::signal(SIGABRT, onAbort);
        std::set_terminate(onTerminate);
#if defined(_MSC_VER)
        // An argument the C runtime refuses ends the program at once, past
        // every handler, unless someone has asked to be told.
        if (_get_invalid_parameter_handler() == nullptr)
            _set_invalid_parameter_handler(onInvalidParameter);
#endif
        return true;
    }
}
#elif defined(PS2X_CRASH_POSIX)
namespace
{
    void writeOut(const char *text, size_t size)
    {
        while (size > 0)
        {
            const ssize_t wrote = ::write(STDERR_FILENO, text, size);
            if (wrote <= 0)
                return;
            text += wrote;
            size -= static_cast<size_t>(wrote);
        }
    }

    const char *signalName(int number)
    {
        switch (number)
        {
        case SIGSEGV:
            return "SIGSEGV (invalid memory access)";
        case SIGBUS:
            return "SIGBUS (bus error)";
        case SIGILL:
            return "SIGILL (illegal instruction)";
        case SIGFPE:
            return "SIGFPE (arithmetic exception)";
        case SIGABRT:
            return "SIGABRT (abort())";
        default:
            return "signal";
        }
    }

    // The instruction the thread was at, from what the system hands a
    // handler; 0 where this file does not know the layout.
    uintptr_t instructionOf(void *context)
    {
        if (context == nullptr)
            return 0;
        const ucontext_t *state = static_cast<const ucontext_t *>(context);
#if defined(__linux__) && defined(__x86_64__)
        return static_cast<uintptr_t>(state->uc_mcontext.gregs[REG_RIP]);
#elif defined(__linux__) && defined(__aarch64__)
        return static_cast<uintptr_t>(state->uc_mcontext.pc);
#elif defined(__APPLE__) && defined(__x86_64__)
        return static_cast<uintptr_t>(state->uc_mcontext->__ss.__rip);
#elif defined(__APPLE__) && defined(__aarch64__)
        return static_cast<uintptr_t>(__darwin_arm_thread_state64_get_pc(state->uc_mcontext->__ss));
#else
        (void)state;
        return 0;
#endif
    }

    // An address as the module it is in and the offset from where that is
    // loaded, and the nearest name the dynamic linker knows.
    void putPlace(uintptr_t address)
    {
        Dl_info info;
        if (dladdr(reinterpret_cast<void *>(address), &info) != 0 && info.dli_fname != nullptr)
        {
            const char *name = info.dli_fname;
            for (const char *c = info.dli_fname; *c != '\0'; ++c)
                if (*c == '/')
                    name = c + 1;
            put(name);
            put("+");
            putHex(address - reinterpret_cast<uintptr_t>(info.dli_fbase));
            if (info.dli_sname != nullptr)
            {
                put("  ");
                put(info.dli_sname);
                put("+");
                putHex(address - reinterpret_cast<uintptr_t>(info.dli_saddr));
            }
        }
        else
        {
            putHex(address, 16);
            put(" (in no module)");
        }
    }

    // Installed for one use (SA_RESETHAND): a fault inside it has the
    // signal's default action, which ends the program.
    void onSignal(int number, siginfo_t *info, void *context)
    {
        if (g_claimed.exchange(true))
        {
            // Another signal while the report is written, its own fault or
            // another thread's: the default action for it too.
            ::signal(number, SIG_DFL);
            ::raise(number);
            return;
        }
        g_lineSize = 0;
        put(signalName(number));
        if (info != nullptr && (number == SIGSEGV || number == SIGBUS))
        {
            put(" at address ");
            putHex(reinterpret_cast<uintptr_t>(info->si_addr), 16);
        }
#if defined(__APPLE__) || defined(__GLIBC__)
        static char thread[64];
        if (pthread_getname_np(pthread_self(), thread, sizeof(thread)) == 0 && thread[0] != '\0')
        {
            put(", thread \"");
            put(thread);
            put("\"");
        }
#endif
        endLine();
        if (const uintptr_t instruction = instructionOf(context))
        {
            put("at ");
            putPlace(instruction);
            endLine();
        }
#if defined(PS2X_CRASH_BACKTRACE)
        static void *frames[48];
        const int count = backtrace(frames, 48);
        put("stack (it begins in the report itself):");
        endLine();
        for (int frame = 0; frame < count; ++frame)
        {
            putFrameNumber(frame);
            putPlace(reinterpret_cast<uintptr_t>(frames[frame]));
            endLine();
        }
#endif
        writeNotes();
        put("end of the report");
        endLine();
        // Raised again, the signal has its default action when this returns.
        ::raise(number);
    }

    void onTerminate()
    {
        // What the exception says, then abort(), whose signal writes the rest.
        static char what[384];
        describeEnd(what, sizeof(what), "std::terminate");
        g_lineSize = 0;
        put(what);
        endLine();
        std::abort();
    }

    bool install()
    {
#if defined(PS2X_CRASH_BACKTRACE)
        // The first call loads the unwinder, with the heap: not in a handler.
        void *warm[1];
        backtrace(warm, 1);
#endif
        struct sigaction action;
        std::memset(&action, 0, sizeof(action));
        action.sa_sigaction = onSignal;
        action.sa_flags = SA_SIGINFO | SA_RESETHAND;
        sigemptyset(&action.sa_mask);
        for (const int number : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
            sigaction(number, &action, nullptr);
        std::set_terminate(onTerminate);
        return true;
    }
}
#else
namespace
{
    void writeOut(const char *text, size_t size)
    {
        std::fwrite(text, 1, size, stderr);
    }

    bool install()
    {
        return false;
    }
}
#endif

namespace ps2x
{
    bool installCrashReport()
    {
        static std::atomic<int> state{0}; // 1 installed, 2 not to be
        if (const int known = state.load())
            return known == 1;
        const char *wanted = std::getenv("PS2X_CRASH_REPORT");
        const bool installed = !(wanted != nullptr && wanted[0] == '0') && install();
        state.store(installed ? 1 : 2);
        return installed;
    }

    void addCrashNote(CrashNote note)
    {
        if (note == nullptr)
            return;
        for (std::atomic<CrashNote> &slot : g_notes)
        {
            CrashNote empty = nullptr;
            if (slot.load() == note || slot.compare_exchange_strong(empty, note) || empty == note)
                return;
        }
    }

    void crashForTest(const char *kind)
    {
        const char *what = kind != nullptr ? kind : "";
        g_lineSize = 0;
        put("PS2X_CRASH_TEST: crashing on purpose (");
        put(what[0] != '\0' ? what : "null");
        put(")");
        endLine();
        if (std::strcmp(what, "terminate") == 0)
            throwWhereNothingCatches();
        else if (std::strcmp(what, "overflow") == 0)
            g_depth = callSelf(0);
        else if (std::strcmp(what, "abort") == 0)
            std::abort();
        writeNowhere();
        std::abort(); // not reached
    }
}
