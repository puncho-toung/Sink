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

#include "precompiled.h"
#pragma hdrstop

#include "Game_local.h"

#if defined( USE_SOUND_MIXER )
#include "../tools/imgui/soundeditor/SoundEditor.h"	// puncho - DLE3b (R-DLE-3): the session's world epoch
#endif


/*
===============================================================================

	Ingame cursor.

===============================================================================
*/

CLASS_DECLARATION( idEntity, idCursor3D )
END_CLASS

/*
===============
idCursor3D::idCursor3D
===============
*/
idCursor3D::idCursor3D()
{
	draggedPosition.Zero();
}

/*
===============
idCursor3D::~idCursor3D
===============
*/
idCursor3D::~idCursor3D()
{
}

/*
===============
idCursor3D::Spawn
===============
*/
void idCursor3D::Spawn()
{
}

/*
===============
idCursor3D::Present
===============
*/
void idCursor3D::Present()
{
	// don't present to the renderer if the entity hasn't changed
	if( !( GetThinkFlags() & TH_UPDATEVISUALS ) )
	{
		return;
	}
	BecomeInactive( TH_UPDATEVISUALS );

	const idVec3& origin = GetPhysics()->GetOrigin();
	const idMat3& axis = GetPhysics()->GetAxis();
	gameRenderWorld->DebugArrow( colorYellow, origin + axis[1] * -5.0f + axis[2] * 5.0f, origin, 2 );
	gameRenderWorld->DebugArrow( colorRed, origin, draggedPosition, 2 );
}

/*
===============
idCursor3D::Think
===============
*/
void idCursor3D::Think()
{
	if( GetThinkFlags() & TH_THINK )
	{
		drag.Evaluate( gameLocal.time );
	}
	Present();
}


/*
===============================================================================

	Allows entities to be dragged through the world with physics.

===============================================================================
*/

#define MAX_DRAG_TRACE_DISTANCE			2048.0f

/*
==============
idDragEntity::idDragEntity
==============
*/
idDragEntity::idDragEntity()
{
	cursor = NULL;
	Clear();
}

/*
==============
idDragEntity::~idDragEntity
==============
*/
idDragEntity::~idDragEntity()
{
	StopDrag();
	selected = NULL;
	delete cursor;
	cursor = NULL;
}


/*
==============
idDragEntity::Clear
==============
*/
void idDragEntity::Clear()
{
	dragEnt			= NULL;
	joint			= INVALID_JOINT;
	id				= 0;
	localEntityPoint.Zero();
	localPlayerPoint.Zero();
	bodyName.Clear();
	selected		= NULL;
}

/*
==============
idDragEntity::StopDrag
==============
*/
void idDragEntity::StopDrag()
{
	dragEnt = NULL;
	if( cursor )
	{
		cursor->BecomeInactive( TH_THINK );
	}
}

/*
==============
idDragEntity::Update
==============
*/
void idDragEntity::Update( idPlayer* player )
{
	idVec3 viewPoint, origin;
	idMat3 viewAxis, axis;
	trace_t trace;
	idEntity* newEnt = NULL;
	idAngles angles;
	jointHandle_t newJoint = INVALID_JOINT;
	idStr newBodyName;

	player->GetViewPos( viewPoint, viewAxis );

	// if no entity selected for dragging
	if( !dragEnt.GetEntity() )
	{

		if( player->usercmd.buttons & BUTTON_ATTACK )
		{

			gameLocal.clip.TracePoint( trace, viewPoint, viewPoint + viewAxis[0] * MAX_DRAG_TRACE_DISTANCE, ( CONTENTS_SOLID | CONTENTS_RENDERMODEL | CONTENTS_BODY ), player );
			if( trace.fraction < 1.0f )
			{

				newEnt = gameLocal.entities[ trace.c.entityNum ];
				if( newEnt )
				{

					if( newEnt->GetBindMaster() )
					{
						if( newEnt->GetBindJoint() )
						{
							trace.c.id = JOINT_HANDLE_TO_CLIPMODEL_ID( newEnt->GetBindJoint() );
						}
						else
						{
							trace.c.id = newEnt->GetBindBody();
						}
						newEnt = newEnt->GetBindMaster();
					}

					if( newEnt->IsType( idAFEntity_Base::Type ) && static_cast<idAFEntity_Base*>( newEnt )->IsActiveAF() )
					{
						idAFEntity_Base* af = static_cast<idAFEntity_Base*>( newEnt );

						// joint being dragged
						newJoint = CLIPMODEL_ID_TO_JOINT_HANDLE( trace.c.id );
						// get the body id from the trace model id which might be a joint handle
						trace.c.id = af->BodyForClipModelId( trace.c.id );
						// get the name of the body being dragged
						newBodyName = af->GetAFPhysics()->GetBody( trace.c.id )->GetName();

					}
					else if( !newEnt->IsType( idWorldspawn::Type ) )
					{

						if( trace.c.id < 0 )
						{
							newJoint = CLIPMODEL_ID_TO_JOINT_HANDLE( trace.c.id );
						}
						else
						{
							newJoint = INVALID_JOINT;
						}
						newBodyName = "";

					}
					else
					{

						newJoint = INVALID_JOINT;
						newEnt = NULL;
					}
				}
				if( newEnt )
				{
					dragEnt = newEnt;
					selected = newEnt;
					joint = newJoint;
					id = trace.c.id;
					bodyName = newBodyName;

					if( !cursor )
					{
						cursor = ( idCursor3D* )gameLocal.SpawnEntityType( idCursor3D::Type );
					}

					idPhysics* phys = dragEnt.GetEntity()->GetPhysics();
					localPlayerPoint = ( trace.c.point - viewPoint ) * viewAxis.Transpose();
					origin = phys->GetOrigin( id );
					axis = phys->GetAxis( id );
					localEntityPoint = ( trace.c.point - origin ) * axis.Transpose();

					cursor->drag.Init( g_dragDamping.GetFloat() );
					cursor->drag.SetPhysics( phys, id, localEntityPoint );
					cursor->Show();

					if( phys->IsType( idPhysics_AF::Type ) ||
							phys->IsType( idPhysics_RigidBody::Type ) ||
							phys->IsType( idPhysics_Monster::Type ) )
					{
						cursor->BecomeActive( TH_THINK );
					}
				}
			}
		}
	}

	// if there is an entity selected for dragging
	idEntity* drag = dragEnt.GetEntity();
	if( drag )
	{

		if( !( player->usercmd.buttons & BUTTON_ATTACK ) )
		{
			StopDrag();
			return;
		}

		cursor->SetOrigin( viewPoint + localPlayerPoint * viewAxis );
		cursor->SetAxis( viewAxis );

		cursor->drag.SetDragPosition( cursor->GetPhysics()->GetOrigin() );

		renderEntity_t* renderEntity = drag->GetRenderEntity();
		idAnimator* dragAnimator = drag->GetAnimator();

		if( joint != INVALID_JOINT && renderEntity != NULL && dragAnimator != NULL )
		{
			dragAnimator->GetJointTransform( joint, gameLocal.time, cursor->draggedPosition, axis );
			cursor->draggedPosition = renderEntity->origin + cursor->draggedPosition * renderEntity->axis;
			gameRenderWorld->DrawText( va( "%s\n%s\n%s, %s", drag->GetName(), drag->GetType()->classname, dragAnimator->GetJointName( joint ), bodyName.c_str() ), cursor->GetPhysics()->GetOrigin(), 0.1f, colorWhite, viewAxis, 1 );
		}
		else
		{
			cursor->draggedPosition = cursor->GetPhysics()->GetOrigin();
			gameRenderWorld->DrawText( va( "%s\n%s\n%s", drag->GetName(), drag->GetType()->classname, bodyName.c_str() ), cursor->GetPhysics()->GetOrigin(), 0.1f, colorWhite, viewAxis, 1 );
		}
	}

	// if there is a selected entity
	if( selected.GetEntity() && g_dragShowSelection.GetBool() )
	{
		// draw the bbox of the selected entity
		renderEntity_t* renderEntity = selected.GetEntity()->GetRenderEntity();
		if( renderEntity )
		{
			gameRenderWorld->DebugBox( colorYellow, idBox( renderEntity->bounds, renderEntity->origin, renderEntity->axis ) );
		}
	}
}

