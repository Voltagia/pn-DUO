# Peanuts Native DUO: the personal build

This fork follows every Peanuts Native release (igawa6/peanuts-native) with a build of it that includes Companion ratio, set to
**Stretch to screen** by default. A companion made for the AYN Thor's almost square bottom screen (1240 x 1080) then fills a 4:3 bottom
screen (1280 x 960), such as the Retroid Pocket Duo's.

## The branches

| Branch | What it holds |
|---|---|
| `upstream-main` | upstream's `main`, exactly. The workflow force-syncs it; never commit to it. |
| `companion-ratio` | the feature alone, with upstream's default (Fit). This is the branch for the upstream pull request. |
| `main` | `companion-ratio` plus one personal commit: the default set to Stretch (`CompanionRatio.DEFAULT`), the update source as a Gradle property (`-PpnUpdateRepo`, in `build.gradle` and `Updater.java`), this folder and `.github/workflows/duo-release.yml`. It is the fork's default branch, because scheduled workflows run from there. |

Everything personal is in the workflow's `env` block: the upstream repository, the application ID suffix (`peanutsstretch`, so the
app is `dev.nxnative.android.peanutsstretch` and installs beside the official one) and the app's name. The update source is this fork
itself (`$GITHUB_REPOSITORY`).

Releases have this fork's own version (`pick.py`): 1.0.0 first, then the middle number up for each new upstream release (1.1.0) and the
last for a release of this fork's changes alone (1.0.1, the workflow's `force`). The app's versionName stays upstream's, because the app
downloads build kits by its exact version, so a suffix such as `0.1.11-duo` would break game builds. The DUO version goes in as
`-PpnDuoVersion` (`BuildConfig.PN_RELEASE_VERSION`), which the update check and the changelog compare and show instead.

Only the app's own update check reads this fork. Build kits, the companion catalog, GPU drivers and the About links keep using
upstream.

## What the workflow does

`duo-release` runs every 6 hours, and on demand from Actions › duo-release › Run workflow:

1. It picks upstream's newest release, by the app's own rules. Pre-releases count only when beta is on: the `beta` input, or else the
   `BETA_UPDATES` repository variable.
2. If this fork has no release with that tag yet, it:
   - syncs `upstream-main`
   - rebases `companion-ratio` onto the tag, then `main` onto `companion-ratio`
   - runs the Peanuts tests (`peanuts.yml`'s checks, plus the update check's tests)
   - builds the packer stage and the signed release APK, and checks its package, version and signer
   - renames the **Next** section of [CHANGES.md](CHANGES.md) to the new version, starts an empty Next, and pushes the branches
   - publishes a release tagged with the next DUO version (`v1.1.0`), with one asset, `PeanutsNative-<version>-DUO.apk`, and its own notes: only what is
     new since the previous release (the Next items, and the Peanuts Native version with a link to upstream's notes when that changed), never the whole
     list of DUO changes

   With each change a player would notice, add a `- ` line under Next in CHANGES.md, in the same commit. A dry run lists Next in its draft and changes
   nothing.
3. A conflict, a failing test or a failed build publishes **nothing**. The workflow then opens an issue (titled "DUO build: <tag>
   not published") with the conflict or the log, and your installed build stays as it is. To fix it, rebase by hand (the issue says
   how), push, and run the workflow again.
4. If upstream withdraws a release, it is withdrawn here too. If upstream promotes a beta to a full release, the same happens here.
5. If upstream's release has its own companion ratio setting (or already holds this feature's commits), an issue says so. In that case
   you can switch back to the official app.

## One-time setup

1. **Fork** igawa6/peanuts-native on GitHub. Keep all branches, so the tags come along too.
2. **Push the branches** from this checkout. Replace `<you>` with your GitHub user name:
   ```powershell
   git remote add origin https://github.com/<you>/peanuts-native.git
   ```
   ```powershell
   git push origin companion-ratio main
   ```
3. **Make `main` the default branch**: Settings › General › Default branch.
4. **Turn off upstream's workflows in the fork.** Actions › each of `tests`, `peanuts`, `lint-c`, `lint-python`, `fuzz`, `catalog`,
   `protected-files` › ⋯ › Disable workflow. Otherwise the syncs and rebases start them in your fork, where they only use minutes.
   Then enable Actions for the fork if GitHub asks.
