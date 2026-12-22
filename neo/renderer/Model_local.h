/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012-2021 Robert Beckebans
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

#ifndef __MODEL_LOCAL_H__
#define __MODEL_LOCAL_H__

#include <cmath>

/*
===============================================================================

	Static model

===============================================================================
*/

class idJointMat;
struct deformInfo_t;
struct objModel_t;		// RB: Wavefront OBJ support

class idRenderModelStatic : public idRenderModel
{
public:
	// the inherited public interface
	static idRenderModel* 		Alloc();

	idRenderModelStatic();
	virtual						~idRenderModelStatic();

	virtual void				InitFromFile( const char* fileName, const idImportOptions* options );
	virtual bool				LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp );
	virtual void				WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp = NULL ) const;
	virtual bool				SupportsBinaryModel()
	{
		return true;
	}

	// RB begin
	virtual void				ExportOBJ( idFile* objFile, idFile* mtlFile, ID_TIME_T* _timeStamp = NULL );
	// RB end

	virtual void				PartialInitFromFile( const char* fileName );
	virtual void				PurgeModel();
	virtual void				Reset() {};
	virtual void				LoadModel();
	virtual bool				IsLoaded();
	virtual void				SetLevelLoadReferenced( bool referenced );
	virtual bool				IsLevelLoadReferenced();
	virtual void				TouchData();
	virtual void				CreateBuffers( nvrhi::ICommandList* commandList );
	virtual void				InitEmpty( const char* name );
	virtual void				AddSurface( modelSurface_t surface );
	virtual void				FinishSurfaces( bool useMikktspace );
	virtual void				FreeVertexCache();
	virtual const char* 		Name() const;
	virtual void				Print() const;
	virtual void				List() const;
	virtual int					Memory() const;
	virtual ID_TIME_T			Timestamp() const;
	virtual ID_TIME_T			DeclTimestamp() const;	// RB
	virtual const char*			GetModelDefName() const;
	virtual int					NumSurfaces() const;
	virtual int					NumBaseSurfaces() const;
	virtual const modelSurface_t* Surface( int surfaceNum ) const;
	virtual srfTriangles_t* 	AllocSurfaceTriangles( int numVerts, int numIndexes ) const;
	virtual void				FreeSurfaceTriangles( srfTriangles_t* tris ) const;
	virtual bool				IsStaticWorldModel() const;
	virtual int					NumLods() const;
	virtual idRenderModel*		Lod( int level );
	virtual void				SetLod( int level, idRenderModel* model );
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual bool				IsDefaultModel() const;
	virtual bool				IsReloadable() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual int					NumJoints() const;
	virtual const idMD5Joint* 	GetJoints() const;
	virtual jointHandle_t		GetJointHandle( const char* name ) const;
	virtual const char* 		GetJointName( jointHandle_t handle ) const;
	virtual const idJointQuat* 	GetDefaultPose() const;
	virtual int					NearestJoint( int surfaceNum, int a, int b, int c ) const;
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;
	virtual float				DepthHack() const;

	virtual bool				ModelHasDrawingSurfaces() const
	{
		return hasDrawingSurfaces;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return hasInteractingSurfaces;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return hasShadowCastingSurfaces;
	};
	virtual bool				ModelHasOccluderSurfaces() const
	{
		return hasOccluderSurfaces;
	};
	virtual bool				ModelHasShadowProxySurfaces() const
	{
		return hasShadowProxySurfaces;
	};
	void						SetHasShadowProxySurfaces( bool has )
	{
		hasShadowProxySurfaces = has;
	}
	void						SetStaticWorldModel( bool isStatic )
	{
		isStaticWorldModel = isStatic;
	}
	void						SetUbcProcModelData( const idBounds& inBounds, ID_TIME_T inTimeStamp,
													 bool inStaticWorld, bool inDraw, bool inInteract,
													 bool inShadow, bool inOccluder, bool inShadowProxy,
													 bool inReferencedSurfaces )
	{
		bounds = inBounds;
		timeStamp = inTimeStamp;
		isStaticWorldModel = inStaticWorld;
		hasDrawingSurfaces = inDraw;
		hasInteractingSurfaces = inInteract;
		hasShadowCastingSurfaces = inShadow;
		hasOccluderSurfaces = inOccluder;
		hasShadowProxySurfaces = inShadowProxy;
		referencedSurfaces = inReferencedSurfaces;
		purged = false;
	}

	void						MakeDefaultModel();

	bool						LoadASE( const char* fileName, ID_TIME_T* sourceTimeStamp );
	bool						LoadLWO( const char* fileName, ID_TIME_T* sourceTimeStamp );
	bool						LoadMA( const char* filename, ID_TIME_T* sourceTimeStamp );
	bool						LoadOBJ( const char* fileName, ID_TIME_T* sourceTimeStamp ); // RB

	bool						ConvertOBJToModelSurfaces( const objModel_t* obj ); // RB
	bool						ConvertASEToModelSurfaces( const struct aseModel_s* ase );
	bool						ConvertLWOToModelSurfaces( const struct st_lwObject* lwo );
	bool						ConvertMAToModelSurfaces( const struct maModel_s* ma );
	bool						ConvertGltfMeshToModelsurfaces( const gltfMesh* mesh );

	struct aseModel_s* 			ConvertLWOToASE( const struct st_lwObject* obj, const char* fileName );

	bool						DeleteSurfaceWithId( int id );
	void						DeleteSurfacesWithNegativeId();
	bool						FindSurfaceWithId( int id, int& surfaceNum ) const;

