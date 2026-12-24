#include "falcon/ui/text_edit.hpp"
#include "falcon/game/chat_screen.hpp"

#include "falcon/game/game_session.hpp"
#include "falcon/platform/clipboard.hpp"
#include "falcon/platform/dialog.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <cctype>

namespace falcon {
namespace {
constexpr int kEnter = 257, kKpEnter = 335, kEscape = 256, kTab = 258;
constexpr int kArrowDown = 264, kArrowUp = 265, kPageUp = 266, kPageDown = 267;
constexpr int kSuggestionLines = 10;      // the most the list shows at once (autoSuggestions' line limit)
constexpr int kRowHeight = 12;
constexpr std::uint32_t kListBackground = 0xD0000000u, kSelectedColor = 0xFFFFFF00u, kListColor = 0xFFAAAAAAu, kGhostColor = 0xFF808080u;
constexpr const char* kSection = "\xC2\xA7";

bool startsWithIgnoreCase(const std::string& text, const std::string& prefix) {
    if (text.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) return false;
    }
    return true;
}

std::size_t utf8OffsetToChars(std::string_view text, std::size_t offset) {
    offset = std::min(offset, text.size());
    std::size_t chars = 0, at = 0;
    while (at < offset) {
        const unsigned char c = static_cast<unsigned char>(text[at]);
        std::size_t width = 1;
        if ((c & 0x80u) == 0) width = 1;
        else if ((c & 0xE0u) == 0xC0u) width = 2;
        else if ((c & 0xF0u) == 0xE0u) width = 3;
        else if ((c & 0xF8u) == 0xF0u) width = 4;
        at = std::min(at + width, offset);
        ++chars;
    }
    return chars;
}

std::size_t utf16OffsetToChars(std::string_view text, std::size_t offset) {
    const std::vector<char32_t> decoded = decodeUtf8(text);
    std::size_t chars = 0, units = 0;
    for (const char32_t cp : decoded) {
        if (units >= offset) break;
        units += cp > 0xFFFFu ? 2u : 1u;
        ++chars;
    }
    return chars;
}
}  // namespace

ChatScreen::ChatScreen(ScreenNavigator& navigator, ScreenServices& services, std::string initial)
    : Screen(navigator), services_(services) {
    for (const char32_t cp : decodeUtf8(initial)) input_.push_back(cp);
    cursor_ = highlight_ = input_.size();
    draft_ = initial;
    // Tab completes a name in a line of chat: the one this client knows is its own (the server's players would come from the
    // tab list, which GameSession keeps to itself).
    playerNames_ = {services_.playerName};
    refreshCommand();
}

void ChatScreen::onClose() {
    if (services_.session != nullptr) {
        ChatComponent& chat = services_.session->chat();
        chat.resetScroll();
        // ChatScreen.removed: a line that was typed and not sent is kept for the next time the chat opens (and one that was sent,
        // or is nothing but spaces, leaves none); the Command key brings back only a command, the Chat key any line.
        const std::string text = encodeUtf8(input_);
        if (sent_) chat.discardDraft();
        else chat.saveAsDraft(text, !text.empty() && text[0] == '/');
    }
    navigator_.pop();
}

void ChatScreen::send() {
    std::string text = encodeUtf8(input_);
    // Trim trailing spaces, as the game does.
    while (!text.empty() && text.back() == ' ') text.pop_back();
    if (services_.session != nullptr && !text.empty()) {
        services_.session->chatInput(text);
        sent_ = true;
    }
    onClose();
}

void ChatScreen::setFromHistory(int delta) {
    if (services_.session == nullptr) return;
    const std::vector<std::string>& history = services_.session->chat().history();
    if (history.empty()) return;
    if (delta < 0) {  // older
        if (historyPos_ == -1) {
            draft_ = encodeUtf8(input_);
            historyPos_ = 0;
        } else {
            historyPos_ = std::min(historyPos_ + 1, static_cast<int>(history.size()) - 1);
        }
    } else {  // newer
        if (historyPos_ <= 0) {
            historyPos_ = -1;
            input_.clear();
            for (const char32_t cp : decodeUtf8(draft_)) input_.push_back(cp);
            cursor_ = highlight_ = input_.size();
            refreshCommand();
            return;
        }
        --historyPos_;
    }
    const std::string& entry = history[history.size() - 1 - static_cast<std::size_t>(historyPos_)];
    input_.clear();
    for (const char32_t cp : decodeUtf8(entry)) input_.push_back(cp);
    cursor_ = highlight_ = input_.size();
    refreshCommand();
}

