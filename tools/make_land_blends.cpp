// Adds Quagmire to the random map tileset: its Base-85 ground with 2-way and 3-way blends into the
// Base-85 ground of GreenWorld, Mars, Acid, Crystal, Ice and Metal, and its Base-0 water with the coast
// between the two.
//
// Usage: galaxy_make_land_blends <GE-Favorites-RandomMapGeneratorTiles.hpi> <Quagmire-2.hpi> <out.hpi> [preview dir]
//        galaxy_make_land_blends --evergreen <GE-Favorites-RandomMapGeneratorTiles.hpi> <out.hpi> [preview dir]
//        galaxy_make_land_blends --snowy <GE-Favorites-RandomMapGeneratorTiles.hpi> <Snowy-Evergreen.hpi> <out.hpi> [preview dir]
//        galaxy_make_land_blends --metal2 <GE-Favorites-RandomMapGeneratorTiles.hpi> <Metal_v14.hpi> <out.hpi> [preview dir]
//        galaxy_make_land_blends --waterworld <GE-Favorites-RandomMapGeneratorTiles.hpi> <WaterWorld-Greenworld.hpi> <out.hpi> [preview dir]
//
// --waterworld adds WaterWorld's water: WaterWorld-Greenworld's Misc/W_256_85, an 8 x 8 tile water laid 2 x 2 as
// BaseTiles/WaterWorld/Base-0, with 2-way pieces (Blend-WaterWWorld<water>) into every other water, Metal2's among
// them (see makeWaterWorld). The other runs leave every "wworld" piece alone.
//
// --metal2 adds Metal's second water, Metal Base-0-2: Metal_v14's Flat_Deep as BaseTiles/Metal2/Base-0, with 2-way
// (Blend-WaterMetal2<water>) and 3-way pieces into every other water (see makeMetal2).
//
// --snowy adds SnowyEvergreen: Flat_Snow_86 one lower as BaseTiles/SnowyEvergreen/Base-85, with 2-way pieces
// (Blend-Snow<land>) and 3-way pieces into the ground of every other land. Its blends fade softly across the
// whole piece, as the waters do, in 2 x 2 clumps of snow (see makeSnowy).
//
// Quagmire Base-85 is Quagmire-2.hpi's Quagmire/Flats/Flat5 with every height 10 lower, so its ground
// stands at 85 like the lands it blends into. Quagmire Base-0 is Flat1, and Flat1 to Flat4 are its four
// 16 x 16 brush strokes. The coast pieces are Quagmire/Coast's Coast1 to Coast24, 10 lower too, named for
// the Tile Brush by the corners where their ground stands high: Coast-Land-BL-01 has land at the bottom
// left alone. Coast27 to Coast30 and the Bridge pieces are bridges, not coasts, and are left out.
//
// The blends take their shapes from the GreenWorld to Mars blend, Blend-GreenMars: each of its pieces is
// read as a map of where Mars lies, and a new piece puts Quagmire there and the other land everywhere
// else, each drawn from its own flat ground laid from the ground's top-left corner, as the Tile Brush
// lays flat ground. Blend-QuagGreen-T has Quagmire along the top and GreenWorld along the bottom.
//
// A 3-way piece has one land along a side and the other two in the far corners. Its first boundary is
// the side shape of the 2-way blends and its second the shape that splits the far side, so it meets
// the 2-way pieces around it where their bands cross the cell's sides. Its name comes from the Tile
// Brush's own naming. Pieces from an earlier run are made again, so the tool can run on its own output.
//
// Sea level 50 (core/HeightShift.hpp): the tileset's grounds stand 25 lower than their names say, Base-85 at 60.
// Grounds read from the tileset already do; grounds read from a source archive are moved there as they are read
// (moveToSeaLevel50), after any offset given above, which is in the old heights. The water blends take their fades
// from the Blend-WaterGreenLush pieces' heights, which ran from the blue water at 0 to Lush water at 27; the shift
// pressed 8 to 27 down to 7, so the pieces as they stood before it are kept in the tileset under shapes/, which the
// Tile Brush does not read, and the fades come from there (waterShapeOf).

#include "core/BrushStrokes.hpp"
#include "core/HeightShift.hpp"
#include "format/HpiArchive.hpp"
#include "format/SctSection.hpp"
#include "format/TaPalette.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace galaxy;

namespace {

// A ground or piece read from a source archive, moved to the tileset's heights for sea level 50.
void moveToSeaLevel50(SectionStamp& stamp) {
    for (std::uint8_t& height : stamp.heights) {
        height = static_cast<std::uint8_t>(shiftedHeight(height));
    }
}

// A Blend-WaterGreenLush piece as it stood before sea level 50, kept at shapes/BlendTiles/Shared/<name>.sct: its
// heights, 0 for the blue water and 27 for Lush water, are the fade the water blends take.
SectionStamp waterShapeOf(const HpiArchive& archive, const std::string& sectionPath) {
    const std::string kept = "shapes/" + sectionPath.substr(std::string_view("sections/").size());
    const HpiFile* file = archive.find(kept);
    if (file == nullptr) {
        throw std::runtime_error(kept + " is missing: the water blends need the Blend-WaterGreenLush pieces as they stood before sea level 50");
    }
    return loadSectionStamp(archive.extract(*file));
}

constexpr int kSize = 512;  // pixels on a side of a 16 x 16 tile piece

std::string lowered(std::string text) {
    for (char& character : text) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    return text;
}

// A 16 x 16 tile ground or piece as palette indices, and its 32 x 32 heights.
struct Ground {
    std::vector<std::uint8_t> pixels;
    std::vector<std::uint8_t> heights;
    std::array<double, 3> mean = {0, 0, 0};
};

Ground groundOf(const SectionStamp& stamp) {
    if (stamp.tileWidth != 16 || stamp.tileHeight != 16) {
        throw std::runtime_error("Expected a 16 x 16 tile section");
    }
    Ground ground;
    ground.pixels.resize(kSize * kSize);
    for (int ty = 0; ty < 16; ++ty) {
        for (int tx = 0; tx < 16; ++tx) {
            const std::uint8_t* tile = stamp.tileImages.data() + static_cast<std::size_t>(stamp.indices[static_cast<std::size_t>(ty * 16 + tx)]) * 1024;
            for (int y = 0; y < 32; ++y) {
                std::memcpy(ground.pixels.data() + (ty * 32 + y) * kSize + tx * 32, tile + y * 32, 32);
            }
        }
    }
    ground.heights = stamp.heights;
    for (const std::uint8_t index : ground.pixels) {
        for (int k = 0; k < 3; ++k) {
            ground.mean[static_cast<std::size_t>(k)] += kTaPalette[index][k];
        }
    }
    for (double& channel : ground.mean) {
        channel /= kSize * kSize;
    }
    return ground;
}

// A box blur of radius r over a kSize x kSize map.
std::vector<float> blurred(const std::vector<float>& values, int r) {
    std::vector<float> across(values.size());
    std::vector<float> out(values.size());
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            double sum = 0;
            int count = 0;
            for (int dx = -r; dx <= r; ++dx) {
                const int sx = x + dx;
                if (sx >= 0 && sx < kSize) {
                    sum += values[static_cast<std::size_t>(y * kSize + sx)];
                    ++count;
                }
            }
            across[static_cast<std::size_t>(y * kSize + x)] = static_cast<float>(sum / count);
        }
    }
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            double sum = 0;
            int count = 0;
            for (int dy = -r; dy <= r; ++dy) {
                const int sy = y + dy;
                if (sy >= 0 && sy < kSize) {
                    sum += across[static_cast<std::size_t>(sy * kSize + x)];
                    ++count;
                }
            }
            out[static_cast<std::size_t>(y * kSize + x)] = static_cast<float>(sum / count);
        }
    }
    return out;
}

// Where the marked land lies in a template piece, from 0 to 1: each pixel's 5 x 5 neighbourhood is
// the land whose average colour it is nearer, softened over a few pixels.
std::vector<float> shapeOf(const Ground& piece, const Ground& marked, const Ground& other) {
    std::vector<float> hard(kSize * kSize);
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            std::array<double, 3> mean = {0, 0, 0};
            int count = 0;
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    const int sx = std::clamp(x + dx, 0, kSize - 1);
                    const int sy = std::clamp(y + dy, 0, kSize - 1);
                    const std::uint8_t index = piece.pixels[static_cast<std::size_t>(sy * kSize + sx)];
                    for (int k = 0; k < 3; ++k) {
                        mean[static_cast<std::size_t>(k)] += kTaPalette[index][k];
                    }
                    ++count;
                }
            }
            double toMarked = 0;
            double toOther = 0;
            for (std::size_t k = 0; k < 3; ++k) {
                mean[k] /= count;
                toMarked += (mean[k] - marked.mean[k]) * (mean[k] - marked.mean[k]);
                toOther += (mean[k] - other.mean[k]) * (mean[k] - other.mean[k]);
            }
            hard[static_cast<std::size_t>(y * kSize + x)] = toMarked < toOther ? 1.0f : 0.0f;
        }
    }
    return blurred(hard, 3);
}

// A repeatable number from 0 to 1 for each pixel, for dithering a boundary.
double noiseAt(int x, int y, std::uint32_t seed) {
    std::uint32_t h = seed * 0x9E3779B1u ^ static_cast<std::uint32_t>(x) * 0x85EBCA77u ^ static_cast<std::uint32_t>(y) * 0xC2B2AE3Du;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    return static_cast<double>(h & 0xFFFFFFu) / static_cast<double>(0x1000000u);
}

