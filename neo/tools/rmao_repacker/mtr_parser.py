from __future__ import annotations

import bisect
import hashlib
import os
import re
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence, Set, Tuple

from .constants import *
from .vfs import TIER_LOOSE, VFS, norm_key, read_source, strip_image_ext

# ========================================================================================
# 4. comment / quote faithful .mtr lexer + full material / stage parser + surgical rewriter
# ========================================================================================
TOKEN_RE = re.compile(
    r"""(?P<ws>[ \t\r\n\v\f]+)
      | (?P<lc>//[^\n]*)
      | (?P<bc>/\*.*?(?:\*/|\Z))
      | (?P<str>"[^"\n]*(?:"|(?=\n)|\Z))
      | (?P<punct>[{}(),;])
      | (?P<word>(?:[^ \t\r\n\v\f{}(),;"/]|/(?![/*]))+)
    """, re.S | re.X)
LEXER_NAME_RE = re.compile(r"^[A-Za-z_/\\.][A-Za-z0-9_/\\:.-]*$")


@dataclass
class Tok:
    kind: str     # word | str | punct
    start: int
    end: int
    line: int
    text: str

    @property
    def value(self) -> str:
        if self.kind == "str":
            inner_end = self.end - 1 if (self.end - self.start >= 2 and self.text.endswith('"')) else self.end
            return self.text[1:inner_end - self.start] if inner_end > self.start else ""
        return self.text

    @property
    def value_span(self) -> Tuple[int, int]:
        if self.kind == "str":
            inner_end = self.end - 1 if (self.end - self.start >= 2 and self.text.endswith('"')) else self.end
            return self.start + 1, inner_end
        return self.start, self.end


def tokenize(text: str) -> List[Tok]:
    nl = [m.start() for m in re.finditer("\n", text)]
    toks = []
    for m in TOKEN_RE.finditer(text):
        k = m.lastgroup
        if k in ("ws", "lc", "bc"):
            continue
        s = m.start()
        toks.append(Tok(k, s, m.end(), bisect.bisect_right(nl, s - 1) + 1, m.group()))
    return toks


@dataclass
class ImageOperand:
    is_program: bool = False
    bad_token: bool = False
    img: Optional[str] = None          # plain image path OR program head name
    span: Optional[Tuple[int, int]] = None
    line: int = 0
    prog_func: str = ""                # e.g. "addnormals", "heightmap", "makealpha"
    prog_key: str = ""                 # canonical bimage key e.g. "addnormals/a/heightmap/b/5"
    leaves: List[Tuple[str, str]] = field(default_factory=list)  # [(func_ctx, leaf_stem)]
    end_index: int = 0                 # token index immediately after this operand


@dataclass
class SpecRef:
    form: str                       # shorthand | shorthand2 | stage
    keyword: str                    # original keyword text ( specularMap, rmaomap, ... )
    kw_span: Tuple[int, int]
    line: int
    img: Optional[str] = None       # image token value ( None = missing )
    img_span: Optional[Tuple[int, int]] = None
    img_line: int = 0
    is_program: bool = False
    bad_token: bool = False
    rmao_keyword: bool = False      # already rmaomap / pbrmap / blend rmaomap
    stage_line: int = 0
    note: str = ""
    decl_index: int = -1            # index into MtrDoc.decls


@dataclass
class MapRef:
    role: str                       # diffuse | bump
    form: str                       # shorthand | stage
    keyword: str
    kw_span: Tuple[int, int]
    line: int
    operand: ImageOperand
    decl_index: int = -1
    stage_index: int = -1


@dataclass
class MtrStage:
    index: int
    open_pos: int                   # char offset of '{'
    close_pos: int                  # char offset of '}'
    line: int
    tokens: List[Tok]
    blend: Optional[str] = None
    blend_custom: Optional[Tuple[str, str]] = None
    map_op: Optional[ImageOperand] = None
    cubemap: Optional[str] = None
    texgen: Optional[str] = None
    has_maskcolor: bool = False
    has_maskalpha: bool = False
    has_alphatest: bool = False
    vertex_color_kw: Optional[str] = None
    has_colored: bool = False
    has_tex_xform: bool = False
    program: Optional[str] = None
    if_clause: Optional[str] = None


@dataclass
class MtrDecl:
    index: int
    dtype: str                      # material | table | ...
    name: str                       # lowercased / normalized
    orig_name: str
    open_pos: int                   # char offset of '{'
    close_pos: int                  # char offset of '}'
    line: int
    top_keywords: Set[str] = field(default_factory=set)
    stages: List[MtrStage] = field(default_factory=list)
    spec_refs: List[SpecRef] = field(default_factory=list)
    diffuse_refs: List[MapRef] = field(default_factory=list)
    bump_refs: List[MapRef] = field(default_factory=list)
    all_prog_leaves: List[Tuple[str, str]] = field(default_factory=list)
    repack_markers: Set[str] = field(default_factory=set)
    marker_span: Optional[Tuple[int, int]] = None

    @property
    def has_spec_marker(self) -> bool:
        return MARKER_SPEC in self.repack_markers

    @property
    def has_glass_marker(self) -> bool:
        return MARKER_GLASS in self.repack_markers

    @property
    def has_bump_marker(self) -> bool:
        return MARKER_BUMP in self.repack_markers

    @property
    def surftypes(self) -> Set[str]:
        return self.top_keywords & ALL_SURFTYPES

    @property
    def has_translucent(self) -> bool:
        return "translucent" in self.top_keywords

    @property
    def has_decal_macro(self) -> bool:
        return "decal_macro" in self.top_keywords

    @property
    def has_spectrum(self) -> bool:
        return "spectrum" in self.top_keywords

    @property
    def has_ppr(self) -> bool:
        return "ppr" in self.top_keywords

    @property
    def has_ssr(self) -> bool:
        return "ssr" in self.top_keywords

    @property
    def has_glass_kw(self) -> bool:
        return "glass" in self.top_keywords

    @property
    def has_refract(self) -> bool:
        if "transmission" in self.top_keywords:
            return True
        return any((st.program or "").lower().startswith("refract") for st in self.stages)

    @property
    def has_alphatest(self) -> bool:
        return any(st.has_alphatest for st in self.stages)

    @property
    def has_bump(self) -> bool:
        return len(self.bump_refs) > 0

    @property
    def diffuse_stems(self) -> Set[str]:
        out: Set[str] = set()
        for mr in self.diffuse_refs:
            if not mr.operand.is_program and not mr.operand.bad_token and mr.operand.img:
                out.add(normalize_image(mr.operand.img)[0])
        return out


