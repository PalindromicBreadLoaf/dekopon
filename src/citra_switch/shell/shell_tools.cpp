// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include <borealis.hpp>

#include "citra_switch/config.h"
#include "citra_switch/menu_data.h"
#include "citra_switch/shell/shell.h"
#include "citra_switch/shell/shell_common.h"
#include "citra_switch/shell/shell_file_picker.h"
#include "citra_switch/shell/shell_library.h"
#include "citra_switch/shell/shell_tools.h"
#include "common/horizon_boost.h"

namespace SwitchFrontend::Shell {

namespace {

std::string FormatTitleId(std::uint64_t program_id) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%016llX", static_cast<unsigned long long>(program_id));
    return buf;
}

std::string Trim(const std::string& text) {
    const auto first = std::find_if_not(text.begin(), text.end(),
                                        [](unsigned char c) { return std::isspace(c) != 0; });
    const auto last = std::find_if_not(text.rbegin(), text.rend(), [](unsigned char c) {
                          return std::isspace(c) != 0;
                      }).base();
    return first < last ? std::string(first, last) : std::string{};
}

bool IsValidArticAddress(const std::string& address) {
    if (address.empty() || address.find('/') != std::string::npos ||
        std::any_of(address.begin(), address.end(),
                    [](unsigned char c) { return std::isspace(c) != 0; })) {
        return false;
    }
    const std::size_t colon = address.find(':');
    const std::string host = address.substr(0, colon);
    if (host.empty() || !std::all_of(host.begin(), host.end(), [](unsigned char c) {
            return std::isalnum(c) != 0 || c == '.' || c == '-' || c == '_';
        })) {
        return false;
    }
    if (colon == std::string::npos) {
        return true;
    }
    if (colon != address.rfind(':') || colon + 1 == address.size()) {
        return false;
    }
    const std::string port = address.substr(colon + 1);
    if (!std::all_of(port.begin(), port.end(),
                     [](unsigned char c) { return std::isdigit(c) != 0; })) {
        return false;
    }
    const unsigned long value = std::strtoul(port.c_str(), nullptr, 10);
    return value > 0 && value <= 0xFFFF;
}

// Install stuff

std::string s_install_dir;
bool s_install_listed = false;

std::atomic<std::size_t> s_install_written{0};
std::atomic<std::size_t> s_install_total{0};

class InstallView : public brls::Box {
public:
    InstallView() : brls::Box(brls::Axis::COLUMN) {
        setGrow(1);
        if (!s_install_listed) {
            s_install_dir = GetPaths().roms_dir;
            s_install_listed = true;
        }

        location = new brls::Label();
        location->setFontSize(16);
        location->setTextColor(ThemeColour("brls/text_disabled"));
        location->setSingleLine(true);
        location->setMargins(16, 30, 8, 30);
        addView(location);

        box = CreatePageBox();
        auto* scroll = WrapPage(box);
        scroll->setGrow(1);
        addView(scroll);

        registerAction("Refresh", brls::BUTTON_Y, [this](brls::View*) {
            Rebuild(true);
            return true;
        });
        Rebuild(false);
    }

    ~InstallView() override {
        *alive = false;
    }

private:
    void Enter(const std::string& directory) {
        s_install_dir = directory;
        Rebuild(true);
    }

    void Rebuild(bool give_focus) {
        box->clearViews();
        location->setText(s_install_dir.empty() ? std::string{"Mounted devices"} : s_install_dir);

        const std::vector<DirEntry> dirs =
            s_install_dir.empty() ? ListDevices() : ListSubdirectories(s_install_dir);
        const std::vector<CiaEntry> cias =
            s_install_dir.empty() ? std::vector<CiaEntry>{} : ListCiaFiles(s_install_dir);

        brls::View* first = nullptr;
        const auto keep = [&first](brls::View* view) {
            if (!first) {
                first = view;
            }
        };
        if (!s_install_dir.empty()) {
            keep(AddCell(box, "..", {}, [this] { Enter(ParentDirectory(s_install_dir)); }));
        }
        for (const DirEntry& dir : dirs) {
            keep(AddCell(box, dir.name + "/", {}, [this, path = dir.path] { Enter(path); }));
        }
        for (const CiaEntry& cia : cias) {
            const std::string detail =
                cia.readable ? FormatSize(cia.size) + " · " + FormatTitleVersion(cia.version) +
                                   " · " + TitleKindName(cia.kind)
                             : std::string{"not a valid CIA"};
            keep(AddCell(box, cia.name, detail, [this, cia] { TryInstall(cia); }));
        }
        if (!s_install_dir.empty() && cias.empty()) {
            AddNote(box, "No CIA files in this folder.");
        }
        if (give_focus && first) {
            brls::Application::giveFocus(first);
        }
    }

