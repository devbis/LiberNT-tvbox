
spec2def(msmpeg2vdec.dll msmpeg2vdec.spec)

option(MSMPEG2VDEC_USE_RKVDEC "Build the RK3328 RKVDEC and Amlogic SM1 hardware backend into msmpeg2vdec (arm64, H96_MAX_V11_SUPPORT, RK3318_SUPPORT or VONTAR_X3_SUPPORT)" ON)

set(WINEGSTREAMER_DIR ${REACTOS_SOURCE_DIR}/dll/directx/wine/winegstreamer)
set(RKVDEC_UMD_DIR ${REACTOS_SOURCE_DIR}/drivers/directx/rkvdec/umd)
set(MESONVDEC_UMD_DIR ${REACTOS_SOURCE_DIR}/drivers/directx/mesonvdec/umd)

# RK3328 (H96 Max V11 / RK3318): H.264 and HEVC decode on the RKVDEC hardware block through the user-mode libraries of
# drivers/directx/rkvdec/umd. Vontar X3 (S905X3): H.264 through drivers/directx/mesonvdec/umd. Without FFmpeg this replaces the stub (AAC stays unsupported); with FFmpeg both backends
# are built and rkvdec_dispatch.c sends H.264 / HEVC to the hardware, AAC (and H.264 when there is no device) to FFmpeg.
set(_msmpeg2vdec_rkvdec FALSE)
if((ARCH STREQUAL "arm64") AND (H96_MAX_V11_SUPPORT OR RK3318_SUPPORT OR VONTAR_X3_SUPPORT) AND MSMPEG2VDEC_USE_RKVDEC)
    set(_msmpeg2vdec_rkvdec TRUE)
endif()

if(NOT FFMPEG_ROOT AND NOT _msmpeg2vdec_rkvdec)
    # Without FFmpeg the module still ships, so setup can register it, but it
    # neither registers nor creates the decoders.
    add_library(msmpeg2vdec MODULE
        stubs.c
        ${CMAKE_CURRENT_BINARY_DIR}/msmpeg2vdec_stubs.c
        ${CMAKE_CURRENT_BINARY_DIR}/msmpeg2vdec.def)
    set_module_type(msmpeg2vdec win32dll)
    target_link_libraries(msmpeg2vdec wine_dll_canunload)
    add_importlibs(msmpeg2vdec msvcrt kernel32 ntdll)
    add_cd_file(TARGET msmpeg2vdec DESTINATION reactos/system32 FOR all)
    return()
endif()

list(APPEND SOURCE
    main.c
    ffmpeg.c
    ffmpeg_runtime.c
    rsrc.rc
    ${WINEGSTREAMER_DIR}/aac_decoder.c
    ${WINEGSTREAMER_DIR}/video_decoder.c
    ${WINEGSTREAMER_DIR}/wg_sample.c)

if(FFMPEG_ROOT)
    list(APPEND SOURCE ffmpeg.c ffmpeg_runtime.c)
endif()

if(_msmpeg2vdec_rkvdec)
    list(APPEND SOURCE
        rkvdec_backend.c
        rkvdec_dispatch.c
        ${RKVDEC_UMD_DIR}/rkvdec_os_win.c
        ${RKVDEC_UMD_DIR}/rkvdec_h264.c
        ${RKVDEC_UMD_DIR}/rkvdec_cabac_tables.c
        ${RKVDEC_UMD_DIR}/rkvdec_hevc.c
        ${RKVDEC_UMD_DIR}/rkvdec_hevc_cabac_table.c
        ${MESONVDEC_UMD_DIR}/mvdec.c)

    # Both backends implement the wg_transform_* interface; rename theirs so rkvdec_dispatch.c can provide the real names.
    set(_wg_transform_api wg_transform_create_mf wg_transform_destroy wg_transform_push_data wg_transform_read_data
        wg_transform_get_status wg_transform_get_output_type wg_transform_set_output_type wg_transform_drain
        wg_transform_flush wg_transform_notify_qos check_video_transform_support check_audio_transform_support)
    set(_rkvdec_renames)
    set(_ffmpeg_renames)
    foreach(_fn ${_wg_transform_api})
        list(APPEND _rkvdec_renames "${_fn}=rkvdec_${_fn}")
        list(APPEND _ffmpeg_renames "${_fn}=ffmpeg_${_fn}")
    endforeach()
    set_source_files_properties(rkvdec_backend.c PROPERTIES COMPILE_DEFINITIONS "${_rkvdec_renames}")
    if(FFMPEG_ROOT)
        set_source_files_properties(ffmpeg.c PROPERTIES COMPILE_DEFINITIONS "${_ffmpeg_renames}")
    endif()
endif()

add_library(msmpeg2vdec MODULE
    ${SOURCE}
    ${CMAKE_CURRENT_BINARY_DIR}/msmpeg2vdec_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/msmpeg2vdec.def)

add_idl_reg_scripts(msmpeg2vdec registry msmpeg2vdec_classes.idl)
target_include_directories(msmpeg2vdec BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${WINEGSTREAMER_DIR})
target_compile_definitions(msmpeg2vdec PRIVATE __WINESRC__)
if(FFMPEG_ROOT)
    target_include_directories(msmpeg2vdec PRIVATE "${FFMPEG_ROOT}/include")
    target_compile_definitions(msmpeg2vdec PRIVATE MSMPEG2VDEC_FFMPEG)
endif()
if(_msmpeg2vdec_rkvdec)
    add_registry_inf(msmpeg2vdec_rkvdec_reg.inf)
    target_include_directories(msmpeg2vdec PRIVATE ${RKVDEC_UMD_DIR} ${MESONVDEC_UMD_DIR})
    target_compile_definitions(msmpeg2vdec PRIVATE MSMPEG2VDEC_RKVDEC)
endif()
set_module_type(msmpeg2vdec win32dll)
target_link_libraries(msmpeg2vdec strmbase mfuuid dx10guid dmoguids strmiids wmcodecdspuuid uuid wine wine_dll_canunload wine_dll_register)
add_importlibs(msmpeg2vdec mf mfplat ole32 oleaut32 user32 msvcrt kernel32 ntdll)
add_dependencies(msmpeg2vdec wineheaders dxsdk)
if(FFMPEG_ROOT)
    add_dependencies(msmpeg2vdec ffmpeg)
endif()
add_cd_file(TARGET msmpeg2vdec DESTINATION reactos/system32 FOR all)
set_wine_module(msmpeg2vdec)
