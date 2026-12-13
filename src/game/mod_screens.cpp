#include "falcon/game/mod_screens.hpp"

#include "falcon/text/text_layout.hpp"
#include "falcon/ui/layout.hpp"
#include "falcon/ui/scroll_list.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <utility>

namespace falcon {
namespace {

constexpr int kKeyEscape = 256;

// A mod's own callback, wrapped in its lifetime: the screen can outlive its mod by a frame, and after that every
// callback of that mod is dead rather than dangling (a lambda that would call into an unloaded module).
template <class R, class... Args>
std::function<R(Args...)> guarded(const std::weak_ptr<ModLifetime>& owner, std::function<R(Args...)> callback) {
    if (!callback) return nullptr;
    return [owner, callback = std::move(callback)](Args... args) -> R {
        const std::shared_ptr<ModLifetime> lifetime = owner.lock();
        if (lifetime && lifetime->alive()) return callback(std::forward<Args>(args)...);
        return R();  // (for a void callback this is a plain return)
    };
}

// Forgets every closure of the description, a row at a time: once a screen is closed there is nothing of the mod's
// left inside it to run by accident.
void dropWidgetCallbacks(std::vector<ModWidget>& widgets) {
    for (ModWidget& widget : widgets) {
        widget.onClick = nullptr;
        widget.onToggle = nullptr;
        widget.onSlide = nullptr;
        widget.onText = nullptr;
        widget.onCycle = nullptr;
        widget.valueLabel = nullptr;
        for (std::vector<ModWidget>& row : widget.rows) dropWidgetCallbacks(row);
    }
}

void dropCallbacks(ModScreenDescription& description) {
    description.onClosed = nullptr;
    dropWidgetCallbacks(description.widgets);
}

// The body of a screen, wrapped to `maxWidth` pixel lines ('\n' starts a new paragraph, as the game's screens break text).
std::vector<std::string> wrapParagraphs(const Font& font, const std::string& text, int maxWidth) {
    std::vector<std::string> lines;
    std::size_t from = 0;
    while (from <= text.size()) {
        const std::size_t end = text.find('\n', from);
        const std::string paragraph = text.substr(from, end == std::string::npos ? std::string::npos : end - from);
        for (std::string& line : wrapText(font, paragraph, maxWidth)) lines.push_back(std::move(line));
        if (end == std::string::npos) break;
        from = end + 1;
    }
    return lines;
}

// A value on a slider's 0..1 track, snapped to its step (OptionInstance.IntRange rounds to whole numbers this way).
double sliderValue(double normalized, double low, double high, double step) {
    double value = low + std::clamp(normalized, 0.0, 1.0) * (high - low);
    if (step > 0.0) value = low + std::round((value - low) / step) * step;
    return std::clamp(value, low, high);
}

double sliderNormalized(double value, double low, double high) {
    if (high <= low) return 0.0;
    return std::clamp((value - low) / (high - low), 0.0, 1.0);
}

// A slider's reading when the mod does not give its own: "12", or "0.25" (trailing zeros trimmed).
std::string sliderText(double value) {
    if (std::fabs(value - std::round(value)) < 1.0e-9) return std::to_string(static_cast<long long>(std::llround(value)));
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2f", value);
    std::string text(buffer);
    while (!text.empty() && text.back() == '0') text.pop_back();
    if (!text.empty() && text.back() == '.') text.pop_back();
    return text;
}

// A label with the mod's own colour, style and alignment, drawn the way the game draws a StringWidget: at
// (x, y + (height - lineHeight) / 2), left, centred or right in its box.
class ModLabelWidget final : public Widget {
public:
    ModLabelWidget(std::string label, const Rect& rect, ModTextAlign align, std::uint32_t rgb, bool bold,
                   bool underline, bool shadow)
        : Widget(rect.x, rect.y, rect.width, rect.height),
          label_(std::move(label)),
          align_(align),
          rgb_(rgb & 0xFFFFFFu),
          bold_(bold),
          underline_(underline),
          shadow_(shadow) {
        interactive = false;  // plain text: no hover cursor, never takes a click (as LabelWidget)
    }