/*
==============
idDragEntity::SetSelected
==============
*/
void idDragEntity::SetSelected( idEntity* ent )
{
	selected = ent;
	StopDrag();
}

/*
==============
idDragEntity::DeleteSelected
==============
*/
void idDragEntity::DeleteSelected()
{
	delete selected.GetEntity();
	selected = NULL;
	StopDrag();
}

/*
==============
idDragEntity::BindSelected
==============
*/
void idDragEntity::BindSelected()
{
	int num, largestNum;
	idLexer lexer;
	idToken type, bodyName;
	idStr key, value, bindBodyName;
	const idKeyValue* kv;
	idAFEntity_Base* af;

	af = static_cast<idAFEntity_Base*>( dragEnt.GetEntity() );

	if( !af || !af->IsType( idAFEntity_Base::Type ) || !af->IsActiveAF() )
	{
		return;
	}

	bindBodyName = af->GetAFPhysics()->GetBody( id )->GetName();
	largestNum = 1;

	// parse all the bind constraints
	kv = af->spawnArgs.MatchPrefix( "bindConstraint ", NULL );
	while( kv )
	{
		key = kv->GetKey();
		key.Strip( "bindConstraint " );
		if( sscanf( key, "bind%d", &num ) )
		{
			if( num >= largestNum )
			{
				largestNum = num + 1;
			}
		}

		lexer.LoadMemory( kv->GetValue(), kv->GetValue().Length(), kv->GetKey() );
		lexer.ReadToken( &type );
		lexer.ReadToken( &bodyName );
		lexer.FreeSource();

		// if there already exists a bind constraint for this body
		if( bodyName.Icmp( bindBodyName ) == 0 )
		{
			// delete the bind constraint
			af->spawnArgs.Delete( kv->GetKey() );
			kv = NULL;
		}

		kv = af->spawnArgs.MatchPrefix( "bindConstraint ", kv );
	}

	sprintf( key, "bindConstraint bind%d", largestNum );
	sprintf( value, "ballAndSocket %s %s", bindBodyName.c_str(), af->GetAnimator()->GetJointName( joint ) );

	af->spawnArgs.Set( key, value );
	af->spawnArgs.Set( "bind", "worldspawn" );
	af->Bind( gameLocal.world, true );
}

/*
==============
idDragEntity::UnbindSelected
==============
*/
void idDragEntity::UnbindSelected()
{
	const idKeyValue* kv;
	idAFEntity_Base* af;

	af = static_cast<idAFEntity_Base*>( selected.GetEntity() );

	if( !af || !af->IsType( idAFEntity_Base::Type ) || !af->IsActiveAF() )
	{
		return;
	}

	// unbind the selected entity
	af->Unbind();

	// delete all the bind constraints
	kv = selected.GetEntity()->spawnArgs.MatchPrefix( "bindConstraint ", NULL );
	while( kv )
	{
		selected.GetEntity()->spawnArgs.Delete( kv->GetKey() );
		kv = selected.GetEntity()->spawnArgs.MatchPrefix( "bindConstraint ", NULL );
	}

	// delete any bind information
	af->spawnArgs.Delete( "bind" );
	af->spawnArgs.Delete( "bindToJoint" );
	af->spawnArgs.Delete( "bindToBody" );
}


/*
===============================================================================

	Handles ingame entity editing.

===============================================================================
*/

/*
==============
idEditEntities::idEditEntities
==============
*/
idEditEntities::idEditEntities()
{
	selectableEntityClasses.Clear();
	nextSelectTime = 0;
}

/*
=============
idEditEntities::SelectEntity
=============
*/
bool idEditEntities::SelectEntity( const idVec3& origin, const idVec3& dir, const idEntity* skip )
{
	idVec3		end;
	idEntity*	ent;

	if( !g_editEntityMode.GetInteger() || selectableEntityClasses.Num() == 0 )
	{
		return false;
	}

	if( gameLocal.time < nextSelectTime )
	{
		return true;
	}
	nextSelectTime = gameLocal.time + 300;

	end = origin + dir * 4096.0f;

	ent = NULL;
	for( int i = 0; i < selectableEntityClasses.Num(); i++ )
	{
		ent = gameLocal.FindTraceEntity( origin, end, *selectableEntityClasses[i].typeInfo, skip );
		if( ent )
		{
			break;
		}
	}
	if( ent )
	{
		ClearSelectedEntities();
		if( EntityIsSelectable( ent ) )
		{
			AddSelectedEntity( ent );
			gameLocal.Printf( "entity #%d: %s '%s'\n", ent->entityNumber, ent->GetClassname(), ent->name.c_str() );
			ent->ShowEditingDialog();
			return true;
		}
	}
	return false;
}

/*
=============
idEditEntities::AddSelectedEntity
=============
*/
void idEditEntities::AddSelectedEntity( idEntity* ent )
{
	ent->fl.selected = true;
	selectedEntities.AddUnique( ent );
}

/*
==============
idEditEntities::RemoveSelectedEntity
==============
*/
void idEditEntities::RemoveSelectedEntity( idEntity* ent )
{
	if( selectedEntities.Find( ent ) )
	{
		selectedEntities.Remove( ent );
	}
}

/*
=============
idEditEntities::ClearSelectedEntities
=============
*/
void idEditEntities::ClearSelectedEntities()
{
	int i, count;

	count = selectedEntities.Num();
	for( i = 0; i < count; i++ )
	{
		selectedEntities[i]->fl.selected = false;
	}
	selectedEntities.Clear();
}


