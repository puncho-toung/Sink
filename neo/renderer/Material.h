/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2025 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel
Copyright (C) 2022 Stephen Pridham

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __MATERIAL_H__
#define __MATERIAL_H__

/*
===============================================================================

	Material

===============================================================================
*/

class idImage;
class idCinematic;
class idUserInterface;

#include "FxVolume.h"

// moved from image.h for default parm
typedef enum
{
	TF_LINEAR,
	TF_NEAREST,
	TF_NEAREST_MIPMAP,		// RB: no linear interpolation but explicit mip-map levels for hierarchical depth buffer
	TF_DEFAULT				// use the user-specified r_textureFilter
} textureFilter_t;

typedef enum
{
	TR_REPEAT,
	TR_CLAMP,
	TR_CLAMP_TO_ZERO,		// guarantee 0,0,0,255 edge for projected textures
	TR_CLAMP_TO_ZERO_ALPHA	// guarantee 0 alpha edge for projected textures
} textureRepeat_t;

typedef struct
{
	int		stayTime;		// msec for no change
	int		fadeTime;		// msec to fade vertex colors over
	float	start[4];		// vertex color at spawn (possibly out of 0.0 - 1.0 range, will clamp after calc)
	float	end[4];			// vertex color at fade-out (possibly out of 0.0 - 1.0 range, will clamp after calc)
} decalInfo_t;

typedef enum
{
	DFRM_NONE,
	DFRM_SPRITE,
	DFRM_TUBE,
	DFRM_FLARE,
	DFRM_EXPAND,
	DFRM_MOVE,
	DFRM_EYEBALL,
	DFRM_PARTICLE,
	DFRM_PARTICLE2,
	DFRM_TURB
} deform_t;

typedef enum
{
	DI_STATIC,
	DI_SCRATCH,		// video, screen wipe, etc
	DI_CUBE_RENDER,
	DI_MIRROR_RENDER,
	DI_XRAY_RENDER,
	DI_REMOTE_RENDER,
	DI_GUI_RENDER,
	DI_RENDER_TARGET,
} dynamicidImage_t;

// note: keep opNames[] in sync with changes
typedef enum
{
	OP_TYPE_ADD,
	OP_TYPE_SUBTRACT,
	OP_TYPE_MULTIPLY,
	OP_TYPE_DIVIDE,
	OP_TYPE_MOD,
	OP_TYPE_TABLE,
	OP_TYPE_GT,
	OP_TYPE_GE,
	OP_TYPE_LT,
	OP_TYPE_LE,
	OP_TYPE_EQ,
	OP_TYPE_NE,
	OP_TYPE_AND,
	OP_TYPE_OR,
	OP_TYPE_SOUND
} expOpType_t;

typedef enum
{
	EXP_REG_TIME,

	EXP_REG_PARM0,
	EXP_REG_PARM1,
	EXP_REG_PARM2,
	EXP_REG_PARM3,
	EXP_REG_PARM4,
	EXP_REG_PARM5,
	EXP_REG_PARM6,
	EXP_REG_PARM7,
	EXP_REG_PARM8,
	EXP_REG_PARM9,
	EXP_REG_PARM10,
	EXP_REG_PARM11,

	EXP_REG_GLOBAL0,
	EXP_REG_GLOBAL1,
	EXP_REG_GLOBAL2,
	EXP_REG_GLOBAL3,
	EXP_REG_GLOBAL4,
	EXP_REG_GLOBAL5,
	EXP_REG_GLOBAL6,
	EXP_REG_GLOBAL7,

	EXP_REG_NUM_PREDEFINED
} expRegister_t;

typedef struct
{
	expOpType_t		opType;
	int				a, b, c;
} expOp_t;

typedef struct
{
	int				registers[4];
} colorStage_t;

typedef enum
{
	TG_EXPLICIT,
	TG_DIFFUSE_CUBE,
	TG_REFLECT_CUBE,
	TG_REFLECT_CUBE2,	// RB: used for new blood effects, interpolates 3 env_probes + SSR
	TG_SKYBOX_CUBE,
	TG_WOBBLESKY_CUBE,
	TG_SCREEN,			// screen aligned, for mirrorRenders and screen space temporaries
	TG_SCREEN2,
	TG_GLASSWARP,
} texgen_t;

typedef struct
{
	idCinematic* 		cinematic;
	idImage* 			image;
	texgen_t			texgen;
	bool				hasMatrix;
	int					matrix[2][3];	// we only allow a subset of the full projection matrix

	// dynamic image variables
	dynamicidImage_t	dynamic;
	int					width, height;
	int					dynamicFrameCount;
} textureStage_t;

// the order BUMP / DIFFUSE / SPECULAR is necessary for interactions to draw correctly on low end cards
typedef enum
{
	SL_AMBIENT,						// execute after lighting
	SL_BUMP,
	SL_DIFFUSE,
	SL_SPECULAR,
	SL_COVERAGE,
} stageLighting_t;

// cross-blended terrain textures need to modulate the color by
// the vertex color to smoothly blend between two textures
typedef enum
{
	SVC_IGNORE,
	SVC_MODULATE,
	SVC_INVERSE_MODULATE
} stageVertexColor_t;

// SP Begin
typedef enum
{
	STENCIL_COMP_GREATER,
	STENCIL_COMP_GEQUAL,
	STENCIL_COMP_LESS,
	STENCIL_COMP_LEQUAL,
	STENCIL_COMP_EQUAL,
	STENCIL_COMP_NOTEQUAL,
	STENCIL_COMP_ALWAYS,
	STENCIL_COMP_NEVER
} stencilComp_t;

typedef enum
{
	STENCIL_OP_KEEP,
	STENCIL_OP_ZERO,
	STENCIL_OP_REPLACE,
	STENCIL_OP_INCRSAT,
	STENCIL_OP_DECRSAT,
	STENCIL_OP_INVERT,
	STENCIL_OP_INCRWRAP,
	STENCIL_OP_DECRWRAP
} stencilOperation_t;

struct stencilStage_t
{
	// The value to be compared against (if Comp is anything else than always) and/or the value to be written to the buffer
	// (if either Pass, Fail or ZFail is set to replace).
	byte ref = 0;

	// An 8 bit mask as an 0–255 integer, used when comparing the reference value with the contents of the buffer
	// (referenceValue & readMask) comparisonFunction (stencilBufferValue & readMask).
	byte readMask = 255;

	// An 8 bit mask as an 0–255 integer, used when writing to the buffer.Note that, like other write masks,
	// it specifies which bits of stencil buffer will be affected by write
	// (i.e.WriteMask 0 means that no bits are affected and not that 0 will be written).
	byte writeMask = 255;

	// Function used to compare the reference value to the current contents of the buffer.
	stencilComp_t comp = STENCIL_COMP_ALWAYS;

	// What to do with the contents of the buffer if the stencil test(and the depth test) passes.
	stencilOperation_t pass = STENCIL_OP_KEEP;

	// What to do with the contents of the buffer if the stencil test fails.
	stencilOperation_t fail = STENCIL_OP_KEEP;

	// What to do with the contents of the buffer if the stencil test passes, but the depth test fails.
	stencilOperation_t zFail = STENCIL_OP_KEEP;
};
// SP End


static const int	MAX_FRAGMENT_IMAGES = 8;
static const int	MAX_VERTEX_PARMS = 4;

typedef struct
{
	int					vertexProgram;
	int					numVertexParms;
	int					vertexParms[MAX_VERTEX_PARMS][4];	// evaluated register indexes

	int					fragmentProgram;
	int					glslProgram;
	int					glslProgramSkinned;
	int					numFragmentProgramImages;
	idImage* 			fragmentProgramImages[MAX_FRAGMENT_IMAGES];
} newShaderStage_t;

typedef struct
{
	int					conditionRegister;	// if registers[conditionRegister] == 0, skip stage
	stageLighting_t		lighting;			// determines which passes interact with lights
	uint64				drawStateBits;
	colorStage_t		color;
	bool				hasAlphaTest;
	int					alphaTestRegister;
	textureStage_t		texture;
	stageVertexColor_t	vertexColor;
	bool				ignoreAlphaTest;	// this stage should act as translucent, even
	// if the surface is alpha tested
	float				privatePolygonOffset;	// a per-stage polygon offset

	stencilStage_t*     stencilStage;
	newShaderStage_t*	newStage;			// vertex / fragment program based stage

	// ---- WP-J21: the bloom's gate ----
	byte				glowKey;			// the stage's own word: GLOW_KEY_NONE, GLOW_KEY_GLOW ( "glow" ) or GLOW_KEY_NOGLOW ( "noGlow" )
	byte				glowMark;			// set at the end of the parse: GLOW_MARK_NONE, or why the stage passes the gate ( glowMark_t )
	// ---- END WP-J21 ----
	// ---- WP-E1 ( Wave 2C ): baked emissive stage flag ( sits in bool/byte tail padding, 0 B growth ) ----
	byte				isEmissive;			// non-zero on additive ambient stages of materials with `emissive`
	// ---- END WP-E1 ----
	// ---- WP-EMISSIVE: true when color.registers[0..2] depend on EXP_REG_PARM0..2 ( fits tail padding, 0 B growth ) ----
	bool				colorUsesEntityParms;
	// ---- END WP-EMISSIVE ----
} shaderStage_t;

// ---- WP-E1 ( Wave 2C ): emissive mask sampling modes ( texture_color.ps.hlsl & raybake.inc.hlsl ) ----
enum emissiveMaskMode_t : byte
{
	EMISSIVE_MASK_NONE	= 0,
	EMISSIVE_MASK_GLOSS	= 1,
	EMISSIVE_MASK_ROUGH	= 2,
	EMISSIVE_MASK_SPEC	= 3,
	EMISSIVE_MASK_AUTO	= 255
};
// ---- END WP-E1 ----

// ---- WP-J21: the bloom's gate ( the owner, 2026-11-27: "lock bloom behind a material key/emissive materials and fog so it
// doesn't automatically make the game glowing and blurry" ). A stage whose mark is not GLOW_MARK_NONE writes the glow mask in
// its own draw, and only what the mask vouches for reaches the bloom. idMaterial::Parse decides the mark by the conservative
// rule of WP-J21 ( where the rule is in doubt a stage does not pass; the word "glow" lets it in, "noGlow" keeps it out ); an
// in-world gui surface passes at draw time ( the stage loop knows the surface is a gui's ) ----
enum glowKey_t
{
	GLOW_KEY_NONE,
	GLOW_KEY_GLOW,
	GLOW_KEY_NOGLOW
};

