// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <borealis.hpp>
#include <curl/curl.h>
#include <nanovg.h>

#include "citra_switch/banner/banner_view.h"
#include "citra_switch/config.h"
#include "citra_switch/covers.h"
#include "citra_switch/menu_data.h"
#include "citra_switch/save_manager.h"
#include "citra_switch/settings_menu.h"
#include "citra_switch/shell/shell.h"
#include "citra_switch/shell/shell_common.h"
#include "citra_switch/shell/shell_library.h"
#include "citra_switch/shell/shell_settings.h"
#include "citra_switch/usb_storage.h"
#include "common/settings.h"

namespace SwitchFrontend::Shell {

namespace {

constexpr float kDetailsWidth = 380;
constexpr float kDetailsPadding = 30;
constexpr float kCoverWidth = kDetailsWidth - 2 * kDetailsPadding;
constexpr float kCoverHeight = kCoverWidth * 352.0f / 400.0f;
constexpr float kIconSize = 144;
constexpr float kBannerCoverHeight = 180;
constexpr float kBannerHeight = 176;
constexpr std::chrono::milliseconds kCoverDelay{120};

std::vector<GameEntry> s_games;
std::uint64_t s_generation = 0;
std::string s_search;
std::string s_focus_path;

std::thread s_scan_thread;
std::atomic<bool> s_scan_done{false};
bool s_scanning = false;
bool s_rescan_pending = false;
std::mutex s_scan_mutex;
std::vector<GameEntry> s_scan_result;
bool s_roms_dir_2_present = false;

std::thread s_cover_thread;
std::atomic<bool> s_cover_cancel{false};
std::atomic<bool> s_cover_done{false};
std::mutex s_cover_mutex;
std::vector<std::string> s_covers_ready;
std::atomic<bool> s_covers_offline{false};
std::uint64_t s_cover_generation = 0;

std::string ToLowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

std::string FormatTitleId(std::uint64_t program_id) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%016llX", static_cast<unsigned long long>(program_id));
    return buf;
}

std::string GameBadges(const GameEntry& game) {
    std::string out = game.file_type;
    const auto add = [&out](const char* badge) {
        out += out.empty() ? badge : std::string{" · "} + badge;
    };
    if (game.encrypted) {
        add("Locked");
    }
    if (game.insertable && GetInsertedCartridge() == game.path) {
        add("Cart");
    }
    if (game.installed) {
        add("SD");
    }
    return out;
}

bool SameListing(const std::vector<GameEntry>& a, const std::vector<GameEntry>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](const GameEntry& x, const GameEntry& y) {
                          return x.path == y.path && x.title == y.title &&
                                 x.publisher == y.publisher && x.encrypted == y.encrypted &&
                                 x.program_id == y.program_id &&
                                 x.product_code == y.product_code;
                      });
}

void StartScan() {
    s_scanning = true;
    s_scan_done = false;
    s_scan_thread = std::thread([] {
        std::vector<GameEntry> games = ScanGames();
        {
            std::scoped_lock lock{s_scan_mutex};
            s_scan_result = std::move(games);
        }
        s_scan_done = true;
    });
}

void StopCoverDownloads() {
    s_cover_cancel = true;
    if (s_cover_thread.joinable()) {
        s_cover_thread.join();
    }
    s_cover_cancel = false;
    s_cover_done = false;
}

void StartCoverDownloads() {
    if (!AreCoverDownloadsEnabled() || s_covers_offline || s_cover_thread.joinable()) {
        return;
    }
    std::vector<std::string> ids;
    for (const GameEntry& game : s_games) {
        std::string id = Covers::GameTdbId(game.product_code);
        if (!id.empty() && std::find(ids.begin(), ids.end(), id) == ids.end()) {
            ids.push_back(std::move(id));
        }
    }
    if (ids.empty()) {
        return;
    }
    s_cover_done = false;
    s_cover_thread = std::thread([ids = std::move(ids)] {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
            s_cover_done = true;
            return;
        }
        for (const std::string& id : ids) {
            if (s_cover_cancel) {
                break;
            }
            if (Covers::IsResolved(id)) {
                continue;
            }
            const Covers::FetchResult result = Covers::Fetch(id, s_cover_cancel);
            if (result == Covers::FetchResult::Downloaded) {
                std::scoped_lock lock{s_cover_mutex};
                s_covers_ready.push_back(id);
            } else if (result == Covers::FetchResult::NetworkError) {
                s_covers_offline = true;
                break;
            } else if (result == Covers::FetchResult::Cancelled) {
                break;
            }
        }
        curl_global_cleanup();
        s_cover_done = true;
    });
}

