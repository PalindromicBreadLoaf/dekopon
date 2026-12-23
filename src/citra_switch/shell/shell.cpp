// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include <borealis.hpp>
#include <borealis/core/cache_helper.hpp>
#include <borealis/platforms/switch/switch_stereo.hpp>
#include <switch.h>
#include <yoga/event/event.h>

#include "citra_switch/config.h"
#include "citra_switch/settings_menu.h"
#include "citra_switch/settings_registry.h"
#include "citra_switch/bench.h"
#include "citra_switch/shell/shell.h"
#include "citra_switch/shell/shell_common.h"
#include "citra_switch/shell/shell_library.h"
#include "citra_switch/shell/shell_settings.h"
#include "citra_switch/shell/shell_snow.h"
#include "citra_switch/shell/shell_tools.h"
#include "citra_switch/shell/shell_release_notes.h"

namespace SwitchFrontend {

namespace {

std::string s_notice;
std::optional<std::string> s_launch;
bool s_log_created = false;
bool s_menu_open = false;

class Services {
public:
    Services() {
        plInitialize(PlServiceType_User);
        setsysInitialize();
        setInitialize();
        psmInitialize();
        nifmInitialize(NifmServiceType_User);
        lblInitialize();
    }
    ~Services() {
        lblExit();
        nifmExit();
        psmExit();
        setExit();
        setsysExit();
        plExit();
    }

    Services(const Services&) = delete;
    Services& operator=(const Services&) = delete;
};

class LogFile {
public:
    LogFile() {
        const std::string path = GetActiveUserDir() + "log/borealis.log";
        file = std::fopen(path.c_str(), s_log_created ? "a" : "w");
        if (!file) {
            return;
        }
        s_log_created = true;
        std::setvbuf(file, nullptr, _IOLBF, 0);
        brls::Logger::setLogOutput(file);
    }
    ~LogFile() {
        if (!file) {
            return;
        }
        brls::Logger::setLogOutput(stdout);
        std::fclose(file);
    }

    LogFile(const LogFile&) = delete;
    LogFile& operator=(const LogFile&) = delete;

private:
    std::FILE* file{};
};

void RestoreAppletState() {
    if (appletGetAppletType() != AppletType_Application) {
        return;
    }
#ifdef __SWITCH2__
    appletSetFocusHandlingMode(AppletFocusHandlingMode_SuspendHomeSleepNotify);
#else
    appletSetFocusHandlingMode(AppletFocusHandlingMode_SuspendHomeSleep);
#endif
    appletSetWirelessPriorityMode(AppletWirelessPriorityMode_Default);
}

class MenuGuard {
public:
    MenuGuard() = default;
    ~MenuGuard() {
        Shell::CommitSettingsIfDirty();
        s_menu_open = false;
    }

    MenuGuard(const MenuGuard&) = delete;
    MenuGuard& operator=(const MenuGuard&) = delete;
};

void OpenMenu() {
    if (s_menu_open) {
        return;
    }
    s_menu_open = true;

    auto guard = std::make_shared<MenuGuard>();
    auto* tabs = new brls::TabFrame();
    const auto add_tab = [tabs, guard](const std::string& name,
                                       std::function<brls::View*()> create) {
        tabs->addTab(name, [guard, create] { return Shell::DeferPage(create); });
    };
    add_tab("Library", Shell::CreateLibraryToolsPage);
    add_tab("Install CIAs", Shell::CreateInstallPage);
    add_tab("3DS Connectivity", Shell::CreateArticPage);
    add_tab("Paths", Shell::CreatePathsPage);
    tabs->addSeparator();
    for (int i = 0; i < NumCategories; ++i) {
        const auto category = static_cast<Category>(i);
        add_tab(CategoryName(category),
                [category] { return Shell::CreateSettingsPage(category); });
    }
    brls::Application::pushActivity(Shell::CreatePageActivity("Menu", tabs));
}

void ClearStaleWindowBuffers() {
    NWindow* window = nwindowGetDefault();
    for (s32 slot = 0; slot < 8; ++slot) {
        bqSetPreallocatedBuffer(&window->bq, slot, nullptr);
    }
}

void ResetInputBlocks() {
    for (int i = 0; i < 64 && brls::Application::isInputBlocks(); ++i) {
        brls::Application::unblockInputs();
    }
    for (int i = 0; i < 64 && brls::Application::isInputBlocks(); ++i) {
        brls::Application::blockInputs();
    }
    if (brls::Application::isInputBlocks()) {
        brls::Logger::error("shell: input block count could not be reset");
    }
}

brls::View* CreateRoot() {
    auto* frame = new Shell::SnowFrame(Shell::CreateLibraryView(OpenMenu));
    frame->setTitle("デコポン");
    frame->registerAction(
        "", brls::BUTTON_B, [](brls::View*) { return true; }, true);
    return frame;
}

} // namespace

void SetShellNotice(const std::string& text) {
    if (!s_notice.empty()) {
        s_notice += "\n\n";
    }
    s_notice += text;
}

namespace Shell {

void RequestLaunch(const std::string& path) {
    s_launch = path;
    brls::Application::quit();
}

} // namespace Shell

std::optional<std::string> RunShell() {
    Services services;
    LogFile log_file;
    s_launch.reset();
    RefreshSystemSettings();

    s_menu_open = false;

    brls::Logger::info("shell: init");
    ClearStaleWindowBuffers();
    if (!brls::Application::init()) {
        return std::nullopt;
    }
    brls::Application::createWindow("Dekopon");
    brls::Application::setGlobalQuit(true);
    ResetInputBlocks();
    brls::Logger::info("shell: window created");

    Shell::Library::Start();
    brls::Application::pushActivity(new brls::Activity(CreateRoot()));
    brls::Logger::info("shell: library pushed");

    const auto subscription = brls::Application::getRunLoopEvent()->subscribe([] {
        Shell::PumpBackgroundTask();
        Shell::ReleaseNotes::Pump();
        Shell::Library::Pump();
        if (Bench::PendingExists()) {
            Shell::RequestLaunch({});
        }
    });

    if (!s_notice.empty()) {
        brls::sync([notice = std::move(s_notice)] { Shell::ShowMessage(notice); });
        s_notice.clear();
    }
    brls::sync(Shell::ReleaseNotes::RunStartupChecks);

    bool first_frame = true;
    while (true) {
        const MenuLaboLayout labo = GetMenuLaboLayout();
        brls::StereoMenuParams stereo;
        stereo.depth = GetMenuDepth();
        stereo.labo = labo.active;
        stereo.sizePercent = labo.size_percent;
        stereo.xShiftPercent = labo.x_shift_percent;
        stereo.yShiftPercent = labo.y_shift_percent;
        brls::setStereoMenu(IsMenuStereoActive(), stereo);
        if (!brls::Application::mainLoop()) {
            break;
        }
        if (first_frame) {
            brls::Logger::info("shell: first frame");
            first_frame = false;
        }
    }
    brls::Logger::info("shell: main loop ended");

    brls::Application::getRunLoopEvent()->unsubscribe(subscription);
    Shell::WaitForBackgroundTask();
    Shell::ReleaseNotes::Stop();
    Shell::Library::Stop();
    Shell::CommitSettingsIfDirty();
    brls::Threading::getSyncFunctions()->clear();
    facebook::yoga::Event::reset();
    brls::TextureCache::instance().cache = brls::LRUCache<std::string, size_t>(200, 0);
    RestoreAppletState();
    brls::Logger::info("shell: closed");

    return s_launch;
}

} // namespace SwitchFrontend
