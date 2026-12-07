/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Prints thread count, user/kernel CPU time and working set of the processes with a given image name
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <winternl.h>

typedef struct { LARGE_INTEGER KernelTime, UserTime, CreateTime; ULONG WaitTime; PVOID StartAddress; CLIENT_ID ClientId;
                 LONG Priority, BasePriority; ULONG ContextSwitches, ThreadState, WaitReason; } M_THREAD;
typedef struct { ULONG NextEntryOffset, NumberOfThreads; LARGE_INTEGER Reserved[3], CreateTime, UserTime, KernelTime;
                 UNICODE_STRING ImageName; LONG BasePriority; HANDLE UniqueProcessId, InheritedFromUniqueProcessId;
                 ULONG HandleCount, SessionId; ULONG_PTR PageDirectoryBase; SIZE_T PeakVirtualSize, VirtualSize;
                 ULONG PageFaultCount; SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage,
                 QuotaPagedPoolUsage, QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage,
                 PeakPagefileUsage, PrivatePageCount; LARGE_INTEGER ReadOp, WriteOp, OtherOp; ULONG_PTR ReadX, WriteX, OtherX;
                 M_THREAD Threads[1]; } M_PROC;

static void
ModuleOf(HANDLE Mods, ULONG_PTR Addr, char *Out, size_t Cap)
{
    MODULEENTRY32 Me;

    Me.dwSize = sizeof(Me);
    snprintf(Out, Cap, "%p", (void *)Addr);
    if (Mods != INVALID_HANDLE_VALUE && Module32First(Mods, &Me))
        do {
            if (Addr >= (ULONG_PTR)Me.modBaseAddr && Addr < (ULONG_PTR)Me.modBaseAddr + Me.modBaseSize)
            {
                snprintf(Out, Cap, "%s+0x%lx", Me.szModule, (unsigned long)(Addr - (ULONG_PTR)Me.modBaseAddr));
                return;
            }
        } while (Module32Next(Mods, &Me));
}

static void
Stack(DWORD Pid, DWORD Tid)
{
    HANDLE Th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, Tid);
    HANDLE Proc = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, Pid);
    HANDLE Mods = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, Pid);
    CONTEXT Ctx;
    char Buf[96];
    int Depth;

    if (!Th || !Proc)
    {
        printf("    (cannot open thread/process)\n");
        goto out;
    }
    SuspendThread(Th);
    memset(&Ctx, 0, sizeof(Ctx));
    Ctx.ContextFlags = CONTEXT_FULL;
    if (GetThreadContext(Th, &Ctx))
    {
        ULONG_PTR Fp = Ctx.Fp;

        ModuleOf(Mods, Ctx.Pc, Buf, sizeof(Buf));
        printf("    pc %s", Buf);
        ModuleOf(Mods, Ctx.Lr, Buf, sizeof(Buf));
        printf(" lr %s", Buf);
        for (Depth = 0; Depth < 10 && Fp; Depth++)
        {
            ULONG_PTR Frame[2] = {0, 0};
            SIZE_T Read = 0;

            if (!ReadProcessMemory(Proc, (LPCVOID)Fp, Frame, sizeof(Frame), &Read) || Read != sizeof(Frame) || !Frame[1])
                break;
            ModuleOf(Mods, Frame[1], Buf, sizeof(Buf));
            printf(" <- %s", Buf);
            if (Frame[0] <= Fp)
                break;
            Fp = Frame[0];
        }
        printf("\n");
    }
    else
        printf("    (GetThreadContext failed %lu)\n", GetLastError());
    ResumeThread(Th);
out:
    if (Th) CloseHandle(Th);
    if (Proc) CloseHandle(Proc);
    if (Mods != INVALID_HANDLE_VALUE) CloseHandle(Mods);
}