/*
=============
idEditEntities::EntityIsSelectable
=============
*/
bool idEditEntities::EntityIsSelectable( idEntity* ent, idVec4* color, idStr* text )
{
	for( int i = 0; i < selectableEntityClasses.Num(); i++ )
	{
		if( ent->GetType() == selectableEntityClasses[i].typeInfo )
		{
			if( text )
			{
				*text = selectableEntityClasses[i].textKey;
			}
			if( color )
			{
				if( ent->fl.selected )
				{
					*color = colorRed;
				}
				else
				{
					switch( i )
					{
						case 1 :
							*color = colorYellow;
							break;
						case 2 :
							*color = colorBlue;
							break;
						default:
							*color = colorGreen;
					}
				}
			}
			return true;
		}
	}
	return false;
}

/*
=============
idEditEntities::DisplayEntities
=============
*/
void idEditEntities::DisplayEntities()
{
	idEntity* ent;

	if( !gameLocal.GetLocalPlayer() )
	{
		return;
	}

	selectableEntityClasses.Clear();
	selectedTypeInfo_t sit;

	switch( g_editEntityMode.GetInteger() )
	{
		case 1:
			sit.typeInfo = &idLight::Type;
			sit.textKey = "texture";
			selectableEntityClasses.Append( sit );
			break;
		case 2:
			sit.typeInfo = &idSound::Type;
			sit.textKey = "s_shader";
			selectableEntityClasses.Append( sit );
			sit.typeInfo = &idLight::Type;
			sit.textKey = "texture";
			selectableEntityClasses.Append( sit );
			break;
		case 3:
			sit.typeInfo = &idAFEntity_Base::Type;
			sit.textKey = "articulatedFigure";
			selectableEntityClasses.Append( sit );
			break;
		case 4:
			sit.typeInfo = &idFuncEmitter::Type;
			sit.textKey = "model";
			selectableEntityClasses.Append( sit );
			break;
		case 5:
			sit.typeInfo = &idAI::Type;
			sit.textKey = "name";
			selectableEntityClasses.Append( sit );
			break;
		case 6:
			sit.typeInfo = &idEntity::Type;
			sit.textKey = "name";
			selectableEntityClasses.Append( sit );
			break;
		case 7:
			sit.typeInfo = &idEntity::Type;
			sit.textKey = "model";
			selectableEntityClasses.Append( sit );
			break;
		default:
			return;
	}

	idBounds viewBounds( gameLocal.GetLocalPlayer()->GetPhysics()->GetOrigin() );
	idBounds viewTextBounds( gameLocal.GetLocalPlayer()->GetPhysics()->GetOrigin() );
	idMat3 axis = gameLocal.GetLocalPlayer()->viewAngles.ToMat3();

	viewBounds.ExpandSelf( 512 );
	viewTextBounds.ExpandSelf( 128 );

	idStr textKey;

	r_singleLight.SetInteger( -1 );
	r_showLights.SetInteger( 0 );

	for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		idVec4 color;

		textKey = "";
		if( !EntityIsSelectable( ent, &color, &textKey ) )
		{
			continue;
		}

		bool drawArrows = false;
		if( ent->GetType() == &idAFEntity_Base::Type )
		{
			if( !static_cast<idAFEntity_Base*>( ent )->IsActiveAF() )
			{
				continue;
			}
		}
		else if( ent->GetType() == &idSound::Type )
		{
			if( ent->fl.selected )
			{
				drawArrows = true;
			}
			const idSoundShader* ss = declManager->FindSound( ent->spawnArgs.GetString( textKey ) );
			if( ss->HasDefaultSound() || ss->base->GetState() == DS_DEFAULTED )
			{
				color.Set( 1.0f, 0.0f, 1.0f, 1.0f );
			}
		}
		else if( ent->GetType() == &idFuncEmitter::Type )
		{
			if( ent->fl.selected )
			{
				drawArrows = true;
			}
		}
		else if( ent->GetType() == &idLight::Type )
		{
			// RB: use renderer backend to display light properties
			if( ent->fl.selected )
			{
				//drawArrows = true;

				idLight* light = static_cast<idLight*>( ent );

				r_singleLight.SetInteger( light->GetLightDefHandle() );
				r_showLights.SetInteger( 3 );

				renderLight_t renderLight = light->GetRenderLight();

				// draw arrow from entity origin to globalLightOrigin

				idVec3 globalLightOrigin;
				if( renderLight.parallel )
				{
					idVec3 dir = renderLight.lightCenter;
					if( dir.Normalize() == 0.0f )
					{
						// make point straight up if not specified
						dir[2] = 1.0f;
					}
					globalLightOrigin = renderLight.origin + dir * PARALLEL_LIGHT_FAKE_DISTANCE;
				}
				else
				{
					globalLightOrigin = renderLight.origin + renderLight.axis * renderLight.lightCenter;
				}

				idVec3 start = ent->GetEditOrigin();
				idVec3 end = globalLightOrigin;
				gameRenderWorld->DebugArrow( colorYellow, start, end, 2 );

				if( !renderLight.parallel )
				{
					gameRenderWorld->DrawText( "globalLightOrigin", end + idVec3( 4, 0, 0 ), 0.15f, colorYellow, axis );
				}
			}
		}

		if( !viewBounds.ContainsPoint( ent->GetEditOrigin() ) )
		{
			continue;
		}

		gameRenderWorld->DebugBounds( color, idBounds( ent->GetEditOrigin() ).Expand( 8 ) );
		if( drawArrows )
		{
			idVec3 start = ent->GetPhysics()->GetOrigin();
			idVec3 end = start + idVec3( 1, 0, 0 ) * 20.0f;
			gameRenderWorld->DebugArrow( colorWhite, start, end, 2 );
			gameRenderWorld->DrawText( "x+", end + idVec3( 4, 0, 0 ), 0.15f, colorWhite, axis );
			end = start + idVec3( 1, 0, 0 ) * -20.0f;
			gameRenderWorld->DebugArrow( colorWhite, start, end, 2 );
			gameRenderWorld->DrawText( "x-", end + idVec3( -4, 0, 0 ), 0.15f, colorWhite, axis );
			end = start + idVec3( 0, 1, 0 ) * +20.0f;
			gameRenderWorld->DebugArrow( colorGreen, start, end, 2 );
			gameRenderWorld->DrawText( "y+", end + idVec3( 0, 4, 0 ), 0.15f, colorWhite, axis );
			end = start + idVec3( 0, 1, 0 ) * -20.0f;
			gameRenderWorld->DebugArrow( colorGreen, start, end, 2 );
			gameRenderWorld->DrawText( "y-", end + idVec3( 0, -4, 0 ), 0.15f, colorWhite, axis );
			end = start + idVec3( 0, 0, 1 ) * +20.0f;
			gameRenderWorld->DebugArrow( colorBlue, start, end, 2 );
			gameRenderWorld->DrawText( "z+", end + idVec3( 0, 0, 4 ), 0.15f, colorWhite, axis );
			end = start + idVec3( 0, 0, 1 ) * -20.0f;
			gameRenderWorld->DebugArrow( colorBlue, start, end, 2 );
			gameRenderWorld->DrawText( "z-", end + idVec3( 0, 0, -4 ), 0.15f, colorWhite, axis );
		}

		if( textKey.Length() )
		{
			const char* text = ent->spawnArgs.GetString( textKey );
			if( viewTextBounds.ContainsPoint( ent->GetEditOrigin() ) )
			{
				gameRenderWorld->DrawText( text, ent->GetEditOrigin() + idVec3( 0, 0, 12 ), 0.25, colorWhite, axis, 1 );
			}
		}
	}
}


