# Phase 7: the found bugs fixed, and an exhaustive hunt through collision, skinning and the DX12 renderer. Rules for every agent (2026-12-17)

## The owner's order, in their words

- "Fix the DX12 specific bugs in the renderer and collision that have been found, and if more are found, consult with another fable subagent to see if they're worth acting upon. These are foundational building blocks of the engine that everything else has to depend upon, troubleshooting problems in this down the road is going to be a pain in the ass, so I need exhaustive testing and bugfinding to make sure the skinning and collision work."
- "No hacky fixes that break from trivial changes, and no cooking the test suites to make things pass if a task is tedious."
- Standing, from the day before: "When you find shit like that, investigate it instead of going 'I don't know, it could be this or that', the whole fucking point of the task is to definitively find out what 'IT' is."

What that means for your work:

1. **A finding ends in one cause.** Not "it could be A or B". Read or run until it is one; where that is impossible, say exactly what stands in the way and what would have to be read or run.
2. **A fix removes the cause for every input**, not for the input that showed it. No special case shaped like the test, no constant sized to today's data, no limit raised until the symptom goes. If the sound fix is large, say so and describe it; do not ship the small wrong one.
3. **A test is evidence, and a failing test is a finding.** Never loosen a tolerance, drop cases, change a reference value, shorten a run or skip a test to get a pass. If you believe a reference value itself is wrong, prove why and report it; do not replace it. A tedious test is run in full or reported as not run.
4. **Say what you did not do.** Every report ends with what was not read, not run and not proven.

## Who works where

| Name | Model | Tree (edits only here) | Job |
|---|---|---|---|
| director | Fable | `D:\NecroGame\claudespace\rbdoom-unified` (main; branch `steam-audio-unified0.92`) | fixes the collision file bugs already found; merges what the others deliver; final tests |
| `cm` | Opus | `D:\NecroGame\claudespace\rbdoom-u7-cm` | hunts and tests collision |
| `sk` | Opus | `D:\NecroGame\claudespace\rbdoom-u7-sk` | hunts and tests skinning and animation |
| `dx` | Fable | `D:\NecroGame\claudespace\rbdoom-u7-dx` | fixes the DX12 renderer bugs already found; second read of the pacing fix |

A second Fable judges new findings later; it is not you.

