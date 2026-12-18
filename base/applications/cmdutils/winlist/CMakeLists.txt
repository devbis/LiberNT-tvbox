
add_executable(winlist winlist.c)
set_module_type(winlist win32cui UNICODE)
add_importlibs(winlist msvcrt user32 kernel32)
add_cd_file(TARGET winlist DESTINATION reactos/system32 FOR all)
