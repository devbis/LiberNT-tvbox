/*
 * PROJECT:     LiberNT command line utilities
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Print the user-mode stack of every thread of a running process
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * For a process that hangs without raising an exception, which a postmortem debugger never sees.  Each thread is
 * suspended for the moment it takes to read its context and walk the frame-pointer chain (the system is built with
 * frame pointers), then resumed.  Addresses are printed as module+offset.
 */

#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>

#define MAX_FRAMES  48
#define MAX_MODULES 512

static HMODULE g_Modules[MAX_MODULES];
static DWORD g_ModuleCount;
static HANDLE g_Process;

static void
Describe(ULONG64 Address)
{
    DWORD i;

    for (i = 0; i < g_ModuleCount; ++i)
    {
        MODULEINFO Info;
        WCHAR Name[MAX_PATH];

        if (!GetModuleInformation(g_Process, g_Modules[i], &Info, sizeof(Info)))
            continue;
        if (Address >= (ULONG64)(ULONG_PTR)Info.lpBaseOfDll &&
            Address < (ULONG64)(ULONG_PTR)Info.lpBaseOfDll + Info.SizeOfImage)
        {
            if (GetModuleBaseNameW(g_Process, g_Modules[i], Name, MAX_PATH) == 0)
                wcscpy(Name, L"?");
            wprintf(L"  %016I64x  %s+0x%I64x\n", Address, Name, Address - (ULONG64)(ULONG_PTR)Info.lpBaseOfDll);
            return;
        }
    }
    wprintf(L"  %016I64x\n", Address);
}

static BOOL
Read64(ULONG64 Address, ULONG64 *Value)
{
    SIZE_T Got = 0;

    return ReadProcessMemory(g_Process, (LPCVOID)(ULONG_PTR)Address, Value, sizeof(*Value), &Got) && Got == sizeof(*Value);
}

static void
DumpThread(DWORD ThreadId)
{
#if defined(_M_ARM64)
    CONTEXT Context;
    HANDLE Thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, ThreadId);
    ULONG64 Fp, Pc;
    ULONG Frame;

    wprintf(L"Thread %lu\n", ThreadId);
    if (Thread == NULL)
    {
        wprintf(L"  cannot open (error %lu)\n", GetLastError());
        return;
    }
    if (SuspendThread(Thread) == (DWORD)-1)
    {
        wprintf(L"  cannot suspend (error %lu)\n", GetLastError());
        CloseHandle(Thread);
        return;
    }
    ZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (!GetThreadContext(Thread, &Context))
    {
        wprintf(L"  cannot read context (error %lu)\n", GetLastError());
        ResumeThread(Thread);
        CloseHandle(Thread);
        return;
    }
    ResumeThread(Thread);
    CloseHandle(Thread);

    Describe(Context.Pc);
    Describe(Context.Lr);
    Fp = Context.Fp;
    for (Frame = 0; Frame < MAX_FRAMES && Fp != 0 && (Fp & 7) == 0; ++Frame)
    {
        ULONG64 Next;

        if (!Read64(Fp, &Next) || !Read64(Fp + 8, &Pc) || Pc == 0)
            break;
        Describe(Pc);
        if (Next <= Fp)
            break;
        Fp = Next;
    }
#else
    wprintf(L"Thread %lu: this build walks ARM64 frames only\n", ThreadId);
#endif
}

int
wmain(int argc, WCHAR **argv)
{
    DWORD Pid, Needed;
    HANDLE Snapshot;
    THREADENTRY32 Entry;

    if (argc != 2)
    {
        wprintf(L"Usage: thrstack <pid>\n");
        return 1;
    }
    Pid = wcstoul(argv[1], NULL, 10);
    g_Process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, Pid);
    if (g_Process == NULL)
    {
        wprintf(L"Cannot open process %lu (error %lu)\n", Pid, GetLastError());
        return 1;
    }
    if (!EnumProcessModules(g_Process, g_Modules, sizeof(g_Modules), &Needed))
        Needed = 0;
    g_ModuleCount = min(Needed / sizeof(HMODULE), (DWORD)MAX_MODULES);

    Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (Snapshot == INVALID_HANDLE_VALUE)
    {
        wprintf(L"Cannot list threads (error %lu)\n", GetLastError());
        return 1;
    }
    Entry.dwSize = sizeof(Entry);
    if (Thread32First(Snapshot, &Entry))
    {
        do
        {
            if (Entry.th32OwnerProcessID == Pid)
                DumpThread(Entry.th32ThreadID);
        } while (Thread32Next(Snapshot, &Entry));
    }
    CloseHandle(Snapshot);
    CloseHandle(g_Process);
    return 0;
}
