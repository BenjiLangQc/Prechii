<!--
# SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-License-Identifier: GPL-2.0-or-later
-->

<p align="center">
  <img src="dist/branding/prechii_icon.png" alt="Prechii" width="160">
</p>

# Prechii

**Ocarina of Time, with precision.**

Prechii is an experimental, open-source Nintendo Switch 2 emulator focused on **The Legend of Zelda: Ocarina of Time**. It is a fork of [Lichii](https://github.com/zortos293/Lichii) by zortos293, which builds on Eglantine, Eden, yuzu and Sudachi. The name is short for precision: every pixel the upscaler draws and every frame it generates should land where the game put it, without smearing, stripes or stutter.

This is an independent fork. It is not an official Lichii release, and neither Prechii nor Lichii is affiliated with Nintendo.

## What Prechii adds

- **Motion vectors for every character.** Lichii gives DLSS and frame generation real motion only for the camera and Link, so moving NPCs smear. Prechii gives every skinned character its own motion.
- **Jittered DLSS.** DLSS now gets the same sub-pixel camera jitter as FSR, so skies, sunsets and haze no longer build horizontal stripes (also sent upstream as [zortos293/Lichii#2764](https://github.com/zortos293/Lichii/pull/2764)).
- **Fewer shader hitches.** Draws whose pipeline isn't built yet are skipped by default, and their shaders translate in the background instead of on the GPU thread. On a cold shader cache this cut frames over 100 ms from 49 to 4 on the same route, with no visible pop-in.
- **AMD FSR Frame Generation.** AMD's own frame generation, through AMD's frame generation swapchain, fed with Ocarina's depth, the motion vectors above, the jitter and the camera. It runs on any GPU (FSR Frame Generation 3.1; RX 9000 cards get AMD's newer model), at 2×. In fullscreen 4K it also gets each frame without the HUD, so the HUD stays still in generated frames. It needs Game upscaling on NVIDIA DLSS or FSR (with Off, the game's own upscaler gives it no inputs). Its DLL comes from AMD: download it with FSR 4's under Graphics, AMD FSR 4. Ported from a draft by JuliusBairaktaris ([zortos293/Lichii#831](https://github.com/zortos293/Lichii/pull/831)).
- **FSR on every GPU.** FSR 3.1 is on by default, and NVIDIA DLSS falls back to it where DLSS can't run, so cards without DLSS still get the motion vectors and jitter. Game upscaling is one choice (Off, NVIDIA DLSS on RTX cards, FSR 3.1, FSR 4 where it runs); Off keeps the game's own upscaler.
- **Graphics presets for Ocarina.** Low-end, Mid-range and High-end keep the resolution at 1× (which the DLSS and FSR replacement needs), leave anti-aliasing to the upscaler and frame generation to you, and set DLSS's render scale: Performance, Balanced or Automatic.
- **Upscaler debug views** (`PRECHII_MOTION_VIEW=1` for motion, `=2` for depth near the far plane) to check what DLSS and FSR are given.

Measured on an RTX 5080 in one spot at 4K, in game frames per second (each 2× frame generation shows about twice as many): 108 with DLSS Quality and no frame generation, 99 with AMD FSR Frame Generation, 92 with DLSS Frame Generation, and 106 with FSR 3.1 and optical flow frame generation, which only sees finished images. AMD's and NVIDIA's frame generation make their frames on the same GPU while the game renders, AMD's at about half the cost.

Next, shader stutter on a first visit. Measured on an RTX 5080 with an empty shader cache, a few minutes across several areas built 202 compute and 2,340 graphics pipelines during play: compute took 0.4 s of the GPU thread's time and graphics 1.4 s. Lichii's "Precompile All Shaders" builds the game's compute shaders and then discards them, so keeping them would save at most that 0.4 s. Graphics pipelines need the game's draw state, so only your own play can predict them; that is where the rest of the stutter is.

Nothing in this repository or its releases contains game files, keys, firmware, shader caches or recipes. Everything Prechii precompiles comes from the player's own game files on the player's own PC.

## Downloads and setup

There are no Prechii releases yet. Build it yourself with the [build guide](docs/Build.md).

Use homebrew you have permission to run, or your own games and system files dumped from a console you own, where permitted by applicable law. Games, keys and firmware are not included, and the project does not provide sources for them.

### Data folder

Prechii keeps its own profile, separate from Lichii's, so the two can be installed side by side: `%APPDATA%\prechii` on Windows, and the `prechii` directories under `$XDG_DATA_HOME`, `$XDG_CONFIG_HOME` and `$XDG_CACHE_HOME` on Linux and macOS. A portable `user/` folder next to the program takes priority, as in Lichii.

## Issue reports

Report Prechii problems on [this repository's issues](https://github.com/BenjiLangQc/Prechii/issues), not Lichii's. Include the build, game version, CPU, GPU, driver version, relevant settings and the log from the affected session, after checking it for personal information. Help, Report a Bug (Ctrl+F12) saves a report ZIP and opens an issue with your description and build filled in; a game's Submit compatibility report opens one with the game, build, hardware and settings.

Do not upload game files, keys, firmware, shader caches, GPU traces, frame dumps or crash dumps: they can contain game data.

## Building

See the [build guide](docs/Build.md), [user documentation](docs/user/README.md) and [coding guidelines](docs/Coding.md). Most internal names (build targets, source folders, settings keys) still use Lichii's and Eden's names, which keeps merging upstream fixes simple. The GUI program is built as `prechii.exe` on Windows.

## Artwork

The Prechii icon and wordmark are in [dist/branding](dist/branding) (`prechii_icon.svg`, `prechii_wordmark.svg`). [tools/prechii/make_assets.py](tools/prechii/make_assets.py) renders them into the icon and wordmark files the build uses. Lichii's own artwork, by YOB (yobslab), remains in the same folder for reference and is not used by Prechii's builds.

## Credits and license

Prechii is based on [Lichii](https://github.com/zortos293/Lichii) by zortos293 and its contributors, which inherits the work of the Eglantine, Eden, yuzu and Sudachi projects and their contributors, including Eglantine's original developer Camille LaVey. Their copyright notices are kept in the source, and upstream attribution and third-party license obligations continue to apply.

Prechii is distributed under the GNU General Public License, version 3 or later. See [LICENSE.txt](LICENSE.txt) and the source files for applicable license terms.
