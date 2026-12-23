/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2022 Harrie van Ginneken
Copyright (C) 2022-2026 Robert Beckebans & Unified Renderer contributors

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

#pragma once
#include "Model_local.h"

class idRenderModelGLTF : public idRenderModelStatic
{
public:
	idRenderModelGLTF();
	virtual						~idRenderModelGLTF() override;

	virtual void				InitFromFile( const char* fileName, const idImportOptions* options ) override;
	virtual bool				LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp ) override;
	virtual void				WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp = NULL ) const override;
	virtual bool				WriteBinaryModelWithLength( idFile* file, ID_TIME_T sourceTimeStamp, uint64 sourceLength ) const override;
	virtual dynamicModel_t		IsDynamicModel() const override;
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const override;
	virtual void				Print() const override;
	virtual void				List() const override;
	virtual void				TouchData() override;
	virtual void				PurgeModel() override;
	virtual void				LoadModel() override;
	virtual int					Memory() const override;
	virtual idRenderModel*		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel ) override;
	virtual int					NumJoints() const override;
	virtual const idMD5Joint*	GetJoints() const override;
	virtual jointHandle_t		GetJointHandle( const char* name ) const override;
	virtual const char*			GetJointName( jointHandle_t handle ) const override;
	virtual const idJointQuat*	GetDefaultPose() const override;
	virtual int					NearestJoint( int surfaceNum, int a, int b, int c ) const override;
	virtual int					NumRtSkinSurfaces() const override;
	virtual bool				GetRtSkinSurface( int index, rtSkinSurface_t& out ) const override;
	virtual bool				TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const override;
	virtual int					NumTraceSurfaces() const override;
	virtual bool				GetTraceSurface( int surfaceNum, traceSurface_t& out ) const override;
	virtual bool				SupportsBinaryModel() override
	{
		return true;
	}

	static idFile_Memory*		GetAnimBin( const idStr& animName, const ID_TIME_T sourceTimeStamp, const idImportOptions* options, const idRenderModel* skeletonModel = NULL );
	static ID_TIME_T			GetSourceTimestamp( const char* gltfPath );

	void						SetRequestedNameAndSource( const char* requestedName, const char* resolvedSourcePath )
	{
		name = requestedName;
		resolvedGltfSource = resolvedSourcePath;
	}

	const idStr&				GetResolvedGltfSource() const
	{
		return resolvedGltfSource;
	}

	int							GetRootID() const
	{
		return rootID;
	}

	virtual const idJointMat*	GetInvertedDefaultPose() const override
	{
		return ( !purged && model_state != DM_STATIC && invertedDefaultPose.Num() > 0 ) ? invertedDefaultPose.Ptr() : NULL;
	}

	float						GetMaxJointVertDist() const
	{
		return maxJointVertDist;
	}

	const idStr&				GetCommandLine() const
	{
		return commandLine;
	}

	// Index corresponds to surf->id (surface index); maxDist is exact unpadded joint-local distance
	// (callers such as WP-CQ3 TraceSurfaceBounds add any desired float slack).
	const surfaceSkinBounds_t*	GetSurfaceSkinBounds( int index ) const
	{
		return ( !purged && index >= 0 && index < surfaceSkinBounds.Num() ) ? &surfaceSkinBounds[index] : NULL;
	}
	int							NumSurfaceSkinBounds() const
	{
		return purged ? 0 : surfaceSkinBounds.Num();
	}

private:
	void						ClearGLTFData();
	void						BuildSurfaceSkinBounds();
	bool						LoadUbcBglbModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp );
	void						UpdateSurface( const struct renderEntity_s* ent, const idBounds& jointBounds, const idJointMat* entJointsInverted, modelSurface_t* surf, const modelSurface_t& sourceSurf );
	void						DrawJoints( const struct renderEntity_s* ent, const viewDef_t* view );

	int							rootID;
	bool						hasAnimations;
	float						maxJointVertDist;
	dynamicModel_t				model_state;
	idStr						rootName;
	idStr						gltfFileName;
	idStr						resolvedGltfSource;
	idStr						commandLine;

	idSlabOrList<idMD5Joint, TAG_MODEL>		md5joints;
	idSlabOrList<idJointQuat, TAG_MODEL>	defaultPose;
	idSlabOrList<idJointMat, TAG_MODEL>		invertedDefaultPose;
	idSlabOrList<surfaceSkinBounds_t, TAG_MODEL>	surfaceSkinBounds;

	// WP-BC3: placement-new'd arrays living in the aligned tail of binaryTriPool (freed by idRenderModelStatic::PurgeModel)
	idMD5Joint*					binaryGltfJointsPool;
	int							binaryGltfJointsPoolCount;
	surfaceSkinBounds_t*		binaryGltfSkinBoundsPool;
	int							binaryGltfSkinBoundsPoolCount;
};
