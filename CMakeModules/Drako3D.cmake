# SPDX-FileCopyrightText: Azahar Emulator Project
# Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
# SPDX-License-Identifier: GPL-3.0-or-later

set(DEKO3D_ROOT "${DEVKITPRO}/libounce")
set(DEKO3D_INCLUDE_DIR "${DEKO3D_ROOT}/include")
set(DEKO3D_LIB_DIR "${DEKO3D_ROOT}/lib/shared")
set(DEKO3D_RELEASE_LIBRARY "${DEKO3D_LIB_DIR}/libdrako3d.so")
set(DEKO3D_DEBUG_LIBRARY "${DEKO3D_LIB_DIR}/libdrako3dd.so")

foreach(_f "${DEKO3D_INCLUDE_DIR}/drako3d.h" "${DEKO3D_INCLUDE_DIR}/drako3d.hpp"
           "${DEKO3D_RELEASE_LIBRARY}" "${DEKO3D_DEBUG_LIBRARY}")
    if(NOT EXISTS "${_f}")
        message(FATAL_ERROR "drako3d not found: ${_f}\nBuild and install drako3d first.")
    endif()
endforeach()

set(DEKOPON_DEKO3D_LIBRARY "${DEKO3D_RELEASE_LIBRARY}" CACHE FILEPATH
    "drako3d library linked into the NRO, e.g. libdrako3dd.so")

# Sources only need to include <deko3d.h>.
set(_deko3d_shim "${CMAKE_BINARY_DIR}/deko3d-shim")
file(CONFIGURE OUTPUT "${_deko3d_shim}/deko3d.h" CONTENT "#pragma once\n#include <drako3d.h>\n")
file(CONFIGURE OUTPUT "${_deko3d_shim}/deko3d.hpp" CONTENT "#pragma once\n#include <drako3d.hpp>\n")

add_library(deko3d INTERFACE)
target_include_directories(deko3d BEFORE INTERFACE "${_deko3d_shim}" "${DEKO3D_INCLUDE_DIR}")
target_link_libraries(deko3d INTERFACE "${DEKOPON_DEKO3D_LIBRARY}")
