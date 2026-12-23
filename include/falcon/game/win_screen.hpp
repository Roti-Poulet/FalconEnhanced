#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"

namespace falcon {

// The end credits (WinScreen): after the Ender Dragon dies and the player steps into the exit portal, the end
// poem scrolls up over black, then the credits from texts/credits.json and the short postcredits lines. A click
// or Space hurries the scroll along; once it has finished, a click takes the player back to the title screen.
class WinScreen : public Screen {
public:
    WinScreen(ScreenNavigator& navigator, ScreenServices& services) : Screen(navigator), services_(services) {}

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    bool keyPressed(int key, int mods) override;
    void onClose() override;

protected:
    void init() override;

private:
    struct Line {
        StyledText text;
        int height = Font::kLineHeight;
    };
    void buildLines(int wrapWidth);
    void appendText(const std::string& plain, std::vector<Line>& out, int wrapWidth) const;
    void appendCredits(std::vector<Line>& out, int wrapWidth) const;

    ScreenServices& services_;
    std::vector<Line> lines_;
    int totalHeight_ = 0;
    int creditsFrom_ = 0;  // the first line of the credits (the poem ends before it)
    double scroll_ = 0.0;
    double boost_ = 0.0;
    bool done_ = false;
};

}  // namespace falcon