enum glowMark_t
{
	GLOW_MARK_NONE,			// does not pass: lit light, or in doubt, or never ( a reflection, a picture already drawn, a masked colour )
	GLOW_MARK_KEY,			// the word "glow" on the stage or the material
	GLOW_MARK_SELFLIT,		// an additive ambient stage of a material with a lighting stage: self-illumination
	GLOW_MARK_UNLIT_ADD,	// an additive stage of an unlit material not named for smoke, dust or the like: fire, flares, flashes
	GLOW_MARK_VIDEO			// a video stage: a screen emits
};

// true where a stage never passes the gate, key or not ( a program of its own, a masked colour channel, a reflection or
// the screen as texgen, a blend reading the destination's alpha, the picture already drawn, the depth, a dynamic
// render ), with drawStateBits the state it draws with: the parse's mark and the in-world gui path both ask it
bool R_GlowStageNever( const shaderStage_t* stage, uint64 drawStateBits );
// ---- END WP-J21 ----

typedef enum
{
	MC_BAD,
	MC_OPAQUE,			// completely fills the triangle, will have black drawn on fillDepthBuffer
	MC_PERFORATED,		// may have alpha tested holes
	MC_TRANSLUCENT		// blended with background
} materialCoverage_t;

typedef enum
{
	SS_SUBVIEW = -3,	// mirrors, viewscreens, etc
	SS_GUI = -2,		// guis
	SS_BAD = -1,
	SS_OPAQUE,			// opaque

	SS_PORTAL_SKY,

	SS_DECAL,			// scorch marks, etc.

	SS_FAR,
	SS_MEDIUM,			// normal translucent
	SS_CLOSE,

	SS_ALMOST_NEAREST,	// gun smoke puffs

	SS_NEAREST,			// screen blood blobs

	SS_POST_PROCESS = 100	// after a screen copy to texture
} materialSort_t;

enum SubViewType : uint16_t
{
	SUBVIEW_NONE,
	SUBVIEW_MIRROR,
	SUBVIEW_DIRECT_PORTAL
};

typedef enum
{
	CT_FRONT_SIDED,
	CT_BACK_SIDED,
	CT_TWO_SIDED
} cullType_t;

// these don't effect per-material storage, so they can be very large
const int MAX_SHADER_STAGES			= 256;

const int MAX_TEXGEN_REGISTERS		= 4;

const int MAX_ENTITY_SHADER_PARMS	= 12;
const int MAX_GLOBAL_SHADER_PARMS	= 12;	// ? this looks like it should only be 8

// material flags
typedef enum
{
	MF_DEFAULTED				= BIT( 0 ),
	MF_POLYGONOFFSET			= BIT( 1 ),
	MF_NOSHADOWS				= BIT( 2 ),
	MF_FORCESHADOWS				= BIT( 3 ),
	MF_NOSELFSHADOW				= BIT( 4 ),
	MF_NOPORTALFOG				= BIT( 5 ),	 // this fog volume won't ever consider a portal fogged out
	MF_EDITOR_VISIBLE			= BIT( 6 ),	 // in use (visible) per editor
	// motorsep 11-23-2014; material LOD keys that define what LOD iteration the surface falls into
	MF_LOD1_SHIFT				= 7,
	MF_LOD1						= BIT( 7 ),	 // motorsep 11-24-2014; material flag for LOD1 iteration
	MF_LOD2						= BIT( 8 ),	 // motorsep 11-24-2014; material flag for LOD2 iteration
	MF_LOD3						= BIT( 9 ),	 // motorsep 11-24-2014; material flag for LOD3 iteration
	MF_LOD4						= BIT( 10 ), // motorsep 11-24-2014; material flag for LOD4 iteration
	MF_LOD_PERSISTENT			= BIT( 11 ), // motorsep 11-24-2014; material flag for persistent LOD iteration
	MF_ORIGIN					= BIT( 12 ), // Admer: for origin brushes
	MF_UNLIT					= BIT( 13 ), // RB: receive no lighting
	MF_FORWARD					= BIT( 14 ), // X0: surfaces of this material are lit through the forward light lists ( track F )
	// ---- TRACK K ( WP-K4 ) ----
	MF_SSR						= BIT( 15 ), // the keyword "ssr": the material opts in to screen-space reflections ( an opaque or perforated one )
	// ---- TRACK K end ----
	// ---- GTAO ( 2026-12-03 ): the keywords "aoNoReceive" and "aoNoCast" ( idRenderBackend::DrawGtaoMask ) ----
	MF_AO_NORECEIVE				= BIT( 16 ), // surfaces of this material take no ambient occlusion from GTAO
	MF_AO_NOCAST				= BIT( 17 ), // surfaces of this material cast no ambient occlusion in GTAO
	// ---- GTAO end ----
	// ---- WP-PPR0 ( Wave 3C ): the keyword "ppr" opts in to 1x planar pixel-projected reflections ( opaque & translucent ) ----
	MF_PPR						= BIT( 18 ), // planar pixel-projected reflections ( mutually exclusive with MF_SSR / MF_RETROREFLECTIVE )
	// ---- END WP-PPR0 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): opt-in shadow-atlas SSS, 4-class thin transmission & slot sss ----
	MF_SSS						= BIT( 19 ),
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-DL0 ( Wave 3D ): "dualHeightBlend" / "*2" one-pass Forward+ dual-layer PBR Form (c) ----
	MF_DUAL_LAYER				= BIT( 20 ),
	// ---- END WP-DL0 ----
	// ---- WP-DEC1 ( Wave 3A / H5 ): "decalNormals [roughness]" stamps _currentNormals before GTAO/SSR ----
	MF_DECAL_NORMALS			= BIT( 21 ),
	// ---- END WP-DEC1 ----
	// ---- WP-J15 & WP-J25 ( Phase 4 Wave 4C ): refractive / frosted glass, liquids & hero mirror subview ----
	MF_REFRACT					= BIT( 22 ),
	// ---- END WP-J15 & WP-J25 ----
	// ---- WP-J16 & WP-SLOT ( Phase 4 Wave 4A ): analytical water caustics & _rmaod alpha slot modes ----
	MF_CAUSTICS					= BIT( 23 ),
	MF_SLOT						= BIT( 24 ),
	// ---- END WP-J16 & WP-SLOT ----
	MF_GLASS_PBR				= BIT( 25 ), // Unified Source-caliber + 3D volumetric PBR glass
	// ---- WP-RETRO ( Wave 1A ): the keyword "retroreflective" ( Portsmouth et al., JCGT 2026 ): the material's
	// specular takes the minimal retroreflective microfacet lobe when r_retroreflective is on ----
	MF_RETROREFLECTIVE			= BIT( 26 ),
	// ---- END WP-RETRO ----
	// ---- WP-RR9: GPU procedural wind sway ("windSway" / "windTarp"); BIT(31) forbidden ----
	MF_WIND_SWAY				= BIT( 27 ),
	// ---- END WP-RR9 ----
	// ---- WP-RR10: Dual-Phase FLOWMAP + Floating/Submerged Sludge & Retroreflective Eye Glow ----
	MF_FLOWMAP					= BIT( 28 ),
	MF_SLUDGE					= BIT( 29 ),
	MF_RETRO_EYE_GLOW			= BIT( 30 ),
	// ---- END WP-RR10 ----
} materialFlags_t;

// ---- WP-SFX1 (SFX-D6): Material-level 2D GPU sprite sheet specification (0 new MF_* bits) ----
enum spriteSheetPlayMode_t : uint8
{
	SPRITE_PLAY_LOOP		= 0,
	SPRITE_PLAY_ONCE		= 1,
	SPRITE_PLAY_PINGPONG	= 2,
	SPRITE_PLAY_SCRUB		= 3
};

struct spriteSheetSpec_t
{
	uint16	cols;			// 1..64
	uint16	rows;			// 1..64
	uint16	frameCount;		// 1..(cols * rows)
	uint8	playMode;		// 0 = loop, 1 = clamp/once, 2 = pingpong, 3 = scrubParm
	uint8	crossFade;		// 0 = crisp frame step, 1 = GPU dual-tap cross-fade
	float	fps;			// frames/sec (0 = life-fraction or scrubParm)
	float	phase;			// initial frame offset
	uint8	scrubParm;		// shaderParm index when playMode == 3 (0..7)
};
// ---- END WP-SFX1 ----

// WP-SLOT ( Wave 4A ): mutually exclusive per-material usage of the 8-bit _rmaod alpha slot
enum materialSlotMode_t : byte
{
	SLOT_NONE		= 0,
	SLOT_OFFSET		= 1,
	SLOT_POM		= 2,
	SLOT_CURVATURE	= 3,
	SLOT_CAUSTICS	= 4,
	SLOT_SSS		= 5	// parsed & stored in Wave 4A, activated in Wave 4B (WP-SSS0)
};

// ---- WP-BC7-SLOTS ( Stage 2 ): blanket `metallic`, `diffuseSlot` & `specSlot` ----
/*
 * 3-Slot PBR Channel Architecture (Preset A BC7):
 *   t_BaseColor.a (BC7_UNORM_SRGB linear alpha) -> diffuseSlot:
 *     Albedo-aligned post-POM masks (tint, wear, retroreflective mask).
 *     Opaque materials with diffuseSlot=none encode as RGB-only BC7 for max color precision.
 *     NOTE: alphaTest cutouts still use TD_COVERAGE so they never collide with diffuseSlot.
 *
 *   t_Specular.a  (BC7_UNORM alpha) -> slot (WP-SLOT):
 *     Pre-UV relief & geometric masks (offset, pom, curvature, caustics, sss).
 *     Evaluated first because offset/pom warps UVs for all other textures.
 *
 *   t_Specular.g  (BC7_UNORM green, shares RGB block with R=roughness & B=AO) -> specSlot:
 *     Smooth/spatially-correlated surface-response scalars (metallic [default], sheen, sss, clearcoat).
 *     Avoid noisy/uncorrelated masks here to prevent cross-channel bleed into glossy roughness.
 *
 * Metallic Precedence:
 *   1) If `metallic <0..1>` is set -> shader uses that blanket scalar (lets spec.g hold sheen/sss/clearcoat).
 *   2) Else if specSlot == metallic (default) -> shader reads t_Specular.g (legacy & glTF compatible).
 *   3) Else (specSlot != metallic and no scalar keyword) -> shader defaults metallic to 0.0 (dielectric).
 */