void PumpCoverDownloads() {
    {
        std::scoped_lock lock{s_cover_mutex};
        if (!s_covers_ready.empty()) {
            s_covers_ready.clear();
            ++s_cover_generation;
        }
    }
    if (s_cover_done && s_cover_thread.joinable()) {
        s_cover_thread.join();
        s_cover_done = false;
    }
}

class SavesView : public brls::Box {
public:
    explicit SavesView(GameEntry game)
        : brls::Box(brls::Axis::COLUMN), game(std::move(game)),
          extdata_id(GetExtDataId(this->game)) {
        setGrow(1);
        box = CreatePageBox();
        auto* scroll = WrapPage(box);
        scroll->setGrow(1);
        addView(scroll);
        Rebuild();
    }

    ~SavesView() override {
        *alive = false;
    }

private:
    void Rebuild(bool give_focus = false) {
        box->clearViews();
        backups = ListBackups(game, kind, extdata_id);
        const bool present = HasSaveData(game, kind, extdata_id);

        brls::View* focus = nullptr;
        if (extdata_id != 0) {
            focus = AddCell(box, "Data", SaveKindName(kind), [this] {
                kind = kind == SaveKind::SaveData ? SaveKind::ExtData : SaveKind::SaveData;
                Rebuild(true);
            });
        }
        AddNote(box, present ? "Save present on the emulated card"
                             : "Nothing on the emulated card to back up");
        brls::View* backup = AddCell(box, "Back up now", {}, [this] { PromptBackup(); });
        if (!focus) {
            focus = backup;
        }

        AddHeader(box, "Backups");
        if (backups.empty()) {
            AddNote(box, "No backups yet.");
        }
        for (const SaveBackup& entry : backups) {
            const std::string detail = FormatSize(entry.size) + " · " +
                                       std::to_string(entry.files) +
                                       (entry.files == 1 ? " file" : " files");
            AddCell(box, entry.name, detail, [this, entry] { OpenBackup(entry); });
        }
        if (give_focus) {
            brls::Application::giveFocus(focus);
        }
    }

    void RunTask(const std::string& message, std::function<std::string()> work) {
        auto result = std::make_shared<std::string>();
        RunInBackground(
            message, [result, work = std::move(work)] { *result = work(); },
            [this, alive = alive, result] {
                if (!*alive) {
                    return;
                }
                Rebuild(true);
                brls::Application::notify(*result);
            });
    }

    void PromptBackup() {
        const auto entered =
            PromptText("Backup name", "Name for this backup", DefaultBackupName(), 64);
        if (!entered) {
            return;
        }
        const std::string name = SanitizeBackupName(*entered);
        if (name.empty()) {
            brls::Application::notify("That name can't be used");
            return;
        }
        const bool exists = std::any_of(backups.begin(), backups.end(),
                                        [&name](const SaveBackup& b) { return b.name == name; });
        if (exists) {
            Confirm("\"" + name + "\" already exists. It will be replaced.", "Overwrite",
                    [this, name] { Export(name); });
            return;
        }
        Export(name);
    }

    void Export(const std::string& name) {
        RunTask("Backing up...", [game = game, kind = kind, id = extdata_id, name] {
            const SaveResult result = ExportSave(game, kind, id, name);
            return result == SaveResult::Success ? "Backed up as " + name
                                                 : std::string{SaveResultText(result)};
        });
    }

    void OpenBackup(const SaveBackup& entry) {
        ShowDropdown(entry.name, {"Restore", "Delete"}, 0, [this, entry](int index) {
            if (index == 0) {
                Confirm(std::string{SaveKindName(kind)} + " will be replaced with \"" +
                            entry.name + "\".\n\nThe save currently on the card is deleted.",
                        "Restore", [this, entry] {
                            RunTask("Restoring...",
                                    [game = game, kind = kind, id = extdata_id, entry] {
                                        const SaveResult result =
                                            ImportSave(game, kind, id, entry);
                                        return result == SaveResult::Success
                                                   ? "Restored " + entry.name
                                                   : std::string{SaveResultText(result)};
                                    });
                        });
            } else {
                Confirm("\"" + entry.name + "\" will be deleted.", "Delete", [this, entry] {
                    RunTask("Deleting...", [entry] {
                        return DeleteBackup(entry) ? "Deleted " + entry.name
                                                   : std::string{"Could not delete that backup"};
                    });
                });
            }
        });
    }

