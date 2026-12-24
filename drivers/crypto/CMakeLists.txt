
add_subdirectory(cng)
add_subdirectory(ksecdd)
if((ARCH STREQUAL "arm64") AND VONTAR_X3_SUPPORT)
    add_subdirectory(mesonrng)
endif()
