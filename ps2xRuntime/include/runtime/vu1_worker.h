#pragma once

#include <cstdint>
#include <vector>

#include "runtime/gs/gs_worker.h"

class PS2Memory;

// Runs VIF1 (unpacking into VU1 memory, MSCAL, DIRECT) and the VU1
// microprograms on their own thread. VIF1 data and PATH3 GIF packets are
// copied to one queue and handled in the order the EE sent them, so the three
// paths still reach the GS in that order.
//
// The EE never sees VIF1 or VU1 busy: a transfer completes when it is queued,
// as it did when everything ran inline. Wherever the guest could look at what
// the worker owns (VIF1 registers, VU1 memory) the EE waits for the queue to
// empty first, and so does anything that waits for the GS.
//
// On by default on a host with six or more cores; PS2X_VU_THREAD=0 or 1
// overrides. A game that sends its display list and FINISH in one go (most do)
// makes the EE wait for the whole list when the interrupt has to be pending
// as the send returns, and the worker then only moves the VU1 work to another
// core. With PS2X_GS_FINISH_DELAY_US the EE carries on meanwhile, and the
// frame gets shorter by what VU1 took.
namespace Vu1Worker
{
    void start(PS2Memory &memory);
    void stop();
    bool running();
    bool onWorkerThread();

    // True when the caller should queue the work instead of doing it.
    bool defers();

    void postVif1(const uint8_t *data, uint32_t sizeBytes);
    void postPath3(const uint8_t *data, uint32_t sizeBytes);

    // The same for data in a buffer the caller can do without (a list
    // gathered from a DMA chain): one of some size is queued as it is, not
    // copied, and `data` is left empty; a small one is copied and stays the
    // caller's. The worker keeps a buffer it was given for the next chain
    // when it has run the list (ps2_chain_buffers.h).
    void postVif1(std::vector<uint8_t> &&data);
    void postPath3(std::vector<uint8_t> &&data);

    // postVif1 for a list the caller has looked through already: what
    // GsWorker::mayRaiseInterrupt says of it is `mayRaiseInterrupt` (the
    // EE looks while it gathers the list, with each piece in the cache).
    void postVif1(std::vector<uint8_t> &&data, bool mayRaiseInterrupt);

    // The same for PATH3: `raisesInterrupt` is what GsWorker::raisesInterrupt
    // says of the packet.
    void postPath3(std::vector<uint8_t> &&data, bool raisesInterrupt);

    // The EE's vblank, passed on to the GS worker in its place among what was
    // posted (GsWorker::postVBlank).
    void postVBlank(const GsWorker::Display &display);

    // The same for the mark after a packet that raises an interrupt
    // (GsWorker::postInterruptMark).
    void postInterruptMark(uint64_t mark);

    // Returns when everything posted so far has been handled. True if there
    // was anything to wait for.
    bool drain();
}
