# PROJECT:     LiberNT Amlogic G12A memory temperature sensor driver
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Build rules
# COPYRIGHT:   Copyright 2026 LiberNT

add_library(mesonddrthermal MODULE mesonddrthermal.c mesonddrthermal.rc)
set_module_type(mesonddrthermal kernelmodedriver)
target_link_libraries(mesonddrthermal fdtdrv mesonsc2)
add_importlibs(mesonddrthermal ntoskrnl hal)
add_cd_file(TARGET mesonddrthermal DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(mesonddrthermal mesonddrthermal.inf)
