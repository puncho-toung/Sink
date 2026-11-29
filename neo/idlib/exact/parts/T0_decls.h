// ExactTerrain part T0 -- declarations (WP2.0, plan rev R). Do not edit outside TC8's rule (a change after 2C-2 goes through
// the director).
//
// Source: M2.11's trimmed T0 (stages/2C-2/replan/astra-1/core/T0_decls.h) with the TC9 amendments of rev R section 2
// (FoldParams { xsplit }, FoldOut.numTiles, FoldBrush.tile = the stable tileId, FoldBrush.piece widened to uint16, TileIndex,
// BuildTileIndex, ValidateTile, FoldTile, FoldTileScratchBytes), plus the drafted declarations the kept parts T4 and T7 need
// (old T0: FitRegion, FitPoint, FitPoints, TileEdit, EditApprox, IntervalOp and the edits) and CR3-7's SpanPlaneKeys. Struck
// (rev R, R1/R4): ROLE_CLIP, FSF_CELLPLANE, CellFoldParams, the slab and verify fields, the face digests, the codes
// cellplane (13), edgecontact (19) and fancontact (20). Part conventions: see C0_decls.h.
// GetTerrainTile( i ) returns const exact::terrain::Tile*, valid for the idMapFile's lifetime: engine side
// (neo/idlib/MapTerrain.h), not in the core.
#ifndef EXACT_PART_T0_DECLS_H
#define EXACT_PART_T0_DECLS_H

#include <cstddef>
#include <cstdint>
#include "C0_decls.h"

