//puncho - WP-R3a12 R3a1 (R-R3-3 to R-R3-5, DR-466, DR-472, DR-475, DR-479): the room route core; no engine state. The engine
// and the host TOOLS/conv/roomroute compile this same plain code.
#include "snd_roomroute.h"
#include <math.h>

static const float SND_ROUTE_PI = 3.14159265358979f;
static const float SND_ROUTE_UNITS_TO_M = 0.0254f;		// the doorway law is in metres
static const float SND_ROUTE_MIN_AREA = 0.01f;			// m^2: a smaller opening passes nothing (a threshold)
static const float SND_ROUTE_MIN_RAY = 1.0f;			// units: nearer its opening the listener has no ray of its own
static const float SND_ROUTE_FALLBACK = 100.0f;			// units: a target along a fallback direction
static const float SND_ROUTE_VERTICAL = 1.0e-6f;		// a unit ray with less horizontal length has no horizontal angle
static const float SND_ROUTE_FLOAT_SPAN = 1.0e30f;		// a float sum or ratio within 1e-30 .. 1e30 keeps its float path
static const double SND_ROUTE_MIN_ENERGY = 1.0e-30;		// the floor (the header): -300 dB, inaudible
static const float SND_ROUTE_SHORT = 1.0e-8f;			// m: a shorter segment spreads less than half a ULP of any opening
static const float SND_ROUTE_DEAF = 320.0f;				// dB: at an aperture up to 1 a band losing more is below the floor
static const double SND_ROUTE_SHORT_UNITS = 1.0e-8;		// units: a shorter segment is settled before its float metres
static const double SND_ROUTE_FLOAT_MAX = 3.4028234663852886e38;	// binary32's largest finite value, exactly

// a chain's best label so far, one an opening next to the listener
struct sndRouteGroup_t
{
	int		label;
	int		rootEdge;
	float	transfer;		// the product of the chain's openings, exit to root
	float	eLow;			// aperture x transfer x the exit label's low band
	double	product;		// the openings' product in double: the floor's for every band (AXS2-2)
};

// a resolution's scratch on the stack, 10 KB, of which only head's numLabels + 1 entries are cleared (DR-475). head[l]
// holds label l's state, made once whatever its roles (an exit, an ancestor or both), and the list of the exits whose
// direct parent l is (head[numLabels]: the roots' exits); next[e] the exit listed after e; opening[l] l's opening;
// lists the parents with a list, in the order their first exit came, so that a small zone in a large flood visits its
// own few lists, not every label
//puncho - NPB: (B3) sized for SND_ROUTE_CORE_MAX_LABELS (the room flood's 2,048), 20 KB; head's list field one bit wider
//puncho - NPB r1: (AXNPB-N-4) one scratch for the process, not 20 KB of stack a call (its probe, __chkstk, on every room the
// preparation routes), and head no longer cleared over numLabels + 1 entries a call: every head a call made non-zero is listed in
// touched and cleared as the call returns, so head is all zero between calls, which is all the clearing gave. The other arrays are
// written before they are read, as before. A room's call of three candidates and their chains clears some tens of entries, not
// the flood's labels. Main thread only, as every caller (the engine's preparation, the host tools)
struct sndRouteScratch_t
{
	unsigned short	head[SND_ROUTE_CORE_MAX_LABELS + 1];
	short			next[SND_ROUTE_CORE_MAX_LABELS];
	short			lists[SND_ROUTE_CORE_MAX_LABELS + 1];
	float			opening[SND_ROUTE_CORE_MAX_LABELS];
	short			touched[SND_ROUTE_CORE_MAX_LABELS + 1];
	int				numTouched;
};
static sndRouteScratch_t sndRouteScratch;		// zeroed: every head 0

// head[ at ] about to be written non-zero: listed, the first time this call, for the clear at the call's end
static inline unsigned short& SndRoute_Head( sndRouteScratch_t& s, const int at )
{
	if ( s.head[at] == 0 )
	{
		s.touched[s.numTouched++] = ( short )at;
	}
	return s.head[at];
}

// head's bits: the list's first exit, one based (0: none), then the label's state
//puncho - NPB: the list 12 bits (2,049 values), the states above it
static const unsigned short SND_ROUTE_LIST = 0x0fff;
static const unsigned short SND_ROUTE_SEEN = 0x1000;		// a candidate already
static const unsigned short SND_ROUTE_MADE = 0x2000;		// checked, its opening made
static const unsigned short SND_ROUTE_REJECTED = 0x4000;	// its area, its edge or its parent out of range
static_assert( SND_ROUTE_CORE_MAX_LABELS + 1 <= SND_ROUTE_LIST && SND_ROUTE_CORE_MAX_LABELS >= SND_ROUTE_MAX_LABELS, "NPB: the list field holds every label" );

/*
========================
SndRoute_Finite

x is finite: its binary32 exponent bits are not all ones. Exact, and no call: MSVC's isfinite calls the CRT (DR-475). The
bits are read through a union, which MSVC, GCC and Clang document; idLib's own float bit macros (IEEE_FLT_SIGNBITSET in
idlib/math/Math.h) pun a float's bits the same way. A byte copy through unsigned char views, which ISO C++ defines, cost
1.5 to 5.5 us a resolution under MSVC (four byte stores read back as one word, a failed store forward; DR-480).
========================
*/
static bool SndRoute_Finite( const float x )
{
	static_assert( sizeof( unsigned int ) == sizeof( float ), "binary32" );
	union
	{
		float			f;
		unsigned int	u;
	} bits;
	bits.f = x;
	return ( bits.u & 0x7f800000u ) != 0x7f800000u;
}

