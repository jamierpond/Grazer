#include "TabSidebar.h"

#include <algorithm>
#include <span>

namespace grazer
{
namespace
{
constexpr auto untitledTabText = "New tab";
constexpr auto visualModeLabel = "-- VISUAL LINE --";

constexpr auto sidebarShareOfWindow = 0.2f;
constexpr auto narrowestSidebarWidth = 170.f;
constexpr auto widestSidebarWidth = 300.f;

std::string joinLineTexts(const std::vector<TabSidebarLine>& lines)
{
    auto text = std::string {};

    for (auto& line: lines)
    {
        if (!text.empty())
            text += '\n';

        text += line.text;
    }

    return text;
}

// No line is ever empty, so a buffer of one empty line holds no lines at all.
std::span<const std::string> getRemainingLines(const std::vector<std::string>& lines)
{
    if (lines.size() == 1 && lines.front().empty())
        return {};

    return lines;
}

// How many lines were removed from `firstLine` on, when `after` is `before`
// with only that block of whole lines gone.
std::optional<int> countLinesRemovedAt(std::span<const std::string> before,
                                       std::span<const std::string> after,
                                       int firstLine)
{
    auto removed = (int) before.size() - (int) after.size();
    auto first = (std::size_t) firstLine;

    if (removed <= 0 || first > after.size())
        return std::nullopt;

    auto isStartKept = std::ranges::equal(before.first(first), after.first(first));
    auto isEndKept = std::ranges::equal(before.subspan(first + (std::size_t) removed),
                                        after.subspan(first));

    if (!isStartKept || !isEndKept)
        return std::nullopt;

    return removed;
}

bool isEndSelectionKey(const std::string& key)
{
    return key == "Esc" || key == "V";
}

bool isCloseSelectionKey(const std::string& key)
{
    return key == "d" || key == "D" || key == "x";
}

int clampLine(int line, std::size_t lineCount)
{
    auto lastLine = std::max((int) lineCount - 1, 0);
    return std::clamp(line, 0, lastLine);
}
} // namespace

std::string getTabLineText(const std::string& title, const std::string& url)
{
    auto text = title.empty() ? url : title;

    if (text.empty())
        return untitledTabText;

    std::ranges::replace_if(text, [](char c) { return c == '\n' || c == '\r'; }, ' ');
    return text;
}

float calculateTabSidebarWidth(float windowWidth)
{
    return std::clamp(windowWidth * sidebarShareOfWindow, narrowestSidebarWidth, widestSidebarWidth);
}

TabSidebarBuffer::TabSidebarBuffer() = default;

void TabSidebarBuffer::setLines(std::vector<TabSidebarLine> newLines)
{
    if (isEditorTakingKeys())
    {
        waitingLines = std::move(newLines);
        return;
    }

    replaceLines(std::move(newLines));
}

void TabSidebarBuffer::replaceLines(std::vector<TabSidebarLine> newLines)
{
    auto oldCursorLine = getCursorLine();
    auto cursorTab = getTabIdAtLine(oldCursorLine);
    auto anchorTab = getTabIdAtLine(visualAnchorLine.value_or(oldCursorLine));

    lines = std::move(newLines);
    editor.setText(joinLineTexts(lines));

    auto remapLine = [this](std::optional<std::int64_t> tabId, int oldLine)
    {
        if (tabId)
            if (auto line = findLineOfTab(*tabId))
                return *line;

        return clampLine(oldLine, lines.size());
    };

    editor.setCursor(remapLine(cursorTab, oldCursorLine), 0);

    if (visualAnchorLine)
        visualAnchorLine = remapLine(anchorTab, *visualAnchorLine);
}

void TabSidebarBuffer::applyWaitingLines()
{
    if (!waitingLines || isEditorTakingKeys())
        return;

    auto newLines = std::move(*waitingLines);
    waitingLines.reset();
    replaceLines(std::move(newLines));
}

std::optional<std::int64_t> TabSidebarBuffer::getTabIdAtLine(int line) const
{
    if (line < 0 || line >= (int) lines.size())
        return std::nullopt;

    return lines[(std::size_t) line].tabId;
}

std::optional<int> TabSidebarBuffer::findLineOfTab(std::int64_t tabId) const
{
    for (std::size_t index = 0; index < lines.size(); ++index)
        if (lines[index].tabId == tabId)
            return (int) index;

    return std::nullopt;
}

void TabSidebarBuffer::moveCursorToTab(std::int64_t tabId)
{
    if (auto line = findLineOfTab(tabId))
        editor.setCursor(*line, 0);
}

// "3D": the count is pending in the editor, and D is still ours.
bool TabSidebarBuffer::isDAfterPendingKeys(const std::string& key) const
{
    return key == "D" && editor.mode() == vim::Mode::normal && !visualAnchorLine;
}

bool TabSidebarBuffer::isEditorTakingKeys() const
{
    return editor.mode() != vim::Mode::normal || editor.hasPendingKeys();
}

TabSidebarOutcome TabSidebarBuffer::handleKey(const std::string& key)
{
    auto outcome = std::optional<TabSidebarOutcome> {};

    if (!isEditorTakingKeys())
        outcome = handleSidebarKey(key);
    else if (isDAfterPendingKeys(key))
        outcome = closeLinesUnderCursor();

    if (!outcome)
        outcome = feedEditorWithoutEditing(key);

    applyWaitingLines();
    return *outcome;
}

std::optional<TabSidebarOutcome> TabSidebarBuffer::handleSidebarKey(const std::string& key)
{
    if (visualAnchorLine)
        return handleVisualModeKey(key);

    if (key == "Esc")
        return TabSidebarOutcome {TabSidebarRequest::handKeyboardBack, {}};

    if (key == "V")
    {
        visualAnchorLine = getCursorLine();
        return TabSidebarOutcome {};
    }

    if (key == "Enter")
        return switchToTabUnderCursor();

    if (key == "D")
        return closeLinesUnderCursor();

    // Ex commands have nothing to act on in a list of tabs.
    if (key == ":")
        return TabSidebarOutcome {};

    return std::nullopt;
}

std::optional<TabSidebarOutcome> TabSidebarBuffer::handleVisualModeKey(const std::string& key)
{
    if (isEndSelectionKey(key))
    {
        visualAnchorLine.reset();
        return TabSidebarOutcome {};
    }

    if (isCloseSelectionKey(key))
        return closeSelectedLines();

    if (key == "Enter")
    {
        visualAnchorLine.reset();
        return switchToTabUnderCursor();
    }

    if (key == ":")
        return TabSidebarOutcome {};

    return std::nullopt;
}

// D is dd here: a line is a whole tab. A count typed first ("3D") still counts.
TabSidebarOutcome TabSidebarBuffer::closeLinesUnderCursor()
{
    auto outcome = feedEditorWithoutEditing("d");

    if (editor.hasPendingKeys())
        outcome = feedEditorWithoutEditing("d");

    return outcome;
}

TabSidebarOutcome TabSidebarBuffer::closeSelectedLines()
{
    auto selection = getSelection();
    visualAnchorLine.reset();

    if (!selection)
        return {};

    editor.setCursor(selection->firstLine, 0);
    return makeCloseOutcome(selection->firstLine, selection->lastLine - selection->firstLine + 1);
}

TabSidebarOutcome TabSidebarBuffer::switchToTabUnderCursor()
{
    if (lines.empty())
        return {};

    return {TabSidebarRequest::switchToTab, {lines[(std::size_t) getCursorLine()].tabId}};
}

TabSidebarOutcome TabSidebarBuffer::makeCloseOutcome(int firstLine, int lineCount) const
{
    auto outcome = TabSidebarOutcome {TabSidebarRequest::closeTabs, {}};

    for (auto line = firstLine; line < firstLine + lineCount && line < (int) lines.size(); ++line)
        outcome.tabIds.push_back(lines[(std::size_t) line].tabId);

    return outcome;
}

// The text never changes here: an edit is undone at once, except that deleting
// whole lines (dd, 3dd) asks for their tabs to be closed. The lines come back
// when the browser sends the tabs still open.
TabSidebarOutcome TabSidebarBuffer::feedEditorWithoutEditing(const std::string& key)
{
    auto linesBefore = editor.lines();
    auto cursorLineBefore = getCursorLine();

    editor.feed(key);

    if (editor.mode() == vim::Mode::insert)
        editor.feed("Esc");

    if (editor.lines() == linesBefore)
        return {};

    auto removedCount =
        countLinesRemovedAt(getRemainingLines(linesBefore), getRemainingLines(editor.lines()), cursorLineBefore);

    editor.setText(joinLineTexts(lines));
    editor.setCursor(cursorLineBefore, 0);

    if (!removedCount)
        return {};

    return makeCloseOutcome(cursorLineBefore, *removedCount);
}

const std::vector<TabSidebarLine>& TabSidebarBuffer::getLines() const
{
    return lines;
}

int TabSidebarBuffer::getCursorLine() const
{
    return clampLine(editor.row(), lines.size());
}

std::optional<TabSidebarSelection> TabSidebarBuffer::getSelection() const
{
    if (!visualAnchorLine || lines.empty())
        return std::nullopt;

    auto anchor = clampLine(*visualAnchorLine, lines.size());
    auto cursor = getCursorLine();
    return TabSidebarSelection {std::min(anchor, cursor), std::max(anchor, cursor)};
}

std::string TabSidebarBuffer::getStatusText() const
{
    if (auto prompt = editor.promptChar(); prompt != 0)
        return prompt + editor.commandLine();

    if (visualAnchorLine)
        return visualModeLabel;

    return editor.message();
}
} // namespace grazer
