/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Read the macOS C library headers before the Windows names are defined
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

/* The BSD types that winsock2.h declares too */
#define fd_set HostFdSet
#define select HostSelect
#define timeval HostTimeval
#define u_long HostULong

/* ucontext.h needs this name, which must not narrow what the other headers declare */
#include <sys/cdefs.h>
#define _XOPEN_SOURCE
#include <ucontext.h>
#undef _XOPEN_SOURCE

/* With a 16-bit wchar_t these headers poison the wide string routines, which hostrt.c provides */
#pragma push_macro("__WCHAR_MAX__")
#undef __WCHAR_MAX__
#define __WCHAR_MAX__ 0x7fffffff
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <wchar.h>
#pragma pop_macro("__WCHAR_MAX__")

#undef FD_CLR
#undef FD_ISSET
#undef FD_SET
#undef FD_SETSIZE
#undef FD_ZERO
#undef fd_set
#undef htonl
#undef htons
#undef ntohl
#undef ntohs
#undef select
#undef timeval
#undef _STRUCT_TIMEVAL
#undef u_long
