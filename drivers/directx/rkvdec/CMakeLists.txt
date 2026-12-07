# PROJECT:     LiberNT RK3328 RKVDEC video decoder
# LICENSE:     GPL-3.0-or-later

add_subdirectory(probe)

add_library(rkvdec MODULE rkvdec.c rkvdec.rc)
set_module_type(rkvdec kernelmodedriver)
add_importlibs(rkvdec ntoskrnl hal)

add_executable(rkvdectool umd/rkvdectool.c)
set_module_type(rkvdectool win32cui)
add_importlibs(rkvdectool msvcrt kernel32)

add_executable(rkvdecdec umd/rkvdecdec.c umd/rkvdec_h264.c umd/rkvdec_cabac_tables.c)
set_module_type(rkvdecdec win32cui)
add_importlibs(rkvdecdec msvcrt kernel32)

add_executable(rkvdechevc umd/rkvdechevc.c umd/rkvdec_hevc.c umd/rkvdec_hevc_cabac_table.c umd/rkvdec_h264.c umd/rkvdec_cabac_tables.c)
set_module_type(rkvdechevc win32cui)
add_importlibs(rkvdechevc msvcrt kernel32)
