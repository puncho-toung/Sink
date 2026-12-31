from __future__ import annotations

import argparse
import concurrent.futures
import json
import multiprocessing
import os
import stat
import sys
import time
from typing import Dict, List, Optional, Sequence, Set, Tuple

import numpy as np

from .constants import *
from .constants import _ROUGHNESS_CURVE_PARAMS, get_cli_doc, is_verbose
from .image_ops import *
from .image_ops import _encode_image, _resize_u8_2d, _spec_roughness_params
from .vfs import *
from .vfs import _lstat
from .mtr_parser import *


def _decode_job_source(desc: tuple, ext: str) -> Tuple["np.ndarray", str]:
    data = read_source(desc)
    return decode_image_bytes(data, ext)


def convert_job(job: dict) -> dict:
    """Unified worker for spec_rmao, rune_decal, glass_rmao, diffuse, normal jobs."""
    kind = job.get("kind", "spec_rmao")
    res = {"target": job["target"], "kind": kind, "ok": False}
    compress_level = int(job.get("compress_level", 3))
    use_tga = bool(job.get("use_tga", False))
    try:
        if kind == "spec_rmao":
            if job.get("solid") is not None:
                rgb = np.full((8, 8, 4), 255, np.uint8)
                rgb[..., :3] = np.array(job["solid"], np.uint8)
                desc = "solid %r" % (tuple(job["solid"]),)
            else:
                rgb, desc = _decode_job_source(job["desc"], job["ext"])
            is_metal = bool(job.get("is_metal", False))
            roughness_curve = str(job.get("roughness_curve", DEFAULT_ROUGHNESS_CURVE))
            tool_tag = ("spec_rmao:metal:" if is_metal else "spec_rmao:dielectric:") + roughness_curve
            rmao = spec_to_rmao(rgb, is_metal=is_metal, roughness_curve=roughness_curve)
            res.update(
                decoded=desc,
                width=int(rmao.shape[1]),
                height=int(rmao.shape[0]),
                is_metal=is_metal,
                roughness_curve=roughness_curve,
                tool_tag=tool_tag,
                mean_roughness=round(float(rmao[..., 0].mean()) / 255.0, 4),
                mean_metallic=round(float(rmao[..., 1].mean()) / 255.0, 4),
                metallic_fraction=round(float((rmao[..., 1] >= 128).mean()), 4),
            )
            if job["write"]:
                write_file_nofollow(
                    job["out_root"], job["out_path"],
                    _encode_image(rmao, use_tga, compress_level, tool_tag=tool_tag),
                )
                res["written"] = job["out_path"]

        elif kind == "rune_decal":
            rgba, desc = _decode_job_source(job["desc"], job["ext"])
            # Sanity guard: only apply black-floor + border taper if border is genuinely dark
            h, w = rgba.shape[:2]
            bmask = np.zeros((h, w), dtype=bool)
            bw = min(2, h, w)
            bmask[:bw, :] = True
            bmask[-bw:, :] = True
            bmask[:, :bw] = True
            bmask[:, -bw:] = True
            brgb = rgba[bmask, :3].astype(np.float64) / 255.0
            blum = 0.299 * brgb[:, 0] + 0.587 * brgb[:, 1] + 0.114 * brgb[:, 2]
            if float(np.median(blum)) <= 0.20:
                fixed = fix_rune_decal_rgba(rgba, black_floor=6, border_px=2)
                applied = True
            else:
                fixed = rgba
                applied = False
            has_alpha = bool(int(fixed[..., 3].min()) < 255)
            out_arr = fixed if has_alpha else fixed[..., :3]
            res.update(
                decoded=desc, width=w, height=h, black_floor_applied=applied,
                has_alpha=has_alpha, tool_tag="rune_decal",
            )
            if job["write"]:
                write_file_nofollow(
                    job["out_root"], job["out_path"],
                    _encode_image(out_arr, use_tga, compress_level, tool_tag="rune_decal"),
                )
                res["written"] = job["out_path"]

        elif kind == "glass_rmao":
            base_px = None
            ma_px = None
            flt_px = None
            descs = []
            if job.get("base_desc") is not None:
                base_px, d = _decode_job_source(job["base_desc"], job["base_ext"])
                descs.append("base=" + d)
            if job.get("makealpha_desc") is not None:
                ma_px, d = _decode_job_source(job["makealpha_desc"], job["makealpha_ext"])
                if job.get("makealpha_mode") == "compute_from_rgb":
                    # Image_program.cpp:724-744 makealpha: alpha = average of RGB
                    avg = np.floor((ma_px[..., 0].astype(np.float64) + ma_px[..., 1].astype(np.float64)
                                    + ma_px[..., 2].astype(np.float64)) / 3.0 + 0.5).astype(np.uint8)
                    ma_px = ma_px.copy()
                    ma_px[..., 3] = avg
                descs.append("makealpha=" + d)
            if job.get("filter_desc") is not None:
                flt_px, d = _decode_job_source(job["filter_desc"], job["filter_ext"])
                descs.append("filter=" + d)
            rmao = build_glass_rmao(
                base_spec_rgba=base_px,
                makealpha_rgba=ma_px,
                filter_rgba=flt_px,
                filter_is_alpha_grime=job.get("filter_is_alpha_grime"),
                default_base_spec=float(job.get("default_base_spec", GLASS_DEFAULT_BASE_SPEC)),
            )
            res.update(
                decoded="; ".join(descs) if descs else "clean glass default",
                width=int(rmao.shape[1]),
                height=int(rmao.shape[0]),
                tool_tag="glass_rmao",
                min_roughness=round(float(rmao[..., 0].min()) / 255.0, 4),
                mean_roughness=round(float(rmao[..., 0].mean()) / 255.0, 4),
                max_roughness=round(float(rmao[..., 0].max()) / 255.0, 4),
            )
            if job["write"]:
                write_file_nofollow(
                    job["out_root"], job["out_path"],
                    _encode_image(rmao, use_tga, compress_level, tool_tag="glass_rmao"),
                )
                res["written"] = job["out_path"]

        elif kind == "diffuse":
            rgba, desc = _decode_job_source(job["desc"], job["ext"])
            alpha_recovered = None
            if job.get("alpha_desc") is not None:
                a_px, _ = _decode_job_source(job["alpha_desc"], ".bimage")
                a_ch = a_px[..., 3]
                if job.get("alpha_kind") == "coverage_1000" or (int(a_ch.min()) < 255 and int(a_ch.max()) > 0):
                    a_ch = _resize_u8_2d(a_ch, rgba.shape[0], rgba.shape[1])
                    rgba = rgba.copy()
                    rgba[..., 3] = a_ch
                    alpha_recovered = job.get("alpha_kind")
            out_arr, has_alpha = unsharp_mask_diffuse(
                rgba,
                amount=float(job.get("usm_amount", 0.15)),
                sigma=float(job.get("sigma", 1.0)),
            )
            res.update(
                decoded=desc,
                width=int(out_arr.shape[1]),
                height=int(out_arr.shape[0]),
                has_alpha=has_alpha,
                alpha_recovered=alpha_recovered,
                use_tga=use_tga,
                tool_tag="diffuse",
            )
            if job["write"]:
                write_file_nofollow(
                    job["out_root"], job["out_path"],
                    _encode_image(out_arr, use_tga, compress_level, tool_tag="diffuse"),
                )
                res["written"] = job["out_path"]

        elif kind == "normal":
            rgba, desc = _decode_job_source(job["desc"], job["ext"])
            out_rgb = enhance_normal_map(
                rgba,
                usm_amount=float(job.get("usm_amount", 0.15)),
                depth_scale=float(job.get("depth_scale", 1.15)),
                sigma=float(job.get("sigma", 1.0)),
                min_nz=NORMAL_MIN_NZ,
            )
            res.update(
                decoded=desc,
                width=int(out_rgb.shape[1]),
                height=int(out_rgb.shape[0]),
                use_tga=use_tga,
                tool_tag="normal",
            )
            if job["write"]:
                write_file_nofollow(
                    job["out_root"], job["out_path"],
                    _encode_image(out_rgb, use_tga, compress_level, tool_tag="normal"),
                )
                res["written"] = job["out_path"]

        else:
            raise ValueError("unknown job kind %r" % (kind,))
        res["ok"] = True
    except Exception as e:  # noqa: BLE001
        res["error"] = "%s: %s" % (type(e).__name__, e)
    return res


# ========================================================================================
# 8. glass planner + surgical .mtr edit builder + driver
# ========================================================================================
def ref_location(doc: MtrDoc, r: SpecRef) -> dict:
    return {"mtr": doc.rel, "line": r.line, "form": r.form, "keyword": r.keyword, "image": r.img}


def _detect_line_ending(text: str) -> str:
    return "\r\n" if "\r\n" in text else "\n"


def _format_open_insert(text: str, open_pos: int, nl: str, lines: Sequence[str]) -> str:
    if not lines:
        return ""
    nxt = text[open_pos + 1:open_pos + 2]
    suffix = "" if nxt in ("\r", "\n") else nl
    return "".join(nl + "\t" + ln for ln in lines) + suffix


