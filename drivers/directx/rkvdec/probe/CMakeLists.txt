# PROJECT:     LiberNT RK3328 video codec hardware probe (log-only bring-up helper)
# LICENSE:     GPL-3.0-or-later

add_library(rkvdecprobe MODULE rkvdecprobe.c rkvdecprobe.rc)
set_module_type(rkvdecprobe kernelmodedriver)
add_importlibs(rkvdecprobe ntoskrnl hal)