/*
===============================================================================

	idGameEdit

===============================================================================
*/

idGameEdit			gameEditLocal;
idGameEdit* 		gameEdit = &gameEditLocal;


/*
=============
idGameEdit::GetSelectedEntities
=============
*/
int idGameEdit::GetSelectedEntities( idEntity* list[], int max )
{
	int num = 0;
	idEntity* ent;

	for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( ent->fl.selected )
		{
			list[num++] = ent;
			if( num >= max )
			{
				break;
			}
		}
	}
	return num;
}

/*
=============
idGameEdit::TriggerSelected
=============
*/
void idGameEdit::TriggerSelected()
{
	idEntity* ent;
	for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( ent->fl.selected )
		{
			ent->ProcessEvent( &EV_Activate, gameLocal.GetLocalPlayer() );
		}
	}
}

/*
================
idGameEdit::ClearEntitySelection
================
*/
void idGameEdit::ClearEntitySelection()
{
	idEntity* ent;

	for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		ent->fl.selected = false;
	}

	// MapClear deletes editEntities and LocalMapRestart never recreates it
	if( gameLocal.editEntities )
	{
		gameLocal.editEntities->ClearSelectedEntities();
	}
}

/*
================
idGameEdit::AddSelectedEntity
================
*/
void idGameEdit::AddSelectedEntity( idEntity* ent )
{
	// TRACK J ( J-d editor, V1 ): as ClearEntitySelection above: MapClear deletes editEntities and LocalMapRestart never recreates it
	if( ent && gameLocal.editEntities )
	{
		gameLocal.editEntities->AddSelectedEntity( ent );
	}
}

/*
================
idGameEdit::EditEntitySelectFromView

the edit-mode pick idPlayer::FireWeapon does, without firing; true only means the click was
consumed (SelectEntity also returns true inside its 300 ms debounce without selecting)
================
*/
bool idGameEdit::EditEntitySelectFromView()
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.editEntities )
	{
		return false;
	}

	idVec3 eye;
	idMat3 viewAxis;
	player->GetViewPos( eye, viewAxis );
	return gameLocal.editEntities->SelectEntity( eye, viewAxis[0], player );
}

/*
================
idGameEdit::FindEntityDefDict
================
*/
const idDict* idGameEdit::FindEntityDefDict( const char* name, bool makeDefault ) const
{
	return gameLocal.FindEntityDefDict( name, makeDefault );
}

/*
================
idGameEdit::SpawnEntityDef
================
*/
void idGameEdit::SpawnEntityDef( const idDict& args, idEntity** ent )
{
	gameLocal.SpawnEntityDef( args, ent );
}

/*
================
idGameEdit::FindEntity
================
*/
idEntity* idGameEdit::FindEntity( const char* name ) const
{
	return gameLocal.FindEntity( name );
}

/*
=============
idGameEdit::GetUniqueEntityName

generates a unique name for a given classname
=============
*/
const char* idGameEdit::GetUniqueEntityName( const char* classname ) const
{
	int			id;
	static char	name[1024];

	// can only have MAX_GENTITIES, so if we have a spot available, we're guaranteed to find one
	for( id = 0; id < MAX_GENTITIES; id++ )
	{
		idStr::snPrintf( name, sizeof( name ), "%s_%d", classname, id );
		if( !gameLocal.FindEntity( name ) )
		{
			return name;
		}
	}

	// id == MAX_GENTITIES + 1, which can't be in use if we get here
	idStr::snPrintf( name, sizeof( name ), "%s_%d", classname, id );
	return name;
}

/*
================
idGameEdit::EntityGetOrigin
================
*/
void  idGameEdit::EntityGetOrigin( idEntity* ent, idVec3& org ) const
{
	if( ent )
	{
		org = ent->GetPhysics()->GetOrigin();
	}
}

/*
================
idGameEdit::EntityGetAxis
================
*/
void idGameEdit::EntityGetAxis( idEntity* ent, idMat3& axis ) const
{
	if( ent )
	{
		axis = ent->GetPhysics()->GetAxis();
	}
}

/*
================
idGameEdit::EntitySetOrigin
================
*/
void idGameEdit::EntitySetOrigin( idEntity* ent, const idVec3& org )
{
	if( ent )
	{
		ent->SetOrigin( org );
	}
}

/*
================
idGameEdit::EntitySetAxis
================
*/
void idGameEdit::EntitySetAxis( idEntity* ent, const idMat3& axis )
{
	if( ent )
	{
		ent->SetAxis( axis );
	}
}

/*
================
idGameEdit::EntitySetColor
================
*/
void idGameEdit::EntitySetColor( idEntity* ent, const idVec3 color )
{
	if( ent )
	{
		ent->SetColor( color );
	}
}

/*
================
idGameEdit::EntityTranslate
================
*/
void idGameEdit::EntityTranslate( idEntity* ent, const idVec3& org )
{
	if( ent )
	{
		ent->GetPhysics()->Translate( org );
	}
}

/*
================
idGameEdit::EntityGetSpawnArgs
================
*/
const idDict* idGameEdit::EntityGetSpawnArgs( idEntity* ent ) const
{
	if( ent )
	{
		return &ent->spawnArgs;
	}
	return NULL;
}

/*
================
idGameEdit::EntityUpdateChangeableSpawnArgs
================
*/
void idGameEdit::EntityUpdateChangeableSpawnArgs( idEntity* ent, const idDict* dict )
{
	if( ent )
	{
		ent->UpdateChangeableSpawnArgs( dict );

		// D36 / RV-2: push the change to the renderer now; UpdateVisuals only flags it for the
		// next Think, which put every editor change one frame late
		ent->Present();
	}
}

/*
================
idGameEdit::EntityChangeSpawnArgs
================
*/
void idGameEdit::EntityChangeSpawnArgs( idEntity* ent, const idDict* newArgs )
{
	if( ent )
	{
		for( int i = 0 ; i < newArgs->GetNumKeyVals() ; i ++ )
		{
			const idKeyValue* kv = newArgs->GetKeyVal( i );

			if( kv->GetValue().Length() > 0 )
			{
				ent->spawnArgs.Set( kv->GetKey() , kv->GetValue() );
			}
			else
			{
				ent->spawnArgs.Delete( kv->GetKey() );
			}
		}
	}
}