def _canonicalize_prog_tokens(prog_toks: List[Tok]) -> str:
    """Match ImageManager.cpp:424-429 + BinaryImage.cpp:1947-1954 image-program bimage key."""
    parts = []
    for t in prog_toks:
        if t.kind == "punct":
            if t.text in ("(", ","):
                parts.append("/")
            elif t.text == ")":
                continue
            else:
                parts.append(t.text)
        else:
            v = t.value.replace("\\", "/").lower()
            for ext in (".tga", ".jpg", ".jpeg", ".png", ".exr", ".hdr"):
                if ext in v:
                    v = v.replace(ext, "")
            v = v.replace("(", "/").replace(",", "/").replace(")", "").replace(" ", "")
            parts.append(v)
    return "".join(parts)


def _extract_prog_leaves(prog_toks: List[Tok]) -> List[Tuple[str, str]]:
    """Extract (enclosing_func, leaf_stem) pairs from a balanced image-program token slice."""
    leaves: List[Tuple[str, str]] = []
    func_stack: List[str] = []
    i = 0
    n = len(prog_toks)
    while i < n:
        t = prog_toks[i]
        if t.kind == "punct":
            if t.text == ")" and func_stack:
                func_stack.pop()
            i += 1
            continue
        if i + 1 < n and prog_toks[i + 1].kind == "punct" and prog_toks[i + 1].text == "(":
            func_stack.append(t.value.lower())
            i += 2
            continue
        # Leaf argument (ignore plain numeric scale arguments like "5" or ".5" or "-2")
        val = t.value.strip()
        if val and not re.match(r"^[+-]?(?:\d+\.?\d*|\.\d+)$", val):
            stem, _ = normalize_image(val)
            ctx = func_stack[-1] if func_stack else ""
            if stem and not stem.startswith("_"):
                leaves.append((ctx, stem))
        i += 1
    return leaves


def _parse_image_operand_full(toks: List[Tok], j: int, stop_at: Optional[int] = None) -> ImageOperand:
    """Parse a plain image token OR a balanced image-program expression starting at toks[j]."""
    limit = len(toks) if stop_at is None else min(len(toks), stop_at)
    if j >= limit or toks[j].kind == "punct":
        return ImageOperand(bad_token=True, end_index=j)
    t = toks[j]
    # Balanced image program: func( ... )
    if j + 1 < limit and toks[j + 1].kind == "punct" and toks[j + 1].text == "(":
        depth = 0
        k = j + 1
        while k < limit:
            tk = toks[k]
            if tk.kind == "punct" and tk.text == "(":
                depth += 1
            elif tk.kind == "punct" and tk.text == ")":
                depth -= 1
                if depth == 0:
                    prog_toks = toks[j:k + 1]
                    return ImageOperand(
                        is_program=True,
                        bad_token=False,
                        img=t.value,
                        span=(t.start, tk.end),
                        line=t.line,
                        prog_func=t.value.lower(),
                        prog_key=_canonicalize_prog_tokens(prog_toks),
                        leaves=_extract_prog_leaves(prog_toks),
                        end_index=k + 1,
                    )
            elif tk.kind == "punct" and tk.text in ("{", "}"):
                return ImageOperand(is_program=True, bad_token=True, img=t.value,
                                    span=t.value_span, line=t.line, prog_func=t.value.lower(), end_index=k)
            k += 1
        return ImageOperand(is_program=True, bad_token=True, img=t.value,
                            span=t.value_span, line=t.line, prog_func=t.value.lower(), end_index=limit)
    if "(" in t.value or ")" in t.value:
        return ImageOperand(is_program=True, bad_token=False, img=t.value,
                            span=t.value_span, line=t.line, prog_func=t.value.split("(", 1)[0].lower(),
                            end_index=j + 1)
    if t.kind == "word" and not LEXER_NAME_RE.match(t.value):
        return ImageOperand(bad_token=True, img=t.value, span=t.value_span, line=t.line, end_index=j + 1)
    if t.kind == "str" and (t.value.strip() == "" or any(ch.isspace() for ch in t.value)):
        return ImageOperand(bad_token=True, img=t.value, span=t.value_span, line=t.line, end_index=j + 1)
    return ImageOperand(is_program=False, bad_token=False, img=t.value,
                        span=t.value_span, line=t.line, end_index=j + 1)


