// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <initializer_list>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <borealis.hpp>
#include <switch.h>

#include "citra_switch/config.h"
#include "citra_switch/menu_data.h"
#include "citra_switch/shell/shell_common.h"
#include "citra_switch/shell/shell_updater.h"
#include "citra_switch/updater.h"

namespace SwitchFrontend::Shell::Updater {

namespace {

constexpr std::string_view kKofiUrl = "ko-fi.com/palindromicbreadloaf";

enum class CheckKind {
    Silent,
    Manual,
    Notes,
};

struct InfoSection {
    std::string heading;
    std::vector<std::string> paragraphs;
};

bool s_startup_done = false;

std::thread s_thread;
std::atomic<bool> s_done{false};
std::atomic<bool> s_cancel{false};

bool s_checking = false;
CheckKind s_check_kind = CheckKind::Silent;
UpdateCheckResult s_check_result;

bool s_downloading = false;
std::atomic<std::uint64_t> s_downloaded{0};
std::atomic<std::uint64_t> s_total{0};
UpdateRelease s_release;
UpdateInstallResult s_install_result;

brls::Dialog* s_wait_dialog = nullptr;
brls::Label* s_wait_label = nullptr;
std::string s_wait_shown;

std::string s_update_from;
class InfoView;
InfoView* s_pending_notes_view = nullptr;

std::string FlattenMarkdown(std::string_view line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
        line.remove_suffix(1);
    }
    std::size_t indent = 0;
    while (indent < line.size() && (line[indent] == ' ' || line[indent] == '\t')) {
        ++indent;
    }
    line.remove_prefix(indent);
    if (line.rfind("#", 0) == 0) {
        while (!line.empty() && line.front() == '#') {
            line.remove_prefix(1);
        }
        while (!line.empty() && line.front() == ' ') {
            line.remove_prefix(1);
        }
    }

