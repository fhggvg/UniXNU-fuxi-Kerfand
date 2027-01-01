#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the scheduler lease-window helper from the XNU patch on the host."""
import os
from pathlib import Path
import subprocess
import tempfile


PATCH = Path(__file__).resolve().parents[2] / 'patches/xnu/fuxi-edge-prime-cpu.patch'
SOURCE = '\n'.join(line[1:] for line in PATCH.read_text().splitlines()
                   if line.startswith('+') and not line.startswith('+++'))
SIGNATURE = 'static inline bool\nsheng_sched_gpu_render_window('
HELPER = SOURCE.split(SIGNATURE, 1)[1].split('\n}', 1)[0]

PRELUDE = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>

static bool sheng_edge_gpu_render_boost;
static _Atomic uint64_t sheng_gpu_render_max_expire;
static uint64_t current_time, refresh, reads;

static uint64_t mach_absolute_time(void)
{
    ++reads;
    if (refresh != 0) {
        atomic_store_explicit(&sheng_gpu_render_max_expire, refresh, memory_order_release);
    }
    return current_time;
}

#define os_atomic_load(p, order) atomic_load_explicit((p), memory_order_ ## order)
#define os_atomic_cmpxchg(p, previous, value, order) __extension__ ({ \
    uint64_t expected = (previous); \
    atomic_compare_exchange_strong_explicit((p), &expected, (value), memory_order_ ## order, memory_order_relaxed); \
})
'''

TEST = r'''
int main(void)
{
    uint64_t now = 42;
    atomic_store(&sheng_gpu_render_max_expire, 100);
    assert(!sheng_sched_gpu_render_window(&now) && now == 42 && reads == 0);

    sheng_edge_gpu_render_boost = true;
    atomic_store(&sheng_gpu_render_max_expire, 0);
    assert(!sheng_sched_gpu_render_window(&now) && now == 42 && reads == 0);

    atomic_store(&sheng_gpu_render_max_expire, 100);
    current_time = 99;
    assert(sheng_sched_gpu_render_window(&now) && now == 99 && reads == 1);
    assert(atomic_load(&sheng_gpu_render_max_expire) == 100);

    current_time = 100;
    assert(!sheng_sched_gpu_render_window(&now) && now == 100 && reads == 2);
    assert(atomic_load(&sheng_gpu_render_max_expire) == 0);
    for (int i = 0; i < 100000; ++i) {
        assert(!sheng_sched_gpu_render_window(&now));
    }
    assert(reads == 2);

    atomic_store(&sheng_gpu_render_max_expire, 100);
    // Interleave a writer after the expiry load and before the reader's CAS.
    refresh = 200;
    assert(!sheng_sched_gpu_render_window(&now) && reads == 3);
    assert(atomic_load(&sheng_gpu_render_max_expire) == 200);
    refresh = 0;
    assert(sheng_sched_gpu_render_window(&now) && reads == 4);
    puts("PASS: disabled, empty, active, expiry boundary, repeated idle, interleaved refresh");
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix='fuxi-render-lease-') as tmp:
        src = Path(tmp) / 'test.c'
        exe = Path(tmp) / 'test'
        src.write_text(PRELUDE + SIGNATURE + HELPER + '\n}\n' + TEST)
        subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-O1', '-g',
                        '-fsanitize=address,undefined', '-Wall', '-Wextra', '-Werror',
                        src, '-o', exe], check=True)
        subprocess.run([exe], check=True)


if __name__ == '__main__':
    main()
