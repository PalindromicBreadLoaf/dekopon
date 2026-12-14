<h1 align="center">Dekopon</h1>

<p align="center">
  <img src="docs/dekopon_square.webp" alt="Dekopon logo" width="220">
</p>

<p align="center"><sub>Logo by <a href="https://stickymangorice.com/">StickyMangoRice</a></sub></p>

<b>Dekopon</b> is an open-source 3DS emulator for the Nintendo Switch family of systems based on Azahar.

The Azahar base currently in use is Azahar master as of 2026-12-02 (post-2127.1)

Many many thanks to the Azahar team for creating such an amazing project in the first place!

<p align="center">
  <a href="https://ko-fi.com/palindromicbreadloaf">Support Dekopon development on Ko-fi</a>
</p>


# Project status

Currently, the project boots and runs many games at full speed with increased render resolution. (see the (outdated) compatibility list for details: https://cryptpad.fr/sheet/#/2/sheet/view/PJKtoq0haezswSwH8qgEJkp7NWO57qNNL7cq04JsJAM/)\
\
Other features include:
- Full gyro support
- CIA installation support
- Switch software (and hardware) keyboard support
- Multiple screen layouts via R3 (Press the right stick)
- Virtual touch input
- Full button remapping support
- In-game menu accessible via '+' and '-'
- Cheat, mod (LayeredFS), and texture-pack support
- System language/region toggle
- Arctic Base/Azahar Setup Tool support
  - It should be noted that Streetpass and Spotpass should not be used in games.
  - There may be a crash related to trying to access these features, so do try to avoid them.
  - On Switch 2 it is impossble to use Arctic Setup Tool to setup the console as connections
to Nintendo are blocked. Please copy over the files from a PC installation of Azahar instead.
- Full 3D support via Nintendo Labo VR Kit/Virtual Boy for Nintendo Switch
- (Virtual) Cartridge insertion support
- Resolution Upscaling
- Up to 4K output when docked.
- Amiibo (both actual and .bin amiibo images placed in `amiibo`)
- Camera support via static images placed in `camera`
- Loading ROMs via USB Mass Storage (Switch 1 only)
- In-built auto-updater
- Save management
- Save states
- Per-game options
- Frame generation via LSFG
- And other things I'm probably forgetting.

Feel free to request more features, but do note they may or may not be implemented due to either feasibility or time.

# Installation

Download the correct release for your console from the [releases](https://github.com/PalindromicBreadLoaf/dekopon/releases) page
and copy it to your SD card in your standard homebrew location (probably /switch). Be sure to rename it to `dekopon.nro`.

## Runtime modules

### Switch 1
Dekopon loads certain shared modules from the sd card to avoid having to include them in the nro. These are:

| File | Required? | Used for |
|---|---|---|
| `sdmc:/lib/uamrt.dnro` | Yes | Compiles specialised shaders for the deko3d renderer ([libuamrt](https://github.com/PalindromicBreadLoaf/libuamrt)) |
| `sdmc:/lib/nvk.dnro` | No | The Vulkan renderer ([NXVK](https://github.com/PalindromicBreadLoaf/nxvk)). Without it only deko3d is available as a graphics renderer. |

Installing via [hpak](https://github.com/ouncebrew/hpak) pulls these in as dependencies. If installing manually please copy at least uamrt.dnro to the lib folder on your sd card.

### Switch 2
All dynamically linked Switch 2 modules should already be placed in `sdmc:/kaihen/lib/` folder (notably drako3d.so.1, uam2rt.so.1, and ouncevk.so.1). If not, please update kaiHEN to get those files or download them via [hpak](https://github.com/ouncebrew/hpak).

Your legally acquired ROMs go in `/switch/dekopon/roms/`
(This can be changed in settings)

# Cheats, mods and texture packs

All three use the same folder layout as desktop Azahar/Citra, rooted at the dekopon directory on
your SD card (`/switch/dekopon/` by default). In every path below, `<TITLE_ID>` is the game's Title ID
in uppercase (e.g. `00040000000EC800`). If you have changed the default path, please reflect that in any of the directories below.

## Cheats

- Put a cheat file at `/switch/dekopon/cheats/<TITLE_ID>.txt`. The format is the standard Gateway / Action Replay format.
- Open the in-game menu (`+` and `-`) to switch individual cheats on and off while the game runs.
  Your choices are written back to the cheat file, so they persist across launches.

## Mods

Place mod files under `/switch/dekopon/load/mods/<TITLE_ID>/`:

Mods are applied when the game boots.

Currently, selecting a mod from a list is not supported. Be sure that the folders under titleID are
`romfs` `exefs` and/or `exheader.bin`

## Texture packs

- Loading: drop a pack in `/switch/dekopon/load/textures/<TITLE_ID>/`, then enable
  **Custom Textures** in the in-game menu (`+` and `-`). This toggle applies immediately and is
  remembered. For large packs, `preload_textures = true` loads the whole pack at boot to avoid 
  in-game hitching, at the cost of more memory. This may run you out of RAM depending on the texture pack size.
  It's best to use no more than 1080p textures since you'll run out of RAM fast using 4K textures for basically zero visual gain.
  Also, note that you may run into a crash trying to use too many custom textures and higher resolutions than 1x. There are
  some safeguards in place to prevent crashes, but it may still happen.
- Dumping): set `dump_textures = true` in the `[Utility]` config section. Textures
  the game uses are written to `/switch/dekopon/dump/textures/<TITLE_ID>/`. This setting takes
  effect on the next launch. (You should also really just do this on PC. Performance will be degraded
  using this option.)

# Save management

Press `+` on a title in the library to open its details panel, then `Y` for the save tools.
Inside that panel:

- `X` makes a new backup of the save currently on the emulated card.
- `A` restores the highlighted backup over the emulated save.
- `Y` deletes the highlighted backup.
- Left/Right switches between save data and extdata, if the title has extdata.

Backups are written to the SD card in Checkpoint's layout, so a real 3DS running Checkpoint
reads them directly and vice versa:

```
sdmc:/3ds/Checkpoint/saves/0x<UNIQUEID> <Title>/<backup name>/
sdmc:/3ds/Checkpoint/extdata/0x<EXTDATAID> <Title>/<backup name>/
```

**Games that use secure values (notably Pokemon games) will not work copying saves from
Dekopon -> 3DS.** Going the other way is fine.

# Loading games from USB storage

Dekopon mounts USB mass storage automatically, so drives plugged into the dock (or into the console)
show up without any extra setup. Yyou'll get a notice naming the mount point when one is inserted or
the opposite if it is removed.

FAT12/16/32, exFAT, NTFS, and EXT2/3/4 (recommended) are the supported filesystems.

To use a ROM folder on an external drive, go to the Paths tab and set **second ROM folder** to a
folder on said drive.

Please only use the second folder rather for USB. This folder is rescanned asynchronously on each 
boot so it's okay to be swapped around constantly.

# Updating

Updating should be done via [hpak](https://github.com/ouncebrew/hpak). This makes sure that all modules
and the nro are up to date and compatible with each other.

Dekopon can update itself. This is found under **Settings > General**.

- **Check for Updates** asks GitHub what the newest release is and offers to install it, or
  says if you are on the latest version.
- **Update Channel** picks between *Stable* and *Prerelease*. Stable releases are less likely to
  have bugs, but may be behind in features.
- **Release Notes** shows the notes for the build you're on.
- **Show What's New** controls whether you get a pop-up on boot after a new update explaining what
  has changed.

Obviously, this needs a working internet connection.

# LSFG

2/3/4x frame generation is supported via LSFG. You must supply your own Lossless.dll downloaded from
[Steam](https://store.steampowered.com/app/993090/Lossless_Scaling/) to use this feature. Lossless.dll
should be placed in `sdmc:/switch/dekopon/lsfg/Lossless.dll`. The settings UI (Under Settings > Graphics >
Frame Generation) will tell you if the file was detected. This has a very large GPU performance impact 
(much more than increase render resolution), so expect to have to overclock the GPU to get good results
out of it. I found that 2x is possible in handheld at 460MHz with 25% flow scale. Mess around with the 
settings to see what best suits you and your perferances.

To enable frame generation, set the `Frame Generation` option to `On:`. This will look weird in the menu,
as it will say `On: Off`, but that's because the menu is already 60fps, and thus doesn`t need framegen running.
The second variable is just the status of it currently. In-game, this will change to active for sub-60fps games
(only on Switch 1, Switch 2 can do framegen up to 120Hz).

Note on first boot there will be a significant delay when starting the game as the frame generation shaders need
to be compiled first. This only needs to happen once, then games will boot at the same speed as before again.

# Amiibo

You can use your actual amiibo figures now in games! Just go to the `Amiibo` tab in the quick menu, then choose
to scan a real amiibo figure. After this, amiibo scanning will work as it does normally.

Note that this can corrupt your amiibo, so be safe and have backups. I've never experienced corruption, but it is
possible.

There is one quirk, however, when saving a new game to the amiibo, you will get an error stating to open the menu
to delete the previously saved data (only one game can exist on an amiibo at a time). This requires you to continue
to hold the amiibo over the nfc touchpoint while navigating the menu to delete the previously stored information so
that the game can save the new information to it. It's super janky, I know, but it's the best way I could find, and 
it only happens once per new amiibo registered to a game. It's easier to just fully wipe the amiibo beforehand if you
wish to do this. 

# Build instructions

These steps are for Switch 1. See [Switch 2](#switch-2) below for the differences.

## Required packages
The current build requires DevkitPro. Please install from here [DevkitPro Install](https://devkitpro.org/wiki/Getting_Started)
### DevkitPro Packages
- switch-dev
- switch-freetype
- switch-bzip2
- switch-libpng
- switch-zlib
- switch-curl
- switch-libexpat
- switch-ntfs-3g and switch-lwext4 *(optional. Without them USB drives mount FAT and exFAT only\*)*
### System Packages
- cmake
- git
- meson and ninja
- A Rust toolchain with `rust-src`, and `bindgen` (for libuamrt)
- glslang (`glslangValidator`)
- podman or docker (for NXVK)

\*Both are detected at configure time. If they are missing, configuring prints
`libusbhsfs: FAT and exFAT support only` and NTFS/EXT drives simply won't mount.

## 1. Clone the repositories

The dependencies are expected next to the dekopon checkout, in this layout:

```
dekopon/
deko3d-ex/
libnx-dlink/
libuamrt/
nxvk/
```

```shell
git clone --recursive https://github.com/PalindromicBreadLoaf/dekopon.git
git clone https://github.com/PalindromicBreadLoaf/deko3d-ex.git
git clone -b TLS-support https://github.com/PalindromicBreadLoaf/libnx-dlink.git
git clone https://github.com/PalindromicBreadLoaf/libuamrt.git
git clone -b switch-dlink https://github.com/PalindromicBreadLoaf/nxvk.git
```

To keep them elsewhere, pass `DEKO3D_EX_ROOT`, `DLINK_ROOT`, `UAMRT_ROOT` or `NXVK_ROOT` to CMake.

## 2. Build deko3d-ex and libnx-dlink
```shell
make -C deko3d-ex -j$(nproc)
make -C libnx-dlink -j$(nproc)
```

## 3. Build libuamrt

```shell
cd libuamrt
meson setup build
ninja -C build
cross/rust/build-std-sysroot.sh
meson setup build-dnro --cross-file cross/switch-dnro.cross -Druntime=true -Ddnro=true \
    -Ddlink_dir="$PWD/../libnx-dlink"
ninja -C build-dnro
cd ..
```

The module is placed in `libuamrt/build-dnro/source/uamrt.dnro`. Copy this to your sd card
under `sdmc:/lib/uamrt.dnro`.

## 4. Build NXVK

Optional. To skip Vulkan support, leave this out and add `-DENABLE_VULKAN=OFF` when configuring.

```shell
cd nxvk
make image
make
podman run --rm -v "$PWD:/work:z" -w /work -e CROSS_BUILD=/work/switch/build/cross \
    localhost/nxvk bash switch/build/build-dnro-archives.sh
DLINK="$PWD/../libnx-dlink" bash switch/build/build-dnro.sh
cd ..
```

The module is `nxvk/switch/build/dnro/out/nvk.dnro`. Copy it to `sdmc:/lib/nvk.dnro`.

## 5. Configure and build
```shell
cd dekopon
cmake -S . -B build/switch \
    -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build build/switch --target citra_switch_nro -j$(nproc)
```

The output nro should be located in build/switch/src/citra_switch/dekopon.nro. Copy this
to `sdmc:/switch/dekopon/dekopon.nro`.

## Switch 2

Needs libounce, drako3d, libuam2rt and the host `uam2` compiler in `$DEVKITPRO/tools/bin`.

```shell
cmake -S . -B build/ounce \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/CMakeModules/OunceToolchain.cmake \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build build/ounce --target citra_switch_nro -j$(nproc)
```

# How can I contribute?

### Pull requests

If you want to implement a change and have the technical capability to do so, we would be happy to accept your contributions.

If you are contributing a new feature, it is highly suggested that you first make a Feature Request issue to discuss the addition before writing any code. This is to ensure that your time isn't wasted working on a feature which isn't deemed appropriate for the project.

After creating a pull request, please don't repeatedly merge `master` into your branch. A maintainer will update the branch for you if/when it is appropriate to do so.

### Compatibility reports

Do not ever contact the upstream Azahar project about any issues regarding this port. 
They have no relation to this project whatsoever and do not wish to deal with random issues regarding it.
Please only create issues in this repository regarding bugs found here unless they are directly applicable upstream and also happen 
the exact same as here.

To do so, simply read https://github.com/azahar-emu/compatibility-list/blob/master/CONTRIBUTING.md and follow the instructions.

Contributing compatibility data helps more accurately reflect the current capabilities of the emulator, so it would be highly appreciated if you could go through the reporting process after completing/playing a game.
