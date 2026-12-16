/*
===========================================================================

SinkX Deterministic Physics Engine
Shared M1-0 + SXR-21/26 ABI record contracts.

===========================================================================
*/

#ifndef __SINKX_RECORDS_H__
#define __SINKX_RECORDS_H__

#include "SinkX_types.h"

// Enums and bitfields specified across M1-0..M1-J
enum sxSlotState_t : uint8
{
	SX_SLOT_FREE = 0U,
	SX_SLOT_RESERVED = 1U,
	SX_SLOT_LIVE = 2U,
	SX_SLOT_RETIRED = 3U
};

enum sxMotionKind_t : uint32
{
	SX_MOTION_STATIC = 0U,
	SX_MOTION_KINEMATIC = 1U,
	SX_MOTION_RIGID = 2U,
	SX_MOTION_LIGHT = 3U,
	SX_MOTION_PROJECTILE = 4U
};

enum sxMassMode_t : uint32
{
	SX_MASS_DIRECT = 0U,
	SX_MASS_DENSITY = 1U
};

enum sxStartFlagBits_t : uint32
{
	SX_START_ASLEEP = 1U << 0,
	SX_START_NO_CONTACT = 1U << 1,
	SX_START_ROLLER = 1U << 2
};

enum sxBodyFlagBits_t : uint32
{
	SX_BODY_MOTION_MASK = 0x7U,
	SX_BODY_ASLEEP = 1U << 3,
	SX_BODY_NO_CONTACT = 1U << 4,
	SX_BODY_FAST = 1U << 5,
	SX_BODY_VELOCITY_DIRTY = 1U << 6,
	SX_BODY_BOUNDS_DIRTY = 1U << 7,
	SX_BODY_ROLLER = 1U << 8
};

enum sxHullKind_t : uint32
{
	SX_HULL_SOLID = 0U,
	SX_HULL_FLAT = 1U,
	SX_HULL_BALL = 2U
};

enum sxWorldPieceKind_t : uint32
{
	SX_WORLD_PIECE_BRUSH = 0U,
	SX_WORLD_PIECE_POLYGON = 1U
};

enum sxGjkStatus_t : uint32
{
	SX_GJK_SEPARATED = 0U,
	SX_GJK_TOUCHING = 1U,
	SX_GJK_OVERLAP = 2U,
	SX_GJK_INDETERMINATE = 3U
};

enum sxManifoldFlagBits_t : uint32
{
	SX_MANIFOLD_SPECULATIVE = 1U << 0,
	SX_MANIFOLD_REF_IS_B = 1U << 1
};

enum sxContactFlagBits_t : uint32
{
	SX_CONTACT_FIRST_TOUCH = 1U << 0,
	SX_CONTACT_SPECULATIVE = 1U << 1,
	SX_CONTACT_CARRIED_LOAD = 1U << 2,
	SX_CONTACT_ANCHORED = 1U << 3,
	SX_CONTACT_SLIPPED = 1U << 4,
	SX_CONTACT_RECOVERING = 1U << 5,
	SX_CONTACT_LANDING_CONSUMED = 1U << 6
};

enum sxPairFlagBits_t : uint32
{
	SX_PAIR_DIRTY = 1U << 0,
	SX_PAIR_TOUCHING_PREV = 1U << 1,
	SX_PAIR_HAS_MEASUREMENT = 1U << 2
};

enum sxIslandFlagBits_t : uint32
{
	SX_ISLAND_ASLEEP = 1U << 0,
	SX_ISLAND_SPLIT_PENDING = 1U << 1,
	SX_ISLAND_LARGE = 1U << 2
};

enum sxRowFlagBits_t : uint32
{
	SX_ROW_PREV_LOADED = 1U << 0,
	SX_ROW_FIRST_LANDING = 1U << 1
};

enum sxSolvePath_t : uint32
{
	SX_PATH_EMPTY = 0U,
	SX_PATH_FAST = 1U,
	SX_PATH_FULL = 2U,
	SX_PATH_LARGE = 3U
};

