# Saturn compatibility

**46 of 46 titles (48 discs) in the developer's collection work at the level each row below states.** The collection is
small (46 titles) and was chosen by the developer, not sampled from the whole Saturn library, so this is not a
compatibility percentage for all Saturn games.

Results of an automated sweep on 2026-11-27, after the sync of upstream Ymir `71f2968d` (the final run; the first run
of the same day is in the history note below). Brimir was built from the code of `c101560` (the emulation core at
upstream Ymir `71f2968d` and `02d295a7`; the tree of master `9e8d375` plus the sweep tools), with the core's developer
log on, as in a test build. That log made one game, Albert Odyssey, run so slowly that the driver stopped it as a log
flood (see below), so Albert Odyssey was rerun with the log off, the way release cores are built since `285563c`. Each
disc ran for 10,800 frames (3 minutes of Saturn time) with a scripted controller and a screenshot every 600 frames; the
screenshots were checked by eye. "How far" is how far the script got, not how far the game can be played: nobody played
these games to the end.

## Summary

| Status | Discs |
|---|---|
| Works (reaches gameplay or the attract mode) | 44 |
| Intro only (boots and plays its opening movie or narration; the script did not get further) | 2 |
| Expected screen (disc 2 started on its own shows the screen it is supposed to) | 2 |
| Minor issue (cosmetic, audio or speed) | 0 |
| Major issue (hang, black or garbled screen, wrong behaviour, unplayable speed) | 0 |
| Does not boot | 0 |

In titles: all 46 boot and run; for the two-disc games Grandia and Sakura Wars only disc 1 has to start the game, and
both do.

### History: the first sweep and what changed

The first sweep (earlier on 2026-11-27, with the emulation core at upstream Ymir `783035ee`) found three problems and
44 titles that worked. All three are gone:

- **Shinrei Jusatsushi Taroumaru and Baroque** broke in Brimir's 2026-11-26 sync, which took upstream's change
  `fd3e4398` (VBLANK forced to 1 while the display is off). This existed on master only, between 0.11.0 and 0.11.1;
  no release had it. Taroumaru stayed black and silent from power-on; Baroque
  froze black after its opening movie. Upstream replaced the change the next day with `71f2968d` ("Fixes 100+
  regressions"); Brimir took that, and the post-sync sweep shows both games in gameplay (Taroumaru: title, character
  select, stage 1; Baroque: first dungeon). Upstream Ymir at `783035ee` shows the same black screens, so this was not a
  Brimir-only bug, but Brimir had taken the faulty change.
- **Albert Odyssey** was the only Brimir-only problem, and it was not the emulation: the game sends the VDP1 an
  invalid command thousands of times per frame, and Brimir's build of that time printed a developer log line for each
  one (Ymir's release builds have the log off). The game ran at about 4 frames per second from about frame 2,400 and
  wrote gigabytes of log. Since `285563c` the developer log is off in release builds. The rerun with a log-off build
  runs all 10,800 frames in 40 seconds (3.4 ms per frame; 62 ms per frame with the log on, with identical frames), and
  its screenshots up to frame 4,799 are byte for byte those of the first run.

### Differences between the two sweeps

The post-sync sweep was compared with the first one (same input, frames and `--fixed-rtc`): 38 games identical, 10
different. Two are the games the first VBLANK change broke (on master only, between 0.11.0 and 0.11.1; no release
had it) and one is Albert Odyssey (above). The other differences came with the VBLANK
change and look like run-to-run content changes, not problems; they were only checked by eye:

- **King of Fighters '97:** the same flow, but a different CPU opponent and stage from frame 599 on (probably a timing
  or random-number difference); the fights play fine.
- **Daytona USA Circuit Edition:** screenshots differ from the second one on (the attract or title fade is in another
  phase); the contact sheets look the same.
- Daytona USA Ultimate, Grandia discs 1 and 2, J. League Victory Goal '96 and Magic Knight Rayearth: identical
  screenshots, only the audio peak or the final program counters in the summary differ.

No new failure appeared in any title.

## Titles

Status: **works**, **intro only**, **expected screen**. For two-disc games only disc 1 has to boot the game; disc 2 is
"expected screen" when it shows the screen it is supposed to show when started on its own.

