#pragma once

// Which folder of the random map tileset holds the transition piece for one brush cell. Most pieces live in the folder
// of their tileset, such as CliffTiles/GreenWorld, but several tilesets file one pair of grounds' pieces in a folder of
// their own because the names repeat: Evergreen's cliffs up to Base-255 in Evergreen-190, SnowyEvergreen's shallows in
// SnowyEvergreen-65, Lava's low shore in Lava-76. The Tile Brush and the random map generator both ask here, so the two
// always draw a cell from the same pieces. Blend pieces, in BlendTiles/Shared and BlendTiles/3-Way, are found apart.

#include "core/BrushStrokes.hpp"

#include <array>
#include <cctype>
#include <string>
#include <string_view>

namespace galaxy {

// The folder of Lava's shore pieces from Base-76 up to Base-86.
inline const std::string kLavaShoreFolder = "Lava-76";
// SnowyEvergreen's cliffs from Base-189 up to Base-255, apart from its Base-85 to Base-189 ravines.
inline const std::string kSnowPeakFolder = "SnowyEvergreen-189";
// SnowyEvergreen's snow, Base-65 shallows and deep water join through the pieces in SnowyEvergreen-65, apart from
// its frozen water's shallow coasts, which share their names.
inline const std::string kSnowShallowFolder = "SnowyEvergreen-65";
// SnowyEvergreen's sea cliffs from Base-0 up to Base-189, and its pieces with water, snow and Base-189 together.
inline const std::string kSnowSeaCliffFolder = "SnowyEvergreen-0";
// Its cliffs from the Base-75 frozen water up to Base-189, and its pieces with frozen water, snow and Base-189.
inline const std::string kSnowFrozenCliffFolder = "SnowyEvergreen-75";
// Metal's sea cliffs from Metal2's dark Base-0 water straight up to Metal's Base-139.
inline const std::string kMetalSeaCliffFolder = "Metal-0";
// The coasts from Lava's Base-41 up to Metal's Base-85, from Lava-Metal.hpi's Coast_ pieces. They are named like
// water coasts, Coast-Water-T and Coast-Land-BR, whichever brush paints them.
inline const std::string kLavaMetalFolder = "Lava-Metal";
// WaterWorld's pieces between its Base-0 water and its Base-1 sea floor. They share their ShallowDeep names with the
// reef's, so they have a folder of their own.
inline const std::string kWaterWorldFloorFolder = "WaterWorld-1";

// One corner of a cell: the tileset folder of its base, such as Evergreen2, and the height its Base name carries,
// such as 85 for Base-85 (the name's height, not where the ground stands since the sea level moved).
struct PieceCorner {
    std::string category;
    int height = 0;
};

namespace piece_folders {

inline std::string lowered(std::string_view text) {
    std::string out(text);
    for (char& character : out) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    return out;
}

inline bool evergreenFolder(std::string_view category) {
    const std::string name = lowered(category);
    return name == "evergreen" || name == "evergreen2";
}

inline bool metalFolder(std::string_view category) {
    const std::string name = lowered(category);
    return name == "metal" || name == "metal2";
}

}  // namespace piece_folders

// The folder for a cell with these corners, whose lowest ground is lower and highest upper, joined in this style.
// fallback is the folder when no rule applies: the Tile Brush's own tileset, or the generator's world.
inline std::string brushPieceFolder(const std::array<PieceCorner, 4>& corners, const PieceCorner& lower, const PieceCorner& upper,
                                    TransitionStyle style, std::string_view fallback) {
    using piece_folders::lowered;
    const auto any = [&](std::string_view category, int height) {
        for (const PieceCorner& corner : corners) {
            if (lowered(corner.category) == category && corner.height == height) {
                return true;
            }
        }
        return false;
    };
    // A cell holding Lava's Base-41 and Metal's Base-85 takes its coast from Lava-Metal.
    const bool lavaMetalCoast = any("lava", 41) && any("metal", 85);
    // Evergreen's water has a coast for each grass, and its cliffs rise from one grass: the higher ground's own folder
    // holds those pieces.
    const bool evergreenCoast = piece_folders::evergreenFolder(lower.category) && piece_folders::evergreenFolder(upper.category)
        && (style == TransitionStyle::Coast || style == TransitionStyle::ShallowCoast || style == TransitionStyle::ShallowDeep
            || style == TransitionStyle::Cliff);
    if (evergreenCoast) {
        // Cliffs from one Evergreen grass up to the other's plateau have a folder of their own, named for the plateau's
        // folder and then the low ground's: Evergreen2-Evergreen rises from Base-85-1 to Base-190-2. Cliffs up to
        // Base-255 are filed apart from those up to Base-190, in Evergreen-190 and Evergreen2-190, and the sea cliffs
        // from Base-0 up to Base-190-2 in Evergreen2-0. Water, Base-85-2 and Base-190-2 together are filed in
        // Evergreen2-0-2, and water with both grasses in Evergreen-Mix.
        const bool cliff = style == TransitionStyle::Cliff;
        const bool firstGrass = any("evergreen", 85);
        const bool secondGrass = any("evergreen2", 85);
        if (!cliff && lower.height == 0 && firstGrass && secondGrass) {
            return "Evergreen-Mix";
        }
        if (cliff && lower.height == 0 && secondGrass) {
            return upper.category + "-0-2";
        }
        if (cliff && (lower.height == 190 || lower.height == 0)) {
            return upper.category + "-" + std::to_string(lower.height);
        }
        if (!cliff || lowered(lower.category) == lowered(upper.category)) {
            return upper.category;
        }
        return upper.category + "-" + lower.category;
    }
    // A cell holding WaterWorld's Base-1 sea floor takes its piece from WaterWorld-1.
    if (any("waterworld", 1)) {
        return kWaterWorldFloorFolder;
    }
    if (lavaMetalCoast) {
        return kLavaMetalFolder;
    }
    // Metal's two waters each have their own shallows and coasts into its Base-85: a cell holding Metal2's dark water or
    // dark shallows takes its piece from Metal2, a cell holding water and Base-139 is a sea cliff, filed in Metal-0, and
    // any other cell of Metal's comes from Metal.
    if (piece_folders::metalFolder(lower.category) && piece_folders::metalFolder(upper.category)) {
        bool metalWater = false;
        bool metal139 = false;
        bool metal2 = false;
        for (const PieceCorner& corner : corners) {
            if (piece_folders::metalFolder(corner.category)) {
                metalWater = metalWater || corner.height == 0;
                metal139 = metal139 || corner.height == 139;
            }
            metal2 = metal2 || lowered(corner.category) == "metal2";
        }
        return metalWater && metal139 ? kMetalSeaCliffFolder : metal2 ? std::string("Metal2") : std::string("Metal");
    }
    // Lava's shore from Base-76 up to Base-86 is filed in Lava-76, apart from its Base-190 cliffs.
    if (lowered(lower.category) == "lava" && lowered(upper.category) == "lava" && lower.height == 76 && style == TransitionStyle::Cliff) {
        return kLavaShoreFolder;
    }
    // Any SnowyEvergreen cell holding both its water and its Base-189 takes its piece from SnowyEvergreen-0, one holding its
    // frozen water and Base-189 from SnowyEvergreen-75, its cliffs from Base-189 up to Base-255 come from
    // SnowyEvergreen-189, and any cell holding its Base-65 shallows from SnowyEvergreen-65.
    const bool snowPlateau = any("snowyevergreen", 189);
    if (any("snowyevergreen", 0) && snowPlateau) {
        return kSnowSeaCliffFolder;
    }
    if (any("snowyevergreen", 75) && snowPlateau) {
        return kSnowFrozenCliffFolder;
    }
    if (lowered(lower.category) == "snowyevergreen" && lowered(upper.category) == "snowyevergreen" && lower.height == 189
        && style == TransitionStyle::Cliff) {
        return kSnowPeakFolder;
    }
    if (any("snowyevergreen", 65)) {
        return kSnowShallowFolder;
    }
    return std::string(fallback);
}

}  // namespace galaxy
