// ---- MS ( S-a F2 ) ----
#ifndef VOGEL_INC_HLSL
#define VOGEL_INC_HLSL

// The shadow filter's Vogel disk as a table ( the mips-and-shading package, step F2 ): tap i lies at
// sqrt( i + 0.5 ) * ( cos( 2.4 i ), sin( 2.4 i ) ), unscaled, for i = 0 .. 63 ( r_shadowMapSamples is 1 to 64 ).
// Written by plans/renderer-upgrade/ms-2026-11-30 ( double precision, rounded to float ). A pixel turns the disk by its
// noise phase phi and scales it by 1 / sqrt( samples ): VogelDiskOffset, with sin, cos and the scale taken once a pixel.
static const float2 VOGEL64[64] =
{
	float2( 0.707106769f, 0.0f ), float2( -0.903119147f, 0.827270091f ), float2( 0.138348043f, -1.57507455f ), float2( 1.13812113f, 1.48481667f ),
	float2( -2.08883834f, -0.369802952f ), float2( 1.97901297f, -1.25837505f ), float2( -0.662406862f, 2.46195388f ), float2( -1.26162028f, -2.43070245f ),
	float2( 2.73827434f, 1.00092638f ), float2( -2.84941339f, 1.17509294f ), float2( 1.37449706f, -2.93440938f ), float2( 1.01361215f, 3.23613811f ),
	float2( -3.05820107f, -1.77409303f ), float2( 3.58891273f, -0.7872141f ), float2( -2.19163084f, 3.11396122f ), float2( -0.503793538f, -3.90463734f ),
	float2( 3.10447836f, 2.61958289f ), float2( -4.17983484f, 0.170232102f ), float2( 3.05079794f, -3.03193521f ), float2( -0.207057655f, 4.41102314f ),
	float2( -2.8983767f, -3.47842097f ), float2( 4.59492111f, 0.621852815f ), float2( -3.89586329f, 2.70596552f ), float2( 1.06797481f, -4.72857571f ),
	float2( 2.45712876f, 4.296803f ), float2( -4.80944967f, -1.53921819f ), float2( 4.67520285f, -2.15464091f ), float2( -2.0293231f, 4.83547783f ),
	float2( -1.80166781f, -5.02533531f ), float2( 4.80511189f, 2.53197503f ), float2( -5.34181595f, 1.40178537f ), float2( 3.04082346f, -4.71735001f ),
	float2( 0.958981097f, 5.61964035f ), float2( -4.57175875f, -3.54951f ), float2( 5.85421705f, -0.477641582f ), float2( -4.05170774f, 4.36848545f ),
	float2( 0.0374694429f, -6.04140663f ), float2( 4.10826492f, 4.54116249f ), float2( -6.1775527f, -0.58124119f ), float2( 5.01174212f, -3.79241896f ),
	float2( -1.14825237f, 6.25951385f ), float2( -3.42284775f, -5.45748234f ), float2( 6.28469229f, 1.73281288f ), float2( -5.87263823f, 3.00201964f ),
	float2( 2.32901001f, -6.25105667f ), float2( 2.53295064f, 6.25173283f ), float2( -6.15716314f, -2.93075824f ), float2( 6.58960581f, -2.01918173f ),
	float2( -3.53185129f, 6.00216818f ), float2( -1.46474969f, -6.88146114f ), float2( 5.7858429f, 4.12601757f ), float2( -7.1229105f, 0.874152839f ),
	float2( 4.70697546f, -5.50857353f ), float2( 0.252313733f, 7.31001616f ), float2( -5.17136478f, -5.26848984f ), float2( 7.43932867f, 0.395463824f ),
	float2( -5.80443144f, 4.77583265f ), float2( 1.06354082f, -7.50792122f ), float2( 4.32419443f, 6.30883074f ), float2( -7.51342201f, -1.74599242f ),
	float2( 6.7759366f, -3.81925178f ), float2( -2.43666053f, 7.45403814f ), float2( -3.26437044f, -7.2002697f ), float2( 7.32857752f, 3.12920904f ),
};

// tap index's offset on the unit disk scaled by invSqrtSamples, turned by phi ( sinPhi, cosPhi )
float2 VogelDiskOffset( uint index, float invSqrtSamples, float sinPhi, float cosPhi )
{
	const float2 v = VOGEL64[ min( index, 63u ) ];
	return float2( v.x * cosPhi - v.y * sinPhi, v.x * sinPhi + v.y * cosPhi ) * invSqrtSamples;
}

#endif // VOGEL_INC_HLSL
// ---- END MS ----
