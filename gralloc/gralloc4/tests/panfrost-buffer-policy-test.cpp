// SPDX-License-Identifier: Apache-2.0
#include <assert.h>
#include <stdlib.h>
#include <unistd.h>
#include "PanfrostBufferPolicy.h"

static int temporary()
{
    char path[] = "/tmp/panfrost-plane-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(unlink(path) == 0);
    return fd;
}

int main()
{
    uint64_t sizes[3] = {};
    uint64_t alloc[3] = {4096, 4096, 4096};
    PanfrostWirePlane semi[3] = {{0, 64, 64, 32}, {0, 64, 64, 16}, {}};
    assert(panfrost_rebuild_yuv({2, 2, false}, 2, 2, 1, alloc, semi, sizes));
    assert(sizes[0] == 2048 && sizes[1] == 1024);
    semi[0].stride = semi[0].width = semi[1].stride = semi[1].width = 63;
    assert(!panfrost_rebuild_yuv({2, 2, false}, 2, 2, 1, alloc, semi, sizes));
    PanfrostWirePlane planar[3] = {{0, 64, 64, 32}, {0, 32, 32, 16}, {0, 32, 32, 16}};
    assert(panfrost_rebuild_yuv({3, 3, false}, 3, 3, 1, alloc, planar, sizes));
    planar[2].height = 17;
    assert(!panfrost_rebuild_yuv({3, 3, false}, 3, 3, 1, alloc, planar, sizes));
    PanfrostWirePlane spn[3] = {{0, 64, 64, 32}, {2304, 64, 64, 16}, {}};
    assert(panfrost_rebuild_yuv({2, 1, true}, 1, 2, 1, alloc, spn, sizes));
    assert(sizes[0] == 2304 && sizes[1] == 1280);
    int fds[3] = {temporary(), temporary(), temporary()};
    int attr = temporary();
    assert(panfrost_distinct_backing(fds, 3, attr));
    assert(panfrost_distinct_backing(fds, 1, attr));
    assert(!panfrost_distinct_backing(fds, 1, fds[0]));
    assert(!panfrost_distinct_backing(fds, 4, attr));
    int alias = dup(fds[0]);
    assert(alias >= 0);
    int aliases[2] = {fds[0], alias};
    assert(!panfrost_distinct_backing(aliases, 2, attr));
    assert(!panfrost_distinct_backing(fds, 1, alias));
    close(alias);
    for (int fd : fds) close(fd);
    close(attr);
    return 0;
}
