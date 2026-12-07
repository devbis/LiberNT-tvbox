# PROJECT:     LiberNT Mali-450 user-mode support
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     D3DKMT helper library for a Mesa lima winsys
# COPYRIGHT:   Copyright 2026 LiberNT contributors

add_library(m450kmt STATIC m450_pack.c m450kmt.c)
add_dependencies(m450kmt psdk)
set_target_properties(m450kmt PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${REACTOS_BINARY_DIR}/sdk/lib/m450kmt")

# Console test: the clear job through D3DKMT, dxgkrnl and the miniport.
add_executable(m450kmttest m450kmttest.c)
set_module_type(m450kmttest win32cui)
target_link_libraries(m450kmttest m450kmt)
add_importlibs(m450kmttest gdi32 msvcrt kernel32 ntdll)
add_dependencies(m450kmttest psdk)

# OpenGL smoke test for the lima ICD (clear and a triangle, read back).
add_executable(m450gltest m450gltest.c)
set_module_type(m450gltest win32cui)
add_importlibs(m450gltest opengl32 gdi32 user32 msvcrt kernel32)

# Direct3D 9 smoke test (wined3d over the lima OpenGL ICD).
add_executable(m450d3d9test m450d3d9test.c)
set_module_type(m450d3d9test win32cui)
add_importlibs(m450d3d9test d3d9 gdi32 user32 msvcrt kernel32)

# On-screen OpenGL demo for the lima ICD (spinning cube and triangle, FPS).
add_executable(m450gldemo m450gldemo.c)
set_module_type(m450gldemo win32cui)
add_importlibs(m450gldemo opengl32 gdi32 user32 msvcrt kernel32)

# Prints the capabilities of the lima OpenGL ICD that matter to wined3d (extensions, FBO layouts).
add_executable(m450glcaps m450glcaps.c)
set_module_type(m450glcaps win32cui)
add_importlibs(m450glcaps opengl32 gdi32 user32 msvcrt kernel32)

# GDI blit micro benchmark for the desktop output.
add_executable(m450gdibench m450gdibench.c)
set_module_type(m450gdibench win32cui)
add_importlibs(m450gdibench gdi32 user32 msvcrt kernel32)

# Scanout flip test with CPU-filled buffers (red and blue), and restore of the desktop.
add_executable(m450flipraw m450flipraw.c)
set_module_type(m450flipraw win32cui)
target_link_libraries(m450flipraw m450kmt)
add_importlibs(m450flipraw gdi32 user32 msvcrt kernel32 ntdll)
add_dependencies(m450flipraw psdk)

# Run-time GPU clock control.
add_executable(m450clk m450clk.c)
set_module_type(m450clk win32cui)
target_link_libraries(m450clk m450kmt)
add_importlibs(m450clk gdi32 msvcrt kernel32 ntdll)
add_dependencies(m450clk psdk)

# CPU memory bandwidth benchmark.
add_executable(m450membench m450membench.c)
set_module_type(m450membench win32cui)
add_importlibs(m450membench msvcrt kernel32)

# Display overlay (VOP WIN1) test.
add_executable(m450ovl m450ovl.c)
set_module_type(m450ovl win32cui)
target_link_libraries(m450ovl m450kmt)
add_importlibs(m450ovl gdi32 user32 msvcrt kernel32 ntdll)
add_dependencies(m450ovl psdk)

# Direct3D 11 device creation probe (feature levels, driver types).
add_executable(m450d3d11test m450d3d11test.c)
set_module_type(m450d3d11test win32cui)
add_importlibs(m450d3d11test gdi32 user32 msvcrt kernel32)
add_dependencies(m450d3d11test psdk)

# Process CPU time / thread count probe.
add_executable(m450ps m450ps.c)
set_module_type(m450ps win32cui)
add_importlibs(m450ps msvcrt kernel32)
add_dependencies(m450ps psdk)

# Runs a program under the debugger API and logs its debug strings and exceptions.
add_executable(m450dbg m450dbg.c)
set_module_type(m450dbg win32cui)
add_importlibs(m450dbg msvcrt kernel32)
add_dependencies(m450dbg psdk)

# D3DCompile profile probe.
add_executable(m450d3dcomp m450d3dcomp.c)
set_module_type(m450d3dcomp win32cui)
add_importlibs(m450d3dcomp msvcrt kernel32)
add_dependencies(m450d3dcomp psdk)

add_executable(m450gdi2 m450gdi2.c)
set_module_type(m450gdi2 win32cui)
add_importlibs(m450gdi2 msvcrt gdi32 user32 kernel32)
