// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <borealis.hpp>
#include <borealis/views/cells/cell_bool.hpp>

#include "citra_switch/config.h"
#include "citra_switch/custom_layouts.h"
#include "citra_switch/input.h"
#include "citra_switch/settings_menu.h"
#include "citra_switch/shell/shell_common.h"
#include "citra_switch/shell/shell_file_picker.h"
#include "citra_switch/shell/shell_settings.h"
#include "citra_switch/shell/shell_updater.h"

namespace SwitchFrontend::Shell {

namespace {

bool s_settings_dirty = false;

struct PerGameSession {
    std::uint64_t program_id{};
    std::string title;
    bool dirty{};
};

std::optional<PerGameSession> s_per_game;

// Saves and drops the per-game overrides once the editor is gone.
class PerGameGuard {
public:
    PerGameGuard() = default;
    ~PerGameGuard() {
        if (!s_per_game) {
            return;
        }
        if (s_per_game->dirty) {
            SavePerGameConfig();
            const std::string text = CountPerGameOverrides() == 0
                                         ? "Cleared the settings for " + s_per_game->title
                                         : "Saved settings for " + s_per_game->title;
            brls::sync([text] { brls::Application::notify(text); });
        }
        ClearPerGameConfig();
        s_per_game.reset();
    }

    PerGameGuard(const PerGameGuard&) = delete;
    PerGameGuard& operator=(const PerGameGuard&) = delete;
};

void MarkDirty() {
    if (s_per_game) {
        s_per_game->dirty = true;
    } else {
        s_settings_dirty = true;
    }
}

void Edit(const SettingsRow& row, int dir) {
    if (s_per_game && row.set_global && row.using_global()) {
        row.set_global(false);
    }
    row.step(dir);
    MarkDirty();
}

bool DpadHeld(brls::ControllerButton button) {
    return brls::Application::getControllerState().buttons[button];
}

void PromptInto(const char* header, const char* guide, const std::string& initial, int max_length,
                const std::function<void(const std::string&)>& apply) {
    if (const auto text = PromptText(header, guide, initial, max_length)) {
        apply(*text);
    }
}

void OpenLayoutCycle() {
    auto* box = CreatePageBox();
    AddNote(box, "The layouts the Cycle Screen Layout button cycles through in game.");
    for (int i = 0; i < GetScreenLayoutCount(); ++i) {
        auto* cell = new brls::BooleanCell();
        cell->init(GetScreenLayoutName(i), (GetLayoutCycleMask() & (1u << i)) != 0,
                   [i](bool on) {
                       const std::uint32_t bit = 1u << i;
                       SetLayoutCycleMask(on ? GetLayoutCycleMask() | bit
                                             : GetLayoutCycleMask() & ~bit);
                       s_settings_dirty = true;
                   });
        box->addView(cell);
    }
    brls::Application::pushActivity(CreatePageActivity("Layout cycle", WrapPage(box)));
}

void OpenCustomLayouts() {
    auto* box = CreatePageBox();
    AddNote(box,
            "Draw a layout while playing a game from Quick Menu > Display > Layout Editor.");
    for (int slot = 0; slot < kNumCustomLayouts; ++slot) {
        const auto describe = [slot] {
            return std::string{LayoutOrientationName(GetCustomLayout(slot).orientation)};
        };
        Row* cell = AddCell(box, CustomLayoutName(slot), describe(), {});
        cell->registerClickAction([slot, cell, describe](brls::View*) {
            ShowDropdown(CustomLayoutName(slot), {"Rename", "Reset to default"}, 0,
                         [slot, cell, describe](int choice) {
                             CustomLayout layout = GetCustomLayout(slot);
                             if (choice == 0) {
                                 PromptInto("Layout name", "Name this layout", layout.name, 24,
                                            [&](const std::string& text) {
                                                layout.name = text;
                                            });
                             } else {
                                 layout = {};
                                 layout.name = "Custom " + std::to_string(slot + 1);
                                 ApplyPresetTo(layout, LayoutPreset::Stack);
                             }
                             SetCustomLayout(slot, layout);
                             SaveCustomLayouts();
                             cell->setText(CustomLayoutName(slot));
                             cell->setDetailText(describe());
                         });
            return true;
        });
    }
    brls::Application::pushActivity(CreatePageActivity("Custom layouts", WrapPage(box)));
}

class RemapCell : public Row {
public:
    explicit RemapCell(MappableControl control) : control(control) {
        setText(ControlName(control));
        registerClickAction([this](brls::View*) {
            Step(+1);
            return true;
        });
        registerAction(
            "", brls::BUTTON_NAV_LEFT,
            [this](brls::View*) { return DpadHeld(brls::BUTTON_LEFT) && Step(-1); }, true, true);
        registerAction(
            "", brls::BUTTON_NAV_RIGHT,
            [this](brls::View*) { return DpadHeld(brls::BUTTON_RIGHT) && Step(+1); }, true, true);
        registerAction("Unbind", brls::BUTTON_X, [this](brls::View*) {
            SetMapping(this->control, InputButton::None);
            return true;
        });
        registerAction("Default", brls::BUTTON_Y, [this](brls::View*) {
            SetMapping(this->control, DefaultMapping(this->control));
            return true;
        });
    }

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override {
        const std::string value = PhysicalButtonName(GetMapping(control));
        if (value != shown) {
            setDetailText(value);
            shown = value;
        }
        Row::draw(vg, x, y, width, height, style, ctx);
    }

private:
    bool Step(int dir) {
        const int next =
            (static_cast<int>(GetMapping(control)) + dir + NumBindingChoices) % NumBindingChoices;
        SetMapping(control, static_cast<InputButton>(next));
        return true;
    }

