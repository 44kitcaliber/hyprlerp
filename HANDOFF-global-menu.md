# HANDOFF: global menu support in hyprlerp (branch `global-menu`)

This is a work-in-progress handoff; it was paused because the owner ran out of quota.
Spec: `desktop/docs/specs/global-menu.md` in linux-dotfiles ("Contract: compositor -> shell").
Remove this file before opening the PR.

## Done (commits on `global-menu`, based on hyprlerp `cce05488`)

1. `protocols: add org_kde_kwin_appmenu and gtk_shell1 for global menus`
   - `protocols/appmenu.xml` (plasma-wayland-protocols, MIT), `protocols/gtk-shell.xml` (GTK main, LGPL-2.1+), both registered in `CMakeLists.txt`.
   - `src/protocols/AppMenuKDE.*`: `org_kde_kwin_appmenu_manager` v2. `set_address` is stored per wl_surface.
   - `src/protocols/GtkShell.*`: `gtk_shell1` v4. It sends `capabilities(0)`, and only `set_dbus_properties` is acted on. The rest are no-ops. v5+ is not advertised (titlebar_gesture).
   - `src/desktop/view/window/WindowAppMenu.*`: `SWindowAppMenu`, `appMenuForSurface()` (KDE wins over GTK) and `appMenuChangedForSurface()` (surface -> window).
   - `CWindowMetadata::appMenu()` caches the value. `CWindow::updateAppMenu(announceIfSet)` posts `appmenu>>ADDR` on a change, and right after `openwindow` at map when a menu is already set.
   - `ProtocolManager`: both are created and reset, and both are on the non-privileged whitelist.
2. `hyprctl: report xwaylandWindowId and appMenu for clients` (`src/ipc/s1/Commands.cpp`): JSON and plain text, for `clients` and `activewindow`.
3. `hyprtester: test appmenu and gtk-shell menu addresses`: the `hyprtester/clients/appmenu.cpp` client, the `hyprtester/src/tests/clients/appmenu.cpp` tests, and the hyprtester `CMakeLists.txt` entries.

Semantics: a KDE address with an empty service or path counts as no menu, and so does a GTK one with no bus name. Otherwise the JSON follows the spec exactly.

## Verified (millstone, 2026-12-03)

- `nix build .#hyprland-with-tests` at `2fefb205` passed, with no warnings from the new files. The final commit only changed hyprtester files, and its test client was compiled separately; see below.
- Runtime test on a nested instance (hyprlerp nested inside a `kwin_wayland --virtual` parent, on a private D-Bus; nothing on the live session):
  - Test client: `appMenu` goes none -> dbusmenu -> (gtk set, kde still wins) -> gmenu -> none.
  - `appmenu>>` fires only on real changes (4 of 6 commands, as expected), and after `openwindow` when a menu is set before map.
  - `activewindow -j` shows the fields, `xwaylandWindowId` is 0 for Wayland windows, and the JSON escaping parses.
- `gtk3-demo-application` (a real GtkApplication) is reported as `gmenu :1.0 menubar=/org/gtk/Demo2/menus/menubar appmenu=/org/gtk/Demo2/menus/appmenu application=/org/gtk/Demo2 window=/org/gtk/Demo2/window/1 appid=org.gtk.Demo2`. `org.gtk.Menus.Start` on the reported path returns `_Preferences` and `_Help`. `org.gtk.Actions.List` returns the actions.

## Left to do (in order)

