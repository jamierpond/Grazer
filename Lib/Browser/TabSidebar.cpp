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
                                       TabSidebarLineIndex firstLine)
{
    auto removed = (int) before.size() - (int) after.size();
    auto first = (std::size_t) firstLine.value;

    if (removed <= 0 || first > after.size())
        return std::nullopt;

    auto isStartKept = std::ranges::equal(before.first(first), after.first(first));
    auto isEndKept = std::ranges::equal(before.subspan(first + (std::size_t) removed),
                                        after.subspan(first));

    if (!isStartKept || !isEndKept)
        return std::nullopt;

    return removed;
}

bool isEndSelectionKey(const VimKey& key)
{
    return key.name == "Esc" || key.name == "V";
}

bool isCloseSelectionKey(const VimKey& key)
{
    return key.name == "d" || key.name == "D" || key.name == "x";
}

const auto deleteLineKey = VimKey {"d"};
const auto escapeKey = VimKey {"Esc"};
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
    auto oldCursorLine = TabSidebarLineIndex {getCursorLine()};
    auto oldAnchorLine = TabSidebarLineIndex {visualAnchorLine.value_or(oldCursorLine.value)};
    auto cursorTab = getTabIdAtLine(oldCursorLine);
    auto anchorTab = getTabIdAtLine(oldAnchorLine);

    lines = std::move(newLines);
    editor.setText(joinLineTexts(lines));

    auto remapLine = [this](std::optional<TabSidebarTabId> tabId, TabSidebarLineIndex oldLine)
    {
        if (tabId)
            if (auto line = findLineOfTab(*tabId))
                return *line;

        return clampToLines(oldLine);
    };

    editor.setCursor(remapLine(cursorTab, oldCursorLine), 0);

    if (visualAnchorLine)
        visualAnchorLine = remapLine(anchorTab, oldAnchorLine);
}

void TabSidebarBuffer::applyWaitingLines()
{
    if (!waitingLines || isEditorTakingKeys())
        return;

    auto newLines = std::move(*waitingLines);
    waitingLines.reset();
    replaceLines(std::move(newLines));
}

std::optional<TabSidebarTabId> TabSidebarBuffer::getTabIdAtLine(TabSidebarLineIndex line) const
{
    if (line.value < 0 || line.value >= (int) lines.size())
        return std::nullopt;

    return TabSidebarTabId {lines[(std::size_t) line.value].tabId};
}

int TabSidebarBuffer::clampToLines(TabSidebarLineIndex line) const
{
    auto lastLine = std::max((int) lines.size() - 1, 0);
    return std::clamp(line.value, 0, lastLine);
}

std::optional<int> TabSidebarBuffer::findLineOfTab(TabSidebarTabId tabId) const
{
    for (std::size_t index = 0; index < lines.size(); ++index)
        if (lines[index].tabId == tabId.value)
            return (int) index;

    return std::nullopt;
}

void TabSidebarBuffer::moveCursorToTab(TabSidebarTabId tabId)
{
    if (auto line = findLineOfTab(tabId))
        editor.setCursor(*line, 0);
}

void TabSidebarBuffer::cancelTypedKeys()
{
    if (isEditorTakingKeys())
        editor.feed(escapeKey.name);

    applyWaitingLines();
}

// "3D": the count is pending in the editor, and D is still ours.
bool TabSidebarBuffer::isDAfterPendingKeys(const VimKey& key) const
{
    return key.name == "D" && editor.mode() == vim::Mode::normal && !visualAnchorLine;
}

bool TabSidebarBuffer::isEditorTakingKeys() const
{
    return editor.mode() != vim::Mode::normal || editor.hasPendingKeys();
}

TabSidebarOutcome TabSidebarBuffer::handleKey(const VimKey& key)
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

