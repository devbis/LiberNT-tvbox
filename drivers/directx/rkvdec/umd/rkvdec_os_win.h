/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows implementation of the rkvdec_os boundary: ALLOC / FREE / SYNC / DECODE ioctls of \\.\RkVdec.
 *              Shared by the command-line tools and the Media Foundation backend.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */
#ifndef RKVDEC_OS_WIN_H
#define RKVDEC_OS_WIN_H

#include "rkvdec_h264.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct rkvdec_win rkvdec_win;

/* Opens \\.\RkVdec and fills *Os. Returns NULL on failure (GetLastError() is preserved). */
rkvdec_win *rkvdec_win_open(rkvdec_os *Os);
void rkvdec_win_close(rkvdec_win *W);

/* Returns nonzero if the device node exists and can be opened (the handle is closed again immediately). */
int rkvdec_win_probe(void);

#ifdef __cplusplus
}
#endif

#endif
