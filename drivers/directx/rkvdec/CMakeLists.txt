# PROJECT:     LiberNT RK3328 RKVDEC video decoder
# LICENSE:     GPL-3.0-or-later

add_subdirectory(probe)

add_library(rkvdec MODULE rkvdec.c rkvdec.rc)
set_module_type(rkvdec kernelmodedriver)
target_link_libraries(rkvdec fdtdrv)
add_importlibs(rkvdec ntoskrnl hal)
add_cd_file(TARGET rkvdec DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(rkvdec rkvdec.inf)

add_executable(rkvdectool umd/rkvdectool.c)
set_module_type(rkvdectool win32cui)
add_importlibs(rkvdectool msvcrt kernel32)

add_executable(rkvdecdec umd/rkvdecdec.c umd/rkvdec_os_win.c umd/rkvdec_h264.c umd/rkvdec_cabac_tables.c)
set_module_type(rkvdecdec win32cui)
add_importlibs(rkvdecdec msvcrt kernel32)

add_executable(rkvdechevc umd/rkvdechevc.c umd/rkvdec_os_win.c umd/rkvdec_hevc.c umd/rkvdec_hevc_cabac_table.c umd/rkvdec_h264.c umd/rkvdec_cabac_tables.c)
set_module_type(rkvdechevc win32cui)
add_importlibs(rkvdechevc msvcrt kernel32)

# Media Foundation test: decodes through the MFT of msmpeg2vdec (needs msmpeg2vdec.dll registered, see the report)
add_executable(mfthwtest umd/mfthwtest.c umd/rkvdec_hevc.c umd/rkvdec_hevc_cabac_table.c umd/rkvdec_h264.c umd/rkvdec_cabac_tables.c)
set_module_type(mfthwtest win32cui)
target_link_libraries(mfthwtest mfuuid uuid)
add_importlibs(mfthwtest mfplat mf ole32 msvcrt kernel32)
add_dependencies(mfthwtest msmpeg2vdec)