std::optional<TabSidebarOutcome> TabSidebarBuffer::handleSidebarKey(const VimKey& key)
{
    if (visualAnchorLine)
        return handleVisualModeKey(key);

    if (key.name == "Esc")
        return TabSidebarOutcome {TabSidebarRequest::handKeyboardBack, {}};

    if (key.name == "V")
    {
        visualAnchorLine = getCursorLine();
        return TabSidebarOutcome {};
    }

    if (key.name == "Enter")
        return switchToTabUnderCursor();

    if (key.name == "D")
        return closeLinesUnderCursor();

    // Ex commands have nothing to act on in a list of tabs.
    if (key.name == ":")
        return TabSidebarOutcome {};

    return std::nullopt;
}

std::optional<TabSidebarOutcome> TabSidebarBuffer::handleVisualModeKey(const VimKey& key)
{
    if (isEndSelectionKey(key))
    {
        visualAnchorLine.reset();
        return TabSidebarOutcome {};
    }

    if (isCloseSelectionKey(key))
        return closeSelectedLines();

    if (key.name == "Enter")
    {
        visualAnchorLine.reset();
        return switchToTabUnderCursor();
    }

    if (key.name == ":")
        return TabSidebarOutcome {};

    return std::nullopt;
}

// D is dd here: a line is a whole tab. A count typed first ("3D") still counts.
TabSidebarOutcome TabSidebarBuffer::closeLinesUnderCursor()
{
    auto outcome = feedEditorWithoutEditing(deleteLineKey);

    if (editor.hasPendingKeys())
        outcome = feedEditorWithoutEditing(deleteLineKey);

    return outcome;
}

TabSidebarOutcome TabSidebarBuffer::closeSelectedLines()
{
    auto selection = getSelection();
    visualAnchorLine.reset();

    if (!selection)
        return {};

    editor.setCursor(selection->firstLine, 0);
    return makeCloseOutcome({selection->firstLine, selection->lastLine - selection->firstLine + 1});
}

TabSidebarOutcome TabSidebarBuffer::switchToTabUnderCursor()
{
    if (lines.empty())
        return {};

    return {TabSidebarRequest::switchToTab, {lines[(std::size_t) getCursorLine()].tabId}};
}

TabSidebarOutcome TabSidebarBuffer::makeCloseOutcome(TabSidebarLineRange range) const
{
    auto outcome = TabSidebarOutcome {TabSidebarRequest::closeTabs, {}};
    auto endLine = std::min(range.firstLine + range.lineCount, (int) lines.size());

    for (auto line = range.firstLine; line < endLine; ++line)
        outcome.tabIds.push_back(lines[(std::size_t) line].tabId);

    return outcome;
}

// The text never changes here: an edit is undone at once, except that deleting
// whole lines (dd, 3dd) asks for their tabs to be closed. The lines come back
// when the browser sends the tabs still open.
TabSidebarOutcome TabSidebarBuffer::feedEditorWithoutEditing(const VimKey& key)
{
    auto linesBefore = editor.lines();
    auto cursorLineBefore = getCursorLine();

    editor.feed(key.name);

    if (editor.mode() == vim::Mode::insert)
        editor.feed(escapeKey.name);

    if (editor.lines() == linesBefore)
        return {};

    auto removedCount =
        countLinesRemovedAt(getRemainingLines(linesBefore), getRemainingLines(editor.lines()), {cursorLineBefore});

    editor.setText(joinLineTexts(lines));
    editor.setCursor(cursorLineBefore, 0);

    if (!removedCount)
        return {};

    return makeCloseOutcome({cursorLineBefore, *removedCount});
}

const std::vector<TabSidebarLine>& TabSidebarBuffer::getLines() const
{
    return lines;
}

int TabSidebarBuffer::getCursorLine() const
{
    return clampToLines({editor.row()});
}

std::optional<TabSidebarSelection> TabSidebarBuffer::getSelection() const
{
    if (!visualAnchorLine || lines.empty())
        return std::nullopt;

    auto anchor = clampToLines({*visualAnchorLine});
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
