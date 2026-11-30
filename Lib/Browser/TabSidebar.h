#pragma once

#include <VimEditor.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace grazer
{
// One open tab as the sidebar lists it.
struct TabSidebarLine
{
    std::int64_t tabId = 0;
    std::string text;
};

// What a key in the sidebar asks the browser to do.
enum class TabSidebarRequest
{
    nothing,
    switchToTab,
    closeTabs,
    handKeyboardBack,
};

struct TabSidebarOutcome
{
    TabSidebarRequest request = TabSidebarRequest::nothing;
    std::vector<std::int64_t> tabIds;
};

// The first and last selected line, both included.
struct TabSidebarSelection
{
    int firstLine = 0;
    int lastLine = 0;
};

// One key as VimEditor names it: "j", "Esc", "Enter".
struct VimKey
{
    std::string name;
};

// A line of the sidebar, counted from 0 at the top.
struct TabSidebarLineIndex
{
    int value = 0;
};

// `lineCount` lines from `firstLine` down.
struct TabSidebarLineRange
{
    int firstLine = 0;
    int lineCount = 0;
};

// The browser's id of the tab a line shows.
struct TabSidebarTabId
{
    std::int64_t value = 0;
};

// The tab's title on one line, else its URL, else a placeholder.
std::string getTabLineText(const std::string& title, const std::string& url);

// How wide the sidebar is in a window `windowWidth` points wide.
float calculateTabSidebarWidth(float windowWidth);

// The open tabs as a read-only vim buffer, one line each. Motions, counts and
// search are VimEditor's; V selects whole lines; Enter switches to the tab
// under the cursor; dd, D and d on a selection close tabs; Esc hands the
// keyboard back.
class TabSidebarBuffer
{
public:
    TabSidebarBuffer();

    // Keeps the cursor and the selection on the same tabs where they are still
    // open. While a search or a count is being typed, the new lines wait
    // until it ends, since replacing the text would cancel it.
    void setLines(std::vector<TabSidebarLine> newLines);

    void moveCursorToTab(TabSidebarTabId tabId);

    // Ends a half-typed count, operator, search or ex command as Esc would (a
    // search puts the cursor back), and shows any lines that waited for it.
    // For when the keyboard leaves the sidebar.
    void cancelTypedKeys();

    TabSidebarOutcome handleKey(const VimKey& key);

    const std::vector<TabSidebarLine>& getLines() const;
    int getCursorLine() const;
    std::optional<TabSidebarSelection> getSelection() const;

    // The search being typed ("/git"), the visual mode label, or the editor's
    // last message.
    std::string getStatusText() const;

private:
    bool isEditorTakingKeys() const;
    bool isDAfterPendingKeys(const VimKey& key) const;
    std::optional<TabSidebarOutcome> handleSidebarKey(const VimKey& key);
    std::optional<TabSidebarOutcome> handleVisualModeKey(const VimKey& key);
    TabSidebarOutcome closeLinesUnderCursor();
    TabSidebarOutcome closeSelectedLines();
    TabSidebarOutcome switchToTabUnderCursor();
    TabSidebarOutcome feedEditorWithoutEditing(const VimKey& key);
    TabSidebarOutcome makeCloseOutcome(TabSidebarLineRange range) const;
    void applyWaitingLines();
    void replaceLines(std::vector<TabSidebarLine> newLines);
    std::optional<int> findLineOfTab(TabSidebarTabId tabId) const;
    std::optional<TabSidebarTabId> getTabIdAtLine(TabSidebarLineIndex line) const;
    int clampToLines(TabSidebarLineIndex line) const;

    vim::Editor editor;
    std::vector<TabSidebarLine> lines;
    std::optional<std::vector<TabSidebarLine>> waitingLines;
    std::optional<int> visualAnchorLine;
};
} // namespace grazer