1. Run the Qt test (`gm-qt.sh` below: kwrite with `QT_QPA_PLATFORMTHEME=kde`, plus a stub `com.canonical.AppMenu.Registrar`). It is written but has never been run.
2. Check a non-zero `xwaylandWindowId` with any X11 app in the nested instance (e.g. `xterm`, with `DISPLAY` taken from the nested Hyprland's XWayland).
3. Rebuild at the current head (`nix build .#hyprland-with-tests`) to compile the amended hyprtester test file.
4. Run hyprtester's `appmenu*` tests **only** in a nested or isolated setup. Do **not** run it next to the live session: it uses the *last* instance from `hyprctl instances` and calls `killAllWindows`. Also, `HYPRLAND_HEADLESS_ONLY` is a TODO in `src/Compositor.cpp`, so it still needs a GPU-backed parent.
5. Drop this file, squash or keep the 3 commits, and open the PR against `thelerp/hyprlerp` (text below). The owner opens it.
6. Shell side (other repos): treat a gmenu with empty `menubarPath` *and* `appMenuPath` as "no menu" and fall through to the registrar/pid lookup. GTK4 apps report `applicationPath` even when they have no menubar.

## Build and test (millstone, scratch under ~/w2; never nixos-rebuild, never touch the live session)

```sh
# compositor
git clone https://github.com/44kitcaliber/hyprlerp ~/w2/hyprlerp-gm && cd ~/w2/hyprlerp-gm && git checkout global-menu
nix build .#hyprland-with-tests -L --out-link ~/w2/result-gm
# test deps from the flake's locked nixpkgs (testdeps.nix below)
nix build --impure -f ~/w2/testdeps.nix kwin --out-link ~/w2/tdkwin
nix build --impure -f ~/w2/testdeps.nix gtk3.dev --out-link ~/w2/tdgtkdev
nix build --impure -f ~/w2/testdeps.nix gtk3 glib py --out-link ~/w2/td        # td-1-bin = glib (gdbus), td-2 = python+gi
nix build --impure -f ~/w2/testdeps.nix pi kwrite --out-link ~/w2/tdqt         # tdqt = plasma-integration, tdqt-1 = kate/kwrite
# test client (not installed by nix)
(cd ~/w2/hyprlerp-gm && nix develop -c bash ~/w2/build-client.sh)              # -> ~/w2/gm-client/appmenu
bash ~/w2/gm-start.sh      # private bus + kwin --virtual parent + nested hyprlerp; writes ~/w2/gm-run/{sig,wl}
bash ~/w2/gm-e2e.sh        # test client: hyprctl text/JSON + socket2 events
bash ~/w2/gm-gtk.sh        # gtk3-demo-application + org.gtk.Menus.Start
bash ~/w2/gm-qt.sh         # kwrite + com.canonical.dbusmenu.GetLayout (not run yet)
bash ~/w2/gm-stop.sh       # stops only what gm-start started
# Hyprland can leave crash-handler children ("result-gm/bin/Hyprland --config ~/w2/gm-run/test.lua"): kill those by that cmdline,
# and rm -rf /run/user/1000/hypr/<sig-of-the-test-build>_* afterwards. Never remove the live session's dir.
```

Parents that did not work: sway 1.12 (`xdg_wm_base` v5) and weston 16 (`wl_compositor` v5). Aquamarine needs v6 of both.

## Known problems / notes

- `HYPRLAND_HEADLESS_ONLY` is not implemented (`// TODO: headless only` in `src/Compositor.cpp`), so a nested instance needs a GPU-backed parent.
- The repo's `.clang-format` needs a recent clang-format (local v23 works; the devShell's v19 rejects `PackArguments`). All touched files are clang-format clean with v23.
- gtk-shell.xml has no license header upstream (GTK is LGPL-2.1-or-later). This is mentioned in the PR text.

## Test scripts used

### `~/w2/gm-start.sh`

