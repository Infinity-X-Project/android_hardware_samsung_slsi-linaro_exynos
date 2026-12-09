/*
 * Copyright (C) 2016-2020 ARM Limited. All rights reserved.
 *
 * Copyright (C) 2008 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <string.h>
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdlib.h>
#include <limits.h>

#include <log/log.h>
#include <cutils/atomic.h>

#include <linux/dma-buf.h>
#include <vector>
#include <climits>
#include <map>
#include <memory>
#include <new>
#include <mutex>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <utility>

#include <hardware/hardware.h>
#include <hardware/gralloc1.h>

#include <hardware/exynos/ion.h>
#include <hardware/exynos/dmabuf_container.h>

#include "mali_gralloc_buffer.h"
#include "gralloc_helper.h"
#include "mali_gralloc_formats.h"
#include "mali_gralloc_usages.h"
#include "core/mali_gralloc_bufferdescriptor.h"
#include "core/mali_gralloc_bufferallocation.h"

#include "mali_gralloc_ion.h"
#include "mali_gralloc_shared_memory.h"

#define INIT_ZERO(obj) (memset(&(obj), 0, sizeof((obj))))

#define HEAP_MASK_FROM_ID(id) (1 << id)
#define HEAP_MASK_FROM_TYPE(type) (1 << type)

#if defined(ION_HEAP_SECURE_MASK)
#if (HEAP_MASK_FROM_TYPE(ION_HEAP_TYPE_SECURE) != ION_HEAP_SECURE_MASK)
#error "ION_HEAP_TYPE_SECURE value is not compatible with ION_HEAP_SECURE_MASK"
#endif
#endif

struct ion_device
{
	int client()
	{
		return ion_client;
	}

	static void close()
	{
		ion_device &dev = get_inst();
		if (dev.ion_client >= 0)
		{
			exynos_ion_close(dev.ion_client);
			dev.ion_client = -1;
		}
	}

	static ion_device *get()
	{
		ion_device &dev = get_inst();
		if (dev.ion_client < 0)
		{
			if (dev.open_and_query_ion() != 0)
			{
				close();
			}
		}

		if (dev.ion_client < 0)
		{
			return nullptr;
		}
		return &dev;
	}

	/*
	 *  Identifies a heap and retrieves file descriptor from ION for allocation
	 *
	 * @param usage     [in]    Producer and consumer combined usage.
	 * @param size      [in]    Requested buffer size (in bytes).
	 * @param heap_type [in]    Requested heap type.
	 * @param flags     [in]    ION allocation attributes defined by ION_FLAG_*.
	 * @param min_pgsz  [out]   Minimum page size (in bytes).
	 *
	 * @return File handle which can be used for allocation, on success
	 *         -1, otherwise.
	 */
	int alloc_from_ion_heap(uint64_t usage, size_t size, unsigned int flags, int *min_pgsz);

private:
	int ion_client;

	ion_device()
	    : ion_client(-1)
	{
	}

	static ion_device& get_inst()
	{
		static ion_device dev;
		return dev;
	}

	/*
	 * Opens the ION module. Queries heap information and stores it for later use
	 *
	 * @return              0 in case of success
	 *                      -1 for all error cases
	 */
	int open_and_query_ion();
};

static void set_ion_flags(uint64_t usage, unsigned int *ion_flags)
{
	if (ion_flags == nullptr)
		return;

	if ((usage & GRALLOC_USAGE_SW_READ_MASK) == GRALLOC_USAGE_SW_READ_OFTEN)
	{
		*ion_flags |= ION_FLAG_CACHED | ION_FLAG_CACHED_NEEDS_SYNC;

		if (usage & GRALLOC_USAGE_HW_RENDER)
		{
			*ion_flags |= ION_FLAG_SYNC_FORCE;
		}
	}

	if (usage & (GRALLOC_USAGE_HW_RENDER | GRALLOC_USAGE_HW_TEXTURE))
	{
		*ion_flags |= ION_FLAG_MAY_HWRENDER;
	}

	if (usage & GRALLOC_USAGE_NOZEROED)
	{
		*ion_flags |= ION_FLAG_NOZEROED;
	}

	/* TODO: does not seem to be used anymore. But check again to make sure */
#ifdef GRALLOC_PROTECTED_ION_FLAG_FOR_CAMERA_RESERVED
	if (usage & GRALLOC_USAGE_CAMERA_RESERVED)
	{
		*ion_flags |= ION_FLAG_PROTECTED;
	}
#endif
	// DRM or Secure Camera
	if (usage & (GRALLOC_USAGE_PROTECTED | GRALLOC_USAGE_SECURE_CAMERA_RESERVED))
	{
		/* W/A to Android R Camera vts_r5. (W/A requested by Visual S/W group MCD) */
		if(!(usage & GRALLOC_USAGE_CAMERA_RESERVED))
		{
			*ion_flags |= ION_FLAG_PROTECTED;
		}
	}

	/* TODO: used for exynos3830. Add this as an option to Android.bp */
#if defined(GRALLOC_SCALER_WFD) && GRALLOC_SCALER_WFD == 1
	if (usage & GRALLOC_USAGE_PRIVATE_NONSECURE && usage & GRALLOC_USAGE_HW_COMPOSER)
	{
		*ion_flags |= ION_FLAG_PROTECTED;
	}
#endif
}