// diffuseSlot: what t_BaseColor.a means ( rpShading.z bits 10..11 )
enum diffuseSlotMode_t : byte
{
	DIFFUSE_SLOT_NONE	= 0,	// .a ignored
	DIFFUSE_SLOT_TINT	= 1,	// rpDiffuseSlotParms = ( linear tint rgb, strength )
	DIFFUSE_SLOT_WEAR	= 2,	// rpDiffuseSlotParms = ( linear wear rgb, float( ( strQ << 12 ) | shiftQ ) )
	DIFFUSE_SLOT_RETRO	= 3		// .a scales the WP-RETRO lobe's retroWeight; needs `retroreflective`
};

// specSlot: what t_Specular.g means ( rpShading.z bits 12..13 )
enum specGSlotMode_t : byte
{
	SPEC_G_SLOT_METALLIC	= 0,	// classic metalness mask ( default, _rmao / _rmaod / glTF )
	SPEC_G_SLOT_SHEEN		= 1,	// Charlie sheen mask; rpSpecGParms = ( (rQ<<12)|gQ, (bQ<<12)|roughQ, strength, metal )
	SPEC_G_SLOT_SSS			= 2,	// front SSS wrap mask; rpSpecGParms = ( strength, bleed, 0, metal )
	SPEC_G_SLOT_CLEARCOAT	= 3		// clearcoat mask; rpSpecGParms = ( strength, coat roughness, 0, metal )
};
// ---- END WP-BC7-SLOTS ----

// WP-J14 ( Wave 4B ): four backlit thin-surface transmission classes
enum materialTransClass_t : byte
{
	TRANS_NONE	= 0,
	TRANS_SKIN	= 1,
	TRANS_LEAF	= 2,
	TRANS_THIN	= 3,
	TRANS_GLASS	= 4
};

// Unified Source-caliber + 3D volumetric architectural glass regimes & collapsed stage metadata
enum glassNormalRegime_t : byte
{
	GLASS_NORM_NONE			= 0, // *_nvp flat pane without a refraction normal map
	GLASS_NORM_VP1_ARCH		= 1, // legacy textures/sfx/vp1 on glass -> analytic float-glass bow + smudge micro-relief
	GLASS_NORM_CRACK_SHARD	= 2, // breakyglass1..3 -> crack/facet normal refraction + fracture glints
	GLASS_NORM_CUSTOM_WARP	= 3  // glasswarp / custom glass normal map
};

enum glassMaskEncoding_t : byte
{
	GLASS_MASK_NONE			= 0,
	GLASS_MASK_MAKEALPHA	= 1, // Image_program makeAlpha(): RGB=1, smudge luminance in .a (glass1/glass2)
	GLASS_MASK_CRACK_ALPHA	= 2, // makeAlpha() of a crack normal map (breakyglass1..3): edge-derived roughness/scatter
	GLASS_MASK_RMAO			= 3  // PBR _rmao texture: .r = roughness
};

enum glassDirtMode_t : byte
{
	GLASS_DIRT_NONE			= 0,
	GLASS_DIRT_FILTER		= 1, // blend filter grime stage (outdoor_glass1fx)
	GLASS_DIRT_DIFFUSE		= 2  // folded SL_DIFFUSE tint/pattern stage (glass3 chiglass1blue_d, gridglass*)
};

struct glassPbrParms_t
{
	idImage*			normalImage;
	idImage*			maskImage;
	idImage*			dirtImage;
	idImage*			vertexMaskImage;
	idImage*			customCubeImage;
	uint32				collapsedStageMask;	// bitmask (stage < 32) absorbed into unified glass draw
	int8				primaryStage;		// refractStageIndex (Pattern A) or reflectStage (Pattern B *_nvp)
	int8				normalStageIndex;
	int8				maskStageIndex;
	int8				dirtStageIndex;
	int8				tintStageIndex;		// stage carrying Parm0..2 / vertexColor
	float				slabThickness;
	float				refractThickness;
	float				ior;
	float				dispersion;
	float				normalScale;
	float				baseRoughness;
	glassNormalRegime_t	normalRegime;
	glassMaskEncoding_t	maskEncoding;
	glassDirtMode_t		dirtMode;
	bool				hasRefractStage;	// true = heatHaze/refract glass, false = *_nvp non-refract
	bool				useVertexColor;		// true when shards/reflect stage uses vertexColor
	bool				useCustomCube;		// true for custom non-generic cubemap (e.g. env/mc_scanner2)
};

// WP-SSS0/1 ( Wave 4B ): Kulla-Conty CPU-precomputed subsurface profile matching GPU t_SssProfiles ( 64 bytes )
struct sssProfile_t
{
	idVec4	sigmaTr_g;		// xyz = effective extinction sigma_tr, w = Henyey-Greenstein phase g
	idVec4	alpha_sigmaT;	// xyz = single-scattering albedo alpha, w = sigma_t = 1 / mfp
	idVec4	slabA_dMin;		// xyz = d'Eon slab albedo A(alpha), w = min chord clamp dMin (0.08)
	idVec4	color_mode;		// xyz = artist diffuse scatter color (Cr, Cg, Cb), w = 1.0 when subsurface active else 0.0
};
static_assert( sizeof( sssProfile_t ) == 64, "sssProfile_t must be 64 bytes" );

// ---- GX6: GPU procedural fractal material declaration ( 24 bytes, nullable pointer on idMaterial ) ----
enum fractalMode_t : byte
{
	FRACTAL_MODE_JULIA		= 0,
	FRACTAL_MODE_MANDELBROT	= 1
};

enum fractalPalette_t : byte
{
	FRACTAL_PALETTE_EMBER	= 0,
	FRACTAL_PALETTE_MONO	= 1
};

struct fractalDecl_t
{
	int16	a[2];			// Julia start endpoint C_A in Q12 ([-4096, 4096])
	int16	b[2];			// Julia end endpoint C_B in Q12 ([-4096, 4096])
	int16	center[2];		// Complex plane center in Q12 ([-8192, 8192])
	uint16	halfSpan;		// Complex plane half-span in Q12 ([16, 8192])
	uint16	periodMs;		// Ping-pong period in ms: 0 or 200..60000 (step 200)
	uint16	stageIndex;		// Resolved unique ordinary ambient stage index
	byte	mode;			// fractalMode_t
	byte	palette;		// fractalPalette_t
	byte	iterations;		// Iteration limit [1, 32]
	byte	zero;			// 0 when valid; non-zero sentinel during parse failure cleanup
	uint16	zeroTail;
};
static_assert( sizeof( fractalDecl_t ) == 24, "fractalDecl_t must be 24 bytes" );
// ---- END GX6 ----

// contents flags, NOTE: make sure to keep the defines in doom_defs.script up to date with these!
typedef enum
{
	CONTENTS_SOLID				= BIT( 0 ),	// an eye is never valid in a solid
	CONTENTS_OPAQUE				= BIT( 1 ),	// blocks visibility (for ai)
	CONTENTS_WATER				= BIT( 2 ),	// used for water
	CONTENTS_PLAYERCLIP			= BIT( 3 ),	// solid to players
	CONTENTS_MONSTERCLIP		= BIT( 4 ),	// solid to monsters
	CONTENTS_MOVEABLECLIP		= BIT( 5 ),	// solid to moveable entities
	CONTENTS_IKCLIP				= BIT( 6 ),	// solid to IK
	CONTENTS_BLOOD				= BIT( 7 ),	// used to detect blood decals
	CONTENTS_BODY				= BIT( 8 ),	// used for actors
	CONTENTS_PROJECTILE			= BIT( 9 ),	// used for projectiles
	CONTENTS_CORPSE				= BIT( 10 ),	// used for dead bodies
	CONTENTS_RENDERMODEL		= BIT( 11 ),	// used for render models for collision detection
	CONTENTS_TRIGGER			= BIT( 12 ),	// used for triggers
	CONTENTS_AAS_SOLID			= BIT( 13 ),	// solid for AAS
	CONTENTS_AAS_OBSTACLE		= BIT( 14 ),	// used to compile an obstacle into AAS that can be enabled/disabled
	CONTENTS_FLASHLIGHT_TRIGGER	= BIT( 15 ),	// used for triggers that are activated by the flashlight

	// jmarshall: used by Quake 3 bots
	CONTENTS_SLIME				= BIT( 16 ),	// used for slime
	CONTENTS_FOG				= BIT( 17 ),	// used for fog
	CONTENTS_LAVA				= BIT( 18 ),
	// jmarshall end

	// contents used by utils
	CONTENTS_AREAPORTAL			= BIT( 20 ),	// portal separating renderer areas
	CONTENTS_NOCSG				= BIT( 21 ),	// don't cut this brush with CSG operations in the editor
	CONTENTS_ORIGIN				= BIT( 22 ),

	CONTENTS_REMOVE_UTIL		= ~( CONTENTS_AREAPORTAL | CONTENTS_NOCSG )
} contentsFlags_t;

// surface types (6-bit ID packed in surfaceFlags bits 0..5 -> 64 total classes)
const int NUM_SURFACE_BITS		= 6;
const int MAX_SURFACE_TYPES		= 1 << NUM_SURFACE_BITS;