/*
========================
SndRoute_Band

10^( -loss / 10 ), a band's share after its loss. At an aperture up to 1 a loss of 320 dB or more leaves any chain
(a transfer is at most 1) below the floor, so the share is 0 there and powf's subnormal is never made (AXP2-3). No loss is
1, as powf gives it, without the call (AXP3-2).
========================
*/
static float SndRoute_Band( const float loss, const float aperture )
{
	if ( loss == 0.0f )
	{
		return 1.0f;
	}
	if ( aperture <= 1.0f && loss >= SND_ROUTE_DEAF )
	{
		return 0.0f;
	}
	return powf( 10.0f, -0.1f * loss );
}

/*
========================
SndRoute_Opening

SD5-2: the share of a room's diffuse power that one opening of S m^2 passes to a point d metres beyond it, d the
label's dist less its parent's (base). Never above 1; a threshold opening passes nothing; a point on the opening takes
all of it. In float; an opening or a segment so large that float's spread overflows, or that passes less than the
floor, is taken in double (AXP-4), and a share below the floor is 0 (the chain's product, at most the share, is too).
A segment under SND_ROUTE_SHORT adds less than half a ULP of a finite opening of 0.01 m^2 or more, so the quotient is 1:
returned before d * d, which below about 1e-19 m would be subnormal (AXP2-3); a segment under SND_ROUTE_SHORT_UNITS is
returned before its metres are formed, which below about 1e-36 units would be subnormal (AXS3-3).
========================
*/
static float SndRoute_Opening( const float areaM2, const float dist, const float base )
{
	if ( areaM2 < SND_ROUTE_MIN_AREA )
	{
		return 0.0f;
	}
	if ( dist >= base && ( double )dist - base < SND_ROUTE_SHORT_UNITS && SndRoute_Finite( areaM2 ) )
	{
		return 1.0f;
	}
	const float d = ( dist - base ) * SND_ROUTE_UNITS_TO_M;
	if ( d <= 0.0f )
	{
		return 1.0f;
	}
	if ( d < SND_ROUTE_SHORT && SndRoute_Finite( areaM2 ) )
	{
		return 1.0f;
	}
	const float spread = areaM2 + 2.0f * SND_ROUTE_PI * d * d;
	if ( spread < areaM2 * SND_ROUTE_FLOAT_SPAN )
	{
		return areaM2 / spread;
	}
	const double metres = ( ( double )dist - base ) * SND_ROUTE_UNITS_TO_M;
	const double share = areaM2 / ( areaM2 + 2.0 * SND_ROUTE_PI * metres * metres );
	return ( share < SND_ROUTE_MIN_ENERGY ) ? 0.0f : ( float )share;
}

/*
========================
SndRoute_Length

|v| as the core always took it, in float, while the float sum of squares lies within 1e-30 .. 1e30; else in double
(AXP-4), so a finite vector too long or too short for float squares keeps its length. Returned in double: a float
quotient taken in double rounds as the float one does (53 >= 2 x 24 + 2 bits). v holds floats but for a ray between
points further apart than float holds (AXP2-4); a component of 1e30 or more squares beyond 1e30 in float, so it goes to
double as it always went, and no double beyond float is narrowed.
========================
*/
static double SndRoute_Length( const double v[3] )
{
	if ( fabs( v[0] ) < SND_ROUTE_FLOAT_SPAN && fabs( v[1] ) < SND_ROUTE_FLOAT_SPAN && fabs( v[2] ) < SND_ROUTE_FLOAT_SPAN )
	{
		const float x = ( float )v[0];
		const float y = ( float )v[1];
		const float z = ( float )v[2];
		const float squares = x * x + y * y + z * z;
		if ( squares > 1.0f / SND_ROUTE_FLOAT_SPAN && squares < SND_ROUTE_FLOAT_SPAN )
		{
			return sqrtf( squares );
		}
	}
	return sqrt( v[0] * v[0] + v[1] * v[1] + v[2] * v[2] );
}

// an edge index the core may read, leading to an area it may read
static bool SndRoute_ValidEdge( const sndRouteIn_t& in, const int edge )
{
	return edge >= 0 && edge < in.numEdges && in.edges[edge].otherArea >= 0 && in.edges[edge].otherArea < in.numAreas;
}

// rank: the larger low energy first, ties the lower root edge
static bool SndRoute_Before( const sndRouteGroup_t& a, const sndRouteGroup_t& b )
{
	return a.eLow > b.eLow || ( a.eLow == b.eLow && a.rootEdge < b.rootEdge );
}

static void SndRoute_Clear( const sndRouteIn_t& in, sndRouteOut_t& out )
{
	out.valid = 0;
	out.numGroups = 0;
	out.label = -1;
	out.length = 0.0f;
	for ( int k = 0; k < 3; k++ )
	{
		out.energy[k] = 0.0f;
		out.target[k] = isfinite( in.listener[k] ) ? in.listener[k] : 0.0f;	// AXS-1: finite, though the listener is not
	}
	out.alpha = 0.0f;
	out.rootEdge = -1;
}