/*
================
idGameEdit::EntityGetLightDefHandle

V7: the render light def of a light entity, -1 for any other ( the light editor's Fog tab asks the renderer about it )
================
*/
qhandle_t idGameEdit::EntityGetLightDefHandle( const idEntity* ent ) const
{
	if( ent != NULL && ent->IsType( idLight::Type ) )
	{
		return static_cast<const idLight*>( ent )->GetLightDefHandle();
	}
	return -1;
}

/*
================
idGameEdit::EntityUpdateVisuals
================
*/
void idGameEdit::EntityUpdateVisuals( idEntity* ent )
{
	if( ent )
	{
		ent->UpdateVisuals();
	}
}

/*
================
idGameEdit::EntitySetModel
================
*/
void idGameEdit::EntitySetModel( idEntity* ent, const char* val )
{
	if( ent )
	{
		ent->spawnArgs.Set( "model", val );
		ent->SetModel( val );
	}
}

/*
================
idGameEdit::EntityStopSound
================
*/
void idGameEdit::EntityStopSound( idEntity* ent )
{
	if( ent )
	{
		ent->StopSound( SND_CHANNEL_ANY, false );
	}
}

/*
================
idGameEdit::EntityDelete
================
*/
void idGameEdit::EntityDelete( idEntity* ent )
{
	delete ent;
}

/*
================
idGameEdit::PlayerIsValid
================
*/
bool idGameEdit::PlayerIsValid() const
{
	return ( gameLocal.GetLocalPlayer() != NULL );
}

/*
================
idGameEdit::PlayerGetOrigin
================
*/
void idGameEdit::PlayerGetOrigin( idVec3& org ) const
{
	org = gameLocal.GetLocalPlayer()->GetPhysics()->GetOrigin();
}

/*
================
idGameEdit::PlayerGetAxis
================
*/
void idGameEdit::PlayerGetAxis( idMat3& axis ) const
{
	axis = gameLocal.GetLocalPlayer()->GetPhysics()->GetAxis();
}

/*
================
idGameEdit::PlayerGetViewAngles
================
*/
void idGameEdit::PlayerGetViewAngles( idAngles& angles ) const
{
	angles = gameLocal.GetLocalPlayer()->viewAngles;
}

/*
================
idGameEdit::PlayerGetEyePosition
================
*/
void idGameEdit::PlayerGetEyePosition( idVec3& org ) const
{
	org = gameLocal.GetLocalPlayer()->GetEyePosition();
}

// RB
bool idGameEdit::PlayerGetRenderView( renderView_t& rv ) const
{
	renderView_t* view = gameLocal.GetLocalPlayer()->GetRenderView();
	if( view )
	{
		rv = *view;
		return true;
	}

	return false;
}

/*
================
idGameEdit::PlayerTraceFromEye

the light editor's aim point: idDragEntity's trace from the eye along the view, skipping the
player; 'ignore' (the selected light) is taken out of this one trace, the engine's idiom, so a
light's own fixture model never catches the aim (D8)
================
*/
bool idGameEdit::PlayerTraceFromEye( float maxDist, idEntity* ignore, idVec3& hitPoint, idVec3& hitNormal ) const
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( !player )
	{
		return false;
	}

	idVec3 eye;
	idMat3 viewAxis;
	player->GetViewPos( eye, viewAxis );

	// a clip model something else disabled stays disabled: only the state this call changed is undone
	idClipModel* clipModel = ( ignore != NULL ) ? ignore->GetPhysics()->GetClipModel() : NULL;
	const bool wasEnabled = ( clipModel != NULL && clipModel->IsEnabled() );
	if( wasEnabled )
	{
		clipModel->Disable();
	}

	trace_t trace;
	gameLocal.clip.TracePoint( trace, eye, eye + viewAxis[0] * maxDist, CONTENTS_SOLID | CONTENTS_RENDERMODEL | CONTENTS_BODY, player );

	if( wasEnabled )
	{
		clipModel->Enable();
	}

	if( trace.fraction == 1.0f )
	{
		return false;
	}

	hitPoint = trace.endpos;
	hitNormal = trace.c.normal;
	return true;
}

/*
================
idGameEdit::MapGetEntityDict
================
*/
const idDict* idGameEdit::MapGetEntityDict( const char* name ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	if( mapFile && name && *name )
	{
		idMapEntity* mapent = mapFile->FindEntity( name );
		if( mapent )
		{
			return &mapent->epairs;
		}
	}
	return NULL;
}

/*
================
idGameEdit::MapSave
================
*/
void idGameEdit::MapSave( const char* path ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	if( mapFile )
	{
		//puncho - MP-A5 (K41a): while a patch is in play (a map below the write target, a glTF map, or a patch at or below
		// the write target) the edits go into the write target's <map>_extra_ents.map; otherwise the map is written whole
		mapFile->WriteLevelEdits( ( path ) ? path : mapFile->GetName() );
	}
}

/*
================
idGameEdit::MapSetEntityKeyVal
================
*/
void idGameEdit::MapSetEntityKeyVal( const char* name, const char* key, const char* val ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	if( mapFile && name && *name )
	{
		idMapEntity* mapent = mapFile->FindEntity( name );
		if( mapent )
		{
			mapent->epairs.Set( key, val );
		}
	}
}

/*
================
idGameEdit::MapCopyDictToEntity
================
*/
void idGameEdit::MapCopyDictToEntity( const char* name, const idDict* dict ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	if( mapFile && name && *name )
	{
		idMapEntity* mapent = mapFile->FindEntity( name );
		if( mapent )
		{
			for( int i = 0; i < dict->GetNumKeyVals(); i++ )
			{
				const idKeyValue* kv = dict->GetKeyVal( i );
				const char* key = kv->GetKey();
				const char* val = kv->GetValue();

				// DG: if val is "", delete key from the entity
				//     => same behavior as EntityChangeSpawnArgs()
				if( val[0] == '\0' )
				{
					mapent->epairs.Delete( key );
				}
				else
				{
					mapent->epairs.Set( key, val );
				}
				// DG end
			}
		}
	}
}

/*
================
RB idGameEdit::MapCopyDictToEntityAtOrigin
================
*/
void idGameEdit::MapCopyDictToEntityAtOrigin( const idVec3& origin, const idDict* dict ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	if( mapFile )//&& name && *name )
	{
		idMapEntity* mapent = mapFile->FindEntityAtOrigin( origin );
		if( mapent )
		{
			for( int i = 0; i < dict->GetNumKeyVals(); i++ )
			{
				const idKeyValue* kv = dict->GetKeyVal( i );
				const char* key = kv->GetKey();
				const char* val = kv->GetValue();

				// DG: if val is "", delete key from the entity
				//     => same behavior as EntityChangeSpawnArgs()
				if( val[0] == '\0' )
				{
					mapent->epairs.Delete( key );
				}
				else
				{
					mapent->epairs.Set( key, val );
				}
				// DG end
			}
		}
	}
}


