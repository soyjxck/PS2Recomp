#pragma once

// Native bodies for functions of a game: hand-written code that does what a
// generated function does, to the bit, and takes its place when the game
// starts. This header is all such a body sees of the port; ps2_native.cpp is
// the harness that puts the bodies in, checks them against the functions they
// replace while the game runs, times them and records calls for tests that
// run without the game. Neither has anything of a game in it: the bodies
// are a game's own code written again and are kept apart, and a game's
// build takes them in where it has them.
//
// What a body owes:
//
//  - Everything the original leaves behind, the same: the guest's memory, the
//    whole of the context (every register, the ones a caller never reads
//    too), and the parts of the machine a Machine gives it (the scratchpad,
//    VU0's memory, the VIF0 and I/O registers).
//  - The same emulated time. Generated code lets 32 cycles go by at every
//    backward branch it takes (runtime->eeCheckpointDue()), and leaves when
//    the scheduler says so, to be entered again at that branch's target.
//    A body calls Machine::checkpoint() at the same places. When that is
//    true it writes the context and the memory as the original has them at
//    that instruction, sets ctx->pc to it and returns: the original function
//    is what goes on from there.
//  - To decide before it writes anything. A body that meets a case it was
//    not written for returns false with nothing changed, and the original
//    runs instead.
//  - The same way out of the call. Generated code returns to its caller in
//    the host, which goes on with it, unless the call came back through the
//    scheduler: a function that calls itself (the recompiler made that call
//    a goto, so the inner return leaves the generated function and the
//    scheduler enters it again at the address returned to), or a callee that
//    did so. From then on its callers in the host have given up too, and
//    the scheduler enters each again at its return address, 8 cycles each.
//    A body says where the original does so (Machine::reentered(), or a
//    Machine::call() that came back that way), and the harness has its
//    callers go back to the scheduler as the original's do.
//
// A body may call other functions (Machine::call(), jump()): what the
// function table has at the address runs, generated code or another body,
// on the machine as the body has left it, with the cycles the original's
// call lets go by.

#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"

#include <cstdint>

namespace ps2x::native
{
    // The machine around a body, as generated code reaches it through the
    // runtime. In the game these are the runtime's own; in a test they are
    // the test's.
    struct Machine
    {
        uint8_t *rdram = nullptr;      // main memory, PS2_RAM_SIZE bytes
        uint8_t *scratchpad = nullptr; // PS2_SCRATCHPAD_SIZE bytes
        uint8_t *vu0Data = nullptr;    // PS2_VU0_DATA_SIZE bytes
        uint8_t *vu0Code = nullptr;    // PS2_VU0_CODE_SIZE bytes
        VIFRegisters *vif0 = nullptr;

        // An I/O register as the runtime keeps it (0x1000xxxx), there from
        // now on. What a guest read or write of a register does besides
        // (a channel started, a status bit cleared by reading) is the
        // body's to do.
        uint32_t &io(uint32_t address) { return *ioSlot(*this, address); }
        // The same without making the register: false where it was never
        // written.
        bool ioWritten(uint32_t address, uint32_t &value) { return ioFind(*this, address, value); }

        // Emulated cycles go by, as at a backward branch of generated code.
        // True when the body has to leave (see above).
        bool checkpoint(uint32_t cycles = 32u) { return checkpointDue(*this, cycles); }

        // A DMA channel was started (a count the runtime keeps), and one has
        // finished: its interrupt, D_STAT being the body's to set.
        void dmaStarted() { onDmaStarted(*this); }
        void dmaFinished(uint32_t cause) { onDmaFinished(*this, cause); }
        // VU0's micro memory was written.
        void vu0CodeWritten() { onVu0CodeWritten(*this); }
        // A DMA transfer wrote main memory at this offset.
        void dmaWroteRam(uint32_t offset, uint32_t bytes) { onDmaWroteRam(*this, offset, bytes); }

