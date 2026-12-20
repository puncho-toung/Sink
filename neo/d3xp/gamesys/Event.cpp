/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012 Robert Beckebans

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
/*
sys_event.cpp

Event are used for scheduling tasks and for linking script commands.

*/

#include "precompiled.h"
#pragma hdrstop

#include <algorithm>

#include "../Game_local.h"

#define MAX_EVENTSPERFRAME			MAX_EVENTS	//puncho - R1.1: a pass may dispatch the whole pool; the strict > refuses callback 16385
//#define CREATE_EVENT_CODE

/***********************************************************************

  idEventDef

***********************************************************************/

idEventDef* idEventDef::eventDefList[MAX_EVENTS];
int idEventDef::numEventDefs = 0;

static bool eventError = false;
static char eventErrorMsg[ 128 ];

//puncho start - map scripts on clients (P1-I2)
// The events a client-side script thread may call (idThread::clientRestricted). Script binds events by name, and one
// name can be defined in several files ("On" is a light, a speaker and an env probe), so the flag is kept by name in
// this one list and every definition reads it in its constructor. Everything else is skipped on a restricted thread:
// entity events and the sys events that change the world (trigger, spawn, remove, radiusDamage, setcvar).
static const char* const clientSafeEvents[] =
{
	// sys events that touch only their own thread or return a value
	"wait", "waitFrame", "waitFor", "waitForThread", "terminate", "killthread", "pause", "threadname",
	"getTime", "random", "randomInt", "getcvar", "getEntity", "isClient", "isMultiplayer", "getFrameTime", "getTicsPerSecond",
	"sin", "cos", "asin", "acos", "sqrt",
	"angToForward", "angToRight", "angToUp", "vecNormalize", "vecLength", "DotProduct", "CrossProduct",
	"VecToAngles", "VecToOrthoBasisAngles", "rotateVector",
	"strLength", "strLeft", "strRight", "strSkip", "strMid", "strToFloat",
	// presentation: shader parms, GUI parms, sound start and stop, light on and off
	"setShaderParm", "setShaderParms", "setColor", "getShaderParm", "getColor",
	"setLightParm", "setLightParms", "getLightParm",
	"setGuiParm", "setGuiFloat", "getGuiParm", "getGuiParmFloat",
	"startSound", "startSoundShader", "stopSound",
	"On", "Off",
};
//puncho end

/*
================
idEventDef::idEventDef
================
*/
idEventDef::idEventDef( const char* command, const char* formatspec, char returnType )
{
	idEventDef*	ev;
	int			i;
	unsigned int	bits;

	assert( command );
	assert( !idEvent::initialized );

	// Allow NULL to indicate no args, but always store it as ""
	// so we don't have to check for it.
	if( !formatspec )
	{
		formatspec = "";
	}

	this->name = command;
	this->formatspec = formatspec;
	this->returnType = returnType;

	//puncho start - map scripts on clients (P1-I2)
	// the list is constant-initialized, so it is ready before any event definition is constructed
	clientSafe = false;
	for( i = 0; i < ( int )ARRAY_COUNT( clientSafeEvents ); i++ )
	{
		if( strcmp( command, clientSafeEvents[ i ] ) == 0 )
		{
			clientSafe = true;
			break;
		}
	}
	//puncho end

	numargs = strlen( formatspec );
	assert( numargs <= D_EVENT_MAXARGS );
	if( numargs > D_EVENT_MAXARGS )
	{
		eventError = true;
		idStr::snPrintf( eventErrorMsg, sizeof( eventErrorMsg ), "idEventDef::idEventDef : Too many args for '%s' event.", name );
		return;
	}

	// make sure the format for the args is valid, calculate the formatspecindex, and the offsets for each arg
	bits = 0;
	argsize = 0;
	memset( argOffset, 0, sizeof( argOffset ) );
	for( i = 0; i < numargs; i++ )
	{
		argOffset[ i ] = argsize;
		switch( formatspec[ i ] )
		{
			case D_EVENT_FLOAT :
				bits |= 1 << i;
				// RB: 64 bit fix, changed sizeof( float ) to sizeof( intptr_t )
				argsize += sizeof( intptr_t );
				// RB end
				break;

			case D_EVENT_INTEGER :
				// RB: 64 bit fix, changed sizeof( int ) to sizeof( intptr_t )
				argsize += sizeof( intptr_t );
				// RB end
				break;

			case D_EVENT_VECTOR :
				// RB: 64 bit fix, changed sizeof( idVec3 ) to E_EVENT_SIZEOF_VEC
				argsize += E_EVENT_SIZEOF_VEC;
				// RB end
				break;

			case D_EVENT_STRING :
				argsize += MAX_STRING_LEN;
				break;

			case D_EVENT_ENTITY :
				// RB: 64 bit fix, sizeof( idEntityPtr<idEntity> ) to sizeof( intptr_t )
				argsize += sizeof( intptr_t );
				// RB end
				break;

			case D_EVENT_ENTITY_NULL :
				// RB: 64 bit fix, sizeof( idEntityPtr<idEntity> ) to sizeof( intptr_t )
				argsize += sizeof( intptr_t );
				// RB end
				break;

			case D_EVENT_TRACE :
				argsize += sizeof( trace_t ) + MAX_STRING_LEN + sizeof( bool );
				break;

			default :
				eventError = true;
				idStr::snPrintf( eventErrorMsg, sizeof( eventErrorMsg ), "idEventDef::idEventDef : Invalid arg format '%s' string for '%s' event.", formatspec, name );
				return;
				break;
		}
	}

	// calculate the formatspecindex
	formatspecIndex = ( 1 << ( numargs + D_EVENT_MAXARGS ) ) | bits;

	// go through the list of defined events and check for duplicates
	// and mismatched format strings
	eventnum = numEventDefs;
	for( i = 0; i < eventnum; i++ )
	{
		ev = eventDefList[ i ];
		if( strcmp( command, ev->name ) == 0 )
		{
			if( strcmp( formatspec, ev->formatspec ) != 0 )
			{
				eventError = true;
				idStr::snPrintf( eventErrorMsg, sizeof( eventErrorMsg ), "idEvent '%s' defined twice with same name but differing format strings ('%s'!='%s').",
								 command, formatspec, ev->formatspec );
				return;
			}

			if( ev->returnType != returnType )
			{
				eventError = true;
				idStr::snPrintf( eventErrorMsg, sizeof( eventErrorMsg ), "idEvent '%s' defined twice with same name but differing return types ('%c'!='%c').",
								 command, returnType, ev->returnType );
				return;
			}
			// Don't bother putting the duplicate event in list.
			eventnum = ev->eventnum;
			return;
		}
	}

	ev = this;

	if( numEventDefs >= MAX_EVENTS )
	{
		eventError = true;
		idStr::snPrintf( eventErrorMsg, sizeof( eventErrorMsg ), "numEventDefs >= MAX_EVENTS" );
		return;
	}
	eventDefList[numEventDefs] = ev;
	numEventDefs++;
}

/*
================
idEventDef::NumEventCommands
================
*/
int	idEventDef::NumEventCommands()
{
	return numEventDefs;
}

/*
================
idEventDef::GetEventCommand
================
*/
const idEventDef* idEventDef::GetEventCommand( int eventnum )
{
	return eventDefList[ eventnum ];
}

/*
================
idEventDef::FindEvent
================
*/
const idEventDef* idEventDef::FindEvent( const char* name )
{
	idEventDef*	ev;
	int			num;
	int			i;

	assert( name );

	num = numEventDefs;
	for( i = 0; i < num; i++ )
	{
		ev = eventDefList[ i ];
		if( strcmp( name, ev->name ) == 0 )
		{
			return ev;
		}
	}

	return NULL;
}

/***********************************************************************

  idEvent

***********************************************************************/

static idLinkList<idEvent> FreeEvents;
static idLinkList<idEvent> EventQueue;
static idLinkList<idEvent> FastEventQueue;
static idEvent EventPool[ MAX_EVENTS ];

//puncho start - R1.1: diagnostic counts, never saved or sent; eventdef marks queued or detached ownership
// Detached slots are taken but unpublished, being dispatched, or left by an error. The scope closes on an error's
// unwind too, so the sweep and census can refuse while a frame that may hold a detached slot is open.
static int eventsAllocated = 0;
static int eventsHighWater = 0;
static int eventsPassHighWater = 0;
static int eventFramesOpen = 0;

// WP-AD1: Binary min-heap (time, uint64 seq) event queues + intrusive per-object cancel chain.
struct eventHeapNode_t
{
	int32	time;
	uint16	poolIdx;
	uint16	pad;
	uint64	seq;
};
compile_time_assert( sizeof( eventHeapNode_t ) == 16 );
#if defined( __LP64__ ) || defined( _WIN64 )
compile_time_assert( sizeof( idEvent ) == 80 );
#endif

static eventHeapNode_t slowHeap[ MAX_EVENTS ];
static eventHeapNode_t fastHeap[ MAX_EVENTS ];
static int slowHeapCount = 0;
static int fastHeapCount = 0;
static uint64 nextScheduleSeq = 0;
static bool heapModeActive = false;
#if defined( ID_RETAIL )
static constexpr bool heapVerifyActive = false;
#else
static bool heapVerifyActive = false;
static int s_heapVerifyErrors = 0;
static idStr s_heapVerifyFirstErr;

static void RecordVerifyFailure( const char* msg )
{
	gameLocal.Warning( "%s", msg );
	if( s_heapVerifyErrors == 0 )
	{
		s_heapVerifyFirstErr = msg;
	}
	s_heapVerifyErrors++;
}

static ID_INLINE void FlushPendingVerifyErrors()
{
	if( unlikely( s_heapVerifyErrors > 0 ) )
	{
		const idStr err = s_heapVerifyFirstErr;
		s_heapVerifyErrors = 0;
		s_heapVerifyFirstErr.Clear();
		gameLocal.Error( "%s", err.c_str() );
	}
}
#endif
static uint16 s_saveOrder[ MAX_EVENTS ];

static bool LatchHeapModeIfEmpty()
{
	if( eventFramesOpen == 0 &&
		EventQueue.IsListEmpty() && FastEventQueue.IsListEmpty() &&
		slowHeapCount == 0 && fastHeapCount == 0 )
	{
		heapModeActive = g_eventHeap.GetBool();
#if !defined( ID_RETAIL )
		heapVerifyActive = heapModeActive && g_eventHeapVerify.GetBool();
#endif
		g_eventHeap.ClearModified();
		g_eventHeapVerify.ClearModified();
		return true;
	}
	return false;
}

static ID_INLINE uint16 EventPoolIndex( const idEvent* ev )
{
	assert( ev >= EventPool && ev < EventPool + MAX_EVENTS );
	const ptrdiff_t diff = ev - EventPool;
	assert( diff >= 0 && diff < MAX_EVENTS );
	return ( uint16 )diff;
}

static ID_INLINE bool HeapLess( const eventHeapNode_t& a, const eventHeapNode_t& b )
{
	return ( a.time < b.time ) || ( a.time == b.time && a.seq < b.seq );
}