    bool mouseClicked(double, double, int) override { return false; }

protected:
    void renderContents(GuiGraphics& graphics) override {
        const int textWidth = graphics.textWidth(label_, bold_);
        int textX = x;
        if (align_ == ModTextAlign::Center) {
            textX = x + (width - textWidth) / 2;
        } else if (align_ == ModTextAlign::Right) {
            textX = x + width - textWidth;
        }
        const int textY = y + (height - Font::kLineHeight) / 2;
        // Cut at the box, as the game clips a StringWidget, so a long label cannot run over the widget beside it.
        // (pushScissor: a row of a list is already inside the list's own clip, and must stay inside it.)
        graphics.pushScissor(x, textY - 1, x + width, textY + Font::kLineHeight + 1);
        graphics.text(label_, static_cast<float>(textX), static_cast<float>(textY), argbWithAlpha(rgb_, alpha),
                      shadow_, underline_, bold_);
        graphics.popScissor();
    }

private:
    std::string label_;
    ModTextAlign align_;
    std::uint32_t rgb_;
    bool bold_;
    bool underline_;
    bool shadow_;
};

// One row of a mod's list: its widgets are placed relative to the row, which the ScrollList moves as it scrolls.
class ModListRow final : public ScrollList::Entry {
public:
    explicit ModListRow(int rowHeight) : Entry(rowHeight) {}

    void add(std::unique_ptr<Widget> widget, int offsetX, int offsetY) {
        placed_.push_back(Placed{std::move(widget), offsetX, offsetY});
    }

    void render(GuiGraphics& graphics, const Rect& r, int mouseX, int mouseY,
                const ScrollList::RowState&) override {
        place(r);
        for (Placed& placed : placed_) placed.widget->render(graphics, mouseX, mouseY);
    }

    ScrollList::ClickOutcome mouseClicked(const Rect& r, double px, double py, int button) override {
        place(r);
        for (Placed& placed : placed_) {
            if (placed.widget->mouseClicked(px, py, button)) return {true, placed.widget->clicksOnPress()};
        }
        return {};
    }

    bool mouseReleased(const Rect& r, double px, double py, int button) override {
        place(r);
        bool click = false;
        for (Placed& placed : placed_) click = placed.widget->mouseReleased(px, py, button) || click;
        return click;
    }

    void mouseDragged(const Rect& r, double px, double py) override {
        place(r);
        for (Placed& placed : placed_) placed.widget->mouseDragged(px, py);
    }

private:
    struct Placed {
        std::unique_ptr<Widget> widget;
        int offsetX;
        int offsetY;
    };

    void place(const Rect& r) {
        for (Placed& placed : placed_) {
            placed.widget->x = r.x + placed.offsetX;
            placed.widget->y = r.y + placed.offsetY;
        }
    }