typedef enum
{
	// 0..15: Stock Doom 3 surface types (exact numeric IDs preserved for asset/mod compatibility)
	SURFTYPE_NONE,					// 0: default / generic
	SURFTYPE_METAL,					// 1: braced/structural architectural steel
	SURFTYPE_STONE,					// 2: dressed stone / concrete (keyword alias: concrete)
	SURFTYPE_FLESH,					// 3: organic flesh
	SURFTYPE_WOOD,					// 4: solid wood / timber
	SURFTYPE_CARDBOARD,				// 5: cardboard / soft packaging
	SURFTYPE_LIQUID,				// 6: water / lava / slime
	SURFTYPE_GLASS,					// 7: window glass
	SURFTYPE_PLASTIC,				// 8: solid polymer / plastic
	SURFTYPE_RICOCHET,				// 9: legacy metal ricochet surface (also sets SURF_RICOCHET)
	SURFTYPE_10,					// 10: stock custom slot (used by monster_hunter_berzerker)
	SURFTYPE_11,					// 11: stock custom slot
	SURFTYPE_12,					// 12: stock custom slot
	SURFTYPE_13,					// 13: stock custom slot
	SURFTYPE_14,					// 14: stock custom slot
	SURFTYPE_15,					// 15: stock custom slot

	// 16..21: Valve Steam Audio architectural presets (scattering & monotone M/H transmission tuned)
	SURFTYPE_BRICK,					// 16: brick masonry
	SURFTYPE_CERAMIC,				// 17: standalone ceramic / porcelain fixtures
	SURFTYPE_GRAVEL,				// 18: loose gravel / crushed stone
	SURFTYPE_CARPET,				// 19: carpet / thick floor rug
	SURFTYPE_PLASTER,				// 20: plaster over solid backing
	SURFTYPE_ROCK,					// 21: rough natural rock / cavern stone

	// 22..23: D3-Sink architectural metal/panel presets
	SURFTYPE_BASE,					// 22: painted industrial wall/floor paneling
	SURFTYPE_SHEETMETAL,			// 23: thin unbacked sheet metal (Valve phonon.h metal preset)

	// 24..38: Extended physical & acoustic surface classes (39..63 reserved inside 6-bit mask)
	SURFTYPE_GRATE,					// 24: perforated open metal grating
	SURFTYPE_DIRT,					// 25: packed earth / soil
	SURFTYPE_SNOW,					// 26: porous snowpack
	SURFTYPE_MUD,					// 27: wet waterlogged mud
	SURFTYPE_ICE,					// 28: smooth hard ice
	SURFTYPE_SAND,					// 29: dry loose granular sand
	SURFTYPE_FOLIAGE,				// 30: leaves / brush / hedges
	SURFTYPE_RUBBER,				// 31: dense elastomer / rubber mat
	SURFTYPE_CLOTH,					// 32: heavy fabric / drapery / tarp
	SURFTYPE_TILE,					// 33: glazed wall/floor tile over mortar
	SURFTYPE_ASPHALT,				// 34: coarse aggregate tarmac / asphalt
	SURFTYPE_DRYWALL,				// 35: hollow gypsum drywall over studs
	SURFTYPE_VENT,					// 36: hollow resonant HVAC ductwork
	SURFTYPE_BONE,					// 37: dense calcified cortical bone
	SURFTYPE_WAX,					// 38: soft damped paraffin / beeswax

	SURFTYPE_NUM_DEFINED			// 39 defined; 39..63 spare in 6-bit mask
} surfTypes_t;

// Symbolic impact FX archetype for unified surface descriptors
typedef enum
{
	SURF_FX_SPARK,
	SURF_FX_RICOCHET,
	SURF_FX_DUST,
	SURF_FX_BLOOD,
	SURF_FX_SPLINTER,
	SURF_FX_SMOKE,
	SURF_FX_SPLASH,
	SURF_FX_SHATTER,
	SURF_FX_DIRT,
	SURF_FX_SNOW,
	SURF_FX_MUD,
	SURF_FX_FOLIAGE,
	SURF_FX_FABRIC,
	SURF_FX_BONE,
	SURF_FX_WAX
} surfImpactFx_t;

// Unified physical, acoustic, ballistic, stealth, and legacy-fallback profile for each surfTypes_t
struct surfTypeInfo_t
{
	surfTypes_t		type;
	const char*		name;					// canonical lowercase keyword (e.g. "metal", "brick", "sheetmetal")

	// Acoustics (400 Hz, 2.5 kHz, 15 kHz) — Steam Audio baker & runtime wall occlusion
	float			absorption[3];
	float			scattering;
	float			transmission[3];

	// Footsteps & Stealth / AI (footstepSuffix is live; volume/AI scales are data-only for future stealth/audio systems)
	const char*		footstepSuffix;			// suffix for snd_footstep_<suffix> ("" = generic/none)
	float			footstepVolumeScale;	// [data-only] linear gain multiplier (1.0 = dry stone)
	float			aiHearingRadiusScale;	// [data-only] AI footstep alert radius multiplier (1.0 = dry stone)

	// Ballistics & Impacts (decalType=="none" suppresses bullet decals; impactFx/penetration/ricochet fields are data-only)
	surfImpactFx_t	impactFx;				// [data-only] symbolic impact archetype
	const char*		decalType;				// "none" suppresses decals; otherwise suffix for future decal table
	float			penetrationResistance;	// [data-only] [0..1] normalized stopping power per typical layer
	float			ricochetChance;			// [data-only] [0..1] probability when grazing angle <= ricochetMaxAngle
	float			ricochetMaxAngle;		// [data-only] critical grazing angle in degrees from surface plane

	// Physics (data-only profiles reserved for future rigidbody / Jolt / PhysX / movement integration)
	float			friction;				// [data-only] Coulomb kinetic friction mu
	float			restitution;			// [data-only] coefficient of restitution e [0..1]
	float			density;				// [data-only] bulk density in kg/m^3
	float			movementDrag;			// [data-only] [0..1] ground speed drag (0 = firm)

	// Stock Doom 3 Fallback (strictly 0..9 so stock .def footstep/impact lookups never go silent)
	surfTypes_t		legacySurfType;
};

// surface flags (32-bit int on idMaterial)
typedef enum
{
	// Bits 0..5: 6-bit surface type ID (0..63)
	SURF_TYPE_BIT0				= BIT( 0 ),	// encodes the material type (metal, flesh, concrete, etc.)
	SURF_TYPE_BIT1				= BIT( 1 ),	// "
	SURF_TYPE_BIT2				= BIT( 2 ),	// "
	SURF_TYPE_BIT3				= BIT( 3 ),	// "
	SURF_TYPE_BIT4				= BIT( 4 ),	// "
	SURF_TYPE_BIT5				= BIT( 5 ),	// "
	SURF_TYPE_MASK				= ( 1 << NUM_SURFACE_BITS ) - 1,

	// Bits 6..15: Existing engine surface flags
	SURF_NODAMAGE				= BIT( 6 ),	// never give falling damage
	SURF_SLICK					= BIT( 7 ),	// effects game physics
	SURF_COLLISION				= BIT( 8 ),	// collision surface
	SURF_LADDER					= BIT( 9 ),	// player can climb up this surface
	SURF_NOIMPACT				= BIT( 10 ),	// don't make missile explosions
	SURF_NOSTEPS				= BIT( 11 ),	// no footstep sounds
	SURF_DISCRETE				= BIT( 12 ),	// not clipped or merged by utilities
	SURF_NOFRAGMENT				= BIT( 13 ),	// dmap won't cut surface at each bsp boundary
	SURF_NULLNORMAL				= BIT( 14 ),	// renderbump will draw this surface as 0x80 0x80 0x80, which won't collect light from any angle
	SURF_OCCLUSION				= BIT( 15 ),	// RB: occluder surface

	// Bits 16..31: Orthogonal cross-cutting behavior flags (active flags wired now; unused flags reserved as commented stubs)
	SURF_RICOCHET				= BIT( 16 ),	// decouples ricochet FX/audio from hardcoded SURFTYPE_METAL
	SURF_NOACOUSTIC				= BIT( 17 ),	// acoustic transparent — baker & wall rays skip grates/bars
	SURF_ACOUSTIC_TRANSPARENT	= SURF_NOACOUSTIC,
	SURF_ACOUSTIC_THIN			= BIT( 18 ),	// thin single-plane / two-sided acoustic surface
	SURF_TWOSIDED_ACOUSTIC		= SURF_ACOUSTIC_THIN,
	// Reserved stubs for future systems (uncomment and wire in Material.cpp infoParms[] when the consuming system lands):
	// SURF_PENETRABLE			= BIT( 19 ),	// thin doors, drywall, grates, sheetmetal that bullets pass through
	// SURF_BREAKABLE			= BIT( 20 ),	// glass, crates, brittle panels
	// SURF_NODECAL				= BIT( 21 ),	// skip bullet holes/decals without disabling impact sparks/sounds
	// SURF_NOBLOOD				= BIT( 22 ),	// skip blood splatters on screens, grates, moving machinery, forcefields
	// SURF_AI_SEETHROUGH		= BIT( 23 ),	// glass/grates that block movement/bullets but not AI line of sight
	// SURF_MANTLE				= BIT( 24 ),	// climbable/mantleable ledge surfaces alongside SURF_LADDER
	// SURF_NOCLIMB				= BIT( 25 ),	// explicitly forbid mantling/climbing
	// SURF_SLOW				= BIT( 26 ),	// mud/deep water/snow drag (opposite of SURF_SLICK)
	SURF_SHADOW_PROXY			= BIT( 27 ),	// WP-G2 (Track G-Core): shadow-only proxy surface (skipped in visible draw/MOC/lighting, used for shadows)
	// BIT( 28 ) .. BIT( 31 ) reserved for future surface flags
} surfaceFlags_t;

// a compile-only material keyword: dmap parses the arguments, the renderer only stores the text
typedef struct
{
	idStr		keyword;		// "dmap_smoothAngle"
	idStr		args;			// rest of the line from ParseRestOfLine (single spaces, no quotes), may be empty
} dmapKeyword_t;


class idSoundEmitter;

// RB: predefined Quake 1 light styles
static const char* predef_lightstyles[] =
{
	"m",
	"mmnmmommommnonmmonqnmmo",
	"abcdefghijklmnopqrstuvwxyzyxwvutsrqponmlkjihgfedcba",
	"mmmmmaaaaammmmmaaaaaabcdefgabcdefg",
	"mamamamamama",
	"jklmnopqrstuvwxyzyxwvutsrqponmlkj",
	"nmonqnmomnmomomno",
	"mmmaaaabcdefgmmmmaaaammmaamm",
	"mmmaaammmaaammmabcdefaaaammmmabcdefmmmaaaa",
	"aaaaaaaazzzzzzzz",
	"mmamammmmammamamaaamammma",
	"abcdefghijklmnopqrrqponmlkjihgfedcba"
};

