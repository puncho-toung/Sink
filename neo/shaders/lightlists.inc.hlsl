// lightlists.inc.hlsl - the HLSL mirror of the light lists' two GPU structs ( track F ). Field for field
// renderer/LightLists.h: recordLight_t ( C1, 192 bytes ) and shadowRow_t ( C2, 80 bytes ), whose sizes and
// offsets that header asserts. The includer declares the buffers: the forward pass at t16 and t17 of its
// image set, the volumetrics at theirs.

#ifndef LIGHTLISTS_INC_HLSL
#define LIGHTLISTS_INC_HLSL

struct recordLight_t			// 192 bytes, the relative frame ( everything minus the view's render origin )
{
	float4	originInvRadiusSq;	// xyz = the shading origin, w = 1 / r^2 of the binning sphere
	float4	color;				// rgb = the light stage's colour x r_lightScale x cullFade, w = the lamp ( WP-J10: R, or sin of a sun's angular radius on RLF_PARALLEL; 0 = a point; a fog light's record holds its fog distance here )
	float4	spotDir;			// x = per-record PCF sample count override ( 0 = use rpShadowFilter.x ), y = 1 / sqrt( x ) when x > 0, z = 0; w = the shadow filter's step share ( WP-J10: 1 = today, 0.4 to 1 )
	int		shadowRow;			// the first of the light's shadow rows; -1 = none
	uint	channelMask;
	uint	flags;				// RLF_*
	int		uniqueId;
	float4	lightProject[4];	// the planes S, T, Q and falloff
	float4	emitter[3];			// rpUser0..2 as the interaction pass sets them ( viewEmitter_t::parms ); zero unless RLF_EMITTER //puncho - reconcile: emitter in place of the math light
	float4	ids;				// x = importance rank, y = light stage, z = the record's index in the previous view, w = fog albedo
};

struct shadowRow_t				// 80 bytes
{
	float4	worldToShadow[4];	// the relative position to the map's window space ( the legacy matrices without the model matrix )
	float4	atlasRect;			// xy = the map's corner in the atlas, z = its size ( -1: the light has no placed map; -2: it has, but not this face or cascade ), w = the fade, or the cascade's far end on the sun's rows
};

// recordLight_t::flags
static const uint RLF_SUN				= 1u << 0;
static const uint RLF_POINT				= 1u << 1;
static const uint RLF_PARALLEL			= 1u << 2;
static const uint RLF_EMITTER			= 1u << 3;	//puncho - reconcile: emitter in place of the math light
static const uint RLF_DEFAULT_TEXTURES	= 1u << 4;
static const uint RLF_CLUSTERED			= 1u << 5;
static const uint RLF_AMBIENT			= 1u << 6;
static const uint RLF_FOGLIGHT			= 1u << 7;
static const uint RLF_NOSPECULAR		= 1u << 8;
static const uint RLF_MOVED_THIS_FRAME	= 1u << 9;
static const uint RLF_FOG_NOSHADOW		= 1u << 10;	// the froxel inject takes the light also where it has no placed shadow map
static const uint RLF_FOG_OFF			= 1u << 11;	// the froxel inject leaves the light out
static const uint RLF_FOG_NOCASTER		= 1u << 12;	// a light with no caster in the view: the froxel inject takes it unshadowed, times its fade
static const uint RLF_FOG_CASTERMOVED	= 1u << 13;	// an entity among the light's casters changed this frame: the froxel fog's history is clipped where it shadows
// bit 14 is WP-J11's, bits 15 to 25 WP-J16's
static const uint RLF_CAUSTIC			= 1u << 15;	// WP-J16: analytical caustics enabled for this shadowed light record
static const uint RLF_CAUSTIC_SLOT_SHIFT = 16u;
static const uint RLF_CAUSTIC_SLOT_MASK	= 7u << 16;	// 0..7 caustic row slot relative to CAUSTIC_ROW_BASE
static const uint RLF_FOG_NOGLOW		= 1u << 26;	// WP-J21: the light's emit_glow 0: its fog gives the bloom no glow
static const uint RLF_LIGHTFROXEL		= 1u << 27;	// WP-L1: per-light media transmittance froxel atlas row
static const uint RLF_SHADOW_BODY		= 1u << 28;	// Wave 3 ( F4 ): hoisted LL_RecordShadowBody( L.shadowRow ) from R_BuildShadowRows
static const uint RLF_BOUNCE_NOSPEC		= 1u << 29;	// diffuse-only bounce VPL: zeroes direct specular while preserving PBR metallic diffuse == 0

// rpSurfLights.w, the features of a draw's run ( LLF_* of the light-list core )
static const uint LLF_SHADOWED			= 1u << 0;
static const uint LLF_EMITTER			= 1u << 1;	//puncho - reconcile: emitter in place of the math light
static const uint LLF_PROJECTED			= 1u << 2;
static const uint LLF_POINT				= 1u << 3;
static const uint LLF_CAUSTIC			= 1u << 4;	// WP-J16: surface run includes at least one caustic-casting light record
static const uint LLF_LIGHTFROXEL		= 1u << 5;

static const uint MAX_CAUSTIC_ROWS		= 8u;
static const uint CAUSTIC_ROW_BASE		= 6144u;	// MAX_RECORD_LIGHTS * 6: tail slots of t_ShadowRows

#endif // LIGHTLISTS_INC_HLSL