    void TryInstall(const CiaEntry& cia) {
        if (!cia.readable) {
            brls::Application::notify(cia.name + ": not a valid CIA");
            return;
        }
        std::uint16_t installed_version = 0;
        const bool replacing = GetInstalledVersion(cia.program_id, installed_version);
        std::string text = "Install this title?\n\n" + cia.name + "\n\nType: " +
                           TitleKindName(cia.kind) + "\nTitle ID: " +
                           FormatTitleId(cia.program_id) +
                           "\nVersion: " + FormatTitleVersion(cia.version);
        if (replacing) {
            text += "\nReplaces: " + FormatTitleVersion(installed_version);
        }
        Confirm(text, "Install", [this, cia] { StartInstall(cia); });
    }

    void StartInstall(const CiaEntry& cia) {
        s_install_written = 0;
        s_install_total = cia.size;
        auto result = std::make_shared<InstallResult>(InstallResult::Aborted);
        RunInBackground(
            "Installing " + cia.name + "...",
            [result, path = cia.path] {
                const Common::Horizon::CpuBoostScope boost;
                *result = InstallCia(path, [](std::size_t written, std::size_t total) {
                    s_install_written = written;
                    s_install_total = total;
                });
            },
            [this, alive = alive, result, name = cia.name] {
                brls::Application::notify(name + ": " + InstallResultText(*result));
                if (*result == InstallResult::Success) {
                    Library::Rescan();
                }
                if (*alive) {
                    Rebuild(false);
                }
            },
            [name = cia.name] {
                const std::size_t total = s_install_total;
                const std::size_t written = s_install_written;
                std::string text = "Installing " + name + "...\n\n" + FormatSize(written);
                if (total != 0) {
                    text += " of " + FormatSize(total) + " (" +
                            std::to_string(written * 100 / total) + "%)";
                }
                return text;
            });
    }

    brls::Label* location{};
    brls::Box* box{};
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

// Artic

class ArticView : public brls::Box {
public:
    ArticView() : brls::Box(brls::Axis::COLUMN) {
        setGrow(1);
        box = CreatePageBox();
        auto* scroll = WrapPage(box);
        scroll->setGrow(1);
        addView(scroll);
        Rebuild(false);
    }

private:
    void Rebuild(bool give_focus) {
        box->clearViews();
        const SystemFileSetupState state = GetSystemFileSetupState();

        AddNote(box, "Run Artic Base or Azahar Artic Setup Tool on a 3DS on this network.");
        brls::View* first = AddCell(
            box, "Server Address",
            GetArticBaseAddress().empty() ? std::string{"Not set"} : GetArticBaseAddress(),
            [this] {
                EditAddress();
                Refresh();
            });
        AddCell(box, "Connect to Artic Base", "Play a game off a real 3DS", [this] {
            if (EnsureAddress()) {
                RequestLaunch("articbase://" + GetArticBaseAddress());
            }
        });
        AddCell(box, "Set Up Old 3DS System Files",
                state.old3ds ? "Installed! Select to reinstall" : "Ready",
                [this, state] { Setup(true, state.old3ds); });
        auto* new3ds = AddCell(box, "Set Up New 3DS System Files",
                               !state.old3ds   ? "Old 3DS setup required first"
                               : state.new3ds ? "Installed! Select to reinstall"
                                              : "Ready",
                               [this, state] {
                                   if (!state.old3ds) {
                                       brls::Application::notify(
                                           "Old 3DS system files must be set up first");
                                       return;
                                   }
                                   Setup(false, state.new3ds);
                               });
        if (!state.old3ds) {
            new3ds->setDetailTextColor(nvgRGB(0xE0, 0x5A, 0x4F));
        }
        AddCell(box, "Use Real 3DS as a Controller", GetUseArticBaseController() ? "On" : "Off",
                [this] {
                    SetUseArticBaseController(!GetUseArticBaseController());
                    Refresh();
                });
        AddNote(box,
                "System setup installs unique console data. Keep your Dekopon folder private after this.");
        if (give_focus) {
            brls::Application::giveFocus(first);
        }
    }

    void Refresh() {
        brls::View* focus = brls::Application::getCurrentFocus();
        int index = -1;
        for (std::size_t i = 0; i < box->getChildren().size(); ++i) {
            if (box->getChildren()[i] == focus) {
                index = static_cast<int>(i);
            }
        }
        Rebuild(false);
        if (index >= 0 && index < static_cast<int>(box->getChildren().size())) {
            brls::Application::giveFocus(box->getChildren()[index]);
        }
    }

    bool EditAddress() {
        const auto entered =
            PromptText("Artic server address", "3DS IP address :port", GetArticBaseAddress(), 255);
        if (!entered) {
            return false;
        }
        const std::string address = Trim(*entered);
        if (!IsValidArticAddress(address)) {
            brls::Application::notify("Enter the 3DS' IP address followed by :port");
            return false;
        }
        SetArticBaseAddress(address);
        return true;
    }

    bool EnsureAddress() {
        return IsValidArticAddress(GetArticBaseAddress()) || EditAddress();
    }