```sh
#!/usr/bin/env bash
# starts a headless, isolated test instance of the global-menu build; prints its instance signature and wayland socket
set -u
R=~/w2/result-gm
RUN=~/w2/gm-run
rm -rf $RUN; mkdir -p $RUN/config $RUN/state $RUN/cache
cat > $RUN/test.lua <<'LUA'
hl.monitor({ output = "", mode = "1920x1080@60", position = "auto", scale = "1" })
hl.config({ misc = { disable_hyprland_guiutils_check = true } })
LUA
export XDG_RUNTIME_DIR=/run/user/$(id -u)
unset WAYLAND_DISPLAY DISPLAY HYPRLAND_INSTANCE_SIGNATURE NOTIFY_SOCKET MANAGERPID SWAYSOCK I3SOCK
export HYPRLAND_HEADLESS_ONLY=1 HYPRLAND_NO_SD_VARS=1 HYPRLAND_NO_SD_NOTIFY=1 HYPRLAND_NO_SD_TARGET=1
export XDG_CONFIG_HOME=$RUN/config XDG_STATE_HOME=$RUN/state XDG_CACHE_HOME=$RUN/cache

# headless parent compositor (KWin virtual backend) on a private session bus, so nothing shows up on or touches the live session
SWL=gm-parent-wl
setsid dbus-run-session -- bash -c "echo \$DBUS_SESSION_BUS_ADDRESS > $RUN/bus; exec sleep 7200" > /dev/null 2>&1 < /dev/null &
echo $! > $RUN/buspid
for i in $(seq 1 20); do [ -s $RUN/bus ] && break; sleep 0.25; done
export DBUS_SESSION_BUS_ADDRESS=$(cat $RUN/bus)
setsid ~/w2/tdkwin/bin/kwin_wayland --virtual --no-lockscreen --no-global-shortcuts --width 1920 --height 1080 --socket $SWL > $RUN/kwin.out 2>&1 < /dev/null &
echo $! > $RUN/swaypid
for i in $(seq 1 60); do [ -S $XDG_RUNTIME_DIR/$SWL ] && break; sleep 0.25; done
[ -S $XDG_RUNTIME_DIR/$SWL ] || { echo "kwin did not come up"; tail -20 $RUN/kwin.out; exit 1; }
sleep 1
echo "parent kwin on $SWL"
export WAYLAND_DISPLAY=$SWL
setsid $R/bin/Hyprland --config $RUN/test.lua > $RUN/hl.out 2>&1 < /dev/null &
PID=$!
echo $PID > $RUN/pid
for i in $(seq 1 60); do
    for lock in $XDG_RUNTIME_DIR/hypr/*/hyprland.lock; do
        [ -f "$lock" ] || continue
        if [ "$(head -1 "$lock")" = "$PID" ]; then
            SIG=$(basename "$(dirname "$lock")")
            WL=$(sed -n 2p "$lock")
            echo "$SIG" > $RUN/sig; echo "$WL" > $RUN/wl
            echo "pid=$PID sig=$SIG wl=$WL"
            exit 0
        fi
    done
    sleep 0.5
done
echo "instance did not come up"; tail -30 $RUN/hl.out; exit 1
```

### `~/w2/gm-stop.sh`

```sh
#!/usr/bin/env bash
# stops only the test instance started by gm-start.sh (by its recorded pid)
RUN=~/w2/gm-run
PID=$(cat $RUN/pid 2>/dev/null)
if [ -n "$PID" ] && [ "$(readlink /proc/$PID/exe 2>/dev/null)" != "" ] && grep -q "gm-run/test.lua" /proc/$PID/cmdline 2>/dev/null; then
    kill $PID; sleep 2; kill -0 $PID 2>/dev/null && kill -9 $PID
    echo "stopped $PID"
else
    echo "pid $PID is not our test instance, not touching it"
fi
SPID=$(cat $RUN/swaypid 2>/dev/null)
if [ -n "$SPID" ] && grep -q "kwin_wayland" /proc/$SPID/cmdline 2>/dev/null; then kill $SPID; echo "stopped sway $SPID"; fi
BPID=$(cat $RUN/buspid 2>/dev/null)
if [ -n "$BPID" ] && grep -q "dbus-run-session" /proc/$BPID/cmdline 2>/dev/null; then pkill -P $BPID; echo "stopped private bus $BPID"; fi
```

### `~/w2/gm-e2e.sh`

