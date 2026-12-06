// The harness for native bodies (runtime/ps2_native.h). It knows nothing of any game:
// the bodies add themselves, and it puts each in over the generated function
// at its address when the game starts. The game gives the name its switches
// start with (<NAME> below) when it calls install():
//
//   <NAME>=off     nothing is put in
//   <NAME>=on      the bodies run
//   <NAME>=check   the bodies are checked against the originals
//   <NAME>=time    the originals run, timed like the bodies
//
// and <NAME>_SKIP, _CHECK_EVERY, _DEEP, _YIELD, _SHOWN, _RECORD (with _RECORD_ADDR,
// _RECORD_CALLS, _RECORD_EVERY, _RECORD_FROM, _RECORD_BURSTS), _IDENTITY (with
// _IDENTITY_EVERY, _IDENTITY_PLANT), _ON, _TIME_EVERY and _REPORT, each explained where
// it is read. The game's documents say what the lines printed mean.
//
// Functions that call functions. Registered functions may call one another:
// each call that is checked or recorded has its own state (a frame, by
// depth). A registered function called inside a run that is thrown away
// afterwards (a body checked, a leave tested: a dry run) runs its original
// there and is not counted; called inside a call that is checked, recorded
// or timed for real, it is checked, recorded or timed in its own right.
// The original of a call that is checked, recorded or timed is followed to
// the call's end, through the scheduler if it goes that way (follow()).

#include "runtime/ps2_native.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#include <intrin.h>
#define PS2X_NATIVE_NOINLINE __declspec(noinline)
#else
#define PS2X_NATIVE_NOINLINE __attribute__((noinline))
#endif

// ps2_runtime.cpp: whether the thread running guest code is on its way back
// to the scheduler, and saying so.
bool ps2xGuestUnwinding() noexcept;
void ps2xSetGuestUnwinding(bool unwinding) noexcept;

namespace
{
    using namespace ps2x::native;

    enum class Mode
    {
        Off,
        On,
        Check,
        Time
    };

    constexpr size_t kMostFunctions = 256u;
    constexpr uint32_t kPageBytes = 4096u;
    constexpr uint32_t kPages = PS2_RAM_SIZE / kPageBytes;
    // A dry run that has not come to its end after this many cycles is given
    // up (it leaves there): code that waits for something only time or
    // another thread brings would wait for ever in a run where time stands
    // still. About a second of the EE's time, ten thousand times the longest
    // call measured so far.
    constexpr uint64_t kDryRunLimit = 1ull << 28;
    // <NAME>_SHOWN=<n>: how many mismatches of a function are printed with
    // what differed (and recorded, where calls are); the rest are counted.
    uint32_t g_mismatchesShown = 4u;

    // Bodies add themselves before main() runs, in no order that is known:
    // the list is made at its first use.
    std::vector<Function> &registered()
    {
        static std::vector<Function> functions;
        return functions;
    }

    struct Slot
    {
        Function function{};
        PS2Runtime::RecompiledFunction original = nullptr;
        bool bodyOn = false;  // the body is used (it has one, and is not skipped)
        bool recorded = false;
        bool wholeMemory = false; // checked over all of main memory (a stand-in: it has no footprint)
        bool runsOn = false;      // in `check`, the body runs as with `on` and is not checked (<NAME>_ON)
        uint64_t calls = 0;
        uint64_t declined = 0;     // the body said no: the original ran
        uint64_t left = 0;         // the body left at a checkpoint that was due
        uint64_t checked = 0;      // calls compared, whole
        uint64_t leftChecked = 0;  // calls the original left in the middle, compared there
        uint64_t unchecked = 0;    // such calls that could not be compared
        uint64_t leaveTests = 0;   // <NAME>_YIELD: the body made to leave, the original going on
        uint64_t leaveTestsDropped = 0; // such tests that did not come to an end, and why
        uint64_t droppedNotLeft = 0;    //   the body did not leave
        uint64_t droppedBodyRest = 0;   //   the original from where the body left did not come to the end
        uint64_t droppedOriginal = 0;   //   the original made to leave did not leave, or not come to the end
        uint64_t deepChecks = 0;
        uint64_t mismatches = 0;
        uint64_t recordedCalls = 0;
        uint64_t throughScheduler = 0; // calls that ended through the scheduler (the body's, or the original's followed)
        uint64_t handedOver = 0;       // originals followed that the scheduler took over between two entries
        uint64_t bodyTicks = 0;
        uint64_t originalTicks = 0;
        uint64_t bodyTimed = 0;     // runs of the body that were timed (in `on`, one in g_timeMask + 1)
        uint64_t originalTimed = 0;
        uint64_t bodyRuns = 0;      // runs of the body, timed or not
        uint64_t originalRuns = 0;
        uint32_t burstCalls = 0;
        // Why the body declined calls: the reasons it gave, each with its count.
        static constexpr size_t kMostReasons = 12u;
        const char *reasons[kMostReasons] = {};
        uint64_t reasonCalls[kMostReasons] = {};
    };

    Mode g_mode = Mode::Off;
    std::string g_environment; // what the switches' names start with
    PS2Runtime *g_runtime = nullptr;
    Slot g_slots[kMostFunctions];
    size_t g_slotCount = 0;
    uint32_t g_checkEvery = 1u;
    // <NAME>_TIME_EVERY=<n>: in `on`, one call in n (a power of two, 16 when
    // not said) has its body or original timed; the report's time a call is
    // their mean, and its milliseconds that times all the calls. 1 times
    // every call. `check` and `time` time every call they run.
    uint64_t g_timeMask = 15u;
    uint32_t g_deepEvery = 0u;
    uint32_t g_leaveEvery = 0u;
    uint64_t g_reportTicks = 0u;
    uint64_t g_nextReportTick = 0u;
    uint64_t g_exitTick = 0u;
    bool g_finalReported = false;
    uint64_t g_startTicks = 0u;
    std::chrono::steady_clock::time_point g_startTime;
    // The dry run that is open, if one is: registered functions called in it
    // run their originals.
    EeScheduler::DryRun *g_dry = nullptr;

    uint64_t ticksNow()
    {
#if defined(_MSC_VER) || defined(__x86_64__) || defined(__i386__)
        return __rdtsc();
#else
        return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
    }

    bool completed(const R5900Context *ctx, uint32_t returnAddress, uint32_t stack)
    {
        return ctx->pc == returnAddress && get32(ctx, 29) == stack;
    }

    // ---- The machine, for a body ---------------------------------------------
    // The body's I/O registers are the runtime's own (a hash table of them):
    // where each DMA and interrupt register is kept is looked up once.
    constexpr uint32_t kIoCachedFrom = 0x10008000u;
    constexpr uint32_t kIoCachedTo = 0x1000F000u;
    uint32_t *g_ioCache[(kIoCachedTo - kIoCachedFrom) >> 4];

    struct Host
    {
        PS2Runtime *runtime = nullptr;
        Slot *slot = nullptr;
        R5900Context *ctx = nullptr;
        // A dry run: time is counted in it and not let go by, and nothing
        // outside the machine's memory and registers is told of what happens.
        // nullptr: the body runs for real.
        EeScheduler::DryRun *dry = nullptr;
        uint32_t dmaStarts = 0u;
        uint32_t codeWrites = 0u;
    };

    // A dry run open from here to the end of the scope: the scheduler counts
    // its time apart, registered functions run their originals in it, and
    // whatever it says of the thread's way back to the scheduler is forgotten
    // at its end.
    struct DryUse
    {
        EeScheduler::DryRun *was;
        bool unwinding;

        explicit DryUse(EeScheduler::DryRun &run)
            : was(EeScheduler::exchangeDryRun(&run)), unwinding(ps2xGuestUnwinding())
        {
            g_dry = &run;
        }
        ~DryUse()
        {
            EeScheduler::exchangeDryRun(was);
            g_dry = was;
            ps2xSetGuestUnwinding(unwinding);
        }
        DryUse(const DryUse &) = delete;
        DryUse &operator=(const DryUse &) = delete;
    };

    uint32_t *ioSlot(Machine &machine, uint32_t address)
    {
        PS2Memory &memory = static_cast<Host *>(machine.host)->runtime->memory();
        if (address >= kIoCachedFrom && address < kIoCachedTo && (address & 0xFu) == 0u)
        {
            uint32_t *&slot = g_ioCache[(address - kIoCachedFrom) >> 4];
            if (!slot)
                slot = &memory.m_ioRegisters[address];
            return slot;
        }
        return &memory.m_ioRegisters[address];
    }

    bool ioFind(Machine &machine, uint32_t address, uint32_t &value)
    {
        PS2Memory &memory = static_cast<Host *>(machine.host)->runtime->memory();
        const auto found = memory.m_ioRegisters.find(address);
        if (found == memory.m_ioRegisters.end())
            return false;
        value = found->second;
        return true;
    }

    bool checkpointDue(Machine &machine, uint32_t cycles)
    {
        Host &host = *static_cast<Host *>(machine.host);
        if (host.dry)
        {
            // The same count as the scheduler's for generated code in the run.
            host.dry->cycles += cycles;
            const bool due = !host.dry->atEntry && host.dry->leaveAt != 0u && host.dry->cycles >= host.dry->leaveAt;
            host.dry->dues += due ? 1u : 0u;
            return due;
        }
        return host.runtime->eeCheckpointDue(cycles);
    }

    void onDmaStarted(Machine &machine)
    {
        Host &host = *static_cast<Host *>(machine.host);
        ++host.dmaStarts;
        if (!host.dry)
            host.runtime->memory().m_dmaStartCount.fetch_add(1, std::memory_order_relaxed);
    }

    void onDmaFinished(Machine &machine, uint32_t cause)
    {
        Host &host = *static_cast<Host *>(machine.host);
        if (host.dry)
            return;
        // As a store to the channel's register ends: the handlers of
        // whatever has finished are called.
        host.runtime->memory().queueCompletedDmacCause(cause);
        host.runtime->drainCompletedDmacHandlers(machine.rdram);
    }

