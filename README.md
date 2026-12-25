<p align="center">
  <img src="ICON0.PNG" alt="SRB2Kart">
</p>

# SRB2Kart for PlayStation 3

Version 1.0.1

This is an unofficial PlayStation 3 port of [SRB2Kart](https://github.com/STJr/Kart-Public) v1.6, a kart racer built on the Sonic fangame [Sonic Robo Blast 2](https://srb2.org/). For other platforms, use the [original project](https://github.com/STJr/Kart-Public).

## Install

You need:

- A PS3 with custom firmware (CFW) or HEN, and a FAT32 USB drive.
- Git and [Docker](https://docs.docker.com/get-docker/) on a computer, to build the package.
- The game data, which the package does not contain: download `AssetsLinuxOnly.zip` (221 MB) from the [SRB2Kart v1.6 release](https://github.com/STJr/Kart-Public/releases/tag/v1.6). Despite its name, it is the right file for the PS3.
- For the server browser only: [`cacert.pem`](https://curl.se/ca/cacert.pem), the Mozilla certificate bundle published by curl.

### Steps

1. Build the package, in PowerShell or a Linux shell:

   ```
   git clone https://github.com/Mayo1970/srb2k-ps3.git
   cd srb2k-ps3
   docker run --rm -v "${PWD}:/src" -w /src mayo2853/ps3dev-latest:latest make -j8 pkg
   ```

   The first run also downloads the PS3 toolchain, about 630 MB. The result is `build/srb2kart_ps3.pkg`.

2. Unzip `AssetsLinuxOnly.zip`. On the PS3, create the folder `/dev_hdd0/data/srb2kart/` with an FTP client or a file manager, and copy these files into it:

   ```
   /dev_hdd0/data/srb2kart/
   ├── srb2.srb
   ├── gfx.kart
   ├── textures.kart
   ├── chars.kart
   ├── maps.kart
   ├── sounds.kart
   ├── music.kart
   └── cacert.pem      separate download, for the server browser
   ```

   You can keep these files on the USB drive instead, in a folder named `srb2kart` at the root of the drive. Leave the drive plugged in while you play. If `srb2.srb` is in both places, the game uses the hard drive.

3. Copy `srb2kart_ps3.pkg` to the root of the USB drive, and plug the drive into the PS3.
4. On the XMB, install the package with the Package Manager. With HEN, enable HEN first.
5. Start SRB2Kart.

Keep the file names in lowercase, because the PS3 hard drive is case-sensitive. Don't modify the game data: the game checks it at startup.

Your settings and progress are saved in the same folder as the game data, so they survive a reinstall of the package. Add-ons downloaded from servers go in the `DOWNLOAD` folder inside it.

## If something does not work

| Problem | Solution |
|---|---|
| The game starts but the screen stays black | The game probably did not find `srb2.srb`. Check the folder and the file name. |
| The server browser is empty or shows an error | Check that `cacert.pem` is in the same folder as the game data, and that the PS3's date and time are correct. |
| Nobody can join your game over the internet | Check that your router forwards UDP port 5029 to the PS3. |
| A LAN game does not appear | LAN search does not work on PS3 yet. In the Multiplayer menu, enter the host's address in **Specify IPv4 address**. |

## Controls

These are the defaults. You can change them in the options menu, except the two button combinations, which are fixed and work only for player 1.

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
| D-pad Down, or L3 + R3 | Open chat (online) |
| Start | Menu |
| Select | Pause |
| Select + Triangle | Open the console. Press Triangle there to type a command. |

## Other builds

Use the `docker run` command from [step 1](#steps), and replace `make -j8 pkg` with one of these. The debug and profiling packages have the same title ID as the normal one, so installing one replaces the installed game.

| Command | Result |
|---|---|
| `make -j8 DEBUG=1 pkg` | Debug package in `build_dbg/`. It writes its logs to the game data folder. |
| `make -j8 PROFILE=1 pkg` | Release code with performance measurements, in `build_prof/`. It sends them over UDP to the address in `PS3_UDPLOG_HOST`: set that to your computer's IP address in `src/ps3/ps3_udplog.c`, then run `python tools/ps3/udplog_listen.py`. |
| `make -j8 linkcheck` | Builds the executable if needed, then checks its size limits |
| `make clean` | Deletes all build output |

After you edit a shader in `src/ps3/gl/shaders/`, run `bash tools/ps3/compile_kart_shaders.sh` from the repository root in Git Bash, then build the package again. The script needs the NVIDIA Cg Toolkit 3.1 and Docker.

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
- [IoQuake3-PS3](https://github.com/Mayo1970/IoQuake3-PS3), by the maintainer of this port: the source of the OpenGL layer and other PS3 platform code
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
