#pragma once

#include "falcon/ui/metrics.hpp"
#include "falcon/ui/rect.hpp"
#include "falcon/ui/screen.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// The screens a mod may open, in the game's own style: a window with a title, a body and widgets made of the
// widgets every Falcon screen is made of (Button, CycleButton, SliderWidget, EditBox, ScrollList), laid out and
// driven through the same ScreenNavigator as the game's screens, so Escape, the mouse capture, the world running
// or pausing underneath and the GUI scale behave exactly as they do for the game's own menus.
//
// A mod never touches a Falcon object here: it leaves a description (ModScreenDescription) and the subsystem
// builds the screen. That is what keeps a screen from outliving its mod: the description holds the mod's callbacks
// and every one of them is wrapped in the mod's lifetime (ModLifetime) before it is ever called.

// ---- who a screen belongs to -------------------------------------------------------------------------------

// The lifetime of one mod, as the screen subsystem sees it. The client makes one per loaded mod (ModScreens::lifetime)
// and expires it when the mod is unloaded. A screen holds only a weak reference to it, so a screen that outlives its
// mod cannot reach it: it draws nothing, hears nothing, and every callback that would have gone back to the mod is
// dropped instead of being called.
class ModLifetime {
public:
    explicit ModLifetime(std::string modId) : modId_(std::move(modId)) {}
    ModLifetime(const ModLifetime&) = delete;
    ModLifetime& operator=(const ModLifetime&) = delete;

    [[nodiscard]] const std::string& modId() const { return modId_; }
    [[nodiscard]] bool alive() const { return alive_.load(std::memory_order_acquire); }
    // The mod is gone (unloaded, trapped, or the world its screen belonged to closed): everything of it stops now.
    // Idempotent, and safe to call from another thread.
    void expire() { alive_.store(false, std::memory_order_release); }

private:
    std::string modId_;
    std::atomic<bool> alive_{true};
};

// ---- what a widget is --------------------------------------------------------------------------------------

enum class ModTextAlign { Left, Center, Right };

// One widget of a mod's screen. One struct for every kind keeps the surface small: the fields a kind does not use
// are ignored. Positions and sizes are in GUI units, like every other screen's (a widget 20 high is a button's); a
// width or height left at zero takes the kind's own default size.
struct ModWidget {
    enum class Kind {
        Label,      // text; align, rgb, bold, underline, shadow
        Button,     // text on a button; onClick
        Toggle,     // an On/Off button (the game's OptionInstance<Boolean>); text is the caption, checked its state; onToggle
        Slider,     // min..max, labelled "<text>: <value>"; value, step, valueLabel; onSlide gets the value
        TextField,  // a single-line text box; text is its contents, hint the grey line while it is empty; maxLength; onText
        Cycle,      // an enum setting (the game's Option button); values, selected, text is the caption; onCycle gets the index
        List,       // a scrolling list of rows; rows, rowHeight; each row's widgets are placed relative to the row
    };

    Kind kind = Kind::Label;
    Rect rect;
    bool enabled = true;  // a disabled widget is drawn the game's disabled way and ignores the mouse
    bool visible = true;
    std::string tooltip;  // shown beside the cursor while the widget is hovered (the same box an item's tooltip uses)

    // Label / Button / Toggle / Cycle (the caption): the text. TextField: what it starts with.
    std::string text;
    std::string hint;                // TextField: the grey hint shown while it is empty and unfocused
    ModTextAlign align = ModTextAlign::Left;  // Label
    std::uint32_t rgb = 0xFFFFFFu;   // Label: 0xRRGGBB
    bool bold = false, underline = false, shadow = true;  // Label

    bool checked = false;                                    // Toggle; false is "OFF"
    double min = 0.0, max = 1.0, value = 0.0;                // Slider; the value is clamped to min..max
    double step = 0.0;                                       // Slider: 0 continuous, 1 whole numbers, 0.1 tenths
    std::function<std::string(double)> valueLabel;           // Slider: how a value reads (default: 12, or 0.25)
    std::size_t maxLength = 32;                              // TextField (0: the game's 32)
    std::vector<std::string> values;                         // Cycle
    int selected = 0;                                        // Cycle

    int rowHeight = metrics::kRowHeight;  // List (<= 0: metrics::kRowHeight)
    // List: one inner vector per row, each holding that row's widgets. A row's widgets are placed relative to the
    // row's top-left corner, so a row is the same on every screen size. A row holds labels, buttons, toggles, sliders
    // and cycle buttons; a text field belongs on the screen itself, since a row never takes the keyboard (the game's own
    // list rows do not either), and a row is never itself a list.
    std::vector<std::vector<ModWidget>> rows;

    // The mod's callbacks. Only the one its kind uses is ever called, and only while the mod is alive.
    std::function<void()> onClick;                        // Button
    std::function<void(bool)> onToggle;                   // Toggle (the new state)
    std::function<void(double)> onSlide;                  // Slider (the value, in min..max, snapped to step)
    std::function<void(const std::string&)> onText;       // TextField (the whole new contents)
    std::function<void(int)> onCycle;                     // Cycle (the new index)
};

// ---- what a screen is --------------------------------------------------------------------------------------

