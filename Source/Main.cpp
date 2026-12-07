#include "AppMenu.h"
#include "DefaultBrowser.h"
#include "BrowserEngine.h"
#include "Console.h"
#include "Control.h"
#include "ErrorPage.h"
#include "History.h"
#include "LoadingBackdrop.h"
#include "Mru.h"
#include "OpenUrls.h"
#include "PageScript.h"
#include "PaletteView.h"
#include "PasskeyRequests.h"
#include <GrazerPalette/Palette.h>
#include "Places.h"
#include "ReloadFromOrigin.h"
#include "RudderContexts.h"
#include "Settings.h"
#include "Sites.h"
#include "TabExpiry.h"
#include "TabSidebarView.h"
#include "TabMatch.h"
#include "TabViewing.h"
#include <GrazerPalette/Types.h>
#include <GrazerPalette/Url.h>

#include <eacp/Core/Platform/Platform.h>
#include <eacp/Core/Utils/Logging.h>
#include <eacp/Network/IPC/Lock.h>
#include <eacp/Network/IPCRpc/RpcClient.h>
#include <eacp/Network/IPCRpc/RpcServer.h>
#include <eacp/WebView/WebView.h>
#include <eacp/WebView/WebView/JsStringLiteral.h>
#include <emberstore/AppDatabase.h>

#include <PondApp/SingleInstance.h>
#include <PondCrashReports/CrashReports.h>
#include <PondVersion.h>
#include <RudderClient.h>
#include <SessionLog/EventLine.h>
#include <SessionLog/SessionLog.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace eacp;
using namespace Graphics;
using namespace grazer;

// `Grazer --snapshot ...` (see main): a throwaway profile, no
// control server, no Rudder -- it must never touch the running browser.
static bool snapshotMode = false;

static constexpr auto sessionLogsToKeep = std::size_t {50};

// A palette row as the session log names it.
static void logEvent(std::string_view event,
                     std::initializer_list<sessionlog::Field> fields = {})
{
    LOG(sessionlog::formatEventLine(event, fields));
}

static void logPaletteRowEvent(std::string_view event, const GoItem& item)
{
    logEvent(event,
             {{"kind", item.kind},
              {"tab", item.tabId},
              {"title", item.title},
              {"url", item.url}});
}

// The page script posts "openPalette:<key>" for the vimium keys o and t.
static constexpr auto openPaletteCommand = std::string_view {"openPalette:"};

static std::string getPaletteOpeningKey(const std::string& command)
{
    return "key-" + command.substr(openPaletteCommand.size());
}

// t opens the palette for a new tab; o to go from the current one.
static PaletteMode getPaletteModeForKey(const std::string& command)
{
    if (command.ends_with(":t"))
        return PaletteMode::newTab;

    return PaletteMode::goFromHere;
}

struct Tab
{
    Tab(std::int64_t idToUse, WebView::Options options)
        : id(idToUse)
        , webView(new WebView(std::move(options)))
    {
    }

    Tab(std::int64_t idToUse, EA::OwningPointer<WebView> adopted)
        : id(idToUse)
        , webView(std::move(adopted))
    {
    }

    WebView& view() const { return *webView; }

    std::int64_t id;
    EA::OwningPointer<WebView> webView;
    std::string title;
    std::string url;

    // The URL Grazer was asked to open here, until the tab navigates to any
    // other page -- server redirects don't count, so a tab that went from
    // /r to /r/week (or through a sign-in hop) is still the one asked for.
    std::string openedUrl;

    bool failed = false;
    bool hasFinishedFirstLoad = false;
    std::int64_t lastActivatedSequence = 0;
    std::vector<std::int64_t> activatedAtMs;
};

struct BrowserWindow;

// What every window shares: the profile's stores, the tab ids,
// and the CLI control plane and Rudder link, which see every window's tabs.
// Each window has its own tabs, palette and chrome (BrowserView).
struct Browser
{
    // Opens one window with a Home tab and starts serving the control plane
    // and Rudder. Nothing from an earlier run is reopened.
    void start();
    void startSessionLog() const;
    void offerToBecomeDefaultBrowser();

    BrowserWindow& openWindow();

    // The user closed `window`: drop it, or quit if it's the last one.
    void closeWindow(BrowserWindow& window);

    // Where menu shortcuts and URLs from outside land: the window last
    // brought forward.
    BrowserWindow* frontWindow();

    void setupControl();
    void setupRudder();
    void scheduleRudderPush();
    void pushTabsToRudder();
    Control::TabList buildTabList();
    std::pair<BrowserWindow*, Tab*> findTab(std::int64_t id);
    Control::Ack focusTabById(std::int64_t id);
    Control::Ack openUrlFromControl(const std::string& text);

    emberstore::Database durable {
        emberstore::appDataDirectory("pond",
                                     snapshotMode ? "GrazerSnapshot" : "Grazer"),
        emberstore::Durability::Durable};
    emberstore::Database atomic {durable.directory(),
                                 emberstore::Durability::Atomic};
    PlacesStore places {durable};
    SitesStore sites {durable};
    SettingsStore settings {durable};
    MruStore mru {atomic};
    HistoryStore history {atomic};
    std::int64_t nextTabId = 0;

    PasskeyRequests passkeys {[this](std::int64_t id) -> PasskeyRequests::TabView
                              {
                                  if (auto [window, tab] = findTab(id); tab != nullptr)
                                      return tab->view();

                                  return std::nullopt;
                              }};

    EA::OwnedVector<BrowserWindow> windows;
    BrowserWindow* activeWindow = nullptr;

    std::optional<rudder::RudderClient> rudder;
    std::vector<rudder::protocol::Context> pushedToRudder;
    bool rudderPushPending = false;

    // The CLI control plane. controlServer is last on purpose: it must be torn
    // down before the bridge and api it dispatches into.
    Control::ControlApi controlApi;
    Miro::Bridge controlBridge;
    std::optional<IPC::RpcServer> controlServer;
};

struct BrowserView final : View
{
    explicit BrowserView(Browser& browserToUse)
        : browser(browserToUse)
    {
        palette.onSetQuery = [this](const std::string& text)
        { setPaletteQuery(text); };
        palette.onMoveSelection = [this](int delta) { movePaletteSelection(delta); };
        palette.onActivate = [this](bool inNewTab)
        { Threads::callAsync([this, inNewTab] { activatePalette(inNewTab); }); };
        palette.onComplete = [this] { return completePalette(); };
        palette.onChoose = [this](const GoItem& item, bool inNewTab)
        {
            Threads::callAsync([this, chosen = item, inNewTab]
                               { chooseItem(chosen, inNewTab); });
        };
        palette.onCancel = [this]
        { Threads::callAsync([this] { cancelPalette(); }); };
        palette.onCloseItem = [this](const GoItem& item)
        { Threads::callAsync([this, cleared = item] { clearItem(cleared); }); };
        palette.onToggleBookmark = [this](const GoItem& item)
        { toggleBookmark(item.title, item.url); };

        chromeBar.addScriptMessageHandler(
            "grazerChrome",
            [this](const std::string& command)
            {
                logEvent("chrome.command", {{"command", command}});

                if (command == "toggleMaximize")
                    onToggleMaximize();
                else if (command == "back" && activeTab != nullptr)
                    activeTab->view().goBack();
                else if (command == "forward" && activeTab != nullptr)
                    activeTab->view().goForward();
            });
        chromeBar.loadHTML(chromeBarHtml);

        addChildren({content, chromeBar});
        wireTabSidebar();
    }

    // Keys back to whatever was taking them -- the palette input, else the
    // page. Raising the window on Windows leaves focus on the window itself,
    // so a raised Grazer took no keys until clicked.
    void focusKeys()
    {
        if (paletteOpen)
            palette.focusQuery();
        else if (activeTab != nullptr)
            activeTab->view().focusContent();
    }

    // Shows the tab without bringing Grazer forward. An open palette
    // would preview its selection right back over it.
    void showTabFromOutside(Tab& tab, TabShowing reason)
    {
        if (paletteOpen)
            hidePalette();

        showTabAs(tab, reason);
    }

    Tab* openTabFor(const std::string& url)
    {
        auto open = std::vector<OpenTab> {};

        for (auto& tab: tabs)
            open.push_back({tab->url, tab->openedUrl});

        auto index = findOpenTab(open, url);
        return index < 0 ? nullptr : tabs[index].get();
    }

    // The chrome bar owns the titlebar band (its whole surface is an
    // --eacp-app-region drag handle, traffic lights float inside it); pages
    // lay out below it, never underneath. Tab webviews live inside `content`;
    // the palette is a permanently later sibling, so switching tabs never
    // touches its key focus.
    void resized() override
    {
        auto bounds = getLocalBounds();
        chromeBar.setBounds(bounds.removeFromTop(chromeBarHeight));

        if (tabSidebarShown)
            tabSidebar.setBounds(bounds.removeFromLeft(calculateTabSidebarWidth(bounds.w)));

        content.setBounds(bounds);

        if (activeTab != nullptr)
            activeTab->view().setBounds(content.getLocalBounds());

        loadingBackdrop.setBounds(content.getLocalBounds());

        if (paletteOpen)
            palette.setBounds(getLocalBounds());
    }

