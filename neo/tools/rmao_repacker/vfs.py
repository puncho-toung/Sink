from __future__ import annotations

import json
import os
import re
import stat
import struct
import time
import zipfile
import zlib
from typing import Dict, List, Optional, Sequence, Set, Tuple

from .constants import *
from .image_ops import BIMAGE_HEADER, BImageInfo, build_bimage, decode_bimage, decode_image_bytes, parse_bimage_header

# ========================================================================================
# 3. containers + multi-root VFS
# ========================================================================================
def read_resources_index(path: str) -> List[Tuple[str, int, int]]:
    """idResourceContainer::Init: >III ( magic, tableOffset, tableLength ); at tableOffset >I count;
    entries = <i strLen ( idFile::ReadString uses ReadInt = LITTLE endian ) + name + >II ( offset, length )"""
    with open(path, "rb") as fh:
        head = fh.read(12)
        if len(head) < 12:
            raise ValueError("%s: truncated" % path)
        magic, table_offset, table_length = struct.unpack(">III", head)
        if magic != RESOURCE_FILE_MAGIC:
            raise ValueError("%s: bad resource magic 0x%08x" % (path, magic))
        fh.seek(table_offset)
        buf = fh.read(table_length)
    return parse_resources_table(buf)


def parse_resources_table(buf: bytes) -> List[Tuple[str, int, int]]:
    (count,) = struct.unpack_from(">I", buf, 0)
    p = 4
    out = []
    for _ in range(count):
        (slen,) = struct.unpack_from("<i", buf, p)
        p += 4
        name = buf[p:p + max(slen, 0)].decode("latin-1").replace("\\", "/").lower()
        p += max(slen, 0)
        off, length = struct.unpack_from(">II", buf, p)
        p += 8
        out.append((name, off, length))
    return out


def build_resources(entries: List[Tuple[str, bytes]]) -> bytes:
    """synthesizes a .resources container ( self-test )"""
    body = bytearray()
    table = bytearray(struct.pack(">I", len(entries)))
    offs = []
    for name, data in entries:
        offs.append((name, 12 + len(body), len(data)))
        body += data
    for name, off, ln in offs:
        nb = name.encode("latin-1")
        table += struct.pack("<i", len(nb)) + nb + struct.pack(">II", off, ln)
    return struct.pack(">III", RESOURCE_FILE_MAGIC, 12 + len(body), len(table)) + bytes(body) + bytes(table)


# ----------------------------------------------------------------------------------------
# SMF1 outer pack container + pure-Python raw LZ4 block decoder (zero pip dependencies)
# ----------------------------------------------------------------------------------------
SMF_MAGIC = b"SMF1"
SMF_HEADER_STRUCT = struct.Struct("<4sHHIIQQQQIIII")
SMF_ENTRY_STRUCT = struct.Struct("<QQQqIIIHBB")
assert SMF_HEADER_STRUCT.size == 64 and SMF_ENTRY_STRUCT.size == 48
SMF_COMP_NONE = 0
SMF_COMP_LZ4_CHUNKED = 1
SMF_LZ4_CHUNK_BYTES = 65536


def lz4_decompress_block(src: bytes, expected_size: int) -> bytes:
    """Pure-Python raw LZ4 block decoder (zero pip dependencies)."""
    if expected_size == 0:
        return b""
    out = bytearray()
    pos = 0
    end = len(src)
    while pos < end:
        token = src[pos]
        pos += 1
        lit_len = token >> 4
        if lit_len == 15:
            while True:
                if pos >= end:
                    raise ValueError("truncated LZ4 literal length")
                b = src[pos]
                pos += 1
                lit_len += b
                if b != 255:
                    break
        if pos + lit_len > end or len(out) + lit_len > expected_size:
            raise ValueError("LZ4 literal out of bounds")
        if lit_len:
            out.extend(src[pos:pos + lit_len])
            pos += lit_len
        if pos >= end:
            break
        if pos + 2 > end:
            raise ValueError("truncated LZ4 match offset")
        offset = src[pos] | (src[pos + 1] << 8)
        pos += 2
        if offset == 0 or offset > len(out):
            raise ValueError("invalid LZ4 match offset %d" % offset)
        match_len = (token & 0x0F) + 4
        if (token & 0x0F) == 15:
            while True:
                if pos >= end:
                    raise ValueError("truncated LZ4 match length")
                b = src[pos]
                pos += 1
                match_len += b
                if b != 255:
                    break
        if len(out) + match_len > expected_size:
            raise ValueError("LZ4 match output overflow")
        start = len(out) - offset
        if offset >= match_len:
            out.extend(out[start:start + match_len])
        else:
            for _ in range(match_len):
                out.append(out[start])
                start += 1
    if len(out) != expected_size:
        raise ValueError("LZ4 decoded size mismatch: got %d expected %d" % (len(out), expected_size))
    return bytes(out)


