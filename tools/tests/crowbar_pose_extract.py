# crowbar_pose_extract.py <vr_gun_collision.cpp> <out.inc>: the real functions for crowbar_pose_test.cpp
import re,sys
s=open(sys.argv[1],encoding='utf-8').read()
def func(sig):
    i=s.index('\n'+sig)+1
    j=s.index('\n}\n',i)+3
    return s[i:j]
o=[]
a=s.index('    constexpr float kBarrelHalf'); b=s.index('    // Black Mesa\'s gun outlines')
o.append('namespace {\n'+s[a:b])
a=s.index('    constexpr DWORD kClawStuckMs'); b=s.index('    // Tracking -> world orientation for yawDeg')
o.append(s[a:b]+'float CollisionScale(){return 1.f;}\n}\n')
o.append(func('bool VR::ArmBlocked('))
import os
h=open(os.path.join(os.path.dirname(os.path.abspath(sys.argv[0])),'../../src/vr_hand_parts.h'),encoding='utf-8').read()
o.append(h[h.index('template <class Touches>'):])
o.append(func('bool VR::HandShapeFromJoints('))
o.append(func('bool VR::StepHandProxy('))
a=s.index('// In a part mask (WeaponPartsNear)'); b=s.index('void VR::UpdateFreeHandsSolid()')
o.append(s[a:b])
open(sys.argv[2],'w').write('\n'.join(o))
