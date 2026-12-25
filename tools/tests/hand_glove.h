#pragma once
// The glove as the mod writes it (VR\hand_glove.txt, src/vr_hands.cpp DumpFlareGlove), for the host tests.
#include "vr_finger_fit.h"

#include <array>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

struct GloveFile
{
    int fj[5][3]{}, right = 0;
    FingerFit::M34 world;                 // glove -> hand frame
    std::vector<int> parents, joint;      // per joint, per vertex (its strongest joint)
    std::vector<FingerFit::M34> bind;     // joint -> glove
    std::vector<FingerFit::V3> v;
    std::vector<std::array<int, 4>> joints;
    std::vector<std::array<float, 4>> weights;
    std::vector<std::array<int, 3>> tris;

    bool Read(const char* path)
    {
        using namespace FingerFit;
        std::ifstream in(path);
        std::string line, key;
        while (std::getline(in, line))
        {
            std::istringstream s(line);
            s >> key;
            if (key == "glove") { std::string q; int n; s >> q >> n >> q >> right; }
            else if (key == "world") for (auto& r : world.m) for (float& x : r) s >> x;
            else if (key == "finger") { int f, g; s >> f >> g; s >> fj[f][g]; }
            else if (key == "joint")
            {
                int i, p; std::string n; float x; M34 ib;
                s >> i >> p >> n;
                for (int k = 0; k < 16; ++k) s >> x;
                for (auto& r : ib.m) for (float& y : r) s >> y;
                parents.push_back(p);
                bind.push_back(Hand::Inverse(ib));
            }
            else if (key == "v")
            {
                V3 p; float uv; std::array<int, 4> j; std::array<float, 4> w; int b = 0;
                s >> p.x >> p.y >> p.z >> uv >> uv >> j[0] >> j[1] >> j[2] >> j[3] >> w[0] >> w[1] >> w[2] >> w[3];
                for (int k = 1; k < 4; ++k) if (w[k] > w[b]) b = k;
                v.push_back(p);
                joint.push_back(j[b]);
                joints.push_back(j);
                weights.push_back(w);
            }
            else if (key == "t") { std::array<int, 3> t; s >> t[0] >> t[1] >> t[2]; tris.push_back(t); }
        }
        return !v.empty() && !bind.empty();
    }
};
