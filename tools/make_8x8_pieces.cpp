// Adds 8 x 8 tile versions of the Tile Brush's coast and blend pieces to the random map tileset.
//
// Usage: galaxy_make_8x8_pieces <GE-Favorites-RandomMapGeneratorTiles.hpi> <out.hpi>
//
// Every 16 x 16 tile piece in CoastTiles, ShallowCoastTiles, ShallowDeepTiles, CoastDSL and
// BlendTiles gets a halved copy with the same name in a folder of its own, such as
// sections/CoastTiles-8x8/GreenWorld/Coast-Land-BL-01.sct. Cliffs, coastal cliffs, slopes, ridges
// and rivers stay 16 x 16 only. Every other file is copied as it is, and halved pieces from an
// earlier run are made again, so the tool can run on its own output.
//
// It also writes the band tiles of both sizes of piece, brushtiles/band-16x16.hashes and
// brushtiles/band-8x8.hashes, which the Tile Brush uses to keep one band all one size, and the
// tiles of the pieces that only come in 16 x 16, brushtiles/fixed-16x16.hashes, which 8 x 8 strokes
// stay off.
//
// The lands a piece joins are found from its corners: the flat bases in sections/BaseTiles of the
// piece's own tileset, or of every tileset for the shared and three-way blends.
//
// Coasts, shallow coasts and their three-way pieces are not halved but redrawn with full-size patches of
// their 16 x 16 pieces (see DetailedCoastMaker), so their rock cuts keep their size and outlines. GreenWorld's
// are the exception: its coasts stay halved, which suits its grass and water better.

#include "core/HeightShift.hpp"
#include "core/PieceScaler.hpp"
#include "format/HpiArchive.hpp"
#include "format/SctSection.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace galaxy;

namespace {

std::string lowered(std::string text) {
    for (char& character : text) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    return text;
}

std::vector<std::string> splitPath(const std::string& path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        parts.push_back(path.substr(start, slash == std::string::npos ? std::string::npos : slash - start));
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return parts;
}

int trailingNumber(const std::string& name) {
    const std::size_t dash = name.rfind('-');
    if (dash == std::string::npos || dash + 1 >= name.size()) {
        return -1;
    }
    int value = 0;
    for (std::size_t i = dash + 1; i < name.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(name[i]))) {
            return -1;
        }
        value = value * 10 + (name[i] - '0');
    }
    return value;
}

std::uint32_t seedOf(const std::string& text) {
    std::uint32_t hash = 2166136261u;
    for (const char character : text) {
        hash = (hash ^ static_cast<unsigned char>(character)) * 16777619u;
    }
    return hash;
}

