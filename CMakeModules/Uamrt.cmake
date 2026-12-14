# SPDX-FileCopyrightText: Azahar Emulator Project
# Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
# SPDX-License-Identifier: GPL-3.0-or-later

set(UAMRT_ROOT "${CMAKE_SOURCE_DIR}/../libuamrt" CACHE PATH
    "libuamrt checkout with the built module")
set(DLINK_ROOT "${CMAKE_SOURCE_DIR}/../libnx-dlink" CACHE PATH
    "libnx-dlink checkout containing lib/libdlink.a")

set(_uamrt_sources
    "${UAMRT_ROOT}/dnro/uamrt_dnro_host.c"
    "${UAMRT_ROOT}/dnro/uamrt_dnro_stubs.c"
    "${UAMRT_ROOT}/build-dnro/source/uamrt_dnro_imports.c"
)

foreach(_f ${_uamrt_sources} "${DLINK_ROOT}/lib/libdlink.a")
    if (NOT EXISTS "${_f}")
        message(FATAL_ERROR "${_f} not found. Build uamrt.dnro in ${UAMRT_ROOT}"
        "and libdlink in ${DLINK_ROOT}.")
    endif()
endforeach()

add_library(uamrt_dnro STATIC ${_uamrt_sources})
target_include_directories(uamrt_dnro
    PUBLIC "${UAMRT_ROOT}/include" "${UAMRT_ROOT}/dnro"
    PRIVATE "${DLINK_ROOT}/include" "$ENV{DEVKITPRO}/libnx/include")
target_compile_definitions(uamrt_dnro PRIVATE __SWITCH__)
set_target_properties(uamrt_dnro PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
target_link_libraries(uamrt_dnro PUBLIC "${DLINK_ROOT}/lib/libdlink.a")
target_disable_warnings(uamrt_dnro)
target_compile_options(uamrt_dnro PRIVATE -Wno-error)
