/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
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

#include "precompiled.h"
#pragma hdrstop

#include "BindingCache.h"
#include "RenderCommon.h"
#include "RenderBackend.h"

static const int BINDING_SET_KEEP_FRAMES = 600;
static const int BINDING_SET_SWEEP = 64;		// entries EndFrame looks at

BindingCache::BindingCache()
	: device( nullptr )
	, bindingSets()
	, bindingHash()
#ifdef _DEBUG
	, ownerThreadId( 0 )
#endif
	, frame( 0 )
	, sweep( 0 )
	, numMade( 0 )
	, numDropped( 0 )
{
	bindingSets.SetGranularity( 1024 );
}

#ifdef _DEBUG
void BindingCache::AssertOwnerThread() const
{
	const uintptr_t tid = Sys_GetCurrentThreadID();
	if( ownerThreadId == 0 )
	{
		ownerThreadId = tid;
	}
	else
	{
		assert( ownerThreadId == tid );
	}
}
#endif

void BindingCache::Init( nvrhi::IDevice* _device )
{
	device = _device;
}

// single-threaded backend lookup; -1 where there is none
int BindingCache::FindIndex( const nvrhi::BindingSetDesc& desc, nvrhi::IBindingLayout* layout, int key )
{
	for( int i = bindingHash.First( key ); i != -1; i = bindingHash.Next( i ) )
	{
		bindingSetEntry_t& entry = bindingSets[i];
		// with push constants two layout types can share one desc: a set built for the other layout fails NVRHI's
		// validation ("does not match the layout")
		if( entry.key == key && entry.set->getLayout() == layout && *entry.set->getDesc() == desc )
		{
			entry.lastFrame = frame;
			return i;
		}
	}
	return -1;
}

nvrhi::BindingSetHandle BindingCache::GetCachedBindingSet( const nvrhi::BindingSetDesc& desc, nvrhi::IBindingLayout* layout )
{
	AssertOwnerThread();

	size_t hash = 0;
	nvrhi::hash_combine( hash, desc );
	nvrhi::hash_combine( hash, layout );
	const int key = ( int )hash;

	nvrhi::BindingSetHandle result = nullptr;
	const int index = FindIndex( desc, layout, key );
	if( index != -1 )
	{
		result = bindingSets[index].set;
	}

	if( result )
	{
		assert( result->getDesc() && *result->getDesc() == desc && result->getLayout() == layout );
	}

	return result;
}

nvrhi::BindingSetHandle BindingCache::GetOrCreateBindingSet( const nvrhi::BindingSetDesc& desc, nvrhi::IBindingLayout* layout )
{
	AssertOwnerThread();

	size_t hash = 0;
	nvrhi::hash_combine( hash, desc );
	nvrhi::hash_combine( hash, layout );
	const int key = ( int )hash;

	nvrhi::BindingSetHandle result = nullptr;
	const int index = FindIndex( desc, layout, key );
	if( index != -1 )
	{
		result = bindingSets[index].set;
	}

	if( !result )
	{
		nvrhi::BindingSetHandle created = device->createBindingSet( desc, layout );
		if( !created )
		{
			return nullptr;
		}

		result = created;
		const bindingSetEntry_t entry = { created, key, frame };
		const int entryIndex = bindingSets.Append( entry );
		numMade++;
		if( bindingSets.Num() > bindingHash.GetHashSize() )
		{
			const int newSize = bindingHash.GetHashSize() * 2;
			bindingHash.Clear( newSize, newSize );
			for( int i = 0; i < bindingSets.Num(); i++ )
			{
				bindingHash.Add( bindingSets[i].key, i );
			}
		}
		else
		{
			bindingHash.Add( key, entryIndex );
		}
	}

	if( result )
	{
		assert( result->getDesc() && *result->getDesc() == desc && result->getLayout() == layout );
	}

	return result;
}

void BindingCache::Clear()
{
	for( int i = 0; i < bindingSets.Num(); i++ )
	{
		bindingSets[i].set.Reset();
	}
	bindingSets.Clear();
	bindingHash.Clear();
#ifdef _DEBUG
	ownerThreadId = 0;
#endif
	sweep = 0;
	numMade = 0;
	numDropped = 0;
}