public:
	idList<modelSurface_t, TAG_MODEL>	surfaces;
	idBounds					bounds;
	int							overlaysAdded;

	// when an md5 is instantiated, the inverted joints array is stored to allow GPU skinning
	int							numInvertedJoints;
	idJointMat* 				jointsInverted;
	vertCacheHandle_t			jointsInvertedBuffer;

	// WP-F1: validated at LOD load/reload time when invertedDefaultPose is bitwise identical to base model (NEVER on idRenderModel base interface)
	bool						sharesRigWithBase = false;

	// WP-RTSSR (R1-02): frontend-assigned monotonic ID, purge generation, and cached pre-filter flag
	mutable uint64				ssrRtModelId;
	mutable uint32				ssrRtGeomGen;
	mutable bool				ssrRtCached;

protected:
	idRenderModel*			lodModels[3]; // manager owns siblings; never collision models
	int							lastModifiedFrame;
	int							lastArchivedFrame;

	idStr						name;
	bool						isStaticWorldModel;
	bool						defaulted;
	bool						purged;					// eventually we will have dynamic reloading
	bool						fastLoad;				// don't generate tangents and shadow data
	bool						reloadable;				// if not, reloadModels won't check timestamp
	bool						levelLoadReferenced;	// for determining if it needs to be freed
	bool						hasDrawingSurfaces;
	bool						hasInteractingSurfaces;
	bool						hasShadowCastingSurfaces;
	bool						hasOccluderSurfaces;
	bool						hasShadowProxySurfaces;
	bool						referencedSurfaces;		// WP-BC2: surfaces[i].geometry lives in bprocWorldOwned_t::triPool
	ID_TIME_T					timeStamp;
	ID_TIME_T					declTimeStamp;			// RB: only != 0 if initialized from modelDef
	idStr						declModelDefName;		// RB

	static idCVar				r_mergeModelSurfaces;	// combine model surfaces with the same material
	static idCVar				r_slopVertex;			// merge xyz coordinates this far apart
	static idCVar				r_slopTexCoord;			// merge texture coordinates this far apart
	static idCVar				r_slopNormal;			// merge normals that dot less than this
};

// the bounds FinishSurfaces gives a static model; also run by idRenderWorldLocal::ParseModel
// on a world area model's absolute vertices, before it moves them to the area's chunk origin
void R_BoundModelSurfaces( const modelSurface_t* surfaces, int numSurfaces, idBounds& bounds );

/*
===============================================================================

	WP-F2: Shared skinned surface bounds & canonical weight normalization

===============================================================================
*/

struct surfaceSkinBounds_t
{
	idList<byte, TAG_MODEL> joints;        // unique active joint indices (color2[k] > 0), sorted ascending
	float                   maxDist;       // max distance from active joint bind-pose origin to rest-pose dv.xyz
	idBounds                staticBounds;  // rest-pose vertex bounds
	bool                    untrusted;     // TSB_UNTRUSTED: WP-CQ3 falls back to whole-model bounds

