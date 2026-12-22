#!/usr/bin/env bash
# //puncho - SB0 (Linux x64 port): builds Steam Audio 4.8.1's libphonon.so without Intel IPP
# for the acoustic bake (WP-SB0), mirroring build_phonon.cmd for Linux x64 (GCC, CMake, Make).
#
# Usage:  build_phonon_linux.sh [release | deps | control | p0001 | measure | all]
#   release  (default) ensure deps, build patches 0001 + 0002, run every check & phonon_test,
#            then atomically copy verified libphonon.so to bin/linux64/libphonon.so
#   deps     fetch and build the five pinned dependencies once (network) and archive them
#            under steam-audio-build/deps-archive-linux so later builds need no network
#   control  no patch: the control with no iplLocalPatchLevel (not delivered)
#   p0001    0001 only: the control whose patch level is 0x1 (not delivered)
#   measure  0001 + 0002 with -DIPL_LOCAL_MEASURE=1 (patch level 0x80000003; NEVER delivered)
#   all      deps, control, p0001, measure, release
#
# Paths: the pristine tree steam-audio-4.8.1 is NEVER modified (R-SB0-1). Each variant is a
# fresh copy of its core/ in steam-audio-build/linux-<variant>/core, patched there, built in
# linux-<variant>/build, and verified before bin/linux64/libphonon.so is updated atomically.
#
# On any failure, neo/libs/steamaudio/bin/linux64/libphonon.so keeps its previous contents.

set -euo pipefail

LIBS="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PATCHES="$LIBS/patches"

# Locate pristine steam-audio-4.8.1 without modifying it.
# Checks STEAMAUDIO_PRISTINE if set, otherwise walks upward from four levels above LIBS
# (works for both claudespace/rbdoom and nested worktrees like claudespace/work/.../rbdoom).
PRISTINE="${STEAMAUDIO_PRISTINE:-}"
ROOT=""
if [ -n "$PRISTINE" ]; then
    ROOT="$(cd "$(dirname "$PRISTINE")" && pwd)"
else
    search_dir="$(cd "$LIBS/../../../.." && pwd)"
    while true; do
        if [ -f "$search_dir/steam-audio-4.8.1/core/CMakeLists.txt" ]; then
            ROOT="$search_dir"
            PRISTINE="$ROOT/steam-audio-4.8.1"
            break
        fi
        parent_dir="$(dirname "$search_dir")"
        if [ "$parent_dir" = "$search_dir" ]; then
            break
        fi
        search_dir="$parent_dir"
    done
fi

if [ -z "$PRISTINE" ] || [ ! -f "$PRISTINE/core/CMakeLists.txt" ]; then
    echo "build_phonon_linux: no pristine tree found (set STEAMAUDIO_PRISTINE or place steam-audio-4.8.1 above repo)" >&2
    exit 1
fi

WORK="${STEAMAUDIO_WORK:-$ROOT/steam-audio-build}"
ARCHIVE="$WORK/deps-archive-linux"
JOBS="${STEAMAUDIO_JOBS:-16}"
MODE="${1:-release}"

for tool in gcc g++ cmake make python3 git readelf nm objcopy strip sha256sum; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "build_phonon_linux: required tool '$tool' not found on PATH" >&2
        exit 1
    fi
done

mkdir -p "$WORK"
echo "build_phonon_linux: $MODE start $(date -Iseconds)"
echo "build_phonon_linux: pristine=$PRISTINE"
echo "build_phonon_linux: work=$WORK"

# ==================================================================================================
# deps - fetch/build the 5 pinned dependencies (zlib, mysofa, flatbuffers, pffft, catch) once
# ==================================================================================================
fetch_one() {
    local fetch_dir="$1"
    local dep="$2"
    local policy="$3"
    echo "build_phonon_linux: fetching dependency $dep (CMAKE_POLICY_VERSION_MINIMUM='${policy}')"
    (
        cd "$fetch_dir/core/build"
        export CMAKE_BUILD_PARALLEL_LEVEL="$JOBS"
        if [ -n "$policy" ]; then
            CMAKE_POLICY_VERSION_MINIMUM="$policy" python3 get_dependencies.py -p linux -a x64 --dependency "$dep"
        else
            unset CMAKE_POLICY_VERSION_MINIMUM
            python3 get_dependencies.py -p linux -a x64 --dependency "$dep"
        fi
    )
}

