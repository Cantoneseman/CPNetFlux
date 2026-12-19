#pragma once

#include "cpnetflux/core/io/receive_locality.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#ifdef __linux__
#include <linux/mempolicy.h>
#endif

namespace cpnetflux::core::io::receive_locality {

// Diagnostic only. Sample the first address AFTER a successful read so
// looking up a page cannot pre-fault a cold destination. Do not extrapolate
// these samples into physical traffic or attribute migration to a process.
inline int writtenPageNode(void* address) noexcept {
#if defined(__linux__) && defined(SYS_get_mempolicy)
    int node = -1;
    if (address && !::syscall(SYS_get_mempolicy, &node, nullptr, 0UL, address,
                              MPOL_F_NODE | MPOL_F_ADDR)) return node;
#else
    (void)address;
#endif
    return -1;
}

class ReadPlacement {
 public:
    struct Cost {
        std::uint64_t frames = 0, bytes = 0;
        double cpu = 0;
    };
    // 0/1 = stable node at both endpoints, 2 = unknown or other, 3 = changed.
    static constexpr unsigned bucket(int node) noexcept {
        return node == 0 || node == 1 ? static_cast<unsigned>(node) : 2;
    }
    void record(int first, int last, int page, std::uint64_t size, double cpu) noexcept {
        const auto execution = first < 0 || last < 0 ? 2U : first != last ? 3U : bucket(last);
        auto& c = entries_[execution][bucket(page)];
        ++c.frames;
        c.bytes += size;
        c.cpu += cpu;
    }
    const Cost& get(unsigned execution, unsigned page) const noexcept {
        return entries_[execution][page];
    }
    void report(std::uint64_t range, unsigned lane,
                const char* name = "CPNETFLUX_PLACEMENT") const noexcept {
        for (unsigned i = 0; i < entries_.size(); ++i) {
            for (unsigned j = 0; j < entries_[i].size(); ++j) {
                const auto& c = entries_[i][j];
                if (c.frames)
                    std::fprintf(stderr, "%s %llu %u %u %u %llu %llu %.12f\n", name,
                        static_cast<unsigned long long>(range), lane, i, j,
                        static_cast<unsigned long long>(c.frames),
                        static_cast<unsigned long long>(c.bytes), c.cpu);
            }
        }
    }
 private:
    std::array<std::array<Cost, 3>, 4> entries_{};
};
}  // namespace cpnetflux::core::io::receive_locality