def _build_reflect2_stage(
    if_clause: Optional[str],
    nl: str,
    vertex_color_kw: Optional[str] = None,
    colored: bool = False,
) -> str:
    lines = ["{"]
    if if_clause:
        lines.append("\t\t" + if_clause)
    lines.append("\t\tblend gl_one, gl_one_minus_src_alpha")
    lines.append("\t\tmap _white")
    lines.append("\t\ttexgen reflect2")
    if vertex_color_kw:
        lines.append("\t\t" + vertex_color_kw)
    if colored:
        lines.append("\t\tcolored")
    lines.append("\t}")
    return nl.join(lines)


def _build_interaction_stage(
    blend_kw: str,
    img_path: str,
    nl: str,
    vertex_color_kw: Optional[str] = None,
) -> str:
    lines = [
        "{",
        "\t\tblend " + blend_kw,
        "\t\tmap " + img_path,
    ]
    if vertex_color_kw:
        lines.append("\t\t" + vertex_color_kw)
    lines.append("\t}")
    return nl.join(lines)


def _glass_decl_has_unresolved_spec(decl: MtrDecl, vfs: VFS) -> bool:
    """True if `decl` authors a non-intrinsic, non-RMAO specularmap whose image cannot be resolved.
    P2-13: never overwrite authored unresolved specular paths (e.g. sopanel2b_ice, crystal1_s,
    monglass1, techdoor_glass1_s, beaker_s) with glass_clean_rmao."""
    for r in decl.spec_refs:
        if not r.bad_token and not r.is_program and r.img:
            st, ext = normalize_image(r.img)
            if not st.startswith("_") and not is_already_rmao_stem(st):
                if vfs.resolve(st, ext or ".tga") is None:
                    return True
    return False


def _plan_glass_decl(
    decl: MtrDecl,
) -> Optional[dict]:
    """Plan non-destructive `glass` / `ssr` keyword additions for one eligible translucent glass decl.

    Leaves ALL retail alpha, maskcolor, makealpha, blend gl_dst_alpha/gl_one, Parm0..2, vertexColor,
    blend filter, heatHaze*, and mirror stages 100% intact, and emits zero glass RMAO images.
    """
    has_reflect = any(st.texgen == "reflect" for st in decl.stages)
    has_reflect2 = any(st.texgen == "reflect2" for st in decl.stages)
    if not has_reflect and not has_reflect2:
        return None
    kw_adds: List[str] = []
    if not decl.has_glass_kw:
        kw_adds.append("glass")
    if not decl.has_ssr and not decl.has_ppr and not decl.has_refract:
        kw_adds.append("ssr")
    if not kw_adds:
        return None
    return {
        "decl": decl,
        "has_reflect": has_reflect,
        "has_reflect2": has_reflect2,
        "kw_adds": kw_adds,
    }


def _span_with_closing_quote(text: str, span: Tuple[int, int]) -> Tuple[int, int]:
    s, e = span
    if s > 0 and text[s - 1:s] == '"' and text[e:e + 1] == '"':
        return s - 1, e + 1
    return s, e


def _collect_doc_edits(
    d: MtrDoc,
    repack_spec: bool,
    repack_glass: bool,
    repack_dn: bool,
    metallic_mode: str,
    spec_key_to_path: Dict[Tuple[str, bool], str],
    glass_plans_by_decl: Dict[int, dict],
    baked_bump_paths: Dict[str, str],
    failed_targets: Set[str],
    white_has_metal: bool,
) -> List[Tuple[int, int, str]]:
    """Build non-overlapping surgical edits for one MtrDoc across all enabled passes."""
    edits: List[Tuple[int, int, str]] = []
    removed_stage_spans: List[Tuple[int, int]] = []
    decl_open_inserts: Dict[int, List[str]] = {}
    decl_added_markers: Dict[int, Set[str]] = {}
    nl = _detect_line_ending(d.text)

    # 1. Glass edits (when --repack-glass is active): ONLY ensure top-level `glass` + `ssr`,
    # preserving ALL retail alpha, maskcolor, makealpha, blend gl_dst_alpha/gl_one, Parm0..2,
    # vertexColor, blend filter, heatHaze*, and mirror stages 100% intact.
    if repack_glass:
        for decl_idx, gplan in sorted(glass_plans_by_decl.items()):
            decl = d.decls[decl_idx]
            if decl.has_glass_marker:
                continue
            kw_adds = gplan.get("kw_adds") or []
            if kw_adds:
                decl_open_inserts.setdefault(decl_idx, []).extend(kw_adds)
            decl_added_markers.setdefault(decl_idx, set()).add(MARKER_GLASS)

    # 2. Specular -> RMAO edits (for decls not already marked spec-v2)
    if repack_spec:
        for r in d.refs:
            decl = d.decls[r.decl_index] if 0 <= r.decl_index < len(d.decls) else None
            if decl is not None and decl.has_spec_marker:
                continue
            c = classify_ref(r, decl)
            new_kw = None
            new_img = None
            if c == "convert":
                stem, _ = normalize_image(r.img)
                is_m = is_metallic_decl(decl, stem, metallic_mode)
                p = spec_key_to_path.get((stem, is_m))
                if p is None or p in failed_targets:
                    continue
                new_img = p
            elif c in ("intrinsic_black", "translucent_same_as_diffuse"):
                new_img = "_defaultRmao"
            elif c == "intrinsic_white":
                is_m = is_metallic_decl(decl, "_white", metallic_mode)
                wp = (WHITE_METAL_TARGET_STEM if (is_m and white_has_metal) else WHITE_TARGET_STEM) + ".png"
                if wp in failed_targets:
                    continue
                new_img = wp
            elif c not in ("intrinsic_keep", "already_rmao"):
                continue
            low = r.keyword.lower()
            if r.form == "stage":
                new_kw = "rmaomap" if low == BLEND_SPEC_LEGACY else None
            else:
                new_kw = LEGACY_SHORTHAND.get(low)
            did_edit = False
            if new_kw is not None:
                edits.append((r.kw_span[0], r.kw_span[1], new_kw))
                did_edit = True
            if new_img is not None and r.img_span is not None:
                edits.append((r.img_span[0], r.img_span[1], new_img))
                did_edit = True
            if did_edit and decl is not None:
                decl_added_markers.setdefault(decl.index, set()).add(MARKER_SPEC)

    # 3. Prebaked addnormals / heightmap bump program rewrites (--repack-diffuse-normals)
    if repack_dn and baked_bump_paths and not d.key.startswith("materials/_rbdoom_"):
        for decl in d.decls:
            if decl.dtype != "material" or decl.has_bump_marker:
                continue
            for mr in decl.bump_refs:
                op = mr.operand
                if not op.is_program or op.bad_token or not op.prog_key or op.span is None:
                    continue
                tgt = baked_bump_paths.get(op.prog_key)
                if tgt is None or tgt in failed_targets:
                    continue
                # Defensive: skip if inside any removed/rewritten glass stage
                if any(s <= op.span[0] and op.span[1] <= e for s, e in removed_stage_spans):
                    continue
                edits.append((op.span[0], op.span[1], tgt))
                decl_added_markers.setdefault(decl.index, set()).add(MARKER_BUMP)

    # 4. Emit per-transform decl marker comments + any top-level keyword insertions (P1-4)
    for decl_idx in sorted(set(decl_open_inserts) | set(decl_added_markers)):
        decl = d.decls[decl_idx]
        new_tags = decl_added_markers.get(decl_idx, set())
        open_lines: List[str] = []
        if new_tags:
            combined = sorted(decl.repack_markers | new_tags)
            marker_str = "%s %s" % (MTR_MARKER_PREFIX, ", ".join(combined))
            if decl.marker_span is not None:
                edits.append((decl.marker_span[0], decl.marker_span[1], marker_str))
            else:
                open_lines.append(marker_str)
        open_lines.extend(decl_open_inserts.get(decl_idx, ()))
        if open_lines:
            edits.append((decl.open_pos + 1, decl.open_pos + 1, _format_open_insert(d.text, decl.open_pos, nl, open_lines)))

    return edits


def _run_jobs_parallel(payload: List[dict], num_workers: int, label: str) -> List[dict]:
    if not payload:
        return []
    log("%s %d textures with %d workers ..." % (label, len(payload), num_workers))
    results: List[dict] = []
    if num_workers > 1:
        clear_zip_cache()
        mp_ctx = None
        if sys.platform != "win32" and "fork" in multiprocessing.get_all_start_methods():
            mp_ctx = multiprocessing.get_context("fork")
        ex_kwargs = {"max_workers": num_workers}
        if mp_ctx is not None:
            ex_kwargs["mp_context"] = mp_ctx
        with concurrent.futures.ProcessPoolExecutor(**ex_kwargs) as ex:
            for k, res in enumerate(ex.map(convert_job, payload, chunksize=8)):
                results.append(res)
                if (k + 1) % 500 == 0:
                    log("  %d / %d" % (k + 1, len(payload)))
    else:
        for k, p in enumerate(payload):
            results.append(convert_job(p))
            if (k + 1) % 500 == 0:
                log("  %d / %d" % (k + 1, len(payload)))
    return results