    // --- Tabs -----------------------------------------------------------------

    Tab& createTab(const std::string& url)
    {
        auto& tab = tabs.createNew(nextTabId++, getTabWebViewOptions());
        tab.view().addUserScript(vimiumScript(sites.excludedKeybindingsJSON()));
        PasskeyRequests::addPageScript(tab.view());
        tab.view().addScriptMessageHandler(
            "grazer",
            [this, t = &tab](const std::string& command)
            { handleCommand(*t, command); });

        wireTab(tab);

        // Known before any navigation event arrives, so the palette and Rudder
        // list a tab that is still loading (or failed outright) by its URL.
        tab.url = url;
        tab.openedUrl = url;
        loadInto(tab, url);
        logEvent("tab.open", {{"tab", tab.id}, {"url", url}});
        return tab;
    }

    // Home is never handed to the webview (it would refuse the scheme): an
    // empty page carries the user script, so o / t still open the palette.
    void loadInto(Tab& tab, const std::string& url)
    {
        if (isHomeURL(url))
        {
            tab.title = homeTitle;
            tab.view().loadHTML(homePageHtml);
        }
        else
            tab.view().loadURL(url);
    }

    // The palette loading a row in this tab, or replacing a home tab with it.
    void navigateTabTo(Tab& tab, const std::string& url)
    {
        if (!isHomeURL(tab.url))
        {
            tab.view().loadURL(url);
            return;
        }

        tab.url = url;
        tab.openedUrl = url;
        tab.title.clear();
        tab.hasFinishedFirstLoad = false;
        updateLoadingBackdrop();
        tab.view().loadURL(url);
        syncPalette();
    }

    void openTab(const std::string& url)
    {
        switchTo(createTab(url));
        syncPalette();
    }

    // A page-initiated popup (target=_blank, window.open) adopted as a tab. It
    // shares the opener's web-process configuration, so the vimium user script
    // and the "grazer" message handler are already installed -- re-adding them
    // would collide on the shared user-content controller.
    void adoptPopup(EA::OwningPointer<WebView> popup)
    {
        auto& tab = tabs.createNew(nextTabId++, std::move(popup));
        logEvent("tab.open", {{"tab", tab.id}, {"from", "popup"}});
        wireTab(tab);
        switchTo(tab);
        syncPalette();
    }

    void wireTab(Tab& tab)
    {
        auto* t = &tab;
        auto& view = tab.view();

        view.onNavigationStarted = [this, t](const std::string& url)
        { handleNavigationStarted(*t, url); };

        view.onTitleChanged = [this, t](const std::string& title)
        { handleTitleChanged(*t, title); };

        view.onNavigationFinished = [this, t](const std::string& url)
        { handleNavigationFinished(*t, url); };

        view.onNavigationFailed = [this, t](const std::string& error)
        { handleNavigationFailed(*t, error); };

        view.onNewWindowRequested =
            [this](EA::OwningPointer<WebView> popup, const std::string&)
        {
            adoptPopup(std::move(popup));
            return true;
        };

        BrowserEngine::allowPictureInPicture(view);
        BrowserEngine::saveAttachmentsAsDownloads(view);
        browser.passkeys.receiveRequestsFrom(view, tab.id);

        BrowserEngine::reportDownloads(
            view,
            [this, t](const std::string& message)
            {
                logEvent("tab.download", {{"tab", t->id}, {"message", message}});
                showToast(activeTab != nullptr ? *activeTab : *t, message);
            });

        view.onClose = [this, t]
        { Threads::callAsync([this, t] { closeTab(t, "page-closed-itself"); }); };
    }

    // The http guard keeps loadHTML navigations (the error page) from
    // clobbering the tab's real URL or polluting history.
    void handleNavigationStarted(Tab& tab, const std::string& url)
    {
        logEvent("tab.navigate.start", {{"tab", tab.id}, {"url", url}});

        if (url.starts_with("http"))
            recordPageVisit(tab, url);

        syncPalette();
    }

    void handleTitleChanged(Tab& tab, const std::string& title)
    {
        if (isHomeURL(tab.url))
            return;

        tab.title = title;

        // The error page's own title must not rename the history entry
        // of the URL that failed to load.
        if (!tab.failed)
            history.updateTitle(tab.url, title);

        syncPalette();
    }

    // The page the navigation landed on: server redirects (a sign-in hop
    // back to the page, /r to /r/week) never start a navigation of their
    // own, so without this the tab keeps the URL it was sent to.
    void handleNavigationFinished(Tab& tab, const std::string& url)
    {
        logEvent("tab.navigate.finish", {{"tab", tab.id}, {"url", url}});
        tab.hasFinishedFirstLoad = true;
        updateLoadingBackdrop();

        if (&tab == activeTab && canPageTakeKeys())
            tab.view().focusContent();

        updateChromeNav();

        if (isRealPageMove(tab, url))
        {
            tab.url = url;
            syncPalette();
        }
    }

    void handleNavigationFailed(Tab& tab, const std::string& error)
    {
        if (isCancelledNavigation(error))
        {
            logEvent("tab.navigate.cancel", {{"tab", tab.id}, {"url", tab.url}});
            return;
        }

        logEvent("tab.navigate.fail",
                 {{"tab", tab.id}, {"url", tab.url}, {"error", error}});
        tab.failed = true;
        history.forget(tab.url);
        tab.view().loadHTML(errorPageHTML(tab.url, error));
        syncPalette();
    }

    // An http(s) URL other than the tab's own, on a tab that hasn't failed.
    static bool isRealPageMove(const Tab& tab, const std::string& url)
    {
        if (!url.starts_with("http") || tab.failed)
            return false;

        return url != tab.url;
    }

    void recordPageVisit(Tab& tab, const std::string& url)
    {
        if (pageKey(url) != pageKey(tab.openedUrl))
            tab.openedUrl.clear();

        tab.url = url;
        tab.failed = false;
        history.recordVisit(url, "", MruStore::nowMs());

        // A tab only previewed is not in use.
        if (&tab == activeTab && tab.id == lastViewedTabId)
            mru.touch(normalizeURL(url));
    }

    // Same-document navigations (pushState, #fragment) fire no navigation
    // event, so the webview's own URL is the truth. Returns whether it moved.
    bool refreshTabURLFromWebView(Tab& tab)
    {
        auto webViewURL = tab.view().getURL();

        if (!isRealPageMove(tab, webViewURL))
            return false;

        recordPageVisit(tab, webViewURL);
        return true;
    }

    void switchTo(Tab& tab) { showTabAs(tab, TabShowing::commit); }

    void showTabAs(Tab& tab, TabShowing reason)
    {
        auto isView = isTabShowingAView(reason, {tab.id, lastViewedTabId, paletteOpen});

        if (activeTab != &tab)
            putTabOnScreen(tab, reason);

        if (!isView)
            return;

        logEvent("tab.view", {{"tab", tab.id}, {"via", getTabShowingName(reason)}});
        lastViewedTabId = tab.id;
        tab.lastActivatedSequence = ++activationSequence;
        tab.activatedAtMs =
            recordTabActivation(std::move(tab.activatedAtMs), MruStore::nowMs());
    }

    void putTabOnScreen(Tab& tab, TabShowing reason)
    {
        if (activeTab != nullptr)
            activeTab->view().removeFromParent();

        activeTab = &tab;
        logEvent(reason == TabShowing::preview ? "tab.preview" : "tab.switch",
                 {{"tab", tab.id}, {"url", tab.url}});
        content.addSubview(tab.view());
        tab.view().setBounds(content.getLocalBounds());
        updateLoadingBackdrop();

        if (canPageTakeKeys())
            tab.view().focusContent();

        updateChromeNav();
        syncTabSidebar();
        browser.scheduleRudderPush();
    }

    // A fresh tab's webview paints flat grey until its first page finishes;
    // a home tab shows the backdrop for as long as it stays home.
    void updateLoadingBackdrop()
    {
        if (activeTab != nullptr
            && (isHomeURL(activeTab->url) || !activeTab->hasFinishedFirstLoad))
            loadingBackdrop.showOver(content);
        else
            loadingBackdrop.hide();
    }

    void closeActiveTab() { closeTab(activeTab, "menu-close-tab"); }

    bool mustTabStayOpen(Tab& tab) const
    {
        return &tab == activeTab || &tab == originTab || isHomeURL(tab.url)
               || BrowserEngine::isPlayingAudio(tab.view());
    }

    // Closes tabs left unused longer than the user's usual time to come back
    // to one (see TabExpiry.h). They stay in history. Runs on idleTabTimer.
    void closeIdleTabs()
    {
        if (!paletteOpen)
        {
            auto uses = std::vector<TabUse> {};

            for (auto& tab: tabs)
                uses.push_back({tab->activatedAtMs, mustTabStayOpen(*tab)});

            auto idleTabs = std::vector<Tab*> {};

            for (auto index: findIdleTabsToClose(uses, MruStore::nowMs()))
                idleTabs.push_back(tabs[(int) index]);

            for (auto* tab: idleTabs)
                closeIdleTab(*tab);
        }

        syncPalette();
    }

