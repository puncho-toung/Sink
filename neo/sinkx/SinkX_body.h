/*
===========================================================================

SinkX Deterministic Physics Engine
Bodies: slot pool, mass construction, principal frames, point transforms,
world inverse inertia, authoritative velocity writes, candidate poses and
travel bounds (M1-A + SXR-7/60/71).

===========================================================================
*/

#ifndef __SINKX_BODY_H__
#define __SINKX_BODY_H__

#include "SinkX_det.h"

static constexpr uint32 SX_BODY_MAX_CAPACITY = 1U << 20;
static constexpr uint32 SX_BODY_START_MASK = SX_START_ASLEEP | SX_START_NO_CONTACT | SX_START_ROLLER;
static constexpr uint32 SX_BODY_FLAG_MASK = 0x1FFU;
static constexpr uint32 SX_BODY_DIRTY_BITS = SX_BODY_VELOCITY_DIRTY | SX_BODY_BOUNDS_DIRTY;

// Per-slot payload in bytes of the named SoA arrays (M1-A §2).
static constexpr uint32 SX_BODY_HOT_BYTES = 152U;
static constexpr uint32 SX_BODY_COLD_BYTES = 180U;

/*
================================================
sxShapeCache_t
Private derived entry per registered shape, rebuilt on load and never saved.
unitMoments precede the inertia floor; surfaceRadius is an outward bound about
the body COM including every piece offset.
================================================
*/
struct sxShapeCache_t
{
	sxPose_t	shapeToBody;
	idVec3		unitMoments;
	float		surfaceRadius;
};

/*
================================================
sxBodyAssets_t
Borrowed view of the registered immutable assets a body definition may name.
shapes[id - 1] is shape ID id; material IDs below materialCount are valid
(0 is the default material).
================================================
*/
struct sxBodyAssets_t
{
	const sxShape_t*	shapes;
	uint32				shapeCount;
	uint32				materialCount;
};

/*
================================================
sxBodySaved_t
A-owned canonical live-slot fields handed back by J's loader. Derived
tensors, links and the shape cache are rebuilt, never read from a save.
================================================
*/
struct sxBodySaved_t
{
	sxPose_t		pose;
	sxVelocity_t	velocity;
	idVec3			inertiaLocal;
	float			mass;
	uint32			shape;
	uint32			material;
	uint32			group;
	uint32			owner;
	uint32			flags;
	float			travel;
};

/*
================================================
sxBodyForeignSaved_t
Persistent body-slot fields owned by C/E/I (M1-0 §2, M1-J §4).
J invokes Body_RestoreSlot followed by Body_RestoreForeignFields for live slots
before rebuilding broad-phase tree leaves from saved fatBounds.
================================================
*/
struct sxBodyForeignSaved_t
{
	idVec3		advertisedVelocity;
	float		advertisedTolerance;
	float		advertisedSpin;
	float		travelSinceInsert;
	float		lookAhead;
	sxBounds_t	fatBounds;
	idVec3		calmRef[3];
	sxSupport_t	support;
};

/*
================================================
sxBodyPool_t
Fixed-capacity SoA body store. One 16-byte aligned backing block holds every
array; each array base is 16-byte aligned and its slot stride is the element
size. Hot arrays first, then cold, then slot metadata and the shape cache.
================================================
*/
struct sxBodyPool_t
{
	// hot
	idVec3*			position;
	idQuat*			orientation;
	idMat3*			axis;
	idVec3*			linearVelocity;
	idVec3*			angularVelocity;
	float*			invMass;
	idVec3*			invInertiaLocal;
	idMat3*			invInertiaWorld;
	uint32*			flags;
	sxBodyHandle_t*	island;
	float*			travel;

	// cold
	float*			mass;
	idVec3*			inertiaLocal;
	uint32*			shape;
	uint32*			material;
	uint32*			group;
	uint32*			owner;
	sxPose_t*		shapeToBody;
	uint32*			firstPair;
	idVec3*			advertisedVelocity;
	float*			advertisedTolerance;
	float*			advertisedSpin;
	float*			travelSinceInsert;
	float*			lookAhead;
	sxBounds_t*		fatBounds;
	idVec3*			calmRef[3];
	sxSupport_t*	support;

	// slots
	sxSlotMeta_t*	meta;
	uint32			freeHead;
	uint32			capacity;

	// private derived shape cache, entry id - 1
	sxShapeCache_t*	shapeCache;
	uint32			shapeCount;
	uint32			shapeCapacity;

