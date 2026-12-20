# `WP-PK1` — Prefab Keys, Sharelock Lock Icon, Properties, Entity Block, and Cohort Keys

**Track:** 6 (Sharelocked Prefabs — Editor: prefab keys; drafted as cluster D)  
**Priority / Order:** **1st of Track 6's editor side (before `WP-SL1`; independent of the engine packages)**  
**Primary Owners:** `TrenchBroom-lf/lib/TbMdlLib/include/mdl/PrefabFile.h`, `lib/TbMdlLib/src/PrefabFile.cpp`, `lib/TbMdlLib/include/mdl/PrefabLibrary.h`, `lib/TbMdlLib/src/PrefabLibrary.cpp`, `lib/TbUiLib/include/ui/CellView.h`, `lib/TbUiLib/src/CellView.cpp`, `lib/TbUiLib/include/ui/PrefabBrowserView.h`, `lib/TbUiLib/src/PrefabBrowserView.cpp`, `lib/TbUiLib/include/ui/PrefabPanel.h`, `lib/TbUiLib/src/PrefabPanel.cpp`, `lib/TbUiLib/src/SavePrefabDialog.cpp`, `lib/TbUiLib/src/MapWindow.cpp`, `lib/TbUiLib/src/MapViewBase.cpp`, `lib/TbUiLib/src/PrefabPropertiesDialog.h/.cpp` **(proposed)**

---

## 1. Purpose

Add prefab-level worldspawn keys for sharelocking and monster cohorts (`_tb_prefab_sharelock`, `_tb_prefab_cohort`, `_tb_prefab_cohort_type`, all **proposed**), expose them through a top-right lock icon on each prefab preview cell and a `Properties` entry in both the prefab browser and the viewport radial menu, enforce the entity block against sharelocking with an explanatory warning, and add cohort filtering in the prefab panel.

---

## 2. Design

### 2.1 Prefab Keys and In-Place File Rewrite

**Where the keys live.** A prefab file is a `.map` whose worldspawn carries `_tb_prefab_*` keys (`lib/TbMdlLib/include/mdl/PrefabFile.h:48-57`): `inline const std::string Kind = "_tb_prefab_kind";` (`:50`) through `inline const std::string Description = "_tb_prefab_description";` (`:56`). Add three keys to `PrefabPropertyKeys` (all **proposed**):
- `Sharelock = "_tb_prefab_sharelock"` (`"1"` when enabled, absent when disabled)
- `Cohort = "_tb_prefab_cohort"` (`"1"` when enabled, absent when disabled)
- `CohortType = "_tb_prefab_cohort_type"` (trimmed single-line text, absent when empty or when `Cohort` is disabled)

**Reading.** Extend `struct PrefabMetadata` (`PrefabFile.h:80-94`, ending at `std::string description;` `:93`) with `bool sharelock = false;`, `bool cohort = false;`, `std::string cohortType;` (**proposed**). Populate them in `readPrefabMetadata(const WorldNode& world)` (`lib/TbMdlLib/src/PrefabFile.cpp:770-810`, after `metadata.description = value(PrefabPropertyKeys::Description);` `:808`): `sharelock = (value(Sharelock) == "1")`, `cohort = (value(Cohort) == "1")`, `cohortType = cohort ? kdl::str_trim(value(CohortType)) : ""`.

**Writing from selection (`savePrefab`).** Extend `struct SavePrefabOptions` (`PrefabFile.h:99-117`) with `bool sharelock = false;`, `bool cohort = false;`, `std::string cohortType;` (**proposed**). Emit them in `metadataProperties(...)` (`PrefabFile.cpp:431-474`, after `:460`). Today `PrefabPanel::updatePrefabFromSelection` (`lib/TbUiLib/src/PrefabPanel.cpp:582-601`) opens `SavePrefabDialog::forEntry(*entry)` (`lib/TbUiLib/src/SavePrefabDialog.cpp:171-194`) and overwrites via `mdl::savePrefab(...)` (`:259`), which would silently drop any key not carried in `SavePrefabOptions`. Therefore `SavePrefabDialog::forEntry` must preserve `entry.metadata.sharelock`, `entry.metadata.cohort`, and `entry.metadata.cohortType` into `options()` (re-checking the entity block in Section 2.4 before writing).