static unsigned int select_heap_mask(uint64_t usage)
{
	unsigned int heap_mask;
	if (usage & GRALLOC_USAGE_PROTECTED)
	{
		if (usage & GRALLOC_USAGE_PRIVATE_NONSECURE)
		{
			heap_mask = EXYNOS_ION_HEAP_SYSTEM_MASK;
		}
		else if (usage & GRALLOC_USAGE_CAMERA_RESERVED)
		{
			/* W/A to Android R Camera vts_r5. (W/A requested by Visual S/W group MCD) */
			heap_mask = EXYNOS_ION_HEAP_SYSTEM_MASK;
		}
		else if (usage & GRALLOC_USAGE_SECURE_CAMERA_RESERVED)
		{
			heap_mask = EXYNOS_ION_HEAP_SECURE_CAMERA_MASK;
		}
		else if (usage & GRALLOC_USAGE_VIDEO_EXT)
		{
			heap_mask = EXYNOS_ION_HEAP_VIDEO_STREAM_MASK;
		}
		else if ((usage & GRALLOC_USAGE_HW_COMPOSER) &&
			!(usage & GRALLOC_USAGE_HW_TEXTURE) &&
			!(usage & GRALLOC_USAGE_HW_RENDER))
		{
			heap_mask = EXYNOS_ION_HEAP_VIDEO_SCALER_MASK;
		}
		else
		{
			heap_mask = EXYNOS_ION_HEAP_VIDEO_FRAME_MASK;
		}
	}
	/* TODO: used for exynos3830. Add this as a an option to Android.bp */
#if defined(GRALLOC_SCALER_WFD) && GRALLOC_SCALER_WFD == 1
	else if (usage & GRALLOC_USAGE_PRIVATE_NONSECURE && usage & GRALLOC_USAGE_HW_COMPOSER)
	{
		heap_mask = EXYNOS_ION_HEAP_EXT_UI_MASK;
	}
#endif
	else if (usage & GRALLOC_USAGE_CAMERA_RESERVED)
	{
		heap_mask = EXYNOS_ION_HEAP_CAMERA_MASK;
	}
	else if (usage & GRALLOC_USAGE_SECURE_CAMERA_RESERVED)
	{
		heap_mask = EXYNOS_ION_HEAP_SECURE_CAMERA_MASK;
	}
	else
	{
		heap_mask = EXYNOS_ION_HEAP_SYSTEM_MASK;
	}

	return heap_mask;
}

int ion_device::alloc_from_ion_heap(uint64_t usage, size_t size, unsigned int flags, int *min_pgsz)
{
	int shared_fd = -1;
	int ret = -1;

	/* TODO: remove min_pgsz? I don't think this is useful on Exynos */
	if (ion_client < 0 ||
	    size <= 0 ||
	    min_pgsz == NULL)
	{
		return -1;
	}

	unsigned int heap_mask = select_heap_mask(usage);

	shared_fd = exynos_ion_alloc(ion_client, size, heap_mask, flags);

	*min_pgsz = SZ_4K;

	return shared_fd;
}

int ion_device::open_and_query_ion()
{
	int ret = -1;

	if (ion_client >= 0)
	{
		MALI_GRALLOC_LOGW("ION device already open");
		return 0;
	}

	ion_client = exynos_ion_open();
	if (ion_client < 0)
	{
		MALI_GRALLOC_LOGE("ion_open failed with %s", strerror(errno));
		return -1;
	}

	return 0;
}

static int mali_gralloc_ion_sync(const private_handle_t * const hnd,
                                       const bool read,
                                       const bool write,
                                       const bool start)
{
	if (hnd == nullptr || hnd->fd_count <= 0 || hnd->fd_count > MAX_PLANES)
		return -EINVAL;

	int direction = (read ? ION_SYNC_READ : 0) | (write ? ION_SYNC_WRITE : 0);
	if (!direction)
		return 0;

	ion_device *dev = ion_device::get();
	if (!dev)
		return -ENODEV;

	for (int idx = 0; idx < hnd->fd_count; idx++)
	{
		if (hnd->fds[idx] < 0)
			return -EINVAL;
	}

	int first_error = 0;
	for (int idx = 0; idx < hnd->fd_count; idx++)
	{
		int ret = start ? exynos_ion_sync_start(dev->client(), hnd->fds[idx], direction)
		                : exynos_ion_sync_end(dev->client(), hnd->fds[idx], direction);
		if (ret == 0)
			continue;

		if (!first_error)
			first_error = ret < 0 ? ret : -EIO;
		if (start)
		{
			while (idx > 0)
			{
				--idx;
				if (exynos_ion_sync_end(dev->client(), hnd->fds[idx], direction) != 0)
					MALI_GRALLOC_LOGE("Failed to unwind CPU access for fd %d", hnd->fds[idx]);
			}
			break;
		}
	}

	return first_error;
}


/*
 * Signal start of CPU access to the DMABUF exported from ION.
 *
 * @param hnd   [in]    Buffer handle
 * @param read  [in]    Flag indicating CPU read access to memory
 * @param write [in]    Flag indicating CPU write access to memory
 *
 * @return              0 in case of success
 *                      errno for all error cases
 */
int mali_gralloc_ion_sync_start(const private_handle_t * const hnd,
                                const bool read,
                                const bool write)
{
	return mali_gralloc_ion_sync(hnd, read, write, true);
}


/*
 * Signal end of CPU access to the DMABUF exported from ION.
 *
 * @param hnd   [in]    Buffer handle
 * @param read  [in]    Flag indicating CPU read access to memory
 * @param write [in]    Flag indicating CPU write access to memory
 *
 * @return              0 in case of success
 *                      errno for all error cases
 */
int mali_gralloc_ion_sync_end(const private_handle_t * const hnd,
                              const bool read,
                              const bool write)
{
	return mali_gralloc_ion_sync(hnd, read, write, false);
}


/* Each handle retains its own mapping and END state. Across aliases in
 * this process, serialize CPU access to the same DMA-BUF backing. */
