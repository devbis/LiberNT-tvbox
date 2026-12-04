add_executable(wavplay wavplay.c)
set_module_type(wavplay win32cui)
add_importlibs(wavplay winmm msvcrt kernel32)
add_cd_file(TARGET wavplay DESTINATION reactos/system32 FOR all)