/*
================
idGameEdit::MapFindEntityAtOrigin

D24: the index of the one unnamed entity of the given class whose "origin" lies within 0.125
of 'origin' (the FindEntityAtOrigin tolerance), or -1 when there is none or more than one
================
*/
int idGameEdit::MapFindEntityAtOrigin( const idVec3& origin, const char* classname ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	if( !mapFile || !classname )
	{
		return -1;
	}

	idBounds bo( origin );
	bo.ExpandSelf( 0.125f );

	int found = -1;
	for( int i = 0; i < mapFile->GetNumEntities(); i++ )
	{
		idMapEntity* ent = mapFile->GetEntity( i );
		if( !ent || idStr::Icmp( ent->epairs.GetString( "classname" ), classname ) != 0 || ent->epairs.GetString( "name" )[0] != '\0' )
		{
			continue;
		}

		idVec3 entPos;
		ent->epairs.GetVector( "origin", "", entPos );
		if( !bo.ContainsPoint( entPos ) )
		{
			continue;
		}

		if( found != -1 )
		{
			// ambiguous: the caller must never pick one of two candidates
			return -1;
		}
		found = i;
	}
	return found;
}

/*
================
idGameEdit::MapCopyDictToEntityByIndex

the by-index twin of MapCopyDictToEntity, for an entity that has no name in the map yet
================
*/
void idGameEdit::MapCopyDictToEntityByIndex( int index, const idDict* dict ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	if( mapFile && index >= 0 && index < mapFile->GetNumEntities() )
	{
		idMapEntity* mapent = mapFile->GetEntity( index );
		if( mapent )
		{
			for( int i = 0; i < dict->GetNumKeyVals(); i++ )
			{
				const idKeyValue* kv = dict->GetKeyVal( i );
				const char* key = kv->GetKey();
				const char* val = kv->GetValue();

				// "" deletes the key, as in MapCopyDictToEntity and EntityChangeSpawnArgs
				if( val[0] == '\0' )
				{
					mapent->epairs.Delete( key );
				}
				else
				{
					mapent->epairs.Set( key, val );
				}
			}
		}
	}
}

/*
================
idGameEdit::MapGetFileName

the loaded map's name without extension, "" when no map is loaded
================
*/
const char* idGameEdit::MapGetFileName() const
{
	return gameLocal.GetMapFileName();
}

/*
================
idGameEdit::MapIsGLTF
================
*/
bool idGameEdit::MapIsGLTF() const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	return ( mapFile && mapFile->IsGLTF() );
}

//puncho start - P1-m3
/*
================
idGameEdit::MapGetLoadedFile

the map file as the game loaded it, with the patches merged and the merge's log and records, NULL when no map is
loaded; unlike the editing calls above it never parses, so a report can read the log without replacing the map
================
*/
const idMapFile* idGameEdit::MapGetLoadedFile() const
{
	return gameLocal.GetLoadedMap();
}
//puncho end

/*
================
idGameEdit::MapGetUniqueMatchingKeyVals
================
*/
int idGameEdit::MapGetUniqueMatchingKeyVals( const char* key, const char* list[], int max ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	int count = 0;
	if( mapFile )
	{
		for( int i = 0; i < mapFile->GetNumEntities(); i++ )
		{
			idMapEntity* ent = mapFile->GetEntity( i );
			if( ent )
			{
				const char* k = ent->epairs.GetString( key );
				if( k != NULL && *k != '\0' && count < max )
				{
					list[count++] = k;
				}
			}
		}
	}
	return count;
}

/*
================
idGameEdit::MapAddEntity
================
*/
void idGameEdit::MapAddEntity( const idDict* dict ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	if( mapFile )
	{
		idMapEntity* ent = new( TAG_GAME ) idMapEntity();
		ent->epairs = *dict;
		mapFile->AddEntity( ent );
	}
}

/*
================
idGameEdit::MapRemoveEntity
================
*/
void idGameEdit::MapRemoveEntity( const char* name ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	if( mapFile )
	{
		idMapEntity* ent = mapFile->FindEntity( name );
		if( ent )
		{
			mapFile->RemoveEntity( ent );
		}
	}
}


/*
================
idGameEdit::MapGetEntitiesMatchignClassWithString
================
*/
int idGameEdit::MapGetEntitiesMatchingClassWithString( const char* classname, const char* match, const char* list[], const int max ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	int count = 0;
	if( mapFile )
	{
		int entCount = mapFile->GetNumEntities();
		for( int i = 0 ; i < entCount; i++ )
		{
			idMapEntity* ent = mapFile->GetEntity( i );
			if( ent )
			{
				idStr work = ent->epairs.GetString( "classname" );
				if( work.Icmp( classname ) == 0 )
				{
					if( match && *match )
					{
						work = ent->epairs.GetString( "soundgroup" );
						if( count < max && work.Icmp( match ) == 0 )
						{
							list[count++] = ent->epairs.GetString( "name" );
						}
					}
					else if( count < max )
					{
						list[count++] = ent->epairs.GetString( "name" );
					}
				}
			}
		}
	}
	return count;
}


/*
================
idGameEdit::MapEntityTranslate
================
*/
void idGameEdit::MapEntityTranslate( const char* name, const idVec3& v ) const
{
	idMapFile* mapFile = gameLocal.GetLevelMap();
	if( mapFile && name && *name )
	{
		idMapEntity* mapent = mapFile->FindEntity( name );
		if( mapent )
		{
			idVec3 origin;
			mapent->epairs.GetVector( "origin", "", origin );
			origin += v;
			mapent->epairs.SetVector( "origin", origin );
		}
	}
}

#if defined( USE_SOUND_MIXER )

/*
================
idGameEdit::MakeSpeakerHandle
================
*/
//puncho - DLE3b (R-DLE-3): the editor never keeps an entity pointer; the handle freezes the current
// world epoch and the candidate's spawn id, and is only minted for a registered live idSound
bool idGameEdit::MakeSpeakerHandle( idEntity* candidate, dleSpeakerHandle_t& out ) const
{
	out.worldEpoch = 0;
	out.spawnId = 0;
	if( !candidate || gameLocal.entities[ candidate->entityNumber ] != candidate
		|| !candidate->IsType( idSound::Type ) )
	{
		return false;
	}
	out.worldEpoch = ImGuiTools::SoundEditor::Instance().WorldGeneration();
	out.spawnId = gameLocal.GetSpawnId( candidate );
	return true;
}

