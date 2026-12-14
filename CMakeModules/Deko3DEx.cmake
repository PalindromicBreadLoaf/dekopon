# SPDX-FileCopyrightText: Azahar Emulator Project
# Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
# SPDX-License-Identifier: GPL-3.0-or-later

set(DEKO3D_EX_ROOT "${CMAKE_SOURCE_DIR}/../deko3d-ex" CACHE PATH "Root of the deko3d-ex checkout")

if (DEKOPON_DEKO3D_LIBRARY MATCHES "/libnx/lib/")
    unset(DEKOPON_DEKO3D_LIBRARY CACHE)
endif()
set(DEKOPON_DEKO3D_LIBRARY "${DEKO3D_EX_ROOT}/lib/libdeko3d.a" CACHE FILEPATH
    "deko3d-ex archive linked into the NRO")

foreach(_f "${DEKO3D_EX_ROOT}/include/deko3d.h" "${DEKOPON_DEKO3D_LIBRARY}")
    if (NOT EXISTS "${_f}")
        message(FATAL_ERROR "deko3d-ex not found: ${_f}\nRun `make` in ${DEKO3D_EX_ROOT}.")
    endif()
endforeach()

add_library(deko3d INTERFACE)
target_include_directories(deko3d BEFORE INTERFACE "${DEKO3D_EX_ROOT}/include")
target_link_libraries(deko3d INTERFACE "${DEKOPON_DEKO3D_LIBRARY}")
