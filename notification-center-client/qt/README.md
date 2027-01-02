# Notification Center (KDE app)

Qt 6 + Kirigami front end for `notification-centerd`, built with the rest of the client by CMake
(see `../CMakeLists.txt`).

## Build dependencies

See [the client README](../README.md#development-setup-kubuntu--ubuntu) for the packages to install.

## Layout

| Path | What |
|---|---|
| `src/main.cpp` | App setup: `KAboutData`, translations, single instance, QML engine, closing to the tray |
| `src/tray_icon.*` | The system tray icon: shows/hides the window, unread count in the tooltip |
| `src/app_info.hpp.in` | The app id, filled in by CMake from `NCC_APP_ID` |
| `app.desktop.in` | Launcher entry, generated as `<app id>.desktop` |
| `src/backend/` | C++ the QML uses: `NotificationBackend` (talks to the daemon off the UI thread; the overview's lists, the paged category or app, the apps), `AppsModel` (the Apps grid), `NotificationSection` (one list: its filter, its rows and their total), `NotificationModel` (rows ordered and grouped by app), `click_target` (what clicking a notification opens), `markup` (body markup made safe to show), `DaemonLauncher` (starts the daemon, in the snap), `AutostartFile` (what starts at login) |
| `src/qml/` | The UI: `Main.qml` (window and sidebar), `OverviewPage.qml` (All Notifications), `OverviewSection.qml` (one of its lists, with Show all), `CategoryPage.qml` (one category, paged), `AppsPage.qml` (the Apps grid), `AppPage.qml` (one app's notifications, paged), `PageHeader.qml` (a page's title and buttons, drawn as part of the page rather than a toolbar, with the app menu last), `AboutAppPage.qml` (About, from the app menu), `NotificationEntry.qml` (a row: its slice of its group's box), `NotificationDelegate.qml` (one notification's text, time and dismiss button), `SettingsPage.qml` |
| `src/settings/` | Settings schema (KConfigXT), generated into `NotificationCenterConfig` |

Run from the build tree: `build/debug/bin/notification-center`. No install is needed (see the
[client README](../README.md#running-without-installing)).

## Behaviour

- **Categories:**

  | Category | Statuses |
  |---|---|
  | Live | `OPEN` (still showing, including progress notifications an app keeps updating) |
  | Expired | `EXPIRED` (the popup timed out; never dismissed) |
  | Dismissed | `DISMISSED`, `CLOSED_BY_APP`, `CLOSED_UNDEFINED` |

  Live and Expired together are *unread*.

- **Sidebar:** All Notifications, then the three categories with their totals, then Apps, then Settings.
  On narrow windows it folds away behind a menu button.
  - **All Notifications** (the overview): Unread (Live; Expired by Today / Yesterday / Older),
    then Dismissed (Today / Yesterday / Older). Each list shows its newest 10; when it has more,
    "Show all N…" opens that category filtered to that day.
  - **Live / Expired / Dismissed**: the whole category, 50 a page, with Previous / Next.
  - **Apps**: a grid of every app with notifications stored (`GET /v1/apps`), alphabetical, each
    icon with a badge of its unread notifications. Clicking one opens its page (← back to the grid):
    all its notifications, any status, newest first, 50 a page. Live ones are in bold, like unread
    mail; expired ones have an "Expired" badge; both have ×. Dismissed ones look as elsewhere, and a
    notification you dismiss here stays listed, as dismissed. **Dismiss All** dismisses the app's
    unread notifications (every page, as of the last refresh, like Mark All as Read) and **Clear
    History** deletes its dismissed ones (after asking). An app whose notifications are all deleted
    leaves the grid.

  Every list is grouped by app. Each app group is one box: the app's icon with its name under it
  on the left, and its notifications on the right, separated by lines. The icon is the newest
  notification's (apps such as System Notifications send a different one each time). App groups
  are ordered by their newest notification; within a group, newest first. On a paged view, an
  app's notifications can fall on more than one page. Clicking an app's icon or name opens its page, as in Apps.

  Every row shows when the notification arrived (the time for today's, else date and time; the
  full date on hover). "Today", "Yesterday" and "Older" are by local midnight.

- **Dismissing** (the × on a row) and **Mark All as Read** go to the daemon, which records the
  dismissal and then closes the popups still on the desktop; the app refreshes once the daemon
  has answered, so what it shows is never ahead of or behind the database. If an app replaced a
  notification after the last refresh (new text, same notification), × leaves it unread and the
  refresh shows the new content, and Mark All as Read skips it. Mark All as Read is on
  the overview (all unread), and on the Live and Expired pages (that category, and that day when
  the page shows one). It covers every page, up to the newest notification as of the last
  refresh: one that arrives while you look stays unread. **Clear History** (Dismissed and the
  overview) deletes every dismissed notification; on an app's page, only that app's. Dismissing a notification on the desktop moves
  it to Dismissed at the next refresh.

- **Refreshing:** only the open page is fetched, every few seconds (Settings → "Refresh every",
  3 s by default), and at once when you switch to it. Each refresh also brings the sidebar's and
  the tray's totals up to date (on a category page, with three count-only requests).

- **Starting the daemon** (snap only): when nothing answers on the default socket, the app starts
  `notification-centerd`, trying at most every 10 seconds, and it keeps running after the app quits. If the
  daemon that answers has another version (one left running from before an update), the app starts its own
  with `--replace`, once. The snap turns this on with `NCC_DAEMON_COMMAND`; without it, as in a build from
  source, the app never starts the daemon.

- **At login** (snap only): the app keeps two `.desktop` files that snapd reads at login, each with a switch in
  Settings, both on by default: one starts the daemon, the other the app itself with `--background`, as only a
  tray icon. Since the app starts the daemon, the first switch has no effect while the second is on, and is
  greyed out. The snap says where the files go with `NCC_DAEMON_AUTOSTART_FILE` and `NCC_TRAY_AUTOSTART_FILE`.

- **Tray icon:** a bell, shown in the tray while there are unread notifications and tucked into the
  tray's overflow otherwise. Left click shows or hides the window; the menu has Quit.
- **Closing the window** hides it to the tray (Settings → "Keep running in the system tray when
  closed" turns that off). Without a system tray, closing quits.
- **Starting it again** brings the running window back instead of opening a second copy (unless with
  `--background`, which starts it without showing the window).
- **Body markup** is shown as Qt StyledText (built into Qt Quick, no extra library): bold, italic, underline,
  line breaks and web links. Images are replaced by their alt text, since loading one could fetch a remote
  image and tell the sender you read it; other tags are dropped, keeping their text. Clicking a link opens only
  that link (`http`/`https` only). Sanitising in `src/backend/markup.{hpp,cpp}`.
- **Clicking a notification** (its text; the tooltip says what opens) opens, in order of preference: the file
  or page it is about (the `x-kde-urls` hint, e.g. a screenshot or a download), else the first web link in its
  body, else the app that sent it (its `desktop-entry` hint, or an installed app with its name). The app's own
  click action (`ActionInvoked`) can't be used: only the desktop's notification server may send it, and apps
  forget it once the popup closes. Starting an app that is already running raises it if the app does that
  (most single-window apps); some, such as Firefox, open a new window instead. Logic in
  `src/backend/click_target.{hpp,cpp}`, launching (KIO) in `NotificationBackend::open`.
- **App menu** (☰, rightmost on every page): About, and Quit, which exits even when closing the window would
  only hide it to the tray. The About page's description, license and homepage link are set in `main.cpp`.
- **Shortcuts:** F5 refresh, Ctrl+Q quit.