/*
========================
SndRoute_Ray

SD5-7: from the listener to the group's point on its listener-adjacent opening, in float; a finite point further from
the listener than float holds takes its difference in double (AXP2-4). Within SND_ROUTE_MIN_RAY of that point the ray
has no direction of its own: the held direction when it is usable, else the root edge's normal (into the room the route
comes from), SND_ROUTE_FALLBACK units long; the scale is the float it always was while binary32 holds it, and a fallback
so short that it does not is scaled in double (AXS2-6, AXS3-1). False for a ray not finite, a zero or a non-finite fallback included (its scale is infinite or NaN): the
resolution then gives no route (AXS-2).
========================
*/
static bool SndRoute_Ray( const sndRouteIn_t& in, const sndRouteGroup_t& group, double ray[3] )
{
	const float* lastPoint = in.labels[group.label].lastPoint;
	float near[3];
	for ( int k = 0; k < 3; k++ )
	{
		near[k] = lastPoint[k] - in.listener[k];
		ray[k] = SndRoute_Finite( near[k] ) ? near[k] : ( double )lastPoint[k] - in.listener[k];
	}
	if ( near[0] * near[0] + near[1] * near[1] + near[2] * near[2] < SND_ROUTE_MIN_RAY * SND_ROUTE_MIN_RAY )
	{
		const float* fallback = in.edges[group.rootEdge].normal;
		if ( in.hasHeld )
		{
			// a NaN or an infinity fails both tests
			const float held = sqrtf( in.heldDir[0] * in.heldDir[0] + in.heldDir[1] * in.heldDir[1] + in.heldDir[2] * in.heldDir[2] );
			if ( held >= 0.5f && held <= 2.0f )
			{
				fallback = in.heldDir;
			}
		}
		const double along[3] = { fallback[0], fallback[1], fallback[2] };
		const double scale = SND_ROUTE_FALLBACK / SndRoute_Length( along );
		for ( int k = 0; k < 3; k++ )
		{
			ray[k] = ( scale <= SND_ROUTE_FLOAT_MAX ) ? fallback[k] * ( float )scale : along[k] * scale;
		}
	}
	return isfinite( ray[0] ) && isfinite( ray[1] ) && isfinite( ray[2] );
}

/*
========================
SndRoute_Made

A label's checks and opening, made the first time the resolution needs them, as an exit or as an ancestor, so once
whatever its roles (DR-475): false for an area, an edge or a parent out of range; else its opening, from its parent's
dist. The zone is each role's own test: an exit's area lies in the zone, an ancestor's must not (the route would
re-enter it).
========================
*/
static bool SndRoute_Made( const sndRouteIn_t& in, const int at, sndRouteScratch_t& s )
{
	unsigned short& state = SndRoute_Head( s, at );	//puncho - NPB r1: every way on from here writes it (or it was written)
	if ( ( state & ( SND_ROUTE_MADE | SND_ROUTE_REJECTED ) ) != 0 )
	{
		return ( state & SND_ROUTE_MADE ) != 0;
	}
	const sndRouteLabel_t& c = in.labels[at];
	if ( c.area < 0 || c.area >= in.numAreas || !SndRoute_ValidEdge( in, c.exitEdge ) || ( c.parent != -1 && ( c.parent < 0 || c.parent >= in.numLabels ) ) )
	{
		state |= SND_ROUTE_REJECTED;
		return false;
	}
	s.opening[at] = SndRoute_Opening( in.edges[c.exitEdge].areaM2, c.dist, ( c.parent == -1 ) ? 0.0f : in.labels[c.parent].dist );
	state |= SND_ROUTE_MADE;
	return true;
}

