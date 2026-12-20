
add_subdirectory(serenum)
add_subdirectory(serial)

if((ARCH STREQUAL "arm64") AND VONTAR_X3_SUPPORT)
    add_subdirectory(mesonuart)
endif()