    void onVu0CodeWritten(Machine &machine)
    {
        Host &host = *static_cast<Host *>(machine.host);
        ++host.codeWrites;
        if (!host.dry)
            host.runtime->memory().markVU0CodeModified();
    }

    void onDmaWroteRam(Machine &machine, uint32_t offset, uint32_t bytes)
    {
        Host &host = *static_cast<Host *>(machine.host);
        if (!host.dry)
            host.runtime->memory().markModified(offset, bytes);
    }

    void onDeclined(Machine &machine, const char *why)
    {
        Slot *slot = static_cast<Host *>(machine.host)->slot;
        if (!slot)
            return;
        for (size_t index = 0; index < Slot::kMostReasons; ++index)
        {
            if (slot->reasons[index] == nullptr)
                slot->reasons[index] = why;
            if (slot->reasons[index] == why || std::strcmp(slot->reasons[index], why) == 0)
            {
                ++slot->reasonCalls[index];
                return;
            }
        }
    }

    // ---- Guest code, followed to the end of a call ------------------------------
    enum class Outcome
    {
        Returned,         // back at the caller, which goes on with it
        ThroughScheduler, // back at the caller's return address by way of the scheduler: the callers give up
        Left,             // left at a checkpoint that was due: it goes on from ctx->pc
        LeftBetween       // left at an entry by the scheduler, before its cycles: the scheduler had more to do
    };

    bool isLeft(Outcome outcome)
    {
        return outcome == Outcome::Left || outcome == Outcome::LeftBetween;
    }

    uint64_t duesSoFar(const EeScheduler::DryRun *dry)
    {
        return dry ? dry->dues : EeScheduler::checkpointsDue();
    }

    // Guest code is back at the scheduler without a checkpoint due, to be
    // entered again at pc: is the thread to be left here, before the 8 cycles
    // of that entry? For real, when the scheduler has something else to do
    // first (EeScheduler::wouldOnlyResume()): then it is handed over, and the
    // scheduler does that and enters the code again itself, as it would have.
    // In a dry run, where the original was handed over in this way at that
    // cycle (DryRun::atEntry).
    bool leaveBeforeEntry(PS2Runtime *runtime, EeScheduler::DryRun *dry)
    {
        if (dry)
        {
            if (!dry->atEntry || dry->leaveAt == 0u || dry->cycles < dry->leaveAt)
                return false;
            ++dry->dues;
            return true;
        }
        if (runtime->eeScheduler().wouldOnlyResume())
            return false;
        ps2xSetGuestUnwinding(true);
        return true;
    }

    // Guest code entered by `first` (ctx->pc where it is entered, whatever
    // was due before that let go by), and then followed as the scheduler
    // follows it, until the call that returns to `returnAddress` with the
    // stack at `stack` is back there or the thread is left. Generated code
    // comes back to the scheduler without a checkpoint due when a function
    // that calls itself returns from an inner call (the call was made a goto,
    // the return leaves the generated function), when it jumps to another
    // function by the scheduler, when a fragment of a function in the table
    // ends (entry_<addr>, which some addresses inside a function are mapped
    // to), and from then on at every return of the functions above that:
    // EeScheduler::run() then does what is pending and enters the table's
    // function at ctx->pc after 8 cycles (kGuestDispatchCycles). So does
    // this, counting the entries in `entries`, and hands the thread over
    // when something is pending (LeftBetween). `atStart`: `first` is entered
    // at a function's start, as by a call (and a host function there, which
    // never touches pc, has returned when it comes back with pc where it was,
    // as dispatchGuestBranch has it).
    Outcome follow(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, PS2Runtime::RecompiledFunction first,
                   uint32_t returnAddress, uint32_t stack, EeScheduler::DryRun *dry, uint32_t &entries,
                   bool atStart = true)
    {
        const uint64_t dues = duesSoFar(dry);
        const uint32_t entryPc = ctx->pc;
        first(rdram, ctx, runtime);
        if (atStart && duesSoFar(dry) == dues && ctx->pc == entryPc && !ps2xGuestUnwinding())
            ctx->pc = returnAddress;
        for (bool through = false;; through = true)
        {
            if (duesSoFar(dry) != dues)
                return Outcome::Left;
            if (completed(ctx, returnAddress, stack))
                return through || ps2xGuestUnwinding() ? Outcome::ThroughScheduler : Outcome::Returned;
            if (ctx->pc == 0u || !runtime->hasFunction(ctx->pc) || runtime->isStopRequested())
            {
                // The scheduler's to deal with.
                ps2xSetGuestUnwinding(true);
                return Outcome::LeftBetween;
            }
            if (leaveBeforeEntry(runtime, dry))
                return Outcome::LeftBetween;
            const PS2Runtime::RecompiledFunction next = runtime->lookupFunction(ctx->pc);
            ++entries;
            if (runtime->eeCheckpointDue(EeScheduler::kGuestDispatchCycles))
                return Outcome::Left;
            next(rdram, ctx, runtime);
        }
    }

    // An entry by the scheduler that a body stands in for (Machine::
    // reentered(), the caller entered again at ra after a call that came
    // back by the scheduler, the target of a jump by the table): true when
    // the body has to leave there, before or after its 8 cycles.
    bool scheduledEntryLeaves(Machine &machine)
    {
        Host &host = *static_cast<Host *>(machine.host);
        if (leaveBeforeEntry(host.runtime, host.dry))
            return true;
        ps2xSetGuestUnwinding(false);
        return machine.checkpoint(EeScheduler::kGuestDispatchCycles);
    }

    // Machine::call(), jump(), jumpByTable() and reentered(); `function` in
    // the place of what the table has at the address, where one is given.
    bool enterGuestWith(Machine &machine, uint32_t address, uint32_t how, PS2Runtime::RecompiledFunction function)
    {
        if (how == Machine::kReentered)
            return scheduledEntryLeaves(machine);
        Host &host = *static_cast<Host *>(machine.host);
        R5900Context *ctx = host.ctx;
        PS2Runtime *runtime = host.runtime;
        const uint32_t returnAddress = get32(ctx, 31);
        const uint32_t stack = get32(ctx, 29);
        ctx->pc = address;
        // A call and a jump by the table are dispatched: 8 cycles, and a
        // place to be left at with pc at the target.
        if (how != Machine::kJump && machine.checkpoint(EeScheduler::kGuestDispatchCycles))
            return false;
        if (how == Machine::kJumpByTable)
        {
            // The callers give up, and the scheduler enters the target.
            machine.detached = true;
            if (scheduledEntryLeaves(machine))
                return false;
        }
        if (function == nullptr)
        {
            if (!runtime->hasFunction(address))
            {
                ps2xSetGuestUnwinding(true);
                return false;
            }
            function = runtime->lookupFunction(address);
        }
        // Guest code is entered: whatever was unwinding has arrived.
        ps2xSetGuestUnwinding(false);
        uint32_t entries = 0u;
        const Outcome outcome = follow(machine.rdram, ctx, runtime, function, returnAddress, stack, host.dry, entries);
        if (isLeft(outcome))
            return false;
        // The body goes on running guest code (or returns at once, after a
        // jump, when the harness says what its callers do).
        ps2xSetGuestUnwinding(false);
        if (outcome == Outcome::ThroughScheduler)
        {
            machine.detached = true;
            // The caller's host frame is gone: the scheduler enters the
            // original again at ra, and the body goes on in its place.
            if (how == Machine::kCall && scheduledEntryLeaves(machine))
                return false;
        }
        return true;
    }

    bool enterGuest(Machine &machine, uint32_t address, uint32_t how)
    {
        return enterGuestWith(machine, address, how, nullptr);
    }

    Machine machineFor(Host &host)
    {
        PS2Memory &memory = host.runtime->memory();
        Machine machine;
        machine.rdram = memory.getRDRAM();
        machine.scratchpad = memory.getScratchpad();
        machine.vu0Data = memory.getVU0Data();
        machine.vu0Code = memory.getVU0Code();
        machine.vif0 = &memory.vif0_regs;
        machine.host = &host;
        machine.ioSlot = &ioSlot;
        machine.ioFind = &ioFind;
        machine.checkpointDue = &checkpointDue;
        machine.onDmaStarted = &onDmaStarted;
        machine.onDmaFinished = &onDmaFinished;
        machine.onVu0CodeWritten = &onVu0CodeWritten;
        machine.onDmaWroteRam = &onDmaWroteRam;
        machine.onDeclined = &onDeclined;
        machine.enterGuest = &enterGuest;
        return machine;
    }

    // ---- What a call can change, kept and put back ----------------------------
    // Everything but main memory, of which a check keeps the footprint's
    // ranges and a recording keeps all.
    struct State
    {
        alignas(16) uint8_t context[sizeof(R5900Context)];
        uint8_t scratchpad[PS2_SCRATCHPAD_SIZE];
        uint8_t vu0Data[PS2_VU0_DATA_SIZE];
        uint8_t vu0Code[PS2_VU0_CODE_SIZE];
        VIFRegisters vif0;
        std::vector<std::pair<uint32_t, uint32_t>> io; // by address
        std::vector<uint8_t> ram;                      // the footprint's ranges, one after another
        uint64_t codeGeneration = 0u;
        uint64_t dmaStarts = 0u;
    };

    // What one call that is checked or recorded keeps: one of these for each
    // such call under way, by depth, made at a depth's first use and kept.
    struct Frame
    {
        State before, body, original, bodyLeft;
        std::vector<uint8_t> all;   // main memory before the call (a deep or whole check, a recording)
        std::vector<uint8_t> spare; // main memory as one side left it (a whole check)
    };
    std::vector<std::unique_ptr<Frame>> g_frames;
    size_t g_depth = 0u;

