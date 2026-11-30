#include <TabSidebar.h>

#include <NanoTest/NanoTest.h>

#include <string>
#include <vector>

using namespace nano;
using namespace grazer;

namespace
{
constexpr auto firstTabId = std::int64_t {10};
constexpr auto narrowWindowWidth = 480.f;
constexpr auto laptopWindowWidth = 1200.f;
constexpr auto ultrawideWindowWidth = 5120.f;
constexpr auto widerThanAnyScreen = 10000.f;
constexpr auto narrowerThanAnyWindow = 200.f;

// Tabs 10, 11, 12, ... titled "a", "b", "c", ...
std::vector<TabSidebarLine> makeLines(const std::vector<std::string>& titles)
{
    auto lines = std::vector<TabSidebarLine> {};
    auto tabId = firstTabId;

    for (auto& title: titles)
        lines.push_back({tabId++, title});

    return lines;
}

TabSidebarBuffer makeBuffer(const std::vector<std::string>& titles)
{
    auto buffer = TabSidebarBuffer {};
    buffer.setLines(makeLines(titles));
    return buffer;
}

TabSidebarOutcome typeKeys(TabSidebarBuffer& buffer, const std::vector<std::string>& keys)
{
    auto outcome = TabSidebarOutcome {};

    for (auto& key: keys)
        outcome = buffer.handleKey({key});

    return outcome;
}

bool isClosing(const TabSidebarOutcome& outcome, const std::vector<std::int64_t>& tabIds)
{
    return outcome.request == TabSidebarRequest::closeTabs && outcome.tabIds == tabIds;
}

bool isUnchanged(const TabSidebarBuffer& buffer, const std::vector<std::string>& titles)
{
    auto& lines = buffer.getLines();

    if (lines.size() != titles.size())
        return false;

    for (std::size_t index = 0; index < lines.size(); ++index)
        if (lines[index].text != titles[index])
            return false;

    return true;
}
} // namespace

auto tLineTextPrefersTitle =
    test("TabSidebar/a line shows the title, else the URL, on one line") = []
{
    check(getTabLineText("GitHub", "https://github.com") == "GitHub");
    check(getTabLineText("", "https://github.com") == "https://github.com");
    check(getTabLineText("two\nlines", "") == "two lines");
    check(!getTabLineText("", "").empty());
};

auto tWidthIsClamped =
    test("TabSidebar/the width grows with the window between a narrowest and widest size") = []
{
    auto narrow = calculateTabSidebarWidth(narrowWindowWidth);
    auto laptop = calculateTabSidebarWidth(laptopWindowWidth);
    auto ultrawide = calculateTabSidebarWidth(ultrawideWindowWidth);

    check(narrow < laptop);
    check(laptop < ultrawide);
    check(ultrawide == calculateTabSidebarWidth(widerThanAnyScreen));
    check(narrow == calculateTabSidebarWidth(narrowerThanAnyWindow));
};

auto tMotionsMoveTheCursor =
    test("TabSidebar/j, k, counts, gg and G move the cursor") = []
{
    auto buffer = makeBuffer({"a", "b", "c", "d", "e"});

    typeKeys(buffer, {"j"});
    check(buffer.getCursorLine() == 1);

    typeKeys(buffer, {"2", "j"});
    check(buffer.getCursorLine() == 3);

    typeKeys(buffer, {"g", "g"});
    check(buffer.getCursorLine() == 0);

    typeKeys(buffer, {"G"});
    check(buffer.getCursorLine() == 4);

    typeKeys(buffer, {"k"});
    check(buffer.getCursorLine() == 3);
};

auto tSearchMovesToMatch =
    test("TabSidebar/a / search moves the cursor to the matching tab") = []
{
    auto buffer = makeBuffer({"Mail", "GitHub", "News"});

    typeKeys(buffer, {"/", "N", "e"});
    check(buffer.getStatusText() == "/Ne");

    typeKeys(buffer, {"Enter"});
    check(buffer.getCursorLine() == 2);
};