/*
================
idGameEdit::ResolveSpeaker
================
*/
//puncho - DLE3b (R-DLE-3): a handle is only good in the world it was minted in, for the exact entity
// generation it names (the generation starts at 1 and only grows, so the unsigned compare is lossless);
// the result is resolved right before use and never cached
idEntity* idGameEdit::ResolveSpeaker( const dleSpeakerHandle_t& h ) const
{
	int slot = h.spawnId & ( ( 1 << GENTITYNUM_BITS ) - 1 );
	idEntity* ent = gameLocal.entities[ slot ];
	if( h.worldEpoch != ( unsigned int ) ImGuiTools::SoundEditor::Instance().WorldGeneration()
		|| !ent
		|| gameLocal.spawnIds[ slot ] != ( h.spawnId >> GENTITYNUM_BITS )
		|| !ent->IsType( idSound::Type ) )
	{
		return NULL;
	}
	return ent;
}

/*
================
idGameEdit::PickSpeakerFromView
================
*/
//puncho - DLE3b (R-DLE-3): the pick traces 4096 units from the local player's eye along the view axis,
// typed for idSound so a light in front does not stop it; a miss leaves the selection to the caller
bool idGameEdit::PickSpeakerFromView( dleSpeakerHandle_t& out ) const
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( !player )
	{
		return false;
	}
	idVec3 eye;
	idMat3 viewAxis;
	player->GetViewPos( eye, viewAxis );
	idVec3 end = eye + viewAxis[0] * 4096.0f;
	trace_t wallTrace;
	gameLocal.clip.TracePoint( wallTrace, eye, end, MASK_SOLID, player );
	if( wallTrace.fraction < 1.0f )
	{
		end = wallTrace.endpos;
	}
	idEntity* ent = gameLocal.FindTraceEntity( eye, end, idSound::Type, player );
	if( !ent )
	{
		return false;
	}
	return MakeSpeakerHandle( ent, out );
}

/*
================
idGameEdit::PickSpeakerFromRay
================
*/
bool idGameEdit::PickSpeakerFromRay( const idVec3& origin, const idVec3& dir, dleSpeakerHandle_t& out ) const
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	idVec3 end = origin + dir * 8192.0f;
	trace_t wallTrace;
	gameLocal.clip.TracePoint( wallTrace, origin, end, MASK_SOLID, player );
	if( wallTrace.fraction < 1.0f )
	{
		end = wallTrace.endpos;
	}
	idEntity* ent = gameLocal.FindTraceEntity( origin, end, idSound::Type, player );
	if( !ent )
	{
		return false;
	}
	return MakeSpeakerHandle( ent, out );
}

/*
================
idGameEdit::EditSpeakerPlayback
================
*/
//puncho - DLE3f (R-DLE-3): the playback bridge: resolve right before use, apply only the caller-owned
// key diffs so unrelated spawn args survive, then forward the action to the verified speaker
bool idGameEdit::EditSpeakerPlayback( const dleSpeakerHandle_t& h, const idDict* keyDiffs, int action )
{
	idEntity* ent = ResolveSpeaker( h );
	//puncho - DLE6 (AXDLEB-23): the action is checked before any key diff is installed, so an unknown one changes nothing;
	// a known one always succeeds in the speaker, so the diffs are published only with an action that runs
	if( !ent || action < idSound::DLE_SPEAKER_PLAY || action > idSound::DLE_SPEAKER_RECONCILE )
	{
		return false;
	}
	if( keyDiffs )
	{
		EntityChangeSpawnArgs( ent, keyDiffs );
	}
	return static_cast< idSound* >( ent )->EditSpeakerPlayback( action );
}

/*
================
idGameEdit::ListSpeakers
================
*/
//puncho - DLE3c (R-DLE-3): the panel's speaker list; every registered live idSound that MakeSpeakerHandle
// accepts is written as its handle and runtime name, never more than max; DLE r2 (AXDLEB-22): the count returned
// is every such speaker, so a caller tells a truncated list by a total above max
int idGameEdit::ListSpeakers( dleSpeakerHandle_t* handles, idStr* names, int max ) const
{
	int written = 0;
	int total = 0;
	dleSpeakerHandle_t h;

	if( !handles || !names || max <= 0 )
	{
		return 0;
	}
	for( int i = 0; i < MAX_GENTITIES; i++ )
	{
		idEntity* ent = gameLocal.entities[ i ];
		if( !ent || !MakeSpeakerHandle( ent, h ) )
		{
			continue;
		}
		total++;
		if( written < max )
		{
			handles[ written ] = h;
			names[ written ] = ent->GetName();
			written++;
		}
	}
	return total;
}

/*
================
idGameEdit::GetSpeakerPlayback
================
*/
//puncho - DLE r2 (AXDLEB-13): the playback a selection captures for its discard
bool idGameEdit::GetSpeakerPlayback( const dleSpeakerHandle_t& h, bool& playing, bool& timerOn ) const
{
	playing = false;
	timerOn = false;
	idEntity* ent = ResolveSpeaker( h );
	if( !ent )
	{
		return false;
	}
	static_cast< idSound* >( ent )->GetEditorPlayback( playing, timerOn );
	return true;
}

/*
================
idGameEdit::RestoreSpeakerPlayback
================
*/
//puncho - DLE r2 (AXDLEB-13): resolve right before use, put back only the caller's changed keys, then the captured
// playback; a pose-only discard passes no keys and re-reads nothing
bool idGameEdit::RestoreSpeakerPlayback( const dleSpeakerHandle_t& h, const idDict* keyDiffs, bool playing, bool timerOn )
{
	idEntity* ent = ResolveSpeaker( h );
	if( !ent )
	{
		return false;
	}
	if( keyDiffs )
	{
		EntityChangeSpawnArgs( ent, keyDiffs );
	}
	static_cast< idSound* >( ent )->RestoreEditorPlayback( keyDiffs != NULL, playing, timerOn );
	return true;
}

