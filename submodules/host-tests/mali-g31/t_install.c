/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The Mali-G31 installation file makes the GPU compose the desktop on the Vontar X4 only
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stdio.h>
#include <string.h>

static char Text[16384];

/* The rest of the first line of a section that starts with Key; an empty Key matches any line */
static int FindLine(const char *Section, const char *Key, char *Value, size_t Size)
{
    char Header[128];
    const char *Line;

    snprintf(Header, sizeof(Header), "\n[%s]\n", Section);
    Line = strstr(Text, Header);
    if (Line == NULL)
        return 0;
    for (Line += strlen(Header); *Line != 0 && *Line != '['; Line += strcspn(Line, "\n"), Line += *Line != 0)
    {
        if (*Line == '\n' || strncmp(Line, Key, strlen(Key)) != 0)
            continue;
        Line += strlen(Key);
        snprintf(Value, Size, "%.*s", (int)strcspn(Line, "\n"), Line);
        return 1;
    }
    return 0;
}

static int Check(const char *HardwareId, int Composes)
{
    char Models[4096], Install[64] = "", Services[96], Registry[256] = "", Value[256] = "", *Section;
    const char *Id = strstr(Text, HardwareId), *Start = Id;
    int Found = 0, Installs;

    if (Id == NULL || Id[strlen(HardwareId)] != '\n')
        return 0;
    while (Start[-1] != '\n')
        Start--;
    snprintf(Models, sizeof(Models), "%.*s", (int)(Id - Start), Start);
    sscanf(Models, "%*[^=]=%63[^,]", Install);
    snprintf(Services, sizeof(Services), "%s.Services", Install);
    Installs = FindLine(Services, "AddService=mali_g31,", Value, sizeof(Value)) &&
               FindLine(Install, "CopyFiles=MaliG31.Miniport_CopyFiles", Value, sizeof(Value)) &&
               FindLine(Install, "AddReg=", Registry, sizeof(Registry));
    for (Section = strtok(Registry, ","); Section != NULL; Section = strtok(NULL, ","))
    {
        if (FindLine(Section, "HKLM,\"SOFTWARE\\Microsoft\\Windows\\DWM\",ComposeOnRenderAdapter,", Value, sizeof(Value)))
            Found = strcmp(Value, "%REG_DWORD%,1") == 0;
    }
    printf("%s: section %s, installs %d, composes on the GPU %d\n", HardwareId, Install, Installs, Found);
    return Installs && Found == Composes;
}

int main(int argc, char **argv)
{
    FILE *File = argc == 2 ? fopen(argv[1], "rb") : NULL;
    size_t Length, From, To = 0;
    int X3, X4;

    if (File == NULL)
        return 2;
    Length = fread(Text, 1, sizeof(Text) - 1, File);
    fclose(File);
    for (From = 0; From < Length; From++)
    {
        if (Text[From] != '\r')
            Text[To++] = Text[From];
    }
    Text[To] = 0;
    X3 = Check("FDT\\amlogic_meson-g12a-mali", 0);
    X4 = Check("FDT\\amlogic_meson-sc2-mali", 1);
    return X3 && X4 ? 0 : 1;
}