        // The address of a guest pointer into main memory or the scratchpad
        // with that many bytes behind it, as a load or store of generated
        // code finds it; nullptr for anything else (a register, VU memory,
        // a range that runs off the end), which a body declines.
        uint8_t *at(uint32_t address, uint32_t bytes) const
        {
            if (PS2Runtime::isSpecialAddress(address))
            {
                if (!ps2IsScratchpadAddress(address))
                    return nullptr;
                const uint32_t offset = ps2ScratchpadOffset(address);
                return offset + bytes <= PS2_SCRATCHPAD_SIZE ? scratchpad + offset : nullptr;
            }
            const uint32_t offset = address & PS2_RAM_MASK;
            return offset + bytes <= PS2_RAM_SIZE ? rdram + offset : nullptr;
        }

        // A body declines a call: `return machine.decline("why")`, with
        // nothing changed. The reasons are counted and said in the log.
        bool decline(const char *why)
        {
            if (onDeclined)
                onDeclined(*this, why);
            return false;
        }

        // ---- Functions that call functions ---------------------------------
        // A call (jal) where the original makes one. The body has first put
        // everything as the original has it there: ra the address after the
        // delay slot, the delay slot done, the arguments, its own frame
        // written, branch_pc and in_delay_slot as generated code leaves them
        // at a call. 8 cycles go by, as at the dispatch of generated code;
        // then what the function table has at the address runs (generated
        // code, or another body), and is followed through the scheduler if
        // it comes back that way, until it is back at ra with the stack
        // where it was. True: it has returned and the body goes on from ra.
        // False: the scheduler wants the thread first (at the dispatch, with
        // ctx->pc at the callee, or somewhere inside it): the body returns
        // true at once with the context as it is, and the original function
        // is what finishes the call from ra once the callee is done. (A
        // callee that came back through the scheduler leaves the body's call
        // to end that way too: see `detached`. Its return costs 8 cycles
        // more, the scheduler's entering the original again at ra, and that
        // is a place the body can be left at, with ctx->pc at ra.)
        bool call(uint32_t address) { return enterGuest != nullptr && enterGuest(*this, address, kCall); }
        // A jump to another function's start that the recompiler made a
        // direct call of it (`j`, with a return after it in the generated
        // code): no cycles go by, and what the table has at the address runs
        // in the place of the rest of the function (ra and the stack as the
        // original has them at its `j`), followed as call() follows a callee
        // until it is back at ra with the stack as it was here. The body
        // returns true right after it, whatever this says (true: the call is
        // back at its caller). The same, with ra, the arguments and the frame
        // set as at an inner call of a function that calls itself (a goto in
        // the generated code: no cycles either), hands that inner call to the
        // table's entry for the function, the body again or its original;
        // when it is true, reentered() follows, as the inner return does.
        bool jump(uint32_t address) { return enterGuest != nullptr && enterGuest(*this, address, kJump); }
        // A jump that generated code sends to the scheduler (`jr` through a
        // register other than ra, or `j` to an address that is not a
        // function's start): 8 cycles at the jump, the callers go back to the
        // scheduler, which enters the target after 8 more. As jump().
        bool jumpByTable(uint32_t address) { return enterGuest != nullptr && enterGuest(*this, address, kJumpByTable); }
        // The original returns to the scheduler here and is entered again by
        // it at the address it returned to: in a function that calls itself,
        // every return of an inner call. True when the body has to leave,
        // with everything as the original has it after that return and
        // ctx->pc at the address returned to: when the scheduler has other
        // things to do first (no cycles then), or when the 8 cycles of its
        // entering again make a checkpoint due. From the first such return
        // on, the body's call ends as the original's does (`detached`).
        bool reentered()
        {
            detached = true;
            return enterGuest != nullptr ? enterGuest(*this, 0u, kReentered) : checkpoint(8u);
        }
        // The body's call ends through the scheduler (its callers give up
        // and are entered again by it): set by reentered() and by a call()
        // or jump() that came back that way; the harness's to read.
        bool detached = false;
        // Without generated code to run (a test of bodies alone) call() and
        // the jumps say false.
        static constexpr uint32_t kCall = 0u;
        static constexpr uint32_t kJump = 1u;
        static constexpr uint32_t kJumpByTable = 2u;
        static constexpr uint32_t kReentered = 3u;

