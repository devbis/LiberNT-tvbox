# PROJECT:     LiberNT Amlogic SC2 support library
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Build the library
# COPYRIGHT:   Copyright 2026 LiberNT

add_library(mesonsc2 mesonsc2.c securecall.c)
add_dependencies(mesonsc2 bugcodes xdk)
target_link_libraries(mesonsc2 fdtdrv)