static const char* predef_lightstylesinfo[] =
{
	"Normal",
	"Flicker A",
	"Slow Strong Pulse",
	"Candle A",
	"Fast Strobe",
	"Gentle Pulse",
	"Flicker B",
	"Candle B",
	"Candle C",
	"Slow Strobe",
	"Fluorescent Flicker",
	"Slow Pulse (no black)"
};
// RB end

class idMaterial : public idDecl
{
public:
	virtual void TouchMedia();
	idMaterial();
	virtual				~idMaterial();

	virtual size_t		Size() const;
	virtual bool		SetDefaultText();
	virtual const char* DefaultDefinition() const;
	virtual bool		Parse( const char* text, const int textLength, bool allowBinaryVersion );
	virtual void		FreeData();
	virtual void		Print() const;

	//BSM Nerve: Added for material editor
	bool				Save( const char* fileName = NULL );

	// returns the internal image name for stage 0, which can be used
	// for the renderer CaptureRenderToImage() call
	// I'm not really sure why this needs to be virtual...
	virtual const char*	ImageName() const;

	void				ReloadImages( bool force, nvrhi::ICommandList* commandList ) const;

	// returns number of stages this material contains
	const int			GetNumStages() const
	{
		return numStages;
	}

	// if the material is simple, all that needs to be known are
	// the images for drawing.
	// These will either all return valid images, or all return NULL
	idImage* 			GetFastPathBumpImage() const
	{
		return fastPathBumpImage;
	};
	idImage* 			GetFastPathDiffuseImage() const
	{
		return fastPathDiffuseImage;
	};
	idImage* 			GetFastPathSpecularImage() const
	{
		return fastPathSpecularImage;
	};
	bool				CanForwardList() const
	{
		return canForwardList;
	}

	// get a specific stage
	const shaderStage_t* GetStage( const int index ) const
	{
		assert( index >= 0 && index < numStages );
		return &stages[index];
	}

	// get the first bump map stage, or NULL if not present.
	// used for bumpy-specular
	const shaderStage_t* GetBumpStage() const;

	// get the first specular / RMAO map stage, or NULL if not present.
	const shaderStage_t* GetSpecularStage() const;

	// returns true if the material will draw anything at all.  Triggers, portals,
	// etc, will not have anything to draw.  A not drawn surface can still castShadow,
	// which can be used to make a simplified shadow hull for a complex object set
	// as noShadow
	bool				IsDrawn() const
	{
		return ( numStages > 0 || entityGui != 0 || gui != NULL );
	}

	// returns true if the material will draw any non light interaction stages
	bool				HasAmbient() const
	{
		return ( numAmbientStages > 0 );
	}

	// returns true if material has a gui
	bool				HasGui() const
	{
		return ( entityGui != 0 || gui != NULL );
	}

	// returns true if the material will generate another view, either as
	// a mirror or dynamic rendered image
	bool				HasSubview() const
	{
		return hasSubview;
	}

	bool                IsPortalSubView() const
	{
		return subViewType == SubViewType::SUBVIEW_DIRECT_PORTAL;
	}

	bool                IsMirrorSubView() const
	{
		return subViewType == SubViewType::SUBVIEW_MIRROR;
	}

	// returns true if the material will generate shadows, not making a
	// distinction between global and no-self shadows
	bool				SurfaceCastsShadow() const
	{
		return TestMaterialFlag( MF_FORCESHADOWS ) || !TestMaterialFlag( MF_NOSHADOWS );
	}

	// returns true if the material will generate interactions with fog/blend lights
	// All non-translucent surfaces receive fog unless they are explicitly noFog
	bool				ReceivesFog() const
	{
		return ( IsDrawn() && !noFog && coverage != MC_TRANSLUCENT );
	}

	// returns true if the material will generate interactions with normal lights
	// Many special effect surfaces don't have any bump/diffuse/specular
	// stages, and don't interact with lights at all
	bool				ReceivesLighting() const
	{
		return ( numAmbientStages != numStages ) && ( materialFlags & MF_UNLIT ) == 0;
	}

	// returns true if the material should generate interactions on sides facing away
	// from light centers, as with noshadow and noselfshadow options
	bool				ReceivesLightingOnBackSides() const
	{
		return ( materialFlags & ( MF_NOSELFSHADOW | MF_NOSHADOWS ) ) != 0;
	}

	// Standard two-sided triangle rendering won't work with bump map lighting, because
	// the normal and tangent vectors won't be correct for the back sides.  When two
	// sided lighting is desired. typically for alpha tested surfaces, this is
	// addressed by having CleanupModelSurfaces() create duplicates of all the triangles
	// with apropriate order reversal.
	bool				ShouldCreateBackSides() const
	{
		return shouldCreateBackSides;
	}

	// characters and models that are created by a complete renderbump can use a faster
	// method of tangent and normal vector generation than surfaces which have a flat
	// renderbump wrapped over them.
	bool				UseUnsmoothedTangents() const
	{
		return unsmoothedTangents;
	}

	// RB: characters and models that baked in Blender or Substance designer use the newer
	// Mikkelsen tangent space standard.
	// see: https://bgolus.medium.com/generating-perfect-normal-maps-for-unity-f929e673fc57
	bool				UseMikkTSpace() const
	{
		return mikktspace;
	}

	// by default, monsters can have blood overlays placed on them, but this can
	// be overrided on a per-material basis with the "noOverlays" material command.
	// This will always return false for translucent surfaces
	bool				AllowOverlays() const
	{
		return allowOverlays;
	}

	// MC_OPAQUE, MC_PERFORATED, or MC_TRANSLUCENT, for interaction list linking and
	// dmap flood filling
	// The depth buffer will not be filled for MC_TRANSLUCENT surfaces
	// FIXME: what do nodraw surfaces return?
	materialCoverage_t	Coverage() const
	{
		return coverage;
	}

	// returns true if this material takes precedence over other in coplanar cases
	bool				HasHigherDmapPriority( const idMaterial& other ) const
	{
		return ( IsDrawn() && !other.IsDrawn() ) ||
			   ( Coverage() < other.Coverage() );
	}

	// returns a idUserInterface if it has a global gui, or NULL if no gui
	idUserInterface*		GlobalGui() const
	{
		return gui;
	}

	// a discrete surface will never be merged with other surfaces by dmap, which is
	// necessary to prevent mutliple gui surfaces, mirrors, autosprites, and some other
	// special effects from being combined into a single surface
	// guis, merging sprites or other effects, mirrors and remote views are always discrete
	bool				IsDiscrete() const
	{
		return ( entityGui || gui || deform != DFRM_NONE || sort == SS_SUBVIEW ||
				 ( surfaceFlags & SURF_DISCRETE ) != 0 );
	}

	// Normally, dmap chops each surface by every BSP boundary, then reoptimizes.
	// For gigantic polygons like sky boxes, this can cause a huge number of planar
	// triangles that make the optimizer take forever to turn back into a single
	// triangle.  The "noFragment" option causes dmap to only break the polygons at
	// area boundaries, instead of every BSP boundary.  This has the negative effect
	// of not automatically fixing up interpenetrations, so when this is used, you
	// should manually make the edges of your sky box exactly meet, instead of poking
	// into each other.
	bool				NoFragment() const
	{
		return ( surfaceFlags & SURF_NOFRAGMENT ) != 0;
	}

	// RB: occluder surfaces are invisible and only get rendered to the masked occlusion depth buffer
	bool				IsOccluder() const
	{
		return ( surfaceFlags & SURF_OCCLUSION ) != 0;
	}

	// WP-G2 (Track G-Core): shadow-only proxy surfaces cast shadows without drawing or lighting
	bool				IsShadowProxy() const
	{
		return ( surfaceFlags & SURF_SHADOW_PROXY ) != 0;
	}

	// ---- WP-E1 ( Wave 2C ): baked emissive surfaces ----
	bool				IsEmissive() const
	{
		return emissiveBaseReg >= 0;
	}
	bool				NoEmissiveLight() const
	{
		return noEmissiveLight;
	}
	int					GetEmissiveBaseReg() const
	{
		return emissiveBaseReg;
	}
	int					GetEmissiveScaleReg() const
	{
		return emissiveScaleReg;
	}
	int					GetEmissiveBakeReg() const
	{
		return emissiveBakeReg;
	}
	byte				GetEmissiveMaskMode() const
	{
		return emissiveMaskMode;
	}
	float				GetEmissiveMaskStrength() const
	{
		return emissiveMaskStrength;
	}
	idImage*			GetEmissiveSpecImage() const
	{
		return emissiveSpecImage;
	}
	int					ResolveEmissiveMask( idImage** outImage, float& outStrength ) const;
	// ---- END WP-E1 ----

	//------------------------------------------------------------------
	// light shader specific functions, only called for light entities

	// lightshader option to fill with fog from viewer instead of light from center
	bool				IsFogLight() const
	{
		return fogLight;
	}

	// perform simple blending of the projection, instead of interacting with bumps and textures
	bool				IsBlendLight() const
	{
		return blendLight;
	}

	// an ambient light has non-directional bump mapping and no specular
	bool				IsAmbientLight() const
	{
		return ambientLight;
	}

	// implicitly no-shadows lights (ambients, fogs, etc) will never cast shadows
	// but individual light entities can also override this value
	bool				LightCastsShadows() const
	{
		return TestMaterialFlag( MF_FORCESHADOWS ) ||
			   ( !fogLight && !ambientLight && !blendLight && !TestMaterialFlag( MF_NOSHADOWS ) );
	}

	// fog lights, blend lights, ambient lights, etc will all have to have interaction
	// triangles generated for sides facing away from the light as well as those
	// facing towards the light.  It is debatable if noshadow lights should effect back
	// sides, making everything "noSelfShadow", but that would make noshadow lights
	// potentially slower than normal lights, which detracts from their optimization
	// ability, so they currently do not.
	bool				LightEffectsBackSides() const
	{
		return fogLight || ambientLight || blendLight;
	}

	// NULL unless an image is explicitly specified in the shader with "lightFalloffShader <image>"
	idImage*				LightFalloffImage() const
	{
		return lightFalloffImage;
	}

	//------------------------------------------------------------------

	// returns the renderbump command line for this shader, or an empty string if not present
	const char* 		GetRenderBump() const
	{
		return renderBump;
	};

	// returns the dmap_* keywords of this material in parse order, empty if there are none;
	// only the compilers read them
	const idList<dmapKeyword_t, TAG_MATERIAL>&	GetDmapArgs() const
	{
		return dmapArgs;
	}