    MappableControl control;
    std::string shown;
};

class RemapPage : public brls::Box {
public:
    RemapPage() : brls::Box(brls::Axis::COLUMN) {
        auto* box = CreatePageBox();
        AddNote(box, "A or d-pad cycles a binding, X unbinds it, and Y restores the default.");
        for (int i = 0; i < NumMappableControls; ++i) {
            box->addView(new RemapCell(static_cast<MappableControl>(i)));
        }
        auto* scroll = WrapPage(box);
        scroll->setGrow(1);
        addView(scroll);
    }

    ~RemapPage() override {
        ApplyButtonMappings();
        SaveConfig();
    }
};

void OpenResetPresets() {
    std::vector<std::string> labels;
    for (int i = 0; i < NumSettingsPresets; ++i) {
        const auto preset = static_cast<SettingsPreset>(i);
        labels.push_back(std::string{SettingsPresetName(preset)} + " - " +
                         SettingsPresetSummary(preset));
    }
    ShowDropdown("Reset all settings", labels, 0, [](int index) {
        const auto preset = static_cast<SettingsPreset>(index);
        const std::string name = SettingsPresetName(preset);
        const std::string text =
            preset == SettingsPreset::Default
                ? "Reset to Default settings?\n\nEvery setting returns to its default for this "
                  "version, controller mappings included. Your folders, titles and saves "
                  "are untouched."
                : "Reset to " + name + " settings?\n\nEvery setting is reset, then the " + name +
                      " preset is applied. Mappings are reset too.\n\nThis preset can break "
                      "some games.";
        Confirm(text, "Reset", [preset] {
            ResetSettings(preset);
            // ResetSettings() has already written the new values out.
            s_settings_dirty = false;
            brls::Application::notify("Settings reset to " +
                                      std::string{SettingsPresetName(preset)});
        });
    });
}

void OpenCountryPicker() {
    const std::vector<CountryOption>& options = CountryOptions();
    std::vector<std::string> labels;
    int selected = 0;
    for (std::size_t i = 0; i < options.size(); ++i) {
        labels.emplace_back(options[i].name);
        if (options[i].code == GetProfileCountry()) {
            selected = static_cast<int>(i);
        }
    }
    ShowDropdown("Country", labels, selected, [](int index) {
        SetProfileCountry(CountryOptions()[index].code);
        MarkDirty();
    });
}

void InstallUniqueData(UniqueDataFile file) {
    const std::string name{UniqueDataFileName(file)};
    if (file != UniqueDataFile::Movable && IsConsoleLinked()) {
        brls::Application::notify("Unlink the console before replacing " + name);
        return;
    }
    brls::Application::pushActivity(
        CreateFilePickerActivity("Select " + name, "sdmc:/", [file, name](const std::string& path) {
            if (InstallUniqueDataFile(file, path)) {
                RefreshUniqueDataStatus();
                brls::Application::notify(name + " installed");
            } else {
                brls::Application::notify("Could not install " + name);
            }
        }));
}

void OpenSettingsModal(SettingsModal modal) {
    switch (modal) {
    case SettingsModal::LayoutCycle:
        OpenLayoutCycle();
        break;
    case SettingsModal::CustomLayouts:
        OpenCustomLayouts();
        break;
    case SettingsModal::ControllerMap:
        brls::Application::pushActivity(CreatePageActivity("Controller mapping", new RemapPage()));
        break;
    case SettingsModal::LogFilter:
        PromptInto("Log filter", "e.g. *:Info Render:Debug", GetLogFilter(), 255,
                   [](const std::string& text) {
                       SetLogFilter(text);
                       MarkDirty();
                   });
        break;
    case SettingsModal::ResetDefaults:
        OpenResetPresets();
        break;
    case SettingsModal::ClearShaderCache:
        Confirm("Clear the shader cache?\n\nEvery game's compiled shaders and pipelines will be "
                "deleted. Expect stutters on your next run of any given game.",
                "Clear", [] {
                    const std::uint64_t freed = ClearShaderCache();
                    RefreshShaderCacheSize();
                    brls::Application::notify("Shader cache cleared, " + FormatSize(freed) +
                                              " freed");
                });
        break;
    case SettingsModal::CheckForUpdates:
        Updater::CheckForUpdates();
        break;
    case SettingsModal::ReleaseNotes:
        Updater::ShowReleaseNotes();
        break;
    case SettingsModal::Username:
        PromptInto("Username", "Name shown to other consoles", GetProfileUsername(), 10,
                   [](const std::string& text) {
                       SetProfileUsername(text);
                       MarkDirty();
                   });
        break;
    case SettingsModal::Country:
        OpenCountryPicker();
        break;
    case SettingsModal::FixedClock:
        PromptInto("Fixed clock time", "YYYY-MM-DD HH:MM:SS", GetFixedClockText(), 19,
                   [](const std::string& text) {
                       if (SetFixedClockText(text)) {
                           MarkDirty();
                       } else {
                           brls::Application::notify("Enter the time as YYYY-MM-DD HH:MM:SS");
                       }
                   });
        break;
    case SettingsModal::InitTicksValue:
        PromptInto("Initial ticks", "CPU tick count", GetInitTicksText(), 20,
                   [](const std::string& text) {
                       SetInitTicksText(text);
                       MarkDirty();
                   });
        break;
    case SettingsModal::ConsoleId:
        Confirm("Generate a new console ID?\n\nThe current virtual console ID is replaced and "
                "cannot be recovered. Some applications react badly to the change.\n\nThis can "
                "fail on an outdated config save.",
                "Generate", [] {
                    RegenerateConsoleId();
                    brls::Application::notify("Console ID regenerated");
                });
        break;
    case SettingsModal::MacAddress:
        Confirm("Generate a new MAC address?\n\nThe current MAC address is replaced with a random "
                "one. Keep the old one if you took it from your own console.",
                "Generate", [] {
                    RegenerateMacAddress();
                    brls::Application::notify("MAC address regenerated");
                });
        break;
    case SettingsModal::UnlinkConsole:
        if (!IsConsoleLinked()) {
            brls::Application::notify("No console is linked");
            break;
        }
        Confirm("Unlink this console?\n\nThe OTP, SecureInfo, and LocalFriendCodeSeed are "
                "removed, your friend list resets, and you are logged out of your NNID/PNID. "
                "System and eShop titles stay locked until you link it again.\n\nSave data is not "
                "touched.",
                "Unlink", [] {
                    UnlinkConsole();
                    RefreshUniqueDataStatus();
                    brls::Application::notify("Console unlinked");
                });
        break;
    case SettingsModal::InstallSecureInfo:
    case SettingsModal::InstallFriendCodeSeed:
    case SettingsModal::InstallOtp:
    case SettingsModal::InstallMovable:
        InstallUniqueData(static_cast<UniqueDataFile>(
            static_cast<int>(modal) - static_cast<int>(SettingsModal::InstallSecureInfo)));
        break;
    default:
        break;
    }
}

class SettingCell : public Row {
public:
    SettingCell(SettingsRow row, brls::Label* footer) : row(std::move(row)), footer(footer) {
        setText(this->row.label);
        registerClickAction([this](brls::View*) {
            Activate();
            return true;
        });
        registerAction(
            "", brls::BUTTON_NAV_LEFT,
            [this](brls::View*) { return DpadHeld(brls::BUTTON_LEFT) && Step(-1); }, true, true);
        registerAction(
            "", brls::BUTTON_NAV_RIGHT,
            [this](brls::View*) { return DpadHeld(brls::BUTTON_RIGHT) && Step(+1); }, true, true);
        if (s_per_game && this->row.set_global) {
            registerAction("Use global", brls::BUTTON_X, [this](brls::View*) {
                this->row.set_global(!this->row.using_global());
                s_per_game->dirty = true;
                UpdateFooter();
                return true;
            });
        }
    }

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override {
        Refresh();
        Row::draw(vg, x, y, width, height, style, ctx);
    }

