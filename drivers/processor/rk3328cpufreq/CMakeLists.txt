# PROJECT:     LiberNT RK3328/RK3318 CPU frequency driver
# LICENSE:     GPL-3.0-or-later

add_library(rk3328cpufreq MODULE rk3328cpufreq.c rk3328cpufreq.rc)
set_module_type(rk3328cpufreq kernelmodedriver)
target_link_libraries(rk3328cpufreq fdtdrv)
add_importlibs(rk3328cpufreq ntoskrnl hal)
add_cd_file(TARGET rk3328cpufreq DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(rk3328cpufreq rk3328cpufreq.inf)
