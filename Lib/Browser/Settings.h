#pragma once

#include <Miro/Reflect.h>
#include <emberstore/Emberstore.h>

namespace grazer
{
struct Settings
{
    bool declinedDefaultBrowserOffer = false;
    bool showsTabSidebar = false;

    MIRO_REFLECT(declinedDefaultBrowserOffer, showsTabSidebar)
};

// App-wide preferences, one emberstore document.
struct SettingsStore
{
    explicit SettingsStore(const emberstore::Database& db);

    bool hasDeclinedDefaultBrowserOffer();
    void recordDeclinedDefaultBrowserOffer();

    bool isTabSidebarShown();
    void setTabSidebarShown(bool isShown);

    emberstore::Document<Settings> document;
};
} // namespace grazer