| Title | Status | How far the sweep got | Notes |
|---|---|---|---|
| Albert Odyssey - Legend of Eldean (USA) | works | Title, intro, first town, village scenes with fights (all 10,800 frames) | Rerun with a log-off build: the sweep's own build had the developer log on, and the game then ran at about 4 fps (see the history above). |
| Astal (USA) | works | Title, stage 1 | |
| Baroque (Japan, English patch) | works | Title, menus, new save, name entry, opening movie, first dungeon with HUD (to the end) | Broken in the first sweep, fixed by `71f2968d` (see the history above). |
| Batsugun (Japan) | works | Gameplay, continue screens | |
| Blast Wind (Japan) | works | Gameplay to game over, high scores, back to title | |
| Bomberman Wars (Japan) | works | Quest mode, battle map | |
| Bulk Slash (English v1.001) | works | Stage select, mission briefing, gameplay | |
| Burning Rangers (USA) | works | Story mode, first mission | |
| Daytona USA - Circuit Edition (Japan) | works | Race | The attract fade is in another phase than in the first sweep; not a problem. |
| Daytona USA Ultimate | works | Race | |
| Dead or Alive (Japan) | works | Arcade mode fights | |
| DecAthlete (USA) | works | 100 m dash | |
| Dragon Force (USA) | works | New game, story dialogue | |
| Fighters Megamix (USA) | works | 1P mode fight | |
| Gale Racer (Japan) | works | Save file, name entry, race | |
| Golden Axe - The Duel (USA) | works | Fights | |
| Grandia (English v1.1.1), disc 1 | intro only | Title, new game, opening movie (to the end of the run) | The script did not get past the opening movie; the game boots and plays it. |
| Grandia (English v1.1.1), disc 2 | expected screen | "This is DISC 2. There is no Save Data present for this disc. Please insert DISC 1." | Expected without a save. The screen is silent; the same in Ymir. |
| Guardian Force (Japan) | works | Gameplay, continues | |
| Guardian Heroes (USA) | works | Stage 1 fights | With the default input the first story dialogue never advances (it wants B or C), the same in Ymir; a rerun with `a:10/60,c:10/90,start:20/1800` reached Stage 1. |
| Highway 2000 (USA) | works | Race to time up | |
| J. League Jikkyou Honoo no Striker (Japan) | works | Match | |
| J. League Victory Goal '96 (Japan) | works | Exhibition match | |
| King of Fighters '96, The (Japan) | works | Fights (1 MB RAM cartridge inserted from the game database) | |
| King of Fighters '97, The (Japan) | works | Fights (1 MB RAM cartridge) | A different CPU opponent and stage than in the first sweep; not a problem. |
| Last Bronx (USA) | works | Arcade mode fight | |
| Legend of Oasis, The (USA) | works | New game, opening dialogue | |
| Lunar - Silver Star Story (English v1.5.1a dub) | works | New game, opening movie, first scene | |
| Magic Knight Rayearth (undub) | works | In game, save menu | |
| Mega Man 8 (USA) | works | Intro stage | |
| Panzer Dragoon (USA) | works | Episode 1 | |
| Panzer Dragoon II Zwei (USA) | works | Episode 1 | |
| Radiant Silvergun (Japan) | works | Stage play to game over, back to title | |
| Sakura Wars (English patch), disc 1 | works | Title, intro, Episode 1 opening scene | |
| Sakura Wars (English patch), disc 2 | expected screen | Title, then "Please change discs ... Replace Disc 2 with Disc 1" from frame 2,781 to the end | Expected without a save. The same in Ymir. |
| Saturn Bomberman (Japan) | works | Normal game, stage 1 | |
| Sega Ages - Power Drift (Japan) | works | Race | |
| Sega Rally Championship (USA) | works | Race (Desert) | With the default input the game stays in its attract loop: the Start presses never come at a point the title takes them, the same in Ymir. A rerun with `start:10/120,a:10/90` reached a race. |
| Shining Force III - Scenario 1 (English patch) | works | Opening dialogue | |
| Shinobi Legions (USA) | works | Stage 1 | |
| Shinrei Jusatsushi Taroumaru (Japan) | works | Logo, credits, title, mode menu, character select, stage 1 with gameplay | Did not boot in the first sweep, fixed by `71f2968d` (see the history above). |
| Sonic R (USA) | works | Load data, character and course select, race | |
| Street Fighter Zero 3 (Japan) | works | Fights (4 MB RAM cartridge) | |
| Virtua Fighter 2 (Japan, Rev B) | works | Arcade mode fights | |
| VR Virtua Racing (USA) | works | Arcade race | |
| Wachenroeder (English) | intro only | Title, start, opening narration (still running at the end) | The script did not get past the narration; the game boots and plays it. |
| Winter Heat (Japan) | works | Speed skiing | |
| Yakyuuken Special, The (Japan) | works | Game sequences and movies | |

## ST-V