constexpr const char* kHalvedSuffix = "-8x8";

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: %s <GE-Favorites-RandomMapGeneratorTiles.hpi> <out.hpi>\n", argv[0]);
        return 2;
    }
    try {
        const HpiArchive archive = HpiArchive::open(argv[1]);

        // The flat bases, by tileset.
        std::vector<PieceLand> lands;
        // Each base's height as its name gives it, Base-85's 85, which the water, shallows and land below are picked
        // by. The PieceLand holds the height its tiles stand at since sea level 50 (core/HeightShift.hpp), 60 for
        // Base-85, which a piece's corners are matched against.
        std::vector<int> landNamedHeights;
        std::vector<std::string> landNames;
        std::map<std::string, std::vector<int>> landsOfWorld;
        std::vector<int> allLands;
        for (const HpiFile& file : archive.files()) {
            const std::vector<std::string> parts = splitPath(file.path);
            if (parts.size() != 4 || lowered(parts[0]) != "sections" || lowered(parts[1]) != "basetiles") {
                continue;
            }
            std::string name = parts[3];
            if (lowered(name).size() < 4 || lowered(name).substr(lowered(name).size() - 4) != ".sct") {
                continue;
            }
            name = name.substr(0, name.size() - 4);
            const int height = trailingNumber(name);
            if (height < 0) {
                continue;
            }
            const SectionStamp stamp = loadSectionStamp(archive.extract(file));
            const int index = static_cast<int>(lands.size());
            lands.push_back(makePieceLand(sectionImage(stamp), shiftedHeight(height)));
            landNamedHeights.push_back(height);
            landNames.push_back(parts[2] + "/" + name);
            landsOfWorld[lowered(parts[2])].push_back(index);
            allLands.push_back(index);
        }
        std::printf("%zu flat bases\n", lands.size());

        // A tileset's water is its lowest base, its shallows Base-68, and its land the base from 77 to 86.
        // A folder named for a tileset and a height, such as SnowyEvergreen-65, holds pieces of that tileset's own bases.
        const auto baseWorld = [](const std::string& world) {
            const std::string lower = lowered(world);
            return lower == "snowyevergreen-65" ? std::string("snowyevergreen") : lower;
        };
        const auto landOf = [&](const std::string& world, const std::function<bool(int)>& wanted) {
            const auto found = landsOfWorld.find(baseWorld(world));
            if (found == landsOfWorld.end()) {
                return -1;
            }
            int best = -1;
            for (const int index : found->second) {
                if (wanted(landNamedHeights[static_cast<std::size_t>(index)])
                    && (best < 0 || landNamedHeights[static_cast<std::size_t>(index)] < landNamedHeights[static_cast<std::size_t>(best)])) {
                    best = index;
                }
            }
            return best;
        };
        // Evergreen's second grass has no water of its own: it shares Evergreen Base-0.
        const auto water = [&](const std::string& world) {
            const int own = landOf(world, [](int height) { return height < 68; });
            return own >= 0 || lowered(world) != "evergreen2" ? own : landOf("Evergreen", [](int height) { return height < 68; });
        };
        // Evergreen's shallows stand at Base-65, and its second grass shares them. SnowyEvergreen's frozen
        // water at Base-75 joins its snow the way shallows join land.
        // SnowyEvergreen has both: its frozen water's pieces are filed under SnowyEvergreen, and those of its Base-65
        // shallows under SnowyEvergreen-65.
        const auto shallows = [&](const std::string& world) {
            if (lowered(world) == "snowyevergreen") {
                return landOf(world, [](int height) { return height == 75; });
            }
            if (lowered(world) == "snowyevergreen-65") {
                return landOf(world, [](int height) { return height == 65; });
            }
            const auto shallow = [](int height) { return height == 68 || height == 65 || height == 75; };
            const int own = landOf(world, shallow);
            return own >= 0 || lowered(world) != "evergreen2" ? own : landOf("Evergreen", shallow);
        };
        const auto ground = [&](const std::string& world) { return landOf(world, [](int height) { return height >= 77 && height <= 86; }); };
        // The lands each piece joins: from its folder for coasts, and from its name for blends.
        const auto joinedLands = [&](const std::string& world, const std::string& category, const std::string& name) {
            std::vector<int> joined;
            const std::string kind = lowered(world);
            if (kind == "coasttiles") {
                joined = {water(category), ground(category)};
            } else if (kind == "shallowcoasttiles") {
                joined = {shallows(category), ground(category)};
            } else if (kind == "shallowdeeptiles") {
                joined = {water(category), shallows(category)};
            } else if (kind == "coastdsl") {
                joined = {water(category), shallows(category), ground(category)};
            } else if (kind == "blendtiles") {
                // Blend-WaterGreenMars joins the two lands' water, not their ground, and so do Metal2's three-way
                // pieces, Blend-Tri-Metal2-T-Green-L-Quag, which join three waters.
                const bool waterBlend = lowered(name).starts_with("blend-water")
                    || (lowered(name).starts_with("blend-tri-") && lowered(name).find("metal2") != std::string::npos);
                for (const std::string& blended : blendPieceWorlds(name)) {
                    joined.push_back(waterBlend ? water(blended) : ground(blended));
                }
            }
            joined.erase(std::remove(joined.begin(), joined.end(), -1), joined.end());
            return joined;
        };

        // Tiles of the flat bases and their strokes. A piece's tile that is one of these is plain ground,
        // not part of its band.
        std::set<std::uint64_t> baseTiles;
        for (const HpiFile& file : archive.files()) {
            const std::vector<std::string> parts = splitPath(file.path);
            if (parts.size() != 4 || lowered(parts[0]) != "sections" || !lowered(parts[3]).ends_with(".sct")
                || (lowered(parts[1]) != "basetiles" && lowered(parts[1]) != "basetilebrushstrokes")) {
                continue;
            }
            const SectionStamp stamp = loadSectionStamp(archive.extract(file));
            for (int tile = 0; tile < stamp.tileCount; ++tile) {
                baseTiles.insert(brushTileHash(stamp.tileImages.data() + static_cast<std::size_t>(tile) * 1024));
            }
        }
        std::vector<std::uint64_t> coarseBand;
        std::vector<std::uint64_t> fineBand;
        std::vector<std::uint64_t> fixedTiles;
        const std::set<std::string> fixedWorlds = {"clifftiles", "coastalcliff", "slopes", "ridges", "rivers"};
        const auto bandTiles = [&](const SectionStamp& stamp, std::vector<std::uint64_t>& into) {
            for (int tile = 0; tile < stamp.tileCount; ++tile) {
                const std::uint64_t hash = brushTileHash(stamp.tileImages.data() + static_cast<std::size_t>(tile) * 1024);
                if (baseTiles.count(hash) == 0) {
                    into.push_back(hash);
                }
            }
        };

        // Every coast's 8 x 8 pieces keep the 16 x 16 pieces' texture at full size rather than halving it, so their
        // rock cuts stay as they are. A tileset's coasts join its land, shallows if it has them, and water: the
        // levels coastPieceLevels reads from a name. Each family of coast pieces joins one pair of them, and its
        // four straight pieces give the side strips every piece crossed by that pair shares; CoastDSL pieces join
        // all three and use the other families' strips.
        const std::map<std::string, std::pair<int, int>> coastFamilies = {{"coasttiles", {0, 2}}, {"shallowcoasttiles", {0, 1}}, {"shallowdeeptiles", {1, 2}}};
        const std::set<std::string> detailedFolders = {"coasttiles", "shallowcoasttiles", "shallowdeeptiles", "coastdsl"};
        // Tilesets whose coasts are halved like every other piece rather than redrawn at full detail.
        const std::set<std::string> halvedCoastWorlds = {"greenworld"};
        // The 16 x 16 coast pieces by tileset, family and name.
        std::map<std::string, std::map<std::string, std::map<std::string, const HpiFile*>>> coastPieces;
        for (const HpiFile& file : archive.files()) {
            const std::vector<std::string> parts = splitPath(file.path);
            if (parts.size() == 4 && lowered(parts[0]) == "sections" && detailedFolders.count(lowered(parts[1])) != 0 && lowered(parts[3]).ends_with(".sct")
                && halvedCoastWorlds.count(lowered(parts[2])) == 0) {
                coastPieces[lowered(parts[2])][lowered(parts[1])][parts[3].substr(0, parts[3].size() - 4)] = &file;
            }
        }
        struct CoastWorld {
            std::array<int, 3> groundOfLevel = {-1, -1, -1};
            std::unique_ptr<DetailedCoastMaker> maker;
        };
        std::map<std::string, CoastWorld> coastWorlds;
        for (const auto& [world, families] : coastPieces) {
            CoastWorld entry;
            std::vector<PaletteImage> grounds;
            const int levelLands[3] = {ground(world), shallows(world), water(world)};
            for (std::size_t level = 0; level < 3; ++level) {
                if (levelLands[level] >= 0) {
                    entry.groundOfLevel[level] = static_cast<int>(grounds.size());
                    grounds.push_back(lands[static_cast<std::size_t>(levelLands[level])].ground);
                }
            }
            std::vector<DetailedCoastMaker::Join> joins;
            for (const auto& [family, levels] : coastFamilies) {
                const auto pieces = families.find(family);
                const int higher = entry.groundOfLevel[static_cast<std::size_t>(levels.first)];
                const int lower = entry.groundOfLevel[static_cast<std::size_t>(levels.second)];
                if (pieces == families.end() || higher < 0 || lower < 0) {
                    continue;
                }
                // The straight pieces with the lower level along the bottom, top, right and left; the first by name.
                const int h = levels.first;
                const int l = levels.second;
                const std::array<std::array<int, 4>, 4> wanted = {{{h, h, l, l}, {l, l, h, h}, {h, l, h, l}, {l, h, l, h}}};
                DetailedCoastMaker::Join join;
                join.higher = higher;
                join.lower = lower;
                bool complete = true;
                for (std::size_t s = 0; s < 4 && complete; ++s) {
                    complete = false;
                    for (const auto& [name, file] : pieces->second) {
                        if (coastPieceLevels(name) == wanted[s]) {
                            join.straights[s] = loadSectionStamp(archive.extract(*file));
                            complete = true;
                            break;
                        }
                    }
                }
                if (complete) {
                    joins.push_back(std::move(join));
                } else {
                    std::printf("  %s/%s has no straight pieces, so its coasts are halved\n", family.c_str(), world.c_str());
                }
            }
            if (joins.empty()) {
                continue;
            }
            entry.maker = std::make_unique<DetailedCoastMaker>(std::move(grounds), joins);
            coastWorlds.emplace(world, std::move(entry));
        }
        std::printf("%zu coasts drawn at full detail\n", coastWorlds.size());
        // The full-detail pieces are made up front, several at a time.
        struct CoastJob {
            std::string path;
            const DetailedCoastMaker* maker;
            std::array<int, 4> corners;
        };
        std::vector<CoastJob> coastJobs;
        int halvedCoasts = 0;
        for (const auto& [world, families] : coastPieces) {
            const auto found = coastWorlds.find(world);
            for (const auto& [family, pieces] : families) {
                for (const auto& [name, file] : pieces) {
                    const std::optional<std::array<int, 4>> levels = coastPieceLevels(name);
                    bool known = found != coastWorlds.end() && levels.has_value();
                    std::array<int, 4> corners = {-1, -1, -1, -1};
                    for (std::size_t corner = 0; corner < 4 && known; ++corner) {
                        corners[corner] = found->second.groundOfLevel[static_cast<std::size_t>((*levels)[corner])];
                        known = corners[corner] >= 0;
                    }
                    if (known && found->second.maker->canMake(corners)) {
                        coastJobs.push_back({file->path, found->second.maker.get(), corners});
                    } else {
                        ++halvedCoasts;
                        std::printf("  %s is halved: its corners or the strips it needs are not known\n", file->path.c_str());
                    }
                }
            }
        }
        std::map<std::string, SectionStamp> detailedPieces;
        {
            std::mutex lock;
            std::atomic<std::size_t> next{0};
            const auto work = [&]() {
                for (std::size_t job = next++; job < coastJobs.size(); job = next++) {
                    const HpiFile* file = nullptr;
                    for (const HpiFile& candidate : archive.files()) {
                        if (candidate.path == coastJobs[job].path) {
                            file = &candidate;
                            break;
                        }
                    }
                    std::vector<std::uint8_t> bytes;
                    {
                        const std::lock_guard<std::mutex> guard(lock);
                        bytes = archive.extract(*file);
                    }
                    SectionStamp made = coastJobs[job].maker->make(loadSectionStamp(bytes), coastJobs[job].corners);
                    const std::lock_guard<std::mutex> guard(lock);
                    detailedPieces[coastJobs[job].path] = std::move(made);
                }
            };
            std::vector<std::thread> workers;
            const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
            for (unsigned t = 0; t < threads; ++t) {
                workers.emplace_back(work);
            }
            for (std::thread& worker : workers) {
                worker.join();
            }
        }
        std::printf("%zu coast pieces drawn at full detail, %d halved\n", detailedPieces.size(), halvedCoasts);
        int detailed = 0;

        const std::set<std::string> halvedWorlds = {"coasttiles", "shallowcoasttiles", "shallowdeeptiles", "coastdsl", "blendtiles"};
        std::vector<HpiWriteFile> files;
        std::map<std::string, int> madePerWorld;
        std::map<std::string, int> combos;
        int unsure = 0;
        int disagree = 0;
        for (const HpiFile& file : archive.files()) {
            const std::vector<std::string> parts = splitPath(file.path);
            const bool section = parts.size() == 4 && lowered(parts[0]) == "sections";
            // Halved pieces and band lists from an earlier run are made again below.
            if (section && lowered(parts[1]).size() > 4 && lowered(parts[1]).ends_with(kHalvedSuffix)) {
                continue;
            }
            if (lowered(file.path).starts_with("brushtiles/")) {
                continue;
            }
            std::vector<std::uint8_t> bytes = archive.extract(file);
            if (section && fixedWorlds.count(lowered(parts[1])) != 0 && lowered(parts[3]).ends_with(".sct")) {
                bandTiles(loadSectionStamp(bytes), fixedTiles);
            }
            const bool halve = section && halvedWorlds.count(lowered(parts[1])) != 0 && lowered(parts[3]).ends_with(".sct");
            if (halve) {
                const SectionStamp piece = loadSectionStamp(bytes);
                if (piece.tileWidth == 16 && piece.tileHeight == 16 && !piece.heightsOnly) {
                    const std::vector<int> joined = joinedLands(parts[1], parts[2], parts[3].substr(0, parts[3].size() - 4));
                    if (joined.empty()) {
                        ++unsure;
                        std::printf("  no lands known for %s\n", file.path.c_str());
                    }
                    // The corners are only a check that the name and the picture agree.
                    std::vector<int> candidates = joined;
                    const auto own = landsOfWorld.find(lowered(parts[2]));
                    if (own != landsOfWorld.end()) {
                        candidates = own->second;
                    } else {
                        candidates = allLands;
                    }
                    const std::array<int, 4> corners = pieceCornerLands(piece, lands, candidates);
                    for (const int corner : corners) {
                        if (corner >= 0 && std::find(joined.begin(), joined.end(), corner) == joined.end()) {
                            ++disagree;
                            if (disagree <= 40) {
                                std::printf("  a corner of %s looks like %s\n", file.path.c_str(), landNames[static_cast<std::size_t>(corner)].c_str());
                            }
                            break;
                        }
                    }
                    std::string combo = parts[1] + "/" + parts[2] + ":";
                    for (const int land : joined) {
                        combo += " " + landNames[static_cast<std::size_t>(land)];
                    }
                    ++combos[combo];
                    SectionStamp halved;
                    const auto drawn = detailedPieces.find(file.path);
                    if (drawn != detailedPieces.end()) {
                        halved = std::move(drawn->second);
                        ++detailed;
                    } else {
                        // Quagmire's and Evergreen's pieces tell their lands apart by colour (see pieceGround):
                        // Evergreen Base-85-1's speckled grass would otherwise claim GreenWorld's plain grass.
                        const std::string lowerPath = lowered(file.path);
                        const bool byColour = lowerPath.find("quag") != std::string::npos || lowerPath.find("ever") != std::string::npos
                            || lowerPath.find("snow") != std::string::npos;
                        halved = halvePiece(piece, lands, joined, seedOf(file.path), byColour);
                    }
                    bandTiles(piece, coarseBand);
                    bandTiles(halved, fineBand);
                    files.push_back(HpiWriteFile{parts[0] + "/" + parts[1] + kHalvedSuffix + "/" + parts[2] + "/" + parts[3], writeSectionStamp(halved)});
                    ++madePerWorld[parts[1] + kHalvedSuffix];
                }
            }
            files.push_back(HpiWriteFile{file.path, std::move(bytes)});
        }
        for (const auto& [world, count] : madePerWorld) {
            std::printf("%5d %s\n", count, world.c_str());
        }
        std::printf("%d coast pieces kept at full detail\n", detailed);
        std::printf("Lands joined, by folder:\n");
        for (const auto& [combo, count] : combos) {
            std::printf("%5d %s\n", count, combo.c_str());
        }
        if (unsure > 0) {
            std::printf("%d pieces with no known lands\n", unsure);
        }
        std::printf("%d pieces with a corner that looks like another land\n", disagree);
        const std::vector<std::uint8_t> coarseBytes = encodeTileHashes(std::move(coarseBand));
        const std::vector<std::uint8_t> fineBytes = encodeTileHashes(std::move(fineBand));
        std::printf("%zu band tiles in the 16 x 16 pieces, %zu in the 8 x 8 pieces\n", coarseBytes.size() / 8, fineBytes.size() / 8);
        const std::vector<std::uint8_t> fixedBytes = encodeTileHashes(std::move(fixedTiles));
        std::printf("%zu tiles in the pieces that only come in 16 x 16\n", fixedBytes.size() / 8);
        files.push_back(HpiWriteFile{kCoarseBandTilesPath, coarseBytes});
        files.push_back(HpiWriteFile{kFineBandTilesPath, fineBytes});
        files.push_back(HpiWriteFile{kFixedTilesPath, fixedBytes});
        writeHpiArchive(argv[2], std::move(files));
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
