// probe_parallax.inc.hlsl - Shared environment-probe depth-cube parallax march and inter-probe visibility.
// Unified across forward.ps.hlsl, ambient_lighting_IBL.ps.hlsl, and ambient_lightgrid_IBL.ps.hlsl.

#ifndef PROBE_PARALLAX_INC_HLSL
#define PROBE_PARALLAX_INC_HLSL

float3 ParallaxCorrectAndOcclude( TextureCube depthCube, SamplerState linearClamp,
								  float3 worldPos, float3 reflDir, float3 probeCentre,
								  float probeFarDist, float roughness, bool roughMarchCap, float contactFloor,
								  out float occlusion, out float hitDist )
{
	occlusion = 1.0;
	hitDist = probeFarDist;

	int steps = (int) lerp( 16.0, 4.0, roughness );
	if( roughMarchCap )
	{
		steps = max( 2, (int) lerp( 16.0, 2.0, saturate( roughness / 0.75 ) ) );
	}
	const float rawStep = probeFarDist / max( (float) steps, 1.0 );
	const float seedDist = min( rawStep * 0.5, probeFarDist * 0.03 );
	const float stepLen = ( probeFarDist - seedDist ) / max( (float) steps, 1.0 );

	float3 rayPos = worldPos + reflDir * seedDist;
	const float3 dSeed = rayPos - probeCentre;
	const float seedLen = length( dSeed );
	float prevScn = depthCube.SampleLevel( linearClamp, dSeed / max( seedLen, 1e-5 ), 0 ).r;
	float prevDiff = seedLen - prevScn;

	const int bisectSteps = ( roughness < 0.5 ) ? 4 : 3;
	const float bw = stepLen * exp2( -float( bisectSteps ) );
	const float maxJump = min( max( bw * 2.5, probeFarDist * 0.01 ), probeFarDist * 0.08 );
	const float maxScnDrop = max( bw * 1.5, probeFarDist * 0.006 );
	const int maxRefines = 2;
	int refineCount = 0;

	bool hasCliff = false;
	float cliffScn = 0.0;
	float3 lastFreePos = rayPos;
	float lastFreeDiff = prevDiff;
	float3 recovPos = rayPos;
	float recovDiff = 1e9;
	float3 fallbackPos = rayPos;
	float fallbackDiff = 1e9;

	[loop]
	for( int i = 0; i < steps; i++ )
	{
		float3 nextPos = rayPos + reflDir * stepLen;
		float3 d = nextPos - probeCentre;
		float rayDist = length( d );
		float scnDist = depthCube.SampleLevel( linearClamp, d / max( rayDist, 1e-5 ), 0 ).r;
		float diff = rayDist - scnDist;

		if( diff <= 0.0 )
		{
			hasCliff = false;
			lastFreePos = nextPos;
			lastFreeDiff = diff;
			recovDiff = 1e9;
			fallbackDiff = 1e9;
		}
		// Require front-to-back crossing and reject foreground occluder depth cliffs
		else if( prevDiff <= 0.0 && diff > 0.0 )
		{
			bool isCliff = true;
			if( refineCount < maxRefines )
			{
				refineCount++;
				float3 loPos = rayPos;
				float3 hiPos = nextPos;
				float loDiff = prevDiff;
				float hiDiff = diff;
				float loScn = prevScn;
				float hiScn = scnDist;

				// unrolled to its largest count ( bisectSteps is 3 or 4 ): the same taps and arithmetic, scheduled ahead
				[unroll]
				for( int b = 0; b < 4; b++ )
				if( b < bisectSteps )
				{
					float3 midPos = 0.5 * ( loPos + hiPos );
					float3 dm = midPos - probeCentre;
					float midLen = length( dm );
					float midScn = depthCube.SampleLevel( linearClamp, dm / max( midLen, 1e-5 ), 0 ).r;
					float midDiff = midLen - midScn;
					if( midDiff > 0.0 )
					{
						hiPos = midPos;
						hiDiff = midDiff;
						hiScn = midScn;
					}
					else
					{
						loPos = midPos;
						loDiff = midDiff;
						loScn = midScn;
					}
				}

				isCliff = ( ( hiDiff - loDiff ) > maxJump )
						|| ( ( loScn - hiScn ) > maxScnDrop )
						|| ( ( prevScn - scnDist ) > stepLen * 0.75 && ( loScn - hiScn ) > bw * 0.5 );
				if( !isCliff )
				{
					float t = saturate( loDiff / min( loDiff - hiDiff, -1e-4 ) );
					float3 hitPos = lerp( loPos, hiPos, t );

					// Confirm ray stays behind surface and scnDist does not jump back up (thin 64x64 occluder exit)
					const float3 afterPos = hitPos + reflDir * stepLen;
					const float3 da = afterPos - probeCentre;
					const float afterLen = length( da );
					const float afterScn = depthCube.SampleLevel( linearClamp, da / max( afterLen, 1e-5 ), 0 ).r;
					if( ( afterLen - afterScn ) > 0.0 && ( afterScn - hiScn ) <= stepLen * 0.5 )
					{
						hitDist = length( hitPos - worldPos );
						const float contactRange = ( contactFloor > 0.0 ) ? min( probeFarDist * 0.15, 64.0 ) : ( probeFarDist * 0.5 );
						occlusion = lerp( contactFloor, 1.0, saturate( hitDist / max( contactRange, 1e-4 ) ) );
						float3 hitD = hitPos - probeCentre;
						return hitD / max( length( hitD ), 1e-5 );
					}
					isCliff = true;
				}
			}
			if( isCliff )
			{
				hasCliff = true;
				cliffScn = scnDist;
				lastFreePos = rayPos;
				lastFreeDiff = prevDiff;
				recovDiff = 1e9;
				fallbackPos = nextPos;
				fallbackDiff = diff;
			}
		}
		else if( hasCliff )
		{
			if( scnDist > cliffScn + stepLen * 0.35 )
			{
				if( diff < recovDiff )
				{
					recovDiff = diff;
					recovPos = nextPos;
				}
			}
			else
			{
				cliffScn = min( cliffScn, scnDist );
			}
			if( diff < fallbackDiff )
			{
				fallbackDiff = diff;
				fallbackPos = nextPos;
			}
		}

		rayPos = nextPos;
		prevDiff = diff;
		prevScn = scnDist;
	}

	if( hasCliff && ( recovDiff < 1e8 || fallbackDiff < 1e8 ) )
	{
		const bool useRecov = ( recovDiff < 1e8 );
		const float endDiff = useRecov ? recovDiff : fallbackDiff;
		const float3 endPos = useRecov ? recovPos : fallbackPos;
		const float t = saturate( lastFreeDiff / min( lastFreeDiff - endDiff, -1e-4 ) );
		const float3 hitPos = lerp( lastFreePos, endPos, t );
		hitDist = length( hitPos - worldPos );
		const float contactRange = ( contactFloor > 0.0 ) ? min( probeFarDist * 0.15, 64.0 ) : ( probeFarDist * 0.5 );
		occlusion = lerp( contactFloor, 1.0, saturate( hitDist / max( contactRange, 1e-4 ) ) );
		const float3 hitD = hitPos - probeCentre;
		return hitD / max( length( hitD ), 1e-5 );
	}
	return reflDir;
}

// can this probe see worldPos? 1 = fully visible, -> 0 = behind geometry.
// Bias keeps points lying ON a surface visible; fade softens the wall transition.
float ProbeVisibility( TextureCube depthCube, SamplerState linearClamp, float3 worldPos, float3 probePos, float probeFarDist )
{
	const float3 toP = worldPos - probePos;
	const float dP = length( toP );
	const float scn = depthCube.SampleLevel( linearClamp, toP / max( dP, 1e-5 ), 0 ).r;

	const float bias = probeFarDist * 0.02;				// tunable
	const float fade = max( probeFarDist * 0.10, 1e-4 );	// tunable
	return saturate( 1.0 - ( dP - scn - bias ) / fade );
}

#endif // PROBE_PARALLAX_INC_HLSL