using CpuBacking = std::pair<dev_t, ino_t>;
struct CpuAccessState;
static std::mutex &cpu_backing_lock = *new std::mutex;
static auto &cpu_backing_owners = *new std::map<CpuBacking, std::map<CpuAccessState *, int>>;
struct CpuAccessState
{
	std::mutex lock;
	unsigned int planes = 0;
	int direction = 0;
	unsigned int readers = 0;
	bool active = false;
	bool quarantined = false;
	std::vector<CpuBacking> backing;
};

/* Caller holds the per-handle state lock. Reserve all unique backing
 * objects atomically before issuing any START. FD numbers are not identity.
 * Distinct imports may read concurrently, but a writer must have exclusive
 * ownership. Pending cleanup blocks new access even for a reader.
 */
static int reserve_cpu_backing(const private_handle_t *hnd, CpuAccessState &state,
                               int direction)
{
	std::vector<CpuBacking> keys;
	for (int i = 0; i < hnd->fd_count; ++i) {
		struct stat st = {};
		if (fstat(hnd->fds[i], &st) != 0)
			return -errno;
		keys.emplace_back(st.st_dev, st.st_ino);
	}
	std::lock_guard<std::mutex> guard(cpu_backing_lock);
	for (const auto &key : keys) {
		auto it = cpu_backing_owners.find(key);
		if (it == cpu_backing_owners.end())
			continue;
		for (const auto &owner : it->second)
			if (owner.first != &state &&
			    (owner.second != ION_SYNC_READ || direction != ION_SYNC_READ))
				return -EBUSY;
	}
	for (const auto &key : keys)
		cpu_backing_owners[key][&state] = direction;
	state.backing = std::move(keys);
	return 0;
}

static void release_cpu_backing(CpuAccessState &state)
{
	std::lock_guard<std::mutex> guard(cpu_backing_lock);
	for (const auto &key : state.backing) {
		auto it = cpu_backing_owners.find(key);
		if (it != cpu_backing_owners.end()) {
			it->second.erase(&state);
			if (it->second.empty())
				cpu_backing_owners.erase(it);
		}
	}
	state.backing.clear();
	state.quarantined = false;
}

static void set_cpu_backing_direction(CpuAccessState &state, int direction)
{
	std::lock_guard<std::mutex> guard(cpu_backing_lock);
	for (const auto &key : state.backing) {
		auto it = cpu_backing_owners.find(key);
		if (it == cpu_backing_owners.end())
			continue;
		auto owner = it->second.find(&state);
		if (owner != it->second.end())
			owner->second = direction;
	}
}

static void quarantine_cpu_backing(CpuAccessState &state)
{
	set_cpu_backing_direction(state, ION_SYNC_WRITE);
	state.quarantined = true;
}

/* Mapper clients may release handles from static destructors. */
static std::mutex &cpu_access_registry_lock = *new std::mutex;
static auto &cpu_access_registry =
	*new std::map<const private_handle_t *, std::shared_ptr<CpuAccessState>>;

static std::shared_ptr<CpuAccessState> get_cpu_access(const private_handle_t *hnd)
{
	std::lock_guard<std::mutex> guard(cpu_access_registry_lock);
	auto &state = cpu_access_registry[hnd];
	if (!state)
		state = std::make_shared<CpuAccessState>();
	return state;
}

static int finish_cpu_access(private_handle_t *hnd, CpuAccessState &state, int client)
{
	int first_error = 0;
	for (int i = 0; i < hnd->fd_count; ++i)
	{
		const unsigned int bit = 1U << i;
		if (!(state.planes & bit))
			continue;
		const int ret = exynos_ion_sync_end(client, hnd->fds[i], state.direction);
		if (ret == 0)
			state.planes &= ~bit;
		else if (!first_error)
			first_error = ret < 0 ? ret : -EIO;
	}
	if (!state.planes)
	{
		release_cpu_backing(state);
		state.active = false;
		state.readers = 0;
		state.direction = 0;
		hnd->cpu_read = 0;
		hnd->cpu_write = 0;
	} else if (first_error) {
		quarantine_cpu_backing(state);
	}
	return first_error;
}

int mali_gralloc_ion_cpu_access(private_handle_t *hnd, bool read, bool write, bool start)
{
	if (!hnd || hnd->fd_count <= 0 || hnd->fd_count > MAX_PLANES)
		return -EINVAL;
	for (int i = 0; i < hnd->fd_count; ++i)
		if (hnd->fds[i] < 0)
			return -EINVAL;
	auto state = get_cpu_access(hnd);
	std::lock_guard<std::mutex> guard(state->lock);
	const int direction = (read ? ION_SYNC_READ : 0) | (write ? ION_SYNC_WRITE : 0);
	if (start && state->active)
	{
		if (state->quarantined || state->direction != ION_SYNC_READ || direction != ION_SYNC_READ ||
		    state->readers == UINT_MAX || state->readers == 0 ||
		    state->planes != ((1U << hnd->fd_count) - 1))
			return -EBUSY;
		++state->readers;
		return 0;
	}
	if (!start && state->readers > 1)
	{
		--state->readers;
		return 0;
	}
	if (!start && !state->planes)
	{
		release_cpu_backing(*state);
		state->active = false;
		state->readers = 0;
		state->direction = 0;
		hnd->cpu_read = 0;
		hnd->cpu_write = 0;
		return 0;
	}
	if (start && !direction)
		return -EINVAL;
	ion_device *dev = ion_device::get();
	if (!dev)
		return -ENODEV;
	if (state->planes)
	{
		state->active = false;
		state->readers = 0;
		const int ret = finish_cpu_access(hnd, *state, dev->client());
		if (ret || !start)
			return ret;
	}
	if (!start)
		return 0;
	const int backing_status = reserve_cpu_backing(hnd, *state, direction);
	if (backing_status)
		return backing_status;
	state->direction = direction;
	for (int i = 0; i < hnd->fd_count; ++i)
	{
		const int ret = exynos_ion_sync_start(dev->client(), hnd->fds[i], direction);
		if (ret)
		{
			if (finish_cpu_access(hnd, *state, dev->client()))
				MALI_GRALLOC_LOGE("CPU access rollback incomplete for %p", hnd);
			return ret < 0 ? ret : -EIO;
		}
		state->planes |= 1U << i;
	}
	state->active = true;
	state->readers = direction == ION_SYNC_READ ? 1 : 0;
	hnd->cpu_read = read;
	hnd->cpu_write = write;
	return 0;
}