    void onFocusGained() override {
        Row::onFocusGained();
        UpdateFooter();
    }

private:
    bool Overridden() const {
        return s_per_game && row.using_global && !row.using_global();
    }

    void Refresh() {
        const std::string value = row.value ? row.value() : std::string{};
        const bool overridden = Overridden();
        if (value == shown && overridden == shown_overridden) {
            return;
        }
        setDetailText(value);
        setDetailTextColor(ThemeColour(overridden ? "brls/accent" : "brls/list/listItem_value_color"));
        shown = value;
        shown_overridden = overridden;
    }

    void UpdateFooter() {
        std::string text = row.description;
        if (s_per_game && row.using_global) {
            text += (text.empty() ? "" : "\n") +
                    std::string{Overridden() ? "Overridden for this game."
                                             : "Using the global value."};
        }
        footer->setText(text);
    }

    void Activate() {
        if (row.modal != SettingsModal::None) {
            OpenSettingsModal(row.modal);
            return;
        }
        if (row.options && row.choose_option) {
            OpenOptionPicker();
            return;
        }
        if (!row.step) {
            return;
        }
        const std::string before = row.value ? row.value() : std::string{};
        Edit(row, row.boolean && row.boolean() ? -1 : +1);
        if (row.value && row.value() == before &&
            brls::Application::getInputType() == brls::InputType::TOUCH) {
            StepToFirst();
        }
        UpdateFooter();
    }

