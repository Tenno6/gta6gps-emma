# Emma: spoken GPS directions for GTA VI (PS5)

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
- Two data files in `/data/gta6gps/emma/`: `emma.pack` (Emma's voice lines, 857 MB) and `navgraph.bin` (road map, 3.5 MB). **Emma does not start without them, and they are not part of the pre-release yet.**
- The game's GPS voice turned on.

## How to use it
1. Close GTA VI. Load ps5debug-NG, then `gta6gps-emma.elf`. "Emma is on" appears.
2. Start the game, load into the world and wait about 20 seconds.
3. Set a waypoint and drive. Emma takes over when the game starts its first spoken direction ("Emma is ready").
4. Load the ELF again to turn her off. She puts everything in the game back the way it was.

With no waypoint set, the game keeps its own GPS voice.

## Known limits
- Only waypoints you set yourself. No mission routes, nothing on foot.
- Emma can only start when the game itself starts a direction. If the game takes its voice back in the middle of a drive, she is silent until the next one.
- On very short blocks a turn can go by without a call.
- Not tested yet: other firmwares, rest mode, closing and reopening the game while she runs.

## Problems
Logs are in `/data/gta6gps/emma/logs/`, one folder per start. They hold in-game positions and calls only. Please attach the newest folder and name your firmware when you open an issue.

## How it works
| Folder | What |
|---|---|
| `src/` | The payload: ps5debug client, reads the player, waypoint and GPS line, holds one GPS voice line and plays clips through it, restores the game |
| `navcore/` | The directions: matches the game's line to the road map, finds the turns, decides what to say and when |
| `cave/` | The small piece of code that runs inside the game (assembly and binary) |

Every write to the game goes through one function that only allows our own memory, one voice function pointer and one small control block. Anything unexpected makes Emma stop and restore the game.

`make linux` builds the same program for a PC. `./build.sh` builds the payload with [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk). Both need `navgraph.bin` and `rows7d.bin`, a small table that identifies the game's GPS lines. It comes from game data, so it is not in this repository. Comments in the code that mention a SPEC or a probe refer to unpublished design notes.

## Credits
- Voice made with [Kokoro-82M](https://huggingface.co/hexgrad/Kokoro-82M), voice `bf_emma` (Apache License 2.0). No game audio is included.
- [ps5debug-NG](https://github.com/Pharaoh2k/ps5debug-NG) and [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk).

Not affiliated with or endorsed by Rockstar Games or Take-Two Interactive.
