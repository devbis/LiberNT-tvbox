# PROJECT:     LiberNT Amlogic Meson random number generator driver
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Build rules
# COPYRIGHT:   Copyright 2026 LiberNT

add_library(mesonrng MODULE mesonrng.c mesonrng.rc)
set_module_type(mesonrng kernelmodedriver)
target_link_libraries(mesonrng fdtdrv)
add_importlibs(mesonrng ntoskrnl hal)
add_cd_file(TARGET mesonrng DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(mesonrng mesonrng.inf)
