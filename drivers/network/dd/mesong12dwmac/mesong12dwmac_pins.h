/*
 * PROJECT:     LiberNT Amlogic G12A DWMAC Ethernet miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Register values that put GPIOZ_0..GPIOZ_13 into RGMII Ethernet mode
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#ifndef MESONG12DWMAC_PINS_H
#define MESONG12DWMAC_PINS_H

#define MESON_G12A_GPIOZ_ETHERNET_PIN_COUNT 14u
#define MESON_G12A_GPIOZ_ETHERNET_FUNCTION 1u
#define MESON_G12A_GPIOZ_MUX_REGISTER_COUNT 2u
#define MESON_G12A_GPIOZ_PINS_PER_MUX_REGISTER 8u
#define MESON_G12A_DS_4000UA 3u

static inline unsigned long
MesonG12aEthernetMuxValue(unsigned long Index, unsigned long Current)
{
    unsigned long Pin, Shift, First = Index * MESON_G12A_GPIOZ_PINS_PER_MUX_REGISTER;

    for (Pin = First; Pin < First + MESON_G12A_GPIOZ_PINS_PER_MUX_REGISTER &&
                      Pin < MESON_G12A_GPIOZ_ETHERNET_PIN_COUNT; Pin++)
    {
        Shift = (Pin - First) * 4u;
        Current &= ~(0xfuL << Shift);
        Current |= (unsigned long)MESON_G12A_GPIOZ_ETHERNET_FUNCTION << Shift;
    }
    return Current;
}

static inline unsigned long
MesonG12aEthernetPullEnableValue(unsigned long Current)
{
    return Current & ~((1uL << MESON_G12A_GPIOZ_ETHERNET_PIN_COUNT) - 1uL);
}

static inline unsigned long
MesonG12aEthernetDriveValue(unsigned long Current)
{
    unsigned long Pin;

    for (Pin = 0; Pin < MESON_G12A_GPIOZ_ETHERNET_PIN_COUNT; Pin++)
    {
        Current &= ~(3uL << (Pin * 2u));
        Current |= (unsigned long)MESON_G12A_DS_4000UA << (Pin * 2u);
    }
    return Current;
}

#endif
