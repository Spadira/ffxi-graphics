# Bump maps

## What was wrong

FFXI stores 8-bit height maps in its DAT files (section type `0x5D`) and turns them into normal maps when it loads.

- **The axes are swapped.** Light from the left makes the bumps look lit from another side. The drawn relief agrees
  with the real surface at 0.02; with the axes put right and no compression it is 1.00.
- **They are compressed**, which costs about half of one of the two directions.
- **Heights were made from brightness**: 178 + 0.28 x brightness. So a painted crest, a carpet pattern or a sign is
  embossed as if it were carved, and dark specks become pits.
- **Only the sun lights them.** In shade and lamp light they vanish.
- About half the zone textures have a height map; gear, characters and monsters have none.

## What is done now

`[Bump] Relief = 1` makes `d3d9bias/relief.inc` recognise the game's normal map by its content, take the heights
behind it, and light them from the right side, in shade and under lamps too.

The heights come from **material lists** written by hand. For each picture somebody looked at it and wrote down what
each part is. Nothing is guessed from brightness.

```
34_doors: carved; none 2 0 5.5 1.6; wood 2.4 4 7.7 6
```

The door is carved, except for a flat area and a wooden one. The four numbers are left, top, right and bottom, in
sixteenths of the picture; later areas cover earlier ones.

| Material | For | Material | For |
|---|---|---|---|
| `none` | paint, signs, crests, flags, rugs, glass, water, light, skin, faces, hair | `block` | bricks and tiles |
| `cloth` | cloth, fur, feathers (very faint) | `mortar` | stone with joints paler than the stones |
| `ground` | earth, sand, grass | `rock` | cliffs, boulders |
| `rough` | plaster, rough stone | `bark` | tree trunks |
| `wood` | planks, beams | `foliage` | leaves with see-through parts |
| `carved` | carving, metal fittings | | |

`relief/materials/matbump.py` turns a picture and its line into heights. It subtracts the running median from the
picture: joints, cracks and carving stay, painted light and dark go. Limits keep it subtle:

- Where the game has a map, ours is never steeper than it, material by material.
- Where it has none, ours is never steeper than usual for that material.
- Characters, gear and monsters are 4 times stronger, because a strength that suits walls can't be seen on them.

## The files

They live in `%LOCALAPPDATA%\FFXIChain\`. They hold paths on your PC and data made from the game, so build them
yourself; they are not in this repository.

| File | Contents |
|---|---|
| `relief.bin` | Index of the game's height maps, and which of ours replaces each |
| `relief_fix.bin` | Our heights. Keep it under 2 GB: the DLL seeks with a 32-bit offset |
| `relief_own.bin` | Textures with bumps although the game has none |
| `relief_zone.bin` | Zone textures `Extend` may touch |

A missing or damaged file is not an error: the game's own bumps are used.

## Building them

You need Python with `numpy scipy pillow xxhash`, and about 6 GB of free memory. Tell the tools where the game is:

```
set FFXI_DIR=C:\Program Files (x86)\PlayOnline\SquareEnix\FINAL FANTASY XI
set FFXI_HD_DIR=<your XIPivot HD folder>
```

`FFXI_HD_DIR` is the folder with the `ROM` folders of an HD texture pack. Without a pack, point it at an empty folder.
Everything only reads the game's files.

**1. The index**, from `relief/`:

```
python -I build_index.py relief.bin "%FFXI_DIR%" "%FFXI_HD_DIR%"
python build_zone_list.py ..\remixshim\remix_texture_classes_20261115.csv relief_zone.bin "%FFXI_HD_DIR%"
```

**2. The pictures**, from `relief/materials/`. These make a folder per batch with the pictures (`tex.npz`), a table
(`list.csv`) and sheets to look at (`sheet_NN.png`):

| Lists | Command |
|---|---|
| `rulude` | `python zone_sheet.py ROM\1\39.DAT rulude` |
| `moghouse` | `python zones_sheet.py moghouse` then `ROM\1\20.DAT` to `23`, `45` to `47` |
| `sandoria` | the same with `ROM\1\31.DAT ROM\1\32.DAT ROM\0\113.DAT ROM\1\33.DAT` |
| `bastok` | `ROM\1\34.DAT` to `37` |
| `windurst` | `ROM\0\78.DAT` to `81`, `ROM\1\38.DAT` |
| `world/<batch>` | `python world_batch.py <batch>`; the batches are in `world/batches.txt` |
| `chara/<batch>` | `python chara/batch.py <batch> chara/<batch>_want.txt` |

Keep the order of files as given: names contain it. For the same reason, **don't rerun** `world_group.py` or
`chara/index.py`. Their results (`groups.csv`, `index.csv`) are checked in, and every name in the lists is a row
number in them.

**3. Copies.** A picture often comes in several tints and sizes, and only one of them is in the list. These write the
line for each copy (`<batch>_all.txt`):

```
python expand.py w00 t1 t2 t3 t4 o1 ...
python chara/expand.py s1 m1 ... n1 ... g1 ...
```

**4. The package.** Name the zones in this order. It decides which line counts when two lists cover the same
picture:

```
python build_fix.py pkg rulude moghouse sandoria bastok windurst world/w00 world/t1 ... chara/s1 ... chara/g27
```

It takes about six minutes with four workers (`BUILD_WORKERS`). More workers need more memory.

**5. Install.** Close the game, keep a copy of the old files, and copy the four files from `pkg` to
`%LOCALAPPDATA%\FFXIChain\`.

## Changing one texture

1. Find its name on the sheets, or search the lists for it.
2. Edit its line. When unsure, choose `none`: a missing bump is never noticed, a wrong one is.
3. Run `expand.py` for that batch, then `dense.py <batch>`. It draws every texture with the game's bumps and ours side
   by side.
4. Rebuild, and compare the packages before installing. For characters:
   `python chara/cmp_pkg.py <old> <new> chara/<batch>` must report that nothing outside the batch changed.

## Adding pictures

Add a batch to `world/batches.txt`, run `world_batch.py`, look at **every** sheet at full size and write
`world/<batch>.txt`. `python chara/chk.py <batch>` finds missing, double and misspelt lines for the character batches.

## Known limits

- Shiny metal drawn with the game's reflection layer gets no bumps (about 3% of character draws).
- A handful of game maps have a near twin that is matched instead, so they keep the game's bumps.
- Texture packs change hashes. After a pack update, make the batches and the package again.
