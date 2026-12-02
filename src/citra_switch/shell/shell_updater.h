// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace SwitchFrontend::Shell::Updater {

void RunStartupChecks();

void CheckForUpdates();
void ShowReleaseNotes();

void Pump();

void Stop();

} // namespace SwitchFrontend::Shell::Updater
