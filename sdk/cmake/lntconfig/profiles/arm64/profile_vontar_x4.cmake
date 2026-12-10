# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 LiberNT contributors

# Boot-media-only bring-up profile. The Amlogic G12A/SM1 SD, USB, Ethernet,
# display and CPU-frequency drivers are written for the S905X3 and are not
# enabled here: the S905X4 (SC2) has different clock, reset, pinctrl, USB PHY,
# VPU and HDMI blocks. Boot via USB EFI handoff and UART come first.
set(LNTCONFIG_PROFILE_PACKAGES)
set(LNTCONFIG_PROFILE_CONFIGS
    "VONTAR_X4_SUPPORT:BOOL=ON"
    "VONTAR_X3_SUPPORT:BOOL=OFF"
    "H96_MAX_V11_SUPPORT:BOOL=OFF"
    "RK3318_SUPPORT:BOOL=OFF"
    "RK3328_USB_SUPPORT:BOOL=OFF"
    "RK3318_ETHERNET_SUPPORT:BOOL=OFF"
    "NINTENDO_SWITCH_SUPPORT:BOOL=OFF"
    "RPI_SUPPORT:BOOL=OFF"
    "RPI3_SUPPORT:BOOL=OFF"
    "RPI5_SUPPORT:BOOL=OFF"
    "CYW43XX_WIFI_SUPPORT:BOOL=OFF"
    "AMLOGIC_G12A_USB_SUPPORT:BOOL=OFF"
    "AMLOGIC_G12A_ETHERNET_SUPPORT:BOOL=OFF"
    "MESON_SM1_CPUFREQ_SUPPORT:BOOL=OFF"
    "APPLE_SILICON_SUPPORT:BOOL=OFF")