def _active_repack_modes(args) -> Tuple[bool, bool, bool]:
    repack_spec = bool(getattr(args, "repack_spec", False))
    repack_glass = bool(getattr(args, "repack_glass", False))
    repack_dn = bool(getattr(args, "repack_diffuse_normals", False))
    if getattr(args, "all", False):
        return True, True, True
    if not (repack_spec or repack_glass or repack_dn):
        return True, False, False
    return repack_spec, repack_glass, repack_dn


def _effective_metallic_mode(args) -> str:
    nm = getattr(args, "no_metallic", None)
    if nm is True:
        return "none"
    if nm is False:
        return "auto"
    return getattr(args, "metallic_mode", "none")


def _probe_existing_rmao_metal_mode(vfs: VFS, existing: dict) -> Optional[bool]:
    """Determine whether an existing RMAO image in VFS is metallic (`True`) or dielectric (`False`).
    Prefers exact tool tag metadata (handles pure-black metallic speculars cleanly) and falls
    back to decoding the image and inspecting max(G) > 0."""
    ri = existing.get("root_index")
    desc = existing.get("desc")
    if ri is not None and desc is not None:
        tag = vfs.get_tool_tag(ri, desc)
        if tag == "spec_rmao:metal" or (tag and tag.startswith("spec_rmao:metal:")):
            return True
        if tag == "spec_rmao:dielectric" or (tag and tag.startswith("spec_rmao:dielectric:")):
            return False
    try:
        px, _ = decode_image_bytes(read_source(desc), existing.get("ext", ".png"))
        return bool(int(px[..., 1].max()) > 0)
    except Exception:  # noqa: BLE001
        return None


def _probe_existing_rmao_curve(vfs: VFS, existing: dict) -> Optional[str]:
    """If `existing` is a tool-generated spec_rmao output, return its roughness_curve name
    (or '' for legacy tool outputs without a recorded curve). Return None for non-tool RMAOs."""
    ri = existing.get("root_index")
    desc = existing.get("desc")
    if ri is None or desc is None:
        return None
    if isinstance(desc, tuple) and len(desc) >= 2 and desc[0] == "loose":
        root_prefix = os.path.normcase(os.path.abspath(vfs.roots[ri]))
        full = os.path.normcase(os.path.abspath(desc[1]))
        if full.startswith(root_prefix + os.sep):
            rel_key = norm_key(full[len(root_prefix) + 1:])
            meta = vfs.generated_meta.get((ri, rel_key))
            if meta is not None and meta.get("kind") == "spec_rmao":
                return str(meta.get("roughness_curve") or "")
    tag = vfs.get_tool_tag(ri, desc)
    if tag and tag.startswith("spec_rmao:"):
        parts = tag.split(":")
        return parts[2] if len(parts) >= 3 else ""
    return None


def _job_loose_source_paths(job: dict) -> List[str]:
    out = []
    for k in ("desc", "alpha_desc", "base_desc", "makealpha_desc", "filter_desc"):
        d = job.get(k)
        if isinstance(d, tuple) and len(d) >= 2 and d[0] == "loose":
            out.append(d[1])
    return out


