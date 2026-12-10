# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Ahmed ARIF <arif193@gmail.com>

set(LNTCONFIG_PROFILE_PACKAGES
    applertkit
    applepcie
    appledwc3
    applepd
    applemtp
    appleaopsensor
    applebatt
    appleaop
    applesmc
    applepmp
    applecpufreq
    applefpwm
    appledcp
    appleagx
    appleaopmic
    appleaudio
    appleisp
    bcmpcibt
    cyw43455)
set(LNTCONFIG_PROFILE_CONFIGS
    "APPLE_SILICON_SUPPORT:BOOL=ON"
    "OARCH:STRING=armv8.1-a"
    "NINTENDO_SWITCH_SUPPORT:BOOL=OFF"
    "RPI_SUPPORT:BOOL=OFF"
    "RPI3_SUPPORT:BOOL=OFF"
    "RPI4_SUPPORT:BOOL=OFF"
    "RPI5_SUPPORT:BOOL=OFF"
    "CYW43XX_WIFI_SUPPORT:BOOL=ON"
    "VONTAR_X3_SUPPORT:BOOL=OFF"
    "VONTAR_X4_SUPPORT:BOOL=OFF"
    "H96_MAX_V11_SUPPORT:BOOL=OFF"
    "RK3318_SUPPORT:BOOL=OFF"
    "RK3328_USB_SUPPORT:BOOL=OFF"
    "AMLOGIC_G12A_USB_SUPPORT:BOOL=OFF")
