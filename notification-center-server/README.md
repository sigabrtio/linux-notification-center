# notification-center-server

`notification-centerd` is a per-user Linux daemon that keeps a history of desktop notifications.
It watches the D-Bus session bus for notifications sent by applications, records each one in an
embedded SQLite database, and serves that history over an HTTP/JSON API on a Unix domain socket,
the same way `dockerd` serves its API. Clients such as `notification-center-client` (in this
repository) or plain `curl` query and dismiss notifications through that socket.

It runs alongside your desktop's notification server (plasmashell, gnome-shell, dunst, mako, ...);
it does not replace it or change how notifications are shown.

## Contents

- [Architecture at a glance](#architecture-at-a-glance)
- [Components](#components)
- [How a notification is recorded](#how-a-notification-is-recorded)
- [Threads and concurrency](#threads-and-concurrency)
- [API](#api)
- [Storage](#storage)
- [Lifecycle and systemd integration](#lifecycle-and-systemd-integration)
- [Files and paths](#files-and-paths)
- [Configuration](#configuration)
- [Building, testing and running](#building-testing-and-running)
- [Dependencies](#dependencies)
- [Source layout](#source-layout)
- [Known limitations and next steps](#known-limitations-and-next-steps)

## Architecture at a glance

```mermaid
flowchart LR
    app["Applications<br/>(notify-send, mail, chat, ...)"]
    ns["Desktop notification server<br/>(owns org.freedesktop.Notifications)"]
    bus(("D-Bus<br/>session bus"))

    subgraph daemon["notification-centerd"]
        direction TB
        listener["NotifyInterfaceListener, PortalListener<br/>(bus monitors, a worker thread each)"]
        server["NotificationCenterServer<br/>(HTTP/JSON, thread pool)"]
        repo["NotificationRepository"]
        wrapper["SqliteWrapper"]
        listener --> repo
        server --> repo
        repo --> wrapper
    end

    db[("SQLite database<br/>notifications.db")]
    sock{{"Unix socket<br/>$XDG_RUNTIME_DIR/notification-center.sock"}}
    client["Clients<br/>(notification-center-client, curl)"]

    app -- "Notify(...)" --> bus
    bus -- "Notify(...)" --> ns
    ns -- "reply: id" --> bus
    bus -. "copies of Notify + reply,<br/>portal AddNotification<br/>(BecomeMonitor)" .-> listener
    wrapper --> db
    server --- sock
    client -- "HTTP over the socket" --> sock
```

The daemon has two halves that share one database:

- **Ingest** (`NotifyInterfaceListener`, `PortalListener`): passively watches the session bus and writes every new
  notification to the database with status `OPEN`.
- **Serve** (`NotificationCenterServer`): answers API requests on the Unix socket, reading from
  the database and marking notifications `DISMISSED`.

## Components

All code lives in namespace `nc`. Public headers are in `headers/notification_center/`,
implementations in `src/lib/`, in `app/`, `listeners/`, `server/` and `utils/`.

| Component | Files | Responsibility |
|---|---|---|
| `SqliteWrapper` | `sqlite_wrapper.hpp/.cpp` | Owns the SQLite connection. Runs an init script on open, executes statements with `?` placeholders bound from `SqliteParams` (never pasted into SQL), and returns `cgrapht::Result<…, SqliteError>` instead of throwing. |
| `NotificationRepository` | `notification.hpp`, `notification.cpp` | The data access layer: `record_notification` (new or replaced), `record_portal_notification` (matched by content), `record_close`, `dismiss` and `dismiss_matching` (unread notifications become `DISMISSED`; they report which were `OPEN`), `update_status`, `batch_update_status` (it and `dismiss` can require the `updated_at` the client saw), `list_notifications` (a `NotificationFilter`: statuses, an optional creation-time range and an optional app; with history), `count_notifications` (same filter), `read_consistently` (runs several reads in one transaction, so a page and its total agree), `delete_by_status` (optionally one app's), `list_apps` (the apps table with counts); recording a notification also upserts its app. Each write is one transaction. Turns wrapper errors into `std::runtime_error`. Holds only a reference to the wrapper, so several repositories can share one connection. |
| `DBusListener` | `listener.hpp`, `listeners/dbus_listener.cpp` | Base class of the listeners. Connects to the session bus with sd-bus, turns the connection into a bus monitor for the subclass's match rules, and runs a worker thread that passes each message to the subclass's `handle()`. `open()` / `close()`. |
| `NotifyInterfaceListener` | `listener.hpp`, `listeners/notify_listener.cpp` | Pairs each `Notify` call with the server's reply and stores the result; records closes. |
| `PortalListener` | `listener.hpp`, `listeners/portal_listener.cpp` | Stores what the desktop portal passes to the desktop. |
| `MonitorConfig` | `monitor_config.hpp/.cpp` | Which notification sources to record, read from the configuration file (see [Configuration](#configuration)). The server creates a listener for each enabled one. |
| `app_name_for_id()` | `desktop_file.hpp/.cpp` | An app's name from its desktop file, for portal notifications, which only carry the app's id. |
| `NotificationCloser` | `listener.hpp`, `listeners/notification_closer.cpp` | A second, ordinary bus connection (the monitor cannot send) that asks the notification server to close the popups of notifications dismissed through the API: `CloseNotification(dbus_id)`, sent to the unique name that showed it, without waiting for an answer. Skips notifications from another login's bus, whose ids could now name someone else's popup. |
| `NotificationCenterServer` | `server.hpp`, `notification_server.cpp` | Top-level object. Owns the listeners, a closer and a repository, binds the Unix socket and serves the HTTP API with cpp-httplib. `start()` / `stop()`. |
| `InstanceLock` | `instance_lock.hpp/.cpp` | RAII `flock()` on a lock file next to the database, so only one daemon uses a database at a time. |
| `notifications_schema()`, `upgrade_notifications_schema()` | `notification.cpp` | The `CREATE TABLE IF NOT EXISTS` script for the first version of the table, and the migrations that bring it up to date (see [Storage](#storage)). Shared by the daemon and the tests. |
| `main` | `src/main/main.cpp` | Process entry point: argument parsing, paths, lock, database, server, systemd readiness notification and signal handling. |

Ownership is strictly nested, so plain members and references are used throughout (no shared
pointers):

```
main()
 ├── InstanceLock                 (declared first, released last)
 ├── SqliteWrapper db             (the only SQLite connection)
 └── NotificationCenterServer     (references db)
      ├── NotifyInterfaceListener → its own NotificationRepository → db
      ├── PortalListener          → its own NotificationRepository → db
      ├── NotificationRepository  → db
      └── httplib::Server + thread
```

## How a notification is recorded

Applications do not broadcast notifications. They make a private method call,
`org.freedesktop.Notifications.Notify`, to whichever process owns that bus name, and the
notification's id only exists in the reply. A normal D-Bus subscription (match rule) cannot see
either message, because both are addressed to someone else.

The listener therefore calls `org.freedesktop.DBus.Monitoring.BecomeMonitor`, the same mechanism
`dbus-monitor` and `busctl monitor` use. The bus then sends the monitor a copy of every message
matching these rules (plus one for the [desktop portal](#portal-notifications)):

```
type='method_call',interface='org.freedesktop.Notifications',member='Notify'
type='method_return',sender='org.freedesktop.Notifications'
type='error',sender='org.freedesktop.Notifications'
type='signal',interface='org.freedesktop.Notifications',member='NotificationClosed'
```

A user may monitor their own session bus; no extra privileges are needed. A monitor connection
can only receive, never send.

```mermaid
sequenceDiagram
    participant App as Application
    participant Bus as Session bus
    participant NS as Notification server
    participant L as NotifyInterfaceListener
    participant DB as SQLite

    App->>Bus: Notify(app_name, replaces_id, icon, summary, body, ...) [serial 7]
    Bus->>NS: Notify(...)
    Bus-->>L: copy of the call
    Note over L: remember (sender, serial 7) → every Notify argument, hints as JSON, now()
    NS->>Bus: method_return(id = 54) [reply_serial 7]
    Bus->>App: id = 54
    Bus-->>L: copy of the reply
    Note over L: match (destination, reply_serial 7) to the pending call
    L->>DB: record_notification {bus_id, sender, serial 7, server, dbus_id 54, ...}
    Note over NS: later: popup expires, user dismisses it, or the app closes it
    NS->>Bus: signal NotificationClosed(54, reason)
    Bus-->>L: copy of the signal
    L->>DB: record_close(bus_id, server, 54, status for reason)
```

Details:

- A call is identified by **(caller's unique bus name, serial)**, because serials are only unique
  per connection. Replies are matched on (destination, reply serial).
- **Identity across sessions.** Unique bus names (`:1.275`) are never reused while one bus runs,
  but every login starts a new bus that counts from `:1.1` again; serials and the server's
  `dbus_id`s repeat too (the latter whenever plasmashell restarts). So the listener asks the bus
  for its id at startup (`org.freedesktop.DBus.GetId`, 128 random bits, new for each bus) and a
  notification's key is **(bus_id, sender_id, serial)**. That key never repeats.
- **Closes and replacements** are matched on **(bus_id, server_name, dbus_id)**: the id the server
  assigned only means something to that server on that bus. `server_name` is the unique name
  that sent the reply (or the signal).
- **A replacement** (`Notify` with `replaces_id` ≠ 0, as a download progress popup sends) gets the
  same `dbus_id` back, so `record_notification` finds the existing row and updates its content
  and `updated_at` instead of adding one. If the notification had been closed meanwhile, it is
  `OPEN` again (with a history entry): the app showed it again.
- **NotificationClosed** maps its reason to a status: 1 → `EXPIRED`, 2 → `DISMISSED`,
  3 → `CLOSED_BY_APP`, anything else → `CLOSED_UNDEFINED`. Only an `OPEN` notification changes;
  a close for one the daemon never saw (or already closed) is logged and ignored. Plasma sends
  reason 1 when a popup times out, even though the notification stays in its bell history: hence
  the app counts `EXPIRED` as unread.
- **Hints** are stored as a JSON object. Every D-Bus type is converted (numbers, strings, bools,
  arrays, dicts, structs as arrays); byte arrays, such as `image-data`'s pixels, become
  `{"bytes": N}` so a picture doesn't bloat the database. Nesting deeper than 16 levels or a
  malformed value drops the hints, never the notification.
- If the notification server answers with an **error**, the pending call is dropped and nothing is
  stored.
- At most **1024** calls can wait for a reply; beyond that the pending table is cleared (with a log
  line) so a misbehaving peer cannot grow memory without bound.
- Errors while storing are logged to stderr and never stop the worker thread.

### Portal notifications

Some apps never call `Notify`. Flatpaks, and snaps whose `libnotify` notices it runs in one (CLion,
for example), use the desktop portal: they call `org.freedesktop.portal.Notification` on
xdg-desktop-portal, which calls the desktop. The listener watches that second call, the only one
that names the app:

```
type='method_call',interface='org.freedesktop.impl.portal.Notification',member='AddNotification'
```

The portal is a poorer source than `Notify`, so these notifications are handled differently:

- **No id comes back**, and the app's own id is no help: `libnotify` counts from 1 each time an
  app starts. So `dbus_id` is made from the content, a hash of app name, title and body, and
  `server_name` is `portal`. While a notification is `OPEN`, another with the same content
  **replaces** it, and counts as the latest (`created_at` is updated too). Once it has been
  dismissed it stays in the history, and the next one is a new notification.
- **Nothing reports a close.** A portal notification stays `OPEN` until it is dismissed through
  the API, whatever happens to its popup, and dismissing it does not close the popup. An app
  withdrawing its notification (`RemoveNotification`) is ignored.
- `app_name` is the `Name` in the app's desktop file (`clion_clion` → "CLion"), else the app id.
  The `desktop-entry` hint is the app id; the portal's other fields are in the `x-portal` hint.
- It is stored when the call is seen, without waiting for the (empty) reply.

### Decision: forwarded portal notifications are not handled (V1)

*Decided 2026-12-31. To be revisited in V2.*

**Problem.** On some desktops, the program that receives a portal notification may show it by calling
`Notify` itself. Both listeners then see it, and it is stored twice: once from the portal, under the
app's name, and once from `Notify`, possibly under the forwarding program's name. The `Notify` copy
carries nothing that marks it as one. Plasma shows portal notifications itself, so KDE is not
affected. No desktop has been confirmed to forward yet.

**Decision.** The daemon does not detect or merge copies. Where a desktop forwards, turn the portal
listener off with `"portal_enabled": false` (see [Configuration](#configuration)); elsewhere, keep
both on. This keeps the two listeners simple and independent of each other.

**Accepted consequences.**

- Both are on by default, so a desktop that forwards shows duplicates until it is configured.
- With the portal off, only the forwarded copy is stored, perhaps without the app's real name or icon.
- There is one configuration per user, not per desktop. Someone who uses several desktops, or the KDE
  app on another one, may see duplicates. The client could show a warning in that case (not built yet).

**Options for V2.**

| Option | How | Drawback |
|---|---|---|
| Skip copies by sender (preferred) | Ignore a `Notify` whose sender owns a bus name starting with `org.freedesktop.impl.portal.desktop.`. Needs an ordinary bus connection to ask who owns it, as a monitor cannot send. | Closes are not seen for these. Assumes that the program forwards from the connection that owns the name, and sends no notifications of its own. |
| Merge copies, one connection | Both listeners share a connection and thread, so the portal's call is always handled first; match the copy by sender, title and time. | Listeners are no longer independent. |
| Merge copies in either order | As above, with separate connections, whichever is stored first. | Must also remove the forwarding program from the `apps` table. |

Merging was tried with separate connections and dropped: with no delay between the two calls, the
copy was often stored first and the merge missed it (500 pairs gave 916 to 992 entries, not 500).

**Before starting on V2,** run `dbus-monitor` on GNOME and Xfce while a Flatpak sends a notification, to
see whether `AddNotification` is followed by `Notify`, from which connection, and with what name and icon.

## Threads and concurrency

| Thread | Created by | Does |
|---|---|---|
| Main | the process | Startup, then blocks in `sigwait()` until SIGTERM/SIGINT, then shutdown. |
| Listener workers (one per listener) | `DBusListener::open()` | `poll()`s the bus socket plus an `eventfd`; processes bus messages and writes to the database. `close()` signals the eventfd and joins it. |
| HTTP accept loop | `NotificationCenterServer::start()` | `httplib::Server::listen_after_bind()`; `stop()` ends it and joins. |
| HTTP workers | cpp-httplib's thread pool | Run the request handlers (database reads and dismissals) and send the `CloseNotification` calls for dismissals (the closer's connection is guarded by its own mutex). |

All of them share **one SQLite connection**, owned by `SqliteWrapper`, which guards it with a
recursive mutex. Each statement takes the mutex; `SqliteWrapper::transaction(body)` holds it from
`BEGIN IMMEDIATE` to `COMMIT`, so other threads' statements wait and can never land inside
someone else's transaction. The body returns `false` (or throws) to roll back. Transactions do not
nest. The daemon also opens the database in WAL mode.

Every write that touches two tables (a notification plus its history entry, a close, a status
change, a delete) runs in one transaction: either both tables change or neither does.

SIGTERM and SIGINT are blocked in `main()` **before any thread starts**, so every thread inherits
the mask and only `sigwait()` receives them. Shutdown therefore always runs on the main thread, in
order.

## API

HTTP/1.1 with JSON bodies, on a Unix domain socket. There is no TCP listener.

| Method and path | Success | Notes |
|---|---|---|
| `GET /v1/ping` | `200 {"status":"ok","version":"0.1.0"}` | Health check. |
| `GET /v1/notifications` | `200 [ notification, ... ]` | Newest first (by `created_at`, then `id`), each with its status history. Query parameters: `status`, one or more statuses, comma-separated (`status=open,expired`) and/or repeated, any case; without it, every status. `created_at_gte` and `created_at_lt` (Unix seconds, each optional) keep notifications created at or after, and before, a time; `updated_at_lt` keeps those whose content was last set (created or replaced) before a time; `app_name` keeps one app's (exact match). `offset` (default 0) and `limit` (default 50, at most 1000) count notifications. Header `X-Total-Count`: how many match the filter in all, read in the same transaction as the page; `limit=0` asks for only the count. |
| `GET /v1/notifications/{app_name}` | `200 [ notification, ... ]` | One app's notifications, every status by default, newest first: the same as `GET /v1/notifications?app_name=...`, with the same parameters, paging and `X-Total-Count`. The name is URL-encoded (`Telegram%20Desktop`); it may contain a slash (`%2F`). For an app that gave no name, use `?app_name=` instead. |
| `GET /v1/apps` | `200 [ app, ... ]` | Every app that has sent a notification, alphabetical (ignoring case): `{"app_name", "app_icon", "desktop_entry", "first_seen_at", "last_seen_at", "total", "open", "expired"}`. `app_icon` and `desktop_entry` are the latest non-empty ones the app sent (an icon name or path, and its `.desktop` file name); `total`, `open` and `expired` count its notifications stored now. An app stays listed after its history is cleared, with `total` 0. |
| `POST /v1/notifications/{id}/dismiss?updated_at=T` | `204` | With `updated_at` (optional; what the client showed), a notification replaced since is left alone: `409`. Otherwise, if the notification is unread (`OPEN` or `EXPIRED`), sets it `DISMISSED` (with a history entry); a handled one keeps its status. Then, if it was `OPEN`, closes its popup on the desktop. `404` for an unknown id. |
| `POST /v1/notifications/dismiss` | `200 {"dismissed": N}` | Dismisses every unread notification matching `status` (`open` and/or `expired`; default both; others are a `400`), `created_at_gte`, `created_at_lt`, `updated_at_lt` and `app_name`, in one transaction, then closes the popups of the `OPEN` ones. Clients send `created_at_lt` just past the newest notification they showed and `updated_at_lt` as of their last refresh, so one that arrived or was replaced since is not dismissed unseen. |
| `PATCH /v1/notifications` | `200 {"updated": N}` | Batch status change. Body: `[{"notification_id": 1, "status": "DISMISSED", "updated_at": T}, ...]`, at most 1000 entries; `status` is any of the five statuses (any case). `updated_at` (optional) is what the client showed: if any listed notification was replaced since, nothing changes and the answer is `409 {"error": ..., "conflicts": [ids]}`. The whole body is checked first and then applied in one SQL statement, so either every entry applies or none does. `N` counts notifications whose status changed; unknown ids are ignored and, for a repeated id, the last entry wins. Clients send the ids they show, so a notification that arrived meanwhile is never changed unseen. Changes stored statuses only: it closes no popups. |
| `DELETE /v1/notifications?status=dismissed,closed_by_app,closed_undefined` | `200 {"deleted": N}` | Deletes every notification with any of these statuses (only one app's with `app_name`), with its history (clears history). `status` is required and may not include `open` or `expired`: unread notifications cannot be deleted. |

The statuses:

| Status | Set by |
|---|---|
| `OPEN` | A new notification, or a replacement of a closed one. Or the API. |
| `EXPIRED` | `NotificationClosed` reason 1: the popup timed out. |
| `DISMISSED` | `NotificationClosed` reason 2 (the user closed it on the desktop), or the API. |
| `CLOSED_BY_APP` | `NotificationClosed` reason 3: the app withdrew it with `CloseNotification`. |
| `CLOSED_UNDEFINED` | `NotificationClosed` with reason 4 or an unknown one. |

A notification:

```json
{
  "id": 15,
  "bus_id": "6dc0a31649bcaf1efab8bdd55931c0c8",
  "sender_id": ":1.275",
  "serial": 9,
  "server_name": ":1.30",
  "dbus_id": 20,
  "app_name": "Downloads",
  "replaces_id": 20,
  "app_icon": "folder-download",
  "summary": "Downloading: 90%",
  "body": "file.iso",
  "actions": ["default", "Open"],
  "hints": {"urgency": 1, "desktop-entry": "org.kde.dolphin"},
  "expire_timeout": -1,
  "desktop_entry": "org.kde.dolphin",
  "created_at": 1797726808,
  "updated_at": 1797726809,
  "status": "EXPIRED",
  "status_history": [
    {"status": "EXPIRED", "changed_at": 1797726814},
    {"status": "OPEN", "changed_at": 1797726808}
  ]
}
```

- `id` is the database id: short, and what the API takes. `(bus_id, sender_id, serial)` is the
  notification's identity (see above); `server_name` and `dbus_id` are the server that showed it
  and the id it assigned.
- `app_name` through `expire_timeout` are `Notify`'s arguments as sent (`replaces_id` from the
  latest call, for a replaced notification), with `hints` as JSON.
- `app_icon` is the `image-path` hint if the app sent one (as `notify-send -i` does), else `Notify`'s
  icon argument: an icon name, an absolute path or a `file://` URI. `desktop_entry` is the
  `desktop-entry` hint, the app's `.desktop` file name without the extension. Either may be empty;
  clients use them to show the app's icon. Both are computed from the stored columns.
- `created_at` is Unix time in seconds, taken when the daemon saw the first call; `updated_at`
  when the last replacement arrived (`created_at` if none). For portal notifications both are the
  time of the latest one with that content.
- `status_history` lists every status the notification has had, newest first. It is in the order
  the changes were recorded.

Every error has a JSON body `{"error": "..."}`:

| Status | When |
|---|---|
| `400` | Bad query parameter (unknown status, non-numeric or negative offset/limit, limit over 1000, non-integer `created_at_gte`/`created_at_lt`/`updated_at_lt`/`updated_at`), malformed batch-update body (including a non-integer `updated_at`), or a delete without `status` or including `open`/`expired`. |
| `404` | Unknown route, or dismissing an unknown id. |
| `409` | A dismissal or batch update named an `updated_at` the notification no longer has: the app replaced it since the client looked. Nothing changed; refresh and decide again. |
| `500` | A database error or other exception in a handler (details go to the log, not the client). |

Try it:

```bash
curl --unix-socket "$XDG_RUNTIME_DIR/notification-center.sock" http://localhost/v1/ping
curl --unix-socket "$XDG_RUNTIME_DIR/notification-center.sock" 'http://localhost/v1/notifications?status=open,expired&limit=5'
# Dismissed since midnight, with the total in the headers:
curl -i --unix-socket "$XDG_RUNTIME_DIR/notification-center.sock" "http://localhost/v1/notifications?status=dismissed&created_at_gte=$(date -d 'today 00:00' +%s)&limit=10"
curl --unix-socket "$XDG_RUNTIME_DIR/notification-center.sock" -X POST http://localhost/v1/notifications/1/dismiss
# The apps, with their icons and counts; then one app's notifications (name URL-encoded):
curl --unix-socket "$XDG_RUNTIME_DIR/notification-center.sock" http://localhost/v1/apps
curl --unix-socket "$XDG_RUNTIME_DIR/notification-center.sock" 'http://localhost/v1/notifications/Telegram%20Desktop?limit=10'
# Mark everything unread up to now as read (and close those popups):
curl --unix-socket "$XDG_RUNTIME_DIR/notification-center.sock" -X POST "http://localhost/v1/notifications/dismiss?created_at_lt=$(date +%s)"
curl --unix-socket "$XDG_RUNTIME_DIR/notification-center.sock" -X PATCH -d '[{"notification_id":2,"status":"DISMISSED"},{"notification_id":3,"status":"OPEN"}]' http://localhost/v1/notifications
curl --unix-socket "$XDG_RUNTIME_DIR/notification-center.sock" -X DELETE 'http://localhost/v1/notifications?status=dismissed,closed_by_app,closed_undefined'
```

The host part of the URL (`localhost`) is ignored; the socket decides where the request goes.

**Access control** comes from the file system, as with Docker: the socket lives in
`$XDG_RUNTIME_DIR`, a directory only its owner can enter (mode `0700`), and the socket itself is
`0600`. Any process running as the same user can use the API; nobody else can reach it.

## Storage

Three tables. `nc::notifications_schema()` creates the first version of `notifications`; then
`nc::upgrade_notifications_schema()` applies the migrations that came later. The current shape:

```sql
CREATE TABLE notifications (
    id             INTEGER NOT NULL UNIQUE,  -- short id for the API
    bus_id         TEXT    NOT NULL,
    sender_id      TEXT    NOT NULL,
    serial         INTEGER NOT NULL,
    server_name    TEXT    NOT NULL,
    dbus_id        INTEGER NOT NULL,
    app_name       TEXT    NOT NULL,
    replaces_id    INTEGER NOT NULL,
    app_icon       TEXT    NOT NULL,
    summary        TEXT    NOT NULL,
    body           TEXT    NOT NULL,
    actions        TEXT    NOT NULL,         -- JSON array of strings
    hints          TEXT    NOT NULL,         -- JSON object
    expire_timeout INTEGER NOT NULL,
    created_at     INTEGER NOT NULL,
    updated_at     INTEGER NOT NULL,
    status         TEXT    NOT NULL CHECK (status IN
                       ('OPEN', 'DISMISSED', 'EXPIRED', 'CLOSED_BY_APP', 'CLOSED_UNDEFINED')),
    PRIMARY KEY (bus_id, sender_id, serial),
    UNIQUE (bus_id, server_name, dbus_id)    -- what closes and replacements look up
);
CREATE INDEX idx_notifications_status_created ON notifications (status, created_at DESC, id DESC);
CREATE INDEX idx_notifications_created ON notifications (created_at DESC, id DESC);

CREATE TABLE status_history (
    id              INTEGER PRIMARY KEY AUTOINCREMENT,
    notification_id INTEGER NOT NULL REFERENCES notifications (id),
    status          TEXT    NOT NULL CHECK (status IN (...the five...)),
    changed_at      INTEGER NOT NULL
);
CREATE INDEX idx_status_history_notification ON status_history (notification_id, id DESC);

CREATE INDEX idx_notifications_app_created ON notifications (app_name, created_at DESC, id DESC);

CREATE TABLE apps (
    app_name      TEXT    NOT NULL PRIMARY KEY,
    app_icon      TEXT    NOT NULL,  -- Notify's app_icon, latest non-empty
    desktop_entry TEXT    NOT NULL,  -- the "desktop-entry" hint, latest non-empty
    first_seen_at INTEGER NOT NULL,
    last_seen_at  INTEGER NOT NULL
);
```

- A new notification takes `MAX(id) + 1` as its `id`, inside the same transaction as its insert.
- Every status change writes a `status_history` row in the same transaction as the update.
  The first row is `OPEN` at `created_at`.
- Listing pages the notifications first (a CTE with `LIMIT`/`OFFSET`), then joins their history,
  so paging counts notifications, not history rows.
- The indexes serve the query shapes: "these statuses, newest first, one page at a time",
  "all statuses, newest first", and "one app's, newest first".
- Recording a notification (new or replaced) upserts its app into `apps` in the same
  transaction: `INSERT ... ON CONFLICT (app_name) DO UPDATE`, keeping the stored icon and desktop
  entry when the new notification sends none (the `image-path` hint is left out: it is usually
  a picture for that one notification, not the app's icon). `GET /v1/apps` joins the counts on.
  Clearing history deletes notifications, not apps.

**Migrations** live in a list in `upgrade_notifications_schema()`; migration *i* takes the table
from version *i* to *i + 1*. SQLite's `PRAGMA user_version` records the current version, so each
runs once, at the first start after an upgrade, in its own transaction (rolled back if it fails).
Existing rows are kept. New migrations are appended; applied ones are never edited.

| Version | Change |
|---|---|
| 0 | `notifications (id, dbus_id, app_name, summary, body, created_at, status)`, statuses `OPEN`/`DISMISSED`. |
| 1 | `app_icon`, `desktop_entry` columns. |
| 2 | Rebuilds `notifications` with the shape above (SQLite cannot change a primary key in place) and adds `status_history`. Old rows keep their `id`, text and status. Their unknown identity becomes `bus_id`/`sender_id` `'migrated'`, `serial` = `id`, `server_name` `'migrated:<id>'`, so they stay unique and never match a new close. `desktop_entry` moves into `hints`. Each gets an `OPEN` history entry (plus its current status if not open). |
| 3 | `apps` table, filled in from the stored notifications (each app's latest non-empty icon and desktop entry, first and last time seen); index on `notifications (app_name, created_at DESC, id DESC)`. |

Migrations run before the server starts, while the daemon is still single-threaded.

All values reach SQLite as bound parameters. Notification text comes from any application on the
bus, so it is never concatenated into SQL; the tests store strings such as
`x'); DROP TABLE notifications; --` and read them back unchanged.

**Privacy.** The database holds whatever apps put in notifications: messages, one-time codes.
The daemon keeps it private to your user: mode `0600`, set at every start, in a directory only you can
read. Titles and bodies are never logged, as the journal would keep them after the history is cleared.

## Lifecycle and systemd integration

The daemon is designed to run as a **systemd user service** with `Type=notify`
([`packaging/systemd/notification-centerd.service`](packaging/systemd/notification-centerd.service)),
but behaves the same from a terminal: it stays in the foreground, logs to stderr (which systemd
sends to the journal) and exits cleanly on SIGTERM or Ctrl-C.

**Startup** (`main.cpp`, then `NotificationCenterServer::start()`):

1. Block SIGTERM and SIGINT.
2. Parse `--db`, `--socket` and `--config`; fill in the defaults. Read the configuration file; an
   invalid one stops the daemon with an error.
3. Create the database directory if needed (mode `0700`).
4. With `--replace`, stop the daemon that holds the instance lock, if any (SIGTERM, then wait up to 10 s).
   Take the **instance lock** (`<db>.lock`). If another daemon holds it, exit with
   `another notification-centerd (pid N) is already running`.
5. Make the database file private (`0600`) and open it: `PRAGMA journal_mode = WAL`, then the
   schema, then pending migrations.
6. `start()`: open the D-Bus listeners; claim the socket path (see below); bind it, `chmod 0600`;
   start the HTTP thread and wait until it accepts connections. If any step fails, the steps
   already done are undone and the error is reported.
7. Tell systemd `READY=1` (with a `STATUS=Listening on …` line). Under `Type=notify`, systemd
   only now considers the service started.

**Shutdown** on SIGTERM/SIGINT: tell systemd `STOPPING=1`, then `stop()` stops the HTTP server,
removes the socket file and closes the listeners; the database closes and the lock is released as
`main()` returns.

**Losing the session bus** stops the daemon with exit code 1, as nothing would be recorded without it;
`Restart=on-failure` then starts it again.

**Only one instance per database:**

| Guard | Protects against |
|---|---|
| systemd | Starting the unit twice: a unit runs at most one instance, and there is one user manager per user. |
| `InstanceLock` (`flock` on `<db>.lock`) | A second copy started by hand, or two copies starting at the same moment. The kernel releases the lock when the process exits, even after `kill -9`, so it never goes stale. The lock file is intentionally left on disk. |
| Socket check (`claim_socket_path`) | Clobbering a socket that another process is serving. Before binding, the server connects to an existing socket file: if someone answers, start fails; if the connection is refused, the file is a leftover from a crash and is replaced; if the path is not a socket at all, it is left alone and start fails. |

## Files and paths

| What | Default | Override |
|---|---|---|
| Database | `$XDG_STATE_HOME/notification-center/notifications.db` (usually `~/.local/state/…`) | `--db PATH` |
| Instance lock | `<database>.lock` | follows `--db` |
| API socket | `$XDG_RUNTIME_DIR/notification-center.sock` (usually `/run/user/<uid>/…`) | `--socket PATH` |
| Configuration (optional) | `$XDG_CONFIG_HOME/notification-center/config.json` (usually `~/.config/…`) | `--config PATH` |
| Session bus | `$DBUS_SESSION_BUS_ADDRESS`, else `unix:path=$XDG_RUNTIME_DIR/bus` | environment |

The split is deliberate: the database is history you want to keep, so it lives in the persistent
state directory; the socket only means something while the daemon runs, so it lives in the
per-login runtime directory, which is private to the user and emptied on logout and reboot. If
`XDG_RUNTIME_DIR` is unset (for example under `sudo` or cron), the daemon refuses to guess and
asks for `--socket`; it never falls back to `/tmp`.

## Configuration

The configuration file is optional JSON. It says which sources to record. These are the built-in
settings; one left out of the file keeps its value here:

```json
{
  "portal_enabled": true,
  "notify_enabled": true
}
```

| Setting | Records |
|---|---|
| `notify_enabled` | `org.freedesktop.Notifications`, which most apps use |
| `portal_enabled` | The desktop portal, which Flatpaks and some snaps use (see [Portal notifications](#portal-notifications)) |

- Only Plasma has been tested. Another desktop's portal may pass notifications on as `Notify`, which
  records them twice: set `portal_enabled` to `false` there (see
  [the decision](#decision-forwarded-portal-notifications-are-not-handled-v1)).
- With both `false`, nothing new is recorded, and the API still serves what is stored.
- Restart the daemon after changing the file. Mistakes, such as an unknown setting, stop it from
  starting, with a message in the log.

## Building, testing and running

From the repository root (requires the `libsystemd-dev` package, or `systemd-devel` on Fedora):

```bash
bazel build //notification-center-server/...
bazel test //notification-center-server/...
```

Run it in the foreground:

```bash
bazel run //notification-center-server/src/main:notification_centerd -- --help
bazel run //notification-center-server/src/main:notification_centerd
```

Install as a user service:

```bash
bazel build //notification-center-server/src/main:notification_centerd
install -Dm755 bazel-bin/notification-center-server/src/main/notification_centerd ~/.local/bin/notification-centerd
install -Dm644 notification-center-server/packaging/systemd/notification-centerd.service ~/.config/systemd/user/notification-centerd.service
systemctl --user daemon-reload
systemctl --user enable --now notification-centerd
journalctl --user -u notification-centerd -f
```

### Tests

| Target | Covers |
|---|---|
| `sqlite_wrapper_test` | Statements, row mapping, parameter binding (including hostile strings), error codes; transactions commit, roll back on `false` or a throw, refuse to nest, and make other threads wait. |
| `notification_repository_test` | Every column round trip, identity and the unique keys, replacements (including reopening), closes (only open ones, matched on bus + server + id), status history, listing and counting by status set and creation-time range, dismissing (unread only, reporting which were open), `updated_at` checks on dismissals and batch updates (all or nothing), paging, batch status updates, delete by status with history, a failed write leaving nothing behind, migrating version 0 and 1 databases (including filling in the apps table), the apps table (latest icon kept, counts, alphabetical, kept after clearing), filtering by app, error reporting. |
| `notification_test` | Status string conversions. |
| `monitor_config_test` | Built-in settings, turning a source off, refusing invalid files, default path. |
| `desktop_file_test` | Finding an app's name: search order, groups and translations, missing files, unsafe ids. |
| `notification_listener_test` | End to end on a **private `dbus-daemon`**: a fake notification server answers `Notify` and emits `NotificationClosed`. The listener must store exactly the accepted notifications with their identity, every argument and hints of every D-Bus shape; update a replaced one in place; and set the status each close reason stands for. Portal calls are stored under the app's name and untouched by closes. Losing the bus is reported. |
| `notification_server_test` | End to end from the bus to the HTTP API over a temporary Unix socket: every field, status sets and history, creation-time ranges, paging with `X-Total-Count`, dismissing (404 for unknown ids) and closing the popup (the server's reason-3 answer leaves it `DISMISSED`), bulk dismissing up to a cutoff, the apps list and one app's notifications by URL-encoded name (and app-scoped dismiss and delete), never closing another login's popups, `409` for a stale `updated_at`, batch updates, deleting by status, error responses, socket permissions, refusing a second instance, replacing a stale socket, never overwriting a regular file. |
| `instance_lock_test` | Exclusivity within and across processes, release on destruction and after a simulated crash, stopping the holder (never a leftover pid). |
| `version_test`, `cgrapht_smoke_test` | Build sanity checks. |

The bus tests start their own `dbus-daemon` and never touch your real session; they are skipped
if `dbus-daemon` is not installed. The shared helpers (private bus, fake notification server,
app-like client) are in `tests/dbus_test_util.{hpp,cpp}`.

If the bus tests fail with "fake server setup failed: Permission denied", Bazel's sandbox is
blocking the private bus on this machine; run them unsandboxed:

```bash
bazel test //notification-center-server/... --spawn_strategy=local
```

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

## Dependencies

Declared in the repository's `MODULE.bazel` (Bazel Central Registry), except libsystemd and clang-format:

| Dependency | Used for |
|---|---|
| `sqlite3` | The database, built from source. |
| `cpp-httplib` | HTTP server on the Unix socket (its BCR build also pulls in BoringSSL and zlib, unused here). |
| `nlohmann_json` | JSON responses. |
| `cgrapht` | `cgrapht::Result`, the error-or-value type returned by `SqliteWrapper`. |
| `glog` | Logging, to stderr (the terminal, or the journal under systemd). Each `Notify` call is logged with its D-Bus serial, its reply with the `dbus_id` and the stored notification id, and each `NotificationClosed` signal with the `dbus_id` and reason. |
| libsystemd (system) | sd-bus for D-Bus, `sd_notify` for systemd. Linked from the system through `//third_party/libsystemd`, because the BCR `systemd` module's build cannot complete a D-Bus client connection. |
| `catch2` | Tests. |
| `aspect_rules_lint`, clang-format 22.1.8 | Formatting (`//tools/format`); development only. clang-format is LLVM's binary from PyPI, pinned by URL and checksum. `rules_go` is listed only to replace the Bazel-9-incompatible version rules_lint's dependencies ask for. |

## Source layout

```
notification-center-server/
├── README.md
├── headers/notification_center/     public headers  (#include "notification_center/...")
│   ├── notification.hpp             model, repository
│   ├── listener.hpp                 DBusListener, the two listeners, the closer
│   ├── server.hpp
│   ├── utils.hpp                    all the internal helper functions (nc::utils)
│   ├── sqlite_wrapper.hpp
│   ├── instance_lock.hpp
│   ├── monitor_config.hpp           which sources to record
│   ├── desktop_file.hpp             app names from desktop files
│   └── version.hpp
├── src/
│   ├── lib/                         //notification-center-server/src/lib
│   │   ├── app/                     desktop_file, instance_lock, version
│   │   ├── listeners/               dbus_listener, notify_listener, portal_listener, notification_closer
│   │   ├── server/
│   │   │   ├── monitor_config.cpp
│   │   │   ├── notification.cpp     status helpers, schema, NotificationRepository
│   │   │   ├── notification_server.cpp
│   │   │   └── sqlite_wrapper.cpp
│   │   └── utils/utils.cpp
│   └── main/main.cpp                //notification-center-server/src/main:notification_centerd
├── tests/                           //notification-center-server/tests:*
└── packaging/systemd/notification-centerd.service
```

## Known limitations and next steps

- **Notifications may be stored twice where the portal forwards to `Notify`.** V1 leaves this to the
  configuration; see [the decision and the options for V2](#decision-forwarded-portal-notifications-are-not-handled-v1).
- **Closes the daemon missed are lost.** A notification closed while the daemon was not running
  stays `OPEN` (or `EXPIRED`) until dismissed through the API.
- **No systemd socket activation.** cpp-httplib cannot adopt an already-open socket, so the
  daemon always binds its own.
- **The client/server contract (socket path, JSON shape) is not shared code yet.** It should move
  into a common package that both `notification-center-server` and `notification-center-client`
  depend on.
