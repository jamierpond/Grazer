#pragma once

#include <cstdint>
#include <optional>

namespace grazer
{
// Why a window is showing a tab.
enum class TabShowing
{
    // A highlight in Rudder or the palette, or either putting the old tab back.
    preview,

    // The user chose the tab: a pick, the sidebar, a link, a close landing on it.
    commit,

    // The window became the key window over the tab it was already showing.
    windowBecameKey,
};

struct TabShowingState
{
    std::int64_t tabId = 0;
    std::optional<std::int64_t> lastViewedTabId;
    bool isPaletteOpen = false;
};

// Whether showing `state.tabId` for `reason` counts as the user viewing it, so
// its view is recorded. A preview never does, and neither does showing again
// the tab whose view was recorded last: that view simply carries on.
bool isTabShowingAView(TabShowing reason, const TabShowingState& state);

// The word the session log uses for `reason`.
const char* getTabShowingName(TabShowing reason);
} // namespace grazer
