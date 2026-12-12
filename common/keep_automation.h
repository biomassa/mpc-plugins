// keep_automation.h: mark only the named parameters as automatable.
//
// The MPC asks every parameter "can be automated?" once at load; only parameters that answer yes can be automated
// or appear in automation lanes (sdk/docs/host-contract.md, load sequence step 4). Our seqs build their screens from
// hundreds of marker and text parameters, so without a list all of them show up as automation targets.
//
// A keep entry is a parameter name with every run of digits written as '#': "Op #" keeps Op 1 ... Op 4,
// "F#.# Min" keeps F1.1 Min ... F8.2 Min. Every other parameter gets automatable = false. Parameter ids, indices
// and order do not change, so saved projects keep their values.
#pragma once
#include <string>
#include <vector>
#include <initializer_list>
#include "mpc_plugin.h"

namespace keepauto {

inline std::string pattern(const std::string& n)
{
    std::string k;
    for (size_t c = 0; c < n.size(); ++c)
    {
        if (n[c] >= '0' && n[c] <= '9') { k += '#'; while (c + 1 < n.size() && n[c + 1] >= '0' && n[c + 1] <= '9') ++c; }
        else k += n[c];
    }
    return k;
}

inline void apply(std::vector<mpc::Param>& params, std::initializer_list<const char*> keep)
{
    for (mpc::Param& p : params)
    {
        const std::string k = pattern(p.name);
        bool ok = false;
        for (const char* s : keep) if (k == s) { ok = true; break; }
        p.automatable = ok;
    }
}

}  // namespace keepauto