    GameEntry game;
    std::uint64_t extdata_id;
    SaveKind kind{SaveKind::SaveData};
    std::vector<SaveBackup> backups;
    brls::Box* box{};
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

class TitleView : public brls::Box {
public:
    explicit TitleView(GameEntry game) : brls::Box(brls::Axis::COLUMN), game(std::move(game)) {
        setGrow(1);
        box = CreatePageBox();
        auto* scroll = WrapPage(box);
        scroll->setGrow(1);
        addView(scroll);
        Rebuild();
    }

    void willAppear(bool reset_state) override {
        brls::Box::willAppear(reset_state);
        if (settings_cell) {
            settings_cell->setDetailText(SettingsText());
        }
    }

private:
    std::string SettingsText() const {
        return HasPerGameConfig(game.program_id) ? "Customised for this game" : "Global";
    }

    void Rebuild() {
        const GameEntry& g = game;
        AddCell(box, "Launch", {}, [path = g.path] { RequestLaunch(path); });
        if (g.program_id != 0) {
            settings_cell = AddCell(box, "Game settings", SettingsText(),
                                    [g] { OpenPerGameSettings(g); });
            AddCell(box, "Manage saves", {}, [g] {
                brls::Application::pushActivity(
                    CreatePageActivity("Saves for " + g.title, new SavesView(g)));
            });
        }
        if (g.insertable) {
            cart_cell = AddCell(box, "Cartridge", CartText(), [this] {
                SetInsertedCartridge(GetInsertedCartridge() == game.path ? "" : game.path);
                cart_cell->setDetailText(CartText());
            });
        }

        hide_cell = AddCell(box, "Library", HiddenText(), [this] {
            SetTitleHidden(game.path, !IsTitleHidden(game.path));
            hide_cell->setDetailText(HiddenText());
            ++s_generation;
        });

        const TitleDetails details = GetTitleDetails(g);
        AddHeader(box, "Details");
        if (!g.publisher.empty()) {
            AddCell(box, "Publisher", g.publisher, {});
        }
        AddCell(box, "Title ID",
                details.program_id == 0 ? std::string{"Unknown"}
                                        : FormatTitleId(details.program_id),
                {});
        AddCell(box, "Type", TitleKindName(details.kind), {});
        AddCell(box, "Source",
                g.installed ? "Installed on SD (" + g.file_type + ")"
                            : "ROM file (" + g.file_type + ")",
                {});
        AddCell(box, "Version",
                details.has_base_version ? FormatTitleVersion(details.base_version)
                                         : std::string{"Unknown (no TMD)"},
                {});
        AddCell(box, "Update",
                details.has_update ? FormatTitleVersion(details.update_version)
                                   : std::string{"Not installed"},
                {});
        AddCell(box, "DLC",
                details.has_dlc ? std::to_string(details.dlc_contents) +
                                      (details.dlc_contents == 1 ? " content" : " contents")
                                : std::string{"Not installed"},
                {});
        AddNote(box, g.path);
    }

    std::string CartText() const {
        return GetInsertedCartridge() == game.path ? "Inserted. Press A to eject it."
                                                   : "Not inserted. Press A to insert it.";
    }

    std::string HiddenText() const {
        return IsTitleHidden(game.path) ? "Hidden (Press A to unhide it)"
                                        : "Shown (Press A to hide it)";
    }

    GameEntry game;
    brls::Box* box{};
    Row* hide_cell{};
    Row* settings_cell{};
    Row* cart_cell{};
};

class GameCell : public Row {
public:
    GameCell(const GameEntry& game, std::function<void(GameCell*)> on_focus)
        : path(game.path), on_focus(std::move(on_focus)) {
        setText(game.title);
        setDetailText(GameBadges(game));
        setDetailTextColor(ThemeColour("brls/text_disabled"));
    }

    void onFocusGained() override {
        Row::onFocusGained();
        on_focus(this);
    }

