/*
 * PROJECT:     LiberNT
 * PURPOSE:     Console WAV player (PCM) over waveOut, for testing audio from a telnet session
 * USAGE:       wavplay file.wav [-v]
 */
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static DWORD Rd32(const BYTE *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((DWORD)p[3] << 24); }

int main(int argc, char **argv)
{
    FILE *f;
    BYTE *Data = NULL, *Pcm = NULL;
    DWORD Size, Pos = 12, PcmSize = 0;
    WAVEFORMATEX Wf;
    HWAVEOUT Out;
    WAVEHDR Hdr;
    MMRESULT Mm;
    BOOL HaveFmt = FALSE;

    if (argc < 2)
    {
        printf("usage: wavplay file.wav\n");
        return 1;
    }
    f = fopen(argv[1], "rb");
    if (!f)
    {
        printf("cannot open %s\n", argv[1]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    Size = ftell(f);
    fseek(f, 0, SEEK_SET);
    Data = malloc(Size);
    if (!Data || fread(Data, 1, Size, f) != Size)
    {
        printf("read failed\n");
        return 1;
    }
    fclose(f);
    if (Size < 12 || memcmp(Data, "RIFF", 4) || memcmp(Data + 8, "WAVE", 4))
    {
        printf("not a RIFF/WAVE file\n");
        return 1;
    }
    memset(&Wf, 0, sizeof(Wf));
    while (Pos + 8 <= Size)
    {
        DWORD Len = Rd32(Data + Pos + 4);

        if (!memcmp(Data + Pos, "fmt ", 4) && Len >= 16)
        {
            memcpy(&Wf, Data + Pos + 8, 16);
            HaveFmt = TRUE;
        }
        else if (!memcmp(Data + Pos, "data", 4))
        {
            Pcm = Data + Pos + 8;
            PcmSize = (Pos + 8 + Len > Size) ? Size - Pos - 8 : Len;
            break;
        }
        Pos += 8 + Len + (Len & 1);
    }
    if (!HaveFmt || !Pcm)
    {
        printf("no fmt/data chunk\n");
        return 1;
    }
    if (argc > 2 && !strcmp(argv[2], "-r48") && Wf.wFormatTag == 1 && Wf.wBitsPerSample == 16 &&
        Wf.nChannels == 2 && Wf.nSamplesPerSec != 48000)
    {
        /* Linear resample to 48 kHz here, to tell the system rate converter apart from the driver. */
        DWORD InFrames = PcmSize / 4, OutFrames = (DWORD)(((unsigned long long)InFrames * 48000) / Wf.nSamplesPerSec), i;
        SHORT *In = (SHORT *)Pcm, *OutBuf = malloc(OutFrames * 4);

        if (!OutBuf)
            return 1;
        for (i = 0; i < OutFrames; i++)
        {
            unsigned long long Pos64 = (unsigned long long)i * Wf.nSamplesPerSec * 256 / 48000;
            DWORD Idx = (DWORD)(Pos64 >> 8), Frac = (DWORD)(Pos64 & 255), Next = Idx + 1 < InFrames ? Idx + 1 : Idx;
            int c;

            for (c = 0; c < 2; c++)
                OutBuf[i * 2 + c] = (SHORT)((In[Idx * 2 + c] * (256 - Frac) + In[Next * 2 + c] * Frac) >> 8);
        }
        Pcm = (BYTE *)OutBuf;
        PcmSize = OutFrames * 4;
        Wf.nSamplesPerSec = 48000;
        Wf.nAvgBytesPerSec = 48000 * 4;
        printf("resampled to 48000 Hz locally\n");
    }
    if (argc > 3 && !strcmp(argv[3], "-g") && argc > 4 && Wf.wBitsPerSample == 16)
    {
        /* attenuate by 6 dB * N, to tell level-dependent distortion (clipping) from noise */
        int Shift = atoi(argv[4]);
        DWORD k, Count = PcmSize / 2;
        SHORT *Smp = (SHORT *)Pcm;

        for (k = 0; k < Count; k++)
            Smp[k] = (SHORT)(Smp[k] >> Shift);
        printf("attenuated by %d bit(s)\n", Shift);
    }
    printf("format tag %u, %u ch, %lu Hz, %u bit, %lu bytes, %u devices\n", Wf.wFormatTag, Wf.nChannels,
           (unsigned long)Wf.nSamplesPerSec, Wf.wBitsPerSample, (unsigned long)PcmSize, waveOutGetNumDevs());
    Mm = waveOutOpen(&Out, WAVE_MAPPER, &Wf, 0, 0, CALLBACK_NULL);
    if (Mm != MMSYSERR_NOERROR)
    {
        printf("waveOutOpen failed: %u\n", Mm);
        return 2;
    }
    memset(&Hdr, 0, sizeof(Hdr));
    Hdr.lpData = (LPSTR)Pcm;
    Hdr.dwBufferLength = PcmSize;
    Mm = waveOutPrepareHeader(Out, &Hdr, sizeof(Hdr));
    if (Mm == MMSYSERR_NOERROR)
        Mm = waveOutWrite(Out, &Hdr, sizeof(Hdr));
    if (Mm != MMSYSERR_NOERROR)
    {
        printf("waveOut write failed: %u\n", Mm);
        return 3;
    }
    while (!(Hdr.dwFlags & WHDR_DONE))
        Sleep(50);
    waveOutUnprepareHeader(Out, &Hdr, sizeof(Hdr));
    waveOutClose(Out);
    printf("done\n");
    return 0;
}
