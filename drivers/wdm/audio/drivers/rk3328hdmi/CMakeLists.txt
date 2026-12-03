# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 LiberNT contributors

add_library(rk3328hdmi MODULE
    hardware.cpp
    miniport.cpp
    rk3328hdmi.cpp
    stream.cpp
    cyclic.cpp
    guid.cpp
    purecall.cpp
    rk3328hdmi.rc)

set_module_type(rk3328hdmi kernelmodedriver)
target_link_libraries(rk3328hdmi libcntpr fdtdrv ${PSEH_LIB})
add_importlibs(rk3328hdmi ntoskrnl hal portcls)
add_cd_file(TARGET rk3328hdmi DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(rk3328hdmi rk3328hdmi.inf)
