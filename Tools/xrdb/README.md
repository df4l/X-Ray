# xrdb

Lists, extracts, creates and modifies the archives of S.T.A.L.K.E.R.: Shadow of Chernobyl
(`gamedata.db0`…`gamedata.dbd`, `.xdb` mods), both editions: worldwide (1.0004+, Steam, GOG)
and Russian. One C++17 file, no dependencies, builds on Linux and Windows.

```sh
Tools/xrdb/build.sh                       # -> Output/Tools/xrdb (+ xrdb.exe with MinGW-w64)
```

## Usage

```sh
G=~/.local/share/Steam/steamapps/common/"STALKER Shadow of Chernobyl"

xrdb info    "$G"/gamedata.db*                     # edition key, file count
xrdb list    "$G"/gamedata.db0 -f 'config/*'       # files (sizes, CRC, name)
xrdb verify  "$G"/gamedata.db*                     # every file against its CRC
xrdb extract "$G"/gamedata.db* -o unpacked         # everything, later archives win like in the game
xrdb extract "$G"/gamedata.db* -o out -f '*.script' -f 'config/weapons/*'

xrdb pack    mymod/ -o "$G"/gamedata.dbe           # new archive; mymod/ is laid out like gamedata/
xrdb add     my.db  config/ scripts/               # add or replace (folders: their contents)
xrdb add     my.db  new_system.ltx --as config/system.ltx
xrdb add     my.db  *.script --prefix scripts
xrdb remove  my.db  'scripts/test_*'
```

- The game loads every `gamedata.db*` in name order and a later archive replaces files of an
  earlier one: a mod is just one more archive, e.g. `gamedata.dbe`, without touching the originals.
- `--key ww|ru|none` sets how the file table is scrambled. `pack` uses `ww` (what Steam/GOG
  executables expect); `add`/`remove` keep the archive's own key. The patched engine in this
  repository reads all three.
- Data is stored uncompressed (the original archives are too) and identical files share their
  data. Files copied from an existing archive are copied as they are.
- An archive is written to a temporary file, read back, then renamed over the old one.
- Names in an archive that would escape the output folder (`..`, drive letters) are refused.

## Format

```
chunk 0   u32 0, u32 size, the files' data
chunk 1   u32 1|0x80000000, u32 size, file table: LzHuf, then scrambled with the edition's key
table     per entry: u16 n, u32 size_real, u32 size_compressed, u32 crc32, name (n-16 bytes), u32 offset
          folders: their own entries, name ending in '\', sizes 0
          size_real != size_compressed: LZO1X-compressed data
key       trivial_encryptor (xrEngine/trivial_encryptor.h):
          worldwide 6011979/1024/24031979, Russian 20091958/2048/20031955
```

Checked against the Steam 1.0006 archives: all 29,330 files pass their CRC, re-encoding the
14 original file tables gives byte-identical results, and `extract` + `pack` of gamedata.db4
gives back the same files and table.
