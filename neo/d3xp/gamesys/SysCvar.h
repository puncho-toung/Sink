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

#ifndef __SYS_CVAR_H__
#define __SYS_CVAR_H__

extern idCVar	developer;

extern idCVar	g_cinematic;
extern idCVar	g_cinematicMaxSkipTime;

extern idCVar	g_monsters;
extern idCVar	g_decals;
extern idCVar	g_knockback;
extern idCVar	g_skill;
extern idCVar	g_gravity;
extern idCVar	g_skipFX;
extern idCVar	g_bloodEffects;
extern idCVar	g_projectileLights;
extern idCVar	g_muzzleFlash;
extern idCVar	g_dynamicEmitterLights;
extern idCVar	g_flashlightOpticalPattern;
extern idCVar	g_projectileMinLightRadius;
extern idCVar	g_projectileLightScale;
extern idCVar	g_projectileMaxShadows;
extern idCVar	g_dynamicBounceVpls;
extern idCVar	g_bounceVplMax;
extern idCVar	g_bounceVplMaxShadows;
extern idCVar	g_bounceVplGain;
extern idCVar	g_restoreBfgEffects;

extern idCVar	g_disasm;
extern idCVar	g_debugBounds;
extern idCVar	g_debugAnim;
extern idCVar	g_debugMove;
extern idCVar	g_debugDamage;
extern idCVar	g_debugWeapon;
extern idCVar	g_debugScript;
extern idCVar	g_scriptCensus;	//puncho - map scripts on clients (P1-I2)
//puncho start - identity (P1-A2)
extern idCVar	g_slotGenFastForward;
extern idCVar	g_clientSpawnCensus;
//puncho end
extern idCVar	g_debugMover;
extern idCVar	g_debugTriggers;
extern idCVar	g_debugCinematic;
extern idCVar	g_stopTime;
extern idCVar	g_armorProtection;
extern idCVar	g_armorProtectionMP;
extern idCVar	g_damageScale;
extern idCVar	g_useDynamicProtection;
extern idCVar	g_healthTakeTime;
extern idCVar	g_healthTakeAmt;
extern idCVar	g_healthTakeLimit;

extern idCVar	g_showPVS;
extern idCVar	g_showTargets;
extern idCVar	g_showTriggers;
extern idCVar	g_showCollisionWorld;
extern idCVar	g_showCollisionModels;
extern idCVar	g_showCollisionTraces;
extern idCVar	g_maxShowDistance;
extern idCVar	g_showEntityInfo;
extern idCVar	g_showviewpos;
extern idCVar	g_showcamerainfo;
extern idCVar	g_showTestModelFrame;
extern idCVar	g_showActiveEntities;
extern idCVar	g_showEnemies;

extern idCVar	g_frametime;
extern idCVar	g_timeentities;

extern idCVar	ai_debugScript;
extern idCVar	ai_debugMove;
extern idCVar	ai_debugTrajectory;
extern idCVar	ai_testPredictPath;
extern idCVar	ai_showCombatNodes;
extern idCVar	ai_showPaths;
extern idCVar	ai_showObstacleAvoidance;
extern idCVar	ai_blockedFailSafe;
extern idCVar	ai_showHealth;
//puncho start - ai-harness
extern idCVar	ai_profile;
extern idCVar	g_aiStats;
extern idCVar	ai_profileLog;
//puncho end
//puncho start - P2b.0.3
extern idCVar	g_passProfile;
extern idCVar	g_passProfileEvery;
//puncho end
//puncho start - P2b.2.1a
extern idCVar	g_entityTable;
extern idCVar	g_entityTableVerify;
extern idCVar	g_entityPassWalks;	//puncho - P2b.2.2a
extern idCVar	g_entityPassDormancy;	//puncho - P2b.2.2b-i
extern idCVar	ai_thinkPhases;	//puncho - P2b.2.6
//puncho end
// MP-E1: AI LOD tiers, per-tic budget cap, urgent overrides, and mandatory force-run
extern idCVar	ai_lod;
extern idCVar	ai_lodBudgetMs;
extern idCVar	ai_lodForceRunMs;
extern idCVar	ai_lodFullMax;
extern idCVar	ai_lodTier1Dist;
extern idCVar	ai_lodTier1Period;
extern idCVar	ai_lodTier2Period;
extern idCVar	ai_lodDeterministic;
// WP-AD1: binary min-heap event queues and intrusive per-object cancel chain
extern idCVar	g_eventHeap;
extern idCVar	g_eventHeapVerify;
//puncho start - ai-combat
extern idCVar	ai_benchSeed;
//puncho end
//puncho start - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md, part A)
extern idCVar	ai_canHitRetryMs;
extern idCVar	ai_attackTierScale;
//puncho end
//puncho start - ai-combat (plans/ai-combat/07-REVIEW-c8.md M1)
extern idCVar	ai_canHitBoxTest;
//puncho end
//puncho start - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md, part C)
extern idCVar	ai_accuracyScale;
//puncho end
//puncho start - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md, WP-T1)
extern idCVar	ai_shooterTokens;
extern idCVar	ai_shooterTokensPlayer;
extern idCVar	ai_shooterTokensTeam;
extern idCVar	ai_shooterTokenHoldMs;
//puncho end
//puncho start - ai-avoidance
extern idCVar	ai_avoidPeriod;
extern idCVar	ai_avoidTiers;
extern idCVar	ai_avoidPeriodClose;
extern idCVar	ai_avoidPeriodSeen;
extern idCVar	ai_avoidPeriodUnseen;
extern idCVar	ai_avoidBlockedReplan;
extern idCVar	ai_avoidTierClose;
extern idCVar	ai_avoidTierSeen;
extern idCVar	ai_collisionGroup;
extern idCVar	ai_neighborGrid;
extern idCVar	ai_separation;
extern idCVar	ai_sepRadius;
extern idCVar	ai_sepCorrect;
extern idCVar	ai_sepBudget;
extern idCVar	ai_flowField;
extern idCVar	ai_avoidMaxActors;
extern idCVar	ai_avoidHorizon;
extern idCVar	ai_avoidInflate;
extern idCVar	ai_avoidWallCache;
//puncho end
// WP-AD5: settle-triggered two-tier dynamic obstacle overlay & static prop grid
extern idCVar	ai_dynObstacles;
extern idCVar	ai_dynObsSettleMs;
extern idCVar	ai_dynObsBudgetPerTic;
extern idCVar	ai_lightPropMass;
extern idCVar	ai_heavyPropMass;
extern idCVar	ai_lightPropWalkthrough;
extern idCVar	ai_avoidStaticProps;
extern idCVar	ai_blockedFailSafeNoEnemy;
// WP-AD6: General AI Navigation Toolkit (C3 exact-origin area memo & C1 tactical n-grams)
extern idCVar	ai_cacheCurrentArea;
extern idCVar	ai_cacheCurrentAreaVerify;
extern idCVar	ai_tacticalNgram;
extern idCVar	ai_tacticalNgramHalfLifeSec;
extern idCVar	ai_tacticalNgramVerify;
// WP-AD8: SP static-prop row override
extern idCVar	g_staticPropRows;

