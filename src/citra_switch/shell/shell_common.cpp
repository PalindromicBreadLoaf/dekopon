// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <memory>
#include <thread>
#include <utility>

#include <switch.h>

#include "citra_switch/shell/shell_common.h"
#include "citra_switch/shell/shell_snow.h"

namespace SwitchFrontend::Shell {

namespace {

struct BackgroundTask {
    std::thread worker;
    std::atomic<bool> finished{false};
    std::function<void()> done;
    std::function<std::string()> progress;
    brls::Dialog* dialog{};
    brls::Label* label{};
    std::string shown;
};

std::unique_ptr<BackgroundTask> s_task;

constexpr brls::Time PageBuildDelayUsec = 200'000;
constexpr brls::Time DoubleTapUsec = 500'000;

class DeferredPage : public brls::Box {
public:
    explicit DeferredPage(std::function<brls::View*()> create)
        : brls::Box(brls::Axis::COLUMN), create(std::move(create)) {}

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override {
        if (brls::getCPUTimeUsec() - created >= PageBuildDelayUsec) {
            Build();
        }
        brls::Box::draw(vg, x, y, width, height, style, ctx);
    }

    brls::View* getDefaultFocus() override {
        Build();
        return brls::Box::getDefaultFocus();
    }

private:
    void Build() {
        if (!create) {
            return;
        }
        brls::View* page = std::exchange(create, nullptr)();
        page->setGrow(1);
        addView(page);
    }

