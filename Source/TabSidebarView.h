#pragma once

#include "TabSidebar.h"

#include <eacp/UI/UI.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// The sidebar's lines: the cursor, the visual selection, the active tab's
// marker, and the search or mode on a status line at the bottom.
class TabSidebarPanel final : public eacp::UI::Component
{
public:
    explicit TabSidebarPanel(const grazer::TabSidebarBuffer& bufferToShow);

    // After the lines, the cursor or the active tab changed.
    void update(std::int64_t newActiveTabId, bool isTakingKeys);

    void paint(eacp::UI::Graphics& g) override;
    void resized() override;

private:
    void scrollToShowCursor();
    int countVisibleLines() const;
    float getLinesHeight() const;
    void paintLine(eacp::UI::Graphics& g, std::size_t index, eacp::Graphics::Rect area);
    void paintStatusLine(eacp::UI::Graphics& g);
    const std::string& getFittedLineText(eacp::UI::Graphics& g, std::size_t index, float width);

    const grazer::TabSidebarBuffer& buffer;
    std::vector<std::optional<std::string>> fittedLineTexts;
    std::int64_t activeTabId = -1;
    bool takingKeys = false;
    int firstShownLine = 0;
};

// The open tabs down the left of the window, drawn natively. With the
// keyboard it is a read-only vim buffer of tab lines (TabSidebarBuffer);
// BrowserView does what its keys ask.
class TabSidebarView final : public eacp::UI::ComponentHost
{
public:
    TabSidebarView();

    void setTabs(std::vector<grazer::TabSidebarLine> lines, std::int64_t activeTabId);

    // Key focus here, with the cursor on the active tab.
    void takeKeyboard();

    // One key by VimEditor's name ("j", "Esc"); keyDown and snapshots use it.
    void handleVimKey(const std::string& key);

    void keyDown(const eacp::Graphics::KeyEvent& event) override;

    std::function<void(std::int64_t tabId)> onSwitchToTab = [](std::int64_t) {};
    std::function<void(const std::vector<std::int64_t>& tabIds)> onCloseTabs = [](auto&) {};
    std::function<void()> onHandKeyboardBack = [] {};
    std::function<void()> onHide = [] {};

private:
    void runOutcome(const grazer::TabSidebarOutcome& outcome);
    void updatePanel();

    grazer::TabSidebarBuffer buffer;
    TabSidebarPanel panel {buffer};
    std::int64_t activeTabId = -1;
};