    std::string out;
    if (!line.empty() && (line.front() == '*' || line.front() == '-' || line.front() == '+') &&
        line.size() > 1 && line[1] == ' ') {
        out = "- ";
        line.remove_prefix(2);
    }
    for (std::size_t i = 0; i < line.size();) {
        if (line.compare(i, 2, "**") == 0 || line.compare(i, 2, "__") == 0 ||
            line.compare(i, 2, "~~") == 0) {
            i += 2;
            continue;
        }
        if (line[i] == '`' || line[i] == '*' || line[i] == '_') {
            ++i;
            continue;
        }
        if (line[i] == '[') {
            const std::size_t close = line.find(']', i);
            const std::size_t open = close == std::string_view::npos ? close : close + 1;
            if (open != std::string_view::npos && open < line.size() && line[open] == '(') {
                const std::size_t end = line.find(')', open);
                if (end != std::string_view::npos) {
                    out.append(line.substr(i + 1, close - i - 1));
                    i = end + 1;
                    continue;
                }
            }
        }
        out.push_back(line[i]);
        ++i;
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out == "-" ? std::string{} : out;
}

std::vector<std::string> NotesParagraphs(const std::string& notes) {
    std::vector<std::string> paragraphs;
    std::string current;
    const auto flush = [&] {
        if (!current.empty()) {
            paragraphs.push_back(std::move(current));
            current.clear();
        }
    };
    std::size_t pos = 0;
    while (pos <= notes.size()) {
        const std::size_t newline = notes.find('\n', pos);
        const std::string flat =
            FlattenMarkdown(std::string_view{notes}.substr(pos, newline - pos));
        if (flat.empty()) {
            flush();
        } else if (flat.starts_with("- ")) {
            flush();
            current = flat;
        } else {
            current += (current.empty() ? "" : " ") + flat;
        }
        if (newline == std::string::npos) {
            break;
        }
        pos = newline + 1;
    }
    flush();
    return paragraphs;
}

InfoSection SupportSection() {
    return {"Support Dekopon",
            {"Dekopon is free software written in my spare time.",
             "If you are enjoying it, and able to, you can support its development on Ko-fi: " +
                 std::string{kKofiUrl},
             "Thank you!"}};
}

std::vector<InfoSection> WelcomeSections() {
    const SwitchPaths& paths = GetPaths();
    return {
        {"Games list",
         {"Dekopon lists the games it finds in " + paths.roms_dir,
          "- 3DS, CCI, CXI, 3DSX, APP, and CIA files (must be decrypted) are all recognised.",
          "- The Install tab installs CIAs to the emulated SD card.",
          "- The Paths tab has the option to change folder and search locations."}},
        {"While a game runs",
         {"- Press + and - together to open the quick menu. Here you can access save states, "
          "cheats, amiibo, graphics settings, and more.",
          "- Click the right stick to cycle through screen layouts.",
          "- Either the bottom screen or stick/gyro can be used for the 3DS' touchscreen."}},
        {"Cheats, mods, and texture packs",
         {"These live under " + paths.user_dir + ", and are keyed by Title ID:",
          "- cheats/<TITLE_ID>.txt", "- load/mods/<TITLE_ID>/", "- load/textures/<TITLE_ID>/",
          "Texture packs also need Custom Textures switched on."}},
        {"Settings",
         {"- Graphics chooses the renderer, the resolution, and other such options.",
          "- Reset All Settings offers the Default, Performance, and Ultra Performance presets. "
          "Performance is recommended for most titles and minimum breakage.",
          kSelfUpdateSupported
              ? "- General holds the update channel, Check for Updates, and the release notes."
              : "- General holds the release notes."}},
    };
}

std::string NotesHeading() {
    return s_update_from.empty() ? "Release notes" : "Updated from " + s_update_from;
}

class InfoView : public brls::Box {
public:
    explicit InfoView(std::vector<InfoSection> sections) : brls::Box(brls::Axis::COLUMN) {
        setGrow(1);
        box = CreatePageBox();
        auto* scroll = WrapPage(box);
        scroll->setGrow(1);
        scroll->setScrollingBehavior(brls::ScrollingBehavior::NATURAL);
        scroll->setFocusable(true);
        addView(scroll);
        SetSections(std::move(sections));

        registerAction("Close", brls::BUTTON_A, [](brls::View*) {
            brls::Application::popActivity();
            return true;
        });
    }

    ~InfoView() override {
        if (s_pending_notes_view == this) {
            s_pending_notes_view = nullptr;
        }
    }

