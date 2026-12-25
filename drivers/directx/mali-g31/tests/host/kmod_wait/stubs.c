/*
 * PROJECT:     LiberNT Mali-G31 user-mode support
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Symbols that kmod_wait_test links but must never call
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stdlib.h>

char panfrost_kmod_ops[1024], panthor_kmod_ops[1024];
unsigned pan_trace_categories;

#define STUB(name) void name(void) { abort(); }

STUB(debug_get_flags_option)
STUB(malikmt_adapter_luid)
STUB(malikmt_bo_adopt_runtime)
STUB(malikmt_bo_create_dwm_shared)
STUB(malikmt_bo_create_runtime)
STUB(malikmt_bo_open_shared)
STUB(malikmt_bo_set_runtime_resource)
STUB(malikmt_context)
STUB(malikmt_open)
STUB(malikmt_open_umd)
STUB(malikmt_perf_dump)
STUB(malikmt_perf_start)
STUB(malikmt_perf_stop)
STUB(pan_query_core_id_range)
STUB(pan_query_l2_slices)
STUB(pan_query_perf_counter_per_block)
STUB(parse_debug_string)
STUB(u_printf_length)
STUB(util_cache_granularity)
STUB(util_flush_inval_range_no_fence)
STUB(util_flush_range_no_fence)
STUB(util_get_process_name)
STUB(util_post_flush_inval_fence)
STUB(util_pre_flush_fence)