// CommandSuggestions.updateCommandInfo: for a text that starts with "/", the suggestions at the caret, and when there are none the usage of what could come
// next (or the mistake, when what is typed cannot be a command). A line of chat text completes a word from the players' names instead.
void ChatScreen::refreshCommand() {
    suggestions_ = CommandSuggestions();
    suggestionLength_ = 0;
    suggestionUnits_ = SuggestionUnits::CodePoints;
    requestedCommand_.clear();
    usage_.clear();
    commandError_.clear();
    selected_ = 0;
    firstShown_ = 0;
    hidden_ = false;
    if (services_.session == nullptr || input_.empty()) return;
    if (input_[0] != U'/') {
        // Chat text: the game completes the word before the caret from the names of the players in the world. Only the name
        // this client knows is here: the others are the server's tab list, which the session does not hand out yet.
        std::size_t start = cursor_;
        while (start > 0 && input_[start - 1] != U' ') --start;
        const std::string prefix = encodeUtf8(input_.substr(start, cursor_ - start));
        std::vector<std::string> names;
        for (const std::string& name : playerNames_) {
            if (startsWithIgnoreCase(name, prefix)) names.push_back(name);
        }
        if (names.empty() || (names.size() == 1 && names[0] == prefix)) return;
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
        suggestions_.start = start;
        suggestionLength_ = cursor_ - start;
        suggestions_.list = std::move(names);
        suggestionBase_ = 0;
        return;
    }
    suggestionBase_ = 1;
    // The server knows what this client cannot (the players online, the entities a selector names): it is asked to complete the same text, and its answer
    // replaces what was worked out here when it comes (ClientboundCommandSuggestionsPacket, taken in render()).
    requestedCommand_ = encodeUtf8(input_.substr(1));
    services_.session->requestCommandSuggestions(requestedCommand_);
    const CommandTree* tree = services_.session->commandTree();
    if (tree == nullptr) return;
    const CommandContext context = services_.session->commandContext();
    const std::string before = encodeUtf8(input_.substr(1, cursor_ > 0 ? cursor_ - 1 : 0));
    suggestions_ = suggestCommands(*tree, context, before);
    suggestionUnits_ = SuggestionUnits::Utf8Bytes;
    suggestionLength_ = before.size() >= suggestions_.start ? before.size() - suggestions_.start : 0;
    if (!suggestions_.list.empty()) return;
    const CommandParse parse = parseCommand(*tree, context, before);
    if (!parse.complete && parse.end < before.size() && !parse.error.empty()) {
        commandError_ = parse.error.rfind("command.", 0) == 0 ? services_.language.get(parse.error) : parse.error;
        return;
    }
    usage_ = commandUsage(*tree, context, before);
    if (usage_.size() > static_cast<std::size_t>(kSuggestionLines)) usage_.resize(kSuggestionLines);
}

void ChatScreen::cycleSuggestion(int delta) {
    const int count = static_cast<int>(suggestions_.list.size());
    if (count == 0) return;
    selected_ = ((selected_ + delta) % count + count) % count;
    if (selected_ < firstShown_) firstShown_ = selected_;
    if (selected_ >= firstShown_ + kSuggestionLines) firstShown_ = selected_ - kSuggestionLines + 1;
    if (delta > 0 && selected_ == 0) firstShown_ = 0;
    if (delta < 0 && selected_ == count - 1) firstShown_ = std::max(0, count - kSuggestionLines);
}

std::size_t ChatScreen::suggestionStartChars() const {
    if (suggestionUnits_ == SuggestionUnits::CodePoints) {
        return std::min(static_cast<std::size_t>(suggestionBase_) + suggestions_.start, input_.size());
    }
    const std::size_t base = std::min(static_cast<std::size_t>(suggestionBase_), input_.size());
    const std::string command = encodeUtf8(input_.substr(base));
    const std::size_t chars = suggestionUnits_ == SuggestionUnits::Utf16CodeUnits ? utf16OffsetToChars(command, suggestions_.start)
                                                                                   : utf8OffsetToChars(command, suggestions_.start);
    return std::min(base + chars, input_.size());
}