// A mod's screen: a title, a body of text under it, an optional Done button, and the widgets.
struct ModScreenDescription {
    std::string title;
    std::string body;  // word-wrapped under the title ('\n' starts a new paragraph); empty for none
    std::uint32_t titleRgb = 0xFFFFFFu;
    std::uint32_t bodyRgb = 0xFFAAAAAAu;  // (the game's grey, as its screens say a reason)
    bool pausesGame = true;               // a singleplayer world stops while it is open, as every menu does
    bool showDone = true;                 // the game's 200 wide Done button in the footer, which closes the screen
    std::string doneText;                 // its label; empty is the game's "Done" (gui.done)
    // The screen left (Done, Escape, another screen opened over it, the world being left). Never called once the mod is
    // gone: an unloaded mod is not called at all, it is only dropped.
    std::function<void()> onClosed;

    std::vector<ModWidget> widgets;
};

// ---- the screen -------------------------------------------------------------------------------------------

// A mod's screen, as a real Screen: opened through the navigator, so it pauses or keeps the world, takes the mouse
// capture and is closed by Escape exactly like the game's own screens. ModScreens builds it; a screen shown to the
// ABI is never constructed by hand.
class ModScreenView final : public Screen {
public:
    // (Internal: what the screen and ModScreens share, so that the manager knows whether the screen it opened is
    // still in the stack without ever holding a pointer to a screen that has been destroyed.)
    struct Link {
        ModScreenView* view = nullptr;
        std::weak_ptr<ModLifetime> owner;
    };

    ModScreenView(ScreenNavigator& navigator, std::shared_ptr<ModLifetime> owner, ModScreenDescription description,
                  std::shared_ptr<Link> link);
    ~ModScreenView() override;

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    void mouseReleased(double x, double y, int button) override;
    void mouseDragged(double x, double y) override;
    bool mouseScrolled(double x, double y, double dy) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override;
    void onClose() override;

    [[nodiscard]] bool keepsWorldTicking() const override { return !description_.pausesGame; }

    // ---- the manager's side ----
    // New content in the same window (the mod opened its screen again while it was open): the widgets are rebuilt,
    // the position in the stack and the world behind it do not change.
    void replace(ModScreenDescription description);
    // The screen is to go (another screen opened over it, its mod is being unloaded, the world is closing): it stops
    // drawing and acting now, and leaves the stack when it is next the screen being drawn.
    void revoke();
    [[nodiscard]] bool revoked() const { return revoked_; }
    // The client has laid the screen out (it resizes the screen that has just gone on top): before that it may still be a
    // push the navigator has not applied, and is not closed for being "covered".
    [[nodiscard]] bool shown() const { return shown_; }
    [[nodiscard]] bool alive() const;

protected:
    void init() override;

private:
    [[nodiscard]] bool dead() const;
    void requestPop();  // queues the pop once
    void closeOnce();   // tells the mod once, and drops every callback of it
    [[nodiscard]] Rect box(const ModWidget& spec, int defaultWidth, int defaultHeight) const;
    // Builds the game widget a spec asks for (null for a kind that does not fit here, e.g. a list inside a row).
    [[nodiscard]] std::unique_ptr<Widget> makeWidget(const ModWidget& spec, bool insideRow);
    void realize(const ModWidget& spec);

    std::shared_ptr<ModLifetime> owner_;
    ModScreenDescription description_;
    std::shared_ptr<Link> link_;
    std::vector<std::string> bodyLines_;
    bool revoked_ = false;
    bool closed_ = false;
    bool popRequested_ = false;
    bool shown_ = false;
};

// ---- the manager ------------------------------------------------------------------------------------------

// Owns the mod screens that are open and enforces their lifetime: at most one screen per mod, re-openable, closed
// when another screen opens over it, and inert the moment its mod is gone. The ABI creates one of these (it needs
// nothing but the navigator) and calls it from the client, once a frame, with the screen that is on top.
class ModScreens {
public:
    explicit ModScreens(ScreenNavigator& navigator);
    ~ModScreens();
    ModScreens(const ModScreens&) = delete;
    ModScreens& operator=(const ModScreens&) = delete;

    // The lifetime of `modId`, made on first ask; the same object for every screen and callback of that mod.
    [[nodiscard]] std::shared_ptr<ModLifetime> lifetime(const std::string& modId);
    // The mod is being unloaded: its lifetime expires (no callback of it runs again) and its screen closes.
    void expire(const std::string& modId);
    void expireAll();

    // Opens the mod's screen, or replaces what the one it already has open shows. False when the mod is gone.
    // The description is a value: a mod that wants to change a widget just opens its screen again.
    bool open(const std::string& modId, ModScreenDescription description);
    void close(const std::string& modId);
    void closeAll();

    // Called once a frame, after the navigator has applied its changes, with the screen on top: a mod's screen that
    // another screen opened over is closed (the game replaces a screen, it does not stack menus), and one whose mod
    // is gone is taken out.
    void frame(Screen* top);

    [[nodiscard]] bool isOpen(const std::string& modId) const;
    // The id of the mod whose screen is open (empty when there is none).
    [[nodiscard]] std::string openModId() const;

    // A test aid, in the style of FALCON_TEST_ANIMALS: FALCON_TEST_MOD_SCREEN=1 opens a screen with every widget of
    // this API on it once, at start-up (a scripted capture of the title screen is enough), and "world" opens it once
    // a world is ready instead (so that it is drawn over the darkened world). `width` and `height` are the GUI size
    // the widgets are laid out for. Returns true the frame it opens.
    bool testScreenIfRequested(int width, int height, bool worldReady);

    // (Internal, for the tests: the number of screens this manager has open.)
    [[nodiscard]] std::size_t openCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace falcon