    struct FrameUse
    {
        Frame &frame;

        FrameUse() : frame(take()) {}
        ~FrameUse() { --g_depth; }
        FrameUse(const FrameUse &) = delete;
        FrameUse &operator=(const FrameUse &) = delete;

        static Frame &take()
        {
            if (g_depth == g_frames.size())
                g_frames.push_back(std::make_unique<Frame>());
            return *g_frames[g_depth++];
        }
    };

    void keepRanges(const Ranges &ranges, Machine &machine, std::vector<uint8_t> &kept)
    {
        kept.clear();
        for (uint32_t index = 0; index < ranges.count; ++index)
        {
            const uint8_t *from = machine.at(ranges.items[index].address, ranges.items[index].bytes);
            if (from)
                kept.insert(kept.end(), from, from + ranges.items[index].bytes);
        }
    }

    void putRanges(const Ranges &ranges, Machine &machine, const std::vector<uint8_t> &kept)
    {
        size_t at = 0u;
        for (uint32_t index = 0; index < ranges.count; ++index)
        {
            uint8_t *to = machine.at(ranges.items[index].address, ranges.items[index].bytes);
            if (!to)
                continue;
            std::memcpy(to, kept.data() + at, ranges.items[index].bytes);
            at += ranges.items[index].bytes;
        }
    }

    void keep(State &state, const R5900Context *ctx, PS2Memory &memory)
    {
        std::memcpy(state.context, ctx, sizeof(R5900Context));
        std::memcpy(state.scratchpad, memory.getScratchpad(), sizeof(state.scratchpad));
        std::memcpy(state.vu0Data, memory.getVU0Data(), sizeof(state.vu0Data));
        std::memcpy(state.vu0Code, memory.getVU0Code(), sizeof(state.vu0Code));
        state.vif0 = memory.vif0_regs;
        state.io.assign(memory.m_ioRegisters.begin(), memory.m_ioRegisters.end());
        std::sort(state.io.begin(), state.io.end());
        state.codeGeneration = memory.getVU0CodeGeneration();
        state.dmaStarts = memory.dmaStartCount();
    }

    void put(const State &state, R5900Context *ctx, PS2Memory &memory)
    {
        std::memcpy(ctx, state.context, sizeof(R5900Context));
        std::memcpy(memory.getScratchpad(), state.scratchpad, sizeof(state.scratchpad));
        std::memcpy(memory.getVU0Data(), state.vu0Data, sizeof(state.vu0Data));
        std::memcpy(memory.getVU0Code(), state.vu0Code, sizeof(state.vu0Code));
        memory.vif0_regs = state.vif0;
        for (const auto &[address, value] : state.io)
            memory.m_ioRegisters[address] = value;
        if (memory.m_ioRegisters.size() != state.io.size())
        {
            // Registers made since: gone again, and with them what was
            // remembered of where registers are.
            for (auto item = memory.m_ioRegisters.begin(); item != memory.m_ioRegisters.end();)
            {
                if (std::binary_search(state.io.begin(), state.io.end(), std::make_pair(item->first, 0u),
                                       [](const auto &left, const auto &right) { return left.first < right.first; }))
                    ++item;
                else
                    item = memory.m_ioRegisters.erase(item);
            }
            std::memset(g_ioCache, 0, sizeof(g_ioCache));
        }
    }

    // ---- Saying what differs --------------------------------------------------
    std::string contextField(size_t offset)
    {
        char name[48];
        const size_t registers = offsetof(R5900Context, r);
        const size_t vectors = offsetof(R5900Context, vu0_vf);
        const size_t integers = offsetof(R5900Context, vi);
        if (offset >= registers && offset < registers + sizeof(R5900Context::r))
            std::snprintf(name, sizeof(name), "r[%zu]+%zu", (offset - registers) / 16u, (offset - registers) % 16u);
        else if (offset >= vectors && offset < vectors + sizeof(R5900Context::vu0_vf))
            std::snprintf(name, sizeof(name), "vf[%zu]+%zu", (offset - vectors) / 16u, (offset - vectors) % 16u);
        else if (offset >= integers && offset < integers + sizeof(R5900Context::vi))
            std::snprintf(name, sizeof(name), "vi[%zu]", (offset - integers) / 2u);
        else
        {
            static const struct
            {
                size_t offset;
                const char *name;
            } fields[] = {
                {offsetof(R5900Context, pc), "pc"},
                {offsetof(R5900Context, hi), "hi"},
                {offsetof(R5900Context, lo), "lo"},
                {offsetof(R5900Context, vu0_q), "vu0_q"},
                {offsetof(R5900Context, vu0_p), "vu0_p"},
                {offsetof(R5900Context, vu0_i), "vu0_i"},
                {offsetof(R5900Context, vu0_r), "vu0_r"},
                {offsetof(R5900Context, vu0_acc), "vu0_acc"},
                {offsetof(R5900Context, vu0_status), "vu0_status"},
                {offsetof(R5900Context, vu0_mac_flags), "vu0_mac_flags"},
                {offsetof(R5900Context, vu0_clip_flags), "vu0_clip_flags"},
                {offsetof(R5900Context, vu0_clip_flags2), "vu0_clip_flags2"},
                {offsetof(R5900Context, vu0_vpu_stat), "vu0_vpu_stat"},
                {offsetof(R5900Context, vu0_tpc), "vu0_tpc"},
                {offsetof(R5900Context, vu0_itop), "vu0_itop"},
                {offsetof(R5900Context, vu0_pc), "vu0_pc"},
                {offsetof(R5900Context, in_delay_slot), "in_delay_slot"},
                {offsetof(R5900Context, branch_pc), "branch_pc"},
                {offsetof(R5900Context, f), "f[]"},
            };
            const char *nearest = "?";
            size_t base = 0u;
            for (const auto &field : fields)
                if (field.offset <= offset && field.offset >= base)
                {
                    nearest = field.name;
                    base = field.offset;
                }
            std::snprintf(name, sizeof(name), "%s+%zu", nearest, offset - base);
        }
        return name;
    }

    // The first bytes that differ in two copies of something, in words.
    bool differs(const char *what, const uint8_t *body, const uint8_t *original, size_t bytes, std::string &report,
                 bool context = false, uint32_t guestBase = 0u)
    {
        if (std::memcmp(body, original, bytes) == 0)
            return false;
        uint32_t shown = 0u;
        size_t count = 0u;
        for (size_t at = 0; at + 4u <= bytes; at += 4u)
        {
            if (std::memcmp(body + at, original + at, 4u) == 0)
                continue;
            ++count;
            if (shown < 6u)
            {
                uint32_t mine, theirs;
                std::memcpy(&mine, body + at, 4u);
                std::memcpy(&theirs, original + at, 4u);
                char line[160];
                if (context)
                    std::snprintf(line, sizeof(line), "\n[native]     %s %s: body %08x original %08x", what,
                                  contextField(at).c_str(), mine, theirs);
                else
                    std::snprintf(line, sizeof(line), "\n[native]     %s +0x%zx (0x%08zx): body %08x original %08x", what, at,
                                  static_cast<size_t>(guestBase) + at, mine, theirs);
                report += line;
                ++shown;
            }
        }
        char total[96];
        std::snprintf(total, sizeof(total), "\n[native]     %s: %zu words differ", what, count);
        report += total;
        return true;
    }

    // One field among the I/O registers changes by the clock alone: GIF_STAT's
    // FQC, which PS2Memory::advanceEeTimers clears whenever it brings the
    // timers up to date. The checkpoints of a run for real make that happen
    // and those of a dry run do not: so of two outcomes of one call one may
    // have the field as it was before the call and the other have it clear,
    // and that is time's doing, not the function's (with the bodies on the
    // same checkpoints clear it as the original's do). A register that was
    // written is still a difference: each side has to hold what was there
    // before the call, with the field or without it.
    //
    // Nothing else here is the clock's. The timers' counts and modes are
    // kept apart from these registers, and every other write to them is a
    // store of the guest's or a transfer such a store started.
    constexpr uint32_t kGifStat = 0x10003020u;
    constexpr uint32_t kGifStatFqc = 0x1F000000u;

    bool theClockAlone(uint32_t address, uint32_t mine, uint32_t theirs, const State &before)
    {
        if (address != kGifStat)
            return false;
        const auto found = std::lower_bound(before.io.begin(), before.io.end(), std::make_pair(address, 0u));
        const uint32_t was = found != before.io.end() && found->first == address ? found->second : 0u;
        const uint32_t cleared = was & ~kGifStatFqc;
        return (mine == was || mine == cleared) && (theirs == was || theirs == cleared);
    }

    bool ioDiffers(const State &body, const State &original, const State &before, std::string &report)
    {
        bool any = false;
        size_t left = 0u, right = 0u;
        while (left < body.io.size() || right < original.io.size())
        {
            uint32_t address, mine = 0u, theirs = 0u;
            const bool haveLeft = left < body.io.size();
            const bool haveRight = right < original.io.size();
            if (haveLeft && (!haveRight || body.io[left].first <= original.io[right].first))
            {
                address = body.io[left].first;
                mine = body.io[left].second;
                if (haveRight && original.io[right].first == address)
                    theirs = original.io[right++].second;
                ++left;
            }
            else
            {
                address = original.io[right].first;
                theirs = original.io[right++].second;
            }
            if (mine != theirs && !theClockAlone(address, mine, theirs, before))
            {
                char line[120];
                std::snprintf(line, sizeof(line), "\n[native]     register %08x: body %08x original %08x", address, mine, theirs);
                report += line;
                any = true;
            }
        }
        return any;
    }