    void StepToFirst() {
        for (int i = 0; i < 1000; ++i) {
            const std::string before = row.value();
            row.step(-1);
            if (row.value() == before) {
                return;
            }
        }
    }

    void OpenOptionPicker() {
        ShowDropdown(row.label, row.options(), row.selected_option ? row.selected_option() : 0,
                     [this, alive = std::weak_ptr<void>{alive_token}](int index) {
                         if (alive.expired()) {
                             return;
                         }
                         if (s_per_game && row.set_global && row.using_global()) {
                             row.set_global(false);
                         }
                         row.choose_option(index);
                         MarkDirty();
                         UpdateFooter();
                     });
    }

    bool Step(int dir) {
        if (row.modal != SettingsModal::None) {
            if (dir > 0) {
                OpenSettingsModal(row.modal);
            }
            return true;
        }
        if (!row.step) {
            return false;
        }
        Edit(row, dir);
        UpdateFooter();
        return true;
    }

    SettingsRow row;
    brls::Label* footer;
    std::shared_ptr<void> alive_token{std::make_shared<char>()};
    std::string shown;
    bool shown_overridden{};
};

brls::View* CreateRowsPage(std::vector<SettingsRow> rows);

void OpenSettingsSearch() {
    const auto query = PromptText("Search settings", "Name of a setting", {}, 40);
    if (!query || query->empty()) {
        return;
    }
    RefreshShaderCacheSize();
    RefreshUniqueDataStatus();
    std::vector<SettingsRow> rows =
        s_per_game ? BuildGameSearchRows(*query) : BuildSearchRows(*query);
    if (rows.empty()) {
        brls::Application::notify("No setting matches \"" + *query + "\"");
        return;
    }
    brls::Application::pushActivity(
        CreatePageActivity("Search: " + *query, CreateRowsPage(std::move(rows))));
}

brls::View* CreateRowsPage(std::vector<SettingsRow> rows) {
    auto* page = new brls::Box(brls::Axis::COLUMN);
    page->setGrow(1);

    auto* box = CreatePageBox();
    auto* scroll = WrapPage(box);
    scroll->setGrow(1);
    page->addView(scroll);

    auto* footer = new brls::Label();
    footer->setFontSize(16);
    footer->setTextColor(ThemeColour("brls/header/subtitle"));
    footer->setVerticalAlign(brls::VerticalAlign::TOP);

    auto* footer_box = new brls::Box(brls::Axis::COLUMN);
    footer_box->setMargins(8, 60, 16, 60);
    footer_box->setHeight(64);
    footer_box->addView(footer);
    page->addView(footer_box);

    if (rows.empty()) {
        AddNote(box, "Nothing here can be set per game.");
    }
    for (SettingsRow& row : rows) {
        if (row.is_header) {
            AddHeader(box, row.label);
        } else {
            box->addView(new SettingCell(std::move(row), footer));
        }
    }

    page->registerAction("Search", brls::BUTTON_Y, [](brls::View*) {
        brls::sync(OpenSettingsSearch);
        return true;
    });
    return page;
}

} // namespace

brls::View* CreateSettingsPage(Category category) {
    if (category == Category::Graphics) {
        RefreshShaderCacheSize();
    } else if (category == Category::Console) {
        RefreshUniqueDataStatus();
    }
    return CreateRowsPage(s_per_game ? BuildGameCategoryRows(category)
                                     : BuildCategoryRows(category));
}

void OpenPerGameSettings(const GameEntry& game) {
    if (game.program_id == 0) {
        brls::Application::notify("This title has no title ID to attach settings to");
        return;
    }
    CommitSettingsIfDirty();
    s_per_game = PerGameSession{game.program_id, game.title, false};
    ApplyPerGameConfig(game.program_id);

    auto guard = std::make_shared<PerGameGuard>();
    auto* tabs = new brls::TabFrame();
    for (int i = 0; i < NumCategories; ++i) {
        const auto category = static_cast<Category>(i);
        if (CategoryHasOverridables(category)) {
            tabs->addTab(CategoryName(category), [guard, category] {
                return DeferPage([category] { return CreateSettingsPage(category); });
            });
        }
    }
    brls::Application::pushActivity(CreatePageActivity("Settings for " + game.title, tabs));
}

void CommitSettingsIfDirty() {
    if (s_settings_dirty) {
        CommitSettings();
        s_settings_dirty = false;
    }
}

} // namespace SwitchFrontend::Shell
