# Settings

The System Settings application for Cutefish Desktop.

<img src="screenshots/settings.png" alt="Settings" width="937">

## Menu bar appearance

In **Settings → Menu Bar**, turn on the menu bar background to choose a tint
(wallpaper, light or dark) and its opacity (20–100%). Enable **Fade to transparent at the bottom**
to fade the chosen tint from that opacity at the top to fully transparent at
the bottom. Leave it off for a flat background. Under **Clock**, choose whether to show the date and seconds.
Hiding the date leaves the clock and its notification-center button in place. The defaults are unchanged: no background,
wallpaper tint at 60% when enabled, date shown and seconds hidden.

These controls need the matching menu-bar implementation in
`os-medusa/cutefish-compositor` (`main`).
Once both components are running, changes apply immediately and persist across
logins. The compositor's forced opaque mode takes precedence over tint and opacity.

## Display color

The Display page shows the requested and active HDR states separately. On a
compositor that reports them, it can also show HDR target headroom (renderer
peak divided by effective SDR reference white, not measured panel brightness)
and the status of a configured SDR display profile. These diagnostics never
enable a profile picker or a physical DC-dimming switch. With an older compositor
the optional rows disappear; a missing color API does not disable other display
settings. Physical real-time brightness stays with the Core brightness service.

Build against the companion Cutefish Framework display client that provides
`cutefish/display/output_color.h`.

## Dependencies

Settings is built on [cutefish-toolkit](https://github.com/cutefishos/cutefish-toolkit)
and the clients of [cutefish-framework](https://github.com/cutefishos/cutefish-framework);
install those first.

Arch/Manjaro Dependencies:
```shell
sudo pacman -S cmake pkgconf icu libxcrypt fontconfig libxcursor libxkbcommon expat systemd-libs
```

Debian/Ubuntu Dependencies:
```shell
sudo apt install cmake pkg-config libicu-dev libcrypt-dev libfontconfig-dev libxcursor-dev libxkbcommon-dev libexpat1-dev libsystemd-dev
```

## Build

```shell
mkdir build
cd build
cmake -DCMAKE_INSTALL_PREFIX:PATH=/usr ..
make
sudo make install
```

## License

BSD-3-Clause; see [LICENSE](LICENSE).

### SDR display profile previews
Settings exposes Choose/Remove only when the compositor reports a valid live
SDR ICC capability for the selected output. The desktop's portal chooser opens
a local ICC/ICM profile and sends a bounded read-only descriptor, never a
filename or an unverified persistent preference. Selection and revision are
checked again on acceptance. A shared Keep/Revert dialog handles the compositor's
existing preview deadline; confirmation errors remain visible and a preview
from a different client cannot be committed by this page. Old compositor
versions with no ICC capability retain their normal functional controls.

These controls do not change physical brightness or hardware PWM/DC dimming.

Deploy this Settings build with DisplayClient SONAME 2 and rebuild all other
display-client consumers (including Core); old compositor D-Bus APIs can
still be used, but the C++ client-library binary ABI is not interchangeable.

### Confirmed presentation and software dimming
The display page distinguishes requested HDR, configured connector transport
and physically confirmed presentation. An unconfirmed, blanked or detached
route is not called an active SDR or HDR display and the page waits for a
known presentation before enabling color changes. Old compositor replies
continue through their existing controls.

Software dimming is only offered for a native selectable route with reported
readback. Its range is 10–100% linear rendering gain (100% is neutral), not the
monitor's brightness percentage or a PWM/DC control. Moving the slider edits
a local draft only; Preview, Keep and Revert share the compositor's existing
owner-bound transaction. Switching outputs or revisions resets the draft.
No software-dim selector is sent to older/unsupported compositors.
