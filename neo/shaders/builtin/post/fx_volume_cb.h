// WP-SPRITE-FX (Stage 4) + WP-SFX4: HLSL constant buffer twin matching renderer/Passes/FxVolumePass_cb.h (448 bytes)

#ifndef FX_VOLUME_CB_H
#define FX_VOLUME_CB_H

struct FxVolumeConstants
{
	float4	screenRect;
	float4	camOrigin;
	float4	camRight;
	float4	camUp;
	float4	camFwd;
	float4	projParms;
	float4	viewportParms;
	float4	sceneTexParms;
	float4	sceneClampParms;

	float4	volOrigin;
	float4	volAxis0;
	float4	volAxis1;
	float4	volAxis2;
	float4	entityColor;

	float4	spriteGrid;
	float4	spriteAnim;
	float4	spriteSizeAndFlags;
	float4	volumeFeather;

	float4	bottomTypeFeedSize;
	float4	bottomScrollDistort;
	float4	bottomTonal;
	float4	bottomCurve;

	float4	topTypeFeedSize;
	float4	topScrollDistort;
	float4	topTonal;
	float4	topCurve;

	float4	avboitParms;
	float4	glowParms;
};

#endif