/*
========================
SndRoute_Resolve

R-R3-3. Every output is written first (SR3a-7); nothing else writes out until step 8 has found a route with every
output finite, so every way out without one leaves them as written first.
========================
*/
//puncho - NPB r1: (AXNPB-N-4) the body on the process's scratch (SndRoute_Resolve below clears what it wrote)
static int SndRoute_ResolveOn( const sndRouteIn_t& in, sndRouteOut_t& out, sndRouteScratch_t& s )
{
	SndRoute_Clear( in, out );
	// AXS-1, AXS-7: a listener not finite has no route; a snapshot over its caps, or a count with no array, is not read
	if ( !isfinite( in.listener[0] ) || !isfinite( in.listener[1] ) || !isfinite( in.listener[2] ) ||
		in.numLabels > SND_ROUTE_CORE_MAX_LABELS || in.numCandidates > SND_ROUTE_CORE_MAX_LABELS ||	//puncho - NPB
		( in.labels == nullptr && in.numLabels != 0 ) || ( in.edges == nullptr && in.numEdges != 0 ) ||
		( in.zoneOfArea == nullptr && in.numAreas != 0 ) || ( in.candidates == nullptr && in.numCandidates != 0 ) )
	{
		return 0;
	}
	const float aperture = ( isfinite( in.aperture ) && in.aperture >= 0.0f ) ? in.aperture : 1.0f;

	if ( in.numCandidates <= 0 || in.numLabels <= 0 )
	{
		return 0;
	}

	// 1 (DR-475): each candidate once (again it would make the same chain and the same choice); an exit leaves the zone
	// through its own area's edge, and only below this zone's own range (SR3a2-6). It is listed under its direct parent,
	// a root under numLabels, so that each parent's path is walked once for all its exits
	//puncho - NPB r1: (AXNPB-N-4) head is all zero on entry (SndRoute_Resolve's clear), no loop over numLabels + 1 entries
	const int roots = in.numLabels;
	int numLists = 0;
	for ( int i = 0; i < in.numCandidates; i++ )
	{
		const int index = in.candidates[i];
		if ( index < 0 || index >= in.numLabels || ( s.head[index] & SND_ROUTE_SEEN ) != 0 )
		{
			continue;
		}
		SndRoute_Head( s, index ) |= SND_ROUTE_SEEN;
		const sndRouteLabel_t& leaving = in.labels[index];
		if ( !( leaving.dist < in.range ) || !SndRoute_Made( in, index, s ) || in.zoneOfArea[in.edges[leaving.exitEdge].otherArea] == in.zone )
		{
			continue;
		}
		const int list = ( leaving.parent == -1 ) ? roots : leaving.parent;
		if ( ( s.head[list] & SND_ROUTE_LIST ) == 0 )
		{
			s.lists[numLists++] = ( short )list;
		}
		s.next[index] = ( short )( ( s.head[list] & SND_ROUTE_LIST ) - 1 );
		unsigned short& listHead = SndRoute_Head( s, list );	//puncho - NPB r1
		listHead = ( unsigned short )( ( listHead & ~SND_ROUTE_LIST ) | ( index + 1 ) );
	}

	sndRouteGroup_t groups[SND_ROUTE_MAX_GROUPS];
	int numGroups = 0;
	for ( int l = 0; l < numLists; l++ )
	{
		const int list = s.lists[l];
		int index = ( s.head[list] & SND_ROUTE_LIST ) - 1;

		// 2: the parent's path to its root, at most SND_ROUTE_MAX_HOPS - 1 labels, its openings kept in the order the
		// product takes them, exit to root; rejected when longer (a cycle included), when a label is out of range or when
		// its area lies in the zone (the route re-enters it). A root's own exit is its root
		float path[SND_ROUTE_MAX_HOPS - 1];
		int depth = 0;
		double pathProduct = 1.0;		// the path's product in double, for the floor
		int rootEdge = -1;
		if ( list != roots )
		{
			for ( int at = list; depth < SND_ROUTE_MAX_HOPS - 1; )
			{
				// a label made already is read here, without the call: most hops reach a shared ancestor
				if ( ( ( s.head[at] & SND_ROUTE_MADE ) == 0 && !SndRoute_Made( in, at, s ) ) || in.zoneOfArea[in.labels[at].area] == in.zone )
				{
					break;
				}
				const float opening = s.opening[at];
				path[depth++] = opening;
				pathProduct *= opening;
				if ( in.labels[at].parent == -1 )
				{
					rootEdge = in.labels[at].exitEdge;
					break;
				}
				at = in.labels[at].parent;
			}
			if ( rootEdge == -1 )
			{
				continue;
			}
		}

		// 3, an exit at a time: the openings in series (SD5-6). The floor is tested in double, first on the openings'
		// product, then on the low energy, so no float product below float's normal range is formed; a chain under it is
		// no group before its loss is read (SR3a-7: a zero aperture or a threshold opening too). A NaN passes both tests
		// to the one below. The transfer is the float product exit to root it always was: a product made another way
		// rounds another way, and one ULP can move a near tie's winner (DR-466). The list keeps its strongest chain, ties
		// the lower label (its exits share a root); on the roots' list each exit is its own root, so each is offered
		while ( index >= 0 )
		{
			sndRouteGroup_t made = { -1, -1, 0.0f, 0.0f, 0.0 };
			do
			{
				const int exit = index;
				index = s.next[exit];
				const sndRouteLabel_t& leaving = in.labels[exit];
				const float first = s.opening[exit];
				const double product = first * pathProduct;
				if ( product < SND_ROUTE_MIN_ENERGY )
				{
					continue;
				}
				const float band = SndRoute_Band( leaving.loss[0], aperture );
				if ( product * aperture * band < SND_ROUTE_MIN_ENERGY )
				{
					continue;
				}
				float transfer = first;
				if ( depth == SND_ROUTE_MAX_HOPS - 1 )
				{
					// the full path spelled out, exit to root: MSVC keeps its nine openings in registers (DR-475, measured)
					transfer = transfer * path[0] * path[1] * path[2] * path[3] * path[4] * path[5] * path[6] * path[7] * path[8];
				}
				else
				{
					for ( int k = 0; k < depth; k++ )
					{
						transfer *= path[k];
					}
				}
				const float eLow = aperture * transfer * band;
				if ( !SndRoute_Finite( eLow ) )
				{
					return 0;		// section 11: a number not finite gives no route, whichever group it would have joined
				}
				if ( made.label < 0 || eLow > made.eLow || ( eLow == made.eLow && exit < made.label ) )
				{
					made = { exit, ( list == roots ) ? leaving.exitEdge : rootEdge, transfer, eLow, product };
				}
			} while ( list != roots && index >= 0 );
			if ( made.label < 0 )
			{
				continue;
			}

			// 4 (SD52-8): one group an opening next to the listener, keeping its strongest chain, ties the lower label.
			// The kept list stays ranked; a group pushed out ranks below eight others, which only ever rise, so it can
			// never come back above them, and a stronger chain of it arriving later enters as a new group. The result is
			// the same in any order of the chains
			int g = 0;
			while ( g < numGroups && groups[g].rootEdge != made.rootEdge )
			{
				g++;
			}
			if ( g < numGroups )
			{
				if ( !( made.eLow > groups[g].eLow || ( made.eLow == groups[g].eLow && made.label < groups[g].label ) ) )
				{
					continue;
				}
			}
			else if ( numGroups < SND_ROUTE_MAX_GROUPS )
			{
				g = numGroups++;
			}
			else if ( SndRoute_Before( made, groups[numGroups - 1] ) )
			{
				g = numGroups - 1;
			}
			else
			{
				continue;
			}
			for ( ; g > 0 && SndRoute_Before( made, groups[g - 1] ); g-- )
			{
				groups[g] = groups[g - 1];		// one move a place, not a swap's three (the entry is 24 bytes)
			}
			groups[g] = made;
		}
	}
	if ( numGroups == 0 )
	{
		return 0;
	}

	// 5: the kept groups' energies; mid and high only for the kept ones, a band below the floor counting 0. The chain's
	// double product decides every band as it decided the low one, so equal losses keep equal bands (AXS2-2); the
	// energies are still the float products
	float energy[3] = { 0.0f, 0.0f, 0.0f };
	for ( int g = 0; g < numGroups; g++ )
	{
		const sndRouteLabel_t& leaving = in.labels[groups[g].label];
		energy[0] += groups[g].eLow;
		for ( int b = 1; b < 3; b++ )
		{
			const float band = SndRoute_Band( leaving.loss[b], aperture );
			if ( !( groups[g].product * aperture * band < SND_ROUTE_MIN_ENERGY ) )
			{
				energy[b] += aperture * groups[g].transfer * band;
			}
		}
	}

	// 6 (SD5-7): the strongest group's ray gives the target; the second's only widens it, and only within a quarter of
	// the first's energy. A ray used that is not finite gives no route (AXS-2)
	const bool second = numGroups > 1 && groups[1].eLow >= 0.25f * groups[0].eLow;
	double r1[3];
	double r2[3] = { 0.0, 0.0, 0.0 };
	if ( !SndRoute_Ray( in, groups[0], r1 ) || ( second && !SndRoute_Ray( in, groups[1], r2 ) ) )
	{
		return 0;
	}
	// a ray of floats gives the float sum, rounded once (53 >= 2 x 24 + 2 bits); a ray in double its point (AXP2-4)
	float target[3];
	for ( int k = 0; k < 3; k++ )
	{
		target[k] = ( float )( in.listener[k] + r1[k] );
	}

	// 7: the width, the largest horizontal angle from the ray to the root opening's points. Only a point with no
	// horizontal offset at all has no angle (AXS-3); a point not finite, its height included, gives no route (AXS-2,
	// AXS2-1); a finite point further from the listener than float holds takes its angle in double (AXP2-4)
	const double r1Length = SndRoute_Length( r1 );
	const float u[3] = { ( float )( r1[0] / r1Length ), ( float )( r1[1] / r1Length ), ( float )( r1[2] / r1Length ) };
	float alpha = 0.0f;
	if ( sqrtf( u[0] * u[0] + u[1] * u[1] ) > SND_ROUTE_VERTICAL )
	{
		const float heading = atan2f( u[1], u[0] );
		const sndRouteEdge_t& root = in.edges[groups[0].rootEdge];
		const int numPoints = ( root.numPoints < SND_ROUTE_MAX_POINTS ) ? root.numPoints : SND_ROUTE_MAX_POINTS;
		for ( int p = 0; p < numPoints; p++ )
		{
			const float* point = root.points[p];
			if ( !SndRoute_Finite( point[0] ) || !SndRoute_Finite( point[1] ) || !SndRoute_Finite( point[2] ) )
			{
				return 0;
			}
			const float x = point[0] - in.listener[0];
			const float y = point[1] - in.listener[1];
			if ( x == 0.0f && y == 0.0f )
			{
				continue;		// straight above or below the listener: no horizontal angle
			}
			const float azimuth = ( SndRoute_Finite( x ) && SndRoute_Finite( y ) ) ? atan2f( y, x ) :
				( float )atan2( ( double )point[1] - in.listener[1], ( double )point[0] - in.listener[0] );
			float angle = fabsf( azimuth - heading );
			if ( angle > SND_ROUTE_PI )
			{
				angle = 2.0f * SND_ROUTE_PI - angle;
			}
			if ( angle > alpha )
			{
				alpha = angle;
			}
		}
	}
	if ( second )
	{
		// a second group of comparable strength: two openings render as one wide source
		const double r2Length = SndRoute_Length( r2 );
		const float v[3] = { ( float )( r2[0] / r2Length ), ( float )( r2[1] / r2Length ), ( float )( r2[2] / r2Length ) };
		const float cx = u[1] * v[2] - u[2] * v[1];
		const float cy = u[2] * v[0] - u[0] * v[2];
		const float cz = u[0] * v[1] - u[1] * v[0];
		const float half = 0.5f * atan2f( sqrtf( cx * cx + cy * cy + cz * cz ), u[0] * v[0] + u[1] * v[1] + u[2] * v[2] );
		if ( half > alpha )
		{
			alpha = half;
		}
	}
	if ( alpha > 0.5f * SND_ROUTE_PI )
	{
		alpha = 0.5f * SND_ROUTE_PI;
	}

	// 8: valid only with every output finite; else the outputs stay as they were set first
	const float length = in.labels[groups[0].label].dist;
	bool finite = isfinite( length ) && isfinite( alpha );
	for ( int k = 0; k < 3; k++ )
	{
		finite = finite && isfinite( energy[k] ) && isfinite( target[k] );
	}
	if ( !finite )
	{
		return 0;
	}
	out.valid = 1;
	out.numGroups = numGroups;
	out.label = groups[0].label;
	out.length = length;
	for ( int k = 0; k < 3; k++ )
	{
		out.energy[k] = energy[k];
		out.target[k] = target[k];
	}
	out.alpha = alpha;
	out.rootEdge = groups[0].rootEdge;
	return numGroups;
}