```sh
#!/usr/bin/env bash
# drives the appmenu test client against the headless instance and records hyprctl output + socket2 events
set -u
R=~/w2/result-gm
RUN=~/w2/gm-run
export XDG_RUNTIME_DIR=/run/user/$(id -u)
export HYPRLAND_INSTANCE_SIGNATURE=$(cat $RUN/sig)
WL=$(cat $RUN/wl)
HC="$R/bin/hyprctl"
EV=$RUN/events.log
socat -u UNIX-CONNECT:$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket2.sock - > $EV &
SOCAT=$!
sleep 0.5

FIFO=$RUN/client.in; rm -f $FIFO; mkfifo $FIFO
WAYLAND_DISPLAY=$WL ~/w2/gm-client/appmenu < $FIFO > $RUN/client.out 2>&1 &
CLIENT=$!
exec 3> $FIFO
sleep 1.5

show() { echo "--- $1"; $HC clients | grep -E "class:|xwayland|appMenu"; $HC -j clients | grep -E '"xwaylandWindowId"|"appMenu"'; }
show "after map (none)"
echo "kde :1.42 /MenuBar/1" >&3; sleep 0.5; show "kde set"
echo "kde :1.42 /MenuBar/1" >&3; sleep 0.5; show "kde same again (no event expected)"
echo "gtk :1.43 /org/hyprland/AppMenuTest/menus/menubar" >&3; sleep 0.5; show "gtk set while kde set (kde wins, no event expected)"
echo "kde-release" >&3; sleep 0.5; show "kde released (gmenu now)"
$HC -j activewindow | grep -E '"class"|"xwaylandWindowId"|"appMenu"'
echo "gtk-release" >&3; sleep 0.5; show "gtk released (none)"
echo "kde 'odd\"name /x\\y" >&3; sleep 0.5; echo "--- json escaping"; $HC -j clients | grep '"appMenu"'; $HC -j clients | python3 -c 'import json,sys; d=json.load(sys.stdin); print("json parses:", [w["appMenu"] for w in d])'
echo "exit" >&3; exec 3>&-
sleep 1
kill $SOCAT 2>/dev/null
echo "--- client alive check: exit status"; wait $CLIENT; echo "client exit=$?"; cat $RUN/client.out
echo "--- events"; grep -E "^(appmenu|openwindow|closewindow)>>" $EV

echo "--- map with menu already set"
: > $EV
socat -u UNIX-CONNECT:$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket2.sock - > $EV &
SOCAT=$!
sleep 0.5
(sleep 4 | WAYLAND_DISPLAY=$WL ~/w2/gm-client/appmenu :1.44 /MenuBar/7 > /dev/null 2>&1) &
sleep 1.5
$HC clients | grep -E "class:|appMenu"
$HC activewindow | grep -E "class:|appMenu"
sleep 3
kill $SOCAT 2>/dev/null
grep -E "^(appmenu|openwindow|closewindow)>>" $EV
```

### `~/w2/gm-gtk.sh`

```sh
#!/usr/bin/env bash
# runs gtk3-demo-application (GtkApplication with a menubar) on the headless instance, on a private session bus,
# and checks that the reported gmenu address answers org.gtk.Menus.Start
set -u
R=~/w2/result-gm
RUN=~/w2/gm-run
export XDG_RUNTIME_DIR=/run/user/$(id -u)
export HYPRLAND_INSTANCE_SIGNATURE=$(cat $RUN/sig)
export WL=$(cat $RUN/wl)
export HC="$R/bin/hyprctl"
export GTKDEMO=$(ls -d ~/w2/tdgtkdev*/bin | head -1)/gtk3-demo-application
export GDBUS=~/w2/td-1-bin/bin/gdbus
dbus-run-session -- bash -c '
    unset DISPLAY
    WAYLAND_DISPLAY=$WL GDK_BACKEND=wayland NO_AT_BRIDGE=1 $GTKDEMO > $HOME/w2/gm-run/gtk.out 2>&1 &
    APP=$!
    sleep 5
    $HC clients | grep -E "class:|appMenu"
    $HC -j clients | python3 -c "
import json, sys
for w in json.load(sys.stdin):
    if w[\"appMenu\"] and w[\"appMenu\"][\"type\"] == \"gmenu\":
        print(w[\"appMenu\"][\"service\"], w[\"appMenu\"][\"menubarPath\"], w[\"appMenu\"][\"applicationPath\"])
" > $HOME/w2/gm-run/gmenu.txt
    read SERVICE MENUBAR APPPATH < $HOME/w2/gm-run/gmenu.txt
    echo "service=$SERVICE menubar=$MENUBAR app=$APPPATH"
    echo "--- org.gtk.Menus.Start on the reported menubar path"
    $GDBUS call --session --dest "$SERVICE" --object-path "$MENUBAR" --method org.gtk.Menus.Start "[0]" | cut -c1-600
    echo "--- org.gtk.Actions.List on the reported application path"
    $GDBUS call --session --dest "$SERVICE" --object-path "$APPPATH" --method org.gtk.Actions.List | cut -c1-400
    kill $APP; wait $APP 2>/dev/null
'
```

### `~/w2/gm-qt.sh`

