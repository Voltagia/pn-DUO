# Peanuts Native DUO changes

Each release's notes list only what is new in it (pick.py `notes()`): the items under **Next** below, and the Peanuts Native release it is built on when
that changed. Add a line under Next with each change a player would notice, in the same commit as the change. When the release workflow publishes a release
(not a dry run), it renames Next to that release's version and starts an empty Next above it (pick.py `roll`).

Only `- ` lines count. Upstream's own changes do not go here: the notes link upstream's release notes when the Peanuts Native version changes.

## Next

- **Three frame generators to pick from:** Off, ZeroFG, Lossless (LSFG) or EmuFlow, under Frame generation, on a game's page and live in the in-game panel. Each keeps its own options: target and frames per game frame for all three, motion estimation for Lossless, Less ghosting for EmuFlow. If your engine was EmuFlow, it stays EmuFlow.
- **No generated frames while the picture is still, for every generator** (it was EmuFlow and Lossless only), and frame generation's GPU time in the game's log for each.
- **Two cooling options from [Kenny-PR](https://github.com/Kenny-PR)'s Emu-Native Cold phone mode,** in Settings › Advanced › Performance, off by default and not yet measured on the Duo: *Encoder sleeps at once* (the command encoder stops spinning when it runs out of work) and *ADPF power efficiency* (Android is asked to favour power over speed for the game's threads).

## 1.2.0

- **EmuFlow ghosts less,** by [Kenny-PR](https://github.com/Kenny-PR), from [Emu-Native 0.0.9](https://github.com/Kenny-PR/Emu-Native/releases/tag/0.0.9): where the motion match is weak, the generated frame fades to a plain blend instead of warping along a wrong path. The motion search also stops early on still areas and near-perfect matches.
- **Less ghosting (experimental),** by [Kenny-PR](https://github.com/Kenny-PR), from [Emu-Native 0.1.0](https://github.com/Kenny-PR/Emu-Native/releases/tag/v0.1.0): a new EmuFlow option for fewer double edges in fast motion and a steadier HUD. Off by default, as it may use more GPU; find it under Frame generation with EmuFlow picked. It can be switched while a game runs.
- **More GPU times in the game's log:** each EmuFlow step, and the upscale of every game and generated frame.
- **Background off fast cores (experimental),** by [Kenny-PR](https://github.com/Kenny-PR), from Emu-Native's bg-threads-test branch: shader work done in the background while you play stays off the processor's fastest cores, so the game keeps them. Off by default, as it is not measured on the Duo yet; find it in Settings › Graphics, under Use fast cores.
- **Your screen rate stays with frame generation on:** the app no longer drops the screen to 60 Hz (Peanuts Native 0.2.2 started asking for it while a game loads, and it then stayed). It only asks for a faster rate when the generated frames need one; 60 Hz is used when you set it, or battery saver does.
- **Go on anyway works on the Builds page's heat wait:** it now lifts the wait before the next game in the queue (fix from Emu-Native 0.0.9).

## 1.1.1

- **EmuFlow with upstream's per-game frame generation:** on or off is kept per game; the engine (EmuFlow or Lossless) and its options stay one choice for every game.
- **Hyrule Warriors: Definitive Edition builds:** its build kit comes from this fork's releases, as upstream's have none.

### Also new since DUO 1.0.1, left out of 1.1.0's notes

- **EmuFlow frame generation,** by [Kenny-PR](https://github.com/Kenny-PR), from their fork [Emu-Native](https://github.com/Kenny-PR/Emu-Native): no Lossless.dll needed. Pick EmuFlow or Lossless under Frame generation › Engine; a note there says what each trades (Lossless: better picture, heavier; EmuFlow: rougher picture, smoother).
- **No generated frames while the picture is still:** menus and paused scenes are not interpolated, which saves GPU work.
- **Generated frames line up with the screen's refresh,** for steadier pacing, by [aaron4567891-prog](https://github.com/aaron4567891-prog) ([upstream #961](https://github.com/igawa6/peanuts-native/pull/961), not merged there yet).
- **Frame generation's own GPU time** in the game's log, for EmuFlow and Lossless.
- **The launcher is covered on the second screen** under a companion, with the system bars hidden: no black bar under companions.
- **64 command buffer slots** for the graphics replay ([upstream #574](https://github.com/igawa6/peanuts-native/pull/574), not merged there yet): a game that submits often overlaps its work with the GPU.
- **From Cherry Native:** an FPSLocker plan made for another build of a game no longer stops it from starting (it runs at its own frame rate), and a video shows black until its first picture.
- **Graphics safety fixes:** out-of-range viewports, texture copies of more than 64 layers, texture reads past a level's edge, and a failed screen update that could freeze the picture.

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