**Editing in a prefab editor window.** `MapWindow::saveDocument` (`lib/TbUiLib/src/MapWindow.cpp:2517-2569`, calling `updatePrefabMetadata();` at `:2532`) and `saveDocumentAs` (`:2571-2631`, calling `updatePrefabMetadata();` at `:2597`) save via `map.save()`, which preserves every worldspawn key already on `worldNode.entity()`. Extend `MapWindow::updatePrefabMetadata()` (`:4940-5004`) to check whether an assembly with `_tb_prefab_sharelock "1"` now contains any entity or has `_tb_prefab_cohort "1"` (see Section 2.4 and Owner Decision #5).

**Smallest safe in-place rewrite.** Nothing in the codebase rewrites a prefab file's metadata in place today; only `writePrefabFile` (`PrefabFile.cpp:495-504`: `return fs.createFileAtomic(path.filename(), contents);` at `:501`) writes atomically. Add `updatePrefabMetadataFile(const std::filesystem::path& path, const PrefabMetadataPatch& patch)` (**proposed**, in `PrefabFile.h/.cpp`):
1. Open the file via `fs::Disk::openFile(path)` and read the raw UTF-8 text.
2. Locate entity 0 (`worldspawn` block `{ ... }` before its first child brush or closing `}`). Replace/insert/remove only the patched `_tb_prefab_*` key-value lines (updating `_tb_prefab_saved` only if desired — see Owner Decision #1), leaving all body brush/entity lines byte-for-byte untouched so float formatting never drifts.
3. Write the result via `writePrefabFile(path, updatedBytes)` (`createFileAtomic`, safe on both Windows and Linux), then notify all open windows via `m_appController.mapWindowManager().prefabWasSaved(path)` (`lib/TbUiLib/src/MapWindowManager.cpp:251`: `mapWindow->prefabWasSaved(path);`).

**Open-window guard (`checkNotOpen`).** `PrefabPanel::checkNotOpen` (`PrefabPanel.cpp:1263-1266`) calls `MapWindowManager::checkNotOpen` (`MapWindowManager.cpp:255-265`), which focuses any window with that file open and returns `fmt::format("{} is open in a window; save or close it there first", path)` (`:262`). Both lock-icon toggles and Properties saves call `checkNotOpen(entry->absolutePath)` first, matching `updatePrefabFromSelection` (`PrefabPanel.cpp:591`: `return checkNotOpen(entry->absolutePath) | ...`) and `deletePrefabFile` (`:607`). See Owner Decision #1 for whether to allow editing through an open prefab editor instead.

**Hash, placed `_tb_prefab_hash`, and Refresh count.** `readPrefabWorld` (`lib/TbMdlLib/src/PrefabLibrary.cpp:163-167`) computes `hash = fnv1a64HexNormalizedLineEndings(bytes);` (`:167`) over the entire file. Rewriting any worldspawn key therefore changes `entry.hash`. `PrefabLibrary::changedPlacements()` (`:1217-1224`) checks `return placement.entry && placement.entry->hash == placement.placedHash;` (`:1221`). Placed copies keep their old `_tb_prefab_hash` until refreshed, and `PrefabPanel::updateRefreshButton()` (`PrefabPanel.cpp:990-1010`: `m_refreshButton->setText(hasFiles ? tr("Refresh (%1)").arg(describeChangedFiles(counts)) : tr("Refresh"));` `:1004-1005`) increments the changed count, following the existing D17 rule (`lib/TbUiLib/include/ui/PrefabPanel.h:74-76`: `Placed assemblies whose file has changed are refreshed only when the user says so (D17)`).

---

### 2.2 The Sharelock Lock Icon

**Cell layout and rendering.** `PrefabBrowserView` inherits `CellView` (`lib/TbUiLib/include/ui/CellView.h:45`: `class CellView : public RenderView`). `PrefabBrowserView::doInitLayout` (`lib/TbUiLib/src/PrefabBrowserView.cpp:719-728`) fixes cell width at `93.0f` (`:725`), height `64.0f..128.0f` (`:726`), and margins `5.0f`. `CellView::renderContents` (`lib/TbUiLib/src/CellView.cpp:399-438`) calls `doRender(gl, m_layout, y, h);` (`:421`), then disables depth testing (`:434`) and renders title bars (`:436-437`). Inside `PrefabBrowserView::doRender` (`PrefabBrowserView.cpp:979-996`), the existing passes are:
- `renderEdges(gl, layout, y, height, transformation);` (`:993`)
- `renderModels(gl, layout, y, height, transformation);` (`:994`)
- `renderThumbnails(gl, layout, y, height, transformation);` (`:995`)

**Drawing the overlay.** Add `renderSharelockIcons(gl, layout, y, height, transformation)` (**proposed**) at the end of `doRender`, after `renderThumbnails`, with `gl.disable(GL_DEPTH_TEST)` (restoring depth test or letting `CellView` disable it at `:434`) and `gl.frontFace(GL_CCW)`. Reuse `renderThumbnails`'s 2D orthographic projection (`PrefabBrowserView.cpp:1118-1122`) and layout-to-GL coordinate flip `height - (top - y)` (`:1164-1167`). Define `lockIconRect(const Cell& cell)` (**proposed**) in layout coordinates as a `16 x 16` pt square inset `2.0f`–`3.0f` pt from `cell.itemBounds().right()` and `cell.itemBounds().top()` (referencing `const auto& bounds = cell.itemBounds();` `:1153`).

**Icon assets and contrast.** Existing 16×16 SVGs under `app/TrenchBroom/resources/graphics/images/` are `Lock_on.svg` (`viewBox="0, 0, 16, 16"` `:13`, closed shackle `:72`) and `Lock_off.svg` (open shackle `:71`), plus `Locked_small.svg` (12×12). Both `Lock_on.svg:64,73` and `Lock_off.svg:63,72` use dark grey `fill:#3f3f3f` / `stroke:#3f3f3f`, which has poor contrast over dark `Preferences::BrowserBackgroundColor` (`PrefabBrowserView.cpp:1005`) and dark thumbnails. Rasterize `Lock_on.svg` and `Lock_off.svg` at `devicePixelRatioF()` (`CellView.cpp:407`) into cached `gl::Texture`s with a high-contrast foreground tint over a subtle semi-opaque corner backdrop (or light/accent tint for the locked state).

**Click hit-testing and drag suppression.** `CellView::mousePressEvent` (`CellView.cpp:217-233`) sets `m_potentialDrag = true;` (`:224`); `mouseMoveEvent` (`:272-278`) starts a drag once moved `>= QApplication::startDragDistance()`; `mouseReleaseEvent` (`:235-251`) invokes `doLeftClick(m_layout, x, y);` (`:249`). Add a virtual hook `virtual bool canStartDragAt(Layout& layout, float x, float y);` (**proposed**, default `true`) in `CellView` checked in `mousePressEvent` (`:224`) so pressing inside `lockIconRect` never initiates a prefab drag. In `PrefabBrowserView::doLeftClick` (`PrefabBrowserView.cpp:1246-1252`), test whether `(x, y)` lies in `lockIconRect(*cell)`: if so, emit `toggleSharelockRequested(path)` (**proposed**), connected in `PrefabPanel::createGui` (`PrefabPanel.cpp:704-750`) to `toggleSharelock(path)` (**proposed**); otherwise keep `selectEntry(cellData(*cell).entry->absolutePath);` (`:1250`).

**States, ineligible prefabs, and tooltips.**
- **Locked (`sharelock == true`, valid):** `Lock_on.svg` (accent/bright). Click turns sharelock off.
- **Unlocked (`sharelock == false`, eligible brush assembly):** `Lock_off.svg`. Click turns sharelock on.
- **Ineligible (holds an entity, `PrefabKind::Entity`, or `cohort == true`):** show dimmed `Lock_off.svg` so clicking it still triggers the explanatory entity-block warning (`review/design2/RULINGS.md:20-21`; see Owner Decision #2). Omit the icon on failed `entry.error` cells.
- **Tooltip:** `CellView::updateTooltip` (`CellView.cpp:373-391`) calls `QToolTip::showText(event->globalPos(), tooltip(*cell));` (`:383`) with no coordinates. Add virtual `tooltip(const Cell& cell, float x, float y)` (**proposed**, defaulting to `tooltip(cell)`) in `CellView`. Over `lockIconRect`, show lock state and click action (or why sharelocking is blocked); elsewhere in the cell, extend `PrefabBrowserView::tooltip` (`PrefabBrowserView.cpp:1210-1244`) with `Sharelocked: Yes` and/or `Cohort: <type>` lines.

**Placed copies on toggle.** Toggling sharelock calls `updatePrefabMetadataFile`, which changes `entry.hash`. Placed copies in open maps appear in `Refresh (N changed)` and convert only when the user clicks Refresh (D17, `PrefabPanel.h:74-76`). See Owner Decision #3 for whether toggling should also offer an immediate Refresh prompt.

---

### 2.3 Properties

**Prefab window entry point.** In `PrefabBrowserView::doContextMenu` (`PrefabBrowserView.cpp:1254-1310`), directly below `tr("Edit Prefab...")` (`:1268`), add `tr("Properties...")` emitting `prefabPropertiesRequested(path)` (**proposed**), enabled for any valid prefab (`!entry.error`). Connect it in `PrefabPanel::createGui` (`PrefabPanel.cpp:704-750`) to `openPrefabProperties(path)` (**proposed**).

**Viewport radial menu entry point.** `MapViewBase::showPopupMenuLater` (`lib/TbUiLib/src/MapViewBase.cpp:1959-1962`) resolves `auto* hitNode = mdl::hitToNode(pickResult().first(type(mdl::nodeHitType())));` (`:1959`) and `auto* clickedGroup = hitNode ? mdl::findOutermostClosedGroup(hitNode) : nullptr;` (`:1960`). Sector 0 (`:2118-2133`) is `sector.label = tr("Properties");` (`:2121`) with a direct `sector.callback` calling `ensureClickedNodeSelected();` (`:2129`) and `win->openEntityProperties();` (`:2130`, opening `EntityPropertiesDialog`, `MapWindow.cpp:4337-4346`). When `clickedGroup && clickedGroup->group().prefabPath()` (or when nothing was hit and the sole selected group has `prefabPath()`), resolve the file through `map.prefabLibrary().entryForPrefabPath(*prefabPath)` (calling `PrefabPanel::scanOnce()` first if the library has not scanned yet; if the file is missing, show a warning naming the missing prefab path) and open `PrefabPropertiesDialog` (**proposed**) for that prefab file. Because a non-sharelocked placed assembly (such as a monster cohort) can contain entities the mapper may also want to inspect, Sector 0's presentation when clicking a placed prefab is listed in Owner Decision #4 (dropdown with `"Prefab Properties..."` + `"Entity Properties..."` using `RadialMenuSector::items`, vs direct-click opening Prefab Properties).

**Widget choice and key list.** `EntityPropertyModel::updateFromMap` (`lib/TbUiLib/src/EntityPropertyModel.cpp:682-691`) is bound to `const auto entityNodes = m_document.map().selection().allEntities();` (`:686`), edits live map entities through undoable commands, has no boolean value checkboxes, and allows arbitrary free-form keys. `EntityPropertiesDialog` (`lib/TbUiLib/src/EntityPropertiesDialog.cpp:41-81`) is a modeless wrapper around it. Do **not** force-fit `EntityPropertyGrid`; build a dedicated modal `PrefabPropertiesDialog` (**proposed**) following `SavePrefabDialog` (`SavePrefabDialog.cpp:268-406`: `QDialog`, `QFormLayout`, `QCheckBox`, `QLineEdit`, `QPlainTextEdit`, `QDialogButtonBox`).
- **Scope banner:** Displays the prefab's library path (`user/...` or `mod/...`) and the notice: *"These keys are stored in the prefab file and apply to every placed copy."* (`review/design2/RULINGS.md:41-42`).
- **Tick boxes (`QCheckBox`):**
  - **Sharelock** (`_tb_prefab_sharelock`) — triggers the entity block warning if ticked on an ineligible prefab (Section 2.4).
  - **Cohort** (`_tb_prefab_cohort`) — mutually exclusive with Sharelock (Section 2.5).
- **Text fields:**
  - **Cohort type** (`_tb_prefab_cohort_type`, single-line `QLineEdit`, enabled only when **Cohort** is ticked).
  - Editable **Tags** (`_tb_prefab_tags`) and **Description** (`_tb_prefab_description`) plus read-only **Name**, **Kind**, **Class**, **Saved**, **Source** (see Owner Decision #6 on whether Properties edits only the new keys or also Tags/Description).
- **Save path:** On OK, runs `checkNotOpen(entry.absolutePath)`, validates entity block and mutual exclusion, calls `updatePrefabMetadataFile`, and broadcasts `prefabWasSaved(path)`.

---

### 2.4 The Entity Block

**Exact definition of "an entity in the prefab".** From `PrefabFile.cpp:91-107` (`collectEntityNodes`) and `PrefabLibrary.cpp:190-214, 224-250` (`bodyNodes`, `firstEntityNode`), a prefab's `WorldNode` layers can hold:
- For `PrefabKind::Entity`: one `EntityNode` (point entity, or brush entity with child `BrushNode`/`PatchNode`). Always holds an entity -> **blocked**.
- For `PrefabKind::Assembly`: one `GroupNode` whose descendants can be `BrushNode`, `PatchNode`, nested `GroupNode`, and `EntityNode` (point or brush entity).
- **Rule:** A prefab holds an entity iff any descendant of `bodyNodes(world)` is an `EntityNode` (equivalently `firstEntityNode(bodyNodes(world)) != nullptr` or `kind == PrefabKind::Entity`). Worldspawn itself is `WorldNode`, not `EntityNode`, so regular brushes inside the assembly's `GroupNode` are allowed.
- **Patches and nested groups:** `review/design2/RULINGS.md:7-9, 132-135` defines sharelocking for collections of regular map brushes (`func_sharechunk` holds brushes). A `PatchNode` or a nested `GroupNode` inside an assembly cannot be represented cleanly in a flat brush-only `func_sharechunk` without flattening or engine patch support; track `hasPatches` and `hasNestedGroups` (**proposed**) and see Owner Decision #7.

**Zero-disk-I/O detection (above and below the 256-brush budget).** `PrefabLibrary.h:60` caps kept worlds at `constexpr auto PrefabWorldBrushBudget = std::size_t(256);`. For `<= 256` brushes+patches, `entry.world` (`PrefabLibrary.h:111`) is kept in memory. For `> 256`, `readPrefabEntry` (`PrefabLibrary.cpp:592-602`) builds `entry.bodyPreview = makeBodyPreview(*entry.world);` (`:596`) and drops `entry.world.reset();` (`:601`). Relying solely on `!entry.bodyPreview->firstEntityClassname.empty()` (`PrefabLibrary.h:78`, `PrefabLibrary.cpp:334`: `preview.firstEntityClassname = entity.classname();`) has a corner case: an entity with an explicit empty `"classname" ""` produces `""`. Fix: add `bool hasEntities = false;` (and `std::string firstEntityClassname;`, `std::size_t entityCount = 0;`, `bool hasPatches = false;`, `bool hasNestedGroups = false;`, all **proposed**) directly on `PrefabEntry`, populated in `readPrefabEntry` (`PrefabLibrary.cpp:581-602`) before `entry.world.reset()`. Checking eligibility is then O(1) with zero file reads.

**Warning text** (shown via `QMessageBox::warning`, matching `PrefabPanel.cpp:514, 1457`):
> **Cannot Sharelock Prefab**  
> Sharelocking stores a prefab's regular map brushes once as shared map data so repeated copies do not consume entity slots or duplicate brush geometry and collision data.  
> This prefab cannot be sharelocked because it contains an entity (`<firstEntityClassname>`, `<entityCount>` total). Remove all entities from the prefab — or save a brush-only copy — before enabling Sharelock.

**All re-check points:**
1. **Lock icon click / Properties dialog:** refuses designation and displays the warning above.
2. **Update from Selection (`SavePrefabDialog::accept`, `SavePrefabDialog.cpp:212-266`):** if updating a sharelocked prefab and `!collectEntityNodes(m_nodes).empty()`, refuse or prompt to clear `_tb_prefab_sharelock` (Owner Decision #5).
3. **Prefab editor save (`MapWindow::updatePrefabMetadata`, `MapWindow.cpp:4940-5004`):** if `_tb_prefab_sharelock == "1"` and `firstEntityNode(bodyNodes(worldNode)) != nullptr`, warn via `warnMalformedPrefabBody` (`:5006-5010`) or clear/block (Owner Decision #5).
4. **External edit / library scan (`readPrefabEntry`, `PrefabLibrary.cpp:581-602`):** if a scanned file has `metadata.sharelock && hasEntities`, set `entry.sharelockInvalid = true` (**proposed**), treat effective sharelock as `false` (never placed as sharelocked), log a warning, and surface the reason in the cell tooltip and on Refresh.

---

### 2.5 Cohort and Cohort Type

**Storage.** `_tb_prefab_cohort` (`"1"` or absent) and `_tb_prefab_cohort_type` (free text, trimmed single line) live exclusively on the prefab file's worldspawn (`review/design2/RULINGS.md:29, 142-143`). `cloneBodyNodes` (`PrefabLibrary.cpp:375-391`) clones only layer children, never worldspawn keys, so cohort keys are never written onto placed monsters.

**Monster-class check.** `struct EntityDefinition` (`lib/TbMdlLib/include/mdl/EntityDefinition.h:49-74`) stores only `name`, `color`, `description`, `propertyDefinitions`, `pointEntityDefinition`, and `index` (`:51-56`); it does **not** retain Doom 3 `spawnclass` or `.def` inheritance (`idAI` / `monster_default`). The editor only sees classname strings (as `isLightClassname` checks `"light"` prefix at `PrefabLibrary.cpp:219-222`). The editor therefore cannot authoritatively distinguish monster entities from other point entities today — see Owner Decision #8 (options: require `hasEntities` only, warn if any entity lacks `"monster_"` prefix, or hard-require `"monster_"` prefix).

**Filtering in the prefab panel.** Today `PrefabFilter` (`lib/TbUiLib/include/ui/PrefabBrowserView.h:80-91`) holds `words` and `tags` with `constexpr auto PrefabTagFilterPrefix = std::string_view{"tag:"};` (`:94`); `prefabFilterFromText` (`PrefabBrowserView.cpp:498-517`) splits on spaces; `matchesWord` (`:206-214`) checks `metadata.name`, `metadata.className`, and `metadata.tags`; `m_filterBox` (`PrefabPanel.cpp:669-675`) sets placeholder and tooltip. Extend as follows:
- Add `std::vector<std::string> cohortTypes;` and `bool cohortsOnly = false;` (**proposed**) to `PrefabFilter`, and `constexpr auto PrefabCohortFilterPrefix = std::string_view{"cohort:"};` (**proposed**).
- Plain filter words also match `metadata.cohortType` (case-insensitive substring).
- `cohort:<type>` matches whole `metadata.cohortType` ignoring case; bare `cohort:` sets `cohortsOnly = true` (matches any prefab with `metadata.cohort == true`). Update `m_filterBox` placeholder/tooltip accordingly. (See Owner Decision #9 on adding `Cohorts` / `Sharelocked` to `m_kindChoice` at `PrefabPanel.cpp:660-662`.)

**Mutual exclusion with Sharelock.** Sharelock forbids entities; Cohort is for monster entities. They cannot both hold:
- In `PrefabPropertiesDialog`: ticking **Cohort** unchecks and disables **Sharelock** (with inline hint) and enables **Cohort type**; ticking **Sharelock** unchecks and disables **Cohort** and **Cohort type**.
- Clicking the lock icon on a Cohort prefab shows the entity-block warning (plus a line noting Cohort and Sharelock are mutually exclusive).
- If an externally edited file has both `"1"`, `readPrefabEntry` logs a warning and sets `sharelockInvalid = true` (effective sharelock `false`).

---

### 2.6 Unit & UI Tests

- `lib/TbMdlLib/test/src/tst_PrefabFile.cpp`: read/write `_tb_prefab_sharelock`, `_tb_prefab_cohort`, `_tb_prefab_cohort_type`; `updatePrefabMetadataFile` preserves brush bytes identically across CRLF/LF; entity detection across point, brush, and nested-group entities; mutual exclusion.
- `lib/TbMdlLib/test/src/tst_PrefabLibrary.cpp`: scanning new keys; `hasEntities` above and below `PrefabWorldBrushBudget` (256), including empty-classname entity above 256 brushes; external edit with both sharelock and entity sets `sharelockInvalid`.
- `lib/TbUiLib/test/src/tst_PrefabPanel.cpp`: `lockIconRect` hit-test and toggle; drag suppressed when pressing on lock rect; entity-block warning on entity/mixed prefab; `PrefabPropertiesDialog` save and `checkNotOpen` refusal; `cohort:` and plain-word filtering; Refresh count increments after metadata edit.

### 2.7 Corrections and Additions from Review r2 (reviewer B, `review/r2/opusB/report-part1.md`)

Each item was checked by the director against the source before it was taken.

1. **The in-place rewrite of Section 2.1, completed (B-15).** The patch of the worldspawn's key lines must: skip the file's header comments (`PrefabFile.cpp:482` `writeMapHeader`) and the `// entity 0` line; escape values as the map writer does (`MapFileSerializer.cpp:729-730`), since `cohort type` is free text; give inserted lines the file's own line ending (the hash normalises line endings, `PrefabLibrary.cpp:167`; version control does not); and, when the atomic replace fails (a read-only file or folder, a mod root under version control), leave the cell's state unchanged and say why. The panel treats the write as its own if it ends in `PrefabPanel::prefabWasSaved` (own writes are ignored for 2 s, `PrefabPanel.cpp:97` `constexpr auto OwnWriteInterval = 2s;`).
2. **The hash covers the whole file (B-19).** `PrefabLibrary.cpp:167` hashes every byte, so a change of Tags, Description or `cohort type` marks every placed copy as changed, and after a Refresh a sharelocked prefab's chunk name (`sharechunk_<hash>`) changes in every map. The hash stays as it is (it is what a placement records); **Refresh of a change that touched keys only leaves the copies' brushes untouched** and updates the recorded hash and the chunk's name.
3. **New placements after a toggle (B-20).** A new placement of a prefab that is already placed is a linked duplicate of the old placement (`CreatePrefabTool.cpp:193-195`), found by path, not by hash (`:107-109`), so it takes the old sharelock state until Refresh. This is why Owner decision 3 now recommends offering Refresh after a toggle.
4. **The lock glyph has a meaning already (B-23).** The layer list's lock toggle uses the same icon for "cannot be selected or edited" (`LayerListBox.cpp:56` `createBitmapToggleButton("Lock.svg", tr("Toggle locked state"))`). The user asked for a lock icon, so it stays; its tooltip says "Sharelock" and what it does.
5. **A radial sector is a direct click or a dropdown, never both (B's question 6).** A sector with items opens its dropdown and ignores its callback (`RadialMenuWidget.cpp:311` `if (!sector.items.empty())`). Owner decision 4's option (B) would make sector 0 change kind with what was clicked; (A) keeps it a dropdown whenever a placed prefab is clicked.
6. **A prefab above 256 brushes is read again when placed** (`CreatePrefabTool.cpp:210-215`): the entity check of Section 2.4 is repeated on that read, not taken from the scan.
7. **Test filters (B-27).** The prefab tests carry no tags (`tst_PrefabFile.cpp:160` `TEST_CASE("PrefabFile")`); Gates PK1-A and PK1-B select by test name, not by `[PrefabFile][PrefabLibrary]` or `[PrefabPanel]`, which match nothing.

---

## 3. CVars and Commands

None (editor-only package; no engine CVars or console commands).

---

## 4. Verification Gates and Rollback

- **Gate PK1-A (Model tests, Windows & Linux):** Build and run `TbMdlLibTest` with the tests named `PrefabFile` and `PrefabLibrary` (by name: they carry no tags, Section 2.7 item 7) — all new cases in `tst_PrefabFile.cpp` and `tst_PrefabLibrary.cpp` pass; existing prefab tests remain green.
- **Gate PK1-B (UI tests, Windows & Linux):** Build and run `TbUiLibTest` with the `PrefabPanel` tests selected by name — lock icon click/drag/tooltip, entity-block warning, `PrefabPropertiesDialog`, `checkNotOpen`, `cohort:` filter, and Refresh count bump all pass.
- **Gate PK1-C (Manual smoke on Windows & Linux):** On a dark theme, verify `Lock_on.svg`/`Lock_off.svg` legibility over wireframe and PNG thumbnail cells; verify viewport right-click Sector 0 on a placed prefab opens prefab keys and edits persist to disk; verify toggling sharelock on an assembly with a `light` or `monster_zombie_fat` pops the warning and leaves the file unchanged.
- **Rollback:** Revert `WP-PK1` commits. Unknown `_tb_prefab_*` worldspawn keys in prefab files are ignored by unpatched `readPrefabMetadata` (`PrefabFile.cpp:770-810`), so existing prefab files remain readable.

---

## 5. Owner Decisions

1. **Editing metadata while a prefab is open in a prefab editor window** *(Section 2.1)*:
   - *Options:* (A) Refuse via existing `checkNotOpen` (`MapWindowManager.cpp:255-265`), focusing the open window; (B) Apply the metadata change to the open window's `WorldNode` as an undoable edit.
   - *Recommendation:* **(A)** — matches DD-39 (`updatePrefabFromSelection` and `deletePrefabFile`) and avoids split state between unsaved editor buffers and disk. Also decide whether in-place metadata edits update `_tb_prefab_saved` (recommend: keep `_tb_prefab_saved` unchanged, matching DD-30).
2. **Lock icon appearance on ineligible (entity-containing) prefabs** *(Section 2.2)*:
   - *Options:* (A) Show dimmed `Lock_off.svg`, clickable to pop the explanatory warning; (B) Hide the lock icon completely (only show the warning from Properties).
   - *Recommendation:* **(A)** — keeps the lock icon discoverable and directly satisfies `review/design2/RULINGS.md:20-21` from the browser grid.
3. **Placed copies in the open map when sharelock is toggled** *(Section 2.2)*:
   - *Options:* (A) Follow D17 (`PrefabPanel.h:74-76`): increment `Refresh (N changed)`, update copies only when user clicks Refresh; (B) Immediately show the existing Refresh confirmation dialog for that prefab's placements.
   - *Recommendation (changed in review, B-20):* **(B)** — until a Refresh, a new placement of an already placed prefab is a linked duplicate of the old placement and keeps the old state (Section 2.7 item 3), so a toggle that does not offer the Refresh leaves the mapper placing copies that are not what the icon shows. The drafter had recommended (A).
4. **Viewport radial menu Sector 0 (`Properties`) on a placed prefab** *(Section 2.3)*:
   - *Options:* (A) Turn Sector 0 into a 2-item dropdown (`"Prefab Properties..."`, `"Entity Properties..."`) when right-clicking a placed prefab, matching `"clicking on a 'Properties' dropdown"` (`review/design2/RULINGS.md:17`); (B) Direct click opens Prefab Properties on brush-only prefabs, dropdown only when the prefab holds entities; (C) Direct click always opens Prefab Properties.
   - *Recommendation:* **(A)** — matches the user's wording and keeps Entity Properties reachable on monster/entity assemblies.
5. **Entity added to an already-sharelocked prefab (Update from Selection / Prefab Editor save)** *(Section 2.4)*:
   - *Options:* (A) Refuse save/update with the entity-block warning until the mapper removes the entity or unchecks Sharelock; (B) Automatically clear `_tb_prefab_sharelock` with a warning; (C) Allow save with status-bar warning (`warnMalformedPrefabBody`) and treat effective sharelock as off on scan.
   - *Recommendation:* **(A)** on `Update from Selection` (dialog prompt offering to clear sharelock or cancel) and **(B)** or **(C)** in prefab editor save (recommend **(C)** matching `MapWindow.cpp:4959-4964`, where malformed assembly saves warn without losing work).
6. **Keys editable in `PrefabPropertiesDialog`** *(Section 2.3)*:
   - *Options:* (A) New keys (`Sharelock`, `Cohort`, `Cohort type`) plus existing `Tags` and `Description`, with `Name`/`Kind`/`Class`/`Saved`/`Source` read-only; (B) Only the three new keys (all existing keys read-only).
   - *Recommendation:* **(A)** — lets mappers organize tags and cohort types in one place without renaming files.
7. **Patches and nested groups inside a sharelocked assembly** *(Section 2.4)*:
   - *Options:* (A) Block both `PatchNode`s and nested `GroupNode`s with a specific warning (brush-only flat assembly required); (B) Allow nested brush-only `GroupNode`s (flattened in `func_sharechunk`), block `PatchNode`s; (C) Allow `PatchNode`s (requires Cluster F support in `func_sharechunk`).
   - *Recommendation:* **(A)** until Cluster F confirms whether patches are supported in `func_sharechunk`.
8. **Monster-class validation when setting `Cohort`** *(Section 2.5)*:
   - *Options:* (A) Require at least one `EntityNode` only (no classname check); (B) Require at least one `EntityNode` and show a non-blocking warning if any entity classname does not start with `"monster_"`; (C) Hard-require `"monster_"` prefix.
   - *Recommendation:* **(B)** — `EntityDefinition` (`EntityDefinition.h:49-74`) does not store `spawnclass`, so a hard prefix check would reject custom AI classes.
9. **Kind dropdown (`m_kindChoice`) in `PrefabPanel`** *(Section 2.5)*:
   - *Options:* (A) Keep `All / Entities / Assemblies` and filter cohorts via `cohort:` in the filter box; (B) Add `Sharelocked` and `Cohorts` entries to `m_kindChoice` (`PrefabPanel.cpp:660-662`).
   - *Recommendation:* **(B)** — one-click browsing for sharelocked and cohort prefabs alongside `cohort:<type>` filtering.
10. **Safeguards on the lock-icon click** *(added in review, B-18)*: one click rewrites a shared file at once, with no undo, and changes its hash, so every copy in every map that uses it shows as changed.
   - *Options:* (A) the click acts at once, as drafted; (B) the click asks for confirmation when the file is in the mod root or has copies placed in the open map, naming the count; (C) the click always asks.
   - *Recommendation:* **(B)** — the user asked for the click; the confirmation appears only where the click reaches beyond the one prefab cell.

---

## 6. Not Verified

- Line numbers cited in this document are from `TrenchBroom-lf` branch `2C.r` (`8582ce6b1`) and `rbdoom-j91m` branch `join-91m` (`5d1c353f`); re-verify on the plan's target branch (`review/design2/RULINGS.md:62-65`).
- `CellLayout` header implementation (`cell.itemBounds()`, `cell.titleBounds()`, `layout.cellAt(x, y)`) was not opened directly; its methods were observed through `CellView.cpp` and `PrefabBrowserView.cpp`.
- `loadSVGIcon` / SVG-to-`gl::Texture` helper implementation (`QStyleUtils.cpp` / `BitmapButton.cpp`) was not read; DPR-aware SVG rasterization to `gl::Texture` should be verified against existing UI texture upload helpers before coding.
- `tst_PrefabFile.cpp`, `tst_PrefabLibrary.cpp`, and `tst_PrefabPanel.cpp` were inspected only for structure (lines 1–60 each), not full test fixture helpers.