enum sxSolveStatus_t : uint32
{
	SX_SOLVE_OK = 0U,
	SX_SOLVE_CAPPED = 1U,
	SX_SOLVE_DROPPED = 2U,
	SX_SOLVE_FACTOR_FAILURE = 3U,
	SX_SOLVE_NONFINITE = 4U,
	SX_SOLVE_CAPACITY = 5U
};

enum sxFactorKind_t : uint32
{
	SX_FACTOR_ABSENT = 0U,
	SX_FACTOR_CHOLESKY = 1U
};

enum sxSolverMode_t : uint32
{
	SX_SOLVER_AUTOMATIC = 0U,
	SX_SOLVER_FORCE_DIRECT = 1U,
	SX_SOLVER_FORCE_LARGE = 2U
};

enum sxLawFlagBits_t : uint32
{
	SX_LAW_SUPPORTED_DAMPING = 1U << 0,
	SX_LAW_REST = 1U << 1
};

enum sxRequestOp_t : uint32
{
	SX_OP_CREATE = 0U,
	SX_OP_DESTROY = 1U,
	SX_OP_TELEPORT = 2U,
	SX_OP_KINEMATIC_TARGET = 3U,
	SX_OP_SET_VELOCITY = 4U,
	SX_OP_IMPULSE = 5U,
	SX_OP_WAKE = 6U
};

enum sxEventKind_t : uint32
{
	SX_EVENT_TOUCH_END = 0U,
	SX_EVENT_TOUCH_BEGIN = 1U,
	SX_EVENT_IMPACT = 2U,
	SX_EVENT_WAKE = 3U,
	SX_EVENT_SLEEP = 4U,
	SX_EVENT_LIMIT_REACHED = 5U
};

enum sxFeatureKind_t : uint32
{
	SX_FEATURE_VERTEX_A = 0U,
	SX_FEATURE_VERTEX_B = 1U,
	SX_FEATURE_EDGE_EDGE = 2U,
	SX_FEATURE_SOLE = 3U
};

struct sxSlotMeta_t
{
	uint32	nextFree;
	uint16	generation;
	uint8	state;
	uint8	reserved;
};

struct sxArena_t
{
	byte*	base;
	uint32	capacity;
	uint32	used;
	uint32	peak;
	uint32	failed;
};

/*
================================================
sxFpScope_t
Noncopyable RAII scope guard that saves the caller's full MXCSR
and installs 0x00009fc0 for physics arithmetic, restoring verbatim
(including sticky flags) on normal exit or exception unwind.
================================================
*/
struct sxFpScope_t
{
	uint32	savedMxcsr;

			sxFpScope_t() noexcept;
			~sxFpScope_t() noexcept;

			sxFpScope_t( const sxFpScope_t& ) = delete;
	sxFpScope_t& operator=( const sxFpScope_t& ) = delete;
};

struct sxSortItem_t
{
	uint64	key;
	uint32	source;
	uint32	reserved;
};

struct sxExecution_t
{
	uint32	workers;
};

struct sxStats_t
{
	uint64	awakeBodies;
	uint64	bodiesVisited;
	uint64	boundsReinserted;
	uint64	pairsMeasured;
	uint64	gjkIterations;
	uint64	manifoldsBuilt;
	uint64	rows;
	uint64	fastHits;
	uint64	lcpSolves;
	uint64	largeSolves;
	uint64	eventsDropped;
	uint64	recoveries;
	uint64	forcedCalms;
	uint64	wakes;
	uint64	sleeps;
	uint64	fastBodies;
	uint64	toiLimits;
	uint64	frictionCaps;
	uint64	lcpCaps;
	uint64	rowsDropped;
	uint64	factorFailures;
	uint64	capacityFailures;
	uint64	staleRequests;
	uint64	reentrantCalls;
	uint64	arenaPeak;
};

struct sxSettings_t
{
	float	dt;
	idVec3	gravity;

	float	restGap;
	float	contactBand;
	float	contactDrop;
	float	recoverySpeed;
	float	fastFraction;

