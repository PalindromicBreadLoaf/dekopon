// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "citra_switch/usb_storage.h"

namespace SwitchFrontend {

namespace {
const std::string unsupported = "USB storage is not available on Switch 2";
}

bool InitUsbStorage() {
    return false;
}

void ShutdownUsbStorage() {}

bool IsUsbStorageAvailable() {
    return false;
}

const std::string& UsbStorageError() {
    return unsupported;
}

std::vector<UsbVolume> GetUsbVolumes() {
    return {};
}

bool ConsumeUsbStorageChange() {
    return false;
}

} // namespace SwitchFrontend
