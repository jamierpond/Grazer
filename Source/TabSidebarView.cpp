#include "TabSidebarView.h"
#include "PaletteKeys.h"
#include "TextFitting.h"

#include <algorithm>
#include <array>

using namespace eacp;
using eacp::Graphics::Color;
using eacp::Graphics::Rect;

namespace
{
const auto backgroundColour = Color(0.075f, 0.075f, 0.086f, 1.f);
const auto edgeColour = Color::white(0.10f);
const auto textColour = Color(0.95f, 0.95f, 0.96f, 1.f);
const auto inactiveTextColour = Color::white(0.62f);
const auto statusTextColour = Color::white(0.55f);
const auto cursorColour = Color(0.35f, 0.51f, 1.f, 0.32f);
const auto cursorWithoutKeysColour = Color::white(0.07f);
const auto selectionColour = Color(0.35f, 0.51f, 1.f, 0.16f);
const auto activeTabColour = Color(0.39f, 0.83f, 0.49f, 1.f);

constexpr auto lineHeight = 26.f;
constexpr auto statusLineHeight = 24.f;
constexpr auto listTopPadding = 6.f;
constexpr auto lineInsetX = 6.f;
constexpr auto textInsetX = 16.f;
constexpr auto textRightInset = 8.f;
constexpr auto lineFontSize = 13.f;
constexpr auto statusFontSize = 11.f;
constexpr auto cursorCornerRadius = 5.f;
constexpr auto activeMarkerWidth = 3.f;
constexpr auto activeMarkerInsetY = 6.f;
constexpr auto edgeWidth = 1.f;

// The first line to draw so the cursor stays among the `visibleCount` lines
// shown, never leaving room empty at the bottom while lines are hidden above.
int calculateFirstShownLine(int firstShownLine, int cursorLine, int visibleCount, int lineCount)
{
    auto lastUsefulFirstLine = std::max(lineCount - visibleCount, 0);
    auto firstLine = std::min(firstShownLine, lastUsefulFirstLine);

    if (cursorLine < firstLine)
        return cursorLine;

    if (cursorLine >= firstLine + visibleCount)
        return cursorLine - visibleCount + 1;

    return firstLine;
}

bool isLineSelected(const std::optional<grazer::TabSidebarSelection>& selection, int line)
{
    return selection && line >= selection->firstLine && line <= selection->lastLine;
}

struct VimKeyName
{
    std::uint16_t keyCode;
    std::string_view name;
};

constexpr auto vimKeyNames = std::array {
    VimKeyName {Graphics::KeyCode::Escape, "Esc"},
    VimKeyName {Graphics::KeyCode::Return, "Enter"},
    VimKeyName {Graphics::KeyCode::UpArrow, "Up"},
    VimKeyName {Graphics::KeyCode::DownArrow, "Down"},
    VimKeyName {Graphics::KeyCode::LeftArrow, "Left"},
    VimKeyName {Graphics::KeyCode::RightArrow, "Right"},
    VimKeyName {Graphics::KeyCode::Delete, "Backspace"},
    VimKeyName {Graphics::KeyCode::Home, "Home"},
    VimKeyName {Graphics::KeyCode::End, "End"},
};

// What VimEditor calls the key, or none for a chord or a key that types nothing.
std::optional<std::string> getVimKeyName(const Graphics::KeyEvent& event)
{
    for (auto& entry: vimKeyNames)
        if (entry.keyCode == event.keyCode)
            return std::string {entry.name};

    if (event.modifiers.command || event.modifiers.control)
        return std::nullopt;

    auto typed = grazer::getSearchKeyCharacters({.characters = event.characters,
                                                 .charactersIgnoringModifiers = event.charactersIgnoringModifiers});

    if (typed.empty())
        return std::nullopt;

    return typed;
}

bool isHideSidebarKey(const Graphics::KeyEvent& event)
{
    auto& modifiers = event.modifiers;
    return event.keyCode == Graphics::KeyCode::S && modifiers.control && !modifiers.command && !modifiers.alt
           && !modifiers.shift;
}
} // namespace

// --- TabSidebarPanel -------------------------------------------------------------

TabSidebarPanel::TabSidebarPanel(const grazer::TabSidebarBuffer& bufferToShow)
    : buffer(bufferToShow)
{
}

void TabSidebarPanel::update(std::int64_t newActiveTabId, bool isTakingKeys)
{
    activeTabId = newActiveTabId;
    takingKeys = isTakingKeys;
    fittedLineTexts.assign(buffer.getLines().size(), std::nullopt);
    scrollToShowCursor();
    repaint();
}

void TabSidebarPanel::resized()
{
    fittedLineTexts.assign(buffer.getLines().size(), std::nullopt);
    scrollToShowCursor();
}

float TabSidebarPanel::getLinesHeight() const
{
    return std::max(getHeight() - statusLineHeight - listTopPadding, 0.f);
}