    std::function<brls::View*()> create;
    const brls::Time created = brls::getCPUTimeUsec();
};

} // namespace

NVGcolor ThemeColour(const std::string& name) {
    brls::Theme theme = brls::Application::getTheme();
    return theme[name];
}

Row::Row() : brls::Box(brls::Axis::ROW) {
    brls::Style style = brls::Application::getStyle();
    const float indent = style["brls/listitem/descriptionIndent"];
    const float font_size = style["brls/sidebar/item_font_size"];

    setFocusable(true);
    setHeight(style["brls/sidebar/item_height"]);
    setPadding(12.5f, indent, 12.5f, indent);
    setAlignItems(brls::AlignItems::CENTER);
    setLineBottom(1);
    setLineColor(ThemeColour("brls/sidebar/separator"));

    title = new brls::Label();
    title->setFontSize(font_size);
    title->setSingleLine(true);
    title->setGrow(1);
    title->setShrink(1);
    title->setMarginRight(indent);
    addView(title);

    detail = new brls::Label();
    detail->setFontSize(font_size);
    detail->setSingleLine(true);
    detail->setHorizontalAlign(brls::HorizontalAlign::RIGHT);
    detail->setMaxWidth(300);
    detail->setShrink(0);
    detail->setTextColor(ThemeColour("brls/list/listItem_value_color"));
    detail->setVisibility(brls::Visibility::GONE);
    addView(detail);

    addGestureRecognizer(new brls::TapGestureRecognizer(
        [this](brls::TapGestureStatus status, brls::Sound* sound) {
            OnTap(status.state, sound);
        }));
}

void Row::OnTap(brls::GestureState state, brls::Sound* sound) {
    playClickAnimation(state != brls::GestureState::UNSURE);
    if (state == brls::GestureState::UNSURE) {
        return;
    }
    if (state != brls::GestureState::END) {
        last_tap = 0;
        return;
    }

    brls::Application::giveFocus(this);
    const brls::Time now = brls::getCPUTimeUsec();
    if (last_tap != 0 && now - last_tap <= DoubleTapUsec) {
        last_tap = 0;
        *sound = Click() ? brls::SOUND_CLICK : brls::SOUND_NONE;
        return;
    }
    last_tap = now;
    *sound = brls::SOUND_FOCUS_CHANGE;
}

bool Row::Click() {
    for (const auto& action : getActions()) {
        if (action->getType() == brls::ACTION_GAMEPAD && action->getButton() == brls::BUTTON_A &&
            action->isAvailable()) {
            const auto listener = action->getActionListener();
            return listener(this);
        }
    }
    return false;
}

void Row::setText(const std::string& text) {
    title->setText(text);
}

void Row::setTextColor(NVGcolor color) {
    title->setTextColor(color);
}

void Row::setDetailText(const std::string& text) {
    detail->setText(text);
    const auto visibility = text.empty() ? brls::Visibility::GONE : brls::Visibility::VISIBLE;
    if (visibility != detail->getVisibility()) {
        detail->setVisibility(visibility);
    }
}

void Row::setDetailTextColor(NVGcolor color) {
    detail->setTextColor(color);
}

brls::Box* CreatePageBox() {
    brls::Style style = brls::Application::getStyle();
    auto* box = new brls::Box(brls::Axis::COLUMN);
    box->setPadding(style["brls/tab_frame/content_padding_top_bottom"],
                    style["brls/tab_frame/content_padding_sides"],
                    style["brls/tab_frame/content_padding_top_bottom"],
                    style["brls/tab_frame/content_padding_sides"]);
    return box;
}

brls::ScrollingFrame* WrapPage(brls::Box* box) {
    auto* scroll = new brls::ScrollingFrame();
    scroll->setContentView(box);
    return scroll;
}

void AddHeader(brls::Box* box, const std::string& title) {
    auto* header = new brls::Header();
    header->setTitle(title);
    auto* label = static_cast<brls::Label*>(header->getView("brls/header/title"));
    label->setSingleLine(true);
    label->setGrow(1);
    header->setMarginTop(box->getChildren().empty() ? 0 : 24);
    box->addView(header);
}

brls::Label* AddNote(brls::Box* box, const std::string& text) {
    auto* label = new brls::Label();
    label->setText(text);
    label->setFontSize(16);
    label->setTextColor(ThemeColour("brls/header/subtitle"));
    label->setVerticalAlign(brls::VerticalAlign::TOP);
    label->setMargins(0, 16, 12, 16);
    box->addView(label);
    return label;
}

Row* AddCell(brls::Box* box, const std::string& text, const std::string& detail,
             std::function<void()> action) {
    auto* cell = new Row();
    cell->setText(text);
    cell->setDetailText(detail);
    cell->setDetailTextColor(ThemeColour("brls/text_disabled"));
    if (action) {
        cell->registerClickAction([action = std::move(action)](brls::View*) {
            brls::sync(action);
            return true;
        });
    }
    box->addView(cell);
    return cell;
}

brls::View* DeferPage(std::function<brls::View*()> create) {
    return new DeferredPage(std::move(create));
}

brls::Activity* CreatePageActivity(const std::string& title, brls::View* content) {
    auto* frame = new SnowFrame(content);
    frame->setTitle(title);
    return new brls::Activity(frame);
}

void ShowMessage(const std::string& text) {
    auto* dialog = new brls::Dialog(text);
    dialog->addButton("OK", [] {});
    dialog->open();
}

void Confirm(const std::string& text, const std::string& accept, std::function<void()> accepted,
             std::function<void()> declined) {
    auto* dialog = new brls::Dialog(text);
    dialog->addButton("Cancel", [declined = std::move(declined)] {
        if (declined) {
            brls::sync(declined);
        }
    });
    dialog->addButton(accept, [accepted = std::move(accepted)] { brls::sync(accepted); });
    dialog->open();
}

void ShowDropdown(const std::string& title, const std::vector<std::string>& labels, int selected,
                  std::function<void(int)> chosen) {
    auto choice = std::make_shared<int>(-1);
    auto* dropdown = new brls::Dropdown(
        title, labels, [choice](int index) { *choice = index; }, std::max(selected, 0),
        [choice, chosen = std::move(chosen)](int) {
            if (*choice >= 0) {
                brls::sync([chosen, index = *choice] { chosen(index); });
            }
        });
    brls::Application::pushActivity(new brls::Activity(dropdown));
}

std::optional<std::string> PromptText(const std::string& header, const std::string& guide,
                                      const std::string& initial, int max_length) {
    SwkbdConfig kbd;
    if (R_FAILED(swkbdCreate(&kbd, 0))) {
        return std::nullopt;
    }
    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetHeaderText(&kbd, header.c_str());
    swkbdConfigSetGuideText(&kbd, guide.c_str());
    swkbdConfigSetInitialText(&kbd, initial.c_str());
    swkbdConfigSetStringLenMax(&kbd, max_length);
    std::vector<char> out(static_cast<std::size_t>(max_length) * 4 + 1, '\0');
    const Result rc = swkbdShow(&kbd, out.data(), out.size());
    swkbdClose(&kbd);
    if (R_FAILED(rc)) {
        return std::nullopt;
    }
    return std::string{out.data()};
}

bool RunInBackground(const std::string& message, std::function<void()> work,
                     std::function<void()> done, std::function<std::string()> progress) {
    if (s_task) {
        brls::Application::notify("Another task is still running");
        return false;
    }

    auto task = std::make_unique<BackgroundTask>();
    task->done = std::move(done);
    task->progress = std::move(progress);
    task->shown = message;

    task->label = new brls::Label();
    task->label->setText(message);
    task->label->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    task->label->setMargins(32, 32, 32, 32);

    auto* content = new brls::Box(brls::Axis::COLUMN);
    content->setFocusable(true);
    content->setHideHighlight(true);
    content->addView(task->label);

    task->dialog = new brls::Dialog(content);
    task->dialog->setCancelable(false);
    task->dialog->open();

    BackgroundTask* raw = task.get();
    task->worker = std::thread([raw, work = std::move(work)] {
        work();
        raw->finished = true;
    });
    s_task = std::move(task);
    return true;
}

bool IsBackgroundTaskRunning() {
    return s_task != nullptr;
}

void PumpBackgroundTask() {
    if (!s_task) {
        return;
    }
    if (!s_task->finished) {
        if (s_task->progress) {
            std::string text = s_task->progress();
            if (text != s_task->shown) {
                s_task->label->setText(text);
                s_task->shown = std::move(text);
            }
        }
        return;
    }

    s_task->worker.join();
    std::unique_ptr<BackgroundTask> task = std::move(s_task);
    task->dialog->close([done = std::move(task->done)] {
        if (done) {
            brls::sync(done);
        }
    });
}

void WaitForBackgroundTask() {
    if (s_task && s_task->worker.joinable()) {
        s_task->worker.join();
    }
    s_task.reset();
}

} // namespace SwitchFrontend::Shell