    // What two outcomes of one call differ in; empty when they are the same.
    // `before` is the machine as the call found it.
    std::string compare(const State &body, const State &original, const State &before, const Ranges &ranges)
    {
        std::string report;
        differs("ctx", body.context, original.context, sizeof(body.context), report, true);
        if (body.ram.size() != original.ram.size())
            report += "\n[native]     the ranges of main memory are not the same size";
        else
        {
            size_t at = 0u;
            for (uint32_t index = 0; index < ranges.count && at + ranges.items[index].bytes <= body.ram.size(); ++index)
            {
                char what[40];
                std::snprintf(what, sizeof(what), "memory %08x", ranges.items[index].address);
                differs(what, body.ram.data() + at, original.ram.data() + at, ranges.items[index].bytes, report, false,
                        ranges.items[index].address);
                at += ranges.items[index].bytes;
            }
        }
        differs("scratchpad", body.scratchpad, original.scratchpad, sizeof(body.scratchpad), report);
        differs("VU0 data", body.vu0Data, original.vu0Data, sizeof(body.vu0Data), report);
        differs("VU0 code", body.vu0Code, original.vu0Code, sizeof(body.vu0Code), report);
        differs("VIF0", reinterpret_cast<const uint8_t *>(&body.vif0), reinterpret_cast<const uint8_t *>(&original.vif0),
                sizeof(VIFRegisters), report);
        ioDiffers(body, original, before, report);
        return report;
    }

    // ---- Emulated time -------------------------------------------------------
    // The scheduler's clock, read where it is moved: on the thread that runs
    // the guest's code, as every call that comes here does.
    uint64_t cycleNow(PS2Runtime *runtime)
    {
        return runtime->eeScheduler().eeCycle();
    }

    // The original of a call, for real, followed to the call's end. A call
    // that ended through the scheduler leaves its callers on their way back
    // to it, as the original alone does.
    Outcome runWhole(Slot &slot, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t returnAddress,
                     uint32_t stack)
    {
        uint32_t entries = 0u;
        const Outcome outcome = follow(rdram, ctx, runtime, slot.original, returnAddress, stack, nullptr, entries);
        if (outcome == Outcome::ThroughScheduler)
        {
            ps2xSetGuestUnwinding(true);
            ++slot.throughScheduler;
        }
        else if (outcome == Outcome::LeftBetween)
            ++slot.handedOver;
        return outcome;
    }

    // ---- Recording -------------------------------------------------------------
    // <NAME>_RECORD=<folder>: calls of the functions that have a
    // body, and of <NAME>_RECORD_ADDR=<addr>[,<addr>...], written
    // out with the whole machine before and after the original ran, for a
    // test that runs a body without the game. Main memory goes as one image
    // (base_<n>.bin) and, for each call, the pages that differ from it; so
    // calls are taken a few frames at a time, RECORD_CALLS of each function
    // (6) every RECORD_EVERY emulated seconds (20) from RECORD_FROM on, at
    // most RECORD_BURSTS times (8). The original is followed to the call's
    // end; a call recorded inside another that is recorded is written too,
    // with its own "before".
    std::string g_recordFolder;
    uint32_t g_recordCalls = 6u;
    uint64_t g_recordEveryTicks = 20u * 60u;
    uint64_t g_recordFromTick = 0u;
    uint32_t g_recordBursts = 8u;
    uint32_t g_bursts = 0u;
    uint64_t g_nextBurstTick = 0u;
    uint64_t g_burstEndTick = 0u;
    bool g_burstOn = false;
    uint32_t g_baseIndex = 0u;
    uint32_t g_recordIndex = 0u;
    uint32_t g_recordDice = 12345u;
    std::vector<uint8_t> g_base;
    std::vector<uint8_t> g_before; // a mismatch's main memory before the call
    constexpr uint64_t kBurstTicks = 3u;
    // A record's flags: the original left in the middle; its call ended
    // through the scheduler (its callers gave up); it was left at an entry by
    // the scheduler, before its cycles, and not at a checkpoint (with the
    // first).
    constexpr uint32_t kRecordLeft = 1u;
    constexpr uint32_t kRecordThroughScheduler = 2u;
    constexpr uint32_t kRecordLeftBetween = 4u;

    uint32_t recordFlags(Outcome outcome)
    {
        switch (outcome)
        {
        case Outcome::Left:
            return kRecordLeft;
        case Outcome::LeftBetween:
            return kRecordLeft | kRecordLeftBetween;
        case Outcome::ThroughScheduler:
            return kRecordThroughScheduler;
        case Outcome::Returned:
            break;
        }
        return 0u;
    }

    void writeWord(FILE *file, uint32_t value) { std::fwrite(&value, sizeof(value), 1, file); }

    void writeState(FILE *file, const State &state)
    {
        std::fwrite(state.context, 1, sizeof(state.context), file);
        std::fwrite(state.scratchpad, 1, sizeof(state.scratchpad), file);
        std::fwrite(state.vu0Data, 1, sizeof(state.vu0Data), file);
        std::fwrite(state.vu0Code, 1, sizeof(state.vu0Code), file);
        std::fwrite(&state.vif0, 1, sizeof(state.vif0), file);
        writeWord(file, static_cast<uint32_t>(state.io.size()));
        for (const auto &[address, value] : state.io)
        {
            writeWord(file, address);
            writeWord(file, value);
        }
    }

    void writePages(FILE *file, const uint8_t *image, const uint8_t *against)
    {
        std::vector<uint32_t> pages;
        for (uint32_t page = 0; page < kPages; ++page)
            if (std::memcmp(image + page * kPageBytes, against + page * kPageBytes, kPageBytes) != 0)
                pages.push_back(page);
        writeWord(file, static_cast<uint32_t>(pages.size()));
        for (const uint32_t page : pages)
        {
            writeWord(file, page);
            std::fwrite(image + page * kPageBytes, 1, kPageBytes, file);
        }
    }

    bool writeBase(const uint8_t *image)
    {
        g_base.assign(image, image + PS2_RAM_SIZE);
        char path[512];
        std::snprintf(path, sizeof(path), "%s/base_%03u.bin", g_recordFolder.c_str(), ++g_baseIndex);
        FILE *file = std::fopen(path, "wb");
        if (!file)
        {
            std::fprintf(stderr, "[native] cannot write %s: nothing is recorded\n", path);
            g_recordFolder.clear();
            return false;
        }
        std::fwrite(image, 1, PS2_RAM_SIZE, file);
        std::fclose(file);
        return true;
    }

    // One call: main memory as it was (against the image last written) and
    // as it is, the rest of the machine before and after, the cycles the
    // original let go by, and how it ended (`flags`: kRecordLeft, the
    // original left in the middle; kRecordThroughScheduler, its call ended
    // through the scheduler).
    void writeRecord(Slot &slot, const uint8_t *ramBefore, const State &before, const uint8_t *ramAfter, const State &after,
                     uint32_t cycles, uint32_t flags, const char *kind)
    {
        char path[512];
        std::snprintf(path, sizeof(path), "%s/%08x_%s%05u.rec", g_recordFolder.c_str(), slot.function.address, kind,
                      ++g_recordIndex);
        FILE *file = std::fopen(path, "wb");
        if (!file)
            return;
        std::fwrite("NREC", 1, 4, file);
        writeWord(file, 1u);
        writeWord(file, slot.function.address);
        writeWord(file, g_baseIndex);
        writeWord(file, cycles);
        writeWord(file, flags);
        writeWord(file, static_cast<uint32_t>(sizeof(R5900Context)));
        writeWord(file, static_cast<uint32_t>(sizeof(VIFRegisters)));
        writeState(file, before);
        writeState(file, after);
        writeWord(file, static_cast<uint32_t>(after.codeGeneration - before.codeGeneration));
        writeWord(file, static_cast<uint32_t>(after.dmaStarts - before.dmaStarts));
        writePages(file, ramBefore, g_base.data());
        writePages(file, ramAfter, ramBefore);
        std::fclose(file);
        ++slot.recordedCalls;
    }

    // Is this call one to record? Bursts start by the emulated clock; in
    // one, calls are taken by chance, so that it is not always the first
    // models of a frame.
    bool recordThis(Slot &slot, PS2Runtime *runtime)
    {
        if (g_recordFolder.empty() || !slot.recorded)
            return false;
        const uint64_t tick = runtime->eeScheduler().currentVSyncTick();
        if (g_burstOn && tick > g_burstEndTick)
            g_burstOn = false;
        if (!g_burstOn)
        {
            if (g_bursts >= g_recordBursts || tick < g_recordFromTick || tick < g_nextBurstTick)
                return false;
            if (!writeBase(runtime->memory().getRDRAM()))
                return false;
            g_burstOn = true;
            ++g_bursts;
            g_burstEndTick = tick + kBurstTicks;
            g_nextBurstTick = tick + g_recordEveryTicks;
            for (size_t index = 0; index < g_slotCount; ++index)
                g_slots[index].burstCalls = 0u;
            std::fprintf(stderr, "[native] recording from emu=%.2fs (base_%03u.bin)\n", static_cast<double>(tick) / 59.94, g_baseIndex);
        }
        if (slot.burstCalls >= g_recordCalls)
            return false;
        g_recordDice = g_recordDice * 1664525u + 1013904223u;
        if (slot.burstCalls != 0u && (g_recordDice >> 24) % 3u != 0u)
            return false;
        ++slot.burstCalls;
        return true;
    }

    void recordCall(Slot &slot, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        FrameUse use;
        Frame &frame = use.frame;
        PS2Memory &memory = runtime->memory();
        const uint32_t returnAddress = get32(ctx, 31);
        const uint32_t stack = get32(ctx, 29);
        frame.all.assign(rdram, rdram + PS2_RAM_SIZE);
        keep(frame.before, ctx, memory);
        const uint64_t cycleBefore = cycleNow(runtime);
        const Outcome outcome = runWhole(slot, rdram, ctx, runtime, returnAddress, stack);
        const uint32_t cycles = static_cast<uint32_t>(cycleNow(runtime) - cycleBefore);
        keep(frame.original, ctx, memory);
        writeRecord(slot, frame.all.data(), frame.before, rdram, frame.original, cycles, recordFlags(outcome), "");
    }

