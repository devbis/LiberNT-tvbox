#
# PROJECT:     LiberNT Amlogic Meson UART controller placeholder driver
# LICENSE:     GPL-3.0-or-later
# PURPOSE:     Starts the Meson UART nodes so the devices on the line are enumerated
#

add_library(mesonuart MODULE mesonuart.c mesonuart.rc)
set_module_type(mesonuart kernelmodedriver)
add_importlibs(mesonuart ntoskrnl hal)
add_cd_file(TARGET mesonuart DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(mesonuart mesonuart.inf)
