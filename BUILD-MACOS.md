# Building and packaging Veyon on macOS

This guide covers building Veyon on macOS (Apple Silicon or Intel) with Qt 6, installing self-contained
application bundles, building an installer package and signing it for distribution.

## Prerequisites

- Xcode or the Xcode Command Line Tools (`xcode-select --install`)
- [Homebrew](https://brew.sh) packages:

  ```bash
  brew install cmake ninja qtbase qttools qt5compat qthttpserver qtwebsockets qtsvg qca openssl openldap lzo jpeg-turbo libpng
  ```

- the Git submodules (the macOS VNC server lives in `3rdparty/macvnc`, LibVNCServer/LibVNCClient are built from
  `3rdparty/libvncserver`; `-DWITH_BUNDLED_LIBVNC=OFF` uses the `libvncserver` package of Homebrew instead):

  ```bash
  git submodule update --init --recursive
  ```

## Building

```bash
cmake -S . -B build -G Ninja \
	-DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_PREFIX_PATH="$(brew --prefix)" \
	-DCMAKE_INSTALL_PREFIX="$PWD/dist"
cmake --build build
```

Useful options:

| Option | Meaning |
|---|---|
| `-DWITH_TESTS=ON` | build the unit tests (`ctest --test-dir build`); never use such a build for a release, it refuses to register the system service |
| `-DWITH_TRANSLATIONS=OFF` | skip the translations (they are regenerated from the sources at build time) |
| `-DVEYON_MACOS_CODESIGN_IDENTITY=...` | code signing identity for the application bundles, `-` (ad-hoc) by default |
| `-DVEYON_MACOS_INSTALLER_IDENTITY=...` | signing identity for the installer package, unsigned by default |
| `-DCMAKE_OSX_DEPLOYMENT_TARGET=...` | minimum macOS release; has to match the libraries which get bundled (Homebrew provides them for the release of the build system). Without it `<major>.0` of the build system is recorded in the bundles while the compiler targets its exact version, so set it for packages which are passed on |

## Installing

```bash
cmake --install build
```

creates three self-contained application bundles:

```
<prefix>/Applications/Veyon/veyon-master.app                         Veyon Master
<prefix>/Applications/Veyon/veyon-configurator.app                   Veyon Configurator
<prefix>/Library/Application Support/Veyon/veyon-server.app          background application running in every
                                                                     graphical session (no Dock icon), with the
                                                                     system service and the command line tool
```

`veyon-server.app` contains everything which runs as root or with administrator privileges. It is therefore
not installed to `/Applications`, which every member of group `admin` can modify without a password, but to a
location where all directories leading to it belong to root. Veyon Configurator only elevates the `veyon-cli` of
that bundle.

Each bundle has the same layout, everything is looked up relative to `Contents/MacOS`:

```
Contents/MacOS/           main executable and helper programs: veyon-worker in every bundle, veyon-service
                          (the system service) and veyon-cli in veyon-server.app only
Contents/Frameworks/      libveyon-core.dylib, Qt and QCA frameworks, all other non-system libraries
Contents/PlugIns/veyon/   Veyon plugins
Contents/PlugIns/crypto/  QCA OpenSSL plugin (the only QCA plugin which is ever loaded from a bundle)
Contents/PlugIns/...      Qt plugins
Contents/Resources/       icon, qt.conf, translations
```

The last install step (`macos/deploy-bundles.sh`) runs `macdeployqt` for each bundle, fails if any binary
still refers to a library outside of the bundle and the system, and signs all code from the inside out with
the hardened runtime enabled. Nothing is installed outside of the bundles.

## Installer package

```bash
cmake --build build
cmake --build build --target macos-pkg
```

The target does not build Veyon itself, so build everything first. It installs into a staging directory and
creates `build/veyon-<version>-macos-<arch>.pkg` (`<arch>` is the architecture Veyon has been built for, or
`universal` if `CMAKE_OSX_ARCHITECTURES` lists more than one). The package

- installs the bundles to `/Applications/Veyon` and `/Library/Application Support/Veyon` (owned by root),
- stops and unregisters the Veyon Service of a previous installation before replacing the files,
- registers the Veyon Service as LaunchDaemon `io.veyon.veyon-service` and starts it; the service starts
  `veyon-server` as LaunchAgent `io.veyon.veyon-server` in every graphical session,
- creates the wrapper `/usr/local/bin/veyon-cli` if `/usr/local` and `/usr/local/bin` both exist and are
  writable by root only (the directories are never created by the installer).

It can be installed with a double click or unattended:

```bash
sudo installer -pkg build/veyon-<version>-macos-<arch>.pkg -target /
```

To remove Veyon again (configuration and authentication keys are kept; the script exits with an error and says
so if something could not be removed):

```bash
sudo "/Library/Application Support/Veyon/veyon-server.app/Contents/Resources/uninstall.sh"
```

A package built without Developer ID (see below) prints a warning as it is not suitable for distribution.

## Code signing and notarisation

By default everything is signed ad-hoc. Such a build is fine for testing on the build machine but has
limitations:

- macOS privacy permissions (Screen Recording, Accessibility, Local Network) are bound to the exact binary
  and have to be granted again after every update;
- the bundles are signed with the additional entitlement `com.apple.security.cs.disable-library-validation`
  (`macos/veyon-adhoc.entitlements`), as ad-hoc signatures carry no team identifier;
- Gatekeeper rejects the package and the applications when they have been downloaded.

For a release build use the certificates of an Apple Developer Program membership:

1. Create a *Developer ID Application* and a *Developer ID Installer* certificate and install them in the
   keychain of the build machine (`security find-identity -v` lists them).
2. Configure and build the package with both identities. Bundles are then signed with a secure timestamp
   and `macos/veyon.entitlements` (hardened runtime with library validation):

   ```bash
   cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$(brew --prefix)" \
       -DCMAKE_OSX_DEPLOYMENT_TARGET="$(sw_vers -productVersion | cut -d. -f1).0" \
       -DVEYON_MACOS_CODESIGN_IDENTITY="Developer ID Application: Example Org (TEAMID1234)" \
       -DVEYON_MACOS_INSTALLER_IDENTITY="Developer ID Installer: Example Org (TEAMID1234)"
   cmake --build build-release
   cmake --build build-release --target macos-pkg
   ```

3. Store the notarisation credentials once (an app-specific password of the Apple ID or an App Store Connect
   API key):

   ```bash
   xcrun notarytool store-credentials veyon-notary --apple-id you@example.org --team-id TEAMID1234
   ```

4. Submit the package, wait for the result and staple the ticket so that the package can be verified offline:

   ```bash
   xcrun notarytool submit build-release/veyon-<version>-macos-<arch>.pkg --keychain-profile veyon-notary --wait
   xcrun stapler staple build-release/veyon-<version>-macos-<arch>.pkg
   ```

5. Verify:

   ```bash
   pkgutil --check-signature build-release/veyon-<version>-macos-<arch>.pkg
   spctl --assess --type install -vv build-release/veyon-<version>-macos-<arch>.pkg
   ```

Steps 2 to 5 have not been run for this port yet as they require a Developer ID.

## Privacy permissions

macOS asks the user (or an MDM profile has to grant) the following permissions:

| Permission | Application | Needed for |
|---|---|---|
| Screen Recording | veyon-server | monitoring, remote view, screenshots, demo |
| Accessibility | veyon-server | remote control (keyboard and mouse input), locking input devices |
| Local Network | veyon-server, veyon-master | connections from and to other computers |
| Automation (loginwindow) | veyon-server | logging off, rebooting and powering down while a user is logged in |

Screen Recording and Accessibility are granted to `veyon-server`; they also cover `veyon-worker`, which the
server starts (verified for locking the input devices). `veyon-server` neither asks for Accessibility nor for
Automation by itself: the entries have to be added in System Settings or by a PPPC profile of an MDM. Without
the Automation permission the power and log-off features do not work; they have not been tested for this port.
No Veyon Server runs at the login window, so a computer nobody is logged in to is not reachable.

The usage descriptions shown in the prompts for Local Network and Automation are part of
`macos/MacOSXBundleInfo.plist.in`. There is no usage description for Screen Recording and Accessibility: the
text of these prompts is fixed by macOS.

As long as Screen Recording has not been allowed, `veyon-server` keeps running, logs the reason and shows a
notice instead of the screen content to connected clients; capturing starts as soon as the permission is
available (macOS usually asks to quit and reopen the application, which launchd does automatically).

### PPPC profile for an MDM (template)

`macos/veyon-pppc.mobileconfig` is a **template** of a Privacy Preferences Policy Control profile (payload type
`com.apple.TCC.configuration-profile-policy`) for `veyon-server` (bundle identifier `io.veyon.veyonserver`). It
is not part of the build or the installer package and has **not been tested with an MDM**; the Team ID, the
payload UUIDs and the organization have to be replaced as described in the comment at its top.

Verified in Apple's payload reference
(<https://developer.apple.com/documentation/devicemanagement/privacypreferencespolicycontrol>, its pages
`Services` and `Services.Identity`, read in November 2026):

- `Accessibility` and `AppleEvents` can be allowed (`Authorization` = `Allow`). `AppleEvents` requires
  `AEReceiverIdentifier`, `AEReceiverIdentifierType` and `AEReceiverCodeRequirement`; the template uses
  `com.apple.loginwindow` with the requirement `codesign -display -r -` prints for
  `/System/Library/CoreServices/loginwindow.app` on macOS 27.2.
- Screen Recording can **not** be allowed: "`ScreenCapture` ... A profile can't grant access to the contents;
  it can only deny it." `Authorization` = `AllowStandardUserToSetSystemService` (macOS 11 and later, only valid
  for `ListenEvent` and `ScreenCapture`) lets users without administrator rights allow it in System Settings.
  Somebody still has to allow Screen Recording once on every computer.