int SndRoute_Resolve( const sndRouteIn_t& in, sndRouteOut_t& out )
{
	sndRouteScratch_t& s = sndRouteScratch;
	s.numTouched = 0;
	const int result = SndRoute_ResolveOn( in, out, s );
	for ( int i = 0; i < s.numTouched; i++ )
	{
		s.head[s.touched[i]] = 0;
	}
	s.numTouched = 0;
	return result;
}

/*
========================
SndRoute_Coefficient

R-R3-4, the voices' fit (snd_occlusion.cpp, ResolveEmitter step 5): the mid band's excess over the low band, scaled by
muffle, sets a first-order cutoff fitted at 2.5 kHz; the high band is not fitted (SD5-29). Energies, so the ratio's
decibels are 10 log10. The suit caps the cutoff at 2 kHz, an open route included.
========================
*/
float SndRoute_Coefficient( const float energy[3], const float muffle, const float minCutoff, const bool suit )
{
	if ( !( energy[0] > 0.0f ) )
	{
		return 1.0f;		// no low energy: nothing to filter
	}
	float delta = 60.0f;	// no mid energy
	if ( energy[1] > 0.0f )
	{
		// AXS-6: the ratio in double, which two finite floats can overflow; within float's span it rounds to the
		// float ratio, so the float log keeps every ordinary result
		const double ratio = ( double )energy[0] / energy[1];
		delta = muffle * 10.0f * ( ( ratio > 1.0 / SND_ROUTE_FLOAT_SPAN && ratio < SND_ROUTE_FLOAT_SPAN ) ? log10f( ( float )ratio ) : ( float )log10( ratio ) );
	}
	bool open = true;
	float cutoff = 0.0f;
	if ( delta > 0.0f )
	{
		const float excess = powf( 10.0f, 0.1f * delta ) - 1.0f;
		if ( excess > 0.0f )
		{
			cutoff = 2500.0f / sqrtf( excess );
			if ( cutoff < minCutoff )
			{
				cutoff = minCutoff;
			}
			open = false;
		}
	}
	if ( suit && ( open || cutoff > 2000.0f ) )
	{
		cutoff = 2000.0f;
		open = false;
	}
	if ( open || cutoff > 20000.0f )
	{
		return 1.0f;
	}
	return 1.0f - expf( -2.0f * SND_ROUTE_PI * cutoff / 44100.0f );
}