build_deps() {
    if [ -f "$ARCHIVE/complete.txt" ]; then
        echo "build_phonon_linux: dependencies from $ARCHIVE"
        return 0
    fi

    local fetch_dir="$WORK/fetch-linux"
    rm -rf "$fetch_dir"
    mkdir -p "$fetch_dir/core"
    cp -a "$PRISTINE/core/build" "$fetch_dir/core/build"

    # Linux GCC 16 / modern Abseil compatibility patch for pinned flatbuffers (applied ONLY inside
    # temporary fetch workspace; pristine steam-audio-4.8.1 is never touched):
    # 1. Guard absl/strings/string_view.h fallback behind C++17 so C++11/C++14 builds of flatc and
    #    Steam Audio core do not include system C++17-only Abseil headers.
    # 2. Downgrade -Werror=unused-but-set-variable for GCC (matches the existing osx workaround in
    #    dependencies.json for src/idl_gen_rust.cpp).
    cat > "$fetch_dir/core/build/flatbuffers-linux-gcc16.patch" <<'EOF'
diff --git a/CMakeLists.txt b/CMakeLists.txt
index 3987eac9..70257fec 100644
--- a/CMakeLists.txt
+++ b/CMakeLists.txt
@@ -223,7 +223,7 @@ elseif(CMAKE_COMPILER_IS_GNUCXX)
       "${CMAKE_CXX_FLAGS} -std=c++0x")
   endif(CYGWIN)
   set(CMAKE_CXX_FLAGS
-    "${CMAKE_CXX_FLAGS} -Wall -pedantic -Werror -Wextra -Werror=shadow")
+    "${CMAKE_CXX_FLAGS} -Wall -pedantic -Werror -Wextra -Werror=shadow -Wno-error=unused-but-set-variable")
   set(FLATBUFFERS_PRIVATE_CXX_FLAGS "-Wold-style-cast")
   if (CMAKE_CXX_COMPILER_VERSION VERSION_GREATER 4.4)
     if (CMAKE_CXX_COMPILER_VERSION VERSION_GREATER 7.0)
diff --git a/include/flatbuffers/base.h b/include/flatbuffers/base.h
index 95573806..c7be60d4 100644
--- a/include/flatbuffers/base.h
+++ b/include/flatbuffers/base.h
@@ -213,7 +213,7 @@ namespace flatbuffers {
       }
       #define FLATBUFFERS_HAS_STRING_VIEW 1
     // Check for absl::string_view
-    #elif __has_include("absl/strings/string_view.h")
+    #elif __has_include("absl/strings/string_view.h") && (__cplusplus >= 201703L)
       #include "absl/strings/string_view.h"
       namespace flatbuffers {
         typedef absl::string_view string_view;
EOF

    python3 - "$fetch_dir/core/build/dependencies.json" <<'PYEOF'
import json, sys
p = sys.argv[1]
with open(p, "r", encoding="utf-8") as f:
    data = json.load(f)
data["flatbuffers"]["fetch"]["patch"] = "flatbuffers-linux-gcc16.patch"
with open(p, "w", encoding="utf-8") as f:
    json.dump(data, f, indent=4)
PYEOF

    # zlib before mysofa: mysofa builds against the static zlib in deps/
    fetch_one "$fetch_dir" zlib ""
    fetch_one "$fetch_dir" mysofa "3.15"
    fetch_one "$fetch_dir" flatbuffers "3.5"
    fetch_one "$fetch_dir" pffft "3.15"
    fetch_one "$fetch_dir" catch ""

    if [ -e "$fetch_dir/core/deps/ipp" ]; then
        echo "build_phonon_linux: CHECK FAILED: dependency fetch created core/deps/ipp" >&2
        exit 1
    fi

    rm -rf "$ARCHIVE"
    mkdir -p "$ARCHIVE/licenses"
    cp -a "$fetch_dir/core/deps" "$ARCHIVE/deps"
    cp -f "$fetch_dir/core/deps-build/flatbuffers/src/flatbuffers/LICENSE.txt" "$ARCHIVE/licenses/flatbuffers-LICENSE"
    cp -f "$fetch_dir/core/deps-build/zlib/src/zlib/LICENSE" "$ARCHIVE/licenses/zlib-LICENSE"
    printf 'the five Linux x64 dependencies of build_phonon_linux.sh, fetched %s\n' "$(date -Iseconds)" > "$ARCHIVE/complete.txt"
    echo "build_phonon_linux: archived dependencies into $ARCHIVE"
}