	float	restSpeed;
	float	restSpin;
	float	balanceDwell;
	float	brakeTau;
	float	brakeTime;
	float	calmTime;
	float	calmEnvelope;

	float	dampLinearSupported;
	float	dampAngularSupported;
	float	rollingLength;

	float	noBounceMass;
	float	lightMass;
	float	maxRestitution;
	float	restitutionSpeed;
	float	lightStopSpeed;
	float	lightSlope;
	float	lightRestitution;

	float	frictionStatic;
	float	frictionKinetic;
	float	inertiaFloor;

	float	actorPushForce;
	float	actorFullMass;
	float	actorZeroMass;
	float	carryTau;
	float	carryRefMass;
	float	blastUp;
	float	hitDeltaV;
	float	hitDeltaSpin;

	float	onePointSpinRadius;
	float	lcpDiagonal;
	float	anchorSpeedTol;
	float	coneImpulseTol;
	float	normalSpeedTol;
	float	normalImpulseTol;
	float	balanceAccelTol;

	uint32	maxEventsPerBody;
	uint32	lightMaxBounces;
	uint32	largeSubsteps;

	uint32	directRowLimit;
	uint32	rowLimitMargin;
	uint32	frictionRepeatCap;
	uint32	lcpPivotsPerRow;

	uint32	solverMode;
	uint32	lawFlags;

	uint32	bodyCap;
	uint32	pairCap;
	uint32	pointCap;
	uint32	rowsPerIslandCap;
	uint32	arenaBytes;
	uint32	denseDiagnosticCap;
	uint32	hullCap;
	uint32	shapeCap;
	uint32	requestCap;
	uint32	eventCap;
	uint32	materialCap;
	uint32	overrideCap;
	uint32	worldPieceCap;
};

struct sxBodyDef_t
{
	uint32			motion;
	uint32			shape;
	uint32			material;
	uint32			group;
	uint32			owner;
	uint32			massMode;
	uint32			startFlags;
	float			massValue;
	sxPose_t		pose;
	sxVelocity_t	velocity;
};

struct sxMass_t
{
	float	mass;
	idVec3	center;
	idMat3	inertiaAtCenter;
};

struct sxHull_t
{
	uint16	numVerts;
	uint16	numFaces;
	uint16	numEdges;
	uint16	numLoop;
	uint32	kind;
	idVec3	centroid;
	float	innerRadius;
	float	boundRadius;
	float	radius;
	float	x[SX_MAX_HULL_VERTS];
	float	y[SX_MAX_HULL_VERTS];
	float	z[SX_MAX_HULL_VERTS];
	float	plane[SX_MAX_HULL_FACES][4];
	uint16	faceFirst[SX_MAX_HULL_FACES];
	uint8	faceCount[SX_MAX_HULL_FACES];
	uint8	faceVerts[SX_MAX_HULL_LOOPS];
	uint8	edgeVerts[SX_MAX_HULL_EDGES][2];
	uint8	edgeFaces[SX_MAX_HULL_EDGES][2];
};

struct sxPiece_t
{
	uint32		hull;
	sxPose_t	pieceToShape;
};

struct sxShape_t
{
	uint32		count;
	float		volume;
	idVec3		unitDensityCOM;
	idMat3		unitDensityInertiaAtCOM;
	sxPiece_t	pieces[SX_MAX_SHAPE_PIECES];
};

struct sxMaterial_t
{
	float	muS;
	float	muK;
};

struct sxMaterialOverride_t
{
	uint16	low;
	uint16	high;
	float	muS;
	float	muK;
};

struct sxWorldPiece_t
{
	uint32			model;
	uint32			kind;
	uint32			localID;
	uint32			subID;
	uint32			hull;
	uint32			material;
	uint32			contents;
	sxBodyHandle_t	proxy;
	uint32			piece;
	sxPose_t		pieceToModel;
	sxBounds_t		modelBounds;
};

struct sxStaticLeaf_t
{
	sxBounds_t	bounds;
	uint32		worldPieceIndex;
};

