#include "LoadObjFbx.h"

#include "ufbx.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace gltfconv
{

namespace
{

int ResolveObjIdx( int idx, int count )
{
	if( idx > 0 ) return idx - 1;
	if( idx < 0 ) return count + idx;
	return -1;
}

Vec3 MatMulPoint( const ufbx_matrix& m, const ufbx_vec3& v )
{
	return {
		static_cast<float>( m.m00 * v.x + m.m01 * v.y + m.m02 * v.z + m.m03 ),
		static_cast<float>( m.m10 * v.x + m.m11 * v.y + m.m12 * v.z + m.m13 ),
		static_cast<float>( m.m20 * v.x + m.m21 * v.y + m.m22 * v.z + m.m23 )
	};
}

Vec3 MatMulNormalCofactor( const ufbx_matrix& m, const ufbx_vec3& v )
{
	const double c00 = m.m11 * m.m22 - m.m12 * m.m21;
	const double c01 = m.m12 * m.m20 - m.m10 * m.m22;
	const double c02 = m.m10 * m.m21 - m.m11 * m.m20;
	const double c10 = m.m02 * m.m21 - m.m01 * m.m22;
	const double c11 = m.m00 * m.m22 - m.m02 * m.m20;
	const double c12 = m.m01 * m.m20 - m.m00 * m.m21;
	const double c20 = m.m01 * m.m12 - m.m02 * m.m11;
	const double c21 = m.m02 * m.m10 - m.m00 * m.m12;
	const double c22 = m.m00 * m.m11 - m.m01 * m.m10;
	const double det = m.m00 * c00 + m.m01 * c01 + m.m02 * c02;
	const double s = ( det < 0.0 ) ? -1.0 : 1.0;
	return Normalize3( {
		static_cast<float>( s * ( c00 * v.x + c01 * v.y + c02 * v.z ) ),
		static_cast<float>( s * ( c10 * v.x + c11 * v.y + c12 * v.z ) ),
		static_cast<float>( s * ( c20 * v.x + c21 * v.y + c22 * v.z ) )
	} );
}

JointMat UfbxMatrixToJointMat( const ufbx_matrix& m )
{
	JointMat jm;
	jm.m[0]  = static_cast<float>( m.m00 ); jm.m[1]  = static_cast<float>( m.m01 ); jm.m[2]  = static_cast<float>( m.m02 ); jm.m[3]  = static_cast<float>( m.m03 );
	jm.m[4]  = static_cast<float>( m.m10 ); jm.m[5]  = static_cast<float>( m.m11 ); jm.m[6]  = static_cast<float>( m.m12 ); jm.m[7]  = static_cast<float>( m.m13 );
	jm.m[8]  = static_cast<float>( m.m20 ); jm.m[9]  = static_cast<float>( m.m21 ); jm.m[10] = static_cast<float>( m.m22 ); jm.m[11] = static_cast<float>( m.m23 );
	return jm;
}

} // namespace

bool LoadObjModel( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr )
{
	outModel = ModelData{};
	outModel.sourcePath = sourcePath;

	std::vector<Vec3> positions;
	std::vector<Vec2> uvs;
	std::vector<Vec3> normals;

	std::unordered_map<std::string, size_t> groupMap;
	std::string currentMaterial = "_default";

	auto getSurface = [&]( const std::string& mat ) -> Surface&
	{
		std::string key = mat.empty() ? "_default" : mat;
		auto it = groupMap.find( key );
		if( it != groupMap.end() )
		{
			return outModel.surfaces[it->second];
		}
		size_t idx = outModel.surfaces.size();
		groupMap[key] = idx;
		Surface s;
		s.material = key;
		outModel.surfaces.push_back( std::move( s ) );
		return outModel.surfaces[idx];
	};

	const char* cur = reinterpret_cast<const char*>( bytes.data() );
	const char* end = cur + bytes.size();

	while( cur < end )
	{
		const char* nl = static_cast<const char*>( std::memchr( cur, '\n', static_cast<size_t>( end - cur ) ) );
		const char* lineEnd = nl ? nl : end;
		std::string line( cur, static_cast<size_t>( lineEnd - cur ) );
		cur = nl ? ( nl + 1 ) : end;

		while( !line.empty() && ( line.back() == '\r' || line.back() == ' ' || line.back() == '\t' ) ) line.pop_back();
		size_t lead = 0;
		while( lead < line.size() && ( line[lead] == ' ' || line[lead] == '\t' ) ) ++lead;
		if( lead >= line.size() || line[lead] == '#' ) continue;

		size_t kwEnd = lead;
		while( kwEnd < line.size() && line[kwEnd] != ' ' && line[kwEnd] != '\t' ) ++kwEnd;
		std::string kw = line.substr( lead, kwEnd - lead );
		const char* rest = line.c_str() + kwEnd;
		while( *rest == ' ' || *rest == '\t' ) ++rest;

		if( kw == "v" )
		{
			Vec3 v;
			char* nx = nullptr;
			v.x = std::strtof( rest, &nx );
			if( nx != rest ) { v.y = std::strtof( nx, &nx ); v.z = std::strtof( nx, &nx ); }
			positions.push_back( v );
		}
		else if( kw == "vt" )
		{
			Vec2 st = { 0.0f, 1.0f };
			char* nx = nullptr;
			st.x = std::strtof( rest, &nx );
			if( nx != rest ) st.y = 1.0f - std::strtof( nx, &nx );
			uvs.push_back( st );
		}
		else if( kw == "vn" )
		{
			Vec3 n = { 0.0f, 0.0f, 1.0f };
			char* nx = nullptr;
			n.x = std::strtof( rest, &nx );
			if( nx != rest ) { n.y = std::strtof( nx, &nx ); n.z = std::strtof( nx, &nx ); }
			normals.push_back( n );
		}
		else if( kw == "usemtl" )
		{
			std::string mat = rest;
			while( !mat.empty() && ( mat.back() == ' ' || mat.back() == '\t' ) ) mat.pop_back();
			currentMaterial = mat.empty() ? "_default" : mat;
		}
		else if( kw == "f" )
		{
			struct Corner { int v = -1, vt = -1, vn = -1; };
			std::vector<Corner> poly;
			const char* s = rest;
			while( *s != '\0' )
			{
				while( *s == ' ' || *s == '\t' ) ++s;
				if( *s == '\0' ) break;
				char* after = nullptr;
				int rv = static_cast<int>( std::strtol( s, &after, 10 ) );
				if( after == s )
				{
					while( *s != '\0' && *s != ' ' && *s != '\t' ) ++s;
					continue;
				}
				int rvt = 0, rvn = 0;
				s = after;
				if( *s == '/' )
				{
					++s;
					if( *s != '/' && *s != ' ' && *s != '\t' && *s != '\0' )
					{
						rvt = static_cast<int>( std::strtol( s, &after, 10 ) );
						s = after;
					}
					if( *s == '/' )
					{
						++s;
						if( *s != ' ' && *s != '\t' && *s != '\0' )
						{
							rvn = static_cast<int>( std::strtol( s, &after, 10 ) );
							s = after;
						}
					}
				}
				Corner c;
				c.v = ResolveObjIdx( rv, static_cast<int>( positions.size() ) );
				c.vt = ResolveObjIdx( rvt, static_cast<int>( uvs.size() ) );
				c.vn = ResolveObjIdx( rvn, static_cast<int>( normals.size() ) );
				if( c.v >= 0 && static_cast<size_t>( c.v ) < positions.size() )
				{
					poly.push_back( c );
				}
			}
			if( poly.size() < 3 ) continue;

			Surface& surf = getSurface( currentMaterial );
			for( size_t t = 1; t + 1 < poly.size(); ++t )
			{
				// Match ConvertOBJToModelSurfaces reversed corner order (k=2,1,0) -> (poly[0], poly[t+1], poly[t]) CW Doom winding!
				const Corner tri[3] = { poly[0], poly[t + 1], poly[t] };
				const Vec3& p0 = positions[static_cast<size_t>( tri[0].v )];
				const Vec3& p1 = positions[static_cast<size_t>( tri[1].v )];
				const Vec3& p2 = positions[static_cast<size_t>( tri[2].v )];
				Vec3 faceN = Normalize3( Cross3( p2 - p0, p1 - p0 ) );

				for( int k = 0; k < 3; ++k )
				{
					Vertex dv;
					dv.xyz = positions[static_cast<size_t>( tri[k].v )];
					if( tri[k].vt >= 0 && static_cast<size_t>( tri[k].vt ) < uvs.size() )
					{
						dv.uv = uvs[static_cast<size_t>( tri[k].vt )];
					}
					if( tri[k].vn >= 0 && static_cast<size_t>( tri[k].vn ) < normals.size() )
					{
						dv.normal = Normalize3( normals[static_cast<size_t>( tri[k].vn )], faceN );
						dv.hasNormal = true;
					}
					surf.indices.push_back( static_cast<uint32_t>( surf.verts.size() ) );
					surf.verts.push_back( dv );
				}
			}
		}
	}

	// Remove any empty surfaces
	outModel.surfaces.erase(
		std::remove_if( outModel.surfaces.begin(), outModel.surfaces.end(),
			[]( const Surface& s ) { return s.verts.empty() || s.indices.empty(); } ),
		outModel.surfaces.end() );

	if( outModel.surfaces.empty() )
	{
		outErr = "OBJ contains zero triangles: " + sourcePath;
		return false;
	}
	outModel.RecomputeBounds();
	return true;
}

bool LoadFbxModel( const std::vector<uint8_t>& bytes, const std::string& sourcePath, int targetFps, float scaleOverride, ModelData& outModel, std::string& outErr )
{
	outModel = ModelData{};
	outModel.sourcePath = sourcePath;

	ufbx_load_opts opts = {};
	opts.target_axes = ufbx_axes_right_handed_z_up;
	opts.target_unit_meters = 1.0;
	opts.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
	opts.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_MODIFY_GEOMETRY;
	opts.generate_missing_normals = true;
	opts.normalize_normals = true;
	opts.normalize_tangents = true;

	ufbx_error err = {};
	ufbx_scene* scene = ufbx_load_memory( bytes.data(), bytes.size(), &opts, &err );
	if( !scene )
	{
		outErr = std::string( "ufbx_load_memory failed: " ) + err.description.data;
		return false;
	}

	const float unitScale = ( scaleOverride > 0.0f ) ? scaleOverride : 1.0f;

	// Build unified skeleton from all skin clusters across the scene
	std::unordered_map<const ufbx_node*, int> boneToJointIdx;
	std::vector<const ufbx_node*> jointNodes;

	auto addBoneChain = [&]( const ufbx_node* node, auto& self ) -> void
	{
		if( !node || node->is_root ) return;
		if( boneToJointIdx.find( node ) != boneToJointIdx.end() ) return;
		if( node->parent && !node->parent->is_root )
		{
			self( node->parent, self );
		}
		int idx = static_cast<int>( jointNodes.size() );
		boneToJointIdx[node] = idx;
		jointNodes.push_back( node );
	};

	for( size_t i = 0; i < scene->meshes.count; ++i )
	{
		const ufbx_mesh* mesh = scene->meshes.data[i];
		for( size_t s = 0; s < mesh->skin_deformers.count; ++s )
		{
			const ufbx_skin_deformer* skin = mesh->skin_deformers.data[s];
			for( size_t c = 0; c < skin->clusters.count; ++c )
			{
				const ufbx_skin_cluster* cl = skin->clusters.data[c];
				if( cl->bone_node )
				{
					addBoneChain( cl->bone_node, addBoneChain );
				}
			}
		}
	}

	outModel.joints.resize( jointNodes.size() );
	for( size_t j = 0; j < jointNodes.size(); ++j )
	{
		const ufbx_node* nd = jointNodes[j];
		Joint& dst = outModel.joints[j];
		dst.name = ( nd->name.length > 0 ) ? std::string( nd->name.data, nd->name.length ) : ( "joint_" + std::to_string( j ) );
		auto pit = nd->parent ? boneToJointIdx.find( nd->parent ) : boneToJointIdx.end();
		dst.parent = ( pit != boneToJointIdx.end() ) ? pit->second : -1;

		JointMat wm = OrthonormalizeJointMat( UfbxMatrixToJointMat( nd->node_to_world ) );
		wm.m[3] *= unitScale;
		wm.m[7] *= unitScale;
		wm.m[11] *= unitScale;
		dst.bindWorld = wm;
		dst.invertedBind = JointMatInvRigid( wm );

		JointMat local = ( dst.parent >= 0 )
			? JointMatMul( outModel.joints[static_cast<size_t>( dst.parent )].invertedBind, dst.bindWorld )
			: dst.bindWorld;
		JointPose lp = JointMatToDoomPose( local );
		dst.bindLocalQ = lp.q;
		dst.bindLocalT = lp.t;
	}

	// Extract mesh instances per material
	std::unordered_map<std::string, size_t> matSurfaceMap;
	for( size_t mi = 0; mi < scene->meshes.count; ++mi )
	{
		const ufbx_mesh* mesh = scene->meshes.data[mi];
		if( mesh->instances.count == 0 || mesh->num_triangles == 0 ) continue;

		const ufbx_skin_deformer* skin = ( mesh->skin_deformers.count > 0 ) ? mesh->skin_deformers.data[0] : nullptr;
		std::vector<int> clusterJointIdx;
		if( skin )
		{
			clusterJointIdx.assign( skin->clusters.count, 0 );
			for( size_t c = 0; c < skin->clusters.count; ++c )
			{
				auto it = boneToJointIdx.find( skin->clusters.data[c]->bone_node );
				if( it != boneToJointIdx.end() ) clusterJointIdx[c] = it->second;
			}
		}

		for( size_t inst = 0; inst < mesh->instances.count; ++inst )
		{
			const ufbx_node* node = mesh->instances.data[inst];
			const ufbx_matrix geomWorld = node->geometry_to_world;
			const bool hasNegativeScale = ( ufbx_matrix_determinant( &geomWorld ) < 0.0 );

			uint16_t rigidJoint = 0;
			if( !boneToJointIdx.empty() )
			{
				for( const ufbx_node* anc = node; anc != nullptr && !anc->is_root; anc = anc->parent )
				{
					auto bit = boneToJointIdx.find( anc );
					if( bit != boneToJointIdx.end() )
					{
						rigidJoint = static_cast<uint16_t>( bit->second );
						break;
					}
				}
			}

			std::vector<uint32_t> triIndices( mesh->max_face_triangles * 3 );

			for( size_t mp = 0; mp < mesh->material_parts.count; ++mp )
			{
				const ufbx_mesh_part& part = mesh->material_parts.data[mp];
				if( part.num_triangles == 0 ) continue;

				std::string matName = "_default";
				const ufbx_material* mat = ( mp < node->materials.count ) ? node->materials.data[mp]
					: ( mp < mesh->materials.count ? mesh->materials.data[mp] : nullptr );
				if( mat && mat->name.length > 0 )
				{
					matName.assign( mat->name.data, mat->name.length );
				}

				size_t surfIdx = 0;
				auto sit = matSurfaceMap.find( matName );
				if( sit != matSurfaceMap.end() )
				{
					surfIdx = sit->second;
				}
				else
				{
					surfIdx = outModel.surfaces.size();
					matSurfaceMap[matName] = surfIdx;
					Surface s;
					s.material = matName;
					outModel.surfaces.push_back( std::move( s ) );
				}
				Surface& surf = outModel.surfaces[surfIdx];

				for( size_t fi = 0; fi < part.num_faces; ++fi )
				{
					const ufbx_face face = mesh->faces.data[part.face_indices.data[fi]];
					const uint32_t numTri = ufbx_triangulate_face( triIndices.data(), triIndices.size(), mesh, face );
					for( uint32_t t = 0; t < numTri; ++t )
					{
						// Flip ufbx CCW -> Doom CW (unless geomWorld mirrors parity)
						const uint32_t corners[3] = {
							triIndices[t * 3 + 0],
							triIndices[t * 3 + ( hasNegativeScale ? 1u : 2u )],
							triIndices[t * 3 + ( hasNegativeScale ? 2u : 1u )]
						};
						for( int k = 0; k < 3; ++k )
						{
							const uint32_t idx = corners[k];
							Vertex dv;
							const ufbx_vec3 p = ufbx_get_vertex_vec3( &mesh->vertex_position, idx );
							const bool hasN = mesh->vertex_normal.exists;
							const ufbx_vec3 n = hasN ? ufbx_get_vertex_vec3( &mesh->vertex_normal, idx ) : ufbx_vec3{ 0.0, 0.0, 1.0 };

							bool skinnedPosComputed = false;
							if( skin )
							{
								const uint32_t vtx = mesh->vertex_indices.data[idx];
								if( vtx < skin->vertices.count )
								{
									const ufbx_skin_vertex& sv = skin->vertices.data[vtx];
									struct WeightCluster
									{
										int jointIdx = 0;
										size_t clusterIdx = 0;
										float weight = 0.0f;
									};
									std::vector<WeightCluster> wlist;
									for( uint32_t w = 0; w < sv.num_weights; ++w )
									{
										const ufbx_skin_weight sw = skin->weights.data[sv.weight_begin + w];
										if( sw.cluster_index < clusterJointIdx.size() && sw.weight > 0.0 )
										{
											const int jIdx = clusterJointIdx[sw.cluster_index];
											const float fw = static_cast<float>( sw.weight );
											bool merged = false;
											for( auto& wc : wlist )
											{
												if( wc.jointIdx == jIdx )
												{
													wc.weight += fw;
													merged = true;
													break;
												}
											}
											if( !merged )
											{
												wlist.push_back( { jIdx, sw.cluster_index, fw } );
											}
										}
									}
									std::stable_sort( wlist.begin(), wlist.end(), []( const WeightCluster& a, const WeightCluster& b ) {
										return a.weight > b.weight;
									} );
									int used = std::min<int>( static_cast<int>( wlist.size() ), 4 );
									float sum = 0.0f;
									for( int w = 0; w < used; ++w ) sum += wlist[static_cast<size_t>( w )].weight;
									if( sum > 0.0f )
									{
										float inv = 1.0f / sum;
										Vec3 accumPos = { 0.0f, 0.0f, 0.0f };
										Vec3 accumNrm = { 0.0f, 0.0f, 0.0f };
										for( int w = 0; w < used; ++w )
										{
											const float nw = wlist[static_cast<size_t>( w )].weight * inv;
											dv.joints[w] = static_cast<uint16_t>( wlist[static_cast<size_t>( w )].jointIdx );
											dv.weights[w] = nw;
											const ufbx_skin_cluster* cl = skin->clusters.data[wlist[static_cast<size_t>( w )].clusterIdx];
											accumPos = accumPos + MatMulPoint( cl->geometry_to_world, p ) * ( nw * unitScale );
											if( hasN )
											{
												accumNrm = accumNrm + MatMulNormalCofactor( cl->geometry_to_world, n ) * nw;
											}
										}
										dv.xyz = accumPos;
										if( hasN )
										{
											dv.normal = Normalize3( accumNrm );
											dv.hasNormal = true;
										}
										skinnedPosComputed = true;
									}
									else
									{
										dv.joints[0] = 0;
										dv.weights[0] = 1.0f;
									}
								}
							}

							if( !skinnedPosComputed )
							{
								dv.joints[0] = rigidJoint;
								dv.weights[0] = 1.0f;
								dv.xyz = MatMulPoint( geomWorld, p ) * unitScale;
								if( hasN )
								{
									dv.normal = MatMulNormalCofactor( geomWorld, n );
									dv.hasNormal = true;
								}
							}
							if( mesh->vertex_uv.exists )
							{
								const ufbx_vec2 uv = ufbx_get_vertex_vec2( &mesh->vertex_uv, idx );
								dv.uv = { static_cast<float>( uv.x ), 1.0f - static_cast<float>( uv.y ) };
							}
							if( mesh->vertex_color.exists )
							{
								const ufbx_vec4 col = ufbx_get_vertex_vec4( &mesh->vertex_color, idx );
								dv.color[0] = static_cast<uint8_t>( std::max( 0.0, std::min( 255.0, col.x * 255.0 ) ) );
								dv.color[1] = static_cast<uint8_t>( std::max( 0.0, std::min( 255.0, col.y * 255.0 ) ) );
								dv.color[2] = static_cast<uint8_t>( std::max( 0.0, std::min( 255.0, col.z * 255.0 ) ) );
								dv.color[3] = static_cast<uint8_t>( std::max( 0.0, std::min( 255.0, col.w * 255.0 ) ) );
								dv.hasColor = true;
							}

							surf.indices.push_back( static_cast<uint32_t>( surf.verts.size() ) );
							surf.verts.push_back( dv );
						}
					}
				}
			}
		}
	}

	// Extract and bake all animation stacks when skeleton is present
	if( !outModel.joints.empty() )
	{
		const int fps = ( targetFps > 0 ) ? targetFps : ( scene->settings.frames_per_second > 0.0 ? static_cast<int>( std::round( scene->settings.frames_per_second ) ) : 24 );
		for( size_t s = 0; s < scene->anim_stacks.count; ++s )
		{
			const ufbx_anim_stack* stack = scene->anim_stacks.data[s];
			ufbx_bake_opts bakeOpts = {};
			bakeOpts.resample_rate = static_cast<double>( fps );
			ufbx_baked_anim* bake = ufbx_bake_anim( scene, stack->anim, &bakeOpts, nullptr );
			if( !bake ) continue;

			const double dur = std::max( 0.0, stack->time_end - stack->time_begin );
			const int numFrames = std::max( 1, static_cast<int>( std::round( dur * fps ) ) + 1 );

			AnimClip clip;
			clip.name = ( stack->name.length > 0 ) ? std::string( stack->name.data, stack->name.length ) : ( "clip_" + std::to_string( s ) );
			clip.sourcePath = sourcePath;
			clip.frameRate = fps;
			clip.numFrames = numFrames;
			clip.jointNames.resize( outModel.joints.size() );
			clip.jointParents.resize( outModel.joints.size() );
			for( size_t j = 0; j < outModel.joints.size(); ++j )
			{
				clip.jointNames[j] = outModel.joints[j].name;
				clip.jointParents[j] = outModel.joints[j].parent;
			}
			clip.framePoses.resize( static_cast<size_t>( numFrames ) * outModel.joints.size() );

			std::vector<ufbx_baked_node*> bakedJointNodes( jointNodes.size(), nullptr );
			for( size_t j = 0; j < jointNodes.size(); ++j )
			{
				bakedJointNodes[j] = ufbx_find_baked_node( bake, const_cast<ufbx_node*>( jointNodes[j] ) );
			}

			for( int f = 0; f < numFrames; ++f )
			{
				const double tSec = stack->time_begin + ( numFrames > 1 ? ( static_cast<double>( f ) / static_cast<double>( fps ) ) : 0.0 );
				std::vector<ufbx_matrix> rawWorld( jointNodes.size() );
				std::vector<JointMat> frameWorld( jointNodes.size() );
				for( size_t j = 0; j < jointNodes.size(); ++j )
				{
					const ufbx_node* nd = jointNodes[j];
					ufbx_transform xform = nd->local_transform;
					if( bakedJointNodes[j] )
					{
						ufbx_baked_node* bn = bakedJointNodes[j];
						if( bn->translation_keys.count > 0 ) xform.translation = ufbx_evaluate_baked_vec3( bn->translation_keys, tSec );
						if( bn->rotation_keys.count > 0 ) xform.rotation = ufbx_evaluate_baked_quat( bn->rotation_keys, tSec );
						if( bn->scale_keys.count > 0 ) xform.scale = ufbx_evaluate_baked_vec3( bn->scale_keys, tSec );
					}
					const ufbx_matrix lm = ufbx_transform_to_matrix( &xform );
					const int pIdx = outModel.joints[j].parent;
					if( pIdx < 0 )
					{
						if( nd->parent && !nd->parent->is_root )
						{
							rawWorld[j] = ufbx_matrix_mul( &nd->parent->node_to_world, &lm );
						}
						else
						{
							rawWorld[j] = lm;
						}
					}
					else
					{
						rawWorld[j] = ufbx_matrix_mul( &rawWorld[static_cast<size_t>( pIdx )], &lm );
					}

					JointMat wm = OrthonormalizeJointMat( UfbxMatrixToJointMat( rawWorld[j] ) );
					wm.m[3] *= unitScale;
					wm.m[7] *= unitScale;
					wm.m[11] *= unitScale;
					frameWorld[j] = wm;

					JointMat finalLocal = ( pIdx < 0 )
						? frameWorld[j]
						: JointMatMul( JointMatInvRigid( frameWorld[static_cast<size_t>( pIdx )] ), frameWorld[j] );
					clip.framePoses[static_cast<size_t>( f ) * outModel.joints.size() + j] = JointMatToDoomPose( finalLocal );
				}
			}

			if( numFrames > 0 && !outModel.joints.empty() )
			{
				Vec3 t0 = clip.framePoses[0].t;
				Vec3 t1 = clip.framePoses[static_cast<size_t>( numFrames - 1 ) * outModel.joints.size()].t;
				clip.totalDelta = t1 - t0;
			}
			outModel.clips.push_back( std::move( clip ) );
			ufbx_free_baked_anim( bake );
		}
	}

	ufbx_free_scene( scene );
	if( outModel.surfaces.empty() )
	{
		outErr = "FBX contains zero surfaces: " + sourcePath;
		return false;
	}
	outModel.RecomputeBounds();
	return true;
}

} // namespace gltfconv
