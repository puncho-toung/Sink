#ifndef SJ_REPLAY_H
#define SJ_REPLAY_H

#include "../SJ_Runtime.h"
#include <cstdint>
#include <vector>

struct sjRun_t
{
	std::vector<uint64_t> ticks;
	std::vector<uint32_t> continuation;
	double medianUs = 0.0, idleUs = 0.0, kickUs = 0.0;
	unsigned activeSteps = 0, idleAwake = 0;
	unsigned commands = 0, checkpoints = 0, kicks = 0, awake = 0;
	unsigned snapshotBytes = 0;
	float maxMotion = 0.0f;
	unsigned firstSleep = 0, stop = 0;
	unsigned split = 0, fallback = 0;
	float distance = 0, transverse = 0, atStop = 0, creep = 0;
};

unsigned SJ_SceneCount();
const char* SJ_SceneName( unsigned index );
bool SJ_Replay( idSJRuntime& runtime, unsigned index, bool restore, sjRun_t& run );

#endif
