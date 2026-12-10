/*
 * PROJECT:     LiberNT Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Backdrop blur on an OpenGL GPU for a compositor that renders in software
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#ifndef _DWM_GLBLUR_H_
#define _DWM_GLBLUR_H_

#ifdef __cplusplus
extern "C" {
#endif

/* TRUE once a worker thread owns an OpenGL context on a Mali GPU. The first call starts the
 * worker; it answers FALSE until the context exists and for good if there is none. Setting
 * DWM_GL_BLUR=0 in the environment or GlBlur=0 under HKCU\Software\ReactOS\DWM turns it off. */
BOOL DwmGlBlurAvailable(void);

/* The worker handles one blur at a time; a caller that finds it busy skips capturing. */
BOOL DwmGlBlurBusy(void);

/* Stops the worker and releases its OpenGL context and window. An open context on the Mali blocks
 * a system shutdown, so the compositor calls this whenever it shuts down. */
void DwmGlBlurShutdown(void);

/* Queues a two-pass separable blur of Width x Height BGRA texels (Pixels is copied). */
BOOL DwmGlBlurSubmit(ULONG Key, const ULONG *Pixels, LONG Width, LONG Height, ULONG Radius);

/* Moves the finished blur for Key into Pixels (room for MaxPixels texels). FALSE if there is none. */
BOOL DwmGlBlurTake(ULONG Key, ULONG *Pixels, SIZE_T MaxPixels, LONG *Width, LONG *Height);

#ifdef __cplusplus
}
#endif

#endif /* _DWM_GLBLUR_H_ */