    std::vector<Placed> placed_;
};

}  // namespace

// ---- the screen -------------------------------------------------------------------------------------------

ModScreenView::ModScreenView(ScreenNavigator& navigator, std::shared_ptr<ModLifetime> owner,
                             ModScreenDescription description, std::shared_ptr<Link> link)
    : Screen(navigator), owner_(std::move(owner)), description_(std::move(description)), link_(std::move(link)) {
    if (link_) link_->view = this;
}

ModScreenView::~ModScreenView() {
    if (link_ && link_->view == this) link_->view = nullptr;  // (the manager must never see a pointer to this again)
}

bool ModScreenView::alive() const { return owner_ && owner_->alive(); }

bool ModScreenView::dead() const { return revoked_ || !alive(); }

void ModScreenView::requestPop() {
    if (popRequested_) return;
    popRequested_ = true;
    navigator_.pop();
}

void ModScreenView::closeOnce() {
    if (closed_) return;
    closed_ = true;
    std::function<void()> onClosed = std::move(description_.onClosed);
    description_.onClosed = nullptr;
    dropCallbacks(description_);  // the widgets' closures go whether or not the mod hears of the close
    if (onClosed && alive()) onClosed();
}

void ModScreenView::revoke() {
    if (revoked_) return;
    revoked_ = true;
    closeOnce();
    // (No pop here: the manager revokes a screen that another screen has been opened over. It closes itself when it is
    // next the screen on top, so that a pop never takes away a screen it does not own.)
}

void ModScreenView::onClose() {
    if (dead()) {  // a screen whose mod is gone still has to leave (the client sends Escape to it)
        revoked_ = true;
        requestPop();
        closeOnce();
        return;
    }
    revoked_ = true;
    requestPop();     // queued first: the mod may open another screen from onClosed, and a pop applies before a push
    closeOnce();
}

void ModScreenView::replace(ModScreenDescription description) {
    description_ = std::move(description);
    widgets_.clear();
    if (width_ > 0 && height_ > 0) init();  // (called before the first resize: nothing to lay out yet)
}

void ModScreenView::init() {
    shown_ = true;  // (the client lays a screen out as soon as it goes on top: the navigator has applied the push)
    bodyLines_.clear();
    if (!description_.body.empty()) {
        bodyLines_ = wrapParagraphs(font(), description_.body, std::max(50, width_ - 100));
        const int maxLines = std::max(1, (height_ - 120) / Font::kLineHeight);
        if (static_cast<int>(bodyLines_.size()) > maxLines) bodyLines_.resize(static_cast<std::size_t>(maxLines));
    }
    // The footer button goes in first: a mod's own widgets are drawn, and clicked, over it.
    if (description_.showDone) {
        const Rect done = layout::footerRow(width_, height_, 1, metrics::kWideButtonWidth).front();
        addButton(description_.doneText.empty() ? text("gui.done") : description_.doneText, done, [this] { onClose(); });
    }
    for (const ModWidget& spec : description_.widgets) realize(spec);
}

Rect ModScreenView::box(const ModWidget& spec, int defaultWidth, int defaultHeight) const {
    Rect rect = spec.rect;
    if (rect.width <= 0) rect.width = defaultWidth;
    if (rect.height <= 0) rect.height = defaultHeight;
    return rect;
}

void ModScreenView::realize(const ModWidget& spec) {
    if (std::unique_ptr<Widget> widget = makeWidget(spec, /*insideRow=*/false)) widgets_.push_back(std::move(widget));
}

std::unique_ptr<Widget> ModScreenView::makeWidget(const ModWidget& spec, bool insideRow) {
    using Kind = ModWidget::Kind;
    const std::weak_ptr<ModLifetime> owner = owner_;
    std::unique_ptr<Widget> widget;

    switch (spec.kind) {
        case Kind::Label: {
            Rect rect = spec.rect;
            if (rect.width <= 0) rect.width = std::max(1, font().width(spec.text, spec.bold));
            if (rect.height <= 0) rect.height = Font::kLineHeight;
            widget = std::make_unique<ModLabelWidget>(spec.text, rect, spec.align, spec.rgb, spec.bold, spec.underline,
                                                      spec.shadow);
            break;
        }
        case Kind::Button: {
            const Rect rect = box(spec, metrics::kButtonWidth, metrics::kButtonHeight);
            auto button = std::make_unique<Button>(spec.text, rect.x, rect.y, rect.width, rect.height);
            button->onPress = guarded(owner, spec.onClick);
            widget = std::move(button);
            break;
        }
        case Kind::Toggle: {
            const Rect rect = box(spec, metrics::kButtonWidth, metrics::kButtonHeight);
            auto toggle = std::make_unique<CycleButton>(
                rect.x, rect.y, rect.width, rect.height, 2, spec.checked ? 0 : 1,
                [this, caption = spec.text](int index) {
                    const std::string state = text(index == 0 ? "options.on" : "options.off");
                    return caption.empty() ? state
                                           : formatLanguageString(text("options.generic_value"), {caption, state});
                },
                [this] { return navigator_.isShiftDown(); });
            if (spec.onToggle) {
                // (a lambda, so that the state the button has just stepped to is what the mod hears)
                std::function<void(bool)> onChange = guarded(owner, spec.onToggle);
                toggle->onChange = [onChange](int index) { onChange(index == 0); };
            }
            widget = std::move(toggle);
            break;
        }
        case Kind::Slider: {
            const Rect rect = box(spec, metrics::kButtonWidth, metrics::kButtonHeight);
            const double low = std::min(spec.min, spec.max);
            const double high = std::max(spec.min, spec.max);
            const double step = std::max(0.0, spec.step);
            const std::function<std::string(double)> valueLabel = guarded(owner, spec.valueLabel);
            auto label = [this, caption = spec.text, low, high, step, valueLabel](double normalized) {
                const double value = sliderValue(normalized, low, high, step);
                const std::string reading = valueLabel ? valueLabel(value) : sliderText(value);
                return caption.empty() ? reading
                                       : formatLanguageString(text("options.generic_value"), {caption, reading});
            };
            auto slider = std::make_unique<SliderWidget>(rect.x, rect.y, rect.width, rect.height,
                                                         sliderNormalized(spec.value, low, high), label);
            if (spec.onSlide) {
                std::function<void(double)> onChange = guarded(owner, spec.onSlide);
                slider->onValueChanged = [onChange, low, high, step](double normalized) {
                    onChange(sliderValue(normalized, low, high, step));
                };
            }
            widget = std::move(slider);
            break;
        }
        case Kind::TextField: {
            if (insideRow) return nullptr;  // a row never takes the keyboard, so a field in one could not be typed into
            const Rect rect = box(spec, metrics::kButtonWidth, metrics::kButtonHeight);
            auto field = std::make_unique<EditBox>(font(), rect.x, rect.y, rect.width, rect.height, spec.hint,
                                                   spec.maxLength == 0 ? 32 : spec.maxLength);
            if (!spec.text.empty()) field->setText(spec.text);  // (setText does not call onChange: the mod already knows)
            field->onChange = guarded(owner, spec.onText);
            widget = std::move(field);
            break;
        }
        case Kind::Cycle: {
            const Rect rect = box(spec, metrics::kButtonWidth, metrics::kButtonHeight);
            const int count = static_cast<int>(spec.values.size());  // (before the call: arguments are evaluated in any order)
            auto cycle = std::make_unique<CycleButton>(
                rect.x, rect.y, rect.width, rect.height, count, spec.selected,
                [this, caption = spec.text, values = spec.values](int index) {
                    const std::string value = index >= 0 && index < static_cast<int>(values.size())
                                                  ? values[static_cast<std::size_t>(index)]
                                                  : std::string();
                    return caption.empty() ? value
                                           : formatLanguageString(text("options.generic_value"), {caption, value});
                },
                [this] { return navigator_.isShiftDown(); });
            if (spec.onCycle) cycle->onChange = guarded(owner, spec.onCycle);
            widget = std::move(cycle);
            break;
        }
        case Kind::List: {
            if (insideRow) return nullptr;  // a list inside a row would clip the row's list to its own: not allowed
            const Rect rect = box(spec, metrics::kFullRowWidth, 120);
            const int rowHeight = spec.rowHeight > 0 ? spec.rowHeight : metrics::kRowHeight;
            auto list = std::make_unique<ScrollList>(rect.x, rect.y, rect.width, rect.height, rowHeight, 0,
                                                     ScrollList::ScrollbarPlacement::InsideRight,
                                                     /*shrinkRowsWhenScrollable=*/true, /*selectable=*/false);
            for (const std::vector<ModWidget>& row : spec.rows) {
                ModListRow& entry = list->addEntry<ModListRow>(rowHeight);
                for (const ModWidget& child : row) {
                    if (std::unique_ptr<Widget> built = makeWidget(child, /*insideRow=*/true)) {
                        entry.add(std::move(built), child.rect.x, child.rect.y);
                    }
                }
            }
            widget = std::move(list);
            break;
        }
    }

    if (widget) {
        widget->active = spec.enabled;
        widget->visible = spec.visible;
        if (!spec.tooltip.empty()) widget->tooltip = spec.tooltip;
    }
    return widget;
}

void ModScreenView::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    shown_ = true;
    if (dead()) {  // the mod is gone or the screen has been closed: nothing of it is drawn, and it leaves
        requestPop();
        return;
    }
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    int y = 12;
    if (!description_.title.empty()) {
        const std::string& title = description_.title;
        graphics.text(title, static_cast<float>((width_ - graphics.textWidth(title)) / 2), static_cast<float>(y),
                      argbWithAlpha(description_.titleRgb, 1.0f));
    }
    if (!bodyLines_.empty()) {
        y += Font::kLineHeight + 6;  // (a title at 12, then 12 of air under it, as DisconnectedScreen spaces its reason)
        for (const std::string& line : bodyLines_) {
            graphics.text(line, static_cast<float>((width_ - graphics.textWidth(line)) / 2), static_cast<float>(y),
                          description_.bodyRgb);
            y += Font::kLineHeight;
        }
    }
    Screen::render(graphics, mouseX, mouseY, time);
}

