# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     OpenGL window system host tests
# COPYRIGHT:   Copyright 2026 LiberNT

set(MESA_WGL ${LIBERNT_HOST_SOURCE_ROOT}/submodules/mesa/src/gallium/frontends/wgl)
host_extract(${CMAKE_CURRENT_BINARY_DIR}/stw_buffers.h
    SOURCE ${MESA_WGL}/stw_st.c
    BLOCKS "#define STW_SHARED_BUFFERS" "#define STW_SHARED_BUFFERS" "struct stw_shared_buffer {" "};"
           "struct stw_st_framebuffer {" "};"
    FUNCTIONS stw_st_shared_eligible stw_st_shared_reset stw_st_shared_create stw_st_shared_acquire
              stw_st_shared_buffer_scanout stw_st_shared_buffer stw_st_framebuffer_present_locked
              stw_st_framebuffer_flush_front stw_st_swap_framebuffer_locked)
host_extract(${CMAKE_CURRENT_BINARY_DIR}/stw_validate.h
    SOURCE ${MESA_WGL}/stw_st.c
    BLOCKS "stw_st_framebuffer_validate_locked(" "}")
add_executable(mesa_front_buffer t_front_buffer.c ${CMAKE_CURRENT_BINARY_DIR}/stw_buffers.h
               ${CMAKE_CURRENT_BINARY_DIR}/stw_validate.h)
target_include_directories(mesa_front_buffer PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_options(mesa_front_buffer PRIVATE -Wall -Werror)
add_test(NAME mesa.front_buffer COMMAND mesa_front_buffer)

host_extract(${CMAKE_CURRENT_BINARY_DIR}/stw_present.h
    SOURCE ${MESA_WGL}/stw_framebuffer.c
    FUNCTIONS stw_framebuffer_present_locked)
add_executable(mesa_gdi_present t_gdi_present.c ${CMAKE_CURRENT_BINARY_DIR}/stw_present.h)
target_include_directories(mesa_gdi_present PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_options(mesa_gdi_present PRIVATE -Wall -Werror)
add_test(NAME mesa.gdi_present COMMAND mesa_gdi_present)

add_executable(mesa_icd_registration t_icd_registration.c)
target_compile_options(mesa_icd_registration PRIVATE -Wall -Wextra -Werror)
add_test(NAME mesa.icd_registration COMMAND mesa_icd_registration
    ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mesonsm1vpu/mesonsm1vpu.inf
    ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/rk3328display/rk3328display.inf)
