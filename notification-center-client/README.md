# notification-center-client

Clients for [notification-centerd](../notification-center-server/README.md): a C++ client library
and a KDE app. They talk to the daemon over its Unix socket
(`$XDG_RUNTIME_DIR/notification-center.sock`, HTTP/JSON) and share no code with it.

Built with **CMake** (unlike the server, which uses Bazel): the KDE app needs Qt's and KDE's CMake
tooling. Bazel ignores this folder (see `../.bazelignore`).

## Development setup (Kubuntu / Ubuntu)

Compiler and build tools:

```bash
sudo apt install g++ cmake ninja-build
```

[Bazelisk](https://github.com/bazelbuild/bazelisk/releases), installed as `bazel`, for
formatting (see [Formatting](#formatting)): the client builds with CMake, but the repository's
formatter runs through Bazel, which also builds the server. It reads the Bazel version from
`.bazelversion` and downloads it.

Qt 6 and KDE Frameworks 6, for the KDE app (`qt/`):

```bash
sudo apt install qt6-base-dev qt6-declarative-dev qt6-declarative-dev-tools extra-cmake-modules libkirigami-dev kirigami-addons-dev libkf6coreaddons-dev libkf6i18n-dev libkf6config-dev libkf6dbusaddons-dev libkf6statusnotifieritem-dev libkf6kio-dev
```

| Package | Provides |
|---|---|
| `qt6-base-dev` | Qt Core, Gui, Widgets, Concurrent |
| `qt6-declarative-dev` | QML and Qt Quick |
| `qt6-declarative-dev-tools` | QML compiler, `qmllint`, `qmlformat`, `qmlls` (QML language server) |
| `extra-cmake-modules` | KDE's CMake helpers (ECM) |
| `libkirigami-dev` | Kirigami, KDE's QML UI components |
| `kirigami-addons-dev` | Kirigami Addons (`FormCard`, used for the settings page) |
| `libkf6coreaddons-dev` | `KAboutData` |
| `libkf6i18n-dev` | Translations (`i18n()`) |
| `libkf6config-dev` | Settings (KConfig / KConfigXT) |
| `libkf6dbusaddons-dev` | `KDBusService` (single instance) |
| `libkf6statusnotifieritem-dev` | `KStatusNotifierItem` (the system tray icon) |
| `libkf6kio-dev` | KIO, KService and KGuiAddons: opening a notification's file, link or app when clicked |

Optional, but useful when working on the UI:

```bash
sudo apt install kirigami-gallery qtcreator gammaray clazy
```

| Package | Why |
|---|---|
| `kirigami-gallery` | Live catalogue of every Kirigami component, with source |
| `qtcreator` | IDE with the best QML support (QML debugger and profiler) |
| `gammaray` | Inspect a running app's QML tree, properties and models |
| `clazy` | Qt-specific static analysis |

The other dependencies (cgrapht, cpp-httplib, nlohmann/json, Catch2) are downloaded by CMake at
configure time, pinned by checksum in `cmake/NccDependencies.cmake`. Configuring therefore needs
network access the first time.

### Formatting

The C++ style for the whole repository is in [`.clang-format`](../.clang-format) at its root: braces
on the same line, 4-space indents, namespace contents indented (nested ones too), `public:` /
`private:` level with `class`, `case` indented inside `switch`, braces on every `if` and loop, lines
up to 120 characters. Format before opening a pull request; a CI check (the Format workflow) fails
one whose files differ. From the repository root (from a subdirectory, the commands cover only
that directory):

```bash
bazel run //tools/format                # format every file in place
bazel run //tools/format:format.check   # only check, as CI does
```

Bazel runs [rules_lint](https://github.com/aspect-build/rules_lint) with the clang-format pinned in
`MODULE.bazel` (22.1.8, downloaded and checksum-verified on first use), so everyone formats with the
same binary as CI, whatever clang-format the system has, if any. This covers the client too, although
its build is CMake. Editors that format with clang-format (Qt Creator, CLion, clangd) read
`.clang-format` but use their own clang-format; if it is not version 22, run the command above
before committing.

## Build, test, run

```bash
cmake --preset debug            # configure into build/debug
cmake --build --preset debug    # build
ctest --preset debug            # run the tests
build/debug/bin/notification-center        # the KDE app
```

Presets (`CMakePresets.json`): `debug`, `release`, and `lib-only`, which skips the KDE app and so
needs none of the Qt/KDE packages.

The daemon must be running for the app to show anything (see the server's README).

### Running without installing

Nothing needs installing to develop or test: the app runs straight from `build/debug/bin`, with its
QML compiled in, and the tray icon, single instance and settings all work from there. Installing
only adds the launcher entry and app icon to the menu. One harmless warning comes from not
installing: the desktop portal logs `App info not found for 'org.example.notificationcenter'`.

To try settings without touching your real ones (`~/.config/notificationcenterrc`), give the app
its own config folder:

```bash
XDG_CONFIG_HOME=/tmp/nc-config build/debug/bin/notification-center
```

### App id

The app's reverse-DNS id (`org.example.notificationcenter` for now) is its D-Bus name, Wayland app
id and `.desktop` file name. It is set in one place, `NCC_APP_ID` in `qt/CMakeLists.txt`, and can
be overridden at configure time:

```bash
cmake --preset debug -DNCC_APP_ID=io.github.yourname.NotificationCenter
```

## Layout

| Path | What |
|---|---|
| `lib/` | The client library (`ncc::client`): socket path resolution, API calls, models. `headers/`, `src/`, `tests/` |
| `qt/` | The KDE app (Qt 6 + Kirigami); see [qt/README.md](qt/README.md) |
| `cmake/` | Third-party dependencies and shared warning flags |
