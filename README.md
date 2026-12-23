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
