add_executable(GrazerTests
        DownloadTests.cpp
        ErrorPageTests.cpp
        HistoryTests.cpp
        MruTests.cpp
        PaletteKeysTests.cpp
        PasskeyCredentialMetadataTests.cpp
        PasskeyTests.cpp
        PlacesTests.cpp
        RudderContextsTests.cpp
        SettingsTests.cpp
        SitesTests.cpp
        TabExpiryTests.cpp
        TabSidebarTests.cpp
        TabMatchTests.cpp
        TabViewingTests.cpp)

target_link_libraries(GrazerTests PRIVATE NanoTest NanoTestMain GrazerBrowser)
nano_discover_tests(GrazerTests)