std::size_t ChatScreen::suggestionEndChars() const {
    if (suggestionUnits_ == SuggestionUnits::CodePoints) {
        return std::min(static_cast<std::size_t>(suggestionBase_) + suggestions_.start + suggestionLength_, input_.size());
    }
    const std::size_t base = std::min(static_cast<std::size_t>(suggestionBase_), input_.size());
    const std::string command = encodeUtf8(input_.substr(base));
    const std::size_t endOffset = suggestions_.start + suggestionLength_;
    const std::size_t chars = suggestionUnits_ == SuggestionUnits::Utf16CodeUnits ? utf16OffsetToChars(command, endOffset)
                                                                                   : utf8OffsetToChars(command, endOffset);
    return std::min(base + chars, input_.size());
}

// SuggestionsList.useSuggestion: the word being typed becomes the chosen suggestion.
void ChatScreen::applySuggestion() {
    if (suggestions_.list.empty() || hidden_) return;
    const std::string& chosen = suggestions_.list[static_cast<std::size_t>(selected_)];
    const std::size_t from = suggestionStartChars();
    const std::size_t to = std::max(from, suggestionEndChars());
    input_.erase(from, to - from);
    const std::vector<char32_t> decoded = decodeUtf8(chosen);
    const std::u32string text(decoded.begin(), decoded.end());
    input_.insert(from, text);
    cursor_ = highlight_ = from + text.size();
    historyPos_ = -1;
    refreshCommand();
}

bool ChatScreen::keyPressed(int key, int mods) {
    if (services_.session == nullptr) return true;
    {  // the keys that edit the line (Ctrl+A / C / X / V, Backspace, Delete, the arrows, Home, End) are the game's EditBox
        TextSelection selection{cursor_, highlight_};
        bool textChanged = false;
        if (editKey(input_, selection, ChatComponent::kMaxMessageLength, key, mods, textChanged)) {
            cursor_ = selection.cursor;
            highlight_ = selection.highlight;
            if (textChanged) historyPos_ = -1;
            refreshCommand();
            return true;
        }
    }
    const bool listShown = !suggestions_.list.empty() && !hidden_;
    switch (key) {
        case kEnter:
        case kKpEnter:
            send();
            return true;
        case kTab:
            if (listShown) {
                const bool shift = (mods & 1) != 0;
                if (shift) cycleSuggestion(-1);
                applySuggestion();
            }
            return true;
        case kEscape:
            if (listShown) {  // the first Escape only puts the list away
                hidden_ = true;
            }
            return true;
        case kArrowUp:
            if (listShown) cycleSuggestion(-1);
            else setFromHistory(-1);
            return true;
        case kArrowDown:
            if (listShown) cycleSuggestion(1);
            else setFromHistory(1);
            return true;
        case kPageUp:
            services_.session->chat().scroll(ChatComponent::heightFocused(services_.options) / ChatComponent::kLineHeight - 1, services_.options);
            return true;
        case kPageDown:
            services_.session->chat().scroll(-(ChatComponent::heightFocused(services_.options) / ChatComponent::kLineHeight - 1), services_.options);
            return true;
        default:
            return true;  // swallow everything else so the world does not receive it
    }
}

void ChatScreen::charTyped(unsigned int codePoint) {
    if (!isAllowedTextChar(static_cast<char32_t>(codePoint)) || (input_.size() >= ChatComponent::kMaxMessageLength && cursor_ == highlight_)) return;
    TextSelection selection{cursor_, highlight_};
    insertText(input_, selection, ChatComponent::kMaxMessageLength, std::u32string(1, static_cast<char32_t>(codePoint)));
    cursor_ = selection.cursor;
    highlight_ = selection.highlight;
    historyPos_ = -1;
    refreshCommand();
}

