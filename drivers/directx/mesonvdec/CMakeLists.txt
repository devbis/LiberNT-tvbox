# PROJECT:     LiberNT Amlogic SM1 video decoder
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# COPYRIGHT:   Copyright 2026 LiberNT

add_library(mesonvdec MODULE mesonvdec.c session.c mesonvdec.rc)
set_module_type(mesonvdec kernelmodedriver)
target_link_libraries(mesonvdec fdtdrv)
add_importlibs(mesonvdec ntoskrnl hal)
add_cd_file(TARGET mesonvdec DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(mesonvdec mesonvdec.inf)
foreach(_file g12a_h264.bin LICENSE.amlogic-vdec)
    add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/fw/${_file}
        DESTINATION reactos/system32/drivers/meson/vdec NO_CAB FOR all)
endforeach()

add_executable(mvdectool umd/mvdectool.c umd/mvdec.c)
set_module_type(mvdectool win32cui)
add_importlibs(mvdectool advapi32 msvcrt kernel32)
