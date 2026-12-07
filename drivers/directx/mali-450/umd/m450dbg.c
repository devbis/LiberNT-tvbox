/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Runs a program under the debugger API and logs OutputDebugString text, exceptions and DLL loads
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 *   m450dbg.exe <seconds> <logfile> <command line>
 */

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static void
ReadStr(HANDLE Proc, const OUTPUT_DEBUG_STRING_INFO *Info, char *Out, size_t Cap)
{
    SIZE_T Got = 0;
    size_t Len = Info->nDebugStringLength;

    Out[0] = 0;
    if (Info->fUnicode)
    {
        WCHAR Wide[512] = {0};
        size_t N = Len < 511 ? Len : 511;

        if (ReadProcessMemory(Proc, Info->lpDebugStringData, Wide, N * 2, &Got))
            WideCharToMultiByte(CP_ACP, 0, Wide, -1, Out, (int)Cap, NULL, NULL);
    }
    else
    {
        size_t N = Len < Cap - 1 ? Len : Cap - 1;

        if (ReadProcessMemory(Proc, Info->lpDebugStringData, Out, N, &Got))
            Out[Got < Cap ? Got : Cap - 1] = 0;
    }
}

int
main(int argc, char **argv)
{
    STARTUPINFOA Si;
    PROCESS_INFORMATION Pi;
    DEBUG_EVENT Ev;
    FILE *Log;
    DWORD End;
    char Cmd[1024] = "";
    int I;
    unsigned Excs = 0;

    if (argc < 4)
        return 1;
    for (I = 3; I < argc; I++)
    {
        strcat(Cmd, argv[I]);
        if (I + 1 < argc)
            strcat(Cmd, " ");
    }
    Log = fopen(argv[2], "w");
    if (!Log)
        return 2;
    memset(&Si, 0, sizeof(Si));
    Si.cb = sizeof(Si);
    if (!CreateProcessA(NULL, Cmd, NULL, NULL, FALSE, DEBUG_ONLY_THIS_PROCESS, NULL, NULL, &Si, &Pi))
    {
        fprintf(Log, "CreateProcess failed %lu\n", GetLastError());
        return 3;
    }
    End = GetTickCount() + (DWORD)atoi(argv[1]) * 1000;
    while (GetTickCount() < End)
    {
        DWORD Cont = DBG_CONTINUE;

        if (!WaitForDebugEvent(&Ev, 500))
            continue;
        switch (Ev.dwDebugEventCode)
        {
        case OUTPUT_DEBUG_STRING_EVENT:
        {
            char Text[1024];

            ReadStr(Pi.hProcess, &Ev.u.DebugString, Text, sizeof(Text));
            fprintf(Log, "[%lu] DBG: %s", Ev.dwThreadId, Text);
            if (Text[0] && Text[strlen(Text) - 1] != '\n')
                fputc('\n', Log);
            break;
        }
        case EXCEPTION_DEBUG_EVENT:
            if (Ev.u.Exception.ExceptionRecord.ExceptionCode != 0x406D1388 && Excs++ < 200)
                fprintf(Log, "[%lu] EXCEPTION %08lx at %p first-chance %lu\n", Ev.dwThreadId,
                        Ev.u.Exception.ExceptionRecord.ExceptionCode, Ev.u.Exception.ExceptionRecord.ExceptionAddress,
                        Ev.u.Exception.dwFirstChance);
            if (Ev.u.Exception.ExceptionRecord.ExceptionCode == 0xC0000005 && Ev.u.Exception.dwFirstChance)
            {
                HANDLE Th = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, Ev.dwThreadId);
                CONTEXT Ctx;
                int D;

                fprintf(Log, "  access type %lu address %p\n", (unsigned long)Ev.u.Exception.ExceptionRecord.ExceptionInformation[0],
                        (void *)Ev.u.Exception.ExceptionRecord.ExceptionInformation[1]);
                memset(&Ctx, 0, sizeof(Ctx));
                Ctx.ContextFlags = CONTEXT_FULL;
                if (Th && GetThreadContext(Th, &Ctx))
                {
                    ULONG_PTR Fp = Ctx.Fp;

                    fprintf(Log, "  PC %p LR %p SP %p FP %p; X0 %p X1 %p X2 %p X19 %p X20 %p\n", (void *)Ctx.Pc, (void *)Ctx.Lr,
                            (void *)Ctx.Sp, (void *)Ctx.Fp, (void *)Ctx.X[0], (void *)Ctx.X[1], (void *)Ctx.X[2],
                            (void *)Ctx.X[19], (void *)Ctx.X[20]);
                    for (D = 0; D < 16 && Fp; D++)
                    {
                        ULONG_PTR Frame[2] = {0, 0};
                        SIZE_T Read = 0;

                        if (!ReadProcessMemory(Pi.hProcess, (LPCVOID)Fp, Frame, sizeof(Frame), &Read) || Read != sizeof(Frame) || !Frame[1])
                            break;
                        fprintf(Log, "  frame %d: return %p\n", D, (void *)Frame[1]);
                        if (Frame[0] <= Fp)
                            break;
                        Fp = Frame[0];
                    }
                }
                if (Th)
                    CloseHandle(Th);
            }
            if (Ev.u.Exception.ExceptionRecord.ExceptionCode != 0x80000003)
                Cont = DBG_EXCEPTION_NOT_HANDLED;
            break;
        case LOAD_DLL_DEBUG_EVENT:
        {
            char Name[260] = "";
            LPVOID NamePtr = NULL;
            SIZE_T Got = 0;

            if (Ev.u.LoadDll.lpImageName && ReadProcessMemory(Pi.hProcess, Ev.u.LoadDll.lpImageName, &NamePtr, sizeof(NamePtr), &Got) && NamePtr)
            {
                WCHAR Wide[260] = {0};

                ReadProcessMemory(Pi.hProcess, NamePtr, Wide, sizeof(Wide) - 2, &Got);
                if (Ev.u.LoadDll.fUnicode)
                    WideCharToMultiByte(CP_ACP, 0, Wide, -1, Name, sizeof(Name), NULL, NULL);
                else
                    strncpy(Name, (char *)Wide, sizeof(Name) - 1);
            }
            fprintf(Log, "[%lu] LOAD %p %s\n", Ev.dwThreadId, Ev.u.LoadDll.lpBaseOfDll, Name);
            break;
        }
        case EXIT_PROCESS_DEBUG_EVENT:
            fprintf(Log, "EXIT PROCESS code %lu\n", Ev.u.ExitProcess.dwExitCode);
            fclose(Log);
            return 0;
        default:
            break;
        }
        fflush(Log);
        ContinueDebugEvent(Ev.dwProcessId, Ev.dwThreadId, Cont);
    }
    fprintf(Log, "TIME UP\n");
    fclose(Log);
    DebugActiveProcessStop(Pi.dwProcessId);
    return 0;
}
