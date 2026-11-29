// Adds one base tile to the random map tileset: a section from another archive, filed as
// sections/BaseTiles/<world>/<name>.sct with every height moved by an offset. Any base of that
// world and name already there is replaced, and every other file is kept.
//
// galaxy_add_base_tile <favorites.hpi> <source.hpi> <section path in source> <world> <name> <height offset> <out.hpi>
//
// Evergreen Base-85 is Evergreen-UTAS-1.hpi's Flats/Grass_86_01 one lower:
// galaxy_add_base_tile build/GE-Favorites-RandomMapGeneratorTiles.hpi build/Evergreen-UTAS-1.hpi \
//     "sections/UTAS_Green_SET_(part_1)_R15/Flats/Grass_86_01.sct" Evergreen Base-85 -1 <out.hpi>

#include "core/HeightShift.hpp"
#include "format/HpiArchive.hpp"
#include "format/SctSection.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <exception>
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

}  // namespace

int main(int argc, char** argv) {
    if (argc < 8) {
        std::fprintf(stderr, "Usage: %s <favorites.hpi> <source.hpi> <section path> <world> <name> <height offset> <out.hpi>\n", argv[0]);
        return 2;
    }
    try {
        const HpiArchive favorites = HpiArchive::open(argv[1]);
        const HpiArchive source = HpiArchive::open(argv[2]);
        const HpiFile* file = source.find(argv[3]);
        if (file == nullptr) {
            throw std::runtime_error(std::string(argv[3]) + " is missing");
        }
        SectionStamp stamp = loadSectionStamp(source.extract(*file));
        const int offset = std::stoi(argv[6]);
        int lowest = 255;
        int highest = 0;
        for (std::uint8_t& height : stamp.heights) {
            height = static_cast<std::uint8_t>(std::clamp(height + offset, 0, 255));
            lowest = std::min<int>(lowest, height);
            highest = std::max<int>(highest, height);
        }
        stamp.minimap.clear();

        const std::string target = std::string("sections/BaseTiles/") + argv[4] + "/" + argv[5] + ".sct";
        std::vector<HpiWriteFile> files;
        for (const HpiFile& kept : favorites.files()) {
            if (lowered(kept.path) != lowered(target)) {
                files.push_back(HpiWriteFile{kept.path, favorites.extract(kept)});
            }
        }
        files.push_back(HpiWriteFile{target, writeSectionStamp(forSeaLevel50(stamp))});
        writeHpiArchive(argv[7], std::move(files));
        std::printf("%s: %d x %d tiles, heights %d to %d\n", target.c_str(), stamp.tileWidth, stamp.tileHeight, lowest, highest);
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "%s\n", ex.what());
        return 1;
    }
    return 0;
}
