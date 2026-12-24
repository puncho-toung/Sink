#include "../SJ_Map.h"
#include <cstdio>
#include <sys/resource.h>
#include <unistd.h>

// Run in a child test process. Constrain only this process's soft limit.
// RLIMIT_NPROC is ignored by root and by some privileged containers.
int main()
{
#if defined(__cpp_exceptions) && __cpp_exceptions
	rlimit before;
	if ( geteuid() == 0 || getrlimit( RLIMIT_NPROC, &before ) != 0 ) return 77;
	const rlimit denied{ 0, before.rlim_max };
	if ( setrlimit( RLIMIT_NPROC, &denied ) != 0 ) return 77;
	const char* error;
	unsigned failed;
	const bool created = SJ_LoadMap( {}, 4, error, failed );
	if ( setrlimit( RLIMIT_NPROC, &before ) != 0 ) return 1;
	if ( created ) return SJ_FreeMap() ? 77 : 1;
	sjMapStats_t stats;
	if ( !error || SJ_MapStats( stats ) || !SJ_LoadMap( {}, 4, error, failed ) || !SJ_FreeMap() ) return 1;
	std::puts( "OS worker refusal cleaned up, four-way restart passed" );
	return 0;
#else
	return 77;
#endif
}
