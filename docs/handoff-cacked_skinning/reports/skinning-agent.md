# sk: skinning and animation, phase 7 (2026-12-17)

Tree `D:\NecroGame\claudespace\rbdoom-u7-sk` (plain copy), compared with `rbdoom-u7-ref\neo`. File:line references are
those of `rbdoom-u7-ref` ( my tree had the same lines until the fix candidates went in; in the fixed files they have moved
since ). Logs are `phase7/logs/run-sk-<label>.log` and `build-sk-NN.log`; pictures and dumps are under
`testrig/save-sk/base/debug/sk` and `testrig/save-sk/base/sk`.

## Findings, ranked

Rank by harm: F1 ( stack writes / crash from a plausible asset ), F8 ( wrong skinning of valid glTF files ), F3 and F4 ( reads
past a clip every frame ), F6 and F5 ( crash at load on a broken file ), F2 ( stale snapshot after a cvar change ), F9 ( tens
of thousands of binding sets with many skinned models ), F7 ( 24.9 h overflow ). Minor items M1 to M5 after F9. "Stock" = in
the 2012 code; "fork's" = before the skinning line ( d5538196 ); "new" = d5538196 and after.

### F1. An anim with another joint count than its model is accepted, and decoding it writes outside a stack buffer ( stock )

- Place: `d3xp/anim/Anim.cpp:1291-1302` ( `idMD5Anim::CheckModelHierarchy`: a count mismatch is a Warning in development,
  a silent `return` in production mode ); `d3xp/anim/Anim_Blend.cpp:3572` ( `ParseAnim` takes the anim after that call );
  the decode `Anim.cpp:1182-1188` ( `blendJoints` and `lerpIndex` are `_alloca16` of the anim's joint count, written at the
  model's joint numbers by `DecodeInterpolatedFrames` `:1092-1157` ); `GetSingleFrame` `:1261-1275` and `GetInterpolatedFrame`
  `:1167` copy the anim's whole base frame into a frame of the model's size.
- Only clip 0 of an alias is checked when it starts to play ( `idAnimBlend::SetFrame/CycleAnim/PlayAnim`
  `Anim_Blend.cpp:2099`, `:2149`, `:2196` ). Synced clips 1 and 2 ( `anim walk a.md5anim, b.md5anim` ) are decoded by
  `BlendAnim` `:2726-2756` as soon as a script gives them a weight ( `setSyncedAnimWeight` ), with no check. `reloadanims`
  ( `Anim.cpp:204-220` ) can change any anim's joint count under a playing blend, unchecked.
- Proof ( test `sk_h1a.cfg`, Debug build `sk-05-dbg.exe`, map p2a ): model `sk_chain4` ( 4 joints ), alias `sync` =
  `sk_chain4_bend` ( 4 joints ), `sk_chain3_bend` ( 3 joints, the first 3 names equal ). The load prints
  `WARNING: Model 'models/sk/sk_chain4.md5mesh' has different # of joints than anim 'models/sk/sk_chain3_bend.md5anim'`
  and goes on. `testSyncedWeight 1 1.0` ( the script event's effect ) prints `accepted`; in the next frame the Debug
  runtime stops the process: `Run-Time Check Failure #4 - Stack area around _alloca memory reserved by this function is
  corrupted ... Size: 112, Allocation number within this function: 1` ( 112 = `_alloca16` of 3 x 32 bytes: `blendJoints`
  of `GetInterpolatedFrame`, written at joint 3 ). In Release nothing checks: 32 bytes and 4 bytes of the game thread's
  or a front-end job's stack are overwritten each frame.
- More anim joints than the model ( `sk_hazard_sync_j5`, `sk_h1b.cfg` ): the game dies while it parses the model def, right
  after the warning: exit 0xC0000005 in Debug and in Release; the Release crash record's fault offset 0xabb0e0 is
  `idStr::Cmp + 0x10` ( `sk/scripts/maplookup.py` on `bin/sk-04.map` ): the name compare of `CheckModelHierarchy`'s loop
  ( `Anim.cpp:1305-1308` ) reading `modelJoints[4]` of a 4-joint model. Any anim with one joint more than its mesh, synced
  or not, ends the process at load in a development build ( production mode returns before the loop and plays on into
  the decode ).
- Who meets it: an anim exported from a rig with one bone more or less than the mesh ( an IK or a helper bone, an
  attachment joint added later ) used as a synced clip, or reloaded with `reloadanims`.
- Fix candidate `fix-1.diff` ( with F3; applied in my tree, built as `sk-09` Release and `sk-10-dbg` Debug ): the one place
  that decodes into an animator frame, `idAnimBlend::BlendAnim`, decodes only clips of the frame's joint count ( clip 0:
  `return false`, which also covers `reloadanims`; synced: the clip adds nothing ), as `SetFrame` already does for clip 0
  at play time; `CheckModelHierarchy` compares the joints both lists have. The load still warns, as now. I did not make
  `ParseAnim` refuse such a clip: its other refusals default the whole model def, which would break a def that today
  only loses one synced clip. No save, network or cache format.
- Check, done: `sk_h1a.cfg` on `sk-10-dbg`: runs to `== h1a done`, no runtime-check failure, 0 assertions; `sk_h1b.cfg`
  ( an anim with 5 joints on a 4-joint model ): loads with the warning and plays, exit 0 in Debug ( 0 assertions ) and
  Release ( before: exit 0xC0000005 at load in both ).
- Confirmed.

### F2. Switching `r_useGPUSkinning` draws every model whose pose does not change in its bind pose, or skinned twice ( stock )

- Place: the cached snapshot of a skinned entity ( `def->cachedDynamicModel` ) is rebuilt only when the entity changes
  ( `R_EntityDefDynamicModel` `tr_frontend_addmodels.cpp:151-230`: a callback that reports a new pose, an
  `UpdateEntityDef`, a continuous model ). What it holds depends on the cvar at build time ( `idMD5Mesh::UpdateSurface`
  `Model_md5.cpp:544-565`; glTF `Model_gltf.cpp:3509-3531` ): GPU = bind-pose vertices to skin in the shader, CPU =
  posed vertices. Whether the joints are bound is decided from the cvar every frame ( `R_SetupDrawSurfJoints`
  `tr_frontend_addmodels.cpp:308` ). Between the two reads the cvar can change.
- Proof ( `sk_q5_dx1.cfg` / `vk1`, the frozen `monster_zombie_fat2` ): right after `r_useGPUSkinning 0` the model and its
  shadow are drawn in the bind pose ( `q5_dx1_cpu_kept.png`: a T-pose; 64,479 pixels over 8 against the GPU picture );
  right after `r_useGPUSkinning 1` again the CPU-posed snapshot is skinned a second time in the shader
  ( `q5_dx1_gpu_kept.png`: arms twisted, a mesh stretched across; 72,168 pixels over 8 ). After `nextFrame` /
  `prevFrame` rebuild the same frame, both modes draw the same shape ( Q5 ). Same on Vulkan.
- Who meets it: every skinned model that does not animate when the cvar changes: a held frame, a finished one-shot anim,
  and every settled corpse ( `idCorpse` clears its callback: it is never rebuilt, so it stays wrong until it changes ).
  Only a person who types the cvar meets it ( no code sets it but the macOS start-up ), and it is the cvar one types to
  compare CPU and GPU skinning: the comparison then shows a fault that is not there.
- Fix candidate `fix-5.diff` ( applied, `sk-09` ): the render entity keeps the mode its snapshot was built in
  ( `dynamicModelGpuSkinned`, `RenderCommon.h`, set where `R_EntityDefDynamicModel` instantiates it ), and
  `R_EntityDefDynamicModel` builds a kept snapshot of a skinned model again when the mode differs from the cvar. The 20
  readers of the cvar stay as they are: the cvar changes only between frames ( console commands run before the game
  thread starts, Q7 ), so within a frame every snapshot and every reader agree. LOD siblings are built each frame already.
  No format change.
- Check, done ( `sk_q5_fix.cfg` = `sk_q5_dx1.cfg` with other picture names, `sk-09` ): `cpu_kept` against `cpu`: 0 pixels
  differ ( before: 64,479 over 8 ); `gpu_kept` against `gpu1`: 126 pixels by 1, the noise ( before: 72,168 over 8 ); the
  fixed build's `gpu1` and `cpu` pictures are bit for bit those of `sk-04`.
- Confirmed.

### F3. Synced clips of one length and other frame rates are read with the first clip's frame numbers ( stock )

- Place: `d3xp/anim/Anim_Blend.cpp:3575-3584` ( `ParseAnim` requires the same `Length()` in ms only ),
  `:2719-2745` ( `BlendAnim` converts the time with clip 0's `ConvertTimeToFrame` and decodes every clip with it; a single
  frame uses `frame - 1`, clamped to clip 0's frame count by `SetFrame` `:2117-2120` ).
- Proof ( `sk_h6.cfg`, Debug, p2a ): alias `sync` = `sk_chain4_bend30` ( 31 frames at 30 fps ) and `sk_chain4_bend`
  ( 25 frames at 24 fps ), both 1000 ms. After `testSyncedWeight 1 1.0` ( accepted ) every frame logs
  `ASSERTION FAILED! idlib/containers/List.h(794): 'index < num'`: clip 1's `componentFrames[ frame1 * comps ]`
  ( `Anim.cpp:1185-1186`, the const `operator[]` ) with frames 25 to 30 of a 25-frame clip. In Release it reads up to
  6 frames past the clip's float list ( a wrong pose for a fifth of the cycle, garbage memory ).
- Not only out of bounds: clip 1 also plays at the wrong rate ( frame n of 31 shown as frame n of 25 ).
- Fix candidate ( in `fix-1.diff` ): each synced clip turns the shared time into its own frames ( `ConvertTimeToFrame`
  inside the loop ), and a single frame is clamped to each clip's last frame. Every clip then shows its own frame for the
  shared time, whatever the frame rates; clip 0's frame is still what `printInfo` shows. No format change.
- Check, done: `sk_h6.cfg` on `sk-10-dbg`: 0 assertions ( before: one every frame ).
- Confirmed.

### F4. `setSyncedAnimWeight` with the clip number 3 overwrites the blend's cycle and frame ( stock )

- Place: `d3xp/anim/Anim_Blend.cpp:2070` ( `idAnimBlend::SetSyncedAnimWeight`: `( num < 0 ) || ( num > anim->NumAnims() )`
  lets `num == NumAnims()` through ); `animWeights[ ANIM_MaxSyncedAnims ]` ( 3 floats, `Anim.h:397` ) is followed by
  `short cycle; short frame;` ( `:398-399` ).
- Proof ( `sk_h8.cfg`, Debug, p2a; alias of three synced clips ): `testSyncedWeight 2 0.5` prints `accepted; cycle 1 -> 1,
  frame 4 -> 4`; `testSyncedWeight 3 0.5` prints `accepted; cycle 1 -> 0, frame 5 -> 16128` ( 0.5f is 0x3F000000: its high
  half 0x3F00 = 16128 lands in `frame`, its low half in `cycle` ). From the next frame `BlendAnim` takes the single-frame
  path with frame 16128 ( `GetSingleFrame( 16127 )` reads 16127 x the clip's components past its floats ): 94
  `ASSERTION FAILED! List.h(794): 'index < num'` in 60 frames. In Release a read about 190 KB past a small heap block
  every frame: a garbage pose, or a crash where that memory is not mapped.
- Who meets it: a script that numbers synced clips from 1 ( `setSyncedAnimWeight( ANIMCHANNEL_LEGS, 3, w )` for the
  third clip ) on an alias with three clips. The event ( `Actor.cpp` `Event_SetSyncedAnimWeight` ) passes the number
  through.
- Fix candidate `fix-2.diff` ( applied ): `if( ( num < 0 ) || ( num >= anim->NumAnims() ) )`. No format change.
- Check, done: `sk_h8.cfg` on `sk-10-dbg`: clip 3 `refused; cycle 1 -> 1, frame 1 -> 1`, 0 assertions ( before: accepted,
  frame 16128, 94 assertions ).
- Confirmed.

### F5. A frame rate of 0 in an `.md5anim` ends the process at load ( stock )

- Place: `d3xp/anim/Anim.cpp:443` refuses `frameRate < 0` only; `:596` divides by it. The binary path takes `frameRate` from
  the file with no test ( `:640` ) and `ConvertTimeToFrame` divides by it again ( `:853-874` ).
- Proof ( `sk_h2.cfg`, Release ): exit 0xC0000094 ( integer divide by zero ); fault offset 0x87eca7 =
  `idMD5Anim::LoadAnim + 0x1167` ( `bin/sk-04.map` ).
- Fix candidate ( in `fix-3.diff`, applied ): `if( frameRate <= 0 ) parser.Error( ... )` at `:443`, and `LoadBinary`
  returns false for a frame rate, frame count or joint count below 1 or a negative component count ( it then takes the
  text path, which refuses them ). No format change.
- Check, done: `sk_h2.cfg` on `sk-09`: `ERROR: ... sk_chain4_fr0.md5anim, line 6: Invalid frame rate: 0`, the map is
  dropped, the process runs to `quit`, exit 0 ( before: 0xC0000094 ).
- Confirmed.

### F6. An `.md5mesh` whose vertices name weights past `numweights` is only warned about, then read past its list ( stock )

- Place: `renderer/Model_md5.cpp:209-212` ( a Warning ), then `:245-253` reads `tempWeights[num]` past the list and
  `:274-279` turns the garbage joint numbers into offsets into `joints`. A negative `numWeights` of a vertex writes
  `weightIndex[-1]` ( `:254` ); a negative first weight reads before the list.
- Proof ( `sk_h9.cfg`, the fixture `sk_badweights.md5mesh`, 64 weights named, 32 listed ): Debug prints
  `WARNING: ... Vertices reference out of range weights in model (64 of 32 weights).`, then 128 `ASSERTION FAILED!
  List.h(811): 'index < num'`, then an access violation; Release: exit 0xC0000005 at `idMD5Mesh::ParseMesh + 0x751`.
- Fix candidate ( in `fix-3.diff`, applied ): `parser.Error` instead of the Warning, and the same for a first weight below
  0 or a count below 1 at `:161-167`. A broken file then stops the load with its name and line, as every other parse
  error there does ( 257 joints, a joint index out of range ).
- Check, done: `sk_h9.cfg` on `sk-09`: `ERROR: ... sk_badweights.md5mesh, line 77: Vertices reference out of range weights
  in model (64 of 32 weights).`, exit 0 ( before: 0xC0000005 ).
- Confirmed.

### F7. A one-shot anim held at its end gives a frame outside the anim after 24.9 hours of game time ( stock )

- Place: `d3xp/anim/Anim.cpp:853` ( `frameTime = time * frameRate` in 32 bits ). `idAnimBlend::AnimTime` wraps the time only
  for looping blends ( `Anim_Blend.cpp:2536-2546` ); the first blend of a channel is decoded after its end ( `BlendAnim`
  skips its end test while `blendWeight` is 0, `:2662-2676` ), so a finished one-shot that holds its last frame keeps
  growing its time.
- Proof ( `animParityTest`, every alphalabs4 anim ): 1,066 of 5,840 long times give frames outside the anim; the
  shortest: `staff_putaway.md5anim` ( 11 frames ) at 89,478,485 ms ( 24.9 hours, 2^31 / 24 ): frames -2 and -1, which
  `GetInterpolatedFrame` uses to index `componentFrames` before its start. At 30 fps the time is 19.9 hours, at 60 fps
  9.9 hours, at 120 fps 5 hours.
- Who meets it: an entity whose channel holds a finished one-shot and is still rebuilt ( other channels animate, joint
  mods force updates ) in a session that runs that long without a load. Rare; the shipped game cannot meet it below 24.9 h.
- Fix candidate `fix-4.diff` ( applied ): the product and the frame number in 64 bits, so no time can give a frame
  outside the anim. No format change.
- Check, done: `animParityTest` on `sk-09`: 0 of 5,840 long times outside the anim ( before: 1,066 ); its digest
  `0x58fdf511` unchanged ( the decode is the same ).
- Confirmed by test of the function; not run in a session of that length.

### F8. A skinned glTF whose rest pose is not its bind pose is skinned wrongly on every vertex with several joints ( fork's )

- Place: `renderer/Model_gltf.cpp:1855-1883` ( the default pose and `invertedDefaultPose` are the joints' node rest
  transforms, `poseMat[j]` = rigid( G x rest world ) ), `:1940-1966` ( `skinBindDooms` = G x rest world x inverse bind
  matrix ) and `:1254-1266` ( each vertex is baked with the weighted sum of those matrices ). The engine then skins
  sum_j w_j * anim_j * rest_j^-1 * ( sum_k w_k * rest_k * IBM_k * v ); the glTF specification skins sum_j w_j * anim_j * IBM_j * v.
  The two agree only when rest_k * IBM_k is the same matrix for every joint k of the vertex, that is when the rest pose is
  the bind pose. glTF does not require that: node transforms are the pose the file is in, inverse bind matrices the pose
  it was bound in ( exporters that write a posed skeleton, e.g. a character bound in an A pose and saved in a T pose ).
  From WP-GLTF, 1708ec84 / b6682376 ( 2026-12-11 ).
- Proof ( new fixtures by `sk/scripts/mkgltf.py`: eight joints listed children first, two meshes on two skins with other
  joint orders, 1 to 8 influences; `sk_gltf_b` turns its joint `sk_b` 30 degrees in the rest pose, its inverse bind
  matrices are those of the unturned pose; dumps by `skinDump` in `sk_q6b.cfg`, compared by `sk/scripts/skcmp_gltf.py`
  with the specification computed in double precision from the file ): vertices on one joint 0.0000 off; vertices on
  joints whose rest is their bind 0.0000 at the rest frame; vertices whose joints disagree: 0.81 ( 2 joints ), 0.43
  ( 3 ), 0.34 ( 4 ) units off at frame 1 ( where the anim puts `sk_b` back in its bind pose ), 0.66 / 0.33 / 0.24 at
  frame 13, 0.89 / 0.29 / 0.33 at frame 25, on a model 50 units tall. The same model with rest = bind ( `sk_gltf_a` ):
  0.0000 at the rest frame; animated, only the 8-bit weights ( 0.009 at most ) and the dropped joint scale ( M4 ). The
  joints themselves match the file to 6e-6 in both: the fault is the vertex baking, not the anim.
- Fix candidate `fix-6.diff` ( applied, `sk-09` ): the inverted default pose of a joint a skin names is that skin's inverse
  bind matrix in the engine's space ( S x IBM_j x G^-1, S the uniform import scale ) and that skin's vertices are taken
  as stored ( G x v ); a later skin naming the joint with another IBM is baked against the first ( G x IBM_first^-1 x
  IBM ); the default pose stays the rest pose; the culling distance `maxJointVertDist` is measured in the joint's bind
  space. Skinning is then G x sum_j w_j * anim_j * IBM_j * v for every pose; at rest it is the rest shape as before.
  Touches the generated `.bglb` cache ( `GLMB_VERSION` 108 to 109 ), not saves or the network.
- Check, done ( `sk_q6b.cfg`, `sk_q6a.cfg` on `sk-09` ): `sk_gltf_b`, every class within the 8-bit weights: 0.0000 at
  frame 1, at most 0.0099 / 0.0180 / 0.0099 at frames 13 / 25 / 37 ( before: up to 0.89 ); its dumped vertices are the
  file's ( G x v, 1.5e-6 ). `sk_gltf_a` and `riggedsimple`: the same numbers as before the fix. The md5 fixtures: the same.
- Confirmed.

### F9. Every skinned model makes binding sets by the place of its joints in the frame's buffer: 300 animated models of six types made 70,922 sets ( upstream RBDOOM design, cache by the fork )

- Place: a skinned draw's binding set 0 holds the joint buffer and the model's byte offset in it
  ( `renderer/NVRHI/RenderBackend_NVRHI.cpp:1026-1041`, `:1254-1264` and the 14 other `StructuredBuffer_SRV( 11, ... )`
  sites ); the offset is where `AllocJoint` put this model's joints this frame ( `tr_frontend_addmodels.cpp:318-321`,
  `VertexCache.cpp:1488-1498`: an atomic add, 256-byte steps, from the parallel model jobs, `r_useParallelAddModels 1`
  default, `tr_frontend_addmodels.cpp:50` ); three joint buffers rotate ( `NUM_FRAME_DATA` 3 ). A set is found again only
  for the same layout, buffer and offset ( `BindingCache.cpp:56-70` ); it is dropped 600 frames after its last use
  ( `:34`, `:181-210`, dcfbb281 ). Joint motion makes no set: a model's offset moves when a model before it in that frame's
  order appears, disappears, or the jobs allocate in another order.
- Proof ( `skinCensus` `bindSet0New` and `bindingSets`; `sk/scripts/mkq9.py`; runs `q9m`, `q9m2`, `q9u`, `heavy3` ):
  - 72-monster fight ( `heavy.cfg` made pause-proof, `sk_heavy3.cfg`, see R1 ): 13 new skinned sets in 396 frames ( 0.03 a
    frame ), 24 skinned entities in view, 64.5 KiB of joints a frame; after `killMonsters` 0. The baseline's "0.01 to 0.6"
    holds for this scene.
  - 300 test models of six monster types, each looping `idle`, 353 skinned entities with heads, 1,076 KiB of joints a
    frame: while the models were added ( one every 3 frames ) 70,396 and 70,702 sets were made ( two runs, about 78 a
    frame ); the cache held 70,826 and 70,922. Then, steady: 1.45, 1.24, 0.97 new sets a frame ( run 2: 0.74, 0.65, 0.53 )
    with parallel jobs, 0.53, 0.30 ( 0.21, 0.15 ) with `r_useParallelAddModels 0`, 1.81 ( 0.95 ) parallel again; the held
    count falls by expiry to 42,559 ( 42,782 ).
  - 300 models of one type ( 303 entities ): 1,470 new in the first window after the adding, then 0.02 and 0.04 a frame.
    Equal sizes give equal offsets in any order; the few models of another size ( the weapon ) move the others.
  - Each D3D12 binding set holds a whole `nvrhi::BindingSetDesc` ( `d3d12-backend.h:608` ), an array of 128 items of 32
    bytes ( `nvrhi.h:77`, `:2294`, `:2297` ): at least 4.1 KB a set, so 70,922 sets are at least 291 MB of CPU memory,
    and one shader-visible descriptor each in a heap that starts at 16,384 ( `d3d12.h:123` ) and grows by copying to a
    new heap twice the size ( `d3d12-descriptor-heap.cpp:85-105` ). The process's private bytes rose 339 MB while the
    300 mixed models were added ( media of six monster types included; not separated ), 42 MB for the one-type run
    ( 8,369 sets in all ). Not a timing claim.
- So the low rate holds for a fight of a few dozen monsters, not for 300 animated models of several kinds: there it is
  about 1 a frame in steady play and tens of thousands while the crowd changes.
- Smallest sound change ( proposal, not tried ): bind each frame's whole joint buffer ( one set per layout and frame
  buffer ) and pass the model's first joint, in float4 units, with the draw's other parameters ( the push constants or
  `rpBuf` the draw already uploads ); the 25 shaders that read `matrices[]` add it to the index. No set then depends on an
  offset. Touches both APIs' binding layouts and every skinned shader; no saves or caches.
- Confirmed ( counts ); the memory is computed from the types, the process figure only agrees with it.

### Minor items ( confirmed by reading or by the tests named )

- M1 ( stock ) `setFrame 1` shows the anim's base frame, not file frame 0: `idMD5Anim::GetSingleFrame( 0 )` returns the
  base frame without the frame's components ( `d3xp/anim/Anim.cpp:1264-1270` ). Id's exporter writes frame 0 as the base
  frame: in the shipped anims the largest difference is 0.000306 ( `animParityTest`, vagary `alert_idle` ). An exporter
  that writes the bind pose as the base frame gets a wrong first frame for `setFrame`, `g_testModelAnimate 3`, and the AF
  base pose ( `Anim_Blend.cpp:5373` ): `skcmp_md5.py` on `dump_w6_f1.txt` matches the base frame exactly and file frame 0
  by 40.2 units. Fix: decode frame 0 like the others.
- M2 ( stock ) `idDeclModelDef::GetJoint` and `GetJointName` accept `jointHandle == joints.Num()` ( `>` for `>=`,
  `Anim_Blend.cpp:4239`, `:4260` ): one element past the list; no caller found that passes it.
- M3 ( stock ) More than four weights a vertex are dropped without a word: `ParseMesh` keeps the four largest and
  renormalises ( `Model_md5.cpp:315-398` ); it counts the largest residual weight in two statics it never prints
  ( `:290-291`, `:348-369` ). `sk_w6` ( six weights, 18 % dropped ): the four-weight result is up to 1.95 units from the
  file's six-weight skinning at frame 6 ( `skcmp_md5.py` ). A design limit of the vertex format; a warning naming the
  model and the residual would tell the author.
- M4 ( fork's ) glTF joint scale is dropped without a word ( `OrthonormalizeToRigidJointMat`, `Model_gltf.cpp:305-345`,
  used for the rest pose `:1865` and every anim frame `:3155` ): `sk_gltf_a`, whose `sk_side` scales to 1.5, is 1.79 units
  off on that joint's vertices at frame 25. md5 joints cannot scale; a warning at conversion would say so.
- M5 ( stock ) `AF_CreateMesh` allocates `ent.joints` unrounded ( `AFEntity.cpp:3443` ) while the md5 `TransformJoints`
  reads two joints at a time ( `Model_md5.cpp:1262` ): one joint past a stack buffer for an odd count, in the AF editor's
  mesh only. Read, not run.

### Rig note R1: a game window without focus pauses the game

- `WM_ACTIVATE` sets `com_pause` to "not active" ( `sys/win32/win_wndproc.cpp:296-299` ), and `com_pause` stops the tics
  ( `framework/common_frame.cpp:1291-1294` ); rendering goes on. When another agent's game window takes the focus, a rig
  run stops ticking until its window has the focus again.
- Proof: `q9heavy` ( `heavy.cfg` ): in the 146 frames after `killMonsters` the same 40 skinned entities were drawn,
  `CreateFrame` built 0 poses, `instMd5` made 0 snapshots; `heavy2` ( the same with entity lists ): 155 frames after
  `killMonsters` every monster was still listed by `listActiveEntities`. `heavy3`, the same cfg with `com_pause 0` before
  every 5 frames: the monsters are gone 5 frames after the command, and the fight makes 22 snapshots a frame against 0.96
  and 1.72. On Windows only `win_wndproc.cpp:298` sets `com_pause` ( the SDL writers are not built ), so the pause came
  from a lost focus; other agents' games were running then.
- What it changes: any census of game work ( `g_skinProfile`, `clipCensus` rows per tic, AI counts ) taken in a run that
  lost the focus counts a frozen game. My `heavy.cfg` numbers before `heavy3` are withdrawn; the 300-model runs kept
  rebuilding 352 snapshots a frame in every window, so they ran. The director may want a rig guard ( a cvar that stops
  `WM_ACTIVATE` from pausing, or `com_pause 0` in the cfgs ) and a look at earlier censuses.

## Answers to the nine questions

### Q1. Is the SSE2 joint code equal to the generic code for every input the engine can give it?

Yes for every input that is not NaN, and for every caller in the engine. NaN inputs give NaN in the same floats in both, but in
`TransformJoints` 2,512 of them carry other payload bits. Confirmed by reading and by two tests.

- Read, kernel by kernel, against `JointTransform.h`, `idQuat::Slerp` (`Quat.cpp:171`), `idMath::ATan16` (`Math.h:994`),
  `Sin16` (`Math.h:589`), `InvSqrt` (`Math.h:527`), `idVec3::Lerp` (`Vector.cpp:280`): the same multiplies and adds in the
  same order; `_mm_madd_ps` is a multiply then an add (`sys_intrinsics.h:247`), no FMA. MSVC compiles the generic code with
  the default `/fp:precise` and no `/arch` (build-mx vcxproj): scalar SSE2, no contraction, no reassociation.
- Test `simdEdgeTest` (new, `Simd.cpp`; seed 1 twice, seed 7): 40,560 calls a seed, 5,451,360 floats compared bit for bit:
  joint counts 0 to 9, 13, 31, 64; 16 lerps (0, -0, the smallest denormal, the smallest normal, 1e-30, 1e-7, 0.25, 0.5,
  1-ulp, 1, 1+ulp, 2, -0.5, NaN, +inf, -inf); quaternions equal, opposite, 1 ulp apart, at the arc/line boundary of Slerp
  (1-cos = 1e-6), 90 and 180 degrees, orthogonal with a dot of +0 and of -0, zero, both zero, unnormalised x2, x1e-20,
  x1e20, denormal components, NaN, +-inf, -0, w < 0, dot exactly -1; matrices on all four branches of matrix-to-quaternion,
  trace exactly 0, ties of two diagonal elements, zero, NaN, inf, -0, x1e20, x1e-20; parents as a chain, all roots, a tree
  with roots inside, a star; ranges whole, from 1, from the middle, the last joint, empty, the first half; index lists
  ascending, descending, shuffled subset, in place (`blendJoints == joints`); buffers 0, 4, 8, 12 bytes off 16; FTZ/DAZ
  on and off; guard joints on both sides of every buffer. Result: `PASS, 0 other bits, 2512 NaN payloads, 0 guard
  writes, digest 0xd58f895a` (the same twice; seed 7 `0x7a964a1f`). No kernel writes outside its range; unaligned pointers
  are fine (all loads are `loadu`).
- Repeated indexes in one `BlendJoints` call: 5,912 of 629,760 floats differ (the SSE kernel loads four joints before it
  stores any; its comment says the joints of one call must differ). No caller makes such a list: channel lists are built
  with `AddUnique` (`Anim_Blend.cpp:3299`, `:3323`), lerp lists are filtered from them (`Anim.cpp:1105`), the AF pose list
  is kept sorted and unique (`Anim_Blend.cpp:5325`, `:5479`). A precondition every caller meets, not a fault.
- Real poses: `animParityTest` (new, `Anim_Testmodel.cpp`): every md5 anim of every parsed model def (alphalabs4: 64 defs,
  584 anims, 24,241 frames; with my test models 590 anims), each frame at lerps 0, 0.001, 0.25, 0.5, 0.75, 0.999, decoded
  by `GetInterpolatedFrame`, posed as `CreateFrame` poses (`ConvertJointQuatsToJointMats` + `TransformJoints`), taken back
  as the AF pose does (`UntransformJoints` + `ConvertJointMatsToJointQuats`), and blends of two anims of one model:
  0 of 73,074,816 / 109,612,224 / 73,074,816 / 11,587,880 floats differ; `PASS, digest 0x58fdf511` (the same twice).
- Alignment: every `renderEntity_t::joints` comes from `Mem_Alloc16` (`_aligned_malloc( , 16 )`, `Heap.cpp:64`) through
  `idAnimator` (`Anim_Blend.cpp:3397`, `:4480`), `Mem_Alloc16`/`_alloca16` in `ANIM_CreateMeshForAnim` (`:6682`),
  `AF_CreateMesh` (`AFEntity.cpp:3443`), `RenderWindow.cpp:81`, `Model_md5.cpp:1765`. No game class holds `idJointMat`
  or `idJointQuat` by value (grep of every header), so `idClass::operator new`'s 4-byte alignment (`Class.cpp:517-522`)
  never reaches a joint array. The aligned loads that need it are the md5/glTF `TransformJoints`
  (`Model_md5.cpp:1247`, `Model_gltf.cpp:3545`) and `idMD5Mesh::CalculateBounds` (`Model_md5.cpp:589`): all fed 16-byte
  memory.

### Q2. Flush-to-zero and denormals

- Where each thread sets its mode: the main thread in `idSIMD::InitProcessor` (`Simd.cpp:100-110`, `Sys_FPU_SetFTZ/DAZ`
  on the calling thread only: MXCSR is per thread). Job threads and the Game/Draw thread keep their own unless
  `jobs_fpState 1` (default 0, `ParallelJobList.cpp:39`, `:67-95`): they only print the mismatch.
- Test (`simdEdgeTest`): the four jobs ran on job threads (0 on the main thread) with MXCSR `0x1f80` (no FTZ, no DAZ); the
  main thread has `0x9fc0`. The same generic kernels on the same inputs: on the job threads against the main thread, 0
  floats differ for normal inputs and 812 of 10,240 ( 4 jobs x 2,560; 844 with seed 7 ) for inputs with denormal products; the main
  thread set to the job threads' mode gives the jobs' bits exactly (0 differ). So yes: one pose computed on the main
  thread and in a job can differ, and only through the MXCSR mode, and only where a product or an input is below
  1.18e-38. In the whole edge set: normal inputs 0 of 803,600 floats, denormal products 35,112, lerps below 1e-6 12,392.
- Real data (`animParityTest`): all 584 alphalabs4 anims, 145,446 poses: FTZ/DAZ off against on, 0 of 182,687,040 floats
  differ. Real poses never reach a denormal.
- Where the engine computes one pose on two threads: `idAnimator::CreateFrame` runs in the tic (game thread, no FTZ, e.g.
  `GetJointTransform`), in the front-end model jobs (no FTZ) and on the main thread when the frame is synchronous
  (`com_smp 0`, editors; FTZ on). A pose for one time is built once (`lastTransformTime`), so two threads only build the
  same pose when the second asks after an update. Nothing compares the two: no digest, no network check of joints.
- Cost on a job thread: generic `TransformJoints` 8.58 ns a joint with normal inputs, 277.3 ns with denormal inputs (32x),
  main thread with FTZ 8.54 either way (best of 7 runs of 200 calls; a factor this large is not machine noise; take again
  on a quiet machine). A decaying blend weight does not make denormals here: `idAnimBlend::GetWeight` is linear and
  returns exactly `blendEndValue` at the end (`Anim_Blend.cpp:1989-2011`).
- Verdict: no fault for the shipped data; a determinism hazard only for a future digest of joints across threads.
  `jobs_fpState 1` would remove it (fable-3's proposal stands).

### Q3. "Skeletal-LOD code writes shared triangle bounds from a parallel job"

Not in this tree. It was real: `3e1d21ef` (2016-07-02, upstream "Merged some SS2 shadow mapping performance
improvements") wrote `localBounds = entityDef->localReferenceBounds` through `idBounds& localBounds = tri->bounds`, so a
skinned surface with an `lod1`..`lod4` material had its shared snapshot bounds overwritten by a front-end job, which
changed the next surface cull of every view. `45a7ffd9` (2026-10-24) made it a copy; today `R_SurfaceLodVisible`
(`tr_frontend_addmodels.cpp:516-540`) copies, with the comment that says why. No other job writes `tri->bounds` of a
shared snapshot: `UpdateSurface` writes its own entity's snapshot, in that entity's job. The guide's line is stale.

### Q4. Every fixed limit, and what one past it does

Test models by `sk/scripts/mkmd5.py` ( md5 text ) and `mkgltf.py` ( glTF binary ), in `testrig\save-sk\base\models\sk`;
runs `t2`, `h257`, `q4jb`, `q6a`, `q6b`; dumps compared with the files by `skcmp_md5.py` / `skcmp_gltf.py`.

| Limit | Where | At the limit | One past it |
|---|---|---|---|
| 256 joints, md5 | `Model_md5.cpp:1026-1029` ( LoadModel ), `:216-219` ( ParseMesh ) | `sk_j256` loads and animates; joints match the anim to 2.4e-4 ( float over a 2,040-unit chain ), all 2,550 vertices packed by the rule, joint index 255 in a byte | `sk_j257`: `ERROR: ... sk_j257.md5mesh, line 4: idRenderModelMD5::LoadModel: invalid numJoints 257 (max 256)`; the map is shut down, the game goes on ( `run-sk-rel_h257.log` ). Sound |
| 256 joints, glTF | `Model_gltf.cpp:1830-1836` | ( no 256-joint glTF fixture ) | Warning and the default model. Read only |
| joint index a byte; shader view 768 float4 | `Model_md5.cpp:400-403`; `RenderBackend_NVRHI.cpp:1026-1041` | 256 joints x 3 float4 = 768 exactly | cannot be reached past the 256 checks |
| 4 weights a vertex | `Model_md5.cpp:315-398`; glTF `Model_gltf.cpp:1228-1308` ( up to 8 read ) | `sk_chain4`, `sk_j256` ( 3 weights ), `sk_gltf_a` ( 4 ): packing 0 differences from the rule; bytes sum to 255 exactly; skinning matches the file within the 8-bit weights ( 0.002 md5, 0.009 glTF ) | `sk_w6` ( 6 ), `sk_gltf_a` ( 5 and 8 ): the four largest, renormalised; the rest dropped silently ( M3 ): 1.95 units at `sk_w6` frame 6 |
| weights that do not sum to 1 | `Model_md5.cpp:353` ( assert only ), renormalised by the four kept | | Debug assert; Release renormalises. Not a fault |
| weights past `numweights`, negative counts | `Model_md5.cpp:209-212`, `:161-167` | | crash ( F6 ) |
| frame rate | `Anim.cpp:443` | | 0: integer divide at load ( F5 ) |
| anim joints = model joints | `Anim.cpp:1291-1302` | | one more or one less: crash or stack writes ( F1 ) |
| 3 synced clips | `Anim_Blend.cpp:3586-3591`, `Anim.h:36` | `sk_sync3` plays | a fourth clip: Warning, default model def. Sound. Clip number 3 at run time: F4 |
| 5 channels | `Anim.h:34` | | fixed by the code; a def cannot name a sixth |
| anims and frames | `short cycle, frame, animNum` ( `Anim.h:398-400` ) | | 32,767 anims in one def or a `setFrame` past frame 32,767: unreachable in any asset |
| one-shot anim time | `Anim.cpp:853` ( 32-bit product ) | | 24.9 h at 24 fps ( F7 ) |
| 65,536 vertices a surface | `tr_trisurf.cpp:580-583`, `:851-853` | | Error with the count. Sound |
| triangle indexes | `tr_trisurf.cpp:586-597` ( `R_BuildDeformInfo` checks them, `:3353` ) | | Error. Sound |
| overlays | `ModelOverlay.h:50`, `:52` ( 4 deferred, 8 ) | | rings: the oldest is replaced. By design |
| joint buffer, 2,560 KB a frame | `VertexCache.h:44`, `VertexCache.cpp:1491-1496` | 200 models of 256 joints ( 12,288 B each ) in view: 2,458,880 B a frame, drawn | the 214th: `ERROR: Out of joint buffer cache` from a model job; the map is shut down cleanly ( removed test models, menu level ), the game goes on to `quit` ( `sk_q4jb.cfg`, `run-sk-q4jb.log` ). About 680 models of 80 joints. A hard stop where a full joint buffer could skip the model's draw; within the brief's 300 models it is not reached ( 1,076 KiB for 353 entities ) |

### Q5. CPU against GPU skinning, D3D12 against Vulkan

What the cvar switches ( read ): `r_useGPUSkinning` ( `Model_md5.cpp:47`, not archived; only macOS sets it, at start,
`platform_osx.cpp:515` ) is read when a snapshot is built ( `idMD5Mesh::UpdateSurface` `Model_md5.cpp:544-565`, glTF
`Model_gltf.cpp:3509-3531`: GPU = the snapshot references the bind-pose vertices with the joint indices and weights in
`color`/`color2`; CPU = `TransformVertsAndTangents` writes posed positions, normals and tangents into the snapshot's own
vertices ) and again every frame where the snapshot is drawn ( `R_SetupDrawSurfJoints` `tr_frontend_addmodels.cpp:308`
binds the frame's joint buffer only when it is 1 ), and by the overlay, deform, subview, GUI-surface and occlusion code.

Test ( `sk_q5_<run>.cfg` by `sk/scripts/mkq5.py`; alphalabs4; `monster_zombie_fat2`, whose skin `zfat2.skin` hides a
mesh, held at frame 40 of `idle` with `g_testModelAnimate 3`; the camera sees it and its shadow on the floor; no AA,
no GTAO, `r_useFilmicPostFX 0` ( grain and dither change every pixel each frame ); pictures compared every pixel with
`sk/scripts/imgcmp.py`, the largest channel difference a pixel ):

| Pair | Pixels over 0 / 8 / 64 | Max |
|---|---|---|
| noise: the same state 30 frames later, DX12 ( Vulkan ) | 126 / 0 / 0 ( 122 / 0 / 0 ) | 1 |
| noise: DX12 run 1 against run 2, GPU and CPU skinning | 0 / 0 / 0 | 0 |
| noise: Vulkan run 1 against run 2, GPU skinning ( CPU skinning ) | 18,760 / 243 / 24 ( 18,745 / 245 / 24 ) | 200 |
| GPU skinning before against after a CPU detour ( rebuilt ), DX12 | 126 / 0 / 0 | 1 |
| GPU against CPU skinning, both rebuilt, DX12 ( Vulkan ) | 15,009 / 20 / 0 ( 14,968 / 24 / 0 ) | 28 ( 26 ) |
| DX12 against Vulkan, GPU skinning ( CPU skinning ) | 83,321 / 3,890 / 25 ( 83,458 / 3,895 / 25 ) | 200 |
| GPU skinning against the kept snapshot right after `r_useGPUSkinning 0`, DX12 ( Vulkan ) | 74,776 / 64,479 / 22,447 ( 74,804 / 64,506 / 22,465 ) | 204 |
| GPU skinning against the kept snapshot right after `r_useGPUSkinning 1` again | 87,357 / 72,168 / 25,485 | 205 |

- GPU and CPU skinning draw the same shape: their difference map ( `sk/q5_dx1_gpu_cpu_diff.png` ) has no silhouette edge
  and nothing on the shadow; it is shading inside the lit surfaces only ( max 28 of 255 in 20 pixels ). Cause: CPU
  skinning writes the skinned normal and tangent back into the 8-bit fields of `idDrawVert` ( `Model_md5.cpp:488-489`,
  `SetNormal`/`SetTangent` ), the GPU skins the unpacked floats and normalises them in the shader. By design.
- D3D12 and Vulkan: the difference between the APIs is the same with GPU skinning and with CPU skinning ( 3,890 against
  3,895 pixels over 8, 25 against 25 over 64, the same place for the max ): the skinning shaders add nothing measurable to
  it; the rest is the APIs' general difference ( walls and a light fixture differ as much, `sk/q5_dx_vk_diff.png` ).
- Not settled, not skinning: two Vulkan runs of the same frozen scene differ in about 18,750 pixels on the monster's
  surface detail and in one blob at ( 792, 701 ) ( `sk/q5_vk1_vk2_diff.png` ), stable within a run, the same with CPU
  skinning; two DX12 runs are bit for bit equal. A per-run state of the Vulkan path ( texture or generated-image
  contents ) on that material. Left for the renderer review; what would settle it: the same cfg with
  `image_*`/streaming cvars fixed, and a RenderDoc capture of both runs' textures.
- Kept snapshots: finding F2 ( the bind pose and the pose applied twice ).

### Q6. The skinned glTF `riggedsimple.glb`, and glTF beyond it

- `riggedsimple.glb` ( Blender glTF I/O 4.1 ) holds 4 nodes, one skin of 2 joints listed `[ Bone, Bone.001 ]` = nodes
  `[ 1, 0 ]` ( the child is node 0 ), inverse bind matrices that are exactly the inverse rest transforms, 256 vertices with
  one influence each ( weights 1.0 ), no `JOINTS_1`, one animation `Anim_0` ( keys 0.0417 to 2.0833 s, no scale other
  than 1 ). The def adds an origin joint ( `-addorigin` ).
- Test ( `sk_q6a.cfg`, `skinDump` at engine frames 1, 11, 31, 50; `skcmp_gltf.py`, the specification's skinning computed
  from the file ): 3 joints `origin, Bone, Bone.001`; joints against the anim's node transforms 2.0e-6; bind shape 2.2e-6;
  packing 0 of 256 vertices differ from the rule; skinned vertices 0.0000 off ( below 5e-5 ) at all four frames; the
  engine's 50 frames at 24 fps sample the keys exactly. The file is correct in the engine.
- What `riggedsimple` cannot show, tested with my fixtures ( F8 for the method ): node order unlike joint order, joints
  listed children first, two skins with other orders and subsets of one skeleton: joints 4e-6 to 6e-6, packing 0
  differences, vertices on one joint 0.0000. 5 to 8 influences: the four largest kept and renormalised ( M3 ). Weight
  rounding: bytes by truncation, the remainder to the largest, always 255 in all ( 0 differences in 64 + 256 vertices );
  its error 0.009 units at most. Joint scale: dropped ( M4 ). Rest pose not the bind pose: wrong ( F8 ).
- Not tested: a glTF with more than 256 joints, sparse accessors, cubic-spline keys, morph targets.

### Q7. Lifetime of `renderEntity_t::joints`, `jointsInverted` and overlays

- Owner: `idAnimator::joints` ( `Mem_Alloc16` in `SetupJoints` `Anim_Blend.cpp:3397` and `RestoreJoints` `:4480`; freed by
  `FreeData` `:4549`, which `SetModel` and the destructor call ). `renderEntity.joints` is the same pointer
  ( `idAnimatedEntity::SetModel` `Entity.cpp:7470`, `Restore` `:7344`, `idCorpse` `Corpse.cpp:288`, `idWeapon`
  `Weapon.cpp:1885` ). `SetModel` frees the render def before the animator frees the joints ( `Entity.cpp:7454-7456` ).
- Threads ( read ): the game thread runs the tics and then the front end ( `idGameThread::Run`, `common_frame.cpp:704-708` ),
  one after the other; the front-end model jobs run inside `Draw` and are waited for there. So the front end never runs
  beside a tic that changes or frees joints; the premise "front end beside the next tic" does not hold in this engine.
  The back end runs beside the next tic and front end ( `common_frame.cpp:1741-1771` ), and it reads joints only through
  `drawSurf->jointCache`, a handle into the frame's joint buffer filled by the front end ( `R_SetupDrawSurfJoints`
  `tr_frontend_addmodels.cpp:305-323`, `RenderBackend_NVRHI.cpp:709-746` ). No back-end code reads `parms.joints`,
  `jointsInverted` or a snapshot's vertices ( grep of the renderer: the only back-end readers of `frontEndGeo` are the
  `r_showShadows` debug view and the shadow cache, which runs in the front end, `tr_frontend_main.cpp:1420` ). The
  ray-traced pass copies the joints in the front end ( `SsrRtPass.cpp:2296-2298` ).
- Two defs on one animator: the gibbed body's skeleton ( fixed in `cc286f5c`: built on the game thread, no callback ).
  The x-ray twin ( fable-3's open point 4 ): every entity's main def has `xrayIndex 1` ( `Entity.cpp:637` ), the twin 2
  ( `:2104` ); `R_AddSingleModel` skips 1 in x-ray subviews and 2 in every other view ( `tr_frontend_addmodels.cpp:656-663` );
  views run one after the other, so the two callbacks never run at once. Not a race. No other def in `d3xp` copies a
  render entity with an animator's callback into the same view ( grep of every `AddEntityDef` ).
- Overlays share `jointsInverted` and `jointsInvertedBuffer` with their model's snapshot ( `ModelOverlay.cpp:706`, `:802` );
  they are built in that entity's own model job ( `tr_frontend_addmodels.cpp:1038-1075` ), after the snapshot: no second
  thread touches them.
- `reloadModels`: console commands run at the top of `idCommonLocal::Frame` ( `common_frame.cpp:1210` ), after the previous
  frame waited for the game thread ( `:1771` ) and drew its back end on the main thread ( `:1761` ): nothing of the CPU
  reads the models then. `ReloadModels` frees every def's derived data first ( `ModelManager.cpp:1253`,
  `R_FreeDerivedData` ), so no snapshot keeps a pointer to freed `deformInfo` vertices; the old static vertices stay in the
  static arena until the next load ( comment `:1288-1290` ), so the GPU frames in flight read live memory. A model
  reloaded with another joint count is drawn as nothing, with a line every frame ( `Model_md5.cpp:1373-1377` ).
- Open ( not run ): a model reloaded with FEWER joints while its entity lives: `CreateFrame` copies
  `modelDef->Joints().Num()` ( the old count; the decl is not parsed again ) joints from `GetDefaultPose()` ( the reloaded
  model's, shorter list ) at `Anim_Blend.cpp:5749`: a read past that list, development builds only. Not tested.

### Q8. Save and load of an animated body; the gibbed body; the settled corpse

- Test ( `sk_q8b.cfg`, build `sk-08`; `skinDump <file> <entity>` now also prints each channel's blend and a digest of every
  bit of the joints ): an `idAnimated` ( `cin_base`, `sk_chain4` ) in a blend in progress ( anim `bendb` fading in over
  30 s, weight 0.00912, frame 21 ) and two ragdolls falling ( AF pose ), frozen with `g_stopTime 1`, dumped, `saveGame`,
  `loadGame`, dumped again at the same game time ( 6,083 ms ): digests equal ( `0x697ec257`, `0x8146a384`,
  `0x8146a384` ); the channel line equal. A first run ( `sk_q8.cfg`, a held last frame ) agreed too. The animator state, the
  blend weights, the frame and the AF pose come back bit for bit. ( `idTestModel` deletes itself on restore by design,
  `Anim_Testmodel.cpp:93-97`. )
- Gibbed body: `idAFEntity_Gibbable::Present` builds the pose on the game thread, forced, whenever the entity has
  `TH_UPDATEVISUALS` ( `AFEntity.cpp:1224-1231` ), and the body is removed 4 s after the gib ( `:1436`, `:1087` ). Counts
  ( `g_skinProfile 2` per model, windows of 56 frames; a new command `testGib <entity> <damageDef>` gibs through the script
  event, since the console's `damage` only uses `damage_moverCrush`, which puts the body to rest ):
  - a falling body, not gibbed, out of view: 57 poses built ( 1 a frame, on the game thread: a body out of view is not drawn,
    so not by the front end; which game caller asks was not traced );
  - a falling gibbed body in view: 114 ( 2 a frame ); out of view ( with the first still moving ): 191;
  - a body gibbed with `gibNonSolid` ( the console's `damage` ) is put to rest by `Gib` itself: by the code one build at
    the gib, then none ( not counted separately );
  - settled bodies in view, gibbed or not: 0 built in 285 and 399 calls ( every call finds its pose current ).
  So "every tic" holds while a gibbed body moves, for at most 4 s: one forced pose a tic on top of the one any moving
  body gets, in view or not. Wrong: no ( both defs need the pose; the R3 fix is why ). Waste: the forced pose out of
  view, about 1.4 us a pose ( 0.162 ms for 114 builds, one machine ) for at most 4 s, nothing worth changing.
- Settled corpse: no pose is built ( above ).

### Q9. New binding sets of skinned draws

Finding F9: confirmed for `heavy.cfg` ( 0.03 new sets a frame in the fight with the game running; the earlier 0.17 was a
paused game, R1 ) and not holding for 300 animated models of six types ( about 78 a frame while they were added, 70,922
held, about 1 a frame after; 300 of one type: 0.02 to 0.04 ). The cause is the joint offset in the set's description,
not joint motion.

## Tests written and run

Test commands ( new, each block marked `// selftest:`, cheat commands, nothing changes unless they are called ):

| Command | Where | Covers | Result ( logs in `phase7/logs/run-sk-*.log` ) |
|---|---|---|---|
| `simdEdgeTest [seed]` | `idlib/math/Simd.cpp` ( `EdgeTest_f`, `ModeProcessor` ), `framework/Common.cpp` ( command, job runner ) | the 5 SSE2 joint kernels against generic on edge inputs, guards, 4 offsets, FTZ on and off, job threads | PASS, 0 other bits, 2,512 NaN payloads, 0 guard writes, digest `0xd58f895a` ( seed 1, twice, `t1b`, and on the fixed build `fix_t1` ), `0x7a964a1f` ( seed 7 ) |
| `animParityTest [all]` | `d3xp/anim/Anim_Testmodel.cpp`, `SysCmds.cpp` | every md5 anim of the parsed model defs: decode, pose, AF pose, blends, generic against SSE2; FTZ; joint counts; synced frame counts; first frame against base frame; long times | PASS, digest `0x58fdf511` ( alphalabs4, twice; unchanged on `sk-09` ), `0xb529d42d` with my models; long times outside the anim 1,066 of 5,840 before the fix, 0 after |
| `testSyncedWeight <num> <w>` | `Anim_Testmodel.cpp` | the synced weight of the test model's anim as `setSyncedAnimWeight` sets it | the F1, F3, F4 runs ( `h1a`, `h1b`, `h6`, `h8` ) before and after the fixes |
| `skinDump <file> [entity]` | `Anim_Testmodel.cpp` | the joints ( and their digest ), each channel's blend and the CPU-skinned vertices of the test model or an entity | the md5 and glTF comparisons ( Q4, Q6, F8 ), the save and load test ( Q8 ) |
| `testGib <entity> <damageDef>` | `Anim_Testmodel.cpp`, `SysCmds.cpp` | gibs a body through the script event `gib` with any damage def | the gib counts ( Q8 ) |

Scripts and fixtures ( `phase7/sk/scripts/` ): `mkmd5.py` ( md5 fixtures, `def/sk_test.def`, `def/sk_hazard.def` ), `mkgltf.py`
( `sk_gltf_a/b.glb`, `def/sk_gltf.def` ), `skcmp_md5.py`, `skcmp_gltf.py` ( a dump against the file, double precision ),
`mkq5.py`, `mkhaz.py`, `mkq9.py` ( cfgs ), `imgcmp.py` ( every pixel ), `maplookup.py` ( crash offset to function ),
`memsample.ps1` ( process memory ), `mkfixdiffs.py` ( the fix diffs ), `dlgtext.ps1` ( a dialog's text by PID ).
Cfgs in `testrig/save-sk/base`: `sk_t1`, `sk_t2`, `sk_q5_*`, `sk_h*`, `sk_q4jb`, `sk_q6a`, `sk_q6b`, `sk_q8`, `sk_q8b`,
`sk_q9m*`, `sk_q9u*`, `sk_heavy2`, `sk_heavy3`, `sk_fight72np`, `sk_q7km`.

Runs and results, in short:

| What | Build | Result |
|---|---|---|
| reference digests ( `dig.cfg` ) | `sk-01` ( unchanged tree ), `sk-09` ( fixes ) | `clipTraceTest` `0xbbee187f`; `clipSectorTest` set `0x48128b22`, order `0x6917c14c`, 0 missed, 0 wrong, pack parity 0 diffs; the same on both |
| `simdTest` | `sk-04`, `sk-09` | passed, every bit equal |
| hazards F1 F3 F4 ( Debug ) | `sk-05-dbg` / `sk-10-dbg` | runtime-check failure, 1 assertion a frame, 94 assertions / 0, 0, 0 |
| hazards F1 F5 F6 ( Release ) | `sk-04` / `sk-09` | exit 0xC0000005, 0xC0000094, 0xC0000005 / 0, 0, 0 |
| 257 joints, joint buffer overflow | `sk-04` | Error and map drop, no crash ( Q4 ) |
| CPU / GPU, DX12 / Vulkan pictures | `sk-04`; F2 recheck `sk-09` | Q5 table; F2 fixed |
| md5 fixtures against their files | `sk-04`, `sk-09` | joints to 2.4e-4 or better, packing 0 differences, skinning within the 8-bit weights |
| glTF against the specification | `sk-04`, `sk-09` | `riggedsimple` exact; `sk_gltf_b` up to 0.89 before, within the 8-bit weights after |
| save and load at one game time | `sk-06`, `sk-08` | joint digests equal ( blend in progress, falling ragdolls ) |
| binding sets, 72 monsters / 300 models | `sk-04` | F9 |

## Files changed in my tree

Test code ( kept in the tree, not in any fix diff ):
- `neo/idlib/math/Simd.h`: declarations of `idSIMD::EdgeTest_f` and `idSIMD::ModeProcessor` ( selftest ).
- `neo/idlib/math/Simd.cpp`: `ModeProcessor` and the `simdEdgeTest` implementation ( selftest ).
- `neo/framework/Common.cpp`: the `simdEdgeTest` command and its job runner ( selftest ).
- `neo/d3xp/anim/Anim_Testmodel.cpp`: `animParityTest`, `testSyncedWeight`, `skinDump`, `testGib` ( selftest ).
- `neo/d3xp/gamesys/SysCmds.cpp`: registration of those four commands ( selftest ).

Fix candidates ( applied in my tree to test them; each also as `phase7/sk/fix-<n>.diff` against `rbdoom-u7-ref`, proposals ):
- `fix-1.diff` ( F1, F3 ): `neo/d3xp/anim/Anim_Blend.cpp` ( `BlendAnim` ), `neo/d3xp/anim/Anim.cpp` ( `CheckModelHierarchy` ).
- `fix-2.diff` ( F4 ): `neo/d3xp/anim/Anim_Blend.cpp` ( `SetSyncedAnimWeight` ).
- `fix-3.diff` ( F5, F6 ): `neo/d3xp/anim/Anim.cpp` ( frame rate, `LoadBinary` ), `neo/renderer/Model_md5.cpp` ( weights ).
- `fix-4.diff` ( F7 ): `neo/d3xp/anim/Anim.cpp` ( `ConvertTimeToFrame` ).
- `fix-5.diff` ( F2 ): `neo/renderer/RenderCommon.h`, `neo/renderer/RenderEntity.cpp`, `neo/renderer/tr_frontend_addmodels.cpp`.
- `fix-6.diff` ( F8 ): `neo/renderer/Model_gltf.cpp`.
No other source file differs from `rbdoom-u7-ref` ( a full compare of `neo`; the builds also left ShaderMake binaries in `neo/bin` ). Builds: `phase7/bin/sk-04.exe` ( tests, no fixes ), `sk-08.exe` ( tests incl.
`testGib`, no fixes ), `sk-09.exe` and `sk-10-dbg.exe` ( tests and all six fixes ).

## Not done

- F9 has a proposal only; I did not try it ( it touches every skinned shader and both APIs' layouts ).
- The fixes were checked on DX12 only ( F2's is API-independent front-end code; not rerun on Vulkan ).
- Q7's open case was not run: a model reloaded with fewer joints while its entity lives ( `CreateFrame` copies the def's
  joint count from the reloaded, shorter default pose, `Anim_Blend.cpp:5749` ). `fix-1` makes `BlendAnim` refuse such a
  clip but not that copy.
- Multi-root md5 skeletons ( S7 ): read, no fixture written; joint mods and `FinishAFPose` index the parent of a second
  root. Not settled.
- glTF: no fixture with more than 256 joints, sparse accessors, cubic-spline keys or morph targets. `LoadBinaryModel` of
  md5 meshes and glTF `.bglb` files trust the cache file ( no validation ), not tested with damaged caches.
- The Vulkan run-to-run picture difference on the zombie material ( Q5 ) is not settled; it is not skinning.
- Memory per binding set is computed from the types; the process figure includes model media and is only consistent.
- Timing figures ( the FTZ cost on job threads, Q2 ) are single-machine numbers on a shared, busy PC: retake on a quiet one.
- R1 ( focus pause ) means earlier censuses of game work may have counted paused frames; I did not audit other agents'
  or earlier phases' logs.

## Suspicion log (raw, as read; each is settled or struck in the findings above)

Where each went: S1 F1; S2 F5; S3 F7; S4 settled by the rig's base-sk ( a rig matter ); S5 Q1 ( a precondition every
caller meets ); S6 F3; S7 not settled ( Not done ); S8 F4; S9 F6; S10 M5; S11 Q4 ( the joint buffer row ).

- S1 `d3xp/anim/Anim.cpp:1291-1302` CheckModelHierarchy: joint count of anim != model is a Warning (dev) or a silent
  return (production); the anim is then used. Fewer anim joints: GetInterpolatedFrame indexes jointInfo and the
  _alloca16 blendJoints/lerpIndex (sized baseFrame.Num()) with model joint numbers. More anim joints: the name loop reads
  modelJoints[i] past the model's list; Memcpy of baseFrame.Num() joints into a model-sized frame. To test.
- S2 `Anim.cpp:443` frameRate 0 passes `< 0`, then `:596` divides by it (integer divide by zero at load). To test.
- S3 `Anim.cpp:853` ConvertTimeToFrame `time * frameRate` int overflow after 2^31/frameRate ms (24.8 h at 24 fps,
  9.9 h at 60): negative frame index, read before componentFrames. Only for a blend whose time is not wrapped
  (cycle >= 0). To check who keeps such a blend alive.
- S4 `Anim.cpp:362,382,601`, `ModelManager.cpp:871`: generated anim/model binaries go to fs_basepath (on the rig: the
  shared testrig\base). Runs with new models need `binaryLoadAnim 0`, `binaryLoadRenderModels 0`. (Rig hazard, not a
  game fault.)
  12:40: settled by the director's change: rigrun.py now runs with fs_basepath = testrig\base-sk, whose base\generated
  is my own copy, so these writes land there. Other folders of base-sk are links to shared data: nothing of mine may
  write there.
- S5 `Simd_SSE.cpp:71` BlendJoints SSE needs distinct indexes within each group of 4; generic does not. Read: every
  caller passes a unique list (channel lists via AddUnique `Anim_Blend.cpp:3299,3323`; lerpIndex filtered from them
  `Anim.cpp:1105`; AFPoseJoints by sorted insert `Anim_Blend.cpp:5325` and rebuilt sorted `:5479`). Precondition holds.
- S6 `Anim_Blend.cpp:3578` synced anims must have the same Length() in ms only; BlendAnim decodes anims[1..2] with
  frame numbers of anims[0] (`:2721`, `:2741`, `:2745`). Two clips of one length at different frame rates (25 frames
  @24 = 31 frames @30 = 1000 ms): reads past the shorter clip's componentFrames. To test.
- S7 multi-root skeletons: md5mesh ParseJoint (`Model_md5.cpp:692-704`) accepts any parent < numJoints-1, also a parent
  after the joint and several roots; TransformJoints skips roots, but CreateFrame joint mods (`Anim_Blend.cpp:5903`),
  GetJointLocalTransform (`:6042`), FinishAFPose (`:5430`), ANIM_CreateAnimFrame (`:6600`) index the parent of a second
  root (-1). Only joint 0 gets the modelDef offset (`:5889`). glTF?
- S8 `Anim_Blend.cpp:2070` SetSyncedAnimWeight accepts num == NumAnims(); with 3 synced anims writes animWeights[3]
  over cycle/frame. Stock. Confirmed by reading; reachable from script event setSyncedAnimWeight.
- S9 `Model_md5.cpp:209-211` numweights smaller than the weights the verts reference: only a Warning, then
  tempWeights[num] read past the list (`:250`); negative numWeights writes weightIndex[-1] (`:254`). Malformed file.
- S10 `AFEntity.cpp:3443` AF_CreateMesh: ent.joints not SIMD_ROUND_JOINTS; md5 TransformJoints reads 2 a time
  (`Model_md5.cpp:1262`): one joint past the stack buffer for an odd count. Editor path, read only.
- S11 `VertexCache.cpp:1491-1495` joint buffer 2560 KB a frame, 256-byte steps; full: idLib::Error from a front-end
  job (kept, re-raised on main: map dropped). 256-joint models: 12 KB each, about 213 in view. To test what happens.
- Motion vectors are camera-only (`shaders/builtin/post/motionBlur.ps.hlsl:72-115`): no pass needs last frame's
  joints; animated characters carry no own motion in TAA. Design fact, not a skinning fault.
- Overlays and decals only at LOD 0 (`tr_frontend_addmodels.cpp:1038`). Design fact.
- Q3: `tr_frontend_addmodels.cpp:516-540` R_SurfaceLodVisible copies tri->bounds (comment says so): the skeletal-LOD
  write is gone in this tree. Find the commit.

# Part 2 ( 2026-12-17, after the director's eight points; part 1 above is not rewritten )

Written as I go. Builds: `sk-11` ( part 1 plus the cache test commands ), `sk-12` ( plus the empty-file fix and the minor
fixes ), later builds named where they are used. Line numbers: `rbdoom-u7-ref`.

## P2-1. Damaged cache files ( open; notes as of the restart at 13:56 )

Builds of part 2 ( all Release unless named; `phase7/bin` ):
- `sk-11`: part 1 plus two test commands: `modelCacheVerify` ( `renderer/ModelManager.cpp`, end of file ) and
  `animCacheVerify` ( `d3xp/anim/Anim_Testmodel.cpp`, registered in `SysCmds.cpp` ).
- `sk-12`: plus the empty-file fix ( `framework/File.cpp`, `idFile_Memory::TakeDataOwnership` ) and the minor fixes M2
  ( `Anim_Blend.cpp` ), M3 ( `Model_md5.cpp` ), M4 ( `Model_gltf.cpp` ), M5 ( `AFEntity.cpp` ).
- `sk-13`: a failed build ( a declaration after its use in the af_pose count ); no exe.
- `sk-14`: plus `testJointMod` and the af_pose count in `animParityTest`.
- `sk-15` ( 13:58, after the stop ): plus the cache-trailer helpers in `framework/File.h` / `File.cpp`
  ( `CacheFile_Write`, `CacheFile_Payload`; written at 12:31, applied whole, called by nothing yet ).

The test: `modelCacheVerify <label> <damaged> <good> <source> [import options] [pack]` takes a cache file as the model
manager takes a model's first reference ( a new model of the source's kind, `LoadBinaryModel`, and on a refusal
`InitFromFile` from the source on the same object ); `animCacheVerify` does the same for `idMD5Anim::LoadBinary` and
`LoadAnim`. Each writes the result and two references ( the good cache loaded, the source built ) with the class's own
writer and compares the bytes; a loaded model is then used once ( a CPU-skinned snapshot in the default pose; every frame of
an anim decoded ). "pack" loads as a shipped pack's file: no source time stamp, nothing to rebuild from. One line a case:
`refused, rebuilt equal` / `refused` ( pack ) / `loaded, equal` are good; `loaded, DIFFERS` is a silent wrong model; no
answer before the game ended is a crash, the game killed at the time limit a hang.

The corpus ( `sk/scripts/cachefuzz.py WHO EXE`, seed 7 ): from the caches the game wrote for my fixtures, 8 good files:
`sk_chain4.bmd5mesh` ( 1,967 bytes, 57 fields, 488 cases ), `sk_w6.bmd5mesh` ( 4,463, 69, 540 ), `sk_j1.bmd5mesh` ( 656, 46,
442 ), `sk_gltf_a` and `sk_gltf_b` `.bglb` ( 4,537, 110, 647 each ), `sk_chain4_bend.bMD5anim` ( 1,158, 35, 441 ),
`sk_w6_bend.bMD5anim` ( 1,750, 55, 521 ), `sk_gltf_a`'s glTF anim `.g2.bMD5anim` ( 2,270, 60, 536 ): 4,262 cases, each run in
both modes. The format walks in the script follow the writers ( `idRenderModelStatic::WriteBinaryModel`,
`idRenderModelMD5::`, `idRenderModelGLTF::`, `idMD5Anim::WriteBinary` ) and end exactly at each file's last byte.

What the build without loader checks did ( `sk-11`, `sk-12`; the full "before" run was stopped: almost every few cases
cost the time limit ):
- an empty cache file ( `c4m_cut0` ): the game stops in its fatal error window, text read from the window:
  `idFile_Memory::Read: sk_cachefuzz/c4m_cut0.bin not opened in read mode`. Cause: `OpenFileReadMemory` copies a loose file
  into `idFile_Memory( name )`, a file in write mode, and `TakeDataOwnership` switches it to read mode only when it has
  bytes ( `File.cpp:1046`, 2012 code ). Every cache reader then dies on its first read of a 0-byte file, the likeliest
  damage of all ( a build stopped after it created the file ). Fixed in `sk-12`: an empty memory file is a file to read
  ( `TakeDataOwnership`, `else if( fileSize == 0 ) mode = read` ); `c4m_cut0` and `cut1`, `cut4`: refused, rebuilt equal.
- `c4m_r0` ( one random change ): `loaded, DIFFERS at byte 241 of 1967`, then used without a crash: a silent wrong model.
- `c4m_cut100`, pack mode ( the file cut inside the md5 section ): `loaded, DIFFERS at byte 103 of 116`.
- `c4m_cut104`, dev mode ( cut inside the joint count, 3 of its 4 bytes ): no answer within 180 s.
- The first full round answered 51 commands before such a stop; a sample of 40 cases a file answered 7, then 1, before the
  next stop ( 60 s limit ); stopped.

The cure being built: the trailer ( `File.h`: a magic, the CRC-32 of every byte before it and that count ) on every cache the
engine writes, checked before parsing, and bounds checks in the four readers ( `idRenderModelStatic`, `idRenderModelMD5`,
`idRenderModelGLTF`, `idMD5Anim` ) for the files that carry no trailer ( the stock packs: `_common.resources` alone holds
24 `.bmd5mesh` and 250 `.bMD5anim` and no `.md5mesh` / `.md5anim` text, so those caches must stay readable ).

`sk-16` ( 14:09: the reader checks, the trailer on every cache write and read, the verify commands through the trailer ) was
wrong, and the prime run showed it: 62 stock models defaulted ( `fists.md5mesh`, `spplayer.md5mesh`, the weapons, every
`.lwo` read from `_common.resources` ) with no reader warning, then `Joint 'Shoulders' not found for 'head_joint' on
'player1'` dropped the map. One cause, read in the source: `CacheFile_Payload` made its result with
`idFile_Memory( name, buffer, length )` and `buffer` was a `char*`, so the overload taken was the one for writing
( `File.h:204`: size 0, the buffer as room to write into ), not the one for reading ( `:205`, `const char*` ). Every cache
that passed the trailer check reached its reader as an empty file, and the readers refuse a file shorter than its magic
without a word ( `Model.cpp`, as in 2012 ). Only my empty-file fix made it silent: without it the empty write-mode file
would have stopped the game at its first read. Fixed: the `const char*` cast, as `OpenFileReadMemory` and the resource
reader make theirs ( `FileSystem.cpp:4575`, `:4633` ).

A second fault found by reading while that was found: a reader that refuses a file part-way has already stored what it read
into the model, and the rebuild from the source runs on the same object. `InitFromFile` sets neither `fastLoad` ( it chooses
how an `.lwo` / `.ase` / `.obj` is built: `Model.cpp`, `FinalizeStagingGroups( ..., fastLoad )` ) nor `defaulted`
( `InitEmpty` does not reset it ), a purged `.md5mesh` is parsed again from `name`, and a glTF's `InitFromFile` takes its
source from `resolvedGltfSource`, its root from `rootName` and, without import options, its options from `commandLine`.
So a refused file could change the model built after it. Fixed in the three model readers: the fields a read sets besides
the geometry ( `Model_local.h`, `binaryFields_t`; the glTF reader keeps its own five as well ) are taken before the read and
put back on every refusal, before the purge. ( `idMD5Anim::LoadBinary` needs nothing of the kind: its text parse and the
glTF anim rebuild set every member it reads. )

The runner was changed as well: a `.cfg` of 150 cases came to 23-30 KB, past the 20 KB the rig allows. Now one command,
`cacheFuzzRun <jobs file> [first] [count]` ( `ModelManager.cpp`, test code ), reads the cases from a file and prints
`case_<key>` before each; the runner starts the game again after the last case announced when a game ends early.

`sk-17` ( the overload fixed ): the reference digests all stand ( `ref17_dig`, `ref17_t1`: `0xbbee187f`; `0x48128b22` /
`0x6917c14c`, 0 missed, 0 wrong, pack parity 0 diffs; `simdTest` every bit equal; `simdEdgeTest` `0xd58f895a` twice, seed 7
`0x7a964a1f`; `animParityTest` `0x58fdf511` twice ), but alphalabs4 printed one new warning: `binary model
generated/rendermodels/models/items/powercell/powercell1_lo.blwo: a model flag says default or purged`. My rule "a cache is
written from a model that is not the default one" was wrong: that stock file ( `_common.resources`, 1,383 bytes ) has
`defaulted` 1. `stockcheck.py` now walks the static caches too: over the 8 shipped packs, 163 md5 meshes, 1,585 anims and
401 static models, every one passes the readers' rules, and exactly one file has `defaulted` set, none `purged`. Fixed in
`sk-18`: `defaulted` is kept as written ( a shipped cache can hold a default model, and 2012's reader loads it as one ), and
`purged` is no longer taken from the file at all: it says whether the model in memory holds its data, which a model just
read does ( the glTF reader already set it so ). `sk-18`'s alphalabs4 load prints no model warning.

The corpus now ( `cachefuzz.py`, re-run `--gen` after priming with `sk-18`, which wrote all 14 fixture caches with a trailer;
the trailer's CRC equals `zlib.crc32` of the payload in all 14 ): 8 caches the game wrote, each in three sets ( the file with
its trailer, "dev" and "pack"; `b`: without the trailer, "pack", as a shipped file; `t`: the same damage under a trailer
made again over the damaged bytes, "dev", a writer's fault or a CRC collision, the only way a damaged file reaches a reader
whose refusal is followed by a rebuild on the same object ), and 3 stock caches of 2012 read from `_common.resources`
( `powercell1_lo.blwo`, BRM version 108 with surfaces; `fists.bmd5mesh`, 34,205 bytes; `raise.bmd5anim` ), "pack" only:
14,859 files, 19,185 runs.

First full run, `sk-18`, stopped at run 14,705 of 19,185: 20 game starts ended in an access violation ( exit 0xC0000005 ),
every one a case `anim.joint<N>.firstComponent` set to the largest int, in the `b` and `t` sets of both md5 anims ( the
trailed sets refused them by the trailer ). Cause, read in my check: `j.firstComponent +
componentsOfJoint > numAnimatedComponents` overflows the int range for 0x7fffffff and passes; the decode then reads
`componentFrames` 8 GB away. Fixed in `sk-20`: `j.firstComponent > numAnimatedComponents - componentsOfJoint` ( no sum ). The
same fault looked for in every other check of the four readers: the md5 mesh check `numOutputVerts != numSourceVerts +
numMirroredVerts` and `numIndexes != numTris * 3` could overflow for counts the corpus does not reach ( two fields changed
together ); fixed in `sk-20` by bounding each count first ( source and mirrored vertices 65,536, triangles and silhouette
edges 2^24 ). `CacheFile_Fits` multiplies in 64 bits after its own limit, the string reader compares lengths only.

## P2-2. What part 1 left open ( open; notes as of 13:56 )

Fixtures written ( `sk/scripts/mkp2fix.py`, into `save-sk/base`, `def/sk_p2.def` ), not yet run: `sk_mr.md5mesh` and
`sk_mr_bend.md5anim` ( joint 3 a second root ), `sk_fwd.md5mesh` ( joint 1's parent is joint 2 ), `sk_rl.md5mesh` with
`sk_rl3.md5mesh.swap` ( four joints, and three joints to put in their place while the model is on screen ),
`sk_gltf_j256` / `sk_gltf_j257` ( 255 / 256 skin joints: with `-addorigin` 256 / 257 engine joints ), `sk_gltf_sp` ( sparse
POSITION and WEIGHTS_0: ring 3's positions and ring 5's weights are right only with the sparse values ), `sk_gltf_mt` ( a
morph target moving ring 7 three units, default weight 0.5 ). `skcmp_gltf.py` now reads sparse accessors and applies morph
targets with their default weights. A test command `testJointMod <joint> <x> <y> <z>` ( `sk-14` ) moves a joint as
`setJointPos` does.

Read so far: the md5anim parser refuses a second root ( `Anim.cpp:474`, "Animations may have only one root joint" ) and a
parent at or after its joint ( `:469` ); the md5mesh parser accepts both ( `Model_md5.cpp` `ParseJoint`: a negative parent
is a root for any joint, any parent below `numJoints - 1` is taken ); `CheckModelHierarchy` errors on any parent that
differs between mesh and anim, so an animated multi-root mesh is refused at its def; a mesh without anims keeps its roots;
`idSIMD::TransformJoints` skips a root since SK3 ( 7491ebde ), but `CreateFrame`'s joint-mod loop reads `joints[ parentNum ]`
with the parent of the modified joint ( `Anim_Blend.cpp:5917` onward ), -1 for a second root.

## P2-3. The fixes on Vulkan ( open )

## P2-4. The Vulkan picture difference between two runs ( open )

## P2-5. The minor items as fixes ( open; notes as of 13:56 )

In the tree since `sk-12`: M2 ( `idDeclModelDef::GetJoint` / `GetJointName`, `>=` ), M3 ( `idMD5Mesh::ParseMesh`: the two
function statics become locals and one `parser.Warning` a mesh names the file and line, the count of vertices over four
weights and the largest dropped share ), M4 ( `Model_gltf.cpp`: `GltfScaleDeviation`, one warning a model for a scaled rest
pose and one an anim for a scaled frame ), M5 ( `AF_CreateMesh`: `SIMD_ROUND_JOINTS` and `SIMD_INIT_LAST_JOINT` ). M5 read:
the md5 `TransformJoints` ( `Model_md5.cpp:1253-1349` ) reads and writes two joints a pass, by the rule written beside
`SIMD_ROUND_JOINTS` ( `RenderWorld.h:111` ); every other producer of `renderEntity_t::joints` rounds ( animator
`Anim_Blend.cpp:3411`, `:4494`; `ANIM_CreateMeshForAnim` `:6696`; `Model_md5.cpp:1771`; `RenderWindow.cpp:81` ); the scratch
arrays of `AF.cpp:984`, `IK.cpp`, `Anim_Blend.cpp:5398` never reach it. So the allocation is at fault, not the reader.
`AF_CreateMesh` has no caller in this build ( only its declaration, `Game.h:608` ). M1: `animParityTest` counts af_pose
anims whose frame 0 differs from their base frame ( `sk-14` ), to be run over every model def.

## P2-6. Which part 1 results may come from a paused game ( open )

## P2-7. The delivery for main ( open )

