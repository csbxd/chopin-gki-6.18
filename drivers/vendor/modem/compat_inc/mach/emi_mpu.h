#pragma once
#include "chopin_modem_compat.h"
struct emimpu_region_t { unsigned long long start; unsigned long long end; unsigned int rg_num; unsigned int apc[16]; };
#define FORBIDDEN 3
#define NO_PROTECTION 0
#define SET_ACCESS_PERMISSION(apc, lock, d15, d14, d13, d12, d11, d10, d9, d8, d7, d6, d5, d4, d3, d2, d1, d0) do { } while (0)