auto tEnterSwitches =
    test("TabSidebar/Enter switches to the tab under the cursor") = []
{
    auto buffer = makeBuffer({"a", "b", "c"});
    auto outcome = typeKeys(buffer, {"j", "Enter"});

    check(outcome.request == TabSidebarRequest::switchToTab);
    check(outcome.tabIds == std::vector<std::int64_t> {firstTabId + 1});
};

auto tEscapeHandsBack =
    test("TabSidebar/Esc hands the keyboard back") = []
{
    auto buffer = makeBuffer({"a"});

    check(typeKeys(buffer, {"Esc"}).request == TabSidebarRequest::handKeyboardBack);
};

auto tEscapeCancelsSearchFirst =
    test("TabSidebar/Esc during a search only cancels the search") = []
{
    auto buffer = makeBuffer({"a", "b"});

    check(typeKeys(buffer, {"/", "b", "Esc"}).request == TabSidebarRequest::nothing);
};

auto tDdCloses =
    test("TabSidebar/dd closes the tab under the cursor and keeps the list as it was") = []
{
    auto buffer = makeBuffer({"a", "b", "c"});
    auto outcome = typeKeys(buffer, {"j", "d", "d"});

    check(isClosing(outcome, {firstTabId + 1}));
    check(isUnchanged(buffer, {"a", "b", "c"}));
};

auto tCountedDdClosesSeveral =
    test("TabSidebar/2dd closes two tabs") = []
{
    auto buffer = makeBuffer({"a", "b", "c"});

    check(isClosing(typeKeys(buffer, {"2", "d", "d"}), {firstTabId, firstTabId + 1}));
};

auto tDClosesLikeDd =
    test("TabSidebar/D closes the tab under the cursor, and 2D closes two") = []
{
    auto buffer = makeBuffer({"a", "b", "c"});

    check(isClosing(typeKeys(buffer, {"D"}), {firstTabId}));
    check(isClosing(typeKeys(buffer, {"2", "D"}), {firstTabId, firstTabId + 1}));
};

auto tClosingEveryTab =
    test("TabSidebar/dd on the only tab closes it") = []
{
    auto buffer = makeBuffer({"a"});

    check(isClosing(typeKeys(buffer, {"d", "d"}), {firstTabId}));
};

auto tVisualSelectionCloses =
    test("TabSidebar/V then j then d closes the selected tabs") = []
{
    auto buffer = makeBuffer({"a", "b", "c", "d"});
    typeKeys(buffer, {"j", "V", "j"});

    auto selection = buffer.getSelection();
    check(selection.has_value());
    check(selection->firstLine == 1);
    check(selection->lastLine == 2);

    check(isClosing(typeKeys(buffer, {"d"}), {firstTabId + 1, firstTabId + 2}));
    check(!buffer.getSelection().has_value());
};

auto tVisualSelectionUpwards =
    test("TabSidebar/a selection made upwards closes the same tabs") = []
{
    auto buffer = makeBuffer({"a", "b", "c"});

    check(isClosing(typeKeys(buffer, {"G", "V", "k", "D"}), {firstTabId + 1, firstTabId + 2}));
};

auto tEscapeLeavesVisual =
    test("TabSidebar/Esc in visual mode only ends the selection") = []
{
    auto buffer = makeBuffer({"a", "b"});

    check(typeKeys(buffer, {"V", "Esc"}).request == TabSidebarRequest::nothing);
    check(!buffer.getSelection().has_value());
};

auto tEditsAreUndone =
    test("TabSidebar/keys that would edit text change nothing") = []
{
    auto buffer = makeBuffer({"alpha", "beta"});

    for (auto& keys: std::vector<std::vector<std::string>> {
             {"x"}, {"d", "w"}, {"J"}, {"o", "z"}, {"i", "z"}, {"y", "y", "p"}, {"~"}})
    {
        check(typeKeys(buffer, keys).request == TabSidebarRequest::nothing);
        check(isUnchanged(buffer, {"alpha", "beta"}));
    }
};

