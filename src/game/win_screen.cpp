#include "falcon/game/win_screen.hpp"

#include "falcon/text/styled_text.hpp"
#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {

void drawSpans(GuiGraphics& graphics, const StyledText& text, float x, float y) {
    float cursor = x;
    for (const TextSpan& span : text) {
        if (span.text.empty()) continue;
        const std::uint32_t color = 0xFF000000u | (span.hasColor ? span.rgb : 0xFFFFFFu);
        graphics.text(span.text, cursor, y, color, true, span.underlined, span.bold);
        cursor += static_cast<float>(graphics.textWidth(span.text, span.bold));
    }
}

int styledWidth(const GuiGraphics& graphics, const StyledText& text) {
    int width = 0;
    for (const TextSpan& span : text) width += graphics.textWidth(span.text, span.bold);
    return width;
}

std::string replaceAll(std::string text, const std::string& from, const std::string& to) {
    if (from.empty()) return text;
    for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) text.replace(at, from.size(), to);
    return text;
}

}  // namespace

void WinScreen::init() {
    lines_.clear();
    creditsFrom_ = 0;
    totalHeight_ = 0;
    scroll_ = 0.0;
    boost_ = 0.0;
    done_ = false;
    // The poem keeps to a narrow column (the game wraps it at the width the screen has, less the margins), and the
    // credits fill the window; both are centred line by line.
    buildLines(std::max(120, width_ - 40));
    for (const Line& line : lines_) totalHeight_ += line.height;
}

void WinScreen::appendText(const std::string& plain, std::vector<Line>& out, int wrapWidth) const {
    std::size_t start = 0;
    while (start <= plain.size()) {
        const std::size_t end = plain.find('\n', start);
        std::string row = plain.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!row.empty() && row.back() == '\r') row.pop_back();
        if (row.empty()) {
            out.push_back({StyledText{}, Font::kLineHeight});
        } else {
            const StyledText styled = parseLegacyFormatting(row);
            const std::vector<StyledText> wrapped = wrapStyledText(font(), styled, wrapWidth, 32);
            if (wrapped.empty()) out.push_back({styled, Font::kLineHeight});
            for (const StyledText& part : wrapped) out.push_back({part, Font::kLineHeight});
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
}

void WinScreen::appendCredits(std::vector<Line>& out, int wrapWidth) const {
    if (!services_.assetText) return;
    const std::string raw = services_.assetText("minecraft:texts/credits.json");
    if (raw.empty()) return;
    const nlohmann::json doc = nlohmann::json::parse(raw, nullptr, false);
    if (!doc.is_array()) return;
    for (const auto& section : doc) {
        if (!section.is_object()) continue;
        const std::string name = section.value("section", std::string());
        if (!name.empty()) appendText("\n\u00a7e\u00a7l" + name + "\n", out, wrapWidth);
        if (!section.contains("disciplines") || !section["disciplines"].is_array()) continue;
        for (const auto& discipline : section["disciplines"]) {
            if (!discipline.is_object()) continue;
            const std::string title = discipline.value("discipline", std::string());
            if (!title.empty()) appendText("\u00a7b" + title, out, wrapWidth);
            if (!discipline.contains("titles") || !discipline["titles"].is_array()) continue;
            for (const auto& position : discipline["titles"]) {
                if (!position.is_object()) continue;
                const std::string role = position.value("title", std::string());
                std::string names;
                if (position.contains("names") && position["names"].is_array()) {
                    for (const auto& person : position["names"]) {
                        if (!person.is_string()) continue;
                        if (!names.empty()) names += ", ";
                        names += person.get<std::string>();
                    }
                }
                if (role.empty()) continue;
                appendText("\u00a77" + role + ": \u00a7f" + names, out, wrapWidth);
            }
        }
    }
}

void WinScreen::buildLines(int wrapWidth) {
    std::string poem;
    if (services_.assetText) poem = services_.assetText("minecraft:texts/end.txt");
    poem = replaceAll(poem, "PLAYERNAME", services_.playerName);
    // Every paragraph of the poem is separated by a blank line; the file already holds those.
    appendText(poem, lines_, wrapWidth);
    creditsFrom_ = static_cast<int>(lines_.size());
    appendCredits(lines_, wrapWidth);
    if (services_.assetText) appendText("\n" + services_.assetText("minecraft:texts/postcredits.txt"), lines_, wrapWidth);
    if (lines_.empty()) {  // (no texts: the screen still ends instead of hanging on nothing)
        appendText("Minecraft: Java Edition\nMojang Studios", lines_, wrapWidth);
    }
}

void WinScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    graphics.fill(0, 0, width_, height_, 0xFF000000u);
    const double seconds = static_cast<double>(time.deltaTicks) * 0.05;
    boost_ *= std::pow(0.94, std::max(0.0, seconds * 20.0));
    if (!done_) {
        // EndCredits: the poem scrolls at about 30 GUI pixels a second; the long credits list a little faster.
        const double poemEnd = static_cast<double>(creditsFrom_) * Font::kLineHeight;
        const double speed = scroll_ < poemEnd ? 30.0 : 150.0;
        scroll_ += speed * (1.0 + boost_ * 3.0) * std::max(0.0, seconds);
        if (scroll_ > static_cast<double>(height_) + static_cast<double>(totalHeight_)) {
            done_ = true;
            scroll_ = static_cast<double>(height_) + static_cast<double>(totalHeight_);
        }
    }
    double y = static_cast<double>(height_) - scroll_;
    for (const Line& line : lines_) {
        if (y + line.height >= 0.0 && y <= static_cast<double>(height_)) {
            if (!line.text.empty()) {
                const int textWidth = styledWidth(graphics, line.text);
                drawSpans(graphics, line.text, static_cast<float>(width_ / 2 - textWidth / 2), static_cast<float>(y));
            }
        }
        y += line.height;
    }
    if (done_) {
        const std::string label = text("gui.toTitle");
        const int labelWidth = graphics.textWidth(label);
        graphics.text(label, static_cast<float>(width_ / 2 - labelWidth / 2), static_cast<float>(height_ - 30), 0xFFFFFFFFu);
    }
    (void)mouseX;
    (void)mouseY;
}

bool WinScreen::mouseClicked(double x, double y, int button) {
    (void)x;
    (void)y;
    (void)button;
    if (done_) {
        onClose();
        return true;
    }
    boost_ = std::min(4.0, boost_ + 1.5);
    return true;
}

bool WinScreen::keyPressed(int key, int mods) {
    (void)mods;
    if (key == 32 || key == 257) {  // Space or Enter hurries the scroll; once it is done, leave to the title screen
        if (done_) {
            onClose();
            return true;
        }
        boost_ = std::min(4.0, boost_ + 1.5);
        return true;
    }
    return Screen::keyPressed(key, mods);
}

void WinScreen::onClose() {
    // WinScreen.onClose (the "Back to Title Screen" label): the credits close to the title screen, not back into the world.
    if (services_.quitWorld) services_.quitWorld();
    else navigator_.pop();
}

}  // namespace falcon