static bool BindingSetReferencesResource( const nvrhi::IBindingSet* set, const nvrhi::IResource* resource )
{
	if( set == nullptr || resource == nullptr )
	{
		return false;
	}
	const nvrhi::BindingSetDesc* desc = set->getDesc();
	if( desc == nullptr )
	{
		return false;
	}
	for( const nvrhi::BindingSetItem& item : desc->bindings )
	{
		if( item.resourceHandle == resource )
		{
			return true;
		}
	}
	return false;
}

// WP-RR7 (R-12): targeted eviction of only binding sets referencing a released GPU resource,
// avoiding global cache flushes on idle pass teardown.
int BindingCache::EraseReferencing( nvrhi::IResource* resource )
{
	if( resource == nullptr )
	{
		return 0;
	}
	AssertOwnerThread();

	int erased = 0;
	for( int i = 0; i < bindingSets.Num(); )
	{
		if( !BindingSetReferencesResource( bindingSets[i].set.Get(), resource ) )
		{
			i++;
			continue;
		}
		const int last = bindingSets.Num() - 1;
		bindingHash.Remove( bindingSets[i].key, i );
		if( i != last )
		{
			bindingHash.Remove( bindingSets[last].key, last );
			bindingSets[i] = bindingSets[last];
			bindingHash.Add( bindingSets[i].key, i );
		}
		bindingSets[last].set.Reset();
		bindingSets.SetNum( last );
		numDropped++;
		erased++;
	}
	if( sweep >= bindingSets.Num() )
	{
		sweep = 0;
	}

	if( this == &backEnd.bindingCache )
	{
		bool clearedActive = false;
		for( int i = 0; i < backEnd.currentBindingSets.Num(); i++ )
		{
			if( BindingSetReferencesResource( backEnd.currentBindingSets[i].Get(), resource ) )
			{
				backEnd.currentBindingSets[i] = nullptr;
				clearedActive = true;
			}
		}
		if( clearedActive )
		{
			backEnd.prevBindingLayoutType = -1;
		}
	}

	return erased;
}

int BindingCache::Num()
{
	AssertOwnerThread();
	return bindingSets.Num();
}

void BindingCache::EndFrame()
{
	AssertOwnerThread();
	frame++;
	for( int i = 0; i < BINDING_SET_SWEEP && bindingSets.Num() > 0; i++ )
	{
		if( sweep >= bindingSets.Num() )
		{
			sweep = 0;
		}
		if( frame - bindingSets[sweep].lastFrame <= BINDING_SET_KEEP_FRAMES )
		{
			sweep++;
			continue;
		}
		// the last entry takes its place, and is looked at next. A command list in flight holds its own reference
		const int last = bindingSets.Num() - 1;
		bindingHash.Remove( bindingSets[sweep].key, sweep );
		if( sweep != last )
		{
			bindingHash.Remove( bindingSets[last].key, last );
			bindingSets[sweep] = bindingSets[last];
			bindingHash.Add( bindingSets[sweep].key, sweep );
		}
		bindingSets[last].set.Reset();
		bindingSets.SetNum( last );
		numDropped++;
	}
}

void BindingCache::GetStats( int& numSets, int& numBuckets, int& made, int& dropped ) const
{
	numSets = bindingSets.Num();
	numBuckets = bindingHash.GetHashSize();
	made = numMade;
	dropped = numDropped;
}

void SamplerCache::Init( nvrhi::IDevice* _device )
{
	device = _device;
}

void SamplerCache::Clear()
{
	mutex.Lock();
	samplers.Clear();
	samplerHash.Clear();
	mutex.Unlock();
}

nvrhi::SamplerHandle SamplerCache::GetOrCreateSampler( nvrhi::SamplerDesc desc )
{
#if 1
	size_t hash = std::hash<nvrhi::SamplerDesc> {}( desc );

	mutex.Lock();

	nvrhi::SamplerHandle result = nullptr;
	for( int i = samplerHash.First( hash ); i != -1; i = samplerHash.Next( i ) )
	{
		nvrhi::SamplerHandle sampler = samplers[i];
		if( sampler->getDesc() == desc )
		{
			result = sampler;
			break;
		}
	}

	mutex.Unlock();

	if( !result )
	{
		mutex.Lock();

		result = device->createSampler( desc );

		int entryIndex = samplers.Append( result );
		samplerHash.Add( hash, entryIndex );

		mutex.Unlock();
	}

	if( result )
	{
		assert( result->getDesc() == desc );
	}

	return result;
#else
	return device->createSampler( desc );
#endif
}