def _extract_if_clause(text: str, toks: List[Tok], idxs: List[int]) -> Optional[str]:
    """If a stage begins with `if ( ... )` or `if parm`, extract its exact source text."""
    for k, ti in enumerate(idxs):
        t = toks[ti]
        if t.kind == "word" and t.text.lower() == "if" and k + 1 < len(idxs):
            nxt = toks[idxs[k + 1]]
            if nxt.kind == "punct" and nxt.text == "(":
                depth = 0
                for m in range(k + 1, len(idxs)):
                    tm = toks[idxs[m]]
                    if tm.kind == "punct" and tm.text == "(":
                        depth += 1
                    elif tm.kind == "punct" and tm.text == ")":
                        depth -= 1
                        if depth == 0:
                            return text[t.start:tm.end]
            else:
                return text[t.start:nxt.end]
            break
    return None


def _process_stage_full(
    text: str,
    toks: List[Tok],
    idxs: List[int],
    open_tok: Tok,
    close_tok: Tok,
    decl: MtrDecl,
    refs: List[SpecRef],
    warnings: List[str],
) -> MtrStage:
    st_toks = [toks[ti] for ti in idxs]
    st = MtrStage(
        index=len(decl.stages),
        open_pos=open_tok.start,
        close_pos=close_tok.start,
        line=open_tok.line,
        tokens=st_toks,
        if_clause=_extract_if_clause(text, toks, idxs),
    )
    blend_tok = None
    blend_kind = None
    maps: List[Tuple[int, ImageOperand]] = []
    stage_end_ti = idxs[-1] + 1 if idxs else open_tok.start
    k = 0
    m_len = len(idxs)
    while k < m_len:
        ti = idxs[k]
        t = toks[ti]
        if t.kind != "word":
            k += 1
            continue
        low = t.text.lower()
        if low == "blend" and k + 1 < m_len:
            nt = toks[idxs[k + 1]]
            if nt.kind == "word":
                nlow = nt.text.lower()
                if (k + 3 < m_len and toks[idxs[k + 2]].kind == "punct" and toks[idxs[k + 2]].text == ","
                        and toks[idxs[k + 3]].kind == "word"):
                    st.blend = "custom"
                    st.blend_custom = (nlow, toks[idxs[k + 3]].text.lower())
                    if st.blend_custom == ("gl_dst_color", "gl_zero"):
                        st.blend = "filter"
                    elif st.blend_custom == ("gl_one", "gl_one"):
                        st.blend = "add"
                    k += 4
                    continue
                st.blend = nlow
                if nlow in ({BLEND_SPEC_LEGACY} | BLEND_SPEC_RMAO):
                    blend_tok = nt
                    blend_kind = "spec"
                elif nlow in BLEND_DIFFUSE:
                    blend_tok = nt
                    blend_kind = "diffuse"
                elif nlow in BLEND_BUMP:
                    blend_tok = nt
                    blend_kind = "bump"
                k += 2
                continue
        elif low == "map" and k + 1 < m_len:
            op = _parse_image_operand_full(toks, idxs[k + 1], stop_at=stage_end_ti)
            maps.append((k, op))
            if op.is_program and op.leaves:
                decl.all_prog_leaves.extend(op.leaves)
            # advance k past operand tokens
            while k + 1 < m_len and idxs[k + 1] < op.end_index:
                k += 1
            k += 1
            continue
        elif low in ("cubemap", "cameracubemap", "cubemapsingle", "equirectangularmap") and k + 1 < m_len:
            st.cubemap = toks[idxs[k + 1]].value
            k += 2
            continue
        elif low == "texgen" and k + 1 < m_len:
            st.texgen = toks[idxs[k + 1]].value.lower()
            k += 2
            continue
        elif low == "maskcolor":
            st.has_maskcolor = True
        elif low == "maskalpha":
            st.has_maskalpha = True
        elif low == "alphatest":
            st.has_alphatest = True
        elif low == "vertexcolor":
            st.vertex_color_kw = "vertexColor"
        elif low == "inversevertexcolor":
            st.vertex_color_kw = "inverseVertexColor"
        elif low == "colored":
            st.has_colored = True
        elif low in STAGE_TEX_XFORM_KEYWORDS:
            st.has_tex_xform = True
        elif low in ("program", "fragmentprogram", "vertexprogram") and k + 1 < m_len:
            st.program = toks[idxs[k + 1]].value.lower()
            k += 2
            continue
        elif low == "fragmentmap" and k + 2 < m_len:
            op = _parse_image_operand_full(toks, idxs[k + 2], stop_at=stage_end_ti)
            if op.is_program and op.leaves:
                decl.all_prog_leaves.extend(op.leaves)
            while k + 1 < m_len and idxs[k + 1] < op.end_index:
                k += 1
            k += 1
            continue
        k += 1

    if maps:
        st.map_op = maps[-1][1]

    if blend_kind == "spec" and blend_tok is not None:
        r = SpecRef(
            form="stage",
            keyword=blend_tok.text,
            kw_span=(blend_tok.start, blend_tok.end),
            line=blend_tok.line,
            rmao_keyword=blend_tok.text.lower() in BLEND_SPEC_RMAO,
            stage_line=open_tok.line,
            decl_index=decl.index,
        )
        if not maps:
            r.bad_token = True
            r.note = "specular stage without a map"
        else:
            if len(maps) > 1:
                warnings.append("line %d: specular stage with %d 'map' keywords, the last one wins"
                                % (open_tok.line, len(maps)))
            op = maps[-1][1]
            r.img, r.img_span, r.img_line = op.img, op.span, op.line
            r.is_program, r.bad_token = op.is_program, op.bad_token
        refs.append(r)
        decl.spec_refs.append(r)
    elif blend_kind in ("diffuse", "bump") and blend_tok is not None and maps:
        op = maps[-1][1]
        mr = MapRef(
            role=blend_kind,
            form="stage",
            keyword=blend_tok.text,
            kw_span=(blend_tok.start, blend_tok.end),
            line=blend_tok.line,
            operand=op,
            decl_index=decl.index,
            stage_index=st.index,
        )
        if blend_kind == "diffuse":
            decl.diffuse_refs.append(mr)
        else:
            decl.bump_refs.append(mr)

    decl.stages.append(st)
    return st


