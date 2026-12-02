// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#include <utility>
#include <vector>

#include <borealis.hpp>

#include "citra_switch/menu_data.h"
#include "citra_switch/shell/shell_common.h"
#include "citra_switch/shell/shell_file_picker.h"

namespace SwitchFrontend::Shell {

namespace {

class PickerView : public brls::Box {
public:
    PickerView(const std::string& directory, bool pick_folder, PathChosenFn on_chosen)
        : brls::Box(brls::Axis::COLUMN), pick_folder(pick_folder),
          on_chosen(std::move(on_chosen)) {
        setGrow(1);

        path = new brls::Label();
        path->setFontSize(16);
        path->setSingleLine(true);
        path->setTextColor(ThemeColour("brls/text_disabled"));
        path->setMargins(16, 40, 8, 40);
        addView(path);

        list = new brls::Box(brls::Axis::COLUMN);
        list->setPadding(8, 40, 32, 40);
        scroll = new brls::ScrollingFrame();
        scroll->setGrow(1);
        scroll->setContentView(list);
        addView(scroll);

        const std::string start =
            directory.empty() || EnsureDirectory(directory) ? directory : std::string{"sdmc:/"};
        Populate(start, {}, false);
    }

private:
    void Populate(const std::string& directory, const std::string& highlight,
                  bool give_focus = true) {
        list->clearViews();
        const bool devices = directory.empty();
        path->setText(devices ? std::string{"Mounted devices"} : directory);

        brls::View* focus = nullptr;
        if (pick_folder && !devices) {
            focus = AddCell(list, "Use this folder", directory,
                            [this, directory] { Choose(directory); });
        }
        if (!devices) {
            const std::string parent = ParentDirectory(directory);
            brls::View* up = AddCell(list, "..", parent.empty() ? "Devices" : "Parent folder",
                                     [this, parent, directory] { Populate(parent, directory); });
            if (!focus) {
                focus = up;
            }
        }

        const std::vector<DirEntry> folders =
            devices ? ListDevices() : ListSubdirectories(directory);
        for (const DirEntry& folder : folders) {
            brls::View* cell =
                AddCell(list, devices ? folder.path : folder.name + "/",
                        devices ? "Device" : "Folder", [this, next = folder.path] {
                            Populate(next, {});
                        });
            if (!focus || folder.path == highlight) {
                focus = cell;
            }
        }

        if (!pick_folder && !devices) {
            for (const FileEntry& file : ListFilesIn(directory)) {
                brls::View* cell = AddCell(list, file.name, {},
                                           [this, chosen = file.path] { Choose(chosen); });
                if (!focus) {
                    focus = cell;
                }
            }
        }

        if (!focus) {
            auto* empty = new Row();
            empty->setText(pick_folder ? "No subfolders here" : "Nothing here");
            list->addView(empty);
            focus = empty;
        }

        scroll->setContentOffsetY(0, false);
        if (give_focus) {
            brls::Application::giveFocus(focus);
        }
    }

    void Choose(const std::string& chosen) {
        brls::Application::popActivity(brls::TransitionAnimation::FADE,
                                       [on_chosen = on_chosen, chosen] {
                                           brls::sync([on_chosen, chosen] { on_chosen(chosen); });
                                       });
    }

    bool pick_folder;
    PathChosenFn on_chosen;

    brls::Label* path{};
    brls::ScrollingFrame* scroll{};
    brls::Box* list{};
};

} // namespace

brls::Activity* CreateFilePickerActivity(const std::string& title, const std::string& directory,
                                         PathChosenFn on_chosen) {
    return CreatePageActivity(title, new PickerView(directory, false, std::move(on_chosen)));
}

brls::Activity* CreateFolderPickerActivity(const std::string& title, const std::string& directory,
                                           PathChosenFn on_chosen) {
    return CreatePageActivity(title, new PickerView(directory, true, std::move(on_chosen)));
}

} // namespace SwitchFrontend::Shell