static void
Threads(DWORD Pid)
{
    ULONG Size = 1 << 20, Got = 0;
    BYTE *Buf = NULL;
    NTSTATUS St;
    M_PROC *P;
    MODULEENTRY32 Me;
    HANDLE Mods;
    HMODULE Nt = GetModuleHandleA("ntdll.dll");
    NTSTATUS (NTAPI *Query)(ULONG, PVOID, ULONG, PULONG) = (void *)GetProcAddress(Nt, "NtQuerySystemInformation");

    do {
        free(Buf);
        Buf = malloc(Size);
        St = Query(5, Buf, Size, &Got);   /* SystemProcessInformation */
        if (St == (NTSTATUS)0xC0000004) Size = Got + 65536;
    } while (St == (NTSTATUS)0xC0000004);
    if (St < 0) { printf("query failed 0x%08lx\n", (unsigned long)St); return; }
    Mods = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, Pid);
    for (P = (M_PROC *)Buf;; P = (M_PROC *)((BYTE *)P + P->NextEntryOffset))
    {
        if ((DWORD)(ULONG_PTR)P->UniqueProcessId == Pid)
        {
            ULONG I;
            for (I = 0; I < P->NumberOfThreads; I++)
            {
                const char *Where = "?";
                char Name[64] = "?";
                M_THREAD *T = &P->Threads[I];

                Me.dwSize = sizeof(Me);
                if (Mods != INVALID_HANDLE_VALUE && Module32First(Mods, &Me))
                    do {
                        if ((BYTE *)T->StartAddress >= Me.modBaseAddr && (BYTE *)T->StartAddress < Me.modBaseAddr + Me.modBaseSize)
                        { strncpy(Name, Me.szModule, 63); Where = Name; break; }
                    } while (Module32Next(Mods, &Me));
                printf("  tid %5lu state %lu wait %2lu cs %6lu kernel %5llu ms user %5llu ms start %p in %s\n",
                       (unsigned long)(ULONG_PTR)T->ClientId.UniqueThread, T->ThreadState, T->WaitReason, T->ContextSwitches,
                       (unsigned long long)(T->KernelTime.QuadPart / 10000), (unsigned long long)(T->UserTime.QuadPart / 10000),
                       T->StartAddress, Where);
                if (T->ContextSwitches > 0)
                    Stack(Pid, (DWORD)(ULONG_PTR)T->ClientId.UniqueThread);
            }
            break;
        }
        if (!P->NextEntryOffset) break;
    }
    if (Mods != INVALID_HANDLE_VALUE) CloseHandle(Mods);
    free(Buf);
}

int
main(int argc, char **argv)
{
    HANDLE Snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32 Pe;
    const char *Name = argc > 1 ? argv[1] : "rustdesk.exe";

    if (Snap == INVALID_HANDLE_VALUE)
        return 1;
    Pe.dwSize = sizeof(Pe);
    for (BOOL Ok = Process32First(Snap, &Pe); Ok; Ok = Process32Next(Snap, &Pe))
    {
        FILETIME Create, Exit, Kernel, User;
        HANDLE Proc;

        if (_stricmp(Pe.szExeFile, Name) != 0)
            continue;
        Proc = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, Pe.th32ProcessID);
        if (Proc && GetProcessTimes(Proc, &Create, &Exit, &Kernel, &User))
        {
            ULONGLONG K = ((ULONGLONG)Kernel.dwHighDateTime << 32 | Kernel.dwLowDateTime) / 10000;
            ULONGLONG U = ((ULONGLONG)User.dwHighDateTime << 32 | User.dwLowDateTime) / 10000;

            printf("pid %lu threads %lu user %llu ms kernel %llu ms\n", Pe.th32ProcessID, Pe.cntThreads, U, K);
        }
        else
            printf("pid %lu threads %lu (times unavailable)\n", Pe.th32ProcessID, Pe.cntThreads);
        if (argc > 2)
            Threads(Pe.th32ProcessID);
        if (Proc)
            CloseHandle(Proc);
    }
    CloseHandle(Snap);
    return 0;
}
