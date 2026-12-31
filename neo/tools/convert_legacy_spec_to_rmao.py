#!/usr/bin/env python3
"""
convert_legacy_spec_to_rmao.py  --  Doom 3 / RBDOOM-3-BFG PBR Asset Repacker
============================================================================

Standalone (Python 3 stdlib + PIL + numpy, ZERO dependency on the compiled engine)
offline asset repacker and surgical `.mtr` rewriter for Doom 3 / RBDOOM-3-BFG:

1. Specular -> PBR RMAO (`--repack-spec`, default when no repack flag is passed):
   * Direct Doom 3 2x specular conversion (no KennyPBR fourth-root compression):
       spec_lum  = 0.299 * r + 0.587 * g + 0.114 * b        (normalized [0, 1])
       s         = clamp( 2.0 * spec_lum, 0.0, 1.0 )
       roughness = clamp( 1.0 - s, 0.08, 0.98 )             (R channel, uint8)
       metallic  = round( s * 0.85 * 255 ) or 0             (G channel, uint8)
       ao        = 255                                      (B channel, uint8)
   * Def D metallic classification + strict Character/Monster/Corpse dielectric
     override (G = 0 on ALL characters, monsters, corpses, gibs even if `.mtr`
     declares `metal`, ALL explicit non-metal surftypes, and ALL hell/cave/rock/
     dirt/flesh/organic/decal paths). Shared stems colliding between metallic
     and dielectric/character decls are split cleanly into `<stem>_rmao.png`
     (dielectric) and `<stem>_metal_rmao.png` (metallic).
   * Translucent `DECAL_MACRO` spectrum / additive black-background rune decals
     whose specularmap equals diffusemap emit `rmaomap _defaultRmao` (eliminating
     dielectric F0=0.04 gray quad boxes) while leaving non-rune translucent decals
     and spiderwebs with their authored sheen, and repack eligible non-protected
     rune textures from non-YCoCg retail `.bimage`s with a <= 6/255 near-black
     clamp and 2px outer border taper to (0, 0, 0).

2. Glass SSR & Grime-Subtracted RMAO (`--repack-glass`):
   * Marks eligible generic-cubemap (`env/gen2` / `env/bland`) translucent
     glass/window materials with `glass` and `ssr` (preserving art-directed custom
     cubemaps, skipping `ppr`, `refract`, warp-only, and unresolved-spec decls,
     and never injecting `reflect2` where the retail decl had none).
   * Rewrites legacy `maskcolor` / `GL_DST_ALPHA` / `texgen reflect` reflection
     hacks cleanly to premultiplied `{ blend gl_one, gl_one_minus_src_alpha;
     map _white; texgen reflect2 }`, preserving `vertexColor` / `colored` and
     propagating `vertexColor` to glass `bumpmap` and `rmaomap` stages so
     breakable glass shards fade cleanly.
   * Subtracts static glass detail/grime alphas (`outdoor_glass1fx` alpha,
     `makealpha` inverted alpha, untransformed `blend filter` stain luminance)
     from glass specularity directly into `*_rmao.png` roughness (`G = 0, B = 255`).

3. Diffuse & Normal Map Repacking (`--repack-diffuse-normals`):
   * Decodes retail diffuse `.bimage`s (`CFM_YCOCG_DXT5`), recovering opacity
     alpha by preferring `#__0200` (`CFM_DEFAULT`, 8-bit alpha) whenever it carries
     genuine non-opaque alpha over lossy `#__1000` (`CFM_GREEN_ALPHA`), so
     alphaTest cutouts and translucent materials keep clean alpha.
   * Applies wrap-padded alpha-safe +15% unsharp mask to legacy diffuse maps.
   * Decodes retail `CFM_NORMAL_DXT5` RxGB (`X = A, Y = G`, plain 4-color DXT5,
     preserving Doom 3 `+Y down` tangent space) and prebaked `addnormals(...)` /
     `heightmap(...)` `#__0300` `.bimage`s, applies +15% unsharp mask + 1.15x XY
     slope boost with strict `nz >= 0.05` unit-length renormalization, emits
     standalone normal maps, and surgically rewrites prebaked bump programs in
     overlay `.mtr`s so `Image_program.cpp` never corrupts shared `arg1` mixes.
   * Emits uncompressed `.tga` (instead of `.png`) for any stem shadowed by a
     loose or `.pk4` `.tga` in `base/`, and skips modern PBR/test/GUI/light/
     particle/`makealpha`/`heightmap`-leaf textures.

Typical use
-----------
  # read-only dry-run audit
  convert_legacy_spec_to_rmao.py --game-dir NecroGameBuild/base --all --dry-run

  # full non-destructive overlay (spec + glass + diffuse/normals + .mtr)
  convert_legacy_spec_to_rmao.py --game-dir NecroGameBuild/base --out-dir /path/overlay \\
      --all --emit-mtr --workers 16 --manifest /path/overlay/repack_manifest.json

  # mod tree layered over stock tree
  convert_legacy_spec_to_rmao.py --game-dir owedfarm/base --base-dir NecroGameBuild/base \\
      --out-dir /path/overlay_owed --all --emit-mtr --workers 16

  # verify overlay
  convert_legacy_spec_to_rmao.py --game-dir NecroGameBuild/base --out-dir /path/overlay \\
      --verify --allow-missing

  convert_legacy_spec_to_rmao.py --self-test
"""
from __future__ import annotations

import os
import sys
from typing import Optional, Sequence

if __name__ in ("__main__", "__mp_main__"):
    sys.dont_write_bytecode = True
    os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")

_SCRIPT_DIR = os.path.dirname(os.path.realpath(__file__))
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)

from rmao_repacker import *  # noqa: F401,F403,E402
from rmao_repacker.constants import set_cli_doc, set_verbose  # noqa: E402

set_cli_doc(__doc__)


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = build_arg_parser()
    args = ap.parse_args(argv)
    set_verbose(args.verbose)
    if args.self_test:
        return run_self_test()
    if not args.game_dir:
        ap.error("--game-dir is required")
    if args.verify:
        return run_verify(args)
    try:
        return run_convert(args)
    except RefusedError as e:
        log("REFUSED: %s" % e)
        return 3


if __name__ == "__main__":
    try:
        sys.exit(main())
    except BrokenPipeError:  # e.g. piped into head
        try:
            sys.stdout = open(os.devnull, "w")
        except OSError:
            pass
        sys.exit(141)
