// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <borealis.hpp>

namespace SwitchFrontend::Shell {

NVGcolor ThemeColour(const std::string& name);

// A DetailCell
class Row : public brls::Box {
public:
    Row();

    void setText(const std::string& text);
    void setTextColor(NVGcolor color);
    void setDetailText(const std::string& text);
    void setDetailTextColor(NVGcolor color);

private:
    void OnTap(brls::GestureState state, brls::Sound* sound);
    bool Click();

    brls::Label* title;
    brls::Label* detail;
    brls::Time last_tap{};
};

brls::Box* CreatePageBox();
brls::ScrollingFrame* WrapPage(brls::Box* box);
void AddHeader(brls::Box* box, const std::string& title);
brls::Label* AddNote(brls::Box* box, const std::string& text);

Row* AddCell(brls::Box* box, const std::string& text, const std::string& detail,
             std::function<void()> action);

// An AppletFrame activity
brls::View* DeferPage(std::function<brls::View*()> create);

brls::Activity* CreatePageActivity(const std::string& title, brls::View* content);

void ShowMessage(const std::string& text);
void Confirm(const std::string& text, const std::string& accept, std::function<void()> accepted,
             std::function<void()> declined = {});
void ShowDropdown(const std::string& title, const std::vector<std::string>& labels, int selected,
                  std::function<void(int)> chosen);

std::optional<std::string> PromptText(const std::string& header, const std::string& guide,
                                      const std::string& initial, int max_length);

bool RunInBackground(const std::string& message, std::function<void()> work,
                     std::function<void()> done, std::function<std::string()> progress = {});
bool IsBackgroundTaskRunning();
void PumpBackgroundTask();
void WaitForBackgroundTask();

} // namespace SwitchFrontend::Shell