```sh
#!/usr/bin/env bash
# runs kwrite with the KDE platform theme on the headless instance, on a private session bus with a stub registrar,
# and checks that the reported dbusmenu address answers com.canonical.dbusmenu.GetLayout
set -u
R=~/w2/result-gm
RUN=~/w2/gm-run
export XDG_RUNTIME_DIR=/run/user/$(id -u)
export HYPRLAND_INSTANCE_SIGNATURE=$(cat $RUN/sig)
export WL=$(cat $RUN/wl)
export HC="$R/bin/hyprctl"
export GDBUS=~/w2/td-1-bin/bin/gdbus
export PY=~/w2/td-2/bin/python3
export QTPI=~/w2/tdqt/lib/qt-6/plugins
export KWRITE=~/w2/tdqt-1/bin/kwrite
dbus-run-session -- bash -c '
    unset DISPLAY
    $PY ~/w2/fake-registrar.py &
    REG=$!
    sleep 1
    XDG_CONFIG_HOME=$HOME/w2/gm-run/qtconfig WAYLAND_DISPLAY=$WL QT_QPA_PLATFORM=wayland QT_QPA_PLATFORMTHEME=kde QT_PLUGIN_PATH=$QTPI $KWRITE > $HOME/w2/gm-run/qt.out 2>&1 &
    APP=$!
    sleep 8
    $HC clients | grep -E "class:|appMenu"
    $HC -j clients | python3 -c "
import json, sys
for w in json.load(sys.stdin):
    if w[\"appMenu\"] and w[\"appMenu\"][\"type\"] == \"dbusmenu\":
        print(w[\"appMenu\"][\"service\"], w[\"appMenu\"][\"path\"])
" > $HOME/w2/gm-run/dbusmenu.txt
    read SERVICE MPATH < $HOME/w2/gm-run/dbusmenu.txt
    echo "service=$SERVICE path=$MPATH"
    echo "--- com.canonical.dbusmenu.GetLayout (depth 1) on the reported address"
    $GDBUS call --session --dest "$SERVICE" --object-path "$MPATH" --method com.canonical.dbusmenu.GetLayout 0 1 "[\"label\"]" | cut -c1-700
    kill $APP; wait $APP 2>/dev/null
    kill $REG
'
```

### `~/w2/fake-registrar.py`

```python
# minimal com.canonical.AppMenu.Registrar so Qt's KDE platform theme turns its menubar into a global (dbusmenu) one
from gi.repository import Gio, GLib

XML = """<node><interface name="com.canonical.AppMenu.Registrar">
<method name="RegisterWindow"><arg type="u" direction="in"/><arg type="o" direction="in"/></method>
<method name="UnregisterWindow"><arg type="u" direction="in"/></method>
<method name="GetMenuForWindow"><arg type="u" direction="in"/><arg type="s" direction="out"/><arg type="o" direction="out"/></method>
</interface></node>"""

def on_call(conn, sender, path, iface, method, params, inv):
    if method == "GetMenuForWindow":
        inv.return_value(GLib.Variant("(so)", ("", "/")))
    else:
        inv.return_value(None)

def on_bus(conn, name):
    conn.register_object("/com/canonical/AppMenu/Registrar", Gio.DBusNodeInfo.new_for_xml(XML).interfaces[0], on_call, None, None)

Gio.bus_own_name(Gio.BusType.SESSION, "com.canonical.AppMenu.Registrar", Gio.BusNameOwnerFlags.NONE, on_bus, None, None)
GLib.MainLoop().run()
```

### `~/w2/build-client.sh`

```sh
#!/usr/bin/env bash
# builds the hyprtester appmenu client outside the nix package (it is not installed by nix)
set -eu
SRC=~/w2/hyprlerp-client
OUT=~/w2/gm-client
mkdir -p $OUT/proto
cd $OUT
WLXML=$(pkg-config --variable=pkgdatadir wayland-scanner)/wayland.xml
WPDIR=$(pkg-config --variable=pkgdatadir wayland-protocols)
hyprwayland-scanner --wayland-enums --client $WLXML proto/
hyprwayland-scanner --client $WPDIR/stable/xdg-shell/xdg-shell.xml proto/
hyprwayland-scanner --client $SRC/protocols/appmenu.xml proto/
hyprwayland-scanner --client $SRC/protocols/gtk-shell.xml proto/
${CXX:-c++} -std=c++26 -O1 -Iproto $SRC/hyprtester/clients/appmenu.cpp proto/wayland.cpp proto/xdg-shell.cpp proto/appmenu.cpp proto/gtk-shell.cpp \
    $(pkg-config --cflags --libs hyprutils wayland-client) -o appmenu
ls -la appmenu
```

### `~/w2/testdeps.nix`

