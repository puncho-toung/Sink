"""mkfixdiffs.py: writes phase7/sk/fix-<n>.diff, one per fix candidate, against rbdoom-u7-ref ( paths a/neo/..., b/neo/... ).
Each changed block of my tree's fix files is given to one fix by a word it contains; a fix's diff is the reference file
with only that fix's blocks applied. Test code ( selftest ) is in other files and is not part of any diff."""
import difflib, os

REF = r"D:\NecroGame\claudespace\rbdoom-u7-ref\neo"
MINE = r"D:\NecroGame\claudespace\rbdoom-u7-sk\neo"
OUT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# fix number -> ( title, [ ( file, [ words that mark its blocks ] ) ] )
FIXES = {
    1: ("F1 and F3: BlendAnim decodes only clips of the model's joint count, each synced clip with its own frames; "
        "CheckModelHierarchy compares the joints both have",
        [("d3xp/anim/Anim_Blend.cpp", ["NumJoints() != numJoints", "NumJoints() == numJoints", "Min( ( int )frame"]),
         ("d3xp/anim/Anim.cpp", ["numCommon"])]),
    2: ("F4: setSyncedAnimWeight refuses clip numbers past the alias's clips",
        [("d3xp/anim/Anim_Blend.cpp", ["num >= anim->NumAnims()"])]),
    3: ("F5 and F6: md5anim frame rate 0 and md5mesh weights outside their list are load errors, as other broken input",
        [("d3xp/anim/Anim.cpp", ["frameRate <= 0"]),
         ("renderer/Model_md5.cpp", ["numWeightsForVertex[ i ] <= 0", "parser.Error( \"Vertices reference"])]),
    4: ("F7: ConvertTimeToFrame in 64 bits",
        [("d3xp/anim/Anim.cpp", ["int64", "( int )( frameNum"])]),
    5: ("F2: a kept skinned snapshot built in the other r_useGPUSkinning mode is built again",
        [("renderer/RenderCommon.h", ["dynamicModelGpuSkinned"]), ("renderer/RenderEntity.cpp", ["dynamicModelGpuSkinned"]),
         ("renderer/tr_frontend_addmodels.cpp", ["dynamicModelGpuSkinned"])]),
    6: ("F8: skinned glTF vertices and inverted default pose from the inverse bind matrices",
        [("renderer/Model_gltf.cpp", [""])]),
}


def read(path):
    with open(path, encoding="utf-8", newline="") as f:
        return f.read().splitlines(keepends=True)


def unified(a, b, fa, fb, n=3):
    """difflib.unified_diff without autojunk ( which, on files of thousands of lines, takes braces and blank lines for
    junk and writes most of the file as changed )"""
    out = []
    sm = difflib.SequenceMatcher(None, a, b, autojunk=False)
    for group in sm.get_grouped_opcodes(n):
        if not out:
            out += ["--- %s\n" % fa, "+++ %s\n" % fb]
        i1, i2, j1, j2 = group[0][1], group[-1][2], group[0][3], group[-1][4]
        out.append("@@ -%d,%d +%d,%d @@\n" % (i1 + 1, i2 - i1, j1 + 1, j2 - j1))
        for tag, x1, x2, y1, y2 in group:
            if tag == "equal":
                out += [" " + l for l in a[x1:x2]]
            else:
                out += ["-" + l for l in a[x1:x2]] + ["+" + l for l in b[y1:y2]]
    return out


def blocks(a, b):
    """the changed blocks of b against a, as ( i1, i2, j1, j2 ) opcodes, neighbours within 3 lines merged"""
    ops = [op for op in difflib.SequenceMatcher(None, a, b, autojunk=False).get_opcodes() if op[0] != "equal"]
    merged = []
    for tag, i1, i2, j1, j2 in ops:
        if merged and i1 - merged[-1][1] <= 3:
            p = merged[-1]
            merged[-1] = (p[0], i2, p[2], j2)
        else:
            merged.append((i1, i2, j1, j2))
    return merged


def main():
    claimed = {}
    for n, (title, parts) in sorted(FIXES.items()):
        out = []
        for rel, words in parts:
            a = read(os.path.join(REF, rel)); b = read(os.path.join(MINE, rel))
            mine = []
            for blk in blocks(a, b):
                text = "".join(b[blk[2]:blk[3]]) + "".join(a[blk[0]:blk[1]])
                if any(w in text for w in words):
                    key = (rel, blk)
                    assert key not in claimed, ("block claimed twice", rel, blk, claimed.get(key), n)
                    claimed[key] = n
                    mine.append(blk)
            patched = list(a)
            for i1, i2, j1, j2 in sorted(mine, reverse=True):
                patched[i1:i2] = b[j1:j2]
            out += unified(a, patched, "a/neo/" + rel, "b/neo/" + rel)
        path = os.path.join(OUT, "fix-%d.diff" % n)
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write("# fix-%d ( proposal ): %s\n" % (n, title))
            f.writelines(out)
        print(path, sum(1 for l in out if l.startswith(("+", "-")) and not l.startswith(("+++", "---"))), "changed lines")
    # every changed block of the fix files belongs to exactly one fix
    for rel in sorted({rel for _, parts in FIXES.values() for rel, _ in parts}):
        a = read(os.path.join(REF, rel)); b = read(os.path.join(MINE, rel))
        for blk in blocks(a, b):
            assert (rel, blk) in claimed, ("block of no fix", rel, blk, "".join(b[blk[2]:blk[3]])[:200])


main()