    void closeIdleTab(Tab& tab)
    {
        logEvent("tab.idle",
                 {{"tab", tab.id},
                  {"idle-ms", MruStore::nowMs() - tab.activatedAtMs.back()},
                  {"uses", tab.activatedAtMs.size()}});
        closeTab(&tab, "idle");
    }

    void closeAllTabsExceptHome()
    {
        auto pagesToClose = std::vector<Tab*> {};

        for (auto& tab: tabs)
            if (!isHomeURL(tab->url))
                pagesToClose.push_back(tab.get());

        for (auto* tab: pagesToClose)
            closeTab(tab, "menu-close-all-tabs");
    }

    void closeTab(Tab* tab, const std::string& reason)
    {
        auto index = tabs.getIndexOfItem(tab);

        if (index < 0)
            return;

        logEvent("tab.close",
                 {{"tab", tab->id}, {"reason", reason}, {"url", tab->url}});

        auto wasActive = tab == activeTab;

        if (tab == originTab)
            originTab = nullptr;

        if (wasActive)
        {
            tab->view().removeFromParent();
            activeTab = nullptr;
        }

        tabs.removeAt(index);

        if (tabs.empty())
        {
            openTab(homePage);
            return;
        }

        // Back to the tab the user came from, like Safari/Chrome, not whichever sits next to it.
        if (wasActive)
            switchTo(
                *tabs[findMostRecentlyActivatedTab(getActivationStamps(), index)]);

        syncPalette();
    }

    // The palette's ✕ / ctrl-x / ctrl-q: close an open tab or forget a history page.
    // Starred places have no ✕; their ★ unstars them.
    void clearItem(const GoItem& item)
    {
        logPaletteRowEvent("palette.close-row", item);

        if (!item.canClose)
            return;

        if (item.tabId >= 0)
        {
            closeTabById(item.tabId);
            return;
        }

        logEvent("palette.forget-history", {{"url", item.url}});
        history.forget(item.url);
        syncPalette();
    }

    std::vector<std::int64_t> getActivationStamps() const
    {
        auto stamps = std::vector<std::int64_t> {};

        for (auto& tab: tabs)
            stamps.push_back(tab->lastActivatedSequence);

        return stamps;
    }

    void closeTabById(std::int64_t id)
    {
        if (auto* tab = findTab(id))
            closeTab(tab, "palette-close-row");
    }

    Tab* findTab(std::int64_t id)
    {
        for (auto& tab: tabs)
            if (tab->id == id)
                return tab.get();

        return nullptr;
    }

    void cycleTab(int direction)
    {
        auto index = tabs.getIndexOfItem(activeTab);

        if (index < 0 || tabs.size() < 2)
            return;

        auto next = (index + direction + tabs.size()) % tabs.size();
        logEvent("tab.cycle", {{"direction", direction}, {"tab", tabs[next]->id}});
        mru.touch(normalizeURL(tabs[next]->url));
        switchTo(*tabs[next]);
    }

    // --- Go palette -------------------------------------------------------------

    // Over Home the palette always makes a new tab, which then replaces Home.
    PaletteMode choosePaletteMode(PaletteMode requested) const
    {
        if (activeTab != nullptr && isHomeURL(activeTab->url))
            return PaletteMode::newTab;

        return requested;
    }

    std::string getOpeningQuery() const
    {
        if (paletteMode == PaletteMode::newTab || activeTab == nullptr)
            return {};

        return activeTab->url;
    }

    void showPalette(PaletteMode requestedMode, const std::string& openedBy)
    {
        if (paletteOpen)
            return;

        if (activeTab != nullptr)
            refreshTabURLFromWebView(*activeTab);

        paletteOpen = true;
        originTab = activeTab;
        paletteMode = choosePaletteMode(requestedMode);
        paletteQuery = getOpeningQuery();
        generation++;
        rebuildPaletteItems();
        refilterPalette();
        paletteSelected = findDefaultSelection(paletteFiltered);
        syncPalette();

        logEvent("palette.open",
                 {{"via", openedBy},
                  {"new-tab", paletteMode == PaletteMode::newTab},
                  {"query", paletteQuery}});

        addSubview(palette);
        palette.setBounds(getLocalBounds());
        palette.focusQuery();
    }

    void hidePalette()
    {
        if (!paletteOpen)
            return;

        logEvent("palette.hide");
        paletteOpen = false;
        originTab = nullptr;
        previewDirty = false;
        palette.removeFromParent();

        if (activeTab != nullptr)
            activeTab->view().focusContent();
    }

    void setPaletteQuery(const std::string& text)
    {
        if (!paletteOpen)
            return;

        paletteQuery = text;
        refilterPalette();
        paletteSelected = findDefaultSelection(paletteFiltered);
        logEvent("palette.query",
                 {{"text", text}, {"rows", paletteFiltered.size()}});
        publishResults();
        previewDirty = true;
    }

    std::optional<GoItem> getHighlightedRow() const
    {
        if (paletteSelected < 0 || paletteSelected >= (int) paletteFiltered.size())
            return std::nullopt;

        return paletteFiltered[(size_t) paletteSelected];
    }

    // Tab / →: the highlighted row's URL becomes the query, so it can be edited
    // and Enter opens what's typed. Returns the new input text ("" = no-op).
    std::string completePalette()
    {
        auto row = getHighlightedRow();

        if (!paletteOpen || !row)
            return {};

        auto text = completionText(*row, paletteQuery);
        logEvent("palette.complete", {{"text", text}});
        setPaletteQuery(text);
        return text;
    }

    void movePaletteSelection(int delta)
    {
        if (!paletteOpen || paletteFiltered.empty())
            return;

        auto start = std::max(paletteSelected, delta > 0 ? -1 : 0);
        paletteSelected =
            std::clamp(start + delta, 0, (int) paletteFiltered.size() - 1);
        logPaletteRowEvent("palette.highlight",
                           paletteFiltered[(size_t) paletteSelected]);
        publishResults();
        previewDirty = false;
        previewSelected();
    }

    void previewSelected()
    {
        if (!paletteOpen)
            return;

        if (auto row = getHighlightedRow())
            previewItem(*row);
    }

    // Typing debounce: setPaletteQuery only marks the preview dirty; this 8 Hz
    // tick applies it, so a fast typist doesn't load a page per keystroke.
    void handlePreviewTick()
    {
        if (!previewDirty)
            return;

        previewDirty = false;
        previewSelected();
    }

    // Selection moved in the palette: switching between OPEN tabs previews
    // live underneath (it's free), so Enter only dismisses. Places that
    // aren't open would cost a page load per selection change, so they only
    // load when actually chosen (Enter / click).
    void previewItem(const GoItem& item)
    {
        if (!paletteOpen || item.tabId < 0)
            return;

        if (auto* tab = findTab(item.tabId))
            showTabAs(*tab, TabShowing::preview);
    }

    // Enter / ⌘Enter: open the highlighted row. With none, nothing happens.
    void activatePalette(bool inNewTab)
    {
        if (!paletteOpen)
            return;

        auto row = getHighlightedRow();

        if (!row)
        {
            logEvent("palette.enter-without-row");
            return;
        }

        logPaletteRowEvent(
            inNewTab ? "palette.pick.cmd-enter" : "palette.pick.enter", *row);
        openItem(*row, inNewTab);
    }

    void chooseItem(const GoItem& item, bool inNewTab)
    {
        if (!paletteOpen)
            return;

        logPaletteRowEvent(
            inNewTab ? "palette.pick.cmd-click" : "palette.pick.click", item);
        openItem(item, inNewTab);
    }

    void openItem(const GoItem& item, bool inNewTab)
    {
        auto opening = decidePaletteOpening(item, paletteMode, inNewTab);
        auto* startingTab = originTab;
        hidePalette();

        if (opening == PaletteOpening::switchToTab)
        {
            logEvent("palette.result",
                     {{"action", "switch-tab"}, {"tab", item.tabId}});

            if (auto* tab = findTab(item.tabId))
                switchTo(*tab);
        }
        else
            openRowFrom(startingTab, item, opening);
    }

    // "This tab" is the one the palette opened over, even when a previewed tab
    // is showing; a Home tab is always replaced.
    void openRowFrom(Tab* startingTab, const GoItem& item, PaletteOpening opening)
    {
        if (startingTab == nullptr)
        {
            openTab(item.url);
            return;
        }

        showTabAs(*startingTab, TabShowing::preview);

        if (opening == PaletteOpening::loadInThisTab || isHomeURL(startingTab->url))
        {
            switchTo(*startingTab);
            logEvent("palette.result",
                     {{"action", "load-here"},
                      {"tab", startingTab->id},
                      {"url", item.url}});
            navigateTabTo(*startingTab, item.url);
            return;
        }

        logEvent("palette.result", {{"action", "new-tab"}, {"url", item.url}});
        openTab(item.url);
    }