extern idCVar	g_dvTime;
extern idCVar	g_dvAmplitude;
extern idCVar	g_dvFrequency;

extern idCVar	g_kickTime;
extern idCVar	g_kickAmplitude;
extern idCVar	g_blobTime;
extern idCVar	g_blobSize;

extern idCVar	g_testHealthVision;
extern idCVar	g_editEntityMode;
extern idCVar	g_dragEntity;
extern idCVar	g_dragDamping;
extern idCVar	g_dragShowSelection;
extern idCVar	g_dropItemRotation;

extern idCVar	g_vehicleVelocity;
extern idCVar	g_vehicleForce;
extern idCVar	g_vehicleSuspensionUp;
extern idCVar	g_vehicleSuspensionDown;
extern idCVar	g_vehicleSuspensionKCompress;
extern idCVar	g_vehicleSuspensionDamping;
extern idCVar	g_vehicleTireFriction;
extern idCVar	g_vehicleDebug;
extern idCVar	g_debugShockwave;
extern idCVar	g_enablePortalSky;

extern idCVar	ik_enable;
extern idCVar	ik_debug;

extern idCVar	af_useLinearTime;
extern idCVar	af_useImpulseFriction;
extern idCVar	af_useJointImpulseFriction;
extern idCVar	af_useSymmetry;
extern idCVar	af_skipSelfCollision;
extern idCVar	af_skipLimits;
extern idCVar	af_skipFriction;
extern idCVar	af_forceFriction;
extern idCVar	af_maxLinearVelocity;
extern idCVar	af_maxAngularVelocity;
extern idCVar	af_timeScale;
extern idCVar	af_jointFrictionScale;
extern idCVar	af_contactFrictionScale;
extern idCVar	af_highlightBody;
extern idCVar	af_highlightConstraint;
extern idCVar	af_showTimings;
extern idCVar	af_showConstraints;
extern idCVar	af_showConstraintNames;
extern idCVar	af_showConstrainedBodies;
extern idCVar	af_showPrimaryOnly;
extern idCVar	af_showTrees;
extern idCVar	af_showLimits;
extern idCVar	af_showBodies;
extern idCVar	af_showBodyNames;
extern idCVar	af_showMass;
extern idCVar	af_showTotalMass;
extern idCVar	af_showInertia;
extern idCVar	af_showVelocity;
extern idCVar	af_showActive;
extern idCVar	af_testSolid;

extern idCVar	rb_showTimings;
extern idCVar	rb_showBodies;
extern idCVar	rb_showMass;
extern idCVar	rb_showInertia;
extern idCVar	rb_showVelocity;
extern idCVar	rb_showActive;