**Tested (13):** Baku Baku Animal (`bakubaku`), Columns '97 (`colmns97`), Puyo Puyo Sun (`puyosun`), Die Hard Arcade
(`diehard`), Golden Axe: The Duel (`gaxeduel`), Cotton 2 (`cotton2`), Guardian Force (`grdforce`), Radiant Silvergun
(`rsgun`), Shienryu (`shienryu`), Final Fight Revenge (`ffreveng`), Steep Slope Sliders (`sss`), DaeJeon! SanJeon
SuJeon (`sanjeon`) and Decathlete (`decathlt`). Each was run against MAME (Decathlete against libretro-stv) through
boot, attract mode, coins, Start and scripted play; how, and the known differences, are in
`src/bridge/stv/STATUS.md`.

**Tested since 2026-12-12 (10 more, 23 in all):** Dynamite Deka (`dnmtdeka`), Final Fight Revenge 990714 V1.000
(`ffrevng10`), Cotton Boomerang (`cottonbm`), Groove on Fight (`groovef`), Terra Diver (`sokyugrt`), Winter Heat
(`winterht`), Virtua Fighter Kids (`vfkids`), Suiko Enbu (`suikoenb`), Elan Doree (`elandore`) and Zen Nippon
Pro-Wres Featuring Virtua (`znpwfv`): a 9000-frame run with coin, Start and button input, played in RetroArch, and a
boot test each; not compared with MAME frame by frame. Known difference: Groove on Fight, Terra Diver and Suiko Enbu
start with two credits without a coin (MAME: none), see `src/bridge/stv/STATUS.md`. The sweep table below is the
2026-12-11 record: it still shows the ten promoted games with the untested notice.