    void cancelPalette()
    {
        logEvent("palette.cancel", {{"via", "esc"}});

        if (originTab != nullptr && originTab != activeTab)
            showTabAs(*originTab, TabShowing::preview);

        hidePalette();
    }

    void toggleBookmark(const std::string& title, const std::string& url)
    {
        logEvent("star.toggle", {{"url", url}});
        places.toggle(title, url);
        syncPalette();
    }

    // While the palette is open, rebuild and re-rank its list. Called on every
    // tab/place mutation; showPalette calls it too, so a closed palette needn't
    // rank anything.
    void syncPalette()
    {
        if (paletteOpen)
        {
            rebuildPaletteItems();
            refilterPalette();
            publishResults();
        }

        updateChromeNav();
        syncTabSidebar();
        browser.scheduleRudderPush();
    }

    void updateChromeNav()
    {
        auto canBack = activeTab != nullptr && activeTab->view().canGoBack();
        auto canForward = activeTab != nullptr && activeTab->view().canGoForward();
        auto isNotSecure = activeTab != nullptr && isPlainHttpURL(activeTab->url);

        chromeBar.evaluateJavaScript(
            std::string {"window.__grazerNav && window.__grazerNav("}
            + (canBack ? "true" : "false") + "," + (canForward ? "true" : "false")
            + "," + (isNotSecure ? "true" : "false") + ")");
    }

    // Home tabs are never rows.
    std::vector<PaletteTab> listPaletteTabs() const
    {
        auto paletteTabs = std::vector<PaletteTab> {};

        for (auto& tab: tabs)
        {
            if (isHomeURL(tab->url))
                continue;

            auto paletteTab = PaletteTab {};
            paletteTab.tabId = tab->id;
            paletteTab.title = tab->title;
            paletteTab.url = tab->url;
            paletteTab.failed = tab->failed;
            paletteTab.lastViewedAtMs =
                tab->activatedAtMs.empty() ? 0 : tab->activatedAtMs.back();
            paletteTab.isCurrent = tab.get() == originTab;
            paletteTabs.push_back(std::move(paletteTab));
        }

        return paletteTabs;
    }

    void rebuildPaletteItems()
    {
        paletteAll = listPaletteRows(listPaletteTabs(),
                                     places.all(),
                                     [this](const std::string& url)
                                     { return mru.usage(url); });
    }

    // Keeps the highlight on its row index, or none if there was none.
    void refilterPalette()
    {
        auto usages = mru.listUsage();
        auto lookUpUsage = [&usages](const std::string& url)
        {
            auto found = usages.find(url);
            return found != usages.end() ? found->second : 0.0;
        };

        paletteFiltered = rankPalette(
            paletteAll, history.all(), {paletteQuery, paletteMode, lookUpUsage});

        paletteSelected =
            keepSelectionInRange(paletteSelected, paletteFiltered.size());
    }

    void publishResults()
    {
        palette.setResults(
            {paletteFiltered, paletteSelected, generation, paletteQuery});
    }

    // --- Page commands ----------------------------------------------------------

    void handleCommand(Tab& sender, const std::string& command)
    {
        logEvent("page.command", {{"tab", sender.id}, {"command", command}});

        if (command == "locationChanged")
        {
            if (refreshTabURLFromWebView(sender))
                syncPalette();
        }
        else if (command.starts_with(openPaletteCommand))
            showPalette(getPaletteModeForKey(command),
                        getPaletteOpeningKey(command));
        else
            runPageKeyCommand(command);
    }

    // The commands the page script posts for a key with no argument.
    void runPageKeyCommand(const std::string& command)
    {
        auto* shared = &browser;
        auto handlers = std::map<std::string_view, std::function<void()>> {
            {"toggleBookmark", [this] { toggleActiveTabBookmark(); }},
            {"closeTab", [this] { Threads::callAsync([this] { closeTab(activeTab, "key-x"); }); }},
            {"nextTab", [this] { cycleTab(1); }},
            {"prevTab", [this] { cycleTab(-1); }},
            {"focusTabSidebar", [this] { focusTabSidebar("key-ctrl-s"); }},
            {"newWindow", [shared] { Threads::callAsync([shared] { shared->openWindow(); }); }},
        };

        if (auto handler = handlers.find(command); handler != handlers.end())
            handler->second();
    }

    void toggleActiveTabBookmark()
    {
        if (activeTab != nullptr)
            toggleBookmark(activeTab->title, activeTab->url);
    }

    // --- Tab sidebar ------------------------------------------------------------

    void wireTabSidebar()
    {
        tabSidebar.onSwitchToTab = [this](std::int64_t id)
        { Threads::callAsync([this, id] { switchToTabFromSidebar(id); }); };
        tabSidebar.onCloseTabs = [this](const std::vector<std::int64_t>& ids)
        { Threads::callAsync([this, ids] { closeTabsFromSidebar(ids); }); };
        tabSidebar.onHandKeyboardBack = [this] { handKeyboardBackFromSidebar("esc"); };
        tabSidebar.onHide = [this] { hideTabSidebar("key-ctrl-s"); };

        if (browser.settings.isTabSidebarShown())
            showTabSidebar();
    }

    bool isTabSidebarTakingKeys() const { return tabSidebarShown && tabSidebar.hasFocus(); }

    bool canPageTakeKeys() const { return !paletteOpen && !isTabSidebarTakingKeys(); }

    // The menu item: shows the sidebar with the keyboard, or hides it.
    void toggleTabSidebar()
    {
        if (tabSidebarShown)
            hideTabSidebar("menu");
        else
            focusTabSidebar("menu");
    }

    // Ctrl+S on a page: the sidebar takes the keyboard, shown first if it was hidden.
    void focusTabSidebar(const std::string& via)
    {
        if (paletteOpen)
            return;

        if (!tabSidebarShown)
        {
            showTabSidebar();
            rememberTabSidebarShown(true);
        }

        logEvent("sidebar.focus", {{"via", via}});
        tabSidebar.takeKeyboard();
    }

    void hideTabSidebar(const std::string& via)
    {
        if (!tabSidebarShown)
            return;

        logEvent("sidebar.hide", {{"via", via}});
        tabSidebarShown = false;
        tabSidebar.removeFromParent();
        rememberTabSidebarShown(false);
        resized();
        focusPageIfItCanTakeKeys();
    }

    void showTabSidebar()
    {
        logEvent("sidebar.show");
        tabSidebarShown = true;
        addSubview(tabSidebar);
        resized();
        syncTabSidebar();
    }

    // A snapshot run has its own profile, but still leaves the setting alone.
    void rememberTabSidebarShown(bool isShown)
    {
        if (!snapshotMode)
            browser.settings.setTabSidebarShown(isShown);
    }

    void handKeyboardBackFromSidebar(const std::string& via)
    {
        logEvent("sidebar.hand-back", {{"via", via}});
        focusPageIfItCanTakeKeys();
        syncTabSidebar();
    }

    void focusPageIfItCanTakeKeys()
    {
        if (activeTab != nullptr && !paletteOpen)
            activeTab->view().focusContent();
    }

    // Enter on a line: that tab, with the keyboard back on its page.
    void switchToTabFromSidebar(std::int64_t id)
    {
        auto* tab = findTab(id);

        if (tab == nullptr)
            return;

        logEvent("sidebar.switch", {{"tab", id}, {"url", tab->url}});
        mru.touch(normalizeURL(tab->url));
        switchTo(*tab);
        handKeyboardBackFromSidebar("enter");
    }

    void closeTabsFromSidebar(const std::vector<std::int64_t>& ids)
    {
        logEvent("sidebar.close", {{"tabs", ids.size()}});

        for (auto id: ids)
            if (auto* tab = findTab(id))
                closeTab(tab, "sidebar");
    }

    std::vector<TabSidebarLine> listTabSidebarLines() const
    {
        auto lines = std::vector<TabSidebarLine> {};

        for (auto& tab: tabs)
            lines.push_back({tab->id, getTabLineText(tab->title, tab->url)});

        return lines;
    }

    void syncTabSidebar()
    {
        if (!tabSidebarShown)
            return;

        auto activeTabId = activeTab != nullptr ? activeTab->id : noTabId;
        tabSidebar.setTabs(listTabSidebarLines(), activeTabId);
    }

    // --- Menu shortcuts ---------------------------------------------------------

    // The page Cmd+plus / Cmd+minus / Cmd+0 zoom.
    WebView* activePage() const
    {
        return activeTab != nullptr ? &activeTab->view() : nullptr;
    }

