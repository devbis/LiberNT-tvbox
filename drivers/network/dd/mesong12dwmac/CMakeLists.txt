# PROJECT: LiberNT ARM64 DWMAC Ethernet miniport
# LICENSE: GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)

add_definitions(
    -DNDIS620_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_LEGACY_DRIVER=1
    -DNDIS_LEGACY_MINIPORT=1)

list(APPEND SOURCE
    mesong12dwmac.c
    mesong12dwmac.h)

add_library(mesong12dwmac MODULE ${SOURCE} mesong12dwmac.rc)
add_pch(mesong12dwmac mesong12dwmac.h SOURCE)
set_module_type(mesong12dwmac kernelmodedriver)
target_link_libraries(mesong12dwmac mesonsc2 fdtdrv)
add_importlibs(mesong12dwmac ndis ntoskrnl hal)
add_cd_file(TARGET mesong12dwmac DESTINATION libernt/system32/drivers NO_CAB FOR all)
add_driver_inf(mesong12dwmac mesong12dwmac.inf)