    void Setup(bool old3ds, bool replacing) {
        if (!EnsureAddress()) {
            return;
        }
        Refresh();
        const std::string text =
            std::string{replacing ? "Reinstall " : "Set up "} +
            (old3ds ? "Old 3DS system files?" : "New 3DS system files?") +
            "\n\nThis connects to Azahar Artic Setup Tool and installs system titles and console "
            "specific data from a real 3DS into the Dekopon folder.\n\nDo not share the folder "
            "after setup. Do not take both systems online at the same time.";
        Confirm(text, replacing ? "Reinstall" : "Continue", [old3ds] {
            PrepareSystemFileSetup(old3ds ? SystemFileSetupMode::Old3ds
                                          : SystemFileSetupMode::New3ds);
            RequestLaunch(std::string{old3ds ? "articinio://" : "articinin://"} +
                          GetArticBaseAddress());
        });
    }

    brls::Box* box{};
};

// Paths

enum class PathRow { UserDir, RomsDir, RomsDir2 };

void ApplyPaths(const SwitchPaths& next) {
    const SwitchPaths& current = GetPaths();
    const bool rescan = next.roms_dir != current.roms_dir ||
                        next.roms_dir_2 != current.roms_dir_2 ||
                        next.scan_recursive != current.scan_recursive;
    SetPaths(next);
    if (rescan) {
        Library::Rescan();
    }
}

class PathsView : public brls::Box {
public:
    PathsView() : brls::Box(brls::Axis::COLUMN) {
        setGrow(1);
        box = CreatePageBox();
        auto* scroll = WrapPage(box);
        scroll->setGrow(1);
        addView(scroll);
        Rebuild();
    }

    ~PathsView() override {
        *alive = false;
    }

private:
    static std::string& Value(SwitchPaths& paths, PathRow row) {
        switch (row) {
        case PathRow::UserDir:
            return paths.user_dir;
        case PathRow::RomsDir:
            return paths.roms_dir;
        default:
            return paths.roms_dir_2;
        }
    }

    void Rebuild(int focus_index = -1) {
        box->clearViews();
        const SwitchPaths& paths = GetPaths();

        AddFolderRow("Dekopon Folder", PathRow::UserDir, "Default");
        AddFolderRow("ROM Folder", PathRow::RomsDir, "Default");
        AddFolderRow("Second ROM Folder", PathRow::RomsDir2, "Clear");
        AddCell(box, "Scan Subfolders", paths.scan_recursive ? "On" : "Off", [this] {
            SwitchPaths next = GetPaths();
            next.scan_recursive = !next.scan_recursive;
            ApplyPaths(next);
            Rebuild(3);
        });

        if (paths.user_dir != GetActiveUserDir()) {
            AddNote(box, "Restart Dekopon to move to the new folder.")
                ->setTextColor(ThemeColour("brls/accent"));
        }
        if (!paths.roms_dir_2.empty() && !DirectoryExists(paths.roms_dir_2)) {
            AddNote(box, "The second ROM folder is not reachable right now.");
        }
        if (focus_index >= 0 && focus_index < static_cast<int>(box->getChildren().size())) {
            brls::Application::giveFocus(box->getChildren()[focus_index]);
        }
    }

    void AddFolderRow(const std::string& label, PathRow row, const std::string& reset_hint) {
        SwitchPaths paths = GetPaths();
        const std::string& value = Value(paths, row);
        const int index = static_cast<int>(row);
        auto* cell = AddCell(box, label, value.empty() ? std::string{"Not set"} : value,
                             [this, label, row, index] {
                                 SwitchPaths current = GetPaths();
                                 const std::string& dir = Value(current, row);
                                 const std::string start = dir.empty() ? current.roms_dir : dir;
                                 brls::Application::pushActivity(CreateFolderPickerActivity(
                                     label, start,
                                     [this, alive = alive, row, index](const std::string& path) {
                                         SwitchPaths next = GetPaths();
                                         Value(next, row) = path;
                                         ApplyPaths(next);
                                         if (*alive) {
                                             Rebuild(index);
                                         }
                                     }));
                             });
        cell->registerAction(reset_hint, brls::BUTTON_Y, [this, row, index](brls::View*) {
            SwitchPaths next = GetPaths();
            switch (row) {
            case PathRow::UserDir:
                next.user_dir = GetDefaultUserDir();
                break;
            case PathRow::RomsDir:
                next.roms_dir = GetDefaultRomsDir(next.user_dir);
                break;
            default:
                next.roms_dir_2.clear();
                break;
            }
            ApplyPaths(next);
            Rebuild(index);
            return true;
        });
    }

    brls::Box* box{};
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

} // namespace

brls::View* CreateInstallPage() {
    return new InstallView();
}

brls::View* CreateArticPage() {
    return new ArticView();
}

brls::View* CreatePathsPage() {
    return new PathsView();
}

} // namespace SwitchFrontend::Shell
