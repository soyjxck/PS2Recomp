#pragma once

#include <cstdint>
#include <vector>

// The buffers DMA chains are gathered in (ps2_memory.cpp), kept for the next
// chains. A frame's display list is megabytes and comes again every frame: a
// new vector each time was grown by copying what it held, on memory the
// system had to page in afresh.
//
// One store for all threads: the EE gathers a list into a buffer and may
// hand the buffer itself to the VU1 worker (Vu1Worker::postVif1 and
// postPath3 with a vector), which keeps it here again when it has run the
// list.
namespace ps2x::chain_buffers
{
    // An empty buffer, with the room one of the kept ones has if there is one.
    std::vector<uint8_t> take();

    // The buffer is kept for a later take() if there is room for it, and
    // left empty either way.
    void keep(std::vector<uint8_t> &buffer);
}