DECL_TYPE_KEYWORDS = frozenset({
    "table", "material", "skin", "sound", "entitydef", "mapdef", "fx",
    "particle", "af", "pda", "email", "video", "audio", "modelexport",
})


def parse_mtr_full(text: str) -> Tuple[List[MtrDecl], List[SpecRef], List[str]]:
    """Parse a .mtr file into full MtrDecl objects + SpecRef list + warnings."""
    toks = tokenize(text)
    decls: List[MtrDecl] = []
    refs: List[SpecRef] = []
    warnings: List[str] = []
    depth = 0
    header_buf: List[Tok] = []
    cur_decl: Optional[MtrDecl] = None
    stage_idxs: Optional[List[int]] = None
    stage_open_tok: Optional[Tok] = None
    i = 0
    n = len(toks)
    while i < n:
        t = toks[i]
        if t.kind == "punct" and t.text == "{":
            if depth == 0:
                words = [x for x in header_buf if x.kind in ("word", "str")]
                if len(words) >= 2 and words[-2].value.lower() in DECL_TYPE_KEYWORDS:
                    dtype = words[-2].value.lower()
                    orig_name = words[-1].value
                elif len(words) >= 1:
                    dtype = "material"
                    orig_name = words[-1].value
                else:
                    dtype = "material"
                    orig_name = ""
                cur_decl = MtrDecl(
                    index=len(decls),
                    dtype=dtype,
                    name=norm_key(orig_name),
                    orig_name=orig_name,
                    open_pos=t.start,
                    close_pos=t.start,
                    line=t.line,
                )
                decls.append(cur_decl)
                header_buf = []
            elif depth == 1:
                stage_idxs = []
                stage_open_tok = t
            depth += 1
            i += 1
            continue
        if t.kind == "punct" and t.text == "}":
            if depth == 2 and stage_idxs is not None and stage_open_tok is not None and cur_decl is not None:
                if cur_decl.dtype == "material":
                    _process_stage_full(text, toks, stage_idxs, stage_open_tok, t, cur_decl, refs, warnings)
                stage_idxs = None
                stage_open_tok = None
            elif depth == 1 and cur_decl is not None:
                cur_decl.close_pos = t.start
                if cur_decl.dtype == "material":
                    body = text[cur_decl.open_pos:cur_decl.close_pos]
                    for mm in MTR_MARKER_RE.finditer(body):
                        if cur_decl.marker_span is None:
                            cur_decl.marker_span = (cur_decl.open_pos + mm.start(), cur_decl.open_pos + mm.end())
                        for tag in re.split(r"[\s,]+", mm.group(1).strip()):
                            if tag:
                                cur_decl.repack_markers.add(tag.lower())
                cur_decl = None
            depth = max(0, depth - 1)
            if depth == 0:
                header_buf = []
            i += 1
            continue
        if depth == 0:
            if t.kind == "punct":
                header_buf = []
            else:
                header_buf.append(t)
            i += 1
            continue
        if depth >= 2:
            if stage_idxs is not None:
                stage_idxs.append(i)
            i += 1
            continue
        # depth == 1 (top-level material keywords and shorthand map directives)
        if cur_decl is None or cur_decl.dtype != "material":
            i += 1
            continue
        if t.kind == "word":
            low = t.text.lower()
            if low in TOP_SKIP_LINE_DIRECTIVES:
                cur_decl.top_keywords.add(low)
                ln = t.line
                i += 1
                while i < n and toks[i].line == ln and not (toks[i].kind == "punct" and toks[i].text in ("{", "}")):
                    i += 1
                continue
            if low in LEGACY_SHORTHAND or low in RMAO_SHORTHAND:
                op = _parse_image_operand_full(toks, i + 1)
                r = SpecRef(
                    form="shorthand2" if low in SHORTHAND2 else "shorthand",
                    keyword=t.text,
                    kw_span=(t.start, t.end),
                    line=t.line,
                    img=op.img,
                    img_span=op.span,
                    img_line=op.line,
                    is_program=op.is_program,
                    bad_token=op.bad_token,
                    rmao_keyword=low in RMAO_SHORTHAND,
                    decl_index=cur_decl.index,
                )
                if op.is_program and op.leaves:
                    cur_decl.all_prog_leaves.extend(op.leaves)
                refs.append(r)
                cur_decl.spec_refs.append(r)
                i = op.end_index if op.end_index > i else i + 1
                continue
            if low in DIFFUSE_SHORTHAND:
                op = _parse_image_operand_full(toks, i + 1)
                if op.is_program and op.leaves:
                    cur_decl.all_prog_leaves.extend(op.leaves)
                cur_decl.diffuse_refs.append(MapRef(
                    role="diffuse", form="shorthand", keyword=t.text,
                    kw_span=(t.start, t.end), line=t.line, operand=op, decl_index=cur_decl.index,
                ))
                i = op.end_index if op.end_index > i else i + 1
                continue
            if low in BUMP_SHORTHAND:
                op = _parse_image_operand_full(toks, i + 1)
                if op.is_program and op.leaves:
                    cur_decl.all_prog_leaves.extend(op.leaves)
                cur_decl.bump_refs.append(MapRef(
                    role="bump", form="shorthand", keyword=t.text,
                    kw_span=(t.start, t.end), line=t.line, operand=op, decl_index=cur_decl.index,
                ))
                i = op.end_index if op.end_index > i else i + 1
                continue
            if low in TOP_ONE_ARG_DIRECTIVES:
                cur_decl.top_keywords.add(low)
                if low == "lightfalloffimage":
                    op = _parse_image_operand_full(toks, i + 1)
                    if op.is_program and op.leaves:
                        cur_decl.all_prog_leaves.extend(op.leaves)
                    i = op.end_index if op.end_index > i else i + 1
                elif low == "deform":
                    # deform <type> [optional expr tokens on same line]
                    ln = t.line
                    i += 1
                    while i < n and toks[i].line == ln and not (toks[i].kind == "punct" and toks[i].text in ("{", "}")):
                        i += 1
                else:
                    # skip 1 argument token (if not a brace)
                    if i + 1 < n and not (toks[i + 1].kind == "punct" and toks[i + 1].text in ("{", "}")):
                        i += 2
                    else:
                        i += 1
                continue
            cur_decl.top_keywords.add(low)
        i += 1
    if depth != 0:
        warnings.append("unbalanced braces at EOF (depth %d)" % depth)
    return decls, refs, warnings