// Refresh cache ownership without ending the client's logical mapper lock.
// Each END is paired with START in the original direction; a failed START
// remains absent from the plane mask so unlock never ends it twice.
int mali_gralloc_ion_refresh_cpu_access(private_handle_t *hnd)
{
	if (!hnd || hnd->fd_count <= 0 || hnd->fd_count > MAX_PLANES)
		return -EINVAL;
	for (int i = 0; i < hnd->fd_count; ++i)
		if (hnd->fds[i] < 0)
			return -EINVAL;
	auto state = get_cpu_access(hnd);
	std::lock_guard<std::mutex> guard(state->lock);
	if (!state->active || !state->direction)
		return -EINVAL;
	// Do not change cache ownership while other local readers are active.
	if (state->readers > 1)
		return -EBUSY;
	ion_device *dev = ion_device::get();
	if (!dev)
		return -ENODEV;
	// A refresh performs END/START, so it must exclude alias readers
	// as well as writers throughout the cache transition.
	const int backing_status = reserve_cpu_backing(hnd, *state, ION_SYNC_WRITE);
	if (backing_status)
		return backing_status;
	int first_error = 0;
	for (int i = 0; i < hnd->fd_count; ++i)
	{
		const unsigned int bit = 1U << i;
		if (!(state->planes & bit))
			continue;
		const int ret = exynos_ion_sync_end(dev->client(), hnd->fds[i], state->direction);
		if (!ret)
			state->planes &= ~bit;
		else if (!first_error)
			first_error = ret < 0 ? ret : -EIO;
	}
	// Restore ownership even after a partial END failure.
	for (int i = 0; i < hnd->fd_count; ++i)
	{
		const unsigned int bit = 1U << i;
		if (state->planes & bit)
			continue;
		const int ret = exynos_ion_sync_start(dev->client(), hnd->fds[i], state->direction);
		if (!ret)
			state->planes |= bit;
		else if (!first_error)
			first_error = ret < 0 ? ret : -EIO;
	}
	if (first_error)
		quarantine_cpu_backing(*state);
	else {
		set_cpu_backing_direction(*state, state->direction);
		state->quarantined = false;
	}
	return first_error;
}

bool mali_gralloc_ion_cpu_access_active(const private_handle_t *hnd)
{
	std::shared_ptr<CpuAccessState> state;
	{
		std::lock_guard<std::mutex> guard(cpu_access_registry_lock);
		auto it = cpu_access_registry.find(hnd);
		if (it == cpu_access_registry.end())
			return false;
		state = it->second;
	}
	std::lock_guard<std::mutex> guard(state->lock);
	return state->active;
}

/* Called with an exclusive mapper registration (no outstanding leases).
 * A failed START rollback can leave pending ENDs without a logical lock.
 * Retry those ENDs before discarding the handle and its DMA-BUF references.
 */
int mali_gralloc_ion_prepare_free(private_handle_t *hnd)
{
	std::shared_ptr<CpuAccessState> state;
	{
		std::lock_guard<std::mutex> guard(cpu_access_registry_lock);
		auto it = cpu_access_registry.find(hnd);
		if (it == cpu_access_registry.end())
			return 0;
		state = it->second;
	}
	std::lock_guard<std::mutex> guard(state->lock);
	if (state->active)
		return -EBUSY;
	if (!state->planes)
		return 0;
	ion_device *dev = ion_device::get();
	if (!dev)
		return -ENODEV;
	return finish_cpu_access(hnd, *state, dev->client());
}

static void forget_cpu_access(private_handle_t *hnd)
{
	std::shared_ptr<CpuAccessState> state;
	{
		std::lock_guard<std::mutex> guard(cpu_access_registry_lock);
		auto it = cpu_access_registry.find(hnd);
		if (it == cpu_access_registry.end())
			return;
		state = it->second;
		cpu_access_registry.erase(it);
	}
	std::lock_guard<std::mutex> guard(state->lock);
	if (state->planes)
	{
		ion_device *dev = ion_device::get();
		if (!dev || finish_cpu_access(hnd, *state, dev->client()))
			MALI_GRALLOC_LOGE("CPU access cleanup incomplete for %p", hnd);
	}
}

/* Every ION allocation reserves its cleanup record before acquiring FDs.
 * Failed disposal has no client to retry it: retain the exact handle and
 * retry on later allocation calls. No extra fields in the wire ABI.
 */
struct AllocatorCleanupRecord
{
	private_handle_t *handle = nullptr;
	bool pending = false;
	AllocatorCleanupRecord *next = nullptr;
};

static std::mutex &allocator_cleanup_lock = *new std::mutex;
static AllocatorCleanupRecord *allocator_cleanup_records = nullptr;