bool ModScreenView::mouseClicked(double x, double y, int button) {
    if (dead()) {
        requestPop();
        return false;
    }
    return Screen::mouseClicked(x, y, button);
}

void ModScreenView::mouseReleased(double x, double y, int button) {
    if (dead()) {
        requestPop();
        return;
    }
    Screen::mouseReleased(x, y, button);
}

void ModScreenView::mouseDragged(double x, double y) {
    if (dead()) return;
    Screen::mouseDragged(x, y);
}

bool ModScreenView::mouseScrolled(double x, double y, double dy) {
    if (dead()) {
        requestPop();
        return false;
    }
    return Screen::mouseScrolled(x, y, dy);
}

bool ModScreenView::keyPressed(int key, int mods) {
    if (dead()) {
        requestPop();
        return false;
    }
    // The game's own order: the focused widget first (a text field eats the keys it types), and Escape after it - a
    // container closes with Escape even while its field has the keys (ContainerScreen::keyPressed). The client handles
    // Escape before any screen hears it; this is the same answer for the paths that do not.
    if (Screen::keyPressed(key, mods)) return true;
    if (key == kKeyEscape) {
        onClose();
        return true;
    }
    return false;
}

void ModScreenView::charTyped(unsigned int codePoint) {
    if (dead()) return;
    Screen::charTyped(codePoint);
}

