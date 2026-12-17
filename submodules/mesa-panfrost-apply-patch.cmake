# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 LiberNT contributors

foreach(_required PATCH_EXECUTABLE SOURCE_DIR PATCH_FILE)
    if(NOT DEFINED ${_required} OR "${${_required}}" STREQUAL "")
        message(FATAL_ERROR "Missing ${_required} for the Mesa Panfrost target patch")
    endif()
endforeach()

set(_targets_file "${SOURCE_DIR}/cmake/PanfrostTargets.cmake")
if(NOT EXISTS "${_targets_file}")
    return()
endif()

file(READ "${_targets_file}" _targets)
set(_guard [=[if(EXISTS "${MESA_LIBERNT_SOURCE_DIR}/dll/directx/softgpuum/softgpuum.c")]=])
string(FIND "${_targets}" "${_guard}" _guard_offset)
if(NOT _guard_offset EQUAL -1)
    return()
endif()

set(_legacy_target [=[add_library(malid3d9 SHARED EXCLUDE_FROM_ALL]=])
string(FIND "${_targets}" "${_legacy_target}" _target_offset)
if(_target_offset EQUAL -1)
    return()
endif()

execute_process(
    COMMAND "${PATCH_EXECUTABLE}" -p1 -i "${PATCH_FILE}"
    WORKING_DIRECTORY "${SOURCE_DIR}"
    RESULT_VARIABLE _patch_result
    OUTPUT_VARIABLE _patch_output
    ERROR_VARIABLE _patch_error)
if(NOT _patch_result EQUAL 0)
    message(FATAL_ERROR "Failed to patch Mesa Panfrost target declaration: ${_patch_output}${_patch_error}")
endif()
