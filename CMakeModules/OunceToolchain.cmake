# SPDX-FileCopyrightText: Azahar Emulator Project
# Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
# SPDX-License-Identifier: GPL-3.0-or-later

if(NOT DEFINED ENV{DEVKITPRO} AND NOT DEVKITPRO)
    message(FATAL_ERROR "Set DEVKITPRO in the environment before configuring.")
endif()

set(OUNCE_SHARED ON CACHE BOOL "Link against libounce.so" FORCE)

include($ENV{DEVKITPRO}/libounce/cmake/Switch2.cmake)
