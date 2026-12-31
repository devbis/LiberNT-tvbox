/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The display drivers of the TV boxes name the OpenGL driver that renders on their GPU
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    static const char *const Wanted[] =
    {
        "HKR,,OpenGLDriverName,%REG_SZ%,mesa_gallium.dll", "HKR,,OpenGLVersion,%REG_DWORD%,2", "HKR,,OpenGLFlags,%REG_DWORD%,1",
        "HKR,,OpenGLDriverNameWow,%REG_SZ%,mesa_gallium.dll", "HKR,,OpenGLVersionWow,%REG_DWORD%,2",
        "HKR,,OpenGLFlagsWow,%REG_DWORD%,1"
    };
    int Failures = argc < 2, File, Index;

    for (File = 1; File < argc; File++)
    {
        int Found[sizeof(Wanted) / sizeof(Wanted[0])] = {0}, InSection = 0;
        char Line[512], Section[128] = "?";
        FILE *Inf = fopen(argv[File], "rb");

        if (Inf == NULL)
            return 2;
        while (fgets(Line, sizeof(Line), Inf) != NULL)
        {
            Line[strcspn(Line, "\r\n")] = 0;
            if (strncmp(Line, "AddReg=", 7) == 0)
                snprintf(Section, sizeof(Section), "[%s]", Line + 7);
            if (Line[0] == '[')
                InSection = strcmp(Line, Section) == 0;
            for (Index = 0; InSection && Index < (int)(sizeof(Wanted) / sizeof(Wanted[0])); Index++)
                Found[Index] |= strcmp(Line, Wanted[Index]) == 0;
        }
        fclose(Inf);
        for (Index = 0; Index < (int)(sizeof(Wanted) / sizeof(Wanted[0])); Index++)
        {
            if (!Found[Index])
            {
                printf("%s does not set %s\n", argv[File], Wanted[Index]);
                Failures++;
            }
        }
    }
    return Failures != 0;
}
