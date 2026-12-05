#pragma once

// Sea level 50. Maps used to start at sea level 75, and the random map tileset's grounds were made for that:
// GreenWorld Base-85 stood at 85. On 2026-11-28 the default sea level became 50 and every height in the tileset
// moved down by 25, with one rule: heights of 7 or less stay where they are, so WaterWorld's Base-1 sea floor and
// Base-0 water keep theirs, and heights from 8 to 32 settle at 7 rather than dropping below the heights that
// stayed, so a shore still climbs out of the water without a dip.
//
// The tileset's section names, and the brush rules built on them, keep the old numbers: Base-85 is still the
// name of GreenWorld's ground, and a cliff rule still joins Base-85 to Base-219. Those numbers are names now.
// Where a name meets a real height, in a map or in a tile, shiftedHeight gives the real one: Base-85 stands at 60.
// Everything a person reads, the Tile Brush's buttons, its tooltips and the random map scripts' terrain names,
// says the real height through shiftedHeightText: Base-85 shows as Base-60 and "Arm-85 Medium" as "Arm-60 Medium".

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace galaxy {

inline constexpr int kHeightShift = 25;
inline constexpr int kHeightShiftKeepBelow = 7;
inline constexpr int kDefaultSeaLevel = 50;
inline constexpr int kOldDefaultSeaLevel = 75;

// The height a tile cell had before the shift, moved to where it stands now.
inline int shiftedHeight(int height) {
    if (height <= kHeightShiftKeepBelow) {
        return height;
    }
    return std::max(height - kHeightShift, kHeightShiftKeepBelow);
}

// The heights the tileset's names use: every base, plateau and shallows of every land, and the slope families.
inline bool heightShiftNamedHeight(int height) {
    switch (height) {
    case 27: case 41: case 65: case 68: case 70: case 75: case 76: case 77: case 78: case 80: case 85: case 86:
    case 139: case 155: case 170: case 183: case 189: case 190: case 194: case 219: case 230: case 242: case 255:
        return true;
    default:
        return false;
    }
}

// The same text with every height it names moved to where that height stands now. A height is a number of the
// tileset's that follows a word and a dash, as in Base-85, Hill-85 16x16, Arm-85 Medium or DESERT_BASE-80, or
// follows "Slope " or " to ", as in Slope 85 to 219. Sizes such as 16x16, numbers after another number, such as
// the -1 of Base-85-1, and numbers after an underscore, such as Hill_21, are left alone.
inline std::string shiftedHeightText(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    const auto letter = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; };
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    const auto endsWith = [&](std::string_view word) {
        if (out.size() < word.size()) {
            return false;
        }
        for (std::size_t i = 0; i < word.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(out[out.size() - word.size() + i])) != word[i]) {
                return false;
            }
        }
        return out.size() == word.size() || !letter(out[out.size() - word.size() - 1]) || word.front() == ' ';
    };
    std::size_t i = 0;
    while (i < text.size()) {
        if (!digit(text[i]) || (!out.empty() && digit(out.back()))) {
            out.push_back(text[i]);
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < text.size() && digit(text[end])) {
            ++end;
        }
        const std::string_view number = text.substr(i, end - i);
        const bool afterWordDash = out.size() >= 2 && out.back() == '-' && letter(out[out.size() - 2]);
        const bool afterSlope = endsWith("slope ") || endsWith(" to ");
        const bool size = end < text.size() && (text[end] == 'x' || text[end] == 'X') && end + 1 < text.size() && digit(text[end + 1]);
        int value = -1;
        if (number.size() <= 3) {
            value = std::stoi(std::string(number));
        }
        if ((afterWordDash || afterSlope) && !size && value >= 0 && heightShiftNamedHeight(value)) {
            out += std::to_string(shiftedHeight(value));
        } else {
            out.append(number);
        }
        i = end;
    }
    return out;
}

}  // namespace galaxy