```nix
let
  flake = builtins.getFlake "git+file:///home/werry/w2/hyprlerp-gm";
  pkgs = flake.inputs.nixpkgs.legacyPackages.x86_64-linux;
in {
  gtk3 = pkgs.gtk3;
  glib = pkgs.glib.bin;
  py = pkgs.python3.withPackages (ps: [ ps.pygobject3 ]);
  gi = pkgs.gobject-introspection;
  pi = pkgs.kdePackages.plasma-integration;
  kwrite = pkgs.kdePackages.kate;
  sway = pkgs.sway;
  weston = pkgs.weston;
  kwin = pkgs.kdePackages.kwin;
}
```

## Draft PR text (against thelerp/hyprlerp; do not open from automation)

### Global menu support: KDE appmenu + gtk-shell, exposed over hyprctl and socket2

## What

Lets a shell (e.g. a macOS-style top bar) show the focused app's menus. The compositor
records where each window's menu bar lives on the session bus and reports it over IPC.
It does not read the menus itself; the shell talks to the app over D-Bus.

**Protocols**
- `org_kde_kwin_appmenu_manager` v2 (`protocols/appmenu.xml`, from plasma-wayland-protocols, MIT).
  Qt apps using the KDE platform integration call `set_address(service, path)` with their
  `com.canonical.dbusmenu` location.
- `gtk_shell1` v4 / `gtk_surface1` (`protocols/gtk-shell.xml`, from GTK, LGPL-2.1+).
  GTK `GtkApplication` windows call `set_dbus_properties(...)` with their `org.gtk.Menus` /
  `org.gtk.Actions` paths. That is the only request acted on. `set_modal`, `present`,
  `request_focus`, `set_startup_id`, `system_bell` and `notify_launch` are no-ops: xdg_activation,
  xdg_dialog and xdg_system_bell already cover them, and GTK prefers those. `capabilities` is sent as 0, so
  GTK keeps its in-window menus. v5+ is not advertised: from v5 on, GTK hands titlebar
  double/middle/right clicks to the compositor, which is not implemented.

Both globals are added to the non-privileged whitelist, so sandboxed (security-context) clients
can use them.

**IPC**
- `hyprctl clients` / `activewindow` (`-j` and plain text) gain:
  - `xwaylandWindowId`: X11 window id for XWayland windows, `0` otherwise. A shell can match this
    against `com.canonical.AppMenu.Registrar.RegisterWindow` entries.
  - `appMenu`: `null`, or
    `{"type": "dbusmenu", "service": ":1.42", "path": "/MenuBar/1"}`, or
    `{"type": "gmenu", "service": ":1.43", "menubarPath": "...", "appMenuPath": "...", "applicationPath": "...", "windowPath": "...", "appId": "..."}`
    (empty strings for paths the client did not set).
  - Plain text: `xwaylandWindowId: N` and `appMenu: none` / `dbusmenu SERVICE PATH` /
    `gmenu SERVICE menubar=... appmenu=... application=... window=... appid=...`.
- socket2: `appmenu>>ADDRESS` (hex window address, as in other events). It fires when a mapped
  window's appMenu changes, and right after `openwindow` when a window maps with one already set.

If a surface has both, the KDE appmenu (dbusmenu) address wins. A KDE address with an empty
service or path counts as unset, and so does a GTK one with no bus name.

## How

- `src/protocols/AppMenuKDE.*`, `src/protocols/GtkShell.*`: per-surface state. On every change
  they call `Desktop::View::appMenuChangedForSurface()`.
- `src/desktop/view/window/WindowAppMenu.*`: `SWindowAppMenu`, plus the surface -> window lookup.
- `CWindowMetadata` caches the window's current `appMenu`. `CWindow::updateAppMenu()` re-reads
  it and posts the event when it changes. The map path calls it right after `openwindow`.
- `src/ipc/s1/Commands.cpp`: new fields.

## Tests

- hyprtester: new `appmenu` client (`hyprtester/clients/appmenu.cpp`) and
  `hyprtester/src/tests/clients/appmenu.cpp` covering:
  - a KDE address set, changed and released
  - a KDE address set before map
  - a GTK address, and KDE winning over it
  - text and JSON output
- Manual (headless instance): the same client checked over hyprctl and socket2, plus
  `gtk3-demo-application`: the reported `menubarPath` answers `org.gtk.Menus.Start`.

## Notes

- No config options added or changed.
- gtk-shell.xml carries no license header upstream; GTK is LGPL-2.1-or-later. Like
  kde-server-decoration.xml, it is only fed to the scanner.