    // ---- Checking --------------------------------------------------------------
    // Emulated seconds since the game started, by the vertical blanks counted.
    double emulatedSeconds()
    {
        return g_runtime ? static_cast<double>(g_runtime->eeScheduler().currentVSyncTick()) / 59.94 : 0.0;
    }

    void reportMismatch(Slot &slot, const char *when, const std::string &report)
    {
        ++slot.mismatches;
        if (slot.mismatches <= g_mismatchesShown)
            std::fprintf(stderr, "[native] %08x %s: MISMATCH%s%s, call %llu at emu=%.2fs%s\n", slot.function.address,
                         slot.function.name, *when ? " " : "", when, static_cast<unsigned long long>(slot.calls),
                         emulatedSeconds(), report.c_str());
    }

    // A mismatch that can be run again without the game: the call as a
    // recording, where a folder for them was given. Main memory before the
    // call is what it is now with the footprint's ranges as they were.
    void recordMismatch(Slot &slot, uint8_t *rdram, Machine &machine, const Ranges &ranges, const State &before,
                        const State &after, uint32_t cycles, uint32_t flags)
    {
        if (g_recordFolder.empty() || slot.mismatches > g_mismatchesShown)
            return;
        std::vector<uint8_t> now;
        keepRanges(ranges, machine, now);
        putRanges(ranges, machine, before.ram);
        g_before.assign(rdram, rdram + PS2_RAM_SIZE);
        putRanges(ranges, machine, now);
        if (!writeBase(g_before.data()))
            return;
        writeRecord(slot, g_before.data(), before, rdram, after, cycles, flags, "mismatch");
        std::fprintf(stderr, "[native]     the call is in %s/%08x_mismatch%05u.rec\n", g_recordFolder.c_str(),
                     slot.function.address, g_recordIndex);
    }

    // All of main memory outside the footprint, against a copy: where a call
    // wrote that it did not say it would.
    void strayWrites(Slot &slot, const char *who, const uint8_t *rdram, const std::vector<uint8_t> &copy, const Ranges &ranges)
    {
        if (std::memcmp(rdram, copy.data(), PS2_RAM_SIZE) == 0)
            return;
        std::string report;
        uint32_t shown = 0u;
        for (uint32_t at = 0; at < PS2_RAM_SIZE; at += 4u)
        {
            if (std::memcmp(rdram + at, copy.data() + at, 4u) == 0)
                continue;
            bool declared = false;
            for (uint32_t index = 0; index < ranges.count && !declared; ++index)
            {
                const uint32_t from = ranges.items[index].address & PS2_RAM_MASK;
                declared = !PS2Runtime::isSpecialAddress(ranges.items[index].address) && at >= from &&
                           at < from + ranges.items[index].bytes;
            }
            if (declared)
                continue;
            if (shown++ < 6u)
            {
                char line[96];
                std::snprintf(line, sizeof(line), "\n[native]     %s wrote 0x%08x, outside the footprint", who, at);
                report += line;
            }
        }
        if (shown != 0u)
            reportMismatch(slot, "in what is written", report);
    }

    const char *endedAs(Outcome outcome)
    {
        return outcome == Outcome::ThroughScheduler ? "through the scheduler" : "at its caller";
    }

