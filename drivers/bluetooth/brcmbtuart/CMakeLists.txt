#
# PROJECT:     LiberNT Broadcom Bluetooth UART transport
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Broadcom AP6335i H4 transport build rules
#

list(APPEND SOURCE
    brcmbtuart.c
    firmware.c
    hardware.c
    transport.c
    brcmbtuart.h)

add_library(brcmbtuart MODULE ${SOURCE} brcmbtuart.rc)
set_module_type(brcmbtuart kmdfdriver)
target_link_libraries(brcmbtuart mesonsc2 fdtdrv libcntpr ${PSEH_LIB})
add_importlibs(brcmbtuart ntoskrnl hal)
add_cd_file(TARGET brcmbtuart DESTINATION libernt/system32/drivers NO_CAB FOR all)
add_driver_inf(brcmbtuart brcmbtuart.inf)
