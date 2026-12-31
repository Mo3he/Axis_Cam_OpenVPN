# Changelog

All notable changes to this project are documented here. Each version
links to its full release notes on GitHub.

The format is based on [Keep a Changelog](https://keepachangelog.com/).

## Unreleased

- The VPN server now sees the version of OpenVPN3 Core the app runs, for example `3.11.9`,
  as the client's version (`IV_GUI_VER`), instead of the fixed text `AxisOpenVPN 0.1.1`.
- A setting changed at the moment when the app looked through its settings, which it
  did every 30 seconds, could take 20 seconds or more to save, and the app stood still
  that long. The app no longer looks on a timer: the camera tells it about each change.

## 3.11.10-2 - 2026-12-22

- **Security:** OpenVPN3 Core is updated from 3.11.8 to 3.11.9, which fixes:
  - With the old 64-bit ciphers (BF-CBC, DES-CBC, DES-EDE3-CBC) the data was sent
    through the VPN **unencrypted**, and nothing could be received (since 3.9). Other
    ciphers, such as AES-GCM and ChaCha20-Poly1305, are not affected
    ([6d7a24f](https://github.com/OpenVPN/openvpn3/commit/6d7a24f0c)).
  - With the newer "epoch" data format, packets that could not be decrypted were
    passed on as if they were genuine, and one kind of packet could crash the
    VPN ([1a3a49c](https://github.com/OpenVPN/openvpn3/commit/1a3a49cfb)).
  - With LZO compression pushed by the server, a malformed packet made the client
    read up to two bytes too far in memory (CVE-2026-136633,
    [271c6d6](https://github.com/OpenVPN/openvpn3/commit/271c6d6e9)).
- **Security:** another website could change the app's settings through the
  browser of somebody who was logged in to the camera. Changes now need the
  header `X-OpenVPN-Action`, which other websites can't send. Scripts that change
  settings through `api/` must send it too, with any value.
  The camera's own API can still be misused this way, which Axis
  [can't change](https://www.axis.com/files/faq/Advisory_Cross-Site_Request_Forgery.pdf):
  don't open other websites while logged in as an administrator.
- New **Keep-alive** setting, off by default: a small DNS query through the
  tunnel every so many minutes, for VPN servers that end idle sessions.
- A setting changed through the camera's own API (`param.cgi`) in the moment the
  app starts is now used about 5 seconds later. Before, the app could miss it
  and work with the old value until its next restart.
- New look for the app's page, like Event Engine and the camera's own pages: a
  menu on the left (Connection, Settings, Log), the state of the VPN always at
  the top, and a layout for phones. An app that is not set up yet opens on
  Settings. All settings and functions are the same.
- The page tells when there is a newer version, with a link to it, and has a
  *Check for updates* button. The browser asks GitHub at most once a day.
- The menu can be reduced to its icons, with the button at the left of the header.
- Fixed: the page said "Saved" when the camera had refused the settings. It now says
  what was not saved. After an update from an older version, *Keep-alive* is added
  to the settings by the app itself, so that saving works.
- The state says "No answer" when the app does not answer, not "Loading" for ever.
- Asked to stop while it was still starting, as right after an update, the app
  could miss that and stop only after up to 90 seconds. It now stops at once.
- Opened right after a start, the page could say that no key or password was saved. It now asks
  the app again until it answers.
- After an update, the browser fetches the page's new style and script files by itself.
  Before, it could go on using the old ones, and the page looked wrong until a forced refresh.

## 3.11.10-1 - 2026-12-19

- Changes to the app; still upstream 3.11.8.
- The settings page now reads `PasswordSet` from the app API instead of `param.cgi`, which always shows `******`, so "Saved" only shows when a password is stored.
- The netstack sidecar now exits when its parent (`tun_probe`) dies, so a crashed or killed client no longer leaves an orphan holding the outbound proxy ports. It also reports a proxy port that is already in use by another app on stderr.
- Declared minimum AXIS OS (`compatibleOsVersions`) lowered from 12.10.68 to 11.11, the oldest AXIS OS the app is device-tested on. AXIS OS before 12.10 ignores the field; on 10.x the settings page cannot reach the app (reverse proxies need 11.8 or later).
- Update the statically linked OpenSSL to 3.5.9 (security fixes) and LZ4 to 1.11.1.

## 3.11.10 - 2026-11-29

- Settings can no longer hold a line break, whoever set it (settings page,
  API or `param.cgi`): the app removes it within 30 s. AXIS OS cannot read a
  line break back from a setting, so the next install or upgrade failed,
  AXIS OS removed the app, and installing it again could fail the same way.
- Update to upstream 3.11.8.
- The password is no longer returned by the settings API or shown by
  `param.cgi`; the API reports `PasswordSet` instead.
- Saving settings with the password field blank keeps the saved password.
  Before, changing any setting in the web page erased it. Clearing the
  username removes both.

## 3.11.9 - 2026-11-13

- Update to upstream 3.11.8.
- Fix HTTPS over the tunnel on AXIS OS 13. Its web server answers `127.0.0.1`
  in plain HTTP on every port, 443 included, so HTTPS to the camera through
  the tunnel failed. Forwarded ports and the inbound SOCKS5 proxy now connect
  to `[::1]`, which every AXIS OS version serves like the network (with TLS on
  443). Forwarded ports fall back to `127.0.0.1` for services that listen only
  there (such as port 80 on an HTTPS-only device).
- The inbound SOCKS5 proxy no longer reaches services that listen only on
  `127.0.0.1`, such as apps' settings back ends, which have no login of their
  own; a peer on the VPN could otherwise read or change them without the
  camera's credentials. For services that listen only on IPv4 it falls back to
  `127.0.0.2`, so every service reachable from the camera's LAN stays
  reachable over the VPN.
- Build with Go 1.27.3 and update the bundled wireguard-go and Go
  dependencies.
- The minimum AXIS OS version (12.10.68) is now declared explicitly. It is
  the same floor SDK 12.10.0 already set, so nothing changes for users.

## 3.11.8 - 2026-10-26

- Update to upstream 3.11.8.

## 3.11.7 - 2026-08-21

- Update to upstream 3.11.7.

## [0.1.4] - 2026-08-19 - Fix the userspace data plane, broken since 0.1.2

- Fix: 0.1.2 renamed the app from `OpenVPN` to `OpenVPN_VPN` but did not update
  the sidecar path in the tun probe, so it still launched the netstack sidecar
  from `/usr/local/packages/OpenVPN/lib`. The `execl` failed on every connect,
  so from 0.1.2 onward the tunnel came up and reported connected while carrying
  no traffic: the transparent forwarders, the inbound SOCKS5 proxy and the
  outbound proxies never ran, and the client logged
  `TUN write exception: Connection refused`. 0.1.0 and 0.1.1 were unaffected.
- A failed sidecar launch is now logged instead of exiting silently.
- The probe and sidecar log as `OpenVPN_VPN`, so their output appears in the
  app log alongside the bridge instead of under a separate `OpenVPN` tag, which
  is why the failure left no visible trace.

## [0.1.3] - 2026-08-19 - Configurable forwarded ports

- The directly forwarded ports are now configurable instead of fixed at 80, 443,
  and 554. Add port 22 to reach SSH over the VPN, or any other camera service.
  Set them under **Forwarded ports** in Settings, or through the `ForwardPorts`
  parameter. Up to 16 ports; clearing the field restores the default.

## [0.1.2] - 2026-07-24 - Fix broken app name and save settings without param.cgi

- Fix: the app package name in the bridge and web UI did not match the manifest
  `appName` (`OpenVPN_VPN`). As a result the client binary was launched from the
  wrong path (the tunnel never started) and settings were read from the wrong
  parameter namespace. All internal references now use `OpenVPN_VPN`.
- Fix: settings (username, password, proxy ports) can now be saved on Axis
  devices that do not expose `/axis-cgi/param.cgi`, such as recorder/NVR
  products (e.g. S3008) and access-control controllers (e.g. A1610, A1710,
  A1810).
- The app's existing HTTP endpoint now also serves
  `/local/OpenVPN_VPN/api/settings`. The web UI uses `param.cgi` when available
  and transparently falls back to this endpoint when it is not, writing settings
  through the ACAP parameter store. The embedded server moved to port 2204 to
  avoid clashing with the other VPN ACAPs' settings servers.

## [0.1.1-Signed] - 2026-07-21 - OpenVPN VPN 0.1.1 (Signed)

- Packages are now signed with the Axis ACAP signing service and install
  normally on AXIS OS 12.10 and later.
- Vendor updated to `moshe@mohome.net` with the registered vendor ID.
- App renamed from "OpenVPN Client" to "OpenVPN VPN" (`appName` `OpenVPN_VPN`).
- Upgrading from an earlier unsigned version can fail with "Couldn't
  install: app" (device log: "Vendor ID in manifest does not match the
  vendor ID of the previous version"). Back up your config, uninstall the
  old version, then install this one.

## [0.1.1] - 2026-07-07 - OpenVPN Client v0.1.1

## [0.1.0] - 2026-07-06 - OpenVPN Client v0.1.0

[0.1.1]: https://github.com/Mo3he/Axis_Cam_OpenVPN/releases/tag/v0.1.1
[0.1.0]: https://github.com/Mo3he/Axis_Cam_OpenVPN/releases/tag/v0.1.0