struct sxSimplexCache_t
{
	uint8	count;
	uint8	a[4];
	uint8	b[4];
	uint8	reserved[3];
};

struct sxGjkResult_t
{
	double				distance;
	sxVec3d_t			normal;
	sxVec3d_t			witnessA;
	sxVec3d_t			witnessB;
	uint32				iterations;
	uint32				status;
	sxSimplexCache_t	simplex;
	uint32				reserved;
};

struct sxMtd_t
{
	idVec3	normal;
	float	depth;
	uint32	status;
};

struct sxManifoldPoint_t
{
	uint64	feature;
	idVec3	localA;
	idVec3	localB;
	float	gap;
	uint32	reserved;
};

struct sxManifold_t
{
	sxManifoldPoint_t	point[SX_MAX_MANIFOLD_POINTS];
	idVec3				normal;
	uint32				count;
	uint32				flags;
	uint32				reserved;
};

struct sxContactPoint_t
{
	uint64	feature;
	idVec3	localA;
	idVec3	localB;
	idVec3	normal;
	float	gap;
	float	lambdaN;
	idVec2	lambdaT;
	idVec3	anchorA;
	idVec3	anchorB;
	float	approachSpeed;
	float	lambdaSpin;
	uint32	age;
	uint32	flags;
	uint32	loadTicks;
};

struct sxPair_t
{
	sxBodyHandle_t	bodyA;
	sxBodyHandle_t	bodyB;
	uint16			pieceA;
	uint16			pieceB;
	uint32			flags;
	sxGjkResult_t	measurement;
	double			budget;
	float			approachSpeed;
	uint32			materialPair;
	uint32			firstPoint;
	uint32			numPoints;
	uint32			nextA;
	uint32			prevA;
	uint32			nextB;
	uint32			prevB;
	sxPose_t		sampleBInA;
	uint32			reserved;
};

struct sxLink_t
{
	sxBodyHandle_t	a;
	sxBodyHandle_t	b;
	uint32			pair;
	uint32			hasContact;
};

struct sxIslandInput_t
{
	sxView_t<const sxBodyHandle_t>	bodies;
	sxView_t<const sxLink_t>		links;
};

struct sxIsland_t
{
	sxSpan_t		bodies;
	sxSpan_t		pairs;
	uint32			flags;
	uint32			balanceTicks;
	uint32			brakeTicks;
	uint32			calmTicks;
	sxSleepHandle_t	sleepHandle;
	sxBodyHandle_t	minBody;
};

struct sxSleepSlot_t
{
	sxSlotMeta_t	meta;
	sxBodyHandle_t	minBody;
};

struct sxRow_t
{
	uint64			feature;
	sxBodyHandle_t	a;
	sxBodyHandle_t	b;
	uint32			slotA;
	uint32			slotB;
	uint32			point;
	uint32			flags;
	uint32			loadTicks;
	idVec3			n;
	idVec3			rAxN;
	idVec3			rBxN;
	float			target;
	float			lambda;
	float			lo;
	float			hi;
};

struct sxWColumn_t
{
	sxVec3d_t	linA;
	sxVec3d_t	angA;
	sxVec3d_t	linB;
	sxVec3d_t	angB;
};

struct sxSolveOutcome_t
{
	uint32	path;
	uint32	status;
	uint32	iterations;
	uint32	rowsDropped;
	uint32	flags;
	uint32	badRow;
	double	maxBoundError;
	double	maxVelocityError;
	double	maxComplementarity;
	double	maxGapError;
	double	maxDiagonalSpeed;
};

struct sxIslandSolve_t
{
	sxSpan_t			rows;
	sxSpan_t			W;
	sxSpan_t			A;
	sxSpan_t			factor;
	sxSpan_t			activeIDs;
	sxSpan_t			b;
	sxSpan_t			diagonalAdded;
	uint32				n;
	uint32				stride;
	uint32				nActive;
	uint32				factorKind;
	sxSolveOutcome_t	outcome;
};

