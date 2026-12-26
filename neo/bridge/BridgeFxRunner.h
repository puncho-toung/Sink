/*
===========================================================================
Sink Render Bridge (SRB) - Standalone idDeclFX Runner
Executes idDeclFX actions directly against idRenderWorld without idGameLocal.
===========================================================================
*/
#ifndef BRIDGE_FX_RUNNER_H
#define BRIDGE_FX_RUNNER_H

#include "../renderer/RenderWorld.h"
#include "../framework/DeclFX.h"

class idJointMat;
class idRenderModel;

bool SRB_BuildDefaultPoseJoints( const idRenderModel* mdl, idJointMat*& outJoints, int& outNumJoints );
typedef void ( *srbPrepareModelFn )( idRenderModel* model, void* userData );

class idBridgeFxInstance
{
public:
	idBridgeFxInstance();
	~idBridgeFxInstance();

	void SetModelPrepareCallback( srbPrepareModelFn fn, void* userData );
	void Setup( idRenderWorld* world, const char* fxDeclName, const idVec3& origin, const idMat3& axis, int startTimeMs );
	void SetTransform( const idVec3& origin, const idMat3& axis );
	void Trigger( int timeMs );
	void Tick( int timeMs );
	void OnDeclReloaded( const idDeclFX* reloadedDecl, int currentTimeMs );
	void CleanUp();

	const idDeclFX* GetDecl() const { return fxEffect; }
	const idStr&    GetFxName() const { return fxName; }

private:
	struct LocalAction
	{
		renderLight_t  renderLight;
		qhandle_t      lightDefHandle;
		renderEntity_t renderEntity;
		qhandle_t      modelDefHandle;
		idJointMat*    defaultJoints;
		int            numDefaultJoints;
		float          delay;
		int            start;
		bool           decalDropped;
	};

	void ApplyFade( const idFXSingleAction& fxaction, LocalAction& laction, int timeMs, int actualStart );
	void StepAt( int timeMs );

	idRenderWorld*       renderWorld;
	const idDeclFX*      fxEffect;
	idStr                fxName;
	idVec3               origin;
	idMat3               axis;
	int                  startedTimeMs;
	int                  lastTickMs;
	idRandom             rng;
	idList<LocalAction>  actions;
	srbPrepareModelFn    prepareModelFn;
	void*                prepareModelUser;
};

#endif /* BRIDGE_FX_RUNNER_H */
