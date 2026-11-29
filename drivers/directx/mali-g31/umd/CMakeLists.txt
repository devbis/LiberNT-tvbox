# PROJECT:     LiberNT Mali-G31 user-mode support
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     D3DKMT helper library used by the panfrost winsys
# COPYRIGHT:   Copyright 2026 LiberNT contributors

add_library(malikmt STATIC malikmt.c)
add_dependencies(malikmt psdk)
set_target_properties(malikmt PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${REACTOS_BINARY_DIR}/sdk/lib/malikmt")
