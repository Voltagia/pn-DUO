# Peanuts Native DUO changes

Each release's notes list only what is new in it (pick.py `notes()`): the items under **Next** below, and the Peanuts Native release it is built on when
that changed. Add a line under Next with each change a player would notice, in the same commit as the change. When the release workflow publishes a release
(not a dry run), it renames Next to that release's version and starts an empty Next above it (pick.py `roll`).

Only `- ` lines count. Upstream's own changes do not go here: the notes link upstream's release notes when the Peanuts Native version changes.

## Next

- **Upstream's fixes after 0.2.0:** built on upstream's `dev` branch, ahead of its next release (Cult of the Lamb's dark screen, the saves folder, per-game frame generation, and more).
- **Frame generation on or off per game,** with the EmuFlow / Lossless engine choice still for every game.
- **Hyrule Warriors: Definitive Edition builds:** its build kit comes from this fork's releases, as upstream's have none.

## 1.1.0

- **The companion keeps off the game's busiest core:** with Use fast cores on, the companion's own thread runs on the small cores, or on the middle ones where Android keeps the game off the small cores, so it no longer shares the fast core with the game's graphics.

## 1.0.1

- **Hades starts on Android 15 and later:** the game is told at most 3 screen images, so it no longer crashes after its first frames ([upstream #2016](https://github.com/igawa6/peanuts-native/pull/2016), not yet in an upstream release).

## 1.0.0

The first release, on Peanuts Native 0.1.11:

- **Companion ratio:** Fit, Stretch to screen (the default) or Rearrange, for a companion on a second screen of another shape, such as the Retroid Pocket Duo's 4:3 bottom screen. Settings › Screens › Companion ratio, or per game.
- **Export and Import settings:** Settings › App › Backup.
- **Use fast cores:** the busiest threads each get a fast core, and the busiest game thread joins the performance hint session.
- **CPU measurements:** a `[vk] threads` line in the game's log every 5 seconds.
- **Each DLC pack read on its own** by companions (`aoc<N>:`).
- **Updates** come from this fork's releases, a few hours after each upstream release.
