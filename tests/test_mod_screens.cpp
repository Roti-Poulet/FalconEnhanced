// The screens a mod may open (game/mod_screens.hpp), without a graphics card: what a widget does when it is clicked and
// typed into, that input goes where the game sends it (the focused field first, Escape after), and that a screen whose mod
// has been unloaded - or that another screen was opened over - is closed and never runs a callback again.
#include "falcon/game/mod_screens.hpp"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;
#define CHECK(expr)                                                                       \
    do {                                                                                  \
        if (!(expr)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            ++g_failures;                                                                 \
        }                                                                                 \
    } while (false)

using namespace falcon;

// The game's UI context, without the game: a default (empty) font is enough to measure a widget, and nothing is drawn.
class TestUi final : public UiContext {
public:
    [[nodiscard]] std::string text(const std::string& key) const override { return key; }
    [[nodiscard]] const Font& font() const override { return font_; }
    void drawBackdrop(GuiGraphics&, int, int, float) override {}

private:
    Font font_;
};

// A navigator like ClientNavigator: a push and a pop are queued, and applied between frames.
class TestNavigator final : public ScreenNavigator {
public:
    void push(std::unique_ptr<Screen> screen) override { pendingPush = std::move(screen); }
    void pop() override { ++pops; }
    void quit() override { quitRequested = true; }
    void playButtonClick() override { ++clicks; }
    [[nodiscard]] bool isShiftDown() const override { return shift; }
    [[nodiscard]] UiContext& ui() override { return ui_; }

    bool apply(std::vector<std::unique_ptr<Screen>>& stack) {
        bool changed = false;
        if (pops > 0 && stack.size() > 1) {
            stack.pop_back();
            changed = true;
        }
        pops = 0;
        if (pendingPush) {
            stack.push_back(std::move(pendingPush));
            changed = true;
        }
        return changed;
    }

    TestUi ui_;
    std::unique_ptr<Screen> pendingPush;
    int pops = 0;
    int clicks = 0;
    bool shift = false;
    bool quitRequested = false;
};

// One client window's worth of screens: the title screen at the bottom, and the mod screens on top of it.
struct Harness {
    Harness() {
        stack.push_back(std::make_unique<TitleishScreen>(navigator));
        stack.back()->resize(427, 240);
    }

    // A stand-in for the game's root screen (the client never pops it).
    class TitleishScreen final : public Screen {
    public:
        explicit TitleishScreen(ScreenNavigator& navigator) : Screen(navigator) {}

    protected:
        void init() override { addButton("Title", {100, 100, 200, 20}, nullptr); }
    };

    bool pump() {  // what the client does between frames
        const bool changed = navigator.apply(stack);
        if (changed) stack.back()->resize(427, 240);
        screens.frame(stack.back().get());
        return changed;
    }
    [[nodiscard]] Screen* top() { return stack.back().get(); }

    TestNavigator navigator;
    std::vector<std::unique_ptr<Screen>> stack;
    ModScreens screens{navigator};
};

ModWidget widgetOf(ModWidget::Kind kind, Rect rect) {
    ModWidget widget;
    widget.kind = kind;
    widget.rect = rect;
    return widget;
}

// Opens a screen with the widgets a config screen is made of, each callback saying what it heard.
ModScreenDescription configScreen(int& buttons, int& toggles, double& sliders, std::string& text, int& cycles,
                                 bool& closed) {
    ModScreenDescription description;
    description.title = "Config";
    description.body = "A body of two lines.\nThe second line.";
    description.showDone = true;
    description.onClosed = [&closed] { closed = true; };

    ModWidget button = widgetOf(ModWidget::Kind::Button, {10, 60, 150, 20});
    button.text = "Press";
    button.onClick = [&buttons] { ++buttons; };
    description.widgets.push_back(button);

    ModWidget toggle = widgetOf(ModWidget::Kind::Toggle, {170, 60, 150, 20});
    toggle.text = "Option";
    toggle.checked = false;
    toggle.onToggle = [&toggles](bool on) { toggles += on ? 1 : -1; };
    description.widgets.push_back(toggle);

    ModWidget slider = widgetOf(ModWidget::Kind::Slider, {10, 90, 150, 20});
    slider.text = "Volume";
    slider.min = 0.0;
    slider.max = 10.0;
    slider.step = 1.0;
    slider.value = 5.0;
    slider.onSlide = [&sliders](double value) { sliders = value; };
    description.widgets.push_back(slider);

    ModWidget field = widgetOf(ModWidget::Kind::TextField, {10, 120, 200, 20});
    field.text = "";
    field.hint = "Name";
    field.maxLength = 8;
    field.onText = [&text](const std::string& value) { text = value; };
    description.widgets.push_back(field);

    ModWidget cycle = widgetOf(ModWidget::Kind::Cycle, {170, 90, 150, 20});
    cycle.text = "Mode";
    cycle.values = {"Off", "Fast", "Fancy"};
    cycle.selected = 0;
    cycle.onCycle = [&cycles](int index) { cycles = index; };
    description.widgets.push_back(cycle);

    return description;
}

