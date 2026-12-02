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

#endif