    // Cmd+R / Shift-Cmd+R. A failed tab is showing the error page loadHTML put
    // there, so it retries its URL rather than reloading that.
    void reloadActiveTab(bool bypassCache) const
    {
        if (activeTab == nullptr || paletteOpen)
            return;

        auto& view = activeTab->view();

        if (isHomeURL(activeTab->url))
            return;

        logEvent("tab.reload",
                 {{"tab", activeTab->id},
                  {"from-origin", bypassCache},
                  {"url", activeTab->url}});

        if (activeTab->failed)
            view.loadURL(activeTab->url);
        else if (bypassCache)
            reloadFromOrigin(view);
        else
            view.reload();
    }

    // Cmd+F / Cmd+G / Shift-Cmd+G: drive the page's find bar (see the find
    // section of PageScript.h). Opening it focuses the page first, so its
    // input really takes the keyboard.
    void findInPage(const std::string& call) const
    {
        if (activeTab == nullptr || paletteOpen)
            return;

        logEvent("find.call", {{"tab", activeTab->id}, {"call", call}});

        if (call == "open()")
            activeTab->view().focusContent();

        activeTab->view().evaluateJavaScript("window.__grazerFind?." + call);
    }

    // A page-side notification for events with no chrome of their own
    // (finished downloads, etc.).
    void showToast(Tab& tab, const std::string& message)
    {
        logEvent("toast.show", {{"tab", tab.id}, {"message", message}});
        auto script = std::string {"(() => {"}
                      + "const toast = document.createElement('div');"
                      + "toast.textContent = " + jsStringLiteral(message) + ";"
                      + "toast.style.cssText = 'position:fixed;bottom:20px;"
                        "right:20px;z-index:2147483647;background:#222;"
                        "color:#fff;padding:10px 14px;border-radius:8px;"
                        "font:13px -apple-system,sans-serif;"
                        "box-shadow:0 4px 12px rgba(0,0,0,.35)';"
                      + "document.documentElement.appendChild(toast);"
                      + "setTimeout(() => toast.remove(), 4000); })()";

        tab.view().evaluateJavaScript(script);
    }

    static WebView::Options getWebViewOptions()
    {
        auto options = WebView::Options();
        options.statusBar = false;
        BrowserEngine::configure(options);

        // Sites ask before they get the camera or mic, like any browser.
        options.promptForMediaCapture = true;
        return options;
    }

    // eacp drops page messages from origins a view has not been told to trust;
    // a tab shows any site, and each one posts the vimium keys and URL changes.
    static WebView::Options getTabWebViewOptions()
    {
        auto options = getWebViewOptions();
        options.trustedOrigins = {everyOrigin};
        return options;
    }

    static constexpr auto everyOrigin = "*";
    static constexpr auto noTabId = std::int64_t {-1};
    static constexpr auto homePage = homeURL;
    static constexpr auto homeTitle = "Home";
    static constexpr auto homePageHtml =
        "<!doctype html><title>Home</title><body style=\"background:#000\"></body>";

    static constexpr auto chromeBarHeight = 38.f;

    // Our own titlebar chrome, FancyWindow-style: one flat surface whose CSS
    // declares the whole bar a window-drag region.
    static constexpr auto chromeBarHtml = R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><style>
  :root { --not-secure-colour: #ffa040; --not-secure-font-size: 12px; }
  html, body { margin: 0; height: 100%; }
  body { background: #131316; --eacp-app-region: drag;
         display: flex; align-items: center; }
  .nav { display: flex; gap: 2px; margin-left: 84px;
         --eacp-app-region: no-drag; }
  .nav button { width: 32px; height: 26px; border: none; border-radius: 6px;
                background: transparent; color: #b9b9c4; font-size: 16px;
                line-height: 1; padding: 0; }
  .nav button:hover { background: #26262e; color: #fff; }
  .nav button:disabled { opacity: .3; background: transparent; }
  .nav button[hidden] { display: none; }
  .not-secure { margin-left: 8px; color: var(--not-secure-colour);
                font: 600 var(--not-secure-font-size) -apple-system, "Segoe UI", sans-serif;
                white-space: nowrap; }
  .not-secure[hidden] { display: none; }
</style></head><body>
<div class="nav">
  <button id="back" title="Back" disabled>&#8592;</button>
  <button id="fwd" title="Forward" hidden>&#8594;</button>
</div>
<span id="notSecure" class="not-secure" title="This page is loaded over plain http, unencrypted" hidden>&#9888; Not secure &middot; http</span>
<script>
  const post = message =>
      window.webkit?.messageHandlers?.grazerChrome?.postMessage(message);

  addEventListener('dblclick', event => {
      if (event.target.tagName !== 'BUTTON')
          post('toggleMaximize');
  });

  back.onclick = () => post('back');
  fwd.onclick = () => post('forward');

  window.__grazerNav = (canBack, canForward, isNotSecure) => {
      back.disabled = !canBack;
      fwd.hidden = !canForward;
      notSecure.hidden = !isNotSecure;
  };
</script></body></html>)HTML";

    // Bound by BrowserWindow, which owns the Window: double-clicking the chrome
    // bar zooms to fill the workspace, like a native titlebar.
    std::function<void()> onToggleMaximize = [] {};

    Browser& browser;
    PlacesStore& places = browser.places;
    SitesStore& sites = browser.sites;
    MruStore& mru = browser.mru;
    HistoryStore& history = browser.history;
    View content;
    LoadingBackdrop loadingBackdrop;
    EA::OwnedVector<Tab> tabs;
    Tab* activeTab = nullptr;
    std::int64_t activationSequence = 0;
    std::optional<std::int64_t> lastViewedTabId;
    Tab* originTab = nullptr;
    std::int64_t& nextTabId = browser.nextTabId;
    std::int64_t generation = 0;
    bool paletteOpen = false;
    bool previewDirty = false;
    PaletteMode paletteMode = PaletteMode::goFromHere;
    int paletteSelected = -1;
    std::string paletteQuery;
    std::vector<GoItem> paletteAll;
    std::vector<GoItem> paletteFiltered;
    WebView chromeBar {getWebViewOptions()};
    PaletteView palette;
    TabSidebarView tabSidebar;
    bool tabSidebarShown = false;
    Threads::Timer previewTimer {[this] { handlePreviewTick(); }, 8};

    static constexpr auto idleTabCheckInterval = Time::MS {5 * 60 * 1000};
    Threads::Timer idleTabTimer {[this] { closeIdleTabs(); }, idleTabCheckInterval};
};

// One browser window: its tabs, palette and chrome, in a Window. Closing it
// closes its tabs; the app quits with the last window.
struct BrowserWindow
{
    explicit BrowserWindow(Browser& browserToUse)
        : browser(browserToUse)
    {
        view.onToggleMaximize = [this] { window.toggleMaximize(); };
        window.events.onActivationChanged = [this](bool isKey)
        {
            if (isKey && !closed)
            {
                browser.activeWindow = this;
                // A tab a preview left showing is in use once the window takes the keys.
                if (view.activeTab != nullptr)
                    view.showTabAs(*view.activeTab, TabShowing::windowBecameKey);
                browser.scheduleRudderPush();
            }
        };

        view.openTab(BrowserView::homePage);
        window.setContentView(view);
        window.toggleMaximize();
    }

    // Raise and activate the window, for when a CLI control command (focus /
    // open / a duplicate launch) brings the browser forward.
    void raise()
    {
        window.toFront();
        view.focusKeys();
    }

    // Frameless chrome: the page runs edge to edge under a hidden, transparent
    // title bar -- only the traffic lights remain, and the green one
    // fullscreens. Starts filling the workspace, like a browser should.
    static WindowOptions getOptions()
    {
        auto options = WindowOptions();

        options.title = "Grazer";
        options.width = 1100;
        options.height = 760;
        options.minWidth = 480;
        options.minHeight = 320;

        options.flags.add(WindowFlags::FullSizeContentView);
        options.showTitle = false;
        options.titlebarTransparent = true;
        options.showTitlebarSeparator = false;
        options.cornerRadius = 12.f;

        // Centers the ~16pt-tall light cluster in the 38pt chrome bar.
        options.trafficLightPosition = Point {17.f, 11.f};

        return options;
    }

    WindowOptions windowOptions()
    {
        auto options = getOptions();
        options.onQuit = [this] { browser.closeWindow(*this); };
        return options;
    }

    Browser& browser;

    // Set once the user closed it: it lingers until the end of the event
    // loop turn, but is no longer one of the open windows.
    bool closed = false;