5. **Make a signing key.** Keep the `.jks` file and its password somewhere safe and outside the repository. Losing them means you can
   no longer update the installed app: it would have to be uninstalled. A PKCS12 store uses one password for the store and the key,
   which is what `build.gradle` expects (`NX_SIGN_PASS` for both).
   ```powershell
   keytool -genkeypair -v -keystore "$HOME\peanuts-duo.jks" -storetype PKCS12 -alias duo -keyalg RSA -keysize 4096 -validity 36500
   ```
6. **Add the repository secrets** under Settings › Secrets and variables › Actions:
   - `NX_SIGN_STORE_B64`: the keystore as base64. This copies it to the clipboard:
     ```powershell
     [Convert]::ToBase64String([IO.File]::ReadAllBytes("$HOME\peanuts-duo.jks")) | Set-Clipboard
     ```
   - `NX_SIGN_ALIAS`: `duo`
   - `NX_SIGN_PASS`: the keystore password
   - `SYNC_TOKEN`: a fine-grained personal access token for this fork only, with **Contents: Read and write** and **Workflows: Read and
     write**. The workflow's own token may not push branches whose commits change `.github/workflows`, and upstream's commits do.
7. **Optional repository variables**:
   - `BETA_UPDATES` = `true` to build upstream's pre-releases too.
   - `GIT_NAME` / `GIT_EMAIL` = the identity the rebased commits are committed with. Use a no-reply address: the upstream pull
     request's checks refuse private e-mail addresses in changed files, and a public commit shows its committer.
8. **First run**: Actions › duo-release › Run workflow, with **dry_run** ticked. It builds and tests, then publishes a *draft*
   release (drafts are never offered to the app) and pushes no branch. Download the APK from the draft and test it (see below). If it
   is good, run the workflow again without dry_run: the draft is replaced by the real release.

## First install on the Retroid Pocket Duo

The DUO build has its own application ID, so it installs **beside** the official app. Nothing of the official app is changed or
lost, and you can go back to it at any time.

1. On the Duo, allow installing from your browser or file manager: Android asks when you open the APK.
2. Download `PeanutsNative-<version>-DUO.apk` from your fork's release and open it. Or, from a computer: `adb install <apk>`.
3. Open **Peanuts Native DUO** once and go through its setup. It points at the same game folders: your dumps and `.nup` files are
   shared, not copied.
4. Bring your built games over. The DUO build has its own storage (`Android/data/dev.nxnative.android.peanutsstretch`). Pick one way:
   - **In the apps, per game:** in the official app, hold the game's cover › **Storage** › **Export pack…**. In the DUO app, open
     the same game's sheet › **Import pack…** and pick the `.zip`. The game is then ready without a rebuild. If its companion is not
     there, install it from the game's **Game** tab › **Companion** section.
   - **Or rebuild:** tap the game in the DUO app and **Build**. The kit is downloaded again, and it takes as long as the first time.
   - Built games take space twice while both apps keep them. Uninstalling the official app later, once you no longer need it, gives
     that space back. Do not use Settings › Library › **Free up space** for this: it deletes the original dumps, which both apps use.
5. Bring your saves over: in the official app, a game's **Saves** tab › **Back up saves**; in the DUO app, **Saves** › **Import
   save** › the backup's `.zip` or folder. Backups are on shared storage, so both apps can reach them.
6. Settings are not shared: set them again in the DUO app. Settings › Screens › **Companion ratio** already says Stretch to screen.
7. Check it:
   - A game with a companion fills the whole bottom screen, without the bars.
   - A tap on a companion's button near the left and right edges hits that button.
   - With the CRT filter on the bottom screen, the scanlines cover the whole screen and line up.
   - Switching Companion ratio to Fit brings the bars back once you return to the game, and taps still hit.
8. From then on, the DUO app's update check offers each new build from your fork, like the official app's does.

## Switching back to the official app

The official app was never removed. Use it again, and uninstall Peanuts Native DUO when you no longer need it. Back up its saves
first (Saves › Back up saves): uninstalling removes its storage, including its built games.