auto tCursorFollowsTab =
    test("TabSidebar/the cursor stays on its tab when tabs open or close above it") = []
{
    auto buffer = makeBuffer({"a", "b", "c"});
    typeKeys(buffer, {"j", "j"});

    auto lines = makeLines({"a", "b", "c"});
    lines.erase(lines.begin());
    buffer.setLines(lines);

    check(buffer.getCursorLine() == 1);
};

auto tCursorStaysPutWhenItsTabCloses =
    test("TabSidebar/when the cursor's tab closes the cursor stays on that line") = []
{
    auto buffer = makeBuffer({"a", "b", "c"});
    typeKeys(buffer, {"j"});

    auto lines = makeLines({"a", "b", "c"});
    lines.erase(lines.begin() + 1);
    buffer.setLines(lines);

    check(buffer.getCursorLine() == 1);
    check(buffer.getLines()[1].tabId == firstTabId + 2);
};

auto tLinesWaitForSearch =
    test("TabSidebar/new lines wait until a search being typed ends") = []
{
    auto buffer = makeBuffer({"a", "b"});
    typeKeys(buffer, {"/", "b"});
    buffer.setLines(makeLines({"a", "b", "c"}));

    check(buffer.getLines().size() == 2);
    check(buffer.getStatusText() == "/b");

    typeKeys(buffer, {"Enter"});
    check(buffer.getLines().size() == 3);
    check(buffer.getCursorLine() == 1);
};

auto tMoveCursorToTab =
    test("TabSidebar/the cursor can be put on a tab") = []
{
    auto buffer = makeBuffer({"a", "b", "c"});
    buffer.moveCursorToTab({firstTabId + 2});

    check(buffer.getCursorLine() == 2);
};


auto tLinesStayStaleWhileKeysArePending =
    test("TabSidebar/after closing a tab, a half-typed g holds back the next title until it ends") = []
{
    auto buffer = makeBuffer({"youtube", "CowTerm"});
    auto lines = makeLines({"youtube", "CowTerm"});
    check(isClosing(typeKeys(buffer, {"d", "d"}), {firstTabId}));

    lines.erase(lines.begin());
    buffer.setLines(lines);
    typeKeys(buffer, {"g"});

    lines.front().text = "CowTerm/Fuzz";
    buffer.setLines(lines);
    check(buffer.getLines().front().text == "CowTerm");

    typeKeys(buffer, {"g"});
    check(buffer.getLines().front().text == "CowTerm/Fuzz");
};

auto tCancellingTypedKeysShowsWaitingLines =
    test("TabSidebar/when the keyboard leaves mid-command, waiting lines show at once") = []
{
    for (auto& halfTyped: std::vector<std::vector<std::string>> {
             {"g"}, {"2"}, {"d"}, {"d", "i"}, {"y"}, {"c"}, {"r"}, {"/", "C"}, {"?"}, {"2", ":"}})
    {
        auto buffer = makeBuffer({"CowTerm"});
        typeKeys(buffer, halfTyped);
        buffer.setLines(makeLines({"CowTerm/Fuzz"}));

        buffer.cancelTypedKeys();

        check(buffer.getLines().front().text == "CowTerm/Fuzz");
        check(buffer.getStatusText().empty());
        check(typeKeys(buffer, {"Esc"}).request == TabSidebarRequest::handKeyboardBack);
    }
};

auto tCancellingASearchPutsTheCursorBack =
    test("TabSidebar/a search cut off by the keyboard leaving puts the cursor back") = []
{
    auto buffer = makeBuffer({"Mail", "GitHub", "News"});
    typeKeys(buffer, {"/", "N", "e"});
    check(buffer.getCursorLine() == 2);

    buffer.cancelTypedKeys();
    check(buffer.getCursorLine() == 0);
};