    BrowserView view {browser};
    Window window {windowOptions()};
};

void Browser::startSessionLog() const
{
    auto logsDirectory =
        (std::filesystem::path {durable.directory().str()} / "logs").string();
    setLogFile(sessionlog::getSessionLogPath(logsDirectory, MruStore::nowMs()));
    sessionlog::deleteOldSessionLogs(logsDirectory, sessionLogsToKeep);
    logEvent("app.launch", {{"snapshot", snapshotMode}});
}

void Browser::start()
{
    startSessionLog();
    BrowserEngine::supplyWebCryptoMasterKeyFrom(durable.directory().str());
    setupControl();
    setupRudder();

    openWindow();

    // Deferred so the window is on screen behind the alert.
    Threads::callAsync([this] { offerToBecomeDefaultBrowser(); });
}

void Browser::offerToBecomeDefaultBrowser()
{
#if __APPLE__
    if (snapshotMode || DefaultBrowser::isDefaultBrowser())
        return;

    if (settings.hasDeclinedDefaultBrowserOffer())
    {
        logEvent("default-browser.skip", {{"reason", "declined-before"}});
        return;
    }

    logEvent("default-browser.offer");

    if (DefaultBrowser::hasUserAcceptedDefaultBrowserOffer())
    {
        logEvent("default-browser.accept");
        DefaultBrowser::askToBecomeDefaultBrowser();
    }
    else
    {
        logEvent("default-browser.decline");
        settings.recordDeclinedDefaultBrowserOffer();
    }
#endif
}

BrowserWindow& Browser::openWindow()
{
    logEvent("window.open");
    auto& window = windows.createNew(*this);
    activeWindow = &window;
    scheduleRudderPush();
    return window;
}

// The window has closed by the time this runs (on macOS this is its
// windowWillClose), so it's only destroyed once that has unwound.
void Browser::closeWindow(BrowserWindow& window)
{
    auto open = std::count_if(
        windows.begin(), windows.end(), [](auto& each) { return !each->closed; });

    if (open <= 1)
    {
        logEvent("window.close", {{"last", true}});
        Apps::quit();
        return;
    }

    logEvent("window.close", {{"last", false}});
    window.closed = true;

    if (activeWindow == &window)
        activeWindow = nullptr;

    Threads::callAsync(
        [this, closing = &window]
        {
            windows.removeItem(*closing);
            scheduleRudderPush();
        });
}

BrowserWindow* Browser::frontWindow()
{
    if (activeWindow != nullptr)
        return activeWindow;

    for (auto& window: windows)
        if (!window->closed)
            return window.get();

    return nullptr;
}

// --- CLI control plane ------------------------------------------------------

// Serve the singleton control channel: list / focus / open commands from a
// later `./Grazer --...` invocation land here. Only the lock-holding instance
// reaches this, so the name is ours -- but a control-plane hiccup must
// never take the browser down, hence the swallowed IPC::Error.
void Browser::setupControl()
{
    controlApi.onListTabs = [this]
    {
        logEvent("control.list-tabs");
        return buildTabList();
    };
    controlApi.onFocusTab = [this](std::int64_t id)
    {
        logEvent("control.focus-tab", {{"tab", id}});
        return focusTabById(id);
    };
    controlApi.onOpenUrl = [this](const std::string& text)
    {
        logEvent("control.open-url", {{"url", text}});
        return openUrlFromControl(text);
    };
    controlApi.onReactivate = [this]
    {
        logEvent("control.reactivate");
        if (auto* window = frontWindow())
            window->raise();

        return Control::Ack {true, ""};
    };

    controlBridge.use(controlApi);

    try
    {
        controlServer.emplace(Control::channelName, controlBridge);
    }
    catch (const IPC::Error&)
    {
    }
}

// --- Rudder -----------------------------------------------------------------

// Grazer's tabs are contexts in Rudder, the app switcher: a tab is a search
// away from anywhere, and picking one lands here. Silent when Rudder isn't
// running.
void Browser::setupRudder()
{
    rudder.emplace(rudder::protocol::Hello {"Grazer", "audio.pond.grazer", 0});
    rudder->onActivate = [this](const std::string& contextId)
    {
        logEvent("rudder.pick", {{"context", contextId}});

        if (auto url = parseRudderPageContextId(contextId))
            openUrlFromControl(*url);
        else if (auto id = parseRudderTabId(contextId))
            focusTabById(*id);
    };

    rudder->onRankingMaterialsRequest = [this]
    {
        auto tabs = std::vector<PaletteTab> {};

        for (auto& window: windows)
            std::ranges::move(window->view.listPaletteTabs(), std::back_inserter(tabs));

        return std::optional {collectRudderRankingMaterials(std::move(tabs), pushedToRudder, {mru, history, places})};
    };

    // Rudder previewing a tab: show it, but never activate Grazer or raise
    // the window -- Rudder raises Grazer itself while the row is selected,
    // and a raise from here would land late, over wherever the user went.
    rudder->onPreview = [this](const std::string& contextId)
    {
        logEvent("rudder.preview", {{"context", contextId}});
        if (auto id = parseRudderTabId(contextId))
            if (auto [window, tab] = findTab(*id); tab != nullptr)
                window->view.showTabFromOutside(*tab, TabShowing::preview);
    };
}

// Tabs change in bursts (a navigation is a start, a title, a finish), so
// the push waits for the end of the event loop turn and goes once.
void Browser::scheduleRudderPush()
{
    if (rudderPushPending)
        return;

    rudderPushPending = true;
    Threads::callAsync(
        [this]
        {
            rudderPushPending = false;
            pushTabsToRudder();
        });
}

void Browser::pushTabsToRudder()
{
    if (!rudder)
        return;

    auto tabs = std::vector<RudderTab> {};
    auto* shownWindow = frontWindow();

    for (auto& window: windows)
        for (auto& tab: window->view.tabs)
            tabs.push_back({tab->id,
                            tab->title,
                            tab->url,
                            window.get() == shownWindow && tab.get() == window->view.activeTab});

    auto contexts = buildRudderContexts(tabs);

    if (contexts == pushedToRudder)
        return;

    pushedToRudder = contexts;
    rudder->pushContexts(std::move(contexts));
}

Control::TabList Browser::buildTabList()
{
    auto list = Control::TabList {};

    for (auto& window: windows)
    {
        for (auto& tab: window->view.tabs)
        {
            auto info = Control::TabInfo {};
            info.id = tab->id;
            info.title = tab->title.empty() ? tab->url : tab->title;
            info.url = tab->url;
            info.active = tab.get() == window->view.activeTab;
            info.failed = tab->failed;
            list.tabs.push_back(std::move(info));
        }
    }

    return list;
}

std::pair<BrowserWindow*, Tab*> Browser::findTab(std::int64_t id)
{
    for (auto& window: windows)
        if (auto* tab = window->view.findTab(id))
            return {window.get(), tab};

    return {nullptr, nullptr};
}

Control::Ack Browser::focusTabById(std::int64_t id)
{
    auto [window, tab] = findTab(id);

    if (tab == nullptr)
        return {false, "no open tab with id " + std::to_string(id)};

    mru.touch(normalizeURL(tab->url));
    window->view.showTabFromOutside(*tab, TabShowing::commit);
    window->raise();
    return {true, ""};
}

Control::Ack Browser::openUrlFromControl(const std::string& text)
{
    logEvent("url.open-external", {{"url", text}});

    if (text.empty())
        return {false, "no url given"};

    // A page already open is switched to rather than loaded again: links
    // from other apps and Rudder's favourites land on the tab they made
    // last time, in whichever window it's in.
    auto url = navigationURL(text);

    for (auto& window: windows)
    {
        if (auto* open = window->view.openTabFor(url))
        {
            mru.touch(normalizeURL(open->url));
            window->view.showTabFromOutside(*open, TabShowing::commit);
            window->raise();
            return {true, ""};
        }
    }

    auto* window = frontWindow();

    if (window == nullptr)
        return {false, "no open window"};

    // An open palette would preview its selection right back over the
    // new tab.
    window->view.hidePalette();
    window->view.openTab(url);
    window->raise();
    return {true, ""};
}

struct GrazerApp
{
    GrazerApp()
    {
        browser.start();

        // The menu bar is the app's, so its shortcuts act on the front window.
        AppMenu::install(browser.frontWindow()->window, getMenuActions());

        // URLs from the OS (a link opened with Grazer, `open -b audio.pond.grazer`,
        // `Grazer.exe <url>`) open as new tabs, like `--open-url`; ones that
        // launched Grazer waited in the queue for this window.
        OpenUrls::setHandler([this](const std::string& url)
                             { browser.openUrlFromControl(url); });
    }

    void runInFrontWindow(const std::function<void(BrowserView&)>& action)
    {
        if (auto* window = browser.frontWindow())
            action(window->view);
    }

    WebView* getFrontWindowPage()
    {
        auto* window = browser.frontWindow();
        return window != nullptr ? window->view.activePage() : nullptr;
    }