/*
================
idGameEdit::MapCommitSpeaker
================
*/
//puncho - DLE r2 (AXDLEB-2, -9, -11): the loaded map is gameLocal's own object, handed out const so reports cannot
// edit it; this is its one writer, and it never calls GetLevelMap, whose reparse of a stripped map deletes it with
// its patch log and the ordinals the world store indexes. Only the frozen record is applied, and the block must
// then hold exactly what the file holds; an earlier attempt that applied it already is accepted, never repeated
bool idGameEdit::MapCommitSpeaker( const dleMapCommit_t& c, const dleSpeakerHandle_t& h, idStr& why )
{
	idMapFile* map = ( idMapFile* )gameLocal.GetLoadedMap();
	if( map == NULL )
	{
		why = "no map is loaded: reload the map";
		return false;
	}

	// WP-SL2 (A-25, Gate SL2-F): locate a loaded entity by its .map file block number (func_sharechunk / info_shareplace
	// blocks leave map->entities[] at parse, shifting compacted indices relative to file block ordinals).
	auto findByFileNumber = [map]( int fileOrdinal ) -> idMapEntity*
	{
		for( int i = 0; i < map->GetNumEntities(); i++ )
		{
			idMapEntity* e = map->GetEntity( i );
			const int fn = e->GetFileNumber();
			if( ( fn >= 0 ? fn : i ) == fileOrdinal )
			{
				return e;
			}
		}
		return NULL;
	};

	idMapEntity* mapEnt = NULL;
	if( c.append )
	{
		if( c.ordinal == map->GetFileEntityCount() )
		{
			if( map->FindEntity( c.name.c_str() ) != NULL )
			{
				why.Format( "the loaded map already holds an entity named '%s': reload the map", c.name.c_str() );
				return false;
			}
			mapEnt = new( TAG_GAME ) idMapEntity();
			mapEnt->epairs = c.keys;
			map->AddEntity( mapEnt );
		}
		else if( ( mapEnt = findByFileNumber( c.ordinal ) ) != NULL )
		{
			// already appended by an earlier reconcile attempt
		}
		else
		{
			why.Format( "the loaded map holds %d file entity blocks and the file held %d before the append: reload the map",
						map->GetFileEntityCount(), c.ordinal );
			return false;
		}
	}
	else
	{
		mapEnt = findByFileNumber( c.ordinal );
		if( mapEnt == NULL )
		{
			why.Format( "the loaded map has no entity at file block %d: reload the map", c.ordinal );
			return false;
		}

		// the block before the write, or after an earlier attempt applied the record
		idBounds nearBounds( c.fromOrigin );
		nearBounds.ExpandSelf( 0.125f );
		const idVec3 blockOrigin = mapEnt->epairs.GetVector( "origin", "0 0 0" );
		const idKeyValue* written = c.keys.FindKey( "origin" );
		const bool atWritten = ( written != NULL && idStr::Cmp( mapEnt->epairs.GetString( "origin" ), written->GetValue() ) == 0 );
		if( idStr::Icmp( mapEnt->epairs.GetString( "classname" ), c.classname ) != 0
				|| idStr::Icmp( mapEnt->epairs.GetString( "name" ), c.name ) != 0
				|| ( !nearBounds.ContainsPoint( blockOrigin ) && !atWritten ) )
		{
			why.Format( "the loaded map's entity %d is no longer the saved speaker: reload the map", c.ordinal );
			return false;
		}
		for( int i = 0; i < c.keys.GetNumKeyVals(); i++ )
		{
			const idKeyValue* kv = c.keys.GetKeyVal( i );
			if( kv->GetValue().IsEmpty() )
			{
				mapEnt->epairs.Delete( kv->GetKey() );
			}
			else
			{
				mapEnt->epairs.Set( kv->GetKey(), kv->GetValue() );
			}
		}
	}

	// one exact result: an append's pairs equal the record's in order, an update's written keys hold their values
	bool exact = true;
	if( c.append )
	{
		exact = ( mapEnt->epairs.GetNumKeyVals() == c.keys.GetNumKeyVals() );
		for( int i = 0; exact && i < c.keys.GetNumKeyVals(); i++ )
		{
			exact = ( mapEnt->epairs.GetKeyVal( i )->GetKey().Cmp( c.keys.GetKeyVal( i )->GetKey() ) == 0
					  && mapEnt->epairs.GetKeyVal( i )->GetValue().Cmp( c.keys.GetKeyVal( i )->GetValue() ) == 0 );
		}
	}
	else
	{
		for( int i = 0; exact && i < c.keys.GetNumKeyVals(); i++ )
		{
			const idKeyValue* kv = c.keys.GetKeyVal( i );
			const idKeyValue* now = mapEnt->epairs.FindKey( kv->GetKey() );
			exact = kv->GetValue().IsEmpty() ? ( now == NULL ) : ( now != NULL && now->GetValue().Cmp( kv->GetValue() ) == 0 );
		}
	}
	if( !exact )
	{
		why.Format( "the loaded map's entity %d does not hold what the file holds: reload the map", c.ordinal );
		return false;
	}

	// the live speaker: the written origin becomes its spawn origin and its pose
	//puncho - DLE r4 (DR-611): an appended speaker is bound to no world-store row, alive or gone: a gameplay save, the
	// only thing that would carry such a row, is refused until the map loads again, and the next load spawns the speaker
	// from the file as authored content; round 2's TrackSpawn and round 3's row for a vanished speaker are gone
	idEntity* ent = ResolveSpeaker( h );
	if( ent != NULL )
	{
		const idKeyValue* origin = c.keys.FindKey( "origin" );
		if( origin != NULL && !origin->GetValue().IsEmpty() )
		{
			ent->spawnArgs.Set( "origin", origin->GetValue() );
			const idVec3 pose = c.keys.GetVector( "origin" );
			if( pose != ent->GetPhysics()->GetOrigin() )
			{
				ent->SetOrigin( pose );
				ent->UpdateSound();
			}
		}
	}
	return true;
}

/*
================
idGameEdit::MapPreflightSpeaker
================
*/
//puncho - DLE r3 (AXDLEBR-1): what the commit and every later load of the map need, checked before the save writes a
// byte: BeginSpawn refuses a map past 65535 entities and the removed bits index ordinals in 16 bits, so an append needs
// room under that
//puncho - DLE r4 (DR-611): only that limit of the file's own: no editor speaker takes a world-store row, so the row,
// slot and reservation checks went with the binding
bool idGameEdit::MapPreflightSpeaker( const dleSpeakerHandle_t& h, bool append, idStr& why ) const
{
	const idMapFile* map = gameLocal.GetLoadedMap();
	if( map == NULL || ResolveSpeaker( h ) == NULL )
	{
		why = "no map is loaded or the speaker no longer resolves: the .map was not written";
		return false;
	}
	if( append && map->GetNumEntities() >= MAX_WORLD_MAP_ORDINALS - 1 )
	{
		why.Format( "the map holds %d entities, the most a map may: the .map was not written", map->GetNumEntities() );
		return false;
	}
	return true;
}

/*
================
idGameEdit::GetSpeakerDistance, idGameEdit::EditSpeakerDistance
================
*/
//puncho - DLE6 (R-DLE-8, R-DLE-9): resolved right before use, then the speaker's own distance inputs or its live edit
bool idGameEdit::GetSpeakerDistance( const dleSpeakerHandle_t& h, dleSpeakerDistance_t& out ) const
{
	idEntity* ent = ResolveSpeaker( h );
	if( !ent )
	{
		return false;
	}
	static_cast< idSound* >( ent )->DleGetDistance( out );
	return true;
}

bool idGameEdit::EditSpeakerDistance( const dleSpeakerHandle_t& h, const idDict& keys, idStr& why )
{
	idEntity* ent = ResolveSpeaker( h );
	if( !ent )
	{
		why = "the selected speaker no longer resolves";
		return false;
	}
	return static_cast< idSound* >( ent )->DleEditDistance( keys, why );
}

#endif
