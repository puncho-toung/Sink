// AASMirror.h -- 2C-6 SC6.2: the shared plain-data mirror of the AAS graph (transcribed from 00-PLAN.md section 2).
// Index 0 is the dummy area in every array, as in the file. Includes <cstdint> and <cstddef> only (SC6.1).
// Area "center" for every 2C-6 use = bounds centre (not aasArea_t::center), so offline and in-engine selection agree.
#ifndef AAS_MIRROR_H
#define AAS_MIRROR_H

#include <cstdint>
#include <cstddef>

namespace aasc {

// SC6.1: every pure module returns this and writes caller buffers.
enum Status : uint32_t { OK = 0, CAPACITY, BADINPUT };

enum : uint32_t { F_FLOOR = 1u << 0, F_LIQUID = 1u << 4, F_REACH_WALK = 1u << 6, F_REACH_FLY = 1u << 7 };   // AASFile.h:68-75
enum : uint32_t { C_PORTAL = 1u << 2 };                                                                     // AASFile.h:80
struct ReachArea { float mins[3], maxs[3];      // aasArea_t::bounds (AreaBounds, aas/AASFile_sample.cpp:197)
                   float floorMinZ, floorMaxZ;   // z range of the vertices of its FACE_FLOOR faces; = mins[2], maxs[2] if none
                   uint32_t flags; };
struct NavArea   { uint32_t flags, contents, firstFace, numFaces, firstReach, numReach; float mins[3], maxs[3]; };
struct NavGraph  { const NavArea* areas; uint32_t numAreas;
                   const int32_t* faceOther; uint32_t numFaceRefs;      // per area, the area across each face in faceIndex order, 0 = none
                   const uint32_t* reachTo; const uint16_t* reachType; uint32_t numReach; };   // per area, compiler list order
struct AirPortal { uint32_t neighbour; float mins[3], maxs[3]; };       // neighbour leaf id (0 = solid, ignored), winding bounds
struct AirLeaf   { float mins[3], maxs[3]; const AirPortal* portals; uint32_t numPortals; };

} // namespace aasc

#endif