    AppMenu::Actions getMenuActions()
    {
        return {
            .reload =
                [this](bool bypassCache)
            {
                logEvent("menu.reload", {{"from-origin", bypassCache}});
                runInFrontWindow([&](BrowserView& view)
                                 { view.reloadActiveTab(bypassCache); });
            },
            .find =
                [this](const std::string& call)
            {
                logEvent("menu.find", {{"call", call}});
                runInFrontWindow([&](BrowserView& view) { view.findInPage(call); });
            },
            .newWindow =
                [this]
            {
                logEvent("menu.new-window");
                browser.openWindow();
            },
            .newTab =
                [this]
            {
                runInFrontWindow(
                    [](BrowserView& view)
                    { view.showPalette(PaletteMode::newTab, "menu-new-tab"); });
            },
            .openLocation =
                [this]
            {
                runInFrontWindow(
                    [](BrowserView& view)
                    {
                        view.showPalette(PaletteMode::goFromHere,
                                         "menu-open-location");
                    });
            },
            .savePage =
                [this]
            {
                logEvent("menu.save-page");

                if (auto* page = getFrontWindowPage())
                    BrowserEngine::savePage(*page);
            },
            .closeTab =
                [this]
            {
                logEvent("menu.close-tab");
                runInFrontWindow([](BrowserView& view) { view.closeActiveTab(); });
            },
            .closeAllTabs =
                [this]
            {
                logEvent("menu.close-all-tabs");
                runInFrontWindow([](BrowserView& view)
                                 { view.closeAllTabsExceptHome(); });
            },
            .toggleTabSidebar =
                [this]
            {
                logEvent("menu.toggle-tab-sidebar");
                runInFrontWindow([](BrowserView& view) { view.toggleTabSidebar(); });
            },
            .activePage = [this] { return getFrontWindowPage(); }};
    }

    ~GrazerApp() { logEvent("app.quit"); }

    Browser browser;
};

// --- Snapshot ------------------------------------------------------------------

// `Grazer --snapshot <out.png> [--palette | --palette-normal] [--sidebar] [--sidebar-keys "<keys>"] [--size <w>x<h>]
// [--js <script>] <url>...`: open the URLs as tabs (the last one in front) in a window of that size (1400x900 by
// default), wait for every page to load and settle, optionally open the palette over it or give the tab sidebar the
// keyboard and type space-separated VimEditor keys into it ("j j V k"),
// and save the window's own rendering -- chrome bar, page and palette -- as a PNG. Real Grazer
// pixels for the README on a machine where screencapture has no
// screen-recording grant. Runs beside the installed browser: no lock, no
// control server, and a separate profile, so it never touches its tabs.
struct SnapshotRequest
{
    std::string output;
    std::vector<std::string> urls;
    std::string script;
    bool palette = false;
    // The palette as Esc leaves it: normal mode, block caret, NORMAL label.
    bool paletteInNormalMode = false;
    bool sidebar = false;
    std::vector<std::string> sidebarKeys;
    int width = 1400;
    int height = 900;
};

static SnapshotRequest snapshotRequest;

struct SnapshotApp
{
    SnapshotApp()
    {
        BrowserEngine::supplyWebCryptoMasterKeyFrom(
            emberstore::appDataDirectory("pond", "GrazerSnapshot").str());
        browser.startSessionLog();
        window.setContentView(view);

        for (auto& url: snapshotRequest.urls)
            view.openTab(navigationURL(url));
    }

    static WindowOptions getOptions()
    {
        // Borderless, so a tiling window manager leaves its size alone.
        auto options = BrowserWindow::getOptions();
        options.flags = {};
        options.flags.add(WindowFlags::Borderless);
        options.width = snapshotRequest.width;
        options.height = snapshotRequest.height;
        options.showInactive = true;
        return options;
    }

    // 4 Hz: wait for every tab to finish loading, then ~3 s for late layout,
    // fonts and images; with --palette, open it and give it ~1.5 s to draw.
    void tick()
    {
        if (capturing || isAnyTabLoading())
            return;

        if (!snapshotRequest.script.empty() && !scriptRan)
        {
            runScriptInEveryTab();
            return;
        }

        if (++settledTicks < 12)
            return;

        if (showRequestedSidebarOrPalette())
        {
            settledTicks = overlaySettleStartTick;
            return;
        }

        captureSnapshot();
    }

    // Returns whether it showed one, which then needs time to draw.
    bool showRequestedSidebarOrPalette()
    {
        if (snapshotRequest.sidebar)
        {
            showSidebarAndTypeKeys();
            return true;
        }

        if (snapshotRequest.palette && !view.paletteOpen)
        {
            view.showPalette(PaletteMode::goFromHere, "snapshot");
            enterPaletteNormalModeIfRequested();
            return true;
        }

        return false;
    }

    void showSidebarAndTypeKeys()
    {
        view.focusTabSidebar("snapshot");

        for (auto& key: snapshotRequest.sidebarKeys)
            view.tabSidebar.handleVimKey(key);

        snapshotRequest.sidebar = false;
    }

    void enterPaletteNormalModeIfRequested()
    {
        if (!snapshotRequest.paletteInNormalMode)
            return;

        auto escape = Graphics::KeyEvent {};
        escape.keyCode = Graphics::KeyCode::Escape;
        view.palette.keyDown(escape);
    }

    bool isAnyTabLoading()
    {
        for (auto& tab: view.tabs)
            if (tab->view().isLoading())
                return true;

        return false;
    }

    // --js: run once every tab has loaded, then the settle wait starts
    // over -- e.g. hide a donation banner that isn't Grazer's to show.
    void runScriptInEveryTab()
    {
        scriptRan = true;
        settledTicks = 0;

        for (auto& tab: view.tabs)
            tab->view().evaluateJavaScript(snapshotRequest.script,
                                           &printScriptResult);
    }

    static void printScriptResult(const std::string& result,
                                  const std::string& error)
    {
        if (!result.empty() || !error.empty())
            std::fprintf(
                stderr, "grazer: --js: %s%s\n", result.c_str(), error.c_str());
    }

    // eacp's window snapshot lays web content over everything else, so the
    // palette (a GPU view above the tabs on screen) is drawn on afterwards.
    void captureSnapshot()
    {
        capturing = true;
        view.renderToImageAsync(snapshotScale)
            .then(
                [this](Image image)
                {
                    if (!image.isValid())
                    {
                        std::fputs("grazer: snapshot failed\n", stderr);
                        Apps::quit(1);
                        return;
                    }

                    if (view.paletteOpen)
                        drawImageOver(image,
                                      view.palette.renderToImage(snapshotScale));

                    image.save(FilePath {snapshotRequest.output});
                    Apps::quit(0);
                });
    }

    // Straight-alpha "source over" of a same-sized `overlay` onto `base`.
    static void drawImageOver(Image& base, const Image& overlay)
    {
        auto width = std::min(base.width(), overlay.width());
        auto height = std::min(base.height(), overlay.height());

        for (auto y = 0; y < height; ++y)
        {
            for (auto x = 0; x < width; ++x)
            {
                auto top = overlay.at(x, y);
                auto bottom = base.at(x, y);
                auto blend = [&](float over, float under)
                { return over * top.a + under * (1.f - top.a); };
                base.set(x,
                         y,
                         {blend(top.r, bottom.r),
                          blend(top.g, bottom.g),
                          blend(top.b, bottom.b),
                          1.f});
            }
        }
    }

    static constexpr auto snapshotScale = 2.f;
    static constexpr auto overlaySettleStartTick = 6;

    Browser browser;
    BrowserView view {browser};
    Window window {getOptions()};
    int settledTicks = 0;
    bool scriptRan = false;
    bool capturing = false;
    Threads::Timer timer {[this] { tick(); }, 4};
};

// --- CLI control commands -------------------------------------------------------

// A control command aimed at the running singleton. Reactivate is the internal
// "a duplicate launch lost the lock -- raise the existing window" case; the
// other three come straight from the CLI flags.
enum class ControlKind
{
    ListTabs,
    FocusTab,
    OpenUrl,
    Reactivate
};

struct ControlRequest
{
    ControlKind kind;
    std::int64_t tabId = -1;
    std::string url {};
};

namespace
{
// Handed to ControlClientApp, which Apps::run default-constructs and so cannot
// be passed the request directly.
std::optional<ControlRequest> pendingRequest;

[[noreturn]] void usageError(const std::string& message)
{
    std::fprintf(stderr, "grazer: %s\n", message.c_str());
    std::exit(2);
}

std::int64_t parseTabId(const std::string& text)
{
    try
    {
        return std::stoll(text);
    }
    catch (const std::exception&)
    {
        usageError("--focus-tab expects a numeric tab id, got '" + text + "'");
    }
}

// Recognises the control flags; returns nullopt for a plain launch. A known
// flag missing its argument is a hard usage error rather than a silent launch.
std::optional<ControlRequest>
    parseControlRequest(const std::vector<std::string>& args)
{
    for (std::size_t i = 1; i < args.size(); ++i)
    {
        const auto& arg = args[i];

        if (arg == "--list-open-tabs")
            return ControlRequest {.kind = ControlKind::ListTabs};

        if (arg == "--focus-tab")
        {
            if (i + 1 >= args.size())
                usageError("--focus-tab needs a tab id");

            return ControlRequest {.kind = ControlKind::FocusTab,
                                   .tabId = parseTabId(args[i + 1])};
        }

        if (arg == "--open-url")
        {
            if (i + 1 >= args.size())
                usageError("--open-url needs a url");

            return ControlRequest {.kind = ControlKind::OpenUrl, .url = args[i + 1]};
        }

        if (arg.starts_with("--"))
            usageError("unknown option '" + arg + "'");
    }

    return std::nullopt;
}
} // namespace

// A windowless app that dials the running instance, issues the pending command
// and quits with the result. It never creates a Window, so `./Grazer --...` acts
// on the existing browser without launching a second one. Missing instance:
// the dial never lands, onDisconnected reports "not running" and exits 1 (a
// duplicate-launch reactivate exits 0 silently -- a plain launch shouldn't
// error just because the peer raced away). A duplicate launch the running
// Grazer answered exits pondapp::exitCodeAnotherInstanceIsRunning.
struct ControlClientApp
{
    ControlClientApp()
    {
        // A control command is a quick round trip, not an app -- keep it out
        // of the Dock and the app switcher.
        eacp::Apps::setDockIconVisible(false);

        // A duplicate launch may carry URLs from the OS, which on macOS only
        // land once launching finishes; see forwardUrls.
        client.onConnected = [this]
        {
            connected = true;

            if (pendingRequest->kind == ControlKind::Reactivate)
                OpenUrls::afterLaunch([this] { dispatch(); });
            else
                dispatch();
        };

        client.onDisconnected = [this]
        {
            if (settled)
                return;

            settled = true;
            auto reactivate = pendingRequest->kind == ControlKind::Reactivate;

            if (!connected && !reactivate)
                std::fputs("grazer: not running\n", stderr);

            eacp::Apps::quit(reactivate || connected ? 0 : 1);
        };
    }

