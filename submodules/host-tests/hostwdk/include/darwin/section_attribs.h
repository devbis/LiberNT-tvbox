/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Mach-O section names need a segment, so the tests keep code and data in the default sections
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include_next <section_attribs.h>

#undef DATA_SEG
#undef CODE_SEG
#define DATA_SEG(segment)
#define CODE_SEG(segment)