**Untested:** every other set of MAME's ST-V driver (`vendor/mame/stv.cpp`, MAME commit `6743eb6`) loads with an
on-screen notice (see the README, [ST-V arcade games](README.md#st-v-arcade-games)), except the exceptions list:

| MAME set | Title | Reason |
|---|---|---|
| `sfish2` | Sport Fishing 2 (UET 951106 V1.10e) | needs the ST-V CD drive and its own BIOS, which Brimir does not emulate |
| `sfish2j` | Sport Fishing 2 (J 951201 V1.100) | needs the ST-V CD drive and its own BIOS, which Brimir does not emulate |

**Sweep.** Every zip of the developer's ST-V folder was run for 4800 frames with `tools/stv_sweep.ps1`. The picture
results look at the last 1200 frames only, not at whether the game plays correctly: `moving picture` (more than one
distinct frame over the last 1200), `static picture (from frame K)` (one distinct frame) and `no picture (black from
frame K)` (one distinct frame, and every byte of the last frame below 0x10), K being the frame where the picture last
changed. `freeze (at frame N of M)`: still running at the 10-minute timeout, after N of the M frames (a stuck frame
stops N early; a slow run gets further). `crash (exit <code>)`: the host process failed. `host check failed: <text>;
<picture>`: the run completed but the test host found a libretro contract problem; not a crash. A refused zip shows the
core's message.

Sweep of 2026-12-11: Brimir eb5a864, MAME stv.cpp at 6743eb6 (master, 2026-10-01); 101 zips, 4800 frames, coin and
Start at 1800/1920 and 3000/3120, software renderer.

| MAME set | Title | Result | Notice |
|---|---|---|---|
| `astrass` | Astra SuperStars (J 980514 V1.002) | no picture (black from frame 1171) | Untested ST-V game: Astra SuperStars (J 980514 V1.002). It may not run correctly. |
| `bakubaku` | Baku Baku Animal | moving picture |  |
| `batmanfr` | Batman Forever (JUE 960507 V1.000) | moving picture | Untested ST-V game: Batman Forever (JUE 960507 V1.000). It may not run correctly. Needs Batman Forever's extra sound board (no music or effects), which Brimir does not emulate. |
| `choroqhr` | Choro Q Hyper Racing 5 (J 981230 V1.000) | moving picture | Untested ST-V game: Choro Q Hyper Racing 5 (J 981230 V1.000). It may not run correctly. MAME also lists it as not working. |
| `colmns97` | Columns '97 | moving picture |  |
| `cotton2` | Cotton 2 | moving picture |  |
| `cottonbm` | Cotton Boomerang (JUET 980709 V1.000) | moving picture | Untested ST-V game: Cotton Boomerang (JUET 980709 V1.000). It may not run correctly. |
| `critcrsh` | Critter Crusher (EA 951204 V1.000) | moving picture | Untested ST-V game: Critter Crusher (EA 951204 V1.000). It may not run correctly. Needs its special controls, which Brimir does not emulate. |
| `danchih` | Danchi de Hanafuda (J 990607 V1.400) | moving picture | Untested ST-V game: Danchi de Hanafuda (J 990607 V1.400). It may not run correctly. Needs a mahjong control panel, which Brimir does not emulate. |
| `danchiq` | Danchi de Quiz: Okusan Yontaku Desuyo! (J 001128 V1.200) | moving picture | Untested ST-V game: Danchi de Quiz: Okusan Yontaku Desuyo! (J 001128 V1.200). It may not run correctly. |
| `decathlt` | Decathlete | moving picture |  |
| `decathlto` | DecAthlete (JUET 960424 V1.000) | moving picture | Untested ST-V game: DecAthlete (JUET 960424 V1.000). It may not run correctly. MAME also lists it as not working. |
| `dfeverg` | Dancing Fever Gold (J 000821 V2.001) | static picture (from frame 3123) | Untested ST-V game: Dancing Fever Gold (J 000821 V2.001). It may not run correctly. MAME also lists it as not working. |
| `diehard` | Die Hard Arcade | moving picture |  |
| `dnmtdeka` | Dynamite Deka (J 960515 V1.000) | moving picture | Untested ST-V game: Dynamite Deka (J 960515 V1.000). It may not run correctly. |
| `ejihon` | Ejihon Tantei Jimusho (J 950613 V1.000) | moving picture | Untested ST-V game: Ejihon Tantei Jimusho (J 950613 V1.000). It may not run correctly. |
| `elandore` | Touryuu Densetsu Elan-Doree / Elan Doree - Legend of Dragoon (JUET 980922 V1.006) | moving picture | Untested ST-V game: Touryuu Densetsu Elan-Doree / Elan Doree - Legend of Dragoon (JUET 980922 V1.006). It may not run correctly. |
| `fanzonem` | Fantasy Zone (medal game, REV.A) (J 990202 V1.000) | moving picture | Untested ST-V game: Fantasy Zone (medal game, REV.A) (J 990202 V1.000). It may not run correctly. MAME also lists it as not working. Needs its special controls, which Brimir does not emulate. |
| `ffreveng` | Final Fight Revenge | moving picture |  |
| `ffrevng10` | Final Fight Revenge / Final Revenge (JUET 990714 V1.000) | moving picture | Untested ST-V game: Final Fight Revenge / Final Revenge (JUET 990714 V1.000). It may not run correctly. |
| `fhboxers` | Funky Head Boxers (JUETBKAL 951218 V1.000) | moving picture | Untested ST-V game: Funky Head Boxers (JUETBKAL 951218 V1.000). It may not run correctly. |
| `findlove` | Zenkoku Seifuku Bishoujo Grand Prix Find Love (J 971212 V1.000) | moving picture | Untested ST-V game: Zenkoku Seifuku Bishoujo Grand Prix Find Love (J 971212 V1.000). It may not run correctly. |
| `finlarch` | Final Arch (J 950714 V1.001) | static picture (from frame 1666) | Untested ST-V game: Final Arch (J 950714 V1.001). It may not run correctly. MAME also lists it as not working. |
| `gaxeduel` | Golden Axe: The Duel | moving picture |  |
| `grdforce` | Guardian Force | moving picture |  |
| `groovef` | Groove on Fight - Gouketsuji Ichizoku 3 (J 970416 V1.001) | moving picture | Untested ST-V game: Groove on Fight - Gouketsuji Ichizoku 3 (J 970416 V1.001). It may not run correctly. |
| `hanagumi` | Sakura Taisen - Hanagumi Taisen Columns (J 971007 V1.010) | moving picture | Untested ST-V game: Sakura Taisen - Hanagumi Taisen Columns (J 971007 V1.010). It may not run correctly. |
| `introdon` | Karaoke Quiz Intro Don Don! (J 960213 V1.000) | no picture (black from frame 1461) | Untested ST-V game: Karaoke Quiz Intro Don Don! (J 960213 V1.000). It may not run correctly. |
| `kiwames` | Pro Mahjong Kiwame S (J 951020 V1.208) | moving picture | Untested ST-V game: Pro Mahjong Kiwame S (J 951020 V1.208). It may not run correctly. Needs a mahjong control panel, which Brimir does not emulate. |
| `magzun` | Magical Zunou Power (J 961031 V1.000) | no picture (black from frame 1127) | Untested ST-V game: Magical Zunou Power (J 961031 V1.000). It may not run correctly. MAME also lists it as not working. Needs a microphone, which Brimir does not emulate. |
| `maruchan` | Maru-Chan de Goo! (J 971216 V1.000) | moving picture | Untested ST-V game: Maru-Chan de Goo! (J 971216 V1.000). It may not run correctly. |
| `mausuke` | Mausuke no Ojama the World (J 960314 V1.000) | moving picture | Untested ST-V game: Mausuke no Ojama the World (J 960314 V1.000). It may not run correctly. |
| `micrombc` | Microman Battle Charge (J 990326 V1.000) | static picture (from frame 1179) | Untested ST-V game: Microman Battle Charge (J 990326 V1.000). It may not run correctly. Needs a medal hopper and its controls, which Brimir does not emulate. |
| `myfairld` | Virtual Mahjong 2 - My Fair Lady (J 980608 V1.000) | moving picture | Untested ST-V game: Virtual Mahjong 2 - My Fair Lady (J 980608 V1.000). It may not run correctly. MAME also lists it as not working. Needs a mahjong control panel, which Brimir does not emulate. |
| `nameclub` | Name Club (J 960315 V1.000) | moving picture | Untested ST-V game: Name Club (J 960315 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer and the 317-0229 protection chip, which Brimir does not emulate. |
| `nclubdis.zip` |  | refused: ST-V set nclubdis is incomplete: missing nclubdis.nv |  |
| `nclubv2` | Name Club Ver.2 (J 960315 V1.000) | moving picture | Untested ST-V game: Name Club Ver.2 (J 960315 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer and the 317-0229 protection chip, which Brimir does not emulate. |
| `nclubv3` | Name Club Ver.3 (J 970723 V1.000) | moving picture | Untested ST-V game: Name Club Ver.3 (J 970723 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `othellos` | Othello Shiyouyo (J 980423 V1.002) | moving picture | Untested ST-V game: Othello Shiyouyo (J 980423 V1.002). It may not run correctly. |
| `patocar` | Hashire Patrol Car (J 990326 V1.000) | static picture (from frame 1171) | Untested ST-V game: Hashire Patrol Car (J 990326 V1.000). It may not run correctly. Needs a medal hopper and its controls, which Brimir does not emulate. |
| `pblbeach` | Pebble Beach - The Great Shot (JUE 950913 V0.990) | moving picture | Untested ST-V game: Pebble Beach - The Great Shot (JUE 950913 V0.990). It may not run correctly. |
| `pckobe99` | Print Club 2 Kobe Luminaire '99 (Print Club Custom 3) (J 991203 V1.000) | static picture (from frame 3127) | Untested ST-V game: Print Club 2 Kobe Luminaire '99 (Print Club Custom 3) (J 991203 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclb2elk` | Print Club 2 Earth Limited Kobe (Print Club Custom) (J 970808 V1.000) | static picture (from frame 3127) | Untested ST-V game: Print Club 2 Earth Limited Kobe (Print Club Custom) (J 970808 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclove` | Print Club LoveLove (J 970421 V1.000) | no picture (black from frame 1149) | Untested ST-V game: Print Club LoveLove (J 970421 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer and the 317-0231 protection chip, which Brimir does not emulate. |
| `pclove2` | Print Club LoveLove Ver 2 (J 970825 V1.000) | no picture (black from frame 1149) | Untested ST-V game: Print Club LoveLove Ver 2 (J 970825 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer and the 317-0231 protection chip, which Brimir does not emulate. |
| `pclub2` | Print Club 2 Standard Ver1 (U 970921 V1.000) | static picture (from frame 539) | Untested ST-V game: Print Club 2 Standard Ver1 (U 970921 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclub26w` | Print Club 2 Vol. 6 Winter (J 961210 V1.000) | static picture (from frame 1210) | Untested ST-V game: Print Club 2 Vol. 6 Winter (J 961210 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclub26wa` | Print Club 2 Vol. 6 Winter (J 970121 V1.200) | no picture (black from frame 1195) | Untested ST-V game: Print Club 2 Vol. 6 Winter (J 970121 V1.200). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclub27s` | Print Club 2 Vol. 7 Spring (J 970313 V1.100) | no picture (black from frame 1195) | Untested ST-V game: Print Club 2 Vol. 7 Spring (J 970313 V1.100). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclub2fc` | Print Club 2 Felix The Cat (Rev. A) (J 970415 V1.100) | no picture (black from frame 1195) | Untested ST-V game: Print Club 2 Felix The Cat (Rev. A) (J 970415 V1.100). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclub2kc` | Print Club Kome Kome Club (J 970203 V1.000) | no picture (black from frame 1193) | Untested ST-V game: Print Club Kome Kome Club (J 970203 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclub2pe` | Print Club 2 Pepsiman (J 970618 V1.100) | no picture (black from frame 1195) | Untested ST-V game: Print Club 2 Pepsiman (J 970618 V1.100). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclub2pf` | Print Club 2 Puffy (J V1.100) | static picture (from frame 1209) | Untested ST-V game: Print Club 2 Puffy (J V1.100). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclub2v3` | Print Club 2 Vol. 3 (U 990310 V1.000) | static picture (from frame 603) | Untested ST-V game: Print Club 2 Vol. 3 (U 990310 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclub2wb` | Print Club 2 Warner Bros (J 970228 V1.000) | no picture (black from frame 1195) | Untested ST-V game: Print Club 2 Warner Bros (J 970228 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclubol` | Print Club Olive (J 980717 V1.000) | static picture (from frame 3128) | Untested ST-V game: Print Club Olive (J 980717 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclubor` | Print Club Goukakenran (J 991104 V1.000) | moving picture | Untested ST-V game: Print Club Goukakenran (J 991104 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclubpok` | Print Club Pokemon B (U 991126 V1.000) | static picture (from frame 539) | Untested ST-V game: Print Club Pokemon B (U 991126 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclubyo2` | Print Club Yoshimoto V2 (J 970422 V1.100) | no picture (black from frame 1195) | Untested ST-V game: Print Club Yoshimoto V2 (J 970422 V1.100). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `pclubys.zip` |  | refused: pclubys.zip is not a known ST-V game (MAME set) |  |
| `pclubysa.zip` |  | refused: pclubysa.zip is not a known ST-V game (MAME set) |  |
| `pcpooh2` | Print Club Winnie-the-Pooh Vol. 2 (J 971218 V1.000) | no picture (black from frame 1149) | Untested ST-V game: Print Club Winnie-the-Pooh Vol. 2 (J 971218 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer and the 317-0230 protection chip, which Brimir does not emulate. |
| `pcpooh3` | Print Club Winnie-the-Pooh Vol. 3 (J 980406 V1.000) | no picture (black from frame 1149) | Untested ST-V game: Print Club Winnie-the-Pooh Vol. 3 (J 980406 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer and the 317-0230 protection chip, which Brimir does not emulate. |
| `prc28su` | Print Club 2 Vol. 8 '97 Summer (J 970616 V1.100) | no picture (black from frame 1194) | Untested ST-V game: Print Club 2 Vol. 8 '97 Summer (J 970616 V1.100). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `prc297wi` | Print Club 2 '97 Winter Ver (J 971017 V1.100, set 1) | no picture (black from frame 1200) | Untested ST-V game: Print Club 2 '97 Winter Ver (J 971017 V1.100, set 1). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `prc297wia` | Print Club 2 '97 Winter Ver (J 971017 V1.100, set 2) | no picture (black from frame 1200) | Untested ST-V game: Print Club 2 '97 Winter Ver (J 971017 V1.100, set 2). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `prc298au` | Print Club 2 '98 Autumn Ver (J 980827 V1.000) | static picture (from frame 3128) | Untested ST-V game: Print Club 2 '98 Autumn Ver (J 980827 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `prc298sp` | Print Club 2 '98 Spring Ver (J 971017 V1.100) | no picture (black from frame 1200) | Untested ST-V game: Print Club 2 '98 Spring Ver (J 971017 V1.100). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `prc298su` | Print Club 2 '98 Summer Ver (J 980603 V1.100) | moving picture | Untested ST-V game: Print Club 2 '98 Summer Ver (J 980603 V1.100). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `prc29au` | Print Club 2 Vol. 9 Autumn (J V1.100) | no picture (black from frame 1194) | Untested ST-V game: Print Club 2 Vol. 9 Autumn (J V1.100). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `prc2ksu` | Print Club 2 2000 Summer (J 000509 V1.000) | moving picture | Untested ST-V game: Print Club 2 2000 Summer (J 000509 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `prikura` | Princess Clara Daisakusen (J 960910 V1.000) | moving picture | Untested ST-V game: Princess Clara Daisakusen (J 960910 V1.000). It may not run correctly. |
| `puyosun` | Puyo Puyo Sun | moving picture |  |
| `rsgun` | Radiant Silvergun | moving picture |  |
| `sackids` | Soreyuke Anpanman Crayon Kids (J 001026 V1.000) | static picture (from frame 215) | Untested ST-V game: Soreyuke Anpanman Crayon Kids (J 001026 V1.000). It may not run correctly. MAME also lists it as not working. |
| `sandr` | Puzzle & Action: Sand-R (J 951114 V1.000) | moving picture | Untested ST-V game: Puzzle & Action: Sand-R (J 951114 V1.000). It may not run correctly. |
| `sanjeon` | DaeJeon! SanJeon SuJeon | moving picture |  |
| `sasissu` | Taisen Tanto-R Sashissu!! (J 980216 V1.000) | moving picture | Untested ST-V game: Taisen Tanto-R Sashissu!! (J 980216 V1.000). It may not run correctly. |
| `seabass` | Sea Bass Fishing (JUET 971110 V0.001) | moving picture | Untested ST-V game: Sea Bass Fishing (JUET 971110 V0.001). It may not run correctly. |
| `shanhigw` | Shanghai - The Great Wall / Shanghai Triple Threat (JUE 950623 V1.005) | moving picture | Untested ST-V game: Shanghai - The Great Wall / Shanghai Triple Threat (JUE 950623 V1.005). It may not run correctly. |
| `shienryu` | Shienryu | moving picture |  |
| `skychal` | Sky Challenger (J 000406 V1.000) | static picture (from frame 3137) | Untested ST-V game: Sky Challenger (J 000406 V1.000). It may not run correctly. Needs a medal hopper and its controls, which Brimir does not emulate. |
| `smleague` | Super Major League (U 960108 V1.000) | static picture (from frame 1667) | Untested ST-V game: Super Major League (U 960108 V1.000). It may not run correctly. MAME also lists it as not working. |
| `sokyugrt` | Soukyugurentai / Terra Diver (JUET 960821 V1.000) | moving picture | Untested ST-V game: Soukyugurentai / Terra Diver (JUET 960821 V1.000). It may not run correctly. |
| `sss` | Steep Slope Sliders | moving picture |  |
| `stress` | Stress Busters (J 981020 V1.000) | moving picture | Untested ST-V game: Stress Busters (J 981020 V1.000). It may not run correctly. MAME also lists it as not working. Needs the Print Club camera and printer, which Brimir does not emulate. |
| `suikoenb` | Suiko Enbu / Outlaws of the Lost Dynasty (JUETL 950314 V2.001) | moving picture | Untested ST-V game: Suiko Enbu / Outlaws of the Lost Dynasty (JUETL 950314 V2.001). It may not run correctly. |
| `supgoal` | Nerae! Super Goal (J 981218 V1.000) | moving picture | Untested ST-V game: Nerae! Super Goal (J 981218 V1.000). It may not run correctly. Needs a medal hopper and its controls, which Brimir does not emulate. |
| `tatacot` | Tatacot (JA 951128 V1.000) | moving picture | Untested ST-V game: Tatacot (JA 951128 V1.000). It may not run correctly. Needs its special controls, which Brimir does not emulate. |
| `techbowl` | Technical Bowling (J 971212 V1.000) | static picture (from frame 1183) | Untested ST-V game: Technical Bowling (J 971212 V1.000). It may not run correctly. Needs a medal hopper and its controls, which Brimir does not emulate. |
| `thunt` | Puzzle & Action: Treasure Hunt (JUET 970901 V2.00E) | moving picture | Untested ST-V game: Puzzle & Action: Treasure Hunt (JUET 970901 V2.00E). It may not run correctly. |
| `thuntk` | Puzzle & Action: BoMulEul Chajara (JUET 970125 V2.00K) | moving picture | Untested ST-V game: Puzzle & Action: BoMulEul Chajara (JUET 970125 V2.00K). It may not run correctly. |
| `twcup98` | Tecmo World Cup '98 (JUET 980410 V1.000) | moving picture | Untested ST-V game: Tecmo World Cup '98 (JUET 980410 V1.000). It may not run correctly. MAME also lists it as not working. |
| `twsoc98` | Tecmo World Soccer '98 (JUET 980410 V1.000) | moving picture | Untested ST-V game: Tecmo World Soccer '98 (JUET 980410 V1.000). It may not run correctly. MAME also lists it as not working. |
| `vfkids` | Virtua Fighter Kids (JUET 960319 V0.000) | moving picture | Untested ST-V game: Virtua Fighter Kids (JUET 960319 V0.000). It may not run correctly. |
| `vfremix` | Virtua Fighter Remix (JUETBKAL 950428 V1.000) | moving picture | Untested ST-V game: Virtua Fighter Remix (JUETBKAL 950428 V1.000). It may not run correctly. MAME also lists it as not working. |
| `vmahjong` | Virtual Mahjong (J 961214 V1.000) | moving picture | Untested ST-V game: Virtual Mahjong (J 961214 V1.000). It may not run correctly. Needs a mahjong control panel, which Brimir does not emulate. |
| `winterht` | Winter Heat (JUET 971012 V1.000) | moving picture | Untested ST-V game: Winter Heat (JUET 971012 V1.000). It may not run correctly. |
| `yattrmnp` | Yatterman Plus (J 981006 V1.000) | static picture (from frame 1173) | Untested ST-V game: Yatterman Plus (J 981006 V1.000). It may not run correctly. MAME also lists it as not working. |
| `znpwfv` | Zen Nippon Pro-Wres Featuring Virtua (J 971123 V1.000) | moving picture | Untested ST-V game: Zen Nippon Pro-Wres Featuring Virtua (J 971123 V1.000). It may not run correctly. |
| `znpwfvt` | All Japan Pro-Wrestling Featuring Virtua (T 971123 V1.000) | moving picture | Untested ST-V game: All Japan Pro-Wrestling Featuring Virtua (T 971123 V1.000). It may not run correctly. |

In the developer's folder, `nclubdis` is incomplete (the local dump lacks `nclubdis.nv`, which the pinned `stv.cpp`
lists), `pclubys.zip` and `pclubysa.zip` hold files that are in no set of the pinned `stv.cpp`, and `sandor.zip` loads
as `sandr` (`sandor.zip` holds `sandr`'s files). The folder has no Sport Fishing 2 zip. No set froze or crashed, so the
exceptions list holds Sport Fishing 2 only (above).

## Comparison with upstream Ymir

For the first sweep, each title that did not simply work was also run in upstream Ymir at `783035ee` (the same core
version) and at upstream's then-current `1526ade4`, with the same BIOS, settings, input and frame count, using a small
headless Ymir runner. The other 43 titles ran there too. Their timelines matched Brimir's: the same screens at the same
points, and nearly the same runs of identical frames. Brimir and Ymir show the same screens; in 33 of the 48 discs
some screenshots differ by about one frame of animation (the runs of identical frames start one frame apart), the
cause was not investigated, and the audio levels the two tools report differ slightly. This page does not count those
differences as compatibility problems. Plain Ymir `783035ee` also crashes at a leftover debug break in two games
(Baroque and J. League Victory Goal '96); upstream removed it in `02d295a7` and Brimir never had it. The post-sync
sweep was not repeated in Ymir.

## How to reproduce

Use a build with the tests off, so the core's developer log is off (configure once, from a shell with the MSVC
environment loaded for Ninja on Windows):

```powershell
cmake -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --target brimir_bench
```

Then run the sweep with that bench and a new output folder, so the records in `docs\superpowers\records` are not
overwritten:

```powershell
$bench = 'build-release\bin\brimir_bench.exe'
pwsh tools\compat_sweep.ps1 -Bench $bench -OutDir C:\Temp\sweep-new     # all top-level *.chd in F:\OneDrive\Roms\saturn
pwsh -Command "& tools\compat_sweep.ps1 -Bench $bench -OutDir C:\Temp\sweep-rally -Only 'Sega Rally*' -InputScript 'start:10/120,a:10/90'"
pwsh -Command "& tools\compat_sweep.ps1 -Bench $bench -OutDir C:\Temp\sweep-gh -Only 'Guardian Heroes*' -InputScript 'a:10/60,c:10/90,start:20/1800'"
```

The last two are the reruns whose inputs got Sega Rally into a race and Guardian Heroes to Stage 1 (the same
`a:10/60,c:10/90,start:20/1800` also ran Lunar and Legend of Oasis). An existing build directory keeps the developer log
setting it was first configured with; use a fresh directory or pass `-DBrimir_ENABLE_DEVLOG=OFF`.

Defaults: 10,800 frames, input `start:120/600,a:30/900`, screenshot every 600 frames, `--fixed-rtc`, BIOS Auto,
cartridge from the game database, software renderer, default core settings. See `tools/README.md` (`compat_sweep.ps1`).
The screenshots and contact sheets are not in the repository.

The ST-V sweep uses `brimir_vkhost` from the same build directory:

```powershell
cmake --build build-release --target brimir_vkhost
pwsh tools\stv_sweep.ps1 -OutDir C:\Temp\stv-sweep-new     # every *.zip in 'F:\OneDrive\Roms\saturn\stv roms'
pwsh tools\stv_sweep.ps1 -Only 'astrass,pclub*' -OutDir C:\Temp\stv-sweep-new   # rerun some zips into the same folder
```

Defaults: `-RomDir 'F:\OneDrive\Roms\saturn\stv roms'`, `-BiosDir F:\OneDrive\Roms\BIOS`, `-VkHost
build-release\bin\brimir_vkhost.exe`, 4800 frames, coin and Start at frames 1800/1920 and 3000/3120, 10-minute timeout,
software renderer, default core settings. The table is `stv_sweep.md` in the output folder; the frames and logs are not
in the repository. See `tools/README.md` (`stv_sweep.ps1`).
