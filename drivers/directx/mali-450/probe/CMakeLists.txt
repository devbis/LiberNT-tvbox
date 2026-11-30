# PROJECT:     LiberNT Mali-450 hardware probe (log-only bring-up helper)
# LICENSE:     GPL-3.0-or-later

add_library(m450probe MODULE m450probe.c m450probe.rc)
set_module_type(m450probe kernelmodedriver)
add_importlibs(m450probe ntoskrnl hal)

# GP + PP clear job through the miniport's own hardware layer; logs the result to the kernel log.
add_library(m450selftest MODULE
    m450selftest.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../mali450_hw.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../mali450_pgt.c
    m450selftest.rc)
target_include_directories(m450selftest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
set_module_type(m450selftest kernelmodedriver)
add_importlibs(m450selftest ntoskrnl hal)