        // The harness's side.
        void *host = nullptr;
        uint32_t *(*ioSlot)(Machine &, uint32_t) = nullptr;
        bool (*ioFind)(Machine &, uint32_t, uint32_t &) = nullptr;
        bool (*checkpointDue)(Machine &, uint32_t) = nullptr;
        void (*onDmaStarted)(Machine &) = nullptr;
        void (*onDmaFinished)(Machine &, uint32_t) = nullptr;
        void (*onVu0CodeWritten)(Machine &) = nullptr;
        void (*onDmaWroteRam)(Machine &, uint32_t, uint32_t) = nullptr;
        void (*onDeclined)(Machine &, const char *) = nullptr;
        bool (*enterGuest)(Machine &, uint32_t address, uint32_t how) = nullptr;
    };

    // The parts of main memory a call may write, for the check: guest
    // addresses, each with its length.
    struct Ranges
    {
        static constexpr uint32_t kMost = 16u;
        struct Range
        {
            uint32_t address = 0u;
            uint32_t bytes = 0u;
        };
        Range items[kMost];
        uint32_t count = 0u;

        void add(uint32_t address, uint32_t bytes)
        {
            if (bytes != 0u && count < kMost)
                items[count++] = {address, bytes};
        }
    };

    // The body: false when it declines the call (nothing changed).
    using Body = bool (*)(uint8_t *rdram, R5900Context *ctx, Machine &machine);
    // Called before a call that is checked, with the registers the call
    // starts with: every part of main memory the call may write. Too much
    // costs a copy; too little is found by the deep check and reported.
    using Footprint = void (*)(const R5900Context &ctx, Machine &machine, Ranges &ranges);

    struct Function
    {
        uint32_t address = 0u;
        const char *name = "";
        Body body = nullptr;
        Footprint footprint = nullptr;
    };

    // The game starts the harness when it starts: every body that has added
    // itself is put in over the function at its address, by what the
    // switches say. `environment` is what the switches' names start with
    // (ps2_native.cpp lists them); it is the one thing here a game names.
    // `otherwise` is the mode where the switch itself is not set: "off", or
    // "on" for a game whose bodies have been proven and are to run for
    // everyone who has them built in.
    void install(PS2Runtime &runtime, const char *environment, const char *otherwise = "off");
    // Once a vertical blank: what the bodies have done, in the log.
    void frame(int64_t tick);

    // A body adds itself with a Registration at namespace scope.
    void add(const Function &function);
    struct Registration
    {
        explicit Registration(const Function &function) { add(function); }
    };

    // ---- What bodies write registers with ----------------------------------
    // The low 64 bits of a register, the high 64 kept: what every
    // instruction but the 128-bit ones does (SET_GPR_U64 of generated code).
    inline void set64(R5900Context *ctx, int reg, uint64_t value)
    {
        ctx->r[reg] = _mm_castpd_si128(_mm_move_sd(_mm_castsi128_pd(ctx->r[reg]),
                                                   _mm_castsi128_pd(_mm_cvtsi64_si128(static_cast<int64_t>(value)))));
    }
    // A 32-bit result, sign-extended as the EE keeps it.
    inline void set32(R5900Context *ctx, int reg, uint32_t value)
    {
        set64(ctx, reg, static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(value))));
    }
    inline uint32_t get32(const R5900Context *ctx, int reg)
    {
        return static_cast<uint32_t>(_mm_cvtsi128_si32(ctx->r[reg]));
    }
    inline uint64_t get64(const R5900Context *ctx, int reg)
    {
        return static_cast<uint64_t>(_mm_cvtsi128_si64(ctx->r[reg]));
    }
}
