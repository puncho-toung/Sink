set filename=_rbdoom_core.pk4
7z a -tzip %filename% generated/ -x!generated/images/env/ -x!generated/maps/ -x!generated/collision/ -x!generated/rendermodels/
7z a -tzip %filename% maps/game/*_extra_ents.map maps/game/*_relight.map maps/relight_images.txt
REM renderprogs2/dev: programs of developer tests, never loaded by the game
7z a -tzip %filename% renderprogs2 -x!renderprogs2/dev/
7z a -tzip %filename% *.cfg
7z a -tzip %filename% def/_rbdoom_*.def def/_tb_*.def def/misc.def def/func.def def/func_mediavolume.def def/aas_seed.def
7z a -tzip %filename% acoustics/rows.txt decls/elements.decl
REM the materials the relit maps need and the stock files that gained the emissive keyword
7z a -tzip %filename% materials/relight.mtr materials/base_light.mtr materials/d3xp_baselight.mtr materials/lab.mtr materials/mp_lights.mtr
REM 7z a -tzip %filename% _tb/fgd/*.fgd
REM 7z a -tzip %filename% _tb/ -xr!*.png -xr!*.tga
REM 7z a -tzip %filename% _bl/*.json
pause
