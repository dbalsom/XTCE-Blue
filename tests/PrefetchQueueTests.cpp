// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#include "../src/core/PrefetchQueue.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>

static void require(bool value, const char* message) {
    if (!value) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

template<std::size_t Capacity> static void fifo() {
    cpu::PrefetchQueue<Capacity> queue;
    std::deque<cpu::PrefetchEntry> reference;
    uint32_t random = 8088;
    for (unsigned step = 0; step < 2000; ++step) {
        random = random * 1664525 + 1013904223;
        if ((random >> 24) % 5 < 3) {
            const auto byte = static_cast<uint8_t>(random);
            const auto address = static_cast<uint16_t>(0xfff0 + step);
            if (reference.size() == Capacity) {
                require(!queue.push_word(byte, address), "checked insertion must reject a full queue");
            } else {
                reference.push_back({byte, address});
                queue.push_back(byte, address);
            }
        } else if (!reference.empty()) {
            require(queue.front() == reference.front().data, "pop must consume the oldest byte");
            queue.pop_front();
            reference.pop_front();
        }

        require(queue.size() == reference.size(), "ring size must match the reference FIFO");
        require(queue.freeSpace() + queue.size() == Capacity, "free space must reflect capacity");
        require(std::equal(queue.begin(), queue.end(), reference.begin(), reference.end(),
            [](uint8_t byte, const auto& entry) { return byte == entry.data; }), "iteration must preserve FIFO byte order");
        for (std::size_t i = 0; i < reference.size(); ++i) {
            require(queue.entry(i).address == reference[i].address, "fetch addresses must survive ring wrap");
        }
        if (step % 37 == 0) {
            const auto copy = queue;
            queue.clear();
            require(queue.empty(), "clear must empty a wrapped queue");
            queue = copy;
            require(queue.size() == reference.size(), "value copy must preserve wrapped queue contents");
        }
    }
}

template<std::size_t Capacity> static void wordsAndInitialization() {
    cpu::PrefetchQueue<Capacity> queue;
    require(queue.push_word(uint16_t(0x1234), 0xffff), "word fetch must fit an empty queue");
    require(queue[0] == 0x34 && queue[1] == 0x12, "word fetch must use little-endian byte order");
    require(queue.entry(0).address == 0xffff && queue.entry(1).address == 0, "fetch IP must wrap at 16 bits");
    while (queue.freeSpace() > 1) {
        queue.push_back(0x90);
    }
    const auto before = queue;
    require(!queue.push_word(uint16_t(0xffff), 0x4000), "word fetch must require room for both bytes");
    require(std::equal(queue.begin(), queue.end(), before.begin(), before.end()), "failed word fetch must be atomic");
    require(queue.push_word(uint8_t(0xab), 0x4000) && queue.full(), "byte fetch must fit the final slot");
    const auto full = queue;
    require(!queue.push_word(uint8_t(0xcc), 0x4001), "checked byte fetch must reject a full queue");
    require(std::equal(queue.begin(), queue.end(), full.begin(), full.end()), "failed byte fetch must be atomic");

    const uint8_t initial[] = {0x26, 0x90, 0xf4};
    queue.assign(std::begin(initial), std::end(initial), 0xfffe);
    require(queue.size() == 3 && queue.entry(2).address == 0, "initial queue must record each wrapped fetch IP");
    queue.clear();
    cpu::PrefetchEntry entry{0x12, 0x3456};
    require(!queue.peekEntry(entry) && entry.data == 0x12 && entry.address == 0x3456,
            "peeking an empty queue must leave the output untouched");
}

int main() {
    fifo<4>();
    fifo<6>();
    wordsAndInitialization<4>();
    wordsAndInitialization<6>();
    std::puts("Shared prefetch queue tests passed.");
}
