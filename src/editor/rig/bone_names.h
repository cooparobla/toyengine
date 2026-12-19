/**
 * @file bone_names.h
 * @brief The left/right side of a bone's NAME -- the one string convention that mirroring,
 *        symmetrize and weight flipping all agree on.
 *
 * A rig pairs its sides by name, not by position (`upper_arm_l` <-> `upper_arm_r`), so this
 * is what every mirror operation keys on; a bone with no side suffix (`spine`, `pelvis`) is a
 * centre bone and has no partner.
 */

#ifndef TOYENGINE_EDITOR_RIG_BONE_NAMES_H
#define TOYENGINE_EDITOR_RIG_BONE_NAMES_H

#include <cctype>
#include <optional>
#include <string>

namespace toy {
namespace editor {

namespace bone_names_detail {

/** @brief The side marker `token` names, if any: 'l', 'r' or 0. */
inline char side_of_token(const std::string& token) {
    std::string lower;
    for (char ch : token) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (lower == "l" || lower == "left") return 'l';
    if (lower == "r" || lower == "right") return 'r';
    return 0;
}

/** @brief `token` with its side swapped, keeping its capitalisation. */
inline std::string flip_token(const std::string& token) {
    const char side = side_of_token(token);
    if (!side) return token;
    const bool upper = std::isupper(static_cast<unsigned char>(token[0])) != 0;
    const bool word = token.size() > 1;
    std::string out = (side == 'l') ? (word ? "right" : "r") : (word ? "left" : "l");
    if (upper) {
        if (word && std::isupper(static_cast<unsigned char>(token[1]))) {
            for (char& ch : out) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        } else {
            out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
        }
    }
    return out;
}

} // namespace bone_names_detail

/**
 * @brief The same name on the other side, or nullopt when it carries no side.
 *
 * A side is a leading or trailing `l` / `r` / `left` / `right` in any case, set off from the
 * rest of the name by `.`, `_`, `-` or a space. The separator and the capitalisation are kept:
 * `Hand.L` -> `Hand.R`, `upper_arm_l` -> `upper_arm_r`, `left_leg` -> `right_leg`. A trailing
 * side is preferred over a leading one, and a name that is only a side has no partner.
 *
 * Bones and vertex groups are paired by this one rule, so a bone and the group that skins to
 * it always flip together.
 */
inline std::optional<std::string> mirrored_bone_name(const std::string& name) {
    static const std::string separators = "._- ";
    const std::size_t last = name.find_last_of(separators);
    if (last != std::string::npos && last > 0 && last + 1 < name.size()) {
        const std::string token = name.substr(last + 1);
        if (bone_names_detail::side_of_token(token)) return name.substr(0, last + 1) + bone_names_detail::flip_token(token);
    }
    const std::size_t first = name.find_first_of(separators);
    if (first != std::string::npos && first > 0 && first + 1 < name.size()) {
        const std::string token = name.substr(0, first);
        if (bone_names_detail::side_of_token(token)) return bone_names_detail::flip_token(token) + name.substr(first);
    }
    return std::nullopt;
}

} // namespace editor
} // namespace toy

#endif // TOYENGINE_EDITOR_RIG_BONE_NAMES_H