static int destroy_allocator_handle(private_handle_t *hnd)
{
	int ret = mali_gralloc_ion_unmap(hnd);
	if (ret)
		return ret;
	ret = free_exynos_ion_handles(hnd);
	if (ret)
		return ret;
	if (hnd->attr_base)
	{
		if (munmap(hnd->attr_base, hnd->attr_size) != 0)
			return -errno;
		hnd->attr_base = nullptr;
	}
	for (int i = 0; i < hnd->fd_count; ++i)
	{
		if (hnd->fds[i] >= 0)
			close(hnd->fds[i]);
		hnd->fds[i] = -1;
	}
	gralloc_shared_memory_free(hnd);
	delete hnd;
	return 0;
}

/* Caller holds allocator_cleanup_lock. Never discard a failed record. */
static bool retry_allocator_cleanup_locked()
{
	bool drained = true;
	for (auto **link = &allocator_cleanup_records; *link;)
	{
		auto *record = *link;
		if (record->pending)
		{
			if (destroy_allocator_handle(record->handle) == 0)
			{
				*link = record->next;
				delete record;
				continue;
			}
			drained = false;
		}
		link = &record->next;
	}
	return drained;
}

int mali_gralloc_ion_free(private_handle_t *hnd)
{
	std::lock_guard<std::mutex> guard(allocator_cleanup_lock);
	/* Do not retry this handle through the list before checking ownership. */
	for (auto **link = &allocator_cleanup_records; *link; link = &(*link)->next)
	{
		auto *record = *link;
		if (record->handle != hnd)
			continue;
		if (record->pending)
			return -EINVAL;
		const int ret = destroy_allocator_handle(hnd);
		if (ret)
		{
			record->pending = true;
			MALI_GRALLOC_LOGE("Retaining allocator buffer %p for cleanup retry: %d", hnd, ret);
		}
		else
		{
			*link = record->next;
			delete record;
		}
		/* Ownership was consumed, even if physical cleanup was deferred. */
		return 0;
	}
	/* Untracked legacy callers retain ownership on failure. */
	return destroy_allocator_handle(hnd);
}

static void mali_gralloc_ion_free_internal(buffer_handle_t * const pHandle,
                                           const uint32_t num_hnds)
{
	for (uint32_t i = 0; i < num_hnds; i++)
	{
		if (pHandle[i] != NULL)
		{
			auto *hnd = const_cast<private_handle_t *>(
			    reinterpret_cast<const private_handle_t *>(pHandle[i]));
			/* These handles have preallocated ownership records. */
			if (mali_gralloc_ion_free(hnd) == 0)
				pHandle[i] = nullptr;
		}
	}
}

int mali_gralloc_ion_allocate_attr(private_handle_t *hnd)
{
	ion_device *dev = ion_device::get();
	if (!dev)
	{
		return -1;
	}

	int idx = hnd->get_share_attr_fd_index();
	if (idx < 0)
	{
		/* return undefined share_attr index */
		MALI_GRALLOC_LOGE("failed to get share_attr_fd_index from private_handle");
		return -1;
	}
	int ion_flags = 0;
	int min_pgsz;
	uint64_t usage = GRALLOC_USAGE_SW_READ_OFTEN | GRALLOC_USAGE_SW_WRITE_OFTEN;

	ion_flags = ION_FLAG_CACHED;

	hnd->fds[idx] = dev->alloc_from_ion_heap(usage, hnd->attr_size, ion_flags, &min_pgsz);
	if (hnd->fds[idx] < 0)
	{
		MALI_GRALLOC_LOGE("ion_alloc failed from client ( %d )", dev->client());
		return -1;
	}

	hnd->incr_numfds(1);

	return 0;
}

static inline int createBufferContainer(int *fd, int size, int *containerFd)
{
	int bufferContainerFd = -1;

	if (fd == NULL || size < 1 || containerFd == NULL)
	{
		MALI_GRALLOC_LOGE("invalid parameters. fd(%p), size(%d), containerFd(%p)",
				fd, size, containerFd);
		return -EINVAL;
	}

	bufferContainerFd = dma_buf_merge(fd[0], fd + 1, size - 1);
	if (bufferContainerFd < 0)
	{
		MALI_GRALLOC_LOGE("fail to create Buffer Container. containerFd(%d), size(%d)",
				bufferContainerFd, size);
		return -EINVAL;
	}

	*containerFd = bufferContainerFd;

	return 0;
}

static int allocate_to_container(buffer_descriptor_t *bufDescriptor, uint32_t ion_flags,
		int *min_pgsz, int fd_arr[])
{
	/* TODO: make batch size as BoardConfig option */
#define GRALLOC_HFR_BATCH_SIZE 8
	const int layer_count = GRALLOC_HFR_BATCH_SIZE;
	int hfr_fds[3][layer_count];
	int err = 0;
	int64_t usage = bufDescriptor->consumer_usage | bufDescriptor->producer_usage;

	ion_device *dev = ion_device::get();
	if (!dev)
	{
		return -1;
	}

	memset(hfr_fds, 0xff, sizeof(hfr_fds));

	for (int layer = 0; layer < layer_count; layer++)
	{
		for (int fidx = 0; fidx < bufDescriptor->fd_count; fidx++)
		{
			hfr_fds[fidx][layer] =dev->alloc_from_ion_heap(usage,
					bufDescriptor->alloc_sizes[fidx], ion_flags, min_pgsz);

			if (hfr_fds[fidx][layer] < 0)
			{
				MALI_GRALLOC_LOGE("ion_alloc failed from client ( %d )", dev->client());
				err = hfr_fds[fidx][layer];
				goto finish;
			}
		}
	}


	for (int fidx = 0; fidx < bufDescriptor->fd_count; fidx++)
	{
		err = createBufferContainer(hfr_fds[fidx], layer_count, &fd_arr[fidx]);
		if (err)
		{
			for (int i = 0; i < fidx; i++)
			{
				if (fd_arr[i] >= 0)
				{
					close(fd_arr[i]);
					fd_arr[i] = -1;
				}
			}

			goto finish;
		}
	}

finish:
	/* free single fds to make ref count to 1 */
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < layer_count; j++)
			if (hfr_fds[i][j] >= 0) close(hfr_fds[i][j]);

	return err;
}

