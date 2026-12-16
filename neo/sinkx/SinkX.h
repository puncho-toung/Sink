/*
===========================================================================

SinkX Deterministic Physics Engine
Public simulation world interface (M1-0 + SXR-21/26 declarations).

===========================================================================
*/

#ifndef __SINKX_H__
#define __SINKX_H__

#include "SinkX_records.h"

struct sxWorldImpl_t;

// Construct M1 harness default settings (M1-0 §2).
sxSettings_t	SX_DefaultSettings();

// Validate settings constraints and checked byte/capacity products before Init.
bool			SX_ValidateSettings( const sxSettings_t& settings );

/*
================================================
idSinkXWorld
Noncopyable deterministic physics world facade implemented by M1-J.
================================================
*/
class idSinkXWorld
{
public:
					idSinkXWorld();
					~idSinkXWorld();

					idSinkXWorld( const idSinkXWorld& ) = delete;
	idSinkXWorld&	operator=( const idSinkXWorld& ) = delete;

	sxStatus_t				Init( const sxSettings_t& settings );
	void					Shutdown();
	sxStatus_t				SetExecution( const sxExecution_t& execution );

	uint32					RegisterHull( const sxHull_t& hull );
	uint32					RegisterShape( const sxShape_t& shape );
	sxStatus_t				RegisterMaterial( const sxMaterial_t& value, uint32& id );
	sxStatus_t				SetMaterialPair( const sxMaterialOverride_t& value );
	sxStatus_t				RegisterWorldPieces( const sxWorldPiece_t* pieces, uint32 count, uint32* outFirstId = NULL );

	sxBodyHandle_t			CreateBody( const sxBodyDef_t& def );
	sxStatus_t				DestroyBody( sxBodyHandle_t h );
	sxStatus_t				Teleport( sxBodyHandle_t h, const sxPose_t& pose );
	sxStatus_t				SetVelocity( sxBodyHandle_t h, const sxVelocity_t& velocity );
	sxStatus_t				ApplyImpulse( sxBodyHandle_t h, const idVec3& worldPoint, const idVec3& impulse );
	sxStatus_t				Wake( sxBodyHandle_t h );
	sxStatus_t				SetKinematicTarget( sxBodyHandle_t h, const sxPose_t& pose );

	sxStatus_t				Step();
	sxStatus_t				Step( const sxStepHoldView_t& view );

	sxStatus_t				GetPose( sxBodyHandle_t h, sxPose_t& out ) const;
	sxStatus_t				GetVelocity( sxBodyHandle_t h, sxVelocity_t& out ) const;
	sxStatus_t				IsAsleep( sxBodyHandle_t h, bool& out ) const;
	sxStatus_t				GetContacts( sxBodyHandle_t h, sxContactInfo_t* out, uint32 capacity, uint32& required ) const;

	uint32					NumEvents() const;
	sxStatus_t				GetEvent( uint32 index, sxEvent_t& out ) const;

	sxStatus_t				Save( sxWriter_t& out ) const;
	sxStatus_t				Load( sxReader_t& in );
	uint64					StateHash() const;

	const sxStats_t&			GetStats() const;
	sxStatus_t				LastStatus() const;
	const sxBoundaryReport_t&	LastBoundaryReport() const;

private:
	sxWorldImpl_t*	impl;
};

static_assert( sizeof( idSinkXWorld ) == 8, "idSinkXWorld ABI size" );
static_assert( std::is_standard_layout<idSinkXWorld>::value, "idSinkXWorld standard layout" );

#endif /* !__SINKX_H__ */