// ---- the manager ------------------------------------------------------------------------------------------

struct ModScreens::Impl {
    explicit Impl(ScreenNavigator& navigatorRef) : navigator(navigatorRef) {}

    ScreenNavigator& navigator;
    // True while closeAll() runs: a mod whose screen is being taken away must not put another one back (its onClosed runs
    // inside that call), or a world-scoped screen would land on the title screen.
    bool closingAll = false;
    std::map<std::string, std::shared_ptr<ModLifetime>> lifetimes;
    std::map<std::string, std::shared_ptr<ModScreenView::Link>> screens;  // (what each mod has open, if anything)
};

ModScreens::ModScreens(ScreenNavigator& navigator) : impl_(std::make_unique<Impl>(navigator)) {}

ModScreens::~ModScreens() = default;

std::shared_ptr<ModLifetime> ModScreens::lifetime(const std::string& modId) {
    const auto it = impl_->lifetimes.find(modId);
    if (it != impl_->lifetimes.end()) return it->second;
    auto made = std::make_shared<ModLifetime>(modId);
    impl_->lifetimes.emplace(modId, made);
    return made;
}

void ModScreens::expire(const std::string& modId) {
    const auto it = impl_->lifetimes.find(modId);
    if (it != impl_->lifetimes.end()) {
        it->second->expire();
        impl_->lifetimes.erase(it);  // (a mod loaded again gets a new lifetime, and its old screens stay dead)
    }
    close(modId);
}

