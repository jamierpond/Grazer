#include "TabViewing.h"

#include <algorithm>
#include <array>
#include <utility>

namespace grazer
{
bool isTabShowingAView(TabShowing reason, const TabShowingState& state)
{
    if (state.lastViewedTabId == state.tabId)
        return false;

    return reason == TabShowing::commit
           || (reason == TabShowing::windowBecameKey && !state.isPaletteOpen);
}

const char* getTabShowingName(TabShowing reason)
{
    static constexpr auto names = std::array {
        std::pair {TabShowing::preview, "preview"},
        std::pair {TabShowing::commit, "commit"},
        std::pair {TabShowing::windowBecameKey, "window-key"},
    };

    auto found = std::ranges::find(names, reason, &std::pair<TabShowing, const char*>::first);
    return found != names.end() ? found->second : "unknown";
}
} // namespace grazer
