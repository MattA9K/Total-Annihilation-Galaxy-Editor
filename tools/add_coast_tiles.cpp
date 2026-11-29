// Adds a folder of coast sections from another archive to the random map tileset as one land's coast
// pieces: sections/CoastTiles/<world>/Coast-Land-BL-01.sct and so on, named by the corners where the
// ground stands high, with every height moved by an offset. Sections numbered from skipFrom up are left
// out (pass 0 to keep them all). Any coast pieces already filed for that world are replaced.
//
// galaxy_add_coast_tiles <favorites.hpi> <source.hpi> <folder in source> <world> <height offset> <skip from> <out.hpi> [shallowdeep]
//
// With shallowdeep the sections join deep water to shallow water instead: they are filed as
// sections/ShallowDeepTiles/<world>/ShallowDeep-Shallow-T-01.sct and so on, named by the shallow corners,
// and the first section numbered from skipFrom up is left out the same way. A name prefix after it keeps only
// the sections named that prefix and a number: Shallow_Deep_ keeps Shallow_Deep_07 and leaves out
// Shallow_Deep_Coast_07.
//
// With cliff:<low>:<high> the sections are cliffs, filed as sections/CliffTiles/<world>/Cliff-High-B-01.sct
// and so on, named by their high corners. The offset then moves only the low ground: heights at or below
// <low> move by it, and the cliff face is stretched so <high> stays where it is. Evergreen Base-85-1 is the
// source's 86 grass one lower, and its Base-190-1 stays at 190, so its cliffs are cliff:86:190 with -1.
// Plain cliff moves every height by the offset, as the Ravine cliffs into Evergreen Base-190-2 need.
//
// With shallowcoast:<from> the sections join shallow water to land, filed as
// sections/ShallowCoastTiles/<world>/ShallowCoast-Land-BL-01.sct and so on, and only heights at or above
// <from> move by the offset. Evergreen's shallow coasts mix land at 85 and 86 over shallows at 65, so
// shallowcoast:86 with -1 brings all their land to 85 and leaves the shallows and their rocks' shape alone.
// shallowcoast:<from>:<shallows> gives the shallows' height, so a corner is land above halfway from it up to Base-85
// even where a piece's rocks dip below the shallows: SnowyEvergreen's Snow_Shallow pieces are shallowcoast:86:65.
//
// With dsl:<from> the sections hold deep water, shallows and land at once, filed as
// sections/CoastDSL/<world>/DSL-Land-B-Shallow-TL-Water-TR.sct and so on: each corner is deep below 32,
// shallow below 75 and land above. Heights from <from> up move by the offset, as with shallowcoast.
// With coastalcliff the sections hold deep water, Base-85 land and a Base-190 plateau, filed as
// sections/CoastalCliff/<world>/CC-219-TL-85-BL-0-R.sct and so on (named like GreenWorld's Base-219 ones):
// corners below 40 are water, above 140 plateau, and land between. Land from 86 to 95 is laid at 85, and the
// offset moves the plateau's heights above 140. coastalcliff:<water> is for water standing higher than Base-0: a corner
// is land from halfway between that water and Base-85. SnowyEvergreen's frozen water at 75 is coastalcliff:75, and its
// pieces keep the Base-0 names (CC-219-…-0-…), filed apart in their own folder.
// With fourway the sections hold deep water, shallows, Base-85 land and a Base-190 plateau, one per corner,
// filed as sections/CoastalCliff/<world>/Q4-TL-85-BL-65-BR-0-TR.sct and so on: below 32 deep, below 75 shallow,
// up to 140 land, and plateau above. Land from 86 to 95 is laid at 85.
// Several prefixes can be given at once, separated by commas, each with its own first and last number kept:
// Snow_Ravine190_:1:36,Extra_Bonus_Ravine190_:93:100 keeps Snow_Ravine190_01 to _36 and Extra_Bonus_Ravine190_93
// to _100, numbered as one set.
// A number after the name prefix is the first section kept: Shallow_Deep_Coast_ 9 with skip from 25 keeps
// Shallow_Deep_Coast_09 to _24.
//
// With river:<from> the sections are river pieces, filed as sections/Rivers/<world>/River-Horizontal-01.sct and so on
// under the names the river brush reads, and heights from <from> up move by the offset. Each piece's shape comes from
// where its water (below 81) crosses its edges, and its kind from its source name: *_river_ pieces are plain rivers,
// river_end_ ones end the river (River-End-T leaves through the top), river_mouth_ ones meet a shore whose water fills
// one whole side (River-Mouth-L has the water on the left), and double_, triple_ and quad_river_end_ ones, where the
// river ends on both sides of a strip of land, are its bridges (RiverB-Horizontal, RiverB-3way-T-R-B, RiverB-4way).
// A mouth without a whole side of water sits on a shore corner and is named for its one wet corner: River-Mouth-TR.
// SnowyEvergreen's frozen rivers are river:86 with -1.
//
// Every run also adds its pieces' tiles to the Tile Brush's 16 x 16 tile lists (see refreshTileLists), so a
// galaxy_make_8x8_pieces run is needed only to make the 8 x 8 pieces themselves.
//
// Evergreen Base-85-1's coasts are Evergreen-UTAS-3.hpi's "Low coast_EG" 1 to 48, one lower:
// galaxy_add_coast_tiles build/GE-Favorites-RandomMapGeneratorTiles.hpi build/Evergreen-UTAS-3.hpi \
//     "sections/UTAS_Green_SET_(part_3)_R15/Low coast_EG" Evergreen -1 49 <out.hpi>

