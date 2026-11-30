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

// The tab's title on one line, else its URL, else a placeholder.
std::string getTabLineText(const std::string& title, const std::string& url);

// How wide the sidebar is in a window `windowWidth` points wide.
float calculateTabSidebarWidth(float windowWidth);

// The open tabs as a read-only vim buffer, one line each. Motions, counts and
// search are VimEditor's; V selects whole lines; Enter switches to the tab
// under the cursor; dd, D and d on a selection close tabs; Esc hands the
// keyboard back. Keys are VimEditor's names: "j", "Esc", "Enter".
class TabSidebarBuffer
{
public:
    TabSidebarBuffer();

    // Keeps the cursor and the selection on the same tabs where they are still
    // open. While a search or a count is being typed, the new lines wait
    // until it ends, since replacing the text would cancel it.
    void setLines(std::vector<TabSidebarLine> newLines);

    void moveCursorToTab(std::int64_t tabId);

    TabSidebarOutcome handleKey(const std::string& key);

    const std::vector<TabSidebarLine>& getLines() const;
    int getCursorLine() const;
    std::optional<TabSidebarSelection> getSelection() const;

    // The search being typed ("/git"), the visual mode label, or the editor's
    // last message.
    std::string getStatusText() const;

private:
    bool isEditorTakingKeys() const;
    bool isDAfterPendingKeys(const std::string& key) const;
    std::optional<TabSidebarOutcome> handleSidebarKey(const std::string& key);
    std::optional<TabSidebarOutcome> handleVisualModeKey(const std::string& key);
    TabSidebarOutcome closeLinesUnderCursor();
    TabSidebarOutcome closeSelectedLines();
    TabSidebarOutcome switchToTabUnderCursor();
    TabSidebarOutcome feedEditorWithoutEditing(const std::string& key);
    TabSidebarOutcome makeCloseOutcome(int firstLine, int lineCount) const;
    void applyWaitingLines();
    void replaceLines(std::vector<TabSidebarLine> newLines);
    std::optional<int> findLineOfTab(std::int64_t tabId) const;
    std::optional<std::int64_t> getTabIdAtLine(int line) const;

    vim::Editor editor;
    std::vector<TabSidebarLine> lines;
    std::optional<std::vector<TabSidebarLine>> waitingLines;
    std::optional<int> visualAnchorLine;
};
} // namespace grazer