	// set specific material flag(s)
	void				SetMaterialFlag( const int flag ) const
	{
		materialFlags |= flag;
	}

	// clear specific material flag(s)
	void				ClearMaterialFlag( const int flag ) const
	{
		materialFlags &= ~flag;
	}

	// test for existance of specific material flag(s)
	bool				TestMaterialFlag( const int flag ) const
	{
		return ( materialFlags & flag ) != 0;
	}

	// track F: the forward tag, the optional number after the "forward" keyword: 0 = the rule decides, 1 = always the
	// list, 2 = always the Z-bins ( lightListTag_t in LightLists.h ). The material stores it; only the light lists read it
	int					GetForwardTag() const
	{
		return forwardTag;
	}

	// get content flags
	const int			GetContentFlags() const
	{
		return contentFlags;
	}

	// get surface flags
	const int			GetSurfaceFlags() const
	{
		return surfaceFlags;
	}

	// gets surface type ID (stone, metal, flesh, brick, grate, etc.)
	const surfTypes_t	GetSurfaceType() const
	{
		return static_cast<surfTypes_t>( surfaceFlags & SURF_TYPE_MASK );
	}

	// unified surface type table lookup (out-of-range/unassigned IDs safely return SURFTYPE_NONE's entry)
	static const surfTypeInfo_t& GetSurfaceTypeInfo( surfTypes_t type );
	// case-insensitive lookup by canonical name or alias ("generic"->NONE, "concrete"->STONE); returns -1 if unknown
	static int			FindSurfaceTypeByName( const char* name, int length = -1 );

	const surfTypeInfo_t& GetSurfaceTypeInfo() const
	{
		return GetSurfaceTypeInfo( GetSurfaceType() );
	}

	surfTypes_t			GetLegacySurfaceType() const
	{
		return GetSurfaceTypeInfo( GetSurfaceType() ).legacySurfType;
	}

	// get material description
	const char* 		GetDescription() const
	{
		return desc;
	}

	// get sort order
	const float			GetSort() const
	{
		return sort;
	}

	const int			GetStereoEye() const
	{
		return stereoEye;
	}

	// this is only used by the gui system to force sorting order
	// on images referenced from tga's instead of materials.
	// this is done this way as there are 2000 tgas the guis use
	void				SetSort( float s ) const
	{
		sort = s;
	};

	// DFRM_NONE, DFRM_SPRITE, etc
	deform_t			Deform() const
	{
		return deform;
	}

	// flare size, expansion size, etc
	const int			GetDeformRegister( int index ) const
	{
		return deformRegisters[index];
	}

	// particle system to emit from surface and table for turbulent
	const idDecl*		GetDeformDecl() const
	{
		return deformDecl;
	}

	// currently a surface can only have one unique texgen for all the stages
	texgen_t			Texgen() const;

	// wobble sky parms
	const int* 			GetTexGenRegisters() const
	{
		return texGenRegisters;
	}

	// get cull type
	const cullType_t	GetCullType() const
	{
		return cullType;
	}

	float				GetEditorAlpha() const
	{
		return editorAlpha;
	}

	int					GetEntityGui() const
	{
		return entityGui;
	}

	decalInfo_t			GetDecalInfo() const
	{
		return decalInfo;
	}

	// spectrums are used for "invisible writing" that can only be
	// illuminated by a light of matching spectrum
	int					Spectrum() const
	{
		return spectrum;
	}

	float				GetPolygonOffset() const
	{
		return polygonOffset;
	}
	// ---- TRACK T ( WP-T2 ) ----
	float				GetSoftParticleDistance() const
	{
		return softParticleDistance;
	}
	bool				NoSoftParticle() const
	{
		return noSoftParticle;
	}
	// ---- END TRACK T ----
	// ---- MS ( A2 ) ----
	float				GetAnisotropy() const
	{
		return anisotropy;
	}
	// ---- END MS ----
	// ---- WP-RETRO ( Wave 1A ) ----
	float				GetRetroWeight() const
	{
		return retroWeight;
	}
	float				GetRetroFalloff() const
	{
		return retroFalloff;
	}
	float				GetRetroDispersion() const
	{
		return retroDispersion;
	}
	bool				IsRetroreflective() const
	{
		return TestMaterialFlag( MF_RETROREFLECTIVE );
	}
	// ---- END WP-RETRO ----
	// ---- WP-RR9: GPU Procedural Wind Sway ----
	bool				HasWindSway() const
	{
		return TestMaterialFlag( MF_WIND_SWAY ) && windSwayMode != 0;
	}
	byte				GetWindSwayMode() const
	{
		return windSwayMode;
	}
	const idVec4&		GetWindSwayParms() const
	{
		return windSwayParms;
	}
	uint64				GetWindSwayKey() const
	{
		if( !HasWindSway() )
		{
			return 0ull;
		}
		uint32 bits[4];
		memcpy( bits, windSwayParms.ToFloatPtr(), sizeof( bits ) );
		uint64 h = 14695981039346656037ull ^ ( uint64 )windSwayMode;
		h *= 1099511628211ull;
		for( int i = 0; i < 4; i++ )
		{
			h ^= ( uint64 )bits[i];
			h *= 1099511628211ull;
		}
		return ( h == 0ull ) ? 1ull : h;
	}
	// ---- END WP-RR9 ----
	// ---- WP-DEC1 ( Wave 3A / H5 ) ----
	float				GetDecalRoughness() const { return decalRoughness; }
	idImage*			GetDecalNormalImage() const { return decalNormalImage; }
	idImage*			GetDecalMaskImage() const { return decalMaskImage; }
	// ---- END WP-DEC1 ----
	// ---- WP-DL0 ( Wave 3D ): one-pass Forward+ dual-layer PBR Form (c) ----
	struct dualLayer_t
	{
		idImage*		bumpImage;
		idImage*		diffuseImage;
		idImage*		specularImage;
		idVec3			diffuseColor;
		idVec3			specularColor;
		idVec4			bumpMatrix[2];
		idVec4			diffuseMatrix[2];
		float			heightSharpness;
		float			heightBias;
		bool			hasRmaodB;
		bool			blendFromRed;
	};
	const dualLayer_t*	GetDualLayer() const { return TestMaterialFlag( MF_DUAL_LAYER ) ? &dualLayer : NULL; }
	// ---- END WP-DL0 ----
	// ---- WP-SLOT & WP-J16 ( Wave 4A ): _rmaod alpha slot & static water caustics surface amplitude ----
	byte				GetSlotMode() const { return slotMode; }
	const idVec4&		GetSlotParms() const { return slotParms; }
	bool				HasSlotMode() const { return slotMode != SLOT_NONE; }
	bool				HasActiveSlotFamily() const { return slotMode >= SLOT_OFFSET && slotMode <= SLOT_CAUSTICS; }
	float				GetCausticSurfaceAmp() const { return causticSurfaceAmp; }
	// ---- END WP-SLOT & WP-J16 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): subsurface profile, four-class transmission & slot sss ----
	bool				HasSubsurface() const { return hasSubsurface; }
	const sssProfile_t&	GetSssProfile() const { return sssProfile; }
	byte				GetTransClass() const { return transClass; }
	float				GetTransStrength() const { return transStrength; }
	float				GetTransThickness() const { return transThickness; }
	bool				HasSlotSss() const { return slotMode == SLOT_SSS; }
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-BC7-SLOTS ( Stage 2 ): see the 3-slot channel block above diffuseSlotMode_t ----
	diffuseSlotMode_t	GetDiffuseSlotMode() const { return diffuseSlotMode; }
	specGSlotMode_t		GetSpecGSlotMode() const { return specGSlotMode; }
	float				GetMetallicOverride() const { return metallicOverride; }	// < 0 = no `metallic` keyword
	const idVec4&		GetDiffuseSlotParms() const { return diffuseSlotParms; }	// rpDiffuseSlotParms, packed at parse time
	const idVec4&		GetSpecGSlotParms() const { return specGSlotParms; }		// rpSpecGParms, .w = GetResolvedScalarMetallic()
	// the shader must not read t_Specular.g as metalness: it reads the blanket scalar instead ( rpShading.z bit 14 )
	bool				HasRepurposedSpecG() const { return specGSlotMode != SPEC_G_SLOT_METALLIC || metallicOverride >= 0.0f; }
	// any of the three keywords is live: keeps the material off the interaction fast paths and on _ext
	bool				HasMaterialSlots() const { return diffuseSlotMode != DIFFUSE_SLOT_NONE || HasRepurposedSpecG(); }
	// the metalness bit 14 hands the shader: the `metallic` keyword, else 0.0 ( dielectric; precedence rule 3 )
	float				GetResolvedScalarMetallic() const { return ( metallicOverride >= 0.0f ) ? metallicOverride : 0.0f; }
	// ---- END WP-BC7-SLOTS ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ): refractive / frosted glass, liquids & hero planar mirror ----
	bool				IsRefract() const { return TestMaterialFlag( MF_REFRACT ); }
	bool				IsRefractLiquid() const { return refractIsLiquid; }
	bool				RefractUsesFrost() const { return refractUsesFrost; }
	bool				HasRefractMirror() const { return refractHasMirror; }
	int					GetRefractStageIndex() const { return refractStageIndex; }
	int					GetRefractMirrorWidth() const { return refractMirrorWidth; }
	int					GetRefractMirrorHeight() const { return refractMirrorHeight; }
	// ---- END WP-J15 & WP-J25 ----
	// ---- WP-SPRITE-FX ( Stage 4 ) + WP-SFX1 / WP-SFX4 ----
	const fxVolumeSpec_t*		GetFxVolumeSpec() const { return fxVolumeSpec; }
	const spriteSheetSpec_t*	GetSpriteSheetSpec() const { return spriteSheetSpec; }
	bool						IsFxSpriteLaneA() const { return isFxSpriteLaneA; }
	// ---- END WP-SPRITE-FX ----
	// ---- WP-RR10: Dual-Phase FLOWMAP + Floating/Submerged Sludge & Retroreflective Eye Glow ----
	bool				HasFlowMap() const { return TestMaterialFlag( MF_FLOWMAP ) && flowMapImage != NULL; }
	bool				HasSludgeMap() const { return TestMaterialFlag( MF_SLUDGE ) && sludgeMapImage != NULL; }
	bool				HasRetroEyeGlow() const { return TestMaterialFlag( MF_RETRO_EYE_GLOW ) && retroEyeGlow > 0.0f; }
	idImage*			GetFlowMapImage() const { return flowMapImage; }
	idImage*			GetFlowNoiseImage() const { return flowNoiseImage; }
	idImage*			GetSludgeMapImage() const { return sludgeMapImage; }
	const idVec4&		GetFlowParams() const { return flowParams; }
	const idVec4&		GetSludgeParams() const { return sludgeParams; }
	float				GetRetroEyeGlow() const { return retroEyeGlow; }
	// ---- END WP-RR10 ----