void testModScreenWidgets() {
    Harness h;
    int buttons = 0;
    int toggles = 0;
    double sliders = -1.0;
    std::string text = "(nothing)";
    int cycles = -1;
    bool closed = false;
    CHECK(h.screens.open("example:config", configScreen(buttons, toggles, sliders, text, cycles, closed)));
    CHECK(h.pump());
    CHECK(h.stack.size() == 2);
    CHECK(h.screens.isOpen("example:config") && h.screens.openModId() == "example:config");
    CHECK(h.top()->keepsWorldTicking() == false);   // a mod's screen pauses a singleplayer world, as a menu does
    CHECK(h.top()->shouldCloseOnEsc());             // and Escape closes it

    // The button.
    CHECK(h.top()->mouseClicked(20.0, 65.0, 0));
    CHECK(buttons == 1);
    CHECK(h.navigator.clicks == 1);                 // a press plays the game's UI click
    CHECK(!h.top()->mouseClicked(400.0, 5.0, 0));   // nothing there: the click is not taken
    CHECK(buttons == 1);

    // The toggle: clicking it steps ON, and the mod hears the new state.
    CHECK(h.top()->mouseClicked(180.0, 65.0, 0));
    CHECK(toggles == 1);

    // The slider: a click at the right end of its track is its top value, and the mod hears it.
    CHECK(h.top()->mouseClicked(10.0 + 4.0 + 142.0, 95.0, 0));
    CHECK(sliders == 10.0);
    h.top()->mouseReleased(0.0, 0.0, 0);

    // The cycle: a click steps to the next value.
    CHECK(h.top()->mouseClicked(180.0, 95.0, 0));
    CHECK(cycles == 1);
    h.navigator.shift = true;                        // shift+click goes back
    CHECK(h.top()->mouseClicked(180.0, 95.0, 0));
    CHECK(cycles == 0);

    // The text field: a click focuses it, and the keys go to it - typing is the whole contents.
    CHECK(h.top()->mouseClicked(20.0, 125.0, 0));
    h.top()->charTyped('h');
    h.top()->charTyped('i');
    CHECK(text == "hi");
    h.top()->keyPressed(259, 0);                     // backspace
    CHECK(text == "h");
}

void testModScreenInputOrder() {
    Harness h;
    int buttons = 0;
    int toggles = 0;
    double sliders = 0.0;
    std::string text;
    int cycles = 0;
    bool closed = false;
    CHECK(h.screens.open("example:config", configScreen(buttons, toggles, sliders, text, cycles, closed)));
    h.pump();

    // A focused text field eats the keys it types, but Escape still closes the screen (the recent container fix: the
    // client closes on Escape before any screen hears it, and this screen answers the same if it does).
    CHECK(h.top()->mouseClicked(20.0, 125.0, 0));
    h.top()->charTyped('a');
    CHECK(text == "a");
    CHECK(h.top()->keyPressed(256, 0));              // Escape
    CHECK(closed);
    CHECK(h.navigator.pops == 1);
    h.pump();
    CHECK(h.stack.size() == 1);                      // back to the title screen
    CHECK(!h.screens.isOpen("example:config"));
    h.screens.frame(h.top());
    CHECK(h.screens.openCount() == 0);               // (the manager forgets a screen that has left the stack)
}

void testModScreenLifetime() {
    Harness h;
    const std::shared_ptr<ModLifetime> owner = h.screens.lifetime("example:dying");
    int presses = 0;
    bool closed = false;
    ModScreenDescription description;
    description.title = "Dying";
    description.onClosed = [&closed] { closed = true; };
    ModWidget button = widgetOf(ModWidget::Kind::Button, {10, 60, 150, 20});
    button.onClick = [&presses] { ++presses; };
    description.widgets.push_back(button);
    CHECK(h.screens.open("example:dying", std::move(description)));
    h.pump();
    CHECK(h.top()->mouseClicked(20.0, 65.0, 0) && presses == 1);

    // The mod is unloaded: its lifetime ends, its screen is closed and its callback is dropped, not called.
    owner->expire();
    h.screens.frame(h.top());
    CHECK(!h.screens.isOpen("example:dying"));
    CHECK(!closed);                                  // a callback of a mod that is gone is dropped, not run
    CHECK(!h.top()->mouseClicked(20.0, 65.0, 0));    // a dead screen takes no input
    CHECK(presses == 1);                             // and runs nothing of the mod's
    h.pump();
    CHECK(h.stack.size() == 1);                      // it left the stack
    CHECK(!h.screens.open("example:dying", ModScreenDescription{}));  // and it cannot open another
}