# ==================================================================================================
# check_phonon_linux - dlopen/dlsym probe verifying iplLocalPatchLevel and all 22 PHONON_GET exports
# ==================================================================================================
build_probe() {
    local tools_dir="$WORK/tools"
    local probe_src="$tools_dir/check_phonon_linux.c"
    local probe_bin="$tools_dir/check_phonon_linux"
    mkdir -p "$tools_dir"

    cat > "$probe_src" <<'CEOF'
/* Linux dlopen/dlsym verification probe for libphonon.so.
   Verifies iplLocalPatchLevel() matches the expected level and every export listed in
   neo/tools/compilers/dmap/acoustic_phonon.cpp resolves non-NULL. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int (*patch_level_fn)(void);

static const char* const kRequiredExports[] = {
    "iplContextCreate",
    "iplContextRelease",
    "iplSceneCreate",
    "iplSceneRelease",
    "iplSceneCommit",
    "iplSceneSaveOBJ",
    "iplStaticMeshCreate",
    "iplStaticMeshRelease",
    "iplStaticMeshAdd",
    "iplProbeBatchCreate",
    "iplProbeBatchRelease",
    "iplProbeBatchAddProbe",
    "iplProbeBatchCommit",
    "iplProbeBatchGetEnergyField",
    "iplEnergyFieldCreate",
    "iplEnergyFieldRelease",
    "iplEnergyFieldGetData",
    "iplEnergyFieldGetNumBins",
    "iplEnergyFieldGetBand",
    "iplReflectionsBakerBake",
    "iplReflectionsBakerCancelBake",
    "iplReflectionsBakerGetLastProbeStats"
};

int main(int argc, char** argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: check_phonon_linux <libphonon.so> <expected-level|missing>\n");
        return 2;
    }

    const char* so_path = argv[1];
    const char* want_str = argv[2];

    void* handle = dlopen(so_path, RTLD_NOW);
    if (!handle) {
        fprintf(stderr, "CHECK FAILED: dlopen(%s, RTLD_NOW) failed: %s\n", so_path, dlerror());
        return 2;
    }

    dlerror();
    patch_level_fn level_fn = (patch_level_fn)dlsym(handle, "iplLocalPatchLevel");
    const char* err = dlerror();

    int expect_probe_stats = 0;
    if (strcmp(want_str, "missing") == 0) {
        if (level_fn != NULL) {
            fprintf(stderr, "CHECK FAILED: expected iplLocalPatchLevel missing, got 0x%x\n", level_fn());
            dlclose(handle);
            return 1;
        }
        printf("check ok: iplLocalPatchLevel missing (as expected)\n");
    } else {
        if (level_fn == NULL || err != NULL) {
            fprintf(stderr, "CHECK FAILED: dlsym(iplLocalPatchLevel) failed: %s\n", err ? err : "NULL");
            dlclose(handle);
            return 1;
        }
        unsigned int got = level_fn();
        unsigned int want = (unsigned int)strtoul(want_str, NULL, 0);
        if (got != want) {
            fprintf(stderr, "CHECK FAILED: iplLocalPatchLevel() returned 0x%x, expected 0x%x\n", got, want);
            dlclose(handle);
            return 1;
        }
        printf("check ok: iplLocalPatchLevel() == 0x%x\n", got);
        if ((want & 0x2u) != 0) {
            expect_probe_stats = 1;
        }
    }

    size_t total = sizeof(kRequiredExports) / sizeof(kRequiredExports[0]);
    size_t check_count = expect_probe_stats ? total : (total - 1);
    size_t ok_count = 0;
    for (size_t i = 0; i < check_count; ++i) {
        dlerror();
        void* sym = dlsym(handle, kRequiredExports[i]);
        const char* sym_err = dlerror();
        if (sym == NULL || sym_err != NULL) {
            fprintf(stderr, "CHECK FAILED: missing export %s (%s)\n",
                    kRequiredExports[i], sym_err ? sym_err : "NULL");
            dlclose(handle);
            return 1;
        }
        ++ok_count;
    }

    printf("check ok: all %zu/%zu PHONON_GET exports resolved non-NULL via dlopen(RTLD_NOW)/dlsym\n",
           ok_count, check_count);

    dlclose(handle);
    return 0;
}
CEOF

    gcc -O2 -Wall -Wextra "$probe_src" -o "$probe_bin" -ldl
}

# ==================================================================================================
# verify_elf_and_ipp - Check 1 (Zero IPP) and Check 2 (DT_RUNPATH == [$ORIGIN] & system DT_NEEDED)
# ==================================================================================================
verify_elf_and_ipp() {
    local vdir="$1"
    local so="$vdir/build/src/core/libphonon.so"
    local cache="$vdir/build/CMakeCache.txt"

    # --- Check 1: Zero IPP ---
    if [ -e "$vdir/core/deps/ipp" ]; then
        echo "CHECK FAILED: $vdir/core/deps/ipp exists" >&2
        exit 1
    fi
    echo "check ok: no core/deps/ipp"

    if ! grep -q '^STEAMAUDIO_ENABLE_IPP:BOOL=OFF$' "$cache"; then
        echo "CHECK FAILED: CMakeCache.txt lacks STEAMAUDIO_ENABLE_IPP:BOOL=OFF" >&2
        exit 1
    fi
    echo "check ok: CMakeCache.txt STEAMAUDIO_ENABLE_IPP:BOOL=OFF"

    if grep -E '^IPP_[A-Za-z0-9_]*:[A-Z]+=.+$' "$cache" | grep -vq 'NOTFOUND'; then
        echo "CHECK FAILED: CMakeCache.txt holds a found IPP path" >&2
        exit 1
    fi

    local pffft_line
    pffft_line="$(grep -E '^PFFFT_LIBRARY:[A-Z]+=.+$' "$cache" || true)"
    if [ -z "$pffft_line" ] || echo "$pffft_line" | grep -q 'NOTFOUND'; then
        echo "CHECK FAILED: CMakeCache.txt has no PFFFT_LIBRARY" >&2
        exit 1
    fi
    echo "check ok: CMakeCache.txt PFFFT found: $pffft_line"

    local core_build_make="$vdir/build/src/core/CMakeFiles/core.dir/build.make"
    local core_flags_make="$vdir/build/src/core/CMakeFiles/core.dir/flags.make"
    if ! grep -q 'pffft_fft.cpp' "$core_build_make" \
        || grep -q 'ipp_fft.cpp' "$core_build_make" \
        || grep -q 'ipp_array_math.cpp' "$core_build_make" \
        || grep -q 'IPL_ENABLE_IPP' "$core_flags_make"; then
        echo "CHECK FAILED: core build rules reference IPP or omit pffft_fft.cpp" >&2
        exit 1
    fi
    echo "check ok: core compiles pffft_fft.cpp without IPL_ENABLE_IPP or ipp_*.cpp"

    local ipp_syms
    ipp_syms="$(nm -D "$so" | grep -iE '(^|_)ipp(s|core|i|vm|m|ch|cc|dc|cv)[A-Za-z0-9_]{2,}' || true)"
    if [ -n "$ipp_syms" ]; then
        echo "CHECK FAILED: IPP symbols found in $so:" >&2
        echo "$ipp_syms" >&2
        exit 1
    fi

    # Raw binary scan matching phonon_build.py's IPP_NAME regex on both libphonon.so and .dbg
    python3 - "$so" "${so}.dbg" <<'PYEOF'
import os, re, sys
pat = re.compile(rb'(?<![A-Za-z0-9_])_?ipp(s|core|i|vm|m|ch|cc|dc|cv)[A-Z_][A-Za-z0-9_]{2,}')
for path in sys.argv[1:]:
    if not os.path.exists(path):
        continue
    data = open(path, 'rb').read()
    m = pat.search(data)
    if m:
        print(f"CHECK FAILED: {path} contains IPP symbol name {m.group(0).decode('ascii', 'replace')}", file=sys.stderr)
        sys.exit(1)
PYEOF
    echo "check ok: zero IPP symbols in nm -D and binary scan of libphonon.so / libphonon.so.dbg"

    # --- Check 2: DT_RUNPATH == [$ORIGIN] and system-only DT_NEEDED ---
    local dyn
    dyn="$(readelf -d "$so")"

    if ! echo "$dyn" | grep -Fq 'Library runpath: [$ORIGIN]'; then
        echo "CHECK FAILED: $so does not have RUNPATH [\$ORIGIN]" >&2
        echo "$dyn" | grep -E 'RUNPATH|RPATH' >&2 || true
        exit 1
    fi
    echo "check ok: DT_RUNPATH is [\$ORIGIN]"

    local needed_list
    needed_list="$(echo "$dyn" | sed -n 's/.*(NEEDED).*Shared library: \[\(.*\)\]/\1/p')"
    if [ -z "$needed_list" ]; then
        echo "CHECK FAILED: readelf -d listed no NEEDED libraries" >&2
        exit 1
    fi

    local lib
    while IFS= read -r lib; do
        case "$lib" in
            libc.so.6|libm.so.6|libstdc++.so.6|libgcc_s.so.1|libpthread.so.0|libdl.so.2|ld-linux-x86-64.so.2)
                ;;
            *)
                echo "CHECK FAILED: non-system DT_NEEDED dependency in $so: $lib" >&2
                exit 1
                ;;
        esac
    done <<< "$needed_list"
    echo "check ok: DT_NEEDED system-only: $(echo "$needed_list" | paste -sd ',' - | sed 's/,/, /g')"
}

# ==================================================================================================
# build_variant <vname> "<patches in order>" <measure 0/1> <expected patch level>
# ==================================================================================================
build_variant() {
    local vname="$1"
    local vpatches="$2"
    local vmeasure="$3"
    local want_level="$4"
    local vdir="$WORK/linux-$vname"

    echo "build_phonon_linux: variant linux-$vname start $(date -Iseconds)"
    rm -rf "$vdir"
    mkdir -p "$vdir"

    # Copy pristine core/ (never modifying pristine), create empty sibling dirs for post-build copies,
    # and copy archived Linux dependencies into core/deps.
    cp -a "$PRISTINE/core" "$vdir/core"
    mkdir -p "$vdir/fmod" "$vdir/unity" "$vdir/unreal" "$vdir/wwise"
    cp -a "$ARCHIVE/deps" "$vdir/core/deps"

    # Apply patches in order with GIT_CEILING_DIRECTORIES="$vdir" so git never escapes into an outer repo.
    # Strip CR on the fly because the repo patches use CRLF while pristine core/ uses LF.
    if [ -n "$vpatches" ]; then
        (
            cd "$vdir/core"
            export GIT_CEILING_DIRECTORIES="$vdir"
            unset GIT_DIR GIT_WORK_TREE
            local p
            for p in $vpatches; do
                if [ ! -f "$PATCHES/$p" ]; then
                    echo "build_phonon_linux: missing patch $PATCHES/$p" >&2
                    exit 1
                fi
                tr -d '\r' < "$PATCHES/$p" | git apply --check -p1
                tr -d '\r' < "$PATCHES/$p" | git apply -p1
                echo "build_phonon_linux: applied $p"
            done
        )
    fi

    local -a extra_flags=()
    if [ "$vmeasure" = "1" ]; then
        extra_flags+=("-DIPL_LOCAL_MEASURE=1")
    fi

    # Configure with all options pinned (mirroring build_phonon.cmd) and hermetic deps/ paths so
    # system shared libraries (e.g. /usr/lib/libmysofa.so or /usr/lib/libz.so) are never picked up.
    cmake -G "Unix Makefiles" -S "$vdir/core" -B "$vdir/build" \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_SHARED_LIBS=ON \
        -DSTEAMAUDIO_ENABLE_IPP=OFF -DSTEAMAUDIO_ENABLE_MKL=OFF -DSTEAMAUDIO_ENABLE_FFTS=OFF \
        -DSTEAMAUDIO_ENABLE_EMBREE=OFF -DSTEAMAUDIO_ENABLE_RADEONRAYS=OFF -DSTEAMAUDIO_ENABLE_TRUEAUDIONEXT=OFF \
        -DSTEAMAUDIO_ENABLE_AVX=ON -DSTEAMAUDIO_ENABLE_OCTAVE_BANDS=OFF \
        -DSTEAMAUDIO_BUILD_TESTS=ON -DSTEAMAUDIO_BUILD_BENCHMARKS=OFF -DSTEAMAUDIO_BUILD_SAMPLES=OFF \
        -DSTEAMAUDIO_BUILD_ITESTS=OFF -DSTEAMAUDIO_BUILD_DOCS=OFF \
        -DZLIB_USE_STATIC_LIBS=ON \
        -DZLIB_INCLUDE_DIR="$vdir/core/deps/zlib/include" \
        -DZLIB_LIBRARY="$vdir/core/deps/zlib/lib/linux-x64/release/libz.a" \
        -DMySOFA_INCLUDE_DIR="$vdir/core/deps/mysofa/include" \
        -DMySOFA_LIBRARY="$vdir/core/deps/mysofa/lib/linux-x64/release/libmysofa.a" \
        -DMySOFA_LIBRARY_DEBUG="$vdir/core/deps/mysofa/lib/linux-x64/release/libmysofa.a" \
        -DPFFFT_INCLUDE_DIR="$vdir/core/deps/pffft/include" \
        -DPFFFT_LIBRARY="$vdir/core/deps/pffft/lib/linux-x64/release/libpffft.a" \
        -DFlatBuffers_INCLUDE_DIR="$vdir/core/deps/flatbuffers/include" \
        -DFlatBuffers_EXECUTABLE="$vdir/core/deps/flatbuffers/bin/linux-x64/flatc" \
        -DCatch_INCLUDE_DIR="$vdir/core/deps/catch/include" \
        -DCMAKE_BUILD_RPATH='$ORIGIN' -DCMAKE_INSTALL_RPATH='$ORIGIN' \
        -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON \
        ${extra_flags[@]+"${extra_flags[@]}"} \
        > "$WORK/linux-$vname-configure.log" 2>&1

    echo "build_phonon_linux: variant linux-$vname build start $(date -Iseconds)"
    cmake --build "$vdir/build" --target phonon phonon_test -j "$JOBS" \
        > "$WORK/linux-$vname-build.log" 2>&1
    echo "build_phonon_linux: variant linux-$vname build end $(date -Iseconds)"

    # Checks 1 & 2: zero IPP, DT_RUNPATH == [$ORIGIN], system-only DT_NEEDED
    verify_elf_and_ipp "$vdir"

    # Check 3: phonon_test unit tests
    (
        cd "$vdir/core/src/test"
        "$vdir/build/src/test/phonon_test" "~[ReflectionSimulator]" \
            > "$WORK/linux-$vname-phonon_test.log" 2>&1
    )
    echo "check ok: phonon_test \"~[ReflectionSimulator]\" passed"

    if [ -n "$vpatches" ]; then
        (
            cd "$vdir/core/src/test"
            "$vdir/build/src/test/phonon_test" \
                "Multi-threaded implementations of CPUReflectionSimulator produce comparable results." \
                > "$WORK/linux-$vname-phonon_test_simulator.log" 2>&1
        )
        echo "check ok: phonon_test multi-threaded CPUReflectionSimulator passed"
    fi

    # Check 4: iplLocalPatchLevel() and all PHONON_GET exports via dlopen/dlsym
    build_probe
    "$WORK/tools/check_phonon_linux" "$vdir/build/src/core/libphonon.so" "$want_level"

    # Copy built outputs into variant bin/
    mkdir -p "$vdir/bin"
    local soname="libphonon.so"
    if [ "$vmeasure" = "1" ]; then
        soname="libphonon_measure.so"
    fi
    cp -f "$vdir/build/src/core/libphonon.so" "$vdir/bin/$soname"
    if [ -f "$vdir/build/src/core/libphonon.so.dbg" ]; then
        cp -f "$vdir/build/src/core/libphonon.so.dbg" "$vdir/bin/${soname}.dbg"
    fi
    echo "build_phonon_linux: variant linux-$vname done $(date -Iseconds)"
}

# ==================================================================================================
# release - build linux-release (0001 + 0002), verify all 4 checks, atomically deliver libphonon.so
# ==================================================================================================
build_release() {
    build_variant release "0001-repeatable-bake.patch 0002-probe-stats.patch" 0 "0x3"

    local src_so="$WORK/linux-release/bin/libphonon.so"
    local dst_dir="$LIBS/bin/linux64"
    local dst_so="$dst_dir/libphonon.so"

    mkdir -p "$dst_dir"
    cp -f "$src_so" "${dst_so}.new"
    mv -f "${dst_so}.new" "$dst_so"

    echo "build_phonon_linux: delivered $dst_so"
    sha256sum "$dst_so"
    ls -lh "$dst_so"
}

case "$MODE" in
    deps)
        build_deps
        ;;
    control)
        build_deps
        build_variant control "" 0 "missing"
        ;;
    p0001)
        build_deps
        build_variant p0001 "0001-repeatable-bake.patch" 0 "0x1"
        ;;
    measure)
        build_deps
        build_variant measure "0001-repeatable-bake.patch 0002-probe-stats.patch" 1 "0x80000003"
        ;;
    release)
        build_deps
        build_release
        ;;
    all)
        build_deps
        build_variant control "" 0 "missing"
        build_variant p0001 "0001-repeatable-bake.patch" 0 "0x1"
        build_variant measure "0001-repeatable-bake.patch 0002-probe-stats.patch" 1 "0x80000003"
        build_release
        ;;
    *)
        echo "build_phonon_linux: unknown mode '$MODE' (expected: release, deps, control, p0001, measure, all)" >&2
        exit 1
        ;;
esac

echo "build_phonon_linux: $MODE done $(date -Iseconds)"
