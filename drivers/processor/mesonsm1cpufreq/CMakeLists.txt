# PROJECT:     LiberNT Amlogic S905X3 and S905X4 CPU frequency driver
# LICENSE:     GPL-3.0-or-later

add_library(mesonsm1cpufreq MODULE mesonsm1cpufreq.c mesonsm1cpufreq.rc)
set_module_type(mesonsm1cpufreq kernelmodedriver)
target_link_libraries(mesonsm1cpufreq fdtdrv mesonsc2)
add_importlibs(mesonsm1cpufreq ntoskrnl hal)
add_cd_file(TARGET mesonsm1cpufreq DESTINATION libernt/system32/drivers NO_CAB FOR all)
add_driver_inf(mesonsm1cpufreq mesonsm1cpufreq.inf)