//puncho start - R3a3 (R-R3-80 to R-R3-83): the track step, the level selection, the want builder and the send slot
#if defined( USE_SOUND_MIXER )
#include "snd_reverbmix.h"
#include "snd_hrtf.h"

static const float SND_ROOM_CORR_MAX_DB = 12.0f;		// R-R3-81 rule 7: a target held to +-12 dB
static const float SND_ROOM_CORR_STEP_DB = 0.5f;		// the correction's glide, dB a step
static const float SND_ROOM_LEVEL_MIN_DB = -120.0f;		// a level at or below it is silent
static const double SND_ROOM_MIN_DIR = 1e-6;			// units: a shorter boundary vector has no direction

// a correction's target: held to +-12 dB; 0 when invalid or not finite
static float SndRoomTrack_CorrTarget( const float targetDb, const bool valid )
{
	if ( !valid || !SndRoute_Finite( targetDb ) )
	{
		return 0.0f;
	}
	return targetDb < -SND_ROOM_CORR_MAX_DB ? -SND_ROOM_CORR_MAX_DB : targetDb > SND_ROOM_CORR_MAX_DB ? SND_ROOM_CORR_MAX_DB : targetDb;
}

// toward target by at most step, landing on it
static float SndRoomTrack_Toward( const float value, const float target, const float step )
{
	if ( fabsf( target - value ) <= step )
	{
		return target;
	}
	return value < target ? value + step : value - step;
}