#include "core/BrushStrokes.hpp"
#include "core/PieceScaler.hpp"
#include "core/RiverBrush.hpp"
#include "core/HeightShift.hpp"
#include "format/HpiArchive.hpp"
#include "format/SctSection.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <exception>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace galaxy;

namespace {

// Sea level 50 (core/HeightShift.hpp): the source archives and the offsets given here use the old heights, made for
// sea level 75, and every piece is moved to the tileset's heights as it is written.
SectionStamp forSeaLevel50(SectionStamp stamp) {
    for (std::uint8_t& height : stamp.heights) {
        height = static_cast<std::uint8_t>(shiftedHeight(height));
    }
    return stamp;
}

std::string lowered(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// The number at the end of a section's name, before .sct: EG_coast_07.sct is 7.
int trailingNumber(const std::string& path) {
    std::size_t end = path.size();
    if (end >= 4 && lowered(path.substr(end - 4)) == ".sct") {
        end -= 4;
    }
    std::size_t start = end;
    while (start > 0 && std::isdigit(static_cast<unsigned char>(path[start - 1])) != 0) {
        --start;
    }
    return start == end ? -1 : std::stoi(path.substr(start, end - start));
}

// A river piece's name from where its water crosses its edges, or empty when the piece is left out. A crossing is a run
// of at least 6 of the 32 height samples along a side; a side with water along at least 28 of them is a shore.
std::string riverPieceName(const SectionStamp& piece, const std::string& stem) {
    const int across = piece.tileWidth * 2;
    const int down = piece.tileHeight * 2;
    const auto wet = [&](int x, int y) { return piece.heights[static_cast<std::size_t>(y * across + x)] < 81; };
    int crossings = 0;
    int shores = 0;
    for (const auto& [side, step] : kRiverNeighbours) {
        const int length = side == kRiverTop || side == kRiverBottom ? across : down;
        int run = 0;
        int longest = 0;
        int total = 0;
        for (int i = 0; i < length; ++i) {
            const int x = side == kRiverLeft ? 0 : side == kRiverRight ? across - 1 : i;
            const int y = side == kRiverTop ? 0 : side == kRiverBottom ? down - 1 : i;
            run = wet(x, y) ? run + 1 : 0;
            total += wet(x, y) ? 1 : 0;
            longest = std::max(longest, run);
        }
        crossings |= longest >= 6 ? side : 0;
        shores |= total >= length * 7 / 8 ? side : 0;
    }
    const auto oneSide = [](int sides) { return sides == kRiverTop || sides == kRiverRight || sides == kRiverBottom || sides == kRiverLeft; };
    if (stem.find("mouth") != std::string::npos) {
        // The river leaves through the side across from the shore.
        if (shores != 0) {
            return oneSide(shores) && (crossings & oppositeRiverSide(shores)) != 0 ? riverMouthKey(shores) : std::string();
        }
        // Without a whole side of water, a mouth sits on a shore corner: the one wet corner names it, and the river
        // leaves through both sides away from it (River-Mouth-TR leaves through the bottom and the left).
        int wetCorner = 0;
        int wetCorners = 0;
        for (const int corner : {kRiverTop | kRiverLeft, kRiverTop | kRiverRight, kRiverBottom | kRiverLeft, kRiverBottom | kRiverRight}) {
            if (wet((corner & kRiverRight) != 0 ? across - 1 : 0, (corner & kRiverBottom) != 0 ? down - 1 : 0)) {
                wetCorner = corner;
                ++wetCorners;
            }
        }
        const int away = kRiverAllSides & ~wetCorner;
        return wetCorners == 1 && (crossings & away) == away ? riverMouthKey(wetCorner) : std::string();
    }
    if (stem.find("double") != std::string::npos || stem.find("triple") != std::string::npos || stem.find("quad") != std::string::npos) {
        return riverBridgeKey(parseRiverPiece(riverKeyForSides(crossings)));
    }
    if (stem.find("end") != std::string::npos) {
        return oneSide(crossings) ? std::string("River-End-") + riverLetterOfSide(crossings) : std::string();
    }
    return crossings != 0 && !oneSide(crossings) ? riverKeyForSides(crossings) : std::string();
}

// Adds the tiles of every 16 x 16 piece in the archive to the Tile Brush's tile lists, as galaxy_make_8x8_pieces
// would, so new pieces are known without rerunning it: cliffs, coastal cliffs, slopes, ridges and rivers to
// brushtiles/fixed-16x16.hashes, and coasts to brushtiles/band-16x16.hashes. Flat ground is left out of both.
// Tiles already listed stay. An archive without the lists is left without them.
void refreshTileLists(std::vector<HpiWriteFile>& files) {
    HpiWriteFile* fixedList = nullptr;
    HpiWriteFile* bandList = nullptr;
    for (HpiWriteFile& file : files) {
        fixedList = lowered(file.path) == lowered(kFixedTilesPath) ? &file : fixedList;
        bandList = lowered(file.path) == lowered(kCoarseBandTilesPath) ? &file : bandList;
    }
    if (fixedList == nullptr || bandList == nullptr) {
        return;
    }
    const std::set<std::string> fixedFolders = {"clifftiles", "coastalcliff", "slopes", "ridges", "rivers"};
    const std::set<std::string> bandFolders = {"coasttiles", "shallowcoasttiles", "shallowdeeptiles", "coastdsl"};
    // The folder under sections/ of a piece filed as sections/<folder>/<tileset>/<name>.sct.
    const auto folderOf = [](const std::string& path) {
        const std::string lower = lowered(path);
        const std::size_t first = lower.find('/');
        const std::size_t second = first == std::string::npos ? first : lower.find('/', first + 1);
        const std::size_t third = second == std::string::npos ? second : lower.find('/', second + 1);
        if (!lower.starts_with("sections/") || third == std::string::npos || lower.find('/', third + 1) != std::string::npos
            || !lower.ends_with(".sct")) {
            return std::string();
        }
        return lower.substr(first + 1, second - first - 1);
    };
    std::set<std::uint64_t> baseTiles;
    for (const HpiWriteFile& file : files) {
        const std::string folder = folderOf(file.path);
        if (folder == "basetiles" || folder == "basetilebrushstrokes") {
            const SectionStamp stamp = loadSectionStamp(file.bytes);
            for (int tile = 0; tile < stamp.tileCount; ++tile) {
                baseTiles.insert(brushTileHash(stamp.tileImages.data() + static_cast<std::size_t>(tile) * 1024));
            }
        }
    }
    std::vector<std::uint64_t> fixed = decodeTileHashes(fixedList->bytes);
    std::vector<std::uint64_t> band = decodeTileHashes(bandList->bytes);
    const std::size_t fixedBefore = fixed.size();
    const std::size_t bandBefore = band.size();
    for (const HpiWriteFile& file : files) {
        const std::string folder = folderOf(file.path);
        std::vector<std::uint64_t>* into = fixedFolders.count(folder) != 0 ? &fixed : bandFolders.count(folder) != 0 ? &band : nullptr;
        if (into == nullptr) {
            continue;
        }
        const SectionStamp stamp = loadSectionStamp(file.bytes);
        for (int tile = 0; tile < stamp.tileCount; ++tile) {
            const std::uint64_t hash = brushTileHash(stamp.tileImages.data() + static_cast<std::size_t>(tile) * 1024);
            if (baseTiles.count(hash) == 0) {
                into->push_back(hash);
            }
        }
    }
    fixedList->bytes = encodeTileHashes(std::move(fixed));
    bandList->bytes = encodeTileHashes(std::move(band));
    std::printf("Tile lists: %zu tiles only in 16 x 16 pieces (was %zu), %zu band tiles in 16 x 16 pieces (was %zu)\n",
        fixedList->bytes.size() / 8, fixedBefore, bandList->bytes.size() / 8, bandBefore);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 8) {
        std::fprintf(stderr, "Usage: %s <favorites.hpi> <source.hpi> <folder> <world> <height offset> <skip from> <out.hpi> [shallowdeep]\n", argv[0]);
        return 2;
    }
    try {
        const HpiArchive favorites = HpiArchive::open(argv[1]);
        const HpiArchive source = HpiArchive::open(argv[2]);
        const std::string folder = lowered(std::string(argv[3]) + "/");
        const std::string world = argv[4];
        const int offset = std::stoi(argv[5]);
        const int skipFrom = std::stoi(argv[6]);
        const std::string kind = argc > 8 ? lowered(argv[8]) : std::string();
        const bool shallowDeep = kind == "shallowdeep";
        const bool shallowCoast = kind.starts_with("shallowcoast");
        const bool dsl = kind.starts_with("dsl");
        const bool coastalCliff = kind == "coastalcliff" || kind.starts_with("coastalcliff:");
        // coastalcliff:<water> gives the water's own height, for water that stands above Base-0.
        int cliffWater = 0;
        if (coastalCliff && std::sscanf(kind.c_str(), "coastalcliff:%d", &cliffWater) != 1) {
            cliffWater = 0;
        }
        const bool fourWay = kind == "fourway";
        const bool river = kind.starts_with("river");
        int movedFrom = 0;
        // An optional second number is the shallows' own height, for pieces whose rocks dip below it.
        int shallowFloor = -1;
        if (shallowCoast && std::sscanf(kind.c_str(), "shallowcoast:%d:%d", &movedFrom, &shallowFloor) < 1) {
            movedFrom = 0;
        }
        if (dsl && std::sscanf(kind.c_str(), "dsl:%d", &movedFrom) != 1) {
            movedFrom = 0;
        }
        if (river && std::sscanf(kind.c_str(), "river:%d", &movedFrom) != 1) {
            movedFrom = 0;
        }
        const bool cliff = kind == "cliff" || kind.starts_with("cliff:");
        const bool stretched = kind.starts_with("cliff:");
        int cliffLow = 0;
        int cliffHigh = 0;
        if (stretched && std::sscanf(kind.c_str(), "cliff:%d:%d", &cliffLow, &cliffHigh) != 2) {
            throw std::runtime_error("cliff needs cliff:<low>:<high>");
        }
        const std::string prefix = argc > 9 ? lowered(argv[9]) : std::string();
        // Each prefix and the numbers it keeps, when the prefix lists several.
        struct NamedRange {
            std::string stem;
            int first = 0;
            int last = 1 << 30;
        };
        std::vector<NamedRange> ranges;
        if (prefix.find(',') != std::string::npos || prefix.find(':') != std::string::npos) {
            std::size_t start = 0;
            while (start <= prefix.size()) {
                const std::size_t end = std::min(prefix.find(',', start), prefix.size());
                const std::string entry = prefix.substr(start, end - start);
                NamedRange range;
                const std::size_t colon = entry.find(':');
                range.stem = entry.substr(0, colon);
                if (colon != std::string::npos) {
                    const std::size_t second = entry.find(':', colon + 1);
                    range.first = std::stoi(entry.substr(colon + 1, second - colon - 1));
                    if (second != std::string::npos) {
                        range.last = std::stoi(entry.substr(second + 1));
                    }
                }
                ranges.push_back(range);
                start = end + 1;
            }
        }
        // An optional first number after the prefix leaves out the sections numbered below it.
        const int firstNumber = argc > 10 ? std::stoi(argv[10]) : 0;
        const std::string kindFolder = shallowDeep ? "ShallowDeepTiles" : shallowCoast ? "ShallowCoastTiles" : dsl ? "CoastDSL"
            : (coastalCliff || fourWay) ? "CoastalCliff"
            : cliff ? "CliffTiles" : river ? "Rivers" : "CoastTiles";

        const std::string ours = lowered("sections/" + kindFolder + "/" + world + "/");
        std::vector<HpiWriteFile> files;
        for (const HpiFile& kept : favorites.files()) {
            // Only this kind of piece is replaced: a folder can hold several, such as Evergreen-0's
            // three-way CC- pieces beside its four-way Q4- ones.
            const std::string keptPath = lowered(kept.path);
            const std::string family = shallowDeep ? "shallowdeep-" : shallowCoast ? "shallowcoast-" : dsl ? "dsl-" : fourWay ? "q4-"
                : coastalCliff ? "cc-" : cliff ? "cliff-" : river ? "river" : "coast-";
            if (!keptPath.starts_with(ours) || !keptPath.substr(ours.size()).starts_with(family)) {
                files.push_back(HpiWriteFile{kept.path, favorites.extract(kept)});
            }
        }

        // The sections in number order, so the variations are numbered as the source numbers them.
        std::vector<const HpiFile*> coasts;
        for (const HpiFile& file : source.files()) {
            const std::string path = lowered(file.path);
            if (path.starts_with(folder) && path.find('/', folder.size()) == std::string::npos && path.ends_with(".sct")) {
                const int number = trailingNumber(file.path);
                if (number < firstNumber) {
                    continue;
                }
                if (!ranges.empty()) {
                    std::string stem = path.substr(folder.size(), path.size() - folder.size() - 4);
                    while (!stem.empty() && std::isdigit(static_cast<unsigned char>(stem.back())) != 0) {
                        stem.pop_back();
                    }
                    const bool kept = std::any_of(ranges.begin(), ranges.end(), [&](const NamedRange& range) {
                        return stem == range.stem && number >= range.first && number <= range.last;
                    });
                    if (!kept) {
                        continue;
                    }
                } else if (!prefix.empty()) {
                    std::string stem = path.substr(folder.size(), path.size() - folder.size() - 4);
                    while (!stem.empty() && std::isdigit(static_cast<unsigned char>(stem.back())) != 0) {
                        stem.pop_back();
                    }
                    if (stem != prefix) {
                        continue;
                    }
                }
                if (skipFrom <= 0 || number < skipFrom) {
                    coasts.push_back(&file);
                }
            }
        }
        std::sort(coasts.begin(), coasts.end(), [](const HpiFile* a, const HpiFile* b) { return trailingNumber(a->path) < trailingNumber(b->path); });

        std::map<std::string, int> count;
        for (const HpiFile* file : coasts) {
            SectionStamp coast = loadSectionStamp(source.extract(*file));
            int highest = 0;
            int lowest = 255;
            for (std::uint8_t& height : coast.heights) {
                int moved = (shallowCoast || dsl || river) && height < movedFrom ? height : height + offset;
                if (coastalCliff || fourWay) {
                    moved = height > 85 && height <= 95 ? 85 : height > 140 ? height + offset : height;
                }
                if (stretched && height > cliffLow) {
                    const double share = static_cast<double>(height - cliffLow) / static_cast<double>(cliffHigh - cliffLow);
                    moved = static_cast<int>(std::lround(cliffLow + offset + share * (cliffHigh - cliffLow - offset)));
                }
                height = static_cast<std::uint8_t>(std::clamp(moved, 0, 255));
                highest = std::max<int>(highest, height);
                lowest = std::min<int>(lowest, height);
            }
            coast.minimap.clear();
            // Each corner is land, or shallow water, when the ground there stands above halfway up the piece.
            const int across = coast.tileWidth * 2;
            const int down = coast.tileHeight * 2;
            int mask = 0;
            int landMask = 0;
            int shallowMask = 0;
            int plateauMask = 0;
            int middleMask = 0;
            for (int corner = 0; corner < 4; ++corner) {
                double sum = 0;
                for (int dy = 0; dy < 3; ++dy) {
                    for (int dx = 0; dx < 3; ++dx) {
                        const int hx = (corner & 1) != 0 ? across - 1 - dx : dx;
                        const int hy = (corner & 2) != 0 ? down - 1 - dy : dy;
                        sum += coast.heights[static_cast<std::size_t>(hy * across + hx)];
                    }
                }
                // A cliff's corners are high above its middle height, not above half the piece's height.
                // A plain cliff's corners are high above halfway between its lowest and highest ground.
                // A shallow coast's corners are land above halfway from the shallows up to Base-85, not up to its rocks.
                const double middle = stretched ? (cliffLow + offset + cliffHigh) / 2.0 : cliff ? (lowest + highest) / 2.0
                    : shallowCoast ? ((shallowFloor >= 0 ? shallowFloor : lowest) + 85) / 2.0 : highest / 2.0;
                mask |= sum / 9 > middle ? (1 << corner) : 0;
                landMask |= sum / 9 > 75 ? (1 << corner) : 0;
                plateauMask |= sum / 9 > 140 ? (1 << corner) : 0;
                middleMask |= sum / 9 >= (cliffWater > 0 ? (cliffWater + 85) / 2.0 : 40.0) && sum / 9 <= 140 ? (1 << corner) : 0;
                shallowMask |= sum / 9 >= 32 && sum / 9 <= 75 ? (1 << corner) : 0;
            }
            const std::string shape = shallowDeep ? transitionPieceName(TransitionStyle::ShallowDeep, mask)
                : shallowCoast ? transitionPieceName(TransitionStyle::ShallowCoast, mask)
                : dsl ? dslPieceName(landMask, shallowMask)
                : coastalCliff ? evergreenCoastalCliffName(plateauMask, middleMask)
                : fourWay ? fourWayPieceName(plateauMask, landMask & ~plateauMask, shallowMask, kCornerAll & ~(landMask | shallowMask))
                : cliff ? std::string(cliffPieceName(mask)) : std::string(coastPieceName(mask));
            const std::string leaf = file->path.substr(file->path.rfind('/') + 1);
            if (river) {
                std::string stem = lowered(leaf.substr(0, leaf.size() - 4));
                while (!stem.empty() && std::isdigit(static_cast<unsigned char>(stem.back())) != 0) {
                    stem.pop_back();
                }
                const std::string name = riverPieceName(coast, stem);
                if (name.empty()) {
                    std::printf("%s is left out: no river shape\n", leaf.c_str());
                    continue;
                }
                char numbered[96];
                std::snprintf(numbered, sizeof(numbered), "%s-%02d", name.c_str(), ++count[name]);
                std::printf("%s is %s (heights up to %d)\n", leaf.c_str(), numbered, highest);
                files.push_back(HpiWriteFile{"sections/" + kindFolder + "/" + world + "/" + numbered + ".sct", writeSectionStamp(forSeaLevel50(coast))});
                continue;
            }
            if (shape.empty()) {
                throw std::runtime_error(leaf + " has no coast shape: corners " + std::to_string(mask));
            }
            char name[96];
            std::snprintf(name, sizeof(name), "%s-%02d", shape.c_str(), ++count[shape]);
            std::printf("%s is %s (heights up to %d)\n", leaf.c_str(), name, highest);
            files.push_back(HpiWriteFile{"sections/" + kindFolder + "/" + world + "/" + name + ".sct", writeSectionStamp(forSeaLevel50(coast))});
        }
        // Every coast set has all 12 shapes. A DSL set can have fewer of its 16, as Evergreen's 12 do.
        if ((dsl || coastalCliff || fourWay || river) ? count.empty() : count.size() != 12u) {
            throw std::runtime_error("The pieces cover " + std::to_string(count.size()) + (dsl ? " of the 16 shapes" : " of the 12 shapes"));
        }
        refreshTileLists(files);
        writeHpiArchive(argv[7], std::move(files));
        std::printf("%zu %s pieces for %s\n", coasts.size(), kindFolder.c_str(), world.c_str());
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "%s\n", ex.what());
        return 1;
    }
    return 0;
}