#if defined(GRALLOC_INIT_AFBC) && (GRALLOC_INIT_AFBC == 1)
static int init_afbc_layers(unsigned char *cpu_ptr, const buffer_descriptor_t *desc,
                            bool is_multi_plane)
{
	const uint64_t stride = desc->afbc_layer_stride;
	const uint64_t size = desc->alloc_sizes[0];
	if (!cpu_ptr || !stride || !desc->afbc_layers || size > SIZE_MAX ||
	    desc->afbc_layers > size / stride)
		return -EINVAL;

	const plane_info_t *plane_info = desc->plane_info;
	for (uint32_t layer = 0; layer < desc->afbc_layers; ++layer) {
		unsigned char *base = cpu_ptr + layer * stride;
		for (int i = 0; i < MAX_PLANES && (i == 0 || plane_info[i].byte_stride != 0); i++) {
			const auto &plane = plane_info[i];
			if (plane.fd_idx != 0 || plane.offset < 0 ||
			    static_cast<uint64_t>(plane.offset) >= stride ||
			    plane.alloc_width > INT_MAX || plane.alloc_height > INT_MAX)
				return -EINVAL;
			uint64_t end = stride;
			if (i + 1 < MAX_PLANES && plane_info[i + 1].byte_stride != 0) {
				const auto &next = plane_info[i + 1];
				if (next.fd_idx != 0 || next.offset <= plane.offset ||
				    static_cast<uint64_t>(next.offset) >= stride)
					return -EINVAL;
				end = next.offset;
			}
			const int status = init_afbc(base + plane.offset, end - plane.offset,
			                             desc->alloc_format, is_multi_plane,
			                             plane.alloc_width, plane.alloc_height);
			if (status)
				return status;
		}
	}
	return 0;
}
#endif

/*
 *  Allocates ION buffers
 *
 * @param descriptors     [in]    Buffer request descriptors
 * @param numDescriptors  [in]    Number of descriptors
 * @param pHandle         [out]   Handle for each allocated buffer
 * @param shared_backend  [out]   Shared buffers flag
 *
 * @return File handle which can be used for allocation, on success
 *         -1, otherwise.
 */