int TabSidebarPanel::countVisibleLines() const
{
    return std::max((int) (getLinesHeight() / lineHeight), 1);
}

void TabSidebarPanel::scrollToShowCursor()
{
    firstShownLine = calculateFirstShownLine(
        firstShownLine, buffer.getCursorLine(), countVisibleLines(), (int) buffer.getLines().size());
}

void TabSidebarPanel::paint(UI::Graphics& g)
{
    g.fillAll(backgroundColour);
    g.setColour(edgeColour);
    g.fillRect({getWidth() - edgeWidth, 0.f, edgeWidth, getHeight()});

    auto lineCount = (int) buffer.getLines().size();
    auto lastShownLine = std::min(firstShownLine + countVisibleLines(), lineCount);

    for (auto line = firstShownLine; line < lastShownLine; ++line)
    {
        auto y = listTopPadding + (float) (line - firstShownLine) * lineHeight;
        paintLine(g, (std::size_t) line, {0.f, y, getWidth() - edgeWidth, lineHeight});
    }

    paintStatusLine(g);
}

void TabSidebarPanel::paintLine(UI::Graphics& g, std::size_t index, Rect area)
{
    auto line = (int) index;
    auto& tabLine = buffer.getLines()[index];
    auto isActive = tabLine.tabId == activeTabId;
    auto highlight = area.inset(lineInsetX, 0.f);

    if (isLineSelected(buffer.getSelection(), line))
    {
        g.setColour(selectionColour);
        g.fillRect(highlight);
    }

    if (line == buffer.getCursorLine())
    {
        g.setColour(takingKeys ? cursorColour : cursorWithoutKeysColour);
        g.fillRoundedRect(highlight, cursorCornerRadius);
    }

    if (isActive)
    {
        g.setColour(activeTabColour);
        g.fillRect({highlight.x, area.y + activeMarkerInsetY, activeMarkerWidth, lineHeight - 2.f * activeMarkerInsetY});
    }

    auto text = area;
    text.removeFromLeft(textInsetX);
    text.removeFromRight(textRightInset);
    g.setFontSize(lineFontSize);
    g.setColour(isActive ? textColour : inactiveTextColour);
    g.drawText(getFittedLineText(g, index, text.w), text);
}

void TabSidebarPanel::paintStatusLine(UI::Graphics& g)
{
    auto status = buffer.getStatusText();

    if (status.empty())
        return;

    auto area = Rect {textInsetX, getHeight() - statusLineHeight, getWidth() - textInsetX - textRightInset, statusLineHeight};
    g.setFontSize(statusFontSize);
    g.setColour(statusTextColour);
    g.drawText(fitTextToWidth(g, status, area.w), area);
}

// Fitting measures text, which shapes it; done once per line until the lines or the width change.
const std::string& TabSidebarPanel::getFittedLineText(UI::Graphics& g, std::size_t index, float width)
{
    auto& fitted = fittedLineTexts[index];

    if (!fitted)
        fitted = fitTextToWidth(g, buffer.getLines()[index].text, width);

    return *fitted;
}

// --- TabSidebarView --------------------------------------------------------------

TabSidebarView::TabSidebarView()
{
    setBackgroundColour(backgroundColour);
    setTabMovesFocus(false);
    setRootComponent(panel);
}

void TabSidebarView::setTabs(std::vector<grazer::TabSidebarLine> lines, std::int64_t newActiveTabId)
{
    activeTabId = newActiveTabId;

    // Nothing else tells the sidebar the keyboard left it (a click on the page,
    // the palette), and a half-typed command would hold these lines back.
    if (!hasFocus())
        buffer.cancelTypedKeys();

    buffer.setLines(std::move(lines));
    updatePanel();
}

void TabSidebarView::takeKeyboard()
{
    buffer.moveCursorToTab({activeTabId});
    focus();
    updatePanel();
}

void TabSidebarView::updatePanel()
{
    panel.update(activeTabId, hasFocus());
}

void TabSidebarView::handleVimKey(const std::string& key)
{
    auto outcome = buffer.handleKey({key});
    updatePanel();
    runOutcome(outcome);
}

void TabSidebarView::runOutcome(const grazer::TabSidebarOutcome& outcome)
{
    switch (outcome.request)
    {
        case grazer::TabSidebarRequest::nothing: break;
        case grazer::TabSidebarRequest::switchToTab: onSwitchToTab(outcome.tabIds.front()); break;
        case grazer::TabSidebarRequest::closeTabs: onCloseTabs(outcome.tabIds); break;
        case grazer::TabSidebarRequest::handKeyboardBack: onHandKeyboardBack(); break;
    }
}

void TabSidebarView::keyDown(const Graphics::KeyEvent& event)
{
    if (isHideSidebarKey(event))
    {
        onHide();
        return;
    }

    if (auto key = getVimKeyName(event))
        handleVimKey(*key);
    else
        ComponentHost::keyDown(event);
}
