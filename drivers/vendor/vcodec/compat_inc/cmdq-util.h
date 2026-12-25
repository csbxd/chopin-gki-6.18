#pragma once
#include "chopin_vcodec_compat.h"
#define cmdq_trace_ex_begin(fmt, ...) do { } while (0)
#define cmdq_trace_ex_end() do { } while (0)
#define cmdq_trace_begin(fmt, ...) do { } while (0)
#define cmdq_trace_end() do { } while (0)
#define cmdq_msg(fmt, ...) pr_info("[cmdq] " fmt "\n", ##__VA_ARGS__)
#define cmdq_log(fmt, ...) pr_debug("[cmdq] " fmt "\n", ##__VA_ARGS__)
#define cmdq_err(fmt, ...) pr_err("[cmdq] " fmt "\n", ##__VA_ARGS__)
#define cmdq_dump(fmt, ...) pr_info("[cmdq] " fmt "\n", ##__VA_ARGS__)