	float				GetSurfaceArea() const
	{
		return surfaceArea;
	}
	void				AddToSurfaceArea( float area )
	{
		surfaceArea += area;
	}

	//------------------------------------------------------------------

	// returns the length, in milliseconds, of the videoMap on this material,
	// or zero if it doesn't have one
	int					CinematicLength() const;

	void				CloseCinematic() const;

	void				ResetCinematicTime( int time ) const;

	int					GetCinematicStartTime() const;

	void				UpdateCinematic( int time ) const;

	// RB: added because we can't rely on the FFmpeg feedback how long a video really is
	bool                CinematicIsPlaying() const;
	// RB end

	//------------------------------------------------------------------

	// gets an image for the editor to use
	idImage* 			GetEditorImage() const;
	idImage* 			GetLightEditorImage() const; // RB
	int					GetImageWidth() const;
	int					GetImageHeight() const;

	void				SetGui( const char* _gui ) const;

	//------------------------------------------------------------------

	// returns number of registers this material contains
	const int			GetNumRegisters() const
	{
		return numRegisters;
	}

	// Regs should point to a float array large enough to hold GetNumRegisters() floats.
	// FloatTime is passed in because different entities, which may be running in parallel,
	// can be in different time groups.
	void				EvaluateRegisters(
		float* 			registers,
		const float		localShaderParms[MAX_ENTITY_SHADER_PARMS],
		const float		globalShaderParms[MAX_GLOBAL_SHADER_PARMS],
		const float		floatTime,
		idSoundEmitter* soundEmitter ) const;

	// ---- TRACK J ( WP-J29 ): light sets ----
	// the registers of a light's material at its REFERENCE strength: parm0..2 ( the light's colour ), every global parm, every
	// table and every sound read as 1, the other parms and the time as given. A light set is baked at this strength and its
	// weight at run time is the colour now divided by this one ( RenderWorld_lightsets.cpp )
	void				EvaluateRegistersReference(
		float* 			registers,
		const float		localShaderParms[MAX_ENTITY_SHADER_PARMS],
		const float		globalShaderParms[MAX_GLOBAL_SHADER_PARMS],
		const float		floatTime ) const;
	// whether a stage's colour or condition can change with time, a global parm, a table of either or a sound:
	// 0 none, LIGHT_STRENGTH_ANIMATED ( time, globals, tables of them ), LIGHT_STRENGTH_SOUND ( a sound ), both bits or'ed
	static const int	LIGHT_STRENGTH_ANIMATED = 1;
	static const int	LIGHT_STRENGTH_SOUND = 2;
	int					LightStrengthVaries() const;
	// ---- END TRACK J ----
	// TRACK J ( WP-J22 ): whether a stage has an "if": its condition register is a bare parm or the time, or an op's result,
	// not the constant a stage without one gets ( ClearStage ). The retail maps' converter reads it
	bool				StageHasCondition( int stageNum ) const;
	// TRACK J end

	// if a material only uses constants (no entityParm or globalparm references), this
	// will return a pointer to an internal table, and EvaluateRegisters will not need
	// to be called.  If NULL is returned, EvaluateRegisters must be used.
	const float* 		ConstantRegisters() const
	{
		return constantRegisters;
	};

	bool				SuppressInSubview() const
	{
		return suppressInSubview;
	};
	bool				IsPortalSky() const
	{
		return portalSky;
	};
	// ---- TRACK J ( WP-J32 ): the material reads the first copy of the screen, the one a view makes for reflections: a
	// portal sky with a _currentRender stage, or a reflect2 stage over a bump stage. A view drawn above factor 1 makes that
	// copy only where it draws such a material ( RenderBackend.cpp ) ----
	bool				ReadsSceneCopy() const
	{
		return readsSceneCopy;
	}
	bool				ReadsCurrentRender() const
	{
		return readsCurrentRender;
	}
	// ---- END TRACK J ----
	// ---- TRACK K ( WP-K6 ): the material draws the blood stage ( a reflect2 stage over a bump stage ), which reads WP-K5's
	// colour chain: a view that draws it builds the chain ( viewDef_t::ssrBlood ) ----
	bool				HasSsrBloodStage() const
	{
		return ssrBloodStage;
	}
	bool				HasActiveSsrBloodStage( const float* regs ) const;
	bool				HasSsrGlassStage() const
	{
		return ssrGlassStage;
	}
	bool				HasActiveSsrGlassStage( const float* regs ) const;
	// Dedicated forward glass SSR: translucent SURFTYPE_GLASS with 'ssr' routes reflect/reflect2 stages through BumpyEnvironment2[_SSR]
	bool				IsGlassSsr() const
	{
		return GetSurfaceType() == SURFTYPE_GLASS && TestMaterialFlag( MF_SSR ) && Coverage() == MC_TRANSLUCENT;
	}
	// Unified Source-caliber + 3D volumetric PBR glass
	bool				IsGlassPbr() const
	{
		return TestMaterialFlag( MF_GLASS_PBR );
	}
	const glassPbrParms_t& GetGlassPbrParms() const
	{
		return glassPbrParms;
	}
	// ---- TRACK K end ----
	// WP-J21: the material's own glow word ( glowKey_t ); each stage's mark is in shaderStage_t::glowMark
	int					GetGlowKey() const
	{
		return glowKey;
	};
	// ---- GX6: GPU fractal map declaration ----
	bool				HasFractalMap() const
	{
		return fractalDecl != NULL && fractalDecl->zero == 0;
	}
	const fractalDecl_t* GetFractalDecl() const
	{
		return HasFractalMap() ? fractalDecl : NULL;
	}
	static int			GetLoadedFractalMaterialCount();
	// ---- END GX6 ----
	// ---- SJ4-B (FL7-G): Dry surface fuel material classification (`fuel <kind>`) ----
	enum surfaceFuelKind_t : byte
	{
		SURF_FUEL_NONE		= 0,
		SURF_FUEL_OIL		= 1,
		SURF_FUEL_CHEMICAL	= 2,
		SURF_FUEL_TAR		= 3,
		SURF_FUEL_WOOD		= 4
	};
	surfaceFuelKind_t	GetSurfaceFuelKind() const
	{
		return static_cast<surfaceFuelKind_t>( surfaceFuelKind );
	}
	bool				HasSurfaceFuel() const
	{
		return surfaceFuelKind != SURF_FUEL_NONE;
	}
	// ---- END SJ4-B ----
	void				AddReference();

	// motorsep 11-23-2014; material LOD keys that define what LOD iteration the surface falls into
	// lod1 - lod4 defines several levels of LOD
	// persistentLOD specifies the LOD iteration that still being rendered, even after the camera is beyond the distance at which LOD iteration should not be rendered

	bool				IsLOD() const
	{
		return ( materialFlags & ( MF_LOD1 | MF_LOD2 | MF_LOD3 | MF_LOD4 ) ) != 0;
	}
	// foresthale 2014-11-24: added IsLODVisibleForDistance method
	bool				IsLODVisibleForDistance( float distance, float lodBase ) const
	{
		int bit = ( materialFlags & ( MF_LOD1 | MF_LOD2 | MF_LOD3 | MF_LOD4 ) ) >> MF_LOD1_SHIFT;
		float m1 = lodBase * ( bit >> 1 );
		float m2 = lodBase * bit;
		return distance >= m1 && ( distance < m2 || ( materialFlags & ( MF_LOD_PERSISTENT ) ) );
	}

	// RB: for exporting materials to Blender
	void				ExportJSON( idFile* file, bool lastEntry ) const;

private:
	// parse the entire material
	void				CommonInit();
	void				ParseMaterial( idLexer& src );
	bool				MatchToken( idLexer& src, const char* match );
	void				ParseSort( idLexer& src );
	void				ParseStereoEye( idLexer& src );
	void				ParseBlend( idLexer& src, shaderStage_t* stage, bool* explicitRmao = NULL );
	void				ParseVertexParm( idLexer& src, newShaderStage_t* newStage );
	void				ParseVertexParm2( idLexer& src, newShaderStage_t* newStage );
	bool				ParseFragmentMap( idLexer& src, newShaderStage_t* newStage );
	void                ParseStencilCompare( const idToken& token, stencilComp_t* stencilComp );
	void                ParseStencilOperation( const idToken& token, stencilOperation_t* stencilOp );
	void                ParseStencil( idLexer& src, stencilStage_t* stencilStage );
	void				ParseStage( idLexer& src, const textureRepeat_t trpDefault = TR_REPEAT );
	void				ParseDeform( idLexer& src );
	void				ParseDecalInfo( idLexer& src );
	bool				CheckSurfaceParm( idToken* token );
	int					GetExpressionConstant( float f );
	int					GetExpressionTemporary();
	expOp_t*			GetExpressionOp();
	int					EmitOp( int a, int b, expOpType_t opType );
	int					ParseEmitOp( idLexer& src, int a, expOpType_t opType, int priority );
	int					ParseTerm( idLexer& src );
	int					ParseExpressionPriority( idLexer& src, int priority );
	int					ParseExpression( idLexer& src );
	void				ClearStage( shaderStage_t* ss );
	int					NameToSrcBlendMode( const idStr& name );
	int					NameToDstBlendMode( const idStr& name );
	void				MultiplyTextureMatrix( textureStage_t* ts, int registers[2][3] );	// FIXME: for some reason the const is bad for gcc and Mac
	void				SortInteractionStages();
	void				AddImplicitStages( const textureRepeat_t trpDefault = TR_REPEAT );
	void				CheckForConstantRegisters();
	void				SetFastPathImages();
	void				SetCanForwardList();

