/*
 * PROJECT:     LiberNT command line utilities
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     List the top-level windows of the interactive desktop in Z order
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * Owner process and thread, class, title, style, rectangle and visibility of every top-level window, topmost first.
 * For telling a window that is still alive from one that is only still drawn.
 */

#include <stdio.h>
#include <windows.h>

static BOOL CALLBACK
EnumProc(HWND hWnd, LPARAM lParam)
{
    WCHAR Class[80] = L"", Title[80] = L"";
    RECT Rect = { 0 };
    DWORD Pid = 0, Tid;

    Tid = GetWindowThreadProcessId(hWnd, &Pid);
    GetClassNameW(hWnd, Class, ARRAYSIZE(Class));
    GetWindowTextW(hWnd, Title, ARRAYSIZE(Title));
    GetWindowRect(hWnd, &Rect);
    wprintf(L"%p pid=%lu tid=%lu %s%s%s %ldx%ld+%ld+%ld style=%08lx ex=%08lx '%s' [%s]\n", (void *)hWnd, Pid, Tid,
            IsWindowVisible(hWnd) ? L"V" : L"-", IsWindowEnabled(hWnd) ? L"E" : L"-", IsIconic(hWnd) ? L"I" : L"-",
            Rect.right - Rect.left, Rect.bottom - Rect.top, Rect.left, Rect.top,
            (DWORD)GetWindowLongW(hWnd, GWL_STYLE), (DWORD)GetWindowLongW(hWnd, GWL_EXSTYLE), Title, Class);
    return TRUE;
}

int
wmain(void)
{
    HWINSTA Station = OpenWindowStationW(L"WinSta0", FALSE, GENERIC_READ);
    HDESK Desktop = OpenInputDesktop(0, FALSE, GENERIC_READ);

    if (Station != NULL)
        SetProcessWindowStation(Station);
    if (Desktop != NULL)
        SetThreadDesktop(Desktop);
    EnumWindows(EnumProc, 0);
    return 0;
}
