# SPDX-FileCopyrightText: Azahar Emulator Project
# Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds parts of lsfg-nx for deko3d frame generation

set(LSFG_NX_ROOT "${CMAKE_SOURCE_DIR}/externals/lsfg-nx" CACHE PATH "Root of the lsfg-nx checkout")

if(NOT EXISTS "${LSFG_NX_ROOT}/runtime/backend/src/executor.cpp")
    message(FATAL_ERROR
        "lsfg-nx sources not found at ${LSFG_NX_ROOT}.\n"
        "Run `git submodule update --init externals/lsfg-nx` or configure with -DENABLE_LSFG=OFF.")
endif()

list(APPEND CMAKE_MODULE_PATH "${LSFG_NX_ROOT}/cmake")
include(LsfgSpirvCross)

set(_lsfg_common "${LSFG_NX_ROOT}/common")
set(_lsfg_backend "${LSFG_NX_ROOT}/runtime/backend")

set(_lsfg_saved_project_version "${PROJECT_VERSION}")
set(PROJECT_VERSION "dekopon")
set(LSFG_GIT_REVISION "unknown")
set(LSFG_GIT_DIRTY "true")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short=12 HEAD
        WORKING_DIRECTORY "${LSFG_NX_ROOT}"
        OUTPUT_VARIABLE _lsfg_revision
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _lsfg_revision_result)
    if(_lsfg_revision_result EQUAL 0 AND _lsfg_revision)
        set(LSFG_GIT_REVISION "${_lsfg_revision}")
    endif()
endif()
configure_file(
    "${_lsfg_common}/version/version.hpp.in"
    "${CMAKE_BINARY_DIR}/lsfg-nx/include/lsfg/common/version.hpp"
    @ONLY)
set(PROJECT_VERSION "${_lsfg_saved_project_version}")

add_library(lsfg_nx STATIC
    "${_lsfg_common}/error/src/error.cpp"
    "${_lsfg_common}/hash/src/sha256.cpp"
    "${_lsfg_common}/pe/src/pe_resources.cpp"
    "${_lsfg_common}/spirv/src/spirv_module.cpp"
    "${_lsfg_common}/shader-set/src/shader_set.cpp"
    "${_lsfg_common}/image-graph/src/image_graph.cpp"
    "${_lsfg_common}/translate/src/translate.cpp"
    "${_lsfg_common}/dksh/src/dksh.cpp"
    "${_lsfg_common}/prepare/src/prepare.cpp"
    "${_lsfg_common}/cache-format/src/cache_format.cpp"
    "${_lsfg_common}/cache-store/src/cache_store.cpp"
    "${_lsfg_backend}/src/binding.cpp"
    "${_lsfg_backend}/src/cache_load.cpp"
    "${_lsfg_backend}/src/layout.cpp"
    "${_lsfg_backend}/src/schedule.cpp"
    "${_lsfg_backend}/src/device.cpp"
    "${_lsfg_backend}/src/executor.cpp"
)

foreach(_component error hash pe spirv shader-set image-graph translate dksh prepare
                   cache-format cache-store)
    target_include_directories(lsfg_nx SYSTEM PUBLIC "${_lsfg_common}/${_component}/include")
endforeach()
target_include_directories(lsfg_nx SYSTEM PUBLIC
    "${_lsfg_backend}/include"
    "${CMAKE_BINARY_DIR}/lsfg-nx/include")

target_link_libraries(lsfg_nx PRIVATE lsfg::spirv_cross)
if (OUNCE)
    target_link_libraries(lsfg_nx PUBLIC deko3d)
else()
    find_library(DEKO3D_LIBRARY NAMES deko3d PATHS "${DEVKITPRO}/libnx/lib" REQUIRED)
    target_link_libraries(lsfg_nx PUBLIC ${DEKO3D_LIBRARY})
endif()
target_compile_options(lsfg_nx PRIVATE -Wno-error)
set_target_properties(lsfg_nx PROPERTIES CXX_STANDARD 20 CXX_EXTENSIONS OFF)