def run_convert(args) -> int:
    t0 = time.time()
    game_dir = os.path.abspath(args.game_dir)
    base_dirs = [os.path.abspath(b) for b in (args.base_dir or [])]
    write_mode = bool(args.out_dir or args.in_place)
    force = bool(getattr(args, "force", False))
    if args.in_place and args.out_dir:
        log("error: --in-place and --out-dir are mutually exclusive")
        return 2
    if not write_mode and not args.dry_run:
        log("error: give --out-dir <path> (non-destructive overlay), --in-place, or --dry-run")
        return 2
    out_root = game_dir if args.in_place else (os.path.abspath(args.out_dir) if args.out_dir else None)
    if out_root and not args.in_place:
        for r in [game_dir] + base_dirs:
            if os.path.exists(out_root) and os.path.realpath(out_root) == os.path.realpath(r):
                log("error: --out-dir %s is the same directory as the input root %s; use --in-place explicitly"
                    % (out_root, r))
                return 2
    if args.in_place and not args.dry_run:
        for b in base_dirs:
            if os.path.realpath(b) == os.path.realpath(game_dir):
                log("error: --in-place game dir equals a --base-dir")
                return 2

    repack_spec, repack_glass, repack_dn = _active_repack_modes(args)
    metallic_mode = _effective_metallic_mode(args)
    roughness_curve = str(getattr(args, "roughness_curve", DEFAULT_ROUGHNESS_CURVE))
    if roughness_curve not in _ROUGHNESS_CURVE_PARAMS:
        log("error: invalid --roughness-curve %r" % (roughness_curve,))
        return 2
    compress_level = int(getattr(args, "png_compress_level", 3))
    diffuse_usm = float(getattr(args, "diffuse_usm_amount", 0.15))
    normal_usm = float(getattr(args, "normal_usm_amount", 0.15))
    normal_depth = float(getattr(args, "normal_depth_scale", 1.15))
    usm_sigma = float(getattr(args, "usm_sigma", 1.0))

    log("modes: spec=%s glass=%s diffuse_normals=%s metallic=%s roughness_curve=%s"
        % (repack_spec, repack_glass, repack_dn, metallic_mode, roughness_curve))
    log("indexing VFS roots: %s" % ", ".join([game_dir] + base_dirs))
    vfs = VFS([game_dir] + base_dirs, skip_dirs=CLEAN_SOURCE_SKIP_DIRS)
    log("  loose images %d, pk4 %d (%d images), smf %d (%d entries), resources %d (%d entries), bimages %d, mtr entries %d"
        % (vfs.stats["loose_images"], vfs.stats["pk4"], vfs.stats["pk4_images"],
           vfs.stats["smf"], vfs.stats["smf_entries"],
           vfs.stats["resources"], vfs.stats["resources_entries"],
           vfs.stats["bimages"], vfs.stats["mtr"]))
    for e in vfs.stats["errors"]:
        warn(e)

    docs = load_mtr_docs(vfs, [0], include_packed=not args.loose_mtr_only)
    log("scanned %d .mtr files (%d loose, %d packed-only)" % (
        len(docs), sum(1 for d in docs if not d.packed), sum(1 for d in docs if d.packed),
    ))

    # Collect ALL makealpha/heightmap/makeintensity leaf stems across every .mtr ONCE up front
    # so BOTH the rune black-floor pass (P2-15) and the diffuse/normal pass protect them.
    protected_leaves: Set[str] = set()
    for d in docs:
        for decl in d.decls:
            for func_ctx, leaf in decl.all_prog_leaves:
                if func_ctx in ("makealpha", "heightmap", "makeintensity"):
                    protected_leaves.add(leaf)

    # ---- Pass A: Specular census & Def D metallic / rune decal planning ----------------
    counts = {k: 0 for k in (
        "refs_total", "refs_shorthand", "refs_stage", "refs_shorthand2", "convert",
        "already_rmao", "rmao_keyword", "intrinsic_black", "intrinsic_white", "intrinsic_keep",
        "intrinsic_unknown", "image_program", "bad_token", "translucent_same_as_diffuse",
        "glass_owned_spec", "already_marked_skip",
    )}
    convert_refs: Dict[Tuple[str, bool], List[Tuple[MtrDoc, SpecRef]]] = {}
    want_ext_spec: Dict[str, str] = {}
    by_class: Dict[str, List[dict]] = {k: [] for k in counts}
    rune_fix_stems: Set[str] = set()
    rune_protected_skipped = 0
    skipped_already_generated = 0
    self_source_refusals: List[str] = []
    white_modes: Set[bool] = set()
    metal_decl_count = 0
    dielectric_decl_count = 0
    cm_forced_dielectric_count = 0

    if repack_spec:
        for d in docs:
            for w in d.warnings:
                warn("%s: %s" % (d.rel, w))
            for decl in d.decls:
                if decl.dtype == "material":
                    for rs in is_rune_blackfloor_candidate_decl(decl):
                        rune_fix_stems.add(rs)
            for r in d.refs:
                counts["refs_total"] += 1
                counts["refs_" + r.form] += 1
                decl = d.decls[r.decl_index] if 0 <= r.decl_index < len(d.decls) else None
                if decl is not None and decl.has_spec_marker:
                    counts["already_marked_skip"] += 1
                    continue
                c = classify_ref(r, decl)
                counts[c] += 1
                if c == "convert":
                    stem, ext = normalize_image(r.img)
                    is_m = is_metallic_decl(decl, stem, metallic_mode)
                    if is_m:
                        metal_decl_count += 1
                    else:
                        dielectric_decl_count += 1
                        if decl is not None and is_character_or_monster_decl(decl.name, stem):
                            cm_forced_dielectric_count += 1
                    convert_refs.setdefault((stem, is_m), []).append((d, r))
                    want_ext_spec.setdefault(stem, ext or ".tga")
                elif c in ("image_program", "bad_token", "intrinsic_unknown"):
                    loc = ref_location(d, r)
                    if r.note:
                        loc["note"] = r.note
                    by_class[c].append(loc)
                    warn("%s:%d: %s %s -- left untouched" % (d.rel, r.line, c.replace("_", " "), r.img or r.note))
                elif c in ("already_rmao", "intrinsic_black", "intrinsic_white", "intrinsic_keep",
                           "translucent_same_as_diffuse"):
                    by_class[c].append(ref_location(d, r))
                    if c == "intrinsic_white":
                        white_modes.add(is_metallic_decl(decl, "_white", metallic_mode))

    spec_keys = sorted(convert_refs)
    spec_mapping, collision_moves, metal_splits = assign_targets_with_metal_split(spec_keys)
    used_rmao_targets: Set[str] = set(spec_mapping.values())

    # Resolve specular sources
    conversions = []
    missing = []
    reused = []
    jobs = []
    spec_key_to_path: Dict[Tuple[str, bool], str] = {}
    tier_counts: Dict[str, int] = {}
    if repack_spec:
        log("resolving %d unique (stem, metallic) specular targets (%d metal/dielectric stem splits) ..."
            % (len(spec_keys), len(metal_splits)))
        # Cache source resolution per stem (independent of is_metal)
        resolved_spec_src: Dict[str, Optional[dict]] = {}
        for s, is_m in spec_keys:
            tgt = spec_mapping[(s, is_m)]
            refs = [ref_location(d, r) for d, r in convert_refs[(s, is_m)]]
            existing = vfs.exists(tgt, include_generated=True)
            if existing is not None:
                ex_curve = _probe_existing_rmao_curve(vfs, existing)
                if ex_curve is not None and ex_curve != roughness_curve:
                    # Tool-generated spec_rmao with a different (or legacy untagged) roughness curve: regenerate!
                    existing = None
            if existing is not None:
                ex_is_metal = _probe_existing_rmao_metal_mode(vfs, existing)
                if ex_is_metal is not None and ex_is_metal != is_m:
                    # P2-15: existing <stem>_rmao disagrees on metallic vs dielectric mode!
                    if s not in resolved_spec_src:
                        resolved_spec_src[s] = vfs.resolve(s, want_ext_spec.get(s, ".tga"))
                    src_for_split = resolved_spec_src[s]
                    if src_for_split is not None:
                        warn("existing RMAO %s is %s, but %s requires %s -- allocating mode-matched target"
                             % (describe_source(existing["desc"]),
                                "metallic" if ex_is_metal else "dielectric",
                                s, "metallic" if is_m else "dielectric"))
                        prefix = tgt[:-5] if tgt.endswith("_rmao") else tgt
                        suffix_tag = "_metal" if is_m else "_diel"
                        cand = prefix + suffix_tag + "_rmao"
                        n = 2
                        while cand in used_rmao_targets:
                            cand = "%s%s%d_rmao" % (prefix, suffix_tag, n)
                            n += 1
                        used_rmao_targets.add(cand)
                        tgt = cand
                        # Reuse the mode-matched alternate target if it already exists with matching mode
                        alt_existing = vfs.exists(tgt, include_generated=True)
                        if alt_existing is not None:
                            alt_mode = _probe_existing_rmao_metal_mode(vfs, alt_existing)
                            if alt_mode is None or alt_mode == is_m:
                                ext = alt_existing["ext"] if alt_existing["ext"] != ".bimage" else ".png"
                                path = tgt + ext
                                spec_key_to_path[(s, is_m)] = path
                                reused.append({
                                    "source_stem": s, "is_metal": is_m, "existing_is_metal": alt_mode,
                                    "target": path, "existing": describe_source(alt_existing["desc"]),
                                    "refs": refs,
                                })
                                continue
                    else:
                        if not is_m and any(
                            is_character_or_monster_decl(d.decls[r.decl_index].name, s)
                            for d, r in convert_refs[(s, is_m)]
                            if 0 <= r.decl_index < len(d.decls)
                        ):
                            warn("existing RMAO %s has metallic G>0 for character/monster stem %s with no legacy source"
                                 % (describe_source(existing["desc"]), s))
                        ext = existing["ext"] if existing["ext"] != ".bimage" else ".png"
                        path = tgt + ext
                        spec_key_to_path[(s, is_m)] = path
                        reused.append({
                            "source_stem": s, "is_metal": is_m, "existing_is_metal": ex_is_metal,
                            "target": path, "existing": describe_source(existing["desc"]), "refs": refs,
                        })
                        continue
                else:
                    ext = existing["ext"] if existing["ext"] != ".bimage" else ".png"
                    path = tgt + ext
                    spec_key_to_path[(s, is_m)] = path
                    reused.append({
                        "source_stem": s, "is_metal": is_m, "existing_is_metal": ex_is_metal,
                        "target": path, "existing": describe_source(existing["desc"]), "refs": refs,
                    })
                    continue

            if s not in resolved_spec_src:
                resolved_spec_src[s] = vfs.resolve(s, want_ext_spec.get(s, ".tga"))
            src = resolved_spec_src[s]
            if src is None:
                missing.append({"stem": s, "is_metal": is_m, "target_if_found": tgt + ".png", "refs": refs})
                continue
            tier_counts[src["tier"]] = tier_counts.get(src["tier"], 0) + 1
            use_tga = vfs.has_tga(tgt)
            path = tgt + (".tga" if use_tga else ".png")
            spec_key_to_path[(s, is_m)] = path
            if vfs.is_already_generated(path, "spec_rmao", is_metal=is_m, roughness_curve=roughness_curve):
                skipped_already_generated += 1
                continue
            entry = {
                "kind": "spec_rmao", "source_stem": s, "is_metal": is_m, "target": path,
                "source": describe_source(src["desc"]), "tier": src["tier"], "refs": refs,
            }
            for k in ("usage", "format", "color_format", "bimage_version", "width", "height"):
                if k in src:
                    entry[k] = src[k]
            conversions.append(entry)
            jobs.append({
                "kind": "spec_rmao", "target": path, "desc": src["desc"], "ext": src["ext"],
                "is_metal": is_m, "roughness_curve": roughness_curve, "use_tga": use_tga, "entry": entry,
            })

        # Intrinsic _white RMAO target(s)
        white_has_metal = True in white_modes
        if counts["intrinsic_white"] > 0:
            if False in white_modes or not white_has_metal:
                w_path = WHITE_TARGET_STEM + ".png"
                if vfs.is_already_generated(w_path, "spec_rmao", is_metal=False, roughness_curve=roughness_curve):
                    skipped_already_generated += 1
                else:
                    e = {
                        "kind": "spec_rmao", "source_stem": "_white", "is_metal": False, "target": w_path,
                        "source": "solid (255,255,255)", "tier": "intrinsic", "refs": by_class["intrinsic_white"],
                    }
                    conversions.append(e)
                    jobs.append({"kind": "spec_rmao", "target": w_path, "solid": (255, 255, 255),
                                 "ext": "", "is_metal": False, "roughness_curve": roughness_curve, "use_tga": False, "entry": e})
            if white_has_metal:
                wm_path = WHITE_METAL_TARGET_STEM + ".png"
                if vfs.is_already_generated(wm_path, "spec_rmao", is_metal=True, roughness_curve=roughness_curve):
                    skipped_already_generated += 1
                else:
                    e = {
                        "kind": "spec_rmao", "source_stem": "_white", "is_metal": True, "target": wm_path,
                        "source": "solid (255,255,255)", "tier": "intrinsic", "refs": by_class["intrinsic_white"],
                    }
                    conversions.append(e)
                    jobs.append({"kind": "spec_rmao", "target": wm_path, "solid": (255, 255, 255),
                                 "ext": "", "is_metal": True, "roughness_curve": roughness_curve, "use_tga": False, "entry": e})

        # Rune / spectrum decal black-floor & 2px border taper jobs (P2-15: honor protected_leaves!)
        rune_entries = []
        active_rune_stems: Set[str] = set()
        for rs in sorted(rune_fix_stems):
            if rs in protected_leaves:
                rune_protected_skipped += 1
                continue
            active_rune_stems.add(rs)
            use_tga = vfs.has_tga(rs)
            rpath = rs + (".tga" if use_tga else ".png")
            if vfs.is_already_generated(rpath, "rune_decal"):
                skipped_already_generated += 1
                continue
            excl = {os.path.realpath(os.path.join(out_root, *rpath.split("/")))} if out_root else None
            rsrc = vfs.resolve(
                rs, ".tga", probe=True, usage_pref=RUNE_DIFFUSE_USAGE_PREFERENCE,
                allowed_cfm={CFM_DEFAULT, CFM_YCOCG_DXT5}, prefer_non_ycocg=True,
                skip_generated=True, exclude_realpaths=excl,
            )
            if rsrc is None:
                if excl:
                    raw_self = vfs.resolve(
                        rs, ".tga", probe=True, usage_pref=RUNE_DIFFUSE_USAGE_PREFERENCE,
                        allowed_cfm={CFM_DEFAULT, CFM_YCOCG_DXT5}, prefer_non_ycocg=True,
                        skip_generated=True, exclude_realpaths=None,
                    )
                    if raw_self is not None and raw_self["desc"][0] == "loose":
                        self_source_refusals.append(
                            "target %s equals its own sole source %s" % (rpath, raw_self["desc"][1])
                        )
                continue
            rentry = {
                "kind": "rune_decal", "source_stem": rs, "target": rpath,
                "source": describe_source(rsrc["desc"]), "tier": rsrc["tier"],
                "usage": rsrc.get("usage"), "color_format": rsrc.get("color_format"),
                "use_tga": use_tga,
            }
            rune_entries.append(rentry)
            conversions.append(rentry)
            jobs.append({
                "kind": "rune_decal", "target": rpath, "desc": rsrc["desc"], "ext": rsrc["ext"],
                "use_tga": use_tga, "entry": rentry,
            })
        rune_fix_stems = active_rune_stems
    else:
        white_has_metal = False
        rune_entries = []

    # ---- Pass B: Non-destructive Glass `glass` + `ssr` tagging (retail alphas intact) ---
    glass_plans_by_doc: Dict[str, Dict[int, dict]] = {}
    if repack_glass:
        for d in docs:
            doc_plans: Dict[int, dict] = {}
            for decl in d.decls:
                if not is_glass_repack_candidate(decl) or _glass_decl_has_unresolved_spec(decl, vfs):
                    continue
                gplan = _plan_glass_decl(decl)
                if gplan is None:
                    continue
                doc_plans[decl.index] = gplan
            if doc_plans:
                glass_plans_by_doc[d.key] = doc_plans
        log("planned %d non-destructive glass SSR decl edits (retail alpha/reflect/filter stages preserved)"
            % sum(len(v) for v in glass_plans_by_doc.values()))

    # ---- Pass C: Diffuse (+15% USM) & Normal (+15% USM +15% depth + prebaked programs) -
    baked_bump_paths: Dict[str, str] = {}
    dn_stats = {
        "diffuse_resolved": 0, "diffuse_missing": 0, "diffuse_tga_shadowed": 0,
        "diffuse_alpha_coverage": 0, "diffuse_alpha_default0200": 0,
        "normal_direct_resolved": 0, "normal_direct_missing": 0, "normal_direct_tga_shadowed": 0,
        "normal_prog_resolved": 0, "normal_prog_missing": 0,
        "excluded_leaves": 0, "excluded_modern_or_non_world": 0, "excluded_diff_bump_collisions": 0,
    }
    if repack_dn:
        diffuse_want: Dict[str, str] = {}
        normal_direct_want: Dict[str, str] = {}
        bump_progs: Dict[str, Tuple[str, str]] = {}  # prog_key -> (prog_func, sample_decl)

        for d in docs:
            if d.key.startswith("materials/_rbdoom_"):
                continue  # keep RBDOOM .pk4 override .mtrs verbatim (preserved via find_pk4_override_mtrs)
            for decl in d.decls:
                if decl.dtype != "material":
                    continue
                if decl.top_keywords & LIGHT_MATERIAL_KEYWORDS:
                    continue
                if is_modern_or_test_path(decl.name):
                    continue
                for mr in decl.diffuse_refs:
                    op = mr.operand
                    if op.is_program or op.bad_token or not op.img:
                        continue
                    stem, ext = normalize_image(op.img)
                    if stem.startswith("_"):
                        continue
                    if is_modern_or_test_path(stem) or stem.startswith(NON_DIFFUSE_NORMAL_PREFIXES):
                        dn_stats["excluded_modern_or_non_world"] += 1
                        continue
                    if stem in protected_leaves:
                        dn_stats["excluded_leaves"] += 1
                        continue
                    if stem in rune_fix_stems:
                        continue  # already handled by rune black-floor fix (no USM on rune quads!)
                    diffuse_want.setdefault(stem, ext or ".tga")

                for mr in decl.bump_refs:
                    op = mr.operand
                    if op.bad_token or not op.img:
                        continue
                    if op.is_program:
                        if not decl.has_bump_marker and op.prog_func in ("addnormals", "heightmap") and op.prog_key:
                            # If heightmap leaf exists loose/in .pk4 (e.g. _rbdoom_blood.pk4), leave live
                            hm_leaves = [lf for fc, lf in op.leaves if fc == "heightmap"]
                            if hm_leaves and all(lf in vfs.images for lf in hm_leaves):
                                continue
                            bump_progs.setdefault(op.prog_key, (op.prog_func, decl.name))
                        continue
                    stem, ext = normalize_image(op.img)
                    if stem.startswith("_"):
                        continue
                    if is_modern_or_test_path(stem) or stem.startswith(NON_DIFFUSE_NORMAL_PREFIXES):
                        dn_stats["excluded_modern_or_non_world"] += 1
                        continue
                    normal_direct_want.setdefault(stem, ext or ".tga")

        # Resolve prebaked addnormals/heightmap #__0300 bimages FIRST
        unresolved_heightmap_leaves: Set[str] = set()
        for prog_key in sorted(bump_progs):
            hit = vfs.resolve_bump_program(prog_key)
            if hit is None:
                dn_stats["normal_prog_missing"] += 1
                # Track leaves of un-rewritten heightmap programs so direct normal pass protects them
                for d in docs:
                    for decl in d.decls:
                        for mr in decl.bump_refs:
                            if mr.operand.is_program and mr.operand.prog_key == prog_key:
                                for fc, lf in mr.operand.leaves:
                                    if fc == "heightmap":
                                        unresolved_heightmap_leaves.add(lf)
                continue
            tgt_stem = baked_bump_target_stem(prog_key)
            tgt_path = tgt_stem + ".png"
            baked_bump_paths[prog_key] = tgt_path
            if vfs.is_already_generated(tgt_path, "normal"):
                skipped_already_generated += 1
                continue
            dn_stats["normal_prog_resolved"] += 1
            entry = {
                "kind": "normal", "source_stem": prog_key, "prebaked_program": True,
                "target": tgt_path, "source": describe_source(hit["desc"]), "tier": hit["tier"],
            }
            conversions.append(entry)
            jobs.append({
                "kind": "normal", "target": tgt_path, "desc": hit["desc"], "ext": hit["ext"],
                "use_tga": False, "usm_amount": normal_usm, "depth_scale": normal_depth,
                "sigma": usm_sigma, "entry": entry,
            })

        # Rule 7: Exclude diffuse/bump stem collisions from BOTH
        diff_bump_collisions = set(diffuse_want) & set(normal_direct_want)
        if diff_bump_collisions:
            dn_stats["excluded_diff_bump_collisions"] = len(diff_bump_collisions)
            for c_stem in sorted(diff_bump_collisions):
                warn("diffuse/bump stem collision %s -- excluded from diffuse/normal repack" % c_stem)
                diffuse_want.pop(c_stem, None)
                normal_direct_want.pop(c_stem, None)

        # Protect leaves of any un-rewritten heightmap(...) from direct normal overwrite
        for lf in unresolved_heightmap_leaves:
            if lf in normal_direct_want:
                dn_stats["excluded_leaves"] += 1
                normal_direct_want.pop(lf, None)

        # Also avoid overwriting any target already claimed by spec/glass/rune jobs
        existing_job_targets = {j["target"] for j in jobs}

        # Resolve diffuse targets
        for stem in sorted(diffuse_want):
            use_tga = vfs.has_tga(stem)
            tgt_path = stem + (".tga" if use_tga else ".png")
            if tgt_path in existing_job_targets:
                continue
            if vfs.is_already_generated(tgt_path, "diffuse"):
                skipped_already_generated += 1
                continue
            excl = {os.path.realpath(os.path.join(out_root, *tgt_path.split("/")))} if out_root else None
            src = vfs.resolve_diffuse_with_alpha(stem, want_ext=diffuse_want[stem], exclude_realpaths=excl)
            if src is None:
                if excl:
                    raw_self = vfs.resolve_diffuse_with_alpha(stem, want_ext=diffuse_want[stem], exclude_realpaths=None)
                    if raw_self is not None and raw_self["desc"][0] == "loose":
                        self_source_refusals.append(
                            "target %s equals its own sole source %s" % (tgt_path, raw_self["desc"][1])
                        )
                        continue
                dn_stats["diffuse_missing"] += 1
                continue
            existing_job_targets.add(tgt_path)
            dn_stats["diffuse_resolved"] += 1
            if use_tga:
                dn_stats["diffuse_tga_shadowed"] += 1
            if src.get("alpha_kind") == "coverage_1000":
                dn_stats["diffuse_alpha_coverage"] += 1
            elif src.get("alpha_kind") == "default_0200":
                dn_stats["diffuse_alpha_default0200"] += 1
            entry = {
                "kind": "diffuse", "source_stem": stem, "target": tgt_path,
                "source": describe_source(src["desc"]), "tier": src["tier"],
                "use_tga": use_tga, "alpha_kind": src.get("alpha_kind"),
            }
            conversions.append(entry)
            jobs.append({
                "kind": "diffuse", "target": tgt_path, "desc": src["desc"], "ext": src["ext"],
                "alpha_desc": src.get("alpha_desc"), "alpha_kind": src.get("alpha_kind"),
                "use_tga": use_tga, "usm_amount": diffuse_usm, "sigma": usm_sigma, "entry": entry,
            })

        # Resolve direct normal targets
        for stem in sorted(normal_direct_want):
            use_tga = vfs.has_tga(stem)
            tgt_path = stem + (".tga" if use_tga else ".png")
            if tgt_path in existing_job_targets:
                continue
            if vfs.is_already_generated(tgt_path, "normal"):
                skipped_already_generated += 1
                continue
            excl = {os.path.realpath(os.path.join(out_root, *tgt_path.split("/")))} if out_root else None
            src = vfs.resolve_normal(stem, want_ext=normal_direct_want[stem], exclude_realpaths=excl)
            if src is None:
                if excl:
                    raw_self = vfs.resolve_normal(stem, want_ext=normal_direct_want[stem], exclude_realpaths=None)
                    if raw_self is not None and raw_self["desc"][0] == "loose":
                        self_source_refusals.append(
                            "target %s equals its own sole source %s" % (tgt_path, raw_self["desc"][1])
                        )
                        continue
                dn_stats["normal_direct_missing"] += 1
                continue
            existing_job_targets.add(tgt_path)
            dn_stats["normal_direct_resolved"] += 1
            if use_tga:
                dn_stats["normal_direct_tga_shadowed"] += 1
            entry = {
                "kind": "normal", "source_stem": stem, "prebaked_program": False,
                "target": tgt_path, "source": describe_source(src["desc"]), "tier": src["tier"],
                "use_tga": use_tga,
            }
            conversions.append(entry)
            jobs.append({
                "kind": "normal", "target": tgt_path, "desc": src["desc"], "ext": src["ext"],
                "use_tga": use_tga, "usm_amount": normal_usm, "depth_scale": normal_depth,
                "sigma": usm_sigma, "entry": entry,
            })

        log("planned diffuse/normal repack: %d diffuse (%d .tga, %d #__1000 alpha, %d #__0200 alpha), "
            "%d direct normals (%d .tga), %d prebaked bump programs" % (
                dn_stats["diffuse_resolved"], dn_stats["diffuse_tga_shadowed"],
                dn_stats["diffuse_alpha_coverage"], dn_stats["diffuse_alpha_default0200"],
                dn_stats["normal_direct_resolved"], dn_stats["normal_direct_tga_shadowed"],
                dn_stats["normal_prog_resolved"],
            ))

    # ---- target collision & shadowing audit across ALL emitted passes (P2-15) ----------
    all_targets: Dict[str, List[str]] = {}
    for e in conversions:
        all_targets.setdefault(e["target"], []).append(e.get("source_stem", e.get("decl", "?")))
    target_collisions = [{"target": t, "sources": v} for t, v in all_targets.items() if len(v) > 1]
    source_overwrites: List[str] = []
    shadowing_by_kind: Dict[str, int] = {}
    shadowing_loose_or_pk4: List[str] = []
    for e in conversions:
        tgt_stem = strip_image_ext(e["target"])[0]
        if vfs.exists(tgt_stem, include_generated=False) is not None:
            source_overwrites.append(e["target"])
            k_name = str(e.get("kind", "unknown"))
            shadowing_by_kind[k_name] = shadowing_by_kind.get(k_name, 0) + 1
            if any(
                not (tier == TIER_LOOSE and vfs.is_generated_source(ri, desc))
                for (ri, tier, _, desc) in vfs.images.get(tgt_stem, ())
            ):
                shadowing_loose_or_pk4.append(e["target"])

    # ---- .mtr rewriting plan -----------------------------------------------------------
    mtr_out: List[Tuple[MtrDoc, bytes, int]] = []
    for d in docs:
        edits = _collect_doc_edits(
            d, repack_spec, repack_glass, repack_dn, metallic_mode,
            spec_key_to_path, glass_plans_by_doc.get(d.key, {}),
            baked_bump_paths, set(), white_has_metal,
        )
        if edits:
            new_text = apply_edits(d.text, edits)
            if new_text != d.text:
                mtr_out.append((d, new_text.encode("latin-1"), len(edits)))

    if not args.emit_mtr:
        if repack_spec and metal_splits:
            warn("--repack-spec planned %d metallic/dielectric stem splits (*_metal_rmao.png) without --emit-mtr: "
                 "the engine's _s -> _rmao redirect will NOT pick up *_metal_rmao.png without rewritten .mtr files; "
                 "pass --emit-mtr to apply them" % len(metal_splits))
        if mtr_out:
            warn("%d .mtr files have pending edits (spec/glass/bump) -- pass --emit-mtr to write them" % len(mtr_out))

    preserved_overrides: List[dict] = []
    if args.emit_mtr:
        override_roots = list(range(1, len(vfs.roots))) if args.in_place else list(range(len(vfs.roots)))
        preserved_overrides = find_pk4_override_mtrs(vfs, override_roots, mtr_out, in_place=args.in_place)
        if preserved_overrides:
            log("preserving %d higher-priority .pk4 override .mtr file(s): %s"
                % (len(preserved_overrides),
                   ", ".join("%s (%d decls)" % (o["rel"], len(o["overridden_decls"])) for o in preserved_overrides)))

    # ---- writes preflight --------------------------------------------------------------
    refusals = list(self_source_refusals)
    actions = []
    failures = []
    written_mtr = []
    written_overrides = []
    mtr_paths = []
    override_paths = []
    writer = None
    if write_mode or args.dry_run:
        if out_root:
            try:
                writer = SafeWriter(out_root, args.materialize_overlay, dry_run=args.dry_run)
            except RefusedError as e:
                refusals.append(str(e))
        if writer is not None:
            planned = [j["target"] for j in jobs]
            if args.emit_mtr:
                planned += [d.rel for d, _, _ in mtr_out]
                planned += [o["rel"] for o in preserved_overrides]
            pre = SafeWriter(out_root, args.materialize_overlay, dry_run=True)
            planned_out_paths: Dict[str, str] = {}
            for rel in planned:
                try:
                    planned_out_paths[rel] = pre.prepare_file(rel)
                except RefusedError as e:
                    if str(e) not in refusals:
                        refusals.append(str(e))
            # P1-4 strict safety checks:
            # 1) NEVER let a target image equal its own source
            # 2) Under --in-place, refuse overwriting existing non-manifest .tga/.png unless --force
            for j in jobs:
                out_p = planned_out_paths.get(j["target"])
                if out_p is None:
                    continue
                out_real = os.path.realpath(out_p)
                for sp in _job_loose_source_paths(j):
                    if os.path.realpath(sp) == out_real:
                        msg = "target %s equals its own source %s" % (j["target"], sp)
                        if msg not in refusals:
                            refusals.append(msg)
                if args.in_place and not force:
                    st_ex = _lstat(out_p)
                    if st_ex is not None and stat.S_ISREG(st_ex.st_mode) and out_p.lower().endswith(IMAGE_EXTS):
                        if not vfs.is_generated_path(0, j["target"]):
                            msg = (
                                "refusing to overwrite existing non-manifest image %s under --in-place; "
                                "pass --force to allow" % out_p
                            )
                            if msg not in refusals:
                                refusals.append(msg)
            if refusals:
                log("REFUSED: %d planned writes are unsafe; nothing was written" % len(refusals))
                for r_ in refusals[:20]:
                    log("  " + r_)
            else:
                for j in jobs:
                    j["out_path"] = writer.prepare_file(j["target"])
                if args.emit_mtr:
                    mtr_paths = [(d, writer.prepare_file(d.rel), data, n) for d, data, n in mtr_out]
                    override_paths = [(o, writer.prepare_file(o["rel"])) for o in preserved_overrides]
                actions = writer.actions

    # ---- execute texture jobs ----------------------------------------------------------
    run_jobs = (write_mode and not args.dry_run and not refusals) or args.probe_decode
    results = []
    if run_jobs and jobs:
        do_write = bool(write_mode and not args.dry_run and not refusals)
        payload = []
        for j in jobs:
            p = {k: v for k, v in j.items() if k != "entry"}
            p["out_root"] = out_root
            p["write"] = do_write
            p["compress_level"] = compress_level
            if j["kind"] == "spec_rmao":
                p["roughness_curve"] = roughness_curve
            payload.append(p)
        results = _run_jobs_parallel(payload, args.jobs, "repacking")
        for j, res in zip(jobs, results):
            j["entry"].update({k: v for k, v in res.items() if k not in ("target", "ok", "written", "kind")})
            if not res["ok"]:
                failures.append({"target": j["target"], "kind": j["kind"], "error": res.get("error")})
                warn("conversion failed for %s: %s" % (j["target"], res.get("error")))

    failed_targets = {f["target"] for f in failures}
    if args.emit_mtr and write_mode and not args.dry_run and not refusals:
        written_mtr_keys = set()
        for d, path, data, n in mtr_paths:
            if failed_targets:
                edits2 = _collect_doc_edits(
                    d, repack_spec, repack_glass, repack_dn, metallic_mode,
                    spec_key_to_path, glass_plans_by_doc.get(d.key, {}),
                    baked_bump_paths, failed_targets, white_has_metal,
                )
                data = apply_edits(d.text, edits2).encode("latin-1")
                if data == d.raw:
                    continue
            mode = 0o644
            st = _lstat(path)
            if st is not None and stat.S_ISREG(st.st_mode):
                mode = stat.S_IMODE(st.st_mode)
            write_file_nofollow(out_root, path, data, mode)
            written_mtr.append({"mtr": d.rel, "written": path, "edits": n})
            written_mtr_keys.add(d.key)
        for o, path in override_paths:
            if not any(k in written_mtr_keys for k in o["conflicting_keys"]):
                continue
            mode = 0o644
            st = _lstat(path)
            if st is not None and stat.S_ISREG(st.st_mode):
                mode = stat.S_IMODE(st.st_mode)
            write_file_nofollow(out_root, path, o["raw"], mode)
            written_overrides.append({
                "mtr": o["rel"], "origin": o["origin"], "written": path,
                "overridden_decls": o["overridden_decls"], "conflicting_mtrs": o["conflicting_mtrs"],
            })

    # P1-4: persist/merge tiny marker manifest in output root so re-runs never re-ingest outputs
    if write_mode and not args.dry_run and not refusals and writer is not None:
        written_outputs: Dict[str, dict] = {}
        for j, res in zip(jobs, results):
            if res.get("ok") and res.get("written"):
                meta_out = {
                    "kind": j["kind"],
                    "tool_tag": res.get("tool_tag") or j["kind"],
                    "source_stem": j["entry"].get("source_stem", j["entry"].get("decl", "")),
                }
                if j["kind"] == "spec_rmao":
                    meta_out["is_metal"] = bool(j.get("is_metal", False))
                    meta_out["roughness_curve"] = str(res.get("roughness_curve") or j.get("roughness_curve") or roughness_curve)
                written_outputs[norm_key(j["target"])] = meta_out
        written_mtr_rels = [m["mtr"] for m in written_mtr] + [o["mtr"] for o in written_overrides]
        if written_outputs or written_mtr_rels:
            save_overlay_manifest(out_root, writer, written_outputs, written_mtr_rels)

    # ---- report ------------------------------------------------------------------------
    by_kind_ok: Dict[str, int] = {}
    for r in results:
        if r["ok"]:
            by_kind_ok[r["kind"]] = by_kind_ok.get(r["kind"], 0) + 1

    summary = {
        "modes": {
            "spec": repack_spec, "glass": repack_glass, "diffuse_normals": repack_dn,
            "metallic": metallic_mode, "roughness_curve": roughness_curve,
        },
        "mtr_files_scanned": len(docs),
        "mtr_files_with_changes": len(mtr_out),
        "mtr_files_written": len(written_mtr),
        "mtr_overrides_preserved": len(preserved_overrides),
        "mtr_overrides_written": len(written_overrides),
        "spec_refs": counts,
        "spec_metal_refs": metal_decl_count,
        "spec_dielectric_refs": dielectric_decl_count,
        "spec_char_monster_forced_dielectric": cm_forced_dielectric_count,
        "unique_spec_targets": len(spec_keys),
        "metal_dielectric_stem_splits": len(metal_splits),
        "resolved_spec_sources": len([e for e in conversions if e.get("kind") == "spec_rmao" and e.get("source_stem") != "_white"]),
        "resolved_by_tier": tier_counts,
        "reused_existing_rmao": len(reused),
        "missing_spec_sources": len(missing),
        "missing_spec_refs": sum(len(m["refs"]) for m in missing),
        "rune_decals_default_rmao": counts["translucent_same_as_diffuse"],
        "rune_decals_blackfloor_planned": len(rune_entries),
        "rune_decals_protected_skipped": rune_protected_skipped,
        "glass_decls_rewritten": sum(len(v) for v in glass_plans_by_doc.values()),
        "glass_textures_planned": 0,
        "diffuse_normal_stats": dn_stats,
        "skipped_already_generated": skipped_already_generated,
        "collision_renames": len(collision_moves),
        "target_collisions": len(target_collisions),
        "targets_shadowing_existing_files": len(source_overwrites),
        "targets_shadowing_existing_by_kind": shadowing_by_kind,
        "targets_shadowing_loose_or_pk4_images": len(shadowing_loose_or_pk4),
        "total_jobs_planned": len(jobs),
        "textures_converted": sum(1 for r in results if r["ok"]),
        "textures_converted_by_kind": by_kind_ok,
        "conversion_failures": len(failures),
        "refusals": len(refusals),
        "elapsed_s": round(time.time() - t0, 2),
    }
    log("")
    log("=== summary%s ===" % (" (dry run)" if args.dry_run else ""))
    for k, v in summary.items():
        if isinstance(v, dict):
            log("  %-36s %s" % (k, ", ".join("%s=%s" % kv for kv in v.items())))
        else:
            log("  %-36s %s" % (k, v))
    if missing:
        log("  (first missing spec: %s)" % ", ".join(m["stem"] for m in missing[:5]))

    manifest = {
        "tool": "convert_legacy_spec_to_rmao.py",
        "version": TOOL_VERSION,
        "created": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "args": {k: v for k, v in vars(args).items()},
        "roots": [game_dir] + base_dirs,
        "out_root": out_root,
        "dry_run": bool(args.dry_run),
        "math": {
            "spec_formula": (
                "cal_pbr: s=clamp(1.6*lum,0,1); R=clamp(0.92-0.64*s^0.85,0.28,0.96); "
                "G=round(clamp(2*lum,0,1)*0.85*255) if metal else 0; B=255"
                if roughness_curve == "cal_pbr" else
                "gain=%s power=%s R_range=[%s,%s]; G=round(clamp(2*lum,0,1)*0.85*255) if metal else 0; B=255"
                % _spec_roughness_params(roughness_curve)
            ),
            "roughness_curve": roughness_curve,
            "metallic_mode": metallic_mode,
            "glass_default_base_spec": GLASS_DEFAULT_BASE_SPEC,
            "diffuse_usm_amount": diffuse_usm,
            "normal_usm_amount": normal_usm,
            "normal_depth_scale": normal_depth,
            "normal_min_nz": NORMAL_MIN_NZ,
            "usm_sigma": usm_sigma,
        },
        "summary": summary,
        "conversions": conversions,
        "metal_dielectric_stem_splits": metal_splits,
        "reused_existing_rmao": reused,
        "missing_sources": missing,
        "collision_renames": collision_moves,
        "target_collisions": target_collisions,
        "already_rmao_refs": by_class["already_rmao"],
        "translucent_same_as_diffuse_refs": by_class["translucent_same_as_diffuse"],
        "intrinsic_rewrites": {
            "_black->_defaultRmao": by_class["intrinsic_black"],
            "_white->" + WHITE_TARGET_STEM: by_class["intrinsic_white"],
            "keep": by_class["intrinsic_keep"],
        },
        "unhandled_intrinsics": by_class["intrinsic_unknown"],
        "image_programs_skipped": by_class["image_program"],
        "bad_tokens": by_class["bad_token"],
        "mtr_changes": [{"mtr": d.rel, "origin": d.origin, "edits": n} for d, _, n in mtr_out],
        "mtr_written": written_mtr,
        "mtr_overrides_preserved": [
            {"mtr": o["rel"], "origin": o["origin"], "overridden_decls": o["overridden_decls"],
             "conflicting_mtrs": o["conflicting_mtrs"]}
            for o in preserved_overrides
        ],
        "mtr_overrides_written": written_overrides,
        "fs_actions": actions,
        "refusals": refusals,
        "failures": failures,
    }
    if args.manifest:
        _write_manifest(args.manifest, manifest, out_root, args)
    if refusals:
        return 3
    if failures or target_collisions:
        return 1
    return 0