struct sxLargeBody_t
{
	sxBodyHandle_t	body;
	sxVelocity_t	final;
	idVec3			displacement;
	idQuat			deltaRotation;
};

struct sxLargeResult_t
{
	sxSpan_t			bodies;
	sxSpan_t			rowLoads;
	sxSolveOutcome_t	outcome;
};

struct sxSupport_t
{
	sxBodyHandle_t	body;
	float			normalLoad;
	float			share;
	idVec3			supportNormal;
	float			effectiveMuS;
};

struct sxIslandSummary_t
{
	sxSpan_t	supports;
	float		maxSpeed;
	float		maxSpin;
	float		residualAcceleration;
	float		maxAnchorSpeedError;
	float		maxConeExcess;
	uint32		allHeld;
	uint32		valid;
};

struct sxRequest_t
{
	uint64			sequence;
	uint32			op;
	sxBodyHandle_t	body;
	byte			payload[84];
	uint32			reserved;
};

struct sxTouch_t
{
	uint64			representativeFeature;
	sxBodyHandle_t	a;
	sxBodyHandle_t	b;
	idVec3			worldPoint;
	idVec3			normal;
};

struct sxEvent_t
{
	uint64			tick;
	uint64			feature;
	uint32			kind;
	sxBodyHandle_t	a;
	sxBodyHandle_t	b;
	uint32			ordinal;
	uint32			code;
	idVec3			point;
	idVec3			normal;
	float			approachSpeed;
	float			impulse;
	uint32			reserved;
};

struct sxContactInfo_t
{
	uint64			feature;
	sxBodyHandle_t	a;
	sxBodyHandle_t	b;
	idVec3			worldA;
	idVec3			worldB;
	idVec3			normal;
	float			gap;
	float			lambdaN;
	uint32			flags;
};

struct sxControllerSlot_t
{
	uint32	priority;
	uint32	provider;
};

struct sxWriter_t
{
	byte*	base;
	uint64	capacity;
	uint64	cursor;
	uint32	status;
	uint32	reserved;
};

struct sxReader_t
{
	const byte*	base;
	uint64		length;
	uint64		cursor;
	uint32		status;
	uint32		reserved;
};

struct sxSaveHeader_t
{
	byte	magic[4];
	uint32	version;
	uint64	payloadBytes;
};

// SXR-21(a): borrowed per-tick hold view for prescribed static/held bodies (24 B)
struct sxStepHoldView_t
{
	const sxBodyHandle_t*	previous;
	const sxBodyHandle_t*	current;
	uint32					capacity;
	uint32					reserved;
};

// SXR-21(b): post-step observational boundary status record (32 B)
struct sxBoundaryReport_t
{
	uint64			committedTick;
	uint32			status;
	uint32			selectedReasonBits;
	uint32			phase;
	sxBodyHandle_t	a;
	sxBodyHandle_t	b;
	uint32			detail;
};