    const std::string& GetPath() const {
        return path;
    }

private:
    std::string path;
    std::function<void(GameCell*)> on_focus;
};

class LibraryView : public brls::Box {
public:
    explicit LibraryView(std::function<void()> open_menu)
        : brls::Box(brls::Axis::ROW), open_menu(std::move(open_menu)) {
        setGrow(1);

        auto* left = new brls::Box(brls::Axis::COLUMN);
        left->setGrow(1);
        left->setShrink(1);
        addView(left);

        status = new brls::Label();
        status->setFontSize(16);
        status->setTextColor(ThemeColour("brls/text_disabled"));
        status->setMargins(16, 30, 8, 30);
        left->addView(status);

        list = new brls::Box(brls::Axis::COLUMN);
        list->setPadding(8, 30, 32, 30);
        scroll = new brls::ScrollingFrame();
        scroll->setGrow(1);
        scroll->setContentView(list);
        left->addView(scroll);

        BuildDetails();

        registerAction("Options", brls::BUTTON_X, [this](brls::View*) {
            if (const GameEntry* game = Focused()) {
                brls::Application::pushActivity(
                    CreatePageActivity(game->title, new TitleView(*game)));
            }
            return true;
        });
        registerAction("Search", brls::BUTTON_Y, [this](brls::View*) {
            brls::sync([this] { Search(); });
            return true;
        });
        registerAction("Menu", brls::BUTTON_BACK, [this](brls::View*) {
            this->open_menu();
            return true;
        });

        subscription =
            brls::Application::getRunLoopEvent()->subscribe([this] { OnRunLoop(); });
        ApplyBannerAction();
        Rebuild();
    }

    ~LibraryView() override {
        brls::Application::getRunLoopEvent()->unsubscribe(subscription);
    }

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override {
        on_screen = true;
        brls::Box::draw(vg, x, y, width, height, style, ctx);
    }

    brls::View* getDefaultFocus() override {
        for (GameCell* cell : cells) {
            if (cell->GetPath() == s_focus_path) {
                return cell;
            }
        }
        return brls::Box::getDefaultFocus();
    }

private:
    void BuildDetails() {
        details = new brls::Box(brls::Axis::COLUMN);
        details->setWidth(kDetailsWidth);
        details->setShrink(0);
        details->setPadding(kDetailsPadding);
        details->setLineLeft(1);
        details->setLineColor(ThemeColour("brls/applet_frame/separator"));
        addView(details);

        cover_box = new brls::Box(brls::Axis::COLUMN);
        cover_box->setDimensions(kCoverWidth, kCoverHeight);
        cover_box->setJustifyContent(brls::JustifyContent::CENTER);
        cover_box->setAlignItems(brls::AlignItems::CENTER);
        cover_box->setMarginBottom(20);
        details->addView(cover_box);

        cover = new brls::Image();
        cover->setDimensions(kCoverWidth, kCoverHeight);
        cover->setScalingType(brls::ImageScalingType::FIT);
        cover->setClipsToBounds(false);
        cover_box->addView(cover);

        icon = new brls::Image();
        icon->setDimensions(kIconSize, kIconSize);
        icon->setScalingType(brls::ImageScalingType::FIT);
        cover_box->addView(icon);

        name = new brls::Label();
        name->setFontSize(24);
        name->setWidth(kCoverWidth);
        name->setVerticalAlign(brls::VerticalAlign::TOP);
        name->setMarginBottom(8);
        name->setShrink(0);
        details->addView(name);

        publisher = new brls::Label();
        publisher->setFontSize(16);
        publisher->setTextColor(ThemeColour("brls/text_disabled"));
        publisher->setMarginBottom(16);
        publisher->setShrink(0);
        details->addView(publisher);

        banner = new Banner::BannerView();
        banner->setDimensions(kCoverWidth, kBannerHeight);
        banner->setVisibility(brls::Visibility::GONE);
        details->addView(banner);

        stats = new brls::Box(brls::Axis::COLUMN);
        details->addView(stats);

        AddDetailRow("Title ID", &title_id);
        AddDetailRow("Format", &format);
        AddDetailRow("Source", &source);
        AddDetailRow("Path", &path);
    }

    void AddDetailRow(const std::string& key, brls::Label** value) {
        auto* row = new brls::Box(brls::Axis::ROW);
        row->setMarginBottom(6);

        auto* key_label = new brls::Label();
        key_label->setText(key);
        key_label->setFontSize(16);
        key_label->setWidth(90);
        key_label->setTextColor(ThemeColour("brls/text_disabled"));
        row->addView(key_label);

        *value = new brls::Label();
        (*value)->setFontSize(16);
        (*value)->setSingleLine(true);
        (*value)->setGrow(1);
        (*value)->setShrink(1);
        row->addView(*value);

        stats->addView(row);
    }

