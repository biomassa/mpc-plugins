// scale_files.h - the tuning lists of the blackdingus Scala plugins (Scala Retuner, scalaSeq, driftLoop, scalaMPE,
// gestureSeq), read from the one shared folder on the MPC (rt::sharedScalesDir(): /storage/Scales).
//
// SPDX-License-Identifier: MIT
//
// Scale list: the built-in 12-EDO first, then the folder's .scl files A-Z (case-insensitive). A folder file named
// 12-edo (any case) is not listed (the built-in one stands for it). Mapping list: "Linear" first, then the folder's
// .kbm files A-Z. Each list has at most kMaxEntries entries: the knob of each list has kMaxEntries fixed steps in the
// skin (one step per file).
//
// Read the folder on the constructor / a worker thread only (file I/O), never in process().

#ifndef BLACKDINGUS_SCALE_FILES_H
#define BLACKDINGUS_SCALE_FILES_H

#include "rt_util.h"

#include <algorithm>
#include <string>
#include <vector>

namespace scales {

constexpr int kMaxEntries = 64;

// The built-in 12-EDO scale text (Scala format).
inline const char* builtin12Text() { return "! built-in\n12-EDO\n12\n100.\n200.\n300.\n400.\n500.\n600.\n700.\n800.\n900.\n1000.\n1100.\n2/1\n"; }
inline const char* builtin12Name() { return "12-EDO"; }

// An entry: an empty path is the built-in entry (12-EDO in the scale list, Linear in the mapping list).
using Entry = rt::FileEntry;

inline bool equalsNoCase(const std::string& a, const char* b)
{
    size_t i = 0;
    for (; i < a.size() && b[i]; ++i)
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
    return i == a.size() && !b[i];
}

inline std::vector<Entry> scaleList(const std::string& dir)
{
    std::vector<Entry> out{{builtin12Name(), ""}};
    for (auto& f : rt::listFilesIn(dir, ".scl"))
    {
        if (equalsNoCase(f.name, "12-edo")) continue;
        if ((int)out.size() >= kMaxEntries) break;
        out.push_back(std::move(f));
    }
    return out;
}

inline std::vector<Entry> mappingList(const std::string& dir)
{
    std::vector<Entry> out{{"Linear", ""}};
    for (auto& f : rt::listFilesIn(dir, ".kbm"))
    {
        if ((int)out.size() >= kMaxEntries) break;
        out.push_back(std::move(f));
    }
    return out;
}

// The entry a knob step (1 .. kMaxEntries) selects: past the last entry it stays on the last one.
inline int entryOfStep(int step, int count)
{
    if (count <= 0) return 0;
    return std::max(0, std::min(count - 1, step - 1));
}

// The entry whose name is `name` (exact), or -1 (for example a saved tuning whose file is gone).
inline int find(const std::vector<Entry>& list, const std::string& name)
{
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i].name == name) return (int)i;
    return -1;
}

} // namespace scales

#endif