/*
========================
SndRoomTrack_Step

R-R3-81. The held boundary is the last unit vector from the listener to the zone's smoothed point that had a length:
the room is heard from where it was last seen while the listener stands in it (P) or its route fails. The role mixes
the own set (rho 1, the zone the encoding is chosen for) with the directional one; the correction is half weight in
amplitude, R5 adds the source's half. A step reads only its inputs and t
========================
*/
void SndRoomTrack_Step( const sndRoomTrackIn_t& in, sndRoomTrack_t& t, sndRoomTrackOut_t& out )
{
	// 1. a repeat of the serial: the cache, whatever the other inputs
	if ( t.resolved && in.serial == t.serial )
	{
		out = t.last;
		return;
	}
	//puncho - NPB: (B5) under the place switch the role's target is the zone's weight e (P's 1)
	const float placeE = ( in.placeWeight > 0.0f ) ? ( ( in.placeWeight < 1.0f ) ? in.placeWeight : 1.0f ) : 0.0f;
	const float roleTarget = ( in.placeOn != 0 ) ? placeE : ( in.isOwn ? 1.0f : 0.0f );
	const float corrTarget[2] = { SndRoomTrack_CorrTarget( in.corrEarlyTargetDb, in.earlyValid ),
								  SndRoomTrack_CorrTarget( in.corrLateTargetDb, in.lateValid ) };
	// 2. a snap first
	if ( in.snap )
	{
		t.hasHeld = 0;
		t.rho = roleTarget;
		t.corrEarlyDb = corrTarget[0];
		t.corrLateDb = corrTarget[1];
	}
	// 3. the held boundary: a valid route's vector replaces it only when it is finite and has a length; frozen while P
	bool boundary = false;
	if ( !in.isP && in.routeValid )
	{
		const double d[3] = { ( double )in.point[0] - in.listener[0], ( double )in.point[1] - in.listener[1],
							  ( double )in.point[2] - in.listener[2] };
		const double length = sqrt( d[0] * d[0] + d[1] * d[1] + d[2] * d[2] );
		if ( isfinite( length ) && length >= SND_ROOM_MIN_DIR )
		{
			for ( int k = 0; k < 3; k++ )
			{
				t.heldDir[k] = ( float )( d[k] / length );
			}
			t.heldAlpha = in.alpha;
			t.hasHeld = 1;
			boundary = true;
		}
	}
	// 4. the direction: this update's vector, else the held one, else the own set only
	const bool directional = boundary || t.hasHeld;
	const float alpha = boundary ? in.alpha : t.heldAlpha;
	// 5. the role, from where it stands
	if ( !in.snap )
	{
		const float step = ( in.glideMs > 0.0f && in.dtMs >= 0.0f ) ? in.dtMs / in.glideMs : 1.0f;
		t.rho = SndRoomTrack_Toward( t.rho, roleTarget, SndRoute_Finite( step ) ? step : 1.0f );
	}
	// 6. the encode, the direction in the listener's frame; the axis is not smoothed
	const float none[3] = { 0.0f, 0.0f, 0.0f };
	SndRoom_Encode( none, 0.0f, 1, out.encode );
	if ( directional )
	{
		float u[3], other[2][4], own[2][4];
		for ( int i = 0; i < 3; i++ )
		{
			u[i] = in.axis[i][0] * t.heldDir[0] + in.axis[i][1] * t.heldDir[1] + in.axis[i][2] * t.heldDir[2];
		}
		memcpy( own, out.encode, sizeof( own ) );
		SndRoom_Encode( u, alpha, 0, other );
		SndRoom_Mix( own, other, t.rho, out.encode );
	}
	// Exact 4-channel full-width diffuse FOA power normalization (E[W^2]=E[Y^2]=E[Z^2]=E[X^2]=2)
	// including Z/X contribution at t.rho so (W,Y,Z,X) scale identically across all rho in [0..1]
	// and match own-room target ear power 2.0 (headphones/stereo) or 1.0 (mono).
	{
		const double rho = t.rho <= 0.0f ? 0.0 : ( t.rho >= 1.0f ? 1.0 : ( double )t.rho );
		double eSum[4], eDiff[4];
		for ( int k = 0; k < 4; k++ )
		{
			eSum[k] = 0.5 * ( ( double )out.encode[0][k] + ( double )out.encode[1][k] );
			eDiff[k] = 0.5 * ( ( double )out.encode[0][k] - ( double )out.encode[1][k] );
		}
		double power = 0.0;
		double target = 2.0;
		if ( in.decode == SND_MIX_DECODE_HEADPHONES )
		{
			double Q[SND_HRTF_CHANNELS][SND_HRTF_CHANNELS];
			SndHrtf_GetFieldQ( Q );
			double pSum = 0.0, pDiff = 0.0;
			for ( int k = 0; k < 4; k++ )
			{
				for ( int l = 0; l < 4; l++ )
				{
					pSum += eSum[k] * Q[k][l] * eSum[l];
					pDiff += eDiff[k] * Q[k][l] * eDiff[l];
				}
			}
			power = 2.0 * pSum + 2.0 * ( pDiff + rho * rho * ( Q[2][2] + Q[3][3] ) );
			target = 2.0;
		}
		else if ( in.decode == SND_MIX_DECODE_STEREO )
		{
			const double lSum = 0.5 * ( eSum[0] + eSum[1] ), rSum = 0.5 * ( eSum[0] - eSum[1] );
			const double lDiff = 0.5 * ( eDiff[0] + eDiff[1] ), rDiff = 0.5 * ( eDiff[0] - eDiff[1] );
			power = 2.0 * ( lSum * lSum + rSum * rSum ) + 2.0 * ( lDiff * lDiff + rDiff * rDiff );
			target = 2.0;
		}
		else if ( in.decode == SND_MIX_DECODE_MONO )
		{
			const double mSum = 0.70710678 * eSum[0], mDiff = 0.70710678 * eDiff[0];
			power = 2.0 * ( mSum * mSum ) + 2.0 * ( mDiff * mDiff );
			target = 1.0;
		}
		if ( power > 0.0 && isfinite( power ) )
		{
			const float scale = ( float )sqrt( target / power );
			for ( int o = 0; o < 2; o++ )
			{
				for ( int k = 0; k < 4; k++ )
				{
					out.encode[o][k] *= scale;
				}
			}
		}
	}
	// 7. the correction: 0.5 dB a step toward its target; invalid is 0 at once, a gain of exactly 1
	//puncho - NPB: (B5) under the place switch an invalid one glides to 0 dB at the same step (no step as P changes)
	const bool glideOut = ( in.placeOn != 0 );
	t.corrEarlyDb = in.earlyValid ? SndRoomTrack_Toward( t.corrEarlyDb, corrTarget[0], SND_ROOM_CORR_STEP_DB ) :
					( glideOut ? SndRoomTrack_Toward( t.corrEarlyDb, 0.0f, SND_ROOM_CORR_STEP_DB ) : 0.0f );
	t.corrLateDb = in.lateValid ? SndRoomTrack_Toward( t.corrLateDb, corrTarget[1], SND_ROOM_CORR_STEP_DB ) :
				   ( glideOut ? SndRoomTrack_Toward( t.corrLateDb, 0.0f, SND_ROOM_CORR_STEP_DB ) : 0.0f );
	const float earlyGain = ( t.corrEarlyDb == 0.0f ) ? 1.0f : ( float )pow( 10.0, t.corrEarlyDb / 40.0 );
	const float lateGain = ( t.corrLateDb == 0.0f ) ? 1.0f : ( float )pow( 10.0, t.corrLateDb / 40.0 );
	// 8. the output, then the commit
	float level = 1.0f;
	if ( !in.isP )
	{
		level = !( in.levelDb > SND_ROOM_LEVEL_MIN_DB ) ? 0.0f : ( float )pow( 10.0, in.levelDb / 20.0 );
	}
	out.filterCoef = in.isP ? in.suitCoef : in.coef;
	//puncho - NPB: (B5) the blend, P's track too: the level lerp( route, 1, e ) as the caller glided it in dB (placeLevel), the filter
	// lerp( route's, the suit's, e )
	if ( in.placeOn != 0 )
	{
		level = ( in.placeLevel > 0.0f ) ? ( ( in.placeLevel < 1.0f ) ? in.placeLevel : 1.0f ) : 0.0f;
		out.filterCoef = in.coef + ( in.suitCoef - in.coef ) * placeE;
	}
	out.early = level * earlyGain;
	out.late = level * lateGain;
	out.snapped = in.snap ? 1 : 0;
	const float rhoClamped = t.rho <= 0.0f ? 0.0f : ( t.rho >= 1.0f ? 1.0f : t.rho );
	out.rhoQ = ( unsigned char )floorf( rhoClamped * 255.0f + 0.5f );
	out.pad[0] = out.pad[1] = 0;
	t.serial = in.serial;
	t.resolved = 1;
	t.snapped = out.snapped;
	t.pad = 0;
	t.last = out;
}