	surfaceSkinBounds_t() : maxDist( 0.0f ), staticBounds( bounds_zero ), untrusted( true ) {}
	void Clear()
	{
		joints.Clear();
		maxDist = 0.0f;
		staticBounds.Zero();
		untrusted = true;
	}
};

// Enforces WP-F2 canonical 8-bit bone weight invariants on a single vertex:
// 1. Clamps active joint indices to [0, maxJoint] and zeroes color[k] whenever color2[k] == 0.
// 2. Merges duplicate active joint indices.
// 3. Sorts lanes strictly descending by weight (color2), breaking ties (w > 0) by ascending joint index (color),
//    with all zero-weight lanes last and color[k] == 0.
// 4. Guarantees exact sum color2[0..3] == 255 (fallback (j=0, w=255) if sum == 0).
// Returns true iff any byte of color[0..3] or color2[0..3] was modified.
ID_INLINE bool R_NormalizeSkinWeights( byte color[4], byte color2[4], int numJoints )
{
	const byte origColor[4] = { color[0], color[1], color[2], color[3] };
	const byte origWeight[4] = { color2[0], color2[1], color2[2], color2[3] };

	const int maxJoint = ( numJoints > 0 ) ? Min( numJoints - 1, 255 ) : 0;

	int j[4];
	int w[4];
	for( int k = 0; k < 4; k++ )
	{
		w[k] = color2[k];
		if( w[k] > 0 )
		{
			j[k] = ( color[k] > maxJoint ) ? maxJoint : ( int )color[k];
		}
		else
		{
			j[k] = 0;
		}
	}

	// Merge duplicate active joint indices before clamping/normalizing sum to 255
	for( int a = 0; a < 4; a++ )
	{
		if( w[a] <= 0 )
		{
			continue;
		}
		for( int b = a + 1; b < 4; b++ )
		{
			if( w[b] > 0 && j[b] == j[a] )
			{
				w[a] += w[b];
				w[b] = 0;
				j[b] = 0;
			}
		}
	}

	auto sortLanes = [&]()
	{
		for( int a = 0; a < 3; a++ )
		{
			for( int b = a + 1; b < 4; b++ )
			{
				const bool swapNeeded =
					( w[b] > w[a] ) ||
					( w[b] == w[a] && w[b] > 0 && j[b] < j[a] );
				if( swapNeeded )
				{
					SwapValues( w[a], w[b] );
					SwapValues( j[a], j[b] );
				}
			}
		}
		for( int k = 0; k < 4; k++ )
		{
			if( w[k] <= 0 )
			{
				w[k] = 0;
				j[k] = 0;
			}
		}
	};

	sortLanes();

	const int sum = w[0] + w[1] + w[2] + w[3];
	if( sum == 0 )
	{
		w[0] = 255;
		j[0] = 0;
		w[1] = w[2] = w[3] = 0;
		j[1] = j[2] = j[3] = 0;
	}
	else if( sum < 255 )
	{
		w[0] += ( 255 - sum );
		sortLanes();
	}
	else if( sum > 255 )
	{
		int excess = sum - 255;
		for( int k = 3; k >= 0 && excess > 0; k-- )
		{
			if( w[k] <= 0 )
			{
				continue;
			}
			const int take = Min( w[k], excess );
			w[k] -= take;
			excess -= take;
			if( w[k] == 0 )
			{
				j[k] = 0;
			}
		}
		sortLanes();
	}

	bool modified = false;
	for( int k = 0; k < 4; k++ )
	{
		color[k] = ( byte )j[k];
		color2[k] = ( byte )w[k];
		if( color[k] != origColor[k] || color2[k] != origWeight[k] )
		{
			modified = true;
		}
	}
	return modified;
}