void ModScreens::expireAll() {
    for (auto& entry : impl_->lifetimes) entry.second->expire();
    impl_->lifetimes.clear();
    closeAll();
}

bool ModScreens::open(const std::string& modId, ModScreenDescription description) {
    if (impl_->closingAll) return false;  // (a screen that opens while every screen is being taken away stays shut)
    const std::shared_ptr<ModLifetime> owner = lifetime(modId);
    if (!owner->alive()) return false;
    const auto it = impl_->screens.find(modId);
    if (it != impl_->screens.end() && it->second->view != nullptr && !it->second->view->revoked()) {
        it->second->view->replace(std::move(description));  // the same window, new content: no flicker, no new stack entry
        return true;
    }
    auto link = std::make_shared<ModScreenView::Link>();
    link->owner = owner;
    auto screen = std::make_unique<ModScreenView>(impl_->navigator, owner, std::move(description), link);
    link->view = screen.get();
    impl_->screens[modId] = std::move(link);  // (a revoked screen that is still on its way out is forgotten here)
    impl_->navigator.push(std::move(screen));
    return true;
}

void ModScreens::close(const std::string& modId) {
    const auto it = impl_->screens.find(modId);
    if (it != impl_->screens.end() && it->second->view != nullptr) it->second->view->revoke();
}

void ModScreens::closeAll() {
    std::vector<std::shared_ptr<ModScreenView::Link>> closing;
    closing.reserve(impl_->screens.size());
    for (auto& entry : impl_->screens) {
        if (entry.second->view != nullptr) closing.push_back(entry.second);
    }
    const bool wasClosing = impl_->closingAll;
    impl_->closingAll = true;
    // (the links, not the views: a close runs a mod's callback, which may open a screen and take another one away)
    for (const std::shared_ptr<ModScreenView::Link>& link : closing) {
        if (link->view != nullptr) link->view->revoke();
    }
    impl_->closingAll = wasClosing;
}

void ModScreens::frame(Screen* top) {
    std::vector<std::shared_ptr<ModScreenView::Link>> closing;
    for (auto it = impl_->screens.begin(); it != impl_->screens.end();) {
        ModScreenView* view = it->second->view;
        if (view == nullptr) {  // the screen has left the stack
            it = impl_->screens.erase(it);
            continue;
        }
        const std::shared_ptr<ModLifetime> owner = it->second->owner.lock();
        if (!owner || !owner->alive()) {
            closing.push_back(it->second);  // the mod is gone: its screen closes
        } else if (view->shown() && top != view) {
            closing.push_back(it->second);  // another screen was opened over it: the game replaces a screen, it does not stack them
        }
        ++it;
    }
    for (const std::shared_ptr<ModScreenView::Link>& link : closing) {
        if (link->view != nullptr) link->view->revoke();
    }
}

bool ModScreens::isOpen(const std::string& modId) const {
    const auto it = impl_->screens.find(modId);
    return it != impl_->screens.end() && it->second->view != nullptr && !it->second->view->revoked();
}

std::string ModScreens::openModId() const {
    for (const auto& [id, link] : impl_->screens) {
        if (link->view != nullptr && !link->view->revoked()) return id;
    }
    return {};
}

std::size_t ModScreens::openCount() const {
    std::size_t count = 0;
    for (const auto& entry : impl_->screens) {
        if (entry.second->view != nullptr) ++count;
    }
    return count;
}

// ---- the test aid -----------------------------------------------------------------------------------------

