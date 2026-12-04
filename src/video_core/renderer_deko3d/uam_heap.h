// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>

// The uam blob's malloc/free/new/delete are renamed to this heap (see CMakeModules/Uam.cmake).
extern "C" {
void UamHeapBegin();
void UamHeapEnd();

void* UamHeapExport(void* ptr);
}
