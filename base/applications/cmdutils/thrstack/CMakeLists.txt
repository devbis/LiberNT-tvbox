
add_executable(thrstack thrstack.c)
set_module_type(thrstack win32cui UNICODE)
add_importlibs(thrstack msvcrt psapi kernel32)
add_cd_file(TARGET thrstack DESTINATION reactos/system32 FOR all)