    void dispatch()
    {
        const auto& request = *pendingRequest;

        switch (request.kind)
        {
            case ControlKind::ListTabs:
                client.call<Control::TabList>("listTabs")
                    .then([this](const Control::TabList& list) { printTabs(list); },
                          [this](const std::string& error) { fail(error); });
                break;

            case ControlKind::FocusTab:
                client
                    .call<Control::Ack>("focusTab", Control::TabRef {request.tabId})
                    .then([this](const Control::Ack& ack) { reportAck(ack); },
                          [this](const std::string& error) { fail(error); });
                break;

            case ControlKind::OpenUrl:
                client.call<Control::Ack>("openUrl", Control::UrlRef {request.url})
                    .then([this](const Control::Ack& ack) { reportAck(ack); },
                          [this](const std::string& error) { fail(error); });
                break;

            case ControlKind::Reactivate:
                if (auto urls = OpenUrls::takePending(); !urls.empty())
                {
                    forwardUrls(urls);
                    break;
                }

                client.call<Control::Ack>("reactivate")
                    .then([this](const Control::Ack&)
                          { finish(pondapp::exitCodeAnotherInstanceIsRunning); },
                          [this](const std::string&)
                          { finish(pondapp::exitCodeAnotherInstanceIsRunning); });
                break;
        }
    }

    // A duplicate launch the OS started with URLs (`open -n`, a second copy of
    // the bundle, `Grazer.exe <url>`): open them in the running Grazer instead
    // of just raising it.
    void forwardUrls(const std::vector<std::string>& urls)
    {
        unanswered = urls.size();

        for (auto& url: urls)
            client.call<Control::Ack>("openUrl", Control::UrlRef {url})
                .then([this](const Control::Ack&) { answered(); },
                      [this](const std::string&) { answered(); });
    }

    void answered()
    {
        if (--unanswered == 0)
            finish(pondapp::exitCodeAnotherInstanceIsRunning);
    }

    // id, active marker, title, url -- tab-separated so `cut -f1` yields the id
    // to hand back to `--focus-tab`.
    void printTabs(const Control::TabList& list)
    {
        for (auto& tab: list.tabs)
            std::printf("%lld\t%s\t%s\t%s\n",
                        (long long) tab.id,
                        tab.active ? "*" : "",
                        tab.title.c_str(),
                        tab.url.c_str());

        finish(0);
    }

    void reportAck(const Control::Ack& ack)
    {
        if (!ack.ok && !ack.message.empty())
            std::fprintf(stderr, "grazer: %s\n", ack.message.c_str());

        finish(ack.ok ? 0 : 1);
    }

    void fail(const std::string& reason)
    {
        if (settled)
            return;

        std::fprintf(stderr,
                     "grazer: %s\n",
                     reason.empty() ? "request failed" : reason.c_str());
        finish(1);
    }

    void finish(int code)
    {
        if (settled)
            return;

        settled = true;
        eacp::Apps::quit(code);
    }

    bool connected = false;
    bool settled = false;
    std::size_t unanswered = 0;
    eacp::IPC::RpcClient client {Control::channelName, eacp::Time::MS {4000}};
};

namespace
{
// "<width>x<height>", e.g. 1280x800. Leaves the request alone if it doesn't parse.
void parseSnapshotSize(const std::string& size, SnapshotRequest& request)
{
    auto separator = size.find('x');

    if (separator == std::string::npos)
        return;

    auto* begin = size.data();
    auto* end = begin + size.size();
    std::from_chars(begin, begin + separator, request.width);
    std::from_chars(begin + separator + 1, end, request.height);
}

std::vector<std::string> splitSnapshotKeys(const std::string& keys)
{
    auto split = std::vector<std::string> {};
    auto stream = std::istringstream {keys};

    for (auto key = std::string {}; stream >> key;)
        split.push_back(key);

    return split;
}

// A snapshot flag and what it sets; `value` is the argument after it, for a flag that takes one.
struct SnapshotFlag
{
    std::string_view name;
    bool takesValue;
    void (*apply)(SnapshotRequest& request, const std::string& value);
};

constexpr SnapshotFlag snapshotFlags[] = {
    {"--palette", false, [](SnapshotRequest& request, const std::string&) { request.palette = true; }},
    {"--palette-normal",
     false,
     [](SnapshotRequest& request, const std::string&) { request.palette = request.paletteInNormalMode = true; }},
    {"--sidebar", false, [](SnapshotRequest& request, const std::string&) { request.sidebar = true; }},
    {"--sidebar-keys",
     true,
     [](SnapshotRequest& request, const std::string& value)
     {
         request.sidebar = true;
         request.sidebarKeys = splitSnapshotKeys(value);
     }},
    {"--size", true, [](SnapshotRequest& request, const std::string& value) { parseSnapshotSize(value, request); }},
    {"--js", true, [](SnapshotRequest& request, const std::string& value) { request.script = value; }},
};

std::optional<SnapshotFlag> findSnapshotFlag(const std::string& argument)
{
    for (auto& flag: snapshotFlags)
        if (flag.name == argument)
            return flag;

    return std::nullopt;
}

SnapshotRequest parseSnapshotRequest(int argc, char* argv[])
{
    auto request = SnapshotRequest {};
    request.output = argv[2];

    for (int i = 3; i < argc; ++i)
    {
        auto argument = std::string {argv[i]};
        auto flag = findSnapshotFlag(argument);

        if (!flag)
            request.urls.push_back(argument);
        else if (!flag->takesValue)
            flag->apply(request, {});
        else if (i + 1 < argc)
            flag->apply(request, argv[++i]);
    }

    return request;
}

int runSnapshot(int argc, char* argv[])
{
    snapshotMode = true;
    snapshotRequest = parseSnapshotRequest(argc, argv);
    return eacp::Apps::run<SnapshotApp>();
}

// Plain launch, maybe carrying URLs from the OS -- start catching them
// before the loop runs, whichever instance ends up opening them.
int runBrowser(int argc, char* argv[])
{
    using namespace eacp;

    OpenUrls::listen();

    // Hold the per-user singleton for the whole process; the
    // static locals outlive Apps::run, so the lock is released only at exit
    // (or by the kernel on a crash). Losing it means another Grazer already owns
    // the window -- raise that one and go, don't open a second.
    static IPC::Lock instanceLock {Control::lockName};
    static IPC::ScopedLock held {instanceLock};

    if (!held)
    {
        pendingRequest = ControlRequest {.kind = ControlKind::Reactivate};
        return Apps::run<ControlClientApp>();
    }

    pondcrashreports::startCrashReports(
        {.appName = "Grazer", .release = pond::getVersionString()}, argc, argv);

    return Apps::run<GrazerApp>(argc, argv);
}
} // namespace

int main(int argc, char* argv[])
{
    using namespace eacp;

    if (auto handlerExitCode = pondcrashreports::runCrashHandlerIfRequested(argc, argv))
        return *handlerExitCode;

    if (auto crashesExitCode = pondcrashreports::runCrashesCommandIfRequested(
            {.appName = "Grazer"}, argc, argv))
        return *crashesExitCode;

    Apps::setCommandLineArgs(argc, argv);

    // Every mode below but a plain launch prints, if only an error.
    if (argc > 1 && std::string {argv[1]}.starts_with("--"))
        ::Console::attachToParent();

    if (argc >= 4 && std::string {argv[1]} == "--snapshot")
        return runSnapshot(argc, argv);

    // An explicit control flag never launches a window: talk to the running
    // instance and exit.
    if (auto request =
            parseControlRequest(pondcrashreports::getArgumentsWithoutCrashForTesting(argc, argv)))
    {
        pendingRequest = request;
        return Apps::run<ControlClientApp>();
    }

    return runBrowser(argc, argv);
}