class SmfContainer:
    """Read-only SMF1 outer pack parser supporting SMF_COMP_NONE and SMF_COMP_LZ4_CHUNKED."""

    def __init__(self, path: str):
        self.path = path
        self.entries: List[Tuple[str, int, int, int, int]] = []
        with open(path, "rb") as fh:
            fh.seek(0, os.SEEK_END)
            file_size = fh.tell()
            if file_size < SMF_HEADER_STRUCT.size:
                raise ValueError("%s: truncated SMF header" % path)
            fh.seek(0)
            hdr_bytes = fh.read(SMF_HEADER_STRUCT.size)
            (magic, version, pack_flags, entry_count, hash_slot_count,
             total_bytes, index_offset, index_bytes, data_start,
             string_pool_bytes, _content_crc, index_crc, header_crc) = SMF_HEADER_STRUCT.unpack(hdr_bytes)
            if magic != SMF_MAGIC:
                raise ValueError("%s: invalid SMF magic %r" % (path, magic))
            if version != 1:
                raise ValueError("%s: unsupported SMF version %d" % (path, version))
            if (zlib.crc32(hdr_bytes[:60]) & 0xFFFFFFFF) != header_crc:
                raise ValueError("%s: SMF headerCRC32 mismatch" % path)
            if (pack_flags & 1) == 0 or index_offset != 64 or total_bytes != file_size or data_start > total_bytes:
                raise ValueError("%s: invalid SMF header layout" % path)
            if entry_count == 0:
                return
            fh.seek(index_offset)
            slab = fh.read(index_bytes)
            if len(slab) != index_bytes:
                raise ValueError("%s: truncated SMF index slab" % path)
            if (zlib.crc32(slab) & 0xFFFFFFFF) != index_crc:
                raise ValueError("%s: SMF indexCRC32 mismatch" % path)
        entries_bytes = entry_count * SMF_ENTRY_STRUCT.size
        hash_rel_off = (entries_bytes + 63) & ~63
        hash_bytes = hash_slot_count * 8
        str_rel_off = (hash_rel_off + hash_bytes + 63) & ~63
        if str_rel_off + string_pool_bytes != index_bytes:
            raise ValueError("%s: SMF index layout mismatch" % path)
        for i in range(entry_count):
            (data_off, uncomp_sz, stored_sz, _ts, name_off,
             _uncomp_crc, _stored_crc, name_len, comp, _flags) = SMF_ENTRY_STRUCT.unpack_from(slab, i * 48)
            if comp not in (SMF_COMP_NONE, SMF_COMP_LZ4_CHUNKED):
                continue
            name_start = str_rel_off + name_off
            name = slab[name_start:name_start + name_len].decode("latin-1")
            self.entries.append((name, data_off, uncomp_sz, stored_sz, comp))

    @staticmethod
    def read_entry(path: str, data_off: int, uncomp_sz: int, stored_sz: int, comp: int) -> bytes:
        if uncomp_sz == 0:
            return b""
        with open(path, "rb") as fh:
            fh.seek(data_off)
            raw = fh.read(stored_sz)
        if len(raw) != stored_sz:
            raise IOError("short read from %s at %d" % (path, data_off))
        if comp == SMF_COMP_NONE:
            return raw
        if comp != SMF_COMP_LZ4_CHUNKED:
            raise ValueError("unsupported SMF compression %d in %s" % (comp, path))
        if stored_sz < 17:
            raise ValueError("truncated SMF LZ4 payload in %s" % path)
        chunk_size, num_chunks = struct.unpack_from("<II", raw, 0)
        expected_chunks = (uncomp_sz + SMF_LZ4_CHUNK_BYTES - 1) // SMF_LZ4_CHUNK_BYTES
        if chunk_size != SMF_LZ4_CHUNK_BYTES or num_chunks != expected_chunks:
            raise ValueError("invalid SMF LZ4 chunk header in %s" % path)
        table_bytes = 8 + (num_chunks + 1) * 4
        if table_bytes > stored_sz:
            raise ValueError("SMF LZ4 offset table exceeds stored size in %s" % path)
        offsets = struct.unpack_from("<%dI" % (num_chunks + 1), raw, 8)
        if offsets[0] != table_bytes or offsets[num_chunks] != stored_sz:
            raise ValueError("invalid SMF LZ4 chunk offset endpoints in %s" % path)
        parts: List[bytes] = []
        for k in range(num_chunks):
            raw_chunk_len = SMF_LZ4_CHUNK_BYTES if (k + 1 < num_chunks) else (uncomp_sz - k * SMF_LZ4_CHUNK_BYTES)
            c0, c1 = offsets[k], offsets[k + 1]
            chunk_len = c1 - c0
            if chunk_len <= 0 or chunk_len > raw_chunk_len or c1 > stored_sz:
                raise ValueError("invalid SMF LZ4 chunk bounds in %s" % path)
            if chunk_len == raw_chunk_len:
                parts.append(raw[c0:c1])
            else:
                parts.append(lz4_decompress_block(raw[c0:c1], raw_chunk_len))
        return b"".join(parts)

    @staticmethod
    def read_entry_head(path: str, data_off: int, uncomp_sz: int, stored_sz: int, comp: int, n: int) -> bytes:
        if n <= 0 or uncomp_sz == 0:
            return b""
        if comp == SMF_COMP_NONE:
            with open(path, "rb") as fh:
                fh.seek(data_off)
                return fh.read(min(n, uncomp_sz))
        if comp == SMF_COMP_LZ4_CHUNKED and n <= SMF_LZ4_CHUNK_BYTES:
            with open(path, "rb") as fh:
                fh.seek(data_off)
                hdr4 = fh.read(16)
                if len(hdr4) != 16:
                    raise ValueError("truncated SMF LZ4 chunk-0 header in %s" % path)
                chunk_size, num_chunks, off0, off1 = struct.unpack("<4I", hdr4)
                expected_chunks = (uncomp_sz + SMF_LZ4_CHUNK_BYTES - 1) // SMF_LZ4_CHUNK_BYTES
                expected_off0 = 8 + (num_chunks + 1) * 4
                raw_chunk0_len = min(uncomp_sz, SMF_LZ4_CHUNK_BYTES)
                chunk0_len = off1 - off0
                if (chunk_size != SMF_LZ4_CHUNK_BYTES or num_chunks != expected_chunks or
                        off0 != expected_off0 or off1 <= off0 or off1 > stored_sz or
                        chunk0_len <= 0 or chunk0_len > raw_chunk0_len):
                    raise ValueError("invalid SMF LZ4 chunk-0 header in %s" % path)
                fh.seek(data_off + off0)
                if chunk0_len == raw_chunk0_len:
                    return fh.read(min(n, raw_chunk0_len))
                chunk0 = fh.read(chunk0_len)
            return lz4_decompress_block(chunk0, raw_chunk0_len)[:n]
        return SmfContainer.read_entry(path, data_off, uncomp_sz, stored_sz, comp)[:n]