void testModScreenCovered() {
    Harness h;
    int presses = 0;
    bool closed = false;
    ModScreenDescription description;
    description.title = "Covered";
    description.onClosed = [&closed] { closed = true; };
    ModWidget button = widgetOf(ModWidget::Kind::Button, {10, 60, 150, 20});
    button.onClick = [&presses] { ++presses; };
    description.widgets.push_back(button);
    CHECK(h.screens.open("example:covered", std::move(description)));
    h.pump();

    // Another screen is opened over it (the game replaces a screen, it does not stack menus): it closes itself when it is
    // next the screen on top, and nothing of it runs meanwhile.
    h.stack.push_back(std::make_unique<Harness::TitleishScreen>(h.navigator));
    h.stack.back()->resize(427, 240);
    h.screens.frame(h.stack.back().get());
    CHECK(closed);
    CHECK(!h.top()->mouseClicked(20.0, 65.0, 0));    // the other screen at those coordinates: nothing of the mod's
    CHECK(presses == 0);
    h.stack.pop_back();                              // back to the mod's screen: it leaves rather than come back
    CHECK(h.stack.back()->keyPressed(65, 0) == false);  // (the first thing it hears: it is dead, and asks to leave)
    h.pump();
    CHECK(h.stack.size() == 1);
}

void testModScreenReopenAndReplace() {
    Harness h;
    int first = 0;
    int second = 0;
    ModScreenDescription one;
    one.title = "One";
    ModWidget a = widgetOf(ModWidget::Kind::Button, {10, 60, 150, 20});
    a.onClick = [&first] { ++first; };
    one.widgets.push_back(a);
    CHECK(h.screens.open("example:reopen", std::move(one)));
    h.pump();
    CHECK(h.top()->mouseClicked(20.0, 65.0, 0) && first == 1);

    // Opening it again replaces what it shows: the same window, one entry in the stack.
    ModScreenDescription two;
    two.title = "Two";
    ModWidget b = widgetOf(ModWidget::Kind::Button, {10, 60, 150, 20});
    b.onClick = [&second] { ++second; };
    two.widgets.push_back(b);
    CHECK(h.screens.open("example:reopen", std::move(two)));
    CHECK(h.stack.size() == 2 && h.screens.openCount() == 1);
    CHECK(h.top()->mouseClicked(20.0, 65.0, 0));
    CHECK(second == 1 && first == 1);

    // Closing it and opening it again puts it back on the stack.
    h.screens.close("example:reopen");
    CHECK(!h.screens.isOpen("example:reopen"));
    h.top()->keyPressed(256, 0);  // (the screen is on top: it leaves when it is asked to answer keys - or on its next frame)
    h.pump();
    CHECK(h.stack.size() == 1);
    h.screens.frame(h.top());

    ModScreenDescription three;
    three.title = "Three";
    CHECK(h.screens.open("example:reopen", std::move(three)));
    h.pump();
    CHECK(h.stack.size() == 2 && h.screens.openCount() == 1);
}

void testModScreenLists() {
    Harness h;
    int rowPresses = 0;
    ModScreenDescription description;
    description.title = "Rows";
    ModWidget list = widgetOf(ModWidget::Kind::List, {10, 60, 300, 80});
    list.rowHeight = 25;
    std::vector<ModWidget> row;
    ModWidget label = widgetOf(ModWidget::Kind::Label, {4, 8, 100, 9});
    label.text = "Row";
    row.push_back(label);
    ModWidget button = widgetOf(ModWidget::Kind::Button, {120, 2, 150, 20});
    button.text = "Go";
    button.onClick = [&rowPresses] { ++rowPresses; };
    row.push_back(button);
    list.rows.push_back(std::move(row));
    description.widgets.push_back(std::move(list));
    CHECK(h.screens.open("example:rows", std::move(description)));
    h.pump();
    // The first row starts 2px inside the list: its button is at (10 + 120 + 2, 60 + 2 + 2) and 20 tall.
    CHECK(h.top()->mouseClicked(135.0, 68.0, 0));
    CHECK(rowPresses == 1);
    CHECK(!h.top()->mouseClicked(135.0, 300.0, 0));  // outside the list: nothing
}

void testModScreenDemo() {
    // The test aid builds its showcase only when the environment asks for it, and never a second time.
    if (std::getenv("FALCON_TEST_MOD_SCREEN") == nullptr) {
        Harness h;
        CHECK(!h.screens.testScreenIfRequested(427, 240, false));
        CHECK(!h.screens.testScreenIfRequested(427, 240, true));
        CHECK(h.stack.size() == 1 && h.screens.openCount() == 0);
    }
}

}  // namespace

int main() {
    testModScreenWidgets();
    testModScreenInputOrder();
    testModScreenLifetime();
    testModScreenCovered();
    testModScreenReopenAndReplace();
    testModScreenLists();
    testModScreenDemo();
    if (g_failures == 0) std::printf("mod screens: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
