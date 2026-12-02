/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EXYNOS_GRALLOC_METADATA_BOUNDS_H
#define EXYNOS_GRALLOC_METADATA_BOUNDS_H

#include <stddef.h>
#include <stdint.h>

// Compute allocation totals without indexing beyond the transported array.
template <size_t N>
static inline bool metadata_allocation_size(int count, const uint64_t (&sizes)[N], uint64_t *total)
{
    if (count <= 0 || static_cast<size_t>(count) > N)
        return false;
    uint64_t sum = 0;
    for (int i = 0; i < count; ++i) {
        if (!sizes[i] || sizes[i] > UINT64_MAX - sum)
            return false;
        sum += sizes[i];
    }
    *total = sum;
    return true;
}

// A plane extent is relative to the backing allocation, not a CPU mapping.
static inline bool metadata_plane_extent(uint64_t size, int64_t offset,
                                         bool has_next, int64_t next, int64_t *extent)
{
    if (offset < 0 || static_cast<uint64_t>(offset) >= size)
        return false;
    if (has_next && next <= offset)
        return false;
    const uint64_t end = has_next ? static_cast<uint64_t>(next) : size;
    if (end > size || end - static_cast<uint64_t>(offset) > INT64_MAX)
        return false;
    *extent = static_cast<int64_t>(end - static_cast<uint64_t>(offset));
    return true;
}

// Validate an actual DMA plane before using its offset or deriving CPU addresses.
static inline bool metadata_linear_plane(uint64_t allocation, int64_t offset,
                                         uint64_t size, uint64_t stride,
                                         uint64_t rows, uint64_t row_bytes)
{
    return offset >= 0 && size && size <= INT64_MAX &&
        static_cast<uint64_t>(offset) <= allocation &&
        size <= allocation - static_cast<uint64_t>(offset) &&
        stride && rows && row_bytes && row_bytes <= stride &&
        row_bytes <= size && rows - 1 <= (size - row_bytes) / stride;
}

static inline bool metadata_cpu_displacement(uint64_t origin, uint64_t base,
                                             uint64_t offset, uint64_t size,
                                             int64_t *result)
{
    if (!origin || !base || origin > UINTPTR_MAX || base > UINTPTR_MAX ||
        offset > UINTPTR_MAX - base || !size ||
        size - 1 > UINTPTR_MAX - base - offset)
        return false;
    const uint64_t addr = base + offset;
    const uint64_t distance = addr >= origin ? addr - origin : origin - addr;
    if (distance > INT64_MAX)
        return false;
    *result = addr >= origin ? static_cast<int64_t>(distance) : -static_cast<int64_t>(distance);
    return true;
}

static inline bool metadata_cpu_address(uintptr_t origin, int64_t displacement,
                                        uint64_t component_offset, uintptr_t *result)
{
    if (!origin)
        return false;
    uint64_t address = origin;
    if (displacement < 0) {
        const uint64_t magnitude = static_cast<uint64_t>(-(displacement + 1)) + 1;
        if (magnitude >= address)
            return false;
        address -= magnitude;
    } else {
        if (static_cast<uint64_t>(displacement) > UINTPTR_MAX - address)
            return false;
        address += static_cast<uint64_t>(displacement);
    }
    if (component_offset > UINTPTR_MAX - address)
        return false;
    *result = static_cast<uintptr_t>(address + component_offset);
    return true;
}

#endif