template< uint16 idEvent::* NextObj, uint16 idEvent::* PrevObj >
static ID_INLINE void AttachToObjectImpl( uint16& headSlot, uint16 poolIdx )
{
	assert( poolIdx < MAX_EVENTS );
	assert( EventPool[ poolIdx ].*PrevObj == EVENT_SLOT_NONE );
	assert( EventPool[ poolIdx ].*NextObj == EVENT_SLOT_NONE );

	const uint16 oldHead = headSlot;
	EventPool[ poolIdx ].*PrevObj = EVENT_SLOT_NONE;
	EventPool[ poolIdx ].*NextObj = oldHead;
	if( oldHead != EVENT_SLOT_NONE )
	{
		assert( oldHead < MAX_EVENTS );
		assert( EventPool[ oldHead ].*PrevObj == EVENT_SLOT_NONE );
		EventPool[ oldHead ].*PrevObj = poolIdx;
	}
	headSlot = poolIdx;
}

template< uint16 idEvent::* NextObj, uint16 idEvent::* PrevObj >
static ID_INLINE void DetachFromObjectImpl( uint16& headSlot, uint16 poolIdx )
{
	assert( poolIdx < MAX_EVENTS );
	const uint16 prev = EventPool[ poolIdx ].*PrevObj;
	const uint16 next = EventPool[ poolIdx ].*NextObj;

	if( prev != EVENT_SLOT_NONE )
	{
		assert( prev < MAX_EVENTS );
		assert( EventPool[ prev ].*NextObj == poolIdx );
		EventPool[ prev ].*NextObj = next;
	}
	else
	{
		assert( headSlot == poolIdx );
		headSlot = next;
	}

	if( next != EVENT_SLOT_NONE )
	{
		assert( next < MAX_EVENTS );
		assert( EventPool[ next ].*PrevObj == poolIdx );
		EventPool[ next ].*PrevObj = prev;
	}

	EventPool[ poolIdx ].*PrevObj = EVENT_SLOT_NONE;
	EventPool[ poolIdx ].*NextObj = EVENT_SLOT_NONE;
}

template< int32 idEvent::* HeapPos >
static ID_INLINE uint64 HeapPushImpl( eventHeapNode_t* heap, int& count, uint16 poolIdx, int32 time, uint64 seq )
{
	assert( count >= 0 && count < MAX_EVENTS );
	assert( poolIdx < MAX_EVENTS );
	assert( EventPool[ poolIdx ].*HeapPos == -1 );

	eventHeapNode_t node;
	node.time = time;
	node.poolIdx = poolIdx;
	node.pad = 0;
	node.seq = seq;

	int idx = count++;
	uint64 steps = 0;
	while( idx > 0 )
	{
		const int parent = ( idx - 1 ) >> 1;
		steps++;
		if( !HeapLess( node, heap[ parent ] ) )
		{
			break;
		}
		heap[ idx ] = heap[ parent ];
		EventPool[ heap[ idx ].poolIdx ].*HeapPos = idx;
		idx = parent;
	}
	heap[ idx ] = node;
	EventPool[ poolIdx ].*HeapPos = idx;
	return steps;
}

template< int32 idEvent::* HeapPos >
static ID_INLINE void HeapRemoveAtImpl( eventHeapNode_t* heap, int& count, int idx )
{
	assert( idx >= 0 && idx < count );
	assert( heap[ idx ].poolIdx < MAX_EVENTS );
	assert( EventPool[ heap[ idx ].poolIdx ].*HeapPos == idx );

	// Clear removed slot's heapPos BEFORE decrementing count.
	EventPool[ heap[ idx ].poolIdx ].*HeapPos = -1;
	--count;

	if( idx < count )
	{
		const eventHeapNode_t moved = heap[ count ];
		if( idx > 0 && HeapLess( moved, heap[ ( idx - 1 ) >> 1 ] ) )
		{
			while( idx > 0 )
			{
				const int parent = ( idx - 1 ) >> 1;
				if( !HeapLess( moved, heap[ parent ] ) )
				{
					break;
				}
				heap[ idx ] = heap[ parent ];
				EventPool[ heap[ idx ].poolIdx ].*HeapPos = idx;
				idx = parent;
			}
			heap[ idx ] = moved;
			EventPool[ moved.poolIdx ].*HeapPos = idx;
		}
		else
		{
			for( ;; )
			{
				const int left = ( idx << 1 ) + 1;
				if( left >= count )
				{
					break;
				}
				int smallest = left;
				const int right = left + 1;
				if( right < count && HeapLess( heap[ right ], heap[ left ] ) )
				{
					smallest = right;
				}
				if( !HeapLess( heap[ smallest ], moved ) )
				{
					break;
				}
				heap[ idx ] = heap[ smallest ];
				EventPool[ heap[ idx ].poolIdx ].*HeapPos = idx;
				idx = smallest;
			}
			heap[ idx ] = moved;
			EventPool[ moved.poolIdx ].*HeapPos = idx;
		}
	}
}

template< int32 idEvent::* HeapPos >
static ID_INLINE uint16 HeapPopImpl( eventHeapNode_t* heap, int& count )
{
	assert( count > 0 );
	const uint16 topIdx = heap[ 0 ].poolIdx;
	HeapRemoveAtImpl<HeapPos>( heap, count, 0 );
	return topIdx;
}