    void checkCall(Slot &slot, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        FrameUse use;
        Frame &frame = use.frame;
        PS2Memory &memory = runtime->memory();
        const uint32_t returnAddress = get32(ctx, 31);
        const uint32_t stack = get32(ctx, 29);

        EeScheduler::DryRun dry;
        dry.leaveAt = kDryRunLimit;
        Host host;
        host.runtime = runtime;
        host.ctx = ctx;
        host.dry = &dry;
        Machine machine = machineFor(host);
        Ranges ranges;
        if (slot.function.footprint)
            slot.function.footprint(*ctx, machine, ranges);
        host.slot = &slot; // from here on the reasons a call is declined for are counted
        // A stand-in has no footprint: all of main memory is compared, always.
        const bool whole = slot.wholeMemory;
        const bool deep = !whole && g_deepEvery != 0u && (slot.checked + slot.declined) % g_deepEvery == 0u;

        keep(frame.before, ctx, memory);
        keepRanges(ranges, machine, frame.before.ram);
        if (deep || whole)
            frame.all.assign(rdram, rdram + PS2_RAM_SIZE);

        // The body, with time standing still. Guest code it calls runs in the
        // same dry run: its DMA starts and VU0 code writes are the memory's.
        const uint64_t startsBefore = memory.dmaStartCount();
        const uint64_t generationBefore = memory.getVU0CodeGeneration();
        bool taken;
        {
            DryUse open(dry);
            const uint64_t start = ticksNow();
            taken = slot.function.body(rdram, ctx, machine);
            slot.bodyTicks += ticksNow() - start;
            ++slot.bodyTimed;
            ++slot.bodyRuns;
        }
        if (!taken)
        {
            // It may not have touched a thing.
            keep(frame.body, ctx, memory);
            keepRanges(ranges, machine, frame.body.ram);
            const std::string report = compare(frame.body, frame.before, frame.before, ranges);
            if (!report.empty())
                reportMismatch(slot, "in a call the body declined, which it had changed", report);
            put(frame.before, ctx, memory);
            putRanges(ranges, machine, frame.before.ram);
            if (whole)
                std::memcpy(rdram, frame.all.data(), PS2_RAM_SIZE);
            ++slot.declined;
            slot.original(rdram, ctx, runtime);
            return;
        }
        // A body that did not come back to the caller and was not told to
        // leave (only the dry run's limit tells it so here).
        const bool bodyUnended = !completed(ctx, returnAddress, stack);
        const uint32_t bodyLeftAt = ctx->pc;
        keep(frame.body, ctx, memory);
        keepRanges(ranges, machine, frame.body.ram);
        const uint64_t bodyCycles = dry.cycles;
        const uint32_t bodyStarts = host.dmaStarts + static_cast<uint32_t>(memory.dmaStartCount() - startsBefore);
        const uint32_t bodyCodeWrites = host.codeWrites + static_cast<uint32_t>(memory.getVU0CodeGeneration() - generationBefore);
        const bool bodyDetached = machine.detached;
        if (whole)
        {
            ++slot.deepChecks;
            frame.spare.assign(rdram, rdram + PS2_RAM_SIZE);
            std::memcpy(rdram, frame.all.data(), PS2_RAM_SIZE);
        }
        else if (deep)
        {
            ++slot.deepChecks;
            putRanges(ranges, machine, frame.before.ram);
            strayWrites(slot, "the body", rdram, frame.all, ranges);
            // Whatever it wrote, the original starts from what was there.
            std::memcpy(rdram, frame.all.data(), PS2_RAM_SIZE);
        }
        put(frame.before, ctx, memory);
        putRanges(ranges, machine, frame.before.ram);

        // The original, for real, followed to the end of the call.
        const uint64_t cycleBefore = cycleNow(runtime);
        uint64_t start = ticksNow();
        const Outcome outcome = runWhole(slot, rdram, ctx, runtime, returnAddress, stack);
        slot.originalTicks += ticksNow() - start;
        ++slot.originalTimed;
        ++slot.originalRuns;
        const uint64_t originalCycles = cycleNow(runtime) - cycleBefore;
        // What the original left of the thread's way back to the scheduler,
        // which the runs after it must not change.
        const bool unwinding = ps2xGuestUnwinding();
        keep(frame.original, ctx, memory);
        keepRanges(ranges, machine, frame.original.ram);
        if (deep)
        {
            putRanges(ranges, machine, frame.before.ram);
            strayWrites(slot, "the original", rdram, frame.all, ranges);
            putRanges(ranges, machine, frame.original.ram);
        }

        if (isLeft(outcome))
        {
            // The original left at a checkpoint that was due, or was handed
            // over to the scheduler at an entry. The body is made to leave
            // at the same place, and has to leave the same.
            if (whole)
            {
                // Main memory as the original left it, kept; the body starts
                // again from what was there before the call.
                frame.spare.assign(rdram, rdram + PS2_RAM_SIZE);
                std::memcpy(rdram, frame.all.data(), PS2_RAM_SIZE);
            }
            put(frame.before, ctx, memory);
            putRanges(ranges, machine, frame.before.ram);
            EeScheduler::DryRun again;
            again.leaveAt = originalCycles;
            again.atEntry = outcome == Outcome::LeftBetween;
            Host second;
            second.runtime = runtime;
            second.ctx = ctx;
            second.dry = &again;
            second.slot = &slot;
            Machine leaving = machineFor(second);
            bool left;
            {
                DryUse open(again);
                left = slot.function.body(rdram, ctx, leaving) && !completed(ctx, returnAddress, stack);
            }
            keep(frame.bodyLeft, ctx, memory);
            keepRanges(ranges, leaving, frame.bodyLeft.ram);
            std::string memoryReport;
            if (whole)
            {
                differs("main memory", rdram, frame.spare.data(), PS2_RAM_SIZE, memoryReport);
                std::memcpy(rdram, frame.spare.data(), PS2_RAM_SIZE);
            }
            put(frame.original, ctx, memory);
            putRanges(ranges, leaving, frame.original.ram);
            ps2xSetGuestUnwinding(unwinding);
            if (!left || again.cycles != originalCycles)
            {
                ++slot.unchecked;
                char line[200];
                std::snprintf(line, sizeof(line), "\n[native]     the original left after %llu cycles at pc %08x; the body %s after %llu",
                              static_cast<unsigned long long>(originalCycles), ctx->pc, left ? "left" : "did not leave",
                              static_cast<unsigned long long>(again.cycles));
                reportMismatch(slot, "where the original left in the middle", line);
                return;
            }
            ++slot.leftChecked;
            const std::string report = compare(frame.bodyLeft, frame.original, frame.before, ranges) + memoryReport;
            if (!report.empty())
            {
                reportMismatch(slot, "where the original left in the middle", report);
                recordMismatch(slot, rdram, leaving, ranges, frame.before, frame.original,
                               static_cast<uint32_t>(originalCycles), recordFlags(outcome));
            }
            return;
        }

        ++slot.checked;
        std::string report = compare(frame.body, frame.original, frame.before, ranges);
        if (whole)
            differs("main memory", frame.spare.data(), rdram, PS2_RAM_SIZE, report);
        char line[200];
        if (bodyUnended)
        {
            std::snprintf(line, sizeof(line), "\n[native]     the body came back at pc %08x without being told to leave%s", bodyLeftAt,
                          bodyCycles >= kDryRunLimit ? " (it ran past the dry run's limit)" : "");
            report += line;
        }
        if (bodyCycles != originalCycles)
        {
            std::snprintf(line, sizeof(line), "\n[native]     cycles: body %llu original %llu", static_cast<unsigned long long>(bodyCycles),
                          static_cast<unsigned long long>(originalCycles));
            report += line;
        }
        if (bodyStarts != static_cast<uint32_t>(frame.original.dmaStarts - frame.before.dmaStarts) ||
            bodyCodeWrites != static_cast<uint32_t>(frame.original.codeGeneration - frame.before.codeGeneration))
        {
            std::snprintf(line, sizeof(line), "\n[native]     DMA starts: body %u original %u; VU0 code writes: body %u original %u",
                          bodyStarts, static_cast<uint32_t>(frame.original.dmaStarts - frame.before.dmaStarts), bodyCodeWrites,
                          static_cast<uint32_t>(frame.original.codeGeneration - frame.before.codeGeneration));
            report += line;
        }
        if (!bodyUnended && bodyDetached != (outcome == Outcome::ThroughScheduler))
        {
            std::snprintf(line, sizeof(line), "\n[native]     the call ended: body %s, original %s",
                          endedAs(bodyDetached ? Outcome::ThroughScheduler : Outcome::Returned), endedAs(outcome));
            report += line;
        }
        if (!report.empty())
        {
            reportMismatch(slot, "", report);
            recordMismatch(slot, rdram, machine, ranges, frame.before, frame.original, static_cast<uint32_t>(originalCycles),
                           recordFlags(outcome));
            return;
        }

        // <NAME>_YIELD: the body made to leave at one of its checkpoints, at
        // any cycle of the call, and the original followed from there as the
        // scheduler would follow it (entered again at pc, 8 cycles a time, by
        // every function it returns through), has to end as the original
        // alone did. The original made to leave at the same cycle and
        // followed the same way has to have left at the same place and to
        // come to the end in the same cycles (leaving costs those entries,
        // and how many depends on how deep the place is and on whether the
        // original went by the scheduler there anyway). All of it dry, so a
        // run with this is the run without it.
        if (g_leaveEvery == 0u || slot.checked % g_leaveEvery != 0u || originalCycles == 0u)
            return;
        static uint32_t dice = 2463534242u;
        dice = dice * 1664525u + 1013904223u;
        if (whole)
        {
            frame.spare.assign(rdram, rdram + PS2_RAM_SIZE);
            std::memcpy(rdram, frame.all.data(), PS2_RAM_SIZE);
        }
        const uint64_t leaveAt = 1u + (dice >> 4) % originalCycles;
        // One side made to leave at leaveAt and followed to the end.
        struct Way
        {
            uint32_t leftAt = 0u;
            uint64_t leftCycles = 0u;
            uint64_t cycles = 0u;
        };
        enum class WayEnd
        {
            Done,
            NotLeft,
            Unfinished
        };
        auto leaveAndFollow = [&](bool body, Way &way) -> WayEnd
        {
            put(frame.before, ctx, memory);
            putRanges(ranges, machine, frame.before.ram);
            EeScheduler::DryRun again;
            again.leaveAt = leaveAt;
            Host side;
            side.runtime = runtime;
            side.ctx = ctx;
            side.dry = &again;
            side.slot = &slot;
            Machine leaving = machineFor(side);
            DryUse open(again);
            const bool left = body ? slot.function.body(rdram, ctx, leaving) && !completed(ctx, returnAddress, stack)
                                   : !enterGuestWith(leaving, slot.function.address, Machine::kJump, slot.original);
            if (!left || again.dues == 0u)
                return WayEnd::NotLeft;
            if (!runtime->hasFunction(ctx->pc))
                return WayEnd::Unfinished;
            way.leftAt = ctx->pc;
            way.leftCycles = again.cycles;
            again.leaveAt = again.cycles + kDryRunLimit;
            const uint32_t dues = again.dues;
            uint32_t entries = 0u;
            const PS2Runtime::RecompiledFunction rest = runtime->lookupFunction(way.leftAt);
            if (runtime->eeCheckpointDue(EeScheduler::kGuestDispatchCycles) ||
                isLeft(follow(rdram, ctx, runtime, rest, returnAddress, stack, &again, entries, false)) ||
                again.dues != dues)
                return WayEnd::Unfinished;
            way.cycles = again.cycles;
            return WayEnd::Done;
        };
        // A test that comes to no end is counted, with why: a body that did
        // not leave at a cycle its call has, or a rest that the dry run's
        // limit or the scheduler stopped (the line of the report says so).
        Way bodyWay, originalWay;
        const WayEnd bodyEnd = leaveAndFollow(true, bodyWay);
        if (bodyEnd != WayEnd::Done)
        {
            ++slot.leaveTestsDropped;
            ++(bodyEnd == WayEnd::NotLeft ? slot.droppedNotLeft : slot.droppedBodyRest);
        }
        else
        {
            keep(frame.bodyLeft, ctx, memory);
            keepRanges(ranges, machine, frame.bodyLeft.ram);
            report = compare(frame.bodyLeft, frame.original, frame.before, ranges);
            if (whole)
                differs("main memory", rdram, frame.spare.data(), PS2_RAM_SIZE, report);
            if (whole)
                std::memcpy(rdram, frame.all.data(), PS2_RAM_SIZE);
            if (leaveAndFollow(false, originalWay) != WayEnd::Done)
            {
                ++slot.leaveTestsDropped;
                ++slot.droppedOriginal;
            }
            else
            {
                ++slot.leaveTests;
                if (bodyWay.leftAt != originalWay.leftAt || bodyWay.leftCycles != originalWay.leftCycles ||
                    bodyWay.cycles != originalWay.cycles)
                {
                    std::snprintf(line, sizeof(line),
                                  "\n[native]     left at pc %08x after %llu cycles, at the end after %llu; the original: at pc %08x after %llu, at the end after %llu",
                                  bodyWay.leftAt, static_cast<unsigned long long>(bodyWay.leftCycles),
                                  static_cast<unsigned long long>(bodyWay.cycles), originalWay.leftAt,
                                  static_cast<unsigned long long>(originalWay.leftCycles),
                                  static_cast<unsigned long long>(originalWay.cycles));
                    report += line;
                }
                if (!report.empty())
                {
                    std::snprintf(line, sizeof(line), "\n[native]     the body left after %llu cycles at pc %08x",
                                  static_cast<unsigned long long>(bodyWay.leftCycles), bodyWay.leftAt);
                    report += line;
                    reportMismatch(slot, "after the body left in the middle", report);
                }
            }
        }
        // Whatever came of it, the game goes on from what the original did.
        if (whole)
            std::memcpy(rdram, frame.spare.data(), PS2_RAM_SIZE);
        put(frame.original, ctx, memory);
        putRanges(ranges, machine, frame.original.ram);
        ps2xSetGuestUnwinding(unwinding);
    }

    // ---- Stand-ins ---------------------------------------------------------------
    // <NAME>_IDENTITY=<addr>[,<addr>...]: each of those functions gets a
    // stand-in for a body (in the place of its body, if it has one), which
    // runs the generated function itself
    // by the way a body runs guest code (as Machine::jump() does, with the
    // original in the place of what the table has). With <NAME>=check every
    // call is compared over all of main memory: a test of the harness on
    // functions that call functions, return through the scheduler or leave
    // in callees, which has to find nothing; with =on, a run that has to be
    // the run without it. <NAME>_IDENTITY_PLANT=register|memory|cycles|end
    // has the stand-in then change one thing (v1's lowest bit, a byte under
    // the stack, one cycle more, how the call ends), which check has to find
    // in every call. Each comparison copies and compares all of main memory
    // several times: <NAME>_IDENTITY_EVERY=<n> checks every nth call of a
    // stand-in (1), on top of _CHECK_EVERY, which the bodies keep.
    uint32_t g_standInEvery = 1u;

    enum class Plant
    {
        None,
        Register,
        Memory,
        Cycles,
        End
    };
    Plant g_plant = Plant::None;

    bool standIn(uint8_t *rdram, R5900Context *ctx, Machine &machine)
    {
        (void)rdram;
        Host &host = *static_cast<Host *>(machine.host);
        enterGuestWith(machine, host.slot->function.address, Machine::kJump, host.slot->original);
        switch (g_plant)
        {
        case Plant::Register:
            set64(ctx, 3, get64(ctx, 3) ^ 1u);
            break;
        case Plant::Memory:
            if (uint8_t *byte = machine.at(get32(ctx, 29) - 0x100u, 1u))
                *byte ^= 1u;
            break;
        case Plant::Cycles:
            machine.checkpoint(1u);
            break;
        case Plant::End:
            machine.detached = !machine.detached;
            break;
        case Plant::None:
            break;
        }
        return true;
    }