	float			inertiaFloor;
	uint32			freeTail;
	uint64			staleCount;		// stale or duplicate handle diagnostics
	uint64			bodiesVisited;	// per-body integrate / gyro / commit visits

	void*			block;
	uint64			blockBytes;
};

static_assert( sizeof( sxShapeCache_t ) == 44, "sxShapeCache_t size" );
static_assert( sizeof( sxBodyAssets_t ) == 16, "sxBodyAssets_t size" );
static_assert( sizeof( sxBodySaved_t ) == 92, "sxBodySaved_t size" );
static_assert( sizeof( sxBodyForeignSaved_t ) == 116, "sxBodyForeignSaved_t size" );
static_assert( sizeof( idVec3 ) * 4 + sizeof( idQuat ) + sizeof( idMat3 ) * 2 + sizeof( float ) * 2 + sizeof( uint32 ) + sizeof( sxBodyHandle_t ) == SX_BODY_HOT_BYTES, "hot slot bytes" );
static_assert( sizeof( float ) * 5 + sizeof( idVec3 ) * 5 + sizeof( uint32 ) * 5 + sizeof( sxPose_t ) + sizeof( sxBounds_t ) + sizeof( sxSupport_t ) == SX_BODY_COLD_BYTES, "cold slot bytes" );

// Pool lifecycle. Init allocates every array once; nothing allocates afterwards.
// Callers must invoke Body_ShutdownPool before re-initializing a live pool.
sxStatus_t	Body_InitPool( sxBodyPool_t& pool, uint32 bodyCapacity, uint32 shapeCapacity, float inertiaFloor );
void		Body_ShutdownPool( sxBodyPool_t& pool );

// Raw engine trace-model mass at 'density'. Preserves the exact zero-volume
// fallback (1, 0, Id); outIsFallback distinguishes it with a density-zero probe.
sxStatus_t	Body_MassFromTraceModel( const idTraceModel& trm, float density, sxMass_t& outMass, bool* outIsFallback = NULL );
sxStatus_t	Body_MassFromBall( float radius, float density, sxMass_t& outMass );

// Two-pass binary64 compound of unit-density piece masses into the shape's
// volume / unitDensityCOM / unitDensityInertiaAtCOM. Pieces flagged in
// pieceIsFallback (may be NULL) contribute no mass.
sxStatus_t	Body_BuildShapeAggregate( const sxMass_t* pieceMass, const bool* pieceIsFallback, sxShape_t& inOutShape );

// Principal frame, unit moments and surface radius of a registered shape.
// hulls[id - 1] is hull ID id.
sxStatus_t	Body_BuildShapeCache( const sxShape_t& shape, const sxHull_t* hulls, uint32 hullCount, sxShapeCache_t& out );
sxStatus_t	Body_RegisterShape( sxBodyPool_t& pool, const sxShape_t& shape, const sxHull_t* hulls, uint32 hullCount, uint32& outShapeId );

// Slot lifecycle and handle resolution (resolve order: generation nonzero,
// index in range, exact generation, permitted state).
sxStatus_t	Body_ValidateDef( const sxBodyPool_t& pool, const sxBodyAssets_t& assets, const sxBodyDef_t& def );
sxStatus_t	Body_Reserve( sxBodyPool_t& pool, const sxBodyAssets_t& assets, const sxBodyDef_t& def, sxBodyHandle_t& outHandle );
sxStatus_t	Body_ActivateReserved( sxBodyPool_t& pool, const sxBodyAssets_t& assets, sxBodyHandle_t h, const sxBodyDef_t& def );
sxStatus_t	Body_Create( sxBodyPool_t& pool, const sxBodyAssets_t& assets, const sxBodyDef_t& def, sxBodyHandle_t& outHandle );
sxStatus_t	Body_Destroy( sxBodyPool_t& pool, sxBodyHandle_t h );
sxStatus_t	Body_Resolve( const sxBodyPool_t& pool, sxBodyHandle_t h, bool allowReserved, uint32& outIndex );

// Load into a fresh candidate pool: one call per slot index, then Finish
// rebuilds the ordered free list and checks the partition.
// For live slots, J restores C/E/I foreign fields via Body_RestoreForeignFields
// before reconstructing the broad-phase tree.
sxStatus_t	Body_RestoreSlot( sxBodyPool_t& pool, uint32 index, uint32 generation, uint32 state, const sxBodySaved_t* saved );
sxStatus_t	Body_RestoreForeignFields( sxBodyPool_t& pool, uint32 index, const sxBodyForeignSaved_t& foreign );
sxStatus_t	Body_RestoreFinish( sxBodyPool_t& pool );

