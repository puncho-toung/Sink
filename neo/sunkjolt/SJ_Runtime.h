#ifndef SJ_RUNTIME_H
#define SJ_RUNTIME_H

#include <Jolt/Jolt.h>
#include <Jolt/Core/FPFlushDenormals.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <atomic>
#include <cmath>
#include <memory>

#ifndef JPH_CROSS_PLATFORM_DETERMINISTIC
#error The library and all sunkJolt translation units must use deterministic Jolt.
#endif

constexpr float SJ_METERS = 0.0254f;
constexpr float SJ_KG = 0.45359237f;
constexpr float SJ_RADIUS = 0.002f;
constexpr JPH::ObjectLayer SJ_STATIC = 0, SJ_MOVING = 1, SJ_PRESCRIBED = 2;

inline bool SJ_ValidRate( float hz )
{
	return hz > 0.0f && std::isfinite( hz ) && std::isfinite( 1.0f / hz ) && 1.0f / hz > 0.0f;
}

class idSJFloatScope
{
public:
	idSJFloatScope() noexcept;
	~idSJFloatScope() noexcept;
	idSJFloatScope( const idSJFloatScope& ) = delete;
	idSJFloatScope& operator=( const idSJFloatScope& ) = delete;
	static bool Valid();

private:
#ifdef JPH_USE_SSE
	unsigned int saved;
#else
	JPH::FPFlushDenormals flush;
#endif
};

struct sjLlcAffinity_t;

// Jolt registration and job resources are process-wide. Worlds must finish
// before Shutdown. Concurrency includes the thread entering Update.
class idSJRuntime
{
public:
	idSJRuntime();
	~idSJRuntime();
	idSJRuntime( const idSJRuntime& ) = delete;
	idSJRuntime& operator=( const idSJRuntime& ) = delete;
	bool Init( int concurrency, unsigned maxBodies = 8192U );
	bool Shutdown();
	JPH::JobSystemThreadPool* Jobs() const { return jobs; }
	JPH::TempAllocatorImpl* Temp() const { return temp; }
	const sjLlcAffinity_t* LlcAffinity() const { return llcAffinity.get(); }
	int WorkersStarted() const { return started.load(); }
	int WorkersExited() const { return exited.load(); }

private:
	JPH::JobSystemThreadPool*			jobs = nullptr;
	JPH::TempAllocatorImpl*				temp = nullptr;
	std::unique_ptr<sjLlcAffinity_t>	llcAffinity;
	std::atomic<int>					started{ 0 }, exited{ 0 }, faults{ 0 };
};

class idSJWorld final : private JPH::BroadPhaseLayerInterface, private JPH::ObjectVsBroadPhaseLayerFilter,
	private JPH::ObjectLayerPairFilter
{
public:
	bool Init( const idSJRuntime& runtime, unsigned maxBodies = 8192, bool usePrescribedLayer = false );
	// At 60 Hz update twice. At 120 Hz update once.
	bool Step( idSJRuntime& runtime, float hz );
	bool HasPrescribedLayer() const { return numLayers == 3; }
	JPH::PhysicsSystem physics;
	JPH::EPhysicsUpdateError updateError = JPH::EPhysicsUpdateError::None;

private:
	bool initialized = false;
	JPH::uint numLayers = 2;
	JPH::uint GetNumBroadPhaseLayers() const override { return numLayers; }
	JPH::BroadPhaseLayer GetBroadPhaseLayer( JPH::ObjectLayer layer ) const override
	{
		if( layer == SJ_PRESCRIBED && numLayers < 3 )
		{
			return JPH::BroadPhaseLayer( 0 );
		}
		return JPH::BroadPhaseLayer( static_cast<JPH::uint8>( layer ) );
	}
#if defined( JPH_EXTERNAL_PROFILE ) || defined( JPH_PROFILE_ENABLED )
	const char* GetBroadPhaseLayerName( JPH::BroadPhaseLayer layer ) const override
	{
		return layer == JPH::BroadPhaseLayer( 0 ) ? "Static" : ( layer == JPH::BroadPhaseLayer( 1 ) ? "Moving" : "Prescribed" );
	}
#endif
	bool ShouldCollide( JPH::ObjectLayer a, JPH::ObjectLayer b ) const override
	{
		return a == SJ_MOVING || b == SJ_MOVING;
	}
	bool ShouldCollide( JPH::ObjectLayer a, JPH::BroadPhaseLayer b ) const override
	{
		return a == SJ_MOVING || b == JPH::BroadPhaseLayer( 1 );
	}
};

bool SJ_ProbeWorld( idSJRuntime& runtime, struct sjProbe_t& out );
void SJ_ApplyBodySettings( JPH::BodyCreationSettings& settings );

#endif
