#ifndef SJ_PROBE_H
#define SJ_PROBE_H

// The engine boundary contains no Jolt types, SIMD defines or allocator state.
struct sjProbe_t
{
	const char* stage;
	unsigned	updateError;
	float		heightUnits;
	int			workers;
	bool		sleeping;
};

bool SJ_RunProbe( sjProbe_t& out );

#endif