# a source descriptor is a plain tuple ( picklable for worker processes ):
#   ( "loose", abs_path )   ( "pk4", zip_path, member )
#   ( "smf", smf_path, offset, uncomp_size, stored_size, comp, name )
#   ( "res", res_path, offset, length, name )
_ZIP_CACHE: Dict[str, zipfile.ZipFile] = {}


def clear_zip_cache() -> None:
    """Close and clear cached ZipFile handles (must be called before fork multiprocessing)."""
    for zf in _ZIP_CACHE.values():
        try:
            zf.close()
        except Exception:
            pass
    _ZIP_CACHE.clear()


def read_source(desc: tuple) -> bytes:
    kind = desc[0]
    if kind == "loose":
        with open(desc[1], "rb") as fh:
            return fh.read()
    if kind == "pk4":
        zf = _ZIP_CACHE.get(desc[1])
        if zf is None:
            zf = _ZIP_CACHE[desc[1]] = zipfile.ZipFile(desc[1])
        return zf.read(desc[2])
    if kind == "smf":
        return SmfContainer.read_entry(desc[1], desc[2], desc[3], desc[4], desc[5])
    if kind == "res":
        with open(desc[1], "rb") as fh:
            fh.seek(desc[2])
            data = fh.read(desc[3])
        if len(data) != desc[3]:
            raise IOError("short read from %s:%s" % (desc[1], desc[4]))
        return data
    raise ValueError("bad descriptor %r" % (desc,))


def read_source_head(desc: tuple, n: int) -> bytes:
    if desc[0] == "res":
        with open(desc[1], "rb") as fh:
            fh.seek(desc[2])
            return fh.read(min(n, desc[3]))
    if desc[0] == "smf":
        return SmfContainer.read_entry_head(desc[1], desc[2], desc[3], desc[4], desc[5], n)
    if desc[0] == "loose":
        with open(desc[1], "rb") as fh:
            return fh.read(n)
    return read_source(desc)[:n]


def describe_source(desc: tuple) -> str:
    if desc[0] == "loose":
        return desc[1]
    if desc[0] == "pk4":
        return "%s:%s" % (desc[1], desc[2])
    if desc[0] == "smf":
        return "%s:%s" % (desc[1], desc[6])
    return "%s:%s" % (desc[1], desc[4])


def desc_ext(desc: tuple) -> str:
    if desc[0] == "loose":
        name = desc[1]
    elif desc[0] == "pk4":
        name = desc[2]
    elif desc[0] == "smf":
        name = desc[6]
    else:
        name = desc[4]
    return os.path.splitext(name)[1].lower()


BIMAGE_NAME_RE = re.compile(r"^generated/images/(?P<stem>.+?)#__(?P<usage>\d\d)(?P<cube>\d\d)(?P<suffix>[^/]*)\.bimage$")

TIER_LOOSE, TIER_PK4, TIER_BIMAGE = 0, 1, 2
TIER_NAMES = {TIER_LOOSE: "loose", TIER_PK4: "pk4", TIER_BIMAGE: "bimage"}


def strip_image_ext(path: str) -> Tuple[str, str]:
    root, ext = os.path.splitext(path)
    if ext.lower() in STRIPPABLE_EXTS:
        return root, ext.lower()
    return path, ""


def norm_key(path: str) -> str:
    p = path.replace("\\", "/").lower()
    while p.startswith("./"):
        p = p[2:]
    return p.lstrip("/")


