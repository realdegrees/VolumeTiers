![VolumeTiers](assets/banner.png)

# VolumeTiers

Volume control for car radios and headphones in GTA VI.

The game lets you switch a stationary radio between low, medium and high, but
not a car radio or your headphones. With this mod the radio wheel has the same
Volume button for both.

- Low, medium and high, switched with the Volume button on the wheel's Radio tab.
- Every car keeps its own level.
- Headphones have their own level. It starts at medium each time the game starts.
- While you listen, the game's music volume is set to 30%, 80% or 100%. It goes
  back to your own setting when you get out or take the headphones off.
- The button and its texts are the game's own, in your game language.

## Install

Needs [Vodka](https://github.com/skuza-oss/vodka) with
[VISE](https://github.com/letilav0/VISE) 0.7.1 or newer, game build 1.0.2.1.

1. Download `VolumeTiers.asi` from [Releases](https://github.com/realdegrees/VolumeTiers/releases).
2. Put it in the `plugins` folder next to `vodka.exe`.

To uninstall, delete the file.

## Build

Visual Studio 2022 or newer, CMake 3.24 or newer, and a VISE checkout for its SDK headers.

```powershell
cmake -S . -B build -A x64 -DVISE_SDK_INCLUDE_DIR=<path to VISE>/sdk/include
cmake --build build --config Release
```
