# PROJECT:     LiberNT Amlogic Meson infrared receiver driver
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Build rules
# COPYRIGHT:   Copyright 2026 LiberNT

add_library(mesonir MODULE mesonir.c mesonir.rc)
set_module_type(mesonir kernelmodedriver)
target_link_libraries(mesonir fdtdrv mesonsc2 libcntpr ${PSEH_LIB})
add_importlibs(mesonir ntoskrnl hal)
add_cd_file(TARGET mesonir DESTINATION libernt/system32/drivers NO_CAB FOR all)
add_driver_inf(mesonir mesonir.inf)
