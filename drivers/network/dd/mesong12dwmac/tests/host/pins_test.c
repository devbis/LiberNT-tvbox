/*
 * PROJECT:     LiberNT Amlogic G12A DWMAC Ethernet miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host test of the GPIOZ Ethernet pin mux, pull-enable and drive strength values
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <stdio.h>
#include <stdint.h>
#include "mesong12dwmac_pins.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

int main(void)
{
    uint32_t Low = (uint32_t)MesonG12aEthernetMuxValue(0, 0);
    uint32_t High = (uint32_t)MesonG12aEthernetMuxValue(1, 0);

    CHECK(Low == 0x11111111u);
    CHECK(High == 0x00111111u);

    CHECK((uint32_t)MesonG12aEthernetMuxValue(0, 0xffffffffu) == 0x11111111u);
    CHECK((uint32_t)MesonG12aEthernetMuxValue(1, 0xffffffffu) == 0xff111111u);
    CHECK((uint32_t)MesonG12aEthernetMuxValue(1, 0x00ffffffu) == 0x00111111u);

    CHECK((uint32_t)MesonG12aEthernetPullEnableValue(0xffffffffu) == 0xffffc000u);
    CHECK((uint32_t)MesonG12aEthernetPullEnableValue(0x00003fffu) == 0u);

    CHECK((uint32_t)MesonG12aEthernetDriveValue(0) == 0x0fffffffu);
    CHECK((uint32_t)MesonG12aEthernetDriveValue(0xa0000000u) == 0xafffffffu);
    CHECK((uint32_t)MesonG12aEthernetDriveValue(0xffffffffu) == 0xffffffffu);

    if (failures)
        return 1;
    printf("pins_test OK\n");
    return 0;
}