bool ChatScreen::mouseScrolled(double /*x*/, double /*y*/, double dy) {
    if (!suggestions_.list.empty() && !hidden_) {  // over the list the wheel moves the choice
        cycleSuggestion(dy > 0 ? -1 : 1);
        return true;
    }
    if (services_.session != nullptr) services_.session->chat().scroll(static_cast<int>(dy > 0 ? 1 : -1) * (dy == 0 ? 0 : std::max(1, static_cast<int>(std::abs(dy)))), services_.options);
    return true;
}

// CommandSuggestions.formatChat: the arguments of a command take turns in aqua, yellow, green, light purple and gold; what could not be understood is red.
std::string ChatScreen::coloredInput() const {
    const std::string all = encodeUtf8(input_);
    if (services_.session == nullptr || input_.empty() || input_[0] != U'/') return all;
    const CommandTree* tree = services_.session->commandTree();
    if (tree == nullptr) return all;
    const std::string text = all.substr(1);
    const CommandParse parse = parseCommand(*tree, services_.session->commandContext(), text);
    static const char kColors[] = {'b', 'e', 'a', 'd', '6'};
    std::string out = "/";
    std::size_t at = 0;
    int argument = 0;
    for (const CommandPart& part : parse.parts) {
        if (part.start > at) out += text.substr(at, part.start - at);
        const std::string word = text.substr(part.start, part.end - part.start);
        if (part.node->isArgument()) out += std::string(kSection) + kColors[argument++ % 5] + word + kSection + "r";
        else out += word;
        at = part.end;
    }
    if (at < text.size()) {
        const std::size_t keep = parse.complete ? text.size() : std::min(std::max(parse.end, at), text.size());
        if (keep > at) out += text.substr(at, keep - at);
        if (keep < text.size()) out += std::string(kSection) + "c" + text.substr(keep);
    }
    return out;
}

std::string ChatScreen::coloredSuggestion(std::string_view chosen, const CommandNode* node) const {
    if (services_.session == nullptr || input_.empty() || input_[0] != U'/' || chosen.empty() || node == nullptr || !node->isArgument()) return std::string(chosen);
    const CommandTree* tree = services_.session->commandTree();
    if (tree == nullptr) return std::string(chosen);
    const CommandContext context = services_.session->commandContext();
    const std::string text = encodeUtf8(input_).substr(1);
    const CommandParse parse = parseCommand(*tree, context, text);
    const std::size_t fromChars = suggestionStartChars();
    const std::size_t encodedFrom = encodeUtf8(input_.substr(0, fromChars)).size();
    const std::size_t fromBytes = encodedFrom > 0 ? encodedFrom - 1 : 0;  // parseCommand sees text without '/'
    // How many argument nodes come before the one being completed: for an argument already being typed that is the arguments before
    // it, and for the word that starts after a space it is every argument parsed so far.
    int index = 0;
    for (const CommandPart& part : parse.parts) {
        if (!part.node->isArgument() || part.start >= fromBytes) continue;
        if (fromBytes <= part.end) break;  // the caret is still in this argument
        ++index;
    }
    static const char kColors[] = {'b', 'e', 'a', 'd', '6'};
    return std::string(kSection) + kColors[index % 5] + std::string(chosen) + kSection + "r";
}

void ChatScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    font_ = &g.font();
    // The server's answer to the last command_suggestion (it is on its way for a couple of frames): the game replaces the list it worked out with what the
    // server knows, which is how the players online and the entities a selector names complete.
    if (services_.session != nullptr && !input_.empty() && input_[0] == U'/') {
        int start = 0, length = 0;
        std::vector<std::string> list;
        if (services_.session->takeCommandSuggestions(start, length, list)) {
            // The packet's range is relative to the command text without '/', and uses Java's UTF-16
            // indices. Discard an answer that no longer describes the line that was requested; this also
            // prevents a slow server response from replacing text after a local edit.
            const std::string current = encodeUtf8(input_.substr(1));
            if (current == requestedCommand_) {
                suggestions_.start = static_cast<std::size_t>(std::max(0, start));
                suggestionLength_ = static_cast<std::size_t>(std::max(0, length));
                suggestionUnits_ = SuggestionUnits::Utf16CodeUnits;
                suggestions_.list = std::move(list);
                suggestions_.nodes.clear();  // a server's answer does not say which node a word belongs to
                suggestionBase_ = 1;
                selected_ = 0;
                firstShown_ = 0;
                usage_.clear();
                commandError_.clear();
            }
        }
    }
    if (services_.session != nullptr) {
        services_.session->renderHud(g, width_, height_, /*chatFocused=*/true);
        // A piece of the log that a server made clickable: the pointing hand over it, and its show_text tooltip, drawn in the
        // game's own tooltip box at the end of the frame.
        const ChatComponent& chat = services_.session->chat();
        if (font_ != nullptr) {
            const TextMeasure measure = [this](std::string_view text, bool bold) { return font_->width(text, bold); };
            const StyledText hover = chat.hoverAt(mouseX, mouseY, height_, services_.options, measure);
            if (!hover.empty()) {
                std::vector<TooltipLine> lines;
                for (const StyledText& wrapped : wrapStyledText(*font_, hover, 170, 8)) lines.push_back(TooltipLine{"", kWhite, wrapped});
                if (!lines.empty()) g.setItemTooltip(std::move(lines), mouseX, mouseY);
            }
            if (chat.clickAt(mouseX, mouseY, height_, services_.options, measure).any()) g.requestCursor(CursorType::PointingHand);
        }
    }

    // The input box across the bottom, with the typed text and a blinking caret.
    const int boxTop = height_ - 14;
    g.fill(2, boxTop, width_ - 2, height_ - 2, 0x80000000u);
    const std::string before = encodeUtf8(input_.substr(0, cursor_));
    const float textY = static_cast<float>(height_ - 12);
    {  // (the colour runs of a command: arguments in turn, what is not understood in red)
        float x = 4.0f;
        for (const TextSpan& span : parseLegacyFormatting(coloredInput())) {
            g.text(span.text, x, textY, 0xFF000000u | (span.hasColor ? span.rgb : 0xE0E0E0u), true, span.underlined, span.bold);
            x += static_cast<float>(g.textWidth(span.text, span.bold));
        }
    }
    if (cursor_ != highlight_) {  // what is selected: a light bar with the text in blue on it
        const std::size_t from = std::min(cursor_, highlight_), to = std::max(cursor_, highlight_);
        const int left = 4 + g.textWidth(encodeUtf8(input_.substr(0, from))), right = 4 + g.textWidth(encodeUtf8(input_.substr(0, to)));
        g.fill(left, static_cast<int>(textY) - 1, right, static_cast<int>(textY) + Font::kLineHeight, 0xFFFFFFFFu);
        g.text(encodeUtf8(input_.substr(from, to - from)), static_cast<float>(left), textY, 0xFF1F1FFFu, false);
    }
    const int caretX = 4 + g.textWidth(before);
    // The first suggestion's rest, as grey text after the caret (only when what is typed so far is a start of it).
    const bool listShown = !suggestions_.list.empty() && !hidden_;
    const std::size_t typedFrom = suggestionStartChars();
    if (listShown && cursor_ == input_.size()) {
        const std::string typed = encodeUtf8(input_.substr(typedFrom));
        const std::string& chosen = suggestions_.list[static_cast<std::size_t>(selected_)];
        if (chosen.size() > typed.size() && chosen.compare(0, typed.size(), typed) == 0) g.text(chosen.substr(typed.size()), static_cast<float>(caretX), textY, kGhostColor);
    }
    const bool caretOn = (static_cast<long long>(time.millis / 400.0) % 2) == 0;
    if (caretOn) {
        if (cursor_ < input_.size()) {
            g.fill(caretX, static_cast<int>(textY) - 1, caretX + 1, static_cast<int>(textY) + Font::kLineHeight, 0xFFE0E0E0u);
        } else {
            g.text("_", static_cast<float>(caretX), textY, 0xFFE0E0E0u);
        }
    }

    // Above the box: the list of suggestions, or what could come next, or the mistake.
    const int listX = std::max(0, 4 + g.textWidth(encodeUtf8(input_.substr(0, typedFrom))));
    if (listShown) {
        const int count = std::min(static_cast<int>(suggestions_.list.size()), kSuggestionLines);
        int widest = 0;
        for (const std::string& s : suggestions_.list) widest = std::max(widest, g.textWidth(s));
        const int x = std::clamp(listX, 0, std::max(0, width_ - widest - 1));
        const int bottom = height_ - 15, top = bottom - count * kRowHeight;
        g.fill(x - 1, top, x + widest + 1, bottom, kListBackground);
        for (int i = 0; i < count; ++i) {
            const int index = firstShown_ + i;
            if (index >= static_cast<int>(suggestions_.list.size())) break;
            const std::uint32_t fallback = index == selected_ ? kSelectedColor : kListColor;
            float sx = static_cast<float>(x);
            const std::size_t row = static_cast<std::size_t>(index);
            const CommandNode* node = row < suggestions_.nodes.size() ? suggestions_.nodes[row] : nullptr;
            for (const TextSpan& span : parseLegacyFormatting(coloredSuggestion(suggestions_.list[row], node))) {
                g.text(span.text, sx, static_cast<float>(top + i * kRowHeight + 2), span.hasColor ? (0xFF000000u | span.rgb) : fallback, true, span.underlined, span.bold);
                sx += static_cast<float>(g.textWidth(span.text, span.bold));
            }
        }
    } else if (!commandError_.empty() || !usage_.empty()) {
        std::vector<std::pair<std::string, std::uint32_t>> lines;
        if (!commandError_.empty()) lines.push_back({commandError_, 0xFFFF5555u});
        for (const std::string& u : usage_) lines.push_back({u, kListColor});
        int widest = 0;
        for (const auto& line : lines) widest = std::max(widest, g.textWidth(line.first));
        const int x = std::clamp(listX, 0, std::max(0, width_ - widest - 1));
        const int bottom = height_ - 15, top = bottom - static_cast<int>(lines.size()) * kRowHeight;
        g.fill(x - 1, top, x + widest + 1, bottom, kListBackground);
        for (std::size_t i = 0; i < lines.size(); ++i) g.text(lines[i].first, static_cast<float>(x), static_cast<float>(top + static_cast<int>(i) * kRowHeight + 2), lines[i].second);
    }
    g.renderTooltip();  // a hovered piece of the log asked for one (the screens that draw their own widgets do it in Screen::render)
}

