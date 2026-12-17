"""mkfixes.py: writes cm's fix candidates as fix-N.diff against D:\\NecroGame\\claudespace\\rbdoom-u7-ref, each alone.
Every change is an exact text replacement on the reference file (asserted to match once); the changed copies go to
phase7\\cm\\fixsrc\\fix-N\\neo\\..., the diffs (diff -u, paths a/neo/... b/neo/...) to phase7\\cm\\fix-N.diff."""
import os, subprocess, sys

REF = r"D:\NecroGame\claudespace\rbdoom-u7-ref"
HERE = os.path.dirname(os.path.abspath(__file__))


def fix(n, title, changes):
    """changes: {relative path under neo: [(old, new), ...]}"""
    out_root = os.path.join(HERE, "fixsrc", "fix-%d" % n)
    parts = []
    for rel, reps in changes.items():
        src = os.path.join(REF, "neo", rel)
        s = open(src, encoding="utf-8", newline="").read()
        nl = "\r\n" if "\r\n" in s else "\n"
        for old, new in reps:
            # the reference files mix line ends: take the pattern with the ends it has there
            for end in (nl, "\n", "\r\n"):
                o, w = old.replace("\n", end), new.replace("\n", end)
                if s.count(o) == 1:
                    break
            if s.count(o) != 1:
                sys.exit("fix-%d %s: %d matches for %r" % (n, rel, s.count(o), o[:80]))
            s = s.replace(o, w)
        dst = os.path.join(out_root, "neo", rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        open(dst, "w", encoding="utf-8", newline="").write(s)
        r = subprocess.run(["diff", "-u", "--label", "a/neo/" + rel.replace("\\", "/"), "--label", "b/neo/" + rel.replace("\\", "/"), src, dst], capture_output=True)
        parts.append(r.stdout)
    diff = ("# fix-%d: %s\n" % (n, title)).encode() + b"".join(parts)
    open(os.path.join(HERE, "fix-%d.diff" % n), "wb").write(diff)
    print("fix-%d.diff: %d lines (%s)" % (n, diff.count(b"\n"), title))


# ---------------------------------------------------------------- 1: PointContents walks up from the leaf
fix(1, "PointContents tests the brushes linked on the leaf's ancestors too", {
    r"cm\CollisionModel_contents.cpp": [(
"""	node = idCollisionModelManagerLocal::PointNode( p, idCollisionModelManagerLocal::models[model] );
	for( bref = node->brushes; bref; bref = bref->next )
	{
		b = bref->b;
		// test if the point is within the brush bounds
		for( i = 0; i < 3; i++ )
		{
			if( p[i] < b->bounds[0][i] )
			{
				break;
			}
			if( p[i] > b->bounds[1][i] )
			{
				break;
			}
		}
		if( i < 3 )
		{
			continue;
		}
		// test if the point is inside the brush
		plane = b->planes;
		for( i = 0; i < b->numPlanes; i++, plane++ )
		{
			d = plane->Distance( p );
			if( d >= 0.0f )
			{
				break;
			}
		}
		if( i >= b->numPlanes )
		{
			return b->contents;
		}
	}
	return 0;""",
"""	// a brush that straddles every split below a node is linked on that node (R_FilterBrushIntoTree), so the brushes that
	// can hold the point are the leaf's and those of every node above it
	for( node = idCollisionModelManagerLocal::PointNode( p, idCollisionModelManagerLocal::models[model] ); node != NULL; node = node->parent )
	{
		for( bref = node->brushes; bref; bref = bref->next )
		{
			b = bref->b;
			// test if the point is within the brush bounds
			for( i = 0; i < 3; i++ )
			{
				if( p[i] < b->bounds[0][i] )
				{
					break;
				}
				if( p[i] > b->bounds[1][i] )
				{
					break;
				}
			}
			if( i < 3 )
			{
				continue;
			}
			// test if the point is inside the brush
			plane = b->planes;
			for( i = 0; i < b->numPlanes; i++, plane++ )
			{
				d = plane->Distance( p );
				if( d >= 0.0f )
				{
					break;
				}
			}
			if( i >= b->numPlanes )
			{
				return b->contents;
			}
		}
	}
	return 0;""")]})

# ---------------------------------------------------------------- 2: the root that does not cancel, four times
ROOT_OLD = """		sqrtd = sqrt( d );
		if( b > 0.0f )
		{
			q = - b + sqrtd;
		}
		else
		{
			q = - b - sqrtd;
		}
		frac1 = q / a;
		frac2 = c / q;"""
ROOT_NEW = """		sqrtd = sqrt( d );
		// q = -( b + sign( b ) * sqrt( d ) ): the two terms have one sign, so q does not cancel to 0 and c / q keeps the
		// second root (with c == 0, -b + sqrtd was exactly 0 and the root 0 / 0)
		if( b > 0.0f )
		{
			q = - b - sqrtd;
		}
		else
		{
			q = - b + sqrtd;
		}
		frac1 = q / a;
		frac2 = c / q;"""


def root_fix():
    src = open(os.path.join(REF, "neo", "cm", "CollisionModel_rotate.cpp"), encoding="utf-8", newline="").read()
    nl = "\r\n" if "\r\n" in src else "\n"
    assert src.count(ROOT_OLD.replace("\n", nl)) == 4, src.count(ROOT_OLD.replace("\n", nl))
    # four identical blocks: replace them one at a time by giving each its own preceding context
    return src


root_fix()
# the four blocks are identical; the fix replaces all four (written through a one-off replace below)
def fix_all(n, title, rel, old, new, count):
    out_root = os.path.join(HERE, "fixsrc", "fix-%d" % n)
    src = os.path.join(REF, "neo", rel)
    s = open(src, encoding="utf-8", newline="").read()
    nl = "\r\n" if "\r\n" in s else "\n"
    o, w = old.replace("\n", nl), new.replace("\n", nl)
    if s.count(o) != count:
        sys.exit("fix-%d: %d matches, expected %d" % (n, s.count(o), count))
    s = s.replace(o, w)
    dst = os.path.join(out_root, "neo", rel)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    open(dst, "w", encoding="utf-8", newline="").write(s)
    r = subprocess.run(["diff", "-u", "--label", "a/neo/" + rel.replace("\\", "/"), "--label", "b/neo/" + rel.replace("\\", "/"), src, dst], capture_output=True)
    diff = ("# fix-%d: %s\n" % (n, title)).encode() + r.stdout
    open(os.path.join(HERE, "fix-%d.diff" % n), "wb").write(diff)
    print("fix-%d.diff: %d lines (%s)" % (n, diff.count(b"\n"), title))


fix_all(2, "the rotation quadratics take the root that does not cancel (RotateEdgeThroughEdge, EdgeFurthestFromEdge, RotatePointThroughPlane, PointFurthestFromPlane)",
        r"cm\CollisionModel_rotate.cpp", ROOT_OLD, ROOT_NEW, 4)

# ---------------------------------------------------------------- 3: no back-face culls when the axis passes through the trm
fix(3, "rotations whose axis passes through a convex trace model no longer skip polygons, edges and vertices behind a plane", {
    r"cm\CollisionModel_rotate.cpp": [
("""	// if the trm is convex and the rotation axis intersects the trm
	if( tw->isConvex && tw->axisIntersectsTrm )
	{
		// if both points are behind the polygon the edge cannot collide within a 180 degrees rotation
		if( tw->vertices[trmEdge->vertexNum[0]].polygonSide & tw->vertices[trmEdge->vertexNum[1]].polygonSide )
		{
			return;
		}
	}
""", """	// no cull of an edge behind the polygon when the axis passes through the trace model: a point behind a plane whose
	// circle's centre is behind it too can cross to the front and back again within less than 180 degrees
"""),
("""	// if the trm vertex is behind the polygon plane it cannot collide with the polygon within a 180 degrees rotation
	if( tw->isConvex && tw->axisIntersectsTrm && v->polygonSide )
	{
		return;
	}
""", """	// no cull of a trm vertex behind the polygon plane when the axis passes through the trace model (see
	// RotateTrmEdgeThroughPolygon)
"""),
("""	// if the polygon vertex is behind the trm plane it cannot collide with the trm polygon within a 180 degrees rotation
	if( tw->isConvex && tw->axisIntersectsTrm && trmpoly->plane.Distance( v->p ) < 0.0f )
	{
		return;
	}
""", """	// no cull of a polygon vertex behind the trm plane when the axis passes through the trace model (see
	// RotateTrmEdgeThroughPolygon)
"""),
("""		if( p->plane.Distance( tw->start ) < 0.0f )
		{
			// if the rotation axis intersects the trace model
			if( tw->axisIntersectsTrm )
			{
				return false;
			}
			else
			{
				// if the direction of motion at the start and end position of the
				// center of the trm both go towards or away from the polygon plane
				// or if the intersections of the rotation axis with the expanded heart planes
				// are both in front of the polygon plane
			}
		}""", """		if( p->plane.Distance( tw->start ) < 0.0f )
		{
			// a trace model whose centre is behind the plane can still reach in front of it when the rotation axis passes
			// through it, so nothing is culled here (it was: if the rotation axis intersects the trace model, return false).
			// Otherwise (stock note, never written): if the direction of motion at the start and end position of the
			// center of the trm both go towards or away from the polygon plane
			// or if the intersections of the rotation axis with the expanded heart planes
			// are both in front of the polygon plane
		}""")]})

# ---------------------------------------------------------------- 4: Rotation180 turns the polygon normals to startAngle
fix(4, "a rotation step that starts at an angle turns the trace model's polygon normals with its vertices", {
    r"cm\CollisionModel_rotate.cpp": [(
"""	else if( model_rotated )
	{
		for( poly = tw.polys, i = 0; i < tw.numPolys; i++, poly++ )
		{
			poly->plane *= invModelAxis;
		}
	}

	// setup trm polygons
	for( poly = tw.polys, i = 0; i < tw.numPolys; i++, poly++ )
	{
		poly->used = true;""", """	else if( model_rotated )
	{
		for( poly = tw.polys, i = 0; i < tw.numPolys; i++, poly++ )
		{
			poly->plane *= invModelAxis;
		}
	}
	// the vertices were turned to startAngle above; the polygons' normals turn with them before each plane is fitted
	// through a turned vertex below
	if( startAngle != 0.0f )
	{
		const idMat3& startAxis = startRotation.ToMat3();
		for( poly = tw.polys, i = 0; i < tw.numPolys; i++, poly++ )
		{
			poly->plane.SetNormal( poly->plane.Normal() * startAxis );
		}
	}

	// setup trm polygons
	for( poly = tw.polys, i = 0; i < tw.numPolys; i++, poly++ )
	{
		poly->used = true;""")]})

# ---------------------------------------------------------------- 5: the second meeting of two rotating edge lines
fix(5, "an edge pair whose lines first meet off the edges is tried at their second meeting within the rotation", {
    r"cm\CollisionModel_rotate.cpp": [(
"""		// check if the collision is between the edge bounds
		if( !CollisionBetweenEdgeBounds( tw, trmEdge->start, trmEdge->end, v1->p, v2->p,
										 tanHalfAngle, collisionPoint, collisionNormal ) )
		{
			continue;
		}""", """		// check if the collision is between the edge bounds
		if( !CollisionBetweenEdgeBounds( tw, trmEdge->start, trmEdge->end, v1->p, v2->p,
										 tanHalfAngle, collisionPoint, collisionNormal ) )
		{
			// a rotating line meets another line twice a turn: where the first meeting is off the edges, the second one,
			// within the rotation, can be on both. The next root is the first one above this root's float
			float secondTan;
			if( !RotateEdgeThroughEdge( tw, trmEdge->plzaxis, v1->p + epsDir, v2->p + epsDir, std::nextafter( idMath::Fabs( tanHalfAngle ), idMath::INFINITUM ), secondTan ) ||
					idMath::Fabs( secondTan ) >= tw->maxTan ||
					!CollisionBetweenEdgeBounds( tw, trmEdge->start, trmEdge->end, v1->p, v2->p, secondTan, collisionPoint, collisionNormal ) )
			{
				continue;
			}
			tanHalfAngle = secondTan;
		}""")]})

# ---------------------------------------------------------------- 6: the furthest point is tested along the plane's normal
fix(6, "a vertex stopped where it is furthest from a plane is tested against the polygon along the plane's normal", {
    r"cm\CollisionModel_rotate.cpp": [
("""	// if the start position is in the epsilon range
	d = epsPlane.Distance( point );""", """	// if the start position is in the epsilon range
	bool atFurthest = false;	// stopped where the vertex is furthest from the plane
	d = epsPlane.Distance( point );"""),
("""			if( !RotatePointThroughPlane( tw, point, epsPlane, angle, idMath::Fabs( startTan ), tanHalfAngle ) )
			{
				tanHalfAngle = startTan;
			}""", """			if( !RotatePointThroughPlane( tw, point, epsPlane, angle, idMath::Fabs( startTan ), tanHalfAngle ) )
			{
				tanHalfAngle = startTan;
				atFurthest = true;
			}"""),
("""	endDir = ( collisionPoint - origin ).Cross( tw->axis );
	if( angle < 0.0f )
	{
		endDir = -endDir;
	}
	return true;
}""", """	endDir = ( collisionPoint - origin ).Cross( tw->axis );
	if( angle < 0.0f )
	{
		endDir = -endDir;
	}
	// where the vertex is furthest from the plane it moves along it, so the callers' test whether it moves between the
	// polygon's edges would test a line parallel to the polygon; it is over the polygon if its foot is: the normal's line
	if( atFurthest )
	{
		endDir = -epsPlane.Normal();
	}
	return true;
}""")]})

# ---------------------------------------------------------------- 7: model vertex contacts in the frame of the contact
fix(7, "a contact of a model vertex on a trace model polygon is where the vertex is (translation) and has the normal of the polygon as turned (rotation)", {
    r"cm\CollisionModel_translate.cpp": [(
"""		tw->trace.c.normal = -trmpoly->plane.Normal();
		tw->trace.c.dist = -trmpoly->plane.Dist();
		tw->trace.c.contents = poly->contents;
		tw->trace.c.material = poly->material;
		tw->trace.c.type = CONTACT_MODELVERTEX;
		tw->trace.c.modelFeature = v - tw->model->vertices;
		tw->trace.c.trmFeature = trmpoly - tw->polys;
		tw->trace.c.point = v->p + tw->trace.fraction * ( endp - v->p );""", """		tw->trace.c.normal = -trmpoly->plane.Normal();
		// the model vertex does not move: the contact is where it is, and the plane goes through it. ( v->p moved by
		// fraction * ( endp - v->p ) and the trm polygon's own plane are where they would be had the trace model stayed
		// at its start: off by the distance it travelled )
		tw->trace.c.dist = tw->trace.c.normal * v->p;
		tw->trace.c.contents = poly->contents;
		tw->trace.c.material = poly->material;
		tw->trace.c.type = CONTACT_MODELVERTEX;
		tw->trace.c.modelFeature = v - tw->model->vertices;
		tw->trace.c.trmFeature = trmpoly - tw->polys;
		tw->trace.c.point = v->p;""")],
    r"cm\CollisionModel_rotate.cpp": [(
"""		tw->maxTan = idMath::Fabs( tanHalfAngle );
		// collision plane is the flipped trm polygon plane
		tw->trace.c.normal = -trmpoly->plane.Normal();
		tw->trace.c.dist = tw->trace.c.normal * v->p;""", """		tw->maxTan = idMath::Fabs( tanHalfAngle );
		// collision plane is the flipped trm polygon plane as the trace model has turned at the contact: the model vertex
		// was turned by tanHalfAngle to meet the polygon as it was, so the normal turns the other way
		tw->trace.c.normal = -trmpoly->plane.Normal();
		CM_RotatePoint( tw->trace.c.normal, vec3_origin, tw->axis, -tanHalfAngle );
		tw->trace.c.dist = tw->trace.c.normal * v->p;""")]})

# ---------------------------------------------------------------- 8: Pluecker lines from the trace's start
PL = [
("""		epsPl.FromLine( tw->model->vertices[edge->vertexNum[0]].p + edge->normal * CM_CLIP_EPSILON,
						tw->model->vertices[edge->vertexNum[1]].p + edge->normal * CM_CLIP_EPSILON );""",
 """		epsPl.FromLine( tw->model->vertices[edge->vertexNum[0]].p + edge->normal * CM_CLIP_EPSILON - tw->start,
						tw->model->vertices[edge->vertexNum[1]].p + edge->normal * CM_CLIP_EPSILON - tw->start );"""),
("""				pl.FromLine( tw->model->vertices[edge->vertexNum[0]].p, tw->model->vertices[edge->vertexNum[1]].p );""",
 """				pl.FromLine( tw->model->vertices[edge->vertexNum[0]].p - tw->start, tw->model->vertices[edge->vertexNum[1]].p - tw->start );"""),
("""			tw->polygonEdgePlueckerCache[i].FromLine( tw->model->vertices[e->vertexNum[0]].p,
					tw->model->vertices[e->vertexNum[1]].p );""", """			tw->polygonEdgePlueckerCache[i].FromLine( tw->model->vertices[e->vertexNum[0]].p - tw->start,
					tw->model->vertices[e->vertexNum[1]].p - tw->start );"""),
("""			tw->polygonVertexPlueckerCache[i].FromRay( v->p, -tw->dir );""", """			tw->polygonVertexPlueckerCache[i].FromRay( v->p - tw->start, -tw->dir );"""),
("""		tw.vertices[0].pl.FromRay( tw.vertices[0].p, tw.dir );""", """		tw.vertices[0].pl.FromRay( tw.vertices[0].p - tw.start, tw.dir );"""),
("""		// pluecker coordinate for vertex movement line
		vert->pl.FromRay( vert->p, tw.dir );""", """		// pluecker coordinate for vertex movement line
		vert->pl.FromRay( vert->p - tw.start, tw.dir );"""),
("""		edge->pl.FromLine( edge->start, edge->end );
		// calculate normal of plane through movement plane created by the edge""", """		edge->pl.FromLine( edge->start - tw.start, edge->end - tw.start );
		// calculate normal of plane through movement plane created by the edge"""),
("""/*
===============================================================================

Collision detection for translational motion

===============================================================================
*/
""", """/*
===============================================================================

Collision detection for translational motion

Every Pluecker line of a translation is taken from the trace's start in model space: the permuted inner product of
two lines cancels terms as large as the square of their distance from the origin they are taken from, which from the
model's origin is the map's size (a model far from its origin, or any world model, loses the sign of the products
near an edge); from the start it is the trace's reach.

===============================================================================
*/
"""),
]
fix(8, "the Pluecker lines of a translation are taken from the trace's start, not the model's origin", {r"cm\CollisionModel_translate.cpp": PL})

# ---------------------------------------------------------------- 9: combat models linked with their render entity
LINK_OLD = """	if( combatModel )
	{
		combatModel->Link( gameLocal.clip, this, 0, renderEntity.origin, renderEntity.axis, modelDefHandle );
	}"""
LINK_NEW = """	if( combatModel )
	{
		// a combat model is the render model: without a render entity it names nothing to collide with, and idClip would
		// take it for the world model ( idClipModel::Handle )
		if( modelDefHandle == -1 )
		{
			combatModel->Unlink();
		}
		else
		{
			combatModel->Link( gameLocal.clip, this, 0, renderEntity.origin, renderEntity.axis, modelDefHandle );
		}
	}"""


def fix9():
    n = 9
    title = "a combat model is linked only with its render entity, and a load links them after the restored entities are presented"
    parts = []
    for rel, count in ((r"d3xp\AFEntity.cpp", 3), (r"d3xp\Actor.cpp", 1)):
        src = os.path.join(REF, "neo", rel)
        s = open(src, encoding="utf-8", newline="").read()
        nl = "\r\n" if "\r\n" in s else "\n"
        o, w = LINK_OLD.replace("\n", nl), LINK_NEW.replace("\n", nl)
        if s.count(o) != count:
            sys.exit("fix-9 %s: %d matches" % (rel, s.count(o)))
        s = s.replace(o, w)
        dst = os.path.join(HERE, "fixsrc", "fix-9", "neo", rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        open(dst, "w", encoding="utf-8", newline="").write(s)
        parts.append(subprocess.run(["diff", "-u", "--label", "a/neo/" + rel.replace("\\", "/"), "--label", "b/neo/" + rel.replace("\\", "/"), src, dst], capture_output=True).stdout)
    rel = r"d3xp\gamesys\SaveGame.cpp"
    src = os.path.join(REF, "neo", rel)
    s = open(src, encoding="utf-8", newline="").read()
    nl = "\r\n" if "\r\n" in s else "\n"
    o = """			idEntity* ent = static_cast<idEntity*>( objects[ i ] );
			ent->UpdateVisuals();
			ent->Present();
		}
	}
""".replace("\n", nl)
    w = """			idEntity* ent = static_cast<idEntity*>( objects[ i ] );
			ent->UpdateVisuals();
			ent->Present();
		}
	}
	// the restores linked the combat models before any entity was presented: one whose entity had no render entity in the
	// save was left unlinked (LinkCombat); now that the render entities exist, link them
	for( i = 1; i < objects.Num(); i++ )
	{
		if( objects[ i ]->IsType( idAFEntity_Base::Type ) )
		{
			static_cast<idAFEntity_Base*>( objects[ i ] )->LinkCombat();
		}
		else if( objects[ i ]->IsType( idAFAttachment::Type ) )
		{
			static_cast<idAFAttachment*>( objects[ i ] )->LinkCombat();
		}
	}
""".replace("\n", nl)
    if s.count(o) != 1:
        sys.exit("fix-9 SaveGame: %d matches" % s.count(o))
    s = s.replace(o, w)
    dst = os.path.join(HERE, "fixsrc", "fix-9", "neo", rel)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    open(dst, "w", encoding="utf-8", newline="").write(s)
    parts.append(subprocess.run(["diff", "-u", "--label", "a/neo/" + rel.replace("\\", "/"), "--label", "b/neo/" + rel.replace("\\", "/"), src, dst], capture_output=True).stdout)
    diff = ("# fix-%d: %s\n" % (n, title)).encode() + b"".join(parts)
    open(os.path.join(HERE, "fix-%d.diff" % n), "wb").write(diff)
    print("fix-%d.diff: %d lines (%s)" % (n, diff.count(b"\n"), title))


fix9()

# fix 8 failed the long traces of clipTraceTest (9 of 1,000 hits flip): kept as an experiment, not as a fix
src8 = os.path.join(HERE, "fix-8.diff")
if os.path.exists(src8):
    text = open(src8, "rb").read().replace(b"# fix-8:", b"# exp-8 (NOT a fix to merge: it breaks long traces, see answer.md F5):", 1)
    open(os.path.join(HERE, "exp-8-pluecker-from-trace-start.diff"), "wb").write(text)
    os.remove(src8)
    print("fix-8.diff kept as exp-8-pluecker-from-trace-start.diff")
