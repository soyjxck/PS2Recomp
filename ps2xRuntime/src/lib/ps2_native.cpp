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
// _RECORD_CALLS, _RECORD_EVERY, _RECORD_FROM, _RECORD_BURSTS) and _REPORT,
// each explained where it is read. The game's documents say what the lines
// printed mean.

#include "runtime/ps2_native.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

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
        uint64_t calls = 0;
        uint64_t declined = 0;     // the body said no: the original ran
        uint64_t left = 0;         // the body left at a checkpoint that was due
        uint64_t checked = 0;      // calls compared, whole
        uint64_t leftChecked = 0;  // calls the original left in the middle, compared there
        uint64_t unchecked = 0;    // such calls that could not be compared
        uint64_t leaveTests = 0;   // <NAME>_YIELD: the body made to leave, the original going on
        uint64_t deepChecks = 0;
        uint64_t mismatches = 0;
        uint64_t recordedCalls = 0;
        uint64_t bodyTicks = 0;
        uint64_t originalTicks = 0;
        uint64_t bodyTimed = 0;
        uint64_t originalTimed = 0;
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
    uint32_t g_deepEvery = 0u;
    uint32_t g_leaveEvery = 0u;
    uint64_t g_reportTicks = 0u;
    uint64_t g_nextReportTick = 0u;
    uint64_t g_exitTick = 0u;
    bool g_finalReported = false;
    uint64_t g_startTicks = 0u;
    std::chrono::steady_clock::time_point g_startTime;

    uint64_t ticksNow()
    {
#if defined(_MSC_VER) || defined(__x86_64__) || defined(__i386__)
        return __rdtsc();
#else
        return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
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
        // A dry run: time is counted and not let go by, nothing outside the
        // machine's memory and registers is told of what happens.
        bool dry = false;
        uint32_t cycles = 0u;
        uint32_t leaveAt = 0u; // dry: the checkpoint at which the body has to leave, in cycles gone by; 0 none
        uint32_t dmaStarts = 0u;
        uint32_t codeWrites = 0u;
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
        host.cycles += cycles;
        if (host.dry)
            return host.leaveAt != 0u && host.cycles >= host.leaveAt;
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
    // and those of a dry run do not, and the original's second run of
    // <NAME>_YIELD makes it happen once more: so of two outcomes of one call
    // one may have the field as it was before the call and the other have it
    // clear, and that is time's doing, not the function's (with the bodies on
    // the same checkpoints clear it as the original's do). A register that
    // was written is still a difference: each side has to hold what was
    // there before the call, with the field or without it.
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
    // The scheduler's clock is its own; what it publishes for the debugger is
    // the one way to read it.
    uint64_t cycleNow(PS2Runtime *runtime)
    {
        EeScheduler &scheduler = runtime->eeScheduler();
        scheduler.publishSnapshot();
        return scheduler.snapshot().eeCycle;
    }

    // ---- Recording -------------------------------------------------------------
    // <NAME>_RECORD=<folder>: calls of the functions that have a
    // body, and of <NAME>_RECORD_ADDR=<addr>[,<addr>...], written
    // out with the whole machine before and after the original ran, for a
    // test that runs a body without the game. Main memory goes as one image
    // (base_<n>.bin) and, for each call, the pages that differ from it; so
    // calls are taken a few frames at a time, RECORD_CALLS of each function
    // (6) every RECORD_EVERY emulated seconds (20) from RECORD_FROM on, at
    // most RECORD_BURSTS times (8).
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
    std::vector<uint8_t> g_before;
    constexpr uint64_t kBurstTicks = 3u;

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
    // original let go by, and whether it left in the middle.
    void writeRecord(Slot &slot, const uint8_t *ramBefore, const State &before, const uint8_t *ramAfter, const State &after,
                     uint32_t cycles, bool leftInTheMiddle, const char *kind)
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
        writeWord(file, leftInTheMiddle ? 1u : 0u);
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

    bool completed(const R5900Context *ctx, uint32_t returnAddress, uint32_t stack)
    {
        return ctx->pc == returnAddress && get32(ctx, 29) == stack;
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
        static State before, after;
        PS2Memory &memory = runtime->memory();
        const uint32_t returnAddress = get32(ctx, 31);
        const uint32_t stack = get32(ctx, 29);
        g_before.assign(rdram, rdram + PS2_RAM_SIZE);
        keep(before, ctx, memory);
        const uint64_t cycleBefore = cycleNow(runtime);
        slot.original(rdram, ctx, runtime);
        const uint32_t cycles = static_cast<uint32_t>(cycleNow(runtime) - cycleBefore);
        keep(after, ctx, memory);
        writeRecord(slot, g_before.data(), before, rdram, after, cycles, !completed(ctx, returnAddress, stack), "");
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
                        const State &after, uint32_t cycles, bool leftInTheMiddle)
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
        writeRecord(slot, g_before.data(), before, rdram, after, cycles, leftInTheMiddle, "mismatch");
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

    void checkCall(Slot &slot, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static State before, body, original, bodyLeft;
        static std::vector<uint8_t> all;
        PS2Memory &memory = runtime->memory();
        const uint32_t returnAddress = get32(ctx, 31);
        const uint32_t stack = get32(ctx, 29);

        Host host;
        host.runtime = runtime;
        host.dry = true;
        Machine machine = machineFor(host);
        Ranges ranges;
        if (slot.function.footprint)
            slot.function.footprint(*ctx, machine, ranges);
        host.slot = &slot; // from here on the reasons a call is declined for are counted
        const bool deep = g_deepEvery != 0u && (slot.checked + slot.declined) % g_deepEvery == 0u;

        keep(before, ctx, memory);
        keepRanges(ranges, machine, before.ram);
        if (deep)
            all.assign(rdram, rdram + PS2_RAM_SIZE);

        // The body, with time standing still.
        uint64_t start = ticksNow();
        const bool taken = slot.function.body(rdram, ctx, machine);
        slot.bodyTicks += ticksNow() - start;
        ++slot.bodyTimed;
        if (!taken)
        {
            // It may not have touched a thing.
            keep(body, ctx, memory);
            keepRanges(ranges, machine, body.ram);
            const std::string report = compare(body, before, before, ranges);
            if (!report.empty())
                reportMismatch(slot, "in a call the body declined, which it had changed", report);
            put(before, ctx, memory);
            putRanges(ranges, machine, before.ram);
            ++slot.declined;
            slot.original(rdram, ctx, runtime);
            return;
        }
        keep(body, ctx, memory);
        keepRanges(ranges, machine, body.ram);
        const uint32_t bodyCycles = host.cycles;
        const uint32_t bodyStarts = host.dmaStarts;
        const uint32_t bodyCodeWrites = host.codeWrites;
        if (deep)
        {
            ++slot.deepChecks;
            putRanges(ranges, machine, before.ram);
            strayWrites(slot, "the body", rdram, all, ranges);
            // Whatever it wrote, the original starts from what was there.
            std::memcpy(rdram, all.data(), PS2_RAM_SIZE);
        }
        put(before, ctx, memory);
        putRanges(ranges, machine, before.ram);

        // The original, for real.
        const uint64_t cycleBefore = cycleNow(runtime);
        start = ticksNow();
        slot.original(rdram, ctx, runtime);
        slot.originalTicks += ticksNow() - start;
        ++slot.originalTimed;
        const uint32_t originalCycles = static_cast<uint32_t>(cycleNow(runtime) - cycleBefore);
        keep(original, ctx, memory);
        keepRanges(ranges, machine, original.ram);
        if (deep)
        {
            putRanges(ranges, machine, before.ram);
            strayWrites(slot, "the original", rdram, all, ranges);
            putRanges(ranges, machine, original.ram);
        }

        if (!completed(ctx, returnAddress, stack))
        {
            // The original left at a checkpoint that was due. The body is
            // made to leave at the same one, and has to leave the same.
            put(before, ctx, memory);
            putRanges(ranges, machine, before.ram);
            Host again;
            again.runtime = runtime;
            again.dry = true;
            again.leaveAt = originalCycles;
            Machine second = machineFor(again);
            const bool left = slot.function.body(rdram, ctx, second) && !completed(ctx, returnAddress, stack);
            keep(bodyLeft, ctx, memory);
            keepRanges(ranges, second, bodyLeft.ram);
            put(original, ctx, memory);
            putRanges(ranges, second, original.ram);
            if (!left || again.cycles != originalCycles)
            {
                ++slot.unchecked;
                char line[160];
                std::snprintf(line, sizeof(line), "\n[native]     the original left after %u cycles at pc %08x; the body %s after %u",
                              originalCycles, ctx->pc, left ? "left" : "did not leave", again.cycles);
                reportMismatch(slot, "where the original left in the middle", line);
                return;
            }
            ++slot.leftChecked;
            const std::string report = compare(bodyLeft, original, before, ranges);
            if (!report.empty())
            {
                reportMismatch(slot, "where the original left in the middle", report);
                recordMismatch(slot, rdram, second, ranges, before, original, originalCycles, true);
            }
            return;
        }

        ++slot.checked;
        std::string report = compare(body, original, before, ranges);
        char line[160];
        if (bodyCycles != originalCycles)
        {
            std::snprintf(line, sizeof(line), "\n[native]     cycles: body %u original %u", bodyCycles, originalCycles);
            report += line;
        }
        if (bodyStarts != static_cast<uint32_t>(original.dmaStarts - before.dmaStarts) ||
            bodyCodeWrites != static_cast<uint32_t>(original.codeGeneration - before.codeGeneration))
        {
            std::snprintf(line, sizeof(line), "\n[native]     DMA starts: body %u original %u; VU0 code writes: body %u original %u",
                          bodyStarts, static_cast<uint32_t>(original.dmaStarts - before.dmaStarts), bodyCodeWrites,
                          static_cast<uint32_t>(original.codeGeneration - before.codeGeneration));
            report += line;
        }
        if (!report.empty())
        {
            reportMismatch(slot, "", report);
            recordMismatch(slot, rdram, machine, ranges, before, original, originalCycles, false);
            return;
        }

        // <NAME>_YIELD: the body made to leave at one of its
        // checkpoints and the original going on from there has to end as the
        // original alone did. The original's second run lets its cycles go
        // by a second time, so a run with this is not the run without it.
        if (g_leaveEvery == 0u || slot.checked % g_leaveEvery != 0u || originalCycles < 32u)
            return;
        static uint32_t dice = 2463534242u;
        dice = dice * 1664525u + 1013904223u;
        put(before, ctx, memory);
        putRanges(ranges, machine, before.ram);
        Host again;
        again.runtime = runtime;
        again.dry = true;
        again.leaveAt = 32u * (1u + (dice >> 8) % (originalCycles / 32u));
        Machine second = machineFor(again);
        const bool left = slot.function.body(rdram, ctx, second) && !completed(ctx, returnAddress, stack);
        if (left)
        {
            const uint32_t leftAt = ctx->pc;
            const uint64_t cycleMid = cycleNow(runtime);
            // The table has the original at every address inside it.
            const PS2Runtime::RecompiledFunction rest = runtime->hasFunction(leftAt) ? runtime->lookupFunction(leftAt) : nullptr;
            if (rest)
                rest(rdram, ctx, runtime);
            const uint32_t restCycles = static_cast<uint32_t>(cycleNow(runtime) - cycleMid);
            if (rest && completed(ctx, returnAddress, stack))
            {
                ++slot.leaveTests;
                keep(bodyLeft, ctx, memory);
                keepRanges(ranges, second, bodyLeft.ram);
                report = compare(bodyLeft, original, before, ranges);
                if (again.cycles + restCycles != originalCycles)
                {
                    std::snprintf(line, sizeof(line), "\n[native]     cycles: body %u and the rest %u, original %u", again.cycles,
                                  restCycles, originalCycles);
                    report += line;
                }
                if (!report.empty())
                {
                    std::snprintf(line, sizeof(line), "\n[native]     the body left after %u cycles at pc %08x", again.cycles, leftAt);
                    report += line;
                    reportMismatch(slot, "after the body left in the middle", report);
                }
            }
        }
        // Whatever came of it, the game goes on from what the original did.
        put(original, ctx, memory);
        putRanges(ranges, machine, original.ram);
    }

    // ---- A call ----------------------------------------------------------------
    void enter(Slot &slot, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc != slot.function.address)
        {
            slot.original(rdram, ctx, runtime);
            return;
        }
        ++slot.calls;
        if (recordThis(slot, runtime))
        {
            recordCall(slot, rdram, ctx, runtime);
            return;
        }
        if (slot.bodyOn && g_mode == Mode::On)
        {
            Host host;
            host.runtime = runtime;
            host.slot = &slot;
            Machine machine = machineFor(host);
            const uint32_t returnAddress = get32(ctx, 31);
            const uint64_t start = ticksNow();
            const bool taken = slot.function.body(rdram, ctx, machine);
            slot.bodyTicks += ticksNow() - start;
            ++slot.bodyTimed;
            if (taken)
            {
                if (ctx->pc != returnAddress)
                    ++slot.left;
                return;
            }
            ++slot.declined;
        }
        else if (slot.bodyOn && g_mode == Mode::Check && slot.calls % g_checkEvery == 0u)
        {
            checkCall(slot, rdram, ctx, runtime);
            return;
        }
        const uint64_t start = ticksNow();
        slot.original(rdram, ctx, runtime);
        slot.originalTicks += ticksNow() - start;
        ++slot.originalTimed;
    }

    template <size_t Index>
    void entry(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        enter(g_slots[Index], rdram, ctx, runtime);
    }

    template <size_t... Index>
    constexpr std::array<PS2Runtime::RecompiledFunction, sizeof...(Index)> entries(std::index_sequence<Index...>)
    {
        return {&entry<Index>...};
    }

    constexpr auto kEntries = entries(std::make_index_sequence<kMostFunctions>{});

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
            if (slot.bodyTimed != 0u)
                std::fprintf(stderr, " | body %llu calls %.1f ms %.0f ns/call", static_cast<unsigned long long>(slot.bodyTimed),
                             static_cast<double>(slot.bodyTicks) * nsPerTick / 1e6,
                             static_cast<double>(slot.bodyTicks) * nsPerTick / static_cast<double>(slot.bodyTimed));
            if (slot.originalTimed != 0u)
                std::fprintf(stderr, " | original %llu calls %.1f ms %.0f ns/call",
                             static_cast<unsigned long long>(slot.originalTimed),
                             static_cast<double>(slot.originalTicks) * nsPerTick / 1e6,
                             static_cast<double>(slot.originalTicks) * nsPerTick / static_cast<double>(slot.originalTimed));
            if (g_mode == Mode::Check && slot.bodyOn)
                std::fprintf(stderr, " | checked %llu, where the original left %llu (not comparable %llu), leave tests %llu, deep %llu, MISMATCHES %llu",
                             static_cast<unsigned long long>(slot.checked), static_cast<unsigned long long>(slot.leftChecked),
                             static_cast<unsigned long long>(slot.unchecked), static_cast<unsigned long long>(slot.leaveTests),
                             static_cast<unsigned long long>(slot.deepChecks), static_cast<unsigned long long>(slot.mismatches));
            if (slot.declined != 0u || slot.left != 0u)
                std::fprintf(stderr, " | declined %llu, left at a checkpoint %llu", static_cast<unsigned long long>(slot.declined),
                             static_cast<unsigned long long>(slot.left));
            if (slot.recordedCalls != 0u)
                std::fprintf(stderr, " | recorded %llu", static_cast<unsigned long long>(slot.recordedCalls));
            std::fprintf(stderr, "\n");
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

    const std::vector<uint32_t> skipped = addressesOf("_SKIP");
    std::vector<Function> functions = registered();
    // Functions to record that have no body yet.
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
        if (original)
            runtime.registerFunction(function.address, kEntries[g_slotCount]);
        else
        {
            std::fprintf(stderr, "[native] %08x %s: the game has no function there\n", function.address, function.name);
            continue;
        }
        slot.function = function;
        slot.original = original;
        slot.bodyOn = function.body != nullptr && (g_mode == Mode::On || g_mode == Mode::Check) &&
                      std::find(skipped.begin(), skipped.end(), function.address) == skipped.end();
        slot.recorded = !g_recordFolder.empty();
        ++g_slotCount;
    }

    g_startTicks = ticksNow();
    g_startTime = std::chrono::steady_clock::now();
    std::atexit(&reportAtExit);
    static const char *const modes[] = {"off", "on", "check", "time"};
    std::fprintf(stderr, "[native] %s=%s: %zu functions%s%s\n", g_environment.c_str(), modes[static_cast<int>(g_mode)], g_slotCount,
                 g_recordFolder.empty() ? "" : ", recording to ", g_recordFolder.c_str());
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
