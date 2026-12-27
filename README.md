# E33AyoOnline

Play *Clair Obscur: Expedition 33* together. Friends can explore and control their own characters.

This unofficial fan mod is not affiliated with or endorsed by Sandfall Interactive or Kepler Interactive.

## Install

1. Download the [Latest Release](https://github.com/Ayoree/E33AyoOnline/releases).
2. In your Steam library, right-click the game and choose **Manage > Browse local files**.
3. Open `Sandfall\Binaries\Win64`.
4. Extract the archive next to `SandFall-Win64-Shipping.exe`.

### Linux / SteamOS (Proton)

1. Follow the installation steps above.
2. In Steam, open the game's **Properties > General > Launch Options** and set:

```sh
WINEDLLOVERRIDES="version=n,b" %command%
```

3. Use **Proton Experimental** (or another recent Proton build) under **Properties > Compatibility**.

## Play together

### Steam

1. The host starts the world.
2. The host presses `Esc` to open the pause menu.
3. The host selects **Open online lobby**, then **Invite friends** to send you an invite.
4. Accept the invite in the Steam overlay to join the host's game.
5. The host presses `/` key to open the mod menu and distribute characters between players.

### Direct IP

1. The host presses `/` to open **Co-op**, selects **Host by IP**, and sends you the displayed IP address and port.
2. Press `/`, enter the host's address as `IP:port`, and select **Join by IP**.
3. The host presses `/` key to open the mod menu and distribute characters between players.

> **Note:** The default mod menu key is the physical key to the left of right `Shift` (`/` on US layouts, `.` on Turkish Q layouts). You can rebind it in the Co-op window under **Settings**.

## Uninstall

Move the mod's `version.dll` and `E33AyoOnline` folder out of `Win64`.
Keep the folder if you want to retain settings and backups.

## For developers

### Build and test

Use an x64 Visual Studio developer shell with the C++ build tools and Windows SDK.
Add clang-cl 22+ (C++26), CMake 4.1+ and Ninja to `PATH`. Run these commands from the repository root.

```powershell
cd code
cmake --preset clang
cmake --build --preset release --target e33_package
```

CMake downloads dependencies on the first run. The mod files are in
`code/build/clang/Release/`. Follow the [installation steps](#install) to try the build.

From `code/`, run `cmake --workflow --preset check` to build and test both Debug and Release.
The tests run without the game.

### Contribute

- For bug reports, include steps to reproduce, expected and actual behavior, and whether you were hosting or joining.
- Keep pull requests focused. Format changed C++ files with clang-format 22 and add tests under `code/tests/`.
- Run the full check before submitting. Include the results and any in-game checks you performed.

## Support development

<p align="center">
  <a href="https://boosty.to/ayoree">
    <img src=".github/assets/boosty.svg" width="100%" alt="For those who play together. Support Ayoree on Boosty.">
  </a>
</p>

<p align="center">
  E33AyoOnline is free. If you’d like to help me keep improving it, visit <a href="https://boosty.to/ayoree"><strong>boosty.to/ayoree</strong></a>.
</p>