// The chance a pixel shows the marked land: a narrow, dithered edge along the shape's middle.
double edge(float weight) {
    const double t = std::clamp((weight - 0.5) * 2.5 + 0.5, 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

// How much of a land its corners give a pixel: the four corners blended across the piece. mask marks
// the land's corners, top left 1, top right 2, bottom left 4 and bottom right 8.
float cornerShare(int mask, int x, int y) {
    const float u = static_cast<float>(x) / static_cast<float>(kSize - 1);
    const float v = static_cast<float>(y) / static_cast<float>(kSize - 1);
    const auto bit = [&](int corner) { return (mask & corner) != 0 ? 1.0f : 0.0f; };
    const float blend = (1 - v) * ((1 - u) * bit(1) + u * bit(2)) + v * ((1 - u) * bit(4) + u * bit(8));
    // As sharp as the shapes' own boundaries, so the lands do not speckle into each other across the
    // piece where the corners take over. It still crosses each edge at its middle.
    const float t = std::clamp((blend - 0.5f) * 6.0f + 0.5f, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// How far a pixel lies from the piece's edges, from 0 on an edge to 1 three tiles in. Near an edge a shape
// gives way to cornerShare, so every boundary crosses an edge at its middle, whichever land a piece
// marks: a piece with Quagmire marked and one with Evergreen marked meet the same boundary there.
float edgeFade(int x, int y) {
    const int nearest = std::min(std::min(x, kSize - 1 - x), std::min(y, kSize - 1 - y));
    const float t = std::clamp(static_cast<float>(nearest) / 96.0f, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

std::uint32_t seedOf(const std::string& text) {
    std::uint32_t hash = 2166136261u;
    for (const char character : text) {
        hash = (hash ^ static_cast<unsigned char>(character)) * 16777619u;
    }
    return hash;
}

// A section of the picture's tiles, identical tiles sharing one picture, with the given heights.
SectionStamp stampOf(const std::vector<std::uint8_t>& pixels, std::vector<std::uint8_t> heights) {
    SectionStamp stamp;
    stamp.version = 3;
    stamp.tileWidth = 16;
    stamp.tileHeight = 16;
    std::map<std::vector<std::uint8_t>, std::uint32_t> seen;
    std::vector<std::uint8_t> tile(1024);
    for (int ty = 0; ty < 16; ++ty) {
        for (int tx = 0; tx < 16; ++tx) {
            for (int y = 0; y < 32; ++y) {
                std::memcpy(tile.data() + y * 32, pixels.data() + (ty * 32 + y) * kSize + tx * 32, 32);
            }
            auto found = seen.find(tile);
            if (found == seen.end()) {
                found = seen.emplace(tile, static_cast<std::uint32_t>(seen.size())).first;
                stamp.tileImages.insert(stamp.tileImages.end(), tile.begin(), tile.end());
            }
            stamp.indices.push_back(found->second);
        }
    }
    stamp.tileCount = static_cast<int>(seen.size());
    stamp.heights = std::move(heights);
    return stamp;
}

// The heights of a piece whose lands lie where weights say: each height sample is the weighted mix of
// the lands' own heights there, over a wide blur so the ground does not step along the dithered edge.
std::vector<std::uint8_t> mixedHeights(const std::vector<const Ground*>& lands, const std::vector<std::vector<float>>& weights) {
    std::vector<std::vector<float>> smooth;
    for (const std::vector<float>& weight : weights) {
        smooth.push_back(blurred(weight, 24));
    }
    std::vector<std::uint8_t> heights(32 * 32);
    for (int hy = 0; hy < 32; ++hy) {
        for (int hx = 0; hx < 32; ++hx) {
            const std::size_t at = static_cast<std::size_t>(std::min(kSize - 1, hy * 16 + 8) * kSize + std::min(kSize - 1, hx * 16 + 8));
            double sum = 0;
            double total = 0;
            for (std::size_t land = 0; land < lands.size(); ++land) {
                sum += smooth[land][at] * lands[land]->heights[static_cast<std::size_t>(hy * 32 + hx)];
                total += smooth[land][at];
            }
            heights[static_cast<std::size_t>(hy * 32 + hx)] = static_cast<std::uint8_t>(std::lround(total > 0 ? sum / total : lands[0]->heights[static_cast<std::size_t>(hy * 32 + hx)]));
        }
    }
    return heights;
}

void writePreview(const std::string& dir, const std::string& name, const std::vector<std::uint8_t>& pixels) {
    if (dir.empty()) {
        return;
    }
    std::FILE* file = std::fopen((dir + "/" + name + ".ppm").c_str(), "wb");
    if (file == nullptr) {
        return;
    }
    std::fprintf(file, "P6 %d %d 255\n", kSize, kSize);
    for (const std::uint8_t index : pixels) {
        std::fwrite(kTaPalette[index], 1, 3, file);
    }
    std::fclose(file);
}


// A box blur of radius r with running sums, for the wide blurs the snow pieces need many of.
std::vector<float> fastBlurred(const std::vector<float>& values, int r) {
    std::vector<float> across(values.size());
    std::vector<float> out(values.size());
    for (int y = 0; y < kSize; ++y) {
        double sum = 0;
        int count = 0;
        for (int x = -r; x < kSize; ++x) {
            const int add = x + r;
            const int drop = x - r - 1;
            if (add < kSize) {
                sum += values[static_cast<std::size_t>(y * kSize + add)];
                ++count;
            }
            if (drop >= 0) {
                sum -= values[static_cast<std::size_t>(y * kSize + drop)];
                --count;
            }
            if (x >= 0) {
                across[static_cast<std::size_t>(y * kSize + x)] = static_cast<float>(sum / count);
            }
        }
    }
    for (int x = 0; x < kSize; ++x) {
        double sum = 0;
        int count = 0;
        for (int y = -r; y < kSize; ++y) {
            const int add = y + r;
            const int drop = y - r - 1;
            if (add < kSize) {
                sum += across[static_cast<std::size_t>(add * kSize + x)];
                ++count;
            }
            if (drop >= 0) {
                sum -= across[static_cast<std::size_t>(drop * kSize + x)];
                --count;
            }
            if (y >= 0) {
                out[static_cast<std::size_t>(y * kSize + x)] = static_cast<float>(sum / count);
            }
        }
    }
    return out;
}

// The snow blends: a soft fade across the whole piece, as the waters fade into each other, rather than the
// patches of the land blends. Each corner's land is mixed in by its plain share of the four corners, a
// slow wave moves the front off a straight line inside the piece, and the snow falls in 2 x 2 clumps, so
// the snow reads as a drift thinning over the grass rather than as the water blends' fine fizz.
float softShare(int mask, int x, int y) {
    const float u = static_cast<float>(x) / static_cast<float>(kSize - 1);
    const float v = static_cast<float>(y) / static_cast<float>(kSize - 1);
    const auto bit = [&](int corner) { return (mask & corner) != 0 ? 1.0f : 0.0f; };
    return (1 - v) * ((1 - u) * bit(1) + u * bit(2)) + v * ((1 - u) * bit(4) + u * bit(8));
}

// From 0 on a piece's edge to 1 four tiles in: the wave dies out at the edges, so every snow piece meets
// its neighbours with the plain corner fade.
float snowEdgeFade(int x, int y) {
    const int nearest = std::min(std::min(x, kSize - 1 - x), std::min(y, kSize - 1 - y));
    const float t = std::clamp(static_cast<float>(nearest) / 128.0f, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// A slow wave from -1 to 1 across a piece.
std::vector<float> snowWave(std::uint32_t seed) {
    std::vector<float> wave(kSize * kSize);
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            wave[static_cast<std::size_t>(y * kSize + x)] = static_cast<float>(noiseAt(x, y, seed)) * 2.0f - 1.0f;
        }
    }
    wave = fastBlurred(fastBlurred(wave, 24), 24);
    float most = 1e-6f;
    for (const float value : wave) {
        most = std::max(most, std::fabs(value));
    }
    for (float& value : wave) {
        value /= most;
    }
    return wave;
}

// The chance a pixel is snow, from the snow's share there: its corners' share moved by the wave, then
// leaned toward whichever ground has more of the place, so the middle of the fade is a little tighter
// than the waters' straight ramp.
float snowChance(float share, float fade, float wave) {
    const float moved = std::clamp(share + 0.22f * fade * wave * (4.0f * share * (1.0f - share) + 0.25f * fade), 0.0f, 1.0f);
    const float snow = moved * moved;
    const float other = (1.0f - moved) * (1.0f - moved);
    return snow + other > 0 ? snow / (snow + other) : 0.0f;
}

// The heights of a snow piece: each sample the mix of the grounds' own heights by their shares there.
std::vector<std::uint8_t> snowHeights(const std::vector<const Ground*>& lands, const std::vector<std::vector<float>>& weights) {
    std::vector<std::vector<float>> smooth;
    for (const std::vector<float>& weight : weights) {
        smooth.push_back(fastBlurred(weight, 24));
    }
    std::vector<std::uint8_t> heights(32 * 32);
    for (int hy = 0; hy < 32; ++hy) {
        for (int hx = 0; hx < 32; ++hx) {
            const std::size_t at = static_cast<std::size_t>(std::min(kSize - 1, hy * 16 + 8) * kSize + std::min(kSize - 1, hx * 16 + 8));
            double sum = 0;
            double total = 0;
            for (std::size_t land = 0; land < lands.size(); ++land) {
                sum += smooth[land][at] * lands[land]->heights[static_cast<std::size_t>(hy * 32 + hx)];
                total += smooth[land][at];
            }
            heights[static_cast<std::size_t>(hy * 32 + hx)] =
                static_cast<std::uint8_t>(std::lround(total > 0 ? sum / total : lands[0]->heights[static_cast<std::size_t>(hy * 32 + hx)]));
        }
    }
    return heights;
}

// SnowyEvergreen: --snowy <favorites.hpi> <Snowy-Evergreen.hpi> <out.hpi> [preview dir]. Its Base-85 is the
// snow set's Flat_Snow_86 one lower, and it blends 2-way and 3-way into the ground of every other land.
int makeSnowy(const char* favoritesPath, const char* snowPath, const char* outPath, const std::string& previews) {
    const HpiArchive archive = HpiArchive::open(favoritesPath);
    const HpiArchive snowArchive = HpiArchive::open(snowPath);
    const auto load = [&](const HpiArchive& from, const std::string& path) {
        const HpiFile* file = from.find(path);
        if (file == nullptr) {
            throw std::runtime_error(path + " is missing");
        }
        return loadSectionStamp(from.extract(*file));
    };
    SectionStamp base = load(snowArchive, "sections/UTAS_Snow_SET_Winter_v24/Flats/Flat_Snow_86.sct");
    for (std::uint8_t& height : base.heights) {
        height = static_cast<std::uint8_t>(std::max(0, height - 1));
    }
    moveToSeaLevel50(base);
    base.minimap.clear();
    const Ground snow = groundOf(base);

    // Every other file is kept. The snow's own files from an earlier run are made again.
    std::vector<HpiWriteFile> files;
    for (const HpiFile& file : archive.files()) {
        const std::string path = lowered(file.path);
        const std::string leaf = path.substr(path.rfind('/') + 1);
        const bool ours = path.starts_with("sections/basetiles/snowyevergreen/")
            || (path.find("/blendtiles/") != std::string::npos && leaf.find("snow") != std::string::npos);
        if (!ours) {
            files.push_back(HpiWriteFile{file.path, archive.extract(file)});
        }
    }
    files.push_back(HpiWriteFile{"sections/BaseTiles/SnowyEvergreen/Base-85.sct", writeSectionStamp(base)});

    struct Land {
        const char* word;
        int height;
        std::string path;
        Ground ground;
    };
    std::vector<Land> lands = {
        {"Green", 85, "sections/BaseTileBrushStrokes/GreenWorld/Base-85-16x16-01.sct", {}},
        {"Mars", 85, "sections/BaseTiles/Mars/Base-85.sct", {}},
        {"Acid", 85, "sections/BaseTiles/Acid/Base-85.sct", {}},
        {"Crystal", 85, "sections/BaseTiles/Crystal/Base-85.sct", {}},
        {"Ice", 85, "sections/BaseTiles/Ice/Base-85.sct", {}},
        {"Metal", 85, "sections/BaseTiles/Metal/Base-85.sct", {}},
        {"Quag", 85, "sections/BaseTiles/Quagmire/Base-85.sct", {}},
        {"Lava", 86, "sections/BaseTiles/Lava/Base-86.sct", {}},
        {"Archi", 78, "sections/BaseTiles/Archipelago/Base-78.sct", {}},
        {"Lush", 77, "sections/BaseTiles/Lush/Base-77.sct", {}},
        {"Desert", 80, "sections/BaseTiles/Desert/Base-80.sct", {}},
        {"Ever", 85, "sections/BaseTiles/Evergreen/Base-85.sct", {}},
        {"Ever2", 85, "sections/BaseTiles/Evergreen2/Base-85.sct", {}},
    };
    for (Land& land : lands) {
        land.ground = groundOf(load(archive, land.path));
    }

    static const std::array<std::pair<int, const char*>, 12> kMasks = {{
        {kCornerTopLeft, "TL"}, {kCornerTopRight, "TR"}, {kCornerBottomLeft, "BL"}, {kCornerBottomRight, "BR"},
        {kCornerTopLeft | kCornerTopRight, "T"}, {kCornerBottomLeft | kCornerBottomRight, "B"},
        {kCornerTopLeft | kCornerBottomLeft, "L"}, {kCornerTopRight | kCornerBottomRight, "R"},
        {kCornerAll & ~kCornerTopLeft, "Low-TL"}, {kCornerAll & ~kCornerTopRight, "Low-TR"},
        {kCornerAll & ~kCornerBottomLeft, "Low-BL"}, {kCornerAll & ~kCornerBottomRight, "Low-BR"},
    }};
    constexpr int kVariations = 3;
    // The side shapes of the GreenWorld to Mars blend, marking Mars, for the boundary between the two other
    // lands inside a 3-way piece, so it wanders as the land blends do.
    std::map<int, std::vector<float>> sideShapes;
    for (const auto& [mask, maskName] : kMasks) {
        if (cornerCount(mask) != 2) {
            continue;
        }
        const std::string path = std::string("sections/BlendTiles/Shared/Blend-GreenMars-") + maskName + "-01.sct";
        sideShapes[mask] = shapeOf(groundOf(load(archive, path)), lands[1].ground, lands[0].ground);
    }

    // 2-way: Blend-Snow<land>-<mask>-NN, the mask marking the snow.
    int twoWay = 0;
    for (const Land& land : lands) {
        for (const auto& [mask, maskName] : kMasks) {
            for (int variation = 1; variation <= kVariations; ++variation) {
                char name[96];
                std::snprintf(name, sizeof(name), "Blend-Snow%s-%s-%02d", land.word, maskName, variation);
                const std::uint32_t seed = seedOf(name);
                const std::vector<float> wave = snowWave(seed);
                std::vector<std::uint8_t> pixels(kSize * kSize);
                std::vector<float> isSnow(kSize * kSize);
                std::vector<float> isOther(kSize * kSize);
                for (int y = 0; y < kSize; ++y) {
                    for (int x = 0; x < kSize; ++x) {
                        const std::size_t at = static_cast<std::size_t>(y * kSize + x);
                        const float chance = snowChance(softShare(mask, x, y), snowEdgeFade(x, y), wave[at]);
                        pixels[at] = noiseAt(x >> 1, y >> 1, seed ^ 0x51u) < chance ? snow.pixels[at] : land.ground.pixels[at];
                        isSnow[at] = chance;
                        isOther[at] = 1.0f - chance;
                    }
                }
                const SectionStamp piece = stampOf(pixels, snowHeights({&snow, &land.ground}, {isSnow, isOther}));
                files.push_back(HpiWriteFile{std::string("sections/BlendTiles/Shared/") + name + ".sct", writeSectionStamp(piece)});
                writePreview(previews, name, pixels);
                ++twoWay;
            }
        }
    }

    // 3-way: the snow and two other lands, every layout of one land along a side and the other two in the
    // far corners. The snow takes its place with the snow fade. The other two share the rest as their own
    // 2-way blends do, crossing the edge between them at its middle, so they meet those pieces there.
    int threeWay = 0;
    std::set<std::string> written;
    static constexpr std::array<std::pair<int, int>, 4> kSides = {{
        {kCornerTopLeft | kCornerTopRight, kCornerBottomLeft}, {kCornerBottomLeft | kCornerBottomRight, kCornerTopLeft},
        {kCornerTopLeft | kCornerBottomLeft, kCornerTopRight}, {kCornerTopRight | kCornerBottomRight, kCornerTopLeft},
    }};
    for (std::size_t first = 0; first < lands.size(); ++first) {
        for (std::size_t second = first + 1; second < lands.size(); ++second) {
            struct Member {
                const char* word;
                int height;
                const Ground* ground;
            };
            std::array<Member, 3> members = {{{"Snow", 85, &snow}, {lands[first].word, lands[first].height, &lands[first].ground},
                {lands[second].word, lands[second].height, &lands[second].ground}}};
            std::stable_sort(members.begin(), members.end(), [](const Member& a, const Member& b) { return a.height < b.height; });
            const BrushGraph graph({members[0].height, members[1].height, members[2].height}, {members[0].word, members[1].word, members[2].word});
            if (graph.style(0, 1) == TransitionStyle::None || graph.style(0, 2) == TransitionStyle::None || graph.style(1, 2) == TransitionStyle::None) {
                continue;
            }
            int snowLevel = 0;
            for (int level = 0; level < 3; ++level) {
                snowLevel = std::string_view(members[static_cast<std::size_t>(level)].word) == "Snow" ? level : snowLevel;
            }
            for (int fill = 0; fill < 3; ++fill) {
                for (const auto& [sideMask, firstFarCorner] : kSides) {
                    for (int swap = 0; swap < 2; ++swap) {
                        const int nearLand = (fill + 1 + swap) % 3;
                        const int farLand = (fill + 2 - swap) % 3;
                        std::array<int, 4> corners{};
                        for (int corner = 0; corner < 4; ++corner) {
                            const int bit = 1 << corner;
                            corners[static_cast<std::size_t>(corner)] = (sideMask & bit) != 0 ? fill : (bit == firstFarCorner ? nearLand : farLand);
                        }
                        const std::string name = brushPieceName(graph, corners);
                        if (name.rfind("Blend-Tri-", 0) != 0 || name.find("Snow") == std::string::npos) {
                            throw std::runtime_error("The brush has no SnowyEvergreen three-way name: '" + name + "'");
                        }
                        if (!written.insert(name).second) {
                            throw std::runtime_error("Two three-way pieces are both named " + name);
                        }
                        const auto maskOf = [&](int level) {
                            int mask = 0;
                            for (int corner = 0; corner < 4; ++corner) {
                                mask |= corners[static_cast<std::size_t>(corner)] == level ? (1 << corner) : 0;
                            }
                            return mask;
                        };
                        const int landA = (snowLevel + 1) % 3;
                        const int landB = (snowLevel + 2) % 3;
                        const int snowMask = maskOf(snowLevel);
                        const int maskA = maskOf(landA);
                        const int maskB = maskOf(landB);
                        const std::uint32_t seed = seedOf(name);
                        const std::vector<float> snowWaves = snowWave(seed);
                        // The two other lands' boundary inside the piece: give each snow corner to one of
                        // them so the first holds one whole side, and use that side's land blend shape.
                        int splitMask = -1;
                        for (int choice = 0; choice < 4 && splitMask < 0; ++choice) {
                            int candidate = maskA;
                            int bit = 0;
                            for (int corner = 0; corner < 4; ++corner) {
                                if ((snowMask & (1 << corner)) != 0) {
                                    candidate |= (choice & (1 << bit)) != 0 ? (1 << corner) : 0;
                                    ++bit;
                                }
                            }
                            if (sideShapes.count(candidate) != 0) {
                                splitMask = candidate;
                            }
                        }
                        if (splitMask < 0) {
                            throw std::runtime_error(name + " has no side shape for its other two lands");
                        }
                        const std::vector<float>& splitShape = sideShapes.at(splitMask);
                        std::vector<std::uint8_t> pixels(kSize * kSize);
                        std::array<std::vector<float>, 3> weights;
                        for (std::vector<float>& weight : weights) {
                            weight.assign(kSize * kSize, 0.0f);
                        }
                        for (int y = 0; y < kSize; ++y) {
                            for (int x = 0; x < kSize; ++x) {
                                const std::size_t at = static_cast<std::size_t>(y * kSize + x);
                                const float fade = snowEdgeFade(x, y);
                                const float chance = snowChance(softShare(snowMask, x, y), fade, snowWaves[at]);
                                // The other two: their sharp corner shares, as their own blend pieces have
                                // at the edges, with a gentle wave inside.
                                const float a = cornerShare(maskA, x, y);
                                const float b = cornerShare(maskB, x, y);
                                const float softA = softShare(maskA, x, y);
                                const float softB = softShare(maskB, x, y);
                                const float cornersA = a + b > 1e-4f ? a / (a + b) : (softA + softB > 1e-4f ? softA / (softA + softB) : 0.5f);
                                // At the edges the corners rule, as on the lands' own blend pieces; inside, the shape.
                                const float landFade = edgeFade(x, y);
                                const float shareA = landFade * splitShape[at] + (1.0f - landFade) * cornersA;
                                int land = landB;
                                if (noiseAt(x >> 1, y >> 1, seed ^ 0x51u) < chance) {
                                    land = snowLevel;
                                } else if (noiseAt(x, y, seed) < edge(shareA)) {
                                    land = landA;
                                }
                                pixels[at] = members[static_cast<std::size_t>(land)].ground->pixels[at];
                                weights[static_cast<std::size_t>(snowLevel)][at] = chance;
                                weights[static_cast<std::size_t>(landA)][at] = (1.0f - chance) * shareA;
                                weights[static_cast<std::size_t>(landB)][at] = (1.0f - chance) * (1.0f - shareA);
                            }
                        }
                        const SectionStamp piece = stampOf(pixels, snowHeights({members[0].ground, members[1].ground, members[2].ground},
                                                                               {weights[0], weights[1], weights[2]}));
                        files.push_back(HpiWriteFile{"sections/BlendTiles/3-Way/" + name + "-01.sct", writeSectionStamp(piece)});
                        writePreview(previews, name + "-01", pixels);
                        ++threeWay;
                    }
                }
            }
        }
    }
    std::printf("SnowyEvergreen Base-85, %d two-way pieces and %d three-way pieces\n", twoWay, threeWay);
    writeHpiArchive(outPath, std::move(files));
    return 0;
}

// Metal's second water: --metal2 <favorites.hpi> <Metal_v14.hpi> <out.hpi> [preview dir]. Its Base-0 is Metal_v14's
// Flat_Deep, filed as BaseTiles/Metal2/Base-0 and shown in the Metal brush as Base-0-2. It fades 2-way and 3-way into
// every other water, in the fine dither the waters share: each piece takes its pixels from the GreenWorld to Lush
// water pieces, Blend-WaterGreenLush, whose dark Lush pixels mark where a water lies, and its heights from theirs,
// which rise from 0 to 27 across the boundary. A 3-way piece has Metal2 or another water along one side, marked by the
// side's Blend-WaterGreenLush piece, and splits the far side between the other two the way the piece across the
// far side marks it, so every edge it shares with a 2-way water piece is that piece's own edge.
int makeMetal2(const char* favoritesPath, const char* metalPath, const char* outPath, const std::string& previews) {
    const HpiArchive archive = HpiArchive::open(favoritesPath);
    const HpiArchive metalArchive = HpiArchive::open(metalPath);
    const auto load = [&](const HpiArchive& from, const std::string& path) {
        const HpiFile* file = from.find(path);
        if (file == nullptr) {
            throw std::runtime_error(path + " is missing");
        }
        return loadSectionStamp(from.extract(*file));
    };
    SectionStamp base = load(metalArchive, "sections/U_Metal_v14/Flats/Flat_Deep.sct");
    moveToSeaLevel50(base);
    base.minimap.clear();
    const Ground deep = groundOf(base);

    // Every other file is kept. Metal2's own files from an earlier run are made again.
    std::vector<HpiWriteFile> files;
    for (const HpiFile& file : archive.files()) {
        const std::string path = lowered(file.path);
        const std::string leaf = path.substr(path.rfind('/') + 1);
        const bool ours = path.starts_with("sections/basetiles/metal2/")
            || (path.find("/blendtiles/") != std::string::npos && path.find("-8x8/") == std::string::npos && leaf.find("metal2") != std::string::npos
                && leaf.find("wworld") == std::string::npos);
        if (!ours) {
            files.push_back(HpiWriteFile{file.path, archive.extract(file)});
        }
    }
    files.push_back(HpiWriteFile{"sections/BaseTiles/Metal2/Base-0.sct", writeSectionStamp(base)});

    // The other waters, by the words the brush names them with: GreenWorld's stands for the blue water it shares
    // with Ice and Metal, and Desert's for the water Archipelago shares. Lush's stands at Base-27.
    struct Water {
        std::string word;
        int height;
        std::string path;
        Ground ground;
    };
    const std::map<std::string, std::string> paths = {
        {"Green", "sections/BaseTileBrushStrokes/GreenWorld/Base-0-16x16-01.sct"}, {"Desert", "sections/BaseTiles/Desert/Base-0.sct"},
        {"Mars", "sections/BaseTiles/Mars/Base-0.sct"}, {"Crystal", "sections/BaseTiles/Crystal/Base-0.sct"},
        {"Acid", "sections/BaseTiles/Acid/Base-0.sct"}, {"Lush", "sections/BaseTiles/Lush/Base-27.sct"},
        {"Quag", "sections/BaseTiles/Quagmire/Base-0.sct"}, {"Ever", "sections/BaseTiles/Evergreen/Base-0.sct"},
    };
    std::vector<Water> waters;
    for (const auto& [word, height] : kMetal2TriWaters) {
        Water water{word, height, paths.at(word), {}};
        water.ground = groundOf(load(archive, water.path));
        waters.push_back(std::move(water));
    }

    static const std::array<std::pair<int, const char*>, 12> kMasks = {{
        {kCornerTopLeft, "TL"}, {kCornerTopRight, "TR"}, {kCornerBottomLeft, "BL"}, {kCornerBottomRight, "BR"},
        {kCornerTopLeft | kCornerTopRight, "T"}, {kCornerBottomLeft | kCornerBottomRight, "B"},
        {kCornerTopLeft | kCornerBottomLeft, "L"}, {kCornerTopRight | kCornerBottomRight, "R"},
        {kCornerAll & ~kCornerTopLeft, "Low-TL"}, {kCornerAll & ~kCornerTopRight, "Low-TR"},
        {kCornerAll & ~kCornerBottomLeft, "Low-BL"}, {kCornerAll & ~kCornerBottomRight, "Low-BR"},
    }};
    // A Blend-WaterGreenLush piece read as where its Lush water lies: each pixel marked or not, and each height
    // sample's share of the marked water, from 0 to 1.
    struct Template {
        std::vector<bool> marked;
        std::vector<float> share;
    };
    const auto templateOf = [&](const char* maskName, int variation, Template& into) {
        char path[128];
        std::snprintf(path, sizeof(path), "sections/BlendTiles/Shared/Blend-WaterGreenLush-%s-%02d.sct", maskName, variation);
        const HpiFile* file = archive.find(path);
        if (file == nullptr) {
            return false;
        }
        const SectionStamp shape = waterShapeOf(archive, path);
        const Ground shapeGround = groundOf(shape);
        into.marked.assign(shapeGround.pixels.size(), false);
        for (std::size_t at = 0; at < shapeGround.pixels.size(); ++at) {
            // GreenWorld's water is bright blue and Lush's dark: the Lush pixels are the marked ones.
            into.marked[at] = kTaPalette[shapeGround.pixels[at]][2] < 155;
        }
        into.share.assign(shape.heights.size(), 0.0f);
        for (std::size_t at = 0; at < shape.heights.size(); ++at) {
            into.share[at] = static_cast<float>(std::clamp(shape.heights[at] / 27.0, 0.0, 1.0));
        }
        return true;
    };

    // 2-way: Blend-WaterMetal2<water>-<mask>-NN, the mask marking the Metal2 water.
    int twoWay = 0;
    for (const Water& water : waters) {
        for (const auto& [mask, maskName] : kMasks) {
            for (int variation = 1; variation <= 9; ++variation) {
                Template shape;
                if (!templateOf(maskName, variation, shape)) {
                    if (variation == 1) {
                        throw std::runtime_error(std::string("Blend-WaterGreenLush-") + maskName + "-01 is missing");
                    }
                    break;
                }
                char name[96];
                std::snprintf(name, sizeof(name), "Blend-WaterMetal2%s-%s-%02d", water.word.c_str(), maskName, variation);
                std::vector<std::uint8_t> pixels(kSize * kSize);
                for (std::size_t at = 0; at < pixels.size(); ++at) {
                    pixels[at] = shape.marked[at] ? deep.pixels[at] : water.ground.pixels[at];
                }
                std::vector<std::uint8_t> heights(shape.share.size());
                for (std::size_t at = 0; at < heights.size(); ++at) {
                    heights[at] = static_cast<std::uint8_t>(std::lround(shape.share[at] * deep.heights[at] + (1.0 - shape.share[at]) * water.ground.heights[at]));
                }
                files.push_back(HpiWriteFile{std::string("sections/BlendTiles/Shared/") + name + ".sct", writeSectionStamp(stampOf(pixels, heights))});
                writePreview(previews, name, pixels);
                ++twoWay;
            }
        }
    }

    // 3-way: Metal2 water with each pair of the other waters.
    static constexpr std::array<std::pair<int, const char*>, 4> kSides = {{
        {kCornerTopLeft | kCornerTopRight, "T"}, {kCornerBottomLeft | kCornerBottomRight, "B"},
        {kCornerTopLeft | kCornerBottomLeft, "L"}, {kCornerTopRight | kCornerBottomRight, "R"},
    }};
    std::map<std::string, Template> sides;
    for (const auto& [sideMask, sideName] : kSides) {
        templateOf(sideName, 1, sides[sideName]);
    }
    int threeWay = 0;
    int skipped = 0;
    std::set<std::string> written;
    for (std::size_t first = 0; first < waters.size(); ++first) {
        for (std::size_t second = first + 1; second < waters.size(); ++second) {
            struct Member {
                std::string word;
                int height;
                const Ground* ground;
            };
            std::array<Member, 3> members = {{{"Metal2", 0, &deep}, {waters[first].word, waters[first].height, &waters[first].ground},
                {waters[second].word, waters[second].height, &waters[second].ground}}};
            std::stable_sort(members.begin(), members.end(), [](const Member& a, const Member& b) { return a.height < b.height; });
            const BrushGraph graph({members[0].height, members[1].height, members[2].height}, {members[0].word, members[1].word, members[2].word});
            if (graph.style(0, 1) == TransitionStyle::None || graph.style(0, 2) == TransitionStyle::None || graph.style(1, 2) == TransitionStyle::None) {
                ++skipped;
                continue;
            }
            for (int fill = 0; fill < 3; ++fill) {
                for (const auto& [sideMask, sideName] : kSides) {
                    for (int swap = 0; swap < 2; ++swap) {
                        const int nearLand = (fill + 1 + swap) % 3;
                        const int farLand = (fill + 2 - swap) % 3;
                        const bool across = sideMask == (kCornerTopLeft | kCornerTopRight) || sideMask == (kCornerBottomLeft | kCornerBottomRight);
                        // The far corner on the left, or on top, takes nearLand.
                        const int firstFar = sideMask == (kCornerTopLeft | kCornerTopRight) ? kCornerBottomLeft
                            : sideMask == (kCornerBottomLeft | kCornerBottomRight) ? kCornerTopLeft
                            : sideMask == (kCornerTopLeft | kCornerBottomLeft) ? kCornerTopRight : kCornerTopLeft;
                        std::array<int, 4> corners{};
                        for (int corner = 0; corner < 4; ++corner) {
                            const int bit = 1 << corner;
                            corners[static_cast<std::size_t>(corner)] = (sideMask & bit) != 0 ? fill : (bit == firstFar ? nearLand : farLand);
                        }
                        const std::string name = brushPieceName(graph, corners);
                        if (name.rfind("Blend-Tri-", 0) != 0) {
                            throw std::runtime_error("The brush has no three-way name for Metal2 with " + waters[first].word + " and " + waters[second].word
                                + ": '" + name + "'");
                        }
                        if (!written.insert(name).second) {
                            throw std::runtime_error("Two three-way pieces are both named " + name);
                        }
                        // The far side splits as the piece across it marks: Blend-WaterGreenLush-L marks the left
                        // half, -T the top half.
                        const Template& side = sides.at(sideName);
                        const Template& split = sides.at(across ? "L" : "T");
                        const int splitFirst = nearLand;
                        const int splitOther = farLand;
                        const std::array<const Ground*, 3> grounds = {members[0].ground, members[1].ground, members[2].ground};
                        std::vector<std::uint8_t> pixels(kSize * kSize);
                        for (std::size_t at = 0; at < pixels.size(); ++at) {
                            const int land = side.marked[at] ? fill : split.marked[at] ? splitFirst : splitOther;
                            pixels[at] = grounds[static_cast<std::size_t>(land)]->pixels[at];
                        }
                        std::vector<std::uint8_t> heights(side.share.size());
                        for (std::size_t at = 0; at < heights.size(); ++at) {
                            const double fillShare = side.share[at];
                            const double firstShare = (1.0 - fillShare) * split.share[at];
                            const double otherShare = 1.0 - fillShare - firstShare;
                            heights[at] = static_cast<std::uint8_t>(std::lround(fillShare * grounds[static_cast<std::size_t>(fill)]->heights[at]
                                + firstShare * grounds[static_cast<std::size_t>(splitFirst)]->heights[at]
                                + otherShare * grounds[static_cast<std::size_t>(splitOther)]->heights[at]));
                        }
                        files.push_back(HpiWriteFile{"sections/BlendTiles/3-Way/" + name + "-01.sct", writeSectionStamp(stampOf(pixels, heights))});
                        writePreview(previews, name + "-01", pixels);
                        ++threeWay;
                    }
                }
            }
        }
    }
    std::printf("Metal2 Base-0, %d two-way pieces and %d three-way pieces (%d pairs of waters skipped)\n", twoWay, threeWay, skipped);
    writeHpiArchive(outPath, std::move(files));
    return 0;
}

// WaterWorld's water: --waterworld <favorites.hpi> <WaterWorld-Greenworld.hpi> <out.hpi> [preview dir]. Its Base-0 is
// WaterWorld/Misc/W_256_85, 8 x 8 tiles laid 2 x 2 into the usual 16 x 16 base. It is a blue of its own, close to the
// blue water GreenWorld, Ice and Metal share but drawn apart, so it fades 2-way into every other water, Metal2's dark
// water among them, the way Metal2's does: pixels and heights from the Blend-WaterGreenLush pieces, whose dark Lush
// pixels mark where WaterWorld's water lies.
int makeWaterWorld(const char* favoritesPath, const char* waterPath, const char* outPath, const std::string& previews) {
    const HpiArchive archive = HpiArchive::open(favoritesPath);
    const HpiArchive waterArchive = HpiArchive::open(waterPath);
    const auto load = [&](const HpiArchive& from, const std::string& path) {
        const HpiFile* file = from.find(path);
        if (file == nullptr) {
            throw std::runtime_error(path + " is missing");
        }
        return loadSectionStamp(from.extract(*file));
    };
    const SectionStamp small = load(waterArchive, "sections/WaterWorld/Misc/W_256_85.sct");
    if (small.tileWidth != 8 || small.tileHeight != 8 || small.heights.size() != 16u * 16u) {
        throw std::runtime_error("W_256_85 is expected to be 8 x 8 tiles");
    }
    SectionStamp base = small;
    base.tileWidth = 16;
    base.tileHeight = 16;
    base.indices.assign(16 * 16, 0);
    for (int ty = 0; ty < 16; ++ty) {
        for (int tx = 0; tx < 16; ++tx) {
            base.indices[static_cast<std::size_t>(ty * 16 + tx)] = small.indices[static_cast<std::size_t>((ty % 8) * 8 + tx % 8)];
        }
    }
    base.heights.assign(32 * 32, 0);
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            base.heights[static_cast<std::size_t>(y * 32 + x)] = small.heights[static_cast<std::size_t>((y % 16) * 16 + x % 16)];
        }
    }
    moveToSeaLevel50(base);
    base.minimap.clear();
    base.tileMask.clear();
    const Ground water = groundOf(base);

    // Every other file is kept. WaterWorld's own files from an earlier run are made again.
    std::vector<HpiWriteFile> files;
    for (const HpiFile& file : archive.files()) {
        const std::string path = lowered(file.path);
        const std::string leaf = path.substr(path.rfind('/') + 1);
        const bool ours = path.starts_with("sections/basetiles/waterworld/")
            || (path.find("/blendtiles/") != std::string::npos && path.find("-8x8/") == std::string::npos && leaf.find("wworld") != std::string::npos);
        if (!ours) {
            files.push_back(HpiWriteFile{file.path, archive.extract(file)});
        }
    }
    files.push_back(HpiWriteFile{"sections/BaseTiles/WaterWorld/Base-0.sct", writeSectionStamp(base)});

    struct Water {
        std::string word;
        Ground ground;
    };
    const std::vector<std::pair<std::string, std::string>> paths = {
        {"Green", "sections/BaseTileBrushStrokes/GreenWorld/Base-0-16x16-01.sct"}, {"Desert", "sections/BaseTiles/Desert/Base-0.sct"},
        {"Mars", "sections/BaseTiles/Mars/Base-0.sct"}, {"Crystal", "sections/BaseTiles/Crystal/Base-0.sct"},
        {"Acid", "sections/BaseTiles/Acid/Base-0.sct"}, {"Lush", "sections/BaseTiles/Lush/Base-27.sct"},
        {"Quag", "sections/BaseTiles/Quagmire/Base-0.sct"}, {"Ever", "sections/BaseTiles/Evergreen/Base-0.sct"},
        {"Metal2", "sections/BaseTiles/Metal2/Base-0.sct"},
    };
    std::vector<Water> waters;
    for (const auto& [word, path] : paths) {
        waters.push_back(Water{word, groundOf(load(archive, path))});
    }

    static const std::array<std::pair<int, const char*>, 12> kMasks = {{
        {kCornerTopLeft, "TL"}, {kCornerTopRight, "TR"}, {kCornerBottomLeft, "BL"}, {kCornerBottomRight, "BR"},
        {kCornerTopLeft | kCornerTopRight, "T"}, {kCornerBottomLeft | kCornerBottomRight, "B"},
        {kCornerTopLeft | kCornerBottomLeft, "L"}, {kCornerTopRight | kCornerBottomRight, "R"},
        {kCornerAll & ~kCornerTopLeft, "Low-TL"}, {kCornerAll & ~kCornerTopRight, "Low-TR"},
        {kCornerAll & ~kCornerBottomLeft, "Low-BL"}, {kCornerAll & ~kCornerBottomRight, "Low-BR"},
    }};
    int twoWay = 0;
    for (const Water& other : waters) {
        for (const auto& [mask, maskName] : kMasks) {
            for (int variation = 1; variation <= 9; ++variation) {
                char path[128];
                std::snprintf(path, sizeof(path), "sections/BlendTiles/Shared/Blend-WaterGreenLush-%s-%02d.sct", maskName, variation);
                const HpiFile* file = archive.find(path);
                if (file == nullptr) {
                    if (variation == 1) {
                        throw std::runtime_error(std::string(path) + " is missing");
                    }
                    break;
                }
                const SectionStamp shape = waterShapeOf(archive, path);
                const Ground shapeGround = groundOf(shape);
                char name[96];
                std::snprintf(name, sizeof(name), "Blend-WaterWWorld%s-%s-%02d", other.word.c_str(), maskName, variation);
                std::vector<std::uint8_t> pixels(kSize * kSize);
                for (std::size_t at = 0; at < pixels.size(); ++at) {
                    // GreenWorld's water is bright blue and Lush's dark: the Lush pixels mark WaterWorld's water.
                    pixels[at] = kTaPalette[shapeGround.pixels[at]][2] < 155 ? water.pixels[at] : other.ground.pixels[at];
                }
                std::vector<std::uint8_t> heights(shape.heights.size());
                for (std::size_t at = 0; at < heights.size(); ++at) {
                    const double share = std::clamp(shape.heights[at] / 27.0, 0.0, 1.0);
                    heights[at] = static_cast<std::uint8_t>(std::lround(share * water.heights[at] + (1.0 - share) * other.ground.heights[at]));
                }
                files.push_back(HpiWriteFile{std::string("sections/BlendTiles/Shared/") + name + ".sct", writeSectionStamp(stampOf(pixels, heights))});
                writePreview(previews, name, pixels);
                ++twoWay;
            }
        }
    }
    std::printf("WaterWorld Base-0, %d two-way pieces into %zu waters\n", twoWay, waters.size());
    writeHpiArchive(outPath, std::move(files));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--waterworld") {
        if (argc < 5) {
            std::fprintf(stderr, "Usage: %s --waterworld <GE-Favorites-RandomMapGeneratorTiles.hpi> <WaterWorld-Greenworld.hpi> <out.hpi> [preview dir]\n", argv[0]);
            return 2;
        }
        try {
            return makeWaterWorld(argv[2], argv[3], argv[4], argc > 5 ? argv[5] : "");
        } catch (const std::exception& error) {
            std::fprintf(stderr, "%s\n", error.what());
            return 1;
        }
    }
    if (argc > 1 && std::string(argv[1]) == "--metal2") {
        if (argc < 5) {
            std::fprintf(stderr, "Usage: %s --metal2 <GE-Favorites-RandomMapGeneratorTiles.hpi> <Metal_v14.hpi> <out.hpi> [preview dir]\n", argv[0]);
            return 2;
        }
        try {
            return makeMetal2(argv[2], argv[3], argv[4], argc > 5 ? argv[5] : "");
        } catch (const std::exception& error) {
            std::fprintf(stderr, "%s\n", error.what());
            return 1;
        }
    }
    if (argc > 1 && std::string(argv[1]) == "--snowy") {
        if (argc < 5) {
            std::fprintf(stderr, "Usage: %s --snowy <GE-Favorites-RandomMapGeneratorTiles.hpi> <Snowy-Evergreen.hpi> <out.hpi> [preview dir]\n", argv[0]);
            return 2;
        }
        try {
            return makeSnowy(argv[2], argv[3], argv[4], argc > 5 ? argv[5] : "");
        } catch (const std::exception& error) {
            std::fprintf(stderr, "%s\n", error.what());
            return 1;
        }
    }
    // Evergreen: --evergreen <favorites.hpi> <out.hpi> [preview dir]. Its Base-85 is already in the favorites
    // (galaxy_add_base_tile), and it blends into the same lands as Quagmire and into Quagmire itself.
    // Evergreen's coasts where both grasses meet the water: --evergreen-coasts <favorites.hpi> <out.hpi>.
    const bool coastMix = argc > 1 && std::string(argv[1]) == "--evergreen-coasts";
    const bool evergreen = argc > 1 && (std::string(argv[1]) == "--evergreen" || coastMix);
    if (evergreen) {
        ++argv;
        --argc;
    }
    if (argc < (evergreen ? 3 : 4)) {
        std::fprintf(stderr, "Usage: %s <GE-Favorites-RandomMapGeneratorTiles.hpi> <Quagmire-2.hpi> <out.hpi> [preview dir]\n"
                             "       %s --evergreen <GE-Favorites-RandomMapGeneratorTiles.hpi> <out.hpi> [preview dir]\n", argv[0], argv[0]);
        return 2;
    }
    const char* outPath = evergreen ? argv[2] : argv[3];
    try {
        const HpiArchive archive = HpiArchive::open(argv[1]);
        const HpiArchive quagmireArchive = HpiArchive::open(evergreen ? argv[1] : argv[2]);
        const std::string previews = argc > (evergreen ? 3 : 4) ? argv[evergreen ? 3 : 4] : "";
        const auto load = [&](const HpiArchive& from, const std::string& path) {
            const HpiFile* file = from.find(path);
            if (file == nullptr) {
                throw std::runtime_error(path + " is missing");
            }
            return loadSectionStamp(from.extract(*file));
        };

        // Quagmire Base-85: Flat5, ten lower. Evergreen's is in the favorites already.
        SectionStamp base = evergreen ? load(archive, "sections/BaseTiles/Evergreen/Base-85.sct") : load(quagmireArchive, "sections/Quagmire/Flats/Flat5.sct");
        if (!evergreen) {
            for (std::uint8_t& height : base.heights) {
                height = static_cast<std::uint8_t>(std::max(0, height - 10));
            }
            moveToSeaLevel50(base);
        }
        base.minimap.clear();
        // The land whose blends are made: Quagmire, or Evergreen.
        const Ground quagmire = groundOf(base);
        const char* const mainWord = evergreen ? "Ever" : "Quag";

        // The lands Quagmire blends into, by the word the Tile Brush names them with, and the flat ground
        // the brush lays for each: GreenWorld's 16 x 16 brush stroke, and every other land's base.
        struct Land {
            const char* word;
            int height;
            std::string path;
            Ground ground;
        };
        std::vector<Land> lands = {
            {"Green", 85, "sections/BaseTileBrushStrokes/GreenWorld/Base-85-16x16-01.sct", {}},
            {"Mars", 85, "sections/BaseTiles/Mars/Base-85.sct", {}},
            {"Acid", 85, "sections/BaseTiles/Acid/Base-85.sct", {}},
            {"Crystal", 85, "sections/BaseTiles/Crystal/Base-85.sct", {}},
            {"Ice", 85, "sections/BaseTiles/Ice/Base-85.sct", {}},
            {"Metal", 85, "sections/BaseTiles/Metal/Base-85.sct", {}},
        };
        if (evergreen) {
            // Evergreen also meets Quagmire, Lava, Archipelago, Lush and Desert ground, and its other grass.
            lands.push_back(Land{"Quag", 85, "sections/BaseTiles/Quagmire/Base-85.sct", {}});
            lands.push_back(Land{"Lava", 86, "sections/BaseTiles/Lava/Base-86.sct", {}});
            lands.push_back(Land{"Archi", 78, "sections/BaseTiles/Archipelago/Base-78.sct", {}});
            lands.push_back(Land{"Lush", 77, "sections/BaseTiles/Lush/Base-77.sct", {}});
            lands.push_back(Land{"Desert", 80, "sections/BaseTiles/Desert/Base-80.sct", {}});
            lands.push_back(Land{"Ever2", 85, "sections/BaseTiles/Evergreen2/Base-85.sct", {}});
        }
        for (Land& land : lands) {
            land.ground = groundOf(load(archive, land.path));
        }
        const Ground& green = lands[0].ground;
        const Ground& mars = lands[1].ground;

        // The shapes, from Blend-GreenMars: each mask's variations, marking Mars.
        static const std::array<std::pair<int, const char*>, 12> kMasks = {{
            {kCornerTopLeft, "TL"}, {kCornerTopRight, "TR"}, {kCornerBottomLeft, "BL"}, {kCornerBottomRight, "BR"},
            {kCornerTopLeft | kCornerTopRight, "T"}, {kCornerBottomLeft | kCornerBottomRight, "B"},
            {kCornerTopLeft | kCornerBottomLeft, "L"}, {kCornerTopRight | kCornerBottomRight, "R"},
            {kCornerAll & ~kCornerTopLeft, "Low-TL"}, {kCornerAll & ~kCornerTopRight, "Low-TR"},
            {kCornerAll & ~kCornerBottomLeft, "Low-BL"}, {kCornerAll & ~kCornerBottomRight, "Low-BR"},
        }};
        std::map<int, std::vector<std::vector<float>>> shapes;
        for (const auto& [mask, name] : kMasks) {
            for (int variation = 1; variation <= 9; ++variation) {
                char path[128];
                std::snprintf(path, sizeof(path), "sections/BlendTiles/Shared/Blend-GreenMars-%s-%02d.sct", name, variation);
                const HpiFile* file = archive.find(path);
                if (file == nullptr) {
                    continue;
                }
                shapes[mask].push_back(shapeOf(groundOf(loadSectionStamp(archive.extract(*file))), mars, green));
            }
            if (shapes[mask].empty()) {
                throw std::runtime_error(std::string("Blend-GreenMars-") + name + " is missing");
            }
        }

        if (coastMix) {
            // Base-85-1's coast pieces and Base-85-2's are the same rocks and water with each grass: every piece in
            // CoastTiles/Evergreen has a twin in CoastTiles/Evergreen2 with the same heights. A cell where the water
            // meets both grasses takes its picture from the twins, Base-85-1's where the Base-85-1 grass lies and
            // Base-85-2's elsewhere, with the grass boundary of the flat Blend-EverEver2 pieces: it crosses an edge
            // between the two grasses at its middle, and an edge between a grass and the water keeps that grass.
            const std::string folder = "sections/CoastalCliff/Evergreen-Mix/";
            std::vector<HpiWriteFile> out;
            for (const HpiFile& file : archive.files()) {
                if (!lowered(file.path).starts_with(lowered(folder))) {
                    out.push_back(HpiWriteFile{file.path, archive.extract(file)});
                }
            }
            const auto variationsOf = [&](const std::string& world, std::string_view shape) {
                std::vector<SectionStamp> found;
                for (int number = 1; number <= 20; ++number) {
                    char path[160];
                    std::snprintf(path, sizeof(path), "sections/CoastTiles/%s/%s-%02d.sct", world.c_str(), std::string(shape).c_str(), number);
                    if (const HpiFile* file = archive.find(path); file != nullptr) {
                        found.push_back(loadSectionStamp(archive.extract(*file)));
                    }
                }
                return found;
            };
            int made = 0;
            for (int land = 1; land < kCornerAll; ++land) {
                const std::string_view shape = coastPieceName(land);
                if (shape.empty() || cornerCount(land) < 2) {
                    continue;
                }
                const std::vector<SectionStamp> firsts = variationsOf("Evergreen", shape);
                const std::vector<SectionStamp> seconds = variationsOf("Evergreen2", shape);
                if (firsts.empty() || firsts.size() != seconds.size()) {
                    throw std::runtime_error(std::string(shape) + " has no matching Evergreen and Evergreen2 coast pieces");
                }
                // Each Base-85-1 piece's twin: the Base-85-2 piece with the most heights in common.
                std::vector<std::size_t> twin(firsts.size());
                for (std::size_t i = 0; i < firsts.size(); ++i) {
                    int bestSame = -1;
                    for (std::size_t j = 0; j < seconds.size(); ++j) {
                        int same = 0;
                        for (std::size_t at = 0; at < firsts[i].heights.size() && at < seconds[j].heights.size(); ++at) {
                            same += firsts[i].heights[at] == seconds[j].heights[at] ? 1 : 0;
                        }
                        if (same > bestSame) {
                            bestSame = same;
                            twin[i] = j;
                        }
                    }
                    if (bestSame < static_cast<int>(firsts[i].heights.size()) * 9 / 10) {
                        throw std::runtime_error(std::string(shape) + " has a Base-85-1 piece with no Base-85-2 twin");
                    }
                }
                // Every way of giving the land corners both grasses. second marks the Base-85-2 corners.
                for (int second = 1; second < kCornerAll; ++second) {
                    if ((second & ~land) != 0 || second == land) {
                        continue;
                    }
                    // Each corner's grass for the boundary: a water corner takes the grass of the land beside it,
                    // or, where the land on its two sides differs, the grass across from it.
                    std::array<bool, 4> isSecond{};
                    for (int corner = 0; corner < 4; ++corner) {
                        isSecond[static_cast<std::size_t>(corner)] = (second & (1 << corner)) != 0;
                    }
                    for (int corner = 0; corner < 4; ++corner) {
                        if ((land & (1 << corner)) != 0) {
                            continue;
                        }
                        const int across = 3 - corner;
                        const int sideA = corner ^ 1;
                        const int sideB = corner ^ 2;
                        const bool landA = (land & (1 << sideA)) != 0;
                        const bool landB = (land & (1 << sideB)) != 0;
                        const auto grass = [&](int c) { return (second & (1 << c)) != 0; };
                        isSecond[static_cast<std::size_t>(corner)] = landA && landB && grass(sideA) == grass(sideB) ? grass(sideA)
                            : landA && !landB ? grass(sideA)
                            : landB && !landA ? grass(sideB)
                            : grass(across);
                    }
                    int firstMask = 0;
                    for (int corner = 0; corner < 4; ++corner) {
                        firstMask |= isSecond[static_cast<std::size_t>(corner)] ? 0 : (1 << corner);
                    }
                    const std::vector<std::vector<float>>& variations = shapes.at(firstMask);
                    for (std::size_t i = 0; i < firsts.size(); ++i) {
                        const Ground first = groundOf(firsts[i]);
                        const Ground other = groundOf(seconds[twin[i]]);
                        char name[128];
                        std::snprintf(name, sizeof(name), "%s-Ever2-%s-%02d", std::string(shape).c_str(), std::string(cornerRegion(second)).c_str(), static_cast<int>(i + 1));
                        const std::uint32_t seed = seedOf(name);
                        const std::vector<float>& blendShape = variations[i % variations.size()];
                        std::vector<std::uint8_t> pixels(kSize * kSize);
                        for (int y = 0; y < kSize; ++y) {
                            for (int x = 0; x < kSize; ++x) {
                                const std::size_t at = static_cast<std::size_t>(y * kSize + x);
                                const float fade = edgeFade(x, y);
                                const float share = fade * blendShape[at] + (1 - fade) * cornerShare(firstMask, x, y);
                                pixels[at] = noiseAt(x, y, seed) < edge(share) ? first.pixels[at] : other.pixels[at];
                            }
                        }
                        out.push_back(HpiWriteFile{folder + name + ".sct", writeSectionStamp(stampOf(pixels, firsts[i].heights))});
                        writePreview(previews, name, pixels);
                        ++made;
                    }
                }
            }
            std::printf("%d Evergreen coast pieces with both grasses\n", made);
            writeHpiArchive(outPath, std::move(out));
            return 0;
        }

        // Every other file is kept, and Quagmire's own files from an earlier run are made again.
        std::vector<HpiWriteFile> files;
        for (const HpiFile& file : archive.files()) {
            const std::string path = lowered(file.path);
            const std::string leaf = path.substr(path.rfind('/') + 1);
            // Evergreen's blends, Blend-EverQuag among them, belong to the Evergreen run alone.
            const bool blend = path.find("/blendtiles/") != std::string::npos;
            // SnowyEvergreen's blends, Blend-SnowEver and Blend-SnowQuag among them, belong to the --snowy run.
            const bool snowy = leaf.find("snow") != std::string::npos;
            // Metal2's water blends, Blend-WaterMetal2Ever and Blend-WaterMetal2Quag among them, belong to the --metal2 run.
            // WaterWorld's water blends, Blend-WaterWWorldEver and Blend-WaterWWorldQuag among them, belong to the --waterworld run.
            const bool metal2 = leaf.find("metal2") != std::string::npos || leaf.find("wworld") != std::string::npos;
            const bool ours = evergreen ? blend && !snowy && !metal2 && leaf.find("ever") != std::string::npos
                : path.starts_with("sections/basetiles/quagmire/") || path.starts_with("sections/basetilebrushstrokes/quagmire/")
                    || path.starts_with("sections/coasttiles/quagmire/")
                    || (blend && !snowy && !metal2 && leaf.find("quag") != std::string::npos && leaf.find("ever") == std::string::npos);
            if (!ours) {
                files.push_back(HpiWriteFile{file.path, archive.extract(file)});
            }
        }
        if (!evergreen) {
        files.push_back(HpiWriteFile{"sections/BaseTiles/Quagmire/Base-85.sct", writeSectionStamp(base)});

        // Base-0 and its strokes.
        for (int flat = 1; flat <= 4; ++flat) {
            SectionStamp water = load(quagmireArchive, "sections/Quagmire/Flats/Flat" + std::to_string(flat) + ".sct");
            moveToSeaLevel50(water);
            water.minimap.clear();
            const std::vector<std::uint8_t> bytes = writeSectionStamp(water);
            if (flat == 1) {
                files.push_back(HpiWriteFile{"sections/BaseTiles/Quagmire/Base-0.sct", bytes});
            }
            char stroke[96];
            std::snprintf(stroke, sizeof(stroke), "sections/BaseTileBrushStrokes/Quagmire/Base-0-16x16-%02d.sct", flat);
            files.push_back(HpiWriteFile{stroke, bytes});
        }

        // The coasts: each corner is land when the ground there stands above halfway to Base-85.
        std::map<std::string, int> coastCount;
        for (int number = 1; number <= 24; ++number) {
            SectionStamp coast = load(quagmireArchive, "sections/Quagmire/Coast/Coast" + std::to_string(number) + ".sct");
            for (std::uint8_t& height : coast.heights) {
                height = static_cast<std::uint8_t>(std::max(0, height - 10));
            }
            coast.minimap.clear();
            const int side = coast.tileWidth * 2;
            int mask = 0;
            for (int corner = 0; corner < 4; ++corner) {
                double sum = 0;
                for (int dy = 0; dy < 3; ++dy) {
                    for (int dx = 0; dx < 3; ++dx) {
                        const int hx = (corner & 1) != 0 ? side - 1 - dx : dx;
                        const int hy = (corner & 2) != 0 ? side - 1 - dy : dy;
                        sum += coast.heights[static_cast<std::size_t>(hy * side + hx)];
                    }
                }
                mask |= sum / 9 > 42.5 ? (1 << corner) : 0;
            }
            const std::string piece(coastPieceName(mask));
            if (piece.empty()) {
                throw std::runtime_error("Coast" + std::to_string(number) + " has no coast shape: corners " + std::to_string(mask));
            }
            char name[96];
            std::snprintf(name, sizeof(name), "%s-%02d", piece.c_str(), ++coastCount[piece]);
            std::printf("Coast%d is %s\n", number, name);
            moveToSeaLevel50(coast);
            files.push_back(HpiWriteFile{std::string("sections/CoastTiles/Quagmire/") + name + ".sct", writeSectionStamp(coast)});
            writePreview(previews, name, groundOf(coast).pixels);
        }
        if (coastCount.size() != 12) {
            throw std::runtime_error("The coasts cover " + std::to_string(coastCount.size()) + " of the 12 shapes");
        }
        }

        // 2-way: Quagmire where the shape marks, the other land elsewhere. Quagmire Base-85 blends into
        // the lands' Base-85 as Blend-Quag<land>, and Quagmire Base-0 into their water as Blend-WaterQuag<land>.
        int twoWay = 0;
        const auto blendInto = [&](const Ground& quagmire, const std::vector<Land>& lands, const char* prefix) {
        for (const Land& land : lands) {
            for (const auto& [mask, maskName] : kMasks) {
                const std::vector<std::vector<float>>& variations = shapes[mask];
                for (std::size_t variation = 0; variation < variations.size(); ++variation) {
                    char name[96];
                    std::snprintf(name, sizeof(name), "Blend-%s%s-%s-%02d", prefix, land.word, maskName, static_cast<int>(variation + 1));
                    const std::uint32_t seed = seedOf(name);
                    const std::vector<float>& shape = variations[variation];
                    std::vector<std::uint8_t> pixels(kSize * kSize);
                    std::vector<float> isQuagmire(kSize * kSize);
                    for (int y = 0; y < kSize; ++y) {
                        for (int x = 0; x < kSize; ++x) {
                            const std::size_t at = static_cast<std::size_t>(y * kSize + x);
                            const float fade = edgeFade(x, y);
                            const float share = fade * shape[at] + (1 - fade) * cornerShare(mask, x, y);
                            const bool marked = noiseAt(x, y, seed) < edge(share);
                            pixels[at] = marked ? quagmire.pixels[at] : land.ground.pixels[at];
                            isQuagmire[at] = share;
                        }
                    }
                    std::vector<float> isOther(kSize * kSize);
                    for (std::size_t at = 0; at < isOther.size(); ++at) {
                        isOther[at] = 1.0f - isQuagmire[at];
                    }
                    SectionStamp piece = stampOf(pixels, mixedHeights({&quagmire, &land.ground}, {isQuagmire, isOther}));
                    files.push_back(HpiWriteFile{std::string("sections/BlendTiles/Shared/") + name + ".sct", writeSectionStamp(piece)});
                    writePreview(previews, name, pixels);
                    ++twoWay;
                }
            }
        }
        };
        blendInto(quagmire, lands, mainWord);

        // The waters: GreenWorld's for the blue water it shares with Ice and Metal, Desert's for the water
        // Archipelago shares, and Lush's Base-27, so its pieces rise from 0 to 27. Evergreen water also
        // fades into Quagmire's.
        std::vector<Land> waters = {
            {"Green", 0, "sections/BaseTileBrushStrokes/GreenWorld/Base-0-16x16-01.sct", {}},
            {"Desert", 0, "sections/BaseTiles/Desert/Base-0.sct", {}},
            {"Mars", 0, "sections/BaseTiles/Mars/Base-0.sct", {}},
            {"Crystal", 0, "sections/BaseTiles/Crystal/Base-0.sct", {}},
            {"Acid", 0, "sections/BaseTiles/Acid/Base-0.sct", {}},
            {"Lush", 27, "sections/BaseTiles/Lush/Base-27.sct", {}},
        };
        if (evergreen) {
            waters.push_back(Land{"Quag", 0, "sections/BaseTiles/Quagmire/Base-0.sct", {}});
        }
        for (Land& water : waters) {
            water.ground = groundOf(load(archive, water.path));
        }
        // The waters fade into each other with the fine dither of the GreenWorld and Lush water pieces, not
        // the patches of the land blends: each Quagmire or Evergreen water piece takes the pixels
        // Blend-WaterGreenLush gives its marked Lush water, and the other water's pixels everywhere else. Its
        // heights follow that piece's rise from 0 to 27, which is how far each place is from the one water
        // to the other.
        const Ground mainWater = evergreen ? groundOf(load(archive, "sections/BaseTiles/Evergreen/Base-0.sct"))
                                           : [&] {
                                                 SectionStamp flat = load(quagmireArchive, "sections/Quagmire/Flats/Flat1.sct");
                                                 moveToSeaLevel50(flat);
                                                 return groundOf(flat);
                                             }();
        for (const Land& water : waters) {
            for (const auto& [mask, maskName] : kMasks) {
                for (int variation = 1; variation <= 9; ++variation) {
                    char templatePath[128];
                    std::snprintf(templatePath, sizeof(templatePath), "sections/BlendTiles/Shared/Blend-WaterGreenLush-%s-%02d.sct", maskName, variation);
                    const HpiFile* file = archive.find(templatePath);
                    if (file == nullptr) {
                        if (variation == 1) {
                            throw std::runtime_error(std::string(templatePath) + " is missing");
                        }
                        break;
                    }
                    const SectionStamp shape = waterShapeOf(archive, templatePath);
                    const Ground shapeGround = groundOf(shape);
                    char name[96];
                    std::snprintf(name, sizeof(name), "Blend-Water%s%s-%s-%02d", mainWord, water.word, maskName, variation);
                    std::vector<std::uint8_t> pixels(kSize * kSize);
                    for (std::size_t at = 0; at < pixels.size(); ++at) {
                        // GreenWorld's water is bright blue and Lush's dark: the Lush pixels mark the main water.
                        const bool marked = kTaPalette[shapeGround.pixels[at]][2] < 155;
                        pixels[at] = marked ? mainWater.pixels[at] : water.ground.pixels[at];
                    }
                    std::vector<std::uint8_t> heights(shape.heights.size());
                    for (std::size_t at = 0; at < heights.size(); ++at) {
                        const double share = std::clamp(shape.heights[at] / 27.0, 0.0, 1.0);
                        heights[at] = static_cast<std::uint8_t>(std::lround(share * mainWater.heights[at] + (1.0 - share) * water.ground.heights[at]));
                    }
                    SectionStamp piece = stampOf(pixels, heights);
                    files.push_back(HpiWriteFile{std::string("sections/BlendTiles/Shared/") + name + ".sct", writeSectionStamp(piece)});
                    writePreview(previews, name, pixels);
                    ++twoWay;
                }
            }
        }

        // 3-way: one land along a side, the other two in the far corners. Names come from the brush.
        int threeWay = 0;
        static constexpr std::array<std::pair<int, int>, 4> kSides = {{
            {kCornerTopLeft | kCornerTopRight, kCornerBottomLeft}, {kCornerBottomLeft | kCornerBottomRight, kCornerTopLeft},
            {kCornerTopLeft | kCornerBottomLeft, kCornerTopRight}, {kCornerTopRight | kCornerBottomRight, kCornerTopLeft},
        }};
        std::set<std::string> written;
        const auto threeWayFor = [&](const Ground& mainGround, const char* word, const std::vector<Land>& partners) {
        for (std::size_t first = 0; first < partners.size(); ++first) {
            for (std::size_t second = first + 1; second < partners.size(); ++second) {
                // The three lands from lowest to highest, as the brush keeps its paints.
                struct Member {
                    const char* word;
                    int height;
                    const Ground* ground;
                };
                std::array<Member, 3> members = {{{word, 85, &mainGround},
                    {partners[first].word, partners[first].height, &partners[first].ground},
                    {partners[second].word, partners[second].height, &partners[second].ground}}};
                std::stable_sort(members.begin(), members.end(), [](const Member& a, const Member& b) { return a.height < b.height; });
                const std::array<const Ground*, 3> grounds = {members[0].ground, members[1].ground, members[2].ground};
                const BrushGraph graph({members[0].height, members[1].height, members[2].height}, {members[0].word, members[1].word, members[2].word});
                // Two lands that never share a cell, such as Lava and Desert, need no three-way piece.
                if (graph.style(0, 1) == TransitionStyle::None || graph.style(0, 2) == TransitionStyle::None || graph.style(1, 2) == TransitionStyle::None) {
                    continue;
                }
                for (int fill = 0; fill < 3; ++fill) {
                    for (const auto& [sideMask, firstFarCorner] : kSides) {
                        for (int swap = 0; swap < 2; ++swap) {
                            const int nearLand = (fill + 1 + swap) % 3;
                            const int farLand = (fill + 2 - swap) % 3;
                            // The two far corners: the one firstFarCorner names takes nearLand.
                            std::array<int, 4> corners{};
                            for (int corner = 0; corner < 4; ++corner) {
                                const int bit = 1 << corner;
                                corners[static_cast<std::size_t>(corner)] = (sideMask & bit) != 0 ? fill : (bit == firstFarCorner ? nearLand : farLand);
                            }
                            const std::string name = brushPieceName(graph, corners);
                            if (name.rfind("Blend-Tri-", 0) != 0) {
                                throw std::runtime_error(std::string("The brush has no three-way name for a ") + word + " set: '" + name + "'");
                            }
                            // The side's shape, and the shape that splits the far side: the left-hand or top
                            // corner's land marked.
                            const bool across = sideMask == (kCornerTopLeft | kCornerTopRight) || sideMask == (kCornerBottomLeft | kCornerBottomRight);
                            const std::vector<float>& sideShape = shapes[sideMask].front();
                            const std::vector<float>& splitShape = shapes[across ? (kCornerTopLeft | kCornerBottomLeft) : (kCornerTopLeft | kCornerTopRight)].front();
                            const int splitFirstLand = corners[static_cast<std::size_t>(across ? (sideMask == (kCornerTopLeft | kCornerTopRight) ? 2 : 0)
                                                                                                : (sideMask == (kCornerTopLeft | kCornerBottomLeft) ? 1 : 0))];
                            const int splitOtherLand = splitFirstLand == nearLand ? farLand : nearLand;
                            const std::uint32_t seed = seedOf(name);
                            std::vector<std::uint8_t> pixels(kSize * kSize);
                            std::array<std::vector<float>, 3> weights;
                            for (std::vector<float>& weight : weights) {
                                weight.assign(kSize * kSize, 0.0f);
                            }
                            for (int y = 0; y < kSize; ++y) {
                                for (int x = 0; x < kSize; ++x) {
                                    const std::size_t at = static_cast<std::size_t>(y * kSize + x);
                                    // Each land's share: the shapes inside, its corners near the edges.
                                    const float fade = edgeFade(x, y);
                                    const auto cornersOf = [&](int which) {
                                        int landMask = 0;
                                        for (int corner = 0; corner < 4; ++corner) {
                                            landMask |= corners[static_cast<std::size_t>(corner)] == which ? (1 << corner) : 0;
                                        }
                                        return cornerShare(landMask, x, y);
                                    };
                                    const float fillShare = fade * sideShape[at] + (1 - fade) * cornersOf(fill);
                                    const float firstShare = fade * (1.0f - sideShape[at]) * splitShape[at] + (1 - fade) * cornersOf(splitFirstLand);
                                    const float otherShare = fade * (1.0f - sideShape[at]) * (1.0f - splitShape[at]) + (1 - fade) * cornersOf(splitOtherLand);
                                    const float rest = firstShare + otherShare;
                                    int land = splitOtherLand;
                                    if (noiseAt(x, y, seed) < edge(fillShare)) {
                                        land = fill;
                                    } else if (rest > 0 && noiseAt(x, y, seed ^ 0x5bd1e995u) < edge(firstShare / rest)) {
                                        land = splitFirstLand;
                                    }
                                    pixels[at] = grounds[static_cast<std::size_t>(land)]->pixels[at];
                                    weights[static_cast<std::size_t>(fill)][at] = fillShare;
                                    weights[static_cast<std::size_t>(splitFirstLand)][at] = firstShare;
                                    weights[static_cast<std::size_t>(splitOtherLand)][at] = otherShare;
                                }
                            }
                            SectionStamp piece = stampOf(pixels, mixedHeights({grounds[0], grounds[1], grounds[2]}, {weights[0], weights[1], weights[2]}));
                            if (!written.insert(name).second) {
                                throw std::runtime_error("Two three-way pieces are both named " + name);
                            }
                            files.push_back(HpiWriteFile{"sections/BlendTiles/3-Way/" + name + "-01.sct", writeSectionStamp(piece)});
                            writePreview(previews, name + "-01", pixels);
                            ++threeWay;
                        }
                    }
                }
            }
        }
        };
        threeWayFor(quagmire, mainWord, lands);
        if (evergreen) {
            // Evergreen's second grass, Base-85-2. Its pieces with Base-85-1 are Base-85-1's, made above.
            const Ground second = groundOf(load(archive, "sections/BaseTiles/Evergreen2/Base-85.sct"));
            std::vector<Land> partners;
            for (const Land& land : lands) {
                if (std::string_view(land.word) != "Ever2") {
                    partners.push_back(land);
                }
            }
            blendInto(second, partners, "Ever2");
            threeWayFor(second, "Ever2", partners);
        }
        std::printf("%s Base-85, %d two-way pieces and %d three-way pieces\n", evergreen ? "Evergreen" : "Quagmire", twoWay, threeWay);
        writeHpiArchive(outPath, std::move(files));
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