	// TRACK J ( WP-J29 ): EvaluateRegisters' body, with the reference strength when reference is true
	void				EvaluateRegistersMode( float* registers, const float localShaderParms[MAX_ENTITY_SHADER_PARMS], const float globalShaderParms[MAX_GLOBAL_SHADER_PARMS],
			const float floatTime, idSoundEmitter* soundEmitter, const bool reference ) const;

private:
	idStr				desc;				// description
	idStr				renderBump;			// renderbump command options, without the "renderbump" at the start

	idImage*			lightFalloffImage;	// only for light shaders

	idImage* 			fastPathBumpImage;	// if any of these are set, they all will be
	idImage* 			fastPathDiffuseImage;
	idImage* 			fastPathSpecularImage;

	int					entityGui;			// draw a gui with the idUserInterface from the renderEntity_t
	// non zero will draw gui, gui2, or gui3 from renderEnitty_t
	mutable idUserInterface*	gui;			// non-custom guis are shared by all users of a material

	bool				noFog;				// surface does not create fog interactions

	int					spectrum;			// for invisible writing, used for both lights and surfaces

	float				polygonOffset;

	int					contentFlags;		// content flags
	int					surfaceFlags;		// surface flags
	mutable int			materialFlags;		// material flags
	byte				forwardTag;			// track F: see GetForwardTag; 0 when the keyword has no number

	decalInfo_t			decalInfo;

	mutable	float		sort;				// lower numbered shaders draw before higher numbered
	int					stereoEye;
	deform_t			deform;
	int					deformRegisters[4];		// numeric parameter for deforms
	const idDecl*		deformDecl;			// for surface emitted particle deforms and tables

	int					texGenRegisters[MAX_TEXGEN_REGISTERS];	// for wobbleSky

	materialCoverage_t	coverage;
	cullType_t			cullType;			// CT_FRONT_SIDED, CT_BACK_SIDED, or CT_TWO_SIDED
	SubViewType         subViewType;        // SP added
	bool				shouldCreateBackSides;

	bool				fogLight;
	bool				blendLight;
	bool				ambientLight;
	bool				unsmoothedTangents;
	bool				mikktspace;			// RB: use Mikkelsen tangent space standard for normal mapping
	bool				hasSubview;			// mirror, remote render, etc
	bool				allowOverlays;

	int					numOps;
	expOp_t* 			ops;				// evaluate to make expressionRegisters

	int					numRegisters;																			//
	float* 				expressionRegisters;

	float* 				constantRegisters;	// NULL if ops ever reference globalParms or entityParms

	int					numStages;
	int					numAmbientStages;

	shaderStage_t* 		stages;

	struct mtrParsingData_s*	pd;			// only used during parsing

	float				surfaceArea;		// only for listSurfaceAreas

	// dmap_* keywords with the rest of their line, for the compilers only; in the cold tail, so the
	// fields the backend reads keep their offsets
	idList<dmapKeyword_t, TAG_MATERIAL>	dmapArgs;

	// we defer loading of the editor image until it is asked for, so the game doesn't load up
	// all the invisible and uncompressed images.
	// If editorImage is NULL, it will atempt to load editorImageName, and set editorImage to that or defaultImage
	idStr				editorImageName;
	mutable idImage* 	editorImage;		// image used for non-shaded preview
	float				editorAlpha;

	bool				suppressInSubview;
	bool				portalSky;
	bool				readsSceneCopy;		// TRACK J ( WP-J32 ): ReadsSceneCopy
	bool				readsCurrentRender;	// stage references _currentRender
	bool				ssrBloodStage;		// TRACK K ( WP-K6 ): HasSsrBloodStage
	bool				ssrGlassStage;		// Dedicated forward glass SSR: HasSsrGlassStage
	bool				canForwardList;		// F11 Phase 1: single static interaction eligible for forward light lists
	int					refCount;
	int					glowKey;			// WP-J21: the material's word, glowKey_t
	// ---- TRACK T ( WP-T2 ) ----
	float				softParticleDistance;	// > 0 overrides r_softParticlesDistance; 0 = use cvar
	bool				noSoftParticle;			// true = always draw hard
	// ---- END TRACK T ----
	// ---- MS ( A2 ) ----
	float				anisotropy;			// -1 .. 1; > 0 stretches highlight along U ( T ), < 0 along V ( B )
	// ---- END MS ----
	// ---- WP-RETRO ( Wave 1A ): the "retroreflective" keyword's parms, packed into rpDiffuseModifier.w by the backend ----
	float				retroWeight;			// 0 .. 1: the retro lobe's share ( 1 replaces the GGX specular )
	float				retroFalloff;			// 0 .. 1: how far the grazing Fresnel fade of the retro lobe reaches
	float				retroDispersion;		// 0 .. 1: the per-channel widening of the retro lobe's alpha
	// ---- END WP-RETRO ----
	// ---- WP-E1 ( Wave 2C ): baked emissive material keywords & register slots ----
	int					emissiveScaleReg;		// emissiveBaseReg * ( 1 + parm6 ), or -1 when not emissive
	int					emissiveBakeReg;		// 1 + parm10, or -1 when not emissive
	int					emissiveBaseReg;		// raw parsed emissive expression register, or -1
	float				emissiveMaskStrength;	// 0 .. 1 lerp factor toward specular/roughness mask
	byte				emissiveMaskMode;		// emissiveMaskMode_t
	bool				noEmissiveLight;		// WP-EMISSIVE-LIGHTS: opt-out of Tier-1 proxy lights (0 MF_* bits)
	idImage*			emissiveSpecImage;		// resolved SL_SPECULAR stage map, or NULL
	// ---- END WP-E1 ----
	// ---- WP-DEC1 ( Wave 3A / H5 ): runtime _currentNormals decal stamp parameters ----
	float				decalRoughness;			// < 0 = normal-only (GLS_ALPHAMASK); 0..1 = roughness RMW stamp
	idImage*			decalNormalImage;		// resolved SL_BUMP stage map, or NULL
	idImage*			decalMaskImage;			// resolved SL_DIFFUSE or SL_AMBIENT alpha mask map, or NULL
	// ---- END WP-DEC1 ----
	// ---- WP-DL0 ( Wave 3D ): Layer-B storage ( kept separate from stages[] so Layer A keeps single-interaction Forward+/SSR/mirror compatibility ) ----
	dualLayer_t			dualLayer;
	// ---- END WP-DL0 ----
	// ---- WP-SLOT & WP-J16 ( Wave 4A ) ----
	byte				slotMode;				// materialSlotMode_t
	idVec4				slotParms;				// unpacked per-mode parameters (see RenderBackend / slot_rmaod.inc.hlsl)
	float				causticSurfaceAmp;		// > 0 only on top-level water/transmitter "caustics [amp]" surfaces
	// ---- END WP-SLOT & WP-J16 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ) ----
	bool				hasSubsurface;
	sssProfile_t		sssProfile;
	byte				transClass;				// materialTransClass_t
	float				transStrength;			// [0..1]
	float				transThickness;			// [0.05..16.0] world units (0 for glass)
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-BC7-SLOTS ( Stage 2 ) ----
	diffuseSlotMode_t	diffuseSlotMode;		// t_BaseColor.a usage
	specGSlotMode_t		specGSlotMode;			// t_Specular.g usage
	float				metallicOverride;		// `metallic <0..1>`, or -1.0f when absent
	idVec4				diffuseSlotParms;		// packed rpDiffuseSlotParms ( tint / wear; zero for none / retro )
	idVec4				specGSlotParms;			// packed rpSpecGParms ( sheen / sss / clearcoat ), .w = resolved scalar metal
	// ---- END WP-BC7-SLOTS ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ) ----
	bool				refractIsLiquid;
	bool				refractUsesFrost;
	bool				refractHasMirror;
	short				refractStageIndex;
	short				refractMirrorWidth;
	short				refractMirrorHeight;
	// ---- END WP-J15 & WP-J25 ----
	glassPbrParms_t		glassPbrParms;
	// ---- WP-SPRITE-FX ( Stage 4 ) + WP-SFX1 / WP-SFX4 ----
	fxVolumeSpec_t*		fxVolumeSpec;			// NULL for normal materials; freed in FreeData()
	spriteSheetSpec_t*	spriteSheetSpec;		// WP-SFX1: NULL for non-flipbook materials (0 new MF_* bits); freed in FreeData()
	bool				isFxSpriteLaneA;		// WP-SFX4: true when Material_finalize synthesized a Lane A SL_AMBIENT stage
	// ---- END WP-SPRITE-FX ----
	// ---- GX6: GPU fractal material ----
	fractalDecl_t*		fractalDecl;			// NULL for normal materials; freed in FreeData()
	// ---- END GX6 ----
	// ---- WP-RR9: GPU procedural wind sway ----
	byte				windSwayMode;			// 0 = none, 1 = tree (windSway), 2 = tarp (windTarp)
	idVec4				windSwayParms;			// Mode 1: (trunkAmp, branchAmp, flutterAmp, heightScale); Mode 2: (amp, freq, 0, 0)
	// ---- END WP-RR9 ----
	// ---- WP-RR10: Dual-Phase FLOWMAP + Floating/Submerged Sludge & Retroreflective Eye Glow ----
	idImage*			flowMapImage;			// TD_LOOKUP_TABLE_RGBA linear uncompressed RG flow vector
	idImage*			flowNoiseImage;			// phase-decorrelation tileable noise (fallback _blueNoise256)
	idImage*			sludgeMapImage;			// TD_DIFFUSE_SLOT sRGB RGB albedo + linear A depth/density
	idVec4				flowParams;				// ( speed, interval >= 0.05, uvScale, bumpScale )
	idVec4				sludgeParams;			// ( scale, parallax, flowMult, roughness )
	float				retroEyeGlow;			// [0..16] narrow-cone retroreflective eye-glow gain
	// ---- END WP-RR10 ----
	byte				surfaceFuelKind;		// SJ4-B (FL7-G): surfaceFuelKind_t parsed from `fuel <kind>`
};

typedef idList<const idMaterial*, TAG_MATERIAL> idMatList;

// ---- TRACK S: the materials whose parsed data was thrown away ( Material.cpp ); the shadow cache compares it ----
extern int c_materialFrees;
// ---- END TRACK S ----

#endif /* !__MATERIAL_H__ */
