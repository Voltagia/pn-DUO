<h1 align="center">Peanuts Native DUO</h1>

<p align="center">
  Peanuts Native, set up for the Retroid Pocket Duo and other dual-screen handhelds with a 4:3 second screen.
</p>

<p align="center">
  <a href="https://github.com/Voltagia/pn-DUO/releases"><img alt="release" src="https://img.shields.io/github/v/release/Voltagia/pn-DUO?color=brightgreen"></a>
  <img alt="license" src="https://img.shields.io/badge/license-GPL--3.0--or--later-blue">
  <img alt="platform" src="https://img.shields.io/badge/platform-Android%2013%2B-green">
</p>

> [!NOTE]
> Peanuts Native DUO is an unofficial personal fork of [Peanuts Native](https://github.com/igawa6/peanuts-native) by igawa6.
> Please report problems with this build here, not upstream. It is not affiliated with Nintendo, and it contains no
> Nintendo code, keys or firmware. Use dumps of games you own, made from your own console.

## What it is

[Peanuts Native](https://github.com/igawa6/peanuts-native) turns a dump of a Switch game you own into an Android app. It is
not an emulator: the game's own ARM64 code runs on the phone's CPU, and its graphics are replayed on Vulkan. On a
dual-screen handheld, the second screen shows a live companion for the game, such as a map, your party or your quests.

Companions are made for the AYN Thor's almost square bottom screen (1240 x 1080). The Retroid Pocket Duo's bottom screen is
4:3 (1280 x 960), so official builds show companions there with a black bar on each side. Peanuts Native DUO is the same
app with that fixed, plus a few changes for the Duo. Every Peanuts Native release is rebuilt here with the DUO changes.

## What DUO adds

| Change | Where |
|---|---|
| **Companion ratio.** Fit (keep shape), **Stretch to screen** (the default here) or **Rearrange**, which lays a companion page out again for the wider screen: each part keeps its size, and the extra width goes to the gaps between them. Taps follow the picture. | Settings › Screens › Companion ratio, or per game in its Companion section |
| **Export and Import settings.** Save the app's settings to a file, and load them again after a reinstall or on another device. | Settings › App › Backup |
| **Busiest threads on the fast cores.** With Use fast cores on, the threads that do the most work each get one of the fast cores, and the busiest game thread joins the Android performance-hint (ADPF) session, so a late frame raises the clocks for the game's own work too. The companion's own thread stays off the fast cores: on the small cores, or on the middle ones where Android keeps the app off the small cores. `PN_PIN_MODE=classic` brings back the old pinning, by thread name. | Settings or Game settings › Use fast cores |
| **CPU measurements in the log.** Every 5 s, a `[vk] threads` line lists the busy cores and the six busiest threads, with their core and their share of it. | The game's log |
| **Each DLC pack read on its own.** A companion can read every add-on content pack separately (`aoc<N>:`), not just the first one, so it can show what each DLC adds. | Automatic |
| **Hades starts on Android 15 and later.** The game is told at most 3 screen images, so it no longer crashes after its first frames on Android 15, 16 and 17. From [upstream #2016](https://github.com/igawa6/peanuts-native/pull/2016), until an upstream release has it. | Automatic |
| **Upstream releases, with the DUO changes.** Each new Peanuts Native release is rebuilt here with the DUO changes within about 6 hours, and the app's update check offers these builds instead of the official ones. | Automatic |

Everything else comes from the upstream release, unchanged: the supported games, build kits, the companion catalog, GPU
drivers and the guides. For those, see [upstream's README](https://github.com/igawa6/peanuts-native#readme).

## Download

Get `PeanutsNative-<version>-DUO.apk` from [Releases](https://github.com/Voltagia/pn-DUO/releases).

Releases have their own version numbers, from 1.0.0. The middle number goes up with each new Peanuts Native release, the last
one with a release of DUO changes alone. Each release's notes name the Peanuts Native version it is built on. Each release's notes
list the APK's SHA-256 digest and its signing certificate, so you can check the file before you install it.

The app installs as `dev.nxnative.android.peanutsstretch`, next to the official Peanuts Native, with its own data. Your games,
keys and settings in the official app are not shared with it: use Export settings and Import settings to carry settings
across, and add your games again.

## Getting started

Setup works exactly as in [Peanuts Native](https://github.com/igawa6/peanuts-native#getting-started): allow All files access,
add your keys and firmware, add a game with the **+** button, and tap **Build**. The game's build kit downloads from
upstream's releases, just as in the official app.

## Tips for the Retroid Pocket Duo

- **Frame rate.** A steady 40 fps cap and frame generation up to the 120 Hz panel usually look smoother and run cooler than
  chasing 60.
- **GPU driver.** [Voltagia/turnip-adreno722-duo](https://github.com/Voltagia/turnip-adreno722-duo) is a Turnip (Mesa) build
  tuned for the Duo's Adreno 722. Pick it under GPU driver, in Settings or in a game's own settings.
- **Heat.** The `pace up to frame` lines in a game's log report the thermal headroom: 1.0 means the device is throttling. If
  a GPU-heavy game climbs there, lower its resolution first.

## How this fork is kept up to date

A scheduled workflow ([duo-release](workflows/duo-release.yml)) checks upstream every 6 hours. For a new release, it
rebases this fork's changes onto it, runs the tests, builds and signs the APK, and publishes it here with its own notes. If
a rebase conflicts, a test fails or the build fails, nothing is published and an issue is opened, so your installed build
stays as it is. The branches and the setup are explained in [duo/README.md](duo/README.md).

| Branch | What it holds |
|---|---|
| `main` | the default branch: the released build, with everything above |
| `companion-ratio` | the companion ratio feature on its own |
| `upstream-main` | upstream's `main`, unchanged |

## Credits and license

- [Peanuts Native](https://github.com/igawa6/peanuts-native) by igawa6, the app this build is made from, with all of its
  contributors and the community members who brought its games
- Banana Native by moceure, which Peanuts Native is a fork of, and nxnative by seedds, which Banana Native is based on
- [Eden Duo](https://github.com/igawa6/eden-duo), whose runtime the companions run on, and Eden, for LSFG
- Mesa's Turnip driver, for the GPU driver builds

Peanuts Native DUO is licensed under GPL-3.0-or-later, the same as Peanuts Native. See [LICENSE](../LICENSE).