- The engine is an RBDOOM-3-BFG fork (id Tech 4, C++17, idLib, NVRHI on D3D12 and Vulkan), about 125 MB of source under `neo`.
- Each `rbdoom-u7-*` tree is a plain copy of main as it stood at 2026-12-17 10:40: HEAD `80ccf968` plus 14 uncommitted files (the DX12 pacing fix and five older fixes). `D:\NecroGame\claudespace\rbdoom-u7-ref\neo` is the same state, read-only: **diff against it** to show what you changed. Its own build folder is `<tree>\build-mx`, already configured like the main one (Release with a `.map`; Optick, the sound mixer and the Steam Audio bake ON). Do not re-run the configure step.
- The copies are not git trees. For history only: `git -c safe.directory=* -C D:\NecroGame\claudespace\rbdoom-unified --no-pager log|show|blame|diff ...`, with `--ignore-submodules=all` on `diff` and `status`. No commit, stash, checkout, reset or push by anyone, anywhere.
- You change no file outside your tree, your save folder (below) and your phase 7 folder. You never touch another agent's tree, main, or `rbdoom-u7-ref`.
- Your own files (notes, scripts, test maps, diffs, the report) go into `D:\NecroGame\claudespace\plans\merged-build-review-2026-12-15\phase7\<your name>\`. Windows ignores case in file names: do not name two files apart by case alone.

## Building and running

Python is `D:\NecroGame\claudespace\TOOLS\python\python.exe` (3.11); the shell is Git Bash and has no `python3`. A Bash command over about 8 KB is cut short without a word: put longer scripts into a file and run the file. Run anything that may take over two minutes in the background.

- **Build:** `python D:\NecroGame\claudespace\plans\merged-build-review-2026-12-15\phase7\tools\build.py <name> [--config Debug] [--target rbdmap]`. It prints the errors, keeps the whole output in `phase7\logs\build-<name>-NN.log`, and copies a good game exe to `phase7\bin\<name>-NN.exe`. Test that copy. The first build of a tree is a full one, about 5 to 10 minutes while others build; later ones are incremental. A Debug build (`--config Debug`, exe copy `<name>-NN-dbg.exe`) has the asserts and is welcome for hunting.
- **A Debug build rewrites your compiled shaders (found 10:25):** Debug passes `--embedPDB` / `--PDB` to the shader compiler, Release `--stripReflection`, both into `<tree>\base\renderprogs2`, and a later Release build does not write them again. The code in them is the same (`-O3` both), the files are up to seven times larger. Where a result depends on shader bytes or shader load time, delete `<tree>\base\renderprogs2\dxil_rz`, `spirv_rz` and `dev` and build Release again first. Never run two builds of one tree at once: both write that folder and one fails.
- **Run:** `python ...\phase7\tools\rigrun.py <name> LABEL MAP CFG --exe <exe> [--timeout S] [+set name value ...]`. Read its head comment. Each agent has its own save folder, `D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-<name>\base`, made at the first run: your cfgs, caches (`generated\`), console log, screenshots, and a link to your own tree's compiled shaders. The log of a run is copied to `phase7\logs\run-<name>-LABEL.log`. At most two games run at once; a third waits its turn.
- **Your own game data (added 10:08):** the engine writes into `fs_basepath`, not only into the save folder: a map's rebuilt `.cm`, every `generated\collision\*.bcmodel`, every output of `rbdmap`. So each agent also has its own base, `testrig\base-<name>` (made by `tools\mkbase.py`, used by `rigrun.py` since 10:08): its `base\maps` and `base\generated` are your own copies, every other folder is a link to the shared data and must not be written into or deleted. The old shared `testrig\base` and `testrig\save` are read-only for everyone: never pass them to a game or to `rbdmap` as `fs_basepath` or `fs_savepath`.
- **Compile a map:** `python ...\phase7\tools\rigmap.py <name> MAP [rbdmap options]` (build the compiler first: `build.py <name> --target rbdmap`). It uses your base and save folder; the rig's `bmap.sh` does not, so do not use that. Put your own test maps into `testrig\save-<name>\base\maps` or `testrig\base-<name>\base\maps`, and start their names with your agent name (`cm_`, `sk_`, `dx_`).
- A frozen exe of the state all trees started from: `D:\NecroGame\claudespace\rbdoom-unified\build-mx\keep\RBDoom3BFG-pace-8.exe`. With it, `rigrun.py <name> X alphalabs4 dig.cfg --exe <that>` takes 18 s and must print the reference values below. Nothing in any `keep` folder is deleted or overwritten.
- A run is a muted 1280x720 window on the owner's screen. Keep it windowed: never borderless or full screen. Stop only processes you started, by their id.
- **Timing:** other agents build and run at the same time, and the RTX 3090 sits in idle power states at 60 Hz (a GPU pass takes 1.2 to 11 ms by power state alone). A time you measure is not evidence unless the effect is far above that noise (say why). Prove by counts, digests, bytes and logs. Mark any number the director must take again on a quiet machine.
- The engine cuts a long `+command` line without a word: put test steps into a `.cfg` in your save folder (each under 20 KB; it must end in `quit`), and pass only a few `+set`. `wait N` waits N frames. `setviewpos` takes the eye height: feet on a floor at z means z + about 68.
- The 132 cfgs of earlier sessions were copied into your save folder; read them as examples: `dig.cfg` (both digests), `cq2.cfg` (packed sectors against the legacy walk, ragdolls, fight, reload), `cq6a.cfg` (`cmVerifyBinary`, `cmDumpText`), `fight_spawn*.cfg`, `heavy.cfg` (72 monsters), `rag_body.cfg`, `corpse_*.cfg`, `gibsave.cfg`, `f_dbg.cfg` (the Debug round: fight, save, load, reloads, map changes). Tools of the rig, in `testrig\`: `fuzz.py`, `fuzzrun.py` (damaged collision files), `imgdiff.py`, `mkp2.py`, `mktb.py` (small test maps), `bmap.sh` (rbdmap), `savetest.py`, `mass.py`, `soak.py`. They were written for `testrig\save`: copy what you need into your phase 7 folder and adapt the copy; do not edit them. Do not run `setrp.sh` or `setscript.sh` (they re-point links every run shares).
- Machine: i9-10900K (20 threads), 64 GB, RTX 3090 with driver 561.09, Windows 10 LTSC, Visual Studio 2022 (MSVC 14.44).

## Reference values (alphalabs4, DX12 and Vulkan, every build since the skinning line; taken again today with the frozen exe)

- `clipTraceTest 10000 1`: digest `0xbbee187f`, second run equal.
- `clipSectorTest 10000 1`: set digest `0x48128b22`, order digest `0x6917c14c`, 0 missed, 0 wrong, pack parity 0 diffs.
- `simdTest`: "passed, every bit equal".
- A change that moves a digest is a change of behaviour: explain it to the bit or take it back.

## What is already known (do not report it again; a test that shows the fault is wanted)

The director is fixing these in main now; your tree still has them.

| Place (`neo\cm\CollisionModel_load.cpp` unless said; line numbers as in `rbdoom-u7-ref`) | What |
|---|---|
| `:6703` to `6716` (`TrmFromModel_r`) | copies a polygon's edges into `edges[16]` unchecked; a plate with 19 to 32 corners as a moveable's clip model writes outside the array |
| `:5456` to `5487` (`WriteBinaryModelV2`) | five lists grow 16 at a time: 1.5 GB copied for alphalabs4 |
| `:5761`, `:5740`, `:6647`, `:5804` | two model names share one `.bcmodel`; the file is taken without comparing its stored name; one more copy of the model at each spawn |
| `:6238` | a collision file is judged current by `GetGeometryCRC` alone (an XOR that cancels: a resized centred box or a changed material leaves it equal) |
| `:6606` against `renderer\Model_gltf.cpp:189` | a `.gltf` with a `.bin`: two different time stamps |
| `:6647` to `:6667` to `:5899`, `CollisionModel_files.cpp:1371` | a model without a cache is built and written inside the game tic of its first spawn |
| `:6069` (`FindModel`) | linear name search, three times an entity |
| `d3xp\Player.cpp:1102` | prints "Unknown stat 'desc'" every tic while the player stands on an item he cannot take |

Reports that hold the proofs: `..\phase6\HANDOFF.md` (start here: the whole state in 170 lines), `..\phase6\answer-cm-reader.md`, `answer-cm-writer.md`, `answer-dx12.md`, `answer-build.md`; `..\phase5\answer-fable-1.md` to `-3.md`. The skinning and collision line itself: `D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\impl\RESULTS.md`, `BASELINE.md`, `F1-bugs.md`, `R3\fixes.md`, `R4\fixes.md` (what five review rounds already found, fixed and refused).

## Do not

- Search recursively outside your tree's `neo`, the two plan folders named here and your own folders. Never search any `evidence` folder or the whole of `D:\NecroGame`.
- Write into `%USERPROFILE%\Desktop\D3-Sink-merged-build`, `D:\NecroGame\claudespace\NecroGameBuild`, `testrig\base`, `testrig\save`, another agent's `base-*` or `save-*`, any settings file of the owner's. Never delete a `base-*` folder or a link inside one: the links lead into the game's data. Change no driver, Windows or NVIDIA setting. Install nothing, download nothing, use no network.
- Spawn further agents or invoke skills. Read only the skill text your brief names.
- Trust a line number: confirm every `file:line` in the source before you cite it.

## The report (`phase7\<your name>\answer.md`; write it as you go, so nothing is lost if you are stopped)

Plain words. Findings ranked, most serious first. For each:
- place (`file:line` in your tree), what is wrong in one phrase;
- whether it is **stock** (already in the 2012 code), **the fork's** (before the skinning line), or **new** (the skinning/collision line `d5538196` and after, or the pacing fix);
- the proof: the code path, a number, a failing input, the test and its output;
- the smallest sound change (the corrected lines), and what else it touches (saved games, network state, cache files, both graphics APIs);
- how to check it: the test that fails before and passes after;
- **confirmed** (you read it in the source or measured it) or **not settled** (and what would settle it).

Then: the tests you wrote and ran (command, what they cover, result); every file you changed in your tree, one line each; and what you did not reach. No praise, no summary of the brief. Return to the director a digest of at most 40 lines; the report is the record.