def _write_manifest(path: str, manifest: dict, out_root: Optional[str], args) -> None:
    path = os.path.abspath(path)
    data = (json.dumps(manifest, indent=1, sort_keys=False, default=str) + "\n").encode("utf-8")
    if args.dry_run and out_root and os.path.commonpath([path, out_root]) == out_root:
        log("dry run: manifest would be written to %s (printing location only)" % path)
        return
    if out_root and os.path.commonpath([path, os.path.abspath(out_root)]) == os.path.abspath(out_root):
        w = SafeWriter(out_root, args.materialize_overlay, dry_run=False)
        p = w.prepare_file(os.path.relpath(path, out_root).replace(os.sep, "/"))
        write_file_nofollow(out_root, p, data)
    else:
        d = os.path.dirname(path)
        os.makedirs(d, exist_ok=True)
        st = _lstat(path)
        if st is not None and stat.S_ISLNK(st.st_mode):
            raise RefusedError("manifest path %s is a symlink" % path)
        write_file_nofollow(d, path, data)
    log("manifest written: %s" % path)


# ----------------------------------------------------------------------------------------
# --verify
# ----------------------------------------------------------------------------------------
def run_verify(args) -> int:
    roots = []
    if args.out_dir:
        roots.append(os.path.abspath(args.out_dir))
    roots.append(os.path.abspath(args.game_dir))
    roots += [os.path.abspath(b) for b in (args.base_dir or [])]
    log("verify: indexing %s" % ", ".join(roots))
    vfs = VFS(roots, skip_dirs=CLEAN_SOURCE_SKIP_DIRS)
    scan = [0, 1] if args.out_dir else [0]
    docs = load_mtr_docs(vfs, scan, include_packed=not args.loose_mtr_only)
    fails, allowed_missing, warnings_ = [], [], []
    ok = 0
    exist_cache: Dict[str, bool] = {}

    def exists(stem):
        if stem not in exist_cache:
            exist_cache[stem] = vfs.exists(stem) is not None
        return exist_cache[stem]

    for d in docs:
        for r in d.refs:
            decl = d.decls[r.decl_index] if 0 <= r.decl_index < len(d.decls) else None
            loc = ref_location(d, r)
            if r.bad_token or r.img is None:
                fails.append(dict(loc, reason="unparseable specular stage/token" + (": " + r.note if r.note else "")))
                continue
            if r.is_program:
                fails.append(dict(loc, reason="image program in a specular stage (not convertible)"))
                continue
            stem, _ = normalize_image(r.img)
            legacy_kw = not r.rmao_keyword
            if stem.startswith("_"):
                if stem in VERIFY_OK_INTRINSICS:
                    ok += 1
                    if legacy_kw:
                        warnings_.append(dict(loc, reason="legacy keyword on an RMAO intrinsic"))
                else:
                    fails.append(dict(loc, reason="intrinsic %s is not an RMAO image" % r.img))
                continue
            rmao_name = is_already_rmao_stem(stem)
            if decl is not None and is_character_or_monster_decl(decl.name, stem) and "_metal_rmao" in stem:
                fails.append(dict(loc, reason="character/monster decl points to _metal_rmao (must be dielectric)"))
                continue
            if legacy_kw and not rmao_name:
                if exists(stem):
                    fails.append(dict(loc, reason="legacy specular image (not _rmao/_rmaod)"))
                elif args.allow_missing:
                    allowed_missing.append(loc)
                else:
                    fails.append(dict(loc, reason="legacy specular image is missing (unshipped)"))
                continue
            if not exists(stem):
                if args.allow_missing:
                    allowed_missing.append(loc)
                else:
                    fails.append(dict(loc, reason="RMAO image missing"))
                continue
            ok += 1
            if legacy_kw:
                warnings_.append(dict(loc, reason="legacy keyword with an _rmao image"))
    log("verify: %d .mtr files, %d specular refs OK, %d failures, %d allowed-missing, %d warnings"
        % (len(docs), ok, len(fails), len(allowed_missing), len(warnings_)))
    show = fails if is_verbose() else fails[:40]
    for f in show:
        log("  FAIL %s:%d [%s %s] %s" % (f["mtr"], f["line"], f["keyword"], f["image"], f["reason"]))
    if len(show) < len(fails):
        log("  ... %d more (use --verbose)" % (len(fails) - len(show)))
    if allowed_missing:
        uniq = sorted(set(normalize_image(m["image"])[0] for m in allowed_missing))
        log("  allowed missing (unshipped) images: %d refs, %d unique stems" % (len(allowed_missing), len(uniq)))
    if args.manifest:
        rep = {"tool": "convert_legacy_spec_to_rmao.py --verify", "roots": roots, "ok": ok, "failures": fails,
               "allowed_missing": allowed_missing, "warnings": warnings_}
        p = os.path.abspath(args.manifest)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        write_file_nofollow(os.path.dirname(p), p, (json.dumps(rep, indent=1) + "\n").encode())
        log("verify report written: %s" % p)
    return 1 if fails else 0


