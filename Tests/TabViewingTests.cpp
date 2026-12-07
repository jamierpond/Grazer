#include <TabViewing.h>

#include <NanoTest/NanoTest.h>

#include <string>

using namespace nano;
using namespace grazer;

namespace
{
constexpr std::int64_t viewedTab = 4;
constexpr std::int64_t otherTab = 9;

TabShowingState makeStateShowing(std::int64_t tabId, bool isPaletteOpen = false)
{
    return {tabId, viewedTab, isPaletteOpen};
}
} // namespace

auto tPreviewIsNeverAView = test("TabViewing/a preview is never a view") = []
{
    check(!isTabShowingAView(TabShowing::preview, makeStateShowing(otherTab)));
    check(!isTabShowingAView(TabShowing::preview, {otherTab, std::nullopt, false}));
};

auto tUndoingAPreviewLeavesTheViewedTabAlone =
    test("TabViewing/putting the viewed tab back after a preview records nothing") = []
{
    check(!isTabShowingAView(TabShowing::preview, makeStateShowing(viewedTab)));
    check(!isTabShowingAView(TabShowing::windowBecameKey, makeStateShowing(viewedTab)));
};

auto tCommitIsAView = test("TabViewing/choosing another tab is a view") = []
{
    check(isTabShowingAView(TabShowing::commit, makeStateShowing(otherTab)));
    check(isTabShowingAView(TabShowing::commit, {otherTab, std::nullopt, false}));
};

auto tCommitToTheViewedTabCarriesOn =
    test("TabViewing/choosing the tab already being viewed records nothing new") = []
{
    check(!isTabShowingAView(TabShowing::commit, makeStateShowing(viewedTab)));
};

auto tWindowKeyOverPreviewedTabIsAView =
    test("TabViewing/the window becoming key over a previewed tab is a view") = []
{
    check(isTabShowingAView(TabShowing::windowBecameKey, makeStateShowing(otherTab)));
};

auto tWindowKeyWithPaletteOpenIsNotAView =
    test("TabViewing/the window becoming key with the palette open is not a view") = []
{
    constexpr auto isPaletteOpen = true;

    check(!isTabShowingAView(TabShowing::windowBecameKey,
                             makeStateShowing(otherTab, isPaletteOpen)));
};

auto tShowingNamesAreDistinct =
    test("TabViewing/each reason has its own name in the log") = []
{
    check(std::string {getTabShowingName(TabShowing::preview)} == "preview");
    check(std::string {getTabShowingName(TabShowing::commit)} == "commit");
    check(std::string {getTabShowingName(TabShowing::windowBecameKey)} == "window-key");
};