ID_INLINE void R_BuildSurfaceSkinBounds( const idDrawVert* verts, int numVerts, const idJointMat* invertedDefaultPose, int numJoints, surfaceSkinBounds_t& out )
{
	out.Clear();
	if( verts == NULL || numVerts <= 0 || invertedDefaultPose == NULL || numJoints <= 0 || numJoints > 256 )
	{
		return;
	}

	bool jointMatFinite[256];
	for( int j = 0; j < numJoints; j++ )
	{
		const float* m = invertedDefaultPose[j].ToFloatPtr();
		bool ok = true;
		for( int c = 0; c < JOINTMAT_TYPESIZE; c++ )
		{
			if( !std::isfinite( m[c] ) )
			{
				ok = false;
				break;
			}
		}
		jointMatFinite[j] = ok;
	}

	bool jointUsed[256];
	memset( jointUsed, 0, sizeof( jointUsed ) );
	idBounds staticBounds;
	staticBounds.Clear();
	float maxDistSqr = 0.0f;

	for( int v = 0; v < numVerts; v++ )
	{
		const idDrawVert& dv = verts[v];
		if( !std::isfinite( dv.xyz.x ) || !std::isfinite( dv.xyz.y ) || !std::isfinite( dv.xyz.z ) )
		{
			out.Clear();
			return;
		}
		staticBounds.AddPoint( dv.xyz );

		int weightSum = 0;
		for( int k = 0; k < 4; k++ )
		{
			const int w = dv.color2[k];
			weightSum += w;
			if( w > 0 )
			{
				const int jIdx = dv.color[k];
				if( jIdx >= numJoints || !jointMatFinite[jIdx] )
				{
					out.Clear();
					return;
				}
				jointUsed[jIdx] = true;
				// Vertex position in joint bind space: exact for both rigid MD5 joints and scaled glTF IBMs
				const idVec3 localPos = invertedDefaultPose[jIdx] * idVec4( dv.xyz.x, dv.xyz.y, dv.xyz.z, 1.0f );
				const float dSqr = localPos.LengthSqr();
				if( !std::isfinite( dSqr ) )
				{
					out.Clear();
					return;
				}
				if( dSqr > maxDistSqr )
				{
					maxDistSqr = dSqr;
				}
			}
		}
		if( weightSum != 255 )
		{
			out.Clear();
			return;
		}
	}

	int activeCount = 0;
	for( int j = 0; j < numJoints; j++ )
	{
		if( jointUsed[j] )
		{
			activeCount++;
		}
	}
	if( activeCount == 0 )
	{
		out.Clear();
		return;
	}

	out.joints.SetGranularity( 1 );
	out.joints.SetNum( activeCount );
	int writeIdx = 0;
	for( int j = 0; j < numJoints; j++ )
	{
		if( jointUsed[j] )
		{
			out.joints[writeIdx++] = ( byte )j;
		}
	}

	out.staticBounds = staticBounds;
	out.maxDist = std::sqrt( maxDistSqr );
	out.untrusted = !std::isfinite( out.maxDist );
	if( out.untrusted )
	{
		out.Clear();
	}
}

// Dev-only WP-F2 audit helper implemented in Model_md5.cpp and invoked by ModelManager.cpp
#if !defined( DMAP ) && !defined( ID_RETAIL )
void R_AuditSkinnedSurfaceVerts( const char* modelName, int surfIdx, const idDrawVert* verts, int numVerts,
								 const idJointMat* invPose, const idJointMat* posedJoints, const idJointMat* skinMats,
								 int numJoints, const surfaceSkinBounds_t* ssb,
								 int& outVerts, int& outViolations, int& outUntrusted, int& maxLogRemaining );
#endif


#if !defined( DMAP )

/*
===============================================================================

	MD5 animated model

===============================================================================
*/

class idMD5Mesh
{
	friend class				idRenderModelMD5;
	friend class				idRenderModelGLTF;

public:
	idMD5Mesh();
	~idMD5Mesh();

	void						ParseMesh( idLexer& parser, int numJoints, const idJointMat* joints );

	int							NumVerts() const
	{
		return numVerts;
	}
	int							NumTris() const
	{
		return numTris;
	}

	void						UpdateSurface( const struct renderEntity_s* ent, const idJointMat* joints,
			const idJointMat* entJointsInverted, modelSurface_t* surf );
	void						CalculateBounds( const idJointMat* entJoints, idBounds& bounds ) const;
	int							NearestJoint( int a, int b, int c ) const;

private:
	const idMaterial* 			shader;				// material applied to mesh
	int							numVerts;			// number of vertices
	int							numTris;			// number of triangles
	byte* 						meshJoints;			// the joints used by this mesh
	int							numMeshJoints;		// number of mesh joints
	float						maxJointVertDist;	// maximum distance a vertex is separated from a joint
	deformInfo_t* 				deformInfo;			// used to create srfTriangles_t from base frames and new vertexes
	int							surfaceNum;			// number of the static surface created for this mesh
};