    // ---- A call ----------------------------------------------------------------
    void enter(Slot &slot, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc != slot.function.address || g_dry != nullptr)
        {
            // Not a call from its start; or one inside a run that is thrown
            // away afterwards, where the function is what its original does.
            slot.original(rdram, ctx, runtime);
            return;
        }
        ++slot.calls;
        if (recordThis(slot, runtime))
        {
            recordCall(slot, rdram, ctx, runtime);
            return;
        }
        if (slot.bodyOn && (g_mode == Mode::On || slot.runsOn))
        {
            Host host;
            host.runtime = runtime;
            host.slot = &slot;
            host.ctx = ctx;
            Machine machine = machineFor(host);
            const uint32_t returnAddress = get32(ctx, 31);
            const uint64_t start = ticksNow();
            const bool taken = slot.function.body(rdram, ctx, machine);
            slot.bodyTicks += ticksNow() - start;
            ++slot.bodyTimed;
            ++slot.bodyRuns;
            if (taken)
            {
                if (ctx->pc != returnAddress)
                    ++slot.left;
                else if (machine.detached)
                {
                    // Its callers go back to the scheduler, as the original's do.
                    ps2xSetGuestUnwinding(true);
                    ++slot.throughScheduler;
                }
                return;
            }
            ++slot.declined;
        }
        else if (slot.bodyOn && g_mode == Mode::Check && slot.calls % g_checkEvery == 0u &&
                 (!slot.wholeMemory || (slot.calls / g_checkEvery) % g_standInEvery == 0u))
        {
            checkCall(slot, rdram, ctx, runtime);
            return;
        }
        ++slot.originalRuns;
        // In `on` an original is timed as the bodies are, one call in a few.
        if (g_mode == Mode::On && (slot.calls & g_timeMask) != 0u)
        {
            slot.original(rdram, ctx, runtime);
            return;
        }
        const uint64_t start = ticksNow();
        if (g_mode == Mode::Time)
            runWhole(slot, rdram, ctx, runtime, get32(ctx, 31), get32(ctx, 29));
        else
            slot.original(rdram, ctx, runtime);
        slot.originalTicks += ticksNow() - start;
        ++slot.originalTimed;
    }

    // ---- A call to a body that runs, in `on` -------------------------------------
    // The path a proven body takes millions of times a second (48 million calls
    // in a run of the Grand Shrine), kept short: install() puts it in front of a
    // function only in `on`, with a body, and with nothing to record. The
    // machine a body sees is made once, at install(), one for each depth of
    // bodies called inside bodies through the harness (deeper ones take
    // enter()), and only its call's own fields are set at each call. The time
    // stamp counter is read for one call in g_timeMask + 1 (<NAME>_TIME_EVERY),
    // which is what the report's time a call is the mean of. Guest code runs
    // on one thread, the scheduler's, so one set of these is enough.
    struct OnFrame
    {
        Host host;
        Machine machine;
    };
    constexpr size_t kOnDepths = 8u;
    OnFrame g_onFrames[kOnDepths];
    size_t g_onDepth = 0u;

    void makeOnFrames(PS2Runtime &runtime)
    {
        for (OnFrame &frame : g_onFrames)
        {
            frame.host.runtime = &runtime;
            frame.machine = machineFor(frame.host);
        }
    }

    // A depth of bodies taken for the time of one, given back when it ends,
    // by a throw too.
    struct OnDepth
    {
        OnDepth() { ++g_onDepth; }
        ~OnDepth() { --g_onDepth; }
        OnDepth(const OnDepth &) = delete;
        OnDepth &operator=(const OnDepth &) = delete;
    };

    // The machine of a call at the depth it is made at, with the call's own
    // fields set.
    Machine &onMachine(Slot &slot, R5900Context *ctx)
    {
        OnFrame &frame = g_onFrames[g_onDepth];
        frame.host.slot = &slot;
        frame.host.ctx = ctx;
        frame.machine.detached = false;
        return frame.machine;
    }

    // What a body that ran did with its call: left it in the middle, ended it
    // through the scheduler, or declined it, and then its original runs.
    // Declining is rare in a body that has been proven, and kept out of line.
    PS2X_NATIVE_NOINLINE void declinedOn(Slot &slot, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, bool timed)
    {
        ++slot.declined;
        ++slot.originalRuns;
        if (!timed)
        {
            slot.original(rdram, ctx, runtime);
            return;
        }
        const uint64_t start = ticksNow();
        slot.original(rdram, ctx, runtime);
        slot.originalTicks += ticksNow() - start;
        ++slot.originalTimed;
    }

    inline void afterOn(Slot &slot, const Machine &machine, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                        uint32_t returnAddress, bool taken, bool timed)
    {
        ++slot.bodyRuns;
        if (!taken) [[unlikely]]
        {
            declinedOn(slot, rdram, ctx, runtime, timed);
            return;
        }
        if (ctx->pc != returnAddress)
            ++slot.left;
        else if (machine.detached) [[unlikely]]
        {
            // Its callers go back to the scheduler, as the original's do.
            ps2xSetGuestUnwinding(true);
            ++slot.throughScheduler;
        }
    }

    // The one call in g_timeMask + 1 that is timed, out of line.
    PS2X_NATIVE_NOINLINE void timedOn(Slot &slot, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        Machine &machine = onMachine(slot, ctx);
        const uint32_t returnAddress = get32(ctx, 31);
        bool taken;
        {
            const OnDepth deeper;
            const uint64_t start = ticksNow();
            taken = slot.function.body(rdram, ctx, machine);
            slot.bodyTicks += ticksNow() - start;
            ++slot.bodyTimed;
        }
        afterOn(slot, machine, rdram, ctx, runtime, returnAddress, taken, true);
    }

    void enterOn(Slot &slot, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc != slot.function.address || g_onDepth >= kOnDepths) [[unlikely]]
        {
            enter(slot, rdram, ctx, runtime);
            return;
        }
        if ((++slot.calls & g_timeMask) == 0u) [[unlikely]]
        {
            timedOn(slot, rdram, ctx, runtime);
            return;
        }
        Machine &machine = onMachine(slot, ctx);
        const uint32_t returnAddress = get32(ctx, 31);
        bool taken;
        {
            const OnDepth deeper;
            taken = slot.function.body(rdram, ctx, machine);
        }
        afterOn(slot, machine, rdram, ctx, runtime, returnAddress, taken, false);
    }

    template <size_t Index>
    void entry(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        enter(g_slots[Index], rdram, ctx, runtime);
    }

    template <size_t Index>
    void onEntry(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        enterOn(g_slots[Index], rdram, ctx, runtime);
    }

    template <size_t... Index>
    constexpr std::array<PS2Runtime::RecompiledFunction, sizeof...(Index)> entries(std::index_sequence<Index...>)
    {
        return {&entry<Index>...};
    }

    template <size_t... Index>
    constexpr std::array<PS2Runtime::RecompiledFunction, sizeof...(Index)> onEntries(std::index_sequence<Index...>)
    {
        return {&onEntry<Index>...};
    }

    constexpr auto kEntries = entries(std::make_index_sequence<kMostFunctions>{});
    constexpr auto kOnEntries = onEntries(std::make_index_sequence<kMostFunctions>{});

    // ---- What was done, in the log --------------------------------------------
    void report(const char *when)
    {
        if (g_slotCount == 0u)
            return;
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_startTime).count();
        const double nsPerTick = seconds > 0.0 ? seconds * 1e9 / static_cast<double>(ticksNow() - g_startTicks) : 0.0;
        static const char *const modes[] = {"off", "on", "check", "time"};
        std::fprintf(stderr, "[native] %s, %s=%s, emu=%.1fs\n", when, g_environment.c_str(), modes[static_cast<int>(g_mode)],
                     emulatedSeconds());
        for (size_t index = 0; index < g_slotCount; ++index)
        {
            const Slot &slot = g_slots[index];
            std::fprintf(stderr, "[native] %08x %-28s calls %llu", slot.function.address, slot.function.name,
                         static_cast<unsigned long long>(slot.calls));
            // The milliseconds are of every run: the timed ones' times
            // and as many more as were not timed (`on` times a few).
            if (slot.bodyTimed != 0u)
                std::fprintf(stderr, " | body %llu calls %.1f ms %.0f ns/call", static_cast<unsigned long long>(slot.bodyRuns),
                             static_cast<double>(slot.bodyTicks) * nsPerTick / 1e6 *
                                 (static_cast<double>(slot.bodyRuns) / static_cast<double>(slot.bodyTimed)),
                             static_cast<double>(slot.bodyTicks) * nsPerTick / static_cast<double>(slot.bodyTimed));
            else if (slot.bodyRuns != 0u)
                std::fprintf(stderr, " | body %llu calls, none timed", static_cast<unsigned long long>(slot.bodyRuns));
            if (slot.originalTimed != 0u)
                std::fprintf(stderr, " | original %llu calls %.1f ms %.0f ns/call",
                             static_cast<unsigned long long>(slot.originalRuns),
                             static_cast<double>(slot.originalTicks) * nsPerTick / 1e6 *
                                 (static_cast<double>(slot.originalRuns) / static_cast<double>(slot.originalTimed)),
                             static_cast<double>(slot.originalTicks) * nsPerTick / static_cast<double>(slot.originalTimed));
            else if (slot.originalRuns != 0u)
                std::fprintf(stderr, " | original %llu calls, none timed", static_cast<unsigned long long>(slot.originalRuns));
            if (g_mode == Mode::Check && slot.runsOn)
                std::fprintf(stderr, " | run as with on, not checked");
            else if (g_mode == Mode::Check && slot.bodyOn)
                std::fprintf(stderr, " | checked %llu, where the original left %llu (not comparable %llu), leave tests %llu (dropped %llu), deep %llu, MISMATCHES %llu",
                             static_cast<unsigned long long>(slot.checked), static_cast<unsigned long long>(slot.leftChecked),
                             static_cast<unsigned long long>(slot.unchecked), static_cast<unsigned long long>(slot.leaveTests),
                             static_cast<unsigned long long>(slot.leaveTestsDropped), static_cast<unsigned long long>(slot.deepChecks),
                             static_cast<unsigned long long>(slot.mismatches));
            if (slot.declined != 0u || slot.left != 0u)
                std::fprintf(stderr, " | declined %llu, left at a checkpoint %llu", static_cast<unsigned long long>(slot.declined),
                             static_cast<unsigned long long>(slot.left));
            if (slot.throughScheduler != 0u)
                std::fprintf(stderr, " | ended through the scheduler %llu", static_cast<unsigned long long>(slot.throughScheduler));
            if (slot.handedOver != 0u)
                std::fprintf(stderr, " | handed to the scheduler between entries %llu", static_cast<unsigned long long>(slot.handedOver));
            if (slot.recordedCalls != 0u)
                std::fprintf(stderr, " | recorded %llu", static_cast<unsigned long long>(slot.recordedCalls));
            std::fprintf(stderr, "\n");
            if (slot.leaveTestsDropped != 0u)
                std::fprintf(stderr, "[native]     leave tests dropped: the body did not leave %llu, the rest from where it left did not end %llu, the original made to leave did not leave or end %llu\n",
                             static_cast<unsigned long long>(slot.droppedNotLeft), static_cast<unsigned long long>(slot.droppedBodyRest),
                             static_cast<unsigned long long>(slot.droppedOriginal));
            for (size_t reason = 0; reason < Slot::kMostReasons && slot.reasons[reason]; ++reason)
                std::fprintf(stderr, "[native]     declined %llu: %s\n", static_cast<unsigned long long>(slot.reasonCalls[reason]),
                             slot.reasons[reason]);
        }
        std::fflush(stderr);
    }

    void reportAtExit()
    {
        if (!g_finalReported)
            report("at exit");
    }

    // A switch: the name the game gave, and what follows it.
    const char *setting(const char *rest)
    {
        return std::getenv((g_environment + rest).c_str());
    }

    uint64_t ticksOf(const char *name, double fallbackSeconds)
    {
        const char *value = name[0] == '_' ? setting(name) : std::getenv(name);
        const double seconds = value && *value ? std::atof(value) : fallbackSeconds;
        return static_cast<uint64_t>(seconds * 59.94);
    }

    uint32_t numberOf(const char *name, uint32_t fallback)
    {
        const char *value = setting(name);
        return value && *value ? static_cast<uint32_t>(std::strtoul(value, nullptr, 10)) : fallback;
    }

    std::vector<uint32_t> addressesOf(const char *name)
    {
        std::vector<uint32_t> addresses;
        for (const char *item = setting(name); item && *item;)
        {
            char *end = nullptr;
            const uint32_t address = static_cast<uint32_t>(std::strtoul(item, &end, 16));
            if (end != item)
                addresses.push_back(address);
            item = std::strchr(item, ',');
            if (item)
                ++item;
        }
        return addresses;
    }
}