// WP-AD0: Zero-overhead event queue schedule/cancel/service walk telemetry (g_eventCensus 0 = untouched hot loops).
idCVar g_eventCensus( "g_eventCensus", "0", CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD0: event queue schedule/cancel/service walk telemetry (logged once/sec and in listEvents)" );

struct eventCensus_t
{
	uint64 scheduleCalls;
	uint64 scheduleWalkSteps;
	uint64 scheduleWalkStepsMax;
	uint64 cancelCallsTotal;
	uint64 cancelCallsZeroPending;
	uint64 cancelWalkSteps;
	uint64 cancelEventsRemoved;
	uint64 serviceDispatched;
	uint32 queueDepthSlowCur;
	uint32 queueDepthFastCur;
	uint32 queueDepthMax;
};

static eventCensus_t s_eventCensusWindow = {};
static eventCensus_t s_eventCensusTotal = {};
static uint64 s_eventCensusLastPrintUs = 0;
static bool s_eventCensusWasEnabled = false;

static ID_INLINE void EventCensus_EnsureInit()
{
	if( !s_eventCensusWasEnabled )
	{
		s_eventCensusWindow = {};
		s_eventCensusTotal = {};
		s_eventCensusWasEnabled = true;
		s_eventCensusLastPrintUs = Sys_Microseconds();
		const uint32 slow = heapModeActive ? ( uint32 )slowHeapCount : ( uint32 )EventQueue.Num();
		const uint32 fast = heapModeActive ? ( uint32 )fastHeapCount : ( uint32 )FastEventQueue.Num();
		const uint32 curMax = slow + fast;
		s_eventCensusWindow.queueDepthSlowCur = slow;
		s_eventCensusWindow.queueDepthFastCur = fast;
		s_eventCensusWindow.queueDepthMax = curMax;
		s_eventCensusTotal.queueDepthSlowCur = slow;
		s_eventCensusTotal.queueDepthFastCur = fast;
		s_eventCensusTotal.queueDepthMax = curMax;
	}
}

class idEventFrameScope
{
public:
	idEventFrameScope()		{ eventFramesOpen++; }
	~idEventFrameScope()		{ eventFramesOpen--; }
};
//puncho end

bool idEvent::initialized = false;

idDynamicBlockAlloc<byte, 16 * 1024, 256>	idEvent::eventDataAllocator;

/*
================
idEvent::~idEvent()
================
*/
idEvent::~idEvent()
{
	Free();
}

//puncho start - R1.1: account ownership once for allocation and both restore queues
/*
================
idEvent::Take
================
*/
idEvent* idEvent::Take( const idEventDef* evdef )
{
	assert( evdef != NULL );
	idEvent* ev = FreeEvents.Next();
	ev->eventNode.Remove();
	ev->eventdef = evdef;
	assert( ev->heapPos == -1 );
	assert( ev->nextObjEvent == EVENT_SLOT_NONE );
	assert( ev->prevObjEvent == EVENT_SLOT_NONE );
	assert( ev->inFastHeap == 0 );
	eventsAllocated++;
	if( eventsAllocated > eventsHighWater )
	{
		eventsHighWater = eventsAllocated;
	}
	return ev;
}
//puncho end

/*
================
idEvent::IsScheduled
================
*/
bool idEvent::IsScheduled() const
{
	return heapModeActive ? ( heapPos >= 0 ) : ( eventdef != NULL && eventNode.InList() );
}

/*
================
idEvent::Alloc
================
*/
idEvent* idEvent::Alloc( const idEventDef* evdef, int numargs, va_list args )
{
	idEventFrameScope frame;	//puncho - R1.1: an argument error can leave a detached owned slot
	idEvent*		ev;
	size_t		size;
	const char*	format;
	idEventArg*	arg;
	byte*		dataPtr;
	int			i;
	const char*	materialName;

	if( FreeEvents.IsListEmpty() )
	{
		const int slow = heapModeActive ? slowHeapCount : EventQueue.Num();
		const int fast = heapModeActive ? fastHeapCount : FastEventQueue.Num();
		gameLocal.Error( "idEvent::Alloc: event pool exhausted (MAX_EVENTS %d): %d queued, %d fast", MAX_EVENTS, slow, fast );	//puncho - R1.1: walk queue lengths only on refusal
	}

	ev = Take( evdef );	//puncho - R1.1: ownership starts only after the empty check

	if( numargs != evdef->GetNumArgs() )
	{
		gameLocal.Error( "idEvent::Alloc : Wrong number of args for '%s' event.", evdef->GetName() );
	}

	size = evdef->GetArgSize();
	if( size )
	{
		ev->data = eventDataAllocator.Alloc( size );
		memset( ev->data, 0, size );
	}
	else
	{
		ev->data = NULL;
		return ev;
	}

	format = evdef->GetArgFormat();
	for( i = 0; i < numargs; i++ )
	{
		arg = va_arg( args, idEventArg* );
		if( format[ i ] != arg->type )
		{
			// when NULL is passed in for an entity, it gets cast as an integer 0, so don't give an error when it happens
			if( !( ( ( format[ i ] == D_EVENT_TRACE ) || ( format[ i ] == D_EVENT_ENTITY ) ) && ( arg->type == 'd' ) && ( arg->value == 0 ) ) )
			{
				gameLocal.Error( "idEvent::Alloc : Wrong type passed in for arg # %d on '%s' event.", i, evdef->GetName() );
			}
		}

		dataPtr = &ev->data[ evdef->GetArgOffset( i ) ];

		switch( format[ i ] )
		{
			case D_EVENT_FLOAT :
			case D_EVENT_INTEGER :
				*reinterpret_cast<int*>( dataPtr ) = arg->value;
				break;

			case D_EVENT_VECTOR :
				if( arg->value )
				{
					*reinterpret_cast<idVec3*>( dataPtr ) = *reinterpret_cast<const idVec3*>( arg->value );
				}
				break;

			case D_EVENT_STRING :
				if( arg->value )
				{
					idStr::Copynz( reinterpret_cast<char*>( dataPtr ), reinterpret_cast<const char*>( arg->value ), MAX_STRING_LEN );
				}
				break;

			case D_EVENT_ENTITY :
			case D_EVENT_ENTITY_NULL :
				*reinterpret_cast< idEntityPtr<idEntity> * >( dataPtr ) = reinterpret_cast<idEntity*>( arg->value );
				break;

			case D_EVENT_TRACE :
				if( arg->value )
				{
					*reinterpret_cast<bool*>( dataPtr ) = true;
					*reinterpret_cast<trace_t*>( dataPtr + sizeof( bool ) ) = *reinterpret_cast<const trace_t*>( arg->value );

					// save off the material as a string since the pointer won't be valid in save games.
					// since we save off the entire trace_t structure, if the material is NULL here,
					// it will be NULL when we process it, so we don't need to save off anything in that case.
					if( reinterpret_cast<const trace_t*>( arg->value )->c.material )
					{
						materialName = reinterpret_cast<const trace_t*>( arg->value )->c.material->GetName();
						idStr::Copynz( reinterpret_cast<char*>( dataPtr + sizeof( bool ) + sizeof( trace_t ) ), materialName, MAX_STRING_LEN );
					}
				}
				else
				{
					*reinterpret_cast<bool*>( dataPtr ) = false;
				}
				break;

			default :
				gameLocal.Error( "idEvent::Alloc : Invalid arg format '%s' string for '%s' event.", format, evdef->GetName() );
				break;
		}
	}

	return ev;
}

/*
================
idEvent::CopyArgs
================
*/
// RB: 64 bit fixes, changed int to intptr_t
void idEvent::CopyArgs( const idEventDef* evdef, int numargs, va_list args, intptr_t data[ D_EVENT_MAXARGS ] )
{
// RB end
	int			i;
	const char*	format;
	idEventArg*	arg;

	format = evdef->GetArgFormat();
	if( numargs != evdef->GetNumArgs() )
	{
		gameLocal.Error( "idEvent::CopyArgs : Wrong number of args for '%s' event.", evdef->GetName() );
	}

	for( i = 0; i < numargs; i++ )
	{
		arg = va_arg( args, idEventArg* );
		if( format[ i ] != arg->type )
		{
			// when NULL is passed in for an entity, it gets cast as an integer 0, so don't give an error when it happens
			if( !( ( ( format[ i ] == D_EVENT_TRACE ) || ( format[ i ] == D_EVENT_ENTITY ) ) && ( arg->type == 'd' ) && ( arg->value == 0 ) ) )
			{
				gameLocal.Error( "idEvent::CopyArgs : Wrong type passed in for arg # %d on '%s' event.", i, evdef->GetName() );
			}
		}

		data[ i ] = arg->value;
	}
}

/*
================
idEvent::Free
================
*/
void idEvent::Free()
{
	if( heapPos >= 0 )
	{
		assert( object != NULL );
		const uint16 poolIdx = EventPoolIndex( this );
		DetachFromObjectImpl<&idEvent::nextObjEvent, &idEvent::prevObjEvent>( object->firstScheduledEvent, poolIdx );
		if( inFastHeap )
		{
			HeapRemoveAtImpl<&idEvent::heapPos>( fastHeap, fastHeapCount, heapPos );
		}
		else
		{
			HeapRemoveAtImpl<&idEvent::heapPos>( slowHeap, slowHeapCount, heapPos );
		}
		inFastHeap = 0;
	}

	//puncho start - R1.1: repeated Free and Clear's free slots have no ownership to release
	if( eventdef != NULL )
	{
		assert( eventsAllocated > 0 );
		eventsAllocated--;
	}
	//puncho end
	if( data )
	{
		eventDataAllocator.Free( data );
		data = NULL;
	}

	eventdef		= NULL;
	time			= 0;
	heapPos			= -1;
	object			= NULL;
	typeinfo		= NULL;
	nextObjEvent	= EVENT_SLOT_NONE;
	prevObjEvent	= EVENT_SLOT_NONE;
	inFastHeap		= 0;

	eventNode.SetOwner( this );
	eventNode.AddToEnd( FreeEvents );
}

/*
================
idEvent::Schedule
================
*/
void idEvent::Schedule( idClass* obj, const idTypeInfo* type, int time )
{
	idEvent* event;

	assert( initialized );
	if( !initialized )
	{
		return;
	}

	if( heapModeActive )
	{
		assert( obj != NULL );

		if( heapPos >= 0 )
		{
			assert( object != NULL );
			const uint16 oldPoolIdx = EventPoolIndex( this );
			DetachFromObjectImpl<&idEvent::nextObjEvent, &idEvent::prevObjEvent>( object->firstScheduledEvent, oldPoolIdx );
			if( inFastHeap )
			{
				HeapRemoveAtImpl<&idEvent::heapPos>( fastHeap, fastHeapCount, heapPos );
			}
			else
			{
				HeapRemoveAtImpl<&idEvent::heapPos>( slowHeap, slowHeapCount, heapPos );
			}
			inFastHeap = 0;
			if( unlikely( heapVerifyActive ) )
			{
				eventNode.Remove();
			}
		}

		object = obj;
		typeinfo = type;

		const bool isFast = obj->IsType( idEntity::Type ) && ( ( ( idEntity* )( obj ) )->GetTimeGroup() == TIME_GROUP2 );
		// wraps after 24 days...like I care. ;)
		this->time = ( isFast ? gameLocal.time : gameLocal.slow.time ) + time;
		inFastHeap = isFast ? 1 : 0;

		const uint16 poolIdx = EventPoolIndex( this );
		const uint64 steps = HeapPushImpl<&idEvent::heapPos>(
			isFast ? fastHeap : slowHeap,
			isFast ? fastHeapCount : slowHeapCount,
			poolIdx,
			this->time,
			++nextScheduleSeq );
		AttachToObjectImpl<&idEvent::nextObjEvent, &idEvent::prevObjEvent>( obj->firstScheduledEvent, poolIdx );

		if( unlikely( heapVerifyActive ) )
		{
			eventNode.Remove();
			idLinkList<idEvent>& queue = isFast ? FastEventQueue : EventQueue;
			event = queue.Next();
			while( ( event != NULL ) && ( this->time >= event->time ) )
			{
				event = event->eventNode.Next();
			}
			if( event )
			{
				eventNode.InsertBefore( event->eventNode );
			}
			else
			{
				eventNode.AddToEnd( queue );
			}
		}

		if( unlikely( g_eventCensus.GetBool() ) )
		{
			EventCensus_EnsureInit();
			s_eventCensusWindow.scheduleCalls++;
			s_eventCensusWindow.scheduleWalkSteps += steps;
			if( steps > s_eventCensusWindow.scheduleWalkStepsMax )
			{
				s_eventCensusWindow.scheduleWalkStepsMax = steps;
			}
			s_eventCensusTotal.scheduleCalls++;
			s_eventCensusTotal.scheduleWalkSteps += steps;
			if( steps > s_eventCensusTotal.scheduleWalkStepsMax )
			{
				s_eventCensusTotal.scheduleWalkStepsMax = steps;
			}
			const uint32 depth = ( eventsAllocated > 0 ) ? ( uint32 )eventsAllocated : 0u;
			if( depth > s_eventCensusWindow.queueDepthMax )
			{
				s_eventCensusWindow.queueDepthMax = depth;
			}
			if( depth > s_eventCensusTotal.queueDepthMax )
			{
				s_eventCensusTotal.queueDepthMax = depth;
			}
		}

		return;
	}

	object = obj;
	typeinfo = type;

	// wraps after 24 days...like I care. ;)
	this->time = gameLocal.time + time;

	eventNode.Remove();

	const bool census = g_eventCensus.GetBool();

	if( obj->IsType( idEntity::Type ) && ( ( ( idEntity* )( obj ) )->GetTimeGroup() == TIME_GROUP2 ) )
	{
		event = FastEventQueue.Next();
		if( likely( !census ) )
		{
			while( ( event != NULL ) && ( this->time >= event->time ) )
			{
				event = event->eventNode.Next();
			}
		}
		else
		{
			EventCensus_EnsureInit();
			uint64 steps = 0;
			while( ( event != NULL ) && ( this->time >= event->time ) )
			{
				event = event->eventNode.Next();
				steps++;
			}
			s_eventCensusWindow.scheduleCalls++;
			s_eventCensusWindow.scheduleWalkSteps += steps;
			if( steps > s_eventCensusWindow.scheduleWalkStepsMax )
			{
				s_eventCensusWindow.scheduleWalkStepsMax = steps;
			}
			s_eventCensusTotal.scheduleCalls++;
			s_eventCensusTotal.scheduleWalkSteps += steps;
			if( steps > s_eventCensusTotal.scheduleWalkStepsMax )
			{
				s_eventCensusTotal.scheduleWalkStepsMax = steps;
			}
			const uint32 depth = ( eventsAllocated > 0 ) ? ( uint32 )eventsAllocated : 0u;
			if( depth > s_eventCensusWindow.queueDepthMax )
			{
				s_eventCensusWindow.queueDepthMax = depth;
			}
			if( depth > s_eventCensusTotal.queueDepthMax )
			{
				s_eventCensusTotal.queueDepthMax = depth;
			}
		}

		if( event )
		{
			eventNode.InsertBefore( event->eventNode );
		}
		else
		{
			eventNode.AddToEnd( FastEventQueue );
		}

		return;
	}
	else
	{
		this->time = gameLocal.slow.time + time;
	}

	event = EventQueue.Next();
	if( likely( !census ) )
	{
		while( ( event != NULL ) && ( this->time >= event->time ) )
		{
			event = event->eventNode.Next();
		}
	}
	else
	{
		EventCensus_EnsureInit();
		uint64 steps = 0;
		while( ( event != NULL ) && ( this->time >= event->time ) )
		{
			event = event->eventNode.Next();
			steps++;
		}
		s_eventCensusWindow.scheduleCalls++;
		s_eventCensusWindow.scheduleWalkSteps += steps;
		if( steps > s_eventCensusWindow.scheduleWalkStepsMax )
		{
			s_eventCensusWindow.scheduleWalkStepsMax = steps;
		}
		s_eventCensusTotal.scheduleCalls++;
		s_eventCensusTotal.scheduleWalkSteps += steps;
		if( steps > s_eventCensusTotal.scheduleWalkStepsMax )
		{
			s_eventCensusTotal.scheduleWalkStepsMax = steps;
		}
		const uint32 depth = ( eventsAllocated > 0 ) ? ( uint32 )eventsAllocated : 0u;
		if( depth > s_eventCensusWindow.queueDepthMax )
		{
			s_eventCensusWindow.queueDepthMax = depth;
		}
		if( depth > s_eventCensusTotal.queueDepthMax )
		{
			s_eventCensusTotal.queueDepthMax = depth;
		}
	}

	if( event )
	{
		eventNode.InsertBefore( event->eventNode );
	}
	else
	{
		eventNode.AddToEnd( EventQueue );
	}
}

/*
================
idEvent::CancelEvents
================
*/
void idEvent::CancelEvents( const idClass* obj, const idEventDef* evdef )
{
	idEvent* event;
	idEvent* next;

	if( !initialized )
	{
		return;
	}

	if( heapModeActive )
	{
		const bool census = g_eventCensus.GetBool();
		if( obj == NULL || obj->firstScheduledEvent == EVENT_SLOT_NONE )
		{
			if( unlikely( census ) )
			{
				EventCensus_EnsureInit();
				s_eventCensusWindow.cancelCallsTotal++;
				s_eventCensusWindow.cancelCallsZeroPending++;
				s_eventCensusTotal.cancelCallsTotal++;
				s_eventCensusTotal.cancelCallsZeroPending++;
			}
#if !defined( ID_RETAIL )
			if( unlikely( heapVerifyActive ) && obj != NULL )
			{
				for( event = EventQueue.Next(); event != NULL; event = event->eventNode.Next() )
				{
					if( event->object == obj )
					{
						RecordVerifyFailure( va( "g_eventHeapVerify: CancelEvents zero-pending mismatch in slow EventQueue for '%s' (event '%s')",
												 event->typeinfo ? event->typeinfo->classname : "<unknown>",
												 event->eventdef ? event->eventdef->GetName() : "<null>" ) );
						break;
					}
				}
				for( event = FastEventQueue.Next(); event != NULL; event = event->eventNode.Next() )
				{
					if( event->object == obj )
					{
						RecordVerifyFailure( va( "g_eventHeapVerify: CancelEvents zero-pending mismatch in FastEventQueue for '%s' (event '%s')",
												 event->typeinfo ? event->typeinfo->classname : "<unknown>",
												 event->eventdef ? event->eventdef->GetName() : "<null>" ) );
						break;
					}
				}
			}
#endif
			return;
		}

		uint64 steps = 0;
		uint64 removed = 0;
		uint16 cur = obj->firstScheduledEvent;
		while( cur != EVENT_SLOT_NONE )
		{
			assert( cur < MAX_EVENTS );
			idEvent* ev = &EventPool[ cur ];
			assert( ev->object == obj );
			assert( ev->heapPos >= 0 );
#if !defined( ID_RETAIL )
			if( unlikely( heapVerifyActive ) && ( ev->object != obj || ev->heapPos < 0 ) )
			{
				RecordVerifyFailure( va( "g_eventHeapVerify: CancelEvents corrupt owner chain slot %u (ev->object=%p != %p, heapPos=%d)",
										 ( unsigned )cur, ( const void* )ev->object, ( const void* )obj, ev->heapPos ) );
				break;
			}
#endif
			const uint16 nextIdx = ev->nextObjEvent;
			steps++;
			if( !evdef || ( evdef == ev->eventdef ) )
			{
				ev->Free();
				removed++;
			}
			cur = nextIdx;
		}

		if( unlikely( census ) )
		{
			EventCensus_EnsureInit();
			s_eventCensusWindow.cancelCallsTotal++;
			s_eventCensusWindow.cancelWalkSteps += steps;
			s_eventCensusWindow.cancelEventsRemoved += removed;
			s_eventCensusTotal.cancelCallsTotal++;
			s_eventCensusTotal.cancelWalkSteps += steps;
			s_eventCensusTotal.cancelEventsRemoved += removed;
		}

#if !defined( ID_RETAIL )
		if( unlikely( heapVerifyActive ) )
		{
			for( event = EventQueue.Next(); event != NULL; event = event->eventNode.Next() )
			{
				if( event->object == obj && ( !evdef || evdef == event->eventdef ) )
				{
					RecordVerifyFailure( va( "g_eventHeapVerify: CancelEvents left matching slow event '%s' for '%s'",
											 event->eventdef ? event->eventdef->GetName() : "<null>",
											 event->typeinfo ? event->typeinfo->classname : "<unknown>" ) );
					break;
				}
			}
			for( event = FastEventQueue.Next(); event != NULL; event = event->eventNode.Next() )
			{
				if( event->object == obj && ( !evdef || evdef == event->eventdef ) )
				{
					RecordVerifyFailure( va( "g_eventHeapVerify: CancelEvents left matching fast event '%s' for '%s'",
											 event->eventdef ? event->eventdef->GetName() : "<null>",
											 event->typeinfo ? event->typeinfo->classname : "<unknown>" ) );
					break;
				}
			}
		}
#endif
		return;
	}

	if( likely( !g_eventCensus.GetBool() ) )
	{
		for( event = EventQueue.Next(); event != NULL; event = next )
		{
			next = event->eventNode.Next();
			if( event->object == obj )
			{
				if( !evdef || ( evdef == event->eventdef ) )
				{
					event->Free();
				}
			}
		}

		for( event = FastEventQueue.Next(); event != NULL; event = next )
		{
			next = event->eventNode.Next();
			if( event->object == obj )
			{
				if( !evdef || ( evdef == event->eventdef ) )
				{
					event->Free();
				}
			}
		}
		return;
	}

	EventCensus_EnsureInit();
	uint64 steps = 0;
	uint64 removed = 0;
	bool foundAnyForObj = false;

	for( event = EventQueue.Next(); event != NULL; event = next )
	{
		next = event->eventNode.Next();
		steps++;
		if( event->object == obj )
		{
			foundAnyForObj = true;
			if( !evdef || ( evdef == event->eventdef ) )
			{
				event->Free();
				removed++;
			}
		}
	}

	for( event = FastEventQueue.Next(); event != NULL; event = next )
	{
		next = event->eventNode.Next();
		steps++;
		if( event->object == obj )
		{
			foundAnyForObj = true;
			if( !evdef || ( evdef == event->eventdef ) )
			{
				event->Free();
				removed++;
			}
		}
	}

	s_eventCensusWindow.cancelCallsTotal++;
	s_eventCensusWindow.cancelWalkSteps += steps;
	s_eventCensusWindow.cancelEventsRemoved += removed;
	s_eventCensusTotal.cancelCallsTotal++;
	s_eventCensusTotal.cancelWalkSteps += steps;
	s_eventCensusTotal.cancelEventsRemoved += removed;
	if( !foundAnyForObj )
	{
		s_eventCensusWindow.cancelCallsZeroPending++;
		s_eventCensusTotal.cancelCallsZeroPending++;
	}
}

/*
================
idEvent::ClearEventList
================
*/
void idEvent::ClearEventList()
{
	int i;

	if( initialized )
	{
		CancelQueuedEvents();
	}
	assert( slowHeapCount == 0 && fastHeapCount == 0 );

	//
	// initialize lists
	//
	FreeEvents.Clear();
	EventQueue.Clear();
	FastEventQueue.Clear();

	//
	// add the events to the free list
	//
	for( i = 0; i < MAX_EVENTS; i++ )
	{
		EventPool[ i ].Free();
	}
	slowHeapCount = 0;
	fastHeapCount = 0;
#if !defined( ID_RETAIL )
	s_heapVerifyErrors = 0;
	s_heapVerifyFirstErr.Clear();
#endif
	//puncho start - R1.1: zero the count only after every slot has released ownership
	assert( eventsAllocated == 0 );
	eventsAllocated = 0;
	//puncho end

	LatchHeapModeIfEmpty();
}

#if !defined( ID_RETAIL )
/*
================
idEvent::VerifyHeapStructure
================
*/
void idEvent::VerifyHeapStructure( const char* where )
{
	if( !heapModeActive || !heapVerifyActive )
	{
		return;
	}
	FlushPendingVerifyErrors();

	auto auditHeap = [where]( const char* label, const eventHeapNode_t* heap, int count, uint8 expectedFast, const idLinkList<idEvent>& shadowList )
	{
		if( count < 0 || count > MAX_EVENTS )
		{
			gameLocal.Error( "g_eventHeapVerify [%s]: %s heap count %d out of range", where, label, count );
		}
		for( int i = 0; i < count; i++ )
		{
			const eventHeapNode_t& node = heap[ i ];
			if( node.poolIdx >= MAX_EVENTS )
			{
				gameLocal.Error( "g_eventHeapVerify [%s]: %s heap[%d] poolIdx %u out of range", where, label, i, ( unsigned )node.poolIdx );
			}
			const idEvent* ev = &EventPool[ node.poolIdx ];
			if( ev->heapPos != i )
			{
				gameLocal.Error( "g_eventHeapVerify [%s]: %s heap[%d] back-pointer mismatch (heapPos=%d)", where, label, i, ev->heapPos );
			}
			if( ev->inFastHeap != expectedFast )
			{
				gameLocal.Error( "g_eventHeapVerify [%s]: %s heap[%d] inFastHeap=%u expected %u", where, label, i, ( unsigned )ev->inFastHeap, ( unsigned )expectedFast );
			}
			if( ev->time != node.time )
			{
				gameLocal.Error( "g_eventHeapVerify [%s]: %s heap[%d] time mismatch (node=%d ev=%d)", where, label, i, node.time, ev->time );
			}
			if( ev->eventdef == NULL || ev->object == NULL )
			{
				gameLocal.Error( "g_eventHeapVerify [%s]: %s heap[%d] null eventdef/object", where, label, i );
			}
			if( i > 0 )
			{
				const int parent = ( i - 1 ) >> 1;
				if( HeapLess( node, heap[ parent ] ) )
				{
					gameLocal.Error( "g_eventHeapVerify [%s]: %s heap order violated at child=%d < parent=%d", where, label, i, parent );
				}
			}
			// Verify doubly-linked owner chain symmetry for this slot
			if( ev->prevObjEvent == EVENT_SLOT_NONE )
			{
				if( ev->object->firstScheduledEvent != node.poolIdx )
				{
					gameLocal.Error( "g_eventHeapVerify [%s]: %s heap[%d] head mismatch (obj head=%u, poolIdx=%u)", where, label, i, ( unsigned )ev->object->firstScheduledEvent, ( unsigned )node.poolIdx );
				}
			}
			else
			{
				if( ev->prevObjEvent >= MAX_EVENTS || EventPool[ ev->prevObjEvent ].nextObjEvent != node.poolIdx )
				{
					gameLocal.Error( "g_eventHeapVerify [%s]: %s heap[%d] broken prevObjEvent=%u", where, label, i, ( unsigned )ev->prevObjEvent );
				}
			}
			if( ev->nextObjEvent != EVENT_SLOT_NONE )
			{
				if( ev->nextObjEvent >= MAX_EVENTS || EventPool[ ev->nextObjEvent ].prevObjEvent != node.poolIdx )
				{
					gameLocal.Error( "g_eventHeapVerify [%s]: %s heap[%d] broken nextObjEvent=%u", where, label, i, ( unsigned )ev->nextObjEvent );
				}
			}
		}
		const int listCount = shadowList.Num();
		if( listCount != count )
		{
			gameLocal.Error( "g_eventHeapVerify [%s]: %s count mismatch (heap=%d, list=%d)", where, label, count, listCount );
		}
	};

	auditHeap( "slow", slowHeap, slowHeapCount, 0, EventQueue );
	auditHeap( "fast", fastHeap, fastHeapCount, 1, FastEventQueue );
}
#endif

/*
================
idEvent::ServiceEvents
================
*/
void idEvent::ServiceEvents()
{
#if !defined( ID_RETAIL )
	if( unlikely( heapVerifyActive ) )
	{
		VerifyHeapStructure( "ServiceEvents" );
	}
#endif
	int num = 0;
	{
		idEventFrameScope frame;	//puncho - R1.1: dispatch holds a detached slot until Free
		idEvent*		event;
		// RB: 64 bit fixes, changed int to intptr_t
		intptr_t	args[ D_EVENT_MAXARGS ];
		// RB end
		int			offset;
		int			i;
		int			numargs;
		const char*	formatspec;
		trace_t**		tracePtr;
		const idEventDef* ev;
		byte*		data;
		const char*  materialName;

		for( ;; )
		{
			uint16 topIdx = EVENT_SLOT_NONE;
			if( heapModeActive )
			{
				if( slowHeapCount == 0 )
				{
					if( unlikely( heapVerifyActive ) && !EventQueue.IsListEmpty() )
					{
						gameLocal.Error( "g_eventHeapVerify: ServiceEvents slowHeap empty while EventQueue has %d events", EventQueue.Num() );
					}
					break;
				}
				topIdx = slowHeap[ 0 ].poolIdx;
				event = &EventPool[ topIdx ];
				assert( event->heapPos == 0 );
				if( unlikely( heapVerifyActive ) )
				{
					idEvent* expected = EventQueue.Next();
					if( expected != event )
					{
						gameLocal.Error( "g_eventHeapVerify: ServiceEvents dispatch head mismatch (heap time=%d '%s', list=%p time=%d '%s')",
										 event->time, event->eventdef ? event->eventdef->GetName() : "<null>",
										 ( const void* )expected,
										 expected ? expected->time : -1,
										 ( expected && expected->eventdef ) ? expected->eventdef->GetName() : "<null>" );
					}
				}
			}
			else
			{
				if( EventQueue.IsListEmpty() )
				{
					break;
				}
				event = EventQueue.Next();
				assert( event );
			}

			if( event->time > gameLocal.time )
			{
				break;
			}

			common->UpdateLevelLoadPacifier();

			// copy the data into the local args array and set up pointers
			ev = event->eventdef;
			formatspec = ev->GetArgFormat();
			numargs = ev->GetNumArgs();
			for( i = 0; i < numargs; i++ )
			{
				offset = ev->GetArgOffset( i );
				data = event->data;
				switch( formatspec[ i ] )
				{
					case D_EVENT_FLOAT :
					case D_EVENT_INTEGER :
						args[ i ] = *reinterpret_cast<int*>( &data[ offset ] );
						break;

					case D_EVENT_VECTOR :
						*reinterpret_cast<idVec3**>( &args[ i ] ) = reinterpret_cast<idVec3*>( &data[ offset ] );
						break;

					case D_EVENT_STRING :
						*reinterpret_cast<const char**>( &args[ i ] ) = reinterpret_cast<const char*>( &data[ offset ] );
						break;

					case D_EVENT_ENTITY :
					case D_EVENT_ENTITY_NULL :
						*reinterpret_cast<idEntity**>( &args[ i ] ) = reinterpret_cast< idEntityPtr<idEntity> * >( &data[ offset ] )->GetEntity();
						break;

					case D_EVENT_TRACE :
						tracePtr = reinterpret_cast<trace_t**>( &args[ i ] );
						if( *reinterpret_cast<bool*>( &data[ offset ] ) )
						{
							*tracePtr = reinterpret_cast<trace_t*>( &data[ offset + sizeof( bool ) ] );

							if( ( *tracePtr )->c.material != NULL )
							{
								// look up the material name to get the material pointer
								materialName = reinterpret_cast<const char*>( &data[ offset + sizeof( bool ) + sizeof( trace_t ) ] );
								( *tracePtr )->c.material = declManager->FindMaterial( materialName, true );
							}
						}
						else
						{
							*tracePtr = NULL;
						}
						break;

					default:
						gameLocal.Error( "idEvent::ServiceEvents : Invalid arg format '%s' string for '%s' event.", formatspec, ev->GetName() );
				}
			}

			// the event is removed from its queue & owner chain so that if the object
			// is deleted or re-enters CancelEvents/Schedule, the event won't be freed twice
			if( heapModeActive )
			{
				if( likely( event->heapPos == 0 ) )
				{
					const uint16 poppedIdx = HeapPopImpl<&idEvent::heapPos>( slowHeap, slowHeapCount );
					assert( poppedIdx == topIdx );
					( void )poppedIdx;
				}
				else
				{
					assert( event->heapPos > 0 );
					HeapRemoveAtImpl<&idEvent::heapPos>( slowHeap, slowHeapCount, event->heapPos );
				}
				assert( event->object );
				DetachFromObjectImpl<&idEvent::nextObjEvent, &idEvent::prevObjEvent>( event->object->firstScheduledEvent, topIdx );
				event->inFastHeap = 0;
				if( unlikely( heapVerifyActive ) )
				{
					event->eventNode.Remove();
				}
			}
			else
			{
				event->eventNode.Remove();
				assert( event->object );
			}
			event->object->ProcessEventArgPtr( ev, args );

#if 0
			// event functions may never leave return values on the FPU stack
			// enable this code to check if any event call left values on the FPU stack
			if( !sys->FPU_StackIsEmpty() )
			{
				gameLocal.Error( "idEvent::ServiceEvents %d: %s left a value on the FPU stack\n", num, ev->GetName() );
			}
#endif

			// return the event to the free list
			event->Free();

			// Don't allow ourselves to stay in here too long.  An abnormally high number
			// of events being processed is evidence of an infinite loop of events.
			num++;
			//puncho start - R1.1: record completed callbacks before the watchdog or a later callback can unwind
			if( num > eventsPassHighWater )
			{
				eventsPassHighWater = num;
			}
			if( num > MAX_EVENTSPERFRAME )
			{
				gameLocal.Error( "idEvent::ServiceEvents: %d events serviced in one pass (MAX_EVENTSPERFRAME %d): event loop?", num, MAX_EVENTSPERFRAME );
			}
			//puncho end
		}
	}

	if( unlikely( g_eventCensus.GetBool() ) )
	{
		EventCensus_EnsureInit();
		s_eventCensusWindow.serviceDispatched += ( uint64 )num;
		s_eventCensusTotal.serviceDispatched += ( uint64 )num;

		const uint32 allocDepth = ( eventsAllocated > 0 ) ? ( uint32 )eventsAllocated : 0u;
		if( allocDepth > s_eventCensusWindow.queueDepthMax )
		{
			s_eventCensusWindow.queueDepthMax = allocDepth;
		}
		if( allocDepth > s_eventCensusTotal.queueDepthMax )
		{
			s_eventCensusTotal.queueDepthMax = allocDepth;
		}

		const uint64 nowUs = Sys_Microseconds();
		if( nowUs >= s_eventCensusLastPrintUs && ( nowUs - s_eventCensusLastPrintUs ) >= 1000000ull )
		{
			const uint32 qSlow = heapModeActive ? ( uint32 )slowHeapCount : ( uint32 )EventQueue.Num();
			const uint32 qFast = heapModeActive ? ( uint32 )fastHeapCount : ( uint32 )FastEventQueue.Num();
			const uint32 qSum = qSlow + qFast;
			s_eventCensusWindow.queueDepthSlowCur = qSlow;
			s_eventCensusWindow.queueDepthFastCur = qFast;
			if( qSum > s_eventCensusWindow.queueDepthMax )
			{
				s_eventCensusWindow.queueDepthMax = qSum;
			}
			s_eventCensusTotal.queueDepthSlowCur = qSlow;
			s_eventCensusTotal.queueDepthFastCur = qFast;
			if( qSum > s_eventCensusTotal.queueDepthMax )
			{
				s_eventCensusTotal.queueDepthMax = qSum;
			}

			const uint64 elapsedUs = nowUs - s_eventCensusLastPrintUs;
			const double elapsedMs = ( double )elapsedUs * 0.001;
			const double elapsedSec = ( elapsedUs > 0 ) ? ( ( double )elapsedUs * 1e-6 ) : 1.0;
			const uint64 totalWalkSteps = s_eventCensusWindow.scheduleWalkSteps + s_eventCensusWindow.cancelWalkSteps;
			const double walkStepsPerSec = ( double )totalWalkSteps / elapsedSec;
			const double zeroPct = ( s_eventCensusWindow.cancelCallsTotal > 0 )
								   ? ( 100.0 * ( double )s_eventCensusWindow.cancelCallsZeroPending / ( double )s_eventCensusWindow.cancelCallsTotal )
								   : 0.0;

			gameLocal.Printf( "eventCensus: %.1f ms | sched %llu (steps %llu max %llu) | cancel %llu zeroPend %llu (%.1f%%) steps %llu removed %llu | walkSteps/s %.0f | serviced %llu | qSlow %u qFast %u qMax %u\n",
							  elapsedMs,
							  ( unsigned long long )s_eventCensusWindow.scheduleCalls,
							  ( unsigned long long )s_eventCensusWindow.scheduleWalkSteps,
							  ( unsigned long long )s_eventCensusWindow.scheduleWalkStepsMax,
							  ( unsigned long long )s_eventCensusWindow.cancelCallsTotal,
							  ( unsigned long long )s_eventCensusWindow.cancelCallsZeroPending,
							  zeroPct,
							  ( unsigned long long )s_eventCensusWindow.cancelWalkSteps,
							  ( unsigned long long )s_eventCensusWindow.cancelEventsRemoved,
							  walkStepsPerSec,
							  ( unsigned long long )s_eventCensusWindow.serviceDispatched,
							  s_eventCensusWindow.queueDepthSlowCur,
							  s_eventCensusWindow.queueDepthFastCur,
							  s_eventCensusWindow.queueDepthMax );

			s_eventCensusWindow = {};
			s_eventCensusWindow.queueDepthSlowCur = qSlow;
			s_eventCensusWindow.queueDepthFastCur = qFast;
			s_eventCensusWindow.queueDepthMax = Max( qSum, allocDepth );
			s_eventCensusLastPrintUs = nowUs;
		}
	}
	else if( s_eventCensusWasEnabled )
	{
		s_eventCensusWasEnabled = false;
	}

	if( unlikely( g_eventHeap.IsModified() || g_eventHeapVerify.IsModified() ) )
	{
		g_eventHeap.ClearModified();
		g_eventHeapVerify.ClearModified();
		gameLocal.Printf( "g_eventHeap / g_eventHeapVerify change will take effect when event queues are empty at next map boundary\n" );
	}
}

/*
================
idEvent::ServiceFastEvents
================
*/
void idEvent::ServiceFastEvents()
{
#if !defined( ID_RETAIL )
	if( unlikely( heapVerifyActive ) )
	{
		FlushPendingVerifyErrors();
	}
#endif
	int num = 0;
	{
		idEventFrameScope frame;	//puncho - R1.1: dispatch holds a detached slot until Free
		idEvent*	event;
		// RB: 64 bit fixes, changed int to intptr_t
		intptr_t	args[ D_EVENT_MAXARGS ];
		// RB end
		int			offset;
		int			i;
		int			numargs;
		const char*	formatspec;
		trace_t**		tracePtr;
		const idEventDef* ev;
		byte*		data;
		const char*  materialName;

		for( ;; )
		{
			uint16 topIdx = EVENT_SLOT_NONE;
			if( heapModeActive )
			{
				if( fastHeapCount == 0 )
				{
					if( unlikely( heapVerifyActive ) && !FastEventQueue.IsListEmpty() )
					{
						gameLocal.Error( "g_eventHeapVerify: ServiceFastEvents fastHeap empty while FastEventQueue has %d events", FastEventQueue.Num() );
					}
					break;
				}
				topIdx = fastHeap[ 0 ].poolIdx;
				event = &EventPool[ topIdx ];
				assert( event->heapPos == 0 );
				if( unlikely( heapVerifyActive ) )
				{
					idEvent* expected = FastEventQueue.Next();
					if( expected != event )
					{
						gameLocal.Error( "g_eventHeapVerify: ServiceFastEvents dispatch head mismatch (heap time=%d '%s', list=%p time=%d '%s')",
										 event->time, event->eventdef ? event->eventdef->GetName() : "<null>",
										 ( const void* )expected,
										 expected ? expected->time : -1,
										 ( expected && expected->eventdef ) ? expected->eventdef->GetName() : "<null>" );
					}
				}
			}
			else
			{
				if( FastEventQueue.IsListEmpty() )
				{
					break;
				}
				event = FastEventQueue.Next();
				assert( event );
			}

			if( event->time > gameLocal.fast.time )
			{
				break;
			}

			// copy the data into the local args array and set up pointers
			ev = event->eventdef;
			formatspec = ev->GetArgFormat();
			numargs = ev->GetNumArgs();
			for( i = 0; i < numargs; i++ )
			{
				offset = ev->GetArgOffset( i );
				data = event->data;
				switch( formatspec[ i ] )
				{
					case D_EVENT_FLOAT :
					case D_EVENT_INTEGER :
						args[ i ] = *reinterpret_cast<int*>( &data[ offset ] );
						break;

					case D_EVENT_VECTOR :
						*reinterpret_cast<idVec3**>( &args[ i ] ) = reinterpret_cast<idVec3*>( &data[ offset ] );
						break;

					case D_EVENT_STRING :
						*reinterpret_cast<const char**>( &args[ i ] ) = reinterpret_cast<const char*>( &data[ offset ] );
						break;

					case D_EVENT_ENTITY :
					case D_EVENT_ENTITY_NULL :
						*reinterpret_cast<idEntity**>( &args[ i ] ) = reinterpret_cast< idEntityPtr<idEntity> * >( &data[ offset ] )->GetEntity();
						break;

					case D_EVENT_TRACE :
						tracePtr = reinterpret_cast<trace_t**>( &args[ i ] );
						if( *reinterpret_cast<bool*>( &data[ offset ] ) )
						{
							*tracePtr = reinterpret_cast<trace_t*>( &data[ offset + sizeof( bool ) ] );

							if( ( *tracePtr )->c.material != NULL )
							{
								// look up the material name to get the material pointer
								materialName = reinterpret_cast<const char*>( &data[ offset + sizeof( bool ) + sizeof( trace_t ) ] );
								( *tracePtr )->c.material = declManager->FindMaterial( materialName, true );
							}
						}
						else
						{
							*tracePtr = NULL;
						}
						break;

					default:
						gameLocal.Error( "idEvent::ServiceFastEvents : Invalid arg format '%s' string for '%s' event.", formatspec, ev->GetName() );
				}
			}

			// the event is removed from its queue & owner chain so that if the object
			// is deleted or re-enters CancelEvents/Schedule, the event won't be freed twice
			if( heapModeActive )
			{
				if( likely( event->heapPos == 0 ) )
				{
					const uint16 poppedIdx = HeapPopImpl<&idEvent::heapPos>( fastHeap, fastHeapCount );
					assert( poppedIdx == topIdx );
					( void )poppedIdx;
				}
				else
				{
					assert( event->heapPos > 0 );
					HeapRemoveAtImpl<&idEvent::heapPos>( fastHeap, fastHeapCount, event->heapPos );
				}
				assert( event->object );
				DetachFromObjectImpl<&idEvent::nextObjEvent, &idEvent::prevObjEvent>( event->object->firstScheduledEvent, topIdx );
				event->inFastHeap = 0;
				if( unlikely( heapVerifyActive ) )
				{
					event->eventNode.Remove();
				}
			}
			else
			{
				event->eventNode.Remove();
				assert( event->object );
			}
			event->object->ProcessEventArgPtr( ev, args );

#if 0
			// event functions may never leave return values on the FPU stack
			// enable this code to check if any event call left values on the FPU stack
			if( !sys->FPU_StackIsEmpty() )
			{
				gameLocal.Error( "idEvent::ServiceEvents %d: %s left a value on the FPU stack\n", num, event->eventdef->GetName() );
			}
#endif

			// return the event to the free list
			event->Free();

			// Don't allow ourselves to stay in here too long.  An abnormally high number
			// of events being processed is evidence of an infinite loop of events.
			num++;
			//puncho start - R1.1: record completed callbacks before the watchdog or a later callback can unwind
			if( num > eventsPassHighWater )
			{
				eventsPassHighWater = num;
			}
			if( num > MAX_EVENTSPERFRAME )
			{
				gameLocal.Error( "idEvent::ServiceFastEvents: %d events serviced in one pass (MAX_EVENTSPERFRAME %d): event loop?", num, MAX_EVENTSPERFRAME );
			}
			//puncho end
		}
	}

	if( unlikely( g_eventCensus.GetBool() ) )
	{
		EventCensus_EnsureInit();
		s_eventCensusWindow.serviceDispatched += ( uint64 )num;
		s_eventCensusTotal.serviceDispatched += ( uint64 )num;
	}
}

/*
================
idEvent::Init
================
*/
void idEvent::Init()
{
	gameLocal.Printf( "Initializing event system\n" );

	if( eventError )
	{
		gameLocal.Error( "%s", eventErrorMsg );
	}

#ifdef CREATE_EVENT_CODE
	void CreateEventCallbackHandler();
	CreateEventCallbackHandler();
	gameLocal.Error( "Wrote event callback handler" );
#endif

	if( initialized )
	{
		gameLocal.Printf( "...already initialized\n" );
		ClearEventList();
		//puncho start - R1.1: process initialization starts both diagnostic peaks over
		eventsHighWater = 0;
		eventsPassHighWater = 0;
		//puncho end
		return;
	}

	ClearEventList();
	//puncho start - R1.1: process initialization starts both diagnostic peaks over
	eventsHighWater = 0;
	eventsPassHighWater = 0;
	//puncho end

	eventDataAllocator.Init();

	gameLocal.Printf( "...%i event definitions\n", idEventDef::NumEventCommands() );

	//puncho start - map scripts on clients (P1-I2)
	// a misspelled name in the client-safe list would silently leave its event skipped on clients
	for( int i = 0; i < ( int )ARRAY_COUNT( clientSafeEvents ); i++ )
	{
		if( idEventDef::FindEvent( clientSafeEvents[ i ] ) == NULL )
		{
			gameLocal.Warning( "client-safe event '%s' is not defined", clientSafeEvents[ i ] );
		}
	}
	//puncho end

	// the event system has started
	initialized = true;
	LatchHeapModeIfEmpty();
}

/*
================
idEvent::Shutdown
================
*/
void idEvent::Shutdown()
{
	gameLocal.Printf( "Shutdown event system\n" );

	if( !initialized )
	{
		gameLocal.Printf( "...not started\n" );
		return;
	}

	ClearEventList();

	eventDataAllocator.Shutdown();

	// say it is now shutdown
	initialized = false;
}

//puncho start - R1.1: map diagnostics preserve queued ownership and reclaim only quiescent detached slots
/*
================
idEvent::NumAllocated
================
*/
int idEvent::NumAllocated()
{
	return eventsAllocated;
}

/*
================
idEvent::HighWater
================
*/
int idEvent::HighWater()
{
	return eventsHighWater;
}

/*
================
idEvent::PassHighWater
================
*/
int idEvent::PassHighWater()
{
	return eventsPassHighWater;
}

/*
================
idEvent::Quiescent
================
*/
bool idEvent::Quiescent()
{
	return eventFramesOpen == 0;
}

/*
================
idEvent::CancelQueuedEvents

Map teardown deletes the owner of every queued event (MapClear, then program.Restart's threads), so their events go
first: a pool that a refusal left full cannot refuse a destructor's post again inside the drop's own teardown, and no
destructor walks a full queue. Detached slots stay for the next map boundary's sweep.
================
*/
void idEvent::CancelQueuedEvents()
{
	if( heapModeActive )
	{
		while( slowHeapCount > 0 )
		{
			const int prev = slowHeapCount;
			EventPool[ slowHeap[ slowHeapCount - 1 ].poolIdx ].Free();
			if( slowHeapCount >= prev )
			{
				gameLocal.Error( "idEvent::CancelQueuedEvents: slowHeap tail slot failed to drain (count=%d)", slowHeapCount );
				break;
			}
		}
		while( fastHeapCount > 0 )
		{
			const int prev = fastHeapCount;
			EventPool[ fastHeap[ fastHeapCount - 1 ].poolIdx ].Free();
			if( fastHeapCount >= prev )
			{
				gameLocal.Error( "idEvent::CancelQueuedEvents: fastHeap tail slot failed to drain (count=%d)", fastHeapCount );
				break;
			}
		}
#if !defined( ID_RETAIL )
		if( unlikely( heapVerifyActive ) )
		{
			VerifyHeapStructure( "CancelQueuedEvents" );
			if( !EventQueue.IsListEmpty() || !FastEventQueue.IsListEmpty() )
			{
				gameLocal.Error( "g_eventHeapVerify: CancelQueuedEvents left %d slow / %d fast nodes in stock list", EventQueue.Num(), FastEventQueue.Num() );
			}
		}
#endif
	}
	else
	{
		idEvent* event;

		while( ( event = EventQueue.Next() ) != NULL )
		{
			event->Free();
		}
		while( ( event = FastEventQueue.Next() ) != NULL )
		{
			event->Free();
		}
	}
	LatchHeapModeIfEmpty();
}

/*
================
idEvent::ResetMapStats
================
*/
void idEvent::ResetMapStats()
{
	if( !initialized )
	{
		return;
	}
	if( eventFramesOpen != 0 )
	{
		gameLocal.Warning( "idEvent::ResetMapStats: an event frame is open, the map-boundary sweep is refused" );
		return;
	}

	int reclaimed = 0;
	for( int i = 0; i < MAX_EVENTS; i++ )
	{
		if( EventPool[ i ].eventdef != NULL && !EventPool[ i ].IsScheduled() )
		{
			// Free never reads object when unscheduled (heapPos < 0), which may already have been deleted.
			EventPool[ i ].Free();
			reclaimed++;
		}
	}
	eventsHighWater = eventsAllocated;
	eventsPassHighWater = 0;
	s_eventCensusWindow = {};
	s_eventCensusTotal = {};
	s_eventCensusLastPrintUs = 0;
	s_eventCensusWasEnabled = false;
	if( reclaimed )
	{
		gameLocal.Printf( "idEvent::ResetMapStats: %d detached events reclaimed\n", reclaimed );
	}
	LatchHeapModeIfEmpty();
}

/*
================
idEvent::ListEvents
================
*/
void idEvent::ListEvents()
{
	if( !initialized )
	{
		gameLocal.Printf( "listEvents: event system not started\n" );
		return;
	}
	if( eventFramesOpen != 0 )
	{
		gameLocal.Printf( "listEvents: refused, an event frame is open\n" );
		return;
	}

	const int slow = heapModeActive ? slowHeapCount : EventQueue.Num();
	const int fast = heapModeActive ? fastHeapCount : FastEventQueue.Num();
	const int freeSlots = FreeEvents.Num();
	const int detached = eventsAllocated - slow - fast;
	gameLocal.Printf( "listEvents: slow %d fast %d free %d allocated %d detached %d high %d pass %d (MAX_EVENTS %d) heapMode %d verify %d\n",
					  slow, fast, freeSlots, eventsAllocated, detached, eventsHighWater, eventsPassHighWater, MAX_EVENTS,
					  heapModeActive ? 1 : 0, heapVerifyActive ? 1 : 0 );
	if( eventsAllocated + freeSlots != MAX_EVENTS || detached < 0 )
	{
		gameLocal.Warning( "listEvents: census broken: allocated %d + free %d != MAX_EVENTS %d or detached %d < 0", eventsAllocated, freeSlots, MAX_EVENTS, detached );
	}
	if( heapVerifyActive )
	{
		const int listSlow = EventQueue.Num();
		const int listFast = FastEventQueue.Num();
		if( slowHeapCount != listSlow || fastHeapCount != listFast )
		{
			gameLocal.Warning( "listEvents: g_eventHeapVerify mismatch: heap (slow %d fast %d) != list (slow %d fast %d)", slowHeapCount, fastHeapCount, listSlow, listFast );
		}
	}
	if( g_eventCensus.GetBool() || ( s_eventCensusTotal.scheduleCalls + s_eventCensusTotal.cancelCallsTotal + s_eventCensusTotal.serviceDispatched ) > 0 )
	{
		const double zeroPct = ( s_eventCensusTotal.cancelCallsTotal > 0 )
							   ? ( 100.0 * ( double )s_eventCensusTotal.cancelCallsZeroPending / ( double )s_eventCensusTotal.cancelCallsTotal )
							   : 0.0;
		gameLocal.Printf( "eventCensus (total): sched %llu (steps %llu max %llu) | cancel %llu zeroPend %llu (%.1f%%) steps %llu removed %llu | serviced %llu | qSlow %u qFast %u qMax %u\n",
						  ( unsigned long long )s_eventCensusTotal.scheduleCalls,
						  ( unsigned long long )s_eventCensusTotal.scheduleWalkSteps,
						  ( unsigned long long )s_eventCensusTotal.scheduleWalkStepsMax,
						  ( unsigned long long )s_eventCensusTotal.cancelCallsTotal,
						  ( unsigned long long )s_eventCensusTotal.cancelCallsZeroPending,
						  zeroPct,
						  ( unsigned long long )s_eventCensusTotal.cancelWalkSteps,
						  ( unsigned long long )s_eventCensusTotal.cancelEventsRemoved,
						  ( unsigned long long )s_eventCensusTotal.serviceDispatched,
						  ( unsigned int )slow,
						  ( unsigned int )fast,
						  s_eventCensusTotal.queueDepthMax );
	}
}
//puncho end

/*
================
idEvent::Save
================
*/
void idEvent::Save( idSaveGame* savefile )
{
	// RB: for missing D_EVENT_STRING
	idStr s;
	// RB end

	auto SaveSlowEvent = [&]( idEvent* event )
	{
		savefile->WriteInt( event->time );
		savefile->WriteString( event->eventdef->GetName() );
		savefile->WriteString( event->typeinfo->classname );
		savefile->WriteObject( event->object );
		savefile->WriteInt( event->eventdef->GetArgSize() );
		const char* format = event->eventdef->GetArgFormat();
		int i, size;
		for( i = 0, size = 0; i < event->eventdef->GetNumArgs(); ++i )
		{
			byte* dataPtr = &event->data[ event->eventdef->GetArgOffset( i ) ];
			switch( format[ i ] )
			{
				case D_EVENT_FLOAT :
					savefile->WriteFloat( *reinterpret_cast<float*>( dataPtr ) );
					// RB: 64 bit fix, changed sizeof( float ) to sizeof( intptr_t )
					size += sizeof( intptr_t );
					// RB end
					break;
				case D_EVENT_INTEGER :
					// RB: 64 bit fix, changed sizeof( int ) to sizeof( intptr_t )
					savefile->WriteInt( *reinterpret_cast<int*>( dataPtr ) );
					size += sizeof( intptr_t );
					break;
				// RB end
				case D_EVENT_ENTITY :
				case D_EVENT_ENTITY_NULL :
					// RB: 64 bit fix, changed alignment to sizeof( intptr_t )
					reinterpret_cast< idEntityPtr<idEntity> * >( dataPtr )->Save( savefile );
					size += sizeof( intptr_t );
					// RB end
					break;
				case D_EVENT_VECTOR :
					savefile->WriteVec3( *reinterpret_cast<idVec3*>( dataPtr ) );
					// RB: 64 bit fix, changed sizeof( int ) to E_EVENT_SIZEOF_VEC
					size += E_EVENT_SIZEOF_VEC;
					// RB end
					break;
#if 1
				// RB: added missing D_EVENT_STRING case
				case D_EVENT_STRING :
					s.Clear();
					s.Append( reinterpret_cast<char*>( dataPtr ) );
					savefile->WriteString( s );
					//size += s.Length();
					size += MAX_STRING_LEN;
					break;
					// RB end
#endif
				case D_EVENT_TRACE :
				{
					const bool validTrace = *reinterpret_cast<bool*>( dataPtr );
					savefile->WriteBool( validTrace );
					size += sizeof( bool );
					if( validTrace )
					{
						size += sizeof( trace_t );
						const trace_t& t = *reinterpret_cast<trace_t*>( dataPtr + sizeof( bool ) );
						SaveTrace( savefile, t );
						if( t.c.material )
						{
							size += MAX_STRING_LEN;
							char* str = reinterpret_cast<char*>( dataPtr + sizeof( bool ) + sizeof( trace_t ) );
							savefile->Write( str, MAX_STRING_LEN );
						}
					}
					break;
				}
				default:
					break;
			}
		}
		assert( size == ( int )event->eventdef->GetArgSize() );
	};

	auto SaveFastEvent = [&]( idEvent* event )
	{
		savefile->WriteInt( event->time );
		savefile->WriteString( event->eventdef->GetName() );
		savefile->WriteString( event->typeinfo->classname );
		savefile->WriteObject( event->object );
		savefile->WriteInt( event->eventdef->GetArgSize() );
		//puncho start - P2b.2.7: as Restore reads it; a zero-size Write moves no byte but leaves the stream trace an
		// entry no read matches (testSaveRoundTrip on ai_harness with a pending <immediateremove>)
		if( event->eventdef->GetArgSize() )
		{
			savefile->Write( event->data, event->eventdef->GetArgSize() );
		}
		//puncho end
	};

	if( heapModeActive )
	{
#if !defined( ID_RETAIL )
		if( unlikely( heapVerifyActive ) )
		{
			VerifyHeapStructure( "Save" );
		}
#endif
		for( int k = 0; k < slowHeapCount; k++ )
		{
			s_saveOrder[ k ] = ( uint16 )k;
		}
		std::sort( s_saveOrder, s_saveOrder + slowHeapCount, []( uint16 a, uint16 b )
		{
			return HeapLess( slowHeap[ a ], slowHeap[ b ] );
		} );

		if( unlikely( heapVerifyActive ) )
		{
			idEvent* listEv = EventQueue.Next();
			for( int k = 0; k < slowHeapCount; k++ )
			{
				idEvent* heapEv = &EventPool[ slowHeap[ s_saveOrder[ k ] ].poolIdx ];
				if( listEv != heapEv )
				{
					gameLocal.Error( "g_eventHeapVerify: Save slow queue order mismatch at index %d (heap=%p, list=%p)", k, ( const void* )heapEv, ( const void* )listEv );
				}
				listEv = listEv ? listEv->eventNode.Next() : NULL;
			}
			if( listEv != NULL )
			{
				gameLocal.Error( "g_eventHeapVerify: Save slow queue count mismatch (heap=%d, list=%d)", slowHeapCount, EventQueue.Num() );
			}
		}

		savefile->WriteInt( slowHeapCount );
		for( int k = 0; k < slowHeapCount; k++ )
		{
			SaveSlowEvent( &EventPool[ slowHeap[ s_saveOrder[ k ] ].poolIdx ] );
		}

		// Save the Fast EventQueue
		for( int k = 0; k < fastHeapCount; k++ )
		{
			s_saveOrder[ k ] = ( uint16 )k;
		}
		std::sort( s_saveOrder, s_saveOrder + fastHeapCount, []( uint16 a, uint16 b )
		{
			return HeapLess( fastHeap[ a ], fastHeap[ b ] );
		} );

		if( unlikely( heapVerifyActive ) )
		{
			idEvent* listEv = FastEventQueue.Next();
			for( int k = 0; k < fastHeapCount; k++ )
			{
				idEvent* heapEv = &EventPool[ fastHeap[ s_saveOrder[ k ] ].poolIdx ];
				if( listEv != heapEv )
				{
					gameLocal.Error( "g_eventHeapVerify: Save fast queue order mismatch at index %d (heap=%p, list=%p)", k, ( const void* )heapEv, ( const void* )listEv );
				}
				listEv = listEv ? listEv->eventNode.Next() : NULL;
			}
			if( listEv != NULL )
			{
				gameLocal.Error( "g_eventHeapVerify: Save fast queue count mismatch (heap=%d, list=%d)", fastHeapCount, FastEventQueue.Num() );
			}
		}

		savefile->WriteInt( fastHeapCount );
		for( int k = 0; k < fastHeapCount; k++ )
		{
			SaveFastEvent( &EventPool[ fastHeap[ s_saveOrder[ k ] ].poolIdx ] );
		}
		return;
	}

	savefile->WriteInt( EventQueue.Num() );

	idEvent* event = EventQueue.Next();
	while( event != NULL )
	{
		SaveSlowEvent( event );
		event = event->eventNode.Next();
	}

	// Save the Fast EventQueue
	savefile->WriteInt( FastEventQueue.Num() );

	event = FastEventQueue.Next();
	while( event != NULL )
	{
		SaveFastEvent( event );
		event = event->eventNode.Next();
	}
}

/*
================
idEvent::Restore
================
*/
void idEvent::Restore( idRestoreGame* savefile )
{
	// Latch BEFORE idEventFrameScope opens (LatchHeapModeIfEmpty requires eventFramesOpen == 0).
	LatchHeapModeIfEmpty();

	const int preSlow = heapModeActive ? slowHeapCount : EventQueue.Num();
	const int preFast = heapModeActive ? fastHeapCount : FastEventQueue.Num();
	if( preSlow != 0 || preFast != 0 )
	{
		if( heapVerifyActive )
		{
			gameLocal.Error( "g_eventHeapVerify: idEvent::Restore called with non-empty event queues (slow %d, fast %d)", preSlow, preFast );
		}
		gameLocal.Warning( "idEvent::Restore: restoring into non-empty event queues (slow %d, fast %d)", preSlow, preFast );
	}

	idEventFrameScope frame;	//puncho - R1.1: payload errors can leave detached owned slots
	char*    str;
	int		num, argsize, i, j, size;
	idStr	name;
	byte* dataPtr;
	idEvent*	event;
	const char*	format;
	// RB: for missing D_EVENT_STRING
	idStr s;
	// RB end

	savefile->ReadInt( num );
	//puncho start - R1.1: refuse a count that cannot fit before taking any slot
	if( num < 0 || num > MAX_EVENTS - eventsAllocated )
	{
		gameLocal.Error( "idEvent::Restore: invalid %s count %d (%d of MAX_EVENTS %d free)", "slow", num, MAX_EVENTS - eventsAllocated, MAX_EVENTS );
	}
	//puncho end

	for( i = 0; i < num; i++ )
	{
		//puncho start - R1.1: validate metadata before ownership; gameLocal.Error avoids restore-list double deletion
		int eventTime;
		idClass* eventObject;
		savefile->ReadInt( eventTime );

		// read the event name
		savefile->ReadString( name );
		const idEventDef* evdef = idEventDef::FindEvent( name );
		if( evdef == NULL )
		{
			gameLocal.Error( "idEvent::Restore: unknown event '%s'", name.c_str() );
			return;
		}

		// read the classtype
		savefile->ReadString( name );
		const idTypeInfo* eventType = idClass::GetClass( name );
		if( eventType == NULL )
		{
			gameLocal.Error( "idEvent::Restore: unknown class '%s' on event '%s'", name.c_str(), evdef->GetName() );
			return;
		}

		savefile->ReadObject( eventObject );
		if( eventObject == NULL )
		{
			gameLocal.Error( "idEvent::Restore: NULL object on %s event '%s'", "slow", evdef->GetName() );
			return;
		}

		// read the args
		savefile->ReadInt( argsize );
		if( argsize != ( int )evdef->GetArgSize() )
		{
			gameLocal.Error( "idEvent::Restore: arg size (%d) doesn't match saved arg size(%d) on event '%s'", ( int )evdef->GetArgSize(), argsize, evdef->GetName() );
		}
		if( FreeEvents.IsListEmpty() )
		{
			gameLocal.Error( "idEvent::Restore : No more free events" );
		}
		event = Take( evdef );
		event->time = eventTime;
		event->typeinfo = eventType;
		event->object = eventObject;
		//puncho end
		if( argsize )
		{
			event->data = eventDataAllocator.Alloc( argsize );
			format = event->eventdef->GetArgFormat();
			assert( format );
			for( j = 0, size = 0; j < event->eventdef->GetNumArgs(); ++j )
			{
				dataPtr = &event->data[ event->eventdef->GetArgOffset( j ) ];
				switch( format[ j ] )
				{
					case D_EVENT_FLOAT :
						savefile->ReadFloat( *reinterpret_cast<float*>( dataPtr ) );
						// RB: 64 bit fix, changed sizeof( float ) to sizeof( intptr_t )
						size += sizeof( intptr_t );
						// RB end
						break;
					case D_EVENT_INTEGER :
						// RB: 64 bit fix
						savefile->ReadInt( *reinterpret_cast<int*>( dataPtr ) );
						size += sizeof( intptr_t );
						break;
					// RB end
					case D_EVENT_ENTITY :
					case D_EVENT_ENTITY_NULL :
						// RB: 64 bit fix, changed alignment to sizeof( intptr_t )
						reinterpret_cast<idEntityPtr<idEntity> *>( dataPtr )->Restore( savefile );
						size += sizeof( intptr_t );
						// RB end
						break;
					case D_EVENT_VECTOR :
						savefile->ReadVec3( *reinterpret_cast<idVec3*>( dataPtr ) );
						// RB: 64 bit fix, changed sizeof( int ) to E_EVENT_SIZEOF_VEC
						size += E_EVENT_SIZEOF_VEC;
						// RB end
						break;
#if 1
					// RB: added missing D_EVENT_STRING case
					case D_EVENT_STRING :
						savefile->ReadString( s );
						//idStr::Copynz(reinterpret_cast<char *>( dataPtr ), s, s.Length() );
						//size += s.Length();
						idStr::Copynz( reinterpret_cast<char*>( dataPtr ), s, MAX_STRING_LEN );
						size += MAX_STRING_LEN;
						break;
						// RB end
#endif
					case D_EVENT_TRACE :
						savefile->ReadBool( *reinterpret_cast<bool*>( dataPtr ) );
						size += sizeof( bool );
						if( *reinterpret_cast<bool*>( dataPtr ) )
						{
							size += sizeof( trace_t );
							trace_t& t = *reinterpret_cast<trace_t*>( dataPtr + sizeof( bool ) );
							RestoreTrace( savefile,  t ) ;
							if( t.c.material )
							{
								size += MAX_STRING_LEN;
								str = reinterpret_cast<char*>( dataPtr + sizeof( bool ) + sizeof( trace_t ) );
								savefile->Read( str, MAX_STRING_LEN );
							}
						}
						break;
					default:
						break;
				}
			}
			assert( size == ( int )event->eventdef->GetArgSize() );
		}
		else
		{
			event->data = NULL;
		}
		//puncho - R1.1: publish only after the payload is decoded
		if( heapModeActive )
		{
			const uint16 poolIdx = EventPoolIndex( event );
			event->inFastHeap = 0;
			HeapPushImpl<&idEvent::heapPos>( slowHeap, slowHeapCount, poolIdx, event->time, ++nextScheduleSeq );
			AttachToObjectImpl<&idEvent::nextObjEvent, &idEvent::prevObjEvent>( event->object->firstScheduledEvent, poolIdx );
			if( unlikely( heapVerifyActive ) )
			{
				event->eventNode.AddToEnd( EventQueue );
			}
		}
		else
		{
			event->eventNode.AddToEnd( EventQueue );
		}
	}

	// Restore the Fast EventQueue
	savefile->ReadInt( num );
	//puncho start - R1.1: slow ownership already counts against the fast queue's admission
	if( num < 0 || num > MAX_EVENTS - eventsAllocated )
	{
		gameLocal.Error( "idEvent::Restore: invalid %s count %d (%d of MAX_EVENTS %d free)", "fast", num, MAX_EVENTS - eventsAllocated, MAX_EVENTS );
	}
	//puncho end

	for( i = 0; i < num; i++ )
	{
		//puncho start - R1.1: validate metadata before ownership; gameLocal.Error avoids restore-list double deletion
		int eventTime;
		idClass* eventObject;
		savefile->ReadInt( eventTime );

		// read the event name
		savefile->ReadString( name );
		const idEventDef* evdef = idEventDef::FindEvent( name );
		if( evdef == NULL )
		{
			gameLocal.Error( "idEvent::Restore: unknown event '%s'", name.c_str() );
			return;
		}

		// read the classtype
		savefile->ReadString( name );
		const idTypeInfo* eventType = idClass::GetClass( name );
		if( eventType == NULL )
		{
			gameLocal.Error( "idEvent::Restore: unknown class '%s' on event '%s'", name.c_str(), evdef->GetName() );
			return;
		}

		savefile->ReadObject( eventObject );
		if( eventObject == NULL )
		{
			gameLocal.Error( "idEvent::Restore: NULL object on %s event '%s'", "fast", evdef->GetName() );
			return;
		}

		// read the args
		savefile->ReadInt( argsize );
		if( argsize != ( int )evdef->GetArgSize() )
		{
			gameLocal.Error( "idEvent::Restore: arg size (%d) doesn't match saved arg size(%d) on event '%s'", ( int )evdef->GetArgSize(), argsize, evdef->GetName() );
		}
		if( FreeEvents.IsListEmpty() )
		{
			gameLocal.Error( "idEvent::Restore : No more free events" );
		}
		event = Take( evdef );
		event->time = eventTime;
		event->typeinfo = eventType;
		event->object = eventObject;
		//puncho end
		if( argsize )
		{
			event->data = eventDataAllocator.Alloc( argsize );
			savefile->Read( event->data, argsize );
		}
		else
		{
			event->data = NULL;
		}
		//puncho - R1.1: publish only after the payload is decoded
		if( heapModeActive )
		{
			const uint16 poolIdx = EventPoolIndex( event );
			event->inFastHeap = 1;
			HeapPushImpl<&idEvent::heapPos>( fastHeap, fastHeapCount, poolIdx, event->time, ++nextScheduleSeq );
			AttachToObjectImpl<&idEvent::nextObjEvent, &idEvent::prevObjEvent>( event->object->firstScheduledEvent, poolIdx );
			if( unlikely( heapVerifyActive ) )
			{
				event->eventNode.AddToEnd( FastEventQueue );
			}
		}
		else
		{
			event->eventNode.AddToEnd( FastEventQueue );
		}
	}
#if !defined( ID_RETAIL )
	if( unlikely( heapVerifyActive ) )
	{
		VerifyHeapStructure( "Restore" );
	}
#endif
}

/*
 ================
 idEvent::ReadTrace

 idRestoreGame has a ReadTrace procedure, but unfortunately idEvent wants the material
 string name at the of the data structure rather than in the middle
 ================
 */
void idEvent::RestoreTrace( idRestoreGame* savefile, trace_t& trace )
{
	savefile->ReadFloat( trace.fraction );
	savefile->ReadVec3( trace.endpos );
	savefile->ReadMat3( trace.endAxis );
	savefile->ReadInt( ( int& )trace.c.type );
	savefile->ReadVec3( trace.c.point );
	savefile->ReadVec3( trace.c.normal );
	savefile->ReadFloat( trace.c.dist );
	savefile->ReadInt( trace.c.contents );
	savefile->ReadInt( ( int& )trace.c.material );
	savefile->ReadInt( trace.c.contents );
	savefile->ReadInt( trace.c.modelFeature );
	savefile->ReadInt( trace.c.trmFeature );
	savefile->ReadInt( trace.c.id );
}

/*
 ================
 idEvent::WriteTrace

 idSaveGame has a WriteTrace procedure, but unfortunately idEvent wants the material
 string name at the of the data structure rather than in the middle
================
 */
void idEvent::SaveTrace( idSaveGame* savefile, const trace_t& trace )
{
	savefile->WriteFloat( trace.fraction );
	savefile->WriteVec3( trace.endpos );
	savefile->WriteMat3( trace.endAxis );
	savefile->WriteInt( trace.c.type );
	savefile->WriteVec3( trace.c.point );
	savefile->WriteVec3( trace.c.normal );
	savefile->WriteFloat( trace.c.dist );
	savefile->WriteInt( trace.c.contents );
	savefile->WriteInt( ( int& )trace.c.material );
	savefile->WriteInt( trace.c.contents );
	savefile->WriteInt( trace.c.modelFeature );
	savefile->WriteInt( trace.c.trmFeature );
	savefile->WriteInt( trace.c.id );
}



#ifdef CREATE_EVENT_CODE
/*
================
CreateEventCallbackHandler
================
*/
void CreateEventCallbackHandler()
{
	int num;
	int count;
	int i, j, k;
	char argString[ D_EVENT_MAXARGS + 1 ];
	idStr string1;
	idStr string2;
	idFile* file;

	file = fileSystem->OpenFileWrite( "Callbacks.cpp" );

	file->Printf( "// generated file - see CREATE_EVENT_CODE\n\n" );

	for( i = 1; i <= D_EVENT_MAXARGS; i++ )
	{

		file->Printf( "\t/*******************************************************\n\n\t\t%d args\n\n\t*******************************************************/\n\n", i );

		for( j = 0; j < ( 1 << i ); j++ )
		{
			for( k = 0; k < i; k++ )
			{
				argString[ k ] = j & ( 1 << k ) ? 'f' : 'i';
			}
			argString[ i ] = '\0';

			string1.Empty();
			string2.Empty();

			for( k = 0; k < i; k++ )
			{
				if( j & ( 1 << k ) )
				{
					string1 += "const float";
					string2 += va( "*( float * )&data[ %d ]", k );
				}
				else
				{
					// RB: 64 bit fix, changed int to intptr_t
					string1 += "const intptr_t";
					// RB end
					string2 += va( "data[ %d ]", k );
				}

				if( k < i - 1 )
				{
					string1 += ", ";
					string2 += ", ";
				}
			}

			file->Printf( "\tcase %d :\n\t\ttypedef void ( idClass::*eventCallback_%s_t )( %s );\n", ( 1 << ( i + D_EVENT_MAXARGS ) ) + j, argString, string1.c_str() );
			file->Printf( "\t\t( this->*( eventCallback_%s_t )callback )( %s );\n\t\tbreak;\n\n", argString, string2.c_str() );

		}
	}

	fileSystem->CloseFile( file );
}

#endif