class idRenderModelMD5 : public idRenderModelStatic
{
	friend class				idRenderModelGLTF;
public:
	idRenderModelMD5();
	virtual						~idRenderModelMD5() override;

	void				InitFromFile( const char* fileName, const idImportOptions* options ) override;
	bool				LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp ) override;
	void				WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp = NULL ) const override;
	dynamicModel_t		IsDynamicModel() const override;
	idBounds			Bounds( const struct renderEntity_s* ent ) const override;
	void				Print() const override;
	void				List() const override;
	void				TouchData() override;
	void				PurgeModel() override;
	void				LoadModel() override;
	void				CreateBuffers( nvrhi::ICommandList* commandList ) override;
	int					Memory() const override;
	idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel ) override;
	int					NumJoints() const override;
	const idMD5Joint* 	GetJoints() const override;
	jointHandle_t		GetJointHandle( const char* name ) const override;
	const char* 		GetJointName( jointHandle_t handle ) const override;
	const idJointQuat* 	GetDefaultPose() const override;
	int					NearestJoint( int surfaceNum, int a, int b, int c ) const override;
	int					NumRtSkinSurfaces() const override;
	bool				GetRtSkinSurface( int index, rtSkinSurface_t& out ) const override;
	const idJointMat*	GetInvertedDefaultPose() const override;

	bool				SupportsBinaryModel() override
	{
		return true;
	}

	// Index corresponds to surf->id (mesh index); maxDist is exact unpadded joint-local distance
	// (callers such as WP-CQ3 TraceSurfaceBounds add any desired float slack).
	const surfaceSkinBounds_t*	GetSurfaceSkinBounds( int index ) const
	{
		return ( !purged && index >= 0 && index < surfaceSkinBounds.Num() ) ? &surfaceSkinBounds[index] : NULL;
	}
	int							NumSurfaceSkinBounds() const
	{
		return purged ? 0 : surfaceSkinBounds.Num();
	}

#if !defined( ID_RETAIL )
	void						AuditSkinnedInvariants( int& outSurfaces, int& outVerts, int& outViolations, int& outUntrusted, int& maxLogRemaining ) const;
#endif

	// RB begin
	void				ExportOBJ( idFile* objFile, idFile* mtlFile, ID_TIME_T* _timeStamp = NULL ) override;
	// RB end

private:
	idList<idMD5Joint, TAG_MODEL>	joints;
	idList<idJointQuat, TAG_MODEL>	defaultPose;
	idList<idJointMat, TAG_MODEL>	invertedDefaultPose;
	idList<idMD5Mesh, TAG_MODEL>	meshes;
	idList<surfaceSkinBounds_t, TAG_MODEL>	surfaceSkinBounds;

	void						ClearMD5Data();
	void						BuildSurfaceSkinBounds();
	void						DrawJoints( const renderEntity_t* ent, const viewDef_t* view ) const;
	void						ParseJoint( idLexer& parser, idMD5Joint* joint, idJointQuat* defaultPose );
};

/*
===============================================================================

	MD3 animated model

===============================================================================
*/

struct md3Header_s;
struct md3Surface_s;

class idRenderModelMD3 : public idRenderModelStatic
{
public:
	idRenderModelMD3();

	virtual void				InitFromFile( const char* fileName, const idImportOptions* options );
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;

	// WP-E1 (Wave 2C): MD3 reuses shader parms 8..11 for its own animation, not for the emissive dials
	virtual bool				UsesLegacyModelParms() const override { return true; }

private:
	int							index;			// model = tr.models[model->index]
	int							dataSize;		// just for listing purposes
	struct md3Header_s* 		md3;			// only if type == MOD_MESH
	int							numLods;
	idList<const idMaterial*>	shaders;		// DG: md3Shader_t::shaderIndex indexes into this array

	void						LerpMeshVertexes( srfTriangles_t* tri, const struct md3Surface_s* surf, const float backlerp, const int frame, const int oldframe ) const;
};

/*
===============================================================================

	Liquid model

===============================================================================
*/

class idRenderModelLiquid : public idRenderModelStatic
{
public:
	idRenderModelLiquid();