namespace {

// One widget spec of the demo, filled in the order the arguments read.
ModWidget specOf(ModWidget::Kind kind, const Rect& rect) {
    ModWidget spec;
    spec.kind = kind;
    spec.rect = rect;
    return spec;
}

ModScreenDescription demoScreen(int width, int height) {
    const int margin = 12;
    const int gap = 12;
    const int columnWidth = std::max(80, (width - 2 * margin - gap) / 2);
    const int leftX = margin;
    const int rightX = width - margin - columnWidth;
    const int listY = 140;
    const int listHeight = std::max(40, height - 36 - listY);

    ModScreenDescription screen;
    screen.title = "Mod Screen";
    screen.body = "Every widget of the mod screen API.\nHover a control for its tooltip.";
    screen.pausesGame = true;
    screen.showDone = true;
    screen.onClosed = [] { falcon::log::line("[test] mod screen: closed\n"); };

    // Three labels, one per alignment, and each with the mod's own colour and style.
    ModWidget left = specOf(ModWidget::Kind::Label, Rect{leftX, 52, columnWidth, 9});
    left.text = "Left aligned";
    left.rgb = 0xFFFFFFu;
    screen.widgets.push_back(left);
    ModWidget centred = specOf(ModWidget::Kind::Label, Rect{width / 2 - 100, 52, 200, 9});
    centred.text = "Centred, bold and underlined";
    centred.align = ModTextAlign::Center;
    centred.bold = true;
    centred.underline = true;
    centred.rgb = 0x55FFFFu;
    screen.widgets.push_back(centred);
    ModWidget right = specOf(ModWidget::Kind::Label, Rect{rightX, 52, columnWidth, 9});
    right.text = "Right aligned";
    right.align = ModTextAlign::Right;
    right.rgb = 0xFFFF55u;
    screen.widgets.push_back(right);

    ModWidget button = specOf(ModWidget::Kind::Button, Rect{leftX, 68, columnWidth, metrics::kButtonHeight});
    button.text = "A button";
    button.tooltip = "A mod's button, drawn by the game's Button widget.";
    button.onClick = [] { falcon::log::line("[test] mod screen: button pressed\n"); };
    screen.widgets.push_back(button);

    ModWidget toggle = specOf(ModWidget::Kind::Toggle, Rect{rightX, 68, columnWidth, metrics::kButtonHeight});
    toggle.text = "A toggle";
    toggle.checked = true;
    toggle.tooltip = "An On/Off button, the widget the game's own boolean options use.";
    toggle.onToggle = [](bool on) { falcon::log::line("[test] mod screen: toggle %s\n", on ? "on" : "off"); };
    screen.widgets.push_back(toggle);

    ModWidget fraction = specOf(ModWidget::Kind::Slider, Rect{leftX, 92, columnWidth, metrics::kButtonHeight});
    fraction.text = "A slider";
    fraction.min = 0.0;
    fraction.max = 1.0;
    fraction.step = 0.05;
    fraction.value = 0.5;
    fraction.onSlide = [](double value) { falcon::log::line("[test] mod screen: slider %.2f\n", value); };
    screen.widgets.push_back(fraction);

    ModWidget mode = specOf(ModWidget::Kind::Cycle, Rect{rightX, 92, columnWidth, metrics::kButtonHeight});
    mode.text = "A cycle";
    mode.values = {"Off", "Fast", "Fancy"};
    mode.selected = 1;
    mode.tooltip = "An enum option (the game's Option button): click for the next value, shift+click for the previous.";
    mode.onCycle = [](int index) { falcon::log::line("[test] mod screen: cycle %d\n", index); };
    screen.widgets.push_back(mode);

    ModWidget whole = specOf(ModWidget::Kind::Slider, Rect{leftX, 116, columnWidth, metrics::kButtonHeight});
    whole.text = "Whole numbers";
    whole.min = 4.0;
    whole.max = 16.0;
    whole.step = 1.0;
    whole.value = 8.0;
    whole.onSlide = [](double value) { falcon::log::line("[test] mod screen: whole %.0f\n", value); };
    screen.widgets.push_back(whole);

    ModWidget field = specOf(ModWidget::Kind::TextField, Rect{rightX, 116, columnWidth, metrics::kButtonHeight});
    field.text = "Type here";
    field.hint = "A text field";
    field.maxLength = 24;
    field.tooltip = "A single-line text box: the focused field takes the keys, and Escape still closes the screen.";
    field.onText = [](const std::string& text) { falcon::log::line("[test] mod screen: text '%s'\n", text.c_str()); };
    screen.widgets.push_back(field);

    ModWidget list = specOf(ModWidget::Kind::List, Rect{margin, listY, width - 2 * margin, listHeight});
    list.rowHeight = metrics::kRowHeight;
    for (int row = 0; row < 8; ++row) {
        std::vector<ModWidget> widgets;
        ModWidget name = specOf(ModWidget::Kind::Label, Rect{4, 8, 150, 9});
        name.text = "Row " + std::to_string(row + 1);
        widgets.push_back(name);
        if (row == 0) {
            ModWidget disabled = specOf(ModWidget::Kind::Button, Rect{160, 2, 200, metrics::kButtonHeight});
            disabled.text = "A disabled button";
            disabled.enabled = false;  // drawn the game's disabled way, and it ignores the mouse
            widgets.push_back(disabled);
        } else if (row % 3 == 0) {
            ModWidget action = specOf(ModWidget::Kind::Button, Rect{160, 2, 200, metrics::kButtonHeight});
            action.text = "Row button";
            action.onClick = [row] { falcon::log::line("[test] mod screen: row %d button\n", row + 1); };
            widgets.push_back(action);
        } else if (row % 3 == 1) {
            ModWidget rowToggle = specOf(ModWidget::Kind::Toggle, Rect{160, 2, 200, metrics::kButtonHeight});
            rowToggle.text = "Row toggle";
            rowToggle.onToggle = [row](bool on) {
                falcon::log::line("[test] mod screen: row %d toggle %s\n", row + 1, on ? "on" : "off");
            };
            widgets.push_back(rowToggle);
        } else {
            ModWidget rowSlider = specOf(ModWidget::Kind::Slider, Rect{160, 2, 200, metrics::kButtonHeight});
            rowSlider.text = "Row slider";
            rowSlider.min = 0.0;
            rowSlider.max = 10.0;
            rowSlider.step = 1.0;
            rowSlider.value = 3.0;
            rowSlider.onSlide = [row](double value) {
                falcon::log::line("[test] mod screen: row %d slider %.0f\n", row + 1, value);
            };
            widgets.push_back(rowSlider);
        }
        list.rows.push_back(std::move(widgets));
    }
    screen.widgets.push_back(std::move(list));

    ModWidget hidden = specOf(ModWidget::Kind::Label, Rect{rightX, 52, columnWidth, 9});
    hidden.text = "Never drawn";
    hidden.visible = false;  // a hidden widget is neither drawn nor clickable
    screen.widgets.push_back(hidden);

    return screen;
}

}  // namespace

bool ModScreens::testScreenIfRequested(int width, int height, bool worldReady) {
    static const char* const setting = std::getenv("FALCON_TEST_MOD_SCREEN");
    if (setting == nullptr || *setting == '\0') return false;
    static bool opened = false;
    if (opened || width <= 0 || height <= 0) return false;
    const std::string mode = setting;
    if (mode == "world" && !worldReady) return false;  // (`=world`: over the darkened world, once the world is up)
    ModScreenDescription screen = demoScreen(width, height);
    std::size_t widgets = screen.widgets.size();
    for (const ModWidget& spec : screen.widgets) {
        widgets += spec.rows.size();
        for (const std::vector<ModWidget>& row : spec.rows) widgets += row.size();
    }
    if (!open("falcon:test_screen", std::move(screen))) return false;
    opened = true;
    falcon::log::line("FALCON_TEST_MOD_SCREEN=%s: a mod screen of %dx%d gui units, %zu widgets\n", setting, width, height,
                      widgets);
    return true;
}

}  // namespace falcon
