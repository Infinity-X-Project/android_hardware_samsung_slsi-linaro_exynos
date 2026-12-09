/*
 * Copyright (C) 2020 ARM Limited. All rights reserved.
 *
 * Copyright 2016 The Android Open Source Project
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

#include "RegisteredHandlePool.h"

bool RegisteredHandlePool::add(buffer_handle_t bufferHandle)
{
    std::lock_guard<std::mutex> lock(mutex);
    // The pool owns registration, not the allocation; freeBuffer releases it.
    return bufPool.emplace(bufferHandle, Entry{Lease(bufferHandle, [](buffer_handle_t) {}), false}).second;
}

native_handle_t* RegisteredHandlePool::remove(void* buffer,
        const std::function<bool(buffer_handle_t)> &prepare,
        const std::function<bool(buffer_handle_t)> &release)
{
    auto bufferHandle = static_cast<native_handle_t*>(buffer);
    std::lock_guard<std::mutex> lock(mutex);
    auto it = bufPool.find(bufferHandle);
    if (it == bufPool.end() || it->second.lease.use_count() != 1)
        return nullptr;
    if (!it->second.retiring) {
        if (!prepare(bufferHandle))
            return nullptr;
        // After teardown starts, a failed release may have unmapped some
        // planes. Keep the registration for freeBuffer retry, not access.
        it->second.retiring = true;
    }
    if (!release(bufferHandle))
        return nullptr;
    bufPool.erase(it);
    return bufferHandle;
}

RegisteredHandlePool::Lease RegisteredHandlePool::get(const void* buffer)
{
    auto bufferHandle = static_cast<buffer_handle_t>(buffer);
    std::lock_guard<std::mutex> lock(mutex);
    auto it = bufPool.find(bufferHandle);
    return it == bufPool.end() || it->second.retiring ? Lease{} : it->second.lease;
}

void RegisteredHandlePool::for_each(std::function<void(const buffer_handle_t &)> fn)
{
    std::vector<Lease> snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex);
        snapshot.reserve(bufPool.size());
        for (const auto &entry : bufPool)
            if (!entry.second.retiring)
                snapshot.push_back(entry.second.lease);
    }
    for (const auto &lease : snapshot)
        fn(lease.get());
}
