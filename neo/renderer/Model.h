/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

#ifndef __MODEL_H__
#define __MODEL_H__

/*
===============================================================================

	Render Model

===============================================================================
*/

// shared between the renderer, game, and Maya export DLL
#define MD5_VERSION_STRING		"MD5Version"
#define MD5_MESH_EXT			"md5mesh"
#define MD5_ANIM_EXT			"md5anim"
#define MD5_CAMERA_EXT			"md5camera"
#define MD5_VERSION				10

#define GLTF_EXT				"gltf"
#define GLTF_GLB_EXT			"glb"



// this is used for calculating unsmoothed normals and tangents for deformed models
struct dominantTri_t
{
	triIndex_t					v2, v3;
	float						normalizationScale[3];
};

const int SHADOW_CAP_INFINITE	= 64;

class idRenderModelStatic;
class idImportOptions;
struct viewDef_t;

// our only drawing geometry type
struct srfTriangles_t
{
	srfTriangles_t() {}

	idBounds					bounds;					// for culling

	bool						generateNormals;		// create normals from geometry, instead of using explicit ones
	bool						tangentsCalculated;		// set when the vertex tangents have been calculated
	bool						perfectHull;			// true if there aren't any dangling edges
	bool						referencedVerts;		// if true the 'verts' are referenced and should not be freed
	bool						referencedIndexes;		// if true, indexes, silIndexes, mirrorVerts, and silEdges are
	// pointers into the original surface, and should not be freed
	// ---- TRACK T ( WP-T1 ) ----
	bool						particleQuads;			// set by Model_prt / R_ParticleDeform; sits in bool tail padding ( 0 bytes growth )
	// ---- END TRACK T ----
	// ---- WP-G1 ( Track G-Core ) ----
	bool						isAutoChunked;			// true when a >65k-vert material group was auto-chunked into <=65,535-vert chunks (sits in bool tail padding, 0 bytes growth)
	// ---- END WP-G1 ----
	// ---- WP-PPR0 ( Wave 3C ) ----
	mutable byte				pprPlanarityCache;		// bits [0..1] one-sided, [2..3] two-sided: 0 = unknown, 1 = planar, 2 = non-planar; fits in bool tail padding
	// ---- END WP-PPR0 ----

	int							numVerts;				// number of vertices
	// ---- WP-SFX1 (SFX-D6): sits in 4-byte padding hole at offset 36 before verts (0 bytes growth) ----
	byte						particleStripFrames;	// 0 = none, 2..255 = legacy 1xN GPU sprite strip
	// ---- END WP-SFX1 ----
	idDrawVert* 				verts;					// vertices, allocated with special allocator

	int							numIndexes;				// for shadows, this has both front and rear end caps and silhouette planes
	triIndex_t* 				indexes;				// indexes, allocated with special allocator

	triIndex_t* 				silIndexes;				// indexes changed to be the first vertex with same XYZ, ignoring normal and texcoords

	// RB begin
	idVec4*						mocVerts;				// idDrawVert has no w position
	unsigned int* 				mocIndexes;				// uint32 instead of uint16 for the Masked Software Occlusion Culling SIMD loading code
	// RB end

	int							numMirroredVerts;		// this many verts at the end of the vert list are tangent mirrors
	int* 						mirroredVerts;			// tri->mirroredVerts[0] is the mirror of tri->numVerts - tri->numMirroredVerts + 0

	int							numDupVerts;			// number of duplicate vertexes
	int* 						dupVerts;				// pairs of the number of the first vertex and the number of the duplicate vertex

	dominantTri_t* 				dominantTris;			// [numVerts] for deformed surface fast tangent calculation

	srfTriangles_t* 			ambientSurface;			// for light interactions, point back at the original surface that generated
	// the interaction, which we will get the ambientCache from

	srfTriangles_t* 			nextDeferredFree;		// chain of tris to free next frame

	// for deferred normal / tangent transformations by joints
	// the jointsInverted list / buffer object on md5WithJoints may be
	// shared by multiple srfTriangles_t
	idRenderModelStatic* 		staticModelWithJoints;

	// data in vertex object space, not directly readable by the CPU
	vertCacheHandle_t			indexCache;				// GL_INDEX_TYPE
	vertCacheHandle_t			ambientCache;			// idDrawVert
	int							staticBlockVertex;		// track F ( F7k ): the first vertex of this surface in its area's static block,
														// which its static indexes count from; 0 when it has a block of its own

	DISALLOW_COPY_AND_ASSIGN( srfTriangles_t );
};
static_assert( sizeof( void* ) != 8 || sizeof( srfTriangles_t ) == 176, "srfTriangles_t size must remain 176 bytes (WP-SFX1)" );

typedef idList<srfTriangles_t*, TAG_IDLIB_LIST_TRIANGLES> idTriList;

