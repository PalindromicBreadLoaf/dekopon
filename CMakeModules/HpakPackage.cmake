# SPDX-FileCopyrightText: Azahar Emulator Project
# Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
# SPDX-License-Identifier: GPL-3.0-or-later

# Writes hpak metadata

foreach(_var PLATFORM VERSION VULKAN DEKO3D_DEBUG ICON OUTPUT_DIR)
    if(NOT DEFINED ${_var})
        message(FATAL_ERROR "HpakPackage.cmake: ${_var} is not set")
    endif()
endforeach()

string(REGEX MATCH "^[0-9]+(\\.[0-9]+)?(\\.[0-9]+)?(\\.[0-9]+)?" _version "${VERSION}")
if(NOT _version)
    message(FATAL_ERROR "HpakPackage.cmake: cannot derive an hpak version from ${VERSION}")
endif()

if(PLATFORM STREQUAL "switch2")
    if(DEKO3D_DEBUG)
        set(_dependencies "\"drako3d-debug\": \"x.x.x\"")
    else()
        set(_dependencies "\"drako3d\": \"x.x.x\"")
    endif()
    if(VULKAN)
        string(APPEND _dependencies ", \"ouncevk\": \"x.x.x\"")
    endif()
elseif(PLATFORM STREQUAL "switch1")
    set(_dependencies "\"libuamrt\": \"x.x.x\"")
    if(VULKAN)
        string(APPEND _dependencies ", \"nvk-dnro\": \"x.x.x\"")
    endif()
else()
    message(FATAL_ERROR "HpakPackage.cmake: unknown PLATFORM ${PLATFORM}")
endif()

string(TIMESTAMP _date "%d/%m/%Y %H:%M" UTC)

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
file(WRITE "${OUTPUT_DIR}/package.json" "{
    \"title\": \"Dekopon\",
    \"author\": \"Azahar Team and PalindromicBreadLoaf\",
    \"version\": \"${_version}\",
    \"description\": \"An unofficial Switch 1/2 port of the Azahar 3DS emulator.\",
    \"details\": \"Play 3DS games on the Nintendo Switch.\",
    \"license\": \"GPL-3.0-or-later\",
    \"changelog\": \"${VERSION}\",
    \"date\": \"${_date}\",
    \"dependencies\": { ${_dependencies} },
    \"requiredDeletion\": [],
    \"userDeletion\": []
}
")
file(COPY_FILE "${ICON}" "${OUTPUT_DIR}/icon.jpg" ONLY_IF_DIFFERENT)