    void ApplyBannerAction() {
        const bool enabled = AreAnimatedBannersEnabled();
        if (enabled == (banner_action != ACTION_NONE)) {
            return;
        }
        if (enabled) {
            banner_action = registerAction("Banner / Info", brls::BUTTON_RSB, [this](brls::View*) {
                SetLibraryBannerShown(!IsLibraryBannerShown());
                SaveConfig();
                return true;
            });
        } else {
            unregisterAction(banner_action);
            banner_action = ACTION_NONE;
        }
        brls::Application::getGlobalHintsUpdateEvent()->fire();
    }

    void ApplyDetailsLayout() {
        const bool show = banner_action != ACTION_NONE && IsLibraryBannerShown() &&
                          banner->GetStatus() != Banner::BannerView::Status::Unavailable;
        if (show == banner_shown) {
            return;
        }
        banner_shown = show;
        const float height = show ? kBannerCoverHeight : kCoverHeight;
        cover_box->setDimensions(kCoverWidth, height);
        cover->setDimensions(kCoverWidth, height);
        banner->setVisibility(show ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
        stats->setVisibility(show ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
    }

    const GameEntry* Focused() const {
        const auto it = std::find_if(s_games.begin(), s_games.end(), [](const GameEntry& g) {
            return g.path == s_focus_path;
        });
        return it == s_games.end() || IsTitleHidden(it->path) ? nullptr : &*it;
    }

    void OnRunLoop() {
        const bool visible = std::exchange(on_screen, false);
        ApplyBannerAction();
        const GameEntry* focused = cells.empty() ? nullptr : Focused();
        const char product_region =
            focused && !focused->product_code.empty() ? focused->product_code.back() : '\0';
        banner->Select(focused ? focused->path : std::string{},
                       Banner::ChooseLanguage(Settings::values.region_value.GetValue(),
                                              GetProfileValue(ProfileValue::Language),
                                              product_region));
        banner->Tick(visible, banner_shown, IsBannerSoundEnabled());
        ApplyDetailsLayout();
        LoadPendingCover();

        if (s_scanning != shown_scanning) {
            shown_scanning = s_scanning;
            UpdateStatus();
        }
        if (s_generation != shown_generation) {
            Rebuild();
        }
        if (s_cover_generation != shown_cover_generation) {
            shown_cover_generation = s_cover_generation;
            if (const GameEntry* entry = Focused()) {
                shown_art.clear();
                pending_cover.clear();
                ShowArt(*entry);
            }
        }
    }

    void Rebuild() {
        shown_generation = s_generation;
        shown_scanning = s_scanning;
        const bool had_focus = std::any_of(cells.begin(), cells.end(),
                                           [](GameCell* c) { return c->isFocused(); }) ||
                               (placeholder && placeholder->isFocused());
        list->clearViews();
        cells.clear();
        placeholder = nullptr;
        visible = 0;

        const std::string needle = ToLowerAscii(s_search);
        GameCell* focus = nullptr;
        bool focus_next = false;
        for (const GameEntry& game : s_games) {
            if (IsTitleHidden(game.path)) {
                focus_next |= game.path == s_focus_path;
                continue;
            }
            if (!needle.empty() && ToLowerAscii(game.title).find(needle) == std::string::npos) {
                continue;
            }
            ++visible;
            auto* cell = new GameCell(game, [this](GameCell* focused) {
                s_focus_path = focused->GetPath();
                if (const GameEntry* entry = Focused()) {
                    ShowDetails(*entry);
                }
            });
            cell->registerClickAction([path = game.path](brls::View*) {
                RequestLaunch(path);
                return true;
            });
            list->addView(cell);
            cells.push_back(cell);
            if (!focus || focus_next || game.path == s_focus_path) {
                focus = cell;
                focus_next = false;
            }
        }
        if (focus_next && !cells.empty()) {
            focus = cells.back();
        }
        UpdateStatus();

        if (cells.empty()) {
            details->setVisibility(brls::Visibility::INVISIBLE);
            placeholder = new Row();
            if (s_scanning && s_games.empty()) {
                placeholder->setText("Looking for games...");
            } else if (!needle.empty()) {
                placeholder->setText("No title matches \"" + s_search + "\"");
                placeholder->setDetailText("Y to search again");
            } else if (!s_games.empty()) {
                placeholder->setText("Every title is hidden");
                placeholder->setDetailText("Unhide them from Menu > Library");
            } else {
                placeholder->setText("No games found");
                placeholder->setDetailText(GetPaths().roms_dir);
            }
            list->addView(placeholder);
            if (had_focus) {
                brls::Application::giveFocus(placeholder);
            }
            return;
        }

        details->setVisibility(brls::Visibility::VISIBLE);
        s_focus_path = focus->GetPath();
        if (const GameEntry* entry = Focused()) {
            ShowDetails(*entry);
        }
        if (had_focus) {
            brls::Application::giveFocus(focus);
        }
    }

    void UpdateStatus() {
        std::string text = visible == 1 ? std::string{"1 title"}
                                        : std::to_string(visible) + " titles";
        if (!s_search.empty()) {
            text += " matching \"" + s_search + "\"";
        }
        if (s_scanning) {
            text += " · Scanning...";
        }
        status->setText(text);
    }

    void ShowDetails(const GameEntry& game) {
        name->setText(game.title);
        publisher->setText(game.publisher);
        title_id->setText(game.program_id == 0 ? std::string{"Unknown"}
                                               : FormatTitleId(game.program_id));
        format->setText(GameBadges(game));
        source->setText(game.installed ? "Installed on SD" : "ROM file");
        path->setText(game.path);
        ShowArt(game);
    }

    void ShowArt(const GameEntry& game) {
        const std::string id = Covers::GameTdbId(game.product_code);
        const std::string cover_path =
            AreCoverDownloadsEnabled() && !id.empty() ? Covers::CachedCoverPath(id) : std::string{};
        const std::string key = game.path + '\n' + cover_path;
        if (key == shown_art) {
            return;
        }
        shown_art = key;
        cover->clear();
        icon->clear();

        pending_cover = cover_path;
        art_selected_at = std::chrono::steady_clock::now();
        NVGcontext* vg = brls::Application::getNVGContext();
        cover->setVisibility(brls::Visibility::GONE);
        if (game.icon.empty() || game.icon_size <= 0) {
            icon->setVisibility(brls::Visibility::INVISIBLE);
            return;
        }
        const int texture = nvgCreateImageRGBA(
            vg, game.icon_size, game.icon_size, NVG_IMAGE_NEAREST,
            reinterpret_cast<const unsigned char*>(game.icon.data()));
        if (texture != 0) {
            icon->innerSetImage(texture);
        }
        icon->setVisibility(brls::Visibility::VISIBLE);
    }

    void LoadPendingCover() {
        if (pending_cover.empty() ||
            std::chrono::steady_clock::now() - art_selected_at < kCoverDelay) {
            return;
        }
        const int texture =
            nvgCreateImage(brls::Application::getNVGContext(), pending_cover.c_str(), 0);
        pending_cover.clear();
        if (texture != 0) {
            cover->innerSetImage(texture);
            cover->setVisibility(brls::Visibility::VISIBLE);
            icon->setVisibility(brls::Visibility::GONE);
        }
    }

    void Search() {
        const auto query = PromptText("Search", "Part of a title", s_search, 40);
        if (!query) {
            return;
        }
        s_search = *query;
        Rebuild();
        if (!cells.empty()) {
            brls::Application::giveFocus(cells.front());
        } else if (placeholder) {
            brls::Application::giveFocus(placeholder);
        }
    }

    std::function<void()> open_menu;
    std::uint64_t shown_generation = ~std::uint64_t{0};
    std::uint64_t shown_cover_generation = 0;
    bool shown_scanning = false;
    std::size_t visible = 0;
    brls::VoidEvent::Subscription subscription;

    std::vector<GameCell*> cells;
    Row* placeholder{};
    brls::Label* status{};
    brls::ScrollingFrame* scroll{};
    brls::Box* list{};

    brls::Box* details{};
    brls::Box* cover_box{};
    brls::Box* stats{};
    Banner::BannerView* banner{};
    brls::ActionIdentifier banner_action{ACTION_NONE};
    bool banner_shown{};
    bool on_screen{};
    brls::Image* cover{};
    brls::Image* icon{};
    std::string shown_art;
    std::string pending_cover;
    std::chrono::steady_clock::time_point art_selected_at{};
    brls::Label* name{};
    brls::Label* publisher{};
    brls::Label* title_id{};
    brls::Label* format{};
    brls::Label* source{};
    brls::Label* path{};
};

class LibraryToolsView : public brls::Box {
public:
    LibraryToolsView() : brls::Box(brls::Axis::COLUMN) {
        setGrow(1);
        box = CreatePageBox();
        auto* scroll = WrapPage(box);
        scroll->setGrow(1);
        addView(scroll);
        Rebuild();
    }

private:
    void Rebuild(bool give_focus = false) {
        box->clearViews();
        brls::View* rescan = AddCell(box, "Rescan Library", "Looks for new and removed titles", [] {
            Library::Rescan();
            brls::Application::notify("Rescanning the library");
        });
        AddCell(box, "Clear Cover Cache", "Downloads the box art again", [] {
            Confirm("Delete every downloaded cover?\n\nThey are fetched again the next time the "
                    "library opens if Download Covers is on.",
                    "Delete", [] {
                        StopCoverDownloads();
                        const std::uint64_t freed = Covers::ClearCache();
                        s_covers_offline = false;
                        ++s_cover_generation;
                        StartCoverDownloads();
                        brls::Application::notify("Cover cache cleared, " + FormatSize(freed) +
                                                  " freed");
                    });
        });
        AddNote(box, "Covers come from GameTDB and are kept in " + GetActiveUserDir() +
                         "cache/covers/.");

        AddHeader(box, "Hidden Titles");
        bool any_hidden = false;
        for (const GameEntry& game : s_games) {
            if (!IsTitleHidden(game.path)) {
                continue;
            }
            any_hidden = true;
            AddCell(box, game.title, "Press A to show it", [this, path = game.path] {
                SetTitleHidden(path, false);
                ++s_generation;
                Rebuild(true);
            });
        }
        if (!any_hidden) {
            AddNote(box, "To hide a title press X on it in the library.");
        }
        if (give_focus) {
            brls::Application::giveFocus(rescan);
        }
    }

    brls::Box* box{};
};

void ReportUsbChange() {
    const std::vector<UsbVolume> volumes = GetUsbVolumes();
    if (volumes.empty()) {
        brls::Application::notify("USB storage disconnected");
    } else if (volumes.size() == 1) {
        brls::Application::notify(volumes.front().label + " mounted as " + volumes.front().root);
    } else {
        brls::Application::notify(std::to_string(volumes.size()) + " USB volumes mounted");
    }

    const bool present = DirectoryExists(GetPaths().roms_dir_2);
    if (present != s_roms_dir_2_present && !GetPaths().roms_dir_2.empty()) {
        Library::Rescan();
    }
    s_roms_dir_2_present = present;
}

} // namespace

namespace Library {

void Start() {
    s_roms_dir_2_present = DirectoryExists(GetPaths().roms_dir_2);
    s_covers_offline = false;
    Rescan();
}

void Rescan() {
    if (s_scanning) {
        s_rescan_pending = true;
        return;
    }
    StartScan();
}

void Pump() {
    if (!IsBackgroundTaskRunning() && ConsumeUsbStorageChange()) {
        ReportUsbChange();
    }
    PumpCoverDownloads();
    if (!s_scanning || !s_scan_done) {
        return;
    }
    s_scan_thread.join();
    {
        std::scoped_lock lock{s_scan_mutex};
        if (!SameListing(s_games, s_scan_result)) {
            s_games = std::move(s_scan_result);
            ++s_generation;
        }
        s_scan_result.clear();
    }
    s_scanning = false;
    if (s_rescan_pending) {
        s_rescan_pending = false;
        StartScan();
        return;
    }
    StartCoverDownloads();
}

void Stop() {
    StopCoverDownloads();
    if (s_scan_thread.joinable()) {
        s_scan_thread.join();
    }
    if (s_scanning) {
        std::scoped_lock lock{s_scan_mutex};
        if (!SameListing(s_games, s_scan_result)) {
            s_games = std::move(s_scan_result);
            ++s_generation;
        }
        s_scan_result.clear();
    }
    s_scanning = false;
    s_rescan_pending = false;
}

} // namespace Library

brls::View* CreateLibraryView(std::function<void()> open_menu) {
    return new LibraryView(std::move(open_menu));
}

brls::View* CreateLibraryToolsPage() {
    return new LibraryToolsView();
}

} // namespace SwitchFrontend::Shell