struct modelSurface_t
{
	int							id;
	const idMaterial* 			shader;
	srfTriangles_t* 			geometry;
};

struct rtSkinSurface_t
{
	const idMaterial*			shader = NULL;
	const idDrawVert*			verts = NULL;
	const triIndex_t*			indexes = NULL;
	int							numVerts = 0;
	int							numIndexes = 0;
	uint64						ambientCache = 0;
};

struct traceSurface_t
{
	const idMaterial*			shader;
	const idDrawVert*			verts;
	const triIndex_t*			indexes;
	int							numVerts;
	int							numIndexes;
	int							surfaceId;
	const srfTriangles_t*		geometry;
};

enum dynamicModel_t
{
	DM_STATIC,		// never creates a dynamic model
	DM_CACHED,		// once created, stays constant until the entity is updated (animating characters)
	DM_CONTINUOUS	// must be recreated for every single view (time dependent things like particles)
};

enum jointHandle_t
{
	INVALID_JOINT				= -1
};

class idMD5Joint
{
public:
	idMD5Joint()
	{
		parent = NULL;
	}
	idStr						name;
	const idMD5Joint* 			parent;
};


// the init methods may be called again on an already created model when
// a reloadModels is issued

class idRenderModel
{
public:
	virtual						~idRenderModel() {};
	int lastUseLoad = 0;

	// Loads static models only, dynamic models must be loaded by the modelManager
	virtual void				InitFromFile( const char* fileName, const idImportOptions* options ) = 0;

