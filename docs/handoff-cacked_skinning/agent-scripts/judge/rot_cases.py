# rot_cases.py - judge, phase 7, batch 2: the named cases, for a replay in the engine.
# Each is one call of idCollisionModelManager::Rotation: a box model centred on its origin ( half extents 'mh' ), not
# turned, at the world origin; a box trace model ( SetupBox( -half, half ) ) with axis R ( rows, as idMat3 ) at 'start';
# idRotation( rorg, axis, angle ). The port's answers are printed beside the true motion.
import math, sys
from rotport import *

ID = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))
S2 = 0.7071067811865476
CASES = [
    ('E1', 'fix-3 stops a free body (trace model vertex behind a plane, moving away)',
     dict(mh=(50.0, 50.0, 50.0), order=None, half=(3.0, 2.0, 10.0), start=(53.5, 0.0, 59.7), R=ID, rorg=(53.5, 0.0, 59.7), axis=(0.0, 1.0, 0.0), angle=5.0)),
    ('FLAT', 'fix-3 stops a free body (model vertex 7 units behind a trace model face)',
     dict(mh=(50.0, 50.0, 50.0), order=None, half=(20.0, 20.0, 1.0), start=(60.0, 60.0, 56.0), R=ID, rorg=(60.0, 60.0, 56.0), axis=(S2, -S2, 0.0), angle=25.0)),
    ('C16', 'fix-3 stops a body at rest that stock rightly lets turn',
     dict(mh=(12.740043, 6.619301, 9.458969), order=[1, 4, 5, 2, 3, 0], half=(11.903291, 9.143099, 7.101895), start=(18.092576, -18.161631, 12.099865),
          R=((-0.607475771, 0.525744462, 0.595454404), (0.514147479, 0.831655348, -0.209765948), (-0.605496125, 0.17872365, -0.775520664)),
          rorg=(18.092576, -18.161631, 12.099865), axis=(0.160505693, -0.755944231, 0.634654427), angle=7.2188)),
    ('C23', 'stock stops a free body (axis outside it); the exact cull frees it',
     dict(mh=(33.922991, 21.493215, 18.143677), order=[0, 3, 2, 1, 5, 4], half=(2.205521, 8.960238, 1.899791), start=(-39.3874, -12.861428, 18.231934),
          R=((0.939237051, 0.341557399, 0.034238934), (-0.333665589, 0.884978901, 0.324776259), (0.080629, -0.31646625, 0.945170925)),
          rorg=(-19.76178, -27.924919, 3.150163), axis=(-0.702524996, -0.673536106, -0.229799358), angle=-7.1812)),
    ('LEAN2687', 'F6 itself: stock culls the top polygon ( centre behind its plane ) and a vertex comes down on it',
     dict(mh=(20.172671, 11.066574, 10.934155), order=[1, 0, 3, 4, 2, 5], half=(3.191935, 3.620269, 14.22323), start=(34.973036, -3.284304, 10.504675),
          R=((0.09951942, 0.077137183, -0.992041199), (-0.027619929, 0.996820628, 0.074738041), (0.994652213, 0.019962221, 0.101333534)),
          rorg=(34.973036, -3.284304, 10.504675), axis=(0.449551413, -0.314711852, -0.835978455), angle=-39.3526)),
    ('L32', 'edge pair dropped after meeting the epsilon copy off the edges; the edge itself is crossed later',
     dict(mh=(32.800334, 21.731885, 15.132805), order=[5, 3, 1, 4, 0, 2], half=(3.154962, 5.373088, 6.972816), start=(37.80962, -3.317064, 13.584323),
          R=((0.952453272, -0.266536721, 0.14761755), (0.28352753, 0.952735815, -0.109117396), (-0.111556734, 0.14578286, 0.983006843)),
          rorg=(37.80962, -3.317064, 13.584323), axis=(-0.657287083, 0.518069145, 0.547337237), angle=40.9617)),
    ('C1656', 'edge pair that starts between an edge and its epsilon copy, moving towards, off the edges at angle 0: dropped',
     dict(mh=(15.247424, 18.105913, 20.243712), order=[0, 1, 5, 2, 4, 3], half=(8.186191, 8.725692, 2.550518), start=(13.076442, -6.667205, -28.193934),
          R=((0.306891094, -0.951741138, 0.002581169), (0.708845603, 0.230376949, 0.666681613), (-0.635102959, -0.202768999, 0.745338155)),
          rorg=(13.076442, -6.667205, -28.193934), axis=(-0.673466328, 0.250617997, 0.695437794), angle=77.3706)),
    ('C105', 'vertex in the epsilon range moving towards: its line of motion misses the polygon at angle 0, its circle does not',
     dict(mh=(11.492119, 33.655066, 14.818139), order=[4, 3, 5, 0, 1, 2], half=(7.633247, 4.439049, 11.433466), start=(2.862676, -8.099025, 27.881161),
          R=((0.977041221, -0.141413397, 0.159350881), (0.155186247, 0.984838454, -0.077527082), (-0.145971507, 0.10047622, 0.98417318)),
          rorg=(-0.261572, -13.518348, 27.992687), axis=(-0.1038119, 0.523551692, -0.845645738), angle=73.2648)),
    ('A1833', 'model vertex crossing a trace model face plane: line of motion misses the face, circle does not (start apart)',
     dict(mh=(37.416315, 20.528146, 14.25124), order=[3, 1, 5, 4, 2, 0], half=(8.025017, 8.573667, 10.793879), start=(32.586922, -31.290525, -22.110829),
          R=((0.03638398, -0.15139397, 0.987803661), (0.989956047, 0.140586352, -0.014916542), (-0.136613439, 0.97842493, 0.154988467)),
          rorg=(35.053827, -31.608365, -21.712268), axis=(-0.514066822, -0.024322784, -0.857405216), angle=14.5702)),
    ('C1638', 'fix-5: the second meeting of an edge pair stops the body 0.9 from that edge',
     dict(mh=(37.888771, 18.496845, 17.701541), order=[2, 5, 4, 3, 1, 0], half=(10.18797, 9.747591, 10.937198), start=(-51.221608, 0.27047, -6.621418),
          R=((0.972212571, -0.065512775, 0.224746064), (0.078606653, 0.995660725, -0.049806784), (-0.220507848, 0.066089317, 0.973143613)),
          rorg=(-51.221608, 0.27047, -6.621418), axis=(-0.16322899, -0.537476836, -0.827330011), angle=87.6738)),
]
CFGS = [
    ('stock', Cfg()),
    ('fix-3', Cfg(cull='none')),
    ('fix-5', Cfg(edge2='fix5')),
    ('cm: fix-2,3,5,6', Cfg(root='fix2', cull='none', furthest='fix6', edge2='fix5')),
    ('exact culls, fix-2,6', Cfg(root='fix2', cull='exact', furthest='fix6')),
    ('... and both backstops', Cfg(root='fix2', cull='exact', furthest='fix6', edge2='real', vtest='backstop')),
]
for key, what, c in CASES:
    model = make_box_model(vneg(c['mh']), c['mh'], c['order'])
    half, R, start, rorg, axis, angle = c['half'], c['R'], c['start'], c['rorg'], c['axis'], c['angle']
    origin = vsub(rorg, vmul(axis, vdot(axis, rorg) - vdot(axis, start)))
    n = 1200
    least = INF; first = None; d0 = None
    for i in range(n + 1):
        a = angle * i / n
        ov, d = box_box(model.mn, model.mx, trm_verts_at(half, R, start, origin, axis, a), half)
        if i == 0:
            d0 = d
        if ov and d < -0.002 and first is None:
            first = a
        least = min(least, 0.0 if ov else d)
    print('%s: %s' % (key, what))
    print('   model box half ( %s ); trace model box half ( %s ) at ( %s )' % (' '.join('%.6f' % x for x in c['mh']), ' '.join('%.6f' % x for x in half), ' '.join('%.6f' % x for x in start)))
    print('   trace model axis ( %s )' % ' / '.join(' '.join('%.9f' % x for x in r) for r in R))
    print('   rotation origin ( %s ) axis ( %s ) angle %.4f' % (' '.join('%.6f' % x for x in rorg), ' '.join('%.9f' % x for x in axis), angle))
    print('   true motion: distance at the start %.4f, least over the turn %.4f, first overlap %s' % (d0, least, ('at %.3f deg (fraction %.4f)' % (first, first / angle)) if first is not None else 'never'))
    for name, cfg in CFGS:
        tw = rotation180(model, half, R, start, rorg, axis, angle, cfg)
        ov, d = box_box(model.mn, model.mx, trm_verts_at(half, R, start, origin, axis, angle * tw.fraction), half)
        print('      %-24s fraction %.6f  %-70s at the stop: %s %.4f' % (name, tw.fraction, tw.contact[1] if tw.contact else '-', 'OVERLAP' if ov else 'apart', d))
    print()
