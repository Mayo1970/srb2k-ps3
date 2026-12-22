<p align="center">
  <img src="ICON0.PNG" alt="SRB2Kart">
</p>

# SRB2Kart for PlayStation 3

Version 1.0

This is an unofficial PlayStation 3 port of [SRB2Kart](https://github.com/STJr/Kart-Public) v1.6, a kart racer built on the Sonic fangame [Sonic Robo Blast 2](https://srb2.org/). It runs on consoles with custom firmware (CFW) or HEN.

This repository builds the PS3 version only. For other platforms, use the [original project](https://github.com/STJr/Kart-Public).

## Installation


- Grab the game data from the official [SRB2Kart v1.6 release](https://github.com/STJr/Kart-Public/releases). The package does not contain it.
- For the server browser: [`cacert.pem`](https://curl.se/ca/cacert.pem), the Mozilla certificate bundle published by curl

### Steps

1. Install `srb2kart_ps3.pkg` with the Package Manager on the XMB.
2. Create the folder `/dev_hdd0/data/srb2kart/` with an FTP client or a file manager.
3. Copy the seven game data files and `cacert.pem` into that folder.

### Folder layout

```
/dev_hdd0/
├── game/KARTPS300/        created by the package
└── data/srb2kart/         created by you
    ├── srb2.srb
    ├── gfx.kart
    ├── textures.kart
    ├── chars.kart
    ├── maps.kart
    ├── sounds.kart
    ├── music.kart
    └── cacert.pem         needed for the server browser
```

Keep the file names in lowercase, because the PS3 hard drive is case-sensitive. Use unmodified v1.6 files: the game checks them at startup.

Settings and progress are saved in `data/srb2kart/`, so they survive a reinstall of the package. Add-ons downloaded from servers go in its `DOWNLOAD` folder.

## Controls

These are the defaults. You can change them in the options menu.

| Button | Action |
|---|---|
| Left stick | Steer and aim items |
| Cross | Accelerate / confirm |
| Circle | Brake / back |
| Square | Look back |
| Triangle | Change viewpoint |
| L1 | Use item |
| R1 | Drift |
| D-pad Up | Show rankings |
| D-pad Down | Open chat (online) |
| L3 + R3 | Open chat (online) |
| Start | Menu |
| Select | Pause |
| Select + Triangle | Open the console, then Triangle to type a command |

### If something does not work

| Problem | Solution |
|---|---|
| The server browser is empty or shows an error | Check that `cacert.pem` is in `/dev_hdd0/data/srb2kart/` and that the PS3's date and time are correct. |
| Nobody can join your game | Check the forwarding of UDP port 5029. |
| A LAN game does not appear | LAN search does not work on PS3 yet. Join by IP address. |

## Using the chat

Press **L3 + R3**, or **D-pad Down**.

## Building

The build runs in a Docker image that contains the PS3 toolchain. From the repository root, in PowerShell:

```powershell
docker run --rm -v "${PWD}:/src" -w /src mayo2853/ps3dev-latest:latest make -j8 pkg
```

The package is written to `build/srb2kart_ps3.pkg`.

| Command | Result |
|---|---|
| `make pkg` | Release package in `build/` |
| `make DEBUG=1 pkg` | Debug package with logs, in `build_dbg/` |
| `make PROFILE=1 pkg` | Release code with performance measurements, in `build_prof/` |
| `make linkcheck` | Checks the size limits of the executable |
| `make clean` | Deletes all build output |

After you edit a shader in `src/ps3/gl/shaders/`, run `bash tools/ps3/compile_kart_shaders.sh` from Git Bash. It needs the NVIDIA Cg Toolkit and Docker.

## AI disclosure

This port is AI assisted. AI has been used to review and debug.

AI assistance only applies to the work on this port. SRB2Kart itself, with its art, music and levels, was made by the people credited below.

## Credits
- [Kart Krew](https://www.kartkrew.org): SRB2Kart. The full team is listed in the in-game credits.
- [Sonic Team Junior](https://srb2.org/): Sonic Robo Blast 2
- The Doom Legacy team: the engine that SRB2 is based on
- id Software: the original Doom engine
- SEGA and Sonic Team: Sonic the Hedgehog

**PS3 tools and code**

- [ps3dev](https://github.com/ps3dev) and contributors: [PSL1GHT](https://github.com/ps3dev/PSL1GHT) and [ps3toolchain](https://github.com/ps3dev/ps3toolchain)
- [IoQuake3-PS3](https://github.com/Mayo1970/IoQuake3-PS3), by the same maintainer: the source of the OpenGL layer and other PS3 platform code
- [ioquake3](https://github.com/ioquake/ioq3) and its contributors: the base of IoQuake3-PS3

**Libraries**

- [Lua](https://www.lua.org/), by PUC-Rio: scripting (as the modified BLUA version)
- [libogg and libvorbis](https://xiph.org/), by the Xiph.Org Foundation: music decoding
- [curl](https://curl.se/), by Daniel Stenberg and contributors, with [Mbed TLS](https://github.com/Mbed-TLS/mbedtls): secure connections to the server list
- [libpng](http://www.libpng.org/pub/png/libpng.html) and [zlib](https://zlib.net/): images and compression

## License

The source code is licensed under the [GNU General Public License, version 2](LICENSE). Third-party components have their own licenses: see [LICENSE-3RD-PARTY.txt](LICENSE-3RD-PARTY.txt) and the `COPYING` files in [src/ps3/thirdparty/](src/ps3/thirdparty/).

## Disclaimer

This is an unofficial fan project. It is not affiliated with or endorsed by Kart Krew, Sonic Team Junior, SEGA, Sonic Team or Sony. Sonic the Hedgehog and related characters belong to SEGA. PlayStation is a trademark of Sony Interactive Entertainment.
