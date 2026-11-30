<!--
# SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-License-Identifier: GPL-2.0-or-later
-->

<p align="center">
  <img src="dist/branding/prechii_icon.png" alt="Prechii" width="160">
</p>

# Prechii

Prechii is an experimental, open-source Nintendo Switch 2 emulator focused on **The Legend of Zelda: Ocarina of Time**. It is a fork of [Lichii](https://github.com/zortos293/Lichii) by zortos293, which builds on Eglantine, Eden, yuzu and Sudachi.

This is an independent fork. It is not an official Lichii release, and neither Prechii nor Lichii is affiliated with Nintendo.

## What Prechii adds

Work in progress, in this order:

1. **Shader precompilation.** Build Ocarina of Time's shaders from your own game files before you play, so the first run doesn't stutter. Lichii's "Precompile All Shaders" builds compute shaders from the game files but discards them after compiling; Prechii keeps them so the game doesn't compile them again in play.
2. **Motion vectors for every character.** Lichii and its forks give DLSS and frame generation real motion only for the camera and Link, so moving NPCs smear. Prechii extends that to other animated characters.
3. **DLSS and FSR frame generation tuned for Ocarina of Time,** building on Lichii's DLSS Frame Generation.

Nothing in this repository or its releases contains game files, keys, firmware, shader caches or recipes. Everything Prechii precompiles comes from the player's own game files on the player's own PC.

## Downloads and setup

There are no Prechii releases yet. Build it yourself with the [build guide](docs/Build.md).

Use homebrew you have permission to run, or your own games and system files dumped from a console you own, where permitted by applicable law. Games, keys and firmware are not included, and the project does not provide sources for them.

### Data folder

Prechii keeps its own profile, separate from Lichii's, so the two can be installed side by side: `%APPDATA%\prechii` on Windows, and the `prechii` directories under `$XDG_DATA_HOME`, `$XDG_CONFIG_HOME` and `$XDG_CACHE_HOME` on Linux and macOS. A portable `user/` folder next to the program takes priority, as in Lichii.

## Issue reports

Report Prechii problems on [this repository's issues](https://github.com/BenjiLangQc/Prechii/issues), not Lichii's. Include the build, game version, CPU, GPU, driver version, relevant settings and the log from the affected session, after checking it for personal information.

Do not upload game files, keys, firmware, shader caches, GPU traces, frame dumps or crash dumps: they can contain game data.

## Building

See the [build guide](docs/Build.md), [user documentation](docs/user/README.md) and [coding guidelines](docs/Coding.md). Most internal names (build targets, source folders, settings keys) still use Lichii's and Eden's names, which keeps merging upstream fixes simple. The GUI program is built as `prechii.exe` on Windows.

## Artwork

The Prechii icon and wordmark are in [dist/branding](dist/branding) (`prechii_icon.svg`, `prechii_wordmark.svg`). [tools/prechii/make_assets.py](tools/prechii/make_assets.py) renders them into the icon and wordmark files the build uses. Lichii's own artwork, by YOB (yobslab), remains in the same folder for reference and is not used by Prechii's builds.

## Credits and license

Prechii is based on [Lichii](https://github.com/zortos293/Lichii) by zortos293 and its contributors, which inherits the work of the Eglantine, Eden, yuzu and Sudachi projects and their contributors, including Eglantine's original developer Camille LaVey. Their copyright notices are kept in the source, and upstream attribution and third-party license obligations continue to apply.

Prechii is distributed under the GNU General Public License, version 3 or later. See [LICENSE.txt](LICENSE.txt) and the source files for applicable license terms.