# ========================================================================================
# main
# ========================================================================================
def build_arg_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        description="Doom 3 / RBDOOM-3-BFG PBR Asset Repacker (2x spec->RMAO, glass SSR, diffuse+normal).",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=get_cli_doc().split("Typical use")[0],
    )
    ap.add_argument("--game-dir", help="primary asset tree to scan (materials/*.mtr + images)")
    ap.add_argument("--base-dir", action="append", default=[],
                    help="additional VFS image search root, searched after --game-dir (repeatable)")
    ap.add_argument("--out-dir", help="non-destructive overlay output dir (textures/, models/, materials/)")
    ap.add_argument("--in-place", action="store_true", help="write into --game-dir itself (explicit opt-in)")
    ap.add_argument("--force", action="store_true",
                    help="with --in-place: allow overwriting existing non-manifest .tga/.png files "
                         "(still refuses target == source)")
    ap.add_argument("--materialize-overlay", action="store_true",
                    help="replace symlinked dirs under the output root with real dirs of child symlinks and "
                         "unlink symlinked targets before writing (link targets are never mutated)")
    ap.add_argument("--emit-mtr", action="store_true",
                    help="write rewritten .mtr files (and preserve higher-priority .pk4 materials/_*.mtr overrides)")

    # Repack stage selectors
    ap.add_argument("--all", action="store_true",
                    help="enable --repack-spec, --repack-glass, and --repack-diffuse-normals")
    ap.add_argument("--repack-spec", action="store_true",
                    help="repack legacy specular maps to RMAO (direct 2x + Def D metal + rune decal fix)")
    ap.add_argument("--repack-glass", action="store_true",
                    help="mark eligible generic-cubemap translucent glass materials with 'glass' and 'ssr' (preserving retail alpha/reflect/filter stages)")
    ap.add_argument("--repack-diffuse-normals", action="store_true",
                    help="repack legacy diffuse (+15%% alpha-safe USM) & normal maps (+15%% USM +15%% depth + prebaked programs)")

    # Metallic & roughness curve control
    metal_grp = ap.add_mutually_exclusive_group()
    metal_grp.add_argument("--no-metallic", dest="no_metallic", action="store_true", default=None,
                           help="force G = 0 dielectric everywhere (default)")
    metal_grp.add_argument("--with-metallic", dest="no_metallic", action="store_false", default=argparse.SUPPRESS,
                           help="enable Def D metallic classification + strict char/monster dielectric override")
    ap.add_argument("--metallic-mode", choices=("auto", "none"), default="none",
                    help="metallic classification mode: none (pure dielectric PBR, default) or auto (Def D + char/monster override)")
    ap.add_argument("--roughness-curve", choices=SPEC_ROUGHNESS_CURVES, default=DEFAULT_ROUGHNESS_CURVE,
                    help="specular luminance -> RMAO.r roughness preset (default cal_pbr): "
                         "linear_2x=(1-2s), sq_2x=(1-2s)^2, linear_35x=(1-3.5s), sq_25x=(1-2.5s)^2, sq_3x=(1-3s)^2, "
                         "cal_pbr=clamp(0.92-0.64*(1.6*lum)^0.85,0.28,0.96)")
    ap.add_argument("--metal-ramp", type=float, default=0.3,
                    help="deprecated compatibility flag (ignored by direct 2x spec->RMAO formula)")

    # Diffuse / Normal DSP knobs
    ap.add_argument("--diffuse-usm-amount", type=float, default=0.15, help="diffuse unsharp mask strength (default 0.15)")
    ap.add_argument("--normal-usm-amount", type=float, default=0.15, help="normal map unsharp mask strength (default 0.15)")
    ap.add_argument("--normal-depth-scale", type=float, default=1.15, help="normal map XY slope scale (default 1.15)")
    ap.add_argument("--usm-sigma", type=float, default=1.0, help="Gaussian sigma for unsharp mask (default 1.0)")
    ap.add_argument("--png-compress-level", type=int, default=3, help="zlib PNG compression level 0..9 (default 3)")

    ap.add_argument("--manifest", help="write a JSON manifest / verify report here")
    ap.add_argument("--verify", action="store_true", help="verify-only mode: check every active specular ref")
    ap.add_argument("--allow-missing", action="store_true", help="--verify: report but do not fail on missing images")
    ap.add_argument("--dry-run", action="store_true", help="plan and report, write nothing")
    ap.add_argument("--probe-decode", action="store_true",
                    help="with --dry-run: also decode + convert every source in memory (no writes)")
    ap.add_argument("--loose-mtr-only", action="store_true",
                    help="ignore materials/*.mtr that exist only inside .pk4 / .resources of --game-dir")
    ap.add_argument("--workers", "--jobs", dest="jobs", type=int, default=max(1, min(16, os.cpu_count() or 1)),
                    help="worker processes for parallel repacking (default min(16, cpu_count))")
    ap.add_argument("--self-test", action="store_true", help="run the built-in test-suite")
    ap.add_argument("--verbose", "-v", action="store_true")
    return ap