	// Supports reading/writing binary file formats
	virtual bool				LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp ) = 0;
	virtual void				WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp = NULL ) const = 0;
	virtual bool				SupportsBinaryModel() = 0;

	// RB begin
	virtual void				ExportOBJ( idFile* objFile, idFile* mtlFile, ID_TIME_T* _timeStamp = NULL ) = 0;
	// RB end

	// renderBump uses this to load the very high poly count models, skipping the
	// shadow and tangent generation, along with some surface cleanup to make it load faster
	virtual void				PartialInitFromFile( const char* fileName ) = 0;

	// this is used for dynamically created surfaces, which are assumed to not be reloadable.
	// It can be called again to clear out the surfaces of a dynamic model for regeneration.
	virtual void				InitEmpty( const char* name ) = 0;

	// dynamic model instantiations will be created with this
	// the geometry data will be owned by the model, and freed when it is freed
	// the geoemtry should be raw triangles, with no extra processing
	virtual void				AddSurface( modelSurface_t surface ) = 0;

	// cleans all the geometry and performs cross-surface processing
	// like shadow hulls
	// Creates the duplicated back side geometry for two sided, alpha tested, lit materials
	// This does not need to be called if none of the surfaces added with AddSurface require
	// light interaction, and all the triangles are already well formed.
	virtual void				FinishSurfaces( bool useMikktspace ) = 0;

	// frees all the data, but leaves the class around for dangling references,
	// which can regenerate the data with LoadModel()
	virtual void				PurgeModel() = 0;

	// resets any model information that needs to be reset on a same level load etc..
	// currently only implemented for liquids
	virtual void				Reset() = 0;

	// used for initial loads, reloadModel, and reloading the data of purged models
	// Upon exit, the model will absolutely be valid, but possibly as a default model
	virtual void				LoadModel() = 0;

	// internal use
	virtual bool				IsLoaded() = 0;
	virtual void				SetLevelLoadReferenced( bool referenced ) = 0;
	virtual bool				IsLevelLoadReferenced() = 0;

	// models that are already loaded at level start time
	// will still touch their data to make sure they
	// are kept loaded
	virtual void				TouchData() = 0;

	// uploads the static vertices and indices into the vertex cache.
	virtual void				CreateBuffers( nvrhi::ICommandList* commandList ) = 0;

	// dump any ambient caches on the model surfaces
	virtual void				FreeVertexCache() = 0;

	// returns the name of the model
	virtual const char*			Name() const = 0;

	// prints a detailed report on the model for printModel
	virtual void				Print() const = 0;

	// prints a single line report for listModels
	virtual void				List() const = 0;

	// reports the amount of memory (roughly) consumed by the model
	virtual int					Memory() const = 0;

	// for reloadModels
	virtual ID_TIME_T			Timestamp() const = 0;

	// RB: for checking if the modelDef has changed
	virtual ID_TIME_T			DeclTimestamp() const = 0;

	// RB: returns the name of the modelDef this model was loaded from
	virtual const char*			GetModelDefName() const = 0;

	// returns the number of surfaces
	virtual int					NumSurfaces() const = 0;

	// WP-E1 (Wave 2C): legacy model types (beams, MD3) reuse shader parms 8..11 for non-emissive parameters
	virtual bool				UsesLegacyModelParms() const
	{
		return false;
	}

	// NumBaseSurfaces will not count any overlays added to dynamic models
	virtual int					NumBaseSurfaces() const = 0;

	// get a pointer to a surface
	virtual const modelSurface_t* Surface( int surfaceNum ) const = 0;

	// Allocates surface triangles.
	// Allocates memory for srfTriangles_t::verts and srfTriangles_t::indexes
	// The allocated memory is not initialized.
	// srfTriangles_t::numVerts and srfTriangles_t::numIndexes are set to zero.
	virtual srfTriangles_t* 	AllocSurfaceTriangles( int numVerts, int numIndexes ) const = 0;

	// Frees surfaces triangles.
	virtual void				FreeSurfaceTriangles( srfTriangles_t* tris ) const = 0;

	// models of the form "_area*" may have a prelight shadow model associated with it
	virtual bool				IsStaticWorldModel() const = 0;
	virtual int					NumLods() const = 0;
	virtual idRenderModel*		Lod( int level ) = 0;
	virtual void				SetLod( int level, idRenderModel* model ) = 0;

	// models parsed from inside map files or dynamically created cannot be reloaded by
	// reloadmodels
	virtual bool				IsReloadable() const = 0;

	// md3, md5, particles, etc
	virtual dynamicModel_t		IsDynamicModel() const = 0;

	// if the load failed for any reason, this will return true
	virtual bool				IsDefaultModel() const = 0;

	// dynamic models should return a fast, conservative approximation
	// static models should usually return the exact value
	virtual idBounds			Bounds( const struct renderEntity_s* ent = NULL ) const = 0;

	// returns value != 0.0f if the model requires the depth hack
	virtual float				DepthHack() const = 0;

	// returns a static model based on the definition and view
	// currently, this will be regenerated for every view, even though
	// some models, like character meshes, could be used for multiple (mirror)
	// views in a frame, or may stay static for multiple frames (corpses)
	// The renderer will delete the returned dynamic model the next view
	// This isn't const, because it may need to reload a purged model if it
	// wasn't precached correctly.
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel ) = 0;

	// Returns the number of joints or 0 if the model is not an MD5
	virtual int					NumJoints() const = 0;

	// Returns the MD5 joints or NULL if the model is not an MD5
	virtual const idMD5Joint* 	GetJoints() const = 0;

	// Returns the handle for the joint with the given name.
	virtual jointHandle_t		GetJointHandle( const char* name ) const = 0;

	// Returns the name for the joint with the given handle.
	virtual const char* 		GetJointName( jointHandle_t handle ) const = 0;

	// Returns the default animation pose or NULL if the model is not an MD5.
	virtual const idJointQuat* 	GetDefaultPose() const = 0;

	// Returns number of the joint nearest to the given triangle.
	virtual int					NearestJoint( int surfaceNum, int a, int c, int b ) const = 0;

	// Unified RT skeletal skinning archetype accessors (MD5 + rigged glTF)
	virtual int					NumRtSkinSurfaces() const { return 0; }
	virtual bool				GetRtSkinSurface( int index, rtSkinSurface_t& out ) const { ( void )index; ( void )out; return false; }
	virtual const idJointMat*	GetInvertedDefaultPose() const { return NULL; }

	// WP-SK2 (G-2 / O2-5): zero-RTTI static model accessor & unified pre-skin/RT model identity
	virtual class idRenderModelStatic*			AsStaticModel() { return NULL; }
	virtual const class idRenderModelStatic*	AsStaticModel() const { return NULL; }
	virtual bool								GetPreSkinIdentity( uint32& outModelId, uint32& outGeomGen ) const
	{
		( void )outModelId;
		( void )outGeomGen;
		return false;
	}

	// WP-CQ3: surface-aware render-model line tracing & posed local bounds accessors
	virtual bool				TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const
	{
		( void )surfaceNum;
		( void )ent;
		outLocalBounds.Clear();
		return false;
	}
	virtual int					NumTraceSurfaces() const { return 0; }
	virtual bool				GetTraceSurface( int surfaceNum, traceSurface_t& out ) const
	{
		( void )surfaceNum;
		( void )out;
		return false;
	}

	// if false, the model doesn't need to be linked into the world, because it
	// can't contribute visually -- triggers, etc
	virtual bool				ModelHasDrawingSurfaces() const
	{
		return true;
	};

	// if false, the model doesn't generate interactions with lights
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return true;
	};

	// if false, the model doesn't need to be added to the view unless it is
	// directly visible, because it can't cast shadows into the view
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return true;
	};

	// returns true if the model has any explicit occluder surfaces
	virtual bool				ModelHasOccluderSurfaces() const
	{
		return false;
	};

	// returns true if the model has any shadow-proxy surfaces (or unknown for non-static subclasses)
	virtual bool				ModelHasShadowProxySurfaces() const
	{
		return true;
	};
};

#endif /* !__MODEL_H__ */
