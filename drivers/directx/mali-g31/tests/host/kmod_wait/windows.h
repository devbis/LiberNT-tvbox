/*
 * PROJECT:     LiberNT Mali-G31 user-mode support
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The Win32 calls of pan_d3dkmt_kmod.c for its host test
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <sched.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

typedef uint32_t DWORD;
typedef uint32_t ULONG, *PULONG;
typedef int LONG;
typedef int BOOLEAN;
typedef void *HMODULE;
typedef union { long long QuadPart; } LARGE_INTEGER;

#define NTAPI
#ifndef TRUE
#define TRUE 1
#endif

static inline DWORD GetCurrentThreadId(void) { return 1; }
static inline HMODULE GetModuleHandleA(const char *name) { (void)name; return NULL; }
static inline void *GetProcAddress(HMODULE module, const char *name) { (void)module, (void)name; return NULL; }
static inline void SwitchToThread(void) { sched_yield(); }
static inline void Sleep(DWORD ms) { (void)ms; }
static inline int QueryPerformanceFrequency(LARGE_INTEGER *value) { value->QuadPart = 1000000000; return 1; }
static inline int QueryPerformanceCounter(LARGE_INTEGER *value) { value->QuadPart = 1; return 1; }