def parse_mtr(text: str) -> Tuple[List[SpecRef], List[str]]:
    _, refs, warnings = parse_mtr_full(text)
    return refs, warnings


def parse_mtr_decls(text: str) -> set:
    """Extract canonical top-level (decl_type, decl_name) pairs defined in a .mtr file."""
    decls, _, _ = parse_mtr_full(text)
    out = set()
    for d in decls:
        if d.dtype != "modelexport" and d.name:
            out.add((d.dtype, d.name))
    return out


def apply_edits(text: str, edits: List[Tuple[int, int, str]]) -> str:
    # Combine multiple zero-width insertions at the exact same offset cleanly
    merged: List[Tuple[int, int, str]] = []
    for s, e, rep in sorted(edits, key=lambda x: (x[0], x[1])):
        if merged and s == e and merged[-1][0] == merged[-1][1] == s:
            prev_s, prev_e, prev_rep = merged[-1]
            merged[-1] = (prev_s, prev_e, prev_rep + rep)
        else:
            merged.append((s, e, rep))
    for a, b in zip(merged, merged[1:]):
        if a[1] > b[0]:
            raise ValueError("overlapping edits %r %r" % (a, b))
    out = []
    pos = 0
    for s, e, rep in merged:
        out.append(text[pos:s])
        out.append(rep)
        pos = e
    out.append(text[pos:])
    return "".join(out)


# ========================================================================================
# 5. classification + planning (Def D metallic, rune decals, glass, diffuse/normals)
# ========================================================================================
def normalize_image(img: str) -> Tuple[str, str]:
    """-> ( lowercase stem key, lowercase ext or '' )"""
    return strip_image_ext(norm_key(img.strip()))


def is_already_rmao_stem(stem: str) -> bool:
    base = stem.rsplit("/", 1)[-1]
    return base.endswith("_rmao") or base.endswith("_rmaod") or "_rmao" in base


def is_modern_or_test_path(path: str) -> bool:
    return path.startswith(MODERN_OR_TEST_PREFIXES)


def is_character_or_monster_decl(decl_name: str, spec_stem: str = "") -> bool:
    """Strict Character / Monster / Corpse / Gib check (neon1_materials_census.md §4.7).
    ALWAYS forces dielectric (G = 0), even if the .mtr declares `metal` or `ricochet`."""
    dn = decl_name.lower()
    st = spec_stem.lower()
    if dn in CHAR_MONSTER_EXACT_DECLS:
        return True
    if dn.startswith(CHAR_MONSTER_PREFIXES) or st.startswith(CHAR_MONSTER_PREFIXES):
        return True
    if dn.startswith("models/seneca/") and any(h in dn for h in SENECA_CHAR_HINTS):
        return True
    if st.startswith("models/seneca/") and any(h in st for h in SENECA_CHAR_HINTS):
        return True
    return False


def is_metallic_decl(decl: Optional[MtrDecl], spec_stem: str, metallic_mode: str = "auto") -> bool:
    """Def D metallic classification + strict Character/Monster dielectric override.

    Priority order:
      0. metallic_mode == "none" (--no-metallic) -> False
      1. Character / Monster / Corpse / Gib -> ALWAYS False (even with `metal`/`ricochet`)
      2. Explicit non-metal surftypes (stone/flesh/wood/cardboard/plastic/glass/liquid) -> False
      3. Hell / cave / rock / dirt / flesh / organic / decal paths (decl or spec_stem) -> False
      4. Modern/test paths -> False
      5. Explicit `metal` or `ricochet` keyword -> True
      6. SURFTYPE_NONE on UAC / industrial / weapon / item / mapobject paths -> True
      7. Otherwise -> False
    """
    if metallic_mode == "none" or decl is None:
        return False
    dn = decl.name
    st = spec_stem.lower()
    # 1. Strict Character / Monster / Corpse override
    if is_character_or_monster_decl(dn, st):
        return False
    # 2. Explicit non-metal surftypes
    if decl.top_keywords & NON_METAL_SURFTYPES:
        return False
    # 3. Strict non-metal organic / hell / cave / rock / dirt / decal paths
    if dn in NON_METAL_EXACT_DECLS or dn.startswith(NON_METAL_PATH_PREFIXES) or st.startswith(NON_METAL_PATH_PREFIXES):
        return False
    # 4. Modern/test paths
    if is_modern_or_test_path(dn) or is_modern_or_test_path(st):
        return False
    # 5. Explicit `metal` or `ricochet` keyword
    if decl.top_keywords & METAL_SURFTYPES:
        return True
    # 6. SURFTYPE_NONE on UAC / industrial / weapon / item / mapobject paths
    if not decl.surftypes:
        if dn.startswith(UAC_INDUSTRIAL_METAL_PREFIXES) or st.startswith(UAC_INDUSTRIAL_METAL_PREFIXES):
            return True
    return False