/*
========================
SndRoomLevels_Select

R-R3-80. B2: the stored levels from the begin hook's lookup; a failed lookup is invalid, never the record. B1: the
levels the pool recorded at the room's load once GetBuiltLevels has them, else the record's dB above silence
========================
*/
void SndRoomLevels_Select( const sndRoomLevelSource_t& in, bool& earlyValid, bool& lateValid )
{
	earlyValid = lateValid = false;
	if ( in.kind == SND_IR_BAKE_B2 )
	{
		earlyValid = in.lookupOk && !in.early.silent && in.early.offsetValid;
		lateValid = in.lookupOk && !in.late.silent && in.late.offsetValid;
	}
	else if ( in.kind == SND_IR_BAKE_B1 && in.built )
	{
		earlyValid = !in.early.silent && in.early.offsetValid;
		lateValid = !in.late.silent && in.late.offsetValid;
	}
	else if ( in.kind == SND_IR_BAKE_B1 )
	{
		earlyValid = in.recordEarlyDb > SND_IR_SILENT_DB;
		lateValid = in.recordLateDb > SND_IR_SILENT_DB;
	}
}

static bool SndRoomWants_Has( const int* zones, const int count, const int zone )
{
	for ( int i = 0; i < count && zones != NULL; i++ )
	{
		if ( zones[i] == zone )
		{
			return true;
		}
	}
	return false;
}

// a want for zone unless it is out of range, already wanted (the first kind kept) or the list is full
static void SndRoomWants_Add( const sndRoomWantsIn_t& in, const int zone, const int kind, sndRoomWant_t* out, int& n,
							  const int capacity )
{
	if ( zone < 0 || zone >= in.numZones || n >= capacity )
	{
		return;
	}
	for ( int k = 0; k < n; k++ )
	{
		if ( out[k].zone == zone )
		{
			return;
		}
	}
	sndRoomWant_t& w = out[n++];
	w.zone = zone;
	w.kind = kind;
	w.score = 0.0f;
	const sndRoomTrackOut_t* o = ( in.outs != NULL ) ? in.outs[zone] : NULL;
	bool finite = o != NULL && SndRoute_Finite( o->early ) && SndRoute_Finite( o->late ) && SndRoute_Finite( o->filterCoef );
	for ( int k = 0; k < 8 && finite; k++ )
	{
		finite = SndRoute_Finite( o->encode[k >> 2][k & 3] );
	}
	if ( finite )
	{
		w.earlyGain = o->early;
		w.lateGain = o->late;
		w.filterCoef = o->filterCoef;
		memcpy( w.encode, o->encode, sizeof( w.encode ) );
		const float encScale = 0.5f * ( o->encode[0][0] + o->encode[1][0] );
		w.foaWeight = ( ( float )o->rhoQ * ( 1.0f / 255.0f ) ) * encScale;
		return;
	}
	// no output, or a number not finite: no want values (section 11)
	const float none[3] = { 0.0f, 0.0f, 0.0f };
	w.earlyGain = w.lateGain = 0.0f;
	w.filterCoef = 1.0f;
	SndRoom_Encode( none, 0.0f, 1, w.encode );
	w.foaWeight = 0.0f;	// F3-03: silent fallback want does not need twin FOA work
}

/*
========================
SndRoomWants_Build

R-R3-82: HOLD P; HOLD lastLiveP while P's room is not live and lastLiveP's is, with a second usable slot to load P in
and P not failed (else the old room rings out, and with one slot P's HOLD closes it and reuses its slot: a gap with
no room fed); RING every other live zone; PREPARE step 1's candidate
========================
*/
int SndRoomWants_Build( const sndRoomWantsIn_t& in, sndRoomWant_t* out, const int capacity )
{
	int n = 0;
	const bool pLive = SndRoomWants_Has( in.liveZones, in.numLiveZones, in.P );
	const bool pFailed = in.P >= 0 && in.P < in.numZones && in.zoneFailed != NULL &&
						 ( ( in.zoneFailed[in.P >> 3] >> ( in.P & 7 ) ) & 1 ) != 0;
	SndRoomWants_Add( in, in.P, SND_ROOM_WANT_HOLD, out, n, capacity );
	if ( !pLive && SndRoomWants_Has( in.liveZones, in.numLiveZones, in.lastLiveP ) && in.usableSlots >= 2 && !pFailed )
	{
		SndRoomWants_Add( in, in.lastLiveP, SND_ROOM_WANT_HOLD, out, n, capacity );
	}
	for ( int i = 0; i < in.numLiveZones && in.liveZones != NULL; i++ )
	{
		SndRoomWants_Add( in, in.liveZones[i], SND_ROOM_WANT_RING, out, n, capacity );
	}
	SndRoomWants_Add( in, in.candidate, SND_ROOM_WANT_PREPARE, out, n, capacity );
	return n;
}

int SndRoomSend_After( const int P, const int slotOfP, const int slotOfLastLiveP, int& lastLiveP )
{
	if ( P >= 0 && slotOfP >= 0 )
	{
		lastLiveP = P;
		return slotOfP;
	}
	return ( slotOfLastLiveP >= 0 ) ? slotOfLastLiveP : -1;
}
#endif
//puncho end