extern idCVar	pm_jumpheight;
extern idCVar	pm_stepsize;
extern idCVar	pm_crouchspeed;
extern idCVar	pm_walkspeed;
extern idCVar	pm_runspeed;
extern idCVar	pm_noclipspeed;
extern idCVar	pm_spectatespeed;
extern idCVar	pm_spectatebbox;
extern idCVar	pm_usecylinder;
extern idCVar	pm_minviewpitch;
extern idCVar	pm_maxviewpitch;
extern idCVar	pm_stamina;
extern idCVar	pm_staminathreshold;
extern idCVar	pm_staminarate;
extern idCVar	pm_crouchheight;
extern idCVar	pm_crouchviewheight;
extern idCVar	pm_normalheight;
extern idCVar	pm_normalviewheight;
extern idCVar	pm_deadheight;
extern idCVar	pm_deadviewheight;
extern idCVar	pm_crouchrate;
extern idCVar	pm_bboxwidth;
extern idCVar	pm_crouchbob;
extern idCVar	pm_walkbob;
extern idCVar	pm_runbob;
extern idCVar	pm_runpitch;
extern idCVar	pm_runroll;
extern idCVar	pm_bobup;
extern idCVar	pm_bobpitch;
extern idCVar	pm_bobroll;
extern idCVar	pm_thirdPersonRange;
extern idCVar	pm_thirdPersonHeight;
extern idCVar	pm_thirdPersonAngle;
extern idCVar	pm_thirdPersonClip;
extern idCVar	pm_thirdPerson;
extern idCVar	pm_thirdPersonDeath;
extern idCVar	pm_modelView;
extern idCVar	pm_airMsec;

extern idCVar	g_showPlayerShadow;
extern idCVar	g_showHud;
extern idCVar	g_showProjectilePct;
extern idCVar	g_showBrass;
extern idCVar	g_gun_x;
extern idCVar	g_gun_y;
extern idCVar	g_gun_z;
extern idCVar	g_gunScale;
extern idCVar	g_viewNodalX;
extern idCVar	g_viewNodalZ;
extern idCVar	g_fov;
extern idCVar	g_testDeath;
extern idCVar	g_skipViewEffects;
extern idCVar   g_mpWeaponAngleScale;

extern idCVar	g_testParticle;
extern idCVar	g_testParticleName;

extern idCVar	g_testPostProcess;
extern idCVar	g_testViewExposure;		// WP-J1

extern idCVar	g_testModelRotate;
extern idCVar	g_testModelAnimate;
extern idCVar	g_testModelBlend;
extern idCVar	g_flushSave;

extern idCVar	g_enableSlowmo;
extern idCVar	g_slowmoStepRate;
extern idCVar	g_testFullscreenFX;
extern idCVar	g_testHelltimeFX;
extern idCVar	g_testMultiplayerFX;
extern idCVar	g_moveableDamageScale;
extern idCVar	g_testBloomIntensity;
extern idCVar	g_testBloomNumPasses;

extern idCVar	g_grabberHoldSeconds;
extern idCVar	g_grabberEnableShake;
extern idCVar	g_grabberRandomMotion;
extern idCVar	g_grabberHardStop;
extern idCVar	g_grabberDamping;

extern idCVar	g_xp_bind_run_once;

extern idCVar	aas_test;
extern idCVar	aas_showAreas;
extern idCVar	aas_showPath;
extern idCVar	aas_showFlyPath;
extern idCVar	aas_showWallEdges;
extern idCVar	aas_showHideArea;
extern idCVar	aas_pullPlayer;
extern idCVar	aas_randomPullPlayer;
extern idCVar	aas_goalArea;
extern idCVar	aas_showPushIntoArea;

extern idCVar	net_clientPredictGUI;

extern idCVar	si_timeLimit;
extern idCVar	si_fragLimit;
extern idCVar	si_spectators;

extern idCVar si_flagDropTimeLimit;
extern idCVar si_midnight;

extern idCVar g_flagAttachJoint;
extern idCVar g_flagAttachOffsetX;
extern idCVar g_flagAttachOffsetY;
extern idCVar g_flagAttachOffsetZ;
extern idCVar g_flagAttachAngleX;
extern idCVar g_flagAttachAngleY;
extern idCVar g_flagAttachAngleZ;

extern idCVar g_CTFArrows;

extern idCVar	net_clientSelfSmoothing;

// RB: new game mode vars
extern idCVar ng_classicFlashlight;
// RB end

extern idCVar g_dormantDistance;
extern idCVar g_dormantRadiusScale;
extern idCVar g_dormantWakeBudget;
extern idCVar g_dormantWakeUrgent;
extern idCVar g_dormantWakeMaxDelay;
extern idCVar g_dormantStats;
extern idCVar g_showDormancy;
extern idCVar g_dormantCatchUp;
extern idCVar g_dormantCatchUpMinMs;
//puncho start - P2b.2.2b-ii
extern idCVar g_dormantDistanceFirst;
extern idCVar g_dormantWorldRadius;
//puncho end
//puncho start - R6.1
extern idCVar net_mapOrdinals;
extern idCVar net_mapOrdinalHeadroom;
extern idCVar net_interest;
extern idCVar net_interestRadius;
extern idCVar net_interestHysteresis;
extern idCVar net_interestNearRadius;
extern idCVar net_interestPVS;
extern idCVar net_interestLinger;
extern idCVar net_interestCreateBudget;
extern idCVar net_eventHoldMs;
extern idCVar net_interestStatics;
//puncho end

#endif /* !__SYS_CVAR_H__ */