def is_translucent_same_as_diffuse_decal(decl: Optional[MtrDecl], spec_stem: str) -> bool:
    """True strictly for translucent `DECAL_MACRO` spectrum or additive black-background decals
    whose specularmap matches diffusemap / additive map (e.g. the 12 spectrum rune decals).
    Emits `rmaomap _defaultRmao` instead of a dielectric `*_rmao.png` (no F0=0.04 gray box!),
    while leaving non-rune translucent decals & webs (`urine_stain`, `glass_on_floor`, `pj_web`,
    `web1/2/4`, `web1nonsolid`) with their authored sheen."""
    if decl is None or not decl.has_translucent or decl.has_alphatest or decl.has_glass_kw:
        return False
    if not decl.has_decal_macro:
        return False
    if is_glass_repack_candidate(decl):
        return False
    # Case 1: spectrum DECAL_MACRO with specularmap == diffusemap
    if decl.has_spectrum and spec_stem in decl.diffuse_stems:
        return True
    # Case 2: additive black-background DECAL_MACRO with blend-add stage matching spec_stem
    for st in decl.stages:
        if st.blend == "add" and st.map_op and not st.map_op.is_program and not st.map_op.bad_token and st.map_op.img:
            if normalize_image(st.map_op.img)[0] == spec_stem:
                return True
    return False


def is_rune_blackfloor_candidate_decl(decl: MtrDecl) -> List[str]:
    """Return diffuse / additive texture stems on translucent DECAL_MACRO / spectrum rune decals
    that suffer from YCoCg black-floor lift or edge glow bleed."""
    if not decl.has_translucent or decl.has_alphatest or not decl.has_decal_macro:
        return []
    if is_modern_or_test_path(decl.name):
        return []
    # Skip multiplicative filter decals (dirty_frame, blood_drip1, splat*) whose bg is white/colored
    for st in decl.stages:
        if st.blend == "filter":
            return []
        if st.blend_custom in (("gl_dst_color", "gl_zero"), ("gl_zero", "gl_one_minus_src_color"),
                               ("gl_dst_color", "gl_src_color")):
            return []
    stems: List[str] = []
    if decl.has_spectrum:
        for mr in decl.diffuse_refs:
            if not mr.operand.is_program and not mr.operand.bad_token and mr.operand.img:
                s = normalize_image(mr.operand.img)[0]
                if not s.startswith("_"):
                    stems.append(s)
    for st in decl.stages:
        if st.blend == "add" and st.map_op and not st.map_op.is_program and not st.map_op.bad_token and st.map_op.img:
            s = normalize_image(st.map_op.img)[0]
            if not s.startswith("_") and (s.startswith(("textures/decals/", "textures/hell/"))
                                          or decl.name.startswith(("textures/decals/", "textures/hell/"))):
                stems.append(s)
    return stems


def is_glass_repack_candidate(decl: MtrDecl) -> bool:
    """True for eligible legacy translucent glass/window materials for `--repack-glass`.

    Includes:
      * Translucent materials with `glass` keyword OR `textures/glass/*` / `textures/d3exglass/*`
      * Translucent window/glass materials (path contains `glass`/`window`) with legacy
        `texgen reflect`, `maskcolor + makealpha`, or `blend filter` + `specularmap`
    Excludes:
      * Already-marked glass-v2 decls (P1-4 idempotency)
      * Decls whose reflect stage specifies a custom art-directed cubemap other than
        `env/gen2` or `env/bland` (P2-13, e.g. `redskyglass` `env/desert2`, `techglassadd`
        `env/sk7`, `hell/crystal1` `env/reactor`, etc.)
      * Materials using `ppr` or `program refract` / `transmission`
      * Pure warp/heatHaze-only materials with NO reflection, NO maskcolor, NO filter, NO spec
      * Modern PBR/test materials, decals, GUIs, lights, characters/monsters/viewmodels, opaque frames
    """
    if decl.dtype != "material" or not decl.has_translucent:
        return False
    if decl.has_glass_marker:
        return False
    if decl.has_ppr or decl.has_refract or decl.has_decal_macro or decl.has_alphatest:
        return False
    dn = decl.name
    if is_modern_or_test_path(dn):
        return False
    if dn.startswith(("gui/", "guis/", "lights/", "textures/decals/", "textures/decals2/",
                      "models/monsters/", "models/characters/", "models/viewmodels/",
                      "textures/particles/", "models/particles/")):
        return False
    if dn in ("keypadglass",):
        return False

    # P2-13: preserve art-directed custom cubemaps (anything other than generic env/gen2 or env/bland)
    for st in decl.stages:
        if st.texgen == "reflect" and st.cubemap:
            cm = norm_key(st.cubemap)
            if cm not in GLASS_GENERIC_CUBEMAPS:
                return False

    has_reflect = any(st.texgen == "reflect" for st in decl.stages)
    has_reflect2 = any(st.texgen == "reflect2" for st in decl.stages)
    has_maskcolor = any(st.has_maskcolor for st in decl.stages)
    has_filter = any(st.blend == "filter" for st in decl.stages)
    has_spec = len(decl.spec_refs) > 0
    has_legacy_spec = any(
        not r.rmao_keyword and not r.bad_token and not r.is_program
        and r.img is not None and not is_already_rmao_stem(normalize_image(r.img)[0])
        for r in decl.spec_refs
    )
    has_heathaze = any("heathaze" in (st.program or "") for st in decl.stages)

    # Already-upgraded reflect2-only glass with no maskcolor and no legacy spec -> skip
    if has_reflect2 and not has_reflect and not has_maskcolor and not has_legacy_spec:
        return False

    # Pure distortion/heatHaze-only glass with no reflections, no grime, no spec -> skip
    if has_heathaze and not has_reflect and not has_maskcolor and not has_filter and not has_spec:
        return False

    if decl.has_glass_kw or dn.startswith(("textures/glass/", "textures/d3exglass/")):
        # Skip pure unlit additive/diffuse-only glass strips that have no reflection, no maskcolor,
        # no filter, and no specular (e.g. add_glass1..3, floorglass, bglass01/02)
        if not has_reflect and not has_maskcolor and not has_filter and not has_spec:
            return False
        return True

    # Path-named translucent glass/window materials (e.g. mc_medglass, base_door/*glass*, act1glass3_dirt)
    if "glass" in dn or "window" in dn:
        if has_reflect or has_maskcolor or (has_filter and has_spec):
            return True
    return False


