// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// Where a received block comes from, and where it goes back to.
//
// The USB callback runs on the driver's thread, once per transfer (tens of times a second, on a
// phone as often as a few hundred). Allocating a fresh vector there makes every block a malloc on a
// thread that has better things to do, and hands the allocator a lifetime it cannot predict.
//
// SatDump's device path (ndsp DSPStream) keeps a FIFO of preallocated buffers: the device takes one
// from the free side, fills it, and publishes it; the consumer returns it when it is done. This is
// the same idea in the shape this code base already uses: the host still receives a
// shared_ptr<vector>, but the memory behind it is recycled by the pointer's deleter, so in steady
// state a running receiver does not allocate at all and the pool bounds how many blocks can be in
// flight. The block is whatever size the transfer was; the vector is only resized when a larger one
// is needed.

#include <complex>
#include <cstddef>
#include <memory>
#include <mutex>
#include <vector>

namespace nadir::sdr {

class SamplePool {
public:
    using Block = std::vector<std::complex<float>>;
    using Handle = std::shared_ptr<Block>;

    // `kept` free blocks stay in the pool; beyond that a returned block is released. 32 is well past
    // the number a receiver has in flight and still small next to the ingress queue's own bound.
    explicit SamplePool(std::size_t kept = 32) : kept_(kept) {}

    Block* take(std::size_t samples) {
        Block* block = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!free_.empty()) {
                block = free_.back();
                free_.pop_back();
            }
        }
        if (!block) block = new Block;
        block->resize(samples);
        return block;
    }

    void give(Block* block) {
        if (!block) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (free_.size() < kept_) {
            free_.push_back(block);
            return;
        }
        delete block;
    }

private:
    std::mutex mutex_;
    std::vector<Block*> free_;
    std::size_t kept_;
};

// One pool per process image (each receiver plugin is its own module and has its own).
inline SamplePool& samplePool() {
    static SamplePool pool;
    return pool;
}

// A block of `samples` complex samples whose storage returns to the pool when the last reference to
// it goes away. Every sample must be written by the caller: the contents are whatever the previous
// user of that buffer left.
inline SamplePool::Handle acquireSamples(std::size_t samples) {
    SamplePool& pool = samplePool();
    return SamplePool::Handle(pool.take(samples), [&pool](SamplePool::Block* block) { pool.give(block); });
}

}  // namespace nadir::sdr