int mali_gralloc_ion_allocate(const gralloc_buffer_descriptor_t *descriptors,
                              uint32_t numDescriptors, buffer_handle_t *pHandle,
                              bool *shared_backend)
{
	GRALLOC_UNUSED(shared_backend);

	{
		std::lock_guard<std::mutex> guard(allocator_cleanup_lock);
		if (!retry_allocator_cleanup_locked())
			return -EIO;
	}

	static int support_protected = 1;
	unsigned char *cpu_ptr = NULL;
	uint64_t usage;
	uint32_t i, max_buffer_index = 0;
	unsigned int ion_flags = 0;
	int min_pgsz = 0;

	ion_device *dev = ion_device::get();
	if (!dev)
	{
		return -1;
	}

	for (i = 0; i < numDescriptors; i++)
	{
		buffer_descriptor_t *bufDescriptor = (buffer_descriptor_t *)(descriptors[i]);
		unsigned int priv_heap_flag = 0;
		int fds[5] = {-1, -1, -1, -1, -1};
		if (!bufDescriptor || bufDescriptor->fd_count <= 0 ||
		    bufDescriptor->fd_count > MAX_PLANES) {
			mali_gralloc_ion_free_internal(pHandle, i);
			return -EINVAL;
		}
		for (uint32_t plane = 0; plane < bufDescriptor->fd_count; ++plane) {
			if (!bufDescriptor->alloc_sizes[plane] || bufDescriptor->alloc_sizes[plane] > SIZE_MAX) {
				mali_gralloc_ion_free_internal(pHandle, i);
				return -EINVAL;
			}
		}
		std::unique_ptr<AllocatorCleanupRecord> cleanup(new (std::nothrow) AllocatorCleanupRecord);
		if (!cleanup)
		{
			mali_gralloc_ion_free_internal(pHandle, i);
			return -ENOMEM;
		}
		usage = bufDescriptor->consumer_usage | bufDescriptor->producer_usage;

		ion_flags = 0;
		set_ion_flags(usage, &ion_flags);

		/* AFBC header must be initialized, but if the buffer is not zeroed, it can't
		 * be mapped for initialization. So force disable NOZEROED flag if AFBC
		 */
		if (bufDescriptor->alloc_format & MALI_GRALLOC_INTFMT_AFBCENABLE_MASK)
		{
			ion_flags &= ~ION_FLAG_NOZEROED;
		}

		if (usage & GRALLOC_USAGE_HFR_MODE)
		{
			priv_heap_flag |= private_handle_t::PRIV_FLAGS_USES_HFR_MODE;

			if (allocate_to_container(bufDescriptor, ion_flags, &min_pgsz, fds) != 0)
			{
				MALI_GRALLOC_LOGE("allocate to container failed");
				mali_gralloc_ion_free_internal(pHandle, i);
				return -1;
			}
		}
		else
		{
			for (int fidx = 0; fidx < bufDescriptor->fd_count; fidx++)
			{
				fds[fidx] = dev->alloc_from_ion_heap(usage, bufDescriptor->alloc_sizes[fidx], ion_flags, &min_pgsz);

				if (fds[fidx] < 0)
				{
					MALI_GRALLOC_LOGE("ion_alloc failed from client ( %d )", dev->client());

					for (int cidx = 0; cidx < fidx; cidx++)
					{
						close(fds[cidx]);
					}

					/* need to free already allocated memory. not just this one */
					mali_gralloc_ion_free_internal(pHandle, i);

					return -1;
				}
			}
		}

		private_handle_t *hnd = new (std::nothrow) private_handle_t(
		    priv_heap_flag,
		    bufDescriptor->alloc_sizes,
		    bufDescriptor->consumer_usage, bufDescriptor->producer_usage,
		    fds, bufDescriptor->fd_count,
		    bufDescriptor->hal_format, bufDescriptor->alloc_format,
		    bufDescriptor->width, bufDescriptor->height, bufDescriptor->pixel_stride,
		    bufDescriptor->layer_count, bufDescriptor->plane_info);

		if (NULL == hnd)
		{
			MALI_GRALLOC_LOGE("Private handle could not be created for descriptor:%d in non-shared usecase", i);

			/* Close the obtained shared file descriptor for the current handle */
			for (int j = 0; j < bufDescriptor->fd_count; j++)
			{
				close(fds[j]);
			}

			mali_gralloc_ion_free_internal(pHandle, i);
			return -1;
		}

		{
			std::lock_guard<std::mutex> guard(allocator_cleanup_lock);
			cleanup->handle = hnd;
			cleanup->next = allocator_cleanup_records;
			allocator_cleanup_records = cleanup.release();
		}
		pHandle[i] = hnd;
	}

#if defined(GRALLOC_INIT_AFBC) && (GRALLOC_INIT_AFBC == 1)
	for (i = 0; i < numDescriptors; i++)
	{
		buffer_descriptor_t *bufDescriptor = (buffer_descriptor_t *)(descriptors[i]);
		private_handle_t *hnd = (private_handle_t *)(pHandle[i]);

		usage = bufDescriptor->consumer_usage | bufDescriptor->producer_usage;

		if ((bufDescriptor->alloc_format & MALI_GRALLOC_INTFMT_AFBCENABLE_MASK)
			&& !(usage & GRALLOC_USAGE_PROTECTED))
		{
			/* TODO: only map for AFBC buffers */
			cpu_ptr =
			    (unsigned char *)mmap(NULL, bufDescriptor->alloc_sizes[0], PROT_READ | PROT_WRITE, MAP_SHARED, hnd->fds[0], 0);

			if (MAP_FAILED == cpu_ptr)
			{
				MALI_GRALLOC_LOGE("mmap failed from client ( %d ), fd ( %d )", dev->client(), hnd->fds[0]);
				mali_gralloc_ion_free_internal(pHandle, numDescriptors);
				return -1;
			}

			hnd->bases[0] = reinterpret_cast<uintptr_t>(cpu_ptr);
			if (mali_gralloc_ion_cpu_access(hnd, true, true, true) != 0)
			{
				mali_gralloc_ion_free_internal(pHandle, numDescriptors);
				return -1;
			}

			const int init_status = init_afbc_layers(cpu_ptr, bufDescriptor, hnd->is_multi_plane());

			const int sync_status = mali_gralloc_ion_cpu_access(hnd, true, true, false);
			/* Keep both the mapping and pending END ownership on sync failure. */
			const int unmap_status = sync_status ? sync_status : munmap(cpu_ptr, bufDescriptor->alloc_sizes[0]);
			if (!unmap_status)
				hnd->bases[0] = 0;
			if (init_status != 0 || sync_status != 0 || unmap_status != 0)
			{
				mali_gralloc_ion_free_internal(pHandle, numDescriptors);
				return -1;
			}
			forget_cpu_access(hnd);
		}
	}
#endif

	return 0;
}


int mali_gralloc_ion_map(private_handle_t *hnd)
{
	if (!hnd || hnd->fd_count <= 0 || hnd->fd_count > MAX_PLANES)
		return -EINVAL;
	for (int i = 0; i < hnd->fd_count; ++i)
		if (hnd->fds[i] < 0 || !hnd->alloc_sizes[i] || hnd->alloc_sizes[i] > SIZE_MAX)
			return -EINVAL;
	uint64_t usage = hnd->producer_usage | hnd->consumer_usage;

	/* Do not allow cpu access to secure buffers */
	if (usage & (GRALLOC_USAGE_PROTECTED | GRALLOC_USAGE_NOZEROED | GRALLOC_USAGE_SECURE_CAMERA_RESERVED)
			&& !(usage & GRALLOC_USAGE_PRIVATE_NONSECURE))
	{
		return 0;
	}

	/* Do not allow cpu access to HFR buffers */
	if (hnd->flags & private_handle_t::PRIV_FLAGS_USES_HFR_MODE)
	{
		return 0;
	}

#if defined(GRALLOC_SCALER_WFD) && GRALLOC_SCALER_WFD == 1
	// WFD for nacho cannot be mapped
	{
		if (!(usage & GRALLOC_USAGE_PROTECTED) &&
			usage & GRALLOC_USAGE_PRIVATE_NONSECURE &&
			usage & GRALLOC_USAGE_HW_COMPOSER)
		{
			return 0;
		}
	}
#endif

	// DMA-BUF exporters support SEEK_END to report backing allocation size.
	// Validate all known extents before any mapping; keep legacy exporters
	// that do not implement this query on their existing mapping path.
	for (int i = 0; i < hnd->fd_count; ++i) {
		const off64_t size = lseek64(hnd->fds[i], 0, SEEK_END);
		if (size >= 0 && static_cast<uint64_t>(size) < hnd->alloc_sizes[i])
			return -EINVAL;
	}

	for (int fidx = 0; fidx < hnd->fd_count; fidx++) {
		unsigned char *mappedAddress =
			(unsigned char *)mmap(NULL, hnd->alloc_sizes[fidx], PROT_READ | PROT_WRITE,
					MAP_SHARED, hnd->fds[fidx], 0);

		if (MAP_FAILED == mappedAddress)
		{
			int err = errno;
			MALI_GRALLOC_LOGE("mmap( fds[%d]:%d size:%" PRIu64 " ) failed with %s",
					fidx, hnd->fds[fidx], hnd->alloc_sizes[fidx], strerror(err));
			hnd->dump("map fail");

			for (int cidx = 0; cidx < fidx; cidx++)
			{
				if (munmap((void*)hnd->bases[cidx], hnd->alloc_sizes[cidx]) == 0)
					hnd->bases[cidx] = 0;
				else
					MALI_GRALLOC_LOGE("Failed to roll back mapping %d for %p", cidx, hnd);
			}

			return -err;
		}

		hnd->bases[fidx] = uintptr_t(mappedAddress);
	}

	return 0;
}