void ps2x::native::add(const Function &function)
{
    registered().push_back(function);
}

void ps2x::native::install(PS2Runtime &runtime, const char *environment, const char *otherwise)
{
    g_environment = environment;
    const char *mode = setting("");
    // Not set: what the game says its bodies are to do when nobody says.
    if (mode == nullptr || *mode == 0)
        mode = otherwise;
    if (mode && std::strcmp(mode, "on") == 0)
        g_mode = Mode::On;
    else if (mode && std::strcmp(mode, "check") == 0)
        g_mode = Mode::Check;
    else if (mode && std::strcmp(mode, "time") == 0)
        g_mode = Mode::Time;
    const char *folder = setting("_RECORD");
    if (folder && *folder)
        g_recordFolder = folder;
    // Off, and nothing to record: the game is as it was generated.
    if (g_mode == Mode::Off && g_recordFolder.empty())
        return;

    g_runtime = &runtime;
    g_checkEvery = std::max(1u, numberOf("_CHECK_EVERY", 1u));
    g_deepEvery = numberOf("_DEEP", 0u);
    g_leaveEvery = numberOf("_YIELD", 0u);
    g_mismatchesShown = numberOf("_SHOWN", g_mismatchesShown);
    g_reportTicks = ticksOf("_REPORT", 0.0);
    g_nextReportTick = g_reportTicks;
    g_exitTick = ticksOf("PS2X_EXIT_AT", 0.0);
    g_recordCalls = numberOf("_RECORD_CALLS", 6u);
    g_recordEveryTicks = ticksOf("_RECORD_EVERY", 20.0);
    g_recordFromTick = ticksOf("_RECORD_FROM", 0.0);
    g_recordBursts = numberOf("_RECORD_BURSTS", 8u);
    g_standInEvery = std::max(1u, numberOf("_IDENTITY_EVERY", 1u));
    // One call in a power of two, at least as many as asked for.
    {
        const uint32_t every = std::max(1u, numberOf("_TIME_EVERY", 16u));
        uint64_t power = 1u;
        while (power < every)
            power *= 2u;
        g_timeMask = power - 1u;
    }
    if (const char *plant = setting("_IDENTITY_PLANT"))
    {
        static const struct
        {
            const char *name;
            Plant plant;
        } plants[] = {{"register", Plant::Register}, {"memory", Plant::Memory}, {"cycles", Plant::Cycles}, {"end", Plant::End}};
        for (const auto &item : plants)
            if (std::strcmp(plant, item.name) == 0)
                g_plant = item.plant;
    }

    const std::vector<uint32_t> skipped = addressesOf("_SKIP");
    // <NAME>_ON=<addr>[,<addr>...]: with `check`, these functions' bodies run
    // as they do with `on`, for real and not checked. For a body that is the
    // only way to another one: a function the original reaches past the table
    // (a jump the recompiler made a direct call), which a body reaches by
    // Machine::jump(). With the caller's body running, the callee is entered
    // through the table, and checked in its own right. The caller's body has
    // to have been proven first, by a check without this.
    const std::vector<uint32_t> runOn = addressesOf("_ON");
    std::vector<Function> functions = registered();
    // Stand-ins, and functions to record that have no body yet.
    for (const uint32_t address : addressesOf("_IDENTITY"))
    {
        // In the place of the function's body, if it has one.
        functions.erase(std::remove_if(functions.begin(), functions.end(),
                                       [address](const Function &function) { return function.address == address; }),
                        functions.end());
        Function function;
        function.address = address;
        function.name = "(stand-in)";
        function.body = &standIn;
        functions.push_back(function);
    }
    for (const uint32_t address : addressesOf("_RECORD_ADDR"))
    {
        const bool known = std::any_of(functions.begin(), functions.end(),
                                       [address](const Function &function) { return function.address == address; });
        if (!known && !g_recordFolder.empty())
        {
            Function function;
            function.address = address;
            function.name = "(recorded)";
            functions.push_back(function);
        }
    }
    std::sort(functions.begin(), functions.end(),
              [](const Function &left, const Function &right) { return left.address < right.address; });

    for (const Function &function : functions)
    {
        if (g_slotCount == kMostFunctions)
        {
            std::fprintf(stderr, "[native] more than %zu functions: %08x and the rest are left as generated\n", kMostFunctions,
                         function.address);
            break;
        }
        if (g_slotCount != 0u && g_slots[g_slotCount - 1u].function.address == function.address)
        {
            std::fprintf(stderr, "[native] %08x has two bodies: %s is left out\n", function.address, function.name);
            continue;
        }
        Slot &slot = g_slots[g_slotCount];
        // The function at that address gives way to the harness; what was
        // there is kept, to run instead of the body or beside it.
        const PS2Runtime::RecompiledFunction original =
            runtime.hasFunction(function.address) ? runtime.lookupFunction(function.address) : nullptr;
        if (!original)
        {
            std::fprintf(stderr, "[native] %08x %s: the game has no function there\n", function.address, function.name);
            continue;
        }
        slot.function = function;
        slot.original = original;
        slot.bodyOn = function.body != nullptr && (g_mode == Mode::On || g_mode == Mode::Check) &&
                      std::find(skipped.begin(), skipped.end(), function.address) == skipped.end();
        slot.recorded = !g_recordFolder.empty();
        slot.wholeMemory = function.body == &standIn;
        slot.runsOn = slot.bodyOn && g_mode == Mode::Check &&
                      std::find(runOn.begin(), runOn.end(), function.address) != runOn.end();
        // A body that runs, with nothing to record, takes the short path.
        const bool lean = slot.bodyOn && g_mode == Mode::On && !slot.recorded;
        runtime.registerFunction(function.address, (lean ? kOnEntries : kEntries)[g_slotCount]);
        ++g_slotCount;
    }
    makeOnFrames(runtime);

    g_startTicks = ticksNow();
    g_startTime = std::chrono::steady_clock::now();
    std::atexit(&reportAtExit);
    static const char *const modes[] = {"off", "on", "check", "time"};
    std::fprintf(stderr, "[native] %s=%s: %zu functions%s%s", g_environment.c_str(), modes[static_cast<int>(g_mode)], g_slotCount,
                 g_recordFolder.empty() ? "" : ", recording to ", g_recordFolder.c_str());
    if (g_mode == Mode::On)
        std::fprintf(stderr, ", one call in %llu timed", static_cast<unsigned long long>(g_timeMask + 1u));
    std::fprintf(stderr, "\n");
}

void ps2x::native::frame(int64_t tick)
{
    if (g_slotCount == 0u)
        return;
    const uint64_t now = static_cast<uint64_t>(tick);
    if (g_reportTicks != 0u && now >= g_nextReportTick)
    {
        report("so far");
        while (g_nextReportTick <= now)
            g_nextReportTick += g_reportTicks;
    }
    // A test run ends without the program's own exit (PS2X_EXIT_AT): what
    // was done is said half a second before.
    if (g_exitTick != 0u && !g_finalReported && now + 30u >= g_exitTick)
    {
        g_finalReported = true;
        report("at the end of the run");
    }
}
