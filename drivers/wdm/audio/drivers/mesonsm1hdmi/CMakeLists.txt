# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 LiberNT contributors

add_library(mesonsm1hdmi MODULE
    audiopath.c
    hardware.cpp
    miniport.cpp
    mesonsm1hdmi.cpp
    stream.cpp
    guid.cpp
    purecall.cpp
    mesonsm1hdmi.rc)

set_module_type(mesonsm1hdmi kernelmodedriver)
target_link_libraries(mesonsm1hdmi libcntpr fdtdrv mesonsc2 ${PSEH_LIB})
add_importlibs(mesonsm1hdmi ntoskrnl hal portcls)
add_cd_file(TARGET mesonsm1hdmi DESTINATION libernt/system32/drivers FOR all)
add_driver_inf(mesonsm1hdmi mesonsm1hdmi.inf)
