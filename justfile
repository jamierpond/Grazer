# Grazer dev commands. Each recipe hands off to scripts/<recipe>.mjs, which
# picks the macOS or Windows variant (scripts/<recipe>-<macos|windows>.mjs).

set windows-shell := ["cmd.exe", "/c"]

# Ninja drives cl directly on Windows, so it needs the Visual Studio environment.
msvc := if os() == "windows" { "powershell -NoProfile -ExecutionPolicy Bypass -File scripts/with-msvc.ps1" } else { "" }

# Show the recipe list by default.
default:
    @just --list

[doc('Configure (if needed) + build Grazer for the current platform')]
build:
    {{msvc}} node scripts/build.mjs

[doc('Build + run the unit tests in build-test/ (leaves build/ alone)')]
test:
    {{msvc}} node scripts/test.mjs

[doc("Build everything, then run clang-tidy (eacp's checks) over Grazer's sources; fails on any finding")]
[unix]
tidy: build
    cmake --build build
    scripts/tidy.sh build

[doc('Build + launch Grazer')]
run:
    {{msvc}} node scripts/run.mjs

[doc('For now installs the line-coverage build (just install-without-coverage for the normal one): Release (locked deps) into ~/.local/libexec/grazer/Grazer.app (+ ~/.local/bin/grazer), keeping the old and new programs for coverage-report. --keep-running leaves a running Grazer up')]
[macos]
install *args: coverage-build
    {{line_coverage}} keep
    node scripts/install.mjs --line-coverage {{args}}
    {{line_coverage}} keep

[doc('Build Release (locked deps) + install to %LOCALAPPDATA%\Programs\Grazer. --keep-running leaves a running Grazer up')]
[windows]
install *args:
    {{msvc}} node scripts/install.mjs {{args}}

[doc('Build Release (locked deps) without line coverage + install: ~/.local/libexec/grazer/Grazer.app (+ ~/.local/bin/grazer), or %LOCALAPPDATA%\Programs\Grazer on Windows. --keep-running leaves a running Grazer up')]
install-without-coverage *args:
    {{msvc}} node scripts/install.mjs {{args}}

[doc('List the crash reports nobody has marked fixed here and on other machines (list [HOST ...]), or mark one fixed (mark-fixed HOST ID); reads the script from build-test, which just test configures')]
crash-reports *arguments:
    python3 build-test/PondCrashReports/crash-reports.py --app Grazer {{arguments}}

[doc('Move branch-pinned deps (eacp@jp/develop, PondDev@main, Rudder@main, ...) to their latest commits in lockstep.lock; builds nothing')]
update-deps:
    {{msvc}} node scripts/update-deps.mjs

[doc('Delete the build directory')]
clean:
    node scripts/clean.mjs

[doc('Rebuild Assets/Icon/Icon.png + Icon.ico from Source.png (needs ImageMagick 7)')]
icon:
    bash scripts/make-icons.sh

[doc('clang-format every tracked source in place')]
[unix]
format:
    git ls-files '*.h' '*.cpp' '*.mm' | xargs clang-format -i

# ---- Line coverage: which lines of Grazer's own code a normal day runs ----

# Quoted so line-coverage.py expands ~ on each machine it runs on, not the shell here.
line_coverage := "python3 build-coverage/PondLineCoverage/line-coverage.py --app Grazer --program Grazer --installed-in '~/.local/libexec/grazer/Grazer.app/Contents/MacOS' --own-code-folder Source --own-code-folder Lib --not-own-code-folder Tests"

[doc('Build Release Grazer with line-coverage counters, in build-coverage')]
[macos]
coverage-build:
    node scripts/coverage-build.mjs

[doc('Print the code that never ran in any installed coverage build, largest first, and write an HTML per-line view')]
[macos]
coverage-report *arguments:
    {{line_coverage}} report {{arguments}}

[doc("Copy a host's line-coverage counts and its programs here, for coverage-report")]
[macos]
coverage-collect-from-host host *arguments:
    {{line_coverage}} collect {{host}} {{arguments}}

[doc('Delete the line-coverage counts and kept programs here, or on user@host')]
[macos]
coverage-reset host="" *arguments:
    {{line_coverage}} reset {{host}} {{arguments}}

[doc("Show Grazer's App ID, capabilities, profiles and Developer ID certificates in the Apple developer account (show), or create the provisioning profile Grazer is signed with (create-profile developer-id|development PATH), or register a Mac so development profiles cover it (register-mac NAME UDID). Needs APPLE_API_KEY_ID, APPLE_API_ISSUER_ID and APPLE_API_KEY_PATH")]
[macos]
apple-developer-account *arguments:
    node scripts/apple-developer-account.mjs {{arguments}}

[doc('Save snapshots of the tab sidebar at several window shapes into a folder (needs just build)')]
[macos]
snapshot-tab-sidebar output_dir:
    scripts/snapshot-tab-sidebar-macos.sh {{output_dir}}
