# MAME ST-V driver (vendored)

`stv.cpp` is MAME's Sega Titan Video (ST-V) driver, `src/mame/sega/stv.cpp`, copied
byte for byte from the MAME repository:

- Commit: `6743eb674d0754dbbb0726c153d5ef49d84ef67c` (2026-10-01, the latest commit
  touching `stv.cpp` when it was pinned), also in the file `COMMIT`
- URL: https://github.com/mamedev/mame/blob/6743eb674d0754dbbb0726c153d5ef49d84ef67c/src/mame/sega/stv.cpp
- SHA-256 of `stv.cpp`: `88951B8104A1927CA7FA5001EB77708D6844E5A3ED10DCD4ABBAFF2F7908693B`
  (4490 lines, LF line endings)
- Licence: `// license:LGPL-2.1+`; copyright holders David Haywood, Angelo Salese,
  Olivier Galibert, Mariusz Wojcieszek, R. Belmont (from the file's header).
  `LGPL-2.1` is MAME's `docs/legal/LGPL-2.1` at the same commit. See section 5 of
  `THIRD_PARTY_NOTICES.txt`.

The file is input to `tools/stv_db_gen` only: the generator reads its ROM definitions
and `GAME` lines and writes `src/bridge/stv/stv_game_db_generated.cpp`. It is never
compiled into Brimir. `.gitattributes` marks the files here `-text` so git never
converts their line endings.

## Updating

1. Download the new copy (pwsh, from the repository root), with the new commit's SHA:

   ```powershell
   $sha = '<new commit SHA>'
   New-Item -ItemType Directory -Force vendor\mame | Out-Null
   Invoke-WebRequest "https://raw.githubusercontent.com/mamedev/mame/$sha/src/mame/sega/stv.cpp" -OutFile vendor\mame\stv.cpp
   Invoke-WebRequest "https://raw.githubusercontent.com/mamedev/mame/$sha/docs/legal/LGPL-2.1" -OutFile vendor\mame\LGPL-2.1
   [IO.File]::WriteAllText("$PWD\vendor\mame\COMMIT", "$sha`n")
   (Get-FileHash vendor\mame\stv.cpp -Algorithm SHA256).Hash
   ```

   The latest commit touching the driver:
   `gh api "repos/mamedev/mame/commits?path=src/mame/sega/stv.cpp&per_page=1" --jq '.[0].sha'`

2. Update the commit, date, URL and hash in this file and in section 5 of
   `THIRD_PARTY_NOTICES.txt`.
3. Regenerate: `cmake --build build --target stv_db_generate`.
4. If the generator stops with a hard error (a construct it does not know, naming the
   set and the `stv.cpp` line), fix the hand table in `tools/stv_db_gen/stv_db_table.cpp`
   and regenerate. Never edit the generated file by hand.
5. Review the diff of `src/bridge/stv/stv_game_db_generated.cpp`.
6. Re-run the sweep (`tools/stv_sweep.ps1`) over the ST-V sets.
