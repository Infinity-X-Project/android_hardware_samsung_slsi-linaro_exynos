/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EXYNOS_PANFROST_BUFFER_POLICY_H
#define EXYNOS_PANFROST_BUFFER_POLICY_H

#include <stdint.h>
#include <sys/stat.h>
#include "exynos_format.h"

// These are the layouts covered by the existing linear YUV metadata path.
struct PanfrostYuvLayout {
    unsigned planes;
    unsigned fds;
    bool spn_padding;
};

static inline PanfrostYuvLayout panfrost_yuv_layout(uint32_t format)
{
    switch (format) {
    case HAL_PIXEL_FORMAT_EXYNOS_YCrCb_420_SP_M:
    case HAL_PIXEL_FORMAT_EXYNOS_YCrCb_420_SP_M_FULL:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SP_M:
        return {2, 2, false};
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN:
        return {2, 1, true};
    case HAL_PIXEL_FORMAT_EXYNOS_YV12_M:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_P_M:
        return {3, 3, false};
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_P:
        return {3, 1, false};
    default:
        return {0, 0, false};
    }
}

// Samsung-specific storage cannot be interpreted as ordinary NV12/P010.
// Include newer SBWC identifiers as well, even if not currently allocatable.
static inline bool panfrost_requires_conversion(uint32_t format)
{
    switch (format) {
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SP_M_TILED:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN_TILED:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SP_M_S10B:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN_S10B:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_P010_M:
    case HAL_PIXEL_FORMAT_EXYNOS_420_SPN_SBWC_DECOMP:
    case HAL_PIXEL_FORMAT_EXYNOS_P010_N_SBWC_DECOMP:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SP_M_SBWC:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN_SBWC:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SP_M_10B_SBWC:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN_10B_SBWC:
    case HAL_PIXEL_FORMAT_EXYNOS_YCrCb_420_SP_M_SBWC:
    case HAL_PIXEL_FORMAT_EXYNOS_YCrCb_420_SP_M_10B_SBWC:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN_256_SBWC:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN_10B_256_SBWC:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SP_M_SBWC_L50:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SP_M_SBWC_L75:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN_SBWC_L50:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN_SBWC_L75:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SP_M_10B_SBWC_L40:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SP_M_10B_SBWC_L60:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SP_M_10B_SBWC_L80:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN_10B_SBWC_L40:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN_10B_SBWC_L60:
    case HAL_PIXEL_FORMAT_EXYNOS_YCbCr_420_SPN_10B_SBWC_L80:
    case HAL_PIXEL_FORMAT_EXYNOS_420_SP_M_32_SBWC_L:
    case HAL_PIXEL_FORMAT_EXYNOS_420_SP_M_64_SBWC_L:
    case HAL_PIXEL_FORMAT_EXYNOS_420_SPN_32_SBWC_L:
    case HAL_PIXEL_FORMAT_EXYNOS_420_SPN_64_SBWC_L:
    case HAL_PIXEL_FORMAT_EXYNOS_420_SP_M_10B_32_SBWC_L:
    case HAL_PIXEL_FORMAT_EXYNOS_420_SP_M_10B_64_SBWC_L:
    case HAL_PIXEL_FORMAT_EXYNOS_420_SPN_10B_32_SBWC_L:
    case HAL_PIXEL_FORMAT_EXYNOS_420_SPN_10B_64_SBWC_L:
    case HAL_PIXEL_FORMAT_EXYNOS_420_SP_M_64_SBWC_L_FR:
    case HAL_PIXEL_FORMAT_EXYNOS_420_SP_M_10B_64_SBWC_L_FR:
        return true;
    default:
        return false;
    }
}

// Rebuild only the process-local size/FD information lost in V3 transport.
// The allocator uses stride*height for these 8-bit planes, plus 256 bytes
// per SPN plane on non-PRODUCT_VENDOR_T builds. Infer that padding from
// the transported second offset; do not include trailing MFC/MSCL padding.
struct PanfrostWirePlane {
    uint64_t offset;
    uint64_t stride;
    uint64_t width;
    uint64_t height;
};

static inline bool panfrost_rebuild_yuv(PanfrostYuvLayout layout,
                                        unsigned fd_count, unsigned plane_count, unsigned layers,
                                        const uint64_t (&alloc)[3], const PanfrostWirePlane (&wire)[3],
                                        uint64_t (&sizes)[3])
{
    if ((layout.planes != 2 && layout.planes != 3) ||
        (layout.fds != 1 && layout.fds != layout.planes) ||
        fd_count != layout.fds || plane_count != layout.planes || layers != 1)
        return false;
    // Allocated 4:2:0 dimensions are aligned; logical dimensions may be odd.
    if ((wire[0].width & 1) || (wire[0].height & 1) ||
        (plane_count == 3 && (wire[1].width != wire[2].width ||
                              wire[1].height != wire[2].height)))
        return false;
    uint64_t padding = 0, end = 0;
    uint64_t result[3] = {};
    for (unsigned i = 0; i < plane_count; ++i) {
        const auto &p = wire[i];
        const unsigned fd = fd_count == 1 ? 0 : i;
        if (!p.width || !p.height || p.stride != p.width ||
            p.stride > UINT64_MAX / p.height ||
            (i && (p.height < (wire[0].height / 2 + wire[0].height % 2) ||
                   (plane_count == 2 ? p.width != wire[0].width :
                    p.width < (wire[0].width / 2 + wire[0].width % 2)))))
            return false;
        const uint64_t pixels = p.stride * p.height;
        if (i == 0 && layout.spn_padding) {
            if (wire[1].offset < pixels)
                return false;
            padding = wire[1].offset - pixels;
            if (padding != 0 && padding != 256)
                return false;
        }
        if (pixels > UINT64_MAX - padding || pixels + padding > INT64_MAX)
            return false;
        const uint64_t size = pixels + padding;
        if (p.offset != (fd_count == 1 ? end : 0) ||
            p.offset > alloc[fd] || size > alloc[fd] - p.offset)
            return false;
        result[i] = size;
        end = p.offset + size;
    }
    for (unsigned i = plane_count; i < 3; ++i)
        if (wire[i].offset || wire[i].stride || wire[i].width || wire[i].height)
            return false;
    for (unsigned i = 0; i < 3; ++i)
        sizes[i] = result[i];
    return true;
}

// The port kernel assigns unique DMA-BUF inode numbers. Distinct FDs must
// not alias one another or the independent writable metadata allocation.
static inline bool panfrost_distinct_backing(const int *fds, unsigned count,
                                             int attr_fd)
{
    if (!fds || count < 1 || count > 3 || attr_fd < 0)
        return false;
    struct stat seen[4] = {};
    for (unsigned i = 0; i <= count; ++i) {
        const int fd = i == count ? attr_fd : fds[i];
        if (fd < 0 || fstat(fd, &seen[i]) != 0 || !seen[i].st_ino)
            return false;
        for (unsigned j = 0; j < i; ++j)
            if (seen[i].st_dev == seen[j].st_dev &&
                seen[i].st_ino == seen[j].st_ino)
                return false;
    }
    return true;
}

#endif  // EXYNOS_PANFROST_BUFFER_POLICY_H