namespace exact { namespace terrain {

// ---- TC9 ---------------------------------------------------------------------------------------------------------------
// FOLD_VERSION (TERRAIN_FOLD_VERSION, TC12 as amended): bumps on any change to fold output for some input, a flip of the
// terrain_xsplit default included. Compilers log it (.terrainlog) and fold it into the cache identity (2C README section 3).
constexpr uint32_t ROW_VERSION = 1, FOLD_VERSION = 1;            // TERRAIN_ROW_VERSION, TERRAIN_FOLD_VERSION
constexpr uint16_t MAT_CAULK = 0xFFFF;                             // set by the fold on buried sides only

// ---- SC2.1: TC3's records, field names and order exactly as TC3 spells them (2C-4's ExactShade.h compiles against them).
// Naturally aligned at the TC3 sizes; the codec serializes field by field, little-endian, never memcpy (TC3). Record bits
// outside TC3's named bits must be 0 (I1).
struct Column { uint16_t first[2]; uint8_t count[2]; uint8_t diagonal, flags; uint32_t generation, reserved; };   // 16 B
struct Span   { uint32_t id, generation; uint16_t sample[6], material[3], flags; int16_t lotag, hitag; };          // 32 B
struct Sample { uint32_t id, generation; int16_t x, y, z; uint8_t blend, flags; };                                // 16 B
static_assert( sizeof( Column ) == 16 && offsetof( Column, count ) == 4 && offsetof( Column, diagonal ) == 6 &&
               offsetof( Column, flags ) == 7 && offsetof( Column, generation ) == 8 && offsetof( Column, reserved ) == 12,
               "TC3 Column layout" );
static_assert( sizeof( Span ) == 32 && offsetof( Span, generation ) == 4 && offsetof( Span, sample ) == 8 &&
               offsetof( Span, material ) == 20 && offsetof( Span, flags ) == 26 && offsetof( Span, lotag ) == 28 &&
               offsetof( Span, hitag ) == 30, "TC3 Span layout" );
static_assert( sizeof( Sample ) == 16 && offsetof( Sample, generation ) == 4 && offsetof( Sample, x ) == 8 &&
               offsetof( Sample, y ) == 10 && offsetof( Sample, z ) == 12 && offsetof( Sample, blend ) == 14 &&
               offsetof( Sample, flags ) == 15, "TC3 Sample layout" );
constexpr uint8_t  COL_HOLE = 1, COL_DETACHED = 2, SAMPLE_PINNED = 1;
constexpr uint32_t TERRAIN_MAX_SPANS_PER_TRI = 16, TERRAIN_MAX_MATERIALS = 255, TERRAIN_ROW_CHUNK_BYTES = 750;
constexpr int32_t  TERRAIN_MIN_THICKNESS = 4, TERRAIN_MIN_VOLUME = 1, TERRAIN_MIN_ALTITUDE = 16;
#ifndef EXACT_TEST_MAX_DISPLACE
constexpr int32_t  TERRAIN_MAX_DISPLACE = 0;   // 2C-2b: 32, and 16 when step == 64 (TerrainMaxDisplace( step ))
#else
constexpr int32_t  TERRAIN_MAX_DISPLACE = EXACT_TEST_MAX_DISPLACE;   // WP2.0: the checks' override that SC2.1's #ifndef implies
#endif
constexpr int32_t TerrainMaxDisplace( int32_t step ) {
    return step >= 128 ? TERRAIN_MAX_DISPLACE : ( step == 64 ? TERRAIN_MAX_DISPLACE / 2 : 0 );
}
enum Role : uint8_t { ROLE_TOP = 0, ROLE_BOTTOM, ROLE_SIDE0, ROLE_SIDE1, ROLE_SIDE2, ROLE_INTERNAL };     // TC7 numbering
constexpr uint8_t FSF_BURIED = 1;                                          // FoldSide::flags (TC7 BURIED)
enum HeadroomResult : uint32_t { FITS = 0, NOFIT = 1, CREASE = 2 };        // TC9 Headroom's return
// TC4 codes as amended by rev R: 13 (cellplane), 19 (edgecontact) and 20 (fancontact) are retired and never reused.
enum DiagCode : uint32_t { DIAG_CANONICAL = 1, DIAG_VERTEX, DIAG_XY, DIAG_DISPLACE, DIAG_ORIENT, DIAG_ORDER, DIAG_PINCH, DIAG_MERGE,
    DIAG_THIN, DIAG_CAPS, DIAG_MATERIAL, DIAG_STEP, DIAG_NONCONFORMING = 14, DIAG_RANGE, DIAG_OVERFLOW, DIAG_VERSION, DIAG_DECODE };
// The TC4 word, for every printer (data only, so defined here; "unknown" for a code outside DiagCode).
inline const char* DiagWord( uint32_t code ) {
    static constexpr const char* const words[19] = { "unknown", "canonical", "vertex", "xy", "displace", "orient", "order", "pinch",
        "merge", "thin", "caps", "material", "step", "unknown", "nonconforming", "range", "overflow", "version", "decode" };
    return code < 19 ? words[code] : words[0];
}

// Terrain client bounds (TC1's table, map frame, worst case; outside them the terrain layer refuses with range or overflow):
//   map-frame point |X|, |Y| <= 2^17 + 2^10; |Z| < 2^18                         int64
//   triangle edge dx, dy <= s + 2D <= 320 < 2^9; dz <= 65,535 < 2^16             int64
//   cap normal n_x, n_y < 2^26; n_z < 2^19                                       int64
//   side normal (dy, -dx, 0) <= 320                                              int64
//   fitted plane through samples <= 8448 apart, before gcd: n_x, n_y < 2^31; n_z < 2^29 (reduced key obeys the cap bound)
//   d = a X + b Y + c Z (reduced key) < 2^45                                     int64
//   comparison of two rationals (cross-multiplied) < 2^93                        I128
//   6 x piece volume = (2 area) * sum thickness < 2^19 * 2^18                    int64
// TERRAIN_MAX_DISPLACE < s/2 (TC1), so a sample's vertex is ( round( x/s ), round( y/s ) ); x, y in [0, 1024]; terrain keys'
// triple coordinates stay < 2^19 (asserted by M2.2's check).

struct Tile { uint32_t tileId; int32_t origin[3]; uint16_t step, numMaterials; uint32_t numCols, numSpans, numSamples;
              const Column* cols; const Span* spans; const Sample* samples; const char* const* materials; const char* name; };
struct KeyValue { const char* key; const char* value; };
struct Writer   { void* user; void ( *put )( void* user, const char* key, const char* value ); };
// code = TC4 word as an enum (DiagCode). Fields per code (SC2.1): tileId always; spanId/sampleId the offending record or 0;
// generation that record's; (a, b) = (vertex index j(N+1)+i, span index in the triangle) for vertex order pinch merge thin;
// (actual, limit) for caps range displace thin(volume); (column, triangle) for canonical orient nonconforming;
// (byte offset, key index) for decode.
struct Diag     { uint32_t code; uint32_t tileId, spanId, sampleId, generation; int32_t a, b; };   // code = TC4 word as an enum
// From the map (worldspawn terrain_xsplit), never from a cvar, so dmap, runAAS and the game's cm fallback fold alike (TC7 as
// amended). xsplit 0 = stock at crossing traces (rev R section 4, the default); 1 = the X-split (WP2.10, M2.12): a
// triangle with an accepted crossing point on a face folds into pieces, every other triangle exactly as at 0. Any other
// value is BADINPUT. Only FoldTile folds at 1 (scratch: FoldTileScratchBytesX); Fold, the whole-map convenience, takes 0.
struct FoldParams { uint8_t xsplit; };
// table contains cap uint32 words: cap/4 origin buckets (X,Y,index), then
// cap/4 ID hash indices. cap is a power of two, at least max(8,8*n).
// UINT32_MAX marks unused indices; storing XY makes origin probes tile-local.
// The caller keeps tiles and table unchanged while using the index.
struct TileIndex { const Tile* tiles; uint32_t count; uint32_t* table; uint32_t cap; };
struct FoldSide  { uint32_t plane; int8_t orient; uint8_t role, flags; uint16_t material; Triple triple; };
// tile is the stable tileId, so records survive input-array permutations. piece is uint16 (TC7 as amended: the X-split
// reaches 874 pieces per span); 0 for every brush of the raw fold.
struct FoldBrush { uint32_t firstSide, numSides, tile, spanId, generation; uint16_t column; uint8_t tri; uint16_t piece; };
// x*: the X-split's totals (XStats summed over the triangles that split; all 0 at xsplit 0): active faces, crossing pairs
// (each face counted once from each of its two triangles), accepted and skipped points, pieces of split triangles.
struct FoldOut   { Plane* planes; uint32_t numPlanes, maxPlanes; FoldSide* sides; uint32_t numSides, maxSides;
                   FoldBrush* brushes; uint32_t numBrushes, maxBrushes; uint32_t numTiles;
                   uint32_t xFaces, xCrossings, xAccepted, xSkipped, xPieces; };
inline Status   RowCounts( const KeyValue* kv, uint32_t n, uint32_t* cols, uint32_t* spans, uint32_t* samples, uint32_t* materials );
inline Status   DecodeRows( const KeyValue* kv, uint32_t n, Tile* out, Column* cols, Span* spans, Sample* samples, const char** mats );
inline Status   EncodeRows( const Tile& t, const Writer& w );           // TC5 keys, order and chunks
inline uint32_t RowsCrc( const KeyValue* kv, uint32_t n );
inline uint32_t Validate( const Tile* t, uint32_t n, const FoldParams& p, Diag* out, uint32_t maxOut );
inline size_t   FoldScratchBytes( const Tile* t, uint32_t n );
inline Status   Fold( const Tile* t, uint32_t n, const FoldParams& p, void* scratch, size_t bytes, FoldOut* out, Diag* d, uint32_t maxD, uint32_t* numD );
inline uint32_t WriteBrushText( const FoldOut& f, const Tile* t, char* buf, uint32_t cap );   // returns bytes needed
inline void     TileBounds( const Tile& t, const FoldParams& p, int32_t mins[3], int32_t maxs[3] );   // >= the fold's bounds
inline bool     IsFloor( const Plane& key, int orient, float minFloorCos );                          // EngineFloatPlane, then > minFloorCos
inline uint32_t Headroom( const Tile& t, uint32_t column, uint32_t tri, uint32_t span, int32_t halfWidth, int32_t height );   // FITS NOFIT CREASE
inline Status   BlendAt( const Tile& t, uint32_t spanId, uint8_t role, const RPoint& p, uint8_t* blend );                      // for 2C-4
inline Status   FitRegion( Tile* t, const uint32_t* caps, uint32_t numCaps, int32_t tolerance, int16_t* newZ, Diag* d, uint32_t maxD ); // caps: span << 1 | bottom

// FoldTile requires a successful BuildTileIndex and a map accepted by ValidateTile
// for every tile. It reads only this tile and the border spans of edge neighbours.
inline Status BuildTileIndex( const Tile* t, uint32_t n, uint32_t* table, uint32_t cap, TileIndex* out );
inline uint32_t ValidateTile( const Tile* t, uint32_t n, const TileIndex& ix, uint32_t i, Diag* out, uint32_t maxOut );
inline size_t FoldTileScratchBytes( const Tile& t );
// FoldTile's scratch at xsplit 1: the plane table for max( 5 numSpans, maxKeys ) keys (pass out->maxPlanes), the X-split's
// per-triangle scratch and room for maxPieces pieces of one triangle. CAPACITY with no diagnostic asks for more of either.
inline size_t FoldTileScratchBytesX( const Tile& t, uint32_t maxPieces, uint32_t maxKeys );
inline Status FoldTile( const Tile* t, uint32_t n, const TileIndex& ix, uint32_t i, const FoldParams& p,
                        void* scratch, size_t bytes, FoldOut* out, Diag* d, uint32_t maxD, uint32_t* numD );

// TC9 semantics as amended:
//  - IsFloor (director's log): n . invGravityDir > minFloorCos with n from EngineFloatPlane( CanonicalTriple( key, orient ) )
//    and invGravityDir = -Normalize( (0, 0, -1050) ) through the float replica (SC2.8). minFloorCos 0.6999999881 in aas.def.
//  - Headroom (director's log, SC2.8; drafted, no consumer until 2C-8's SC8.5): evaluated at the triangle's centroid (exact
//    rational): floor = top cap of span index `span` in the triangle, ceiling = bottom cap of span + 1 (none: +infinity);
//    m = g - f - H - r(|df/dx| + |df/dy| + |dg/dx| + |dg/dy|); m < 0: NOFIT; m >= 0 and every other triangle of the tile
//    whose closed footprint meets the open L-infinity box centroid +- r has a span with the same floor key whose next span has
//    the same ceiling key (or none when g is absent): FITS; else (a box crossing the tile edge included): CREASE.
//  - BlendAt (2C-4 CR-3, SC2.8): p on the face of span spanId in role TOP..SIDE2 (other roles, or p off the face: BADINPUT);
//    caps interpolate the three samples' blends barycentrically; a side interpolates along its edge, then linearly in Z between
//    the bottom and top lines; exact, rounded half up; a point on an edge uses that edge's two endpoints only.
//  - Validate (SC2.6, 2C-3 CR3-3, rev R R4): a wedge vertex (span.sample[k] == span.sample[k+3]) is legal while I6 holds;
//    equal heights as different samples are pinch; a point pinch (one shared sample between stacked spans) is legal; a
//    count-0 triangle outside a HOLE column is carved-through (legal, the fold emits nothing, neighbours' faces toward it
//    exposed); I7's material rule is the engine's decl test (solid contents, opaque), reported as material by the engine.
//  - Fold (rev R TC7 steps 1-3, 6-8; M2.11): one raw prism per (column, triangle, span); a side is BURIED (MAT_CAULK) iff the
//    opposite lattice spans cover it wholly, caps keep their role material; region-local per tile, planes interned in
//    emission order over tiles in ascending (origin Y, origin X); byte-identical for any worker count or tile-array order.
//  - FitRegion (SC2.9; director's reconciliation A0.6): the single-tile wrapper of FitPoints; fixed = PINNED only; caps with
//    a vertex left out stay unfitted; newZ tile-relative for every sample (unchanged outside the region).

// ---- 2C-2 additions accepted into TC9 (director's log) ------------------------------------------------------------------
// SC2.5: DecodeRows with the TC4 code its Status cannot carry (*d, may be null, filled on any failure).
inline Status   DecodeRowsDiag( const KeyValue* kv, uint32_t n, Tile* out, Column* cols, Span* spans, Sample* samples, const char** mats,
                                Diag* d );
// M2.6: EncodeRows plus key 8; fit in 0..64 writes terrain_fit, fit < 0 writes no key 8 (EncodeRows = EncodeRowsEx( t, -1, w )).
inline Status   EncodeRowsEx( const Tile& t, int32_t fit, const Writer& w );
// SC2.8: IsFloor for another class's gravity vector; the bulk forms of BlendAt.
inline bool     IsFloorG( const Plane& key, int orient, float minFloorCos, const float gravity[3] );
inline uint32_t SpanIndexById( const Tile& t, uint32_t spanId );          // index into t.spans, 0xFFFFFFFF when no span has spanId
inline Status   BlendAtIndex( const Tile& t, uint32_t spanIndex, uint8_t role, const RPoint& p, uint8_t* blend );
// CR3-7 (2C-3): the keys FoldTile emits for span index `span` of t before any X-split, in emission order (top cap, bottom
// cap, each side with positive area); returns their count (2..5), 0 for a span no column references or one in a HOLE column,
// UINT32_MAX for a malformed reference or a key the core refuses (out unchanged then). planes( Fold ) at xsplit 0 = the union
// of SpanPlaneKeys over every span; at xsplit 1 the X-split's cut planes are added (WP2.10).
inline uint32_t SpanPlaneKeys( const Tile& t, uint32_t span, Plane out[5] );

// SC2.9 (2C-3 CR3-1): one exact integer plane z = z0 + ( gi (X - X0) + gj (Y - Y0) ) / step through points of several tiles,
// (X0, Y0) the smallest lattice vertex of the set. A non-displaced point always joins; a displaced point joins iff
// step | ( gi dx + gj dy ); a fixed point joins only with move 0. Objective, lexicographic: fewest displaced points left out,
// then max |move|, then sum |move|, then smallest (gi, gj, z0). Every joined move <= tolerance; none feasible: DEGENERATE with
// DIAG_RANGE diags (sample, needed move, tolerance). Idempotent. A candidate whose triple is out of range is rejected (R-S.3).
struct FitPoint { int32_t x, y, z; uint8_t fixed, displaced; };   // map frame; fixed = PINNED (A0.6: no cell-plane pin)
inline Status FitPoints( const FitPoint* pts, uint32_t n, int32_t step, int32_t tolerance, int32_t* newZ, uint8_t* joined, Plane* key,
                         Diag* d, uint32_t maxD );                // CR3-1: one exact integer plane through points of several tiles

// SC2.10 (Revision 3, rev R): array edits ("interval ops"; 2C-3 is a first-class client; T7's rules win over any editor-side
// reading). Atomic: a refusal leaves every live record, count and TileEdit field byte-identical; the candidate is built in
// the arrays' spare tail (callers size ~2x + 8 records; ApplyIntervalsEx needs each half of the spare tail to hold its largest
// intermediate state; CAPACITY otherwise, all-or-nothing, and the caller retries larger). strokeId >= 1; written records get
// generation = strokeId. Sample sharing: an equal endpoint of a span of this triangle, else the live sample at (vertex, z)
// (the stroke's first), else new. An order crossing is `order` naming the vertex. Validation is the plain map's, one tile.
// Statuses: BADINPUT (malformed call or tile, HOLE target, strokeId 0, an input Validate refuses), CAPACITY (does not fit;
// `caps` (needed, available)), NONCONFORMING (the result would break TC4), OK.
// Rev R (R4) struck the contact rules and the line-pinch-only rule, so no approximation is offered any more: EditApprox and
// the Ex forms' `p` and `approx` arguments are gone (round 2, the coordinator's ruling; 2C-3 plan A2).
struct TileEdit   { Tile* t; Column* cols; Span* spans; Sample* samples; uint32_t maxSpans, maxSamples, nextSpanId, nextSampleId; };
// One edit of a stroke (2C-3's CR3-4): span = the input span index it was derived from (carve < count, add <= count);
// add 0 = carve, 1 = add; material used by add only.
struct IntervalOp { uint32_t column, tri; uint8_t span, add; int16_t lo[3], hi[3]; uint16_t material[3]; };
inline Status CarveIntervalEx ( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3], uint32_t strokeId,
                                Diag* d );
inline Status AddIntervalEx   ( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3], const uint16_t material[3],
                                uint32_t strokeId, Diag* d );