def classify_ref(r: SpecRef, decl: Optional[MtrDecl] = None) -> str:
    if r.bad_token or r.img is None:
        return "bad_token"
    if r.is_program:
        return "image_program"
    if r.rmao_keyword:
        return "rmao_keyword"
    stem, _ = normalize_image(r.img)
    if stem.startswith("_"):
        if stem == "_black":
            return "intrinsic_black"
        if stem == "_white":
            return "intrinsic_white"
        if stem in INTRINSIC_KEEP:
            return "intrinsic_keep"
        return "intrinsic_unknown"
    if is_already_rmao_stem(stem):
        return "already_rmao"
    if is_translucent_same_as_diffuse_decal(decl, stem):
        return "translucent_same_as_diffuse"
    return "convert"


def assign_targets(stems: Sequence[str]) -> Tuple[Dict[str, str], List[dict]]:
    """stem -> target stem ( no extension ). Returns ( mapping, collision_report )."""
    sset = set(stems)
    mapping: Dict[str, str] = {}
    for s in sorted(sset):
        if s.endswith("_s") and len(s.rsplit("/", 1)[-1]) > 2:
            mapping[s] = s[:-2] + "_rmao"
        elif (s + "_s") in sset:
            mapping[s] = s + "_spec_rmao"  # senetemp.mtr: dm_laser vs dm_laser_s
        else:
            mapping[s] = s + "_rmao"
    resolved: List[dict] = []
    # deterministic second pass for anything that still collides ( e.g. foo, foo_s, foo_spec )
    for _ in range(8):
        by_target: Dict[str, List[str]] = {}
        for s, t in mapping.items():
            by_target.setdefault(t, []).append(s)
        clashes = {t: sorted(v) for t, v in by_target.items() if len(v) > 1}
        if not clashes:
            break
        for t, srcs in sorted(clashes.items()):
            keep = sorted(srcs, key=lambda s: (not s.endswith("_s"), s))[0]
            n = 2
            for s in srcs:
                if s == keep:
                    continue
                taken = set(mapping.values())
                while True:
                    cand = "%s_spec%d_rmao" % (s, n)
                    n += 1
                    if cand not in taken:
                        break
                resolved.append({"target": t, "kept": keep, "moved": s, "new_target": cand})
                mapping[s] = cand
    final: Dict[str, List[str]] = {}
    for s, t in mapping.items():
        final.setdefault(t, []).append(s)
    remaining = [{"target": t, "sources": v} for t, v in final.items() if len(v) > 1]
    if remaining:
        raise RuntimeError("unresolvable target collisions: %r" % remaining[:5])
    return mapping, resolved


def assign_targets_with_metal_split(
    keys: Sequence[Tuple[str, bool]],
) -> Tuple[Dict[Tuple[str, bool], str], List[dict], List[dict]]:
    """Assign target stems for `(source_stem, is_metal)` pairs.

    If a `source_stem` appears in BOTH metallic and dielectric/character decls:
      * `(stem, False)` keeps the standard dielectric target `<base>_rmao`
      * `(stem, True)`  gets `<base>_metal_rmao`
    Returns `(mapping, collision_renames, metal_splits)`.
    """
    unique_stems = sorted({s for s, _ in keys})
    base_map, collision_renames = assign_targets(unique_stems)
    modes_by_stem: Dict[str, Set[bool]] = {}
    for s, m in keys:
        modes_by_stem.setdefault(s, set()).add(bool(m))

    mapping: Dict[Tuple[str, bool], str] = {}
    metal_splits: List[dict] = []
    taken: Set[str] = set()

    # First place non-split and dielectric targets
    for s in unique_stems:
        modes = modes_by_stem[s]
        bt = base_map[s]
        if len(modes) == 1:
            m = next(iter(modes))
            mapping[(s, m)] = bt
            taken.add(bt)
        else:
            mapping[(s, False)] = bt
            taken.add(bt)

    # Now place metallic half of split stems -> <prefix>_metal_rmao
    for s in unique_stems:
        modes = modes_by_stem[s]
        if len(modes) < 2:
            continue
        bt = base_map[s]
        prefix = bt[:-5] if bt.endswith("_rmao") else bt
        cand = prefix + "_metal_rmao"
        n = 2
        while cand in taken:
            cand = "%s_metal%d_rmao" % (prefix, n)
            n += 1
        mapping[(s, True)] = cand
        taken.add(cand)
        metal_splits.append({"source_stem": s, "dielectric_target": bt + ".png", "metal_target": cand + ".png"})

    return mapping, collision_renames, metal_splits


