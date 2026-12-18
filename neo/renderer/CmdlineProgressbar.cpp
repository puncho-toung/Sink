/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2018-2022 Robert Beckebans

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

#include "RenderCommon.h"
#include "CmdlineProgressbar.h"


void CommandlineProgressBar::Start( bool updateScreen )
{
	common->Printf( "0%%  10   20   30   40   50   60   70   80   90   100%%\n|----|----|----|----|----|----|----|----|----|----|\n" );

	if( updateScreen )
	{
		common->UpdateScreen( false );
	}
}

void CommandlineProgressBar::Increment( bool updateScreen )
{
	IncrementBatch( 1, updateScreen );
}

void CommandlineProgressBar::IncrementBatch( int delta, bool updateScreen )
{
	if( delta <= 0 || expectedCount <= 0 || count >= expectedCount )
	{
		return;
	}

	const int newCount = ( delta >= expectedCount - count ) ? expectedCount : ( count + delta );
	if( newCount >= ( int )nextTicCount || newCount == expectedCount )
	{
		char buf[64];
		int len = 0;

		size_t ticsNeeded = ( size_t )( ( ( double )newCount / expectedCount ) * 50.0 );
		if( ticsNeeded > 50 )
		{
			ticsNeeded = 50;
		}

		if( newCount >= ( int )nextTicCount && tics < 50 )
		{
			do
			{
				if( len < ( int )sizeof( buf ) - 3 )
				{
					buf[len++] = '*';
				}
			}
			while( ++tics < ticsNeeded );
		}

		nextTicCount = ( size_t )( ( tics / 50.0 ) * expectedCount );
		if( newCount == expectedCount )
		{
			while( tics < 51 && len < ( int )sizeof( buf ) - 2 )
			{
				buf[len++] = '*';
				tics++;
			}
			buf[len++] = '\n';
		}

		if( len > 0 )
		{
			buf[len] = '\0';
			common->Printf( "%s", buf );
		}

		if( updateScreen )
		{
			common->UpdateScreen( false );

			// swap front / back buffers
			tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );
		}
	}

	count = newCount;
}

void CommandlineProgressBar::Reset()
{
	count = 0;
	tics = 0;
	nextTicCount = 0;
}

void CommandlineProgressBar::Reset( int expected )
{
	expectedCount = expected;
	count = 0;
	tics = 0;
	nextTicCount = 0;
}