// A click in the log: the piece of text under the mouse says what to do with it (ContainerEventHandler / Style.clickEvent).
bool ChatScreen::mouseClicked(double x, double y, int button) {
    if (button != 0 || services_.session == nullptr) return Screen::mouseClicked(x, y, button);
    const Font& guiFont = font_ != nullptr ? *font_ : font();
    const TextMeasure measure = [&guiFont](std::string_view text, bool bold) { return guiFont.width(text, bold); };
    const ChatClick click = services_.session->chat().clickAt(static_cast<int>(x), static_cast<int>(y), height_, services_.options, measure);
    if (!click.any()) return Screen::mouseClicked(x, y, button);
    runClick(click);
    return true;
}

void ChatScreen::runClick(const ChatClick& click) {
    switch (click.action) {
        case ChatClickAction::OpenUrl:
            // (the Chat Links option: with it off a link is not followed at all; the game's "are you sure" box is not shown here)
            if (services_.options.chatLinks) openWebAddress(click.value);
            return;
        case ChatClickAction::RunCommand: {  // typed into the chat and sent, as the game runs what a run_command event says
            std::string command = click.value;
            if (command.empty() || command[0] != '/') command.insert(command.begin(), '/');
            input_.clear();
            for (const char32_t cp : decodeUtf8(command)) input_.push_back(cp);
            cursor_ = highlight_ = input_.size();
            send();
            return;
        }
        case ChatClickAction::SuggestCommand: {  // put in the chat box, not sent
            std::string command = click.value;
            if (command.empty() || command[0] != '/') command.insert(command.begin(), '/');
            input_.clear();
            for (const char32_t cp : decodeUtf8(command)) input_.push_back(cp);
            cursor_ = highlight_ = input_.size();
            historyPos_ = -1;
            refreshCommand();
            return;
        }
        case ChatClickAction::CopyToClipboard:
            setClipboardText(click.value);
            return;
        case ChatClickAction::ChangePage:  // a book's page: the chat has no pages
        case ChatClickAction::None:
            return;
    }
}

}  // namespace falcon
