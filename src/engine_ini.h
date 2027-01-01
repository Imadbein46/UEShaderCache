// UEShaderCache - merge our CVar block into a user's Engine.ini without losing anything of theirs
#pragma once
#include "common.h"

namespace usc::ini {

struct KV { std::string key, value; };

struct Result {
    bool        ok      = true;   // false: an encoding we will not rewrite
    bool        changed = false;
    std::string bytes;            // new file contents (same encoding as the input)
    std::vector<KV> injected;     // what our block now holds
    std::vector<std::string> keptUser; // wanted keys the user already sets themselves
};

// wanted:   CVars to add; pass an empty list to remove everything we added.
// previous: what we added last time, so our lines are still recognised if the game
//           rewrote the file and dropped the marker comments.
Result Merge(const std::string& original, const std::vector<KV>& wanted,
             const std::vector<KV>& previous, const std::string& comment);

std::string     SerializeKeys(const std::vector<KV>& kv);
std::vector<KV> ParseKeys(const std::string& text);

} // namespace usc::ini
