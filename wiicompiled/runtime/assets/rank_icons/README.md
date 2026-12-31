# Position icons 13th and up

The race HUD's position counter past 12th is drawn at run time from `rank_glyphs.bin`, the ten digits
and four suffixes as 4x ink masks, by `runtime/src/hle/rank_compose.cpp`; `rank_icons.cpp` puts the
pictures on the counter. The build copies this folder next to the executable as `rank_icons/`; without
it the HUD falls back to the overlay's vector digits.

The pictures have the size and format of the game's own 1st-12th (`Race_E.szs`,
`tt_position_no_st_64x64_NN.tpl`): 180x128, RGB5A3, one image. Numbers with three digits and more are
narrowed rather than shortened. **1st-12th** are the game's own textures and are not included.

The colour says how far up the field the place is, counted from the race's number of racers:

| Place | Colour |
|---|---|
| first 10% | gold, like the game's own |
| to 20% | silver |
| to 30% | bronze |
| to 50% | green |
| to 80% | blue |
| the rest | red |

The digits are cut from a number sheet made for MKW100 (not included) with `make_glyphs.py`; the
suffixes are DejaVu Sans Condensed Bold Oblique.

To look at icons without the game, build `rank_compose.cpp` alone with `-DRANK_COMPOSE_TEST` and run
`rank_compose_test rank_glyphs.bin <folder> 26-255 42/1024` (place-racers; with `/` the count is drawn too).

History: 64x64 icons until 2026-11-15 (13th-24th by hammerbro101, "Wii - Mario Kart Wii - Positions
(24 Players)"), then a 180x128 picture per place up to 255th in green and blue, until 2026-12-25.