	virtual void				InitFromFile( const char* fileName, nvrhi::ICommandList* commandList, const idImportOptions* options );
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;
	virtual void				CreateBuffers( nvrhi::ICommandList* commandList );

	virtual void				Reset();
	void						IntersectBounds( const idBounds& bounds, float displacement );

private:
	modelSurface_t				GenerateSurface( float lerp );
	void						WaterDrop( int x, int y, float* page );
	void						Update();

	int							verts_x;
	int							verts_y;
	float						scale_x;
	float						scale_y;
	int							time;
	int							liquid_type;
	int							update_tics;
	int							seed;

	idRandom					random;

	const idMaterial* 			shader;
	deformInfo_t* 				deformInfo;		// used to create srfTriangles_t from base frames
	// and new vertexes

	float						density;
	float						drop_height;
	int							drop_radius;
	float						drop_delay;

	idList<float, TAG_MODEL>	pages;
	float* 						page1;
	float* 						page2;

	idList<idDrawVert, TAG_MODEL>	verts;

	int							nextDropTime;

};

/*
===============================================================================

	PRT model

===============================================================================
*/

class idRenderModelPrt : public idRenderModelStatic
{
public:
	idRenderModelPrt();

	virtual void				InitFromFile( const char* fileName, const idImportOptions* options );
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual void				TouchData();
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;
	virtual float				DepthHack() const;
	virtual int					Memory() const;

	// with the addModels2 arrangement we could have light accepting and
	// shadowing dynamic models, but the original game never did
	virtual bool				ModelHasDrawingSurfaces() const
	{
		return true;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return false;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return false;
	};

private:
	const idDeclParticle* 		particleSystem;
};

/*
===============================================================================

	Beam model

===============================================================================
*/

class idRenderModelBeam : public idRenderModelStatic
{
public:
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual bool				IsLoaded() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;

	// with the addModels2 arrangement we could have light accepting and
	// shadowing dynamic models, but the original game never did
	virtual bool				ModelHasDrawingSurfaces() const
	{
		return true;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return false;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return false;
	};

	// WP-E1 (Wave 2C): the beam builds its quads with the parms it needs, not the emissive dials
	virtual bool				UsesLegacyModelParms() const override { return true; }
};

/*
===============================================================================

	Beam model

===============================================================================
*/
#define MAX_TRAIL_PTS	20

struct Trail_t
{
	int							lastUpdateTime;
	int							duration;

	idVec3						pts[MAX_TRAIL_PTS];
	int							numPoints;
};

class idRenderModelTrail : public idRenderModelStatic
{
	idList<Trail_t, TAG_MODEL>	trails;
	int							numActive;
	idBounds					trailBounds;

public:
	idRenderModelTrail();

	virtual dynamicModel_t		IsDynamicModel() const;
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual bool				IsLoaded() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;

	// with the addModels2 arrangement we could have light accepting and
	// shadowing dynamic models, but the original game never did
	virtual bool				ModelHasDrawingSurfaces() const
	{
		return true;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return false;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return false;
	};

	int							NewTrail( idVec3 pt, int duration );
	void						UpdateTrail( int index, idVec3 pt );
	void						DrawTrail( int index, const struct renderEntity_s* ent, srfTriangles_t* tri, float globalAlpha );
};

/*
===============================================================================

	Lightning model

===============================================================================
*/

class idRenderModelLightning : public idRenderModelStatic
{
public:
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual bool				IsLoaded() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;

	// with the addModels2 arrangement we could have light accepting and
	// shadowing dynamic models, but the original game never did
	virtual bool				ModelHasDrawingSurfaces() const
	{
		return true;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return false;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return false;
	};
};

/*
================================================================================

	idRenderModelSprite

================================================================================
*/
class idRenderModelSprite : public idRenderModelStatic
{
public:
	virtual	dynamicModel_t		IsDynamicModel() const;
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual	bool				IsLoaded() const;
	virtual	idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual	idBounds			Bounds( const struct renderEntity_s* ent ) const;

	// with the addModels2 arrangement we could have light accepting and
	// shadowing dynamic models, but the original game never did
	virtual bool				ModelHasDrawingSurfaces() const
	{
		return true;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return false;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return false;
	};
};

#endif // #if !defined( DMAP )

#endif /* !__MODEL_LOCAL_H__ */