    void SetSections(std::vector<InfoSection> sections) {
        box->clearViews();
        for (const InfoSection& section : sections) {
            const bool first_section = box->getChildren().empty();
            AddHeader(box, section.heading);
            if (!first_section) {
                box->getChildren().back()->setMarginTop(44);
            }
            for (const std::string& paragraph : section.paragraphs) {
                auto* label = new brls::Label();
                label->setText(paragraph);
                label->setFontSize(18);
                label->setLineHeight(1.5f);
                label->setMargins(0, 16, 18, 16);
                box->addView(label);
            }
        }
    }

private:
    brls::Box* box{};
};

InfoView* OpenInfo(const std::string& title, std::vector<InfoSection> sections) {
    auto* view = new InfoView(std::move(sections));
    brls::Application::pushActivity(CreatePageActivity(title, view));
    return view;
}

void OpenWhatsNew() {
    const std::string title = "What's New in Dekopon " + std::string{CurrentVersion()};
    std::vector<InfoSection> sections;
    const CachedReleaseNotes cached = LoadCachedReleaseNotes();
    bool pending = false;
    if (CompareReleaseVersions(cached.tag, CurrentVersion()) == 0 && !cached.notes.empty()) {
        sections.push_back({NotesHeading(), NotesParagraphs(cached.notes)});
    } else {
        sections.push_back(
            {NotesHeading(),
             {"Dekopon is now on " + std::string{CurrentVersion()} + ".",
              "The notes for this release appear here once fetched from GitHub, and are also "
              "under Settings > General to see later."}});
        pending = true;
    }
    sections.push_back(SupportSection());
    InfoView* view = OpenInfo(title, std::move(sections));
    if (pending) {
        s_pending_notes_view = view;
    }
}

void OpenReleaseNotes(const std::string& notes) {
    std::vector<std::string> paragraphs = NotesParagraphs(notes);
    if (paragraphs.empty()) {
        brls::Application::notify("This release has no notes");
        return;
    }
    OpenInfo("Dekopon " + std::string{CurrentVersion()},
             {{"Release notes", std::move(paragraphs)}});
}

void OpenWait(const std::string& text) {
    s_wait_label = new brls::Label();
    s_wait_label->setText(text);
    s_wait_label->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    s_wait_label->setMargins(32, 32, 32, 32);
    s_wait_shown = text;

    auto* content = new brls::Box(brls::Axis::COLUMN);
    content->setFocusable(true);
    content->setHideHighlight(true);
    content->addView(s_wait_label);

    s_wait_dialog = new brls::Dialog(content);
    s_wait_dialog->setCancelable(false);
    s_wait_dialog->open();
}

void CloseWait(std::function<void()> then) {
    if (!s_wait_dialog) {
        then();
        return;
    }
    brls::Dialog* dialog = s_wait_dialog;
    s_wait_dialog = nullptr;
    s_wait_label = nullptr;
    dialog->close([then = std::move(then)] { brls::sync(then); });
}

void JoinThread() {
    if (s_thread.joinable()) {
        s_thread.join();
    }
}

void BeginCheck(CheckKind kind) {
    if (s_checking || s_downloading) {
        if (kind != CheckKind::Silent) {
            brls::Application::notify("An update operation is already running");
        }
        return;
    }
    JoinThread();
    s_checking = true;
    s_check_kind = kind;
    s_done = false;
    s_cancel = false;
    if (kind != CheckKind::Silent) {
        OpenWait(kind == CheckKind::Notes ? "Fetching the release notes..."
                                          : "Checking for updates...");
    }
    const UpdateChannel channel = GetUpdateChannel();
    s_thread = std::thread([channel] {
        s_check_result = CheckForUpdate(channel, &s_cancel);
        s_done = true;
    });
}

void ShowError(const std::string& error) {
    ShowMessage("Update failed\n\n" +
                (error.empty() ? std::string{"The update operation failed for an unknown reason."}
                               : error) +
                "\n\nThe installed NRO was not changed.");
}

void QueueUpdatedRelaunch() {
    const std::string& path = GetUpdaterExecutablePath();
    if (path.empty() || !envHasNextLoad()) {
        return;
    }
    envSetNextLoad(path.c_str(), path.c_str());
}

void ShowInstalled() {
    auto* dialog = new brls::Dialog("Dekopon was updated to " + s_release.tag +
                                    ".\n\nIt will now close and start the new version.");
    dialog->setCancelable(false);
    dialog->addButton("Restart", [] {
        QueueUpdatedRelaunch();
        brls::Application::quit();
    });
    dialog->open();
}

void StartDownload(const UpdateRelease& release) {
    JoinThread();
    s_release = release;
    s_downloaded = 0;
    s_total = release.size;
    s_done = false;
    s_downloading = true;
    OpenWait("Downloading " + release.tag + "...");
    s_thread = std::thread([release] {
        s_install_result = InstallUpdate(release, GetUpdaterExecutablePath(),
                                         [](std::uint64_t downloaded, std::uint64_t total) {
                                             s_downloaded = downloaded;
                                             if (total != 0) {
                                                 s_total = total;
                                             }
                                         });
        s_done = true;
    });
}

void OfferUpdate(const UpdateRelease& release) {
    const std::string kind = release.prerelease ? "prerelease" : "stable release";
    Confirm("Update Dekopon to " + release.tag + "?\n\nInstalled: " +
                std::string{CurrentVersion()} + "\nAvailable: " + release.tag + " (" + kind +
                ")\n\nThe running dekopon.nro will be replaced after verification. The current "
                "NRO is retained as a .backup file incase something goes wrong.",
            "Update", [release] { StartDownload(release); },
            [tag = release.tag] { DismissUpdateTag(tag); });
}

void FinishCheck() {
    s_checking = false;
    const CheckKind kind = s_check_kind;
    const bool manual = kind == CheckKind::Manual;
    const UpdateCheckResult& result = s_check_result;

    if (!result.current_notes.empty()) {
        CacheReleaseNotes(CurrentVersion(), result.current_notes);
        if (s_pending_notes_view) {
            s_pending_notes_view->SetSections(
                {{NotesHeading(), NotesParagraphs(result.current_notes)}, SupportSection()});
            s_pending_notes_view = nullptr;
        }
    }

    if (kind == CheckKind::Notes) {
        if (!result.current_notes.empty()) {
            OpenReleaseNotes(result.current_notes);
        } else if (result.status == UpdateCheckStatus::Error) {
            brls::Application::notify(result.error);
        } else {
            brls::Application::notify("GitHub lists no notes for Dekopon " +
                                      std::string{CurrentVersion()});
        }
        return;
    }
    if (!kSelfUpdateSupported) {
        return;
    }
    if (result.status == UpdateCheckStatus::Error) {
        if (manual) {
            ShowError(result.error);
        }
        return;
    }
    if (result.status == UpdateCheckStatus::UpToDate) {
        if (manual) {
            brls::Application::notify("Dekopon " + std::string{CurrentVersion()} +
                                      " is up to date");
        }
        return;
    }
    if (!manual && result.release.tag == GetDismissedUpdateTag()) {
        return;
    }
    OfferUpdate(result.release);
}

void FinishDownload() {
    s_downloading = false;
    if (s_install_result.success) {
        CacheReleaseNotes(s_release.tag, s_release.notes);
        DismissUpdateTag("");
        ShowInstalled();
    } else {
        ShowError(s_install_result.error);
    }
}

} // namespace

void RunStartupChecks() {
    if (s_startup_done) {
        return;
    }
    s_startup_done = true;

    const std::string current = CurrentVersion();
    const std::string previous = GetLastSeenVersion();
    if (previous != current) {
        RecordSeenVersion(current);
        const bool first_run = previous.empty() && GetLaunchCount() <= 1;
        if (first_run) {
            OpenInfo("Welcome to Dekopon", WelcomeSections());
        } else if (IsWhatsNewCardEnabled()) {
            s_update_from = previous;
            OpenWhatsNew();
        }
    }
    if (kSelfUpdateSupported || s_pending_notes_view) {
        BeginCheck(CheckKind::Silent);
    }
}

void CheckForUpdates() {
    BeginCheck(CheckKind::Manual);
}

void ShowReleaseNotes() {
    const CachedReleaseNotes cached = LoadCachedReleaseNotes();
    if (!cached.notes.empty() && CompareReleaseVersions(cached.tag, CurrentVersion()) == 0) {
        OpenReleaseNotes(cached.notes);
        return;
    }
    BeginCheck(CheckKind::Notes);
}

void Pump() {
    if (s_downloading && !s_done && s_wait_label) {
        const std::uint64_t total = s_total;
        const std::uint64_t downloaded = s_downloaded;
        std::string text = "Downloading " + s_release.tag + "...\n\n" + FormatSize(downloaded);
        if (total != 0) {
            text += " of " + FormatSize(total) + " (" + std::to_string(downloaded * 100 / total) +
                    "%)";
        }
        if (text != s_wait_shown) {
            s_wait_label->setText(text);
            s_wait_shown = std::move(text);
        }
    }
    if (!s_done) {
        return;
    }
    s_done = false;
    JoinThread();
    if (s_checking) {
        CloseWait(FinishCheck);
    } else if (s_downloading) {
        CloseWait(FinishDownload);
    }
}

void Stop() {
    s_cancel = true;
    JoinThread();
    s_done = false;
    s_checking = false;
    s_downloading = false;
    s_wait_dialog = nullptr;
    s_wait_label = nullptr;
    s_pending_notes_view = nullptr;
}

} // namespace SwitchFrontend::Shell::Updater