// Authoritative velocity writes. outDirtyChanged reports that bits 6/7 were
// newly raised, i.e. the caller enqueues the index exactly once.
sxStatus_t	Body_SetVelocity( sxBodyPool_t& pool, sxBodyHandle_t h, const sxVelocity_t& vel, bool isRestore, bool* outDirtyChanged );
sxStatus_t	Body_ApplyImpulse( sxBodyPool_t& pool, sxBodyHandle_t h, const idVec3& worldPoint, const idVec3& impulse, bool* outDirtyChanged );
sxStatus_t	Body_SetSleeping( sxBodyPool_t& pool, sxBodyHandle_t h, bool asleep );
sxStatus_t	Body_SetTravel( sxBodyPool_t& pool, sxBodyHandle_t h, float travel );
sxStatus_t	Body_ResetTickTravel( sxBodyPool_t& pool, sxBodyHandle_t h );

// Point transforms on the committed pose.
sxStatus_t	Body_WorldPoint( const sxBodyPool_t& pool, sxBodyHandle_t h, const idVec3& localPoint, idVec3& out );
sxStatus_t	Body_LocalPoint( const sxBodyPool_t& pool, sxBodyHandle_t h, const idVec3& worldPoint, idVec3& out );
sxStatus_t	Body_VelocityAt( const sxBodyPool_t& pool, sxBodyHandle_t h, const idVec3& worldPoint, idVec3& out );

// Authored (shape) frame <-> body COM/principal frame.
bool		Body_PoseFromAuthored( const sxShapeCache_t& cache, const sxPose_t& authored, sxPose_t& outBody );
bool		Body_PoseToAuthored( const sxShapeCache_t& cache, const sxPose_t& body, sxPose_t& outAuthored );

// Candidate production and the single J-authorized commit.
// Ordering contract: J invokes Body_ResetTickTravel at tick start, runs
// Body_ApplyGyroStepBoundary BEFORE Body_CommitPose (using pre-commit axis vs postPose),
// and commits the final pose via Body_CommitPose (repeated within-tick calls keep max travel).
sxStatus_t	Body_Integrate( sxBodyPool_t& pool, sxBodyHandle_t h, float dt, sxPose_t& outCandidatePose, float& outTravel );
sxStatus_t	Body_ComposeCandidate( const sxBodyPool_t& pool, sxBodyHandle_t h, const idVec3& displacement, const idQuat& deltaRotation, sxPose_t& outCandidatePose );
sxStatus_t	Body_ApplyGyroStepBoundary( sxBodyPool_t& pool, sxBodyHandle_t h, const sxPose_t& postPose, bool* outDirtyChanged );
sxStatus_t	Body_CommitPose( sxBodyPool_t& pool, sxBodyHandle_t h, const sxPose_t& pose, float travel );

// SXR-71 boundary law on explicit state: L = Iw_pre w, w* = Iw_post^-1 L,
// energy-guarded. Isotropic moments return w bit-for-bit.
bool		Body_GyroBoundaryVelocity( const idVec3& moments, const idMat3& preAxis, const idMat3& postAxis, const idVec3& angularVelocity, idVec3& outAngularVelocity );

// SXR-60 world inverse inertia F( ( tX + tY ) + tZ ), mirrored.
void		Body_WorldInvInertia( const idMat3& axis, const idVec3& invInertiaLocal, idMat3& out );

// Outward-rounded travel bounds in u.
float		Body_ComputeSegmentTravel( float h, const idVec3& linearVelocity, const idVec3& angularVelocity, float surfaceRadius );
float		Body_ComputeEndpointTravel( const idVec3& startPosition, const idMat3& startAxis, const idVec3& endPosition, const idMat3& endAxis, float surfaceRadius );

// Copied donor helpers routed through SinkX_det (M1-A copied-helper ledger).
idVec3		SX_RotateVectorAxisAngle( const idVec3& v, const idVec3& k, float angle );
idMat3		SX_Mat3FromAxisAngle( const idVec3& k, float angle );
idMat3		SX_Mat3FromYaw( float yaw );
bool		SX_Mat3ToRotationVector( const idMat3& from, const idMat3& to, idVec3& out );
float		SX_DampingFactor( float damping, float dt );

#endif /* !__SINKX_BODY_H__ */
