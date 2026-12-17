# What the agents were asked after their briefs (17 December, 11:55 to 14:05), and had not finished

The briefs in this folder are the first instructions. These came later, by message. None of them was finished when the agents were stopped.

## `judge`: batch 2 (the collision agent) and batch 3 (the skinning agent)

Batch 1 is done (`..\reports\second-opinion.md`). Still owed, as parts 3 and 4 of that report:

**Batch 2, collision** (`..\reports\collision-agent.md`, `..\unmerged\collision\`):
1. Each of F2 to F10 with its diff (fix-9, fix-7, fix-1, exp-8, fix-3, fix-4, fix-5, fix-6, fix-2): act now, do not act, or the owner's call. Confirm each defect in the source. Read each diff as a reviewer who expects a fault: is the cause removed for every input, or only for the cases the property test draws; can the change stop a body that moved freely before, or let one through; what does stock content rest on (doors, movers, ragdolls and projectiles ran on the old behaviour for years); does it touch saved games or network state. The cost of fix-3 (four culls removed from rotations) was not measured: say what must be measured before it goes in, and whether a sound cull can replace the unsound one.
2. F5 (Plücker lines from the model's origin) has no fix. Is a per-edge origin the sound design (the point is consistency between the two polygons that share an edge: a trace must not slip between them), what else would be (the permuted inner products in double; lines relative to the trace's start as in exp-8, and why 9 of 1,000 long traces then flip), and what proof must a fix bring.
3. The rebuild-session difference (N-2 / the agent's F1) is fixed in `ee5881e9` by reloading the written file. Is there a better cure at the source (the text form writing its lists so that they parse back in the built order, or the parser appending at the tail), given that `rbdmap` passes models through text on purpose and a compiled map must stay byte-equal to what a text parse gives.
4. The smaller findings (S8 `ConvertMesh`, S9 `ConvertBrush`, `_default` contents through text, S10, S11, `1 << 32`, `TouchTriggers`' list): worth acting on or not.
5. What the agent left unsettled: which of it must be settled before the collision system can be called sound, and which is the property test's own limit.

**Batch 3, skinning** (`..\reports\skinning-agent.md`, `..\unmerged\skinning\`): for each of F1 to F9 and M1 to M5 the same three-way ruling with the defect confirmed in the source, and each of the six diffs read the same way: does fix-1 refuse every anim that does not fit its model, at load, for md5 and glTF, synced or not, or only the shapes the test files have; does fix-5 cover every way a model's skinning mode can change while its pose stands still; does fix-6 keep every glTF that worked before, and what happens to a `.bglb` cache of the old version. F9 has no fix: rule on whether binding the whole joint buffer once a frame is to be built and whether that shape is the sound one (what else changes with it: the motion-vector pass's previous-frame joints, the shadow passes, overlays, ray-traced reflections on Vulkan, the 256-byte alignment of a model's joints).

Batch 4 would be the renderer agent's findings, once it has reported.

## `cm`: second round

1. Write F5's sound fix. Proof it must bring: the far boxes at 4,096, 32,768 and 120,000 units with 0 pass-ins; the world's split and steps properties at three seeds; a property test of its own for traces aimed along shared edges and at shared vertices far from the origin; no hit/miss flip in clipTraceTest's long traces; rotations and position tests far from the origin; the digest moves explained; the cost by counts.
2. Each unsettled case to one cause: box rotations 3183 and 4403 at seed 7, world case 2718, the three rotation edge contacts 0.66 to 0.72 off the edge, the far rotations.
3. The cost of fix-3 by counts (the ragdoll pile, the 72-monster fight, a pile of moveables), and a sound cull in place of the unsound one if there is one.
4. S8, S9 and the `_default` contents through text: each shown by a run, fixed at the cause, with a test that stays.
5. A delivery that can be merged, in its `merge\` folder: the tests without any switch (a test whose result depends on a fix says so in its output), one diff a fix, a cfg that runs every test, the list of what each must print.

## `sk`: second round

1. A corpus of damaged binary caches (mesh, anim, glTF) and a runner, also for the AddressSanitizer build: each damaged file must end in a refusal with a message or a rebuild from the source.
2. The open items: a reload with fewer joints while on screen, more than one root, a glTF with more than 256 joints, sparse accessors, morph targets.
3. Its fixes on Vulkan; the one cause of the Vulkan picture difference between two runs.
4. M1 to M5 as fixes where they are faults.
5. Which results of its first round came from runs that may have been paused.
6. A delivery that can be merged, as for `cm`.
F9 was not to be built before its ruling and before the renderer agent's work is merged.

## `dx`: after the restart

Finish the brief's list and the proof section, then deliver `all.diff`. New: (a) N-6: in `neo\compileshaders.cmake` (`:73`, `:97`, `:121`) drop the `$<CONFIG:Debug>` choice so that every configuration builds the same stripped shaders into `base\renderprogs2`, and give shader debug data a CMake option, a folder and a cvar of its own; check: build Debug, then Release, and compare the folder with one from a Release build alone. (b) A cvar, default as today, so that a window without focus need not pause the game. (c) Do not build the binding-set cure (the skinning agent's F9); say whether the binding cache's 600-frame expiry changes its numbers.

## For every agent, after the owner's words of 14:10

One game at a time for all agents together; no build during a measured run; a game taking the focus is fine. Every message starts with `ultrathink`.