int import_exynos_ion_handles(private_handle_t *hnd)
{
	if (!hnd || hnd->fd_count <= 0 || hnd->fd_count > MAX_PLANES)
		return -EINVAL;
	for (int idx = 0; idx < hnd->fd_count; idx++)
		if (hnd->fds[idx] < 0 || hnd->ion_handles[idx])
			return -EINVAL;
	if (hnd->attr_ion_handle)
		return -EINVAL;

	int retval = 0;
	ion_device *dev = ion_device::get();
	if (!dev)
		return -ENODEV;
	int attr_fd = hnd->get_share_attr_fd();

	for (int idx = 0; idx < hnd->fd_count; idx++)
	{
		if (hnd->fds[idx] >= 0)
		{
			int imported = 0;
			retval = exynos_ion_import_handle(dev->client(), hnd->fds[idx], &imported);
			if (retval)
			{
				MALI_GRALLOC_LOGE("error importing ion_handle. ion_client(%d), ion_handle[%d](%d) format(%#" PRIx64 ")",
				     dev->client(), idx, hnd->ion_handles[idx], hnd->alloc_format);
				hnd->dump(__func__);
				goto error;
			}
			hnd->ion_handles[idx] = imported;
		}
	}

	if (attr_fd >= 0)
	{
		int imported = 0;
		retval = exynos_ion_import_handle(dev->client(), attr_fd, &imported);
		if (retval)
		{
			MALI_GRALLOC_LOGE("error importing attr_ion_handle. ion_client(%d), attr_ion_handle(%d)",
			     dev->client(), hnd->attr_ion_handle);
			hnd->dump(__func__);
			goto error;
		}
		hnd->attr_ion_handle = imported;
	}

	return retval;

error:
	free_exynos_ion_handles(hnd);

	return retval;
}

int free_exynos_ion_handles(private_handle_t *hnd)
{
	if (!hnd || hnd->fd_count <= 0 || hnd->fd_count > MAX_PLANES)
		return -EINVAL;
	bool has_handles = hnd->attr_ion_handle != 0;
	for (int idx = 0; idx < hnd->fd_count; idx++)
		has_handles |= hnd->ion_handles[idx] != 0;
	if (!has_handles)
		return 0;
	ion_device *dev = ion_device::get();
	if (!dev)
		return -ENODEV;
	int status = 0;

	for (int idx = 0; idx < hnd->fd_count; idx++)
	{
		if (hnd->ion_handles[idx])
		{
			if (exynos_ion_free_handle(dev->client(), hnd->ion_handles[idx]))
			{
				MALI_GRALLOC_LOGE("error freeing ion_handle. ion_client(%d), ion_handle[%d](%d) format(%#" PRIx64 ")",
				     dev->client(), idx, hnd->ion_handles[idx], hnd->alloc_format);
				hnd->dump(__func__);
				status = -EIO;
			}
			else
			{
				hnd->ion_handles[idx] = 0;
			}
		}
	}

	if (hnd->attr_ion_handle)
	{
		if (exynos_ion_free_handle(dev->client(), hnd->attr_ion_handle))
		{
			MALI_GRALLOC_LOGE("error freeing attr_ion_handle. ion_client(%d), attr_ion_handle(%d)",
			     dev->client(), hnd->attr_ion_handle);
			hnd->dump(__func__);
			status = -EIO;
		}
		else
		{
			hnd->attr_ion_handle = 0;
		}
	}
	return status;
}


int mali_gralloc_ion_unmap(private_handle_t *hnd)
{
	int status = mali_gralloc_ion_prepare_free(hnd);
	if (status)
		return status;
	forget_cpu_access(hnd);
	for (int i = 0; i < hnd->fd_count; i++)
	{
		int err = 0;
		if (hnd->bases[i])
		{
			err = munmap((void*)hnd->bases[i], hnd->alloc_sizes[i]);
		}

		if (err)
		{
			if (!status)
				status = -errno;
			MALI_GRALLOC_LOGE("Could not munmap base:%p size:%" PRIu64 " '%s'",
					(void*)hnd->bases[i], hnd->alloc_sizes[i], strerror(errno));
		}
		else
		{
			hnd->bases[i] = 0;
		}
	}

	hnd->cpu_read = 0;
	hnd->cpu_write = 0;
	return status;
}

void mali_gralloc_ion_close(void)
{
	ion_device::close();
}

