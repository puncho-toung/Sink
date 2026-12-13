//puncho: WP-C2, deterministic room impulse responses with no engine state.
#ifndef __SND_IRBUILDER_H__
#define __SND_IRBUILDER_H__

#include <stdint.h>

//puncho - the director (DR-265): the 1.0 s cap of DR-253 is the engine's; a listening demo may be built at another cap to put it to the ear (WP-C2 R-C2-1). Off builds: B1's cap.
// Mixer builds: B1 keeps PlanRecord's literal 100 (R-R1-5), the bake plans to PlanHistogram's 400, and this must equal SND_CONV_MAX_PARTITIONS (snd_reverbmix.cpp:8).
#ifdef USE_SOUND_MIXER
#define SND_IR_ROOM_PARTITIONS	400	//puncho: DR-471, equal to SND_CONV_ROOM_PARTITIONS
#else
#define SND_IR_ROOM_PARTITIONS	100
#endif
#ifndef SND_IR_MAX_PARTITIONS_CAP
#define SND_IR_MAX_PARTITIONS_CAP	SND_IR_ROOM_PARTITIONS
#endif

enum
{
	SND_IR_RATE = 44100,
	SND_IR_PARTITION = 441,
	SND_IR_MAX_PARTITIONS = SND_IR_MAX_PARTITIONS_CAP,
	SND_IR_EARLY_SAMPLES = 3528,
	SND_IR_TAPER_SAMPLES = 882
};
#define SND_IR_SILENT_DB ( -99.99f )

struct sndIRRecord_t
{
	float	decayTime[3];
	float	earlyDb;
	float	lateDb;
	float	preDelay;
	float	lateDelay;
};

#if defined( USE_SOUND_MIXER ) || defined( DMAP )
//puncho: DR-434, standalone validation needs the scale bound without the a1 DSP API.
static constexpr float SND_IR_MAX_STORED_SCALE = 65536.0f;
#endif

#ifdef USE_SOUND_MIXER
//puncho: R1a1, borrowed input only during BeginHistogram/PlanHistogram.
struct sndIRHistogram_t
{
	const float*	bins[3];
	int				numBins;
	float			continuationEnergy[3];
};
struct sndIRPlan_t { int numPartitions; bool tailCapped; };
struct sndIRLevel_t
{
	double energy, db, recordOffsetDb;
	bool silent, recordLevelValid, offsetValid;
};
//puncho: R1b1 (DR-446), the stored IR's borrowed views; the factory is in snd_acousticfile.h.
enum sndIRBakeKind_t { SND_IR_BAKE_B1 = 0, SND_IR_BAKE_NONE = 1, SND_IR_BAKE_B2 = 2 };
struct sndBakeStep1_t;
struct sndIRStoredMap_t;
struct sndIRStoredView_t
{
	sndIRStoredView_t();
	bool IsValid() const;
private:
	friend struct sndIRStoredMap_t;
	friend class idSoundIRBuilder;
	const unsigned char* samples;
	unsigned int sampleBytes, seed;
	int numPartitions;
	bool valid, tailCapped;
	sndIRLevel_t early, late;
};
inline unsigned int SndIR_ValidateStoredMap( const unsigned char* block,
	int step1Bytes, int fileBytes, sndBakeStep1_t& parsed, sndIRStoredMap_t& out );
struct sndIRStoredMap_t
{
	sndIRStoredMap_t();
	bool IsValid() const;
	int NumZones() const;
	bool GetZoneIR( int zone, sndIRStoredView_t& out ) const;
private:
	friend unsigned int SndIR_ValidateStoredMap( const unsigned char*, int, int,
		sndBakeStep1_t&, sndIRStoredMap_t& );
	const unsigned char* section;
	unsigned int sectionBytes;
	int numZones;
};
#endif

// Two RBJ sections; each a row contains a1 and a2, with a0 normalized to one.
void SndIR_Butterworth4( bool highPass, double frequency, float b[2][3], float a[2][2] );

// One caller at a time; no lock is taken here.
// The calling thread must enable flush-to-zero and denormals-are-zero.
// A gap between parts lets the filters ring down through the denormal range.
class idSoundIRBuilder
{
public:
				idSoundIRBuilder();
	void		Begin( const sndIRRecord_t& record, unsigned int zoneSeed );
	int			NumPartitions() const { return numPartitions; }
	int			PartitionsDone() const { return partitionsDone; }
	bool		NextPartition( float* left, float* right );
#ifdef USE_SOUND_MIXER
	//puncho: Pure plans; levels become available only after the final emission.
	static void	PlanRecord( const sndIRRecord_t&, sndIRPlan_t& );
	static bool	PlanHistogram( const sndIRRecord_t&, const sndIRHistogram_t&, sndIRPlan_t& );
	static bool	PlanStored( const sndIRStoredView_t&, sndIRPlan_t& );
	static bool	ReadStoredLevels( const sndIRStoredView_t&, sndIRLevel_t&, sndIRLevel_t& );
	bool		BeginStored( const sndIRStoredView_t& );
	bool		BeginHistogram( const sndIRRecord_t&, const sndIRHistogram_t&, unsigned int seed );
	void		SetZoneFoa( const int16_t* foa, int bins );
	bool		NextPartitionFOA( float* left, float* right, float* zOut, float* xOut );
	bool		WasTailCapped() const;
	bool		GetEarlyLevels( sndIRLevel_t& out ) const;
	bool		GetLateLevels( sndIRLevel_t& out ) const;
	const unsigned char* EncodedPartition() const;
#endif

private:
	sndIRRecord_t	record;
	double			decayStep[3];
	double			earlyAmplitude;
	double			lateAmplitude;
	float			sampleStep[3];
	float			filterB[8][3];
	float			filterA[8][2];
	float			filterState[2][8][2];
	uint32_t		noiseState[2][3];
	int				earlyStart;
	int				lateStart;
	int				numPartitions;
	int				partitionsDone;
#ifdef USE_SOUND_MIXER
	//puncho: B saved bins and the first continuation; no input pointer survives Begin.
	void			InitStreams( unsigned int zoneSeed );
	float			histogram[3][401];
	unsigned char	encoded[1772];
	sndIRLevel_t	levels[2];
	int				numBins;	// Negative after a codec failure, until the next Begin.
	bool			histogramMode, tailCapped, levelsReady, encodedReady;
	//puncho: R1b1 (DR-446), the borrowed stored partitions; set only by BeginStored.
	const unsigned char*	storedSamples;
	bool			storedMode;
	// 4-channel FOA directional energy field (borrowed for current load) + decorrelator state.
	const int16_t*	zoneFoa;
	int				zoneFoaBins;
	float			foaFilterState[2][8][2];	// independent Z/X noise streams for synthesized (B1) rooms
	uint32_t		foaNoiseState[2][3];
	// Prime pure delay + 3 mutually-prime Schroeder all-passes per channel (stored/histogram rooms).
	float			foaDelayZ[31];
	float			foaApZ1[79];
	float			foaApZ2[173];
	float			foaApZ3[389];
	float			foaDelayX[41];
	float			foaApX1[97];
	float			foaApX2[211];
	float			foaApX3[467];
	int				foaDelayZIdx;
	int				foaApZ1Idx;
	int				foaApZ2Idx;
	int				foaApZ3Idx;
	int				foaDelayXIdx;
	int				foaApX1Idx;
	int				foaApX2Idx;
	int				foaApX3Idx;
#endif
};

#endif