def baked_bump_target_stem(prog_key: str) -> str:
    """Deterministic, collision-free standalone normal target stem for a prebaked bump program."""
    h = hashlib.sha1(prog_key.encode("utf-8")).hexdigest()[:8]
    # Pick a clean readable leaf name from the first path segment
    parts = [p for p in prog_key.split("/") if p and p not in ("addnormals", "heightmap", "invertcolor")]
    leaf = "bump"
    for p in parts:
        if not re.match(r"^[+-]?(?:\d+\.?\d*|\.\d+)$", p):
            leaf = p
            if leaf.endswith(("_local", "_h", "_bmp", "_b", "_d")):
                break
    leaf = re.sub(r"[^a-z0-9_]+", "_", leaf.lower()).strip("_")[:48] or "bump"
    if not leaf.endswith("_local"):
        leaf += "_local"
    return "%s/%s_%s" % (BAKED_BUMP_DIR, leaf, h)


@dataclass
class MtrDoc:
    key: str               # lower relpath ( materials/foo.mtr )
    rel: str               # relpath as on disk / in archive ( original case )
    origin: str            # display path
    raw: bytes
    text: str
    refs: List[SpecRef] = field(default_factory=list)
    warnings: List[str] = field(default_factory=list)
    packed: bool = False
    decls: List[MtrDecl] = field(default_factory=list)


def load_mtr_docs(vfs: VFS, scan_roots: Sequence[int], include_packed: bool) -> List[MtrDoc]:
    """effective materials/*.mtr set for the given roots; the first root shadows the rest"""
    docs = []
    for key in sorted(vfs.mtrs):
        entries = [e for e in vfs.mtrs[key] if e[0] in scan_roots]
        if not entries:
            continue
        entries.sort(key=lambda e: (scan_roots.index(e[0]), 0 if e[1][0] == "loose" else 1))
        ri, desc, display = entries[0]
        if desc[0] != "loose" and not include_packed:
            continue
        raw = read_source(desc)
        if desc[0] == "loose":
            rel = os.path.relpath(desc[1], vfs.roots[ri]).replace(os.sep, "/")
        else:
            rel = key  # packed names are already lowercase / forward slashes
        text = raw.decode("latin-1")
        decls, refs, warns = parse_mtr_full(text)
        docs.append(MtrDoc(
            key, rel, display if desc[0] != "loose" else desc[1], raw, text, refs, warns,
            packed=desc[0] != "loose", decls=decls,
        ))
    return docs


def find_pk4_override_mtrs(vfs: VFS, scan_roots: Sequence[int],
                           mtr_out: Sequence[Tuple[MtrDoc, bytes, int]],
                           in_place: bool = False) -> List[dict]:
    """Find higher-priority .pk4 materials/_*.mtr overrides whose decls would otherwise be
    shadowed across VFS layers by emitted .mtr files sorting after them."""
    if not mtr_out or not scan_roots:
        return []
    scan_set = set(scan_roots)
    emitted_keys = {d.key for d, _, _ in mtr_out}
    emitted_decls = [(d.key, d.rel, parse_mtr_decls(d.text)) for d, _, _ in mtr_out]
    overrides: List[dict] = []
    for key in sorted(vfs.mtrs):
        if not key.startswith("materials/_") or key in emitted_keys:
            continue
        entries = vfs.mtrs[key]
        if not any(e[0] in scan_set and e[1][0] in ("pk4", "smf") for e in entries):
            continue
        ordered = sorted(entries, key=lambda e: (e[0], 0 if e[1][0] == "loose" else 1))
        ri, desc, display = ordered[0]
        if in_place and ri == 0 and desc[0] == "loose":
            continue
        raw = read_source(desc)
        ov_decls = parse_mtr_decls(raw.decode("latin-1"))
        if not ov_decls:
            continue
        overlap_decls = set()
        conflicting_keys = []
        conflicting_rels = []
        for em_key, em_rel, em_decls in emitted_decls:
            if key < em_key:
                common = ov_decls & em_decls
                if common:
                    overlap_decls |= common
                    conflicting_keys.append(em_key)
                    conflicting_rels.append(em_rel)
        if not overlap_decls:
            continue
        if desc[0] == "loose":
            rel = os.path.relpath(desc[1], vfs.roots[ri]).replace(os.sep, "/")
            origin = desc[1]
        elif desc[0] == "pk4":
            rel = desc[2].replace("\\", "/")
            while rel.startswith("./"):
                rel = rel[2:]
            rel = rel.lstrip("/")
            origin = display
        else:
            rel = key
            origin = display
        overrides.append({
            "key": key,
            "rel": rel,
            "origin": origin,
            "raw": raw,
            "overridden_decls": sorted(
                ("%s:%s" % (dt, dn)) if dt != "material" else dn for dt, dn in overlap_decls
            ),
            "conflicting_keys": conflicting_keys,
            "conflicting_mtrs": sorted(conflicting_rels),
        })
    return overrides


