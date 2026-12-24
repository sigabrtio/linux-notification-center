# Linux Notification Center

Keeps a history of your desktop notifications, so you can find, open and dismiss them later, even
after their popups are gone.

- **Everything in one place:** browse by status (live, expired, dismissed), by day or by app.
- **Pick up where you left off:** click a notification to open its file, link or app.
- **Works with your desktop:** it runs alongside the desktop's own notifications and does not replace
  them. Dismissing one here closes its popup too.
- **Private:** the history is stored in a database on your computer, in a folder only you can read,
  and is not sent anywhere.

It is made and tested for **KDE Plasma**. See [Known limitations](#known-limitations) for others.

## Install

The app and its background service come as one snap. It is not in the Snap Store yet, so
[build it](#build-the-snap) first, then install the file:

```bash
sudo snap install --classic --dangerous ./linux-notification-center_0.1.0_amd64.snap
```

`--dangerous` is needed for any snap that does not come from the store. `--classic` gives the snap
the same access as an ordinary program: recording notifications means watching the session bus, which
confined snaps may not do.

The service starts by itself. Open **Notification Center** from the application menu to see your
notifications. Only those that arrive while the service runs are recorded.

Removing the snap **deletes the saved history**. Installing a newer version over the old one keeps it.

## How it works

| Part | What it does | Built with | Details |
|---|---|---|---|
| **Server**, `notification-centerd` | Records notifications in an SQLite database and serves them as HTTP/JSON over a Unix socket | C++, Bazel | [README](notification-center-server/README.md) |
| **Client library** | The server's API for C++ programs | C++, CMake | [README](notification-center-client/README.md) |
| **KDE app**, `notification-center` | Shows the history, with a system tray icon | Qt 6, Kirigami, CMake | [README](notification-center-client/qt/README.md) |

```mermaid
flowchart LR
    apps["Your apps"] -- notifications --> bus(("D-Bus<br/>session bus"))
    bus --> desktop["Desktop<br/>(shows the popup)"]
    bus -. copies .-> server["notification-centerd"]
    server --> db[("SQLite<br/>database")]
    app["Notification Center<br/>(KDE app)"] -- "HTTP/JSON over<br/>a Unix socket" --> server
```

Other programs, even `curl`, can use the same socket: see the [API](notification-center-server/README.md#api).

## Build from source

The server needs [Bazelisk](https://github.com/bazelbuild/bazelisk/releases) (installed as `bazel`) and
`libsystemd-dev`. The client's packages are listed in
[its README](notification-center-client/README.md#development-setup-kubuntu--ubuntu).

Server, from the repository root:

```bash
bazel test //notification-center-server/...
bazel run //notification-center-server/src/main:notification_centerd
```

Client, from `notification-center-client`, with the server running:

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
build/debug/bin/notification-center
```

Before opening a pull request, format the C++ code (CI checks it):

```bash
bazel run //tools/format
```

### Build the snap

Needs [snapcraft](https://snapcraft.io/docs/snapcraft) and LXD. Only committed changes are included, and
after a new commit the parts that changed must be cleaned first:

```bash
snapcraft clean client server
snapcraft pack
```

## Known limitations

- **Only KDE Plasma has been tested.** On other desktops, notifications from Flatpaks and some snaps may
  be recorded twice. Turning off `portal_enabled` avoids that: see
  [Configuration](notification-center-server/README.md#configuration).
- **Notifications are missed while the service is not running.**
- **Clicking a notification cannot trigger the app's own action**, such as opening one particular
  conversation. It opens the notification's file or link, or else the app.

## License

Copyright (C) 2026 Amartya Datta Gupta

This program is free software; you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even
the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
[GNU General Public License](LICENSE) for more details.

The libraries it uses have their own licenses.
