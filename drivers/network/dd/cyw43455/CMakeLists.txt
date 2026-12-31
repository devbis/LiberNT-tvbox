# PROJECT:     ReactOS Broadcom/Cypress CYW43xx Native 802.11 Miniport
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     CYW43xx Native Wi-Fi miniport build rules
# COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>

add_definitions(
    -DNDIS620_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_LEGACY_DRIVER=1)

list(APPEND SOURCE
    cyw43455.c
    sdio.c
    chip.c
    fwil.c
    oid.c
    pcie.c
    msgbuf.c
    cyw43455.h)

add_library(cyw43455 MODULE ${SOURCE} cyw43455.rc)
target_link_libraries(cyw43455 sdbuslib fdtdrv)
set_module_type(cyw43455 kernelmodedriver)
add_importlibs(cyw43455 ndis ntoskrnl hal)
add_cd_file(TARGET cyw43455 DESTINATION libernt/system32/drivers NO_CAB FOR all)
add_driver_inf(cyw43455 cyw43455.inf)

add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/fw/brcmfmac43430-sdio.bin DESTINATION libernt/system32/drivers/brcm NO_CAB FOR all)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/fw/brcmfmac43430-sdio.clm_blob DESTINATION libernt/system32/drivers/brcm NO_CAB FOR all)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/fw/brcmfmac43430-sdio.txt DESTINATION libernt/system32/drivers/brcm NO_CAB FOR all)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/fw/brcmfmac43455-sdio.bin DESTINATION libernt/system32/drivers/brcm NO_CAB FOR all)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/fw/brcmfmac43455-sdio.clm_blob DESTINATION libernt/system32/drivers/brcm NO_CAB FOR all)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/fw/brcmfmac43455-sdio.txt DESTINATION libernt/system32/drivers/brcm NO_CAB FOR all)
foreach(_cyw_notice LICENCE.broadcom_bcm43xx LICENCE.cypress WHENCE)
    add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/fw/${_cyw_notice}
        DESTINATION libernt/system32/drivers/brcm NO_CAB FOR all)
endforeach()
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/fw/brcmfmac4334-sdio.bin DESTINATION libernt/system32/drivers/brcm NO_CAB FOR all)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/fw/LICENCE.broadcom_bcm43xx
            DESTINATION libernt/system32/drivers/brcm
            NO_CAB
            NAME_ON_CD LICENCE.broadcom_bcm43xx-4334
            FOR all)

if(BRCM4339_FIRMWARE)
    add_cd_file(FILE "${BRCM4339_FIRMWARE}"
                DESTINATION libernt/system32/drivers/brcm
                NO_CAB
                NAME_ON_CD brcmfmac4339-sdio.bin
                FOR all)
endif()
if(BRCM4339_LICENSE)
    add_cd_file(FILE "${BRCM4339_LICENSE}"
                DESTINATION libernt/system32/drivers/brcm
                NO_CAB
                NAME_ON_CD LICENCE.broadcom_bcm43xx
                FOR all)
endif()
if(BRCM4339_NVRAM)
    add_cd_file(FILE "${BRCM4339_NVRAM}"
                DESTINATION libernt/system32/drivers/brcm
                NO_CAB
                NAME_ON_CD brcmfmac4339-sdio.txt
                FOR all)
    add_cd_file(FILE ${LIBERNT_SOURCE_DIR}/tools/tvbox/boards/s905x4/blobs/nvram_4339.txt
                DESTINATION libernt/system32/drivers/brcm
                NO_CAB
                NAME_ON_CD brcmfmac4339-sdio.vontar-x4.txt
                FOR all)
endif()
if(BRCM4334_NVRAM)
    add_cd_file(FILE "${BRCM4334_NVRAM}"
                DESTINATION libernt/system32/drivers/brcm
                NO_CAB
                NAME_ON_CD brcmfmac4334-sdio.txt
                FOR all)
endif()