- `PostEvent` ("Specifies the policies for the application to use CoreGraphics APIs to send CGEvents to the
  system event stream") has no such restriction, so the template allows it (`Authorization` = `Allow`); Veyon
  Server sends keyboard and mouse events with `CGEventPost`.
- `ListenEvent` (Input Monitoring, macOS 10.15 and later: "use CoreGraphics and HID APIs to listen to (receive)
  CGEvents and HID events from all processes") can **not** be allowed either: "A profile can't grant access to
  these events; it can only deny it." The template therefore uses `AllowStandardUserToSetSystemService` for
  it, like for Screen Recording. Veyon Server uses an event tap (`CGEventTapCreate`) to lock the input devices.
- `Identifier`, `IdentifierType` and `CodeRequirement` are required; application bundles must be identified by
  bundle ID and helper tools embedded in the bundle (`veyon-worker`) inherit the permissions of the bundle.
- The payload is accepted on the device channel only, not in a manually installed profile, and requires a
  user-approved MDM enrollment. Apple's deployment guide
  (<https://support.apple.com/guide/deployment/privacy-preferences-policy-control-payload-dep38df53c2a/web>)
  additionally says that supervision is required.
- The reference marks the `Accessibility` service and the keys of the identity dictionary as deprecated from
  macOS 27 on, in favour of the `Privacy` key of the declarative configuration
  `com.apple.configuration.app.settings`, and says that macOS 27 shows a notification for an `Accessibility`
  setting applied by a profile and lets the user change it.

The profile cannot target ad-hoc signed builds: `codesign -display -r -` shows `designated => cdhash H"..."`
for them (checked with the `veyon-server.app` of this port), which changes with every build. A Developer ID
signature is needed for a stable code requirement.

Unverified: the `CodeRequirement` in the template is the usual form of the designated requirement of Developer
ID signed applications and has to be compared with the `codesign` output of the signed bundle; whether the
profile makes the power and remote control features work without further prompts; whether `Accessibility`
alone already covers event taps and posting events, i.e. whether the `PostEvent` and `ListenEvent` entries of
the template are needed at all (they follow the payload reference, their effect has not been tested), and
whether Input Monitoring then still has to be allowed by hand on every computer; the declarative replacement
on macOS 27.

## Configuration and keys

| What | Where | Writable by |
|---|---|---|
| Configuration | `/Library/Preferences/com.veyon-solutions.Veyon.plist` | root |
| Authentication keys | `/Library/Application Support/Veyon/keys` (default of `%GLOBALAPPDATA%/keys`) | root; a private key is readable by its owner and access group only |
| LaunchDaemon | `/Library/LaunchDaemons/io.veyon.veyon-service.plist` | root |
| LaunchAgent of the server | `/Library/Application Support/Veyon/io.veyon.veyon-server.plist` | root |
| Master settings of a teacher | home directory of the user | user |

The configuration is system-wide like on Linux and Windows: ordinary users can read but not change it.
`veyon-cli config ...` therefore has to be run with `sudo`. Veyon Configurator runs as ordinary user and
saves the configuration by running `veyon-cli config import` through the administrator dialog.

### Displays shown by the internal VNC server

With `MacVncServer/DisplayIndex` at its default of `-1` the server shows **all displays** in one framebuffer,
like on Windows and Linux: the union of the display bounds with one pixel per point, arranged as in System
Settings > Displays, black where there is no display. This is what the screen selection of Veyon Master
("All screens", one entry per screen) needs. `0`..`n` shows a single display, `0` being the primary one.
This changes the meaning of `-1`, which used to be "primary display": set `DisplayIndex` to `0` to keep that.

`MacVncServer/NativeResolution` (pixels of the display mode, e.g. Retina, instead of points) applies to a single
display only, including `-1` on a computer with one display. Several displays are always shown in points, so a
Retina display is scaled down there. Every display is captured by a stream of its own (up to 30 frames per
second each). A mirroring display is not shown separately; on macOS 12 only the primary display is shown.

## Veyon Service: installation as root

`veyon-cli service register` (as root) refuses to register the LaunchDaemon unless the service executable, every
library dyld would map into it (LC_LOAD_DYLIB/LC_RPATH, transitively), every plugin in its plugin directory, the Qt,
QCA and OpenSSL plugin search paths and the server executable are owned by root and not writable by others (group
write only for wheel, no ACL granting write access, on a volume of the boot disk), including every parent directory and symbolic link. This keeps a normal user from getting
code executed as root.

Consequences:

- The `dist/` tree of a development build is user-owned and therefore **refused**. Builds with `WITH_TESTS=ON`
  refuse to register `io.veyon.veyon-service` at all.
- Supported: the installer package (which registers and starts the service itself), MDM, or a root-owned
  copy of `veyon-server.app` in `/Library/Application Support/Veyon`.
- `service register` does not overwrite an existing registration (like on Windows): `service unregister` first.
- If the service finds no trusted `veyon-server` at runtime it logs the reason once and stays idle (retrying every
  5 minutes) instead of exiting into a launchd restart loop.
