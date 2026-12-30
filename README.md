# Kenshi Remix

Path-traced rendering for Kenshi, based on NVIDIA RTX Remix.

## New in V1.1

- **The world is now drawn directly.** The ground, buildings, rocks, plants and grass come from the game's own files, active mods and your save included, instead of only from what the game sends to the screen. They reach much farther than the game can show, and far less of them pops in.
- **New Kenshi tab in the settings menu**, with View Distance presets and other settings made for players. See [Settings](#settings).
- **Polished metal** on weapons, armour, helmets, skeletons and robotic limbs. Items retextured by mods keep their look.
- **Lights follow the game's own list**, so lamps and fires are lit when the game has them on. Fires and carried lanterns can stay lit by day.
- **Faster**, most of all in crowded cities and among many plants.
- **Less video memory used**: the game's own textures and meshes are kept in system memory.
- **Fixes**: clothes, characters and buildings of some mods showing the wrong texture, exploding clothes and hair, flickering dust, some of the dark lines in shadows on curved surfaces, and floors of buildings that did not follow the selected floor.

## Requirements

- Kenshi, Steam version 1.0.68, or version 1.0.65 with RE_Kenshi. Other versions are untested, and on them the world is only drawn as far as the game's own view distance.
- Windows 10 or 11, 64-bit.
- Microsoft Visual C++ Redistributable 2015-2022 (x64).
- GPU with Vulkan Ray Tracing support (theoretically any is supported, practical recommendation - RTX 40/50 series with 12GB+ VRAM).
- More than 16 GB of RAM is recommended.

## Installation

1. Download the archive from the Releases page.
2. Extract its contents into the Kenshi folder, next to `kenshi_x64.exe`.
3. Start the game.
4. **In Kenshi's own settings DISABLE SHADOWS AND REFLECTIONS!** Path tracing replaces both, so they only cost performance.

The first start takes longer while shaders are built. Can be significant in time - up to 10-15 minutes on stronger CPUs, longer by unknown amount on weaker CPUs.

## Updating from an earlier version

Close the game and extract the new archive over the old files. This replaces `user.conf`, where your saved settings are, so make a copy of it first if you changed any. Starting from the new file is recommended, as many settings have changed since V1.0. The first start builds the shaders again.

## Settings

### Opening the menu

Press **Alt+X** in the game. The menu has four tabs: General, Graphics, Kenshi and Content. If the developer menu opens instead, press Graphics Settings Menu in it.

Changes apply at once, but only until the game is closed. Press **Save Settings** at the bottom to keep them. They are stored in `user.conf`.

**Delete All User Settings** also removes the settings this mod comes with. To get those back, copy `user.conf` from the archive again.

### Kenshi tab

| Setting | What it does |
|---|---|
| View Distance | How far the ground, buildings, rocks, plants and grass are drawn: Low, Medium, High (default), Ultra or Custom. Lower presets mainly save video memory, roughly 1 GB between Ultra and Low. No preset shows less than Kenshi's own settings would. Custom shows a slider for each kind of object. |
| Fires Stay Lit by Day | Campfires, cooking fires and torches keep their light by day. The game turns it off from sunrise to sunset. |
| Carried Lanterns Stay Lit by Day | The same for lanterns on characters and pack animals. |
| Polished Metal on Weapons | Blades and metal fittings shine like metal. |
| Polished Metal on Armour and Skeletons | The same for plates, chain mail, helmets, skeletons and robotic limbs. |
| Polish | How shiny that metal is: 0 is dull, as in the game, 2 is like new. |
| Keep Game Data in System Memory | Frees video memory by using more RAM. Works best with more than 16 GB of RAM. Press Save Settings and restart the game after changing it. |

### If performance or video memory is short

1. Graphics tab: choose a faster DLSS mode.
2. Kenshi tab: set View Distance to Medium or Low.
3. Kenshi's own settings: lower the view distance.

### Developer menu

Everything else, such as sun, sky, fog, water, rain and single light types, is under Alt+X > Developer Settings Menu > Game Setup > Step 2: Parameter Tuning > Kenshi. These settings are for fine tuning, and some of them can significantly affect performance.

## Uninstallation

Delete the files extracted from the archive, the `usd` folder and the `rtx-remix` folder.

Or just reinstall the game from scratch.

## Crash reports

After a crash, a file named `remix-dx11-crash-<number>.dmp` is written to `%TEMP%`. Attach it when reporting the crash.

## Diagnostic logs

Off by default. To record logs for a bug report, change the line `rtx.dx11.kenshiTelemetry = False` in `user.conf` to `True` and restart the game. Logs are then written to the game folder, up to about 190 MB per session, and Ctrl+Alt+O records a detailed diagnostic capture. Set it back to `False` and restart to stop logging.

## Building from source

Requires Visual Studio 2022 with the C++ desktop development workload and Python on `PATH`. In PowerShell, from the repository folder:

```powershell
$env:Path = "C:\Program Files (x86)\Microsoft Visual Studio\Installer;$env:Path"
.\Build-X64ReleaseNow.ps1
```

Success is indicated by the line `DONE. Output folder`. Copy `_Comp64Release\src\d3d11\d3d11.dll` and `_Comp64Release\src\dxgi\dxgi.dll` over the same files of an existing installation. Both files must come from the same build.

The build downloads two components directly from pinned NVIDIA commits and verifies their SHA-256. `-NoDepsFetch` requires both to be present already.

- The DLSS Frame Generation 310.6.0 runtime: only `nvngx_dlssg.dll`, into the ignored `external/dlss_fg_runtime/` directory. The separate Packman DLFG SDK supplies the headers. Installation includes it in `_output/x64/`.
- The SHaRC 1.8.3 shader sources, into the ignored `submodules/sharc/` directory. Their license does not allow including them in this repository.

`package_release.ps1` stages `_output/x64/` by default and checks the FG DLL before packaging. A missing or incorrect runtime stops packaging instead of creating an incomplete archive.

## Credits and licenses

Modified version of [DXVK-Remix DX11](https://github.com/Murray2k6/dxvk-remix-DX11) by Murray2k6, which is based on [NVIDIA RTX Remix](https://github.com/NVIDIAGameWorks/dxvk-remix) and [DXVK](https://github.com/doitsujin/dxvk).

- DXVK: zlib license, see `LICENSE`.
- NVIDIA RTX Remix: MIT license, see `LICENSE-MIT`.
- Third-party components, including NVIDIA DLSS and SHaRC: see `ThirdPartyLicenses.txt`.
- Remix Plus is a community-maintained fork of NVIDIA's dxvk-remix, created and led by Kim2091.
- Drawing the game's world directly was inspired by [New Vegas RTX](https://github.com/Kim2091/New-Vegas-RTX) and [Fallout 4 RTX](https://github.com/Kim2091/Fallout-4-RTX), also by Kim2091.

This project is not affiliated with or endorsed by NVIDIA or Lo-Fi Games.
