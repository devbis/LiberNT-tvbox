# ARM64 Hardware Boot Media Configuration
#
# This file defines ARM64 platform boot file paths for build-time embedding.
# The ARM64 profile_raspberry target profile enables Raspberry Pi support.

# Save the directory where this file is located (media/boot) at include time
set(_ARM64_BOOT_MEDIA_DIR "${CMAKE_CURRENT_LIST_DIR}")

# Initialize ARM64 boot file variables (empty by default)
set(ARM64_BOOT_GRAFT_POINTS "")
set(ARM64_BOOT_FILE_DEPS "")

if(ARCH STREQUAL "arm64")
    # Both board driver sets can share an image; PnP selects the hardware.
    option(RPI_SUPPORT "Include Raspberry Pi boot files in ARM64 images" OFF)
    option(RPI3_SUPPORT "Include Raspberry Pi 3 ARM64 drivers" OFF)
    option(RPI4_SUPPORT "Include Raspberry Pi 4 ARM64 drivers" OFF)
    option(RPI5_SUPPORT "Include Raspberry Pi 5 ARM64 drivers" OFF)
    option(APPLE_SILICON_SUPPORT "Include the Apple silicon (MacBook M3) ARM64 drivers" OFF)
    option(CYW43XX_WIFI_SUPPORT "Include the common ARM64 CYW43xx FullMAC Wi-Fi drivers" OFF)
    option(VONTAR_X3_SUPPORT "Include the Vontar X3 (Amlogic S905X3) boot device tree" OFF)
    option(H96_MAX_V11_SUPPORT "Include the H96 Max V11 (Rockchip RK3318) boot device tree" OFF)
    option(RK3318_SUPPORT "Include the Rockchip RK3318/RK3328 Mali-450 display miniport" OFF)
    option(AMLOGIC_G12A_USB_SUPPORT "Include the Amlogic G12A/SM1 USB host driver" OFF)
    option(AMLOGIC_G12A_ETHERNET_SUPPORT "Include the Amlogic G12A/SM1 DWMAC Ethernet driver" OFF)
    set(BRCM4339_FIRMWARE "" CACHE FILEPATH "Optional BCM4339 firmware blob for CYW43xx Wi-Fi")
    set(BRCM4339_LICENSE "" CACHE FILEPATH "Broadcom firmware license accompanying BCM4339 firmware")
    set(BRCM4339_NVRAM "" CACHE FILEPATH "Optional board-specific BCM4339 NVRAM file")

    foreach(_brcm4339_asset BRCM4339_FIRMWARE BRCM4339_LICENSE BRCM4339_NVRAM)
        if(${_brcm4339_asset})
            if(NOT EXISTS "${${_brcm4339_asset}}")
                message(FATAL_ERROR "ARM64: ${_brcm4339_asset} does not exist: ${${_brcm4339_asset}}")
            endif()
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${${_brcm4339_asset}}")
        endif()
    endforeach()

    if(BRCM4339_FIRMWARE AND NOT BRCM4339_LICENSE)
        message(FATAL_ERROR "ARM64: BRCM4339_FIRMWARE requires BRCM4339_LICENSE")
    endif()
    if(BRCM4339_LICENSE AND NOT BRCM4339_FIRMWARE)
        message(FATAL_ERROR "ARM64: BRCM4339_LICENSE requires BRCM4339_FIRMWARE")
    endif()

    if(VONTAR_X3_SUPPORT AND CYW43XX_WIFI_SUPPORT AND
       (NOT BRCM4339_FIRMWARE OR NOT BRCM4339_NVRAM))
        message(STATUS "Vontar X3 BCM4339 Wi-Fi needs external firmware and board NVRAM inputs")
    endif()

    if((RPI3_SUPPORT OR RPI4_SUPPORT OR RPI5_SUPPORT) AND NOT RPI_SUPPORT)
        message(FATAL_ERROR "ARM64: a Raspberry Pi board profile requires RPI_SUPPORT")
    endif()

    if(RPI_SUPPORT)
        set(RPI_BOOT_DIR "${_ARM64_BOOT_MEDIA_DIR}/rpi")

        if(NOT EXISTS "${RPI_BOOT_DIR}")
            message(FATAL_ERROR "ARM64: RPI_SUPPORT is ON but boot directory not found: ${RPI_BOOT_DIR}")
        endif()

        message(STATUS "ARM64: Raspberry Pi boot files will be embedded at build time")

        # Verify config.txt exists (central boot configuration for all Pi models)
        if(NOT EXISTS "${RPI_BOOT_DIR}/config.txt")
            message(FATAL_ERROR "ARM64: Required RPi boot file missing: ${RPI_BOOT_DIR}/config.txt")
        endif()

        # Check overlays directory exists
        if(NOT EXISTS "${RPI_BOOT_DIR}/overlays")
            message(FATAL_ERROR "ARM64: Required RPi overlays directory missing: ${RPI_BOOT_DIR}/overlays")
        endif()

        # Collect all boot files: UEFI firmware, device trees, GPU firmware, config
        file(GLOB _RPI_BOOT_FILES
            "${RPI_BOOT_DIR}/*.fd"
            "${RPI_BOOT_DIR}/*.dtb"
            "${RPI_BOOT_DIR}/*.elf"
            "${RPI_BOOT_DIR}/*.dat"
            "${RPI_BOOT_DIR}/*.bin"
            "${RPI_BOOT_DIR}/*.txt"
        )

        file(GLOB _RPI_OVERLAY_FILES
            "${RPI_BOOT_DIR}/overlays/*")

        # Add each file as a graft point (filename=fullpath)
        set(_rpi_file_count 0)
        foreach(_full_path ${_RPI_BOOT_FILES})
            get_filename_component(_file "${_full_path}" NAME)
            list(APPEND ARM64_BOOT_GRAFT_POINTS "${_file}=${_full_path}")
            list(APPEND ARM64_BOOT_FILE_DEPS "${_full_path}")
            math(EXPR _rpi_file_count "${_rpi_file_count} + 1")
        endforeach()

        foreach(_full_path ${_RPI_OVERLAY_FILES})
            if(IS_DIRECTORY "${_full_path}")
                continue()
            endif()

            get_filename_component(_file "${_full_path}" NAME)
            list(APPEND ARM64_BOOT_GRAFT_POINTS "overlays/${_file}=${_full_path}")
            list(APPEND ARM64_BOOT_FILE_DEPS "${_full_path}")
            math(EXPR _rpi_file_count "${_rpi_file_count} + 1")
        endforeach()

        # Set individual file paths for scripts that need them
        set(ARM64_RPI_BOOT_DIR "${RPI_BOOT_DIR}")
        set(ARM64_RPI_CONFIG "${RPI_BOOT_DIR}/config.txt")
        set(ARM64_RPI_OVERLAYS_DIR "${RPI_BOOT_DIR}/overlays")

        message(STATUS "ARM64: RPi boot files validated (${_rpi_file_count} files)")
    endif()

    if(VONTAR_X3_SUPPORT)
        set(VONTAR_X3_DTB "${_ARM64_BOOT_MEDIA_DIR}/amlogic/meson-sm1-hk1box-vontar-x3.dtb")
        set(VONTAR_X3_BOOT_DIR "${_ARM64_BOOT_MEDIA_DIR}/amlogic/vontar-x3")
        set(VONTAR_X3_BOOT_SCRIPT "${VONTAR_X3_BOOT_DIR}/boot.scr")
        set(VONTAR_X3_BOOT_SCRIPT_SOURCE "${VONTAR_X3_BOOT_DIR}/boot.cmd")
        set(VONTAR_X3_UBOOT_EXT "" CACHE FILEPATH "Optional Vontar X3 second-stage U-Boot image (u-boot.ext)")
        if(NOT EXISTS "${VONTAR_X3_DTB}")
            message(FATAL_ERROR "Vontar X3: required DTB is missing: ${VONTAR_X3_DTB}")
        endif()
        foreach(_vontar_file "${VONTAR_X3_BOOT_SCRIPT}" "${VONTAR_X3_BOOT_SCRIPT_SOURCE}")
            if(NOT EXISTS "${_vontar_file}")
                message(FATAL_ERROR "Vontar X3: required boot file is missing: ${_vontar_file}")
            endif()
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_vontar_file}")
        endforeach()
        if(VONTAR_X3_UBOOT_EXT)
            if(NOT EXISTS "${VONTAR_X3_UBOOT_EXT}")
                message(FATAL_ERROR "Vontar X3: second-stage U-Boot image not found: ${VONTAR_X3_UBOOT_EXT}")
            endif()
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${VONTAR_X3_UBOOT_EXT}")
            message(STATUS "ARM64: supplied Vontar X3 second-stage U-Boot will be added as u-boot.ext")
        else()
            message(STATUS "ARM64: no u-boot.ext supplied; USB multiboot image needs this firmware file")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${VONTAR_X3_DTB}")
        message(STATUS "ARM64: Vontar X3 device tree and U-Boot USB handoff will be added to the boot partition")
    endif()

    if(H96_MAX_V11_SUPPORT)
        set(H96_MAX_V11_DTB "" CACHE FILEPATH "H96 Max V11 RK3318 device tree blob from the matching Armbian image")
        if(NOT H96_MAX_V11_DTB OR NOT EXISTS "${H96_MAX_V11_DTB}")
            message(FATAL_ERROR
                "H96 Max V11: set H96_MAX_V11_DTB to the matching rk3318-box.dtb from this board's Armbian image")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${H96_MAX_V11_DTB}")
        message(STATUS "ARM64: H96 Max V11 RK3318 DTB will be added to the boot partition")
    endif()

    option(NINTENDO_SWITCH_SUPPORT "Include the Tegra drivers and build the Nintendo Switch SD card that boots LiberNT from hekate" OFF)

    if(NINTENDO_SWITCH_SUPPORT)
        set(NINTENDO_SWITCH_BOOT_DIR "${_ARM64_BOOT_MEDIA_DIR}/nintendo-switch")

        set(NINTENDO_SWITCH_BL33 "${NINTENDO_SWITCH_BOOT_DIR}/bl33.bin")
        set(NINTENDO_SWITCH_BOOT_SCRIPT "${NINTENDO_SWITCH_BOOT_DIR}/boot.scr")
        set(NINTENDO_SWITCH_BOOT_SCRIPT_SOURCE "${NINTENDO_SWITCH_BOOT_DIR}/boot.cmd")
        set(NINTENDO_SWITCH_HEKATE_INI "${NINTENDO_SWITCH_BOOT_DIR}/libernt.ini")
        set(NINTENDO_SWITCH_README "${NINTENDO_SWITCH_BOOT_DIR}/README.txt")
        foreach(_switch_file BL33 BOOT_SCRIPT BOOT_SCRIPT_SOURCE HEKATE_INI README)
            if(NOT EXISTS "${NINTENDO_SWITCH_${_switch_file}}")
                message(FATAL_ERROR "Nintendo Switch: missing boot file ${NINTENDO_SWITCH_${_switch_file}}")
            endif()
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NINTENDO_SWITCH_${_switch_file}}")
        endforeach()

        set(NINTENDO_SWITCH_SD_START 2048)
        set(NINTENDO_SWITCH_SD_SECTORS 2097152)

        message(STATUS "ARM64: Nintendo Switch SD card enabled")
    endif()
endif()
