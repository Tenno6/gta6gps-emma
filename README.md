# Emma: spoken GPS directions for GTA VI (PS5)

https://github.com/user-attachments/assets/0f3ee0e7-e458-4449-ab89-6e3a0781738e

**Trailer (41 seconds, turn the sound on).** Full quality downloads: [1080p](https://github.com/Tenno6/gta6gps-emma/releases/download/v0.1.0-pre2/emma-trailer-1080p.mp4) or [1440p](https://github.com/Tenno6/gta6gps-emma/releases/download/v0.1.0-pre2/emma-trailer-1440p.mp4). Real drives on a PS5. Emma's lines are her original recordings mixed back in, and the closing line comes from another drive. Music and effects were made for the trailer.

Emma is a payload for jailbroken PS5 consoles. She follows the GPS line the game draws and speaks real directions through the game's own GPS voice, on the TV:

> "In 400 feet, turn right onto Huevo St."
> "Turn right onto Grape St. Then turn left."
> "Take the next exit on the right."

Street names, highway exits, U-turns, "your destination is on the right", all in feet and miles. Everything runs on the console; no PC is needed.

**Early test version.** It writes into the running game and could crash it. Save first.

## What you need
- A jailbroken PS5 that can load ELF payloads. Tested on firmware 13.60 only.
- GTA VI `PPSA38500` version `01.002.001`. Any other version is refused.
- [ps5debug-NG](https://github.com/Pharaoh2k/ps5debug-NG) running on port 744.
- Emma's voice lines: put `emma.pack` (857 MB, attached to the release) into `/data/gta6gps/emma/`.
- **The game's own GPS voice turned on in the game's settings.** Emma speaks through it: with it off, she stays silent.

## How to use it
1. Close GTA VI. Load ps5debug-NG, then the Emma ELF from the release.
2. Start the game. The first time, Emma builds her road map from your own copy of the game ("Emma: map data built"). "Emma is on" appears when she has her map.
3. Load into the world and make sure the game's GPS voice is turned on in its settings.
4. Wait about 20 seconds, then set a waypoint and drive. Emma takes over when the game starts its first spoken direction ("Emma is ready").
5. Load the ELF again to turn her off. She puts everything in the game back the way it was.

With no waypoint set, the game keeps its own GPS voice.

## Known issues
**This is a test version with known bugs. They are being worked on**, and coming versions will fix them.

- **Emma can quit in the middle of a drive.** If the game does something to her voice line that she does not recognize, she puts the game's own GPS voice back and stops ("Emma stopped: ..."). Load the ELF again to bring her back; the game does not need a restart. A version that restarts by itself is being tested.
- **Wrong "turn left" or "turn right" calls on divided roads.** A U-turn from one side to the other can be called as a turn, sometimes twice, and a bend in the road can be called as a turn. Trust the line on the map if the two disagree.
- **Silence after a crash or slow motion.** The game can take its voice back in the middle of a drive. Emma can only start again when the game itself starts a direction.
- **Waypoints on map icons (a shop, for example)** are new in this version and not yet tried on a real console.
- **Long curved ramps, sweeping curves and tunnels** work much better than before, but Emma can still lose the route on a few roads. The game's own voice speaks instead.
- **Mission routes** are not supported yet, but they will come.
- **Loud radio:** Emma is hard to hear over it. Lowering the radio while she speaks is planned.
- **On foot:** no directions yet. Planned for later.
- On very short blocks a turn can go by without a call.

Turn Emma off before you put the console in rest mode: that has not been tested. Other firmwares have not been tested either.

## Problems
Logs are in `/data/gta6gps/emma/logs/`, one folder per start. They hold in-game positions and calls only. Please attach the newest folder and name your firmware when you open an issue.

## How it works
| Folder | What |
|---|---|
| `src/` | The payload: ps5debug client, reads the player, waypoint and GPS line, holds one GPS voice line and plays clips through it, restores the game. `mapgen.c` builds the road map from the game's files (read-only) |
| `navcore/` | The directions: matches the game's line to the road map, finds the turns, decides what to say and when |
| `cave/` | The small piece of code that runs inside the game (assembly and binary) |

Every write to the game goes through one function that only allows our own memory, one voice function pointer and one small control block. Anything unexpected makes Emma stop and restore the game.

`make linux` builds the same program for a PC. `./build.sh` builds the payload with [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk). Both need `rows7d.bin`, a small table that identifies the game's GPS lines. It comes from game data, so it is not in this repository. Comments in the code that mention a SPEC or a probe refer to unpublished design notes.

## Credits
Emma builds on other people's work. Thank you.

**Used to build and run her**
- [ps5debug-NG](https://github.com/Pharaoh2k/ps5debug-NG) by Pharaoh2k (GPL-3.0): the debug server Emma talks to. It builds on ps5debug by Ctn and SiSTRo and on ps4debug by jogolden, who created the protocol.
- [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) by John Törnblom and contributors (GPL-3.0): builds the payload.

**Emma's voice**
- [Kokoro-82M](https://huggingface.co/hexgrad/Kokoro-82M) by hexgrad, voice `bf_emma` (Apache-2.0).
- [kokoro-onnx](https://github.com/thewh1teagle/kokoro-onnx) by thewh1teagle (MIT): runs the voice model.

**Research**
- [SixNG](https://github.com/holdmysocks/SixNG) by holdmysocks (GPL-3.0-only): showed how the game stores its road network and street names. `src/mapgen.c` is based on its code.
- [LeonidasMap](https://github.com/Cowboy9793/LeonidasMap) by Cowboy9793: its settings file showed where the game keeps the waypoint. None of its code is used.
- [fbritoferreira/gta6](https://github.com/fbritoferreira/gta6): its community road map was used in early route tests. None of its data is included.

Written with the help of [Claude Code](https://claude.com/claude-code).

## License
Copyright (C) 2026 Tenno6. Free software under the [GNU General Public License](LICENSE), version 3. Most files may also be used under any later version; `src/mapgen.c` is version 3 only because it is based on SixNG, so the finished payload is too. You may use, change and share it; if you share a changed version, you must share its source under the same license. It comes with no warranty.

No game audio is included. Grand Theft Auto and all game names belong to their owners. Not affiliated with or endorsed by Rockstar Games or Take-Two Interactive.