inline Status PinchVertices   ( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t vertexMask, uint32_t strokeId, Diag* d );
inline Status PinchVerticesEx ( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t vertexMask, uint32_t strokeId,
                                Diag* d );
inline Status DetachColumnsEx ( TileEdit* e, const uint32_t* columns, uint32_t n, uint32_t strokeId, Diag* d );
inline Status CanonicalizeEx  ( TileEdit* e, Diag* d );
inline Status ApplyIntervalsEx( TileEdit* e, const IntervalOp* ops, uint32_t n, uint32_t strokeId, Diag* d );
                                                                                     // CR3-4: a whole stroke, ops ascending
                                                                                     // (column, tri, span), validated once
// kept: CarveInterval, AddInterval, DetachColumns, Canonicalize = their Ex forms (DetachColumns and Canonicalize without d).
// PinchVertices replaces TC9's PinchVertex (PinchVertex( ..., vertex, ... ) = PinchVertices( ..., 1u << vertex, ... )).
inline Status CarveInterval( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3], uint32_t strokeId, Diag* d );
inline Status AddInterval  ( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3], uint16_t material[3],
                             uint32_t strokeId, Diag* d );
inline Status DetachColumns( TileEdit* e, const uint32_t* columns, uint32_t n, uint32_t strokeId );
inline Status Canonicalize ( TileEdit* e );            // restores I1 (sort samples, merge duplicate (vertex, z), remap, prefix
                                                       // sums, drop orphans); idempotent

}} // namespace exact::terrain
#endif // EXACT_PART_T0_DECLS_H