// ABI size and layout guarantees (x86_64 LP64)
static_assert( sizeof( sxSlotMeta_t ) == 8, "sxSlotMeta_t ABI size" );
static_assert( sizeof( sxArena_t ) == 24, "sxArena_t ABI size" );
static_assert( sizeof( sxFpScope_t ) == 4, "sxFpScope_t ABI size" );
static_assert( sizeof( sxSortItem_t ) == 16, "sxSortItem_t ABI size" );
static_assert( sizeof( sxExecution_t ) == 4, "sxExecution_t ABI size" );
static_assert( sizeof( sxStats_t ) == 200, "sxStats_t ABI size" );
static_assert( sizeof( sxSettings_t ) == 264, "sxSettings_t ABI size" );
static_assert( sizeof( sxBodyDef_t ) == 84, "sxBodyDef_t ABI size" );
static_assert( sizeof( sxMass_t ) == 52, "sxMass_t ABI size" );
static_assert( sizeof( sxHull_t ) == 4276, "sxHull_t ABI size" );
static_assert( sizeof( sxPiece_t ) == 32, "sxPiece_t ABI size" );
static_assert( sizeof( sxShape_t ) == 2104, "sxShape_t ABI size" );
static_assert( sizeof( sxMaterial_t ) == 8, "sxMaterial_t ABI size" );
static_assert( sizeof( sxMaterialOverride_t ) == 12, "sxMaterialOverride_t ABI size" );
static_assert( sizeof( sxWorldPiece_t ) == 88, "sxWorldPiece_t ABI size" );
static_assert( sizeof( sxStaticLeaf_t ) == 28, "sxStaticLeaf_t ABI size" );
static_assert( sizeof( sxSimplexCache_t ) == 12, "sxSimplexCache_t ABI size" );
static_assert( sizeof( sxGjkResult_t ) == 104, "sxGjkResult_t ABI size" );
static_assert( sizeof( sxMtd_t ) == 20, "sxMtd_t ABI size" );
static_assert( sizeof( sxManifoldPoint_t ) == 40, "sxManifoldPoint_t ABI size" );
static_assert( sizeof( sxManifold_t ) == 184, "sxManifold_t ABI size" );
static_assert( sizeof( sxContactPoint_t ) == 104, "sxContactPoint_t ABI size" );
static_assert( sizeof( sxPair_t ) == 192, "sxPair_t ABI size" );
static_assert( sizeof( sxLink_t ) == 16, "sxLink_t ABI size" );
static_assert( sizeof( sxIslandInput_t ) == 32, "sxIslandInput_t ABI size" );
static_assert( sizeof( sxIsland_t ) == 40, "sxIsland_t ABI size" );
static_assert( sizeof( sxSleepSlot_t ) == 12, "sxSleepSlot_t ABI size" );
static_assert( sizeof( sxRow_t ) == 88, "sxRow_t ABI size" );
static_assert( sizeof( sxWColumn_t ) == 96, "sxWColumn_t ABI size" );
static_assert( sizeof( sxSolveOutcome_t ) == 64, "sxSolveOutcome_t ABI size" );
static_assert( sizeof( sxIslandSolve_t ) == 136, "sxIslandSolve_t ABI size" );
static_assert( sizeof( sxLargeBody_t ) == 56, "sxLargeBody_t ABI size" );
static_assert( sizeof( sxLargeResult_t ) == 80, "sxLargeResult_t ABI size" );
static_assert( sizeof( sxSupport_t ) == 28, "sxSupport_t ABI size" );
static_assert( sizeof( sxIslandSummary_t ) == 36, "sxIslandSummary_t ABI size" );
static_assert( sizeof( sxRequest_t ) == 104, "sxRequest_t ABI size" );
static_assert( sizeof( sxTouch_t ) == 40, "sxTouch_t ABI size" );
static_assert( sizeof( sxEvent_t ) == 72, "sxEvent_t ABI size" );
static_assert( sizeof( sxContactInfo_t ) == 64, "sxContactInfo_t ABI size" );
static_assert( sizeof( sxControllerSlot_t ) == 8, "sxControllerSlot_t ABI size" );
static_assert( sizeof( sxWriter_t ) == 32, "sxWriter_t ABI size" );
static_assert( sizeof( sxReader_t ) == 32, "sxReader_t ABI size" );
static_assert( sizeof( sxSaveHeader_t ) == 16, "sxSaveHeader_t ABI size" );
static_assert( sizeof( sxStepHoldView_t ) == 24, "sxStepHoldView_t ABI size" );
static_assert( sizeof( sxBoundaryReport_t ) == 32, "sxBoundaryReport_t ABI size" );

static_assert( std::is_standard_layout<sxBodyDef_t>::value, "sxBodyDef_t standard layout" );
static_assert( std::is_standard_layout<sxPair_t>::value, "sxPair_t standard layout" );
static_assert( std::is_standard_layout<sxRow_t>::value, "sxRow_t standard layout" );
static_assert( std::is_standard_layout<sxSettings_t>::value, "sxSettings_t standard layout" );
static_assert( std::is_standard_layout<sxSaveHeader_t>::value, "sxSaveHeader_t standard layout" );

#endif /* !__SINKX_RECORDS_H__ */
