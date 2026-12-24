#pragma once

#include "falcon/game/chat.hpp"
#include "falcon/game/command_tree.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// The chat: a box across the bottom that sends what is typed (CommandSuggestions: a text starting with "/" is a command, which is coloured as it is typed,
// completed with Tab, and offered suggestions above the box), over the log of messages, whose coloured pieces can be clicked and hovered.
class ChatScreen : public Screen {
public:
    // `initial` is what the box starts with: empty for the Chat key, "/" for the Command key.
    ChatScreen(ScreenNavigator& navigator, ScreenServices& services, std::string initial);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override;
    bool mouseScrolled(double x, double y, double dy) override;

    // The world keeps running behind the chat, and the player cannot steer (the chat is not InGameScreen).
    [[nodiscard]] bool keepsWorldTicking() const override { return true; }
    // Escape puts a shown suggestion list away before it closes the chat, as in the game (which is why it is held back here
    // while the list is open).
    [[nodiscard]] bool shouldCloseOnEsc() const override { return suggestions_.list.empty() || hidden_; }
    // Typing must reach the box, so the hide-GUI key is held back (F11 and F2 still work in chat, as in the game).
    [[nodiscard]] bool wantsAllKeys() const override { return true; }
    void onClose() override;

protected:
    void init() override {}

private:
    void send();
    void setFromHistory(int delta);
    // Works out the suggestions, the usage and the error for the command being typed (after every change of the text or the caret).
    void refreshCommand();
    void applySuggestion();
    void cycleSuggestion(int delta);
    // Does what a clicked piece of the log asks for (a link, a command, the clipboard), as the game's handleComponentClicked does.
    void runClick(const ChatClick& click);
    [[nodiscard]] std::string coloredInput() const;
    [[nodiscard]] std::string coloredSuggestion(std::string_view chosen, const CommandNode* node) const;
    [[nodiscard]] std::size_t suggestionStartChars() const;
    [[nodiscard]] std::size_t suggestionEndChars() const;

    ScreenServices& services_;
    std::u32string input_;
    std::size_t cursor_ = 0;
    std::size_t highlight_ = 0;  // the other end of what is selected (the caret again: nothing)
    int historyPos_ = -1;   // -1: the live edit; else an index from the end of the sent history
    std::string draft_;     // the live edit, kept while browsing history
    bool sent_ = false;     // a line went out: closing the screen must not keep it as a draft

    // The command being typed.
    CommandSuggestions suggestions_;
    std::vector<std::string> usage_;
    std::string commandError_;
    std::vector<std::string> playerNames_;  // what a line of chat completes a word from
    int suggestionBase_ = 1;  // where the completed word starts in what is typed: after the "/" of a command, at the start of chat text
    // Command-tree ranges are UTF-8 byte offsets, the network packet uses Java UTF-16 offsets, and chat-name
    // completion uses the editor's UTF-32 code-point offsets. Keep the units with the range so Tab replaces
    // exactly the range supplied by the completer rather than assuming it ends at the caret.
    enum class SuggestionUnits { CodePoints, Utf8Bytes, Utf16CodeUnits };
    SuggestionUnits suggestionUnits_ = SuggestionUnits::CodePoints;
    std::size_t suggestionLength_ = 0;
    std::string requestedCommand_;
    int selected_ = 0;
    int firstShown_ = 0;
    bool hidden_ = false;  // Esc closed the list until the text changes

    const Font* font_ = nullptr;  // the GUI font of the last frame, which the log's hit tests measure with
};

}  // namespace falcon