def read_png_tool_tag(path: str) -> Optional[str]:
    """Read `convert_legacy_spec_to_rmao` PNG tEXt chunk before IDAT without full image decode."""
    try:
        with open(path, "rb") as fh:
            head = fh.read(2048)
    except OSError:
        return None
    if len(head) < 24 or head[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    key_prefix = PNG_META_KEY.encode("latin-1") + b"\x00"
    p = 8
    n = len(head)
    while p + 12 <= n:
        ln = struct.unpack_from(">I", head, p)[0]
        ctype = head[p + 4:p + 8]
        data_s = p + 8
        data_e = data_s + ln
        if ctype == b"IDAT" or ctype == b"IEND":
            break
        if ctype == b"tEXt" and data_e <= n:
            chunk = head[data_s:data_e]
            if chunk.startswith(key_prefix):
                return chunk[len(key_prefix):].decode("latin-1", errors="replace")
        p = data_e + 4
        if p > n:
            break
    return None


def load_overlay_manifest(root: str) -> dict:
    """Load the per-output-root tool marker manifest if present."""
    p = os.path.join(os.path.abspath(root), OVERLAY_MANIFEST_NAME)
    if not os.path.isfile(p):
        return {}
    try:
        with open(p, "r", encoding="utf-8") as fh:
            data = json.load(fh)
        if isinstance(data, dict) and data.get("tool") == "convert_legacy_spec_to_rmao.py":
            return data
    except Exception:  # noqa: BLE001
        pass
    return {}


def save_overlay_manifest(
    root: str,
    writer: "SafeWriter",
    new_outputs: Dict[str, dict],
    mtr_rels: Sequence[str],
) -> None:
    """Merge and atomically write the per-output-root tool marker manifest."""
    existing = load_overlay_manifest(root)
    merged_outputs: Dict[str, dict] = {}
    if isinstance(existing.get("outputs"), dict):
        for k, v in existing["outputs"].items():
            if isinstance(v, dict):
                merged_outputs[norm_key(k)] = v
    for k, v in new_outputs.items():
        merged_outputs[norm_key(k)] = v
    merged_mtrs = set()
    if isinstance(existing.get("mtr_files"), list):
        for m in existing["mtr_files"]:
            merged_mtrs.add(norm_key(str(m)))
    for m in mtr_rels:
        merged_mtrs.add(norm_key(str(m)))
    doc = {
        "tool": "convert_legacy_spec_to_rmao.py",
        "version": TOOL_VERSION,
        "updated": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "outputs": dict(sorted(merged_outputs.items())),
        "mtr_files": sorted(merged_mtrs),
    }
    p = writer.prepare_file(OVERLAY_MANIFEST_NAME)
    write_file_nofollow(root, p, (json.dumps(doc, indent=1, sort_keys=False) + "\n").encode("utf-8"))


class VFS:
    """case-insensitive multi-root virtual file system over loose files, .pk4 and .resources"""

    def __init__(self, roots: Sequence[str], skip_dirs: Sequence[str] = CLEAN_SOURCE_SKIP_DIRS):
        self.roots = [os.path.abspath(r) for r in roots]
        self.skip_dirs = set(d.lower() for d in skip_dirs)
        # stem -> [ ( root_index, tier, ext, desc ) ] in insertion ( = priority ) order
        self.images: Dict[str, List[tuple]] = {}
        # stem -> [ ( root_index, usage, cube, suffix, desc ) ]
        self.bimages: Dict[str, List[tuple]] = {}
        # lower relpath -> [ ( root_index, desc, display_relpath ) ] for materials/*.mtr
        self.mtrs: Dict[str, List[tuple]] = {}
        # ( root_index, norm_relpath ) -> manifest output entry for tool-generated files
        self.root_manifests: List[dict] = []
        self.generated_meta: Dict[Tuple[int, str], dict] = {}
        self._png_tag_cache: Dict[str, Optional[str]] = {}
        self.stats = {
            "loose_images": 0, "pk4": 0, "pk4_images": 0, "smf": 0, "smf_entries": 0,
            "resources": 0, "resources_entries": 0,
            "bimages": 0, "mtr": 0, "errors": [],
        }
        for i, r in enumerate(self.roots):
            mani = load_overlay_manifest(r)
            self.root_manifests.append(mani)
            outputs = mani.get("outputs") if isinstance(mani.get("outputs"), dict) else {}
            for rel_k, entry in outputs.items():
                if isinstance(entry, dict):
                    self.generated_meta[(i, norm_key(rel_k))] = entry
            self._index_root(i, r)

    # -- generated-output tracking (strict P1-4 idempotency guard) -------------------------
    def _loose_rel(self, ri: int, abs_path: str) -> str:
        return norm_key(os.path.relpath(abs_path, self.roots[ri]).replace(os.sep, "/"))

    def get_tool_tag(self, ri: int, desc: tuple) -> Optional[str]:
        """Return tool tag (e.g. 'diffuse', 'normal', 'rune_decal', 'spec_rmao:metal') if `desc`
        is a loose file previously generated by this tool (via root manifest or PNG tEXt chunk)."""
        if desc[0] != "loose":
            return None
        abs_path = desc[1]
        rel = self._loose_rel(ri, abs_path)
        meta = self.generated_meta.get((ri, rel))
        if meta is not None:
            return str(meta.get("tool_tag") or meta.get("kind") or "generated")
        if abs_path.lower().endswith(".png"):
            if abs_path not in self._png_tag_cache:
                self._png_tag_cache[abs_path] = read_png_tool_tag(abs_path)
            return self._png_tag_cache[abs_path]
        return None

    def is_generated_source(self, ri: int, desc: tuple) -> bool:
        return self.get_tool_tag(ri, desc) is not None

    def is_generated_path(self, ri: int, rel_path: str) -> bool:
        rel = norm_key(rel_path)
        if (ri, rel) in self.generated_meta:
            return True
        full = os.path.join(self.roots[ri], *rel.split("/"))
        if full.lower().endswith(".png") and os.path.isfile(full):
            if full not in self._png_tag_cache:
                self._png_tag_cache[full] = read_png_tool_tag(full)
            return self._png_tag_cache[full] is not None
        return False

    def is_already_generated(
        self,
        rel_path: str,
        kind: str,
        is_metal: Optional[bool] = None,
        roots_to_check: Optional[Sequence[int]] = None,
        roughness_curve: Optional[str] = None,
    ) -> bool:
        """True if `rel_path` already exists on disk in any checked VFS root as a tool-generated
        output of `kind` (and matching `is_metal` and `roughness_curve` when specified)."""
        rel = norm_key(rel_path)
        base_tag = kind if (kind != "spec_rmao" or is_metal is None) else (
            "spec_rmao:metal" if is_metal else "spec_rmao:dielectric"
        )
        want_tag = (
            "%s:%s" % (base_tag, roughness_curve)
            if (kind == "spec_rmao" and is_metal is not None and roughness_curve)
            else base_tag
        )
        rlist = range(len(self.roots)) if roots_to_check is None else roots_to_check
        for ri in rlist:
            full = os.path.join(self.roots[ri], *rel.split("/"))
            if not os.path.isfile(full):
                continue
            meta = self.generated_meta.get((ri, rel))
            if meta is not None:
                mk = str(meta.get("kind") or "")
                mt = str(meta.get("tool_tag") or mk)
                if mk == kind:
                    if kind == "spec_rmao" and is_metal is not None:
                        metal_ok = (
                            bool(meta["is_metal"]) == bool(is_metal)
                            if meta.get("is_metal") is not None
                            else (mt == base_tag or mt.startswith(base_tag + ":"))
                        )
                        curve_ok = (
                            True
                            if roughness_curve is None
                            else (meta.get("roughness_curve") == roughness_curve or mt == want_tag)
                        )
                        if metal_ok and curve_ok:
                            return True
                    else:
                        return True
            if full.lower().endswith(".png"):
                if full not in self._png_tag_cache:
                    self._png_tag_cache[full] = read_png_tool_tag(full)
                tag = self._png_tag_cache[full]
                if tag is not None:
                    if kind == "spec_rmao" and is_metal is not None:
                        if roughness_curve is not None:
                            if tag == want_tag:
                                return True
                        elif tag == base_tag or tag.startswith(base_tag + ":"):
                            return True
                    elif tag == kind or tag.startswith(kind + ":"):
                        return True
        return False

    # -- indexing --------------------------------------------------------------------------
    def _add_image(self, key: str, ri: int, tier: int, desc: tuple) -> None:
        stem, ext = strip_image_ext(key)
        if ext not in IMAGE_EXTS:
            return
        self.images.setdefault(stem, []).append((ri, tier, ext, desc))
        if stem.startswith("dds/"):  # classic Doom 3 dds/<path>.dds layout
            self.images.setdefault(stem[4:], []).append((ri, tier, ".dds_legacy", desc))

    def _add_bimage(self, key: str, ri: int, desc: tuple) -> None:
        m = BIMAGE_NAME_RE.match(key)
        if not m:
            return
        stem, _ = strip_image_ext(m.group("stem"))
        self.bimages.setdefault(stem, []).append((
            ri, int(m.group("usage")), int(m.group("cube")), m.group("suffix"), desc,
        ))
        self.stats["bimages"] += 1

    def _add_entry(self, key: str, ri: int, tier: int, desc: tuple, display: str) -> None:
        if key.endswith(".bimage"):
            self._add_bimage(key, ri, desc)
        elif key.endswith(".mtr") and key.startswith("materials/"):
            self.mtrs.setdefault(key, []).append((ri, desc, display))
            self.stats["mtr"] += 1
        else:
            if tier == TIER_LOOSE:
                self.stats["loose_images"] += 1
            self._add_image(key, ri, tier, desc)

    def _index_root(self, ri: int, root: str) -> None:
        if not os.path.isdir(root):
            raise SystemExit("error: root %r is not a directory" % root)
        pk4s, smfs, resources, seen = [], [], [], set()
        for dirpath, dirnames, filenames in os.walk(root, followlinks=True):
            real = os.path.realpath(dirpath)
            if real in seen:
                dirnames[:] = []
                continue
            seen.add(real)
            rel_dir = os.path.relpath(dirpath, root)
            rel_dir = "" if rel_dir == "." else rel_dir.replace(os.sep, "/")
            if rel_dir == "":
                dirnames[:] = [
                    d for d in dirnames
                    if d.lower() not in self.skip_dirs
                    and not d.lower().startswith(("renderprogs", "rmao_overlay", "rmao-overlay"))
                    and not os.path.isfile(os.path.join(dirpath, d, OVERLAY_MANIFEST_NAME))
                ]
            else:
                dirnames[:] = [
                    d for d in dirnames
                    if d.lower() not in ("rmao_overlay",)
                    and not d.lower().startswith(("rmao_overlay", "rmao-overlay"))
                    and not os.path.isfile(os.path.join(dirpath, d, OVERLAY_MANIFEST_NAME))
                ]
            dirnames.sort()
            for fn in sorted(filenames):
                rel = (rel_dir + "/" + fn) if rel_dir else fn
                low = norm_key(rel)
                full = os.path.join(dirpath, fn)
                if low.endswith(".pk4"):
                    pk4s.append(full)
                elif low.endswith(".smf") and rel_dir.lower() in ("", "maps"):
                    smfs.append((rel_dir.lower() == "maps", low, full))
                elif low.endswith(".resources"):
                    resources.append((low, full))
                elif low.endswith(IMAGE_EXTS) or low.endswith(".bimage") or low.endswith(".mtr"):
                    self._add_entry(low, ri, TIER_LOOSE, ("loose", full), rel)
        # Stage-1 pack precedence: .pk4 > .smf > .resources (highest priority appended first)
        # .pk4: later ( alphabetically ) archives override earlier ones, as in idFileSystem
        for zp in sorted(pk4s, key=lambda p: os.path.basename(p).lower(), reverse=True):
            try:
                zf = zipfile.ZipFile(zp)
            except Exception as e:  # noqa: BLE001
                self.stats["errors"].append("pk4 %s: %s" % (zp, e))
                continue
            self.stats["pk4"] += 1
            for info in zf.infolist():
                if info.is_dir():
                    continue
                low = norm_key(info.filename)
                if low.endswith(IMAGE_EXTS):
                    self.stats["pk4_images"] += 1
                if low.endswith(IMAGE_EXTS) or low.endswith(".bimage") or low.endswith(".mtr"):
                    self._add_entry(low, ri, TIER_PK4, ("pk4", zp, info.filename), "%s:%s" % (zp, info.filename))
            zf.close()
        # .smf: maps/*.smf then root *.smf, reverse-lex within each (matching idFileSystemLocal::AddGameDirectory)
        for _is_map, _low_smf, sp in sorted(
            smfs, key=lambda item: (1 if item[0] else 0, os.path.basename(item[2]).lower()), reverse=True
        ):
            try:
                sc = SmfContainer(sp)
            except Exception as e:  # noqa: BLE001
                self.stats["errors"].append("smf %s: %s" % (sp, e))
                continue
            self.stats["smf"] += 1
            self.stats["smf_entries"] += len(sc.entries)
            for name, data_off, uncomp_sz, stored_sz, comp in sc.entries:
                if name.endswith(".bimage") or name.endswith(".mtr") or name.endswith(IMAGE_EXTS):
                    self._add_entry(
                        name, ri, TIER_PK4,
                        ("smf", sp, data_off, uncomp_sz, stored_sz, comp, name),
                        "%s:%s" % (sp, name),
                    )
        # .resources: _ordered, _common, then the rest ( maps/*.resources ) by name
        def res_order(item):
            low = item[0]
            base = os.path.basename(low)
            return (0 if base == "_ordered.resources" else 1 if base == "_common.resources" else 2, low)

        for low_name, rp in sorted(resources, key=res_order):
            try:
                entries = read_resources_index(rp)
            except Exception as e:  # noqa: BLE001
                self.stats["errors"].append("resources %s: %s" % (rp, e))
                continue
            self.stats["resources"] += 1
            self.stats["resources_entries"] += len(entries)
            for name, off, ln in entries:
                if name.endswith(".bimage") or name.endswith(".mtr") or name.endswith(IMAGE_EXTS):
                    self._add_entry(name, ri, TIER_PK4, ("res", rp, off, ln, name), "%s:%s" % (rp, name))

    # -- lookup ----------------------------------------------------------------------------
    def has_tga(self, stem: str) -> bool:
        """True if any mounted root contains a non-generated loose or .pk4 .tga for `stem`
        (shadows .png in LoadTGA)."""
        for (ri, tier, ext, desc) in self.images.get(stem, ()):
            if ext != ".tga":
                continue
            if tier == TIER_LOOSE and self.is_generated_source(ri, desc):
                continue
            return True
        return False

    def bimage_candidates(
        self,
        stem: str,
        ri: int,
        usage_pref: Sequence[int] = BIMAGE_USAGE_PREFERENCE,
        skip_nv: bool = True,
    ) -> List[tuple]:
        out = []
        for (r, usage, cube, suffix, desc) in self.bimages.get(stem, ()):
            if r != ri or cube != 0 or usage not in usage_pref:
                continue
            if skip_nv and "_nv" in suffix:
                continue
            rank = (usage_pref.index(usage), 0 if suffix == "" else 1 if suffix.startswith("_m") else 2)
            out.append((rank, usage, suffix, desc))
        out.sort(key=lambda t: t[0])
        return out

    def _probe_bimage(self, desc: tuple, allowed_cfm: Set[int]) -> Optional[BImageInfo]:
        try:
            info = parse_bimage_header(read_source_head(desc, BIMAGE_HEADER.size))
        except Exception:  # noqa: BLE001
            return None
        if info.fmt not in SUPPORTED_BIMAGE_FORMATS:
            return None
        if info.color_fmt not in allowed_cfm:
            return None
        if info.color_fmt == CFM_YCOCG_DXT5 and info.fmt != FMT_DXT5:
            return None
        return info

    def _bimage_hit(self, desc: tuple, ri: int, usage: int, suffix: str, info: Optional[BImageInfo]) -> dict:
        hit = {
            "desc": desc, "root": self.roots[ri], "root_index": ri, "tier": "bimage", "ext": ".bimage",
            "usage": usage, "suffix": suffix,
        }
        if info is not None:
            hit.update(
                format=FMT_NAMES.get(info.fmt, info.fmt),
                color_format=info.color_fmt,
                bimage_version=info.version,
                width=info.width,
                height=info.height,
            )
        return hit

    def resolve(
        self,
        stem: str,
        want_ext: str = ".tga",
        probe: bool = True,
        usage_pref: Sequence[int] = BIMAGE_USAGE_PREFERENCE,
        allowed_cfm: Set[int] = frozenset({CFM_DEFAULT, CFM_YCOCG_DXT5}),
        prefer_non_ycocg: bool = False,
        skip_generated: bool = True,
        exclude_realpaths: Optional[Set[str]] = None,
    ) -> Optional[dict]:
        """VFS order: for each root (game dir, then base dirs): loose -> pk4/resources images -> bimage.
        When `skip_generated=True` (default), tool-generated overlay outputs are never re-ingested
        as legacy sources. When `exclude_realpaths` is given, loose files matching those realpaths
        are skipped so a target image can never equal its own source."""
        order = [want_ext or ".tga"] + [e for e in EXT_FALLBACK_ORDER if e != want_ext] + [".dds_legacy"]
        cands = self.images.get(stem, ())
        for ri in range(len(self.roots)):
            for tier in (TIER_LOOSE, TIER_PK4):
                hits = []
                for c in cands:
                    if c[0] != ri or c[1] != tier:
                        continue
                    if tier == TIER_LOOSE:
                        if skip_generated and self.is_generated_source(ri, c[3]):
                            continue
                        if exclude_realpaths and os.path.realpath(c[3][1]) in exclude_realpaths:
                            continue
                    hits.append(c)
                if hits:
                    hits.sort(key=lambda c: order.index(c[2]) if c[2] in order else 99)
                    c = hits[0]
                    return {
                        "desc": c[3], "root": self.roots[ri], "root_index": ri, "tier": TIER_NAMES[tier],
                        "ext": ".dds" if c[2] == ".dds_legacy" else c[2],
                    }
            bcands = self.bimage_candidates(stem, ri, usage_pref=usage_pref)
            ycocg_fallback = None
            for rank, usage, suffix, desc in bcands:
                if probe:
                    info = self._probe_bimage(desc, allowed_cfm)
                    if info is None:
                        continue
                    hit = self._bimage_hit(desc, ri, usage, suffix, info)
                    if prefer_non_ycocg and info.color_fmt == CFM_YCOCG_DXT5:
                        if ycocg_fallback is None:
                            ycocg_fallback = hit
                        continue
                    return hit
                return self._bimage_hit(desc, ri, usage, suffix, None)
            if ycocg_fallback is not None:
                return ycocg_fallback
        return None

    def resolve_bimage_only(
        self,
        stem: str,
        usage_pref: Sequence[int],
        allowed_cfm: Set[int],
        skip_nv: bool = True,
    ) -> Optional[dict]:
        for ri in range(len(self.roots)):
            for rank, usage, suffix, desc in self.bimage_candidates(stem, ri, usage_pref=usage_pref, skip_nv=skip_nv):
                info = self._probe_bimage(desc, allowed_cfm)
                if info is not None:
                    return self._bimage_hit(desc, ri, usage, suffix, info)
        return None

    def resolve_diffuse_with_alpha(
        self,
        stem: str,
        want_ext: str = ".tga",
        exclude_realpaths: Optional[Set[str]] = None,
    ) -> Optional[dict]:
        """Resolve a diffuse texture + optional companion #__0200 (TD_DEFAULT, preferred whenever
        it carries genuine non-opaque alpha) or #__1000 (TD_COVERAGE) alpha."""
        # Image_load.cpp:1400-1413 retail quirk: bulletglass1_d redirects #__0100 -> #__0200
        pref = RUNE_DIFFUSE_USAGE_PREFERENCE if stem == "textures/decals/bulletglass1_d" else DIFFUSE_USAGE_PREFERENCE
        src = self.resolve(
            stem, want_ext=want_ext, probe=True, usage_pref=pref,
            allowed_cfm={CFM_DEFAULT, CFM_YCOCG_DXT5},
            skip_generated=True, exclude_realpaths=exclude_realpaths,
        )
        if src is None:
            return None
        # Companion alpha lookup for YCoCg diffuse bimages (which drop opacity alpha):
        # Prefer #__0200 (8-bit DXT5/RGBA8 alpha) over lossy #__1000 (6-bit DXT1 green)
        # whenever #__0200 exists with genuine non-opaque alpha (min(A) < 255 and max(A) > 0).
        if src["tier"] == "bimage" and src.get("color_format") == CFM_YCOCG_DXT5:
            def_alpha = self.resolve_bimage_only(stem, [TD_DEFAULT], {CFM_DEFAULT})
            use_0200 = False
            if def_alpha is not None:
                try:
                    a_px, _ = decode_bimage(read_source(def_alpha["desc"]), unpack_normal=False)
                    a_ch = a_px[..., 3]
                    if int(a_ch.min()) < 255 and int(a_ch.max()) > 0:
                        use_0200 = True
                except Exception:  # noqa: BLE001
                    use_0200 = False
            if use_0200:
                src["alpha_desc"] = def_alpha["desc"]
                src["alpha_kind"] = "default_0200"
            else:
                cov = self.resolve_bimage_only(stem, [TD_COVERAGE], {CFM_GREEN_ALPHA, CFM_DEFAULT})
                if cov is not None:
                    src["alpha_desc"] = cov["desc"]
                    src["alpha_kind"] = "coverage_1000"
        return src

    def resolve_normal(
        self,
        stem: str,
        want_ext: str = ".tga",
        exclude_realpaths: Optional[Set[str]] = None,
    ) -> Optional[dict]:
        """Resolve a direct normal map (loose/pk4 image or #__0300 CFM_NORMAL_DXT5 bimage)."""
        return self.resolve(
            stem, want_ext=want_ext, probe=True, usage_pref=BUMP_USAGE_PREFERENCE,
            allowed_cfm={CFM_NORMAL_DXT5, CFM_DEFAULT},
            skip_generated=True, exclude_realpaths=exclude_realpaths,
        )

    def resolve_bump_program(self, prog_key: str) -> Optional[dict]:
        """Resolve a prebaked addnormals(...)/heightmap(...) #__0300 bimage."""
        candidates = [prog_key]
        # Match Image_load.cpp:774 StripFileExtension on decimal scale tails (e.g. 2.5 -> 2)
        tail = prog_key.rsplit("/", 1)[-1]
        if "." in tail:
            candidates.append(prog_key[:prog_key.rfind(".")])
        for key in candidates:
            hit = self.resolve_bimage_only(key, BUMP_USAGE_PREFERENCE, {CFM_NORMAL_DXT5, CFM_DEFAULT})
            if hit is not None:
                hit["prog_key"] = key
                return hit
        return None

    def resolve_makealpha(self, stem: str, exclude_realpaths: Optional[Set[str]] = None) -> Optional[dict]:
        """Resolve makealpha(<stem>): prefer prebaked makealpha/<stem>#__0200.bimage,
        else fall back to raw <stem> image (where alpha = mean RGB)."""
        ma_key = "makealpha/" + stem
        hit = self.resolve_bimage_only(ma_key, [TD_DEFAULT, TD_DIFFUSE], {CFM_DEFAULT})
        if hit is not None:
            hit["makealpha_mode"] = "prebaked"
            return hit
        raw = self.resolve(
            stem, want_ext=".tga", probe=True, usage_pref=FILTER_USAGE_PREFERENCE,
            allowed_cfm={CFM_DEFAULT, CFM_YCOCG_DXT5},
            skip_generated=True, exclude_realpaths=exclude_realpaths,
        )
        if raw is not None:
            raw["makealpha_mode"] = "compute_from_rgb"
            return raw
        return None

    def exists(self, stem: str, include_generated: bool = True) -> Optional[dict]:
        """any image or any .bimage ( any usage ) for the stem: what the engine could load"""
        r = self.resolve(stem, probe=False, skip_generated=not include_generated)
        if r is not None:
            return r
        for (ri, usage, cube, suffix, desc) in self.bimages.get(stem, ()):
            return {
                "desc": desc, "root": self.roots[ri], "root_index": ri,
                "tier": "bimage", "ext": ".bimage", "usage": usage,
            }
        return None


# ========================================================================================
# 6. symlink-safe writer
# ========================================================================================
class RefusedError(Exception):
    pass


def _lstat(p: str):
    try:
        return os.lstat(p)
    except FileNotFoundError:
        return None


def materialize_dir_symlink(p: str, actions: List[dict], dry_run: bool) -> None:
    """replace the directory symlink p ( -> T ) with a real dir of child symlinks to T/<entry>;
    T itself is never written"""
    target = os.path.realpath(p)
    if not os.path.isdir(target):
        raise RefusedError("cannot materialize %s: link target %s is not a directory" % (p, target))
    entries = sorted(os.listdir(target))
    actions.append({"action": "materialize_dir", "path": p, "link_target": target, "children": len(entries)})
    if dry_run:
        return
    os.unlink(p)
    os.mkdir(p)
    for e in entries:
        os.symlink(os.path.join(target, e), os.path.join(p, e))


class SafeWriter:
    """every write lands under root; no path component under root and no target may be a symlink
    ( unless materialize, which turns symlinked dirs into real dirs of child links and unlinks
    symlinked targets ), so the trees an overlay links to are never mutated"""

    def __init__(self, root: str, materialize: bool, dry_run: bool):
        self.root = os.path.abspath(root)
        self.materialize = materialize
        self.dry_run = dry_run
        self.actions: List[dict] = []
        self._dir_cache: Dict[str, str] = {}
        self._planned_dirs: set = set()
        if os.path.islink(self.root):
            raise RefusedError("output root %s is itself a symlink (-> %s); refusing to write through it"
                               % (self.root, os.path.realpath(self.root)))
        if os.path.exists(self.root) and not os.path.isdir(self.root):
            raise RefusedError("output root %s is not a directory" % self.root)

    def _resolve_component(self, cur: str, comp: str) -> str:
        p = os.path.join(cur, comp)
        if _lstat(p) is None and os.path.isdir(cur):
            low = comp.lower()
            try:
                for e in sorted(os.listdir(cur)):
                    if e.lower() == low and os.path.isdir(os.path.join(cur, e)):
                        return os.path.join(cur, e)
            except OSError:
                pass
        return p

    def prepare_dir(self, rel_dir: str) -> str:
        if rel_dir in self._dir_cache:
            return self._dir_cache[rel_dir]
        cur = self.root
        if _lstat(cur) is None:
            self.actions.append({"action": "mkdir", "path": cur})
            if not self.dry_run:
                os.makedirs(cur, exist_ok=True)
        for comp in [c for c in rel_dir.split("/") if c]:
            if comp in (".", ".."):
                raise RefusedError("illegal path component in %r" % rel_dir)
            p = self._resolve_component(cur, comp)
            if p in self._planned_dirs:
                cur = p
                continue
            st = _lstat(p)
            if st is None:
                self.actions.append({"action": "mkdir", "path": p})
                if self.dry_run:
                    self._planned_dirs.add(p)
                else:
                    os.mkdir(p)
            elif stat.S_ISLNK(st.st_mode):
                if self.materialize:
                    materialize_dir_symlink(p, self.actions, self.dry_run)
                    if self.dry_run:
                        self._planned_dirs.add(p)
                else:
                    raise RefusedError("%s is a symlink (-> %s); writing through it would mutate the link target. "
                                       "Pass --materialize-overlay to replace it with a real directory of child "
                                       "symlinks." % (p, os.path.realpath(p)))
            elif not stat.S_ISDIR(st.st_mode):
                raise RefusedError("%s exists and is not a directory" % p)
            cur = p
        self._dir_cache[rel_dir] = cur
        return cur

    def prepare_file(self, rel_path: str) -> str:
        rel_dir, fn = rel_path.rsplit("/", 1) if "/" in rel_path else ("", rel_path)
        d = self.prepare_dir(rel_dir)
        p = os.path.join(d, fn)
        st = _lstat(p)
        if st is not None:
            if stat.S_ISLNK(st.st_mode):
                if self.materialize:
                    self.actions.append({"action": "unlink_symlink", "path": p, "link_target": os.path.realpath(p)})
                    if not self.dry_run:
                        os.unlink(p)
                else:
                    raise RefusedError("target %s is a symlink (-> %s); refusing to write through it. Pass "
                                       "--materialize-overlay to unlink it and write a real file."
                                       % (p, os.path.realpath(p)))
            elif not stat.S_ISREG(st.st_mode):
                raise RefusedError("target %s exists and is not a regular file" % p)
        return p


def assert_no_symlink_chain(root: str, path: str) -> None:
    root = os.path.abspath(root)
    rel = os.path.relpath(path, root)
    if rel.startswith(".."):
        raise RefusedError("%s escapes the output root %s" % (path, root))
    if os.path.islink(root):
        raise RefusedError("output root %s became a symlink" % root)
    cur = root
    for comp in rel.split(os.sep):
        cur = os.path.join(cur, comp)
        if os.path.islink(cur):
            raise RefusedError("%s is a symlink at write time" % cur)


def write_file_nofollow(root: str, path: str, data: bytes, mode: int = 0o644) -> None:
    assert_no_symlink_chain(root, os.path.dirname(path))
    st = _lstat(path)
    if st is not None and stat.S_ISLNK(st.st_mode):
        raise RefusedError("target %s is a symlink at write time" % path)
    d = os.path.dirname(path)
    tmp = os.path.join(d, ".%s.tmp.%d.%d" % (os.path.basename(path), os.getpid(), time.monotonic_ns() % 1000000007))
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_BINARY", 0)
    fd = os.open(tmp, flags, mode)
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


