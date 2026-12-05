#include "core/ArchiveDocument.hpp"
#include "core/BlendColours.hpp"
#include "core/AutoMetal.hpp"
#include "core/BrushStrokes.hpp"
#include "core/HeightShift.hpp"
#include "core/DocumentNames.hpp"
#include "core/RandomMap.hpp"
#include "core/PieceFolders.hpp"
#include "format/StreamIO.hpp"
#include "core/RmsScript.hpp"
#include "core/EditorSettings.hpp"
#include "core/I18n.hpp"
#include "core/FavoritesArchive.hpp"
#include "core/OrbitCamera.hpp"
#include "core/PieceScaler.hpp"
#include "core/RiverBrush.hpp"
#include "core/MetalBridge.hpp"
#include "core/SlopeBrush.hpp"
#include "core/TextPreview.hpp"
#include "core/TilesetLibrary.hpp"
#include "core/TouchpadPan.hpp"
#include "core/UpdateCheck.hpp"
#include "core/Version.hpp"
#include "format/BmpImage.hpp"
#include "format/GafImage.hpp"
#include "format/HpiArchive.hpp"
#include "format/MapFile.hpp"
#include "format/PcxImage.hpp"
#include "format/SctSection.hpp"
#include "format/TaPalette.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <random>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <iostream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

struct IndexedBmp {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> pixels;
};

IndexedBmp readBmp8(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    expect(static_cast<bool>(in), "open " + path.string());
    std::vector<std::uint8_t> file(std::istreambuf_iterator<char>(in), {});
    const auto u16 = [&](std::size_t offset) {
        return static_cast<int>(file[offset] | (file[offset + 1] << 8));
    };
    const auto u32 = [&](std::size_t offset) {
        return static_cast<int>(file[offset] | (file[offset + 1] << 8) | (file[offset + 2] << 16) | (file[offset + 3] << 24));
    };
    const int pixelOffset = u32(10);
    const int width = u32(18);
    const int height = u32(22);
    const int bpp = u16(28);
    expect(bpp == 8, path.string() + " is not an 8-bit BMP");
    const int stride = (width + 3) & ~3;
    IndexedBmp bmp;
    bmp.width = width;
    bmp.height = height;
    bmp.pixels.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y) {
        const int fileRow = height - 1 - y;
        const std::uint8_t* src = file.data() + pixelOffset + static_cast<std::size_t>(fileRow) * static_cast<std::size_t>(stride);
        std::uint8_t* dst = bmp.pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        std::copy(src, src + width, dst);
    }
    return bmp;
}

void expectMatchesBmp(const galaxy::LoadedMap& map, const std::filesystem::path& bmpPath) {
    const IndexedBmp bmp = readBmp8(bmpPath);
    expect(bmp.width == map.pixelWidth() && bmp.height == map.pixelHeight(), bmpPath.string() + " size");
    if (bmp.width != map.pixelWidth() || bmp.height != map.pixelHeight()) {
        return;
    }
    int mismatches = 0;
    for (int ty = 0; ty < map.tileHeight; ++ty) {
        for (int tx = 0; tx < map.tileWidth; ++tx) {
            const std::uint16_t index = map.indices[static_cast<std::size_t>(ty * map.tileWidth + tx)];
            const std::uint8_t* tile = map.tileImages.data() + static_cast<std::size_t>(index) * 1024;
            for (int py = 0; py < 32; ++py) {
                for (int px = 0; px < 32; ++px) {
                    const int x = tx * 32 + px;
                    const int y = ty * 32 + py;
                    const std::uint8_t expected = bmp.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(bmp.width) + static_cast<std::size_t>(x)];
                    if (tile[py * 32 + px] != expected) {
                        ++mismatches;
                    }
                }
            }
        }
    }
    expect(mismatches == 0, bmpPath.filename().string() + " differs in " + std::to_string(mismatches) + " pixels");
}

std::vector<std::uint8_t> buildSct(int version, int width, int height, int tileCount, std::uint8_t heightValue, std::uint8_t color) {
    const std::uint32_t minimapAt = 28;
    const std::uint32_t tilesAt = minimapAt + 128u * 128u;
    const std::uint32_t dataAt = tilesAt + static_cast<std::uint32_t>(tileCount) * 1024u;
    const std::uint32_t attrCount = static_cast<std::uint32_t>(width) * 2u * static_cast<std::uint32_t>(height) * 2u;
    const std::uint32_t stride = version == 2 ? 8u : 4u;
    const std::uint32_t heightAt = dataAt + static_cast<std::uint32_t>(width) * static_cast<std::uint32_t>(height) * 2u;
    std::vector<std::uint8_t> bytes(heightAt + attrCount * stride, 0);
    auto writeU32 = [&](std::size_t offset, std::uint32_t value) {
        bytes[offset] = static_cast<std::uint8_t>(value & 255u);
        bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 255u);
        bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 255u);
        bytes[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 255u);
    };
    writeU32(0, static_cast<std::uint32_t>(version));
    writeU32(4, minimapAt);
    writeU32(8, static_cast<std::uint32_t>(tileCount));
    writeU32(12, tilesAt);
    writeU32(16, static_cast<std::uint32_t>(width));
    writeU32(20, static_cast<std::uint32_t>(height));
    writeU32(24, dataAt);
    std::fill(bytes.begin() + minimapAt, bytes.begin() + tilesAt, color);
    std::fill(bytes.begin() + tilesAt, bytes.begin() + dataAt, color);
    for (std::uint32_t i = 0; i < attrCount; ++i) {
        bytes[heightAt + i * stride] = heightValue;
        bytes[heightAt + i * stride + 1] = 0xAB;
    }
    return bytes;
}

galaxy::LoadedMap blankMap(int tiles, std::uint8_t fill) {
    galaxy::LoadedMap map;
    map.tileWidth = tiles;
    map.tileHeight = tiles;
    map.tileCount = 1;
    map.indices.assign(static_cast<std::size_t>(tiles * tiles), 0);
    map.tileImages.assign(1024, fill);
    map.heights.assign(static_cast<std::size_t>(tiles * 2 * tiles * 2), 0);
    map.features.push_back(galaxy::FeaturePlacement{1, 2, "Rock"});
    return map;
}

void testHeightGrid() {
    galaxy::LoadedMap map;
    map.tileWidth = 4;
    map.tileHeight = 4;
    map.seaLevel = 50;
    map.heights.assign(8 * 8, 60);
    std::vector<std::uint8_t> overlay(128 * 128 * 4);
    auto at = [&](int x, int y) {
        return overlay.data() + (static_cast<std::size_t>(y) * 128 + static_cast<std::size_t>(x)) * 4;
    };

    const auto paint = [&](int height) {
        std::fill(map.heights.begin(), map.heights.end(), static_cast<std::uint8_t>(height));
        galaxy::renderHeightGrid(map, overlay.data(), 128, 128, 128.0f, 128.0f, 0.0f, 0.0f, 1.0f, 32);
        const std::uint8_t* pixel = at(16, 16);
        return std::array<std::uint8_t, 4>{pixel[0], pixel[1], pixel[2], pixel[3]};
    };

    const auto flat = paint(60);
    const std::uint8_t* line = at(31, 16);
    const std::uint8_t* thicker = at(30, 16);
    const std::uint8_t* fill = at(29, 16);
    expect(flat[1] > flat[0] && flat[1] > flat[2], "flat ground height is green");
    expect(flat[3] > 0 && flat[3] < line[3] && thicker[3] == line[3] && fill[3] == flat[3], "height grid lines are a pixel thicker than the fill");

    // Sea level 50: deep water 0 to 39, shallow water 40 to 50, land from 51 (core/HeightShift.hpp).
    const auto navy = paint(0);
    expect(navy[0] < 20 && navy[1] < 20 && navy[2] > 60 && navy[2] < 120, "height 0 is dark navy");
    const auto royal = paint(20);
    expect(royal[2] > 200 && royal[0] > 40 && royal[1] > royal[0], "height 20 is royal blue");
    const auto sapphire = paint(39);
    expect(sapphire[2] > 160 && sapphire[2] < 210 && sapphire[0] < 40 && sapphire[1] > 60, "height 39 is sapphire");
    const auto cerulean = paint(40);
    const auto baby = paint(50);
    expect(cerulean[2] > cerulean[1] && cerulean[2] > cerulean[0], "height 40 is cerulean");
    expect(baby[0] > 120 && baby[1] > 190 && baby[2] > 220, "height 50, sea level, is baby blue");
    const auto land = paint(51);
    expect(land[1] > land[0] && land[1] > land[2] && land[2] < 80 && baby[2] > land[2] + 40, "height 51 jumps to dark green");
    const auto yellowGreen = paint(100);
    expect(yellowGreen[1] > yellowGreen[0] && yellowGreen[0] > yellowGreen[2], "height 100 is yellow-green");
    const auto yellow = paint(114);
    expect(yellow[0] > 180 && yellow[1] > 180 && yellow[2] < 80, "height 114 is yellow");
    const auto orange = paint(150);
    expect(orange[0] > orange[1] && orange[1] > orange[2], "height 150 is orange");
    const auto red = paint(194);
    expect(red[0] > red[1] && red[0] > red[2] && red[1] < 80, "height 194 is red");
    const auto violet = paint(230);
    expect(violet[2] > violet[1] && violet[0] > 100 && violet[2] > 150, "height 230 is violet");
    const auto top = paint(255);
    expect(top == violet, "heights above 230 stay violet");
}

void testSaveRoundTrip(const galaxy::LoadedMap& map, const std::filesystem::path& destination, const std::string& label);

void testMapPng() {
    auto pngMap = galaxy::createBlankMap(2, 2);
    pngMap.tileCount = 2;
    pngMap.tileImages.resize(2048, 0x64);
    std::fill(pngMap.tileImages.begin() + 1024, pngMap.tileImages.end(), static_cast<std::uint8_t>(167));
    pngMap.indices = {0, 1, 1, 0};
    const auto pngPath = std::filesystem::temp_directory_path() / "galaxy-map-export.png";
    galaxy::writeMapPng(pngMap, pngPath);
    std::ifstream pngFile(pngPath, std::ios::binary);
    expect(static_cast<bool>(pngFile), "open exported png");
    std::vector<std::uint8_t> pngBytes(std::istreambuf_iterator<char>(pngFile), {});
    expect(pngBytes.size() >= 8 && pngBytes[0] == 137 && pngBytes[1] == 80 && pngBytes[2] == 78 && pngBytes[3] == 71, "png signature");
    const auto readBe32 = [](const std::uint8_t* bytes) {
        return (static_cast<std::uint32_t>(bytes[0]) << 24) | (static_cast<std::uint32_t>(bytes[1]) << 16)
            | (static_cast<std::uint32_t>(bytes[2]) << 8) | static_cast<std::uint32_t>(bytes[3]);
    };
    std::vector<std::uint8_t> idat;
    int pngWidth = 0;
    int pngHeight = 0;
    std::size_t cursor = 8;
    while (cursor + 12 <= pngBytes.size()) {
        const std::uint32_t length = readBe32(pngBytes.data() + cursor);
        if (cursor + 12 + length > pngBytes.size()) {
            break;
        }
        const char* type = reinterpret_cast<const char*>(pngBytes.data() + cursor + 4);
        const std::uint8_t* data = pngBytes.data() + cursor + 8;
        if (std::memcmp(type, "IHDR", 4) == 0 && length >= 13) {
            pngWidth = static_cast<int>(readBe32(data));
            pngHeight = static_cast<int>(readBe32(data + 4));
            expect(data[8] == 8 && data[9] == 2 && data[10] == 0, "png is 8-bit rgb deflate");
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            idat.insert(idat.end(), data, data + length);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            break;
        }
        cursor += 12 + length;
    }
    expect(pngWidth == pngMap.pixelWidth() && pngHeight == pngMap.pixelHeight(), "png size matches the map");
    const std::size_t rawSize = static_cast<std::size_t>(pngHeight) * (1u + static_cast<std::size_t>(pngWidth) * 3u);
    std::vector<std::uint8_t> raw(rawSize);
    z_stream inflateStream = {};
    inflateStream.next_in = idat.data();
    inflateStream.avail_in = static_cast<uInt>(idat.size());
    inflateStream.next_out = raw.data();
    inflateStream.avail_out = static_cast<uInt>(raw.size());
    expect(::inflateInit(&inflateStream) == Z_OK, "png inflate starts");
    const int inflated = ::inflate(&inflateStream, Z_FINISH);
    expect(inflated == Z_STREAM_END && inflateStream.total_out == rawSize, "png pixels inflate");
    ::inflateEnd(&inflateStream);
    const auto rgba = galaxy::renderMapRgba(pngMap);
    int pngMismatches = 0;
    for (int y = 0; y < pngHeight; ++y) {
        const std::uint8_t* row = raw.data() + static_cast<std::size_t>(y) * (1u + static_cast<std::size_t>(pngWidth) * 3u);
        if (row[0] != 0) {
            ++pngMismatches;
            continue;
        }
        for (int x = 0; x < pngWidth; ++x) {
            const std::size_t rgbaAt = (static_cast<std::size_t>(y) * static_cast<std::size_t>(pngWidth) + static_cast<std::size_t>(x)) * 4;
            const std::uint8_t* pixel = row + 1 + static_cast<std::size_t>(x) * 3;
            if (pixel[0] != rgba[rgbaAt] || pixel[1] != rgba[rgbaAt + 1] || pixel[2] != rgba[rgbaAt + 2]) {
                ++pngMismatches;
            }
        }
    }
    expect(pngMismatches == 0, "png pixels match the map");
    std::error_code pngRemove;
    std::filesystem::remove(pngPath, pngRemove);
}

void testResizeMap() {
    auto map = galaxy::createBlankMap(4, 3);
    for (int y = 0; y < map.tileHeight; ++y) {
        for (int x = 0; x < map.tileWidth; ++x) {
            map.indices[static_cast<std::size_t>(y) * map.tileWidth + x] = static_cast<std::uint32_t>(y * 10 + x);
        }
    }
    for (int y = 0; y < map.heightHeight(); ++y) {
        for (int x = 0; x < map.heightWidth(); ++x) {
            map.heights[static_cast<std::size_t>(y) * map.heightWidth() + x] = static_cast<std::uint8_t>(y * 20 + x);
        }
    }
    map.featureNames.push_back("Tree");
    map.featureIndices[static_cast<std::size_t>(2) * map.heightWidth() + 1] = 0;
    map.starts.push_back(galaxy::StartPosition{1, 40, 50});
    map.starts.push_back(galaxy::StartPosition{2, 8, 8});
    const char* ota = "[GlobalHeader]\r\n{\r\nsize=1 x 1;\r\nmissionname=Keep Me;\r\n}\r\n";
    map.otaText.assign(ota, ota + std::strlen(ota));
    map.missionName = "Keep Me";

    const auto unchanged = map;
    expect(!galaxy::resizeMap(map, -4, 0, 0, 0), "a resize that leaves no tiles is refused");
    expect(map.tileWidth == unchanged.tileWidth && map.indices == unchanged.indices, "a refused resize leaves the map alone");
    expect(!galaxy::resizeMap(map, 2048, 0, 0, 0), "a resize past 2048 tiles is refused");

    expect(galaxy::resizeMap(map, 0, 0, 1, 0), "adding a tile to the top is allowed");
    expect(map.tileWidth == 4 && map.tileHeight == 4, "the top grows by one tile");
    expect(map.indices[2] == 2, "the new top row continues the old top row");
    expect(map.indices[static_cast<std::size_t>(1) * 4 + 2] == 2, "the old top row moves down one tile");
    expect(map.heights[0] == 0 && map.heights[map.heightWidth()] == 0, "the new height rows continue the old top");
    expect(map.heights[static_cast<std::size_t>(2) * map.heightWidth()] == 0, "the old top height row moves down two cells");
    expect(map.heights[static_cast<std::size_t>(2) * map.heightWidth() + 3] == 3, "a height inside the old map keeps its value");
    bool treeMoved = false;
    for (const galaxy::FeaturePlacement& feature : map.features) {
        treeMoved = treeMoved || (feature.name == "Tree" && feature.x == 1 && feature.y == 4);
    }
    expect(treeMoved, "a feature moves down with the ground");
    expect(map.featureIndices[0] == 0xFFFF && map.featureIndices[map.heightWidth()] == 0xFFFF, "new rows have no features");
    expect(map.starts.size() == 2 && map.starts[0].y == 82 && map.starts[1].y == 40, "start positions move down with the ground");
    const std::string otaText(map.otaText.begin(), map.otaText.end());
    expect(otaText.find("size=1 x 1;") != std::string::npos, "the saved size follows the new map");
    expect(otaText.find("Keep Me") != std::string::npos, "resizing leaves the mission name in place");

    expect(galaxy::resizeMap(map, 1, 0, 0, -1), "adding on the left and removing on the bottom is allowed");
    expect(map.tileWidth == 5 && map.tileHeight == 3, "left and bottom change independently");
    expect(map.indices[0] == 0, "the new left column continues the old left column");
    expect(map.indices[1] == 0 && map.indices[2] == 1, "the old left column moves right one tile");
    treeMoved = false;
    for (const galaxy::FeaturePlacement& feature : map.features) {
        treeMoved = treeMoved || (feature.name == "Tree" && feature.x == 3 && feature.y == 4);
    }
    expect(treeMoved, "a feature moves right with the ground");
    expect(map.starts.size() == 2, "both starts still fit");
    expect(map.starts[0].x == 72 && map.starts[0].y == 82, "a start moves right with the ground");

    map.starts.push_back(galaxy::StartPosition{3, 4, 10});
    expect(galaxy::resizeMap(map, -1, 0, 0, 0), "removing the new left column is allowed");
    expect(map.starts.size() == 2 && map.starts[0].player == 1 && map.starts[1].player == 2, "a start on the removed edge is deleted");
    expect(map.starts[0].x == 40, "the remaining start moves back with the ground");

    auto wide = galaxy::createBlankMap(16, 16);
    wide.otaText.assign(ota, ota + std::strlen(ota));
    expect(galaxy::resizeMap(wide, 1, 0, 0, 0), "a wide map can grow by one tile");
    const std::string wideOta(wide.otaText.begin(), wide.otaText.end());
    expect(wideOta.find("size=2 x 1;") != std::string::npos, "the saved size follows the new map");

    auto saved = galaxy::createBlankMap(4, 3);
    saved.heights[3] = 40;
    saved.featureNames.push_back("Tree");
    saved.featureIndices[1] = 0;
    saved.starts.push_back(galaxy::StartPosition{1, 40, 50});
    expect(galaxy::resizeMap(saved, 0, 1, 1, 0), "a blank map can grow for a save");
    expect(saved.heights[static_cast<std::size_t>(2) * saved.heightWidth() + 3] == 40, "a height survives the shift into the saved map");
    expect(saved.starts.size() == 1 && saved.starts[0].y == 82, "a start survives the shift into the saved map");
    testSaveRoundTrip(saved, std::filesystem::temp_directory_path() / "galaxy-resize-map-test.ufo", "resized map");
}

void testSyntheticSections() {
    for (const int version : {2, 3}) {
        const auto bytes = buildSct(version, 1, 1, 1, 40, 167);
        const galaxy::SectionStamp stamp = galaxy::loadSectionStamp(bytes);
        expect(stamp.version == version, "parsed section version");
        expect(stamp.tileWidth == 1 && stamp.tileHeight == 1 && stamp.tileCount == 1, "parsed 1x1 section");
        expect(stamp.minimap.size() == 128u * 128u && stamp.minimap.front() == 167 && stamp.minimap.back() == 167, "section minimap");
        expect(stamp.tileImages.size() == 1024 && stamp.tileImages.front() == 167 && stamp.tileImages.back() == 167, "section tile bytes");
        expect(stamp.heights.size() == 4 && stamp.heights.front() == 40 && stamp.heights.back() == 40, "section height ignores padding");

        const auto preview = galaxy::renderMinimapRgba(stamp);
        expect(preview.size() == 128u * 128u * 4, "minimap rgba size");
        expect(preview[0] == galaxy::kTaPalette[167][0] && preview[1] == galaxy::kTaPalette[167][1] && preview[2] == galaxy::kTaPalette[167][2], "minimap color");

        int width = 0;
        int height = 0;
        const auto image = galaxy::renderSectionRgba(stamp, 2048, width, height);
        expect(width == 32 && height == 32, "section image is one tile");
        expect(image[0] == galaxy::kTaPalette[167][0] && image[1] == galaxy::kTaPalette[167][1], "section image color");
        int smallW = 0;
        int smallH = 0;
        galaxy::renderSectionRgba(stamp, 16, smallW, smallH);
        expect(smallW == 16 && smallH == 16, "section image scales down");

        galaxy::LoadedMap map = blankMap(4, 100);
        galaxy::TileDeduper deduper;
        const int written = galaxy::stampSection(map, stamp, 0, 0, &deduper);
        expect(written == 1, "stamp writes one tile");
        expect(map.tileCount == 2, "stamp appends a new tile");
        expect(map.indices[0] == 1, "stamped cell uses the new tile");
        const std::vector<std::uint8_t> expected(1024, 167);
        expect(std::memcmp(map.tileImages.data() + 1024, expected.data(), 1024) == 0, "stamped tile bytes");
        expect(map.heights[0] == 40 && map.heights[1] == 40 && map.heights[8] == 40 && map.heights[9] == 40, "stamped heights");
        expect(map.heights[2] == 0, "height outside the stamp");
        expect(map.features.size() == 1 && map.features[0].name == "Rock" && map.features[0].x == 1, "stamp keeps features");
        const int again = galaxy::stampSection(map, stamp, 0, 0, &deduper);
        expect(again == 1 && map.tileCount == 2, "second stamp reuses the tile");
    }

    galaxy::LoadedMap clipped = blankMap(4, 100);
    const galaxy::SectionStamp wide = galaxy::loadSectionStamp(buildSct(3, 2, 2, 1, 40, 167));
    expect(galaxy::stampSection(clipped, wide, 3, 3, nullptr) == 1, "stamp clips to the map");
    expect(clipped.indices[15] == 1, "clipped stamp writes the inside cell");
    expect(clipped.heights[0] == 0, "clipped stamp leaves the far corner");
    expect(clipped.heights[6 * 8 + 6] == 40, "clipped stamp writes the covered height");

    galaxy::LoadedMap untouched = blankMap(4, 100);
    expect(galaxy::stampSection(untouched, galaxy::loadSectionStamp(buildSct(2, 1, 1, 1, 40, 167)), -1, 0, nullptr) == 0, "stamp off the map writes nothing");
    expect(untouched.tileCount == 1, "off-map stamp does not grow the tile pool");

    auto badIndex = buildSct(3, 1, 1, 1, 10, 4);
    badIndex[28u + 128u * 128u + 1024u] = 5;
    bool rejectedIndex = false;
    try {
        galaxy::loadSectionStamp(badIndex);
    } catch (const std::runtime_error&) {
        rejectedIndex = true;
    }
    expect(rejectedIndex, "section rejects a tile index past the pool");

    auto badVersion = buildSct(3, 1, 1, 1, 10, 4);
    badVersion[0] = 1;
    bool rejectedVersion = false;
    try {
        galaxy::loadSectionStamp(badVersion);
    } catch (const std::runtime_error&) {
        rejectedVersion = true;
    }
    expect(rejectedVersion, "section rejects an unknown version");
}

void testGreenFlat(const galaxy::TilesetLibrary& library, const galaxy::LoadedMap& grass, const std::filesystem::path& maps) {
    const galaxy::TilesetSection* found = nullptr;
    const galaxy::TilesetArchive* owner = nullptr;
    for (const galaxy::TilesetArchive& archive : library.archives()) {
        for (const galaxy::TilesetSection& section : archive.sections) {
            if (section.category == "Flat" && section.name == "GreenFlat02") {
                found = &section;
                owner = &archive;
            }
        }
    }
    expect(found != nullptr && owner != nullptr, "GreenFlat02 is catalogued");
    if (found == nullptr || owner == nullptr) {
        return;
    }
    const galaxy::HpiFile* file = owner->archive().find(found->archivePath);
    expect(file != nullptr, "GreenFlat02 can be extracted");
    if (file == nullptr) {
        return;
    }

    galaxy::SectionStamp stamp;
    try {
        stamp = galaxy::loadSectionStamp(owner->archive().extract(*file));
    } catch (const std::exception& ex) {
        expect(false, std::string("GreenFlat02: ") + ex.what());
        return;
    }
    expect(stamp.tileWidth == 8 && stamp.tileHeight == 8,
        "GreenFlat02 is " + std::to_string(stamp.tileWidth) + "x" + std::to_string(stamp.tileHeight));
    expect(stamp.tileCount == 16, "GreenFlat02 has " + std::to_string(stamp.tileCount) + " tiles");
    expect(stamp.minimap.size() == 128u * 128u, "GreenFlat02 minimap");
    const bool flatHeight = !stamp.heights.empty()
        && std::all_of(stamp.heights.begin(), stamp.heights.end(), [](std::uint8_t height) { return height == 85; });
    expect(flatHeight, "GreenFlat02 height is 85");

    if (stamp.tileCount > 0 && stamp.tileImages.size() == static_cast<std::size_t>(stamp.tileCount) * 1024) {
        for (int tile = 0; tile < stamp.tileCount; ++tile) {
            const std::uint8_t* src = stamp.tileImages.data() + static_cast<std::size_t>(tile) * 1024;
            bool match = false;
            for (int existing = 0; existing < grass.tileCount; ++existing) {
                if (std::memcmp(src, grass.tileImages.data() + static_cast<std::size_t>(existing) * 1024, 1024) == 0) {
                    match = true;
                    break;
                }
            }
            expect(match, "GreenFlat02 tile " + std::to_string(tile) + " is in the grass map");
        }
    }

    if (stamp.tileWidth > 0 && stamp.tileHeight > 0 && stamp.tileWidth <= grass.tileWidth && stamp.tileHeight <= grass.tileHeight) {
        const IndexedBmp grassBmp = readBmp8(maps / "64x64_SimpleFlatMapWithGrass.bmp");
        int mismatches = 0;
        if (grassBmp.width == grass.pixelWidth() && grassBmp.height == grass.pixelHeight()) {
            for (int ty = 0; ty < stamp.tileHeight; ++ty) {
                for (int tx = 0; tx < stamp.tileWidth; ++tx) {
                    const std::uint16_t index = stamp.indices[static_cast<std::size_t>(ty * stamp.tileWidth + tx)];
                    if (index >= static_cast<std::uint16_t>(stamp.tileCount)) {
                        ++mismatches;
                        continue;
                    }
                    const std::uint8_t* tile = stamp.tileImages.data() + static_cast<std::size_t>(index) * 1024;
                    for (int py = 0; py < 32; ++py) {
                        for (int px = 0; px < 32; ++px) {
                            const std::uint8_t expected = grassBmp.pixels[static_cast<std::size_t>(ty * 32 + py) * static_cast<std::size_t>(grassBmp.width) + static_cast<std::size_t>(tx * 32 + px)];
                            if (tile[py * 32 + px] != expected) {
                                ++mismatches;
                            }
                        }
                    }
                }
            }
        }
        expect(mismatches == 0, "GreenFlat02 differs from the grass map in " + std::to_string(mismatches) + " pixels");
    }

    auto blank = galaxy::loadMapFile(maps / "64x64_BlankMapNoTiles.ufo");
    const int before = blank.tileCount;
    const int features = static_cast<int>(blank.features.size());
    int written = 0;
    try {
        written = galaxy::stampSection(blank, stamp, 0, 0, nullptr);
    } catch (const std::exception& ex) {
        expect(false, std::string("stamp GreenFlat02: ") + ex.what());
        return;
    }
    const int overlapW = std::min(stamp.tileWidth, blank.tileWidth);
    const int overlapH = std::min(stamp.tileHeight, blank.tileHeight);
    expect(written == overlapW * overlapH, "GreenFlat02 stamp covers the overlap");
    expect(blank.tileCount > before, "GreenFlat02 stamp adds tiles");
    expect(static_cast<int>(blank.features.size()) == features, "GreenFlat02 stamp keeps map features");
    if (!stamp.indices.empty() && !blank.indices.empty()) {
        const std::uint16_t local = stamp.indices[0];
        const std::uint16_t global = blank.indices[0];
        const bool same = local < static_cast<std::uint16_t>(stamp.tileCount)
            && global < static_cast<std::uint16_t>(blank.tileCount)
            && std::memcmp(
                blank.tileImages.data() + static_cast<std::size_t>(global) * 1024,
                stamp.tileImages.data() + static_cast<std::size_t>(local) * 1024,
                1024) == 0;
        expect(same, "placed GreenFlat02 tile matches the section");
    }
    if (!stamp.heights.empty() && !blank.heights.empty()) {
        expect(blank.heights[0] == stamp.heights[0], "placed GreenFlat02 height");
    }
    if (overlapW < blank.tileWidth) {
        expect(blank.heights[static_cast<std::size_t>(overlapW * 2)] == 0, "blank height outside GreenFlat02");
    }
    const int pool = blank.tileCount;
    expect(galaxy::stampSection(blank, stamp, 0, 0, nullptr) == written, "restamping GreenFlat02 covers the same cells");
    expect(blank.tileCount == pool, "restamping GreenFlat02 reuses tile images");
}

std::uint32_t readU32(const std::uint8_t* data) {
    return static_cast<std::uint32_t>(data[0])
        | (static_cast<std::uint32_t>(data[1]) << 8)
        | (static_cast<std::uint32_t>(data[2]) << 16)
        | (static_cast<std::uint32_t>(data[3]) << 24);
}

void expectMapFields(const galaxy::LoadedMap& before, const galaxy::LoadedMap& after, const std::string& label) {
    expect(before.tileWidth == after.tileWidth && before.tileHeight == after.tileHeight, label + " size");
    expect(before.seaLevel == after.seaLevel, label + " sea level");
    expect(before.missionName == after.missionName, label + " mission name");
    expect(before.indices == after.indices, label + " tile indices");
    expect(before.tileImages == after.tileImages, label + " tile images");
    expect(before.heights == after.heights, label + " heights");
    expect(before.featureIndices == after.featureIndices, label + " feature indices");
    expect(before.featurePadding == after.featurePadding, label + " feature padding");
    expect(before.featureNames == after.featureNames, label + " feature names");
    expect(before.features.size() == after.features.size(), label + " features");
    expect(before.starts.size() == after.starts.size(), label + " start count");
    for (std::size_t i = 0; i < before.starts.size() && i < after.starts.size(); ++i) {
        expect(before.starts[i].player == after.starts[i].player
                && before.starts[i].x == after.starts[i].x
                && before.starts[i].y == after.starts[i].y,
            label + " start position");
    }
}

void testSaveRoundTrip(const galaxy::LoadedMap& map, const std::filesystem::path& destination, const std::string& label) {
    galaxy::saveMapFile(map, destination);
    const auto loaded = galaxy::loadMapFile(destination);
    expectMapFields(map, loaded, label);

    if (destination.extension() == ".ufo" || destination.extension() == ".hpi") {
        const galaxy::HpiArchive archive = galaxy::HpiArchive::open(destination);
        const std::string tntPath = "maps/" + destination.stem().string() + ".tnt";
        const galaxy::HpiFile* tntFile = archive.find(tntPath);
        expect(tntFile != nullptr, label + " archive contains " + tntPath);
        if (tntFile != nullptr) {
            const auto tnt = archive.extract(*tntFile);
            expect(tnt.size() >= 48, label + " tnt header");
            if (tnt.size() >= 48) {
                const std::uint32_t minimap = readU32(tnt.data() + 40);
                expect(minimap + 8 <= tnt.size(), label + " minimap pointer");
                if (minimap + 8 <= tnt.size()) {
                    expect(readU32(tnt.data() + minimap) == 252 && readU32(tnt.data() + minimap + 4) == 252, label + " minimap size");
                    if (minimap + 8u + 252u * 252u <= tnt.size()) {
                        // The game reads the picture from its top-left corner:
                        // the playable area fills it from there and only the
                        // right and the bottom are padding.
                        const int playWidth = std::max(1, map.pixelWidth() - 32);
                        const int playHeight = std::max(1, map.pixelHeight() - 128);
                        int shownWidth = 252;
                        int shownHeight = 252;
                        if (playWidth >= playHeight) {
                            shownHeight = std::max(1, playHeight * 252 / playWidth);
                        } else {
                            shownWidth = std::max(1, playWidth * 252 / playHeight);
                        }
                        const std::uint8_t* pixels = tnt.data() + minimap + 8;
                        bool anchored = true;
                        for (int y = 0; y < 252; ++y) {
                            for (int x = 0; x < 252; ++x) {
                                const bool outside = x >= shownWidth || y >= shownHeight;
                                if (outside && pixels[y * 252 + x] != 0x64) {
                                    anchored = false;
                                }
                            }
                        }
                        expect(anchored, label + " minimap is anchored top-left with padding right and below");
                    }
                }
            }
        }
    }

    std::error_code error;
    std::filesystem::remove(destination, error);
    auto sidecar = destination;
    sidecar.replace_extension(".ota");
    std::filesystem::remove(sidecar, error);
}

void testStampAboveMap() {
    auto bytes = buildSct(3, 1, 2, 2, 11, 10);
    const std::uint32_t tilesAt = 28u + 128u * 128u;
    std::fill(bytes.begin() + static_cast<std::ptrdiff_t>(tilesAt + 1024u), bytes.begin() + static_cast<std::ptrdiff_t>(tilesAt + 2048u), 20);
    const std::uint32_t dataAt = tilesAt + 2048u;
    bytes[dataAt + 2] = 1;
    const std::uint32_t heightAt = dataAt + 4u;
    for (int sample = 4; sample < 8; ++sample) {
        bytes[heightAt + static_cast<std::uint32_t>(sample) * 4u] = 22;
    }

    const galaxy::SectionStamp stamp = galaxy::loadSectionStamp(bytes);
    galaxy::LoadedMap map = blankMap(4, 100);
    auto change = galaxy::stampSectionChange(map, stamp, 0, -1, nullptr);
    expect(change.has_value() && change->before.width == 1 && change->before.height == 1, "a tile shifted above the map records the visible row");
    expect(map.indices[0] == 1 && map.indices[4] == 0, "the bottom half lands on the top row and the row below stays blank");
    expect(map.tileCount == 2 && map.tileImages[1024] == 20, "the clipped top tile is left out of the map");
    expect(map.heights[0] == 22 && map.heights[1] == 22 && map.heights[8] == 22 && map.heights[9] == 22, "the lower heights land on the map");
    expect(map.heights[16] == 0, "heights below the visible half stay empty");
    galaxy::revertPlacement(map, *change);
    expect(map.indices[0] == 0 && map.heights[0] == 0 && map.tileCount == 1, "undo removes the offset placement");
}

void testWideTilePool() {
    const auto vanillaPath = std::filesystem::temp_directory_path() / "galaxy-vanilla-tiles.ufo";
    galaxy::saveMapFile(galaxy::createBlankMap(2, 2), vanillaPath);
    {
        const galaxy::HpiArchive archive = galaxy::HpiArchive::open(vanillaPath);
        const galaxy::HpiFile* tntFile = archive.find("maps/galaxy-vanilla-tiles.tnt");
        expect(tntFile != nullptr, "vanilla map archive has a tnt");
        if (tntFile != nullptr) {
            const auto tnt = archive.extract(*tntFile);
            expect(readU32(tnt.data()) == galaxy::kTntVersion, "a map within 65536 tiles stays in the vanilla format");
        }
    }
    std::error_code removeError;
    std::filesystem::remove(vanillaPath, removeError);

    galaxy::LoadedMap map = galaxy::createBlankMap(1, 1);
    map.tileCount = galaxy::kVanillaTileSlots;
    map.tileImages.assign(static_cast<std::size_t>(map.tileCount) * 1024, 0);
    const auto stamp = galaxy::loadSectionStamp(buildSct(3, 1, 1, 1, 40, 167));
    auto change = galaxy::stampSectionChange(map, stamp, 0, 0, nullptr);
    expect(change.has_value(), "a stamp past the vanilla tile limit still places");
    expect(map.tileCount == galaxy::kVanillaTileSlots + 1, "the pool grows past 65536 tiles");
    expect(map.indices[0] == static_cast<std::uint32_t>(galaxy::kVanillaTileSlots), "the new tile uses the next index");
    expect(map.tileImages[static_cast<std::size_t>(galaxy::kVanillaTileSlots) * 1024] == 167, "the new tile image is stored");

    const auto widePath = std::filesystem::temp_directory_path() / "galaxy-wide-tiles.ufo";
    galaxy::saveMapFile(map, widePath);
    const galaxy::HpiArchive archive = galaxy::HpiArchive::open(widePath);
    const galaxy::HpiFile* tntFile = archive.find("maps/galaxy-wide-tiles.tnt");
    expect(tntFile != nullptr, "wide map archive has a tnt");
    if (tntFile != nullptr) {
        const auto tnt = archive.extract(*tntFile);
        expect(readU32(tnt.data()) == galaxy::kTntWideVersion, "maps past 65536 tiles use 32-bit tile indices");
        expect(readU32(tnt.data() + 24) == static_cast<std::uint32_t>(galaxy::kVanillaTileSlots + 1), "wide map stores the full tile count");
        const std::uint32_t ptrData = readU32(tnt.data() + 12);
        expect(readU32(tnt.data() + ptrData) == static_cast<std::uint32_t>(galaxy::kVanillaTileSlots), "wide map stores the new tile index");
    }
    const auto loaded = galaxy::loadMapFile(widePath);
    expect(loaded.tileCount == map.tileCount && loaded.indices[0] == map.indices[0], "wide map reloads the extra tile");
    std::filesystem::remove(widePath, removeError);

    galaxy::revertPlacement(map, *change);
    expect(map.tileCount == galaxy::kVanillaTileSlots && map.indices[0] == 0, "undo removes the tile past the vanilla limit");
}

void testTileOpacity() {
    const auto stamp = galaxy::loadSectionStamp(buildSct(3, 1, 1, 1, 40, 167));
    galaxy::LoadedMap map = blankMap(4, 100);
    auto change = galaxy::stampSectionChange(map, stamp, 0, 0, nullptr, 50);
    expect(change.has_value(), "half opacity places a tile");
    expect(map.tileCount == 2 && map.indices[0] == 1, "half opacity stores a blended tile");
    expect(map.heights[0] == 20 && map.heights[1] == 20 && map.heights[8] == 20 && map.heights[9] == 20, "half opacity blends the height");

    const int red = (static_cast<int>(galaxy::kTaPalette[100][0]) * 50 + static_cast<int>(galaxy::kTaPalette[167][0]) * 50 + 50) / 100;
    const int green = (static_cast<int>(galaxy::kTaPalette[100][1]) * 50 + static_cast<int>(galaxy::kTaPalette[167][1]) * 50 + 50) / 100;
    const int blue = (static_cast<int>(galaxy::kTaPalette[100][2]) * 50 + static_cast<int>(galaxy::kTaPalette[167][2]) * 50 + 50) / 100;
    int nearest = 0;
    int nearestDistance = 1 << 30;
    for (int index = 0; index < 256; ++index) {
        const int dr = static_cast<int>(galaxy::kTaPalette[index][0]) - red;
        const int dg = static_cast<int>(galaxy::kTaPalette[index][1]) - green;
        const int db = static_cast<int>(galaxy::kTaPalette[index][2]) - blue;
        const int distance = dr * dr + dg * dg + db * db;
        if (distance < nearestDistance) {
            nearestDistance = distance;
            nearest = index;
        }
    }
    expect(map.tileImages[1024] == static_cast<std::uint8_t>(nearest), "blended pixel uses the nearest palette color");
    expect(nearest != 100 && nearest != 167, "the half mix is a different palette color");

    const int pool = map.tileCount;
    expect(galaxy::stampSection(map, stamp, 1, 0, nullptr, 50) == 1 && map.tileCount == pool && map.indices[1] == 1, "the same mix reuses the blended tile");

    galaxy::LoadedMap faint = blankMap(2, 100);
    galaxy::LoadedMap stronger = blankMap(2, 100);
    expect(galaxy::stampSection(faint, stamp, 0, 0, nullptr, 5) == 1 && faint.heights[0] == 2, "5% opacity keeps most of the old height");
    expect(galaxy::stampSection(stronger, stamp, 0, 0, nullptr, 10) == 1 && stronger.heights[0] == 4, "10% opacity moves the height a little further");

    const auto flat = galaxy::loadSectionStamp(buildSct(3, 1, 1, 1, 85, 167));
    galaxy::LoadedMap lowered = blankMap(2, 0);
    expect(galaxy::stampSection(lowered, flat, 0, 0, nullptr, 100, -10) == 1 && lowered.heights[0] == 75, "a height offset of -10 lowers a flat 85 tile to 75");
    galaxy::LoadedMap raised = blankMap(2, 0);
    expect(galaxy::stampSection(raised, flat, 0, 0, nullptr, 100, 200) == 1 && raised.heights[0] == 255, "a height offset stops at 255");
    galaxy::LoadedMap floored = blankMap(2, 0);
    expect(galaxy::stampSection(floored, flat, 0, 0, nullptr, 100, -200) == 1 && floored.heights[0] == 0, "a height offset stops at 0");
    galaxy::LoadedMap mixed = blankMap(2, 100);
    std::fill(mixed.heights.begin(), mixed.heights.end(), static_cast<std::uint8_t>(100));
    expect(galaxy::stampSection(mixed, flat, 0, 0, nullptr, 50, -10) == 1 && mixed.heights[0] == 88, "opacity blends the offset height");

    galaxy::revertPlacement(map, *change);
    expect(map.indices[0] == 0 && map.heights[0] == 0 && map.tileCount == 1, "undo removes the blended tile");
}

void testArchiveFooterAndStarts() {
    const auto path = std::filesystem::temp_directory_path() / "galaxy-copyright.ufo";
    galaxy::LoadedMap map = galaxy::createBlankMap(8, 8);
    map.starts.push_back(galaxy::StartPosition{1, 64, 96});
    map.starts.push_back(galaxy::StartPosition{2, 200, 40});
    galaxy::saveMapFile(map, path);

    {
        std::ifstream in(path, std::ios::binary);
        in.seekg(0, std::ios::end);
        const auto size = static_cast<std::streamoff>(in.tellg());
        expect(size >= 36, "saved ufo has a copyright trailer");
        char footer[36] = {};
        if (size >= 36) {
            in.seekg(-36, std::ios::end);
            in.read(footer, 36);
        }
        expect(std::string(footer, footer + 36) == "Copyright 2026 Cavedog Entertainment", "ufo copyright trailer");
    }

    auto loaded = galaxy::loadMapFile(path);
    expect(loaded.starts.size() == 2 && loaded.starts[0].player == 1 && loaded.starts[0].x == 64 && loaded.starts[0].y == 96, "player 1 saved");
    expect(loaded.starts.size() == 2 && loaded.starts[1].player == 2 && loaded.starts[1].x == 200 && loaded.starts[1].y == 40, "player 2 saved");
    loaded.starts.clear();
    loaded.starts.push_back(galaxy::StartPosition{10, 12, 18});
    galaxy::saveMapFile(loaded, path);
    auto again = galaxy::loadMapFile(path);
    expect(again.starts.size() == 1 && again.starts[0].player == 10 && again.starts[0].x == 12 && again.starts[0].y == 18, "updated start saved");
    expect(again.missionName == "Untitled Map", "mission name kept");

    const char* ota =
        "[GlobalHeader]\r\n{\r\n"
        "missionname=Keep Me;\r\n"
        "missiondescription=Keep Description;\r\n"
        "[Schema 0]\r\n{\r\nType=Network 1;\r\n[specials]\r\n{\r\n"
        "[special0]\r\n{\r\nspecialwhat=StartPos1;\r\nXPos=1;\r\nZPos=2;\r\n}\r\n"
        "}\r\n}\r\n"
        "[Schema 1]\r\n{\r\nType=Network 2;\r\n[specials]\r\n{\r\n"
        "[special0]\r\n{\r\nspecialwhat=StartPos2;\r\nXPos=9;\r\nZPos=8;\r\n}\r\n"
        "}\r\n}\r\n}\r\n";
    again.otaText.assign(ota, ota + std::strlen(ota));
    again.starts.clear();
    again.starts.push_back(galaxy::StartPosition{3, 15, 25});
    again.missionName = "Keep Me";
    galaxy::saveMapFile(again, path);
    auto third = galaxy::loadMapFile(path);
    expect(third.starts.size() == 1 && third.starts[0].player == 3 && third.starts[0].x == 15 && third.starts[0].y == 25, "one start after rewrite");
    expect(third.missionName == "Keep Me", "custom mission name kept");
    const galaxy::HpiArchive archive = galaxy::HpiArchive::open(path);
    const galaxy::HpiFile* otaFile = archive.find("maps/galaxy-copyright.ota");
    expect(otaFile != nullptr, "ota packed");
    if (otaFile != nullptr) {
        const auto bytes = archive.extract(*otaFile);
        const std::string text(bytes.begin(), bytes.end());
        expect(text.find("Keep Description") != std::string::npos, "description kept");
        expect(text.find("StartPos2") == std::string::npos, "old schema start removed");
        expect(text.find("StartPos3") != std::string::npos, "new start written");
        expect(text.find("Network 2") != std::string::npos, "second schema kept");
    }
    std::error_code error;
    std::filesystem::remove(path, error);
}

void testBlankMap() {
    bool rejected = false;
    try {
        galaxy::createBlankMap(0, 64);
    } catch (const std::exception&) {
        rejected = true;
    }
    expect(rejected, "blank map rejects a zero size");

    const auto map = galaxy::createBlankMap(32, 48);
    expect(map.tileWidth == 32 && map.tileHeight == 48, "blank map size");
    expect(map.seaLevel == 50, "blank map sea level");
    expect(map.missionName == "Untitled Map", "blank map mission name");
    expect(map.tileCount == 1 && map.tileImages.size() == 1024 && map.tileImages.front() == 0x64, "blank map tile");
    expect(map.indices.size() == 32u * 48u && map.indices.front() == 0, "blank map indices");
    expect(map.heights.size() == 64u * 96u && map.heights.front() == 0, "blank map heights");
    expect(map.featureIndices.size() == map.heights.size() && map.featureIndices.front() == 0xFFFF, "blank map has no features");
    expect(map.features.empty() && map.starts.empty(), "blank map has no placements");
    testSaveRoundTrip(map, std::filesystem::temp_directory_path() / "galaxy-blank-map-test.ufo", "blank map");

    // A tall map: the minimap fills the left part of the picture from the
    // top-left corner and the right part is padding, as in the game's maps.
    auto tall = galaxy::createBlankMap(32, 48);
    tall.tileImages.assign(1024, 5);
    const auto tallPath = std::filesystem::temp_directory_path() / "galaxy-minimap-layout.ufo";
    galaxy::saveMapFile(tall, tallPath);
    {
        const galaxy::HpiArchive archive = galaxy::HpiArchive::open(tallPath);
        const galaxy::HpiFile* tntFile = archive.find("maps/galaxy-minimap-layout.tnt");
        expect(tntFile != nullptr, "minimap layout map has a TNT");
        if (tntFile != nullptr) {
            const auto tnt = archive.extract(*tntFile);
            const std::uint32_t minimap = readU32(tnt.data() + 40);
            const std::uint8_t* pixels = tnt.data() + minimap + 8;
            // 992 x 1408 playable pixels give a picture 177 pixels wide.
            expect(pixels[0] == 5, "minimap top-left is the map");
            expect(pixels[251 * 252 + 0] == 5, "minimap bottom-left is the map");
            expect(pixels[176] == 5 && pixels[177] == 0x64, "minimap pads to the right of the map");
            expect(pixels[251 * 252 + 251] == 0x64, "minimap bottom-right is padding");
        }
    }
    std::error_code removeError;
    std::filesystem::remove(tallPath, removeError);
}

void testPlacementHistory() {
    const auto grass = galaxy::loadSectionStamp(buildSct(3, 1, 1, 1, 40, 167));
    const auto water = galaxy::loadSectionStamp(buildSct(3, 1, 1, 1, 10, 9));
    galaxy::LoadedMap map = blankMap(4, 100);
    const auto originalIndices = map.indices;
    const auto originalHeights = map.heights;

    expect(!galaxy::captureTilePatch(map, -2, 0, 1, 1).has_value(), "patch misses the map");
    expect(!galaxy::stampSectionChange(map, grass, -2, 0, nullptr).has_value(), "off-map stamp is not an edit");
    expect(map.tileCount == 1, "off-map stamp keeps the tile pool");

    auto first = galaxy::stampSectionChange(map, grass, 0, 0, nullptr);
    auto second = galaxy::stampSectionChange(map, water, 2, 1, nullptr);
    expect(first.has_value() && second.has_value(), "placements are recorded");
    expect(map.indices[0] == 1 && map.indices[6] == 2, "both placements are visible");
    expect(map.heights[0] == 40 && map.heights[2 * 8 + 4] == 10, "both heights are written");
    expect(map.tileCount == 3 && map.features.size() == 1, "placements append tiles and keep features");

    galaxy::revertPlacement(map, *second);
    expect(map.indices[0] == 1 && map.indices[6] == 0, "undo removes only the later tile");
    expect(map.heights[2 * 8 + 4] == 0 && map.tileCount == 2, "undo restores the later height and tile pool");
    galaxy::revertPlacement(map, *first);
    expect(map.indices == originalIndices && map.heights == originalHeights, "undo restores the blank map");
    expect(map.tileCount == 1 && map.tileImages.size() == 1024 && map.features.size() == 1, "undo drops the added tiles");

    galaxy::reapplyPlacement(map, *first);
    galaxy::reapplyPlacement(map, *second);
    expect(map.indices[0] == 1 && map.indices[6] == 2, "redo restores both tiles");
    expect(map.heights[0] == 40 && map.heights[2 * 8 + 4] == 10, "redo restores both heights");
    expect(map.tileImages[1024] == 167 && map.tileImages[2048] == 9, "redo restores tile images");

    bool rejected = false;
    galaxy::revertPlacement(map, *second);
    try {
        galaxy::revertPlacement(map, *second);
    } catch (const std::exception&) {
        rejected = true;
    }
    expect(rejected, "undo rejects a placement that is no longer the latest");

    galaxy::LoadedMap overlap = blankMap(4, 100);
    auto lower = galaxy::stampSectionChange(overlap, grass, 0, 0, nullptr);
    auto upper = galaxy::stampSectionChange(overlap, water, 0, 0, nullptr);
    expect(lower && upper && overlap.indices[0] == 2 && overlap.heights[0] == 10, "a later stamp covers the earlier one");
    galaxy::revertPlacement(overlap, *upper);
    expect(overlap.indices[0] == 1 && overlap.heights[0] == 40 && overlap.tileCount == 2, "undo uncovers the earlier stamp");
    galaxy::reapplyPlacement(overlap, *upper);
    expect(overlap.indices[0] == 2 && overlap.tileImages[2048] == 9, "redo covers the earlier stamp again");

    galaxy::LoadedMap clipped = blankMap(4, 100);
    const auto wide = galaxy::loadSectionStamp(buildSct(3, 2, 2, 1, 40, 167));
    auto edge = galaxy::stampSectionChange(clipped, wide, 3, 3, nullptr);
    expect(edge && edge->before.width == 1 && edge->before.height == 1, "clipped placement records one cell");
    galaxy::revertPlacement(clipped, *edge);
    expect(clipped.indices[15] == 0 && clipped.heights[6 * 8 + 6] == 0 && clipped.tileCount == 1, "undo removes the clipped placement");

    galaxy::LoadedMap reuse = blankMap(4, 100);
    galaxy::TileDeduper deduper;
    auto placed = galaxy::stampSectionChange(reuse, grass, 0, 0, &deduper);
    expect(placed.has_value(), "deduped placement recorded");
    galaxy::revertPlacement(reuse, *placed);
    deduper = {};
    auto again = galaxy::stampSectionChange(reuse, grass, 1, 1, &deduper);
    std::optional<galaxy::PlacementChange> repeat;
    if (again) {
        repeat = galaxy::stampSectionChange(reuse, grass, 2, 2, &deduper);
    }
    expect(again && repeat && reuse.tileCount == 2 && reuse.indices[1 * 4 + 1] == reuse.indices[2 * 4 + 2], "deduper reuses a tile after undo");
}

void testTerrainClipboard() {
    const auto grass = galaxy::loadSectionStamp(buildSct(3, 1, 1, 1, 40, 167));
    const auto water = galaxy::loadSectionStamp(buildSct(3, 1, 1, 1, 10, 9));
    galaxy::LoadedMap map = blankMap(4, 100);
    expect(galaxy::stampSection(map, grass, 1, 1, nullptr) == 1, "clipboard setup grass");
    expect(galaxy::stampSection(map, water, 2, 1, nullptr) == 1, "clipboard setup water");

    const auto copied = galaxy::copyTileRegion(map, 1, 1, 2, 1);
    expect(copied.tileWidth == 2 && copied.tileHeight == 1, "copy size");
    expect(copied.tileCount == 2, "copy keeps both tiles");
    expect(copied.tileImages[0] == 167 && copied.tileImages[1024] == 9, "copy keeps tile colors");
    expect(copied.heights[0] == 40 && copied.heights[2] == 10, "copy keeps heights");
    expect(map.features.size() == 1, "copy leaves features alone");

    const auto block = galaxy::copyTileRegion(map, 0, 0, 3, 2);
    expect(block.tileWidth == 3 && block.tileHeight == 2 && block.tileCount == 3, "copy compacts repeated blank tiles with the stamped ones");
    const int blankCopies = static_cast<int>(std::count(block.indices.begin(), block.indices.end(), static_cast<std::uint16_t>(0)));
    expect(blankCopies == 4, "blank cells share one copied tile");

    const auto edge = galaxy::copyTileRegion(map, 3, 3, 5, 5);
    expect(edge.tileWidth == 1 && edge.tileHeight == 1, "copy clips to the map");
    bool missed = false;
    try {
        galaxy::copyTileRegion(map, 8, 8, 2, 2);
    } catch (const std::exception&) {
        missed = true;
    }
    expect(missed, "copy rejects a region outside the map");

    const auto cleared = galaxy::clearTileRegion(map, 1, 1, 2, 1);
    expect(map.indices[1 * 4 + 1] == 0 && map.indices[1 * 4 + 2] == 0, "cut clears the tiles");
    expect(map.heights[2 * 8 + 2] == 0 && map.heights[2 * 8 + 4] == 0, "cut clears the heights");
    expect(map.tileCount == 3 && map.features.size() == 1, "cut keeps the tile pool and features");
    expect(map.indices[0] == 0 && map.heights[0] == 0, "cut leaves the rest of the map");
    galaxy::revertPlacement(map, cleared);
    expect(map.indices[1 * 4 + 1] == 1 && map.indices[1 * 4 + 2] == 2, "undo cut restores the tiles");
    expect(map.heights[2 * 8 + 2] == 40 && map.heights[2 * 8 + 4] == 10, "undo cut restores the heights");

    auto pasted = galaxy::stampSectionChange(map, copied, 0, 3, nullptr);
    expect(pasted.has_value(), "paste records an edit");
    expect(map.indices[3 * 4] == 1 && map.indices[3 * 4 + 1] == 2, "paste reuses the copied tiles");
    expect(map.heights[6 * 8] == 40 && map.heights[6 * 8 + 2] == 10, "paste writes the copied heights");
    expect(map.tileCount == 3, "paste does not grow the pool when the tiles already exist");
    galaxy::revertPlacement(map, *pasted);
    expect(map.indices[3 * 4] == 0 && map.heights[6 * 8] == 0, "undo paste restores the destination");
}

void testHeightClipboard() {
    const auto grass = galaxy::loadSectionStamp(buildSct(3, 1, 1, 1, 40, 167));
    const auto water = galaxy::loadSectionStamp(buildSct(3, 1, 1, 1, 10, 9));
    galaxy::LoadedMap map = blankMap(4, 100);
    expect(galaxy::stampSection(map, grass, 1, 1, nullptr) == 1, "height copy setup grass");
    expect(galaxy::stampSection(map, water, 2, 1, nullptr) == 1, "height copy setup water");
    const int pool = map.tileCount;
    const auto copied = galaxy::copyTileRegion(map, 1, 1, 2, 1, true);
    expect(copied.heightsOnly && copied.tileCount == 0 && copied.tileWidth == 2 && copied.tileHeight == 1, "height copy skips the tiles");
    expect(copied.heights[0] == 40 && copied.heights[2] == 10, "height copy keeps both heights");
    expect(galaxy::sampleHeight(map, 32, 32) == 40 && galaxy::sampleHeight(map, 63, 63) == 40, "hover reads the grass height cell");
    expect(galaxy::sampleHeight(map, 64, 47) == 10 && galaxy::sampleHeight(map, 0, 0) == 0, "hover reads the water cell and the untouched cell");
    expect(galaxy::sampleHeight(map, -1, 0) == -1 && galaxy::sampleHeight(map, 128, 0) == -1, "hover height is empty off the map");

    const std::uint32_t keptTile = map.indices[0];
    const std::uint8_t keptColor = map.tileImages[static_cast<std::size_t>(keptTile) * 1024];
    auto pasted = galaxy::stampSectionChange(map, copied, 0, 0, nullptr);
    expect(pasted.has_value(), "height paste records an edit");
    expect(map.indices[0] == keptTile && map.indices[1] == keptTile, "height paste leaves the tiles");
    expect(map.tileImages[static_cast<std::size_t>(map.indices[0]) * 1024] == keptColor, "height paste leaves the tile picture");
    expect(map.heights[0] == 40 && map.heights[2] == 10, "height paste writes the copied heights");
    expect(map.tileCount == pool, "height paste does not add tiles");
    galaxy::revertPlacement(map, *pasted);
    expect(map.heights[0] == 0 && map.indices[0] == keptTile, "undo height paste restores the old height");

    expect(galaxy::stampSection(map, copied, 0, 0, nullptr, 50) == 2, "partial height paste covers both tiles");
    expect(map.heights[0] == 20 && map.indices[0] == keptTile && map.tileCount == pool, "partial height paste blends height and keeps the tile");
}

void testSelectionMask() {
    const auto added = galaxy::tileSelectionAdd(galaxy::tileSelectionRect(1, 1, 2, 2), 4, 4, 4, 4);
    expect(added.count() == 5 && added.contains(1, 1) && added.contains(4, 4) && !added.contains(3, 3), "shift adds a tile beside the selection");
    const auto removed = galaxy::tileSelectionSubtract(galaxy::tileSelectionRect(1, 1, 3, 1), 2, 1, 2, 1);
    expect(removed.count() == 2 && removed.contains(1, 1) && !removed.contains(2, 1) && removed.contains(3, 1), "shift+ctrl removes a tile from the selection");
    expect(removed.width == 3 && !removed.solid(), "a removed middle tile stays a hole");
    expect(galaxy::tileSelectionSubtract(galaxy::tileSelectionRect(0, 0, 1, 0), 0, 0, 1, 0).empty(), "removing every tile clears the selection");
    expect(galaxy::sameTileSelection(galaxy::TileSelection{}, galaxy::TileSelection{}), "two empty selections match");
    expect(!galaxy::sameTileSelection(removed, galaxy::tileSelectionRect(1, 1, 3, 1)), "a hole does not match the full rectangle");

    const auto grass = galaxy::loadSectionStamp(buildSct(3, 1, 1, 1, 40, 167));
    const auto water = galaxy::loadSectionStamp(buildSct(3, 1, 1, 1, 10, 9));
    galaxy::LoadedMap map = blankMap(4, 100);
    expect(galaxy::stampSection(map, grass, 1, 1, nullptr) == 1, "selection setup grass");
    expect(galaxy::stampSection(map, water, 3, 1, nullptr) == 1, "selection setup water");
    const auto selection = galaxy::tileSelectionSubtract(galaxy::tileSelectionRect(1, 1, 3, 1), 2, 1, 2, 1);
    const int stride = map.heightWidth();
    const auto heightAt = [&](int tileX, int tileY) {
        return map.heights[static_cast<std::size_t>(tileY * 2) * static_cast<std::size_t>(stride) + static_cast<std::size_t>(tileX * 2)];
    };
    const auto setHeight = [&](int tileX, int tileY, std::uint8_t height) {
        for (int dy = 0; dy < 2; ++dy) {
            for (int dx = 0; dx < 2; ++dx) {
                map.heights[static_cast<std::size_t>(tileY * 2 + dy) * static_cast<std::size_t>(stride) + static_cast<std::size_t>(tileX * 2 + dx)] = height;
            }
        }
    };
    setHeight(2, 1, 7);
    map.indices[1 * 4 + 2] = 1;

    const auto heights = galaxy::copyTileSelection(map, selection, true);
    expect(heights.heightsOnly && heights.tileWidth == 3 && heights.tileMask.size() == 3 && heights.tileMask[1] == 0, "height copy keeps the hole");
    expect(heights.heights[0] == 40 && heights.heights[4] == 10, "height copy reads the tiles on either side");
    setHeight(1, 0, 7);
    expect(galaxy::stampSection(map, heights, 0, 0, nullptr) == 2, "height paste skips the hole");
    expect(heightAt(0, 0) == 40 && heightAt(1, 0) == 7 && heightAt(2, 0) == 10, "the hole keeps the height already on the map");
    expect(map.indices[0] == 0 && map.indices[1] == 0 && map.indices[2] == 0, "height paste leaves the tiles");

    const auto terrain = galaxy::copyTileSelection(map, selection, false);
    expect(terrain.tileMask.size() == 3 && terrain.tileMask[0] == 1 && terrain.tileMask[1] == 0 && terrain.tileCount == 2, "terrain copy skips the hole");
    expect(galaxy::stampSection(map, terrain, 0, 2, nullptr) == 2, "terrain paste skips the hole");
    expect(map.indices[2 * 4] == 1 && map.indices[2 * 4 + 1] == 0 && map.indices[2 * 4 + 2] == 2, "terrain paste writes only the selected tiles");

    const auto cleared = galaxy::clearTileSelection(map, selection);
    expect(heightAt(1, 1) == 0 && heightAt(3, 1) == 0 && heightAt(2, 1) == 7, "cut clears selected tiles and leaves the hole");
    expect(map.indices[1 * 4 + 1] == 0 && map.indices[1 * 4 + 2] == 1 && map.indices[1 * 4 + 3] == 0, "cut leaves the tile in the hole");
    galaxy::revertPlacement(map, cleared);
    expect(heightAt(1, 1) == 40 && heightAt(3, 1) == 10 && heightAt(2, 1) == 7, "undo cut restores the selected tiles and the hole");
    expect(map.indices[1 * 4 + 2] == 1, "undo cut restores the tile that was not selected");
}

void testAdjustSelectionHeight() {
    galaxy::LoadedMap map = blankMap(4, 100);
    const int stride = map.heightWidth();
    const auto cell = [&](int tileX, int tileY, int dx, int dy) -> std::uint8_t& {
        return map.heights[static_cast<std::size_t>(tileY * 2 + dy) * static_cast<std::size_t>(stride) + static_cast<std::size_t>(tileX * 2 + dx)];
    };
    cell(1, 1, 0, 0) = 10;
    cell(1, 1, 1, 0) = 20;
    cell(1, 1, 0, 1) = 30;
    cell(1, 1, 1, 1) = 40;
    cell(2, 1, 0, 0) = 10;
    cell(3, 1, 0, 0) = 20;
    cell(3, 1, 1, 0) = 20;
    cell(3, 1, 0, 1) = 20;
    cell(3, 1, 1, 1) = 20;
    const std::uint32_t keptIndex = map.indices[1 * map.tileWidth + 1];
    const auto selection = galaxy::tileSelectionSubtract(galaxy::tileSelectionRect(1, 1, 3, 1), 2, 1, 2, 1);

    expect(!galaxy::adjustSelectionHeight(map, selection, galaxy::HeightAdjust::Add, 0).has_value(), "adding zero leaves the height alone");
    expect(cell(1, 1, 0, 0) == 10, "adding zero does not write");

    auto added = galaxy::adjustSelectionHeight(map, selection, galaxy::HeightAdjust::Add, 85);
    expect(added.has_value(), "adding height records an edit");
    expect(cell(1, 1, 0, 0) == 95 && cell(1, 1, 1, 0) == 105 && cell(1, 1, 0, 1) == 115 && cell(1, 1, 1, 1) == 125, "add moves every sample on the tile");
    expect(cell(3, 1, 0, 0) == 105 && cell(2, 1, 0, 0) == 10 && cell(0, 0, 0, 0) == 0, "add skips the hole and tiles outside the selection");
    expect(map.indices[1 * map.tileWidth + 1] == keptIndex && map.tileCount == 1, "a height edit leaves the tile picture");
    galaxy::revertPlacement(map, *added);
    expect(cell(1, 1, 0, 0) == 10 && cell(1, 1, 1, 1) == 40 && cell(3, 1, 0, 0) == 20, "undo restores the old height");

    auto set = galaxy::adjustSelectionHeight(map, selection, galaxy::HeightAdjust::Set, 85);
    expect(set.has_value() && cell(1, 1, 0, 0) == 85 && cell(1, 1, 1, 1) == 85 && cell(3, 1, 1, 1) == 85, "set writes 85 on the selected tiles");
    expect(cell(2, 1, 0, 0) == 10, "set leaves the hole");
    auto lowered = galaxy::adjustSelectionHeight(map, selection, galaxy::HeightAdjust::Subtract, 10);
    expect(lowered.has_value() && cell(1, 1, 0, 0) == 75 && cell(3, 1, 0, 0) == 75 && cell(2, 1, 0, 0) == 10, "subtract removes 10 from the selected height");
    auto topped = galaxy::adjustSelectionHeight(map, selection, galaxy::HeightAdjust::Add, 200);
    expect(topped.has_value() && cell(1, 1, 0, 0) == 255 && cell(3, 1, 0, 0) == 255, "add stops at 255");
    auto bottomed = galaxy::adjustSelectionHeight(map, selection, galaxy::HeightAdjust::Subtract, 300);
    expect(bottomed.has_value() && cell(1, 1, 1, 1) == 0 && cell(3, 1, 1, 1) == 0 && cell(2, 1, 0, 0) == 10, "subtract stops at 0");
    expect(!galaxy::adjustSelectionHeight(map, selection, galaxy::HeightAdjust::Set, 0).has_value(), "setting the current height changes nothing");
}

void testBlendSelectionTextures() {
    galaxy::LoadedMap map = blankMap(4, 100);
    map.tileImages.assign(2048, 1);
    std::fill(map.tileImages.begin() + 1024, map.tileImages.end(), static_cast<std::uint8_t>(2));
    map.tileCount = 2;
    map.indices[0] = 0;
    map.indices[1] = 1;
    map.heights[0] = 40;

    map.indices[2] = 1;
    const auto apart = galaxy::tileSelectionSubtract(galaxy::tileSelectionRect(0, 0, 2, 0), 1, 0, 1, 0);
    expect(!galaxy::blendSelectionTextures(map, apart).has_value(), "tiles that do not touch are not blended");
    map.indices[2] = 0;

    galaxy::LoadedMap same = map;
    same.indices[1] = 0;
    expect(!galaxy::blendSelectionTextures(same, galaxy::tileSelectionRect(0, 0, 1, 0)).has_value(), "matching textures stay as they are");
    expect(same.tileCount == 2, "matching textures do not add tiles");

    auto blended = galaxy::blendSelectionTextures(map, galaxy::tileSelectionRect(0, 0, 1, 0));
    expect(blended.has_value(), "touching tiles blend");
    expect(map.tileCount == 4, "each side of the seam gets a new tile");
    const std::uint8_t* left = map.tileImages.data() + static_cast<std::size_t>(map.indices[0]) * 1024;
    const std::uint8_t* right = map.tileImages.data() + static_cast<std::size_t>(map.indices[1]) * 1024;
    expect(left[0] == 1 && right[31] == 2, "the outer edges keep their own texture");
    expect(left[31] != 1 && right[0] != 2 && left[31] == right[0], "the shared edge fades to the same mix");
    expect(map.tileImages[0] == 1 && map.tileImages[31] == 1, "the original left tile is left intact");
    expect(map.tileImages[1024] == 2 && map.tileImages[1024 + 31] == 2, "the original right tile is left intact");
    expect(map.indices[2] == 0 && map.heights[0] == 40, "blend leaves other tiles and the height alone");
    galaxy::revertPlacement(map, *blended);
    expect(map.indices[0] == 0 && map.indices[1] == 1 && map.tileCount == 2, "undo restores the tiles before the blend");
    expect(map.tileImages[0] == 1 && map.tileImages[1024] == 2, "undo removes the blended pictures");
}

void testBackupNames() {
    expect(galaxy::backupFilename("MyMap", 10, 23, 2026, 19, 6) == "MyMap-10-23-2026-19-06-Backup.ufo", "backup filename");
    int month = 0;
    int day = 0;
    int year = 0;
    int hour = 0;
    int minute = 0;
    expect(galaxy::isBackupFilename("MyMap", "MyMap-10-23-2026-19-06-Backup.ufo", month, day, year, hour, minute), "backup name matches");
    expect(month == 10 && day == 23 && year == 2026 && hour == 19 && minute == 6, "backup timestamp");
    expect(!galaxy::isBackupFilename("MyMap", "MyMap.ufo", month, day, year, hour, minute), "the saved map is not a backup");
    expect(!galaxy::isBackupFilename("MyMap", "Other-10-23-2026-19-06-Backup.ufo", month, day, year, hour, minute), "another map's backup is separate");
    expect(galaxy::isBackupFilename("Rivers-10", "Rivers-10-10-23-2026-19-06-Backup.ufo", month, day, year, hour, minute)
            && month == 10 && minute == 6,
        "a hyphen in the map name stays with the name");

    const std::vector<std::string> names = {
        "MyMap.ufo",
        "Other-01-01-2026-00-00-Backup.ufo",
        "MyMap-12-31-2025-23-59-Backup.ufo",
        "MyMap-01-01-2026-00-00-Backup.ufo",
        "MyMap-01-02-2026-00-00-Backup.ufo",
        "MyMap-01-03-2026-00-00-Backup.ufo",
        "MyMap-01-04-2026-00-00-Backup.ufo",
    };
    const auto removeOne = galaxy::backupNamesToDelete(names, "MyMap", 5);
    expect(removeOne.size() == 1 && removeOne[0] == "MyMap-12-31-2025-23-59-Backup.ufo", "the sixth backup removes the oldest");
    const auto removeDown = galaxy::backupNamesToDelete(names, "MyMap", 2);
    expect(removeDown.size() == 4 && removeDown.front() == "MyMap-12-31-2025-23-59-Backup.ufo" && removeDown.back() == "MyMap-01-03-2026-00-00-Backup.ufo",
        "a smaller backlog removes oldest backups until one slot is free");
    expect(galaxy::backupNamesToDelete(names, "MyMap", 6).empty(), "fewer backups than the limit removes nothing");
}

void testFeaturePlacement() {
    const char* tdf = R"([Tree1]
{
    // comment
    world = GreenWorld;
    category = Trees;
    footprintx = 2;
    footprintz = nope;
    filename = trees;
    seqname = tree1;
    object = atree;
    [damage]
    {
        world=ignored;
        category=nope;
        filename=hidden;
    }
}
/* [Ghost]
{
    world=no;
}
*/
[Metal]
{
    world=Lava;
    category=Metal;
    metal=80;
    energy=15;
}
[Broken]
{
    footprintx=0;
}
)";
    const auto parsed = galaxy::parseFeatureTdf(tdf);
    expect(parsed.size() == 3, "tdf feature count");
    if (parsed.size() == 3) {
        expect(parsed[0].name == "Tree1", "tdf tree name");
        expect(parsed[0].world == "GreenWorld" && parsed[0].category == "Trees", "tdf tree world");
        expect(parsed[0].footprintX == 2 && parsed[0].footprintZ == 1, "tdf tree footprint");
        expect(parsed[0].animFile == "trees" && parsed[0].sequence == "tree1" && parsed[0].object == "atree", "tdf tree picture names");
        expect(parsed[1].name == "Metal" && parsed[1].world == "Lava" && parsed[1].category == "Metal", "tdf metal");
        expect(parsed[1].metal == 80 && parsed[1].energy == 15, "tdf metal value");
        expect(parsed[1].footprintX == 1 && parsed[1].footprintZ == 1, "tdf metal footprint");
        expect(parsed[2].name == "Broken" && parsed[2].world.empty() && parsed[2].footprintX == 1, "tdf bad footprint");
    }

    galaxy::LoadedMap map = galaxy::createBlankMap(2, 2);
    const auto heights = map.heights;
    const auto tiles = map.indices;
    expect(galaxy::placeMapFeature(map, -1, 0, "Tree1") == galaxy::FeatureEdit::Unchanged, "feature place rejects x");
    expect(galaxy::placeMapFeature(map, 0, 99, "Tree1") == galaxy::FeatureEdit::Unchanged, "feature place rejects y");
    expect(galaxy::placeMapFeature(map, 1, 2, "  ") == galaxy::FeatureEdit::Unchanged, "feature place rejects a blank name");
    expect(galaxy::placeMapFeature(map, 1, 2, "Tree1") == galaxy::FeatureEdit::Placed, "place Tree1");
    expect(map.featureNames.size() == 1 && map.featureNames[0] == "Tree1", "feature name table");
    expect(map.featureIndices[2 * 4 + 1] == 0, "Tree1 cell index");
    expect(map.features.size() == 1 && map.features[0].x == 1 && map.features[0].y == 2 && map.features[0].name == "Tree1", "Tree1 marker");
    expect(galaxy::placeMapFeature(map, 1, 2, "Tree1") == galaxy::FeatureEdit::Unchanged, "placing the same feature again");
    expect(map.featureNames.size() == 1, "same feature does not grow the name table");
    expect(galaxy::placeMapFeature(map, 1, 2, "Rock") == galaxy::FeatureEdit::Placed, "replace Tree1 with Rock");
    expect(map.featureNames.size() == 2 && map.featureIndices[2 * 4 + 1] == 1, "Rock uses the next name");
    expect(galaxy::placeMapFeature(map, 3, 3, "Tree1") == galaxy::FeatureEdit::Placed, "reuse Tree1");
    expect(map.featureNames.size() == 2 && map.featureIndices[3 * 4 + 3] == 0, "Tree1 name is reused");
    expect(map.features.size() == 2, "two feature markers");
    if (map.features.size() == 2) {
        expect(map.features[0].name == "Rock" && map.features[0].x == 1 && map.features[0].y == 2, "first marker is Rock");
        expect(map.features[1].name == "Tree1" && map.features[1].x == 3 && map.features[1].y == 3, "second marker is Tree1");
    }
    expect(map.heights == heights && map.indices == tiles, "features leave tiles and heights alone");
    testSaveRoundTrip(map, std::filesystem::temp_directory_path() / "galaxy-features.ufo", "feature grid");

    expect(galaxy::removeMapFeature(map, 1, 2) == galaxy::FeatureEdit::Removed, "remove Rock");
    expect(map.featureIndices[2 * 4 + 1] == 0xFFFF, "removed cell is empty");
    expect(map.featureNames.size() == 2, "removing a feature keeps its name");
    expect(map.features.size() == 1 && map.features[0].name == "Tree1", "Tree1 marker remains");
    expect(galaxy::removeMapFeature(map, 1, 2) == galaxy::FeatureEdit::Unchanged, "remove an empty cell");

    galaxy::LoadedMap hole = galaxy::createBlankMap(2, 2);
    hole.featureIndices[0] = 0xFFFC;
    expect(galaxy::placeMapFeature(hole, 0, 0, "Tree1") == galaxy::FeatureEdit::OpenSpace, "open space rejects a feature");
    expect(hole.featureIndices[0] == 0xFFFC && hole.featureNames.empty(), "open space stays empty");
    expect(galaxy::removeMapFeature(hole, 0, 0) == galaxy::FeatureEdit::OpenSpace, "open space is not a feature");

    galaxy::LoadedMap full = galaxy::createBlankMap(1, 1);
    full.featureNames.resize(0xFFFC);
    full.featureNames[3] = "Tree1";
    expect(galaxy::placeMapFeature(full, 0, 0, "Rock") == galaxy::FeatureEdit::Full, "feature name table is full");
    expect(full.featureIndices[0] == 0xFFFF, "a full table does not place a new name");
    expect(galaxy::placeMapFeature(full, 0, 0, "Tree1") == galaxy::FeatureEdit::Placed, "a known name still places");
    expect(full.featureIndices[0] == 3 && full.features.size() == 1 && full.features[0].name == "Tree1", "known name reuses its slot");

    galaxy::LoadedMap named = galaxy::createBlankMap(1, 1);
    expect(galaxy::placeMapFeature(named, 0, 0, std::string(200, 'Q')) == galaxy::FeatureEdit::Placed, "long feature name places");
    expect(named.featureNames.size() == 1 && named.featureNames[0] == std::string(127, 'Q'), "feature name keeps 127 characters");
    testSaveRoundTrip(named, std::filesystem::temp_directory_path() / "galaxy-feature-name.ufo", "feature name");

    const auto archivePath = std::filesystem::temp_directory_path() / "galaxy-feature-catalog.hpi";
    const std::string tree = "[Tree1]\n{\nworld=GreenWorld;\ncategory=Trees;\nfootprintx=2;\nfootprintz=3;\n}\n";
    const std::string rock = "[Rock]\n{\ncategory=Rocks;\n}\n";
    galaxy::HpiWriteFile treeFile;
    treeFile.path = "features/Somewhere/Trees/Tree1.tdf";
    treeFile.bytes.assign(tree.begin(), tree.end());
    galaxy::HpiWriteFile rockFile;
    rockFile.path = "features/Lava/Rocks/Rock.tdf";
    rockFile.bytes.assign(rock.begin(), rock.end());
    galaxy::HpiWriteFile junk;
    junk.path = "features/bad.tdf";
    junk.bytes = {1, 2, 3, 4};
    galaxy::writeHpiArchive(archivePath, {treeFile, rockFile, junk});
    galaxy::TilesetLibrary library;
    library.addArchive(archivePath);
    library.addArchive(archivePath);
    expect(library.archives().size() == 1, "feature archive loads once");
    expect(library.sectionCount() == 0, "feature archive has no sections");
    const galaxy::FeatureInfo* treeInfo = nullptr;
    const galaxy::FeatureInfo* rockInfo = nullptr;
    for (const galaxy::FeatureInfo& record : library.archives().front().features) {
        if (record.name == "Tree1") {
            treeInfo = &record;
        } else if (record.name == "Rock") {
            rockInfo = &record;
        }
    }
    expect(library.archives().front().features.size() == 2, "feature archive records");
    expect(treeInfo != nullptr && treeInfo->world == "GreenWorld" && treeInfo->category == "Trees", "tdf world wins over the folder");
    expect(treeInfo != nullptr && treeInfo->footprintX == 2 && treeInfo->footprintZ == 3, "archive footprint");
    expect(rockInfo != nullptr && rockInfo->world == "Lava" && rockInfo->category == "Rocks", "folder supplies a missing world");
    std::error_code removeError;
    std::filesystem::remove(archivePath, removeError);
}

void testFeatureBatchPaste() {
    // Pasting several features is one undo step: the cells go back in reverse
    // order, so the names the paste added leave the table from its end.
    auto map = galaxy::createBlankMap(4, 4);
    const std::vector<std::pair<std::pair<int, int>, std::string>> clip = {
        {{0, 0}, "MetalZone"}, {{3, 1}, "TreeA"}, {{5, 2}, "MetalZone"}, {{1, 4}, "TreeB"}};
    std::vector<galaxy::FeatureChange> changes;
    for (const auto& item : clip) {
        galaxy::FeatureChange change;
        expect(galaxy::placeMapFeature(map, 2 + item.first.first, 1 + item.first.second, item.second, &change) == galaxy::FeatureEdit::Placed,
            "batch paste places each feature");
        changes.push_back(change);
    }
    expect(map.features.size() == 4, "batch paste keeps every position");
    int kept = 0;
    for (const auto& item : clip) {
        for (const auto& feature : map.features) {
            if (feature.x == 2 + item.first.first && feature.y == 1 + item.first.second && feature.name == item.second) {
                ++kept;
            }
        }
    }
    expect(kept == 4, "batch paste keeps the offsets between features");
    const auto afterPaste = map.featureIndices;
    const auto namesAfterPaste = map.featureNames;
    for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
        galaxy::revertFeatureChange(map, *it);
    }
    expect(map.features.empty() && map.featureNames.empty(), "batch undo removes the features and their new names");
    for (const auto& change : changes) {
        galaxy::reapplyFeatureChange(map, change);
    }
    expect(map.featureIndices == afterPaste && map.featureNames == namesAfterPaste, "batch redo restores the paste");
}

void testFeatureUndo() {
    galaxy::LoadedMap map = galaxy::createBlankMap(2, 2);
    const auto heights = map.heights;
    const auto tiles = map.indices;
    galaxy::FeatureChange first;
    expect(galaxy::placeMapFeature(map, 1, 2, "Tree1", &first) == galaxy::FeatureEdit::Placed, "undo setup places Tree1");
    expect(first.addedName == "Tree1" && first.before == 0xFFFF && first.after == 0, "first feature records the new name");
    galaxy::FeatureChange second;
    expect(galaxy::placeMapFeature(map, 3, 3, "Tree1", &second) == galaxy::FeatureEdit::Placed, "undo setup reuses Tree1");
    expect(second.addedName.empty() && second.after == 0, "reused feature adds no name");
    galaxy::FeatureChange replaced;
    expect(galaxy::placeMapFeature(map, 1, 2, "Rock", &replaced) == galaxy::FeatureEdit::Placed, "undo setup replaces Tree1");
    expect(replaced.addedName == "Rock" && replaced.before == 0 && replaced.after == 1, "replacement records Rock");

    galaxy::revertFeatureChange(map, replaced);
    expect(map.featureIndices[2 * 4 + 1] == 0 && map.featureNames.size() == 1 && map.featureNames[0] == "Tree1", "undo replace restores Tree1");
    expect(map.features.size() == 2 && map.features[0].name == "Tree1" && map.features[1].name == "Tree1", "undo replace restores both markers");
    galaxy::revertFeatureChange(map, second);
    expect(map.featureIndices[3 * 4 + 3] == 0xFFFF && map.featureNames.size() == 1 && map.features.size() == 1, "undo reused feature clears that cell");
    galaxy::revertFeatureChange(map, first);
    expect(map.featureNames.empty() && map.features.empty() && map.featureIndices[2 * 4 + 1] == 0xFFFF, "undo first feature removes its name");

    galaxy::reapplyFeatureChange(map, first);
    galaxy::reapplyFeatureChange(map, second);
    galaxy::reapplyFeatureChange(map, replaced);
    expect(map.featureNames.size() == 2 && map.featureNames[0] == "Tree1" && map.featureNames[1] == "Rock", "redo restores the feature names");
    expect(map.featureIndices[2 * 4 + 1] == 1 && map.featureIndices[3 * 4 + 3] == 0, "redo restores both cells");
    expect(map.features.size() == 2 && map.features[0].name == "Rock" && map.features[1].name == "Tree1", "redo restores the markers");

    galaxy::FeatureChange removed;
    expect(galaxy::removeMapFeature(map, 3, 3, &removed) == galaxy::FeatureEdit::Removed, "remove for undo");
    expect(removed.before == 0 && removed.after == 0xFFFF && removed.addedName.empty(), "remove records the old index");
    galaxy::revertFeatureChange(map, removed);
    expect(map.featureIndices[3 * 4 + 3] == 0 && map.features.size() == 2 && map.featureNames.size() == 2, "undo remove puts the feature back");
    galaxy::reapplyFeatureChange(map, removed);
    expect(map.featureIndices[3 * 4 + 3] == 0xFFFF && map.features.size() == 1 && map.featureNames.size() == 2, "redo remove clears the cell and keeps the name");
    expect(map.heights == heights && map.indices == tiles, "feature undo leaves tiles and heights alone");
}

void appendU8(std::vector<std::uint8_t>& out, std::uint8_t value) {
    out.push_back(value);
}

void appendU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xff));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
}

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    appendU16(out, static_cast<std::uint16_t>(value & 0xffff));
    appendU16(out, static_cast<std::uint16_t>(value >> 16));
}

void appendI16(std::vector<std::uint8_t>& out, std::int16_t value) {
    appendU16(out, static_cast<std::uint16_t>(value));
}

std::vector<std::uint8_t> sampleGaf(const std::string& name, int width, int height, int hotX, int hotY, std::uint8_t transparency, bool compressed, const std::vector<std::uint8_t>& image) {
    std::vector<std::uint8_t> out;
    appendU32(out, 0x00010100);
    appendU32(out, 1);
    appendU32(out, 0);
    appendU32(out, 16);
    appendU16(out, 1);
    appendU16(out, 0);
    appendU32(out, 0);
    out.insert(out.end(), name.begin(), name.end());
    out.resize(56, 0);
    appendU32(out, 64);
    appendU32(out, 0);
    appendU16(out, static_cast<std::uint16_t>(width));
    appendU16(out, static_cast<std::uint16_t>(height));
    appendI16(out, static_cast<std::int16_t>(hotX));
    appendI16(out, static_cast<std::int16_t>(hotY));
    appendU8(out, transparency);
    appendU8(out, compressed ? 1 : 0);
    appendU16(out, 0);
    appendU32(out, 0);
    appendU32(out, 88);
    appendU32(out, 0);
    out.insert(out.end(), image.begin(), image.end());
    return out;
}

void testGafImages() {
    const std::vector<std::uint8_t> plain = sampleGaf("metal", 2, 2, 1, 3, 9, false, {1, 2, 9, 4});
    const auto image = galaxy::readGafSequence(plain.data(), plain.size(), "METAL");
    expect(image.has_value(), "uncompressed gaf frame");
    if (image) {
        expect(image->width == 2 && image->height == 2, "uncompressed gaf size");
        expect(image->hotspotX == 1 && image->hotspotY == 3, "uncompressed gaf hotspot");
        expect(image->transparency == 9, "uncompressed gaf transparency");
        expect(image->pixels == std::vector<std::uint8_t>({1, 2, 9, 4}), "uncompressed gaf pixels");
        const auto rgba = galaxy::gafImageRgba(*image);
        expect(rgba.size() == 16 && rgba[11] == 0 && rgba[15] == 255, "gaf transparency is clear");
    }
    expect(!galaxy::readGafSequence(plain.data(), plain.size(), "rock").has_value(), "missing gaf sequence");

    const std::vector<std::uint8_t> compressed = sampleGaf("row", 4, 1, 0, 0, 9, true, {3, 0, 0x05, 0x06, 0x05});
    const auto row = galaxy::readGafSequence(compressed.data(), compressed.size(), "row");
    expect(row.has_value(), "compressed gaf frame");
    if (row) {
        expect(row->pixels == std::vector<std::uint8_t>({9, 9, 5, 5}), "compressed gaf pixels");
    }

    const std::filesystem::path totala = "/Volumes/ExtraStorage/TotalAnnihilation/totala1.hpi";
    if (!std::filesystem::exists(totala)) {
        return;
    }
    bool found = false;
    std::string detail = "no metal sprite";
    try {
        const galaxy::HpiArchive archive = galaxy::HpiArchive::open(totala);
        for (const galaxy::HpiFile& file : archive.files()) {
            std::string path = file.path;
            std::replace(path.begin(), path.end(), '\\', '/');
            for (char& character : path) {
                character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
            }
            if (path.rfind("features/", 0) != 0 || path.size() < 4 || path.substr(path.size() - 4) != ".tdf" || path.find("metal") == std::string::npos) {
                continue;
            }
            const auto textBytes = archive.extract(file);
            const std::string text(reinterpret_cast<const char*>(textBytes.data()), textBytes.size());
            for (const galaxy::FeatureInfo& feature : galaxy::parseFeatureTdf(text)) {
                if (feature.animFile.empty() || feature.sequence.empty() || feature.metal <= 0) {
                    continue;
                }
                const galaxy::HpiFile* gaf = archive.find("anims/" + feature.animFile + ".gaf");
                if (gaf == nullptr) {
                    detail = feature.name + " missing " + feature.animFile;
                    continue;
                }
                const auto gafBytes = archive.extract(*gaf);
                const auto sprite = galaxy::readGafSequence(gafBytes.data(), gafBytes.size(), feature.sequence);
                if (!sprite) {
                    detail = feature.name + " sequence " + feature.sequence + " did not decode";
                    continue;
                }
                int opaque = 0;
                for (std::uint8_t pixel : sprite->pixels) {
                    if (pixel != sprite->transparency) {
                        ++opaque;
                    }
                }
                detail = feature.name + " " + std::to_string(sprite->width) + "x" + std::to_string(sprite->height) + " opaque " + std::to_string(opaque) + " metal " + std::to_string(feature.metal);
                expect(sprite->width > 0 && sprite->height > 0 && opaque > 8, "game sprite pixels " + detail);
                found = opaque > 8;
                break;
            }
            if (found) {
                break;
            }
        }
    } catch (const std::exception& ex) {
        detail = ex.what();
    }
    expect(found, "totala1 metal sprite " + detail);
}

}  // namespace

int countKey(std::string_view text, std::string_view key) {
    std::string lower;
    lower.reserve(text.size());
    for (char character : text) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    int count = 0;
    for (std::size_t from = 0; (from = lower.find(key, from)) != std::string::npos; from += key.size()) {
        ++count;
    }
    return count;
}

void testMapSettings() {
    auto fresh = galaxy::createBlankMap(64, 64);
    const galaxy::MapSettings defaults = galaxy::readMapSettings(fresh);
    expect(defaults.seaLevel == 50, "new map sea level");
    expect(defaults.name == "Untitled Map", "new map name");
    expect(defaults.description == "4 x 4 Map", "new map description");
    expect(defaults.players == "2" && defaults.memory == "16 mb", "new map notes");
    expect(defaults.aiProfile == "DEFAULT", "new map ai");
    expect(defaults.minWind == 0 && defaults.maxWind == 3000, "new map wind");
    expect(defaults.tidalStrength == 20 && defaults.solarStrength == 20 && defaults.gravity == 112, "new map world");
    expect(defaults.surfaceMetal == 3 && defaults.mohoMetal == 30, "new map metal");
    expect(defaults.humanMetal == 1000 && defaults.humanEnergy == 1000, "new map resources");
    expect(static_cast<int>(defaults.killMultiplier) == 50 && !defaults.lavaWorld, "new map rules");

    galaxy::MapSettings edited = defaults;
    edited.name = "Harbor";
    edited.description = "A wet test";
    edited.planet = "Ice";
    edited.players = "2, 4";
    edited.memory = "32 mb";
    edited.aiProfile = "SeaBattle";
    edited.minWind = 100;
    edited.maxWind = 2500;
    edited.tidalStrength = 35;
    edited.solarStrength = 18;
    edited.gravity = 90;
    edited.seaLevel = 60;
    edited.surfaceMetal = 7;
    edited.mohoMetal = 40;
    edited.lavaWorld = true;
    edited.waterDoesDamage = true;
    edited.waterDamage = 12;
    edited.waterBlocksShots = true;
    edited.humanMetal = 500;
    edited.humanEnergy = 750;
    edited.computerMetal = 1500;
    edited.computerEnergy = 900;
    edited.meteorWeapon = "Meteor";
    edited.meteorRadius = 8;
    edited.meteorDensity = 0.25;
    edited.meteorDuration = 30;
    edited.meteorInterval = 15;
    edited.lineOfSight = true;
    edited.killMultiplier = 2.5;
    edited.maxUnits = 250;
    galaxy::applyMapSettings(fresh, edited);
    const auto saved = std::filesystem::temp_directory_path() / "galaxy-map-settings.ufo";
    galaxy::saveMapFile(fresh, saved);
    const galaxy::LoadedMap loadedMap = galaxy::loadMapFile(saved);
    const galaxy::MapSettings loaded = galaxy::readMapSettings(loadedMap);
    expect(loadedMap.seaLevel == 60 && loaded.seaLevel == 60, "saved sea level");
    expect(loaded.name == "Harbor" && loadedMap.missionName == "Harbor", "saved name");
    expect(loaded.description == "A wet test" && loaded.planet == "Ice", "saved description");
    expect(loaded.players == "2, 4" && loaded.memory == "32 mb", "saved notes");
    expect(loaded.aiProfile == "SeaBattle", "saved ai profile");
    expect(loaded.minWind == 100 && loaded.maxWind == 2500 && loaded.tidalStrength == 35, "saved wind and tide");
    expect(loaded.solarStrength == 18 && loaded.gravity == 90, "saved solar and gravity");
    expect(loaded.surfaceMetal == 7 && loaded.mohoMetal == 40, "saved metal");
    expect(loaded.lavaWorld && loaded.waterDoesDamage && loaded.waterDamage == 12 && loaded.waterBlocksShots, "saved water");
    expect(loaded.humanMetal == 500 && loaded.humanEnergy == 750 && loaded.computerMetal == 1500 && loaded.computerEnergy == 900, "saved resources");
    expect(loaded.meteorWeapon == "Meteor" && loaded.meteorRadius == 8 && loaded.meteorDuration == 30 && loaded.meteorInterval == 15, "saved meteors");
    expect(static_cast<int>(loaded.meteorDensity * 100.0 + 0.5) == 25, "saved meteor density");
    expect(loaded.lineOfSight && static_cast<int>(loaded.killMultiplier * 10.0 + 0.5) == 25 && loaded.maxUnits == 250, "saved rules");

    const char* original =
        "[GlobalHeader]\r\n{\r\n"
        "missionname=Keep Me;\r\n"
        "glamour=shot;\r\n"
        "TidalStrength=4;\r\n"
        "killmul=50;\r\n"
        "[Schema 0]\r\n{\r\n"
        "Type=Network 1;\r\n"
        "aiprofile=DEFAULT;\r\n"
        "SurfaceMetal=3;\r\n"
        "MohoMetal=30;\r\n"
        "[specials]\r\n{\r\n"
        "[special0]\r\n{\r\n"
        "specialwhat=StartPos1;\r\n"
        "XPos=10;\r\n"
        "ZPos=20;\r\n"
        "}\r\n}\r\n}\r\n"
        "[Schema 1]\r\n{\r\n"
        "Type=Network 2;\r\n"
        "aiprofile=Metal;\r\n"
        "SurfaceMetal=9;\r\n"
        "customnote=leave-me;\r\n"
        "}\r\n}\r\n";
    auto custom = galaxy::createBlankMap(8, 8);
    custom.otaText.assign(original, original + std::strlen(original));
    custom.starts.push_back(galaxy::StartPosition{1, 10, 20});
    galaxy::MapSettings customSettings = galaxy::readMapSettings(custom);
    expect(customSettings.name == "Keep Me" && customSettings.glamour == "shot", "reads name and glamour");
    expect(customSettings.tidalStrength == 4 && customSettings.aiProfile == "DEFAULT" && customSettings.surfaceMetal == 3, "reads schema 0");
    customSettings.name = "New Name";
    customSettings.tidalStrength = 40;
    customSettings.surfaceMetal = 12;
    customSettings.aiProfile = "SeaBattle";
    customSettings.mohoMetal = 44;
    galaxy::applyMapSettings(custom, customSettings);
    galaxy::applyMapSettings(custom, galaxy::readMapSettings(custom));
    const std::string rewritten(custom.otaText.begin(), custom.otaText.end());
    expect(rewritten.find("glamour=shot;") != std::string::npos, "glamour stays");
    expect(rewritten.find("customnote=leave-me;") != std::string::npos, "unknown schema key stays");
    expect(rewritten.find("specialwhat=StartPos1;") != std::string::npos, "start stays in the ota");
    expect(rewritten.find("TidalStrength=40;") != std::string::npos, "wind key keeps its spelling");
    expect(countKey(rewritten, "tidalstrength=") == 1, "tide key is not duplicated");
    expect(countKey(rewritten, "surfacemetal=") == 2, "both variants get surface metal");
    expect(countKey(rewritten, "mohometal=") == 2, "moho is added once to the second variant");
    expect(countKey(rewritten, "aiprofile=") == 2, "both variants get the ai profile");
    const galaxy::MapSettings again = galaxy::readMapSettings(custom);
    expect(again.name == "New Name" && again.tidalStrength == 40 && again.surfaceMetal == 12, "rewritten settings read back");
    expect(again.aiProfile == "SeaBattle" && again.mohoMetal == 44 && again.glamour == "shot", "profile and glamour read back");
    galaxy::saveMapFile(custom, std::filesystem::temp_directory_path() / "galaxy-map-settings-custom.ufo");
    const galaxy::LoadedMap roundTrip = galaxy::loadMapFile(std::filesystem::temp_directory_path() / "galaxy-map-settings-custom.ufo");
    const std::string savedText(roundTrip.otaText.begin(), roundTrip.otaText.end());
    expect(roundTrip.starts.size() == 1 && roundTrip.starts[0].x == 10 && roundTrip.starts[0].y == 20, "start survives save");
    expect(savedText.find("customnote=leave-me;") != std::string::npos, "unknown key survives save");
    expect(galaxy::readMapSettings(roundTrip).aiProfile == "SeaBattle", "saved profile");
}

void testEditorSettings() {
    const auto path = std::filesystem::temp_directory_path() / "galaxy-editor-settings.json";
    std::filesystem::remove(path);
    const galaxy::EditorSettings missing = galaxy::loadEditorSettings(path);
    expect(missing.previewSize == 128 && missing.heightGridSize == 32, "missing settings use defaults");
    expect(missing.sidebarFontPercent == 100 && missing.autosaveMinutes == 60 && missing.autosaveBackups == 5, "missing autosave defaults");

    galaxy::EditorSettings settings;
    settings.previewSize = 96;
    settings.heightGridSize = 48;
    settings.sidebarFontPercent = 125;
    settings.autosaveMinutes = 3;
    settings.autosaveBackups = 7;
    galaxy::saveEditorSettings(path, settings);
    const galaxy::EditorSettings loaded = galaxy::loadEditorSettings(path);
    expect(loaded.previewSize == 96 && loaded.heightGridSize == 48, "settings preview and grid");
    expect(loaded.sidebarFontPercent == 125 && loaded.autosaveMinutes == 3 && loaded.autosaveBackups == 7, "settings font and autosave");

    settings.previewSize = 9999;
    settings.heightGridSize = 50;
    settings.sidebarFontPercent = 10;
    settings.autosaveMinutes = 0;
    settings.autosaveBackups = 100;
    galaxy::saveEditorSettings(path, settings);
    const galaxy::EditorSettings clamped = galaxy::loadEditorSettings(path);
    expect(clamped.previewSize == 256 && clamped.heightGridSize == 48, "settings are clamped");
    expect(clamped.sidebarFontPercent == 75 && clamped.autosaveMinutes == 1 && clamped.autosaveBackups == 20, "font and autosave are clamped");

    {
        std::ofstream broken(path, std::ios::trunc);
        broken << "{ not json";
    }
    const galaxy::EditorSettings fallback = galaxy::loadEditorSettings(path);
    expect(fallback.previewSize == 128 && fallback.autosaveMinutes == 60, "broken settings use defaults");
    std::filesystem::remove(path);
    expect(!galaxy::editorSettingsPath().empty(), "settings path is set");
}

void testLanguage() {
    expect(galaxy::languageCount() == 15, "fifteen locales ship with the editor");
    expect(std::string(galaxy::languageAt(0).id) == "en", "English is the first locale");
    expect(std::string(galaxy::languageAt(1).nativeName) == "简体中文", "Chinese is named in Chinese");
    expect(std::string(galaxy::languageAt(7).nativeName) == "한국어", "Korean is named in Korean");
    expect(!galaxy::isKnownLanguage("") && !galaxy::isKnownLanguage("de") && !galaxy::isKnownLanguage("french"), "an empty or unknown id is not a saved language");
    expect(galaxy::isKnownLanguage("zh-CN") && galaxy::isKnownLanguage("nb"), "shipped ids are recognized");

    galaxy::setActiveLanguage("fr");
    expect(std::string(galaxy::activeLanguage()) == "fr", "French becomes the active language");
    expect(std::string(galaxy::text(galaxy::Text::MenuFile)) == "Fichier", "the File menu is translated");
    expect(std::string(galaxy::text(galaxy::Text::Undo)) == "Défaire", "French undo is not the same word as cancel");
    expect(std::string(galaxy::text(galaxy::Text::Cancel)) == "Annuler", "French cancel stays Annuler");
    galaxy::setActiveLanguage("nope");
    expect(std::string(galaxy::activeLanguage()) == "fr", "an unknown id leaves the active language alone");
    expect(std::string(galaxy::textIn("zz", galaxy::Text::MenuFile)) == "File", "an unknown locale falls back to English");
    expect(std::string(galaxy::textIn("pl", galaxy::Text::Cancel)) == "Anuluj", "a named locale can be read without activating it");

    galaxy::setActiveLanguage("pl");
    expect(galaxy::formatText(galaxy::Text::SplashCount, {"3", "10"}) == "3 z 10", "format tokens follow the translation");
    for (int language = 0; language < galaxy::languageCount(); ++language) {
        const char* id = galaxy::languageAt(language).id;
        for (int row = 0; row < static_cast<int>(galaxy::Text::Count); ++row) {
            const char* line = galaxy::textIn(id, static_cast<galaxy::Text>(row));
            if (line == nullptr || line[0] == '\0') {
                expect(false, std::string("missing translation ") + id + " row " + std::to_string(row));
            }
        }
    }
    const std::string& corpus = galaxy::translationCorpus();
    expect(corpus.find("简体中文") != std::string::npos && corpus.find("한국어") != std::string::npos && corpus.find("Беларуская") != std::string::npos, "the font corpus covers the picker names");

    const auto path = std::filesystem::temp_directory_path() / "galaxy-editor-language-test.json";
    std::filesystem::remove(path);
    expect(galaxy::loadEditorSettings(path).language.empty(), "a missing settings file has no language yet");
    galaxy::EditorSettings settings;
    settings.language = "zh-CN";
    settings.previewSize = 64;
    galaxy::saveEditorSettings(path, settings);
    const galaxy::EditorSettings loaded = galaxy::loadEditorSettings(path);
    expect(loaded.language == "zh-CN" && loaded.previewSize == 64, "the language is stored with the other settings");
    {
        std::ofstream out(path, std::ios::trunc);
        out << "{ \"previewSize\": 80 }";
    }
    const galaxy::EditorSettings older = galaxy::loadEditorSettings(path);
    expect(older.language.empty() && older.previewSize == 80, "a settings file from before languages has no language key");
    {
        std::ofstream out(path, std::ios::trunc);
        out << "{ \"language\": \"french\", \"previewSize\": 96 }";
    }
    const galaxy::EditorSettings unknown = galaxy::loadEditorSettings(path);
    expect(unknown.language == "french" && !galaxy::isKnownLanguage(unknown.language), "an unrecognized saved language is kept and still counts as unset");
    std::filesystem::remove(path);
    galaxy::setActiveLanguage("en");
}

void testVersion() {
    const std::string version = galaxy::versionString();
    int numbers = 0;
    bool shapeOk = !version.empty() && std::isdigit(static_cast<unsigned char>(version.front())) != 0 && std::isdigit(static_cast<unsigned char>(version.back())) != 0;
    for (const char c : version) {
        if (c == '.') {
            ++numbers;
        } else if (std::isdigit(static_cast<unsigned char>(c)) == 0) {
            shapeOk = false;
        }
    }
    expect(shapeOk && numbers == 2, "version looks like 1.0.0, got " + version);
    std::ifstream versionFile(std::filesystem::path(GALAXY_SOURCE_DIR) / "VERSION");
    std::string fileVersion;
    std::getline(versionFile, fileVersion);
    expect(fileVersion == version, "the compiled-in version matches the VERSION file");
    expect(galaxy::applicationTitle() == "Galaxy Editor v" + version, "the title is the name followed by v and the version");
    expect(galaxy::updateCheckBody("1.1.7", "macOS", "macOS 27.0.1", false)
            == "{\"current_version\":\"1.1.7\",\"is_the_second_time_checked\":false,\"platform\":\"macOS\",\"operating_system\":\"macOS 27.0.1\"}",
        "the first update check names the version, platform and system");
    expect(galaxy::updateCheckBody("1.1.7", "macOS", "macOS 27.0.1", true)
            == "{\"current_version\":\"1.1.7\",\"is_the_second_time_checked\":true,\"platform\":\"macOS\",\"operating_system\":\"macOS 27.0.1\"}",
        "a later update check uses the same body with the later flag set");
}

void testAppearanceSettings() {
    const auto settingsPath = std::filesystem::temp_directory_path() / "galaxy-editor-appearance-test.json";
    galaxy::EditorSettings saved;
    expect(saved.appearance == 0, "appearance defaults to following the system");
    saved.appearance = 2;
    galaxy::saveEditorSettings(settingsPath, saved);
    expect(galaxy::loadEditorSettings(settingsPath).appearance == 2, "appearance survives a save and load");
    saved.appearance = 1;
    galaxy::saveEditorSettings(settingsPath, saved);
    expect(galaxy::loadEditorSettings(settingsPath).appearance == 1, "light appearance survives a save and load");
    {
        std::ofstream out(settingsPath, std::ios::trunc);
        out << "{ \"appearance\": 9 }";
    }
    expect(galaxy::loadEditorSettings(settingsPath).appearance == 2, "an out-of-range appearance is clamped");
    {
        std::ofstream out(settingsPath, std::ios::trunc);
        out << "{ \"previewSize\": 64 }";
    }
    expect(galaxy::loadEditorSettings(settingsPath).appearance == 0, "a settings file from before dark mode follows the system");
    std::error_code ignored;
    std::filesystem::remove(settingsPath, ignored);
}

void testSeaSettings() {
    const auto settingsPath = std::filesystem::temp_directory_path() / "galaxy-editor-sea-test.json";
    galaxy::EditorSettings saved;
    expect(saved.seaOpacity > 0 && saved.seaOpacity < 100, "the sea is translucent by default");
    saved.seaOpacity = 72;
    saved.seaColor = 0x12AB34;
    saved.randomMapFontSize = 20;
    expect(saved.minimapPercent == 100, "the minimap starts at its smallest size");
    saved.minimapPercent = 137;
    galaxy::saveEditorSettings(settingsPath, saved);
    const galaxy::EditorSettings loaded = galaxy::loadEditorSettings(settingsPath);
    expect(loaded.seaOpacity == 72, "sea opacity survives a save and load");
    expect(loaded.seaColor == 0x12AB34, "sea color survives a save and load");
    expect(loaded.randomMapFontSize == 20, "the script font size survives a save and load");
    expect(loaded.minimapPercent == 137, "the minimap size survives a save and load");
    {
        std::ofstream out(settingsPath, std::ios::trunc);
        out << "{ \"seaOpacity\": 400, \"seaColor\": -5, \"minimapPercent\": 300 }";
    }
    const galaxy::EditorSettings clamped = galaxy::loadEditorSettings(settingsPath);
    expect(clamped.seaOpacity == 100, "an out-of-range sea opacity is clamped");
    expect(clamped.seaColor == 0, "an out-of-range sea color is clamped");
    expect(clamped.minimapPercent == 150, "the minimap is never more than half as big again");
    {
        std::ofstream out(settingsPath, std::ios::trunc);
        out << "{ \"previewSize\": 64 }";
    }
    expect(galaxy::loadEditorSettings(settingsPath).seaColor == galaxy::EditorSettings().seaColor, "a settings file from before 3D mode gets the default sea");
    std::error_code ignored;
    std::filesystem::remove(settingsPath, ignored);
}

void testOrbitCamera() {
    const auto close = [](float a, float b, float tolerance = 0.01f) { return std::fabs(a - b) <= tolerance; };
    const auto project = [](const galaxy::OrbitCamera& camera, float x, float y, float z, float out[3]) {
        float matrix[16];
        camera.viewProjection(1.5f, matrix);
        const float cx = matrix[0] * x + matrix[4] * y + matrix[8] * z + matrix[12];
        const float cy = matrix[1] * x + matrix[5] * y + matrix[9] * z + matrix[13];
        const float cz = matrix[2] * x + matrix[6] * y + matrix[10] * z + matrix[14];
        const float cw = matrix[3] * x + matrix[7] * y + matrix[11] * z + matrix[15];
        out[0] = cx / cw;
        out[1] = cy / cw;
        out[2] = cz / cw;
        return cw;
    };

    galaxy::OrbitCamera camera;
    camera.frame(2048.0f, 1024.0f);
    expect(close(camera.targetX, 1024.0f) && close(camera.targetZ, 512.0f), "framing looks at the middle of the map");
    float eye[3];
    camera.eye(eye);
    expect(eye[1] > 0.0f && eye[2] > camera.targetZ && close(eye[0], camera.targetX), "the camera starts south of the map, looking north");

    float ndc[3];
    float w = project(camera, camera.targetX, camera.targetY, camera.targetZ, ndc);
    expect(w > 0.0f && close(ndc[0], 0.0f) && close(ndc[1], 0.0f), "the target sits in the middle of the view");
    expect(ndc[2] > -1.0f && ndc[2] < 1.0f, "the target is inside the depth range");
    w = project(camera, camera.targetX + 300.0f, 0.0f, camera.targetZ, ndc);
    expect(w > 0.0f && ndc[0] > 0.0f, "east of the target appears on the right");
    w = project(camera, camera.targetX, 0.0f, camera.targetZ - 300.0f, ndc);
    expect(w > 0.0f && ndc[1] > 0.0f, "north of the target appears higher on the screen");
    w = project(camera, camera.targetX, 200.0f, camera.targetZ, ndc);
    expect(w > 0.0f && ndc[1] > 0.0f, "higher ground appears higher on the screen");
    for (const float corner : {0.0f, 2048.0f}) {
        project(camera, corner, 0.0f, 0.0f, ndc);
        expect(ndc[2] > -1.0f && ndc[2] < 1.0f, "the map corners are inside the depth range");
    }

    const float yawBefore = camera.yaw;
    camera.orbit(100.0f, 0.0f);
    expect(camera.yaw != yawBefore, "dragging sideways turns the camera");
    camera.orbit(0.0f, 100000.0f);
    expect(camera.pitch <= galaxy::OrbitCamera::kMaxPitch, "the camera cannot go past straight down");
    camera.orbit(0.0f, -100000.0f);
    expect(camera.pitch >= galaxy::OrbitCamera::kMinPitch, "the camera cannot go below the ground");

    camera.frame(2048.0f, 1024.0f);
    const float distance = camera.distance;
    camera.zoom(1.0f);
    expect(camera.distance < distance, "scrolling forward moves closer");
    camera.zoom(-1.0f);
    expect(close(camera.distance, distance, 0.5f), "scrolling back returns to the same distance");
    for (int i = 0; i < 200; ++i) {
        camera.zoom(5.0f);
    }
    expect(camera.distance > 0.0f, "zooming in stops before the target");
    for (int i = 0; i < 200; ++i) {
        camera.zoom(-5.0f);
    }
    expect(camera.distance < camera.reach * 10.0f, "zooming out stops");

    camera.frame(2048.0f, 1024.0f);
    camera.move(1.0f, 0.0f, 0.5f, false);
    expect(camera.targetZ < 512.0f && close(camera.targetX, 1024.0f), "forward moves the target north when facing north");
    camera.frame(2048.0f, 1024.0f);
    camera.move(0.0f, 1.0f, 0.5f, false);
    expect(camera.targetX > 1024.0f && close(camera.targetZ, 512.0f), "right moves the target east when facing north");
    camera.frame(2048.0f, 1024.0f);
    camera.turn(1.5707963f);
    camera.move(1.0f, 0.0f, 0.5f, false);
    expect(camera.targetX < 1024.0f && close(camera.targetZ, 512.0f, 0.5f), "forward follows the camera after turning");

    camera.frame(2048.0f, 1024.0f);
    camera.pan(50.0f, 0.0f, 800.0f);
    expect(camera.targetX < 1024.0f, "dragging right slides the ground to the right");
    camera.frame(2048.0f, 1024.0f);
    camera.pan(0.0f, -50.0f, 800.0f);
    expect(camera.targetZ > 512.0f, "dragging up slides the ground up");
    camera.targetX = -500.0f;
    camera.targetZ = 99999.0f;
    camera.keepOver(2048.0f, 1024.0f);
    expect(camera.targetX == 0.0f && camera.targetZ == 1024.0f, "the target stays over the map");
}

void testGameFolder() {
    const auto directory = std::filesystem::temp_directory_path() / "galaxy-game-folder-test";
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    std::filesystem::create_directories(directory / "nested");
    for (const char* name : {"totala1.hpi", "Rev31.GP3", "ccdata.ccx", "extras.gpf", "readme.txt", "map.ufo"}) {
        std::ofstream(directory / name) << "x";
    }
    std::ofstream(directory / "nested" / "inner.hpi") << "x";

    const auto found = galaxy::TilesetLibrary::archivePathsIn(directory);
    expect(found.size() == 4, "the game folder scan finds the four archive types and nothing else");
    expect(!found.empty() && found.front().filename() == "ccdata.ccx" && found.back().filename() == "totala1.hpi", "archives come back in name order");
    for (const auto& path : found) {
        expect(path.parent_path() == directory, "the scan stays in the game folder: " + path.string());
    }
    expect(galaxy::TilesetLibrary::archivePathsIn(directory / "missing").empty(), "a missing folder has no archives");
    expect(galaxy::TilesetLibrary::archivePathsIn({}).empty(), "an unset folder has no archives");

    {
        const auto game = directory / "ta";
        const auto program = directory / "program";
        std::filesystem::create_directories(game);
        std::filesystem::create_directories(program);
        for (const char* name : {"worlds.hpi", "totala1.hpi"}) {
            std::ofstream(game / name) << "x";
        }
        for (const char* name : {"WORLDS.HPI", "TotalA1.hpi", "MyTiles.hpi", "readme.txt"}) {
            std::ofstream(program / name) << "x";
        }
        const auto both = galaxy::TilesetLibrary::archivePathsFor(game, program);
        expect(both.size() == 3, "program-folder archives that repeat a game archive name are skipped");
        expect(both.size() == 3 && both[0].parent_path() == game && both[1].parent_path() == game, "the game folder's archives come first");
        expect(both.size() == 3 && both[2] == program / "MyTiles.hpi", "a user's own archive beside the program still loads");
        expect(galaxy::TilesetLibrary::archivePathsFor({}, program).size() == 3, "with no game folder every program-folder archive loads");
        expect(galaxy::TilesetLibrary::archivePathsFor(game, {}).size() == 2, "with no program folder only the game folder loads");
        expect(galaxy::TilesetLibrary::archivePathsFor(game, game).size() == 2, "the same folder twice loads each archive once");
        expect(galaxy::TilesetLibrary::archivePathsFor({}, {}).empty(), "no folders means no archives");
        expect(!galaxy::programDirectory().empty(), "the program folder is known");
        expect(galaxy::folderBesideAppBundle("/Applications/Galaxy Editor/GalaxyEditor.app/Contents/MacOS") == "/Applications/Galaxy Editor",
            "an app bundle uses the folder that holds the .app");
        expect(galaxy::folderBesideAppBundle("/Users/me/build/GalaxyEditor.app/Contents/MacOS") == "/Users/me/build", "a bundle in a build folder uses the build folder");
        expect(galaxy::folderBesideAppBundle("/Users/me/build") == "/Users/me/build", "a plain executable folder is unchanged");
        expect(galaxy::folderBesideAppBundle("/Users/me/Contents/MacOS") == "/Users/me/Contents/MacOS", "a Contents/MacOS folder outside an .app is unchanged");
    }

    galaxy::TilesetLibrary library;
    expect(library.archives().empty(), "an empty library has no archives");
    library.clear();
    expect(library.archives().empty(), "clearing an empty library is fine");

    galaxy::EditorSettings fresh;
    expect(fresh.gameFolder.empty() && !fresh.gameFolderAsked, "the game folder starts unset and unasked");
    expect(galaxy::shouldAskForGameFolder(fresh), "an unset, unasked folder is asked about");
    fresh.gameFolderAsked = true;
    expect(!galaxy::shouldAskForGameFolder(fresh), "a folder that was skipped is not asked about again");
    fresh.gameFolder = directory;
    expect(!galaxy::shouldAskForGameFolder(fresh), "a saved folder that exists is not asked about");
    fresh.gameFolder = directory / "gone";
    expect(galaxy::shouldAskForGameFolder(fresh), "a saved folder that no longer exists is asked about");

    const auto settingsPath = std::filesystem::temp_directory_path() / "galaxy-game-folder-settings.json";
    galaxy::EditorSettings saved;
    saved.gameFolder = galaxy::pathFromUtf8("C:\\Games\\Total \"Annihilation\"\\caf\xC3\xA9");
    saved.gameFolderAsked = true;
    galaxy::saveEditorSettings(settingsPath, saved);
    const galaxy::EditorSettings loaded = galaxy::loadEditorSettings(settingsPath);
    expect(galaxy::pathToUtf8(loaded.gameFolder) == "C:\\Games\\Total \"Annihilation\"\\caf\xC3\xA9", "backslashes, quotes, and accents survive a save and load");
    expect(loaded.gameFolderAsked, "the asked flag survives a save and load");
    expect(loaded.previewSize == saved.previewSize && loaded.appearance == saved.appearance, "other settings are unchanged by the game folder");

    {
        std::ofstream out(settingsPath, std::ios::trunc);
        out << "{ \"gameFolder\": \"/Games/TA\\u0020Folder\", \"gameFolderAsked\": false }";
    }
    const galaxy::EditorSettings escaped = galaxy::loadEditorSettings(settingsPath);
    expect(galaxy::pathToUtf8(escaped.gameFolder) == "/Games/TA Folder" && !escaped.gameFolderAsked, "a hand-written unicode escape and a false flag are read");
    {
        std::ofstream out(settingsPath, std::ios::trunc);
        out << "{ \"gameFolder\": \"/Games/unterminated }";
    }
    expect(galaxy::loadEditorSettings(settingsPath).gameFolder.empty(), "an unterminated folder string is ignored");
    {
        std::ofstream out(settingsPath, std::ios::trunc);
        out << "{ \"previewSize\": 64 }";
    }
    const galaxy::EditorSettings older = galaxy::loadEditorSettings(settingsPath);
    expect(older.gameFolder.empty() && !older.gameFolderAsked, "a settings file from before the game folder leaves it unset");

    std::filesystem::remove(settingsPath, ignored);
    std::filesystem::remove_all(directory, ignored);
}

void testFavorites() {
    using namespace galaxy;
    expect(isFavoritesArchiveName("GE-Favorites-FirstOne.hpi"), "favorites archive name");
    expect(isFavoritesArchiveName("ge-favorites-two words.HPI"), "favorites archive name ignores case");
    expect(!isFavoritesArchiveName("GE-Favorites-.hpi"), "favorites archive needs a name");
    expect(!isFavoritesArchiveName("GE-Favorites-One.ccx"), "favorites archive is an hpi");
    expect(!isFavoritesArchiveName("Acid_New_1.hpi"), "tileset is not a favorites archive");
    expect(!isFavoritesArchiveName("My-GE-Favorites-One.hpi"), "prefix must start the name");
    expect(favoritesArchiveFilename("  FirstOne ") == "GE-Favorites-FirstOne.hpi", "favorites file name");
    expect(favoritesArchiveName("GE-Favorites-FirstOne.hpi") == "FirstOne", "favorites archive name part");
    expect(favoriteTileFileName("  Cliff.sct ") == "Cliff", "file name drops a trailing sct");
    expect(favoriteTileFileName("Cliff.SCT") == "Cliff", "file name extension ignores case");
    expect(favoriteTileFileName("  Rivers  ") == "Rivers", "file name is trimmed");
    expect(favoriteTileFileName(".sct").empty(), "only an extension is not a name");
    expect(favoriteTileFileName("Cliff.sct.bak") == "Cliff.sct.bak", "a different extension stays");
    expect(favoritesNameProblem("Rivers").empty(), "plain name is fine");
    expect(favoritesNameProblem("Sm Lakes").empty(), "name with a space is fine");
    expect(!favoritesNameProblem("   ").empty(), "blank name is refused");
    expect(!favoritesNameProblem("a/b").empty(), "slash is refused");
    expect(!favoritesNameProblem("a:b").empty(), "colon is refused");
    expect(!favoritesNameProblem(std::string(65, 'x')).empty(), "long name is refused");
    expect(!favoritesNameProblem(".hidden").empty(), "leading period is refused");

    // A 3 x 2 section with three tile pictures, a gradient of heights, and a varied grid.
    SectionStamp stamp;
    stamp.tileWidth = 3;
    stamp.tileHeight = 2;
    stamp.tileCount = 3;
    stamp.indices = {0, 1, 2, 2, 1, 0};
    stamp.tileImages.resize(3 * 1024);
    for (std::size_t i = 0; i < stamp.tileImages.size(); ++i) {
        stamp.tileImages[i] = static_cast<std::uint8_t>(i / 1024 * 60 + 10 + (i % 7));
    }
    stamp.heights.resize(static_cast<std::size_t>(3 * 2 * 2 * 2));
    for (std::size_t i = 0; i < stamp.heights.size(); ++i) {
        stamp.heights[i] = static_cast<std::uint8_t>(i * 5);
    }
    stamp.tileMask = {1, 0, 1, 1, 1, 1};

    const std::vector<std::uint8_t> bytes = writeSectionStamp(stamp);
    const SectionStamp back = loadSectionStamp(bytes);
    expect(back.version == 3, "written section is version 3");
    expect(back.tileWidth == 3 && back.tileHeight == 2 && back.tileCount == 3, "written section size");
    expect(back.indices == stamp.indices, "written section tile grid");
    expect(back.tileImages == stamp.tileImages, "written section tile pictures");
    expect(back.heights == stamp.heights, "written section heights");
    expect(back.minimap.size() == 128u * 128u, "written section minimap size");
    expect(back.minimap == buildSectionMinimap(stamp), "written section minimap matches");
    // 96 x 64 pixels fit into 128 wide: the picture is 128 x 85 in the top-left corner.
    expect(back.minimap[0] == stamp.tileImages[0], "minimap starts at the first tile");
    expect(back.minimap[84 * 128 + 127] != 0 || back.minimap[84 * 128 + 126] != 0, "minimap fills its proportions");
    expect(back.minimap[100 * 128] == 0, "minimap is padded below a wide section");

    SectionStamp heightsOnly = stamp;
    heightsOnly.heightsOnly = true;
    bool refused = false;
    try {
        writeSectionStamp(heightsOnly);
    } catch (const std::exception&) {
        refused = true;
    }
    expect(refused, "heights-only stamp cannot be written");

    const std::filesystem::path path = std::filesystem::temp_directory_path() / "GE-Favorites-GalaxyTest.hpi";
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    createFavoritesArchive(path);
    TilesetArchive blank = openTilesetArchive(path);
    expect(blank.sections.empty(), "new favorites archive holds no tiles");
    bool overwrote = true;
    try {
        createFavoritesArchive(path);
    } catch (const std::exception&) {
        overwrote = false;
    }
    expect(!overwrote, "creating a favorites archive does not replace one");

    expect(addFavoriteSection(path, "Mine", "Rivers", stamp) == "Rivers01", "first tile name");
    expect(addFavoriteSection(path, "Mine", "Rivers", stamp) == "Rivers02", "second tile name");
    expect(addFavoriteSection(path, "mine", "rivers", stamp) == "rivers03", "names match without regard to case");
    expect(addFavoriteSection(path, "Mine", "Sm Lakes", stamp) == "Sm Lakes01", "other subcategory numbers from one");
    expect(addFavoriteSection(path, "Other", "Rivers", stamp) == "Rivers01", "other category numbers from one");

    TilesetLibrary library;
    const std::size_t at = library.refreshArchive(path);
    expect(at == 0 && library.archives().size() == 1, "refresh adds a new archive");
    expect(library.sectionCount() == 5, "five favorites listed");
    const auto counts = library.archives()[0].categoryCounts();
    expect(counts.at("Mine").at("Rivers") == 2 && counts.at("mine").at("rivers") == 1, "favorites keep their folders");
    expect(counts.at("Mine").at("Sm Lakes") == 1 && counts.at("Other").at("Rivers") == 1, "favorites categories");
    const TilesetArchive& listed = library.archives()[0];
    const HpiFile* file = listed.archive().find("sections/Mine/Sm Lakes/Sm Lakes01.sct");
    expect(file != nullptr, "favorite is stored at sections/category/subcategory/name.sct");
    if (file != nullptr) {
        expect(loadSectionStamp(listed.archive().extract(*file)).indices == stamp.indices, "stored favorite reads back");
    }
    expect(nextFavoriteSectionName(path, "Mine", "Ponds") == "Ponds01", "next name starts at one");
    expect(nextFavoriteSectionName(path, "Mine", "Rivers") == "Rivers04", "next name skips names in use");
    expect(nextFavoriteSectionName(path, "bad/name", "Ponds").empty(), "next name needs a usable category");

    removeFavoriteSection(path, "sections/Mine/Rivers/Rivers01.sct");
    expect(library.refreshArchive(path) == 0 && library.sectionCount() == 4, "refresh replaces the archive in place");
    expect(library.archives()[0].archive().find("sections/Mine/Rivers/Rivers02.sct") != nullptr, "other tiles stay");
    expect(addFavoriteSection(path, "Mine", "Rivers", stamp) == "Rivers01", "a freed name is reused");

    expect(addFavoriteSection(path, "Mine", "Rivers", stamp, "  Cliff.sct ") == "Cliff", "custom tile name");
    expect(openTilesetArchive(path).archive().find("sections/Mine/Rivers/Cliff.sct") != nullptr, "custom name is the file name");
    bool duplicateName = false;
    try {
        addFavoriteSection(path, "mine", "rivers", stamp, "cliff");
    } catch (const std::exception&) {
        duplicateName = true;
    }
    expect(duplicateName, "a file name already in that subcategory is refused");
    expect(addFavoriteSection(path, "Mine", "Cliffs", stamp, "Rivers01") == "Rivers01", "custom name can differ from the subcategory");
    expect(addFavoriteSection(path, "Mine", "Cliffs", stamp) == "Cliffs01", "an empty file name is still numbered");
    expect(addFavoriteSection(path, "Mine", "Rivers", stamp, "   ") == "Rivers04", "a blank file name is numbered");
    bool badName = false;
    try {
        addFavoriteSection(path, "Mine", "Rivers", stamp, "no/slash");
    } catch (const std::exception&) {
        badName = true;
    }
    expect(badName, "a file name with a slash is refused");
    expect(openTilesetArchive(path).archive().find("sections/Mine/Rivers/no/slash.sct") == nullptr, "a refused name is not written");

    expect(renameTilesetSection(path, "sections/Mine/Rivers/Cliff.sct", "  Water.sct ") == "Water", "a tile can be renamed");
    {
        const TilesetArchive renamed = openTilesetArchive(path);
        const HpiFile* water = renamed.archive().find("sections/Mine/Rivers/Water.sct");
        expect(water != nullptr && water->path.find("Water.sct") != std::string::npos, "renamed tile uses the new file name");
        expect(renamed.archive().find("sections/Mine/Rivers/Cliff.sct") == nullptr, "the old file name is gone");
        expect(renamed.archive().find("GE-Favorites.txt") != nullptr, "renaming one tile leaves the other files");
        if (water != nullptr) {
            expect(loadSectionStamp(renamed.archive().extract(*water)).indices == stamp.indices, "a renamed tile keeps its pictures");
        }
    }
    bool renamedOnto = false;
    try {
        renameTilesetSection(path, "sections/Mine/Rivers/Water.sct", "Rivers02");
    } catch (const std::exception&) {
        renamedOnto = true;
    }
    expect(renamedOnto, "renaming onto a file already there is refused");
    expect(openTilesetArchive(path).archive().find("sections/Mine/Rivers/Water.sct") != nullptr, "a refused rename leaves the file");
    expect(renameTilesetSection(path, "sections/Mine/Rivers/Water.sct", "water") == "water", "a rename can change only the letter case");
    {
        const TilesetArchive renamed = openTilesetArchive(path);
        const HpiFile* water = renamed.archive().find("sections/Mine/Rivers/water.sct");
        expect(water != nullptr && water->path.find("water.sct") != std::string::npos, "the new letter case is stored");
    }
    bool missingRename = false;
    try {
        renameTilesetSection(path, "sections/Mine/Rivers/Nothing.sct", "Pond");
    } catch (const std::exception&) {
        missingRename = true;
    }
    expect(missingRename, "renaming a tile that is not there is an error");

    bool missing = false;
    try {
        removeFavoriteSection(path, "sections/Mine/Rivers/Nothing.sct");
    } catch (const std::exception&) {
        missing = true;
    }
    expect(missing, "removing a tile that is not there is an error");

    for (const char* name : {"Mine/Rivers/Rivers01", "Mine/Rivers/Rivers02", "Mine/Rivers/rivers03", "Mine/Rivers/Rivers04", "Mine/Rivers/water", "Mine/Cliffs/Rivers01", "Mine/Cliffs/Cliffs01", "Mine/Sm Lakes/Sm Lakes01", "Other/Rivers/Rivers01"}) {
        removeFavoriteSection(path, std::string("sections/") + name + ".sct");
    }
    expect(openTilesetArchive(path).sections.empty(), "an archive emptied of tiles still opens");

    expect(addFavoriteSection(path, "Mine", "Rivers", stamp) == "Rivers01", "batch starts from a free name");
    expect(addFavoriteSection(path, "Mine", "Rivers", stamp) == "Rivers02", "batch second tile");
    expect(addFavoriteSection(path, "Other", "Rivers", stamp) == "Rivers01", "batch tile in another category");
    removeFavoriteSections(path, {"sections/Mine/Rivers/Rivers01.sct", "sections/Other/Rivers/Rivers01.sct"});
    {
        const TilesetArchive left = openTilesetArchive(path);
        expect(left.archive().find("sections/Mine/Rivers/Rivers01.sct") == nullptr, "batch delete removes the first tile");
        expect(left.archive().find("sections/Other/Rivers/Rivers01.sct") == nullptr, "batch delete removes a tile in another category");
        expect(left.archive().find("sections/Mine/Rivers/Rivers02.sct") != nullptr, "batch delete leaves the tile that was not chosen");
    }
    bool missingBatch = false;
    try {
        removeFavoriteSections(path, {"sections/Mine/Rivers/Rivers02.sct", "sections/Mine/Rivers/Nothing.sct"});
    } catch (const std::exception&) {
        missingBatch = true;
    }
    expect(missingBatch, "a batch that names a missing tile is refused");
    expect(openTilesetArchive(path).archive().find("sections/Mine/Rivers/Rivers02.sct") != nullptr, "a refused batch leaves every tile");

    std::filesystem::remove(path, ignored);
}

// A PCX header for a picture of width x height with the given layout.
std::vector<std::uint8_t> pcxHeader(int width, int height, int bits, int planes, int bytesPerLine, bool encoded) {
    std::vector<std::uint8_t> file(128, 0);
    file[0] = 0x0A;
    file[1] = 5;
    file[2] = encoded ? 1 : 0;
    file[3] = static_cast<std::uint8_t>(bits);
    file[8] = static_cast<std::uint8_t>((width - 1) & 0xFF);
    file[9] = static_cast<std::uint8_t>((width - 1) >> 8);
    file[10] = static_cast<std::uint8_t>((height - 1) & 0xFF);
    file[11] = static_cast<std::uint8_t>((height - 1) >> 8);
    file[65] = static_cast<std::uint8_t>(planes);
    file[66] = static_cast<std::uint8_t>(bytesPerLine & 0xFF);
    file[67] = static_cast<std::uint8_t>(bytesPerLine >> 8);
    return file;
}

void testPcxImages() {
    using namespace galaxy;
    const auto pixel = [](const PcxImage& image, int x, int y) {
        const std::uint8_t* p = image.rgba.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x)) * 4;
        return std::array<int, 4>{p[0], p[1], p[2], p[3]};
    };

    // 8-bit paletted, run-length encoded, 3 x 2 with a padded line of 4 bytes, palette at the end.
    {
        std::vector<std::uint8_t> file = pcxHeader(3, 2, 8, 1, 4, true);
        // Row 0: a run of three 1s, then the pad byte 0. Row 1: 2, 0xC5 (a literal needs a run of
        // one), 7, pad. The run of 1s crosses nothing; the pad bytes are part of each line.
        const std::uint8_t pixels[] = {0xC3, 1, 0, 2, 0xC1, 0xC5, 7, 0};
        file.insert(file.end(), std::begin(pixels), std::end(pixels));
        file.push_back(0x0C);
        for (int i = 0; i < 256; ++i) {
            file.push_back(static_cast<std::uint8_t>(i));
            file.push_back(static_cast<std::uint8_t>(255 - i));
            file.push_back(static_cast<std::uint8_t>(i * 3));
        }
        const auto image = decodePcx(file.data(), file.size());
        expect(image.has_value(), "pcx: an 8-bit paletted picture is read");
        if (image) {
            expect(image->width == 3 && image->height == 2 && image->bitsPerPixel == 8, "pcx: size and depth");
            expect(image->rgba.size() == 3 * 2 * 4, "pcx: one RGBA pixel per picture pixel");
            expect((pixel(*image, 0, 0) == std::array<int, 4>{1, 254, 3, 255}), "pcx: run colour from the palette");
            expect((pixel(*image, 2, 0) == std::array<int, 4>{1, 254, 3, 255}), "pcx: run covers the row");
            expect((pixel(*image, 0, 1) == std::array<int, 4>{2, 253, 6, 255}), "pcx: literal byte");
            expect((pixel(*image, 1, 1) == std::array<int, 4>{0xC5, 255 - 0xC5, (0xC5 * 3) & 0xFF, 255}), "pcx: a high byte written as a run of one");
            expect((pixel(*image, 2, 1) == std::array<int, 4>{7, 248, 21, 255}), "pcx: last pixel");
        }

        // A run that is cut off by the palette is not a picture.
        std::vector<std::uint8_t> cut = pcxHeader(3, 2, 8, 1, 4, true);
        cut.insert(cut.end(), {0xC3, 1, 0});
        cut.insert(cut.end(), file.end() - 769, file.end());
        expect(!decodePcx(cut.data(), cut.size()).has_value(), "pcx: too few pixels is refused");
    }

    // A run may carry on into the next line, which some writers do.
    {
        std::vector<std::uint8_t> file = pcxHeader(2, 2, 8, 1, 2, true);
        file.insert(file.end(), {0xC4, 9});
        const auto image = decodePcx(file.data(), file.size());
        expect(image.has_value(), "pcx: a run across lines");
        if (image) expect((pixel(*image, 1, 1) == std::array<int, 4>{9, 9, 9, 255}), "pcx: no palette shows grey indices");
    }

    // 24-bit colour, not encoded, one plane per colour on each line.
    {
        std::vector<std::uint8_t> file = pcxHeader(2, 1, 8, 3, 2, false);
        file.insert(file.end(), {10, 20, 30, 40, 50, 60});
        const auto image = decodePcx(file.data(), file.size());
        expect(image.has_value() && image->bitsPerPixel == 24, "pcx: 24-bit colour");
        if (image) {
            expect((pixel(*image, 0, 0) == std::array<int, 4>{10, 30, 50, 255}), "pcx: 24-bit first pixel");
            expect((pixel(*image, 1, 0) == std::array<int, 4>{20, 40, 60, 255}), "pcx: 24-bit second pixel");
        }
    }

    // 16 colours in four bit planes, palette in the header.
    {
        std::vector<std::uint8_t> file = pcxHeader(2, 1, 1, 4, 1, false);
        file[16 + 5 * 3] = 200;  // colour 5 is red
        file[16 + 10 * 3 + 2] = 100;  // colour 10 is blue
        // Pixel 0 is 5 (planes 0 and 2), pixel 1 is 10 (planes 1 and 3).
        file.insert(file.end(), {0x80, 0x40, 0x80, 0x40});
        const auto image = decodePcx(file.data(), file.size());
        expect(image.has_value() && image->bitsPerPixel == 4, "pcx: 16 colours");
        if (image) {
            expect((pixel(*image, 0, 0) == std::array<int, 4>{200, 0, 0, 255}), "pcx: planar colour 5");
            expect((pixel(*image, 1, 0) == std::array<int, 4>{0, 0, 100, 255}), "pcx: planar colour 10");
        }
    }

    {
        std::vector<std::uint8_t> file = pcxHeader(2, 2, 8, 1, 2, false);
        file.insert(file.end(), {1, 2, 3, 4});
        file[0] = 0x0B;
        expect(!decodePcx(file.data(), file.size()).has_value(), "pcx: wrong magic is refused");
        expect(!decodePcx(file.data(), 50).has_value(), "pcx: a short header is refused");
        file[0] = 0x0A;
        file[66] = 1;
        expect(!decodePcx(file.data(), file.size()).has_value(), "pcx: lines too short for the width are refused");
    }

    // Every PCX in the game's first archive, when it is there.
    const std::filesystem::path totala = std::filesystem::path(GALAXY_SOURCE_DIR) / "build" / "totala1.hpi";
    std::error_code missing;
    if (std::filesystem::exists(totala, missing)) {
        const ArchiveDocument document = ArchiveDocument::open(totala);
        int read = 0;
        int failed = 0;
        for (const std::string& path : document.filePathsUnder("")) {
            std::string lower = path;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower.size() < 4 || lower.compare(lower.size() - 4, 4, ".pcx") != 0) continue;
            const std::vector<std::uint8_t> bytes = document.read(path);
            const auto image = decodePcx(bytes.data(), bytes.size());
            // palettes/GUIPAL.PCX is a bare palette with a .pcx name, so it must be refused.
            if (bytes.empty() || bytes[0] != 0x0A) {
                if (image) ++failed;
                continue;
            }
            if (image && image->width > 0 && image->rgba.size() == static_cast<std::size_t>(image->width) * static_cast<std::size_t>(image->height) * 4) {
                ++read;
            } else {
                ++failed;
                std::cerr << "pcx: could not read " << path << '\n';
            }
        }
        expect(read > 0 && failed == 0, "pcx: every picture in totala1.hpi is read (" + std::to_string(read) + " read, " + std::to_string(failed) + " not)");
    }
}

void testTextPreview() {
    using namespace galaxy;
    expect(hasTextExtension("ARMCV.FBI") && hasTextExtension("units/armcv.fbi"), "text: fbi");
    expect(hasTextExtension("features/all worlds/rocks.TDF") && hasTextExtension("readme.txt"), "text: tdf and txt");
    expect(!hasTextExtension("armcv.pcx") && !hasTextExtension("fbi") && !hasTextExtension(".fbi"), "text: not text names");
    expect(hasBinaryExtension("x.PCX") && hasBinaryExtension("a/b.gaf") && !hasBinaryExtension("a.fbi") && !hasBinaryExtension("noext"), "text: binary names");

    const std::string fbi = "[UNITINFO]\r\n\t{\r\n\tName=V\xC8hicule;\r\n\t}\r\n\x1A";
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(fbi.data());
    expect(looksLikeText(bytes, fbi.size()), "text: an FBI looks like text");
    expect(looksLikeText(nullptr, 0), "text: empty is text");
    const std::uint8_t binary[] = {'A', 'B', 0, 'C'};
    expect(!looksLikeText(binary, sizeof(binary)), "text: a NUL byte is binary");
    std::vector<std::uint8_t> noisy(100, 'a');
    for (int i = 0; i < 10; ++i) noisy[static_cast<std::size_t>(i) * 10] = 0x01;
    expect(!looksLikeText(noisy.data(), noisy.size()), "text: many control characters are binary");

    const DisplayText shown = displayText(bytes, fbi.size());
    expect(shown.text == "[UNITINFO]\n    {\n    Name=V\xC3\x88hicule;\n    }\n", "text: line ends, tabs, Latin-1 and the end-of-file mark: " + shown.text);
    expect(shown.lines == 4 && !shown.truncated, "text: four lines");

    const std::string utf8 = "a\tb\xC3\xA9\tc\rd";
    const DisplayText mixed = displayText(reinterpret_cast<const std::uint8_t*>(utf8.data()), utf8.size());
    expect(mixed.text == "a   b\xC3\xA9  c\nd", "text: UTF-8 kept, tab stops count characters: " + mixed.text);
    expect(mixed.lines == 2, "text: a lone CR ends a line");

    const std::string longer = "0123456789\n0123456789\n";
    const DisplayText cut = displayText(reinterpret_cast<const std::uint8_t*>(longer.data()), longer.size(), 5);
    expect(cut.text == "01234" && cut.truncated && cut.lines == 2, "text: limit cuts the text, lines count the whole file");
}

void testArchiveDocument() {
    using namespace galaxy;
    namespace fs = std::filesystem;
    std::error_code ignored;
    const fs::path work = fs::temp_directory_path() / "ge-archive-document-test";
    fs::remove_all(work, ignored);
    fs::create_directories(work / "in" / "Pack" / "Deep", ignored);
    auto writeText = [](const fs::path& path, const std::string& text) {
        std::ofstream out(path, std::ios::binary);
        out << text;
    };
    auto bytesOfText = [](const std::string& text) { return std::vector<std::uint8_t>(text.begin(), text.end()); };

    expect(normalizeArchivePath("\\a\\\\b//c/") == "a/b/c", "archive path is normalized");
    expect(archiveParentPath("a/b/c") == "a/b" && archiveParentPath("a").empty(), "archive parent path");
    expect(archiveLeafName("a/b/c") == "c" && archiveLeafName("a") == "a", "archive leaf name");
    expect(archivePathIsInside("Maps/x.tnt", "maps") && !archivePathIsInside("Mapsx/x", "maps") && archivePathIsInside("a", ""), "archive path containment");
    expect(archiveNameProblem("ok.txt").empty() && !archiveNameProblem("").empty() && !archiveNameProblem("a/b").empty() && !archiveNameProblem("..").empty(), "archive names are checked");

    // Build a small archive on disk and open it.
    const fs::path first = work / "first.hpi";
    writeHpiArchive(first, {{"maps/One.tnt", bytesOfText("one")},
                            {"maps/Two.ota", bytesOfText("two")},
                            {"units/arm/Peewee.fbi", bytesOfText("peewee")},
                            {"Readme.txt", bytesOfText("readme")}});
    ArchiveDocument doc = ArchiveDocument::open(first);
    expect(!doc.dirty() && !doc.canUndo() && doc.fileCount() == 4, "opened archive is clean");
    expect(doc.displayName() == "first.hpi", "archive display name");
    std::vector<ArchiveItem> top = doc.children("");
    expect(top.size() == 3 && top[0].directory && top[0].name == "maps" && top[1].name == "units" && top[2].name == "Readme.txt", "top level lists folders first");
    expect(top[0].fileCount == 2 && top[0].childCount == 2 && top[1].fileCount == 1 && top[1].childCount == 1, "folder counts");
    expect(top[0].size == 6, "folder size is the total of its files");
    expect(doc.isFolder("MAPS") && doc.isFile("MAPS/one.TNT") && !doc.isFile("maps"), "lookups ignore case");
    expect(doc.canonicalPath("MAPS/new/x") == "maps/new/x" && doc.canonicalPath("units/ARM") == "units/arm", "canonical path uses archive case");
    expect(doc.read("maps/two.ota") == bytesOfText("two"), "file contents read back");
    expect(doc.search("", "pee").size() == 1 && doc.search("maps", "pee").empty() && doc.search("", "arm").size() == 1, "search");

    // Import a folder and a file, then see conflicts.
    writeText(work / "in" / "Pack" / "a.txt", "A");
    writeText(work / "in" / "Pack" / "Deep" / "b.txt", "B");
    writeText(work / "in" / "Pack" / ".DS_Store", "junk");
    writeText(work / "in" / "readme.TXT", "newer readme");
    ImportPlan plan = doc.planImport("maps", {work / "in" / "Pack", work / "in" / "readme.TXT"});
    expect(plan.files.size() == 3 && plan.skipped == 0 && plan.conflicts.empty(), "import plan covers the folder and the file");
    expect(doc.applyImport(plan, false) == 3 && doc.dirty() && doc.canUndo(), "import adds files");
    expect(doc.isFile("maps/Pack/Deep/b.txt") && doc.isFile("maps/readme.TXT") && !doc.isFile("maps/Pack/.DS_Store"), "imported files are in place");
    expect(doc.read("maps/Pack/a.txt") == bytesOfText("A"), "imported contents");
    plan = doc.planImport("MAPS", {work / "in" / "Pack"});
    expect(plan.conflicts.size() == 2, "re-import finds conflicts");
    bool refused = false;
    try {
        doc.applyImport(plan, false);
    } catch (const std::exception&) {
        refused = true;
    }
    expect(refused, "import refuses conflicts unless told to replace");
    writeText(work / "in" / "Pack" / "a.txt", "A2");
    plan = doc.planImport("maps", {work / "in" / "Pack"});
    expect(doc.applyImport(plan, true) == 2 && doc.read("maps/Pack/a.txt") == bytesOfText("A2") && doc.fileCount() == 7, "import replaces on request");
    doc.undo();
    expect(doc.read("maps/Pack/a.txt") == bytesOfText("A") && doc.fileCount() == 7, "undo restores replaced file");
    doc.undo();
    expect(!doc.dirty() && doc.fileCount() == 4 && !doc.canUndo() && doc.canRedo(), "undo back to the opened state is clean");
    doc.redo();
    doc.redo();
    expect(doc.dirty() && doc.fileCount() == 7, "redo repeats the changes");

    // A folder cannot be imported over a file, nor a file over a folder.
    writeText(work / "in" / "Pack.txt", "x");
    expect(doc.planImport("", {work / "in" / "Pack.txt"}).files.size() == 1, "file next to folder of another name is fine");
    fs::create_directories(work / "in2" / "maps", ignored);
    writeText(work / "in2" / "maps" / "z.txt", "z");
    fs::create_directories(work / "in3", ignored);
    writeText(work / "in3" / "units", "file where a folder is");
    plan = doc.planImport("", {work / "in3" / "units"});
    expect(plan.files.empty() && plan.skipped == 1, "a file cannot take a folder's place");

    // Move.
    MovePlan move = doc.planMove({"maps/Pack"}, "units");
    expect(move.problem.empty() && move.moves.size() == 1 && move.moves[0].second == "units/Pack" && move.conflicts.empty(), "move plan");
    expect(doc.applyMove(move, false) == 1 && doc.isFile("units/Pack/Deep/b.txt") && !doc.isFolder("maps/Pack"), "folder moved with its contents");
    expect(!doc.planMove({"units"}, "units/Pack/Deep").problem.empty(), "a folder cannot move into itself");
    expect(!doc.planMove({"units"}, "units").problem.empty(), "a folder cannot move into itself directly");
    expect(doc.planMove({"units/Pack"}, "units").moves.empty(), "moving an item to where it is does nothing");
    expect(doc.planMove({"units", "units/Pack/a.txt"}, "maps").moves.size() == 1, "a selected item inside a selected folder travels with it");
    move = doc.planMove({"maps/readme.TXT"}, "");
    expect(move.conflicts.size() == 1 && move.conflicts[0] == "Readme.txt", "move onto another file is a conflict");
    expect(doc.applyMove(move, true) == 1 && doc.read("Readme.txt") == bytesOfText("newer readme") && !doc.isFile("maps/readme.TXT"), "move can replace");
    move = doc.planMove({"Readme.txt"}, "maps/One.tnt");
    expect(!move.problem.empty(), "a file cannot move into a file");
    doc.undo();
    expect(doc.read("Readme.txt") == bytesOfText("readme") && doc.isFile("maps/readme.TXT"), "undo of a replacing move");

    // Rename and folders.
    doc.rename("maps/One.tnt", "Uno.tnt");
    expect(doc.isFile("maps/Uno.tnt") && !doc.isFile("maps/One.tnt") && doc.read("maps/Uno.tnt") == bytesOfText("one"), "rename a file");
    doc.rename("maps/Uno.tnt", "UNO.tnt");
    expect(doc.find("maps/uno.tnt")->name == "UNO.tnt", "rename may change only the case");
    bool clash = false;
    try {
        doc.rename("maps/UNO.tnt", "two.OTA");
    } catch (const std::exception&) {
        clash = true;
    }
    expect(clash, "rename onto another name is refused");
    doc.rename("units", "Units2");
    expect(doc.isFile("Units2/arm/Peewee.fbi") && !doc.isFolder("units"), "rename a folder");
    const std::string made = doc.createFolder("Units2", "Empty");
    expect(made == "Units2/Empty" && doc.isFolder("units2/empty") && doc.emptyFolderCount() == 1, "new folder");
    bool duplicateFolder = false;
    try {
        doc.createFolder("Units2", "empty");
    } catch (const std::exception&) {
        duplicateFolder = true;
    }
    expect(duplicateFolder, "duplicate folder is refused");

    // Remove.
    expect(doc.remove({"Units2/arm"}) == 1 && !doc.isFile("Units2/arm/Peewee.fbi"), "remove a folder");
    expect(doc.isFolder("Units2"), "the folder that held the removed item stays");
    doc.undo();
    expect(doc.isFile("Units2/arm/Peewee.fbi"), "undo remove");

    // Export.
    const fs::path out = work / "out";
    ExportResult exported = doc.exportTo({"maps"}, out, false);
    expect(exported.files == 3 && exported.skipped == 0, "export a folder");
    expect(fs::exists(out / "maps" / "UNO.tnt") && fs::exists(out / "maps" / "Two.ota"), "exported folder keeps its name");
    expect(!doc.exportConflicts({"maps"}, out).empty(), "export finds files already on disk");
    exported = doc.exportTo({"maps"}, out, false);
    expect(exported.files == 0 && exported.skipped == 3, "export leaves existing files alone");
    exported = doc.exportTo({"maps/Two.ota", "Readme.txt"}, out, false);
    expect(exported.files == 2 && fs::exists(out / "Readme.txt"), "export a single file");
    const fs::path everything = work / "everything";
    exported = doc.exportTo({""}, everything, false);
    expect(exported.files == doc.fileCount() && fs::exists(everything / "Readme.txt"), "export everything writes straight into the folder");
    {
        std::ifstream in(out / "Readme.txt", std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        expect(text == "readme", "exported contents");
    }

    // A hostile name never leaves the export folder.
    const fs::path hostile = work / "hostile.hpi";
    writeHpiArchive(hostile, {{"../escape.txt", bytesOfText("bad")}, {"ok/fine.txt", bytesOfText("good")}, {"bad:name?.txt", bytesOfText("odd")}});
    ArchiveDocument odd = ArchiveDocument::open(hostile);
    const fs::path safeOut = work / "safe" / "inside";
    exported = odd.exportTo({""}, safeOut, false);
    expect(!fs::exists(work / "safe" / "escape.txt") && !fs::exists(work / "escape.txt"), "export never writes outside the folder");
    expect(exported.skipped >= 1 && fs::exists(safeOut / "ok" / "fine.txt") && fs::exists(safeOut / "bad_name_.txt"), "unsafe names are skipped and odd ones renamed");

    // Save, reopen.
    const fs::path saved = work / "saved.hpi";
    doc.saveAs(saved);
    expect(!doc.dirty() && !doc.canUndo() && doc.path() == saved, "saving makes the document clean");
    ArchiveDocument reopened = ArchiveDocument::open(saved);
    expect(reopened.fileCount() == doc.fileCount(), "saved archive has the same files");
    expect(reopened.isFile("Units2/Pack/Deep/b.txt") && reopened.read("Units2/Pack/a.txt") == bytesOfText("A2"), "saved archive keeps imported folders");
    expect(reopened.isFile("Units2/arm/Peewee.fbi") && reopened.read("Units2/arm/Peewee.fbi") == bytesOfText("peewee"), "saved archive keeps moved files");
    expect(reopened.isFile("maps/UNO.tnt"), "saved archive keeps renames");

    // A new archive and the empty case.
    ArchiveDocument blank;
    expect(blank.fileCount() == 0 && !blank.dirty() && blank.children("").empty() && blank.displayName() == "Untitled.hpi", "blank archive");
    bool emptySave = false;
    try {
        blank.saveAs(work / "empty.hpi");
    } catch (const std::exception&) {
        emptySave = true;
    }
    expect(emptySave, "an archive with no files cannot be saved");
    plan = blank.planImport("", {work / "in" / "readme.TXT"});
    blank.applyImport(plan, false);
    blank.saveAs(work / "fresh.hpi");
    expect(ArchiveDocument::open(work / "fresh.hpi").isFile("readme.TXT"), "a blank archive saves after an import");

    fs::remove_all(work, ignored);
}

void testBrushStrokeNames() {
    using namespace galaxy;
    expect(brushStrokeVariation("Base-85-16x16-01", "Base-85", 16) == 1, "base 85 16x16 first variation");
    expect(brushStrokeVariation("base-85-16x16-03", "Base-85", 16) == 3, "stroke name ignores case");
    expect(brushStrokeVariation("Base-219-16x16-04", "Base-219", 16) == 4, "a later variation still matches");
    expect(brushStrokeVariation("Base-0-16x16-01", "Base-0", 16) == 1, "base 0 16x16 stroke");
    expect(brushStrokeVariation("Base-0-16x16-01", "Base-69", 16) < 0, "0 stroke is not a 69 stroke");
    expect(brushStrokeVariation("Base-85-128x128-01", "Base-85", 128) == 1, "128 stroke");
    expect(brushStrokeVariation("Base-85-256x256-01", "Base-85", 256) == 1, "256 stroke");
    expect(brushStrokeVariation("Base-85-512x512-02", "Base-85", 512) == 2, "512 stroke");
    expect(brushStrokeVariation("Base-85-16x16-10", "Base-85", 16) == 10, "variation 10");
    expect(brushStrokeVariation("Base-85-16x16-01", "Base-219", 16) < 0, "85 stroke is not a 219 stroke");
    expect(brushStrokeVariation("Base-85-32x32-01", "Base-85", 16) < 0, "32x32 is not a 16x16 stroke");
    expect(brushStrokeVariation("Base-85-16x16-01", "Base-8", 16) < 0, "paint name must match in full");
    expect(brushStrokeVariation("Base-85-16x16-", "Base-85", 16) < 0, "missing variation");
    expect(brushStrokeVariation("Base-85-16x16-01a", "Base-85", 16) < 0, "variation is only digits");

    expect(transitionVariation("Cliff-High-BR-01", "Cliff-High-BR") == 1, "cliff variation 1");
    expect(transitionVariation("cliff-high-t-04", "Cliff-High-T") == 4, "cliff variation ignores case");
    expect(transitionVariation("Cliff-High-TL-01", "Cliff-High-T") < 0, "a T edge is not a TL corner");
    expect(transitionVariation("Cliff-Low-BR-01", "Cliff-High-BR") < 0, "a low corner is not a high corner");
    expect(transitionVariation("Coast-Water-B-01", "Coast-Water-B") == 1, "coast variation 1");
    expect(transitionVariation("Coast-Land-BL-02", "Coast-Land-BL") == 2, "coast land variation 2");
    expect(transitionVariation("Coast-Water-BL-01", "Coast-Water-B") < 0, "a B edge is not a BL corner");
    expect(transitionVariation("Cliff-High-BR-01", "") < 0, "no piece means no match");

    // Every corner pattern has the piece the tileset names for it.
    expect(cliffPieceName(0).empty() && cliffPieceName(15).empty(), "flat cells need no cliff");
    expect(coastPieceName(0).empty() && coastPieceName(15).empty(), "flat cells need no coast");
    expect(cliffDiagonal(6) && cliffDiagonal(9) && !cliffDiagonal(3), "only the two diagonal masks are diagonal");
    expect(cliffPieceName(8) == "Cliff-High-BR" && cliffPieceName(4) == "Cliff-High-BL", "bottom corners");
    expect(cliffPieceName(2) == "Cliff-High-TR" && cliffPieceName(1) == "Cliff-High-TL", "top corners");
    expect(cliffPieceName(12) == "Cliff-High-B" && cliffPieceName(3) == "Cliff-High-T", "top and bottom edges");
    expect(cliffPieceName(5) == "Cliff-High-L" && cliffPieceName(10) == "Cliff-High-R", "left and right edges");
    expect(cliffPieceName(7) == "Cliff-Low-BR" && cliffPieceName(11) == "Cliff-Low-BL", "low bottom corners");
    expect(cliffPieceName(13) == "Cliff-Low-TR" && cliffPieceName(14) == "Cliff-Low-TL", "low top corners");
    expect(coastPieceName(8) == "Coast-Land-BR" && coastPieceName(1) == "Coast-Land-TL", "land corners");
    expect(coastPieceName(2) == "Coast-Land-TR" && coastPieceName(4) == "Coast-Land-BL", "more land corners");
    expect(coastPieceName(12) == "Coast-Water-T" && coastPieceName(3) == "Coast-Water-B", "water along the top and bottom");
    expect(coastPieceName(5) == "Coast-Water-R" && coastPieceName(10) == "Coast-Water-L", "water along the right and left");
    expect(coastPieceName(7) == "Coast-Water-BR" && coastPieceName(11) == "Coast-Water-BL", "water in the bottom corners");
    expect(coastPieceName(13) == "Coast-Water-TR" && coastPieceName(14) == "Coast-Water-TL", "water in the top corners");
    expect(transitionPieceName(TransitionStyle::Coast, 8) == "Coast-Land-BR" && transitionPieceName(TransitionStyle::Cliff, 8) == "Cliff-High-BR", "coast and cliff families name their pieces");
    expect(transitionPieceName(TransitionStyle::ShallowCoast, 8) == "ShallowCoast-Land-BR" && transitionPieceName(TransitionStyle::ShallowCoast, 12) == "ShallowCoast-Water-T", "shallow coast pieces carry the Shallow prefix");
    expect(transitionPieceName(TransitionStyle::ShallowDeep, 2) == "ShallowDeep-Shallow-TR" && transitionPieceName(TransitionStyle::ShallowDeep, 12) == "ShallowDeep-Shallow-B" && transitionPieceName(TransitionStyle::ShallowDeep, 5) == "ShallowDeep-Shallow-L", "shallow water in a deep cell");
    expect(transitionPieceName(TransitionStyle::ShallowDeep, 7) == "ShallowDeep-Deep-BR" && transitionPieceName(TransitionStyle::ShallowDeep, 14) == "ShallowDeep-Deep-TL", "deep water in a shallow cell");
    expect(transitionPieceName(TransitionStyle::ShallowDeep, 6).empty() && transitionPieceName(TransitionStyle::ShallowDeep, 15).empty(), "diagonal and flat cells have no ShallowDeep piece");
    expect(brushStrokeVariation("Base-69-32x32-01", "Base-68", 32) == 1 && brushStrokeVariation("Base-68-32x32-02", "Base-68", 32) == 2, "Base-68 uses the strokes named Base-69");
    expect(brushStrokeVariation("Base-69-32x32-01", "Base-85", 32) < 0 && brushStrokeVariation("Base-69-32x32-01", "Base-69", 32) == 1, "the alias does not leak to other paints");
    expect(transitionPieceName(TransitionStyle::Coast, 0).empty() && transitionPieceName(TransitionStyle::None, 8).empty(), "flat cells and unjoined paints have no piece");
    expect(transitionVariation("ShallowCoast-Water-T-01", "Coast-Water-T") < 0, "a shallow coast piece is not a coast piece");

    const BrushGraph deep(std::vector<int>{0, 68, 85, 219});
    expect(deep.style(0, 2) == TransitionStyle::Coast && deep.style(1, 2) == TransitionStyle::ShallowCoast && deep.style(2, 3) == TransitionStyle::Cliff, "each pair of paints has its own family");
    expect(deep.style(0, 1) == TransitionStyle::ShallowDeep && deep.style(1, 0) == TransitionStyle::ShallowDeep, "Base-0 and Base-68 join with ShallowDeep pieces");
    expect(deep.style(0, 3) == TransitionStyle::CoastalCliffDeep && deep.style(1, 3) == TransitionStyle::CoastalCliffShallow && deep.style(3, 1) == TransitionStyle::CoastalCliffShallow, "Base-219 joins Base-0 and Base-68 with CoastalCliff pieces");
    expect(deep.stepToward(3, 0) == 0 && deep.stepToward(1, 0) == 0 && deep.distance(0, 3) == 1 && deep.distance(1, 3) == 1 && deep.distance(0, 2) == 1, "every pair of paints is one step apart");
    expect(deep.compatible(2, 0) && deep.compatible(0, 1) && deep.compatible(0, 3) && deep.compatible(1, 3), "every pair of paints can share a cell");
    const BrushGraph threePaints(std::vector<int>{0, 85, 219});
    expect(threePaints.style(0, 2) == TransitionStyle::CoastalCliffDeep && threePaints.style(0, 1) == TransitionStyle::Coast, "a set without Base-68 still joins 0 and 219");
}

// Keeps the corner levels a test stroke has set so the next stroke can read them.
// Level 0 is Base-0, level 1 is Base-85 and level 2 is Base-219.
struct BrushTestLattice {
    int cellsX = 6;
    int cellsY = 6;
    galaxy::BrushGraph graph;
    std::vector<std::vector<int>> levels;

    // "Water" names Coast-Water. "Lava" names the same shapes Coast-Lava.
    std::string coastLiquid = "Water";

    BrushTestLattice(int cx, int cy, int start, const galaxy::BrushGraph& paints) : cellsX(cx), cellsY(cy), graph(paints), levels(static_cast<std::size_t>(cy + 1), std::vector<int>(static_cast<std::size_t>(cx + 1), start)) {}

    int read(int x, int y) const { return levels[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)]; }

    galaxy::BrushPlan paint(int cellX, int cellY, int cells, int level) {
        galaxy::BrushPlan plan = galaxy::planBrush(cellsX, cellsY, cellX, cellY, cells, level, graph, [&](int x, int y) { return read(x, y); });
        for (const galaxy::BrushNode& node : plan.nodes) {
            levels[static_cast<std::size_t>(node.y)][static_cast<std::size_t>(node.x)] = node.level;
        }
        return plan;
    }

    // An 8 x 8 stamp sets one corner, the point shared by four cells.
    galaxy::BrushPlan paintCorner(int nodeX, int nodeY, int level) {
        return paint(nodeX, nodeY, 0, level);
    }

    // The picture a cell ends up with, named like the tileset names it.
    std::string piece(int cx, int cy) const {
        const std::array<int, 4> corners = {read(cx, cy), read(cx + 1, cy), read(cx, cy + 1), read(cx + 1, cy + 1)};
        if (corners[0] == corners[1] && corners[0] == corners[2] && corners[0] == corners[3]) {
            return "Base-" + std::to_string(graph.height(corners[0]));
        }
        const std::string name = galaxy::brushPieceName(graph, corners, coastLiquid);
        return name.empty() ? "Unjoined" : name;
    }

    bool steep() const {
        for (int cy = 0; cy < cellsY; ++cy) {
            for (int cx = 0; cx < cellsX; ++cx) {
                const std::string name = piece(cx, cy);
                if (name == "Unjoined") {
                    return true;
                }
            }
        }
        return false;
    }
};

void testBrushCells() {
    using namespace galaxy;
    const BrushGraph ladder(std::vector<int>{0, 85, 219});
    const BrushGraph deep(std::vector<int>{0, 68, 85, 219});

    // One 16 x 16 click in the middle of an all-85 map: the cell turns to 219 and
    // the eight cells around it turn into cliff pieces. No 219 cell touches an 85 one.
    BrushTestLattice single(5, 5, 1, ladder);
    BrushPlan one = single.paint(2, 2, 1, 2);
    expect(single.piece(2, 2) == "Base-219", "the clicked cell is high ground");
    expect(single.piece(1, 1) == "Cliff-High-BR", "up and left of a click is High-BR");
    expect(single.piece(2, 1) == "Cliff-High-B", "above a click is High-B");
    expect(single.piece(3, 1) == "Cliff-High-BL", "up and right of a click is High-BL");
    expect(single.piece(1, 2) == "Cliff-High-R", "left of a click is High-R");
    expect(single.piece(3, 2) == "Cliff-High-L", "right of a click is High-L");
    expect(single.piece(1, 3) == "Cliff-High-TR", "down and left of a click is High-TR");
    expect(single.piece(2, 3) == "Cliff-High-T", "below a click is High-T");
    expect(single.piece(3, 3) == "Cliff-High-TL", "down and right of a click is High-TL");
    expect(single.piece(0, 0) == "Base-85" && single.piece(4, 4) == "Base-85" && single.piece(0, 2) == "Base-85", "cells farther away stay 85");
    expect(one.cells.size() == 8, "a single click restyles its eight neighbors");
    bool ringHasBlock = false;
    for (const BrushCell& cell : one.cells) {
        ringHasBlock = ringHasBlock || (cell.x == 2 && cell.y == 2);
    }
    expect(!ringHasBlock, "the painted cell is not part of the ring");
    bool ringIsTransition = true;
    for (const BrushCell& cell : one.cells) {
        ringIsTransition = ringIsTransition && cell.level == 1 && cell.mask != 0;
    }
    expect(ringIsTransition, "every ring cell sits between level 1 and level 2");

    // Painting a high cell next to another one merges them into a longer shape.
    BrushTestLattice pair(5, 6, 1, ladder);
    pair.paint(2, 1, 1, 2);
    pair.paint(2, 2, 1, 2);
    expect(pair.piece(2, 1) == "Base-219" && pair.piece(2, 2) == "Base-219", "two clicks give two high cells");
    expect(pair.piece(1, 1) == "Cliff-High-R" && pair.piece(1, 2) == "Cliff-High-R", "the left wall runs down both cells");
    expect(pair.piece(3, 1) == "Cliff-High-L" && pair.piece(3, 2) == "Cliff-High-L", "the right wall runs down both cells");
    expect(pair.piece(2, 0) == "Cliff-High-B" && pair.piece(2, 3) == "Cliff-High-T", "the ends close with a bottom and top edge");
    expect(pair.piece(1, 0) == "Cliff-High-BR" && pair.piece(3, 3) == "Cliff-High-TL", "the ends close with corners");

    // The plateau drawn in the design: five high cells and the cliff ring around them.
    BrushTestLattice figure(6, 6, 1, ladder);
    const int solid[][2] = {{3, 1}, {1, 2}, {2, 2}, {3, 2}, {2, 3}};
    for (const auto& cell : solid) {
        figure.paint(cell[0], cell[1], 1, 2);
    }
    const char* design[6][6] = {
        {"Base-85", "Base-85", "Cliff-High-BR", "Cliff-High-B", "Cliff-High-BL", "Base-85"},
        {"Cliff-High-BR", "Cliff-High-B", "Cliff-Low-TL", "Base-219", "Cliff-High-L", "Base-85"},
        {"Cliff-High-R", "Base-219", "Base-219", "Base-219", "Cliff-High-L", "Base-85"},
        {"Cliff-High-TR", "Cliff-Low-BL", "Base-219", "Cliff-Low-BR", "Cliff-High-TL", "Base-85"},
        {"Base-85", "Cliff-High-TR", "Cliff-High-T", "Cliff-High-TL", "Base-85", "Base-85"},
        {"Base-85", "Base-85", "Base-85", "Base-85", "Base-85", "Base-85"},
    };
    bool designMatches = true;
    for (int cy = 0; cy < 6; ++cy) {
        for (int cx = 0; cx < 6; ++cx) {
            if (figure.piece(cx, cy) != design[cy][cx]) {
                designMatches = false;
                std::cerr << "design cell " << cx << "," << cy << " is " << figure.piece(cx, cy) << " but should be " << design[cy][cx] << "\n";
            }
        }
    }
    expect(designMatches, "five painted cells draw the plateau in the design");

    // A diagonal pair of clicks cannot leave two high corners touching only at a point.
    BrushTestLattice diagonal(4, 4, 1, ladder);
    diagonal.paint(1, 1, 1, 2);
    diagonal.paint(2, 2, 1, 2);
    expect(!diagonal.steep(), "no cell is left with two diagonal high corners");

    // A 32 x 32 brush paints a 2 x 2 block of cells.
    BrushTestLattice big(6, 6, 1, ladder);
    BrushPlan block = big.paint(2, 2, 2, 2);
    expect(big.piece(2, 2) == "Base-219" && big.piece(3, 3) == "Base-219" && big.piece(2, 3) == "Base-219", "a 32x32 brush fills four cells");
    expect(big.piece(1, 1) == "Cliff-High-BR" && big.piece(4, 4) == "Cliff-High-TL" && big.piece(3, 1) == "Cliff-High-B", "the ring closes the larger block");
    expect(block.cells.size() == 12, "a 2 x 2 block has twelve cells around it");

    // Painting 85 into a 219 plateau cuts a hole with the low pieces around it.
    BrushTestLattice flat(5, 5, 1, ladder);
    flat.paint(1, 1, 3, 2);
    BrushPlan hole = flat.paint(2, 2, 1, 1);
    expect(flat.piece(2, 2) == "Base-85", "the erased cell is 85");
    expect(flat.piece(1, 1) == "Cliff-Low-BR" && flat.piece(3, 1) == "Cliff-Low-BL", "the hole's upper corners are Low pieces");
    expect(flat.piece(1, 3) == "Cliff-Low-TR" && flat.piece(3, 3) == "Cliff-Low-TL", "the hole's lower corners are Low pieces");
    expect(flat.piece(2, 1) == "Cliff-High-T" && flat.piece(2, 3) == "Cliff-High-B", "the hole's top and bottom walls");
    expect(flat.piece(1, 2) == "Cliff-High-L" && flat.piece(3, 2) == "Cliff-High-R", "the hole's side walls");
    expect(hole.cells.size() == 8, "erasing one cell restyles its eight neighbors");

    // Painting 85 on 85 changes nothing around it.
    BrushTestLattice grass(4, 4, 1, ladder);
    BrushPlan same = grass.paint(1, 1, 1, 1);
    expect(same.cells.empty(), "85 on 85 leaves the neighbors alone");

    // A block at the map edge only restyles the cells that exist.
    BrushTestLattice edge(3, 3, 1, ladder);
    BrushPlan corner = edge.paint(0, 0, 1, 2);
    expect(edge.piece(0, 0) == "Base-219" && edge.piece(1, 0) == "Cliff-High-L" && edge.piece(0, 1) == "Cliff-High-T" && edge.piece(1, 1) == "Cliff-High-TL", "a corner click ends at the map edge");
    expect(corner.cells.size() == 3, "a corner click restyles three cells");

    // Base-85 painted into water meets it with Coast pieces, the same way 219 meets 85 with cliffs.
    BrushTestLattice shore(5, 5, 0, ladder);
    BrushPlan land = shore.paint(2, 2, 1, 1);
    expect(shore.piece(2, 2) == "Base-85", "the painted cell is land");
    expect(shore.piece(1, 1) == "Coast-Land-BR" && shore.piece(3, 1) == "Coast-Land-BL", "land corners up and to the sides");
    expect(shore.piece(1, 3) == "Coast-Land-TR" && shore.piece(3, 3) == "Coast-Land-TL", "land corners down and to the sides");
    expect(shore.piece(2, 1) == "Coast-Water-T" && shore.piece(2, 3) == "Coast-Water-B", "water above and below the land");
    expect(shore.piece(1, 2) == "Coast-Water-L" && shore.piece(3, 2) == "Coast-Water-R", "water left and right of the land");
    expect(shore.piece(0, 0) == "Base-0" && shore.piece(4, 4) == "Base-0", "cells farther away stay water");
    expect(land.cells.size() == 8, "land in water restyles its eight neighbors");
    bool ringIsCoast = true;
    for (const BrushCell& cell : land.cells) {
        ringIsCoast = ringIsCoast && cell.level == 0 && cell.mask != 0;
    }
    expect(ringIsCoast, "every ring cell sits between level 0 and level 1");

    // 219 painted into water meets it directly with CoastalCliff pieces.
    BrushTestLattice island(6, 6, 0, ladder);
    BrushPlan peak = island.paint(2, 2, 1, 2);
    expect(island.piece(2, 2) == "Base-219", "the painted cell is high ground");
    expect(island.piece(1, 1) == "CC-219-BR-0-ALL" && island.piece(2, 1) == "CC-219-B-0-T" && island.piece(3, 1) == "CC-219-BL-0-ALL", "coastal cliffs above the high ground");
    expect(island.piece(1, 2) == "CC-219-R-0-L" && island.piece(3, 2) == "CC-219-L-0-R", "coastal cliffs beside the high ground");
    expect(island.piece(1, 3) == "CC-219-TR-0-ALL" && island.piece(2, 3) == "CC-219-T-0-B" && island.piece(3, 3) == "CC-219-TL-0-ALL", "coastal cliffs below the high ground");
    expect(island.piece(0, 0) == "Base-0" && island.piece(5, 5) == "Base-0" && !island.steep(), "the rest stays water");
    expect(peak.cells.size() == 8, "a 219 click in water restyles its eight neighbors");

    // Painting 0 into a 219 plateau leaves coastal cliffs around the water.
    BrushTestLattice mesa(6, 6, 2, ladder);
    mesa.paint(2, 2, 1, 0);
    expect(mesa.piece(2, 2) == "Base-0", "the painted cell is water");
    expect(mesa.piece(1, 1) == "CC-219-ALL-0-BR" && mesa.piece(2, 1) == "CC-219-T-0-B" && mesa.piece(3, 3) == "CC-219-ALL-0-TL", "coastal cliffs around the water");
    expect(mesa.piece(0, 0) == "Base-219" && mesa.piece(5, 5) == "Base-219" && !mesa.steep(), "the plateau goes on around it");

    // Painting 0 into 85 gives a pond with coast pieces and nothing steeper.
    BrushTestLattice pond(5, 5, 1, ladder);
    pond.paint(2, 2, 1, 0);
    expect(pond.piece(2, 2) == "Base-0" && pond.piece(1, 1) == "Coast-Water-BR" && pond.piece(2, 1) == "Coast-Water-B", "a pond has water pieces on the land side");
    expect(pond.piece(3, 3) == "Coast-Water-TL" && pond.piece(1, 2) == "Coast-Water-R" && pond.piece(3, 2) == "Coast-Water-L", "the pond's other sides");
    expect(!pond.steep(), "a pond leaves no steep cell");

    // With Base-68 in the set, Base-0 painted on Base-85 still meets it with Coast
    // pieces only: no cliffs, no shallow coast, and no 68 band in between.
    BrushTestLattice lake(5, 5, 2, deep);
    BrushPlan water = lake.paint(2, 2, 1, 0);
    expect(lake.piece(2, 2) == "Base-0", "the painted cell is water");
    expect(lake.piece(1, 1) == "Coast-Water-BR" && lake.piece(2, 1) == "Coast-Water-B" && lake.piece(3, 1) == "Coast-Water-BL", "water meets land with coast pieces above");
    expect(lake.piece(1, 2) == "Coast-Water-R" && lake.piece(3, 2) == "Coast-Water-L", "water meets land with coast pieces on the sides");
    expect(lake.piece(1, 3) == "Coast-Water-TR" && lake.piece(2, 3) == "Coast-Water-T" && lake.piece(3, 3) == "Coast-Water-TL", "water meets land with coast pieces below");
    bool onlyCoast = water.cells.size() == 8;
    for (int cy = 0; cy < 5; ++cy) {
        for (int cx = 0; cx < 5; ++cx) {
            const std::string name = lake.piece(cx, cy);
            const bool transition = name.rfind("Base-", 0) != 0;
            onlyCoast = onlyCoast && (!transition || name.rfind("Coast-", 0) == 0);
        }
    }
    expect(onlyCoast, "painting water on land uses nothing but coast pieces");
    for (const BrushCell& cell : water.cells) {
        onlyCoast = onlyCoast && cell.level == 0 && cell.upper == 2 && cell.mask != 0;
    }
    expect(onlyCoast, "every ring cell joins level 0 to level 2");

    // The same click on land that has a high plateau next to it keeps coast and cliffs apart.
    BrushTestLattice shoreline(8, 5, 2, deep);
    shoreline.paint(5, 2, 1, 3);
    shoreline.paint(1, 2, 1, 0);
    expect(shoreline.piece(5, 2) == "Base-219" && shoreline.piece(1, 2) == "Base-0", "a plateau and a lake share the map");
    expect(shoreline.piece(4, 2) == "Cliff-High-R" && shoreline.piece(2, 2) == "Coast-Water-L", "cliffs next to the plateau and coast next to the lake");
    expect(!shoreline.steep(), "the lake and the plateau never touch a piece they have no match for");

    // CoastalCliff names: Base-219 against Base-0 or Base-68, with or without Base-85.
    {
        expect(coastalCliffName(0, kCornerBottomRight, 0) == "CC-219-BR-0-ALL" && coastalCliffName(68, kCornerTopRight, 0) == "CC-219-TR-68-ALL", "Base-219 on one corner");
        expect(coastalCliffName(0, 7, 0) == "CC-219-ALL-0-BR" && coastalCliffName(68, 11, 0) == "CC-219-ALL-68-BL", "Base-219 on all but one corner");
        expect(coastalCliffName(0, 10, 0) == "CC-219-R-0-L" && coastalCliffName(68, 3, 0) == "CC-219-T-68-B" && coastalCliffName(0, 12, 0) == "CC-219-B-0-T", "Base-219 along one side");
        expect(coastalCliffName(0, 1, 4) == "CC-219-TL-85-BL-0-R" && coastalCliffName(0, 4, 1) == "CC-219-BL-85-TL-0-R", "219 and 85 down the left side with water on the right");
        expect(coastalCliffName(0, 2, 8) == "CC-219-TR-85-BR-0-L" && coastalCliffName(0, 4, 8) == "CC-219-BL-85-BR-0-T", "219 beside 85 with water on the far side");
        expect(coastalCliffName(0, 10, 1) == "CC-219-R-85-TL-0-BL" && coastalCliffName(68, 5, 2) == "CC-219-L-85-TR-68-BR", "219 along one side with 85 and water at the other corners");
        expect(coastalCliffName(68, 3, 4) == "CC-219-T-85-BL-68-BR", "shallow water takes the place of deep water");
        expect(coastalCliffName(0, 6, 0).empty() && coastalCliffName(0, 9, 0).empty() && coastalCliffName(0, 15, 0).empty() && coastalCliffName(0, 0, 0).empty(), "diagonal and flat cells have no coastal cliff");
        expect(coastalCliffName(0, 1, 8).empty() && coastalCliffName(0, 1, 6).empty() && coastalCliffName(85, 1, 0).empty(), "layouts without a section have no name");

        std::vector<std::string> made;
        for (const int low : {0, 68}) {
            for (int high = 1; high < 15; ++high) {
                for (int mid = 0; mid < 15; ++mid) {
                    const std::string name = coastalCliffName(low, high, mid);
                    if (!name.empty()) {
                        made.push_back(name);
                    }
                }
            }
        }
        std::sort(made.begin(), made.end());
        expect(std::adjacent_find(made.begin(), made.end()) == made.end(), "no two layouts share a name");
        expect(made.size() == 56, "28 coastal cliff layouts for each of Base-0 and Base-68");

        const BrushGraph four(std::vector<int>{0, 68, 85, 219});
        expect(brushPieceName(four, {3, 3, 3, 0}) == "CC-219-ALL-0-BR" && brushPieceName(four, {1, 1, 3, 1}) == "CC-219-BL-68-ALL", "corners on 219 and Base-0 or Base-68");
        expect(brushPieceName(four, {3, 0, 2, 0}) == "CC-219-TL-85-BL-0-R", "corners on 219, 85 and 0");
        expect(brushPieceName(four, {3, 3, 1, 2}) == "CC-219-T-85-BR-68-BL", "corners on 219, 85 and 68");
        expect(brushPieceName(four, {3, 1, 0, 0}).empty() && brushPieceName(four, {3, 2, 1, 0}).empty(), "219 with both 0 and 68 has no section");
        expect(brushPieceName(four, {2, 2, 3, 3}) == "Cliff-High-B", "219 against 85 still uses the cliffs");
    }

    // CoastDSL: every layout of land, shallow and deep corners that has a section, and no other.
    {
        const std::vector<std::string> sections = {
            "DSL-Land-L-Shallow-BR-Water-TR", "DSL-Land-L-Shallow-TR-Water-BR", "DSL-Land-R-Shallow-BL-Water-TL", "DSL-Land-R-Shallow-TL-Water-BL",
            "DSL-Land-T-Shallow-BR-Water-BL", "DSL-Land-T-Shallow-BL-Water-BR", "DSL-Land-B-Shallow-TR-Water-TL", "DSL-Land-B-Shallow-TL-Water-TR",
            "DSL-Land-BR-Shallow-TR-Water-L", "DSL-Land-BR-Shallow-BL-Water-T", "DSL-Land-BR-Shallow-BL_and_TR-Water-TL",
            "DSL-Land-BL-Shallow-TL-Water-R", "DSL-Land-BL-Shallow-BR-Water-T", "DSL-Land-BL-Shallow-TL_and_BR-Water-TR",
            "DSL-Land-TL-Shallow-BL-Water-R", "DSL-Land-TL-Shallow-TR-Water-B", "DSL-Land-TL-Shallow-BL_and_TR-Water-BR",
            "DSL-Land-TR-Shallow-BR-Water-L", "DSL-Land-TR-Shallow-TL-Water-B", "DSL-Land-TR-Shallow-TL_and_BR-Water-BL"};
        std::vector<std::string> made;
        for (int land = 1; land < 15; ++land) {
            for (int shallow = 1; shallow < 15; ++shallow) {
                const std::string name = dslPieceName(land, shallow);
                if (!name.empty()) {
                    made.push_back(name);
                }
            }
        }
        std::vector<std::string> wanted = sections;
        std::sort(made.begin(), made.end());
        std::sort(wanted.begin(), wanted.end());
        expect(made == wanted, "the CoastDSL layouts are exactly the 20 sections in the tileset");
        expect(dslPieceName(5, 2) == "DSL-Land-L-Shallow-TR-Water-BR", "land on the left, shallow at the top right");
        expect(dslPieceName(8, 4 | 2) == "DSL-Land-BR-Shallow-BL_and_TR-Water-TL", "one land corner opposite deep water");
        expect(dslPieceName(1, 4) == "DSL-Land-TL-Shallow-BL-Water-R", "a land corner with shallow water below it");
        expect(dslPieceName(1, 8).empty() && dslPieceName(9, 2).empty(), "layouts without a section have no name");
        expect(transitionVariation("DSL-Land-L-Shallow-BR-Water-TR", "DSL-Land-L-Shallow-BR-Water-TR") == 0, "a section without a number is its own variation");
        expect(transitionVariation("DSL-Land-L-Shallow-BR-Water-TR", "DSL-Land-L-Shallow-BR-Water-T") < 0 && transitionVariation("dsl-land-l-shallow-br-water-tr", "DSL-Land-L-Shallow-BR-Water-TR") == 0, "the match is exact and ignores case");
        const std::array<int, 4> corners = {2, 1, 0, 0};
        expect(brushPieceName(deep, corners) == "DSL-Land-TL-Shallow-TR-Water-B", "corners on 85, 68 and 0 pick the matching section");
    }

    // Deep water painted beside shallow water on land makes cells that hold all three.
    {
        BrushTestLattice shore(9, 9, 2, deep);
        shore.paint(3, 3, 1, 1);
        shore.paint(4, 3, 1, 0);
        bool anyDsl = false;
        for (int cy = 0; cy < 9; ++cy) {
            for (int cx = 0; cx < 9; ++cx) {
                anyDsl = anyDsl || shore.piece(cx, cy).rfind("DSL-", 0) == 0;
            }
        }
        expect(anyDsl && !shore.steep(), "land, shallows and deep water meet through CoastDSL sections");
    }

    // Many paints of every kind never leave a cell without a picture or a cliff on water.
    {
        std::uint32_t state = 12345;
        const auto next = [&](int limit) {
            state = state * 1664525u + 1013904223u;
            return static_cast<int>((state >> 8) % static_cast<std::uint32_t>(limit));
        };
        for (int round = 0; round < 6; ++round) {
            BrushTestLattice mix(10, 10, 2, deep);
            bool dslUsed = false;
            bool valid = true;
            bool noCliffOnWater = true;
            for (int click = 0; click < 60; ++click) {
                const int cells = 1 + next(2);
                mix.paint(next(11 - cells), next(11 - cells), cells, next(4));
                for (int cy = 0; cy < 10; ++cy) {
                    for (int cx = 0; cx < 10; ++cx) {
                        const std::string name = mix.piece(cx, cy);
                        valid = valid && name != "Unjoined";
                        dslUsed = dslUsed || name.rfind("DSL-", 0) == 0;
                        const std::array<int, 4> corners = {mix.read(cx, cy), mix.read(cx + 1, cy), mix.read(cx, cy + 1), mix.read(cx + 1, cy + 1)};
                        const int lowest = *std::min_element(corners.begin(), corners.end());
                        const int highest = *std::max_element(corners.begin(), corners.end());
                        noCliffOnWater = noCliffOnWater && !(name.rfind("Cliff", 0) == 0 && (lowest != 2 || highest != 3)) && !(name.rfind("CC-", 0) == 0 && highest != 3);
                    }
                }
            }
            expect(valid, "every cell has a picture after many mixed paints");
            expect(noCliffOnWater, "cliffs sit between Base-85 and Base-219 and coastal cliffs only hold Base-219");
            expect(dslUsed || round > 0, "mixed paints make CoastDSL cells");
        }
    }

    // Base-219 on shallow water uses coastal cliffs, and on land beside water it gets all three paints.
    {
        BrushTestLattice reef(6, 6, 1, deep);
        reef.paint(2, 2, 1, 3);
        expect(reef.piece(2, 2) == "Base-219" && reef.piece(1, 1) == "CC-219-BR-68-ALL" && reef.piece(2, 1) == "CC-219-B-68-T" && reef.piece(3, 3) == "CC-219-TL-68-ALL", "219 on shallow water has coastal cliffs around it");
        expect(!reef.steep(), "219 on shallow water leaves no unjoined cell");

        BrushTestLattice cape(8, 6, 0, deep);
        cape.paint(1, 2, 3, 2);
        cape.paint(3, 2, 1, 3);
        bool three = false;
        for (int cy = 0; cy < 6; ++cy) {
            for (int cx = 0; cx < 8; ++cx) {
                three = three || (cape.piece(cx, cy).rfind("CC-219-", 0) == 0 && cape.piece(cx, cy).find("-85-") != std::string::npos);
            }
        }
        expect(three && !cape.steep(), "219 on land beside water meets both through coastal cliffs that hold 85");
    }

    // Shallow water joins land with ShallowCoast pieces, and steps through land to reach deep water.
    BrushTestLattice shallows(6, 6, 2, deep);
    shallows.paint(2, 2, 1, 1);
    expect(shallows.piece(2, 2) == "Base-68" && shallows.piece(1, 1) == "ShallowCoast-Water-BR" && shallows.piece(2, 1) == "ShallowCoast-Water-B", "shallow water meets land with ShallowCoast pieces");
    expect(!shallows.steep(), "shallow water leaves no unjoined cell");
    BrushTestLattice basin(6, 6, 0, deep);
    BrushPlan shallow = basin.paint(2, 2, 1, 1);
    expect(basin.piece(2, 2) == "Base-68" && basin.piece(1, 1) == "ShallowDeep-Shallow-BR" && basin.piece(2, 1) == "ShallowDeep-Shallow-B" && basin.piece(3, 1) == "ShallowDeep-Shallow-BL", "shallow water in deep water meets it with ShallowDeep pieces");
    expect(basin.piece(1, 2) == "ShallowDeep-Shallow-R" && basin.piece(3, 2) == "ShallowDeep-Shallow-L" && basin.piece(2, 3) == "ShallowDeep-Shallow-T", "on every side");
    bool onlyShallowDeep = shallow.cells.size() == 8;
    for (const BrushCell& cell : shallow.cells) {
        onlyShallowDeep = onlyShallowDeep && cell.level == 0 && cell.upper == 1;
    }
    expect(onlyShallowDeep && !basin.steep(), "deep water never touches land through the shallows");

    BrushTestLattice deepHole(7, 7, 1, deep);
    deepHole.paint(3, 3, 1, 0);
    expect(deepHole.piece(3, 3) == "Base-0" && deepHole.piece(2, 2) == "ShallowDeep-Deep-BR" && deepHole.piece(3, 2) == "ShallowDeep-Shallow-T" && deepHole.piece(4, 3) == "ShallowDeep-Shallow-R", "deep water in shallow water is ringed by ShallowDeep pieces");
    expect(!deepHole.steep(), "a deep hole leaves no unjoined cell");

    // Deep water beside a shallow pool on land never shares a cell with all three.
    BrushTestLattice cove(9, 7, 2, deep);
    cove.paint(2, 3, 1, 1);
    cove.paint(4, 3, 1, 0);
    cove.paint(3, 3, 1, 0);
    expect(!cove.steep(), "land, shallows and deep water meet without a cell holding all three");
    expect(cove.piece(3, 3) == "Base-0" && cove.piece(4, 3) == "Base-0" && cove.piece(2, 3) != "Base-68", "the deep water has taken the cell beside it");
    for (int cy = 0; cy < 7; ++cy) {
        for (int cx = 0; cx < 9; ++cx) {
            const std::string name = cove.piece(cx, cy);
            expect(name.rfind("Cliff", 0) != 0, "water never makes cliffs");
        }
    }

    // An 8 x 8 stamp in open water is the four corner tiles around one meeting point, not a full cell and its ring.
    int cornerX = -1;
    int cornerY = -1;
    expect(galaxy::brushCornerNode(0, 0, 8, 8, cornerX, cornerY) && cornerX == 1 && cornerY == 1, "the top-left of the map snaps to the first meeting of four cells");
    expect(galaxy::brushCornerNode(15, 23, 8, 8, cornerX, cornerY) && cornerX == 1 && cornerY == 1, "tiles around that meeting stay on it");
    expect(galaxy::brushCornerNode(24, 40, 8, 8, cornerX, cornerY) && cornerX == 2 && cornerY == 3, "the next meetings are one cell apart");
    expect(galaxy::brushCornerNode(200, 4, 8, 8, cornerX, cornerY) && cornerX == 7 && cornerY == 1, "a click past the last meeting stays on a point shared by four cells");
    int hillNumber = 0;
    expect(galaxy::greenHillNumber("Green01", hillNumber) && hillNumber == 1 && galaxy::listedGreenHillSpan(1) == 8, "Green01 is an 8 x 8 hill");
    expect(galaxy::greenHillNumber("Green47", hillNumber) && hillNumber == 47 && galaxy::listedGreenHillSpan(47) == 8, "Green47 is named with the 8 x 8 hills");
    expect(galaxy::greenHillNumber("Green56", hillNumber) && hillNumber == 56 && galaxy::listedGreenHillSpan(56) == 16 && galaxy::listedGreenHillSpan(72) == 16, "Green56 through Green72 are 16 x 16 hills");
    expect(galaxy::listedGreenHillSpan(21) == 0 && galaxy::listedGreenHillSpan(22) == 0 && galaxy::listedGreenHillSpan(29) == 0 && galaxy::listedGreenHillSpan(31) == 0 && galaxy::listedGreenHillSpan(34) == 0 && galaxy::listedGreenHillSpan(45) == 0 && galaxy::listedGreenHillSpan(73) == 0, "those numbers stay off the hill buttons");
    expect(galaxy::listedGreenRough(21) && galaxy::listedGreenRough(22) && galaxy::listedGreenRough(29) && galaxy::listedGreenRough(31) && galaxy::listedGreenRough(34) && galaxy::listedGreenRough(45) && !galaxy::listedGreenRough(30) && !galaxy::listedGreenRough(1) && !galaxy::listedGreenRough(56), "Green21, Green22, Green29, Green31 to Green34, and Green45 are Rough-85");
    int islandNumber = 0;
    expect(galaxy::greenIslandNumber("GreenIsland01", islandNumber) && islandNumber == 1 && galaxy::greenIslandNumber("GreenIsland10", islandNumber) && islandNumber == 10, "GreenIsland01 through GreenIsland10 are the island button");
    expect(!galaxy::greenIslandNumber("GreenIsland11", islandNumber) && !galaxy::greenIslandNumber("NewIsland01", islandNumber) && !galaxy::greenIslandNumber("Green01", islandNumber), "other island names stay off the button");
    expect(!galaxy::greenHillNumber("NewHill_85_01", hillNumber), "a hill with another name is not Green01");
    int lavaNumber = 0;
    expect(galaxy::lavaHillNumber("Hill_01", lavaNumber) && lavaNumber == 1 && galaxy::listedLavaHillSpan(1) == 8 && galaxy::listedLavaHillSpan(17) == 8 && galaxy::listedLavaHillSpan(20) == 8 && galaxy::listedLavaHillSpan(32) == 8 && galaxy::listedLavaHillSpan(37) == 8, "the square Lava hills of eight tiles are Hill-86 8x8");
    expect(galaxy::lavaHillNumber("Hill_21", lavaNumber) && lavaNumber == 21 && galaxy::listedLavaHillSpan(21) == 16 && galaxy::listedLavaHillSpan(29) == 16, "Hill_21 through Hill_29 are Hill-86 16x16");
    expect(galaxy::listedLavaHillSpan(18) == 0 && galaxy::listedLavaHillSpan(30) == 0 && galaxy::listedLavaHillSpan(31) == 0 && galaxy::listedLavaHillSpan(33) == 0 && galaxy::listedLavaHillSpan(34) == 0 && galaxy::listedLavaHillSpan(35) == 0, "Hill_18, Hill_30, Hill_31, Hill_33, Hill_34, and Hill_35 are neither size");
    expect(!galaxy::lavaHillNumber("Hill_38", lavaNumber) && !galaxy::lavaHillNumber("Hill01", lavaNumber) && !galaxy::lavaHillNumber("Green01", lavaNumber), "other names stay off the Lava hill buttons");
    int poolNumber = 0;
    expect(galaxy::lushPoolNumber("LDt01_65", poolNumber) && poolNumber == 1 && galaxy::lushPoolNumber("LDt08_65", poolNumber) && poolNumber == 8, "LDt01_65 through LDt08_65 are the pool button");
    expect(galaxy::lushPoolNumber("LDt41_65", poolNumber) && poolNumber == 41 && galaxy::lushPoolNumber("LDt44_65", poolNumber) && poolNumber == 44, "LDt41_65 through LDt44_65 are the pool button too");
    expect(!galaxy::lushPoolNumber("LDt40_65", poolNumber) && !galaxy::lushPoolNumber("LDt45_65", poolNumber), "the hills on either side of them stay off the pool button");
    expect(!galaxy::lushPoolNumber("LDt09_65", poolNumber) && !galaxy::lushPoolNumber("LDt01_64", poolNumber) && !galaxy::lushPoolNumber("LDt01", poolNumber), "other 256s names stay off the pool button");
    int hillX = -1;
    int hillY = -1;
    galaxy::hillStampOrigin(0, 0, 8, hillX, hillY);
    expect(hillX == 0 && hillY == 0, "the first 8 x 8 hill starts at the corner of the cell");
    galaxy::hillStampOrigin(7, 15, 8, hillX, hillY);
    expect(hillX == 0 && hillY == 8, "an 8 x 8 hill uses the quadrant under the pointer");
    galaxy::hillStampOrigin(8, 8, 16, hillX, hillY);
    expect(hillX == 0 && hillY == 0, "a 16 x 16 hill uses the whole cell under the pointer");
    galaxy::hillStampOrigin(16, 20, 16, hillX, hillY);
    expect(hillX == 16 && hillY == 16, "the next 16 x 16 hill starts on the next cell");
    int originX = 0;
    int originY = 0;
    galaxy::brushBlockOrigin(20, 36, 16, 10, 10, originX, originY);
    expect(originX == 1 && originY == 2, "a 16 brush is the cell under the pointer");
    galaxy::brushBlockOrigin(20, 36, 32, 10, 10, originX, originY);
    expect(originX == 0 && originY == 1 && originX + 1 == (20 + 8) / 16 && originY + 1 == (36 + 8) / 16, "a 32 brush is centered on the nearest corner");
    galaxy::brushBlockOrigin(20, 36, 64, 10, 10, originX, originY);
    expect(originX == -1 && originY == 0, "a 64 brush extends two cells on every side of that corner");
    galaxy::brushBlockOrigin(20, 36, 128, 10, 10, originX, originY);
    expect(originX == -3 && originY == -2, "a 128 brush extends four cells on every side of that corner");
    galaxy::brushBlockOrigin(20, 36, 256, 10, 10, originX, originY);
    expect(originX == -7 && originY == -6, "a 256 brush extends eight cells on every side of that corner");
    galaxy::brushBlockOrigin(20, 36, 512, 10, 10, originX, originY);
    expect(originX == -15 && originY == -14, "a 512 brush extends sixteen cells on every side of that corner");
    galaxy::brushBlockOrigin(4, 4, 32, 10, 10, originX, originY);
    expect(originX == -1 && originY == -1, "a centered brush may hang off the top-left of the map");
    const BrushGraph coast(std::vector<int>{0, 85, 219});
    BrushTestLattice dot(6, 6, 0, coast);
    const BrushPlan corners = dot.paintCorner(3, 3, 1);
    expect(corners.cells.size() == 4, "an 8 x 8 stamp changes four cells");
    expect(dot.piece(2, 2) == "Coast-Land-BR" && dot.piece(3, 2) == "Coast-Land-BL" && dot.piece(2, 3) == "Coast-Land-TR" && dot.piece(3, 3) == "Coast-Land-TL", "those cells are the four land corners");
    expect(dot.piece(1, 1) == "Base-0" && dot.piece(4, 4) == "Base-0" && !dot.steep(), "the water around the corners stays water");

    // Lava is Base-86 on land and Base-41 on the lava, joined by the same coast shapes as GreenWorld.
    const BrushGraph lava(std::vector<int>{41, 86});
    expect(lava.style(0, 1) == TransitionStyle::Coast && lava.compatible(0, 1), "Base-41 and Base-86 join with coast pieces");
    BrushTestLattice lavaShore(5, 5, 0, lava);
    lavaShore.coastLiquid = "Lava";
    lavaShore.paint(2, 2, 1, 1);
    expect(lavaShore.piece(2, 2) == "Base-86", "the painted cell is land");
    expect(lavaShore.piece(2, 1) == "Coast-Lava-T" && lavaShore.piece(2, 3) == "Coast-Lava-B", "lava runs along the top and bottom of the land");
    expect(lavaShore.piece(1, 2) == "Coast-Lava-L" && lavaShore.piece(3, 2) == "Coast-Lava-R", "lava runs along the left and right of the land");
    expect(lavaShore.piece(1, 1) == "Coast-Land-BR" && lavaShore.piece(3, 1) == "Coast-Land-BL" && lavaShore.piece(1, 3) == "Coast-Land-TR" && lavaShore.piece(3, 3) == "Coast-Land-TL", "each corner of the land keeps a Coast-Land piece");
    expect(lavaShore.piece(0, 0) == "Base-41" && !lavaShore.steep(), "the lava farther away stays lava and every cell has a picture");
    BrushTestLattice pool(5, 5, 1, lava);
    pool.coastLiquid = "Lava";
    pool.paint(2, 2, 1, 0);
    expect(pool.piece(2, 2) == "Base-41" && pool.piece(2, 1) == "Coast-Lava-B" && pool.piece(1, 1) == "Coast-Lava-BR" && !pool.steep(), "a lava pool in the land uses Coast-Lava pieces");

    // Lava Base-190 is the ravine plateau above Base-86. It uses cliff pieces there,
    // and it leaves the coast and the Mars blend on their own pairs.
    const BrushGraph lavaRavine(std::vector<int>{41, 85, 86, 190}, {"Lava", "Mars", "Lava", "Lava"});
    expect(lavaRavine.style(0, 2) == TransitionStyle::Coast && lavaRavine.style(1, 2) == TransitionStyle::WorldBlend && lavaRavine.style(2, 3) == TransitionStyle::Cliff, "Base-190 joins Base-86 with cliffs, and the lower lava pairs stay as they were");
    expect(lavaRavine.style(0, 3) == TransitionStyle::None && lavaRavine.style(1, 3) == TransitionStyle::None, "Base-190 does not join the lava sea or Mars directly");
    BrushTestLattice ravine(5, 5, 2, lavaRavine);
    ravine.paint(2, 2, 1, 3);
    expect(ravine.piece(2, 2) == "Base-190" && ravine.piece(2, 1) == "Cliff-High-B" && ravine.piece(1, 1) == "Cliff-High-BR" && !ravine.steep(), "Base-190 on Base-86 is ringed by cliff pieces");
    BrushTestLattice ravineCut(5, 5, 3, lavaRavine);
    ravineCut.paint(2, 2, 1, 2);
    expect(ravineCut.piece(2, 2) == "Base-86" && ravineCut.piece(2, 1) == "Cliff-High-T" && ravineCut.piece(1, 1) == "Cliff-Low-BR" && !ravineCut.steep(), "Base-86 cut into Base-190 uses the low cliff corners");
    BrushTestLattice stillCoast(5, 5, 0, lavaRavine);
    stillCoast.coastLiquid = "Lava";
    stillCoast.paint(2, 2, 1, 2);
    expect(stillCoast.piece(2, 2) == "Base-86" && stillCoast.piece(2, 1) == "Coast-Lava-T" && !stillCoast.steep(), "Base-86 in the lava still uses coast pieces when Base-190 is present");
    BrushTestLattice stillBlend(5, 5, 1, lavaRavine);
    stillBlend.paint(2, 2, 1, 2);
    expect(stillBlend.piece(2, 2) == "Base-86" && stillBlend.piece(2, 1) == "Blend-Mars-T" && !stillBlend.steep(), "Base-86 on Mars still uses blend pieces when Base-190 is present");

    // Mars is Base-0 water, Base-85 land, and Base-255 cliff ground.
    const BrushGraph mars(std::vector<int>{0, 85, 255});
    expect(mars.style(0, 1) == TransitionStyle::Coast && mars.style(1, 2) == TransitionStyle::Cliff && mars.compatible(0, 1) && mars.compatible(1, 2), "Mars joins water to land with coasts and land to Base-255 with cliffs");
    BrushTestLattice marsLand(5, 5, 0, mars);
    marsLand.paint(2, 2, 1, 1);
    expect(marsLand.piece(2, 2) == "Base-85" && marsLand.piece(2, 1) == "Coast-Water-T" && marsLand.piece(1, 1) == "Coast-Land-BR" && !marsLand.steep(), "Mars land in the water uses coast pieces");
    BrushTestLattice marsCliff(5, 5, 1, mars);
    marsCliff.paint(2, 2, 1, 2);
    expect(marsCliff.piece(2, 2) == "Base-255" && marsCliff.piece(2, 1) == "Cliff-High-B" && marsCliff.piece(1, 1) == "Cliff-High-BR" && !marsCliff.steep(), "Mars cliff ground meets Base-85 with cliff pieces");

    // Lava Base-86 sits one step above Mars Base-85. The mask still marks the Mars corners.
    const BrushGraph marsLava(std::vector<int>{85, 86}, {"Mars", "Lava"});
    expect(marsLava.style(0, 1) == TransitionStyle::WorldBlend && marsLava.compatible(0, 1), "Lava Base-86 and Mars Base-85 join with blend pieces");
    expect(transitionPieceName(TransitionStyle::WorldBlend, kCornerTopRight | kCornerBottomRight) == "Blend-Mars-R" && transitionPieceName(TransitionStyle::WorldBlend, kCornerAll & ~kCornerBottomRight) == "Blend-Mars-Low-BR", "blend pieces name the Mars side");
    BrushTestLattice lavaOnMars(5, 5, 0, marsLava);
    lavaOnMars.paint(2, 2, 1, 1);
    expect(lavaOnMars.piece(2, 2) == "Base-86" && lavaOnMars.piece(2, 1) == "Blend-Mars-T" && lavaOnMars.piece(1, 2) == "Blend-Mars-L" && lavaOnMars.piece(1, 1) == "Blend-Mars-Low-BR" && !lavaOnMars.steep(), "lava painted on Mars is ringed by Mars blend pieces");
    BrushTestLattice marsOnLava(5, 5, 1, marsLava);
    marsOnLava.paint(2, 2, 1, 0);
    expect(marsOnLava.piece(2, 2) == "Base-85" && marsOnLava.piece(2, 1) == "Blend-Mars-B" && marsOnLava.piece(1, 2) == "Blend-Mars-R" && marsOnLava.piece(1, 1) == "Blend-Mars-BR" && !marsOnLava.steep(), "Mars painted on lava is ringed by Mars blend pieces");
    expect(transitionPieceName(TransitionStyle::WorldBlend, kCornerTopRight | kCornerBottomRight, "Water", "Green") == "Blend-Green-R" && transitionPieceName(TransitionStyle::WorldBlend, kCornerAll & ~kCornerBottomRight, "Water", "Green") == "Blend-Green-Low-BR", "green blend pieces name the grass side");
    const BrushGraph greenLava(std::vector<int>{85, 86}, {"Green", "Lava"});
    expect(greenLava.world(0) == "Green" && greenLava.world(1) == "Lava" && greenLava.style(0, 1) == TransitionStyle::WorldBlend, "GreenWorld Base-85 and Lava Base-86 join with blend pieces");
    BrushTestLattice lavaOnGreen(5, 5, 0, greenLava);
    lavaOnGreen.paint(2, 2, 1, 1);
    expect(lavaOnGreen.piece(2, 2) == "Base-86" && lavaOnGreen.piece(2, 1) == "Blend-Green-T" && lavaOnGreen.piece(1, 2) == "Blend-Green-L" && lavaOnGreen.piece(1, 1) == "Blend-Green-Low-BR" && !lavaOnGreen.steep(), "lava painted on grass is ringed by green blend pieces");
    BrushTestLattice greenOnLava(5, 5, 1, greenLava);
    greenOnLava.paint(2, 2, 1, 0);
    expect(greenOnLava.piece(2, 2) == "Base-85" && greenOnLava.piece(2, 1) == "Blend-Green-B" && greenOnLava.piece(1, 2) == "Blend-Green-R" && greenOnLava.piece(1, 1) == "Blend-Green-BR" && !greenOnLava.steep(), "grass painted on lava is ringed by green blend pieces");

    // Acid Base-85 meets Lava Base-86 with its own blend pieces, beside the Mars and GreenWorld blends.
    const BrushGraph acidLava(std::vector<int>{85, 86}, {"Acid", "Lava"});
    expect(acidLava.style(0, 1) == TransitionStyle::WorldBlend && acidLava.compatible(0, 1), "Acid Base-85 and Lava Base-86 join with blend pieces");
    BrushTestLattice lavaOnAcid(5, 5, 0, acidLava);
    lavaOnAcid.paint(2, 2, 1, 1);
    expect(lavaOnAcid.piece(2, 2) == "Base-86" && lavaOnAcid.piece(2, 1) == "Blend-Acid-T" && lavaOnAcid.piece(1, 2) == "Blend-Acid-L" && lavaOnAcid.piece(1, 1) == "Blend-Acid-Low-BR" && !lavaOnAcid.steep(), "lava painted on Acid is ringed by acid blend pieces");
    BrushTestLattice acidOnLava(5, 5, 1, acidLava);
    acidOnLava.paint(2, 2, 1, 0);
    expect(acidOnLava.piece(2, 2) == "Base-85" && acidOnLava.piece(2, 1) == "Blend-Acid-B" && acidOnLava.piece(1, 2) == "Blend-Acid-R" && acidOnLava.piece(1, 1) == "Blend-Acid-BR" && !acidOnLava.steep(), "Acid painted on lava is ringed by acid blend pieces");

    // The Lava brush loads Mars, GreenWorld, and Acid together, then Desert and
    // Archipelago at other heights. Each Base-85 land keeps its own blend.
    const std::vector<int> lavaHeights = {41, 78, 80, 85, 85, 85, 86, 190};
    expect(paintsShareHeight(lavaHeights) && !paintsShareHeight({41, 86, 190, 85, 80, 78}) && paintsShareHeight({85, 85}), "shared heights stay shared when a later partner uses another height");
    const BrushGraph lavaLands(lavaHeights, {"Lava", "Archi", "Desert", "Mars", "Green", "Acid", "Lava", "Lava"});
    expect(lavaLands.style(3, 6) == TransitionStyle::WorldBlend && lavaLands.style(4, 6) == TransitionStyle::WorldBlend && lavaLands.style(5, 6) == TransitionStyle::WorldBlend, "Mars, GreenWorld, and Acid each join Lava");
    expect(lavaLands.style(3, 4) == TransitionStyle::WorldBlend && lavaLands.compatible(3, 5) && lavaLands.style(3, 5) == TransitionStyle::WorldBlend, "Mars joins GreenWorld and Acid directly");
    expect(lavaLands.compatible(4, 5) && lavaLands.style(4, 5) == TransitionStyle::WorldBlend, "GreenWorld Base-85 joins Acid Base-85");
    expect(lavaLands.compatible(2, 5) && lavaLands.style(2, 5) == TransitionStyle::WorldBlend
        && lavaLands.compatible(2, 4) && lavaLands.style(2, 4) == TransitionStyle::WorldBlend,
        "Desert Base-80 joins Acid Base-85 and GreenWorld Base-85");
    expect(lavaLands.compatible(1, 2) && lavaLands.style(1, 2) == TransitionStyle::WorldBlend,
        "Archipelago Base-78 joins Desert Base-80");
    BrushTestLattice lavaOnAcidAll(5, 5, 5, lavaLands);
    lavaOnAcidAll.paint(2, 2, 1, 6);
    expect(lavaOnAcidAll.piece(2, 2) == "Base-86" && lavaOnAcidAll.piece(2, 1) == "Blend-Acid-T" && lavaOnAcidAll.piece(1, 2) == "Blend-Acid-L" && lavaOnAcidAll.piece(1, 1) == "Blend-Acid-Low-BR" && !lavaOnAcidAll.steep(), "lava painted on Acid stays on the Acid blend when Mars and GreenWorld are loaded");
    BrushTestLattice lavaOnGreenAll(5, 5, 4, lavaLands);
    lavaOnGreenAll.paint(2, 2, 1, 6);
    expect(lavaOnGreenAll.piece(2, 2) == "Base-86" && lavaOnGreenAll.piece(2, 1) == "Blend-Green-T" && lavaOnGreenAll.piece(1, 2) == "Blend-Green-L" && lavaOnGreenAll.piece(1, 1) == "Blend-Green-Low-BR" && !lavaOnGreenAll.steep(), "lava painted on GreenWorld stays on the Green blend when Mars and Acid are loaded");
    BrushTestLattice lavaOnMarsAll(5, 5, 3, lavaLands);
    lavaOnMarsAll.paint(2, 2, 1, 6);
    expect(lavaOnMarsAll.piece(2, 2) == "Base-86" && lavaOnMarsAll.piece(2, 1) == "Blend-Mars-T" && lavaOnMarsAll.piece(1, 1) == "Blend-Mars-Low-BR" && !lavaOnMarsAll.steep(), "lava painted on Mars stays on the Mars blend when the other Base-85 lands are loaded");
    BrushTestLattice acidOnLavaAll(5, 5, 6, lavaLands);
    acidOnLavaAll.paint(2, 2, 1, 5);
    expect(acidOnLavaAll.piece(2, 2) == "Base-85" && acidOnLavaAll.piece(2, 1) == "Blend-Acid-B" && acidOnLavaAll.piece(1, 2) == "Blend-Acid-R" && acidOnLavaAll.piece(1, 1) == "Blend-Acid-BR" && !acidOnLavaAll.steep(), "Acid painted on lava stays on the Acid blend when Mars and GreenWorld are loaded");
    BrushTestLattice acidOnGreenAll(5, 5, 4, lavaLands);
    acidOnGreenAll.paint(2, 2, 1, 5);
    expect(acidOnGreenAll.piece(2, 2) == "Base-85" && acidOnGreenAll.piece(2, 1) == "Blend-GreenAcid-T" && acidOnGreenAll.piece(1, 2) == "Blend-GreenAcid-L" && acidOnGreenAll.piece(1, 1) == "Blend-GreenAcid-Low-BR" && !acidOnGreenAll.steep(), "Acid painted on GreenWorld is ringed by green-acid blend pieces");
    BrushTestLattice greenOnAcidAll(5, 5, 5, lavaLands);
    greenOnAcidAll.paint(2, 2, 1, 4);
    expect(greenOnAcidAll.piece(2, 2) == "Base-85" && greenOnAcidAll.piece(2, 1) == "Blend-GreenAcid-B" && greenOnAcidAll.piece(1, 2) == "Blend-GreenAcid-R" && greenOnAcidAll.piece(1, 1) == "Blend-GreenAcid-BR" && !greenOnAcidAll.steep(), "GreenWorld painted on Acid is ringed by green-acid blend pieces");

    // Acid fills one side. Grass and lava split the other side. The eight ModFlat layouts.
    expect(brushPieceName(lavaLands, {6, 5, 4, 5}) == "Blend-Tri-Acid-R-Grass-B", "acid on the right, grass at the bottom left");
    expect(brushPieceName(lavaLands, {5, 6, 5, 4}) == "Blend-Tri-Acid-L-Grass-B", "acid on the left, grass at the bottom right");
    expect(brushPieceName(lavaLands, {4, 5, 6, 5}) == "Blend-Tri-Acid-R-Grass-T", "acid on the right, grass at the top left");
    expect(brushPieceName(lavaLands, {5, 4, 5, 6}) == "Blend-Tri-Acid-L-Grass-T", "acid on the left, grass at the top right");
    expect(brushPieceName(lavaLands, {5, 5, 6, 4}) == "Blend-Tri-Acid-T-Grass-R", "acid along the top, grass at the bottom right");
    expect(brushPieceName(lavaLands, {5, 5, 4, 6}) == "Blend-Tri-Acid-T-Grass-L", "acid along the top, grass at the bottom left");
    expect(brushPieceName(lavaLands, {6, 4, 5, 5}) == "Blend-Tri-Acid-B-Grass-R", "acid along the bottom, grass at the top right");
    expect(brushPieceName(lavaLands, {4, 6, 5, 5}) == "Blend-Tri-Acid-B-Grass-L", "acid along the bottom, grass at the top left");
    // GreenWorld or Lava filling a side names where the acid is, so every layout with a filled side
    // has a piece. Lava filling a side ends in -Grass, apart from the Acid, Crystal and Lava set.
    expect(brushPieceName(lavaLands, {4, 4, 5, 6}) == "Blend-Tri-Grass-T-Acid-L" && brushPieceName(lavaLands, {6, 5, 4, 4}) == "Blend-Tri-Grass-B-Acid-R"
        && brushPieceName(lavaLands, {4, 5, 4, 6}) == "Blend-Tri-Grass-L-Acid-T", "grass filling a side names where the acid is");
    expect(brushPieceName(lavaLands, {6, 6, 5, 4}) == "Blend-Tri-Lava-T-Acid-L-Grass" && brushPieceName(lavaLands, {5, 6, 4, 6}) == "Blend-Tri-Lava-R-Acid-T-Grass",
        "lava filling a side names where the acid is and ends in -Grass");
    expect(brushPieceName(lavaLands, {4, 5, 6, 4}).empty(), "a layout with no side filled still has no piece");
    expect(brushPieceName(lavaLands, {4, 4, 6, 5}) == "Blend-Tri-Grass-T-Acid-R", "grass filling one side has its own three-way section");
    // Mars, Acid and GreenWorld have their own set, so a cell of those three gets its piece rather than
    // a green, acid and lava one.
    expect(brushPieceName(lavaLands, {3, 5, 4, 5}) == "Blend-Tri-Acid-R-Grass-B-Mars", "Mars, Acid and GreenWorld use their own three-way piece");
    BrushTestLattice acidOnGreenLava(6, 6, 4, lavaLands);
    acidOnGreenLava.paint(3, 2, 1, 6);
    acidOnGreenLava.paint(2, 3, 1, 5);
    expect(acidOnGreenLava.piece(2, 2) == "Blend-Tri-Acid-B-Grass-L" && !acidOnGreenLava.steep(), "acid under a grass and lava edge uses the three-way piece");

    // Desert Base-80 meets Lava Base-86 directly. The ocean coast stays on Base-80.
    const BrushGraph desertLava(std::vector<int>{0, 80, 86}, {"Desert", "Desert", "Lava"});
    expect(desertLava.style(1, 2) == TransitionStyle::WorldBlend && desertLava.style(0, 1) == TransitionStyle::Coast && desertLava.style(0, 2) == TransitionStyle::None, "Desert Base-80 joins Lava Base-86, and the desert coast stays on the water");
    BrushTestLattice lavaOnDesert(5, 5, 1, desertLava);
    lavaOnDesert.paint(2, 2, 1, 2);
    expect(lavaOnDesert.piece(2, 2) == "Base-86" && lavaOnDesert.piece(2, 1) == "Blend-Desert-T" && lavaOnDesert.piece(1, 1) == "Blend-Desert-Low-BR" && !lavaOnDesert.steep(), "lava painted on Desert is ringed by desert blend pieces");
    BrushTestLattice desertOnLava(5, 5, 2, desertLava);
    desertOnLava.paint(2, 2, 1, 1);
    expect(desertOnLava.piece(2, 2) == "Base-80" && desertOnLava.piece(2, 1) == "Blend-Desert-B" && desertOnLava.piece(1, 1) == "Blend-Desert-BR" && !desertOnLava.steep(), "Desert painted on lava is ringed by desert blend pieces");

    // Ice is Base-0 water, Base-85 land, and Base-170 high ground.
    const BrushGraph ice(std::vector<int>{0, 85, 170});
    expect(ice.style(0, 1) == TransitionStyle::Coast && ice.style(1, 2) == TransitionStyle::Cliff && ice.style(0, 2) == TransitionStyle::None, "Ice joins water to land with coasts and land to Base-170 with cliffs");
    BrushTestLattice iceLand(5, 5, 0, ice);
    iceLand.paint(2, 2, 1, 1);
    expect(iceLand.piece(2, 2) == "Base-85" && iceLand.piece(2, 1) == "Coast-Water-T" && iceLand.piece(1, 1) == "Coast-Land-BR" && !iceLand.steep(), "Ice land in the water uses coast pieces");
    BrushTestLattice iceHigh(5, 5, 1, ice);
    iceHigh.paint(2, 2, 1, 2);
    expect(iceHigh.piece(2, 2) == "Base-170" && iceHigh.piece(2, 1) == "Cliff-High-B" && iceHigh.piece(1, 1) == "Cliff-High-BR" && !iceHigh.steep(), "Ice high ground meets Base-85 with cliff pieces");

    // Ice Base-85 meets Mars Base-85. The pieces name the ice side.
    const BrushGraph bareIceMars(std::vector<int>{85, 85});
    expect(bareIceMars.style(0, 1) == TransitionStyle::None, "Base-85 beside Base-85 stays apart until the worlds are named");
    const BrushGraph iceMars(std::vector<int>{85, 85}, {"Ice", "Mars"});
    expect(iceMars.style(0, 1) == TransitionStyle::WorldBlend && iceMars.compatible(0, 1), "Ice Base-85 and Mars Base-85 join with blend pieces");
    const BrushGraph marsThenIce(std::vector<int>{85, 85}, {"Mars", "Ice"});
    expect(brushPieceName(iceMars, {0, 0, 1, 1}) == "Blend-IceMars-T" && brushPieceName(marsThenIce, {1, 1, 0, 0}) == "Blend-IceMars-T" && brushPieceName(iceMars, {1, 1, 1, 0}) == "Blend-IceMars-BR", "the ice mars blend marks the ice");
    expect(transitionVariation("Blend-IceMars-T-02", "Blend-IceMars-T") == 2 && transitionVariation("Blend-IceMars-TR-01", "Blend-IceMars-T") < 0 && transitionVariation("Blend-IceMars-T-01", "Blend-Mars") < 0 && transitionVariation("Blend-IceMars-Low-BL-01", "Blend-IceMars-L") < 0, "an ice mars piece is not the lava blend");
    const BrushGraph iceGreen(std::vector<int>{85, 85}, {"Ice", "Green"});
    expect(iceGreen.style(0, 1) == TransitionStyle::WorldBlend && iceGreen.compatible(0, 1), "Ice Base-85 and GreenWorld Base-85 join with blend pieces");
    const BrushGraph greenThenIce(std::vector<int>{85, 85}, {"Green", "Ice"});
    expect(brushPieceName(iceGreen, {0, 0, 1, 1}) == "Blend-IceGreen-T" && brushPieceName(greenThenIce, {1, 1, 0, 0}) == "Blend-IceGreen-T" && brushPieceName(iceGreen, {1, 1, 1, 0}) == "Blend-IceGreen-BR", "the ice green blend marks the ice");
    expect(transitionVariation("Blend-IceGreen-T-02", "Blend-IceGreen-T") == 2 && transitionVariation("Blend-IceGreen-TR-01", "Blend-IceGreen-T") < 0 && transitionVariation("Blend-IceGreen-T-01", "Blend-Green") < 0 && transitionVariation("Blend-IceGreen-T-01", "Blend-IceMars") < 0 && transitionVariation("Blend-IceGreen-L-01", "Blend-GreenAcid-L") < 0, "an ice green piece is not the grass or mars blend");
    const BrushGraph iceLands(std::vector<int>{85, 85, 85, 85}, {"Ice", "Mars", "Green", "Acid"});
    expect(brushPieceName(iceLands, {0, 0, 1, 1}) == "Blend-IceMars-T" && brushPieceName(iceLands, {0, 0, 2, 2}) == "Blend-IceGreen-T" && brushPieceName(iceLands, {2, 2, 3, 3}) == "Blend-GreenAcid-T" && iceLands.style(0, 3) == TransitionStyle::WorldBlend && brushPieceName(iceLands, {0, 0, 3, 3}) == "Blend-IceAcid-T" && brushPieceName(iceLands, {1, 1, 3, 3}) == "Blend-AcidMars-B" && brushPieceName(iceLands, {1, 1, 2, 2}) == "Blend-GreenMars-T", "Ice keeps a separate blend for Mars, GreenWorld, and Acid, and GreenWorld meets Mars with its own");
    // Crystal Base-85 and Lava Base-86 meet with the Blend-CrystalLava pieces, which mark Crystal.
    // Crystal keeps its own coast, and the other Base-85 lands beside Lava keep their blends.
    const BrushGraph crystalLava(std::vector<int>{0, 85, 85, 86}, {"Crystal", "Crystal", "Mars", "Lava"});
    expect(crystalLava.style(1, 3) == TransitionStyle::WorldBlend && crystalLava.style(0, 1) == TransitionStyle::Coast && crystalLava.style(1, 2) == TransitionStyle::WorldBlend
        && brushPieceName(crystalLava, {1, 1, 2, 2}) == "Blend-CrystalMars-T",
        "Crystal joins Lava, keeps its coast, and joins Mars with its own blend");
    expect(brushPieceName(crystalLava, {1, 1, 3, 3}) == "Blend-CrystalLava-T" && brushPieceName(crystalLava, {3, 3, 3, 1}) == "Blend-CrystalLava-BR" && brushPieceName(crystalLava, {1, 1, 1, 3}) == "Blend-CrystalLava-Low-BR"
        && brushPieceName(crystalLava, {2, 2, 3, 3}) == "Blend-Mars-T", "the Crystal Lava blend marks Crystal, and Mars beside Lava keeps its own blend");
    BrushTestLattice lavaOnCrystal(5, 5, 1, crystalLava);
    lavaOnCrystal.paint(2, 2, 1, 3);
    expect(lavaOnCrystal.piece(2, 2) == "Base-86" && lavaOnCrystal.piece(2, 1) == "Blend-CrystalLava-T" && lavaOnCrystal.piece(1, 2) == "Blend-CrystalLava-L" && lavaOnCrystal.piece(1, 1) == "Blend-CrystalLava-Low-BR" && !lavaOnCrystal.steep(),
        "Lava painted on Crystal is ringed by Crystal Lava blend pieces");

    // GreenWorld Base-85 and Metal Base-85 meet with the Blend-GreenMetal pieces, which mark Metal.
    // Each land keeps its own coast: GreenWorld land does not join Metal's water.
    const BrushGraph greenMetal(std::vector<int>{0, 68, 85, 85, 139}, {"Metal", "Metal", "Metal", "Green", "Metal"});
    expect(greenMetal.style(2, 3) == TransitionStyle::WorldBlend && greenMetal.style(0, 3) == TransitionStyle::None && greenMetal.style(1, 3) == TransitionStyle::None
        && greenMetal.style(0, 2) == TransitionStyle::Coast && greenMetal.style(1, 2) == TransitionStyle::ShallowCoast && greenMetal.style(2, 4) == TransitionStyle::Cliff,
        "GreenWorld joins Metal land only, and Metal keeps its water and cliffs");
    expect(brushPieceName(greenMetal, {2, 2, 3, 3}) == "Blend-GreenMetal-T" && brushPieceName(greenMetal, {3, 3, 3, 2}) == "Blend-GreenMetal-BR" && brushPieceName(greenMetal, {2, 2, 2, 3}) == "Blend-GreenMetal-Low-BR",
        "the GreenWorld Metal blend marks Metal");
    BrushTestLattice grassOnMetal(5, 5, 2, greenMetal);
    grassOnMetal.paint(2, 2, 1, 3);
    expect(grassOnMetal.piece(2, 2) == "Base-85" && grassOnMetal.piece(2, 1) == "Blend-GreenMetal-T" && grassOnMetal.piece(1, 2) == "Blend-GreenMetal-L" && grassOnMetal.piece(1, 1) == "Blend-GreenMetal-Low-BR" && !grassOnMetal.steep(),
        "GreenWorld painted on Metal is ringed by GreenWorld Metal blend pieces");
    const BrushGraph greenBesideMarsWater(std::vector<int>{0, 85, 85}, {"Mars", "Mars", "Green"});
    expect(greenBesideMarsWater.style(0, 1) == TransitionStyle::Coast && greenBesideMarsWater.style(0, 2) == TransitionStyle::None && greenBesideMarsWater.distance(0, 2) == 2,
        "GreenWorld reaches Mars water through Mars land");

    // GreenWorld Base-85 and Mars Base-85 meet with the Blend-GreenMars pieces, which mark Mars.
    const BrushGraph greenMars(std::vector<int>{0, 85, 85, 86}, {"Green", "Green", "Mars", "Lava"});
    expect(greenMars.style(1, 2) == TransitionStyle::WorldBlend && greenMars.style(1, 3) == TransitionStyle::WorldBlend && greenMars.style(2, 3) == TransitionStyle::WorldBlend, "GreenWorld and Mars join each other and Lava");
    expect(brushPieceName(greenMars, {1, 1, 2, 2}) == "Blend-GreenMars-B" && brushPieceName(greenMars, {2, 2, 1, 1}) == "Blend-GreenMars-T" && brushPieceName(greenMars, {2, 2, 2, 1}) == "Blend-GreenMars-Low-BR", "the GreenWorld Mars blend marks Mars");
    BrushTestLattice marsOnGreen(5, 5, 1, greenMars);
    marsOnGreen.paint(2, 2, 1, 2);
    expect(marsOnGreen.piece(2, 2) == "Base-85" && marsOnGreen.piece(2, 1) == "Blend-GreenMars-B" && marsOnGreen.piece(1, 2) == "Blend-GreenMars-R" && marsOnGreen.piece(1, 1) == "Blend-GreenMars-BR" && !marsOnGreen.steep(), "Mars painted on GreenWorld is ringed by GreenWorld Mars blend pieces");

    // Mars Base-0 and GreenWorld Base-0 meet with Blend-WaterGreenMars, which marks the Mars water.
    // The Mars brush holds GreenWorld's water and land but none of GreenWorld's coast pieces.
    const BrushGraph marsWater(std::vector<int>{0, 0, 85, 85, 255}, {"Mars", "Green", "Mars", "Green", "Mars"}, false, "Mars");
    expect(marsWater.style(0, 1) == TransitionStyle::WorldBlend && marsWater.style(0, 2) == TransitionStyle::Coast
            && marsWater.style(1, 3) == TransitionStyle::None && marsWater.style(2, 3) == TransitionStyle::WorldBlend
            && marsWater.style(1, 2) == TransitionStyle::None && marsWater.distance(1, 2) == 2 && marsWater.stepToward(1, 2) == 0,
        "Mars water joins GreenWorld water, and Mars land reaches GreenWorld water through Mars water");
    expect(brushPieceName(marsWater, {0, 0, 1, 1}) == "Blend-WaterGreenMars-T" && brushPieceName(marsWater, {1, 1, 1, 0}) == "Blend-WaterGreenMars-BR"
            && brushPieceName(marsWater, {0, 0, 0, 1}) == "Blend-WaterGreenMars-Low-BR",
        "the water blend marks the Mars water");
    expect(transitionVariation("Blend-WaterGreenMars-T-01", "Blend-GreenMars-T") < 0 && transitionVariation("Blend-GreenMars-T-01", "Blend-WaterGreenMars-T") < 0,
        "the water blend and the land blend keep their own pieces");
    const BrushGraph anyBrush(std::vector<int>{0, 0, 85, 85}, {"Mars", "Green", "Mars", "Green"});
    expect(anyBrush.style(1, 3) == TransitionStyle::Coast, "without a brush land, GreenWorld keeps its own coast");
    const BrushGraph greenWater(std::vector<int>{0, 0, 68, 85, 85, 219}, {"Green", "Mars", "Green", "Green", "Mars", "Green"}, false, "Green");
    expect(greenWater.style(0, 1) == TransitionStyle::WorldBlend && greenWater.style(1, 2) == TransitionStyle::None && greenWater.style(1, 4) == TransitionStyle::None
            && greenWater.style(0, 3) == TransitionStyle::Coast && greenWater.style(3, 4) == TransitionStyle::WorldBlend,
        "the GreenWorld brush blends into Mars water, and Mars water meets no GreenWorld shallows");
    // Ice and Metal draw GreenWorld's blue water, so their Base-0 meets Mars Base-0 with the same pieces.
    const BrushGraph iceWater(std::vector<int>{0, 0, 85, 85, 170}, {"Ice", "Mars", "Ice", "Mars", "Ice"}, false, "Ice");
    const BrushGraph metalWater(std::vector<int>{0, 0, 68, 85, 85}, {"Metal", "Mars", "Metal", "Metal", "Mars"}, false, "Metal");
    expect(iceWater.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(iceWater, {1, 1, 0, 0}) == "Blend-WaterGreenMars-T"
            && metalWater.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(metalWater, {0, 1, 0, 1}) == "Blend-WaterGreenMars-R"
            && metalWater.style(1, 2) == TransitionStyle::None,
        "Ice and Metal water fade into Mars water through the GreenWorld water pieces");
    {
        // An Ice shore under the Mars brush: its water reads as GreenWorld Base-0, the same picture.
        const BrushGraph marsByIce(std::vector<int>{0, 0, 85, 85}, {"Mars", "Green", "Mars", "Ice"}, false, "Mars");
        BrushTestLattice shore(9, 7, 3, marsByIce);
        for (auto& row : shore.levels) {
            for (int x = 0; x < 3; ++x) {
                row[static_cast<std::size_t>(x)] = 1;
            }
        }
        const auto read = [&](int x, int y) { return shore.read(x, y); };
        expect(brushPlanMovesForeignCoast(planBrush(9, 7, 3, 3, 1, 2, marsByIce, read), marsByIce, "Mars", 9, 7, read)
                && !brushPlanMovesForeignCoast(planBrush(9, 7, 6, 3, 1, 2, marsByIce, read), marsByIce, "Mars", 9, 7, read),
            "Mars Base-85 on an Ice coast is refused, and inland it still blends");
        // The Ice brush over a GreenWorld shore keeps its old behaviour: the water there is its own.
        const BrushGraph iceByGreen(std::vector<int>{0, 0, 85, 85}, {"Ice", "Mars", "Ice", "Green"}, false, "Ice");
        BrushTestLattice greenCoast(9, 7, 3, iceByGreen);
        for (auto& row : greenCoast.levels) {
            for (int x = 0; x < 3; ++x) {
                row[static_cast<std::size_t>(x)] = 0;
            }
        }
        const auto readGreen = [&](int x, int y) { return greenCoast.read(x, y); };
        expect(!brushPlanMovesForeignCoast(planBrush(9, 7, 3, 3, 1, 2, iceByGreen, readGreen), iceByGreen, "Ice", 9, 7, readGreen),
            "Ice on a GreenWorld coast is not refused, since the water is the same");
    }
    // Crystal water meets the same blue water with Blend-WaterGreenCrystal, which marks the Crystal water.
    const BrushGraph crystalWater(std::vector<int>{0, 0, 85, 85}, {"Crystal", "Green", "Crystal", "Green"}, false, "Crystal");
    const BrushGraph greenBrushWaters(std::vector<int>{0, 0, 0, 85}, {"Green", "Mars", "Crystal", "Green"}, false, "Green");
    expect(crystalWater.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(crystalWater, {0, 0, 1, 1}) == "Blend-WaterGreenCrystal-T"
            && brushPieceName(crystalWater, {1, 1, 1, 0}) == "Blend-WaterGreenCrystal-BR" && crystalWater.style(1, 3) == TransitionStyle::None
            && greenBrushWaters.style(0, 2) == TransitionStyle::WorldBlend && brushPieceName(greenBrushWaters, {2, 0, 2, 0}) == "Blend-WaterGreenCrystal-L"
            && greenBrushWaters.style(1, 2) == TransitionStyle::WorldBlend,
        "Crystal water fades into the blue water and into Mars water");
    BrushTestLattice crystalIsland(7, 7, 1, crystalWater);
    crystalIsland.paint(3, 3, 1, 2);
    expect(crystalIsland.piece(3, 3) == "Base-85" && crystalIsland.read(3, 2) == 0 && crystalIsland.read(0, 0) == 1 && !crystalIsland.steep(),
        "a Crystal island in GreenWorld water sits in Crystal water that fades into the sea");
    // Archipelago and Desert share one water, which fades into the blue water with Blend-WaterGreenDesert.
    // Lush water stands at Base-27 and fades down into it with Blend-WaterGreenLush.
    const BrushGraph sandWater(std::vector<int>{0, 0, 68, 78, 85}, {"Archi", "Green", "Archi", "Archi", "Green"}, false, "Archi");
    const BrushGraph lushWater(std::vector<int>{0, 27, 77, 85}, {"Green", "Lush", "Lush", "Green"}, false, "Lush");
    const BrushGraph blueBrush(std::vector<int>{0, 0, 27, 68, 77, 80, 85}, {"Green", "Desert", "Lush", "Green", "Lush", "Desert", "Green"}, false, "Green");
    expect(sandWater.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(sandWater, {0, 0, 1, 1}) == "Blend-WaterGreenDesert-T"
            && sandWater.style(1, 2) == TransitionStyle::None && sandWater.style(1, 3) == TransitionStyle::None,
        "Archipelago water fades into the blue water through the Desert water pieces");
    expect(lushWater.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(lushWater, {1, 1, 0, 0}) == "Blend-WaterGreenLush-T"
            && brushPieceName(lushWater, {0, 1, 0, 1}) == "Blend-WaterGreenLush-R" && lushWater.style(1, 2) == TransitionStyle::Coast
            && lushWater.style(0, 3) == TransitionStyle::None && lushWater.distance(0, 2) == 2,
        "Lush Base-27 water fades down into the blue Base-0 water");
    expect(blueBrush.style(0, 1) == TransitionStyle::WorldBlend && blueBrush.style(0, 2) == TransitionStyle::WorldBlend
            && blueBrush.style(1, 2) == TransitionStyle::WorldBlend && blueBrush.style(1, 5) == TransitionStyle::None && blueBrush.style(2, 4) == TransitionStyle::None
            && blueBrush.style(2, 3) == TransitionStyle::None && brushPieceName(blueBrush, {0, 2, 0, 2}) == "Blend-WaterGreenLush-R",
        "the GreenWorld brush blends into Desert and Lush water, which blend with each other, but holds none of their coasts");
    BrushTestLattice lushIsland(7, 7, 0, lushWater);
    lushIsland.paint(3, 3, 1, 2);
    expect(lushIsland.piece(3, 3) == "Base-77" && lushIsland.read(3, 2) == 1 && lushIsland.read(0, 0) == 0 && !lushIsland.steep(),
        "a Lush island in GreenWorld water sits in Lush water that fades down into the sea");
    {
        // An Archipelago shore under the GreenWorld brush, whose water the brush reads as Desert water.
        const BrushGraph blueByArchi(std::vector<int>{0, 0, 78, 85}, {"Green", "Desert", "Archi", "Green"}, false, "Green");
        BrushTestLattice shore(9, 7, 2, blueByArchi);
        for (auto& row : shore.levels) {
            for (int x = 0; x < 3; ++x) {
                row[static_cast<std::size_t>(x)] = 1;
            }
        }
        const auto read = [&](int x, int y) { return shore.read(x, y); };
        expect(brushPlanMovesForeignCoast(planBrush(9, 7, 3, 3, 1, 3, blueByArchi, read), blueByArchi, "Green", 9, 7, read),
            "GreenWorld Base-85 on an Archipelago coast is refused");
        const BrushGraph landBlend(std::vector<int>{0, 0, 78, 80, 85}, {"Green", "Desert", "Archi", "Desert", "Green"}, false, "Green");
        BrushTestLattice lands(9, 7, 2, landBlend);
        for (auto& row : lands.levels) {
            for (int x = 0; x < 3; ++x) {
                row[static_cast<std::size_t>(x)] = 3;
            }
        }
        const auto readLands = [&](int x, int y) { return lands.read(x, y); };
        expect(!brushPlanMovesForeignCoast(planBrush(9, 7, 3, 3, 1, 4, landBlend, readLands), landBlend, "Green", 9, 7, readLands),
            "an Archipelago and Desert land blend is not a coast");
    }
    // Acid water fades into the blue water with Blend-WaterGreenAcid, which marks the Acid water.
    const BrushGraph acidWater(std::vector<int>{0, 0, 85, 85}, {"Acid", "Green", "Acid", "Green"}, false, "Acid");
    expect(acidWater.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(acidWater, {0, 0, 1, 1}) == "Blend-WaterGreenAcid-T"
            && acidWater.style(1, 3) == TransitionStyle::None && acidWater.style(2, 3) == TransitionStyle::WorldBlend,
        "Acid water fades into the blue water");
    BrushTestLattice acidIsland(7, 7, 1, acidWater);
    acidIsland.paint(3, 3, 1, 2);
    expect(acidIsland.piece(3, 3) == "Base-85" && acidIsland.read(3, 2) == 0 && acidIsland.read(0, 0) == 1 && !acidIsland.steep(),
        "an Acid island in GreenWorld water sits in Acid water that fades into the sea");
    // Archipelago and Desert water fades into Acid, Lush, Crystal and Mars water with Blend-WaterDesert
    // pieces, which mark the other water. Lush's Base-27 water still stands higher.
    const BrushGraph desertWaters(std::vector<int>{0, 0, 0, 0, 0, 27, 80}, {"Desert", "Acid", "Crystal", "Mars", "Green", "Lush", "Desert"}, false, "Desert");
    expect(desertWaters.style(0, 1) == TransitionStyle::WorldBlend && desertWaters.style(0, 2) == TransitionStyle::WorldBlend
            && desertWaters.style(0, 3) == TransitionStyle::WorldBlend && desertWaters.style(0, 5) == TransitionStyle::WorldBlend
            && desertWaters.style(0, 4) == TransitionStyle::WorldBlend && desertWaters.style(1, 3) == TransitionStyle::WorldBlend
            && desertWaters.style(1, 2) == TransitionStyle::WorldBlend,
        "Desert water fades into Acid, Crystal, Mars, Lush and the blue water, and Acid water into Mars and Crystal water");
    expect(brushPieceName(desertWaters, {1, 1, 0, 0}) == "Blend-WaterDesertAcid-T" && brushPieceName(desertWaters, {0, 5, 0, 5}) == "Blend-WaterDesertLush-R"
            && brushPieceName(desertWaters, {0, 0, 0, 2}) == "Blend-WaterDesertCrystal-BR" && brushPieceName(desertWaters, {3, 3, 3, 0}) == "Blend-WaterDesertMars-Low-BR"
            && brushPieceName(desertWaters, {4, 4, 0, 0}) == "Blend-WaterGreenDesert-B",
        "the Desert water blends mark the other water");
    const BrushGraph marsByArchi(std::vector<int>{0, 0, 85}, {"Archi", "Mars", "Mars"}, false, "Mars");
    BrushTestLattice marsInArchiSea(7, 7, 0, marsByArchi);
    marsInArchiSea.paint(3, 3, 1, 2);
    expect(brushPieceName(marsByArchi, {1, 1, 0, 0}) == "Blend-WaterDesertMars-T" && marsInArchiSea.piece(3, 3) == "Base-85"
            && marsInArchiSea.read(3, 2) == 1 && marsInArchiSea.read(0, 0) == 0 && !marsInArchiSea.steep(),
        "a Mars island in an Archipelago sea sits in Mars water that fades into it");
    // Mars water fades into Lush, Crystal and Acid water with Blend-WaterMars pieces, which mark the other water.
    const BrushGraph marsWaters(std::vector<int>{0, 0, 0, 0, 27, 85}, {"Mars", "Crystal", "Acid", "Green", "Lush", "Mars"}, false, "Mars");
    expect(marsWaters.style(0, 1) == TransitionStyle::WorldBlend && marsWaters.style(0, 2) == TransitionStyle::WorldBlend
            && marsWaters.style(0, 4) == TransitionStyle::WorldBlend && marsWaters.style(1, 2) == TransitionStyle::WorldBlend
            && brushPieceName(marsWaters, {1, 1, 0, 0}) == "Blend-WaterMarsCrystal-T" && brushPieceName(marsWaters, {0, 2, 0, 2}) == "Blend-WaterMarsAcid-R"
            && brushPieceName(marsWaters, {4, 4, 4, 0}) == "Blend-WaterMarsLush-Low-BR" && brushPieceName(marsWaters, {0, 0, 3, 3}) == "Blend-WaterGreenMars-T",
        "Mars water fades into Lush, Crystal and Acid water");
    const BrushGraph crystalByMars(std::vector<int>{0, 0, 85}, {"Mars", "Crystal", "Crystal"}, false, "Crystal");
    BrushTestLattice crystalInMarsSea(7, 7, 0, crystalByMars);
    crystalInMarsSea.paint(3, 3, 1, 2);
    expect(crystalInMarsSea.piece(3, 3) == "Base-85" && crystalInMarsSea.read(3, 2) == 1 && crystalInMarsSea.read(0, 0) == 0 && !crystalInMarsSea.steep(),
        "a Crystal island in a Mars sea sits in Crystal water that fades into it");
    // Lush Base-27 water falls into Crystal and Acid Base-0 water with Blend-WaterLush pieces, which mark the lower water.
    const BrushGraph lushWaters(std::vector<int>{0, 0, 27, 77}, {"Crystal", "Acid", "Lush", "Lush"}, false, "Lush");
    expect(lushWaters.style(0, 2) == TransitionStyle::WorldBlend && lushWaters.style(1, 2) == TransitionStyle::WorldBlend
            && lushWaters.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(lushWaters, {0, 0, 2, 2}) == "Blend-WaterLushCrystal-T"
            && brushPieceName(lushWaters, {2, 1, 2, 1}) == "Blend-WaterLushAcid-R" && brushPieceName(lushWaters, {1, 1, 0, 0}) == "Blend-WaterCrystalAcid-T"
            && brushPieceName(lushWaters, {0, 0, 0, 1}) == "Blend-WaterCrystalAcid-BR",
        "Lush water falls into Crystal and Acid water, and Crystal water fades into Acid water");
    const BrushGraph acidByLush(std::vector<int>{0, 27, 85}, {"Acid", "Lush", "Acid"}, false, "Acid");
    BrushTestLattice acidInLushSea(7, 7, 1, acidByLush);
    acidInLushSea.paint(3, 3, 1, 2);
    expect(acidInLushSea.piece(3, 3) == "Base-85" && acidInLushSea.read(3, 2) == 0 && acidInLushSea.read(0, 0) == 1 && !acidInLushSea.steep(),
        "an Acid island in a Lush sea sits in Acid water that rises into it");
    BrushTestLattice marsIsland(7, 7, 1, marsWater);
    marsIsland.paint(3, 3, 1, 2);
    bool waterRing = false;
    for (int cy = 0; cy < 7; ++cy) {
        for (int cx = 0; cx < 7; ++cx) {
            waterRing = waterRing || marsIsland.piece(cx, cy).starts_with("Blend-WaterGreenMars-");
        }
    }
    expect(marsIsland.piece(3, 3) == "Base-85" && marsIsland.piece(3, 2) == "Coast-Water-T" && waterRing && marsIsland.piece(0, 0) == "Base-0"
            && marsIsland.read(0, 0) == 1 && marsIsland.read(3, 2) == 0 && !marsIsland.steep(),
        "a Mars island in GreenWorld water sits in Mars water that fades into the GreenWorld sea");
    // A GreenWorld shore: water left of x = 3, land from x = 3.
    const auto greenWaterShore = [&] {
        BrushTestLattice shore(9, 7, 3, marsWater);
        for (auto& row : shore.levels) {
            for (int x = 0; x < 3; ++x) {
                row[static_cast<std::size_t>(x)] = 1;
            }
        }
        return shore;
    };
    {
        BrushTestLattice shore = greenWaterShore();
        const BrushPlan onCoast = planBrush(shore.cellsX, shore.cellsY, 3, 3, 1, 2, shore.graph, [&](int x, int y) { return shore.read(x, y); });
        expect(brushPlanMovesForeignCoast(onCoast, shore.graph, "Mars", shore.cellsX, shore.cellsY, [&](int x, int y) { return shore.read(x, y); }),
            "Mars Base-85 on a GreenWorld coast is refused");
        const BrushPlan inland = planBrush(shore.cellsX, shore.cellsY, 6, 3, 1, 2, shore.graph, [&](int x, int y) { return shore.read(x, y); });
        expect(!brushPlanMovesForeignCoast(inland, shore.graph, "Mars", shore.cellsX, shore.cellsY, [&](int x, int y) { return shore.read(x, y); }),
            "Mars Base-85 inland on GreenWorld still blends");
        const BrushPlan offshore = planBrush(shore.cellsX, shore.cellsY, 0, 3, 1, 0, shore.graph, [&](int x, int y) { return shore.read(x, y); });
        expect(brushPlanMovesForeignCoast(offshore, shore.graph, "Mars", shore.cellsX, shore.cellsY, [&](int x, int y) { return shore.read(x, y); })
                == (offshore.nodes.end() != std::find_if(offshore.nodes.begin(), offshore.nodes.end(), [](const BrushNode& node) { return node.x >= 2; })),
            "Mars water beside a GreenWorld coast is refused only when it moves that coast");
    }
    BrushTestLattice greenOnIce(5, 5, 0, iceGreen);
    greenOnIce.paint(2, 2, 1, 1);
    expect(greenOnIce.piece(2, 2) == "Base-85" && greenOnIce.piece(2, 1) == "Blend-IceGreen-T" && greenOnIce.piece(1, 2) == "Blend-IceGreen-L" && greenOnIce.piece(1, 1) == "Blend-IceGreen-Low-BR" && !greenOnIce.steep(), "GreenWorld painted on Ice is ringed by ice green blend pieces");
    BrushTestLattice iceOnGreen(5, 5, 1, iceGreen);
    iceOnGreen.paint(2, 2, 1, 0);
    expect(iceOnGreen.piece(2, 2) == "Base-85" && iceOnGreen.piece(2, 1) == "Blend-IceGreen-B" && iceOnGreen.piece(1, 2) == "Blend-IceGreen-R" && iceOnGreen.piece(1, 1) == "Blend-IceGreen-BR" && !iceOnGreen.steep(), "Ice painted on GreenWorld is ringed by ice green blend pieces");
    BrushTestLattice marsOnIce(5, 5, 0, iceMars);
    marsOnIce.paint(2, 2, 1, 1);
    expect(marsOnIce.piece(2, 2) == "Base-85" && marsOnIce.piece(2, 1) == "Blend-IceMars-T" && marsOnIce.piece(1, 2) == "Blend-IceMars-L" && marsOnIce.piece(1, 1) == "Blend-IceMars-Low-BR" && !marsOnIce.steep(), "Mars painted on Ice is ringed by ice mars blend pieces");
    BrushTestLattice iceOnMars(5, 5, 1, iceMars);
    iceOnMars.paint(2, 2, 1, 0);
    expect(iceOnMars.piece(2, 2) == "Base-85" && iceOnMars.piece(2, 1) == "Blend-IceMars-B" && iceOnMars.piece(1, 2) == "Blend-IceMars-R" && iceOnMars.piece(1, 1) == "Blend-IceMars-BR" && !iceOnMars.steep(), "Ice painted on Mars is ringed by ice mars blend pieces");
    const BrushGraph iceShore(std::vector<int>{0, 85, 85, 170}, {"Ice", "Ice", "Mars", "Ice"});
    expect(iceShore.style(0, 1) == TransitionStyle::Coast && iceShore.style(0, 2) == TransitionStyle::None && iceShore.style(1, 2) == TransitionStyle::WorldBlend && iceShore.style(1, 3) == TransitionStyle::Cliff && iceShore.style(2, 3) == TransitionStyle::None && iceShore.distance(0, 2) == 2 && iceShore.distance(2, 3) == 2, "Ice keeps its coast and its cliff when Mars Base-85 is a paint");
    const BrushGraph marsShore(std::vector<int>{0, 85, 85, 86, 255}, {"Mars", "Mars", "Ice", "Lava", "Mars"});
    expect(marsShore.style(0, 1) == TransitionStyle::Coast && marsShore.style(1, 2) == TransitionStyle::WorldBlend && marsShore.style(0, 2) == TransitionStyle::None && marsShore.style(2, 3) == TransitionStyle::WorldBlend && brushPieceName(marsShore, {2, 2, 3, 3}) == "Blend-IceLava-T" && marsShore.style(2, 4) == TransitionStyle::None && marsShore.distance(2, 4) == 2 && brushPieceName(marsShore, {1, 1, 3, 3}) == "Blend-Mars-T" && brushPieceName(marsShore, {2, 2, 1, 1}) == "Blend-IceMars-T", "Ice joins Lava directly and reaches the Mars cliff through Mars land");
    // Ice, GreenWorld and Lava share a cell when one fills a side and the other two take a corner
    // each across from it. The pieces live in BlendTiles/3-Way.
    const BrushGraph iceGreenLava(std::vector<int>{85, 85, 86}, {"Ice", "Green", "Lava"});
    expect(brushPieceName(iceGreenLava, {0, 0, 1, 2}) == "Blend-Tri-Ice-T-Grass-L" && brushPieceName(iceGreenLava, {0, 0, 2, 1}) == "Blend-Tri-Ice-T-Grass-R"
        && brushPieceName(iceGreenLava, {0, 2, 0, 1}) == "Blend-Tri-Ice-L-Grass-B" && brushPieceName(iceGreenLava, {1, 2, 0, 0}) == "Blend-Tri-Ice-B-Grass-L",
        "ice filling a side names where the grass is");
    expect(brushPieceName(iceGreenLava, {1, 1, 0, 2}) == "Blend-Tri-Grass-T-Ice-L" && brushPieceName(iceGreenLava, {0, 1, 2, 1}) == "Blend-Tri-Grass-R-Ice-T"
        && brushPieceName(iceGreenLava, {2, 0, 2, 1}) == "Blend-Tri-Lava-L-Grass-B" && brushPieceName(iceGreenLava, {1, 0, 2, 2}) == "Blend-Tri-Lava-B-Grass-L",
        "grass filling a side names where the ice is, and lava filling a side names where the grass is");
    // The same pieces exist with Archipelago or Mars as the third land.
    const BrushGraph iceArchiLava(std::vector<int>{78, 85, 86}, {"Archi", "Ice", "Lava"});
    expect(iceArchiLava.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(iceArchiLava, {1, 1, 0, 0}) == "Blend-IceArchi-T" && brushPieceName(iceArchiLava, {0, 0, 0, 1}) == "Blend-IceArchi-BR",
        "Ice joins Archipelago with its own blend, which marks the ice");
    expect(brushPieceName(iceArchiLava, {1, 1, 0, 2}) == "Blend-Tri-Ice-T-Archi-L" && brushPieceName(iceArchiLava, {0, 0, 1, 2}) == "Blend-Tri-Archi-T-Ice-L"
        && brushPieceName(iceArchiLava, {2, 2, 1, 0}) == "Blend-Tri-Lava-T-Archi-R" && brushPieceName(iceArchiLava, {0, 2, 0, 1}) == "Blend-Tri-Archi-L-Ice-B",
        "Ice, Archipelago and Lava three-way pieces");
    const BrushGraph iceMarsLava(std::vector<int>{85, 85, 86}, {"Ice", "Mars", "Lava"});
    expect(brushPieceName(iceMarsLava, {0, 0, 1, 2}) == "Blend-Tri-Ice-T-Mars-L" && brushPieceName(iceMarsLava, {1, 1, 0, 2}) == "Blend-Tri-Mars-T-Ice-L"
        && brushPieceName(iceMarsLava, {2, 0, 2, 1}) == "Blend-Tri-Lava-L-Mars-B" && brushPieceName(iceMarsLava, {0, 1, 2, 0}).empty(),
        "Ice, Mars and Lava three-way pieces, and no piece without a filled side");
    expect(brushPieceName(iceGreenLava, {0, 1, 2, 0}).empty() && brushCellValid(iceGreenLava, {0, 0, 1, 2}) && !brushCellValid(iceGreenLava, {0, 1, 2, 0}),
        "three lands with no side filled have no piece");

    // GreenWorld Base-85 and Lush Base-77 meet with the Blend-GreenLush pieces, which mark the
    // GreenWorld grass. Each keeps its own water and cliffs, so GreenWorld does not join Lush's
    // Base-255 cliff and Lush does not join GreenWorld's Base-219 cliff.
    const BrushGraph greenLush(std::vector<int>{27, 77, 85, 183, 219, 255}, {"Lush", "Lush", "Green", "Lush", "Green", "Lush"});
    expect(greenLush.style(1, 2) == TransitionStyle::WorldBlend && greenLush.style(1, 3) == TransitionStyle::Cliff && greenLush.style(2, 4) == TransitionStyle::Cliff
        && greenLush.style(2, 5) == TransitionStyle::None && greenLush.style(1, 4) == TransitionStyle::None && greenLush.style(0, 2) == TransitionStyle::None,
        "GreenWorld joins Lush land, and each keeps its own cliffs and water");
    expect(brushPieceName(greenLush, {2, 2, 1, 1}) == "Blend-GreenLush-T" && brushPieceName(greenLush, {1, 1, 1, 2}) == "Blend-GreenLush-BR" && brushPieceName(greenLush, {2, 2, 2, 1}) == "Blend-GreenLush-Low-BR",
        "the GreenWorld Lush blend marks the GreenWorld grass");
    BrushTestLattice grassOnLush(5, 5, 1, greenLush);
    grassOnLush.paint(2, 2, 1, 2);
    expect(grassOnLush.piece(2, 2) == "Base-85" && grassOnLush.piece(2, 1) == "Blend-GreenLush-B" && grassOnLush.piece(1, 2) == "Blend-GreenLush-R" && grassOnLush.piece(1, 1) == "Blend-GreenLush-BR" && !grassOnLush.steep(),
        "GreenWorld painted on Lush is ringed by GreenWorld Lush blend pieces");
    // Lush Base-77 and Mars Base-85 meet with the Blend-LushMars pieces, which mark Mars. Mars
    // keeps its cliff and Lush its water.
    const BrushGraph lushMars(std::vector<int>{0, 27, 77, 85, 255}, {"Mars", "Lush", "Lush", "Mars", "Mars"});
    expect(lushMars.style(2, 3) == TransitionStyle::WorldBlend && lushMars.style(0, 3) == TransitionStyle::Coast && lushMars.style(1, 2) == TransitionStyle::Coast
        && lushMars.style(3, 4) == TransitionStyle::Cliff && lushMars.style(2, 4) == TransitionStyle::None && lushMars.style(0, 2) == TransitionStyle::None,
        "Lush joins Mars land, and each keeps its own water, and Mars its cliff");
    expect(brushPieceName(lushMars, {2, 2, 3, 3}) == "Blend-LushMars-B" && brushPieceName(lushMars, {2, 3, 2, 2}) == "Blend-LushMars-TR" && brushPieceName(lushMars, {3, 3, 2, 3}) == "Blend-LushMars-Low-BL",
        "the Lush Mars blend marks Mars");
    BrushTestLattice marsOnLush(5, 5, 2, lushMars);
    marsOnLush.paint(2, 2, 1, 3);
    expect(marsOnLush.piece(2, 2) == "Base-85" && marsOnLush.piece(2, 1) == "Blend-LushMars-B" && marsOnLush.piece(1, 2) == "Blend-LushMars-R" && marsOnLush.piece(1, 1) == "Blend-LushMars-BR" && !marsOnLush.steep(),
        "Mars painted on Lush is ringed by Lush Mars blend pieces");
    const BrushGraph marsBesideGreenCliff(std::vector<int>{85, 85, 219}, {"Green", "Mars", "Green"});
    expect(marsBesideGreenCliff.style(0, 2) == TransitionStyle::Cliff && marsBesideGreenCliff.style(1, 2) == TransitionStyle::None,
        "Mars reaches GreenWorld's cliff through GreenWorld land");

    // Lava, GreenWorld and Lush share a cell the same way. Every piece names the Lush, or the grass
    // when Lush fills the side, so none matches a piece of the Ice sets.
    const BrushGraph lavaGreenLush(std::vector<int>{77, 85, 86}, {"Lush", "Green", "Lava"});
    expect(lavaGreenLush.style(0, 1) == TransitionStyle::WorldBlend && lavaGreenLush.style(0, 2) == TransitionStyle::WorldBlend && lavaGreenLush.style(1, 2) == TransitionStyle::WorldBlend,
        "Lava, GreenWorld and Lush each join the other two");
    expect(brushPieceName(lavaGreenLush, {1, 1, 0, 2}) == "Blend-Tri-Grass-T-Lush-L" && brushPieceName(lavaGreenLush, {2, 2, 1, 0}) == "Blend-Tri-Lava-T-Lush-R"
        && brushPieceName(lavaGreenLush, {0, 0, 1, 2}) == "Blend-Tri-Lush-T-Grass-L" && brushPieceName(lavaGreenLush, {0, 1, 0, 2}) == "Blend-Tri-Lush-L-Grass-T"
        && brushPieceName(lavaGreenLush, {0, 1, 2, 0}).empty(),
        "Lava, GreenWorld and Lush three-way pieces, and no piece without a filled side");
    // Archipelago Base-78 and Crystal Base-85 meet with the Blend-ArchiCrystal pieces, which mark the
    // sand, and with Lava they share a cell. Every three-way name has Crystal in it.
    const BrushGraph lavaCrystalArchi(std::vector<int>{0, 78, 85, 86}, {"Crystal", "Archi", "Crystal", "Lava"});
    expect(lavaCrystalArchi.style(1, 2) == TransitionStyle::WorldBlend && lavaCrystalArchi.style(0, 2) == TransitionStyle::Coast && lavaCrystalArchi.style(0, 1) == TransitionStyle::None
        && brushPieceName(lavaCrystalArchi, {1, 1, 2, 2}) == "Blend-ArchiCrystal-T" && brushPieceName(lavaCrystalArchi, {2, 2, 2, 1}) == "Blend-ArchiCrystal-BR",
        "Archipelago joins Crystal land with its own blend, which marks the sand, and Crystal keeps its water");
    expect(brushPieceName(lavaCrystalArchi, {3, 3, 2, 1}) == "Blend-Tri-Lava-T-Crystal-L" && brushPieceName(lavaCrystalArchi, {1, 1, 3, 2}) == "Blend-Tri-Archi-T-Crystal-R"
        && brushPieceName(lavaCrystalArchi, {2, 2, 1, 3}) == "Blend-Tri-Crystal-T-Archi-L" && brushPieceName(lavaCrystalArchi, {2, 3, 1, 2}).empty(),
        "Lava, Crystal and Archipelago three-way pieces, and no piece without a filled side");
    // Acid Base-85 and Crystal Base-85 meet with the Blend-AcidCrystal pieces, which mark Acid, and
    // with Lava they share a cell. Acid filling a side names Crystal; Crystal or Lava filling a
    // side names Acid, so none matches the Archipelago Crystal set or the GreenWorld Acid set.
    const BrushGraph lavaAcidCrystal(std::vector<int>{0, 85, 85, 86}, {"Acid", "Acid", "Crystal", "Lava"});
    expect(lavaAcidCrystal.style(1, 2) == TransitionStyle::WorldBlend && lavaAcidCrystal.style(0, 1) == TransitionStyle::Coast && lavaAcidCrystal.style(0, 2) == TransitionStyle::None
        && lavaAcidCrystal.style(1, 3) == TransitionStyle::WorldBlend && lavaAcidCrystal.style(2, 3) == TransitionStyle::WorldBlend
        && brushPieceName(lavaAcidCrystal, {1, 1, 2, 2}) == "Blend-AcidCrystal-T" && brushPieceName(lavaAcidCrystal, {2, 2, 2, 1}) == "Blend-AcidCrystal-BR",
        "Acid joins Crystal land with its own blend, which marks Acid, and Acid water stays on Acid land");
    expect(brushPieceName(lavaAcidCrystal, {1, 1, 2, 3}) == "Blend-Tri-Acid-T-Crystal-L" && brushPieceName(lavaAcidCrystal, {2, 2, 1, 3}) == "Blend-Tri-Crystal-T-Acid-L"
        && brushPieceName(lavaAcidCrystal, {3, 3, 1, 2}) == "Blend-Tri-Lava-T-Acid-L" && brushPieceName(lavaAcidCrystal, {1, 2, 3, 1}).empty(),
        "Acid, Crystal and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Acid-L-01", "Blend-Tri-Lava-T-Crystal-L") < 0 && transitionVariation("Blend-Tri-Acid-T-Crystal-L-01", "Blend-Tri-Acid-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Acid-L-01", "Blend-Tri-Crystal-T-Archi-L") < 0,
        "the Acid Crystal set's three-way pieces are not taken for the other Crystal or Acid sets");

    // Acid Base-85 and Desert Base-80 meet with the Blend-AcidDesert pieces, which mark Acid.
    // Desert keeps its own water, and Acid keeps its own. GreenWorld at Base-85 does not take this pair.
    const BrushGraph bareAcidDesert(std::vector<int>{80, 85});
    expect(bareAcidDesert.style(0, 1) == TransitionStyle::None, "Base-80 beside Base-85 joins only when the worlds are Desert and Acid, Crystal, GreenWorld, Ice, Mars, or Metal");
    const BrushGraph acidDesert(std::vector<int>{80, 85}, {"Desert", "Acid"});
    expect(acidDesert.style(0, 1) == TransitionStyle::WorldBlend && acidDesert.compatible(0, 1)
        && brushPieceName(acidDesert, {1, 1, 0, 0}) == "Blend-AcidDesert-T" && brushPieceName(acidDesert, {0, 0, 0, 1}) == "Blend-AcidDesert-BR",
        "Acid joins Desert land with its own blend, which marks Acid");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 80}, {"Acid", "Desert"}), {0, 0, 1, 1}) == "Blend-AcidDesert-T",
        "Acid still marks the blend when it is the first paint");
    {
        // SnowyEvergreen blends into the ground of every other land, and the piece marks the snow.
        struct Ground {
            const char* world;
            int height;
        };
        bool joins = true;
        std::string wrong;
        for (const Ground ground : {Ground{"Green", 85}, Ground{"Mars", 85}, Ground{"Acid", 85}, Ground{"Crystal", 85}, Ground{"Ice", 85},
                 Ground{"Metal", 85}, Ground{"Quag", 85}, Ground{"Lava", 86}, Ground{"Archi", 78}, Ground{"Lush", 77}, Ground{"Desert", 80},
                 Ground{"Ever", 85}, Ground{"Ever2", 85}}) {
            const bool snowFirst = ground.height >= 85;
            const BrushGraph pair = snowFirst ? BrushGraph(std::vector<int>{85, ground.height}, {"Snow", ground.world})
                                              : BrushGraph(std::vector<int>{ground.height, 85}, {ground.world, "Snow"});
            const int snow = snowFirst ? 0 : 1;
            const std::string name = brushPieceName(pair, {snow, snow, 1 - snow, 1 - snow});
            if (pair.style(0, 1) != TransitionStyle::WorldBlend || name != "Blend-Snow" + std::string(ground.world) + "-T") {
                joins = false;
                wrong += " " + std::string(ground.world) + ":" + name;
            }
        }
        expect(joins, "SnowyEvergreen blends into every other land's ground with a Blend-Snow piece marking the snow:" + wrong);
        expect(blendWorldName("SnowyEvergreen") == "Snow" && blendWorldName("Evergreen") == "Ever", "SnowyEvergreen is its own land, not Evergreen");
        const BrushGraph tri(std::vector<int>{85, 85, 85}, {"Snow", "Green", "Mars"});
        expect(brushPieceName(tri, {0, 0, 1, 2}) == "Blend-Tri-Snow-T-Green-L-Mars", "a SnowyEvergreen three-way piece is named with the snow as its pivot");
        // Its water has its own coast into the snow, and its Base-75 frozen water meets the snow alone.
        const BrushGraph shore(std::vector<int>{0, 75, 85}, {"Snow", "Snow", "Snow"});
        expect(shore.style(0, 2) == TransitionStyle::Coast && shore.style(1, 2) == TransitionStyle::ShallowCoast
                && shore.style(0, 1) == TransitionStyle::None && brushPieceName(shore, {0, 0, 2, 2}) == "Coast-Water-T"
                && brushPieceName(shore, {1, 1, 2, 2}) == "ShallowCoast-Water-T",
            "SnowyEvergreen water and frozen water each meet the snow with their own coast");
        const BrushGraph foreignFrozen(std::vector<int>{75, 85}, {"Snow", "Ever"});
        expect(foreignFrozen.style(0, 1) == TransitionStyle::None, "SnowyEvergreen's frozen water does not meet another land's ground");
    }
    {
        // Evergreen water fades into every other water, Quagmire's included, and the piece marks it.
        bool joins = true;
        for (const char* other : {"Green", "Ice", "Metal", "Desert", "Archi", "Mars", "Crystal", "Acid", "Quag"}) {
            const BrushGraph waters(std::vector<int>{0, 0}, {"Ever", other});
            const std::string family = std::string_view(other) == "Ice" || std::string_view(other) == "Metal" ? "Green"
                : std::string_view(other) == "Archi" ? "Desert" : other;
            joins = joins && waters.style(0, 1) == TransitionStyle::WorldBlend && waters.compatible(0, 1)
                && brushPieceName(waters, {0, 0, 1, 1}) == "Blend-WaterEver" + family + "-T"
                && brushPieceName(BrushGraph(std::vector<int>{0, 0}, {other, "Ever"}), {1, 1, 0, 0}) == "Blend-WaterEver" + family + "-T";
        }
        const BrushGraph lush(std::vector<int>{0, 27}, {"Ever", "Lush"});
        expect(joins && lush.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(lush, {0, 0, 1, 1}) == "Blend-WaterEverLush-T",
            "Evergreen water fades into every other water with a Blend-WaterEver piece marking it");
    }
    {
        // Evergreen water beside both grasses: Base-85-1's coast shape with Base-85-2's corners named after it.
        const BrushGraph mix(std::vector<int>{0, 85, 85}, {"Ever", "Ever", "Ever2"});
        expect(mix.style(0, 1) == TransitionStyle::Coast && mix.style(0, 2) == TransitionStyle::Coast
            && brushPieceName(mix, {1, 0, 2, 0}) == "Coast-Water-R-Ever2-BL"
            && brushPieceName(mix, {2, 1, 1, 0}) == "Coast-Water-BR-Ever2-TL"
            && brushPieceName(mix, {1, 2, 2, 0}) == "Coast-Water-BR-Ever2-BL_and_TR"
            && brushPieceName(mix, {1, 2, 0, 2}).size() > 0 && brushPieceName(mix, {1, 0, 0, 2}).empty(),
            "Evergreen water with both grasses has a coast piece for every side and three-land layout");
    }
    {
        // Lava's cracked Base-76 rises to Base-86 with plain cliff names, and its Base-190 cliffs keep theirs.
        const BrushGraph lava(std::vector<int>{41, 76, 86, 190}, {"Lava", "Lava", "Lava", "Lava"});
        const BrushGraph other(std::vector<int>{76, 86}, {"Lava", "Green"});
        expect(lava.style(1, 2) == TransitionStyle::Cliff && lava.style(2, 3) == TransitionStyle::Cliff
            && lava.style(0, 1) == TransitionStyle::None && other.style(0, 1) == TransitionStyle::None
            && brushPieceName(lava, {2, 1, 1, 1}) == "Cliff-High-TL" && brushPieceName(lava, {3, 2, 2, 2}) == "Cliff-High-TL",
            "Lava Base-76 rises to Base-86 through its own shore, and Lava's names stay plain");
    }
    {
        // SnowyEvergreen's snow rises to Base-189 through its ravines, with plain cliff names, and no other land's
        // Base-85 climbs to it.
        const BrushGraph snow(std::vector<int>{0, 75, 85, 85, 189}, {"Snow", "Snow", "Snow", "Green", "Snow"});
        expect(snow.style(2, 4) == TransitionStyle::Cliff && snow.style(3, 4) == TransitionStyle::None
            && brushPieceName(snow, {4, 2, 2, 2}) == "Cliff-High-TL" && brushPieceName(snow, {4, 4, 2, 2}) == "Cliff-High-T",
            "SnowyEvergreen Base-85 rises to Base-189 through its ravines, with plain names");
        // Its water rises straight to Base-189 in a sea cliff, and another land's water does not.
        const BrushGraph sea(std::vector<int>{0, 85, 189}, {"Snow", "Snow", "Snow"});
        const BrushGraph foreign(std::vector<int>{0, 189}, {"Green", "Snow"});
        expect(snow.style(0, 4) == TransitionStyle::Cliff && foreign.style(0, 1) == TransitionStyle::None
            && brushPieceName(sea, {2, 0, 0, 0}) == "Cliff-High-TL" && brushPieceName(sea, {2, 2, 0, 0}) == "Cliff-High-T"
            && brushPieceName(sea, {0, 1, 1, 2}) == "CC-219-BR-85-BL_and_TR-0-TL"
            && brushPieceName(sea, {0, 0, 1, 2}) == "CC-219-BR-85-BL-0-T"
            && brushPieceName(sea, {0, 2, 1, 2}) == "CC-219-R-85-BL-0-TL"
            && brushPieceName(sea, {1, 1, 0, 2}).empty(),
            "SnowyEvergreen water rises to Base-189 in sea cliffs, with three-way pieces where they meet the snow");
        // Metal's second water, Metal2 Base-0, fades into every other water, and meets Metal's land only through its
        // coast into Base-85.
        const BrushGraph metal2(std::vector<int>{0, 0, 0, 0, 27, 68, 85}, {"Metal2", "Metal", "Ever", "Quag", "Lush", "Metal", "Metal"});
        expect(blendWorldName("Metal2") == "Metal2" && blendWorldName("Metal") == "Metal"
            && metal2.style(0, 1) == TransitionStyle::WorldBlend && metal2.style(0, 2) == TransitionStyle::WorldBlend
            && metal2.style(0, 3) == TransitionStyle::WorldBlend && metal2.style(0, 4) == TransitionStyle::WorldBlend
            && metal2.style(0, 5) == TransitionStyle::None && metal2.style(0, 6) == TransitionStyle::Coast
            && metal2.style(1, 6) == TransitionStyle::Coast && metal2.style(1, 5) == TransitionStyle::ShallowDeep,
            "Metal2 water fades into the other waters and has a coast into Metal Base-85 but no shallows");
        expect(brushPieceName(metal2, {0, 0, 6, 6}) == "Coast-Water-T" && brushPieceName(metal2, {6, 6, 6, 0}) == "Coast-Water-BR" && brushPieceName(metal2, {0, 0, 0, 6}) == "Coast-Land-BR"
            && brushPieceName(metal2, {0, 1, 6, 6}).empty(),
            "Metal2's coasts take the plain coast names, and no piece holds both of Metal's waters beside its land");
        // Painting with either of Metal's waters keeps the other water's pieces: the Metal brush armed on Base-0-2 still
        // joins the blue water to Base-85, and another land's brush joins neither.
        // Its dark Base-68 shallows join its dark water and Metal's Base-85, and nothing of Metal's blue water.
        const BrushGraph metal2Shallows(std::vector<int>{0, 0, 68, 68, 85, 219}, {"Metal2", "Metal", "Metal2", "Metal", "Metal", "Metal"}, false, "Metal");
        expect(metal2Shallows.style(0, 2) == TransitionStyle::ShallowDeep && metal2Shallows.style(2, 4) == TransitionStyle::ShallowCoast
            && metal2Shallows.style(1, 3) == TransitionStyle::ShallowDeep && metal2Shallows.style(3, 4) == TransitionStyle::ShallowCoast
            && metal2Shallows.style(1, 2) == TransitionStyle::None && metal2Shallows.style(0, 3) == TransitionStyle::None
            && metal2Shallows.style(2, 3) == TransitionStyle::None && metal2Shallows.style(2, 5) == TransitionStyle::None
            && brushPieceName(metal2Shallows, {0, 0, 2, 2}) == "ShallowDeep-Shallow-B" && brushPieceName(metal2Shallows, {2, 2, 4, 4}) == "ShallowCoast-Water-T",
            "Metal2's dark shallows join its dark water and Metal Base-85, and never Metal's blue water or shallows");
        const BrushGraph metalSea(std::vector<int>{0, 0, 85, 139, 219, 255}, {"Metal2", "Metal", "Metal", "Metal", "Metal", "Metal"}, false, "Metal");
        expect(metalSea.style(0, 3) == TransitionStyle::Cliff && metalSea.style(1, 3) == TransitionStyle::None
            && metalSea.style(2, 3) == TransitionStyle::Cliff && metalSea.style(3, 5) == TransitionStyle::Cliff
            && brushPieceName(metalSea, {3, 3, 0, 0}) == "Cliff-High-T" && brushPieceName(metalSea, {2, 2, 3, 3}) == "Cliff-139-High-B",
            "Metal2's dark water rises straight to Metal Base-139, and Metal's blue water does not");
        const BrushGraph waterWorld(std::vector<int>{0, 0, 0, 0, 27, 85}, {"WWorld", "Metal", "Metal2", "Ever", "Lush", "Green"}, false, "WWorld");
        expect(waterWorld.style(0, 1) == TransitionStyle::WorldBlend && waterWorld.style(0, 2) == TransitionStyle::WorldBlend
            && waterWorld.style(0, 3) == TransitionStyle::WorldBlend && waterWorld.style(0, 4) == TransitionStyle::WorldBlend
            && waterWorld.style(0, 5) == TransitionStyle::None
            && brushPieceName(waterWorld, {0, 0, 1, 1}) == "Blend-WaterWWorldGreen-T" && brushPieceName(waterWorld, {2, 0, 2, 0}) == "Blend-WaterWWorldMetal2-R"
            && brushPieceName(waterWorld, {3, 3, 3, 0}) == "Blend-WaterWWorldEver-BR" && brushPieceName(waterWorld, {0, 4, 4, 4}) == "Blend-WaterWWorldLush-TL",
            "WaterWorld's water fades 2-way into every other water, Metal2's and Lush's among them");
        {
            // Random SnowyEvergreen painting, the way the Snow brush sees its paints, once froze the editor: two corners
            // across a cell were handed back and forth for ever, water rising to the shallows beside a Base-189 that a
            // painted Base-255 held up, or a land stepping off painted water and a blend cell putting it back.
            struct Paint {
                int height;
                const char* world;
            };
            std::vector<Paint> paints = {{0, "Snow"}, {65, "Snow"}, {75, "Snow"}, {85, "Snow"}, {189, "Snow"}, {255, "Snow"},
                {85, "Green"}, {85, "Mars"}, {85, "Acid"}, {85, "Crystal"}, {85, "Ice"}, {85, "Metal"}, {85, "Quag"}, {86, "Lava"},
                {78, "Archi"}, {77, "Lush"}, {80, "Desert"}, {85, "Ever"}, {85, "Ever2"}, {0, "WWorld"}};
            std::stable_sort(paints.begin(), paints.end(), [](const Paint& a, const Paint& b) { return a.height < b.height; });
            std::vector<int> heights;
            std::vector<std::string> worlds;
            for (const Paint& paint : paints) {
                heights.push_back(paint.height);
                worlds.push_back(paint.world);
            }
            const BrushGraph snowBrush(heights, worlds, false, "Snow");
            const auto levelOf = [&](int height, std::string_view world) {
                for (int i = 0; i < static_cast<int>(paints.size()); ++i) {
                    if (paints[static_cast<std::size_t>(i)].height == height && world == paints[static_cast<std::size_t>(i)].world) {
                        return i;
                    }
                }
                return -1;
            };
            bool settled = true;
            for (const auto& [seed, snowOnly] : {std::pair<unsigned, bool>{0, true}, {7, false}}) {
                constexpr int kCells = 24;
                std::vector<std::vector<int>> lattice(kCells + 1, std::vector<int>(kCells + 1, levelOf(85, "Snow")));
                std::vector<int> choices;
                for (int i = 0; i < static_cast<int>(paints.size()); ++i) {
                    if (!snowOnly || std::string_view(paints[static_cast<std::size_t>(i)].world) == "Snow") {
                        choices.push_back(i);
                    }
                }
                for (int k = 0; k < 4; ++k) {
                    choices.push_back(levelOf(0, "Snow"));
                    choices.push_back(levelOf(189, "Snow"));
                    choices.push_back(levelOf(85, "Snow"));
                }
                std::mt19937 rng(seed);
                for (int stroke = 0; stroke < 60 && settled; ++stroke) {
                    const int level = stroke >= 40 ? levelOf(255, "Snow") : choices[rng() % choices.size()];
                    const int cells = 1 + static_cast<int>(rng() % 4);
                    const int cx = static_cast<int>(rng() % static_cast<unsigned>(kCells - cells + 1));
                    const int cy = static_cast<int>(rng() % static_cast<unsigned>(kCells - cells + 1));
                    const BrushPlan plan = planBrush(kCells, kCells, cx, cy, cells, level, snowBrush,
                        [&](int x, int y) { return lattice[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)]; });
                    settled = !plan.unsettled;
                    for (const BrushNode& node : plan.nodes) {
                        lattice[static_cast<std::size_t>(node.y)][static_cast<std::size_t>(node.x)] = node.level;
                    }
                }
            }
            expect(settled, "SnowyEvergreen strokes, Base-255 on Base-189 among them, settle instead of handing corners back and forth");
        }
        const BrushGraph snowWaterWorld(std::vector<int>{0, 0, 85}, {"Snow", "WWorld", "Snow"}, false, "Snow");
        expect(snowWaterWorld.style(0, 1) == TransitionStyle::WorldBlend && snowWaterWorld.style(0, 2) != TransitionStyle::None
            && snowWaterWorld.style(1, 2) == TransitionStyle::None
            && brushPieceName(snowWaterWorld, {0, 0, 1, 1}) == "Blend-WaterWWorldEver-B" && brushPieceName(snowWaterWorld, {1, 0, 0, 0}) == "Blend-WaterWWorldEver-TL",
            "SnowyEvergreen's water, Evergreen's water, fades into WaterWorld's through the Evergreen pieces");
        const BrushGraph reef(std::vector<int>{0, 0, 70}, {"WWorld", "Green", "WWorld"}, false, "WWorld");
        expect(reef.style(0, 2) == TransitionStyle::ShallowDeep && reef.style(1, 2) == TransitionStyle::None
            && brushPieceName(reef, {2, 2, 0, 0}) == "ShallowDeep-Shallow-T",
            "WaterWorld's Base-70 reef joins its own Base-0 and no other water");
        const BrushGraph floor(std::vector<int>{0, 1, 70}, {"WWorld", "WWorld", "WWorld"}, false, "WWorld");
        expect(floor.style(0, 1) == TransitionStyle::ShallowDeep && floor.style(1, 2) == TransitionStyle::None
            && brushPieceName(floor, {1, 0, 1, 0}) == "ShallowDeep-Shallow-L",
            "WaterWorld's Base-1 floor joins its Base-0 water, and reaches its reef only through the water");
        const BrushGraph lavaMetal(std::vector<int>{41, 85, 86, 85}, {"Lava", "Metal", "Lava", "Green"}, false, "Lava");
        expect(lavaMetal.style(0, 1) == TransitionStyle::Coast && lavaMetal.style(0, 3) == TransitionStyle::None
            && brushPieceName(lavaMetal, {1, 1, 0, 0}, "Water") == "Coast-Water-B",
            "Lava Base-41 meets Metal Base-85 through a coast, and no other Base-85 land");
        const BrushGraph metal2Armed(std::vector<int>{0, 0, 85}, {"Metal2", "Metal", "Metal"}, false, "Metal2");
        const BrushGraph greenArmed(std::vector<int>{0, 0, 85}, {"Metal2", "Metal", "Metal"}, false, "Green");
        expect(metal2Armed.style(0, 2) == TransitionStyle::Coast && metal2Armed.style(1, 2) == TransitionStyle::Coast
            && greenArmed.style(0, 2) == TransitionStyle::None && greenArmed.style(1, 2) == TransitionStyle::None,
            "Metal's two waters keep both coasts in the Metal brush and none in another land's brush");
        expect(brushPieceName(metal2, {0, 0, 1, 1}) == "Blend-WaterMetal2Green-T" && brushPieceName(metal2, {2, 0, 2, 0}) == "Blend-WaterMetal2Ever-R"
            && brushPieceName(metal2, {4, 4, 4, 0}) == "Blend-WaterMetal2Lush-BR",
            "Metal2's water blends are Blend-WaterMetal2<water>, marking the Metal2 water");
        expect(brushPieceName(metal2, {0, 0, 1, 3}) == "Blend-Tri-Metal2-T-Green-L-Quag"
            && brushPieceName(metal2, {1, 0, 1, 2}) == "Blend-Tri-Green-L-Metal2-T-Ever"
            && brushPieceName(metal2, {4, 4, 0, 2}).rfind("Blend-Tri-", 0) == 0,
            "three waters with Metal2 among them take a Blend-Tri piece named with Metal2 as the pivot");
        const BrushGraph ice(std::vector<int>{0, 0, 0}, {"Metal2", "Ice", "Desert"});
        const BrushGraph archi(std::vector<int>{0, 0, 0}, {"Metal2", "Green", "Archi"});
        expect(brushPieceName(ice, {0, 0, 1, 2}) == "Blend-Tri-Metal2-T-Green-L-Desert" && brushPieceName(archi, {0, 0, 1, 2}) == "Blend-Tri-Metal2-T-Green-L-Desert",
            "the blue and the Archipelago water take their families' Metal2 pieces");

        // Its frozen water rises to Base-189 the same way.
        const BrushGraph frozen(std::vector<int>{75, 85, 189}, {"Snow", "Snow", "Snow"});
        const BrushGraph foreignFrozen(std::vector<int>{75, 189}, {"Green", "Snow"});
        expect(frozen.style(0, 2) == TransitionStyle::Cliff && foreignFrozen.style(0, 1) == TransitionStyle::None
            && snow.style(1, 4) == TransitionStyle::Cliff
            && brushPieceName(frozen, {2, 0, 0, 0}) == "Cliff-High-TL"
            && brushPieceName(frozen, {0, 1, 1, 2}) == "CC-219-BR-85-BL_and_TR-0-TL"
            && brushPieceName(frozen, {0, 2, 1, 2}) == "CC-219-R-85-BL-0-TL",
            "SnowyEvergreen frozen water rises to Base-189 in cliffs, with three-way pieces where they meet the snow");
        BrushTestLattice ravine(5, 5, 2, snow);
        ravine.paint(2, 2, 1, 4);
        expect(ravine.piece(2, 2) == "Base-189" && ravine.piece(2, 1) == "Cliff-High-B" && ravine.piece(1, 2) == "Cliff-High-R"
            && ravine.piece(1, 1) == "Cliff-High-BR" && ravine.piece(3, 3) == "Cliff-High-TL",
            "Base-189 painted on SnowyEvergreen's snow is ringed by ravine cliffs");
        const BrushGraph peak(std::vector<int>{85, 189, 255}, {"Snow", "Snow", "Snow"});
        expect(peak.style(0, 1) == TransitionStyle::Cliff && peak.style(1, 2) == TransitionStyle::Cliff
            && peak.style(0, 2) == TransitionStyle::None && brushPieceName(peak, {2, 1, 1, 1}) == "Cliff-High-TL",
            "SnowyEvergreen Base-189 rises to Base-255, and Base-85 only reaches Base-255 through Base-189");
        const BrushGraph shallows(std::vector<int>{0, 65, 75, 85}, {"Snow", "Snow", "Snow", "Snow"});
        expect(shallows.style(0, 1) == TransitionStyle::ShallowDeep && shallows.style(1, 3) == TransitionStyle::ShallowCoast
            && shallows.style(2, 3) == TransitionStyle::ShallowCoast && shallows.style(1, 2) == TransitionStyle::None
            && brushPieceName(shallows, {3, 3, 0, 1}) == "DSL-Land-T-Shallow-BR-Water-BL"
            && brushPieceName(shallows, {3, 1, 0, 0}).empty(),
            "SnowyEvergreen's snow meets its Base-65 shallows, which meet its deep water, with Evergreen's DSL layouts");
    }
    expect(transitionVariation("Blend-AcidDesert-T-02", "Blend-AcidDesert-T") == 2 && transitionVariation("Blend-AcidDesert-T-01", "Blend-Desert-T") < 0
        && transitionVariation("Blend-AcidDesert-T-01", "Blend-Acid-T") < 0 && transitionVariation("Blend-AcidDesert-L-01", "Blend-ArchiAcid-L") < 0,
        "an Acid Desert piece is not the lava, acid, or archipelago sand blend");
    expect(BrushGraph(std::vector<int>{80, 85}, {"Desert", "Mars"}).style(0, 1) == TransitionStyle::WorldBlend
        && brushPieceName(BrushGraph(std::vector<int>{80, 85}, {"Desert", "Mars"}), {0, 0, 1, 1}) == "Blend-DesertMars-T",
        "Desert Base-80 joins Mars with its own blend");
    BrushTestLattice acidOnDesert(5, 5, 0, acidDesert);
    acidOnDesert.paint(2, 2, 1, 1);
    expect(acidOnDesert.piece(2, 2) == "Base-85" && acidOnDesert.piece(2, 1) == "Blend-AcidDesert-B" && acidOnDesert.piece(1, 2) == "Blend-AcidDesert-R"
        && acidOnDesert.piece(1, 1) == "Blend-AcidDesert-BR" && !acidOnDesert.steep(), "Acid painted on Desert is ringed by acid-desert blend pieces");
    BrushTestLattice desertOnAcid(5, 5, 1, acidDesert);
    desertOnAcid.paint(2, 2, 1, 0);
    expect(desertOnAcid.piece(2, 2) == "Base-80" && desertOnAcid.piece(2, 1) == "Blend-AcidDesert-T" && desertOnAcid.piece(1, 2) == "Blend-AcidDesert-L"
        && desertOnAcid.piece(1, 1) == "Blend-AcidDesert-Low-BR" && !desertOnAcid.steep(), "Desert painted on Acid is ringed by acid-desert blend pieces");
    const BrushGraph acidDesertWater(std::vector<int>{0, 80, 85}, {"Acid", "Desert", "Acid"});
    expect(acidDesertWater.style(0, 2) == TransitionStyle::Coast && acidDesertWater.style(0, 1) == TransitionStyle::None
        && acidDesertWater.style(1, 2) == TransitionStyle::WorldBlend,
        "Acid water stays on Acid land, and Acid joins Desert");
    const BrushGraph desertAcidWater(std::vector<int>{0, 80, 85}, {"Desert", "Desert", "Acid"});
    expect(desertAcidWater.style(0, 1) == TransitionStyle::Coast && desertAcidWater.style(0, 2) == TransitionStyle::None
        && desertAcidWater.style(1, 2) == TransitionStyle::WorldBlend,
        "Desert water stays on Desert land, and Desert joins Acid");
    // Crystal Base-85 and Desert Base-80 meet with the Blend-CrystalDesert pieces, which mark Crystal.
    // Desert keeps its own water, and Crystal keeps its own.
    const BrushGraph crystalDesert(std::vector<int>{80, 85}, {"Desert", "Crystal"});
    expect(crystalDesert.style(0, 1) == TransitionStyle::WorldBlend && crystalDesert.compatible(0, 1)
        && brushPieceName(crystalDesert, {1, 1, 0, 0}) == "Blend-CrystalDesert-T" && brushPieceName(crystalDesert, {0, 0, 0, 1}) == "Blend-CrystalDesert-BR",
        "Crystal joins Desert land with its own blend, which marks Crystal");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 80}, {"Crystal", "Desert"}), {0, 0, 1, 1}) == "Blend-CrystalDesert-T",
        "Crystal still marks the blend when it is the first paint");
    expect(transitionVariation("Blend-CrystalDesert-T-01", "Blend-CrystalDesert-T") == 1 && transitionVariation("Blend-CrystalDesert-T-01", "Blend-CrystalLava-T") < 0
        && transitionVariation("Blend-CrystalDesert-T-01", "Blend-Desert-T") < 0 && transitionVariation("Blend-CrystalDesert-T-01", "Blend-AcidDesert-T") < 0
        && transitionVariation("Blend-CrystalDesert-L-01", "Blend-ArchiCrystal-L") < 0,
        "a Crystal Desert piece is not the lava, desert, acid-desert, or archipelago sand blend");
    BrushTestLattice crystalOnDesert(5, 5, 0, crystalDesert);
    crystalOnDesert.paint(2, 2, 1, 1);
    expect(crystalOnDesert.piece(2, 2) == "Base-85" && crystalOnDesert.piece(2, 1) == "Blend-CrystalDesert-B" && crystalOnDesert.piece(1, 2) == "Blend-CrystalDesert-R"
        && crystalOnDesert.piece(1, 1) == "Blend-CrystalDesert-BR" && !crystalOnDesert.steep(), "Crystal painted on Desert is ringed by crystal-desert blend pieces");
    BrushTestLattice desertOnCrystal(5, 5, 1, crystalDesert);
    desertOnCrystal.paint(2, 2, 1, 0);
    expect(desertOnCrystal.piece(2, 2) == "Base-80" && desertOnCrystal.piece(2, 1) == "Blend-CrystalDesert-T" && desertOnCrystal.piece(1, 2) == "Blend-CrystalDesert-L"
        && desertOnCrystal.piece(1, 1) == "Blend-CrystalDesert-Low-BR" && !desertOnCrystal.steep(), "Desert painted on Crystal is ringed by crystal-desert blend pieces");
    const BrushGraph crystalDesertWater(std::vector<int>{0, 80, 85}, {"Crystal", "Desert", "Crystal"});
    expect(crystalDesertWater.style(0, 2) == TransitionStyle::Coast && crystalDesertWater.style(0, 1) == TransitionStyle::None
        && crystalDesertWater.style(1, 2) == TransitionStyle::WorldBlend,
        "Crystal water stays on Crystal land, and Crystal joins Desert");
    const BrushGraph desertCrystalWater(std::vector<int>{0, 80, 85}, {"Desert", "Desert", "Crystal"});
    expect(desertCrystalWater.style(0, 1) == TransitionStyle::Coast && desertCrystalWater.style(0, 2) == TransitionStyle::None
        && desertCrystalWater.style(1, 2) == TransitionStyle::WorldBlend,
        "Desert water stays on Desert land, and Desert joins Crystal");
    // Archipelago Base-78 and Desert Base-80 meet with the Blend-ArchiDesert pieces, which mark the sand.
    // Desert keeps its own water, and Archipelago keeps its own.
    const BrushGraph bareArchiDesert(std::vector<int>{78, 80});
    expect(bareArchiDesert.style(0, 1) == TransitionStyle::None, "Base-78 beside Base-80 joins only when the worlds are Archipelago and Desert");
    const BrushGraph archiDesert(std::vector<int>{78, 80}, {"Archi", "Desert"});
    expect(archiDesert.style(0, 1) == TransitionStyle::WorldBlend && archiDesert.compatible(0, 1)
        && brushPieceName(archiDesert, {0, 0, 1, 1}) == "Blend-ArchiDesert-T" && brushPieceName(archiDesert, {1, 1, 1, 0}) == "Blend-ArchiDesert-BR",
        "Archipelago joins Desert land with its own blend, which marks the sand");
    expect(brushPieceName(BrushGraph(std::vector<int>{80, 78}, {"Desert", "Archi"}), {1, 1, 0, 0}) == "Blend-ArchiDesert-T",
        "Archipelago still marks the blend when it is the second paint");
    expect(transitionVariation("Blend-ArchiDesert-T-01", "Blend-ArchiDesert-T") == 1 && transitionVariation("Blend-ArchiDesert-T-01", "Blend-Archi-T") < 0
        && transitionVariation("Blend-ArchiDesert-T-01", "Blend-ArchiLava-T") < 0 && transitionVariation("Blend-ArchiDesert-T-01", "Blend-Desert-T") < 0
        && transitionVariation("Blend-ArchiDesert-L-01", "Blend-ArchiAcid-L") < 0,
        "an Archipelago Desert piece is not the grass, lava, desert, or acid sand blend");
    expect(BrushGraph(std::vector<int>{78, 80}, {"Archi", "Lava"}).style(0, 1) == TransitionStyle::None
        && BrushGraph(std::vector<int>{78, 80}, {"Green", "Desert"}).style(0, 1) == TransitionStyle::None,
        "Base-78 beside Base-80 does not join other world pairs");
    BrushTestLattice desertOnArchiBlend(5, 5, 0, archiDesert);
    desertOnArchiBlend.paint(2, 2, 1, 1);
    expect(desertOnArchiBlend.piece(2, 2) == "Base-80" && desertOnArchiBlend.piece(2, 1) == "Blend-ArchiDesert-T" && desertOnArchiBlend.piece(1, 2) == "Blend-ArchiDesert-L"
        && desertOnArchiBlend.piece(1, 1) == "Blend-ArchiDesert-Low-BR" && !desertOnArchiBlend.steep(), "Desert painted on Archipelago is ringed by archipelago-desert blend pieces");
    BrushTestLattice archiOnDesertBlend(5, 5, 1, archiDesert);
    archiOnDesertBlend.paint(2, 2, 1, 0);
    expect(archiOnDesertBlend.piece(2, 2) == "Base-78" && archiOnDesertBlend.piece(2, 1) == "Blend-ArchiDesert-B" && archiOnDesertBlend.piece(1, 2) == "Blend-ArchiDesert-R"
        && archiOnDesertBlend.piece(1, 1) == "Blend-ArchiDesert-BR" && !archiOnDesertBlend.steep(), "Archipelago painted on Desert is ringed by archipelago-desert blend pieces");
    const BrushGraph archiDesertWater(std::vector<int>{0, 78, 80}, {"Archi", "Archi", "Desert"});
    expect(archiDesertWater.style(0, 1) == TransitionStyle::Coast && archiDesertWater.style(0, 2) == TransitionStyle::None
        && archiDesertWater.style(1, 2) == TransitionStyle::WorldBlend,
        "Archipelago water stays on Archipelago land, and Archipelago joins Desert");
    const BrushGraph desertArchiWater(std::vector<int>{0, 78, 80}, {"Desert", "Archi", "Desert"});
    expect(desertArchiWater.style(0, 2) == TransitionStyle::Coast && desertArchiWater.style(1, 2) == TransitionStyle::WorldBlend,
        "Desert water stays on Desert land, and Desert joins Archipelago");
    expect(brushPieceName(lavaLands, {1, 1, 2, 2}) == "Blend-ArchiDesert-T",
        "Archipelago along the top, Desert along the bottom");
    // GreenWorld Base-85 and Desert Base-80 meet with the Blend-DesertGreen pieces, which mark Desert,
    // the same way Blend-Archi marks the sand against grass. Both names are in the file.
    const BrushGraph greenDesert(std::vector<int>{80, 85}, {"Desert", "Green"});
    expect(greenDesert.style(0, 1) == TransitionStyle::WorldBlend && greenDesert.compatible(0, 1)
        && brushPieceName(greenDesert, {0, 0, 1, 1}) == "Blend-DesertGreen-T" && brushPieceName(greenDesert, {1, 1, 1, 0}) == "Blend-DesertGreen-BR",
        "Desert joins GreenWorld land with its own blend, which marks Desert");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 80}, {"Green", "Desert"}), {1, 1, 0, 0}) == "Blend-DesertGreen-T",
        "Desert still marks the blend when it is the second paint");
    expect(transitionVariation("Blend-DesertGreen-T-02", "Blend-DesertGreen-T") == 2 && transitionVariation("Blend-DesertGreen-T-01", "Blend-Desert-T") < 0
        && transitionVariation("Blend-DesertGreen-T-01", "Blend-Green-T") < 0 && transitionVariation("Blend-DesertGreen-T-01", "Blend-Archi-T") < 0
        && transitionVariation("Blend-DesertGreen-L-01", "Blend-ArchiDesert-L") < 0 && transitionVariation("Blend-DesertGreen-T-01", "Blend-GreenLush-T") < 0,
        "a Desert Green piece is not the lava, grass, archipelago, or lush blend");
    BrushTestLattice desertOnGreen(5, 5, 1, greenDesert);
    desertOnGreen.paint(2, 2, 1, 0);
    expect(desertOnGreen.piece(2, 2) == "Base-80" && desertOnGreen.piece(2, 1) == "Blend-DesertGreen-B" && desertOnGreen.piece(1, 2) == "Blend-DesertGreen-R"
        && desertOnGreen.piece(1, 1) == "Blend-DesertGreen-BR" && !desertOnGreen.steep(), "Desert painted on GreenWorld is ringed by desert-green blend pieces");
    BrushTestLattice greenOnDesert(5, 5, 0, greenDesert);
    greenOnDesert.paint(2, 2, 1, 1);
    expect(greenOnDesert.piece(2, 2) == "Base-85" && greenOnDesert.piece(2, 1) == "Blend-DesertGreen-T" && greenOnDesert.piece(1, 2) == "Blend-DesertGreen-L"
        && greenOnDesert.piece(1, 1) == "Blend-DesertGreen-Low-BR" && !greenOnDesert.steep(), "GreenWorld painted on Desert is ringed by desert-green blend pieces");
    const BrushGraph greenDesertWater(std::vector<int>{0, 80, 85}, {"Green", "Desert", "Green"});
    expect(greenDesertWater.style(0, 2) == TransitionStyle::Coast && greenDesertWater.style(0, 1) == TransitionStyle::None
        && greenDesertWater.style(1, 2) == TransitionStyle::WorldBlend,
        "GreenWorld water stays on GreenWorld land, and GreenWorld joins Desert");
    const BrushGraph desertGreenWater(std::vector<int>{0, 80, 85}, {"Desert", "Desert", "Green"});
    expect(desertGreenWater.style(0, 1) == TransitionStyle::Coast && desertGreenWater.style(0, 2) == TransitionStyle::None
        && desertGreenWater.style(1, 2) == TransitionStyle::WorldBlend,
        "Desert water stays on Desert land, and Desert joins GreenWorld");
    expect(brushPieceName(lavaLands, {2, 2, 4, 4}) == "Blend-DesertGreen-T",
        "Desert along the top, GreenWorld along the bottom");
    // Ice Base-85 and Desert Base-80 meet with the Blend-IceDesert pieces, which mark the ice.
    // Desert keeps its own water, and Ice keeps its own.
    const BrushGraph iceDesert(std::vector<int>{80, 85}, {"Desert", "Ice"});
    expect(iceDesert.style(0, 1) == TransitionStyle::WorldBlend && iceDesert.compatible(0, 1)
        && brushPieceName(iceDesert, {1, 1, 0, 0}) == "Blend-IceDesert-T" && brushPieceName(iceDesert, {0, 0, 0, 1}) == "Blend-IceDesert-BR",
        "Ice joins Desert land with its own blend, which marks the ice");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 80}, {"Ice", "Desert"}), {0, 0, 1, 1}) == "Blend-IceDesert-T",
        "Ice still marks the blend when it is the first paint");
    expect(transitionVariation("Blend-IceDesert-T-02", "Blend-IceDesert-T") == 2 && transitionVariation("Blend-IceDesert-T-01", "Blend-IceArchi-T") < 0
        && transitionVariation("Blend-IceDesert-T-01", "Blend-IceLava-T") < 0 && transitionVariation("Blend-IceDesert-T-01", "Blend-IceGreen-T") < 0
        && transitionVariation("Blend-IceDesert-T-01", "Blend-IceMars-T") < 0 && transitionVariation("Blend-IceDesert-T-01", "Blend-Desert-T") < 0
        && transitionVariation("Blend-IceDesert-T-01", "Blend-ArchiDesert-T") < 0 && transitionVariation("Blend-IceDesert-T-01", "Blend-AcidDesert-T") < 0,
        "an Ice Desert piece is not the archipelago, lava, grass, mars, or other desert blend");
    BrushTestLattice iceOnDesert(5, 5, 0, iceDesert);
    iceOnDesert.paint(2, 2, 1, 1);
    expect(iceOnDesert.piece(2, 2) == "Base-85" && iceOnDesert.piece(2, 1) == "Blend-IceDesert-B" && iceOnDesert.piece(1, 2) == "Blend-IceDesert-R"
        && iceOnDesert.piece(1, 1) == "Blend-IceDesert-BR" && !iceOnDesert.steep(), "Ice painted on Desert is ringed by ice-desert blend pieces");
    BrushTestLattice desertOnIce(5, 5, 1, iceDesert);
    desertOnIce.paint(2, 2, 1, 0);
    expect(desertOnIce.piece(2, 2) == "Base-80" && desertOnIce.piece(2, 1) == "Blend-IceDesert-T" && desertOnIce.piece(1, 2) == "Blend-IceDesert-L"
        && desertOnIce.piece(1, 1) == "Blend-IceDesert-Low-BR" && !desertOnIce.steep(), "Desert painted on Ice is ringed by ice-desert blend pieces");
    const BrushGraph iceDesertWater(std::vector<int>{0, 80, 85}, {"Ice", "Desert", "Ice"});
    expect(iceDesertWater.style(0, 2) == TransitionStyle::Coast && iceDesertWater.style(0, 1) == TransitionStyle::None
        && iceDesertWater.style(1, 2) == TransitionStyle::WorldBlend,
        "Ice water stays on Ice land, and Ice joins Desert");
    const BrushGraph desertIceWater(std::vector<int>{0, 80, 85}, {"Desert", "Desert", "Ice"});
    expect(desertIceWater.style(0, 1) == TransitionStyle::Coast && desertIceWater.style(0, 2) == TransitionStyle::None
        && desertIceWater.style(1, 2) == TransitionStyle::WorldBlend,
        "Desert water stays on Desert land, and Desert joins Ice");
    expect(brushPieceName(BrushGraph(std::vector<int>{78, 85}, {"Archi", "Mars"}), {0, 0, 1, 1}) == "Blend-ArchiMars-T"
        && transitionVariation("Blend-ArchiMars-T-01", "Blend-Archi-T") < 0,
        "Archipelago joins Mars with its own blend");
    expect(brushPieceName(BrushGraph(std::vector<int>{78, 85}, {"Archi", "Metal"}), {0, 0, 1, 1}) == "Blend-ArchiMetal-T"
        && transitionVariation("Blend-ArchiMetal-T-01", "Blend-Archi-T") < 0,
        "Archipelago joins Metal with its own blend");
    const BrushGraph lushAcid(std::vector<int>{77, 85}, {"Lush", "Acid"});
    expect(lushAcid.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(lushAcid, {1, 1, 0, 0}) == "Blend-LushAcid-T",
        "Lush joins Acid with its own blend, which marks Acid");
    expect(brushPieceName(BrushGraph(std::vector<int>{77, 85}, {"Lush", "Crystal"}), {1, 1, 0, 0}) == "Blend-LushCrystal-T",
        "Lush joins Crystal with its own blend, which marks Crystal");
    expect(brushPieceName(BrushGraph(std::vector<int>{77, 85}, {"Lush", "Metal"}), {1, 1, 0, 0}) == "Blend-LushMetal-T",
        "Lush joins Metal with its own blend, which marks Metal");
    const BrushGraph desertLush(std::vector<int>{80, 77}, {"Desert", "Lush"});
    expect(desertLush.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(desertLush, {0, 0, 1, 1}) == "Blend-DesertLush-T"
        && transitionVariation("Blend-DesertLush-T-01", "Blend-DesertGreen-T") < 0,
        "Desert joins Lush with its own blend, which marks Desert");
    BrushTestLattice lushOnDesert(5, 5, 0, desertLush);
    lushOnDesert.paint(2, 2, 1, 1);
    expect(lushOnDesert.piece(2, 2) == "Base-77" && lushOnDesert.piece(2, 1) == "Blend-DesertLush-T"
        && lushOnDesert.piece(1, 1) == "Blend-DesertLush-Low-BR" && !lushOnDesert.steep(),
        "Lush painted on Desert is ringed by desert-lush blend pieces");
    const BrushGraph metalLava(std::vector<int>{85, 86}, {"Metal", "Lava"});
    expect(metalLava.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(metalLava, {0, 0, 1, 1}) == "Blend-MetalLava-T"
        && transitionVariation("Blend-MetalLava-T-01", "Blend-Metal-T") < 0 && transitionVariation("Blend-MetalLava-T-01", "Blend-GreenMetal-T") < 0,
        "Metal joins Lava with its own blend, which marks Metal");
    BrushTestLattice lavaOnMetal(5, 5, 0, metalLava);
    lavaOnMetal.paint(2, 2, 1, 1);
    expect(lavaOnMetal.piece(2, 2) == "Base-86" && lavaOnMetal.piece(2, 1) == "Blend-MetalLava-T"
        && lavaOnMetal.piece(1, 1) == "Blend-MetalLava-Low-BR" && !lavaOnMetal.steep(),
        "Lava painted on Metal is ringed by metal-lava blend pieces");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 85}, {"Green", "Crystal"}), {1, 1, 0, 0}) == "Blend-GreenCrystal-T"
        && transitionVariation("Blend-GreenCrystal-T-01", "Blend-GreenAcid-T") < 0 && transitionVariation("Blend-GreenCrystal-T-01", "Blend-AcidCrystal-T") < 0,
        "GreenWorld joins Crystal with its own blend, which marks Crystal");
    const BrushGraph acidMars(std::vector<int>{85, 85}, {"Acid", "Mars"});
    expect(acidMars.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(acidMars, {0, 0, 1, 1}) == "Blend-AcidMars-T"
        && brushPieceName(lavaLands, {5, 5, 3, 3}) == "Blend-AcidMars-T",
        "Acid joins Mars with its own blend, which marks Acid");
    BrushTestLattice marsOnAcid(5, 5, 0, acidMars);
    marsOnAcid.paint(2, 2, 1, 1);
    expect(marsOnAcid.piece(2, 2) == "Base-85" && marsOnAcid.piece(2, 1) == "Blend-AcidMars-T"
        && marsOnAcid.piece(1, 1) == "Blend-AcidMars-Low-BR" && !marsOnAcid.steep(),
        "Mars painted on Acid is ringed by acid-mars blend pieces");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 85}, {"Ice", "Acid"}), {0, 0, 1, 1}) == "Blend-IceAcid-T"
        && transitionVariation("Blend-IceAcid-T-01", "Blend-IceGreen-T") < 0 && transitionVariation("Blend-IceAcid-T-01", "Blend-GreenAcid-T") < 0,
        "Ice joins Acid with its own blend, which marks Ice");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 85}, {"Acid", "Metal"}), {0, 0, 1, 1}) == "Blend-AcidMetal-T",
        "Acid joins Metal with its own blend, which marks Acid");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 85}, {"Crystal", "Mars"}), {0, 0, 1, 1}) == "Blend-CrystalMars-T"
        && transitionVariation("Blend-CrystalMars-T-01", "Blend-CrystalLava-T") < 0 && transitionVariation("Blend-CrystalMars-T-01", "Blend-GreenMars-T") < 0,
        "Crystal joins Mars with its own blend, which marks Crystal");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 85}, {"Mars", "Metal"}), {1, 1, 0, 0}) == "Blend-MarsMetal-T",
        "Mars joins Metal with its own blend, which marks Metal");
    const BrushGraph desertMars(std::vector<int>{80, 85}, {"Desert", "Mars"});
    expect(desertMars.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(desertMars, {0, 0, 1, 1}) == "Blend-DesertMars-T"
        && transitionVariation("Blend-DesertMars-T-01", "Blend-DesertGreen-T") < 0 && transitionVariation("Blend-DesertMars-T-01", "Blend-Mars-T") < 0,
        "Desert joins Mars with its own blend, which marks Desert");
    BrushTestLattice marsOnDesert(5, 5, 0, desertMars);
    marsOnDesert.paint(2, 2, 1, 1);
    expect(marsOnDesert.piece(2, 2) == "Base-85" && marsOnDesert.piece(2, 1) == "Blend-DesertMars-T"
        && marsOnDesert.piece(1, 1) == "Blend-DesertMars-Low-BR" && !marsOnDesert.steep(),
        "Mars painted on Desert is ringed by desert-mars blend pieces");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 85}, {"Ice", "Crystal"}), {0, 0, 1, 1}) == "Blend-IceCrystal-T"
        && transitionVariation("Blend-IceCrystal-T-01", "Blend-IceGreen-T") < 0 && transitionVariation("Blend-IceCrystal-T-01", "Blend-ArchiCrystal-T") < 0,
        "Ice joins Crystal with its own blend, which marks Ice");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 85}, {"Ice", "Metal"}), {0, 0, 1, 1}) == "Blend-IceMetal-T",
        "Ice joins Metal with its own blend, which marks Ice");
    expect(brushPieceName(BrushGraph(std::vector<int>{85, 85}, {"Crystal", "Metal"}), {0, 0, 1, 1}) == "Blend-CrystalMetal-T",
        "Crystal joins Metal with its own blend, which marks Crystal");
    expect(brushPieceName(BrushGraph(std::vector<int>{80, 85}, {"Desert", "Metal"}), {0, 0, 1, 1}) == "Blend-DesertMetal-T"
        && transitionVariation("Blend-DesertMetal-T-01", "Blend-DesertGreen-T") < 0 && transitionVariation("Blend-DesertMetal-T-01", "Blend-DesertMars-T") < 0,
        "Desert joins Metal with its own blend, which marks Desert");
    // Acid Base-85, Desert Base-80 and Lava Base-86 share a cell. Acid filling a
    // side names Desert; Desert filling a side names Acid; Lava filling a side
    // names Desert, so none matches the GreenWorld Acid set or the Acid Crystal set.
    const BrushGraph lavaAcidDesert(std::vector<int>{80, 85, 86}, {"Desert", "Acid", "Lava"});
    expect(lavaAcidDesert.style(0, 1) == TransitionStyle::WorldBlend && lavaAcidDesert.style(0, 2) == TransitionStyle::WorldBlend
        && lavaAcidDesert.style(1, 2) == TransitionStyle::WorldBlend,
        "Acid, Desert and Lava each join the other two");
    expect(brushPieceName(lavaAcidDesert, {1, 1, 0, 2}) == "Blend-Tri-Acid-T-Desert-L"
        && brushPieceName(lavaAcidDesert, {0, 0, 1, 2}) == "Blend-Tri-Desert-T-Acid-L"
        && brushPieceName(lavaAcidDesert, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Desert-L"
        && brushPieceName(lavaAcidDesert, {1, 0, 2, 1}).empty(),
        "Acid, Desert and Lava three-way pieces, and no piece without a filled side");
    expect(brushPieceName(lavaLands, {5, 5, 2, 6}) == "Blend-Tri-Acid-T-Desert-L",
        "Acid along the top, Desert at the bottom left, Lava at the bottom right");
    expect(transitionVariation("Blend-Tri-Lava-T-Desert-L-01", "Blend-Tri-Lava-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Desert-L-01", "Blend-Tri-Acid-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Desert-L-01", "Blend-Tri-Acid-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Acid-L-01", "Blend-Tri-Crystal-T-Acid-L") < 0,
        "the Acid Desert set's three-way pieces are not taken for the other Acid or Crystal sets");
    // Crystal Base-85, Desert Base-80 and Lava Base-86 share a cell. Crystal filling a
    // side names Desert; Desert filling a side names Crystal; Lava filling a side
    // names Crystal and ends in -Desert, so none matches the Archipelago Crystal set
    // or the Acid Desert set.
    const BrushGraph lavaCrystalDesert(std::vector<int>{80, 85, 86}, {"Desert", "Crystal", "Lava"});
    expect(lavaCrystalDesert.style(0, 1) == TransitionStyle::WorldBlend && lavaCrystalDesert.style(0, 2) == TransitionStyle::WorldBlend
        && lavaCrystalDesert.style(1, 2) == TransitionStyle::WorldBlend,
        "Crystal, Desert and Lava each join the other two");
    expect(brushPieceName(lavaCrystalDesert, {1, 1, 0, 2}) == "Blend-Tri-Crystal-T-Desert-L"
        && brushPieceName(lavaCrystalDesert, {0, 0, 1, 2}) == "Blend-Tri-Desert-T-Crystal-L"
        && brushPieceName(lavaCrystalDesert, {2, 2, 1, 0}) == "Blend-Tri-Lava-T-Crystal-L-Desert"
        && brushPieceName(lavaCrystalDesert, {1, 0, 2, 1}).empty(),
        "Crystal, Desert and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Crystal-L-Desert-01", "Blend-Tri-Lava-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Desert-01", "Blend-Tri-Lava-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Desert-L-01", "Blend-Tri-Crystal-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Desert-L-01", "Blend-Tri-Crystal-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Crystal-L-01", "Blend-Tri-Desert-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Desert-01", "Blend-Tri-Lava-T-Crystal-L-Desert") == 1,
        "the Crystal Desert set's three-way pieces are not taken for the other Crystal or Desert sets");
    // GreenWorld Base-85, Desert Base-80 and Lava Base-86 share a cell. Grass filling a
    // side names Desert; Desert filling a side names Grass; Lava filling a side
    // names Grass and ends in -Desert, so none matches the Ice Grass set or the Acid Desert set.
    const BrushGraph lavaGreenDesert(std::vector<int>{80, 85, 86}, {"Desert", "Green", "Lava"});
    expect(lavaGreenDesert.style(0, 1) == TransitionStyle::WorldBlend && lavaGreenDesert.style(0, 2) == TransitionStyle::WorldBlend
        && lavaGreenDesert.style(1, 2) == TransitionStyle::WorldBlend,
        "GreenWorld, Desert and Lava each join the other two");
    expect(brushPieceName(lavaGreenDesert, {1, 1, 0, 2}) == "Blend-Tri-Grass-T-Desert-L"
        && brushPieceName(lavaGreenDesert, {0, 0, 1, 2}) == "Blend-Tri-Desert-T-Grass-L"
        && brushPieceName(lavaGreenDesert, {2, 2, 1, 0}) == "Blend-Tri-Lava-T-Grass-L-Desert"
        && brushPieceName(lavaGreenDesert, {1, 0, 2, 1}).empty(),
        "GreenWorld, Desert and Lava three-way pieces, and no piece without a filled side");
    expect(brushPieceName(lavaLands, {4, 4, 2, 6}) == "Blend-Tri-Grass-T-Desert-L",
        "Grass along the top, Desert at the bottom left, Lava at the bottom right");
    expect(transitionVariation("Blend-Tri-Lava-T-Grass-L-Desert-01", "Blend-Tri-Lava-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Desert-01", "Blend-Tri-Lava-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Desert-L-01", "Blend-Tri-Grass-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Desert-L-01", "Blend-Tri-Grass-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Grass-L-01", "Blend-Tri-Desert-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Desert-01", "Blend-Tri-Lava-T-Grass-L-Desert") == 1,
        "the Green Desert set's three-way pieces are not taken for the other Grass or Desert sets");
    // Archipelago Base-78, Desert Base-80 and Lava Base-86 share a cell. Archipelago filling a
    // side names Desert; Desert filling a side names Archipelago; Lava filling a side
    // names Archipelago and ends in -Desert, so none matches the Ice Archipelago set or the Acid Desert set.
    const BrushGraph lavaArchiDesert(std::vector<int>{78, 80, 86}, {"Archi", "Desert", "Lava"});
    expect(lavaArchiDesert.style(0, 1) == TransitionStyle::WorldBlend && lavaArchiDesert.style(0, 2) == TransitionStyle::WorldBlend
        && lavaArchiDesert.style(1, 2) == TransitionStyle::WorldBlend,
        "Archipelago, Desert and Lava each join the other two");
    expect(brushPieceName(lavaArchiDesert, {0, 0, 1, 2}) == "Blend-Tri-Archi-T-Desert-L"
        && brushPieceName(lavaArchiDesert, {1, 1, 0, 2}) == "Blend-Tri-Desert-T-Archi-L"
        && brushPieceName(lavaArchiDesert, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Archi-L-Desert"
        && brushPieceName(lavaArchiDesert, {0, 1, 2, 0}).empty(),
        "Archipelago, Desert and Lava three-way pieces, and no piece without a filled side");
    expect(brushPieceName(lavaLands, {1, 1, 2, 6}) == "Blend-Tri-Archi-T-Desert-L",
        "Archipelago along the top, Desert at the bottom left, Lava at the bottom right");
    expect(transitionVariation("Blend-Tri-Lava-T-Archi-L-Desert-01", "Blend-Tri-Lava-T-Archi-R") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Desert-01", "Blend-Tri-Lava-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Desert-01", "Blend-Tri-Lava-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Desert-L-01", "Blend-Tri-Archi-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Desert-L-01", "Blend-Tri-Archi-T-Crystal-R") < 0
        && transitionVariation("Blend-Tri-Desert-T-Archi-L-01", "Blend-Tri-Desert-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Archi-L-01", "Blend-Tri-Desert-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Desert-01", "Blend-Tri-Lava-T-Archi-L-Desert") == 1,
        "the Archipelago Desert set's three-way pieces are not taken for the other Archipelago or Desert sets");
    // Ice Base-85, Desert Base-80 and Lava Base-86 share a cell. Ice filling a
    // side names Desert; Desert filling a side names Ice; Lava filling a side
    // names Ice and ends in -Desert, so none matches the Ice Grass set or the Acid Desert set.
    const BrushGraph lavaIceDesert(std::vector<int>{80, 85, 86}, {"Desert", "Ice", "Lava"});
    expect(lavaIceDesert.style(0, 1) == TransitionStyle::WorldBlend && lavaIceDesert.style(0, 2) == TransitionStyle::WorldBlend
        && lavaIceDesert.style(1, 2) == TransitionStyle::WorldBlend,
        "Ice, Desert and Lava each join the other two");
    expect(brushPieceName(lavaIceDesert, {1, 1, 0, 2}) == "Blend-Tri-Ice-T-Desert-L"
        && brushPieceName(lavaIceDesert, {0, 0, 1, 2}) == "Blend-Tri-Desert-T-Ice-L"
        && brushPieceName(lavaIceDesert, {2, 2, 1, 0}) == "Blend-Tri-Lava-T-Ice-L-Desert"
        && brushPieceName(lavaIceDesert, {1, 0, 2, 1}).empty(),
        "Ice, Desert and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Ice-L-Desert-01", "Blend-Tri-Lava-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Desert-01", "Blend-Tri-Lava-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Desert-01", "Blend-Tri-Lava-T-Archi-R") < 0
        && transitionVariation("Blend-Tri-Ice-T-Desert-L-01", "Blend-Tri-Ice-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Desert-L-01", "Blend-Tri-Ice-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Desert-L-01", "Blend-Tri-Ice-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Ice-L-01", "Blend-Tri-Desert-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Ice-L-01", "Blend-Tri-Desert-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Desert-01", "Blend-Tri-Lava-T-Ice-L-Desert") == 1,
        "the Ice Desert set's three-way pieces are not taken for the other Ice or Desert sets");

    // Lava, Lush and Mars: lava filling a side ends in -Mars, so it does not match the GreenWorld piece.
    const BrushGraph lavaLushMars(std::vector<int>{77, 85, 86}, {"Lush", "Mars", "Lava"});
    expect(lavaLushMars.style(0, 1) == TransitionStyle::WorldBlend && lavaLushMars.style(0, 2) == TransitionStyle::WorldBlend && lavaLushMars.style(1, 2) == TransitionStyle::WorldBlend,
        "Lava, Lush and Mars each join the other two");
    expect(brushPieceName(lavaLushMars, {1, 1, 0, 2}) == "Blend-Tri-Mars-T-Lush-L" && brushPieceName(lavaLushMars, {0, 0, 1, 2}) == "Blend-Tri-Lush-T-Mars-L"
        && brushPieceName(lavaLushMars, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Lush-L-Mars" && brushPieceName(lavaLushMars, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Lush-T-Mars"
        && brushPieceName(lavaLushMars, {0, 1, 2, 0}).empty(),
        "Lava, Lush and Mars three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Lush-L-Mars-01", "Blend-Tri-Lava-T-Lush-L") < 0 && transitionVariation("Blend-Tri-Lava-T-Lush-L-Mars-01", "Blend-Tri-Lava-T-Lush-L-Mars") == 1,
        "the Mars set's lava pieces are not taken for the GreenWorld set's");

    // GreenWorld Base-85, Mars Base-85 and Lava Base-86 share a cell. Grass filling a
    // side names Mars; Mars filling a side names Grass; Lava filling a side
    // names Grass and ends in -Mars, so none matches the Ice Grass set, the Ice
    // Mars set, or the Green Desert set.
    const BrushGraph lavaGreenMars(std::vector<int>{85, 85, 86}, {"Green", "Mars", "Lava"});
    expect(lavaGreenMars.style(0, 1) == TransitionStyle::WorldBlend && lavaGreenMars.style(0, 2) == TransitionStyle::WorldBlend
        && lavaGreenMars.style(1, 2) == TransitionStyle::WorldBlend,
        "GreenWorld, Mars and Lava each join the other two");
    expect(brushPieceName(lavaGreenMars, {0, 0, 1, 2}) == "Blend-Tri-Grass-T-Mars-L"
        && brushPieceName(lavaGreenMars, {1, 1, 0, 2}) == "Blend-Tri-Mars-T-Grass-L"
        && brushPieceName(lavaGreenMars, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Grass-L-Mars"
        && brushPieceName(lavaGreenMars, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Grass-T-Mars"
        && brushPieceName(lavaGreenMars, {0, 1, 2, 0}).empty(),
        "GreenWorld, Mars and Lava three-way pieces, and no piece without a filled side");
    expect(brushPieceName(lavaLands, {4, 4, 3, 6}) == "Blend-Tri-Grass-T-Mars-L",
        "Grass along the top, Mars at the bottom left, Lava at the bottom right");
    expect(transitionVariation("Blend-Tri-Lava-T-Grass-L-Mars-01", "Blend-Tri-Lava-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Mars-01", "Blend-Tri-Lava-T-Grass-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Mars-01", "Blend-Tri-Lava-T-Lush-L-Mars") < 0
        && transitionVariation("Blend-Tri-Grass-T-Mars-L-01", "Blend-Tri-Grass-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Mars-L-01", "Blend-Tri-Grass-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Mars-L-01", "Blend-Tri-Grass-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Grass-L-01", "Blend-Tri-Mars-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Grass-L-01", "Blend-Tri-Mars-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Mars-01", "Blend-Tri-Lava-T-Grass-L-Mars") == 1,
        "the Green Mars set's three-way pieces are not taken for the other Grass or Mars sets");

    // Ice Base-85, Lush Base-77 and Lava Base-86 share a cell. Ice filling a
    // side names Lush; Lush filling a side names Ice; Lava filling a side
    // names Ice and ends in -Lush, so none matches the Ice Grass set, the Ice
    // Desert set, or the Lush GreenWorld set.
    const BrushGraph lavaIceLush(std::vector<int>{77, 85, 86}, {"Lush", "Ice", "Lava"});
    expect(lavaIceLush.style(0, 1) == TransitionStyle::WorldBlend && lavaIceLush.style(0, 2) == TransitionStyle::WorldBlend
        && lavaIceLush.style(1, 2) == TransitionStyle::WorldBlend,
        "Ice, Lush and Lava each join the other two");
    expect(brushPieceName(lavaIceLush, {1, 1, 0, 2}) == "Blend-Tri-Ice-T-Lush-L"
        && brushPieceName(lavaIceLush, {0, 0, 1, 2}) == "Blend-Tri-Lush-T-Ice-L"
        && brushPieceName(lavaIceLush, {2, 2, 1, 0}) == "Blend-Tri-Lava-T-Ice-L-Lush"
        && brushPieceName(lavaIceLush, {1, 2, 0, 2}) == "Blend-Tri-Lava-R-Ice-T-Lush"
        && brushPieceName(lavaIceLush, {0, 1, 2, 0}).empty(),
        "Ice, Lush and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Ice-L-Lush-01", "Blend-Tri-Lava-T-Ice-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Lush-01", "Blend-Tri-Lava-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Lush-01", "Blend-Tri-Lava-T-Lush-L-Mars") < 0
        && transitionVariation("Blend-Tri-Ice-T-Lush-L-01", "Blend-Tri-Ice-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Lush-L-01", "Blend-Tri-Ice-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Lush-L-01", "Blend-Tri-Ice-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Lush-L-01", "Blend-Tri-Ice-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Ice-L-01", "Blend-Tri-Lush-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Ice-L-01", "Blend-Tri-Lush-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Lush-01", "Blend-Tri-Lava-T-Ice-L-Lush") == 1,
        "the Ice Lush set's three-way pieces are not taken for the other Ice or Lush sets");

    // Ice Base-85, Crystal Base-85 and Lava Base-86 share a cell. Ice filling a
    // side names Crystal; Crystal filling a side names Ice; Lava filling a side
    // names Ice and ends in -Crystal, so none matches the Ice Lush lava piece, the
    // Ice Desert lava piece, or the Crystal Archipelago lava piece.
    const BrushGraph lavaIceCrystal(std::vector<int>{85, 85, 86}, {"Ice", "Crystal", "Lava"});
    expect(lavaIceCrystal.style(0, 1) == TransitionStyle::WorldBlend && lavaIceCrystal.style(0, 2) == TransitionStyle::WorldBlend
        && lavaIceCrystal.style(1, 2) == TransitionStyle::WorldBlend,
        "Ice, Crystal and Lava each join the other two");
    expect(brushPieceName(lavaIceCrystal, {0, 0, 1, 2}) == "Blend-Tri-Ice-T-Crystal-L"
        && brushPieceName(lavaIceCrystal, {1, 1, 0, 2}) == "Blend-Tri-Crystal-T-Ice-L"
        && brushPieceName(lavaIceCrystal, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Ice-L-Crystal"
        && brushPieceName(lavaIceCrystal, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Ice-T-Crystal"
        && brushPieceName(lavaIceCrystal, {0, 1, 2, 0}).empty(),
        "Ice, Crystal and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Ice-L-Crystal-01", "Blend-Tri-Lava-T-Ice-L-Lush") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Crystal-01", "Blend-Tri-Lava-T-Ice-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Crystal-01", "Blend-Tri-Lava-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Crystal-01", "Blend-Tri-Lava-T-Grass-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Crystal-01", "Blend-Tri-Lava-T-Crystal-L-Desert") < 0
        && transitionVariation("Blend-Tri-Ice-T-Crystal-L-01", "Blend-Tri-Ice-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Crystal-L-01", "Blend-Tri-Ice-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Crystal-L-01", "Blend-Tri-Ice-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Crystal-L-01", "Blend-Tri-Ice-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Crystal-L-01", "Blend-Tri-Ice-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Ice-L-01", "Blend-Tri-Crystal-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Ice-L-01", "Blend-Tri-Crystal-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Ice-L-01", "Blend-Tri-Crystal-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Ice-L-01", "Blend-Tri-Crystal-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Crystal-01", "Blend-Tri-Lava-T-Ice-L-Crystal") == 1,
        "the Ice Crystal set's three-way pieces are not taken for the other Ice or Crystal sets");

    // Ice Base-85, Acid Base-85 and Lava Base-86 share a cell. Ice filling a
    // side names Acid; Acid filling a side names Ice; Lava filling a side
    // names Ice and ends in -Acid, so none matches the Ice Crystal lava piece,
    // the Ice Lush lava piece, or the Acid Crystal lava piece.
    const BrushGraph lavaIceAcid(std::vector<int>{85, 85, 86}, {"Ice", "Acid", "Lava"});
    expect(lavaIceAcid.style(0, 1) == TransitionStyle::WorldBlend && lavaIceAcid.style(0, 2) == TransitionStyle::WorldBlend
        && lavaIceAcid.style(1, 2) == TransitionStyle::WorldBlend,
        "Ice, Acid and Lava each join the other two");
    expect(brushPieceName(lavaIceAcid, {0, 0, 1, 2}) == "Blend-Tri-Ice-T-Acid-L"
        && brushPieceName(lavaIceAcid, {1, 1, 0, 2}) == "Blend-Tri-Acid-T-Ice-L"
        && brushPieceName(lavaIceAcid, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Ice-L-Acid"
        && brushPieceName(lavaIceAcid, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Ice-T-Acid"
        && brushPieceName(lavaIceAcid, {0, 1, 2, 0}).empty(),
        "Ice, Acid and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Ice-L-Acid-01", "Blend-Tri-Lava-T-Ice-L-Lush") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Acid-01", "Blend-Tri-Lava-T-Ice-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Acid-01", "Blend-Tri-Lava-T-Ice-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Acid-01", "Blend-Tri-Lava-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Acid-01", "Blend-Tri-Lava-T-Acid-L-Archi") < 0
        && transitionVariation("Blend-Tri-Ice-T-Acid-L-01", "Blend-Tri-Ice-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Acid-L-01", "Blend-Tri-Ice-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Acid-L-01", "Blend-Tri-Ice-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Acid-L-01", "Blend-Tri-Ice-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Acid-L-01", "Blend-Tri-Ice-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Acid-L-01", "Blend-Tri-Ice-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Ice-L-01", "Blend-Tri-Acid-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Ice-L-01", "Blend-Tri-Acid-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Ice-L-01", "Blend-Tri-Acid-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Ice-L-01", "Blend-Tri-Acid-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Acid-01", "Blend-Tri-Lava-T-Ice-L-Acid") == 1,
        "the Ice Acid set's three-way pieces are not taken for the other Ice or Acid sets");

    // Desert Base-80, Lush Base-77 and Lava Base-86 share a cell. Lush filling a
    // side names Desert; Desert filling a side names Lush; Lava filling a side
    // names Lush and ends in -Desert, so none matches the Lush GreenWorld set,
    // the Lush Mars set, or the Green Desert set.
    const BrushGraph lavaDesertLush(std::vector<int>{77, 80, 86}, {"Lush", "Desert", "Lava"});
    expect(lavaDesertLush.style(0, 1) == TransitionStyle::WorldBlend && lavaDesertLush.style(0, 2) == TransitionStyle::WorldBlend
        && lavaDesertLush.style(1, 2) == TransitionStyle::WorldBlend,
        "Desert, Lush and Lava each join the other two");
    expect(brushPieceName(lavaDesertLush, {0, 0, 1, 2}) == "Blend-Tri-Lush-T-Desert-L"
        && brushPieceName(lavaDesertLush, {1, 1, 0, 2}) == "Blend-Tri-Desert-T-Lush-L"
        && brushPieceName(lavaDesertLush, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Lush-L-Desert"
        && brushPieceName(lavaDesertLush, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Lush-T-Desert"
        && brushPieceName(lavaDesertLush, {0, 1, 2, 0}).empty(),
        "Desert, Lush and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Lush-L-Desert-01", "Blend-Tri-Lava-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Desert-01", "Blend-Tri-Lava-T-Lush-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Desert-01", "Blend-Tri-Lava-T-Grass-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Desert-01", "Blend-Tri-Lava-T-Ice-L-Lush") < 0
        && transitionVariation("Blend-Tri-Lush-T-Desert-L-01", "Blend-Tri-Lush-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Desert-L-01", "Blend-Tri-Lush-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Desert-L-01", "Blend-Tri-Lush-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Lush-L-01", "Blend-Tri-Desert-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Lush-L-01", "Blend-Tri-Desert-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Lush-L-01", "Blend-Tri-Desert-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Desert-01", "Blend-Tri-Lava-T-Lush-L-Desert") == 1,
        "the Desert Lush set's three-way pieces are not taken for the other Desert or Lush sets");

    // GreenWorld Base-85, Crystal Base-85 and Lava Base-86 share a cell. Grass filling a
    // side names Crystal; Crystal filling a side names Grass; Lava filling a side
    // names Grass and ends in -Crystal, so none matches the Ice Grass set, the
    // Green Mars set, or the Crystal Archipelago set.
    const BrushGraph lavaGreenCrystal(std::vector<int>{85, 85, 86}, {"Green", "Crystal", "Lava"});
    expect(lavaGreenCrystal.style(0, 1) == TransitionStyle::WorldBlend && lavaGreenCrystal.style(0, 2) == TransitionStyle::WorldBlend
        && lavaGreenCrystal.style(1, 2) == TransitionStyle::WorldBlend,
        "GreenWorld, Crystal and Lava each join the other two");
    expect(brushPieceName(lavaGreenCrystal, {0, 0, 1, 2}) == "Blend-Tri-Grass-T-Crystal-L"
        && brushPieceName(lavaGreenCrystal, {1, 1, 0, 2}) == "Blend-Tri-Crystal-T-Grass-L"
        && brushPieceName(lavaGreenCrystal, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Grass-L-Crystal"
        && brushPieceName(lavaGreenCrystal, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Grass-T-Crystal"
        && brushPieceName(lavaGreenCrystal, {0, 1, 2, 0}).empty(),
        "GreenWorld, Crystal and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Grass-L-Crystal-01", "Blend-Tri-Lava-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Crystal-01", "Blend-Tri-Lava-T-Grass-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Crystal-01", "Blend-Tri-Lava-T-Grass-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Crystal-01", "Blend-Tri-Lava-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Crystal-01", "Blend-Tri-Lava-T-Crystal-L-Desert") < 0
        && transitionVariation("Blend-Tri-Grass-T-Crystal-L-01", "Blend-Tri-Grass-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Crystal-L-01", "Blend-Tri-Grass-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Crystal-L-01", "Blend-Tri-Grass-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Grass-L-01", "Blend-Tri-Crystal-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Grass-L-01", "Blend-Tri-Crystal-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Grass-L-01", "Blend-Tri-Crystal-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Crystal-01", "Blend-Tri-Lava-T-Grass-L-Crystal") == 1,
        "the Green Crystal set's three-way pieces are not taken for the other Grass or Crystal sets");

    // Archipelago Base-78, GreenWorld Base-85 and Lava Base-86 share a cell. Grass filling a
    // side names Archipelago; Archipelago filling a side names Grass; Lava filling a side
    // names Grass and ends in -Archi, so none matches the Ice Grass set, the Ice
    // Archipelago set, or the Archipelago Desert set.
    const BrushGraph lavaArchiGreen(std::vector<int>{78, 85, 86}, {"Archi", "Green", "Lava"});
    expect(lavaArchiGreen.style(0, 1) == TransitionStyle::WorldBlend && lavaArchiGreen.style(0, 2) == TransitionStyle::WorldBlend
        && lavaArchiGreen.style(1, 2) == TransitionStyle::WorldBlend,
        "Archipelago, GreenWorld and Lava each join the other two");
    expect(brushPieceName(lavaArchiGreen, {1, 1, 0, 2}) == "Blend-Tri-Grass-T-Archi-L"
        && brushPieceName(lavaArchiGreen, {0, 0, 1, 2}) == "Blend-Tri-Archi-T-Grass-L"
        && brushPieceName(lavaArchiGreen, {2, 2, 1, 0}) == "Blend-Tri-Lava-T-Grass-L-Archi"
        && brushPieceName(lavaArchiGreen, {1, 2, 0, 2}) == "Blend-Tri-Lava-R-Grass-T-Archi"
        && brushPieceName(lavaArchiGreen, {0, 1, 2, 0}).empty(),
        "Archipelago, GreenWorld and Lava three-way pieces, and no piece without a filled side");
    expect(brushPieceName(lavaLands, {4, 4, 1, 6}) == "Blend-Tri-Grass-T-Archi-L",
        "Grass along the top, Archipelago at the bottom left, Lava at the bottom right");
    expect(transitionVariation("Blend-Tri-Lava-T-Grass-L-Archi-01", "Blend-Tri-Lava-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Archi-01", "Blend-Tri-Lava-T-Grass-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Archi-01", "Blend-Tri-Lava-T-Grass-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Archi-01", "Blend-Tri-Lava-T-Grass-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Archi-01", "Blend-Tri-Lava-T-Archi-R") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Archi-01", "Blend-Tri-Lava-T-Archi-L-Desert") < 0
        && transitionVariation("Blend-Tri-Grass-T-Archi-L-01", "Blend-Tri-Grass-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Archi-L-01", "Blend-Tri-Grass-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Archi-L-01", "Blend-Tri-Grass-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Grass-L-01", "Blend-Tri-Archi-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Grass-L-01", "Blend-Tri-Archi-T-Crystal-R") < 0
        && transitionVariation("Blend-Tri-Archi-T-Grass-L-01", "Blend-Tri-Archi-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Archi-01", "Blend-Tri-Lava-T-Grass-L-Archi") == 1,
        "the Archipelago Green set's three-way pieces are not taken for the other Archipelago or Grass sets");

    // Acid Base-85, Archipelago Base-78 and Lava Base-86 share a cell. Acid filling a
    // side names Archipelago; Archipelago filling a side names Acid; Lava filling a side
    // names Acid and ends in -Archi, so none matches the Acid Crystal lava piece, the
    // GreenWorld Acid piece, or the Ice Archipelago piece.
    const BrushGraph lavaAcidArchi(std::vector<int>{78, 85, 86}, {"Archi", "Acid", "Lava"});
    expect(lavaAcidArchi.style(0, 1) == TransitionStyle::WorldBlend && lavaAcidArchi.style(0, 2) == TransitionStyle::WorldBlend
        && lavaAcidArchi.style(1, 2) == TransitionStyle::WorldBlend,
        "Acid, Archipelago and Lava each join the other two");
    expect(brushPieceName(lavaAcidArchi, {1, 1, 0, 2}) == "Blend-Tri-Acid-T-Archi-L"
        && brushPieceName(lavaAcidArchi, {0, 0, 1, 2}) == "Blend-Tri-Archi-T-Acid-L"
        && brushPieceName(lavaAcidArchi, {2, 2, 1, 0}) == "Blend-Tri-Lava-T-Acid-L-Archi"
        && brushPieceName(lavaAcidArchi, {1, 2, 0, 2}) == "Blend-Tri-Lava-R-Acid-T-Archi"
        && brushPieceName(lavaAcidArchi, {0, 1, 2, 0}).empty(),
        "Acid, Archipelago and Lava three-way pieces, and no piece without a filled side");
    expect(brushPieceName(lavaLands, {5, 5, 1, 6}) == "Blend-Tri-Acid-T-Archi-L",
        "Acid along the top, Archipelago at the bottom left, Lava at the bottom right");
    expect(transitionVariation("Blend-Tri-Lava-T-Acid-L-Archi-01", "Blend-Tri-Lava-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Archi-01", "Blend-Tri-Lava-T-Archi-R") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Archi-01", "Blend-Tri-Lava-T-Archi-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Archi-01", "Blend-Tri-Lava-T-Grass-L-Archi") < 0
        && transitionVariation("Blend-Tri-Acid-T-Archi-L-01", "Blend-Tri-Acid-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Archi-L-01", "Blend-Tri-Acid-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Archi-L-01", "Blend-Tri-Acid-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Acid-L-01", "Blend-Tri-Archi-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Acid-L-01", "Blend-Tri-Archi-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Acid-L-01", "Blend-Tri-Archi-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Acid-L-01", "Blend-Tri-Archi-T-Crystal-R") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Archi-01", "Blend-Tri-Lava-T-Acid-L-Archi") == 1,
        "the Acid Archipelago set's three-way pieces are not taken for the other Acid or Archipelago sets");

    // Archipelago Base-78, Lush Base-77 and Lava Base-86 share a cell. Lush filling a
    // side names Archipelago; Archipelago filling a side names Lush; Lava filling a side
    // names Lush and ends in -Archi, so none matches the Lush GreenWorld piece, the
    // Lush Mars piece, or the Archipelago GreenWorld piece.
    const BrushGraph lavaArchiLush(std::vector<int>{77, 78, 86}, {"Lush", "Archi", "Lava"});
    expect(lavaArchiLush.style(0, 1) == TransitionStyle::WorldBlend && lavaArchiLush.style(0, 2) == TransitionStyle::WorldBlend
        && lavaArchiLush.style(1, 2) == TransitionStyle::WorldBlend,
        "Archipelago, Lush and Lava each join the other two");
    expect(brushPieceName(lavaArchiLush, {0, 0, 1, 2}) == "Blend-Tri-Lush-T-Archi-L"
        && brushPieceName(lavaArchiLush, {1, 1, 0, 2}) == "Blend-Tri-Archi-T-Lush-L"
        && brushPieceName(lavaArchiLush, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Lush-L-Archi"
        && brushPieceName(lavaArchiLush, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Lush-T-Archi"
        && brushPieceName(lavaArchiLush, {0, 1, 2, 0}).empty(),
        "Archipelago, Lush and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Lush-L-Archi-01", "Blend-Tri-Lava-T-Lush-R") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Archi-01", "Blend-Tri-Lava-T-Lush-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Archi-01", "Blend-Tri-Lava-T-Lush-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Archi-01", "Blend-Tri-Lava-T-Ice-L-Lush") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Archi-01", "Blend-Tri-Lava-T-Grass-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Archi-01", "Blend-Tri-Lava-T-Archi-R") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Archi-01", "Blend-Tri-Lava-T-Archi-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lush-T-Archi-L-01", "Blend-Tri-Lush-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Archi-L-01", "Blend-Tri-Lush-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Archi-L-01", "Blend-Tri-Lush-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Archi-L-01", "Blend-Tri-Lush-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Lush-L-01", "Blend-Tri-Archi-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Lush-L-01", "Blend-Tri-Archi-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Lush-L-01", "Blend-Tri-Archi-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Lush-L-01", "Blend-Tri-Archi-T-Crystal-R") < 0
        && transitionVariation("Blend-Tri-Archi-T-Lush-L-01", "Blend-Tri-Archi-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Archi-01", "Blend-Tri-Lava-T-Lush-L-Archi") == 1,
        "the Archipelago Lush set's three-way pieces are not taken for the other Archipelago or Lush sets");

    // Crystal Base-85, Lush Base-77 and Lava Base-86 share a cell. Lush filling a
    // side names Crystal; Crystal filling a side names Lush; Lava filling a side
    // names Lush and ends in -Crystal, so none matches the Lush GreenWorld piece,
    // the Lush Mars piece, the Lush Archipelago piece, or the Crystal Archipelago
    // lava piece.
    const BrushGraph lavaLushCrystal(std::vector<int>{77, 85, 86}, {"Lush", "Crystal", "Lava"});
    expect(lavaLushCrystal.style(0, 1) == TransitionStyle::WorldBlend && lavaLushCrystal.style(0, 2) == TransitionStyle::WorldBlend
        && lavaLushCrystal.style(1, 2) == TransitionStyle::WorldBlend,
        "Crystal, Lush and Lava each join the other two");
    expect(brushPieceName(lavaLushCrystal, {0, 0, 1, 2}) == "Blend-Tri-Lush-T-Crystal-L"
        && brushPieceName(lavaLushCrystal, {1, 1, 0, 2}) == "Blend-Tri-Crystal-T-Lush-L"
        && brushPieceName(lavaLushCrystal, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Lush-L-Crystal"
        && brushPieceName(lavaLushCrystal, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Lush-T-Crystal"
        && brushPieceName(lavaLushCrystal, {0, 1, 2, 0}).empty(),
        "Crystal, Lush and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Lush-L-Crystal-01", "Blend-Tri-Lava-T-Lush-R") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Crystal-01", "Blend-Tri-Lava-T-Lush-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Crystal-01", "Blend-Tri-Lava-T-Lush-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Crystal-01", "Blend-Tri-Lava-T-Lush-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Crystal-01", "Blend-Tri-Lava-T-Ice-L-Lush") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Crystal-01", "Blend-Tri-Lava-T-Grass-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Crystal-01", "Blend-Tri-Lava-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Crystal-01", "Blend-Tri-Lava-T-Crystal-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Crystal-01", "Blend-Tri-Lava-T-Ice-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lush-T-Crystal-L-01", "Blend-Tri-Lush-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Crystal-L-01", "Blend-Tri-Lush-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Crystal-L-01", "Blend-Tri-Lush-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Crystal-L-01", "Blend-Tri-Lush-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Crystal-L-01", "Blend-Tri-Lush-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Lush-L-01", "Blend-Tri-Crystal-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Lush-L-01", "Blend-Tri-Crystal-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Lush-L-01", "Blend-Tri-Crystal-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Lush-L-01", "Blend-Tri-Crystal-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Lush-L-01", "Blend-Tri-Crystal-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Crystal-01", "Blend-Tri-Lava-T-Lush-L-Crystal") == 1,
        "the Crystal Lush set's three-way pieces are not taken for the other Crystal or Lush sets");

    // Desert Base-80, Mars Base-85 and Lava Base-86 share a cell. Desert filling a
    // side names Mars; Mars filling a side names Desert; Lava filling a side
    // names Desert and ends in -Mars, so none matches the Acid Desert lava piece,
    // the Ice Mars piece, or the Green Mars piece.
    const BrushGraph lavaDesertMars(std::vector<int>{80, 85, 86}, {"Desert", "Mars", "Lava"});
    expect(lavaDesertMars.style(0, 1) == TransitionStyle::WorldBlend && lavaDesertMars.style(0, 2) == TransitionStyle::WorldBlend
        && lavaDesertMars.style(1, 2) == TransitionStyle::WorldBlend,
        "Desert, Mars and Lava each join the other two");
    expect(brushPieceName(lavaDesertMars, {0, 0, 1, 2}) == "Blend-Tri-Desert-T-Mars-L"
        && brushPieceName(lavaDesertMars, {1, 1, 0, 2}) == "Blend-Tri-Mars-T-Desert-L"
        && brushPieceName(lavaDesertMars, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Desert-L-Mars"
        && brushPieceName(lavaDesertMars, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Desert-T-Mars"
        && brushPieceName(lavaDesertMars, {0, 1, 2, 0}).empty(),
        "Desert, Mars and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Desert-L-Mars-01", "Blend-Tri-Lava-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Mars-01", "Blend-Tri-Lava-T-Grass-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Mars-01", "Blend-Tri-Lava-T-Crystal-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Mars-01", "Blend-Tri-Lava-T-Archi-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Mars-01", "Blend-Tri-Lava-T-Ice-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Mars-01", "Blend-Tri-Lava-T-Lush-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Mars-01", "Blend-Tri-Lava-T-Grass-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Mars-01", "Blend-Tri-Lava-T-Lush-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Mars-01", "Blend-Tri-Lava-L-Mars-B") < 0
        && transitionVariation("Blend-Tri-Desert-T-Mars-L-01", "Blend-Tri-Desert-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Mars-L-01", "Blend-Tri-Desert-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Mars-L-01", "Blend-Tri-Desert-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Mars-L-01", "Blend-Tri-Desert-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Mars-L-01", "Blend-Tri-Desert-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Mars-L-01", "Blend-Tri-Desert-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Desert-L-01", "Blend-Tri-Mars-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Desert-L-01", "Blend-Tri-Mars-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Desert-L-01", "Blend-Tri-Mars-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Mars-01", "Blend-Tri-Lava-T-Desert-L-Mars") == 1,
        "the Desert Mars set's three-way pieces are not taken for the other Desert or Mars sets");

    // Acid Base-85, Lush Base-77 and Lava Base-86 share a cell. Lush filling a
    // side names Acid; Acid filling a side names Lush; Lava filling a side
    // names Lush and ends in -Acid, so none matches the Lush GreenWorld piece,
    // the Lush Mars piece, the Acid Crystal lava piece, or the Ice Acid lava piece.
    const BrushGraph lavaAcidLush(std::vector<int>{77, 85, 86}, {"Lush", "Acid", "Lava"});
    expect(lavaAcidLush.style(0, 1) == TransitionStyle::WorldBlend && lavaAcidLush.style(0, 2) == TransitionStyle::WorldBlend
        && lavaAcidLush.style(1, 2) == TransitionStyle::WorldBlend,
        "Acid, Lush and Lava each join the other two");
    expect(brushPieceName(lavaAcidLush, {0, 0, 1, 2}) == "Blend-Tri-Lush-T-Acid-L"
        && brushPieceName(lavaAcidLush, {1, 1, 0, 2}) == "Blend-Tri-Acid-T-Lush-L"
        && brushPieceName(lavaAcidLush, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Lush-L-Acid"
        && brushPieceName(lavaAcidLush, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Lush-T-Acid"
        && brushPieceName(lavaAcidLush, {0, 1, 2, 0}).empty(),
        "Acid, Lush and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Lush-L-Acid-01", "Blend-Tri-Lava-T-Lush-R") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Acid-01", "Blend-Tri-Lava-T-Lush-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Acid-01", "Blend-Tri-Lava-T-Lush-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Acid-01", "Blend-Tri-Lava-T-Lush-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Acid-01", "Blend-Tri-Lava-T-Lush-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Acid-01", "Blend-Tri-Lava-T-Ice-L-Lush") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Acid-01", "Blend-Tri-Lava-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Acid-01", "Blend-Tri-Lava-T-Acid-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Acid-01", "Blend-Tri-Lava-T-Ice-L-Acid") < 0
        && transitionVariation("Blend-Tri-Lush-T-Acid-L-01", "Blend-Tri-Lush-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Acid-L-01", "Blend-Tri-Lush-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Acid-L-01", "Blend-Tri-Lush-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Acid-L-01", "Blend-Tri-Lush-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Acid-L-01", "Blend-Tri-Lush-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Acid-L-01", "Blend-Tri-Lush-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Lush-L-01", "Blend-Tri-Acid-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Lush-L-01", "Blend-Tri-Acid-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Lush-L-01", "Blend-Tri-Acid-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Lush-L-01", "Blend-Tri-Acid-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Lush-L-01", "Blend-Tri-Acid-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Acid-01", "Blend-Tri-Lava-T-Lush-L-Acid") == 1,
        "the Acid Lush set's three-way pieces are not taken for the other Acid or Lush sets");

    // Acid Base-85, Mars Base-85 and Lava Base-86 share a cell. Acid filling a
    // side names Mars; Mars filling a side names Acid; Lava filling a side
    // names Acid and ends in -Mars, so none matches the Acid Crystal lava piece,
    // the Ice Mars piece, or the Green Mars piece.
    const BrushGraph lavaAcidMars(std::vector<int>{85, 85, 86}, {"Acid", "Mars", "Lava"});
    expect(lavaAcidMars.style(0, 1) == TransitionStyle::WorldBlend && lavaAcidMars.style(0, 2) == TransitionStyle::WorldBlend
        && lavaAcidMars.style(1, 2) == TransitionStyle::WorldBlend,
        "Acid, Mars and Lava each join the other two");
    expect(brushPieceName(lavaAcidMars, {0, 0, 1, 2}) == "Blend-Tri-Acid-T-Mars-L"
        && brushPieceName(lavaAcidMars, {1, 1, 0, 2}) == "Blend-Tri-Mars-T-Acid-L"
        && brushPieceName(lavaAcidMars, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Acid-L-Mars"
        && brushPieceName(lavaAcidMars, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Acid-T-Mars"
        && brushPieceName(lavaAcidMars, {0, 1, 2, 0}).empty(),
        "Acid, Mars and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Acid-L-Mars-01", "Blend-Tri-Lava-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Mars-01", "Blend-Tri-Lava-T-Acid-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Mars-01", "Blend-Tri-Lava-T-Ice-L-Acid") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Mars-01", "Blend-Tri-Lava-T-Lush-L-Acid") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Mars-01", "Blend-Tri-Lava-L-Mars-B") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Mars-01", "Blend-Tri-Lava-T-Grass-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Mars-01", "Blend-Tri-Lava-T-Lush-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Mars-01", "Blend-Tri-Lava-T-Desert-L-Mars") < 0
        && transitionVariation("Blend-Tri-Acid-T-Mars-L-01", "Blend-Tri-Acid-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Mars-L-01", "Blend-Tri-Acid-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Mars-L-01", "Blend-Tri-Acid-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Mars-L-01", "Blend-Tri-Acid-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Mars-L-01", "Blend-Tri-Acid-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Mars-L-01", "Blend-Tri-Acid-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Acid-L-01", "Blend-Tri-Mars-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Acid-L-01", "Blend-Tri-Mars-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Acid-L-01", "Blend-Tri-Mars-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Acid-L-01", "Blend-Tri-Mars-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Mars-01", "Blend-Tri-Lava-T-Acid-L-Mars") == 1,
        "the Acid Mars set's three-way pieces are not taken for the other Acid or Mars sets");

    // Archipelago Base-78, Mars Base-85 and Lava Base-86 share a cell. Archipelago
    // filling a side names Mars; Mars filling a side names Archipelago; Lava filling
    // a side names Archipelago and ends in -Mars, so none matches the Ice Archipelago
    // lava piece, the Ice Mars piece, or the Green Mars piece.
    const BrushGraph lavaArchiMars(std::vector<int>{78, 85, 86}, {"Archi", "Mars", "Lava"});
    expect(lavaArchiMars.style(0, 1) == TransitionStyle::WorldBlend && lavaArchiMars.style(0, 2) == TransitionStyle::WorldBlend
        && lavaArchiMars.style(1, 2) == TransitionStyle::WorldBlend,
        "Archipelago, Mars and Lava each join the other two");
    expect(brushPieceName(lavaArchiMars, {0, 0, 1, 2}) == "Blend-Tri-Archi-T-Mars-L"
        && brushPieceName(lavaArchiMars, {1, 1, 0, 2}) == "Blend-Tri-Mars-T-Archi-L"
        && brushPieceName(lavaArchiMars, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Archi-L-Mars"
        && brushPieceName(lavaArchiMars, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Archi-T-Mars"
        && brushPieceName(lavaArchiMars, {0, 1, 2, 0}).empty(),
        "Archipelago, Mars and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Archi-L-Mars-01", "Blend-Tri-Lava-T-Archi-R") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Mars-01", "Blend-Tri-Lava-T-Archi-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Mars-01", "Blend-Tri-Lava-T-Acid-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Mars-01", "Blend-Tri-Lava-T-Lush-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Mars-01", "Blend-Tri-Lava-T-Grass-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Mars-01", "Blend-Tri-Lava-L-Mars-B") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Mars-01", "Blend-Tri-Lava-T-Grass-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Mars-01", "Blend-Tri-Lava-T-Lush-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Mars-01", "Blend-Tri-Lava-T-Desert-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Mars-01", "Blend-Tri-Lava-T-Acid-L-Mars") < 0
        && transitionVariation("Blend-Tri-Archi-T-Mars-L-01", "Blend-Tri-Archi-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Mars-L-01", "Blend-Tri-Archi-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Mars-L-01", "Blend-Tri-Archi-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Archi-L-01", "Blend-Tri-Mars-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Archi-L-01", "Blend-Tri-Mars-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Archi-L-01", "Blend-Tri-Mars-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Archi-L-01", "Blend-Tri-Mars-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Mars-01", "Blend-Tri-Lava-T-Archi-L-Mars") == 1,
        "the Archipelago Mars set's three-way pieces are not taken for the other Archipelago or Mars sets");

    // Crystal Base-85, Mars Base-85 and Lava Base-86 share a cell. Crystal filling a
    // side names Mars; Mars filling a side names Crystal; Lava filling a side names
    // Crystal and ends in -Mars, so none matches the Crystal Archipelago lava piece,
    // the Ice Mars piece, or the Green Mars piece.
    const BrushGraph lavaCrystalMars(std::vector<int>{85, 85, 86}, {"Crystal", "Mars", "Lava"});
    expect(lavaCrystalMars.style(0, 1) == TransitionStyle::WorldBlend && lavaCrystalMars.style(0, 2) == TransitionStyle::WorldBlend
        && lavaCrystalMars.style(1, 2) == TransitionStyle::WorldBlend,
        "Crystal, Mars and Lava each join the other two");
    expect(brushPieceName(lavaCrystalMars, {0, 0, 1, 2}) == "Blend-Tri-Crystal-T-Mars-L"
        && brushPieceName(lavaCrystalMars, {1, 1, 0, 2}) == "Blend-Tri-Mars-T-Crystal-L"
        && brushPieceName(lavaCrystalMars, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Crystal-L-Mars"
        && brushPieceName(lavaCrystalMars, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Crystal-T-Mars"
        && brushPieceName(lavaCrystalMars, {0, 1, 2, 0}).empty(),
        "Crystal, Mars and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Crystal-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Lush-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Grass-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Ice-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-L-Mars-B") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Grass-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Lush-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Desert-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Acid-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Archi-L-Mars") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Mars-L-01", "Blend-Tri-Crystal-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Mars-L-01", "Blend-Tri-Crystal-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Mars-L-01", "Blend-Tri-Crystal-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Mars-L-01", "Blend-Tri-Crystal-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Mars-L-01", "Blend-Tri-Crystal-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Mars-L-01", "Blend-Tri-Crystal-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Crystal-L-01", "Blend-Tri-Mars-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Crystal-L-01", "Blend-Tri-Mars-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Crystal-L-01", "Blend-Tri-Mars-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Crystal-L-01", "Blend-Tri-Mars-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Mars-T-Crystal-L-01", "Blend-Tri-Mars-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Mars-01", "Blend-Tri-Lava-T-Crystal-L-Mars") == 1,
        "the Crystal Mars set's three-way pieces are not taken for the other Crystal or Mars sets");

    // GreenWorld Base-85, Metal Base-85 and Lava Base-86 share a cell. GreenWorld
    // filling a side names Metal; Metal filling a side names Grass; Lava filling a
    // side names Grass and ends in -Metal, so none matches the Ice GreenWorld lava
    // piece, the Green Mars piece, or the Green Crystal piece.
    const BrushGraph lavaGreenMetal(std::vector<int>{85, 85, 86}, {"Green", "Metal", "Lava"});
    expect(lavaGreenMetal.style(0, 1) == TransitionStyle::WorldBlend && lavaGreenMetal.style(0, 2) == TransitionStyle::WorldBlend
        && lavaGreenMetal.style(1, 2) == TransitionStyle::WorldBlend,
        "GreenWorld, Metal and Lava each join the other two");
    expect(brushPieceName(lavaGreenMetal, {0, 0, 1, 2}) == "Blend-Tri-Grass-T-Metal-L"
        && brushPieceName(lavaGreenMetal, {1, 1, 0, 2}) == "Blend-Tri-Metal-T-Grass-L"
        && brushPieceName(lavaGreenMetal, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Grass-L-Metal"
        && brushPieceName(lavaGreenMetal, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Grass-T-Metal"
        && brushPieceName(lavaGreenMetal, {0, 1, 2, 0}).empty(),
        "GreenWorld, Metal and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Grass-L-Metal-01", "Blend-Tri-Lava-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Metal-01", "Blend-Tri-Lava-B-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Archi") < 0
        && transitionVariation("Blend-Tri-Grass-T-Metal-L-01", "Blend-Tri-Grass-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Metal-L-01", "Blend-Tri-Grass-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Metal-L-01", "Blend-Tri-Grass-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Metal-L-01", "Blend-Tri-Grass-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Metal-L-01", "Blend-Tri-Grass-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Grass-T-Metal-L-01", "Blend-Tri-Grass-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Grass-L-01", "Blend-Tri-Grass-T-Metal-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Grass-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Metal") == 1,
        "the GreenWorld Metal set's three-way pieces are not taken for the other GreenWorld sets");

    // Desert Base-80, Metal Base-85 and Lava Base-86 share a cell. Desert filling a
    // side names Metal; Metal filling a side names Desert; Lava filling a side
    // names Desert and ends in -Metal, so none matches the Acid Desert lava piece,
    // the Green Metal lava piece, or the Desert Mars piece.
    const BrushGraph lavaDesertMetal(std::vector<int>{80, 85, 86}, {"Desert", "Metal", "Lava"});
    expect(lavaDesertMetal.style(0, 1) == TransitionStyle::WorldBlend && lavaDesertMetal.style(0, 2) == TransitionStyle::WorldBlend
        && lavaDesertMetal.style(1, 2) == TransitionStyle::WorldBlend,
        "Desert, Metal and Lava each join the other two");
    expect(brushPieceName(lavaDesertMetal, {0, 0, 1, 2}) == "Blend-Tri-Desert-T-Metal-L"
        && brushPieceName(lavaDesertMetal, {1, 1, 0, 2}) == "Blend-Tri-Metal-T-Desert-L"
        && brushPieceName(lavaDesertMetal, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Desert-L-Metal"
        && brushPieceName(lavaDesertMetal, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Desert-T-Metal"
        && brushPieceName(lavaDesertMetal, {0, 1, 2, 0}).empty(),
        "Desert, Metal and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Desert-L-Metal-01", "Blend-Tri-Lava-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Metal-01", "Blend-Tri-Lava-T-Desert-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Metal-01", "Blend-Tri-Lava-T-Crystal-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Metal-01", "Blend-Tri-Lava-T-Archi-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Metal-01", "Blend-Tri-Lava-T-Ice-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Metal") < 0
        && transitionVariation("Blend-Tri-Desert-T-Metal-L-01", "Blend-Tri-Desert-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Metal-L-01", "Blend-Tri-Desert-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Metal-L-01", "Blend-Tri-Desert-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Metal-L-01", "Blend-Tri-Desert-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Metal-L-01", "Blend-Tri-Desert-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Metal-L-01", "Blend-Tri-Desert-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Desert-T-Metal-L-01", "Blend-Tri-Desert-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Desert-L-01", "Blend-Tri-Metal-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Desert-L-Metal-01", "Blend-Tri-Lava-T-Desert-L-Metal") == 1,
        "the Desert Metal set's three-way pieces are not taken for the other Desert or Metal sets");

    // Archipelago Base-78, Metal Base-85 and Lava Base-86 share a cell. Archipelago
    // filling a side names Metal; Metal filling a side names Archipelago; Lava filling
    // a side names Archipelago and ends in -Metal, so none matches the Ice
    // Archipelago lava piece, the Green Metal lava piece, or the Archipelago Mars piece.
    const BrushGraph lavaArchiMetal(std::vector<int>{78, 85, 86}, {"Archi", "Metal", "Lava"});
    expect(lavaArchiMetal.style(0, 1) == TransitionStyle::WorldBlend && lavaArchiMetal.style(0, 2) == TransitionStyle::WorldBlend
        && lavaArchiMetal.style(1, 2) == TransitionStyle::WorldBlend,
        "Archipelago, Metal and Lava each join the other two");
    expect(brushPieceName(lavaArchiMetal, {0, 0, 1, 2}) == "Blend-Tri-Archi-T-Metal-L"
        && brushPieceName(lavaArchiMetal, {1, 1, 0, 2}) == "Blend-Tri-Metal-T-Archi-L"
        && brushPieceName(lavaArchiMetal, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Archi-L-Metal"
        && brushPieceName(lavaArchiMetal, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Archi-T-Metal"
        && brushPieceName(lavaArchiMetal, {0, 1, 2, 0}).empty(),
        "Archipelago, Metal and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Archi-L-Metal-01", "Blend-Tri-Lava-T-Archi-R") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Metal-01", "Blend-Tri-Lava-T-Archi-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Metal-01", "Blend-Tri-Lava-T-Archi-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Metal-01", "Blend-Tri-Lava-T-Acid-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Metal-01", "Blend-Tri-Lava-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Metal-01", "Blend-Tri-Lava-T-Desert-L-Metal") < 0
        && transitionVariation("Blend-Tri-Archi-T-Metal-L-01", "Blend-Tri-Archi-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Metal-L-01", "Blend-Tri-Archi-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Metal-L-01", "Blend-Tri-Archi-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Metal-L-01", "Blend-Tri-Archi-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Archi-T-Metal-L-01", "Blend-Tri-Archi-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Archi-L-01", "Blend-Tri-Metal-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Archi-L-01", "Blend-Tri-Metal-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Archi-L-Metal-01", "Blend-Tri-Lava-T-Archi-L-Metal") == 1,
        "the Archipelago Metal set's three-way pieces are not taken for the other Archipelago or Metal sets");

    // Lush Base-77, Metal Base-85 and Lava Base-86 share a cell. Lush filling a
    // side names Metal; Metal filling a side names Lush; Lava filling a side
    // names Lush and ends in -Metal, so none matches the Lush GreenWorld lava
    // piece, the Lush Mars piece, or the Green Metal lava piece.
    const BrushGraph lavaLushMetal(std::vector<int>{77, 85, 86}, {"Lush", "Metal", "Lava"});
    expect(lavaLushMetal.style(0, 1) == TransitionStyle::WorldBlend && lavaLushMetal.style(0, 2) == TransitionStyle::WorldBlend
        && lavaLushMetal.style(1, 2) == TransitionStyle::WorldBlend,
        "Lush, Metal and Lava each join the other two");
    expect(brushPieceName(lavaLushMetal, {0, 0, 1, 2}) == "Blend-Tri-Lush-T-Metal-L"
        && brushPieceName(lavaLushMetal, {1, 1, 0, 2}) == "Blend-Tri-Metal-T-Lush-L"
        && brushPieceName(lavaLushMetal, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Lush-L-Metal"
        && brushPieceName(lavaLushMetal, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Lush-T-Metal"
        && brushPieceName(lavaLushMetal, {0, 1, 2, 0}).empty(),
        "Lush, Metal and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Lush-R") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Acid") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Ice-L-Lush") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Desert-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Archi-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lush-T-Metal-L-01", "Blend-Tri-Lush-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Metal-L-01", "Blend-Tri-Lush-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Metal-L-01", "Blend-Tri-Lush-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Metal-L-01", "Blend-Tri-Lush-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lush-T-Metal-L-01", "Blend-Tri-Lush-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Lush-L-01", "Blend-Tri-Metal-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Lush-L-01", "Blend-Tri-Metal-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Lush-L-01", "Blend-Tri-Metal-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Lush-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Metal") == 1,
        "the Lush Metal set's three-way pieces are not taken for the other Lush or Metal sets");

    // Ice Base-85, Metal Base-85 and Lava Base-86 share a cell. Ice filling a
    // side names Metal; Metal filling a side names Ice; Lava filling a side
    // names Ice and ends in -Metal, so none matches the Ice Lush lava piece,
    // the Ice Crystal lava piece, or the Lush Metal lava piece.
    const BrushGraph lavaIceMetal(std::vector<int>{85, 85, 86}, {"Ice", "Metal", "Lava"});
    expect(lavaIceMetal.style(0, 1) == TransitionStyle::WorldBlend && lavaIceMetal.style(0, 2) == TransitionStyle::WorldBlend
        && lavaIceMetal.style(1, 2) == TransitionStyle::WorldBlend,
        "Ice, Metal and Lava each join the other two");
    expect(brushPieceName(lavaIceMetal, {0, 0, 1, 2}) == "Blend-Tri-Ice-T-Metal-L"
        && brushPieceName(lavaIceMetal, {1, 1, 0, 2}) == "Blend-Tri-Metal-T-Ice-L"
        && brushPieceName(lavaIceMetal, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Ice-L-Metal"
        && brushPieceName(lavaIceMetal, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Ice-T-Metal"
        && brushPieceName(lavaIceMetal, {0, 1, 2, 0}).empty(),
        "Ice, Metal and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Ice-L-Lush") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Ice-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Ice-L-Acid") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Ice-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Desert-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Archi-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Metal") < 0
        && transitionVariation("Blend-Tri-Ice-T-Metal-L-01", "Blend-Tri-Ice-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Metal-L-01", "Blend-Tri-Ice-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Metal-L-01", "Blend-Tri-Ice-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Metal-L-01", "Blend-Tri-Ice-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Metal-L-01", "Blend-Tri-Ice-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Metal-L-01", "Blend-Tri-Ice-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Ice-T-Metal-L-01", "Blend-Tri-Ice-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Ice-L-01", "Blend-Tri-Metal-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Ice-L-01", "Blend-Tri-Metal-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Ice-L-01", "Blend-Tri-Metal-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Ice-L-01", "Blend-Tri-Metal-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Ice-L-Metal-01", "Blend-Tri-Lava-T-Ice-L-Metal") == 1,
        "the Ice Metal set's three-way pieces are not taken for the other Ice or Metal sets");

    // Acid Base-85, Metal Base-85 and Lava Base-86 share a cell. Acid filling a
    // side names Metal; Metal filling a side names Acid; Lava filling a side
    // names Acid and ends in -Metal, so none matches the Acid Crystal lava
    // piece, the Acid Mars lava piece, or the Ice Metal lava piece.
    const BrushGraph lavaAcidMetal(std::vector<int>{85, 85, 86}, {"Acid", "Metal", "Lava"});
    expect(lavaAcidMetal.style(0, 1) == TransitionStyle::WorldBlend && lavaAcidMetal.style(0, 2) == TransitionStyle::WorldBlend
        && lavaAcidMetal.style(1, 2) == TransitionStyle::WorldBlend,
        "Acid, Metal and Lava each join the other two");
    expect(brushPieceName(lavaAcidMetal, {0, 0, 1, 2}) == "Blend-Tri-Acid-T-Metal-L"
        && brushPieceName(lavaAcidMetal, {1, 1, 0, 2}) == "Blend-Tri-Metal-T-Acid-L"
        && brushPieceName(lavaAcidMetal, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Acid-L-Metal"
        && brushPieceName(lavaAcidMetal, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Acid-T-Metal"
        && brushPieceName(lavaAcidMetal, {0, 1, 2, 0}).empty(),
        "Acid, Metal and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Acid-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Acid-L-Archi") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Acid") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Ice-L-Acid") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Desert-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Archi-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Ice-L-Metal") < 0
        && transitionVariation("Blend-Tri-Acid-T-Metal-L-01", "Blend-Tri-Acid-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Metal-L-01", "Blend-Tri-Acid-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Metal-L-01", "Blend-Tri-Acid-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Metal-L-01", "Blend-Tri-Acid-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Metal-L-01", "Blend-Tri-Acid-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Metal-L-01", "Blend-Tri-Acid-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Acid-T-Metal-L-01", "Blend-Tri-Acid-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Acid-L-01", "Blend-Tri-Metal-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Acid-L-01", "Blend-Tri-Metal-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Acid-L-01", "Blend-Tri-Metal-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Acid-L-01", "Blend-Tri-Metal-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Acid-L-01", "Blend-Tri-Metal-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Acid-L-Metal-01", "Blend-Tri-Lava-T-Acid-L-Metal") == 1,
        "the Acid Metal set's three-way pieces are not taken for the other Acid or Metal sets");

    // Crystal Base-85, Metal Base-85 and Lava Base-86 share a cell. Crystal filling a
    // side names Metal; Metal filling a side names Crystal; Lava filling a side
    // names Crystal and ends in -Metal, so none matches the Crystal Archipelago
    // lava piece, the Crystal Mars lava piece, or the Acid Metal lava piece.
    const BrushGraph lavaCrystalMetal(std::vector<int>{85, 85, 86}, {"Crystal", "Metal", "Lava"});
    expect(lavaCrystalMetal.style(0, 1) == TransitionStyle::WorldBlend && lavaCrystalMetal.style(0, 2) == TransitionStyle::WorldBlend
        && lavaCrystalMetal.style(1, 2) == TransitionStyle::WorldBlend,
        "Crystal, Metal and Lava each join the other two");
    expect(brushPieceName(lavaCrystalMetal, {0, 0, 1, 2}) == "Blend-Tri-Crystal-T-Metal-L"
        && brushPieceName(lavaCrystalMetal, {1, 1, 0, 2}) == "Blend-Tri-Metal-T-Crystal-L"
        && brushPieceName(lavaCrystalMetal, {2, 2, 0, 1}) == "Blend-Tri-Lava-T-Crystal-L-Metal"
        && brushPieceName(lavaCrystalMetal, {0, 2, 1, 2}) == "Blend-Tri-Lava-R-Crystal-T-Metal"
        && brushPieceName(lavaCrystalMetal, {0, 1, 2, 0}).empty(),
        "Crystal, Metal and Lava three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Crystal-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Crystal-L-Mars") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Crystal-L-Desert") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Ice-L-Crystal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Grass-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Desert-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Archi-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Lush-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Ice-L-Metal") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Acid-L-Metal") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Metal-L-01", "Blend-Tri-Crystal-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Metal-L-01", "Blend-Tri-Crystal-T-Mars-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Metal-L-01", "Blend-Tri-Crystal-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Metal-L-01", "Blend-Tri-Crystal-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Metal-L-01", "Blend-Tri-Crystal-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Metal-L-01", "Blend-Tri-Crystal-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Crystal-T-Metal-L-01", "Blend-Tri-Crystal-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Crystal-L-01", "Blend-Tri-Metal-T-Grass-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Crystal-L-01", "Blend-Tri-Metal-T-Desert-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Crystal-L-01", "Blend-Tri-Metal-T-Archi-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Crystal-L-01", "Blend-Tri-Metal-T-Lush-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Crystal-L-01", "Blend-Tri-Metal-T-Ice-L") < 0
        && transitionVariation("Blend-Tri-Metal-T-Crystal-L-01", "Blend-Tri-Metal-T-Acid-L") < 0
        && transitionVariation("Blend-Tri-Lava-T-Crystal-L-Metal-01", "Blend-Tri-Lava-T-Crystal-L-Metal") == 1,
        "the Crystal Metal set's three-way pieces are not taken for the other Crystal or Metal sets");

    // GreenWorld, Ice and Lush share a cell. Every name ends in the land it does not otherwise give.
    const BrushGraph greenIceLush(std::vector<int>{77, 85, 85}, {"Lush", "Green", "Ice"});
    expect(brushPieceName(greenIceLush, {2, 2, 1, 0}) == "Blend-Tri-Ice-T-Grass-L-Lush" && brushPieceName(greenIceLush, {1, 1, 0, 2}) == "Blend-Tri-Grass-T-Ice-R-Lush"
        && brushPieceName(greenIceLush, {0, 1, 0, 2}) == "Blend-Tri-Lush-L-Grass-T-Ice" && brushPieceName(greenIceLush, {0, 1, 2, 0}).empty(),
        "GreenWorld, Ice and Lush three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Lush-T-Grass-L-Ice-01", "Blend-Tri-Lush-T-Grass-L") < 0 && transitionVariation("Blend-Tri-Ice-T-Grass-L-Lush-01", "Blend-Tri-Ice-T-Grass-L") < 0,
        "the GreenWorld, Ice and Lush pieces are not taken for the Lava sets' pieces");

    // GreenWorld, Mars and Lush use the same names with Mars in place of Ice.
    const BrushGraph greenMarsLush(std::vector<int>{77, 85, 85}, {"Lush", "Green", "Mars"});
    expect(brushPieceName(greenMarsLush, {2, 2, 1, 0}) == "Blend-Tri-Mars-T-Grass-L-Lush" && brushPieceName(greenMarsLush, {1, 1, 0, 2}) == "Blend-Tri-Grass-T-Mars-R-Lush"
        && brushPieceName(greenMarsLush, {0, 1, 0, 2}) == "Blend-Tri-Lush-L-Grass-T-Mars" && brushPieceName(greenMarsLush, {0, 1, 2, 0}).empty(),
        "GreenWorld, Mars and Lush three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Mars-T-Grass-L-Lush-01", "Blend-Tri-Mars-T-Grass-L") < 0,
        "the GreenWorld, Mars and Lush pieces are not taken for the GreenWorld, Mars and Lava pieces");

    // GreenWorld, Ice and Mars use the same names with Mars in place of Lush.
    const BrushGraph greenIceMars(std::vector<int>{85, 85, 85}, {"Green", "Ice", "Mars"});
    expect(brushPieceName(greenIceMars, {1, 1, 0, 2}) == "Blend-Tri-Ice-T-Grass-L-Mars" && brushPieceName(greenIceMars, {0, 0, 2, 1}) == "Blend-Tri-Grass-T-Ice-R-Mars"
        && brushPieceName(greenIceMars, {2, 0, 2, 1}) == "Blend-Tri-Mars-L-Grass-T-Ice" && brushPieceName(greenIceMars, {2, 0, 1, 2}).empty(),
        "GreenWorld, Ice and Mars three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Mars-T-Grass-L-Ice-01", "Blend-Tri-Mars-T-Grass-L") < 0 && transitionVariation("Blend-Tri-Ice-T-Grass-L-Mars-01", "Blend-Tri-Ice-T-Grass-L") < 0,
        "the GreenWorld, Ice and Mars pieces are not taken for the Lava sets' pieces");

    // GreenWorld, Metal and Lush use the same names with Metal in place of Ice.
    const BrushGraph greenMetalLush(std::vector<int>{77, 85, 85}, {"Lush", "Green", "Metal"});
    expect(brushPieceName(greenMetalLush, {2, 2, 1, 0}) == "Blend-Tri-Metal-T-Grass-L-Lush" && brushPieceName(greenMetalLush, {1, 1, 0, 2}) == "Blend-Tri-Grass-T-Metal-R-Lush"
        && brushPieceName(greenMetalLush, {0, 1, 0, 2}) == "Blend-Tri-Lush-L-Grass-T-Metal" && brushPieceName(greenMetalLush, {0, 1, 2, 0}).empty(),
        "GreenWorld, Metal and Lush three-way pieces, and no piece without a filled side");

    // Archipelago, GreenWorld and Lush use the same names with Archipelago in place of Ice.
    const BrushGraph archiGreenLush(std::vector<int>{77, 78, 85}, {"Lush", "Archi", "Green"});
    expect(brushPieceName(archiGreenLush, {1, 1, 2, 0}) == "Blend-Tri-Archi-T-Grass-L-Lush" && brushPieceName(archiGreenLush, {2, 2, 0, 1}) == "Blend-Tri-Grass-T-Archi-R-Lush"
        && brushPieceName(archiGreenLush, {0, 2, 0, 1}) == "Blend-Tri-Lush-L-Grass-T-Archi" && brushPieceName(archiGreenLush, {0, 2, 1, 0}).empty(),
        "Archipelago, GreenWorld and Lush three-way pieces, and no piece without a filled side");

    // Archipelago, GreenWorld and Mars use the same names with Mars in place of Lush.
    const BrushGraph archiGreenMars(std::vector<int>{78, 85, 85}, {"Archi", "Green", "Mars"});
    expect(brushPieceName(archiGreenMars, {0, 0, 1, 2}) == "Blend-Tri-Archi-T-Grass-L-Mars" && brushPieceName(archiGreenMars, {1, 1, 2, 0}) == "Blend-Tri-Grass-T-Archi-R-Mars"
        && brushPieceName(archiGreenMars, {2, 1, 2, 0}) == "Blend-Tri-Mars-L-Grass-T-Archi" && brushPieceName(archiGreenMars, {2, 1, 0, 2}).empty(),
        "Archipelago, GreenWorld and Mars three-way pieces, and no piece without a filled side");

    // Desert, GreenWorld and Lush use the same names with Desert in place of Ice.
    const BrushGraph desertGreenLush(std::vector<int>{77, 80, 85}, {"Lush", "Desert", "Green"});
    expect(brushPieceName(desertGreenLush, {1, 1, 2, 0}) == "Blend-Tri-Desert-T-Grass-L-Lush" && brushPieceName(desertGreenLush, {2, 2, 0, 1}) == "Blend-Tri-Grass-T-Desert-R-Lush"
        && brushPieceName(desertGreenLush, {0, 2, 0, 1}) == "Blend-Tri-Lush-L-Grass-T-Desert" && brushPieceName(desertGreenLush, {0, 2, 1, 0}).empty(),
        "Desert, GreenWorld and Lush three-way pieces, and no piece without a filled side");

    // Crystal, GreenWorld and Lush use the same names with Crystal in place of Ice.
    const BrushGraph crystalGreenLush(std::vector<int>{77, 85, 85}, {"Lush", "Green", "Crystal"});
    expect(brushPieceName(crystalGreenLush, {2, 2, 1, 0}) == "Blend-Tri-Crystal-T-Grass-L-Lush" && brushPieceName(crystalGreenLush, {1, 1, 0, 2}) == "Blend-Tri-Grass-T-Crystal-R-Lush"
        && brushPieceName(crystalGreenLush, {0, 1, 0, 2}) == "Blend-Tri-Lush-L-Grass-T-Crystal" && brushPieceName(crystalGreenLush, {0, 1, 2, 0}).empty(),
        "Crystal, GreenWorld and Lush three-way pieces, and no piece without a filled side");

    // Archipelago, Desert and GreenWorld use the same names with Desert in place of Lush.
    const BrushGraph archiDesertGreen(std::vector<int>{78, 80, 85}, {"Archi", "Desert", "Green"});
    expect(brushPieceName(archiDesertGreen, {0, 0, 2, 1}) == "Blend-Tri-Archi-T-Grass-L-Desert" && brushPieceName(archiDesertGreen, {2, 2, 1, 0}) == "Blend-Tri-Grass-T-Archi-R-Desert"
        && brushPieceName(archiDesertGreen, {1, 2, 1, 0}) == "Blend-Tri-Desert-L-Grass-T-Archi" && brushPieceName(archiDesertGreen, {1, 2, 0, 1}).empty(),
        "Archipelago, Desert and GreenWorld three-way pieces, and no piece without a filled side");

    // Acid, Archipelago and GreenWorld use the same names with Acid in place of Lush.
    const BrushGraph acidArchiGreen(std::vector<int>{78, 85, 85}, {"Archi", "Acid", "Green"});
    expect(brushPieceName(acidArchiGreen, {0, 0, 2, 1}) == "Blend-Tri-Archi-T-Grass-L-Acid" && brushPieceName(acidArchiGreen, {2, 2, 1, 0}) == "Blend-Tri-Grass-T-Archi-R-Acid"
        && brushPieceName(acidArchiGreen, {1, 2, 1, 0}) == "Blend-Tri-Acid-L-Grass-T-Archi" && brushPieceName(acidArchiGreen, {1, 2, 0, 1}).empty(),
        "Acid, Archipelago and GreenWorld three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Acid-T-Grass-L-Archi-01", "Blend-Tri-Acid-T-Grass-L") < 0,
        "the Acid, Archipelago and GreenWorld pieces are not taken for the Acid, GreenWorld and Lava pieces");

    // Archipelago, Crystal and GreenWorld use the same names with Crystal in place of Lush.
    const BrushGraph archiCrystalGreen(std::vector<int>{78, 85, 85}, {"Archi", "Crystal", "Green"});
    expect(brushPieceName(archiCrystalGreen, {0, 0, 2, 1}) == "Blend-Tri-Archi-T-Grass-L-Crystal" && brushPieceName(archiCrystalGreen, {2, 2, 1, 0}) == "Blend-Tri-Grass-T-Archi-R-Crystal"
        && brushPieceName(archiCrystalGreen, {1, 2, 1, 0}) == "Blend-Tri-Crystal-L-Grass-T-Archi" && brushPieceName(archiCrystalGreen, {1, 2, 0, 1}).empty(),
        "Archipelago, Crystal and GreenWorld three-way pieces, and no piece without a filled side");

    // Archipelago, GreenWorld and Metal use the same names with Metal in place of Lush.
    const BrushGraph archiGreenMetal(std::vector<int>{78, 85, 85}, {"Archi", "Metal", "Green"});
    expect(brushPieceName(archiGreenMetal, {0, 0, 2, 1}) == "Blend-Tri-Archi-T-Grass-L-Metal" && brushPieceName(archiGreenMetal, {2, 2, 1, 0}) == "Blend-Tri-Grass-T-Archi-R-Metal"
        && brushPieceName(archiGreenMetal, {1, 2, 1, 0}) == "Blend-Tri-Metal-L-Grass-T-Archi" && brushPieceName(archiGreenMetal, {1, 2, 0, 1}).empty(),
        "Archipelago, GreenWorld and Metal three-way pieces, and no piece without a filled side");

    // Archipelago, GreenWorld and Ice use the same names with Ice in place of Lush.
    const BrushGraph archiGreenIce(std::vector<int>{78, 85, 85}, {"Archi", "Ice", "Green"});
    expect(brushPieceName(archiGreenIce, {0, 0, 2, 1}) == "Blend-Tri-Archi-T-Grass-L-Ice" && brushPieceName(archiGreenIce, {2, 2, 1, 0}) == "Blend-Tri-Grass-T-Archi-R-Ice"
        && brushPieceName(archiGreenIce, {1, 2, 1, 0}) == "Blend-Tri-Ice-L-Grass-T-Archi" && brushPieceName(archiGreenIce, {1, 2, 0, 1}).empty(),
        "Archipelago, GreenWorld and Ice three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Ice-T-Grass-L-Archi-01", "Blend-Tri-Ice-T-Grass-L") < 0,
        "the Archipelago, GreenWorld and Ice pieces are not taken for the Ice, GreenWorld and Lava pieces");

    // GreenWorld, Mars and Metal use the same names with Mars in place of Ice and Metal in place of Lush.
    const BrushGraph greenMarsMetal(std::vector<int>{85, 85, 85}, {"Green", "Mars", "Metal"});
    expect(brushPieceName(greenMarsMetal, {1, 1, 0, 2}) == "Blend-Tri-Mars-T-Grass-L-Metal" && brushPieceName(greenMarsMetal, {0, 0, 2, 1}) == "Blend-Tri-Grass-T-Mars-R-Metal"
        && brushPieceName(greenMarsMetal, {2, 0, 2, 1}) == "Blend-Tri-Metal-L-Grass-T-Mars" && brushPieceName(greenMarsMetal, {2, 0, 1, 2}).empty(),
        "GreenWorld, Mars and Metal three-way pieces, and no piece without a filled side");
    expect(transitionVariation("Blend-Tri-Mars-T-Grass-L-Metal-01", "Blend-Tri-Mars-T-Grass-L") < 0,
        "the GreenWorld, Mars and Metal pieces are not taken for the GreenWorld, Mars and Lava pieces");

    // GreenWorld, Ice and Metal use the same names with Metal in place of Lush.
    const BrushGraph greenIceMetal(std::vector<int>{85, 85, 85}, {"Green", "Ice", "Metal"});
    expect(brushPieceName(greenIceMetal, {1, 1, 0, 2}) == "Blend-Tri-Ice-T-Grass-L-Metal" && brushPieceName(greenIceMetal, {0, 0, 2, 1}) == "Blend-Tri-Grass-T-Ice-R-Metal"
        && brushPieceName(greenIceMetal, {2, 0, 2, 1}) == "Blend-Tri-Metal-L-Grass-T-Ice" && brushPieceName(greenIceMetal, {2, 0, 1, 2}).empty(),
        "GreenWorld, Ice and Metal three-way pieces, and no piece without a filled side");

    // More GreenWorld three-way sets, named the same way: the second land in Ice's place and the last in Lush's.
    struct GreenTriCase { const char* second; int secondHeight; const char* last; int lastHeight; };
    for (const GreenTriCase& tri : {GreenTriCase{"Desert", 80, "Ice", 85}, GreenTriCase{"Desert", 80, "Mars", 85}, GreenTriCase{"Desert", 80, "Metal", 85}, GreenTriCase{"Ice", 85, "Crystal", 85}, GreenTriCase{"Mars", 85, "Crystal", 85}, GreenTriCase{"Metal", 85, "Crystal", 85}, GreenTriCase{"Desert", 80, "Crystal", 85}, GreenTriCase{"Acid", 85, "Lush", 77}, GreenTriCase{"Ice", 85, "Acid", 85}, GreenTriCase{"Mars", 85, "Acid", 85}, GreenTriCase{"Metal", 85, "Acid", 85}, GreenTriCase{"Crystal", 85, "Acid", 85}, GreenTriCase{"Desert", 80, "Acid", 85}}) {
        // Levels sorted by height: GreenWorld 85 sorts after lower lands and before the other 85 land.
        std::vector<std::pair<int, std::string>> order = {{tri.secondHeight, tri.second}, {85, "Green"}, {tri.lastHeight, tri.last}};
        std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<int> heights;
        std::vector<std::string> worlds;
        for (const auto& [height, world] : order) {
            heights.push_back(height);
            worlds.push_back(world);
        }
        const BrushGraph graph(heights, worlds);
        const auto levelOf = [&](const std::string& world) {
            return static_cast<int>(std::find(worlds.begin(), worlds.end(), world) - worlds.begin());
        };
        const int green = levelOf("Green");
        const int second = levelOf(tri.second);
        const int last = levelOf(tri.last);
        const std::string secondName = tri.second;
        const std::string lastName = tri.last;
        expect(brushPieceName(graph, {second, second, green, last}) == "Blend-Tri-" + secondName + "-T-Grass-L-" + lastName
                && brushPieceName(graph, {green, green, last, second}) == "Blend-Tri-Grass-T-" + secondName + "-R-" + lastName
                && brushPieceName(graph, {last, green, last, second}) == "Blend-Tri-" + lastName + "-L-Grass-T-" + secondName
                && brushPieceName(graph, {last, green, second, last}).empty(),
            "GreenWorld, " + secondName + " and " + lastName + " three-way pieces, and no piece without a filled side");
    }

    // Archipelago, Desert and Lush have no GreenWorld: Lush takes its place in the names.
    const BrushGraph archiDesertLush(std::vector<int>{77, 78, 80}, {"Lush", "Archi", "Desert"});
    expect(brushPieceName(archiDesertLush, {1, 1, 0, 2}) == "Blend-Tri-Archi-T-Lush-L-Desert" && brushPieceName(archiDesertLush, {0, 0, 2, 1}) == "Blend-Tri-Lush-T-Archi-R-Desert"
        && brushPieceName(archiDesertLush, {2, 0, 2, 1}) == "Blend-Tri-Desert-L-Lush-T-Archi" && brushPieceName(archiDesertLush, {2, 0, 1, 2}).empty(),
        "Archipelago, Desert and Lush three-way pieces, and no piece without a filled side");
    const BrushGraph archiIceLush(std::vector<int>{77, 78, 85}, {"Lush", "Archi", "Ice"});
    expect(brushPieceName(archiIceLush, {1, 1, 0, 2}) == "Blend-Tri-Archi-T-Lush-L-Ice" && brushPieceName(archiIceLush, {0, 0, 2, 1}) == "Blend-Tri-Lush-T-Archi-R-Ice"
        && brushPieceName(archiIceLush, {2, 0, 2, 1}) == "Blend-Tri-Ice-L-Lush-T-Archi" && brushPieceName(archiIceLush, {2, 0, 1, 2}).empty(),
        "Archipelago, Ice and Lush three-way pieces, and no piece without a filled side");
    const BrushGraph archiLushMars(std::vector<int>{77, 78, 85}, {"Lush", "Archi", "Mars"});
    expect(brushPieceName(archiLushMars, {1, 1, 0, 2}) == "Blend-Tri-Archi-T-Lush-L-Mars" && brushPieceName(archiLushMars, {0, 0, 2, 1}) == "Blend-Tri-Lush-T-Archi-R-Mars"
        && brushPieceName(archiLushMars, {2, 0, 2, 1}) == "Blend-Tri-Mars-L-Lush-T-Archi" && brushPieceName(archiLushMars, {2, 0, 1, 2}).empty(),
        "Archipelago, Lush and Mars three-way pieces, and no piece without a filled side");
    const BrushGraph archiLushMetal(std::vector<int>{77, 78, 85}, {"Lush", "Archi", "Metal"});
    expect(brushPieceName(archiLushMetal, {1, 1, 0, 2}) == "Blend-Tri-Archi-T-Lush-L-Metal" && brushPieceName(archiLushMetal, {0, 0, 2, 1}) == "Blend-Tri-Lush-T-Archi-R-Metal"
        && brushPieceName(archiLushMetal, {2, 0, 2, 1}) == "Blend-Tri-Metal-L-Lush-T-Archi" && brushPieceName(archiLushMetal, {2, 0, 1, 2}).empty(),
        "Archipelago, Lush and Metal three-way pieces, and no piece without a filled side");
    // Archipelago, Ice and Metal use Ice as the pivot.
    const BrushGraph archiIceMetal(std::vector<int>{78, 85, 85}, {"Archi", "Ice", "Metal"});
    expect(brushPieceName(archiIceMetal, {0, 0, 1, 2}) == "Blend-Tri-Archi-T-Ice-L-Metal" && brushPieceName(archiIceMetal, {1, 1, 2, 0}) == "Blend-Tri-Ice-T-Archi-R-Metal"
        && brushPieceName(archiIceMetal, {2, 1, 2, 0}) == "Blend-Tri-Metal-L-Ice-T-Archi" && brushPieceName(archiIceMetal, {2, 1, 0, 2}).empty(),
        "Archipelago, Ice and Metal three-way pieces, and no piece without a filled side");

    // Crystal, Desert and Ice use Desert as the pivot.
    const BrushGraph crystalDesertIce(std::vector<int>{80, 85, 85}, {"Desert", "Crystal", "Ice"});
    expect(brushPieceName(crystalDesertIce, {1, 1, 0, 2}) == "Blend-Tri-Crystal-T-Desert-L-Ice" && brushPieceName(crystalDesertIce, {0, 0, 2, 1}) == "Blend-Tri-Desert-T-Crystal-R-Ice"
        && brushPieceName(crystalDesertIce, {2, 0, 2, 1}) == "Blend-Tri-Ice-L-Desert-T-Crystal" && brushPieceName(crystalDesertIce, {2, 0, 1, 2}).empty(),
        "Crystal, Desert and Ice three-way pieces, and no piece without a filled side");
    // Acid, Crystal and Ice use Ice as the pivot.
    const BrushGraph acidCrystalIce(std::vector<int>{85, 85, 85}, {"Ice", "Crystal", "Acid"});
    expect(brushPieceName(acidCrystalIce, {1, 1, 0, 2}) == "Blend-Tri-Crystal-T-Ice-L-Acid" && brushPieceName(acidCrystalIce, {0, 0, 2, 1}) == "Blend-Tri-Ice-T-Crystal-R-Acid"
        && brushPieceName(acidCrystalIce, {2, 0, 2, 1}) == "Blend-Tri-Acid-L-Ice-T-Crystal" && brushPieceName(acidCrystalIce, {2, 0, 1, 2}).empty(),
        "Acid, Crystal and Ice three-way pieces, and no piece without a filled side");
    // A Metal tile the brush does not know by its picture is read by height against Metal's own bases.
    // Metal's levels with its partners: 0 Metal, 68 Metal, 77 Lush, 78 Archi, 80 Desert, 85 Metal,
    // 85 Green, Acid, Mars, Ice and Crystal, 86 Lava, then 139, 219 and 255 Metal.
    {
        const std::vector<int> heights = {0, 68, 77, 78, 80, 85, 85, 85, 85, 85, 85, 86, 139, 219, 255};
        const std::vector<std::size_t> metal = {0, 1, 5, 12, 13, 14};
        std::vector<std::size_t> all(heights.size());
        for (std::size_t i = 0; i < all.size(); ++i) {
            all[i] = i;
        }
        expect(nearestOwnLevel(heights, all, 90, true) == 11 && nearestOwnLevel(heights, all, 85, true) == -1,
            "among every level, plating at 90 reads as Lava Base-86 and plating at 85 ties");
        expect(nearestOwnLevel(heights, metal, 90, true) == 5 && nearestOwnLevel(heights, metal, 85, true) == 5
                && nearestOwnLevel(heights, metal, 0, true) == 0 && nearestOwnLevel(heights, metal, 69, true) == 1,
            "among Metal's own bases, unknown plating reads as Metal Base-85, water as Base-0, and the shelf as Base-68");
    }
    // A three-way piece's corners read back from its name.
    expect(threeWayCornerLands("blend-tri-acid-l-metal-b-archi-01", {"metal", "archi", "acid"}) == std::array<int, 4>{2, 1, 2, 0}
            && threeWayCornerLands("blend-tri-grass-t-ice-r-lush-01", {"grass", "ice", "lush"}) == std::array<int, 4>{0, 0, 2, 1}
            && threeWayCornerLands("blend-tri-grass-t-acid-l", {"grass", "acid", "lava"})[0] == -1
            && threeWayCornerLands("blend-archi-t-01", {"grass", "archi", "lush"})[0] == -1,
        "three-way corner lands come from the piece name");
    // More sets without GreenWorld: a pivot land in its place, a second land, and a last.
    struct TriCase { const char* pivot; int pivotHeight; const char* second; int secondHeight; const char* last; int lastHeight; };
    for (const TriCase& tri : {TriCase{"Lush", 77, "Ice", 85, "Crystal", 85}, TriCase{"Ice", 85, "Mars", 85, "Crystal", 85}, TriCase{"Ice", 85, "Metal", 85, "Crystal", 85}, TriCase{"Lush", 77, "Desert", 80, "Ice", 85}, TriCase{"Desert", 80, "Mars", 85, "Ice", 85}, TriCase{"Desert", 80, "Metal", 85, "Ice", 85}, TriCase{"Lush", 77, "Ice", 85, "Mars", 85}, TriCase{"Lush", 77, "Ice", 85, "Metal", 85}, TriCase{"Ice", 85, "Mars", 85, "Metal", 85}, TriCase{"Desert", 80, "Mars", 85, "Metal", 85}, TriCase{"Lush", 77, "Desert", 80, "Metal", 85}, TriCase{"Lush", 77, "Desert", 80, "Mars", 85}, TriCase{"Crystal", 85, "Mars", 85, "Metal", 85}, TriCase{"Lush", 77, "Crystal", 85, "Metal", 85}, TriCase{"Lush", 77, "Crystal", 85, "Mars", 85}, TriCase{"Desert", 80, "Crystal", 85, "Metal", 85}, TriCase{"Desert", 80, "Crystal", 85, "Mars", 85}, TriCase{"Lush", 77, "Desert", 80, "Crystal", 85}, TriCase{"Desert", 80, "Crystal", 85, "Acid", 85}, TriCase{"Lush", 77, "Desert", 80, "Acid", 85}, TriCase{"Desert", 80, "Mars", 85, "Acid", 85}, TriCase{"Desert", 80, "Metal", 85, "Acid", 85}, TriCase{"Lush", 77, "Crystal", 85, "Acid", 85}, TriCase{"Crystal", 85, "Mars", 85, "Acid", 85}, TriCase{"Crystal", 85, "Metal", 85, "Acid", 85}, TriCase{"Lush", 77, "Mars", 85, "Acid", 85}, TriCase{"Lush", 77, "Metal", 85, "Acid", 85}, TriCase{"Mars", 85, "Metal", 85, "Acid", 85}, TriCase{"Lush", 77, "Mars", 85, "Metal", 85}}) {
        std::vector<std::pair<int, std::string>> order = {{tri.pivotHeight, tri.pivot}, {tri.secondHeight, tri.second}, {tri.lastHeight, tri.last}};
        std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<int> heights;
        std::vector<std::string> worlds;
        for (const auto& [height, world] : order) {
            heights.push_back(height);
            worlds.push_back(world);
        }
        const BrushGraph graph(heights, worlds);
        const auto levelOf = [&](const std::string& world) {
            return static_cast<int>(std::find(worlds.begin(), worlds.end(), world) - worlds.begin());
        };
        const int pivot = levelOf(tri.pivot);
        const int second = levelOf(tri.second);
        const int last = levelOf(tri.last);
        const std::string pivotName = tri.pivot;
        const std::string secondName = tri.second;
        const std::string lastName = tri.last;
        expect(brushPieceName(graph, {second, second, pivot, last}) == "Blend-Tri-" + secondName + "-T-" + pivotName + "-L-" + lastName
                && brushPieceName(graph, {pivot, pivot, last, second}) == "Blend-Tri-" + pivotName + "-T-" + secondName + "-R-" + lastName
                && brushPieceName(graph, {last, pivot, last, second}) == "Blend-Tri-" + lastName + "-L-" + pivotName + "-T-" + secondName
                && brushPieceName(graph, {last, pivot, second, last}).empty(),
            secondName + ", " + pivotName + " and " + lastName + " three-way pieces, and no piece without a filled side");
    }
    // Acid with Ice and one more land, named the same way with Acid last.
    struct AcidTriCase { const char* pivot; int pivotHeight; const char* second; int secondHeight; };
    for (const AcidTriCase& tri : {AcidTriCase{"Ice", 85, "Desert", 80}, AcidTriCase{"Lush", 77, "Ice", 85}, AcidTriCase{"Ice", 85, "Mars", 85}, AcidTriCase{"Ice", 85, "Metal", 85}}) {
        std::vector<std::pair<int, std::string>> order = {{tri.pivotHeight, tri.pivot}, {tri.secondHeight, tri.second}, {85, "Acid"}};
        std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<int> heights;
        std::vector<std::string> worlds;
        for (const auto& [height, world] : order) {
            heights.push_back(height);
            worlds.push_back(world);
        }
        const BrushGraph graph(heights, worlds);
        const auto levelOf = [&](const std::string& world) {
            return static_cast<int>(std::find(worlds.begin(), worlds.end(), world) - worlds.begin());
        };
        const int pivot = levelOf(tri.pivot);
        const int second = levelOf(tri.second);
        const int acid = levelOf("Acid");
        const std::string pivotName = tri.pivot;
        const std::string secondName = tri.second;
        expect(brushPieceName(graph, {second, second, pivot, acid}) == "Blend-Tri-" + secondName + "-T-" + pivotName + "-L-Acid"
                && brushPieceName(graph, {pivot, pivot, acid, second}) == "Blend-Tri-" + pivotName + "-T-" + secondName + "-R-Acid"
                && brushPieceName(graph, {acid, pivot, acid, second}) == "Blend-Tri-Acid-L-" + pivotName + "-T-" + secondName
                && brushPieceName(graph, {acid, pivot, second, acid}).empty(),
            "Acid, " + pivotName + " and " + secondName + " three-way pieces, and no piece without a filled side");
    }
    // More sets with Archipelago and no GreenWorld, each with a pivot land in GreenWorld's place.
    struct PivotTriCase { const char* pivot; int pivotHeight; const char* last; int lastHeight; };
    for (const PivotTriCase& tri : {PivotTriCase{"Mars", 85, "Metal", 85}, PivotTriCase{"Crystal", 85, "Desert", 80}, PivotTriCase{"Crystal", 85, "Ice", 85}, PivotTriCase{"Lush", 77, "Crystal", 85}, PivotTriCase{"Crystal", 85, "Mars", 85}, PivotTriCase{"Crystal", 85, "Metal", 85}, PivotTriCase{"Desert", 80, "Ice", 85}, PivotTriCase{"Desert", 80, "Mars", 85}, PivotTriCase{"Desert", 80, "Metal", 85}, PivotTriCase{"Crystal", 85, "Acid", 85}, PivotTriCase{"Desert", 80, "Acid", 85}, PivotTriCase{"Ice", 85, "Acid", 85}, PivotTriCase{"Lush", 77, "Acid", 85}, PivotTriCase{"Mars", 85, "Acid", 85}, PivotTriCase{"Metal", 85, "Acid", 85}}) {
        std::vector<std::pair<int, std::string>> order = {{78, "Archi"}, {tri.pivotHeight, tri.pivot}, {tri.lastHeight, tri.last}};
        std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<int> heights;
        std::vector<std::string> worlds;
        for (const auto& [height, world] : order) {
            heights.push_back(height);
            worlds.push_back(world);
        }
        const BrushGraph graph(heights, worlds);
        const auto levelOf = [&](const std::string& world) {
            return static_cast<int>(std::find(worlds.begin(), worlds.end(), world) - worlds.begin());
        };
        const int pivot = levelOf(tri.pivot);
        const int archi = levelOf("Archi");
        const int last = levelOf(tri.last);
        const std::string pivotName = tri.pivot;
        const std::string lastName = tri.last;
        expect(brushPieceName(graph, {archi, archi, pivot, last}) == "Blend-Tri-Archi-T-" + pivotName + "-L-" + lastName
                && brushPieceName(graph, {pivot, pivot, last, archi}) == "Blend-Tri-" + pivotName + "-T-Archi-R-" + lastName
                && brushPieceName(graph, {last, pivot, last, archi}) == "Blend-Tri-" + lastName + "-L-" + pivotName + "-T-Archi"
                && brushPieceName(graph, {last, pivot, archi, last}).empty(),
            "Archipelago, " + pivotName + " and " + lastName + " three-way pieces, and no piece without a filled side");
    }

    // Ice Base-85 and Lava Base-86 meet with the Blend-IceLava pieces, which mark the ice.
    // Ice keeps its own coast and cliffs, and Lava keeps its own shore.
    const BrushGraph iceLava(std::vector<int>{0, 41, 85, 86, 170}, {"Ice", "Lava", "Ice", "Lava", "Ice"});
    expect(iceLava.style(2, 3) == TransitionStyle::WorldBlend && iceLava.style(0, 2) == TransitionStyle::Coast && iceLava.style(1, 3) == TransitionStyle::Coast
        && iceLava.style(2, 4) == TransitionStyle::Cliff && iceLava.style(0, 3) == TransitionStyle::None && iceLava.style(3, 4) == TransitionStyle::None,
        "Ice joins Lava land, and each keeps its own coast and Ice keeps its cliff");
    expect(brushPieceName(iceLava, {2, 2, 3, 3}) == "Blend-IceLava-T" && brushPieceName(iceLava, {3, 3, 3, 2}) == "Blend-IceLava-BR" && brushPieceName(iceLava, {2, 2, 2, 3}) == "Blend-IceLava-Low-BR",
        "the Ice Lava blend marks the ice");
    BrushTestLattice lavaOnIce(5, 5, 2, iceLava);
    lavaOnIce.paint(2, 2, 1, 3);
    expect(lavaOnIce.piece(2, 2) == "Base-86" && lavaOnIce.piece(2, 1) == "Blend-IceLava-T" && lavaOnIce.piece(1, 2) == "Blend-IceLava-L" && lavaOnIce.piece(1, 1) == "Blend-IceLava-Low-BR" && !lavaOnIce.steep(),
        "Lava painted on Ice is ringed by Ice Lava blend pieces");
    const BrushGraph greenShore(std::vector<int>{0, 68, 78, 85, 85, 219}, {"Green", "Green", "Archi", "Green", "Ice", "Green"});
    expect(greenShore.style(3, 4) == TransitionStyle::WorldBlend && greenShore.style(3, 5) == TransitionStyle::Cliff && greenShore.style(0, 4) == TransitionStyle::None && greenShore.style(1, 4) == TransitionStyle::None && greenShore.style(4, 2) == TransitionStyle::WorldBlend && brushPieceName(greenShore, {4, 4, 2, 2}) == "Blend-IceArchi-T" && greenShore.style(4, 5) == TransitionStyle::None && greenShore.distance(4, 5) == 2 && brushPieceName(greenShore, {3, 3, 4, 4}) == "Blend-IceGreen-B" && brushPieceName(greenShore, {3, 3, 2, 2}) == "Blend-Archi-B", "Ice keeps GreenWorld's coast, cliff, and archipelago blend, and meets Archipelago with its own");

    // Acid is Base-0 water and Base-85 land, joined by coast pieces.
    const BrushGraph acid(std::vector<int>{0, 85});
    expect(acid.style(0, 1) == TransitionStyle::Coast && acid.compatible(0, 1), "Acid joins water to Base-85 with coasts");
    BrushTestLattice acidLand(5, 5, 0, acid);
    acidLand.paint(2, 2, 1, 1);
    expect(acidLand.piece(2, 2) == "Base-85" && acidLand.piece(2, 1) == "Coast-Water-T" && acidLand.piece(1, 1) == "Coast-Land-BR" && !acidLand.steep(), "Acid land in the water uses coast pieces");

    // Lush ocean is Base-27 and the lowest ground is Base-77, joined by coast pieces.
    const BrushGraph lush(std::vector<int>{27, 77});
    expect(lush.style(0, 1) == TransitionStyle::Coast && lush.compatible(0, 1), "Lush joins Base-27 to Base-77 with coasts");
    BrushTestLattice lushLand(5, 5, 0, lush);
    lushLand.paint(2, 2, 1, 1);
    expect(lushLand.piece(2, 2) == "Base-77" && lushLand.piece(2, 1) == "Coast-Water-T" && lushLand.piece(1, 1) == "Coast-Land-BR" && !lushLand.steep(), "Lush land in the ocean uses coast pieces");
    const BrushGraph lushCliff(std::vector<int>{27, 77, 183});
    expect(lushCliff.style(1, 2) == TransitionStyle::Cliff && lushCliff.style(0, 2) == TransitionStyle::None && lushCliff.distance(0, 2) == 2, "Lush Base-183 sits on Base-77");
    BrushTestLattice lushPlateau(5, 5, 1, lushCliff);
    lushPlateau.paint(2, 2, 1, 2);
    expect(lushPlateau.piece(2, 2) == "Base-183" && lushPlateau.piece(2, 1) == "Cliff-High-B" && lushPlateau.piece(1, 1) == "Cliff-High-BR" && !lushPlateau.steep(), "Lush Base-183 meets Base-77 with cliff pieces");
    BrushTestLattice lushFromOcean(5, 5, 0, lushCliff);
    lushFromOcean.paint(2, 2, 1, 2);
    expect(lushFromOcean.piece(2, 2) == "Base-183" && lushFromOcean.piece(2, 1) == "Cliff-High-B" && lushFromOcean.piece(2, 0) == "Coast-Water-T" && !lushFromOcean.steep(), "Base-183 painted on the ocean keeps Base-77 between them");
    const BrushGraph lushTops(std::vector<int>{27, 77, 183, 255});
    expect(lushTops.style(1, 2) == TransitionStyle::Cliff && lushTops.style(1, 3) == TransitionStyle::Cliff && lushTops.style(2, 3) == TransitionStyle::None && lushTops.distance(2, 3) == 2, "Lush Base-183 and Base-255 both rise from Base-77");
    expect(brushPieceName(lushTops, {1, 1, 2, 2}) == "Cliff-183-High-B" && brushPieceName(lushTops, {1, 1, 3, 3}) == "Cliff-255-High-B", "the two Lush cliffs are named apart");
    BrushTestLattice lushPeak(5, 5, 1, lushTops);
    lushPeak.paint(2, 2, 1, 3);
    expect(lushPeak.piece(2, 2) == "Base-255" && lushPeak.piece(2, 1) == "Cliff-255-High-B" && lushPeak.piece(1, 1) == "Cliff-255-High-BR" && !lushPeak.steep(), "Lush Base-255 meets Base-77 with its own cliff pieces");
    BrushTestLattice lushPeakFromOcean(5, 5, 0, lushTops);
    lushPeakFromOcean.paint(2, 2, 1, 3);
    expect(lushPeakFromOcean.piece(2, 2) == "Base-255" && lushPeakFromOcean.piece(2, 1) == "Cliff-255-High-B" && lushPeakFromOcean.piece(2, 0) == "Coast-Water-T" && !lushPeakFromOcean.steep(), "Base-255 painted on the ocean keeps Base-77 between them");
    BrushTestLattice lushMesa(5, 5, 1, lushTops);
    lushMesa.paint(2, 2, 1, 2);
    expect(lushMesa.piece(2, 2) == "Base-183" && lushMesa.piece(2, 1) == "Cliff-183-High-B" && lushMesa.piece(1, 1) == "Cliff-183-High-BR" && !lushMesa.steep(), "Base-183 keeps Cliff-183 pieces beside Base-255");

    // Desert is Base-0 water and Base-80 land, joined by coast pieces.
    const BrushGraph desert(std::vector<int>{0, 80});
    expect(desert.style(0, 1) == TransitionStyle::Coast && desert.compatible(0, 1), "Desert joins water to Base-80 with coasts");
    BrushTestLattice desertLand(5, 5, 0, desert);
    desertLand.paint(2, 2, 1, 1);
    expect(desertLand.piece(2, 2) == "Base-80" && desertLand.piece(2, 1) == "Coast-Water-T" && desertLand.piece(1, 1) == "Coast-Land-BR" && !desertLand.steep(), "Desert land in the water uses coast pieces");
    const BrushGraph desertCliff(std::vector<int>{0, 80, 155});
    expect(desertCliff.style(1, 2) == TransitionStyle::Cliff && desertCliff.style(0, 2) == TransitionStyle::None && desertCliff.distance(0, 2) == 2, "Desert Base-155 sits on Base-80");
    BrushTestLattice desertPlateau(5, 5, 1, desertCliff);
    desertPlateau.paint(2, 2, 1, 2);
    expect(desertPlateau.piece(2, 2) == "Base-155" && desertPlateau.piece(2, 1) == "Cliff-High-B" && desertPlateau.piece(1, 1) == "Cliff-High-BR" && !desertPlateau.steep(), "Desert Base-155 meets Base-80 with cliff pieces");
    BrushTestLattice desertFromWater(5, 5, 0, desertCliff);
    desertFromWater.paint(2, 2, 1, 2);
    expect(desertFromWater.piece(2, 2) == "Base-155" && desertFromWater.piece(2, 1) == "Cliff-High-B" && desertFromWater.piece(2, 0) == "Coast-Water-T" && !desertFromWater.steep(), "Base-155 painted on water keeps Base-80 between them");
    const BrushGraph desertMesa(std::vector<int>{0, 80, 155, 230});
    expect(desertMesa.style(2, 3) == TransitionStyle::Cliff && desertMesa.style(1, 3) == TransitionStyle::None && desertMesa.distance(1, 3) == 2 && desertMesa.distance(0, 3) == 3, "Desert Base-230 sits on Base-155");
    expect(brushPieceName(desertMesa, {2, 2, 3, 3}) == "Cliff-230-High-B" && brushPieceName(desertMesa, {1, 1, 2, 2}) == "Cliff-High-B", "the upper desert cliff is named apart from the Base-155 cliff");
    BrushTestLattice desertTop(5, 5, 2, desertMesa);
    desertTop.paint(2, 2, 1, 3);
    expect(desertTop.piece(2, 2) == "Base-230" && desertTop.piece(2, 1) == "Cliff-230-High-B" && desertTop.piece(1, 1) == "Cliff-230-High-BR" && !desertTop.steep(), "Desert Base-230 meets Base-155 with its own cliff pieces");
    BrushTestLattice desertTopOnLand(5, 5, 1, desertMesa);
    desertTopOnLand.paint(2, 2, 1, 3);
    expect(desertTopOnLand.piece(2, 2) == "Base-230" && desertTopOnLand.piece(2, 1) == "Cliff-230-High-B" && desertTopOnLand.piece(2, 0) == "Cliff-High-B" && !desertTopOnLand.steep(), "Base-230 painted on Base-80 keeps Base-155 between them");

    // Base-68 meets Base-80 with shallow coasts. Base-0 still meets Base-68 with
    // the shallow-deep pieces, and the ocean coast stays on Base-80.
    const BrushGraph desertShore(std::vector<int>{0, 68, 80, 155, 230});
    expect(desertShore.style(1, 2) == TransitionStyle::ShallowCoast && desertShore.style(0, 2) == TransitionStyle::Coast && desertShore.style(0, 1) == TransitionStyle::ShallowDeep && desertShore.distance(0, 1) == 1, "Desert Base-68 joins Base-80 with a shallow coast and Base-0 with shallow-deep pieces");
    BrushTestLattice desertPool(5, 5, 2, desertShore);
    desertPool.paint(2, 2, 1, 1);
    expect(desertPool.piece(2, 2) == "Base-68" && desertPool.piece(2, 1) == "ShallowCoast-Water-B" && desertPool.piece(1, 1) == "ShallowCoast-Water-BR" && !desertPool.steep(), "Desert shallow water meets Base-80 with shallow coast pieces");
    BrushTestLattice desertStillCoast(5, 5, 0, desertShore);
    desertStillCoast.paint(2, 2, 1, 2);
    expect(desertStillCoast.piece(2, 2) == "Base-80" && desertStillCoast.piece(2, 1) == "Coast-Water-T" && desertStillCoast.piece(1, 1) == "Coast-Land-BR" && !desertStillCoast.steep(), "Base-80 painted on water keeps the ocean coast");
    BrushTestLattice desertPoolOnWater(5, 5, 0, desertShore);
    desertPoolOnWater.paint(2, 2, 1, 1);
    expect(desertPoolOnWater.piece(2, 2) == "Base-68" && desertPoolOnWater.piece(2, 1) == "ShallowDeep-Shallow-B" && desertPoolOnWater.piece(1, 1) == "ShallowDeep-Shallow-BR" && !desertPoolOnWater.steep(), "Base-68 painted on water meets it with ShallowDeep pieces");
    expect(brushPieceName(desertShore, {2, 1, 0, 0}) == "DSL-Land-TL-Shallow-TR-Water-B", "Desert corners on 80, 68 and 0 pick a CoastDSL section");
    BrushTestLattice desertMixed(9, 9, 2, desertShore);
    desertMixed.paint(3, 3, 1, 1);
    desertMixed.paint(4, 3, 1, 0);
    bool desertDsl = false;
    std::string desertDslOutside;
    const auto desertDslKnown = [](const std::string& name) {
        const char* known[] = {
            "DSL-Land-L-Shallow-BR-Water-TR", "DSL-Land-L-Shallow-TR-Water-BR", "DSL-Land-R-Shallow-BL-Water-TL", "DSL-Land-R-Shallow-TL-Water-BL",
            "DSL-Land-T-Shallow-BR-Water-BL", "DSL-Land-T-Shallow-BL-Water-BR", "DSL-Land-B-Shallow-TR-Water-TL", "DSL-Land-B-Shallow-TL-Water-TR",
            "DSL-Land-BR-Shallow-TR-Water-L", "DSL-Land-BR-Shallow-BL-Water-T",
            "DSL-Land-BL-Shallow-TL-Water-R", "DSL-Land-BL-Shallow-BR-Water-T",
            "DSL-Land-TL-Shallow-BL-Water-R", "DSL-Land-TL-Shallow-TR-Water-B",
            "DSL-Land-TR-Shallow-BR-Water-L", "DSL-Land-TR-Shallow-TL-Water-B"};
        for (const char* piece : known) {
            if (name == piece) {
                return true;
            }
        }
        return false;
    };
    for (int cy = 0; cy < 9; ++cy) {
        for (int cx = 0; cx < 9; ++cx) {
            const std::string name = desertMixed.piece(cx, cy);
            if (name.rfind("DSL-", 0) != 0) {
                continue;
            }
            desertDsl = true;
            if (!desertDslKnown(name)) {
                desertDslOutside = name;
            }
        }
    }
    expect(desertDsl && desertDslOutside.empty() && !desertMixed.steep(), "a Base-80 island can hold a Base-0 coast and a Base-68 coast, got " + desertDslOutside);

    // Archipelago is Base-0 water and Base-78 land, joined by the same coast shapes.
    const BrushGraph archipelago(std::vector<int>{0, 78});
    expect(archipelago.style(0, 1) == TransitionStyle::Coast && archipelago.compatible(0, 1), "Archipelago joins water to Base-78 with coasts");
    BrushTestLattice archLand(5, 5, 0, archipelago);
    archLand.paint(2, 2, 1, 1);
    expect(archLand.piece(2, 2) == "Base-78" && archLand.piece(2, 1) == "Coast-Water-T" && archLand.piece(1, 1) == "Coast-Land-BR" && !archLand.steep(), "Archipelago land in the water uses coast pieces");
    const BrushGraph archRavine(std::vector<int>{0, 78, 194});
    expect(archRavine.style(1, 2) == TransitionStyle::Cliff && archRavine.style(0, 2) == TransitionStyle::None && archRavine.distance(0, 2) == 2, "Archipelago Base-194 sits on Base-78");
    BrushTestLattice archPlateau(5, 5, 1, archRavine);
    archPlateau.paint(2, 2, 1, 2);
    expect(archPlateau.piece(2, 2) == "Base-194" && archPlateau.piece(2, 1) == "Cliff-High-B" && archPlateau.piece(1, 1) == "Cliff-High-BR" && !archPlateau.steep(), "Archipelago Base-194 meets Base-78 with cliff pieces");
    BrushTestLattice archFromWater(5, 5, 0, archRavine);
    archFromWater.paint(2, 2, 1, 2);
    expect(archFromWater.piece(2, 2) == "Base-194" && archFromWater.piece(2, 1) == "Cliff-High-B" && archFromWater.piece(2, 0) == "Coast-Water-T" && !archFromWater.steep(), "Base-194 painted on water keeps Base-78 between them");
    const BrushGraph archShelf(std::vector<int>{0, 68, 78, 194});
    expect(archShelf.style(0, 1) == TransitionStyle::ShallowDeep && archShelf.style(1, 2) == TransitionStyle::ShallowCoast && archShelf.style(0, 2) == TransitionStyle::Coast && archShelf.style(2, 3) == TransitionStyle::Cliff, "Archipelago Base-68 joins Base-0 and Base-78 and leaves the deep coast");
    expect(archShelf.distance(0, 2) == 1 && archShelf.distance(0, 3) == 2, "Base-78 stays one coast from the water when Base-68 is also a paint");
    BrushTestLattice archShallow(5, 5, 0, archShelf);
    archShallow.paint(2, 2, 1, 1);
    expect(archShallow.piece(2, 2) == "Base-68" && archShallow.piece(2, 1) == "ShallowDeep-Shallow-B" && !archShallow.steep(), "Base-68 in the water uses shallow-deep pieces");
    BrushTestLattice archShelfLand(5, 5, 1, archShelf);
    archShelfLand.paint(2, 2, 1, 2);
    expect(archShelfLand.piece(2, 2) == "Base-78" && archShelfLand.piece(2, 1) == "ShallowCoast-Water-T" && !archShelfLand.steep(), "Base-78 in Base-68 uses shallow coast pieces");
    BrushTestLattice archDeepCoast(5, 5, 0, archShelf);
    archDeepCoast.paint(2, 2, 1, 2);
    expect(archDeepCoast.piece(2, 2) == "Base-78" && archDeepCoast.piece(2, 1) == "Coast-Water-T" && archDeepCoast.piece(2, 0) == "Base-0" && !archDeepCoast.steep(), "Base-78 painted on water still uses the deep coast");
    expect(brushPieceName(archShelf, {2, 1, 0, 0}) == "DSL-Land-TL-Shallow-TR-Water-B", "Archipelago corners on 78, 68 and 0 pick a CoastDSL section");
    BrushTestLattice archMixed(9, 9, 2, archShelf);
    archMixed.paint(3, 3, 1, 1);
    archMixed.paint(4, 3, 1, 0);
    bool archDsl = false;
    for (int cy = 0; cy < 9; ++cy) {
        for (int cx = 0; cx < 9; ++cx) {
            archDsl = archDsl || archMixed.piece(cx, cy).rfind("DSL-", 0) == 0;
        }
    }
    expect(archDsl && !archMixed.steep(), "a Base-78 island can hold a Base-0 coast and a Base-68 coast");

    // GreenWorld Base-85 meets Archipelago Base-78 with blend pieces named for the
    // Archipelago side. Archipelago water still reaches its own land in one coast.
    const BrushGraph greenArchi(std::vector<int>{78, 85}, {"Archi", "Green"});
    expect(greenArchi.style(0, 1) == TransitionStyle::WorldBlend && greenArchi.compatible(0, 1), "GreenWorld Base-85 and Archipelago Base-78 join with blend pieces");
    expect(transitionPieceName(TransitionStyle::WorldBlend, kCornerTopLeft | kCornerTopRight, "Water", "Archi") == "Blend-Archi-T" && transitionPieceName(TransitionStyle::WorldBlend, kCornerAll & ~kCornerBottomRight, "Water", "Archi") == "Blend-Archi-Low-BR", "archipelago blend pieces name the archipelago side");
    BrushTestLattice archOnGreen(5, 5, 1, greenArchi);
    archOnGreen.paint(2, 2, 1, 0);
    expect(archOnGreen.piece(2, 2) == "Base-78" && archOnGreen.piece(2, 1) == "Blend-Archi-B" && archOnGreen.piece(1, 2) == "Blend-Archi-R" && archOnGreen.piece(1, 1) == "Blend-Archi-BR" && !archOnGreen.steep(), "Archipelago painted on grass is ringed by archipelago blend pieces");
    BrushTestLattice greenOnArchi(5, 5, 0, greenArchi);
    greenOnArchi.paint(2, 2, 1, 1);
    expect(greenOnArchi.piece(2, 2) == "Base-85" && greenOnArchi.piece(2, 1) == "Blend-Archi-T" && greenOnArchi.piece(1, 1) == "Blend-Archi-Low-BR" && !greenOnArchi.steep(), "grass painted on Archipelago is ringed by archipelago blend pieces");
    const BrushGraph archWithGrass(std::vector<int>{0, 68, 78, 85, 194}, {"Archi", "Archi", "Archi", "Green", "Archi"});
    expect(archWithGrass.style(0, 2) == TransitionStyle::Coast && archWithGrass.style(2, 3) == TransitionStyle::WorldBlend && archWithGrass.style(1, 3) == TransitionStyle::None && archWithGrass.distance(0, 2) == 1, "Archipelago keeps its deep coast when GreenWorld Base-85 is a paint");
    BrushTestLattice archCoastRemains(5, 5, 0, archWithGrass);
    archCoastRemains.paint(2, 2, 1, 2);
    expect(archCoastRemains.piece(2, 2) == "Base-78" && archCoastRemains.piece(2, 1) == "Coast-Water-T" && archCoastRemains.piece(2, 0) == "Base-0" && !archCoastRemains.steep(), "Archipelago land painted on its own water does not detour through grass");
    const BrushGraph grassBesideArchi(std::vector<int>{0, 78, 85, 86}, {"Green", "Archi", "Green", "Lava"});
    expect(grassBesideArchi.style(0, 1) == TransitionStyle::None && grassBesideArchi.style(0, 3) == TransitionStyle::None && grassBesideArchi.style(2, 3) == TransitionStyle::WorldBlend && grassBesideArchi.style(1, 2) == TransitionStyle::WorldBlend && grassBesideArchi.distance(0, 1) == 2, "GreenWorld water reaches Archipelago through Base-85 and still reaches Lava the same way");
    expect(brushPieceName(grassBesideArchi, {2, 2, 1, 1}) == "Blend-Archi-B" && brushPieceName(grassBesideArchi, {2, 2, 3, 3}) == "Blend-Green-T", "grass against Archipelago and grass against Lava keep their own blend pieces");
    expect(grassBesideArchi.style(1, 3) == TransitionStyle::WorldBlend && brushPieceName(grassBesideArchi, {1, 1, 3, 3}) == "Blend-ArchiLava-T", "Archipelago against Lava uses the lava blend, not the grass blend");
    const BrushGraph archiLava(std::vector<int>{78, 86}, {"Archi", "Lava"});
    BrushTestLattice lavaOnArchi(5, 5, 0, archiLava);
    lavaOnArchi.paint(2, 2, 1, 1);
    expect(lavaOnArchi.piece(2, 2) == "Base-86" && lavaOnArchi.piece(2, 1) == "Blend-ArchiLava-T" && lavaOnArchi.piece(1, 1) == "Blend-ArchiLava-Low-BR" && !lavaOnArchi.steep(), "lava painted on Archipelago is ringed by archipelago lava blend pieces");
    BrushTestLattice archiOnLava(5, 5, 1, archiLava);
    archiOnLava.paint(2, 2, 1, 0);
    expect(archiOnLava.piece(2, 2) == "Base-78" && archiOnLava.piece(2, 1) == "Blend-ArchiLava-B" && archiOnLava.piece(1, 1) == "Blend-ArchiLava-BR" && !archiOnLava.steep(), "Archipelago painted on lava is ringed by archipelago lava blend pieces");

    // Lush Base-77 meets Archipelago Base-78. The pieces name the sand side, apart from the grass blend.
    const BrushGraph bareLushArchi(std::vector<int>{77, 78});
    expect(bareLushArchi.style(0, 1) == TransitionStyle::None, "Base-77 beside Base-78 joins only when the worlds are Lush and Archipelago");
    const BrushGraph lushArchi(std::vector<int>{77, 78}, {"Lush", "Archi"});
    expect(lushArchi.style(0, 1) == TransitionStyle::WorldBlend && lushArchi.compatible(0, 1), "Lush Base-77 and Archipelago Base-78 join with blend pieces");
    expect(brushPieceName(lushArchi, {1, 1, 0, 0}) == "Blend-ArchiLush-T" && brushPieceName(lushArchi, {0, 0, 0, 1}) == "Blend-ArchiLush-BR", "the archipelago lush blend marks the sand");
    expect(transitionVariation("Blend-ArchiLush-T-03", "Blend-ArchiLush-T") == 3 && transitionVariation("Blend-ArchiLush-TR-01", "Blend-ArchiLush-T") < 0 && transitionVariation("Blend-ArchiLush-T-01", "Blend-Archi") < 0, "an archipelago lush piece is not the grass blend");
    BrushTestLattice lushOnArchi(5, 5, 1, lushArchi);
    lushOnArchi.paint(2, 2, 1, 0);
    expect(lushOnArchi.piece(2, 2) == "Base-77" && lushOnArchi.piece(2, 1) == "Blend-ArchiLush-T" && lushOnArchi.piece(1, 2) == "Blend-ArchiLush-L" && lushOnArchi.piece(1, 1) == "Blend-ArchiLush-Low-BR" && !lushOnArchi.steep(), "Lush painted on Archipelago is ringed by archipelago lush blend pieces");
    BrushTestLattice archiOnLush(5, 5, 0, lushArchi);
    archiOnLush.paint(2, 2, 1, 1);
    expect(archiOnLush.piece(2, 2) == "Base-78" && archiOnLush.piece(2, 1) == "Blend-ArchiLush-B" && archiOnLush.piece(1, 2) == "Blend-ArchiLush-R" && archiOnLush.piece(1, 1) == "Blend-ArchiLush-BR" && !archiOnLush.steep(), "Archipelago painted on Lush is ringed by archipelago lush blend pieces");

    // Archipelago Base-78 meets Acid Base-85. The pieces name the sand side, apart from the grass blend.
    const BrushGraph bareArchiHeight(std::vector<int>{78, 85});
    expect(brushPieceName(bareArchiHeight, {1, 1, 0, 0}) == "Blend-Mars-T", "Base-78 beside Base-85 keeps the unnamed blend when the worlds are absent");
    const BrushGraph acidArchi(std::vector<int>{78, 85}, {"Archi", "Acid"});
    expect(acidArchi.style(0, 1) == TransitionStyle::WorldBlend && acidArchi.compatible(0, 1), "Archipelago Base-78 and Acid Base-85 join with blend pieces");
    expect(brushPieceName(acidArchi, {0, 0, 1, 1}) == "Blend-ArchiAcid-T" && brushPieceName(acidArchi, {1, 1, 1, 0}) == "Blend-ArchiAcid-BR", "the archipelago acid blend marks the sand");
    expect(transitionVariation("Blend-ArchiAcid-T-02", "Blend-ArchiAcid-T") == 2 && transitionVariation("Blend-ArchiAcid-TR-01", "Blend-ArchiAcid-T") < 0 && transitionVariation("Blend-ArchiAcid-T-01", "Blend-Archi") < 0 && transitionVariation("Blend-ArchiAcid-L-01", "Blend-ArchiLush-L") < 0, "an archipelago acid piece is not the grass blend");
    const BrushGraph acidBesideGrass(std::vector<int>{78, 85, 85}, {"Archi", "Green", "Acid"});
    expect(brushPieceName(acidBesideGrass, {0, 0, 2, 2}) == "Blend-ArchiAcid-T" && brushPieceName(acidBesideGrass, {0, 0, 1, 1}) == "Blend-Archi-T" && brushPieceName(acidBesideGrass, {1, 1, 2, 2}) == "Blend-GreenAcid-T", "Archipelago keeps a separate blend for Acid and for GreenWorld");
    BrushTestLattice acidOnArchi(5, 5, 0, acidArchi);
    acidOnArchi.paint(2, 2, 1, 1);
    expect(acidOnArchi.piece(2, 2) == "Base-85" && acidOnArchi.piece(2, 1) == "Blend-ArchiAcid-T" && acidOnArchi.piece(1, 2) == "Blend-ArchiAcid-L" && acidOnArchi.piece(1, 1) == "Blend-ArchiAcid-Low-BR" && !acidOnArchi.steep(), "Acid painted on Archipelago is ringed by archipelago acid blend pieces");
    BrushTestLattice archiOnAcid(5, 5, 1, acidArchi);
    archiOnAcid.paint(2, 2, 1, 0);
    expect(archiOnAcid.piece(2, 2) == "Base-78" && archiOnAcid.piece(2, 1) == "Blend-ArchiAcid-B" && archiOnAcid.piece(1, 2) == "Blend-ArchiAcid-R" && archiOnAcid.piece(1, 1) == "Blend-ArchiAcid-BR" && !archiOnAcid.steep(), "Archipelago painted on Acid is ringed by archipelago acid blend pieces");

    // Lush Base-77 meets Lava Base-86. The pieces name the grass side.
    const BrushGraph bareLushLava(std::vector<int>{77, 86});
    expect(bareLushLava.style(0, 1) == TransitionStyle::None, "Base-77 beside Base-86 joins only when the worlds are Lush and Lava");
    const BrushGraph lushLava(std::vector<int>{77, 86}, {"Lush", "Lava"});
    expect(lushLava.style(0, 1) == TransitionStyle::WorldBlend && lushLava.compatible(0, 1), "Lush Base-77 and Lava Base-86 join with blend pieces");
    expect(brushPieceName(lushLava, {0, 0, 1, 1}) == "Blend-Lush-T" && brushPieceName(lushLava, {1, 1, 1, 0}) == "Blend-Lush-BR", "the lush lava blend marks the grass");
    expect(transitionVariation("Blend-Lush-T-01", "Blend-Lush-T") == 1 && transitionVariation("Blend-Lush-TR-01", "Blend-Lush-T") < 0 && transitionVariation("Blend-Lush-Low-TR-01", "Blend-Lush-L") < 0 && transitionVariation("Blend-ArchiLush-T-01", "Blend-Lush-T") < 0, "a lush lava piece is not the archipelago blend");
    const BrushGraph lushBesideArchi(std::vector<int>{77, 78, 86}, {"Lush", "Archi", "Lava"});
    expect(brushPieceName(lushBesideArchi, {0, 0, 2, 2}) == "Blend-Lush-T" && brushPieceName(lushBesideArchi, {1, 1, 2, 2}) == "Blend-ArchiLava-T" && brushPieceName(lushBesideArchi, {0, 0, 1, 1}) == "Blend-ArchiLush-B", "Lush keeps its lava blend apart from the archipelago blends");
    BrushTestLattice lavaOnLush(5, 5, 0, lushLava);
    lavaOnLush.paint(2, 2, 1, 1);
    expect(lavaOnLush.piece(2, 2) == "Base-86" && lavaOnLush.piece(2, 1) == "Blend-Lush-T" && lavaOnLush.piece(1, 2) == "Blend-Lush-L" && lavaOnLush.piece(1, 1) == "Blend-Lush-Low-BR" && !lavaOnLush.steep(), "Lava painted on Lush is ringed by lush blend pieces");
    BrushTestLattice lushOnLava(5, 5, 1, lushLava);
    lushOnLava.paint(2, 2, 1, 0);
    expect(lushOnLava.piece(2, 2) == "Base-77" && lushOnLava.piece(2, 1) == "Blend-Lush-B" && lushOnLava.piece(1, 2) == "Blend-Lush-R" && lushOnLava.piece(1, 1) == "Blend-Lush-BR" && !lushOnLava.steep(), "Lush painted on Lava is ringed by lush blend pieces");
    const BrushGraph lushOcean(std::vector<int>{27, 77, 86}, {"Lush", "Lush", "Lava"});
    expect(lushOcean.style(1, 2) == TransitionStyle::WorldBlend && lushOcean.style(0, 2) == TransitionStyle::None && lushOcean.distance(0, 2) == 2, "Lush water reaches Lava through Base-77");

    // Lush Base-77 meets Ice Base-85. The pieces name the ice side.
    const BrushGraph bareLushIce(std::vector<int>{77, 85});
    expect(bareLushIce.style(0, 1) == TransitionStyle::None, "Base-77 beside Base-85 joins only when the worlds are Lush and Ice");
    const BrushGraph lushBesideGreen(std::vector<int>{77, 85}, {"Lush", "Green"});
    expect(lushBesideGreen.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(lushBesideGreen, {1, 1, 0, 0}) == "Blend-GreenLush-T", "Lush joins GreenWorld at Base-85 with the GreenWorld Lush blend");
    const BrushGraph lushIce(std::vector<int>{77, 85}, {"Lush", "Ice"});
    expect(lushIce.style(0, 1) == TransitionStyle::WorldBlend && lushIce.compatible(0, 1), "Lush Base-77 and Ice Base-85 join with blend pieces");
    const BrushGraph iceThenLush(std::vector<int>{77, 85}, {"Ice", "Lush"});
    expect(brushPieceName(lushIce, {1, 1, 0, 0}) == "Blend-LushIce-T" && brushPieceName(iceThenLush, {0, 0, 1, 1}) == "Blend-LushIce-T" && brushPieceName(lushIce, {0, 0, 0, 1}) == "Blend-LushIce-BR", "the lush ice blend marks the ice");
    expect(transitionVariation("Blend-LushIce-T-02", "Blend-LushIce-T") == 2 && transitionVariation("Blend-LushIce-TR-01", "Blend-LushIce-T") < 0 && transitionVariation("Blend-LushIce-T-01", "Blend-Lush") < 0 && transitionVariation("Blend-LushIce-T-01", "Blend-IceGreen") < 0 && transitionVariation("Blend-LushIce-L-01", "Blend-ArchiLush-L") < 0, "a lush ice piece is not the lava or green blend");
    BrushTestLattice lushOnIce(5, 5, 1, lushIce);
    lushOnIce.paint(2, 2, 1, 0);
    expect(lushOnIce.piece(2, 2) == "Base-77" && lushOnIce.piece(2, 1) == "Blend-LushIce-T" && lushOnIce.piece(1, 2) == "Blend-LushIce-L" && lushOnIce.piece(1, 1) == "Blend-LushIce-Low-BR" && !lushOnIce.steep(), "Lush painted on Ice is ringed by lush ice blend pieces");
    BrushTestLattice iceOnLush(5, 5, 0, lushIce);
    iceOnLush.paint(2, 2, 1, 1);
    expect(iceOnLush.piece(2, 2) == "Base-85" && iceOnLush.piece(2, 1) == "Blend-LushIce-B" && iceOnLush.piece(1, 2) == "Blend-LushIce-R" && iceOnLush.piece(1, 1) == "Blend-LushIce-BR" && !iceOnLush.steep(), "Ice painted on Lush is ringed by lush ice blend pieces");
    const BrushGraph lushIceShore(std::vector<int>{27, 77, 85, 183, 255}, {"Lush", "Lush", "Ice", "Lush", "Lush"});
    expect(lushIceShore.style(0, 1) == TransitionStyle::Coast && lushIceShore.style(1, 2) == TransitionStyle::WorldBlend && lushIceShore.style(0, 2) == TransitionStyle::None && lushIceShore.distance(0, 2) == 2 && lushIceShore.style(1, 3) == TransitionStyle::Cliff && lushIceShore.style(2, 3) == TransitionStyle::None && lushIceShore.distance(2, 3) == 2 && lushIceShore.style(2, 4) == TransitionStyle::None && lushIceShore.distance(2, 4) == 2 && brushPieceName(lushIceShore, {1, 1, 2, 2}) == "Blend-LushIce-B" && brushPieceName(lushIceShore, {1, 1, 3, 3}) == "Cliff-183-High-B", "Ice keeps Lush's coast and cliffs");
    const BrushGraph iceWithLush(std::vector<int>{0, 77, 85, 85, 85, 170}, {"Ice", "Lush", "Ice", "Mars", "Green", "Ice"});
    expect(iceWithLush.style(0, 2) == TransitionStyle::Coast && iceWithLush.style(1, 2) == TransitionStyle::WorldBlend && iceWithLush.style(0, 1) == TransitionStyle::None && iceWithLush.distance(0, 1) == 2 && iceWithLush.style(1, 5) == TransitionStyle::None && iceWithLush.distance(1, 5) == 2 && iceWithLush.style(2, 3) == TransitionStyle::WorldBlend && iceWithLush.style(2, 4) == TransitionStyle::WorldBlend && iceWithLush.style(1, 3) == TransitionStyle::WorldBlend && brushPieceName(iceWithLush, {1, 1, 3, 3}) == "Blend-LushMars-B" && iceWithLush.style(1, 4) == TransitionStyle::WorldBlend && brushPieceName(iceWithLush, {2, 2, 1, 1}) == "Blend-LushIce-T" && brushPieceName(iceWithLush, {2, 2, 3, 3}) == "Blend-IceMars-T" && brushPieceName(iceWithLush, {2, 2, 4, 4}) == "Blend-IceGreen-T", "Lush reaches Ice water and the Ice cliff through Ice land, and joins GreenWorld and Mars directly");
    const BrushGraph waterThenLava(std::vector<int>{0, 85, 86}, {"Mars", "Mars", "Lava"});
    expect(waterThenLava.style(0, 1) == TransitionStyle::Coast && waterThenLava.style(1, 2) == TransitionStyle::WorldBlend && waterThenLava.style(0, 2) == TransitionStyle::None && waterThenLava.distance(0, 2) == 2, "water reaches Lava Base-86 through Base-85");

    // Metal is deep water, shallow water, metal land, and raised ground. Deep water
    // meets land directly, the same way GreenWorld does, and shallow sits between
    // the other two. Base-139 meets Base-85 with cliff pieces.
    const BrushGraph metal(std::vector<int>{0, 68, 85, 139});
    expect(metal.style(0, 2) == TransitionStyle::Coast && metal.style(1, 2) == TransitionStyle::ShallowCoast && metal.style(0, 1) == TransitionStyle::ShallowDeep, "Metal joins deep water, shallow water, and land with the GreenWorld pieces");
    expect(metal.style(2, 3) == TransitionStyle::Cliff && metal.style(0, 3) == TransitionStyle::None, "Metal Base-139 meets Base-85 with cliffs");
    BrushTestLattice metalLand(5, 5, 0, metal);
    metalLand.paint(2, 2, 1, 2);
    expect(metalLand.piece(2, 2) == "Base-85" && metalLand.piece(2, 1) == "Coast-Water-T" && metalLand.piece(1, 1) == "Coast-Land-BR" && !metalLand.steep(), "Metal land in deep water uses coast pieces");
    BrushTestLattice metalShallow(5, 5, 0, metal);
    metalShallow.paint(2, 2, 1, 1);
    expect(metalShallow.piece(2, 2) == "Base-68" && metalShallow.piece(2, 1) == "ShallowDeep-Shallow-B" && !metalShallow.steep(), "shallow water in deep water uses shallow-deep pieces");
    BrushTestLattice metalShelf(5, 5, 1, metal);
    metalShelf.paint(2, 2, 1, 2);
    expect(metalShelf.piece(2, 2) == "Base-85" && metalShelf.piece(2, 1) == "ShallowCoast-Water-T" && !metalShelf.steep(), "Metal land in shallow water uses shallow coast pieces");
    BrushTestLattice metalHigh(5, 5, 2, metal);
    metalHigh.paint(2, 2, 1, 3);
    expect(metalHigh.piece(2, 2) == "Base-139" && metalHigh.piece(2, 1) == "Cliff-High-B" && metalHigh.piece(1, 1) == "Cliff-High-BR" && !metalHigh.steep(), "Metal high ground meets Base-85 with cliff pieces");

    // Base-139 and Base-219 are both cliffs off Base-85. Base-219 keeps the plain
    // cliff names, and Base-139 takes a height so the two sets do not share a file.
    const BrushGraph metalCliffs(std::vector<int>{85, 139, 219});
    expect(metalCliffs.style(0, 1) == TransitionStyle::Cliff && metalCliffs.style(0, 2) == TransitionStyle::Cliff, "Metal Base-85 joins both raised grounds with cliffs");
    BrushTestLattice metalRamp(5, 5, 0, metalCliffs);
    metalRamp.paint(2, 2, 1, 1);
    expect(metalRamp.piece(2, 2) == "Base-139" && metalRamp.piece(2, 1) == "Cliff-139-High-B" && metalRamp.piece(1, 1) == "Cliff-139-High-BR" && !metalRamp.steep(), "Base-139 ramps keep a height in the cliff name");
    BrushTestLattice metalPlateau(5, 5, 0, metalCliffs);
    metalPlateau.paint(2, 2, 1, 2);
    expect(metalPlateau.piece(2, 2) == "Base-219" && metalPlateau.piece(2, 1) == "Cliff-High-B" && metalPlateau.piece(1, 1) == "Cliff-High-BR" && !metalPlateau.steep(), "Base-219 uses the plain cliff pieces");

    // Base-255 meets Base-139. Base-85 does not reach it directly, so a click on
    // Base-85 inserts Base-139 between them.
    const BrushGraph metalTop(std::vector<int>{85, 139, 219, 255});
    expect(metalTop.style(1, 3) == TransitionStyle::Cliff && metalTop.style(0, 3) == TransitionStyle::None && !metalTop.compatible(0, 3), "Metal Base-255 joins Base-139 and leaves Base-85 for the chain");
    BrushTestLattice metalCap(5, 5, 1, metalTop);
    metalCap.paint(2, 2, 1, 3);
    expect(metalCap.piece(2, 2) == "Base-255" && metalCap.piece(2, 1) == "Cliff-255-High-B" && metalCap.piece(1, 1) == "Cliff-255-High-BR" && !metalCap.steep(), "Base-255 meets Base-139 with its own cliff pieces");
    BrushTestLattice metalRise(5, 5, 0, metalTop);
    metalRise.paint(2, 2, 1, 3);
    expect(metalRise.piece(2, 2) == "Base-255" && metalRise.piece(2, 1) == "Cliff-255-High-B" && metalRise.piece(2, 0) == "Cliff-139-High-B" && !metalRise.steep(), "Base-255 painted on Base-85 keeps Base-139 between them");
}

// A small grid of cells for the river rules. Each cell holds a label such as "Base-85".
struct RiverTestGrid {
    int width = 0;
    int height = 0;
    std::vector<std::string> labels;

    RiverTestGrid(int w, int h, const std::string& fill) : width(w), height(h), labels(static_cast<std::size_t>(w * h), fill) {}

    std::string& at(int x, int y) { return labels[static_cast<std::size_t>(y * width + x)]; }

    galaxy::RiverCell look(int x, int y) {
        if (x < 0 || y < 0 || x >= width || y >= height) {
            return galaxy::RiverCell{};
        }
        return galaxy::classifyRiverLabel(at(x, y));
    }

    galaxy::RiverPlan river(int x, int y, const std::function<bool(std::string_view)>& available = {}) {
        const galaxy::RiverPlan plan = galaxy::planRiver(x, y, [&](int cx, int cy) { return look(cx, cy); }, available);
        apply(plan);
        return plan;
    }

    galaxy::RiverPlan ridge(int x, int y) {
        const galaxy::RiverPlan plan = galaxy::planRidge(x, y, [&](int cx, int cy) { return look(cx, cy); });
        apply(plan);
        return plan;
    }

    galaxy::RiverPlan spacer(int x, int y) {
        const galaxy::RiverPlan plan = galaxy::planRidgeSpacer(x, y, [&](int cx, int cy) { return look(cx, cy); });
        apply(plan);
        return plan;
    }

    galaxy::RiverPlan bridge(int x, int y, const std::function<bool(std::string_view)>& available = {}) {
        const galaxy::RiverPlan plan = galaxy::planRiverBridge(x, y, [&](int cx, int cy) { return look(cx, cy); }, available);
        apply(plan);
        return plan;
    }

    void apply(const galaxy::RiverPlan& plan) {
        if (!plan.allowed()) {
            return;
        }
        for (const galaxy::RiverEdit& edit : plan.edits) {
            at(edit.x, edit.y) = edit.key + "-01";
        }
    }
};

void testRivers() {
    using galaxy::kRiverBottom;
    using galaxy::kRiverLeft;
    using galaxy::kRiverRight;
    using galaxy::kRiverTop;

    // Piece names.
    const galaxy::RiverPiece horizontal = galaxy::parseRiverPiece("River-Horizontal-02");
    expect(horizontal.valid && !horizontal.bridge && horizontal.flexible && horizontal.sides == (kRiverLeft | kRiverRight) && horizontal.key == "River-Horizontal", "River-Horizontal joins left and right");
    expect(galaxy::parseRiverPiece("River-Vertical-01").sides == (kRiverTop | kRiverBottom), "River-Vertical joins top and bottom");
    expect(galaxy::parseRiverPiece("River-R-B-02").sides == (kRiverRight | kRiverBottom), "River-R-B is a bend");
    expect(galaxy::parseRiverPiece("River-T-L-01").sides == (kRiverTop | kRiverLeft), "River-T-L is a bend");
    expect(galaxy::parseRiverPiece("RiverIntersect-4way-01").sides == galaxy::kRiverAllSides, "the 4-way joins every side");
    expect(galaxy::parseRiverPiece("RiverIntersect-3way-L-R-B-01").sides == (kRiverLeft | kRiverRight | kRiverBottom), "a 3-way names its three sides");
    expect(galaxy::parseRiverPiece("River-Base-03").valid && galaxy::parseRiverPiece("River-Base-03").sides == 0, "River-Base is a pond");
    const galaxy::RiverPiece mouth = galaxy::parseRiverPiece("River-Mouth-T-01");
    expect(mouth.valid && mouth.mouth && !mouth.flexible && mouth.sides == kRiverBottom, "River-Mouth-T has water on top and the river below");
    expect(galaxy::parseRiverPiece("River-Mouth-R-01").sides == kRiverLeft, "River-Mouth-R takes the river from the left");
    const galaxy::RiverPiece bridgePiece = galaxy::parseRiverPiece("RiverB-L-B-02");
    expect(bridgePiece.valid && bridgePiece.bridge && !bridgePiece.flexible && bridgePiece.sides == (kRiverLeft | kRiverBottom), "RiverB-L-B is a fixed bridge bend");
    expect(!galaxy::parseRiverPiece("Base-85").valid && !galaxy::parseRiverPiece("Coast-Water-T-01").valid && !galaxy::parseRiverPiece("River-Weird-01").valid, "other names are not river pieces");

    // The piece for a set of sides always exists in the archive's naming.
    expect(galaxy::riverKeyForSides(0) == "River-Base" && galaxy::riverKeyForSides(kRiverTop) == "River-Vertical" && galaxy::riverKeyForSides(kRiverLeft) == "River-Horizontal", "dead ends carry on straight");
    expect(galaxy::riverKeyForSides(kRiverRight | kRiverBottom) == "River-R-B" && galaxy::riverKeyForSides(kRiverTop | kRiverRight) == "River-T-R", "bends are named for their sides");
    expect(galaxy::riverKeyForSides(kRiverLeft | kRiverBottom) == "River-L-B" && galaxy::riverKeyForSides(kRiverTop | kRiverLeft) == "River-T-L", "all four bends exist");
    expect(galaxy::riverKeyForSides(galaxy::kRiverAllSides) == "RiverIntersect-4way", "four sides make the 4-way");
    expect(galaxy::riverKeyForSides(kRiverTop | kRiverRight | kRiverBottom) == "RiverIntersect-3way-T-R-B"
            && galaxy::riverKeyForSides(kRiverTop | kRiverLeft | kRiverBottom) == "RiverIntersect-3way-T-L-B"
            && galaxy::riverKeyForSides(kRiverTop | kRiverLeft | kRiverRight) == "RiverIntersect-3way-T-L-R"
            && galaxy::riverKeyForSides(kRiverLeft | kRiverRight | kRiverBottom) == "RiverIntersect-3way-L-R-B",
        "three sides make the matching 3-way");
    for (int sides = 0; sides < 16; ++sides) {
        const galaxy::RiverPiece piece = galaxy::parseRiverPiece(galaxy::riverKeyForSides(sides));
        expect(piece.valid && piece.flexible, "every side set has a river piece");
        expect(sides == 0 || (piece.sides & sides) == sides, "the piece reaches every side that has a river");
    }

    // Bridges copy the River- name and exist only for straights and bends.
    expect(galaxy::riverBridgeKey(galaxy::parseRiverPiece("River-Horizontal-03")) == "RiverB-Horizontal", "a bridge over River-Horizontal is RiverB-Horizontal");
    expect(galaxy::riverBridgeKey(galaxy::parseRiverPiece("River-T-R-01")) == "RiverB-T-R", "a bridge over River-T-R is RiverB-T-R");
    expect(galaxy::riverBridgeKey(galaxy::parseRiverPiece("River-Base-01")).empty(), "a pond has no bridge");
    expect(galaxy::riverBridgeKey(galaxy::parseRiverPiece("RiverIntersect-4way-01")) == "RiverB-4way", "a 4-way crossing takes RiverB-4way");
    expect(galaxy::riverBridgeKey(galaxy::parseRiverPiece("RiverIntersect-3way-T-L-R-01")) == "RiverB-3way-T-L-R", "a 3-way junction's bridge is RiverB-3way");
    expect(galaxy::parseRiverPiece("RiverB-3way-T-R-B-02").bridge && galaxy::parseRiverPiece("RiverB-3way-T-R-B-02").sides == (kRiverTop | kRiverRight | kRiverBottom),
        "RiverB-3way-T-R-B is a bridge reaching three sides");
    expect(galaxy::parseRiverPiece("River-End-L-03").flexible && galaxy::parseRiverPiece("River-End-L-03").sides == kRiverLeft
        && galaxy::riverBridgeKey(galaxy::parseRiverPiece("River-End-L-03")).empty(), "River-End-L leaves through the left and takes no bridge");
    const galaxy::RiverPiece fourBridge = galaxy::parseRiverPiece("RiverB-4way-02");
    expect(fourBridge.valid && fourBridge.bridge && !fourBridge.flexible && fourBridge.sides == galaxy::kRiverAllSides, "RiverB-4way joins every side");
    expect(galaxy::riverBridgeKey(galaxy::parseRiverPiece("River-Mouth-B-01")).empty(), "a mouth has no bridge");
    expect(galaxy::riverBridgeKey(galaxy::parseRiverPiece("RiverB-Vertical-01")).empty(), "a bridge has no second bridge");

    // Coast names.
    expect(galaxy::coastWaterSide("Coast-Water-T-02") == kRiverTop && galaxy::coastWaterSide("Coast-Water-L-01") == kRiverLeft, "straight coasts have a water side");
    expect(galaxy::coastWaterSide("Coast-Water-TL-01") == 0 && galaxy::coastWaterSide("Coast-Land-BR-01") == 0 && galaxy::coastWaterSide("ShallowCoast-Water-T-01") == 0, "corners and other coasts have none");

    // What a cell holds.
    expect(galaxy::classifyRiverLabel("Base-85").kind == galaxy::RiverCell::Kind::Land, "Base-85 takes rivers");
    expect(galaxy::classifyRiverLabel("Base-80").kind == galaxy::RiverCell::Kind::Land, "Base-80 takes rivers");
    expect(galaxy::classifyRiverLabel("Base-77").kind == galaxy::RiverCell::Kind::Land, "Base-77 takes rivers");
    expect(galaxy::classifyRiverLabel("Base-183").kind == galaxy::RiverCell::Kind::Other, "Base-183 does not take rivers");
    expect(galaxy::classifyRiverLabel("Base-155").kind == galaxy::RiverCell::Kind::Other, "Base-155 does not take rivers");
    expect(galaxy::classifyRiverLabel("Base-68").kind == galaxy::RiverCell::Kind::Other && galaxy::classifyRiverLabel("Base-68").label == "Base-68", "Base-68 does not");
    expect(galaxy::classifyRiverLabel("Base-219").kind == galaxy::RiverCell::Kind::Other, "Base-219 does not");
    expect(galaxy::classifyRiverLabel("Coast-Water-B-01").kind == galaxy::RiverCell::Kind::Coast, "a straight coast takes a mouth");
    expect(galaxy::classifyRiverLabel("Coast-Water-BR-01").kind == galaxy::RiverCell::Kind::Coast
        && galaxy::classifyRiverLabel("Coast-Water-BR-01").waterSide == (kRiverBottom | kRiverRight),
        "a coast corner is a shore corner, which takes a river only in a tileset with corner mouths");

    // Placing the first river cell.
    RiverTestGrid lone(5, 5, "Base-85");
    expect(lone.river(2, 2).allowed() && lone.at(2, 2) == "River-Base-01", "a lone river is a pond");

    // Drawing a line east.
    RiverTestGrid line(7, 5, "Base-85");
    line.river(1, 2);
    const galaxy::RiverPlan second = line.river(2, 2);
    expect(second.edits.size() == 2, "the second cell also redraws the pond beside it");
    line.river(3, 2);
    expect(line.at(1, 2) == "River-Horizontal-01" && line.at(2, 2) == "River-Horizontal-01" && line.at(3, 2) == "River-Horizontal-01", "a row of rivers runs straight");

    // A bend and a junction.
    line.river(3, 3);
    expect(line.at(3, 2) == "River-L-B-01" && line.at(3, 3) == "River-Vertical-01", "a river turning south bends the cell above");
    line.river(4, 2);
    expect(line.at(3, 2) == "RiverIntersect-3way-L-R-B-01" && line.at(4, 2) == "River-Horizontal-01", "a branch makes a 3-way");
    line.river(3, 1);
    expect(line.at(3, 2) == "RiverIntersect-4way-01", "four neighbours make the 4-way");
    expect(line.at(2, 2) == "River-Horizontal-01", "cells away from the change keep their pieces");

    // Painting on a river again changes nothing.
    const galaxy::RiverPlan again = line.river(3, 2);
    expect(!again.allowed() && again.reason == "A river is already here", "a river on a river is a no-op");

    // Mouths.
    RiverTestGrid shore(6, 6, "Base-85");
    for (int i = 0; i < 5; ++i) {
        shore.at(i, 0) = "Coast-Water-T-02";
        shore.at(5, i + 1) = "Coast-Water-R-01";
    }
    shore.at(5, 0) = "Coast-Water-TR-01";
    expect(shore.river(2, 0).allowed() && shore.at(2, 0) == "River-Mouth-T-01", "a river on Coast-Water-T is River-Mouth-T");
    expect(shore.river(5, 3).allowed() && shore.at(5, 3) == "River-Mouth-R-01", "a river on Coast-Water-R is River-Mouth-R");
    const galaxy::RiverPlan corner = shore.river(5, 0);
    expect(!corner.allowed() && !corner.reason.empty() && shore.at(5, 0) == "Coast-Water-TR-01", "a river on a coast corner does nothing");
    shore.river(2, 1);
    expect(shore.at(2, 1) == "River-Vertical-01" && shore.at(2, 0) == "River-Mouth-T-01", "a river below a mouth runs straight");
    shore.river(2, 2);
    shore.river(3, 2);
    shore.river(4, 2);
    expect(shore.at(2, 2) == "River-T-R-01" && shore.at(3, 2) == "River-Horizontal-01" && shore.at(4, 2) == "River-Horizontal-01", "the river bends away from the mouth");
    shore.river(4, 3);
    expect(shore.at(4, 3) == "River-T-R-01" && shore.at(4, 2) == "River-L-B-01" && shore.at(5, 3) == "River-Mouth-R-01", "a river runs into the side of the mouth that is open");

    // A river beside a mouth's closed side does not join it.
    RiverTestGrid side(5, 3, "Base-85");
    side.at(2, 0) = "Coast-Water-T-01";
    side.river(2, 0);
    side.river(1, 0);
    expect(side.at(2, 0) == "River-Mouth-T-01" && side.at(1, 0) == "River-Base-01", "a river on the side of a mouth leaves it alone");
    side.river(2, 1);
    expect(side.at(2, 0) == "River-Mouth-T-01" && side.at(2, 1) == "River-Vertical-01", "the cell below the mouth joins it");

    // Everything else refuses, and says why.
    RiverTestGrid mixed(4, 1, "Base-85");
    mixed.at(0, 0) = "Base-219";
    mixed.at(1, 0) = "Base-68";
    mixed.at(2, 0) = "Base-0";
    mixed.at(3, 0) = "Cliff-High-TL-01";
    for (int x = 0; x < 4; ++x) {
        const std::string held = mixed.at(x, 0);
        const galaxy::RiverPlan plan = mixed.river(x, 0);
        expect(!plan.allowed() && !plan.reason.empty() && plan.edits.empty() && mixed.at(x, 0) == held, "rivers do nothing on " + held);
    }
    expect(galaxy::planRiver(0, 0, [&](int cx, int cy) { return mixed.look(cx, cy); }).reason.find("Base-219") != std::string::npos, "the reason names the base");
    expect(!galaxy::planRiver(9, 9, [&](int cx, int cy) { return mixed.look(cx, cy); }).allowed(), "off the grid does nothing");

    // Bridges.
    RiverTestGrid span(5, 5, "Base-85");
    span.river(0, 2);
    span.river(1, 2);
    span.river(2, 2);
    expect(span.bridge(1, 2).allowed() && span.at(1, 2) == "RiverB-Horizontal-01", "a bridge goes over River-Horizontal as RiverB-Horizontal");
    const galaxy::RiverPlan twice = span.bridge(1, 2);
    expect(!twice.allowed() && twice.reason == "A bridge is already here", "a second bridge is refused");
    expect(!span.bridge(3, 3).allowed() && span.at(3, 3) == "Base-85", "a bridge on Base-85 does nothing");
    RiverTestGrid wet(3, 3, "Base-85");
    wet.at(1, 0) = "Coast-Water-T-01";
    wet.at(0, 0) = "Base-0";
    expect(!wet.bridge(1, 0).allowed() && !wet.bridge(0, 0).allowed(), "bridges refuse coasts and water");
    RiverTestGrid fork(5, 5, "Base-85");
    fork.river(2, 2);
    expect(!fork.bridge(2, 2).allowed() && fork.at(2, 2) == "River-Base-01", "a pond takes no bridge");
    fork.river(1, 2);
    fork.river(3, 2);
    fork.river(2, 1);
    const auto noThree = [](std::string_view key) { return !galaxy::riverLowerText(key).starts_with("riverb-3way-"); };
    expect(!fork.bridge(2, 2, noThree).allowed() && fork.at(2, 2) == "RiverIntersect-3way-T-L-R-01", "a 3-way junction takes no bridge without a section");
    expect(fork.bridge(2, 2).allowed() && fork.at(2, 2) == "RiverB-3way-T-L-R-01", "a 3-way junction takes RiverB-3way where the tileset has it");

    // Rivers with ends, such as SnowyEvergreen's frozen ones: they start at a shore or beside a river, and stop with
    // River-End-X where they stop.
    const auto ends = [](std::string_view key) { return !galaxy::sameRiverKey(key, "River-Base"); };
    RiverTestGrid frozen(5, 4, "Base-85");
    for (int x = 0; x < 5; ++x) {
        frozen.at(x, 0) = "Coast-Water-T-01";
    }
    const galaxy::RiverPlan inland = frozen.river(2, 2, ends);
    expect(!inland.allowed() && inland.reason.find("start at a shore") != std::string::npos && frozen.at(2, 2) == "Base-85",
        "a river with ends does not start alone inland");
    frozen.river(2, 0, ends);
    frozen.river(2, 1, ends);
    expect(frozen.at(2, 0) == "River-Mouth-T-01" && frozen.at(2, 1) == "River-End-T-01", "a river below a mouth ends there");
    frozen.river(2, 2, ends);
    expect(frozen.at(2, 1) == "River-Vertical-01" && frozen.at(2, 2) == "River-End-T-01", "the river runs on and ends at its new cell");
    frozen.river(3, 2, ends);
    expect(frozen.at(2, 2) == "River-T-R-01" && frozen.at(3, 2) == "River-End-L-01", "a turn bends the old end and ends at the new cell");

    // Corner mouths: a shore corner, Coast-Water-TR, takes River-Mouth-TR where the tileset has it, and the river leaves
    // through its bottom and left, ending in the land on both sides.
    expect(galaxy::coastWaterCorner("Coast-Water-TR-02") == (kRiverTop | kRiverRight) && galaxy::coastWaterCorner("Coast-Water-T-01") == 0
        && galaxy::coastWaterCorner("Coast-Water-T-Ever2-BL") == 0, "a shore corner names its water corner");
    expect(galaxy::parseRiverPiece("River-Mouth-TR-02").mouth && galaxy::parseRiverPiece("River-Mouth-TR-02").sides == (kRiverBottom | kRiverLeft),
        "River-Mouth-TR leaves through the bottom and the left");
    RiverTestGrid lake(5, 5, "Base-85");
    lake.at(2, 2) = "Coast-Water-TR-01";
    lake.at(2, 1) = "Coast-Water-R-01";
    lake.at(3, 2) = "Coast-Water-T-01";
    const auto noCorners = [](std::string_view key) { return !galaxy::sameRiverKey(key, "River-Base") && !galaxy::riverLowerText(key).starts_with("river-mouth-tr"); };
    expect(!lake.river(2, 2, noCorners).allowed() && lake.at(2, 2) == "Coast-Water-TR-01", "a shore corner takes no river without a corner mouth");
    expect(lake.river(2, 2, ends).allowed() && lake.at(2, 2) == "River-Mouth-TR-01" && lake.at(2, 3) == "River-End-T-01" && lake.at(1, 2) == "River-End-R-01",
        "a corner mouth's river ends in the land on both its sides");
    expect(lake.river(2, 1, ends).allowed() && lake.at(2, 1) == "River-Mouth-R-01" && lake.at(1, 1) == "Base-85",
        "a straight mouth beside another river leaves the land between for the brush to join");
    RiverTestGrid tight(5, 5, "Base-85");
    tight.at(2, 2) = "Coast-Water-TR-01";
    tight.at(1, 2) = "Base-189";
    const galaxy::RiverPlan blocked = tight.river(2, 2, ends);
    expect(!blocked.allowed() && tight.at(2, 2) == "Coast-Water-TR-01" && tight.at(2, 3) == "Base-85", "a corner mouth needs land or a river on both sides");
    RiverTestGrid crossing(5, 5, "Base-85");
    crossing.at(2, 2) = "RiverIntersect-4way-01";
    const auto noFour = [](std::string_view) { return false; };
    const galaxy::RiverPlan refused = galaxy::planRiverBridge(2, 2, [&](int cx, int cy) { return crossing.look(cx, cy); }, noFour);
    expect(!refused.allowed() && refused.reason.find("straight rivers and bends") != std::string::npos && crossing.at(2, 2) == "RiverIntersect-4way-01", "a 4-way without a bridge section stays a crossing");
    const auto hasFour = [](std::string_view key) { return galaxy::sameRiverKey(key, "RiverB-4way"); };
    const galaxy::RiverPlan crossed = galaxy::planRiverBridge(2, 2, [&](int cx, int cy) { return crossing.look(cx, cy); }, hasFour);
    expect(crossed.allowed() && crossed.edits.size() == 1 && crossed.edits[0].key == "RiverB-4way", "a 4-way with a bridge section takes RiverB-4way");
    RiverTestGrid acidStart(3, 3, "Base-85");
    const auto noPond = [](std::string_view key) { return !galaxy::sameRiverKey(key, "River-Base") && !galaxy::riverLowerText(key).starts_with("river-end-"); };
    const galaxy::RiverPlan started = galaxy::planRiver(1, 1, [&](int cx, int cy) { return acidStart.look(cx, cy); }, noPond);
    expect(started.allowed() && started.edits.size() == 1 && started.edits[0].key == "River-Horizontal", "a tileset without a pond starts a river as a straight run");
    RiverTestGrid desertRiver(3, 3, "Base-80");
    const galaxy::RiverPlan desertStarted = galaxy::planRiver(1, 1, [&](int cx, int cy) { return desertRiver.look(cx, cy); }, noPond);
    expect(desertStarted.allowed() && desertStarted.edits.size() == 1 && desertStarted.edits[0].key == "River-Horizontal", "a desert river starts on Base-80");
    RiverTestGrid lushRiver(3, 3, "Base-77");
    const galaxy::RiverPlan lushStarted = galaxy::planRiver(1, 1, [&](int cx, int cy) { return lushRiver.look(cx, cy); }, noPond);
    expect(lushStarted.allowed() && lushStarted.edits.size() == 1 && lushStarted.edits[0].key == "River-Horizontal", "a lush river starts on Base-77");
    RiverTestGrid lushSpan(4, 3, "Base-77");
    lushSpan.at(1, 1) = "River-Horizontal-01";
    const auto lushBridges = [](std::string_view key) {
        return galaxy::sameRiverKey(key, "RiverB-Horizontal") || galaxy::sameRiverKey(key, "RiverB-Vertical");
    };
    const galaxy::RiverPlan lushBridge = galaxy::planRiverBridge(1, 1, [&](int cx, int cy) { return lushSpan.look(cx, cy); }, lushBridges);
    expect(lushBridge.allowed() && lushBridge.edits.size() == 1 && lushBridge.edits[0].key == "RiverB-Horizontal", "a lush bridge crosses a straight river");
    lushSpan.at(1, 1) = "River-R-B-01";
    const galaxy::RiverPlan lushBend = galaxy::planRiverBridge(1, 1, [&](int cx, int cy) { return lushSpan.look(cx, cy); }, lushBridges);
    expect(!lushBend.allowed() && lushSpan.at(1, 1) == "River-R-B-01", "a lush bend has no bridge");
    RiverTestGrid lushCliff(3, 3, "Base-183");
    const galaxy::RiverPlan lushRefused = galaxy::planRiver(1, 1, [&](int cx, int cy) { return lushCliff.look(cx, cy); });
    expect(!lushRefused.allowed() && lushRefused.reason.find("Base-77") != std::string::npos, "Lush rivers stay off Base-183");
    RiverTestGrid passShort(6, 6, "Base-77");
    for (int column = 1; column <= 3; ++column) {
        passShort.at(column, 2) = "Base-255";
        passShort.at(column, 3) = "Cliff-255-High-B-01";
    }
    const galaxy::RiverPlan cut = galaxy::planRiver(1, 2, [&](int cx, int cy) { return passShort.look(cx, cy); }, noPond);
    expect(cut.allowed() && cut.edits.size() == 2 && cut.edits[0].key == "Pass-N" && cut.edits[0].x == 1 && cut.edits[0].y == 1
            && cut.edits[1].key == "Pass-S" && cut.edits[1].x == 1 && cut.edits[1].y == 3,
        "a two-tile mountain gets a north and south pass");
    RiverTestGrid passOdd(6, 7, "Base-77");
    for (int column = 1; column <= 2; ++column) {
        for (int row = 2; row <= 4; ++row) {
            passOdd.at(column, row) = "Base-255";
        }
    }
    const galaxy::RiverPlan oddCut = galaxy::planRiver(1, 3, [&](int cx, int cy) { return passOdd.look(cx, cy); }, noPond);
    expect(!oddCut.allowed() && oddCut.reason.find("even") != std::string::npos, "a three-tile mountain takes no river");
    RiverTestGrid passTall(6, 8, "Base-77");
    for (int column = 1; column <= 2; ++column) {
        for (int row = 2; row <= 5; ++row) {
            passTall.at(column, row) = "Base-255";
        }
    }
    const galaxy::RiverPlan tallCut = galaxy::planRiver(2, 4, [&](int cx, int cy) { return passTall.look(cx, cy); }, noPond);
    expect(tallCut.allowed() && tallCut.edits.size() == 3 && tallCut.edits[0].key == "Pass-N" && tallCut.edits[0].x == 1 && tallCut.edits[0].y == 1
            && tallCut.edits[1].key == "Pass-Mid" && tallCut.edits[1].y == 3 && tallCut.edits[2].key == "Pass-S" && tallCut.edits[2].y == 5,
        "a four-tile mountain gets a middle pass");
    RiverTestGrid oneColumn(4, 6, "Base-77");
    oneColumn.at(1, 2) = "Base-255";
    oneColumn.at(1, 3) = "Base-255";
    const galaxy::RiverPlan narrow = galaxy::planRiver(1, 2, [&](int cx, int cy) { return oneColumn.look(cx, cy); }, noPond);
    expect(!narrow.allowed() && narrow.reason.find("two columns") != std::string::npos, "a one-column mountain takes no river");
    RiverTestGrid bareMountain(3, 3, "Base-255");
    const galaxy::RiverPlan barePass = galaxy::planRiver(1, 1, [&](int cx, int cy) { return bareMountain.look(cx, cy); });
    expect(!barePass.allowed() && barePass.reason.find("Base-77") != std::string::npos, "Base-255 without pass tiles takes no river");
    RiverTestGrid passMouth(3, 4, "Base-77");
    passMouth.at(1, 2) = "Pass-Mouth-N";
    const galaxy::RiverPlan joinedPass = galaxy::planRiver(1, 1, [&](int cx, int cy) { return passMouth.look(cx, cy); }, noPond);
    expect(joinedPass.allowed() && joinedPass.edits.size() == 1 && joinedPass.edits[0].key == "River-Vertical", "a river north of a mountain pass runs into it");
    RiverTestGrid southMouth(3, 4, "Base-77");
    southMouth.at(1, 1) = "Pass-Mouth-S";
    const galaxy::RiverPlan joinedSouth = galaxy::planRiver(1, 2, [&](int cx, int cy) { return southMouth.look(cx, cy); }, noPond);
    expect(joinedSouth.allowed() && joinedSouth.edits.size() == 1 && joinedSouth.edits[0].key == "River-Vertical", "a river south of a mountain pass runs out of it");
    passMouth.at(1, 1) = "Pass-Body";
    const galaxy::RiverPlan passBody = galaxy::planRiver(1, 1, [&](int cx, int cy) { return passMouth.look(cx, cy); }, noPond);
    expect(!passBody.allowed() && passBody.reason.find("already here") != std::string::npos, "a mountain river is left in place");
    RiverTestGrid bend(4, 4, "Base-85");
    bend.river(1, 1);
    bend.river(2, 1);
    bend.river(1, 2);
    expect(bend.at(1, 1) == "River-R-B-01" && bend.bridge(1, 1).allowed() && bend.at(1, 1) == "RiverB-R-B-01", "a bend takes a bend bridge");
    // A bridge keeps its shape: a river painted beside it does not join the closed side.
    bend.river(0, 1);
    expect(bend.at(1, 1) == "RiverB-R-B-01", "a bridge is not redrawn by its neighbours");
    expect(bend.at(0, 1) == "River-Base-01", "a river beside a bridge's closed side stays a pond");
    bend.river(1, 3);
    expect(bend.at(1, 2) == "River-Vertical-01" && bend.at(1, 3) == "River-Vertical-01", "a river joins the open side of a bridge");
    const galaxy::RiverPlan over = bend.river(1, 1);
    expect(!over.allowed() && bend.at(1, 1) == "RiverB-R-B-01", "the river brush leaves a bridge alone");

    // Recognising cells on a map by their pictures.
    galaxy::RiverCatalog catalog;
    const galaxy::SectionStamp grassStamp = galaxy::loadSectionStamp(buildSct(3, 16, 16, 1, 85, 167));
    const galaxy::SectionStamp bigStamp = galaxy::loadSectionStamp(buildSct(3, 32, 32, 1, 85, 12));
    const galaxy::SectionStamp riverStamp = galaxy::loadSectionStamp(buildSct(3, 16, 16, 1, 40, 90));
    catalog.add(grassStamp, "Base-85");
    catalog.add(bigStamp, "Base-68");
    catalog.add(riverStamp, "River-Horizontal-01");
    galaxy::LoadedMap grassMap = blankMap(32, 167);
    expect(catalog.classify(grassMap, 0, 0).kind == galaxy::RiverCell::Kind::Land && catalog.classify(grassMap, 1, 1).kind == galaxy::RiverCell::Kind::Land, "a map cell with a section's pictures is recognised");
    galaxy::LoadedMap deepMap = blankMap(32, 12);
    expect(catalog.classify(deepMap, 1, 0).label == "Base-68", "every cell of a large stroke is recognised");
    galaxy::LoadedMap riverMap = blankMap(32, 90);
    const galaxy::RiverCell found = catalog.classify(riverMap, 0, 1);
    expect(found.kind == galaxy::RiverCell::Kind::River && found.piece.key == "River-Horizontal", "a river cell is read back as its piece");
    galaxy::LoadedMap strangeMap = blankMap(32, 3);
    expect(catalog.classify(strangeMap, 0, 0).kind == galaxy::RiverCell::Kind::Other && catalog.classify(strangeMap, 0, 0).label.empty(), "unknown pictures are not recognised");
    expect(catalog.classify(grassMap, 2, 0).kind == galaxy::RiverCell::Kind::Other && catalog.classify(grassMap, -1, 0).kind == galaxy::RiverCell::Kind::Other, "cells outside the map are not recognised");
    // Base-85 and Base-219 share their pictures. The height of the cell tells them apart.
    galaxy::RiverCatalog twins;
    twins.add(galaxy::loadSectionStamp(buildSct(3, 16, 16, 1, 85, 167)), "Base-85");
    twins.add(galaxy::loadSectionStamp(buildSct(3, 16, 16, 1, 219, 167)), "Base-219");
    galaxy::LoadedMap lowMap = blankMap(16, 167);
    std::fill(lowMap.heights.begin(), lowMap.heights.end(), static_cast<std::uint8_t>(85));
    galaxy::LoadedMap highMap = blankMap(16, 167);
    std::fill(highMap.heights.begin(), highMap.heights.end(), static_cast<std::uint8_t>(219));
    expect(twins.classify(lowMap, 0, 0).kind == galaxy::RiverCell::Kind::Land, "a cell at height 85 is Base-85");
    expect(twins.classify(highMap, 0, 0).kind == galaxy::RiverCell::Kind::Other && twins.classify(highMap, 0, 0).label == "Base-219", "a cell at height 219 is Base-219 even though the pictures match");
    std::fill(lowMap.heights.begin(), lowMap.heights.end(), static_cast<std::uint8_t>(90));
    expect(twins.classify(lowMap, 0, 0).kind == galaxy::RiverCell::Kind::Land, "a slightly raised Base-85 cell is still Base-85");
    grassMap.tileImages.assign(2048, 167);
    grassMap.tileCount = 2;
    grassMap.indices[0] = 1;
    grassMap.tileImages[1024 + 7] = 5;
    expect(catalog.classify(grassMap, 0, 0).kind == galaxy::RiverCell::Kind::Other && catalog.classify(grassMap, 1, 0).kind == galaxy::RiverCell::Kind::Land, "one changed tile makes the cell unrecognised");
}

void testRidges() {
    using galaxy::kRiverBottom;
    using galaxy::kRiverLeft;
    using galaxy::kRiverRight;
    using galaxy::kRiverTop;

    // Piece names.
    const galaxy::RiverPiece end = galaxy::parseRidgePiece("Ridge-End-B-02");
    expect(end.valid && end.flexible && end.sides == kRiverBottom && end.key == "Ridge-End-B" && end.family == galaxy::LineFamily::Ridge, "Ridge-End-B leaves through the bottom");
    expect(galaxy::parseRidgePiece("Ridge-Base").valid && galaxy::parseRidgePiece("Ridge-Base").sides == 0, "Ridge-Base stands alone");
    expect(galaxy::parseRidgePiece("Ridge-Horizontal-03").sides == (kRiverLeft | kRiverRight) && galaxy::parseRidgePiece("Ridge-Vertical-04").sides == (kRiverTop | kRiverBottom), "straight ridges");
    expect(galaxy::parseRidgePiece("Ridge-Corner-T-R").sides == (kRiverTop | kRiverRight) && galaxy::parseRidgePiece("Ridge-Corner-L-B").sides == (kRiverLeft | kRiverBottom), "corners name their sides");
    expect(galaxy::parseRidgePiece("Ridge-3Way-L-R-B").sides == (kRiverLeft | kRiverRight | kRiverBottom) && galaxy::parseRidgePiece("Ridge-4Way").sides == galaxy::kRiverAllSides, "junctions");
    const galaxy::RiverPiece ridgeMouth = galaxy::parseRidgePiece("Ridge-Mouth-T");
    expect(ridgeMouth.valid && ridgeMouth.mouth && !ridgeMouth.flexible && ridgeMouth.sides == kRiverBottom, "Ridge-Mouth-T has high ground on top and the ridge below");
    expect(galaxy::parseRidgePiece("Ridge-Mouth-R").sides == kRiverLeft, "Ridge-Mouth-R takes the ridge from the left");
    const galaxy::RiverPiece spacerPiece = galaxy::parseRidgePiece("Ridge-L_R-Spacer-01");
    expect(spacerPiece.valid && spacerPiece.bridge && !spacerPiece.flexible && spacerPiece.sides == (kRiverLeft | kRiverRight), "Ridge-L_R-Spacer is a fixed piece");
    expect(galaxy::parseRidgePiece("Ridge-T_B-Spacer-01").sides == (kRiverTop | kRiverBottom), "Ridge-T_B-Spacer joins top and bottom");
    expect(!galaxy::parseRidgePiece("River-Horizontal-01").valid && !galaxy::parseRiverPiece("Ridge-Horizontal-01").valid && !galaxy::parseRidgePiece("Ridge-Weird").valid, "rivers and ridges keep their own names");

    // The piece for every set of sides exists, and ridges end instead of carrying on.
    expect(galaxy::ridgeKeyForSides(0) == "Ridge-Base" && galaxy::ridgeKeyForSides(kRiverTop) == "Ridge-End-T" && galaxy::ridgeKeyForSides(kRiverLeft) == "Ridge-End-L", "one side is an end");
    expect(galaxy::ridgeKeyForSides(kRiverTop | kRiverBottom) == "Ridge-Vertical" && galaxy::ridgeKeyForSides(kRiverLeft | kRiverRight) == "Ridge-Horizontal", "opposite sides are straight");
    expect(galaxy::ridgeKeyForSides(kRiverTop | kRiverRight) == "Ridge-Corner-T-R" && galaxy::ridgeKeyForSides(kRiverRight | kRiverBottom) == "Ridge-Corner-R-B"
            && galaxy::ridgeKeyForSides(kRiverLeft | kRiverBottom) == "Ridge-Corner-L-B" && galaxy::ridgeKeyForSides(kRiverTop | kRiverLeft) == "Ridge-Corner-T-L",
        "all four corners");
    expect(galaxy::ridgeKeyForSides(galaxy::kRiverAllSides) == "Ridge-4Way" && galaxy::ridgeKeyForSides(kRiverTop | kRiverLeft | kRiverRight) == "Ridge-3Way-T-L-R", "junctions follow their sides");
    for (int sides = 0; sides < 16; ++sides) {
        const galaxy::RiverPiece piece = galaxy::parseRidgePiece(galaxy::ridgeKeyForSides(sides));
        expect(piece.valid && piece.flexible && piece.sides == sides, "every side set has a ridge piece that matches it");
    }
    expect(galaxy::ridgeSpacerKey(galaxy::parseRidgePiece("Ridge-Vertical-02")) == "Ridge-T_B-Spacer", "a spacer fills a vertical ridge");
    expect(galaxy::ridgeSpacerKey(galaxy::parseRidgePiece("Ridge-Horizontal-01")) == "Ridge-L_R-Spacer", "a spacer fills a horizontal ridge");
    expect(galaxy::ridgeSpacerKey(galaxy::parseRidgePiece("Ridge-End-T-01")).empty() && galaxy::ridgeSpacerKey(galaxy::parseRidgePiece("Ridge-Corner-T-R")).empty()
            && galaxy::ridgeSpacerKey(galaxy::parseRidgePiece("Ridge-4Way")).empty() && galaxy::ridgeSpacerKey(galaxy::parseRidgePiece("Ridge-Mouth-B")).empty()
            && galaxy::ridgeSpacerKey(galaxy::parseRidgePiece("Ridge-T_B-Spacer-01")).empty(),
        "only straight ridges take a spacer");

    // Cells.
    const galaxy::RiverCell cliff = galaxy::classifyRiverLabel("Cliff-High-L-02");
    expect(cliff.kind == galaxy::RiverCell::Kind::Cliff && cliff.waterSide == kRiverLeft, "a straight cliff takes a mouth");
    expect(galaxy::classifyRiverLabel("Cliff-High-BL-01").kind == galaxy::RiverCell::Kind::Other && galaxy::classifyRiverLabel("Cliff-Low-TL-01").kind == galaxy::RiverCell::Kind::Other, "cliff corners do not");
    expect(galaxy::classifyRiverLabel("Ridge-Corner-L-B-01").kind == galaxy::RiverCell::Kind::Ridge && galaxy::classifyRiverLabel("River-L-B-01").kind == galaxy::RiverCell::Kind::River, "ridge and river cells are told apart");

    // Drawing a ridge east.
    RiverTestGrid lone(5, 5, "Base-85");
    expect(lone.ridge(2, 2).allowed() && lone.at(2, 2) == "Ridge-Base-01", "a lone ridge stands alone");
    RiverTestGrid line(7, 5, "Base-85");
    line.ridge(1, 2);
    line.ridge(2, 2);
    expect(line.at(1, 2) == "Ridge-End-R-01" && line.at(2, 2) == "Ridge-End-L-01", "two ridge cells make two ends");
    line.ridge(3, 2);
    expect(line.at(1, 2) == "Ridge-End-R-01" && line.at(2, 2) == "Ridge-Horizontal-01" && line.at(3, 2) == "Ridge-End-L-01", "a longer ridge is straight between its ends");
    line.ridge(3, 3);
    expect(line.at(3, 2) == "Ridge-Corner-L-B-01" && line.at(3, 3) == "Ridge-End-T-01", "turning south makes a corner");
    line.ridge(4, 2);
    expect(line.at(3, 2) == "Ridge-3Way-L-R-B-01" && line.at(4, 2) == "Ridge-End-L-01", "a branch makes a 3-way");
    line.ridge(3, 1);
    expect(line.at(3, 2) == "Ridge-4Way-01", "four neighbours make the 4-way");
    const galaxy::RiverPlan again = line.ridge(3, 2);
    expect(!again.allowed() && again.reason == "A ridge is already here", "a ridge on a ridge is a no-op");

    // Mouths on cliffs.
    RiverTestGrid mesa(6, 6, "Base-85");
    for (int x = 0; x < 6; ++x) {
        mesa.at(x, 0) = "Cliff-High-T-02";
    }
    mesa.at(5, 0) = "Cliff-High-TR-01";
    mesa.at(0, 3) = "Cliff-High-L-01";
    expect(mesa.ridge(2, 0).allowed() && mesa.at(2, 0) == "Ridge-Mouth-T-01", "a ridge on Cliff-High-T is Ridge-Mouth-T");
    expect(mesa.ridge(0, 3).allowed() && mesa.at(0, 3) == "Ridge-Mouth-L-01", "a ridge on Cliff-High-L is Ridge-Mouth-L");
    const galaxy::RiverPlan cliffCorner = mesa.ridge(5, 0);
    expect(!cliffCorner.allowed() && !cliffCorner.reason.empty() && mesa.at(5, 0) == "Cliff-High-TR-01", "a ridge on a cliff corner does nothing");
    mesa.ridge(2, 1);
    mesa.ridge(2, 2);
    mesa.ridge(2, 3);
    expect(mesa.at(2, 1) == "Ridge-Vertical-01" && mesa.at(2, 2) == "Ridge-Vertical-01" && mesa.at(2, 3) == "Ridge-End-T-01", "the ridge runs away from its mouth");
    mesa.ridge(1, 3);
    expect(mesa.at(1, 3) == "Ridge-Horizontal-01" && mesa.at(0, 3) == "Ridge-Mouth-L-01" && mesa.at(2, 3) == "Ridge-Corner-T-L-01", "a second mouth joins the same ridge");
    RiverTestGrid side(5, 3, "Base-85");
    side.at(2, 0) = "Cliff-High-T-01";
    side.ridge(2, 0);
    side.ridge(1, 0);
    expect(side.at(2, 0) == "Ridge-Mouth-T-01" && side.at(1, 0) == "Ridge-Base-01", "a ridge beside a mouth's closed side leaves it alone");

    // Ridges and rivers never mix.
    RiverTestGrid mixed(8, 1, "Base-85");
    mixed.at(0, 0) = "Base-219";
    mixed.at(1, 0) = "Base-68";
    mixed.at(2, 0) = "Base-0";
    mixed.at(3, 0) = "Coast-Water-T-01";
    mixed.at(4, 0) = "River-Horizontal-01";
    mixed.at(5, 0) = "Cliff-High-BL-01";
    mixed.at(6, 0) = "Cliff-Low-TL-01";
    for (int x = 0; x < 7; ++x) {
        const std::string held = mixed.at(x, 0);
        const galaxy::RiverPlan plan = mixed.ridge(x, 0);
        expect(!plan.allowed() && !plan.reason.empty() && plan.edits.empty() && mixed.at(x, 0) == held, "ridges do nothing on " + held);
    }
    expect(galaxy::planRidge(0, 0, [&](int cx, int cy) { return mixed.look(cx, cy); }).reason.find("Base-219") != std::string::npos, "the reason names the base");
    RiverTestGrid crossed(4, 1, "Base-85");
    crossed.at(0, 0) = "Ridge-Horizontal-01";
    crossed.at(1, 0) = "Cliff-High-T-01";
    expect(!crossed.river(0, 0).allowed() && !crossed.river(1, 0).allowed() && crossed.at(0, 0) == "Ridge-Horizontal-01", "rivers do nothing on a ridge or a cliff");
    expect(!crossed.bridge(0, 0).allowed(), "a river bridge does nothing on a ridge");
    RiverTestGrid beside(4, 1, "Base-85");
    beside.river(1, 0);
    beside.ridge(2, 0);
    expect(beside.at(1, 0) == "River-Base-01" && beside.at(2, 0) == "Ridge-Base-01", "a ridge beside a river does not join it");

    // Spacers.
    RiverTestGrid gap(5, 5, "Base-85");
    gap.ridge(1, 2);
    gap.ridge(2, 2);
    gap.ridge(3, 2);
    expect(gap.spacer(2, 2).allowed() && gap.at(2, 2) == "Ridge-L_R-Spacer-01", "a spacer goes on Ridge-Horizontal");
    const galaxy::RiverPlan twice = gap.spacer(2, 2);
    expect(!twice.allowed() && twice.reason == "A spacer is already here", "a second spacer is refused");
    expect(!gap.spacer(1, 2).allowed() && gap.at(1, 2) == "Ridge-End-R-01", "an end takes no spacer");
    expect(!gap.spacer(0, 0).allowed() && gap.at(0, 0) == "Base-85", "a spacer on Base-85 does nothing");
    expect(!gap.ridge(2, 2).allowed() && gap.at(2, 2) == "Ridge-L_R-Spacer-01", "the ridge brush leaves a spacer alone");
    gap.ridge(4, 2);
    expect(gap.at(2, 2) == "Ridge-L_R-Spacer-01" && gap.at(3, 2) == "Ridge-Horizontal-01", "a spacer is not redrawn by its neighbours");
    gap.ridge(2, 3);
    expect(gap.at(2, 3) == "Ridge-Base-01", "a ridge beside a spacer's closed side stays alone");
    RiverTestGrid tall(4, 5, "Base-85");
    tall.ridge(1, 1);
    tall.ridge(1, 2);
    tall.ridge(1, 3);
    expect(tall.spacer(1, 2).allowed() && tall.at(1, 2) == "Ridge-T_B-Spacer-01", "a spacer goes on Ridge-Vertical");
    RiverTestGrid bendGrid(4, 4, "Base-85");
    bendGrid.ridge(1, 1);
    bendGrid.ridge(2, 1);
    bendGrid.ridge(1, 2);
    expect(!bendGrid.spacer(1, 1).allowed() && bendGrid.at(1, 1) == "Ridge-Corner-R-B-01", "a corner takes no spacer");
    RiverTestGrid wall(3, 3, "Base-85");
    wall.at(1, 0) = "Cliff-High-T-01";
    wall.ridge(1, 0);
    expect(!wall.spacer(1, 0).allowed() && !wall.spacer(0, 0).allowed(), "spacers refuse mouths and base tiles");
}

// A small grid of cliff and slope labels. Clicking applies a slope plan.
struct SlopeTestGrid {
    int width = 0;
    int height = 0;
    std::vector<std::string> labels;

    SlopeTestGrid(int w, int h, const std::string& fill) : width(w), height(h), labels(static_cast<std::size_t>(w * h), fill) {}

    std::string& at(int x, int y) { return labels[static_cast<std::size_t>(y * width + x)]; }

    galaxy::RiverCell look(int x, int y) const {
        if (x < 0 || y < 0 || x >= width || y >= height) {
            return galaxy::RiverCell{};
        }
        return galaxy::classifyRiverLabel(labels[static_cast<std::size_t>(y * width + x)]);
    }

    galaxy::RiverPlan slope(int x, int y, const std::function<bool(std::string_view)>& available = {}, int family = 0) {
        const galaxy::RiverPlan plan = galaxy::planSlope(x, y, [&](int cx, int cy) { return look(cx, cy); }, available, family);
        if (plan.allowed()) {
            for (const galaxy::RiverEdit& edit : plan.edits) {
                at(edit.x, edit.y) = edit.key;
            }
        }
        return plan;
    }
};

// Sea level 50: every tileset height down by 25, heights of 7 or less kept and 8 to 32 settled at 7, and the names a
// person reads moved with them.
void testHeightShift() {
    using galaxy::shiftedHeight;
    using galaxy::shiftedHeightText;
    expect(shiftedHeight(0) == 0 && shiftedHeight(1) == 1 && shiftedHeight(7) == 7, "heights of 7 or less stay");
    expect(shiftedHeight(8) == 7 && shiftedHeight(20) == 7 && shiftedHeight(27) == 7 && shiftedHeight(32) == 7, "heights 8 to 32 settle at 7");
    expect(shiftedHeight(33) == 8 && shiftedHeight(85) == 60 && shiftedHeight(219) == 194 && shiftedHeight(255) == 230, "higher heights drop by 25");
    bool rising = true;
    for (int h = 1; h < 256; ++h) {
        rising = rising && shiftedHeight(h) >= shiftedHeight(h - 1);
    }
    expect(rising, "the shift never turns a slope over");
    const auto same = [&](const char* before, const char* after) {
        expect(shiftedHeightText(before) == after, std::string(before) + " shows as " + after + ", got " + shiftedHeightText(before));
    };
    same("Base-85", "Base-60");
    same("Base-85-1", "Base-60-1");
    same("Base-0-2", "Base-0-2");
    same("Base-27", "Base-7");
    same("Base-170", "Base-145");
    same("Arm-85 Medium", "Arm-60 Medium");
    same("Mountains-85", "Mountains-60");
    same("Hill-85 16x16", "Hill-60 16x16");
    same("Pool-86 32x32", "Pool-61 32x32");
    same("Base-1 Misc 16x16", "Base-1 Misc 16x16");
    same("Slope 85 to 219", "Slope 60 to 194");
    same("Slope 85-1 to 190-2", "Slope 60-1 to 165-2");
    same("Slope 189", "Slope 164");
    same("Slope 78 to 194", "Slope 53 to 169");
    same("DESERT_BASE-80", "DESERT_BASE-55");
    same("LUSH_HILL-77_16X16", "LUSH_HILL-52_16X16");
    same("Placed Hill_21", "Placed Hill_21");
    same("Turn a Base-85 to Base-219 cliff into a slope", "Turn a Base-60 to Base-194 cliff into a slope");
    same("create_elevation 7 {", "create_elevation 7 {");
    same("Single-202-High-B", "Single-202-High-B");
}

void testSlopes() {
    using galaxy::kCornerAll;
    using galaxy::kCornerBottomLeft;
    using galaxy::kCornerBottomRight;
    using galaxy::kCornerTopLeft;
    using galaxy::kCornerTopRight;

    const galaxy::SlopeShape corner = galaxy::parseSlopeShape("Cliff-High-BL-02");
    expect(corner.valid && !corner.slope && corner.mask == kCornerBottomLeft, "Cliff-High-BL is the bottom-left high corner");
    const galaxy::SlopeShape ramp = galaxy::parseSlopeShape("Slope-High-B-TransitionL-01");
    expect(ramp.valid && ramp.slope && ramp.mask == (kCornerBottomLeft | kCornerBottomRight), "a bottom transition is still a bottom cliff");
    const galaxy::SlopeShape low = galaxy::parseSlopeShape("Slope-Low-TL");
    expect(low.valid && low.slope && low.mask == (kCornerAll & ~kCornerTopLeft), "Slope-Low-TL is high ground everywhere except the top left");
    const galaxy::SlopeShape single = galaxy::parseSlopeShape("Single-High-TR");
    expect(single.valid && single.slope && single.mask == kCornerTopRight, "Single-High-TR is the top-right high corner");
    expect(!galaxy::parseSlopeShape("Base-85").valid && !galaxy::parseSlopeShape("Coast-Water-T").valid && !galaxy::parseSlopeShape("Cliff-High-TL_and_BR").valid, "bases, coasts and diagonals are not slopes");
    expect(!galaxy::parseSlopeShape("Cliff-139-High-B").valid && !galaxy::parseSlopeShape("Cliff-139-Low-TL").valid, "Base-139 ramps are not the Base-219 slope cliffs");
    SlopeTestGrid metalRamp(3, 3, "Base-85");
    metalRamp.at(1, 1) = "Cliff-139-High-B";
    const galaxy::RiverPlan metalRefused = metalRamp.slope(1, 1);
    expect(!metalRefused.allowed() && metalRefused.reason.find("Base-85 and Base-219") != std::string::npos && metalRamp.at(1, 1) == "Cliff-139-High-B", "the 85 to 219 slopes stay off a Base-139 ramp");

    // Every cliff shape, with every way its sides can already be slopes, names a real slope tile.
    const int masks[] = {
        kCornerTopLeft | kCornerTopRight,
        kCornerBottomLeft | kCornerBottomRight,
        kCornerTopLeft | kCornerBottomLeft,
        kCornerTopRight | kCornerBottomRight,
        kCornerTopLeft,
        kCornerTopRight,
        kCornerBottomLeft,
        kCornerBottomRight,
        kCornerAll & ~kCornerTopLeft,
        kCornerAll & ~kCornerTopRight,
        kCornerAll & ~kCornerBottomLeft,
        kCornerAll & ~kCornerBottomRight,
    };
    const std::set<std::string> archive = {
        "Slope-High-T", "Slope-High-B", "Slope-High-L", "Slope-High-R",
        "Slope-High-T-TransitionL", "Slope-High-T-TransitionR",
        "Slope-High-B-TransitionL", "Slope-High-B-TransitionR",
        "Slope-High-L-TransitionT", "Slope-High-L-TransitionB",
        "Slope-High-R-TransitionT", "Slope-High-R-TransitionB",
        "Slope-High-TL", "Slope-High-TR", "Slope-High-BL", "Slope-High-BR",
        "Slope-Low-TL", "Slope-Low-TR", "Slope-Low-BL", "Slope-Low-BR",
        "Slope-Low-TL-TransitionL", "Slope-Low-TL-TransitionT",
        "Slope-Low-TR-TransitionT", "Slope-Low-TR-TransitionR",
        "Slope-Low-BL-TransitionB", "Slope-Low-BL-TransitionL",
        "Slope-Low-BR-TransitionR", "Slope-Low-BR-TransitionB",
        "Single-High-T", "Single-High-B", "Single-High-L", "Single-High-R",
        "Single-High-TL", "Single-High-TR", "Single-High-BL", "Single-High-BR",
    };
    std::set<std::string> made;
    bool roundTrip = true;
    for (const int mask : masks) {
        std::vector<int> arms;
        for (int bit = 1; bit <= galaxy::kRiverAllSides; bit <<= 1) {
            if ((galaxy::slopeCliffSides(mask) & bit) != 0) {
                arms.push_back(bit);
            }
        }
        std::vector<int> subsets{0};
        for (const int bit : arms) {
            subsets.push_back(bit);
        }
        if (arms.size() == 2) {
            subsets.push_back(arms[0] | arms[1]);
        }
        for (const int continuing : subsets) {
            const std::string name = galaxy::slopePieceName(mask, continuing);
            made.insert(name);
            const galaxy::SlopeShape parsed = galaxy::parseSlopeShape(name);
            roundTrip = roundTrip && parsed.valid && parsed.slope && parsed.mask == mask && archive.count(name) == 1;
        }
    }
    expect(roundTrip && made == archive, "every slope the brush can ask for is one of the slope tiles");

    SlopeTestGrid alone(3, 3, "Base-85");
    alone.at(1, 1) = "Cliff-High-BL";
    expect(alone.slope(1, 1).allowed() && alone.at(1, 1) == "Single-High-BL", "an isolated Cliff-High-BL becomes Single-High-BL, got " + alone.at(1, 1));
    SlopeTestGrid straight(3, 3, "Base-85");
    straight.at(1, 1) = "Cliff-High-B";
    expect(straight.slope(1, 1).allowed() && straight.at(1, 1) == "Single-High-B", "an isolated Cliff-High-B becomes Single-High-B, got " + straight.at(1, 1));
    SlopeTestGrid topRight(3, 3, "Base-85");
    topRight.at(1, 1) = "Cliff-High-TR";
    expect(topRight.slope(1, 1).allowed() && topRight.at(1, 1) == "Single-High-TR", "an isolated Cliff-High-TR becomes Single-High-TR");
    SlopeTestGrid pit(3, 3, "Base-219");
    pit.at(1, 1) = "Cliff-Low-TL";
    // GreenWorld has no Single-Low pieces, and its Slope-Low pieces crease against both cliffs when alone.
    const galaxy::RiverPlan lonePit = pit.slope(1, 1);
    expect(!lonePit.allowed() && lonePit.reason.find("Slope a cliff beside") != std::string::npos && pit.at(1, 1) == "Cliff-Low-TL",
        "an isolated Cliff-Low-TL is refused, got " + pit.at(1, 1) + ": " + lonePit.reason);
    // Archipelago has a Single-Low for each corner, so its lone low corner is a slope.
    SlopeTestGrid archPit(3, 3, "Base-194");
    archPit.at(1, 1) = "Cliff-Low-TL";
    expect(archPit.slope(1, 1, {}, 202).allowed() && archPit.at(1, 1) == "Single-202-Low-TL", "an isolated Archipelago low corner is Single-202-Low-TL, got " + archPit.at(1, 1));

    // Two bottom cliffs, clicked one after the other. The gentle sides face each other.
    SlopeTestGrid pair(5, 3, "Base-85");
    pair.at(1, 1) = "Cliff-High-B";
    pair.at(2, 1) = "Cliff-High-B";
    pair.at(3, 1) = "Cliff-High-B";
    expect(pair.slope(1, 1).allowed() && pair.at(1, 1) == "Single-High-B" && pair.at(2, 1) == "Cliff-High-B", "the first click converts only that cliff");
    expect(pair.slope(2, 1).allowed() && pair.at(1, 1) == "Slope-High-B-TransitionR" && pair.at(2, 1) == "Slope-High-B-TransitionL", "two slopes meet gently, got " + pair.at(1, 1) + " and " + pair.at(2, 1));
    expect(pair.at(3, 1) == "Cliff-High-B", "a cliff that was not clicked stays a cliff");
    expect(pair.slope(3, 1).allowed() && pair.at(1, 1) == "Slope-High-B-TransitionR" && pair.at(2, 1) == "Slope-High-B" && pair.at(3, 1) == "Slope-High-B-TransitionL", "three slopes are a transition, a ramp and a transition, got " + pair.at(1, 1) + " " + pair.at(2, 1) + " " + pair.at(3, 1));
    const galaxy::RiverPlan again = pair.slope(2, 1);
    expect(!again.allowed() && again.reason.find("already") != std::string::npos && pair.at(2, 1) == "Slope-High-B", "clicking a finished slope changes nothing");

    // A plateau corner becomes Slope-High-BL only once both arms are slopes.
    SlopeTestGrid plateau(4, 5, "Base-85");
    plateau.at(1, 2) = "Cliff-High-B";
    plateau.at(2, 2) = "Cliff-High-BL";
    plateau.at(2, 3) = "Cliff-High-L";
    expect(plateau.slope(2, 2).allowed() && plateau.at(2, 2) == "Single-High-BL" && plateau.at(1, 2) == "Cliff-High-B" && plateau.at(2, 3) == "Cliff-High-L", "clicking only the corner leaves the cliff arms alone");
    plateau.slope(1, 2);
    plateau.slope(2, 3);
    expect(plateau.at(2, 2) == "Slope-High-BL" && plateau.at(1, 2) == "Slope-High-B-TransitionR" && plateau.at(2, 3) == "Slope-High-L-TransitionT", "both arms make Slope-High-BL, got " + plateau.at(2, 2) + " " + plateau.at(1, 2) + " " + plateau.at(2, 3));

    // High-TR becomes Slope-High-TR once both arms are slopes, the same as the other high corners.
    SlopeTestGrid topRightCorner(5, 3, "Base-85");
    topRightCorner.at(2, 1) = "Cliff-High-TR";
    topRightCorner.at(3, 1) = "Cliff-High-T";
    topRightCorner.at(2, 0) = "Cliff-High-R";
    expect(topRightCorner.slope(2, 1).allowed() && topRightCorner.at(2, 1) == "Single-High-TR" && topRightCorner.at(3, 1) == "Cliff-High-T" && topRightCorner.at(2, 0) == "Cliff-High-R", "clicking only High-TR leaves its cliff arms alone");
    topRightCorner.slope(3, 1);
    topRightCorner.slope(2, 0);
    expect(topRightCorner.at(2, 1) == "Slope-High-TR" && topRightCorner.at(3, 1) == "Slope-High-T-TransitionL" && topRightCorner.at(2, 0) == "Slope-High-R-TransitionB", "both arms make Slope-High-TR, got " + topRightCorner.at(2, 1) + " " + topRightCorner.at(3, 1) + " " + topRightCorner.at(2, 0));

    // A low corner with one arm keeps that arm gentle and the other side steep. The arm is sloped first:
    // the corner alone is refused.
    SlopeTestGrid lowArm(4, 4, "Base-219");
    lowArm.at(2, 2) = "Cliff-Low-TL";
    lowArm.at(1, 2) = "Cliff-High-B";
    expect(!lowArm.slope(2, 2).allowed() && lowArm.at(2, 2) == "Cliff-Low-TL", "a low corner with no sloped arm is refused");
    lowArm.slope(1, 2);
    expect(lowArm.slope(2, 2).allowed(), "a low corner beside a sloped arm becomes a slope");
    expect(lowArm.at(2, 2) == "Slope-Low-TL-TransitionL" && lowArm.at(1, 2) == "Slope-High-B-TransitionR", "one arm of a low corner is a transition, got " + lowArm.at(2, 2) + " " + lowArm.at(1, 2));
    lowArm.at(2, 1) = "Cliff-High-R";
    lowArm.slope(2, 1);
    expect(lowArm.at(2, 2) == "Slope-Low-TL" && lowArm.at(1, 2) == "Slope-High-B-TransitionR" && lowArm.at(2, 1) == "Slope-High-R-TransitionB", "both arms of a low corner make Slope-Low, got " + lowArm.at(2, 2) + " " + lowArm.at(2, 1));

    SlopeTestGrid refused(3, 3, "Base-85");
    refused.at(0, 0) = "Base-219";
    refused.at(1, 0) = "Base-68";
    refused.at(2, 0) = "Base-0";
    refused.at(0, 1) = "Coast-Water-T";
    refused.at(1, 1) = "Ridge-Horizontal";
    const galaxy::RiverPlan land = refused.slope(1, 2);
    const galaxy::RiverPlan high = refused.slope(0, 0);
    const galaxy::RiverPlan shallow = refused.slope(1, 0);
    const galaxy::RiverPlan coast = refused.slope(0, 1);
    expect(!land.allowed() && land.reason.find("Base-85") != std::string::npos, "slopes refuse Base-85");
    expect(!high.allowed() && high.reason.find("Base-219") != std::string::npos, "slopes refuse Base-219");
    expect(!shallow.allowed() && shallow.reason.find("Base-68") != std::string::npos, "slopes refuse Base-68");
    expect(!coast.allowed() && coast.reason.find("Coast-Water-T") != std::string::npos, "slopes refuse a coast");
    expect(!refused.slope(1, 1).allowed() && refused.at(1, 1) == "Ridge-Horizontal" && refused.at(1, 2) == "Base-85", "a refused click leaves the cells alone");

    // Mars has the straight singles and no run pieces, so neighbouring slopes stay
    // singles on the 16 x 16 cells. A corner cliff is refused.
    const auto marsSlope = [](std::string_view key) {
        return key == "Single-High-B" || key == "Single-High-T" || key == "Single-High-L" || key == "Single-High-R"
            || key == "Single-High-TL" || key == "Single-High-TR" || key == "Single-High-BL" || key == "Single-High-BR";
    };
    SlopeTestGrid marsPair(4, 3, "Base-85");
    marsPair.at(1, 1) = "Cliff-High-B-01";
    marsPair.at(2, 1) = "Cliff-High-B-01";
    expect(marsPair.slope(1, 1, marsSlope).allowed() && marsPair.at(1, 1) == "Single-High-B" && marsPair.at(2, 1) == "Cliff-High-B-01", "the first Mars slope leaves the next cliff alone");
    expect(marsPair.slope(2, 1, marsSlope).allowed() && marsPair.at(1, 1) == "Single-High-B" && marsPair.at(2, 1) == "Single-High-B", "Mars slopes sit beside each other as singles, got " + marsPair.at(1, 1) + " and " + marsPair.at(2, 1));

    // Metal's Base-139 to Base-255 slopes are four straight singles. A neighbour stays
    // a cliff until it is clicked, and a corner cliff is refused.
    const auto metal255 = [](std::string_view key) {
        return key == "Single-255-High-B" || key == "Single-255-High-T" || key == "Single-255-High-L" || key == "Single-255-High-R";
    };
    SlopeTestGrid metal255Pair(4, 3, "Base-139");
    metal255Pair.at(1, 1) = "Cliff-255-High-B";
    metal255Pair.at(2, 1) = "Cliff-255-High-B";
    expect(metal255Pair.slope(1, 1, metal255, 255).allowed() && metal255Pair.at(1, 1) == "Single-255-High-B" && metal255Pair.at(2, 1) == "Cliff-255-High-B", "the first Base-255 slope leaves the next cliff alone");
    expect(metal255Pair.slope(2, 1, metal255, 255).allowed() && metal255Pair.at(1, 1) == "Single-255-High-B" && metal255Pair.at(2, 1) == "Single-255-High-B", "Base-255 slopes sit beside each other as singles");
    SlopeTestGrid metal255Corner(3, 3, "Base-139");
    metal255Corner.at(1, 1) = "Cliff-255-High-BR";
    const galaxy::RiverPlan metal255Refused = metal255Corner.slope(1, 1, metal255, 255);
    expect(!metal255Refused.allowed() && metal255Refused.reason.find("straight cliffs") != std::string::npos && metal255Corner.at(1, 1) == "Cliff-255-High-BR", "Base-255 slopes refuse a cliff corner");
    SlopeTestGrid metal255Plain(3, 3, "Base-85");
    metal255Plain.at(1, 1) = "Cliff-High-B";
    const galaxy::RiverPlan metal255Wrong = metal255Plain.slope(1, 1, metal255, 255);
    expect(!metal255Wrong.allowed() && metal255Wrong.reason.find("Base-139 and Base-255") != std::string::npos && metal255Plain.at(1, 1) == "Cliff-High-B", "the Base-255 slopes stay off a Base-219 cliff");
    SlopeTestGrid plainOn255(3, 3, "Base-139");
    plainOn255.at(1, 1) = "Cliff-255-High-B";
    const galaxy::RiverPlan plainRefused = plainOn255.slope(1, 1);
    expect(!plainRefused.allowed() && plainRefused.reason.find("Base-85 and Base-219") != std::string::npos && plainOn255.at(1, 1) == "Cliff-255-High-B", "the Base-219 slopes stay off a Base-255 cliff");

    // Metal's Bridge 139: a bridge starts on a straight high coast, runs straight over the dark water, and splits
    // into junctions. A lone piece sits on open dark water, and a corner is never made.
    {
        SlopeTestGrid sea(5, 5, "Base-0-2");
        const auto bridge = [&](int x, int y) {
            const galaxy::RiverPlan plan = galaxy::planMetalBridge(x, y, [&](int cx, int cy) { return sea.look(cx, cy); });
            if (plan.allowed()) {
                for (const galaxy::RiverEdit& edit : plan.edits) {
                    sea.at(edit.x, edit.y) = edit.key;
                }
            }
            return plan;
        };
        sea.at(2, 4) = "Cliff-Ramp-High-B";
        sea.at(0, 4) = "Cliff-Ramp-High-BR";
        expect(bridge(2, 4).allowed() && sea.at(2, 4) == "Bridge139-Mouth-B" && sea.at(2, 3) == "Bridge139-B", "a bridge starts on the high coast with its first deck");
        expect(bridge(2, 2).allowed() && sea.at(2, 3) == "Bridge139-T-B" && sea.at(2, 2) == "Bridge139-B", "the next deck carries the bridge straight on");
        expect(bridge(1, 2).allowed() && sea.at(2, 2) == "Bridge139-B" && sea.at(1, 2) == "Bridge139-Lone",
            "a deck beside a bridge's end does not bend it, and stands alone");
        expect(bridge(3, 3).allowed() && sea.at(2, 3) == "Bridge139-T-R-B" && sea.at(3, 3) == "Bridge139-L", "a deck beside a straight run makes a 3-way junction");
        expect(!bridge(0, 4).allowed(), "a bridge does not start on a coast corner");
        SlopeTestGrid open(3, 3, "Base-0-2");
        const galaxy::RiverPlan lone = galaxy::planMetalBridge(1, 1, [&](int cx, int cy) { return open.look(cx, cy); });
        expect(lone.allowed() && lone.edits.size() == 1 && lone.edits[0].key == "Bridge139-Lone", "a bridge on open dark water is a lone piece");
        SlopeTestGrid blue(3, 3, "Base-0");
        expect(!galaxy::planMetalBridge(1, 1, [&](int cx, int cy) { return blue.look(cx, cy); }).allowed(), "bridges stay off Metal's blue water");
        expect(galaxy::metalBridgeKey(galaxy::kRiverTop | galaxy::kRiverRight).empty() && galaxy::parseMetalBridgePiece("Bridge139-Mouth-L").sides == galaxy::kRiverRight
            && galaxy::parseMetalBridgePiece("Bridge139-T-R-B-L").sides == galaxy::kRiverAllSides, "bridge names read back to their sides");
    }

    // Metal's walls: Wall 85 starts from Base-219 cliffs, two walls from a cliff corner, and bends freely.
    {
        SlopeTestGrid ground(5, 5, "Base-85");
        const galaxy::MetalLineRules rules = galaxy::metalWall85Rules();
        const auto wall = [&](int x, int y) {
            const galaxy::RiverPlan plan = galaxy::planMetalLine(rules, x, y, [&](int cx, int cy) { return ground.look(cx, cy); });
            if (plan.allowed()) {
                for (const galaxy::RiverEdit& edit : plan.edits) {
                    ground.at(edit.x, edit.y) = edit.key;
                }
            }
            return plan;
        };
        ground.at(4, 4) = "Cliff-High-BR-02";
        ground.at(2, 0) = "Cliff-High-T";
        expect(wall(4, 4).allowed() && ground.at(4, 4) == "Wall85-Mouth-BR" && ground.at(4, 3) == "Wall85-B" && ground.at(3, 4) == "Wall85-R",
            "a cliff corner starts two walls");
        expect(wall(2, 0).allowed() && ground.at(2, 0) == "Wall85-Mouth-T" && ground.at(2, 1) == "Wall85-T", "a straight cliff starts one wall");
        expect(wall(2, 4).allowed() && ground.at(3, 4) == "Wall85-R-L" && ground.at(2, 4) == "Wall85-R", "a wall carries on from its end");
        expect(wall(0, 2).allowed() && ground.at(0, 2) == "Wall85-Lone", "a wall on its own is a lone post");
        expect(wall(1, 2).allowed() && ground.at(0, 2) == "Wall85-R" && ground.at(1, 2) == "Wall85-L", "a lone post joins the next wall");
        expect(wall(2, 2).allowed() && ground.at(2, 1) == "Wall85-T-B" && ground.at(1, 2) == "Wall85-R-L" && ground.at(2, 2) == "Wall85-T-L",
            "walls turn corners and join");
        SlopeTestGrid high(3, 3, "Base-139");
        high.at(1, 0) = "Cliff-255-High-T";
        const galaxy::RiverPlan onCliff = galaxy::planMetalLine(galaxy::metalWall139Rules(), 1, 0, [&](int cx, int cy) { return high.look(cx, cy); });
        const galaxy::RiverPlan onHigh = galaxy::planMetalLine(galaxy::metalWall139Rules(), 1, 1, [&](int cx, int cy) { return high.look(cx, cy); });
        expect(!onCliff.allowed() && onHigh.allowed() && onHigh.edits[0].key == "Wall139-Lone", "Wall 139 stays on Base-139 and off its cliffs");
    }

    // Metal's ramps turn its sea cliffs, read as Cliff-Ramp-, into four straight singles. A neighbour stays a cliff,
    // a corner is refused, and the other slope buttons leave the sea cliffs alone.
    const auto metalRampKeys = [](std::string_view key) {
        return key == "Single-Ramp-High-B" || key == "Single-Ramp-High-T" || key == "Single-Ramp-High-L" || key == "Single-Ramp-High-R";
    };
    SlopeTestGrid rampPair(4, 3, "Base-139");
    rampPair.at(1, 1) = "Cliff-Ramp-High-T";
    rampPair.at(2, 1) = "Cliff-Ramp-High-T";
    expect(rampPair.slope(1, 1, metalRampKeys, galaxy::kSlopeRampFamily).allowed() && rampPair.at(1, 1) == "Single-Ramp-High-T" && rampPair.at(2, 1) == "Cliff-Ramp-High-T",
        "a ramp leaves the next sea cliff alone");
    expect(rampPair.slope(2, 1, metalRampKeys, galaxy::kSlopeRampFamily).allowed() && rampPair.at(2, 1) == "Single-Ramp-High-T", "ramps sit beside each other as singles");
    SlopeTestGrid rampCorner(3, 3, "Base-139");
    rampCorner.at(1, 1) = "Cliff-Ramp-High-BR";
    const galaxy::RiverPlan rampRefused = rampCorner.slope(1, 1, metalRampKeys, galaxy::kSlopeRampFamily);
    expect(!rampRefused.allowed() && rampRefused.reason.find("straight stretch") != std::string::npos, "ramps refuse a sea cliff corner");
    SlopeTestGrid rampOn219(3, 3, "Base-85");
    rampOn219.at(1, 1) = "Cliff-High-B";
    const galaxy::RiverPlan rampWrong = rampOn219.slope(1, 1, metalRampKeys, galaxy::kSlopeRampFamily);
    expect(!rampWrong.allowed() && rampWrong.reason.find("high coast") != std::string::npos, "ramps stay off a Base-219 cliff");
    SlopeTestGrid slopeOnSea(3, 3, "Base-139");
    slopeOnSea.at(1, 1) = "Cliff-Ramp-High-B";
    expect(!slopeOnSea.slope(1, 1).allowed() && !slopeOnSea.slope(1, 1, metal255, 255).allowed(), "the slope buttons stay off the sea cliffs");

    // Lush Base-77 to Base-183 slopes are four straight singles. A neighbour stays
    // a cliff until it is clicked, and a corner cliff is refused.
    const auto lush183 = [](std::string_view key) {
        return key == "Single-183-High-B" || key == "Single-183-High-T" || key == "Single-183-High-L" || key == "Single-183-High-R";
    };
    const galaxy::SlopeShape lushCliffShape = galaxy::parseSlopeShape("Cliff-183-High-B-01", 183);
    expect(lushCliffShape.valid && !lushCliffShape.slope && lushCliffShape.mask == (kCornerBottomLeft | kCornerBottomRight), "Lush slopes read the Cliff-183 cliff");
    expect(!galaxy::parseSlopeShape("Cliff-High-B-01", 183).valid && !galaxy::parseSlopeShape("Cliff-255-High-B", 183).valid, "Lush slopes ignore the plain cliff and the Base-255 cliff");
    expect(galaxy::slopePieceName(kCornerTopLeft | kCornerTopRight, 0, 183) == "Single-183-High-T"
        && galaxy::slopePieceName(kCornerTopLeft | kCornerBottomLeft, 0, 183) == "Single-183-High-L"
        && galaxy::slopePieceName(kCornerTopRight | kCornerBottomRight, 0, 183) == "Single-183-High-R", "Lush straight cliffs become Single-183 slopes");
    SlopeTestGrid lushPair(4, 3, "Base-77");
    lushPair.at(1, 1) = "Cliff-183-High-B-01";
    lushPair.at(2, 1) = "Cliff-183-High-B-01";
    expect(lushPair.slope(1, 1, lush183, 183).allowed() && lushPair.at(1, 1) == "Single-183-High-B" && lushPair.at(2, 1) == "Cliff-183-High-B-01", "the first Lush slope leaves the next cliff alone");
    expect(lushPair.slope(2, 1, lush183, 183).allowed() && lushPair.at(1, 1) == "Single-183-High-B" && lushPair.at(2, 1) == "Single-183-High-B", "Lush slopes sit beside each other as singles");
    SlopeTestGrid lushCorner(3, 3, "Base-77");
    lushCorner.at(1, 1) = "Cliff-183-High-BL-01";
    const galaxy::RiverPlan lushRefused = lushCorner.slope(1, 1, lush183, 183);
    expect(!lushRefused.allowed() && lushRefused.reason.find("straight") != std::string::npos && lushCorner.at(1, 1) == "Cliff-183-High-BL-01", "Lush slopes refuse a cliff corner");
    SlopeTestGrid lushLand(3, 3, "Base-77");
    const galaxy::RiverPlan lushFlat = lushLand.slope(1, 1, lush183, 183);
    expect(!lushFlat.allowed() && lushFlat.reason.find("Base-77 and Base-183") != std::string::npos, "Lush slopes only go on the Base-183 cliff");
    SlopeTestGrid marsCorner(3, 3, "Base-85");
    marsCorner.at(1, 1) = "Cliff-Low-BR-01";
    const galaxy::RiverPlan marsLow = marsCorner.slope(1, 1, marsSlope);
    expect(!marsLow.allowed() && marsLow.reason.find("Cliff-Low-BR") != std::string::npos && marsLow.reason.find("straight") != std::string::npos, "a Mars low corner is refused, got " + marsLow.reason);
    marsCorner.at(1, 1) = "Cliff-High-BL-01";
    const galaxy::RiverPlan marsHigh = marsCorner.slope(1, 1, marsSlope);
    expect(!marsHigh.allowed() && marsHigh.reason.find("Cliff-High-BL") != std::string::npos && marsCorner.at(1, 1) == "Cliff-High-BL-01", "a Mars high corner is refused");

    // Desert Base-80 to Base-155 slopes are the Mars set: straight singles stay
    // singles beside each other, and a corner cliff is refused. The upper
    // Cliff-230 pieces are a different cliff and stay out of this brush.
    const auto desert155 = [](std::string_view key) {
        return key == "Single-155-High-B" || key == "Single-155-High-T" || key == "Single-155-High-L" || key == "Single-155-High-R"
            || key == "Single-155-High-TL" || key == "Single-155-High-TR" || key == "Single-155-High-BL" || key == "Single-155-High-BR";
    };
    const galaxy::SlopeShape desertCliff = galaxy::parseSlopeShape("Cliff-High-B-01", 155);
    expect(desertCliff.valid && !desertCliff.slope && desertCliff.mask == (kCornerBottomLeft | kCornerBottomRight), "Desert slopes read the plain Base-155 cliff");
    const galaxy::SlopeShape desertCornerSlope = galaxy::parseSlopeShape("Single-155-High-BR", 155);
    expect(desertCornerSlope.valid && desertCornerSlope.slope && desertCornerSlope.mask == kCornerBottomRight, "a Desert corner single is the bottom-right high corner");
    expect(!galaxy::parseSlopeShape("Cliff-230-High-B", 155).valid, "Desert slopes ignore the Base-230 cliff");
    SlopeTestGrid desertPair(4, 3, "Base-80");
    desertPair.at(1, 1) = "Cliff-High-B-01";
    desertPair.at(2, 1) = "Cliff-High-B-01";
    expect(desertPair.slope(1, 1, desert155, 155).allowed() && desertPair.at(1, 1) == "Single-155-High-B" && desertPair.at(2, 1) == "Cliff-High-B-01", "the first Desert slope leaves the next cliff alone");
    expect(desertPair.slope(2, 1, desert155, 155).allowed() && desertPair.at(1, 1) == "Single-155-High-B" && desertPair.at(2, 1) == "Single-155-High-B", "Desert slopes sit beside each other as singles");
    SlopeTestGrid desertCorner(3, 3, "Base-80");
    desertCorner.at(1, 1) = "Cliff-High-BL-01";
    const galaxy::RiverPlan desertHigh = desertCorner.slope(1, 1, desert155, 155);
    expect(!desertHigh.allowed() && desertHigh.reason.find("straight") != std::string::npos && desertCorner.at(1, 1) == "Cliff-High-BL-01", "Desert slopes refuse a high corner");
    desertCorner.at(1, 1) = "Cliff-Low-BR-01";
    const galaxy::RiverPlan desertLow = desertCorner.slope(1, 1, desert155, 155);
    expect(!desertLow.allowed() && desertLow.reason.find("Cliff-Low-BR") != std::string::npos && desertLow.reason.find("straight") != std::string::npos, "Desert slopes refuse a low corner");
    SlopeTestGrid desertUpper(3, 3, "Base-155");
    desertUpper.at(1, 1) = "Cliff-230-High-B";
    const galaxy::RiverPlan desertMesa = desertUpper.slope(1, 1, desert155, 155);
    expect(!desertMesa.allowed() && desertMesa.reason.find("Base-80 and Base-155") != std::string::npos && desertUpper.at(1, 1) == "Cliff-230-High-B", "the Base-155 slopes stay off a Base-230 cliff");
    SlopeTestGrid desertLand(3, 3, "Base-80");
    const galaxy::RiverPlan desertRefused = desertLand.slope(1, 1, desert155, 155);
    expect(!desertRefused.allowed() && desertRefused.reason.find("Base-80 and Base-155") != std::string::npos && desertLand.at(1, 1) == "Base-80", "Desert slopes refuse Base-80");
    SlopeTestGrid plainOnMesa(3, 3, "Base-155");
    plainOnMesa.at(1, 1) = "Cliff-230-High-B";
    const galaxy::RiverPlan plainMesa = plainOnMesa.slope(1, 1);
    expect(!plainMesa.allowed() && plainMesa.reason.find("Base-85 and Base-219") != std::string::npos && plainOnMesa.at(1, 1) == "Cliff-230-High-B", "the Base-219 slopes stay off a Desert Base-230 cliff");

    // Desert Base-155 to Base-230 slopes read Cliff-230 and stay singles. They
    // leave the plain Base-80 cliffs alone.
    const auto desert230 = [](std::string_view key) {
        return key == "Single-230-High-B" || key == "Single-230-High-T" || key == "Single-230-High-L" || key == "Single-230-High-R"
            || key == "Single-230-High-TL" || key == "Single-230-High-TR" || key == "Single-230-High-BL" || key == "Single-230-High-BR";
    };
    const galaxy::SlopeShape mesaCliff = galaxy::parseSlopeShape("Cliff-230-High-B", 230);
    expect(mesaCliff.valid && !mesaCliff.slope && mesaCliff.mask == (kCornerBottomLeft | kCornerBottomRight), "the upper Desert slopes read Cliff-230-High-B");
    expect(!galaxy::parseSlopeShape("Cliff-High-B", 230).valid && !galaxy::parseSlopeShape("Cliff-255-High-B", 230).valid, "the upper Desert slopes ignore the other cliff families");
    SlopeTestGrid mesaPair(4, 3, "Base-155");
    mesaPair.at(1, 1) = "Cliff-230-High-B-01";
    mesaPair.at(2, 1) = "Cliff-230-High-B-01";
    expect(mesaPair.slope(1, 1, desert230, 230).allowed() && mesaPair.at(1, 1) == "Single-230-High-B" && mesaPair.at(2, 1) == "Cliff-230-High-B-01", "the first upper Desert slope leaves the next cliff alone");
    expect(mesaPair.slope(2, 1, desert230, 230).allowed() && mesaPair.at(1, 1) == "Single-230-High-B" && mesaPair.at(2, 1) == "Single-230-High-B", "upper Desert slopes sit beside each other as singles");
    SlopeTestGrid mesaCorner(3, 3, "Base-155");
    mesaCorner.at(1, 1) = "Cliff-230-High-BL";
    const galaxy::RiverPlan mesaRefused = mesaCorner.slope(1, 1, desert230, 230);
    expect(!mesaRefused.allowed() && mesaRefused.reason.find("straight") != std::string::npos && mesaCorner.at(1, 1) == "Cliff-230-High-BL", "the upper Desert slopes refuse a corner");
    SlopeTestGrid mesaOnLower(3, 3, "Base-80");
    mesaOnLower.at(1, 1) = "Cliff-High-B";
    const galaxy::RiverPlan mesaLower = mesaOnLower.slope(1, 1, desert230, 230);
    expect(!mesaLower.allowed() && mesaLower.reason.find("Base-155 and Base-230") != std::string::npos && mesaOnLower.at(1, 1) == "Cliff-High-B", "the upper Desert slopes stay off a Base-155 cliff");

    const auto everySlope = [](std::string_view) { return true; };
    SlopeTestGrid stillJoins(4, 3, "Base-85");
    stillJoins.at(1, 1) = "Cliff-High-B";
    stillJoins.at(2, 1) = "Cliff-High-B";
    stillJoins.slope(1, 1, everySlope);
    expect(stillJoins.slope(2, 1, everySlope).allowed() && stillJoins.at(1, 1) == "Slope-High-B-TransitionR" && stillJoins.at(2, 1) == "Slope-High-B-TransitionL", "a full slope set still joins neighbours");

    // Archipelago slopes read the plain Base-78 cliffs and use family 202 in the slope names.
    const galaxy::SlopeShape archCliff = galaxy::parseSlopeShape("Cliff-High-B", 202);
    expect(archCliff.valid && !archCliff.slope && archCliff.mask == (kCornerBottomLeft | kCornerBottomRight), "Archipelago slopes read Cliff-High-B");
    const galaxy::SlopeShape archRamp = galaxy::parseSlopeShape("Slope-202-High-B-TransitionL-01", 202);
    expect(archRamp.valid && archRamp.slope && archRamp.mask == (kCornerBottomLeft | kCornerBottomRight), "a family 202 transition keeps the bottom cliff");
    expect(!galaxy::parseSlopeShape("Cliff-High-B", 255).valid, "family 255 still ignores a plain cliff");
    SlopeTestGrid archPair(4, 3, "Base-86");
    archPair.at(1, 1) = "Cliff-High-B";
    archPair.at(2, 1) = "Cliff-High-B";
    expect(archPair.slope(1, 1, {}, 202).allowed() && archPair.at(1, 1) == "Single-202-High-B" && archPair.at(2, 1) == "Cliff-High-B", "the first Archipelago slope leaves the next cliff alone");
    expect(archPair.slope(2, 1, {}, 202).allowed() && archPair.at(1, 1) == "Slope-202-High-B-TransitionR" && archPair.at(2, 1) == "Slope-202-High-B-TransitionL", "Archipelago slopes meet as family 202 transitions");
    SlopeTestGrid archWrong(3, 3, "Base-85");
    archWrong.at(1, 1) = "Cliff-255-High-B";
    const galaxy::RiverPlan archRefused = archWrong.slope(1, 1, {}, 202);
    expect(!archRefused.allowed() && archRefused.reason.find("Base-78 and Base-194") != std::string::npos && archWrong.at(1, 1) == "Cliff-255-High-B", "Archipelago slopes stay off a Base-255 cliff");

    const galaxy::SlopeShape archSingleLow = galaxy::parseSlopeShape("Single-202-Low-BR-01", 202);
    expect(archSingleLow.valid && archSingleLow.slope && archSingleLow.mask == (kCornerAll & ~kCornerBottomRight), "a family 202 single low corner is the bottom-right notch");
    SlopeTestGrid archAlone(3, 3, "Base-86");
    archAlone.at(1, 1) = "Cliff-Low-BR";
    expect(archAlone.slope(1, 1, {}, 202).allowed() && archAlone.at(1, 1) == "Single-202-Low-BR", "an isolated Archipelago low corner is a single, got " + archAlone.at(1, 1));
    SlopeTestGrid archArm(4, 4, "Base-86");
    archArm.at(2, 2) = "Cliff-High-TL";
    archArm.at(1, 2) = "Cliff-High-T";
    expect(archArm.slope(2, 2, {}, 202).allowed() && archArm.at(2, 2) == "Single-202-High-TL" && archArm.at(1, 2) == "Cliff-High-T", "the first Archipelago corner leaves its arm alone");
    expect(archArm.slope(1, 2, {}, 202).allowed() && archArm.at(2, 2) == "Slope-202-High-TL-TransitionL" && archArm.at(1, 2) == "Slope-202-High-T-TransitionR", "one arm uses the Archipelago corner transition, got " + archArm.at(2, 2) + " and " + archArm.at(1, 2));
    // SnowyEvergreen's ramps read its plain Base-85 to Base-189 cliffs and use family 189 in the ramp names. A run three
    // cells long has a start, a middle and an end, and corners take the one-armed pieces like Archipelago's.
    const int snow = galaxy::kSlopeSnowFamily;
    SlopeTestGrid snowRun(5, 3, "Base-85");
    snowRun.at(1, 1) = "Cliff-High-B";
    snowRun.at(2, 1) = "Cliff-High-B";
    snowRun.at(3, 1) = "Cliff-High-B";
    expect(snowRun.slope(1, 1, {}, snow).allowed() && snowRun.at(1, 1) == "Single-189-High-B", "the first SnowyEvergreen ramp is a single, got " + snowRun.at(1, 1));
    snowRun.slope(2, 1, {}, snow);
    snowRun.slope(3, 1, {}, snow);
    expect(snowRun.at(1, 1) == "Slope-189-High-B-TransitionR" && snowRun.at(2, 1) == "Slope-189-High-B" && snowRun.at(3, 1) == "Slope-189-High-B-TransitionL",
        "a SnowyEvergreen ramp three cells wide is a start, a middle and an end, got " + snowRun.at(1, 1) + ", " + snowRun.at(2, 1) + " and " + snowRun.at(3, 1));
    SlopeTestGrid snowArm(4, 4, "Base-189");
    snowArm.at(2, 2) = "Cliff-High-TL";
    snowArm.at(1, 2) = "Cliff-High-T";
    snowArm.slope(2, 2, {}, snow);
    expect(snowArm.slope(1, 2, {}, snow).allowed() && snowArm.at(2, 2) == "Slope-189-High-TL-TransitionL" && snowArm.at(1, 2) == "Slope-189-High-T-TransitionR",
        "one arm of a SnowyEvergreen ramp corner uses its corner transition, got " + snowArm.at(2, 2) + " and " + snowArm.at(1, 2));
    SlopeTestGrid snowNotch(3, 3, "Base-189");
    snowNotch.at(1, 1) = "Cliff-Low-BR";
    expect(snowNotch.slope(1, 1, {}, snow).allowed() && snowNotch.at(1, 1) == "Single-189-Low-BR", "an isolated SnowyEvergreen low corner is a single ramp, got " + snowNotch.at(1, 1));
    // SnowyEvergreen's ramps up to Base-255 read its Base-189 to Base-255 cliffs, labelled Cliff-Snow255, and use the word
    // Snow255 in the ramp names, so neither SnowyEvergreen ramp button turns the other's cliffs.
    const int peak = galaxy::kSlopeSnowPeakFamily;
    SlopeTestGrid peakRun(5, 3, "Base-189");
    peakRun.at(1, 1) = "Cliff-Snow255-High-T";
    peakRun.at(2, 1) = "Cliff-Snow255-High-T";
    peakRun.at(3, 1) = "Cliff-Snow255-High-T";
    expect(peakRun.slope(1, 1, {}, peak).allowed() && peakRun.at(1, 1) == "Single-Snow255-High-T", "the first SnowyEvergreen Base-255 ramp is a single, got " + peakRun.at(1, 1));
    peakRun.slope(2, 1, {}, peak);
    peakRun.slope(3, 1, {}, peak);
    expect(peakRun.at(1, 1) == "Slope-Snow255-High-T-TransitionR" && peakRun.at(2, 1) == "Slope-Snow255-High-T" && peakRun.at(3, 1) == "Slope-Snow255-High-T-TransitionL",
        "a SnowyEvergreen Base-255 ramp three cells wide is a start, a middle and an end, got " + peakRun.at(1, 1) + ", " + peakRun.at(2, 1) + " and " + peakRun.at(3, 1));
    SlopeTestGrid peakNotch(3, 3, "Base-255");
    peakNotch.at(1, 1) = "Cliff-Snow255-Low-TL";
    expect(peakNotch.slope(1, 1, {}, peak).allowed() && peakNotch.at(1, 1) == "Single-Snow255-Low-TL", "an isolated SnowyEvergreen Base-255 low corner is a single ramp, got " + peakNotch.at(1, 1));
    SlopeTestGrid crossed(3, 3, "Base-189");
    crossed.at(1, 1) = "Cliff-High-B";
    crossed.at(2, 1) = "Cliff-Snow255-High-B";
    expect(!crossed.slope(1, 1, {}, peak).allowed() && !crossed.slope(2, 1, {}, snow).allowed() && crossed.at(1, 1) == "Cliff-High-B" && crossed.at(2, 1) == "Cliff-Snow255-High-B",
        "Slope 255 leaves the Base-85 to Base-189 cliffs alone, and Slope 189 leaves the Base-189 to Base-255 cliffs alone");
    SlopeTestGrid snowOther(3, 3, "Base-189");
    snowOther.at(1, 1) = "Cliff-Other-High-B";
    const galaxy::RiverPlan snowRefused = snowOther.slope(1, 1, {}, snow);
    expect(!snowRefused.allowed() && snowRefused.reason.find("Base-85 and Base-189") != std::string::npos && snowOther.at(1, 1) == "Cliff-Other-High-B",
        "SnowyEvergreen ramps stay off its other cliffs, such as Base-189 up to Base-255");
    // Evergreen's ramps, Base-85-1 up to Base-190-2, family 190. The set has no run ends and no outside corners, so a
    // run only forms between two inside corners; until then each ramp is a single.
    const int ever = galaxy::kSlopeEvergreenFamily;
    const auto everKeys = [](std::string_view key) {
        static const std::set<std::string> names = {"Single-190-High-T", "Single-190-High-B", "Single-190-High-L", "Single-190-High-R",
            "Single-190-Low-TL", "Single-190-Low-TR", "Single-190-Low-BL", "Single-190-Low-BR", "Slope-190-High-T", "Slope-190-High-B",
            "Slope-190-High-L", "Slope-190-High-R", "Slope-190-Low-BR-TransitionB", "Slope-190-Low-BR-TransitionR",
            "Slope-190-Low-BL-TransitionB", "Slope-190-Low-BL-TransitionL", "Slope-190-Low-TR-TransitionT", "Slope-190-Low-TR-TransitionR",
            "Slope-190-Low-TL-TransitionT", "Slope-190-Low-TL-TransitionL"};
        return names.count(std::string(key)) != 0;
    };
    SlopeTestGrid everBay(6, 3, "Base-190");
    everBay.at(1, 1) = "Cliff-Low-BR";
    everBay.at(2, 1) = "Cliff-High-T";
    everBay.at(3, 1) = "Cliff-High-T";
    everBay.at(4, 1) = "Cliff-Low-BL";
    expect(everBay.slope(1, 1, everKeys, ever).allowed() && everBay.at(1, 1) == "Single-190-Low-BR", "an Evergreen inside corner alone is a single ramp, got " + everBay.at(1, 1));
    expect(everBay.slope(2, 1, everKeys, ever).allowed() && everBay.at(1, 1) == "Single-190-Low-BR" && everBay.at(2, 1) == "Single-190-High-T",
        "an open Evergreen run stays singles, got " + everBay.at(1, 1) + " and " + everBay.at(2, 1));
    everBay.slope(3, 1, everKeys, ever);
    expect(everBay.at(3, 1) == "Single-190-High-T" && everBay.at(2, 1) == "Single-190-High-T", "straight Evergreen ramps side by side stay singles");
    expect(everBay.slope(4, 1, everKeys, ever).allowed() && everBay.at(1, 1) == "Slope-190-Low-BR-TransitionR" && everBay.at(2, 1) == "Slope-190-High-T"
            && everBay.at(3, 1) == "Slope-190-High-T" && everBay.at(4, 1) == "Slope-190-Low-BL-TransitionL",
        "two inside corners close an Evergreen run, got " + everBay.at(1, 1) + ", " + everBay.at(2, 1) + ", " + everBay.at(3, 1) + " and " + everBay.at(4, 1));
    // With the spliced run ends in the tileset, straight ramps side by side join into one wide ramp.
    const auto everWideKeys = [&](std::string_view key) {
        static const std::set<std::string> ends = {"Slope-190-High-T-TransitionL", "Slope-190-High-T-TransitionR", "Slope-190-High-B-TransitionL",
            "Slope-190-High-B-TransitionR", "Slope-190-High-L-TransitionT", "Slope-190-High-L-TransitionB", "Slope-190-High-R-TransitionT",
            "Slope-190-High-R-TransitionB"};
        return everKeys(key) || ends.count(std::string(key)) != 0;
    };
    SlopeTestGrid everWide(5, 3, "Base-85");
    everWide.at(1, 1) = "Cliff-High-T";
    everWide.at(2, 1) = "Cliff-High-T";
    everWide.at(3, 1) = "Cliff-High-T";
    everWide.slope(1, 1, everWideKeys, ever);
    everWide.slope(2, 1, everWideKeys, ever);
    expect(everWide.at(1, 1) == "Slope-190-High-T-TransitionR" && everWide.at(2, 1) == "Slope-190-High-T-TransitionL",
        "two Evergreen ramps side by side are one wide ramp, got " + everWide.at(1, 1) + " and " + everWide.at(2, 1));
    everWide.slope(3, 1, everWideKeys, ever);
    expect(everWide.at(1, 1) == "Slope-190-High-T-TransitionR" && everWide.at(2, 1) == "Slope-190-High-T" && everWide.at(3, 1) == "Slope-190-High-T-TransitionL",
        "three Evergreen ramps are a start, a middle and an end, got " + everWide.at(1, 1) + ", " + everWide.at(2, 1) + " and " + everWide.at(3, 1));
    SlopeTestGrid everNotch(3, 4, "Base-190");
    everNotch.at(1, 1) = "Cliff-Low-BR";
    everNotch.at(1, 2) = "Cliff-Low-TR";
    everNotch.slope(1, 1, everKeys, ever);
    expect(everNotch.slope(1, 2, everKeys, ever).allowed() && everNotch.at(1, 1) == "Slope-190-Low-BR-TransitionB" && everNotch.at(1, 2) == "Slope-190-Low-TR-TransitionT",
        "two Evergreen inside corners join each other, got " + everNotch.at(1, 1) + " and " + everNotch.at(1, 2));
    // An inside corner with a closed run on both arms keeps one arm. The other run falls back to singles.
    SlopeTestGrid everBoth(5, 5, "Base-190");
    everBoth.at(1, 1) = "Cliff-Low-BR";
    everBoth.at(2, 1) = "Cliff-High-T";
    everBoth.at(3, 1) = "Cliff-Low-BL";
    everBoth.at(1, 2) = "Cliff-High-L";
    everBoth.at(1, 3) = "Cliff-Low-TR";
    for (const auto& [cx, cy] : {std::pair{1, 1}, {2, 1}, {3, 1}, {1, 2}, {1, 3}}) {
        everBoth.slope(cx, cy, everKeys, ever);
    }
    bool everAllReal = true;
    for (const auto& [cx, cy] : {std::pair{1, 1}, {2, 1}, {3, 1}, {1, 2}, {1, 3}}) {
        everAllReal = everAllReal && everKeys(everBoth.at(cx, cy));
    }
    expect(everAllReal && everBoth.at(1, 1).find("Transition") != std::string::npos,
        "an Evergreen corner with runs on both arms keeps one, got " + everBoth.at(1, 1) + ", " + everBoth.at(2, 1) + ", " + everBoth.at(1, 2));
    SlopeTestGrid everOutside(3, 3, "Base-85");
    everOutside.at(1, 1) = "Cliff-High-TL";
    const galaxy::RiverPlan everOutsideRefused = everOutside.slope(1, 1, everKeys, ever);
    expect(!everOutsideRefused.allowed() && everOutsideRefused.reason.find("inside corners") != std::string::npos && everOutside.at(1, 1) == "Cliff-High-TL",
        "Evergreen ramps stay off outside corners");
    // Evergreen's Base-190-1 to Base-255-1 ramps: only the four straight singles, read off Cliff-Ever255 cliffs.
    const int everPeak = galaxy::kSlopeEvergreenPeakFamily;
    const auto everPeakKeys = [](std::string_view key) {
        return key == "Single-Ever255-High-T" || key == "Single-Ever255-High-B" || key == "Single-Ever255-High-L" || key == "Single-Ever255-High-R";
    };
    SlopeTestGrid everPeakPair(4, 3, "Base-190");
    everPeakPair.at(1, 1) = "Cliff-Ever255-High-T";
    everPeakPair.at(2, 1) = "Cliff-Ever255-High-T";
    everPeakPair.slope(1, 1, everPeakKeys, everPeak);
    expect(everPeakPair.slope(2, 1, everPeakKeys, everPeak).allowed() && everPeakPair.at(1, 1) == "Single-Ever255-High-T" && everPeakPair.at(2, 1) == "Single-Ever255-High-T",
        "Evergreen Base-255-1 ramps side by side stay singles, got " + everPeakPair.at(1, 1) + " and " + everPeakPair.at(2, 1));
    SlopeTestGrid everPeakCorner(3, 3, "Base-190");
    everPeakCorner.at(1, 1) = "Cliff-Ever255-Low-TL";
    expect(!everPeakCorner.slope(1, 1, everPeakKeys, everPeak).allowed() && everPeakCorner.at(1, 1) == "Cliff-Ever255-Low-TL", "Evergreen Base-255-1 ramps refuse corners");
    SlopeTestGrid everPeakCrossed(3, 3, "Base-85");
    everPeakCrossed.at(1, 1) = "Cliff-High-B";
    everPeakCrossed.at(2, 1) = "Cliff-Ever255-High-B";
    expect(!everPeakCrossed.slope(1, 1, everPeakKeys, everPeak).allowed() && !everPeakCrossed.slope(2, 1, everKeys, ever).allowed(),
        "the two Evergreen ramp buttons leave each other's cliffs alone");
    // Evergreen's Base-85-2 to Base-190-2 ramps: the family 190 shapes under the word EG2, read off Cliff-EG2 cliffs.
    const int eg2 = galaxy::kSlopeEvergreen2Family;
    const auto eg2Keys = [&](std::string_view key) {
        std::string plain(key);
        const auto at = plain.find("-EG2-");
        if (at == std::string::npos) {
            return false;
        }
        plain.replace(at, 5, "-190-");
        return everKeys(plain);
    };
    SlopeTestGrid eg2Bay(6, 3, "Base-190");
    eg2Bay.at(1, 1) = "Cliff-EG2-Low-BR";
    eg2Bay.at(2, 1) = "Cliff-EG2-High-T";
    eg2Bay.at(3, 1) = "Cliff-EG2-Low-BL";
    eg2Bay.slope(1, 1, eg2Keys, eg2);
    expect(eg2Bay.at(1, 1) == "Single-EG2-Low-BR", "an Evergreen2 inside corner alone is a single ramp, got " + eg2Bay.at(1, 1));
    eg2Bay.slope(2, 1, eg2Keys, eg2);
    expect(eg2Bay.slope(3, 1, eg2Keys, eg2).allowed() && eg2Bay.at(1, 1) == "Slope-EG2-Low-BR-TransitionR" && eg2Bay.at(2, 1) == "Slope-EG2-High-T"
            && eg2Bay.at(3, 1) == "Slope-EG2-Low-BL-TransitionL",
        "two inside corners close an Evergreen2 run, got " + eg2Bay.at(1, 1) + ", " + eg2Bay.at(2, 1) + " and " + eg2Bay.at(3, 1));
    SlopeTestGrid eg2Crossed(4, 3, "Base-85");
    eg2Crossed.at(1, 1) = "Cliff-High-B";
    eg2Crossed.at(2, 1) = "Cliff-EG2-High-B";
    expect(!eg2Crossed.slope(1, 1, eg2Keys, eg2).allowed() && !eg2Crossed.slope(2, 1, everKeys, ever).allowed(),
        "the Base-85-1 and Base-85-2 ramp buttons leave each other's cliffs alone");
    // Evergreen's Base-190-2 to Base-255-2 ramps: four straight singles read off Cliff-Stone255 cliffs.
    const int stone = galaxy::kSlopeEvergreen2PeakFamily;
    const auto stoneKeys = [](std::string_view key) { return key.starts_with("Single-Stone255-High-") && key.size() == std::string_view("Single-Stone255-High-B").size(); };
    SlopeTestGrid stonePair(4, 3, "Base-190");
    stonePair.at(1, 1) = "Cliff-Stone255-High-B";
    stonePair.at(2, 1) = "Cliff-Stone255-High-B";
    stonePair.slope(1, 1, stoneKeys, stone);
    expect(stonePair.slope(2, 1, stoneKeys, stone).allowed() && stonePair.at(1, 1) == "Single-Stone255-High-B" && stonePair.at(2, 1) == "Single-Stone255-High-B",
        "Evergreen Base-255-2 ramps are singles, got " + stonePair.at(1, 1) + " and " + stonePair.at(2, 1));
    SlopeTestGrid stoneCrossed(3, 3, "Base-190");
    stoneCrossed.at(1, 1) = "Cliff-Ever255-High-B";
    stoneCrossed.at(2, 1) = "Cliff-Stone255-High-L";
    expect(!stoneCrossed.slope(1, 1, stoneKeys, stone).allowed() && !stoneCrossed.slope(2, 1, everPeakKeys, everPeak).allowed()
            && !stoneCrossed.slope(2, 1, stoneKeys, stone).allowed() == false,
        "the two Base-255 ramp buttons leave each other's cliffs alone");
    // Evergreen's Base-85-1 to Base-190-1 ramps: four straight singles read off Cliff-Ever190 cliffs.
    const int everPlateau = galaxy::kSlopeEvergreenPlateauFamily;
    const auto plateauKeys = [](std::string_view key) { return key.starts_with("Single-Ever190-High-") && key.size() == std::string_view("Single-Ever190-High-B").size(); };
    SlopeTestGrid plateauPair(4, 3, "Base-85");
    plateauPair.at(1, 1) = "Cliff-Ever190-High-T";
    plateauPair.at(2, 1) = "Cliff-Ever190-High-T";
    plateauPair.slope(1, 1, plateauKeys, everPlateau);
    expect(plateauPair.slope(2, 1, plateauKeys, everPlateau).allowed() && plateauPair.at(1, 1) == "Single-Ever190-High-T" && plateauPair.at(2, 1) == "Single-Ever190-High-T",
        "Evergreen Base-190-1 ramps are singles, got " + plateauPair.at(1, 1) + " and " + plateauPair.at(2, 1));
    const auto plateauWideKeys = [&](std::string_view key) {
        return plateauKeys(key) || (key.starts_with("Slope-Ever190-High-") && key.find("Low") == std::string_view::npos);
    };
    SlopeTestGrid plateauWide(5, 3, "Base-85");
    plateauWide.at(1, 1) = "Cliff-Ever190-High-T";
    plateauWide.at(2, 1) = "Cliff-Ever190-High-T";
    plateauWide.at(3, 1) = "Cliff-Ever190-High-T";
    for (int cx = 1; cx <= 3; ++cx) {
        plateauWide.slope(cx, 1, plateauWideKeys, everPlateau);
    }
    expect(plateauWide.at(1, 1) == "Slope-Ever190-High-T-TransitionR" && plateauWide.at(2, 1) == "Slope-Ever190-High-T" && plateauWide.at(3, 1) == "Slope-Ever190-High-T-TransitionL",
        "Evergreen Base-190-1 ramps side by side make one wide ramp, got " + plateauWide.at(1, 1) + ", " + plateauWide.at(2, 1) + " and " + plateauWide.at(3, 1));
    SlopeTestGrid plateauCrossed(3, 3, "Base-85");
    plateauCrossed.at(1, 1) = "Cliff-High-T";
    plateauCrossed.at(2, 1) = "Cliff-Ever190-Low-TL";
    expect(!plateauCrossed.slope(1, 1, plateauKeys, everPlateau).allowed() && !plateauCrossed.slope(2, 1, plateauKeys, everPlateau).allowed()
            && !plateauCrossed.slope(2, 1, everKeys, ever).allowed(),
        "the Base-190-1 ramp button refuses other cliffs and corners, and the Base-190-2 button refuses its cliffs");
    // Quagmire's Base-85 to Base-242 ramps read its plain Cliff-High cliffs and join into wide ramps along straight cliffs.
    const int quag = galaxy::kSlopeQuagmireFamily;
    const auto quagKeys = [](std::string_view key) {
        return (key.starts_with("Single-Quag-High-") || key.starts_with("Slope-Quag-High-")) && key.find("Low") == std::string_view::npos;
    };
    SlopeTestGrid quagWide(6, 3, "Base-85");
    for (int cx = 1; cx <= 4; ++cx) {
        quagWide.at(cx, 1) = "Cliff-High-B";
    }
    for (int cx = 1; cx <= 4; ++cx) {
        quagWide.slope(cx, 1, quagKeys, quag);
    }
    expect(quagWide.at(1, 1) == "Slope-Quag-High-B-TransitionR" && quagWide.at(2, 1) == "Slope-Quag-High-B" && quagWide.at(3, 1) == "Slope-Quag-High-B"
            && quagWide.at(4, 1) == "Slope-Quag-High-B-TransitionL",
        "Quagmire ramps side by side make one wide ramp, got " + quagWide.at(1, 1) + ", " + quagWide.at(2, 1) + ", " + quagWide.at(3, 1) + " and " + quagWide.at(4, 1));
    SlopeTestGrid quagSingle(3, 3, "Base-85");
    quagSingle.at(1, 1) = "Cliff-High-L";
    expect(quagSingle.slope(1, 1, quagKeys, quag).allowed() && quagSingle.at(1, 1) == "Single-Quag-High-L", "a lone Quagmire ramp is a single, got " + quagSingle.at(1, 1));
    SlopeTestGrid quagCorner(3, 3, "Base-85");
    quagCorner.at(1, 1) = "Cliff-High-TL";
    const galaxy::RiverPlan quagCornerRefused = quagCorner.slope(1, 1, quagKeys, quag);
    expect(!quagCornerRefused.allowed() && quagCornerRefused.reason.find("Base-85 up to Base-242") != std::string::npos,
        "Quagmire ramps refuse corners");
    expect(galaxy::shiftedHeightText("Slope 85 to 242") == "Slope 60 to 217" && galaxy::shiftedHeightText("Base-242") == "Base-217",
        "Quagmire's plateau and ramp button show their real heights");
    SlopeTestGrid everOther(3, 3, "Base-85");
    everOther.at(1, 1) = "Cliff-Other-High-B";
    const galaxy::RiverPlan everOtherRefused = everOther.slope(1, 1, everKeys, ever);
    expect(!everOtherRefused.allowed() && everOtherRefused.reason.find("Base-85-1 up to Base-190-2") != std::string::npos,
        "Evergreen ramps stay off its other cliffs");
    SlopeTestGrid oneArm(4, 3, "Base-85");
    oneArm.at(2, 1) = "Cliff-High-TR";
    oneArm.at(3, 1) = "Cliff-High-T";
    oneArm.slope(2, 1);
    oneArm.slope(3, 1);
    expect(oneArm.at(2, 1) == "Single-High-TR" && oneArm.at(3, 1) == "Single-High-T", "one arm of a GreenWorld high corner stays a single, got " + oneArm.at(2, 1) + " and " + oneArm.at(3, 1));
}

// Every colour test that tells two lands of a blend apart must read each land's plain base tiles as
// that land. One that does not makes the brush misread the blend, and painting beside it breaks it up.
// The base tiles come from the favorites archive the build folder keeps; without it this is skipped.
void testBlendColours() {
    using namespace galaxy;
    const std::filesystem::path favorites = std::filesystem::path(GALAXY_SOURCE_DIR) / "build" / "GE-Favorites-RandomMapGeneratorTiles.hpi";
    if (!std::filesystem::exists(favorites)) {
        std::cout << "skipped blend colour checks: " << favorites.string() << " is missing" << std::endl;
        return;
    }
    const HpiArchive archive = HpiArchive::open(favorites);
    const auto misreads = [&](const char* base, BlendColourTest isYes, bool want, int& tiles) {
        const HpiFile* file = archive.find(std::string("sections/BaseTiles/") + base + ".sct");
        if (file == nullptr) {
            tiles = -1;
            return 0;
        }
        const SectionStamp stamp = loadSectionStamp(archive.extract(*file));
        tiles = stamp.tileCount;
        int wrong = 0;
        for (int tile = 0; tile < stamp.tileCount; ++tile) {
            wrong += isYes(stamp.tileImages.data() + static_cast<std::size_t>(tile) * 1024) != want;
        }
        return wrong;
    };
    for (const BlendColourPair& pair : kBlendColourPairs) {
        int yesTiles = 0;
        int noTiles = 0;
        const int yesWrong = misreads(pair.yesBase, pair.isYes, true, yesTiles);
        const int noWrong = misreads(pair.noBase, pair.isYes, false, noTiles);
        expect(yesTiles > 0 && noTiles > 0, std::string(pair.blend) + " blend colour check finds both base sections");
        expect(yesWrong == 0, std::string(pair.blend) + " blend colour test reads " + std::to_string(yesWrong) + " of "
            + std::to_string(yesTiles) + " " + pair.yesBase + " tiles as the other land");
        expect(noWrong == 0, std::string(pair.blend) + " blend colour test reads " + std::to_string(noWrong) + " of "
            + std::to_string(noTiles) + " " + pair.noBase + " tiles as the other land");
    }
}

// Random map scripts: the reader, the generator on a plain grid, the brush canvas,
// and, when the build folder has the random map tileset, a whole map planned from it.
galaxy::RmsScript readScript(const std::string& text, std::uint32_t seed = 7, std::vector<std::string> conditions = {}) {
    std::mt19937 rng(seed);
    galaxy::RmsScriptSettings settings;
    settings.conditions = std::move(conditions);
    return galaxy::readRandomMapScript(text, settings, rng);
}

bool hasMessage(const std::vector<galaxy::RmsMessage>& messages, int line, const std::string& part) {
    for (const galaxy::RmsMessage& message : messages) {
        if ((line == 0 || message.line == line) && message.text.find(part) != std::string::npos) {
            return true;
        }
    }
    return false;
}

void testRmsReader() {
    using namespace galaxy;
    {
        const RmsScript script = readScript(
            "/* A /* nested */ comment */\n"
            "<LAND_GENERATION>\n"
            "base_terrain GREENWORLD_BASE-0\n"
            "create_land {\n"
            "  terrain_type LAVA_BASE-61\n"
            "  land_percent 25\n"
            "  land_position 50 50\n"
            "}\n");
        expect(script.messages.empty(), "a clean script has no notes");
        expect(script.commands.size() == 2, "base_terrain and create_land are read");
        expect(script.commands.size() == 2 && script.commands[1].section == "LAND_GENERATION", "commands keep their section");
        const RmsAttribute* position = script.commands.size() == 2 ? script.commands[1].find("land_position") : nullptr;
        expect(position != nullptr && position->args.size() == 2 && position->args[0].integer() == 50, "land_position takes two numbers");
        expect(script.commands.size() == 2 && script.commands[1].line == 4, "a command remembers its line");
        expect(script.hasSection("LAND_GENERATION") && !script.hasSection("TERRAIN_GENERATION"), "sections the script uses are listed");
    }
    {
        // Braces may touch the command, attributes repeat with the last one winning.
        const RmsScript script = readScript("<TERRAIN_GENERATION>\ncreate_terrain DESERT_BASE-55{land_percent 5 land_percent 9}\n");
        expect(script.commands.size() == 1 && script.commands[0].args.size() == 1 && script.commands[0].args[0].text == "DESERT_BASE-55",
            "a brace touching the command still opens the block");
        expect(script.commands.size() == 1 && script.commands[0].find("land_percent")->args[0].integer() == 9, "the later attribute wins");
    }
    {
        const std::string text =
            "#define BIG\n"
            "#const LAND GREENWORLD_BASE-60\n"
            "#const HALF (40 / 2)\n"
            "#const MIXED (2 + 3 * 4)\n"
            "<LAND_GENERATION>\n"
            "if TINY_MAP base_terrain LAVA_BASE-61\n"
            "elseif BIG base_terrain LAND\n"
            "else base_terrain MARS_BASE-60\n"
            "endif\n"
            "create_land { land_percent HALF number_of_tiles MIXED }\n";
        const RmsScript plain = readScript(text);
        expect(plain.commands.size() == 2 && plain.commands[0].args[0].text == "GREENWORLD_BASE-60", "elseif takes the first true branch and #const names a terrain");
        expect(plain.commands.size() == 2 && plain.commands[1].find("land_percent")->args[0].number == 20.0, "math divides");
        expect(plain.commands.size() == 2 && plain.commands[1].find("number_of_tiles")->args[0].number == 20.0, "math runs left to right: (2 + 3) * 4");
        const RmsScript tiny = readScript(text, 7, {"TINY_MAP"});
        expect(tiny.commands.size() == 2 && tiny.commands[0].args[0].text == "LAVA_BASE-61", "a predefined condition picks the if branch");
    }
    {
        // Every seed lands in one of the branches, and the chances add up.
        int first = 0;
        int second = 0;
        for (std::uint32_t seed = 1; seed <= 400; ++seed) {
            const RmsScript script = readScript(
                "<LAND_GENERATION>\nstart_random\npercent_chance 30 base_terrain LAVA_BASE-61\npercent_chance 70 base_terrain MARS_BASE-60\nend_random\n", seed);
            expect(script.commands.size() == 1, "one random branch runs");
            if (script.commands.size() == 1) {
                (script.commands[0].args[0].text == "LAVA_BASE-61" ? first : second) += 1;
            }
        }
        expect(first > 70 && first < 170 && first + second == 400, "percent_chance 30 is picked about 30% of the time: " + std::to_string(first));
        const RmsScript again = readScript("<TERRAIN_GENERATION>\ncreate_terrain ICE_BASE-60 { number_of_clumps rnd(3,5) }\n", 99);
        const RmsScript same = readScript("<TERRAIN_GENERATION>\ncreate_terrain ICE_BASE-60 { number_of_clumps rnd(3,5) }\n", 99);
        const int clumps = again.commands.empty() ? -1 : again.commands[0].find("number_of_clumps")->args[0].integer();
        expect(clumps >= 3 && clumps <= 5, "rnd stays inside its range");
        expect(!same.commands.empty() && same.commands[0].find("number_of_clumps")->args[0].integer() == clumps, "the same seed gives the same script");
    }
    {
        const RmsScript script = readScript(
            "<LAND_GENERATION>\n"
            "make_mountains 5\n"
            "create_land { terrain_type GREENWORLD_BASE-60 wobble 3 land_percent 10 }\n"
            "create_terrain LAVA_BASE-61 { land_percent 5 }\n"
            "/*broken comment*/\n"
            "<TERRAIN_GENERATION>\n"
            "create_terrain LAVA_BASE-61 { number_of_clumps 2 base_size 4\n");
        expect(hasMessage(script.messages, 2, "make_mountains"), "an unknown command is named with its line");
        expect(hasMessage(script.messages, 3, "wobble"), "an unknown attribute is named with its line");
        expect(hasMessage(script.messages, 4, "belongs under <TERRAIN_GENERATION>"), "a command in the wrong section is pointed out");
        expect(hasMessage(script.messages, 5, "not a comment"), "a comment without spaces is pointed out");
        expect(hasMessage(script.messages, 7, "base_size does nothing in create_terrain"), "an attribute from another block is pointed out");
        expect(hasMessage(script.messages, 7, "never closed"), "an unclosed block is pointed out");
        expect(script.commands.size() == 2, "the good commands still run");
        const RmsAttribute* percent = script.commands.empty() ? nullptr : script.commands[0].find("land_percent");
        expect(percent != nullptr && percent->args[0].integer() == 10, "reading resumes after an unknown attribute");
    }
    {
        const RmsScript script = readScript("<LAND_GENERATION>\nif MISSING\nbase_terrain X\n");
        expect(hasMessage(script.messages, 2, "no endif"), "an if without endif is pointed out");
        const RmsScript objects = readScript("<OBJECTS_GENERATION>\ncreate_object TREE { number_of_objects 5 }\n<TERRAIN_GENERATION>\ncreate_terrain ICE_BASE-60 { }\n");
        expect(objects.commands.size() == 2 && objects.commands[0].name == "create_object" && objects.commands[1].name == "create_terrain",
            "objects are read, and later sections still read");
        expect(objects.commands.size() == 2 && objects.commands[0].find("number_of_objects")->args[0].integer() == 5, "create_object keeps its attributes");
    }
    {
        const std::string text = "/* note /* deep */ still */ <LAND_GENERATION>\n#const N (2 * 3)\nif BIG create_land{ terrain_type LAVA_BASE-61 land_percent rnd(2,5) } endif /*no";
        const std::vector<RmsWordSpan> spans = rmsWordSpans(text);
        const auto kindOf = [&](const std::string& word) {
            for (const RmsWordSpan& span : spans) {
                if (text.compare(span.start, span.length, word) == 0) {
                    return static_cast<int>(span.kind);
                }
            }
            return -1;
        };
        expect(kindOf("deep") == static_cast<int>(RmsWordKind::Comment) && kindOf("still") == static_cast<int>(RmsWordKind::Comment),
            "words inside nested comments are comments");
        expect(kindOf("<LAND_GENERATION>") == static_cast<int>(RmsWordKind::Section), "a section header is coloured as one");
        expect(kindOf("#const") == static_cast<int>(RmsWordKind::Directive), "#const is a directive");
        expect(kindOf("(2") == static_cast<int>(RmsWordKind::Number) && kindOf("3)") == static_cast<int>(RmsWordKind::Number), "numbers in math are numbers");
        expect(kindOf("if") == static_cast<int>(RmsWordKind::Keyword) && kindOf("endif") == static_cast<int>(RmsWordKind::Keyword), "if and endif are keywords");
        expect(kindOf("create_land") == static_cast<int>(RmsWordKind::Command), "a command touching its brace is still a command");
        expect(kindOf("{") == static_cast<int>(RmsWordKind::Brace), "a brace is its own word");
        expect(kindOf("terrain_type") == static_cast<int>(RmsWordKind::Attribute), "attributes are attributes");
        expect(kindOf("LAVA_BASE-61") == static_cast<int>(RmsWordKind::Terrain), "terrain names are terrains");
        expect(kindOf("rnd(2,5)") == static_cast<int>(RmsWordKind::Number), "rnd is a number");
        expect(kindOf("/*no") == static_cast<int>(RmsWordKind::Plain), "a comment without its space is not coloured as one");
        expect(kindOf("BIG") == static_cast<int>(RmsWordKind::Plain), "a condition name stays plain");
    }
    const std::vector<std::string> conditions = rmsConditions(4, 8, 8);
    expect(std::find(conditions.begin(), conditions.end(), "4_PLAYER_GAME") != conditions.end(), "the player count is a condition");
    expect(std::find(conditions.begin(), conditions.end(), "TINY_MAP") != conditions.end(), "an 8 x 8 map is tiny");
    const std::vector<std::string> big = rmsConditions(2, 40, 20);
    expect(std::find(big.begin(), big.end(), "LUDIKRIS_MAP") != big.end(), "a 40 x 20 map is ludicrous");
}

// Terrains for the plain-grid tests: 0 water, 1 grass, 2 lava, 3 desert.
galaxy::RmsTerrainNames plainNames() {
    galaxy::RmsTerrainNames names;
    names.find = [](std::string_view name) {
        if (name == "WATER") {
            return 0;
        }
        if (name == "GRASS") {
            return 1;
        }
        if (name == "LAVA") {
            return 2;
        }
        if (name == "DESERT") {
            return 3;
        }
        return -1;
    };
    names.fallback = 1;
    return names;
}

int countTerrain(const galaxy::PlainCanvas& canvas, int terrain) {
    return static_cast<int>(std::count(canvas.nodes().begin(), canvas.nodes().end(), terrain));
}

void testRandomMapGenerator() {
    using namespace galaxy;
    const RmsTerrainNames names = plainNames();
    RandomMapOptions options;
    options.players = 2;
    {
        PlainCanvas canvas(21, 21, 3);
        std::mt19937 rng(5);
        const RmsScript script = readScript("<TERRAIN_GENERATION>\ncreate_terrain LAVA { land_percent 10 }\n");
        const RandomMapOutcome outcome = runRandomMapScript(script, canvas, names, options, rng);
        expect(countTerrain(canvas, 2) == 44, "land_percent 10 paints 10% of the map: " + std::to_string(countTerrain(canvas, 2)));
        expect(countTerrain(canvas, 1) == 397, "without LAND_GENERATION the map is the fallback terrain");
        expect(outcome.terrains == 1 && outcome.messages.empty(), "one terrain, no notes");
    }
    {
        PlainCanvas canvas(21, 21);
        std::mt19937 rng(11);
        const RmsScript script = readScript(
            "<LAND_GENERATION>\n"
            "base_terrain WATER\n"
            "create_player_lands { terrain_type GRASS land_percent 40 base_size 1 }\n"
            "<TERRAIN_GENERATION>\n"
            "create_terrain DESERT { base_terrain GRASS number_of_tiles 30 number_of_clumps 3 }\n"
            "create_terrain LAVA { base_terrain WATER number_of_tiles 15 spacing_to_other_terrain_types 1 }\n");
        const RandomMapOutcome outcome = runRandomMapScript(script, canvas, names, options, rng);
        const int grass = countTerrain(canvas, 1);
        const int desert = countTerrain(canvas, 3);
        const int lava = countTerrain(canvas, 2);
        expect(grass + desert == 176, "two player lands of 20% each cover 40% of the map: " + std::to_string(grass + desert));
        expect(desert == 30, "desert replaces only grass, 30 tiles");
        expect(lava == 15, "lava replaces only water");
        expect(outcome.lands == 2 && outcome.playerOrigins.size() == 2, "a land per player");
        bool apart = true;
        for (int y = 0; y < 21; ++y) {
            for (int x = 0; x < 21; ++x) {
                if (canvas.at(x, y) != 2) {
                    continue;
                }
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx;
                        const int ny = y + dy;
                        if (nx >= 0 && ny >= 0 && nx < 21 && ny < 21 && canvas.at(nx, ny) != 0 && canvas.at(nx, ny) != 2) {
                            apart = false;
                        }
                    }
                }
            }
        }
        expect(apart, "spacing_to_other_terrain_types keeps lava a tile from the land");
        const int p1 = outcome.playerOrigins.size() == 2 ? outcome.playerOrigins[0].first : 0;
        const int p2 = outcome.playerOrigins.size() == 2 ? outcome.playerOrigins[1].first : 0;
        const int q1 = outcome.playerOrigins.size() == 2 ? outcome.playerOrigins[0].second : 0;
        const int q2 = outcome.playerOrigins.size() == 2 ? outcome.playerOrigins[1].second : 0;
        expect(std::max(std::abs(p1 - p2), std::abs(q1 - q2)) >= 8, "player lands start on opposite sides of a circle");
    }
    {
        // A land in the top-left with strict borders stays in its quarter.
        PlainCanvas canvas(20, 20);
        std::mt19937 rng(3);
        const RmsScript script = readScript(
            "<LAND_GENERATION>\nbase_terrain WATER\n"
            "create_land { terrain_type DESERT land_position 10 10 base_size 0 land_percent 100 right_border 50 bottom_border 50 border_fuzziness 100 }\n");
        runRandomMapScript(script, canvas, names, options, rng);
        bool inside = true;
        for (int y = 0; y < 20; ++y) {
            for (int x = 0; x < 20; ++x) {
                if (canvas.at(x, y) == 3 && (x >= 10 || y >= 10)) {
                    inside = false;
                }
            }
        }
        expect(inside && countTerrain(canvas, 3) == 100, "strict borders keep a land in its quarter: " + std::to_string(countTerrain(canvas, 3)));
    }
    {
        // Two islands joined across the water by a desert path.
        PlainCanvas canvas(24, 12);
        std::mt19937 rng(9);
        const RmsScript script = readScript(
            "<LAND_GENERATION>\nbase_terrain WATER\n"
            "create_land { terrain_type GRASS land_position 10 50 base_size 1 number_of_tiles 0 }\n"
            "create_land { terrain_type GRASS land_position 90 50 base_size 1 number_of_tiles 0 }\n"
            "<CONNECTION_GENERATION>\n"
            "create_connect_all_lands { replace_terrain WATER DESERT terrain_size WATER 0 0 }\n");
        const RandomMapOutcome outcome = runRandomMapScript(script, canvas, names, options, rng);
        expect(outcome.connections == 1, "the lands are connected");
        bool joined = true;
        for (int x = 3; x <= 20; ++x) {
            bool column = false;
            for (int y = 0; y < 12; ++y) {
                column = column || canvas.at(x, y) == 3 || canvas.at(x, y) == 1;
            }
            joined = joined && column;
        }
        expect(joined && countTerrain(canvas, 3) > 0, "the path crosses the water");
    }
    {
        PlainCanvas canvas(10, 10);
        std::mt19937 rng(1);
        const RmsScript script = readScript("<ELEVATION_GENERATION>\ncreate_elevation 3 { }\n<TERRAIN_GENERATION>\ncreate_terrain MUD { }\n");
        const RandomMapOutcome outcome = runRandomMapScript(script, canvas, names, options, rng);
        expect(outcome.elevationCommands.size() == 1 && !hasMessage(outcome.messages, 1, "Elevation"),
            "create_elevation is set aside for the hill stamps");
        expect(hasMessage(outcome.messages, 4, "\"MUD\" is not a terrain"), "an unknown terrain is named with its line");
    }
    const RmsScript fallback = readScript("<TERRAIN_GENERATION>\ncreate_terrain LAVA { base_terrain WATER }\n");
    const std::vector<std::string> used = rmsTerrainNames(fallback, "GRASS");
    expect(used.size() == 3 && used[0] == "LAVA" && used[1] == "WATER" && used[2] == "GRASS", "terrain names in order, with the fallback base");
}

void testDoodads() {
    using namespace galaxy;
    // Feature batches: clear everything, place many, undo and redo as one edit.
    {
        LoadedMap map = createBlankMap(4, 4);
        expect(placeMapFeature(map, 1, 1, "OldRock") == FeatureEdit::Placed, "an old feature to clear");
        int skipped = 0;
        const FeatureBatchChange change = replaceMapFeatures(map, {{2, 3, "Tree1"}, {4, 4, "Tree2"}, {5, 5, "Tree1"}, {99, 0, "Tree1"}}, &skipped);
        expect(map.features.size() == 3 && skipped == 1, "a batch places what fits and counts the rest");
        expect(map.featureNames.size() == 2, "the name table holds only the names in use");
        revertFeatureBatch(map, change);
        expect(map.features.size() == 1 && map.features[0].name == "OldRock", "undo brings back the old features");
        reapplyFeatureBatch(map, change);
        expect(map.features.size() == 3, "redo places the batch again");
    }
    {
        const RmsFeature tree{"Tree1", "greenworld", "trees", 1, 1};
        const RmsFeature dead{"Tree1Dead", "greenworld", "trees", 1, 1};
        const RmsFeature palm{"Palm01", "archipelago", "trees", 1, 1};
        const RmsFeature crisp{"Palm01crisp", "archipelago", "trees", 1, 1};
        const RmsFeature chunk{"IceChunk03", "Ice", "rocks", 1, 1};
        const RmsFeature spire{"LavaSpire002", "lava", "spires", 2, 2};
        const RmsFeature scar{"Scar01", "greenworld", "scars", 2, 2};
        const RmsFeature vine{"specvine01", "lush", "spec foliage", 1, 1};
        const RmsFeature crystal{"CrystalSpire01", "crystal", "spires", 2, 2};
        expect(featureIsDoodad(tree, DoodadKind::Trees) && featureIsDoodad(palm, DoodadKind::Trees), "trees and palms are TREES");
        expect(!featureIsDoodad(dead, DoodadKind::Trees) && !featureIsDoodad(crisp, DoodadKind::Trees), "dead and burnt trees are left out");
        expect(featureIsDoodad(chunk, DoodadKind::IceChunks) && featureIsDoodad(chunk, DoodadKind::Rocks), "ice chunks are ICECHUNKS and the ice's ROCKS");
        expect(featureIsDoodad(spire, DoodadKind::LavaSpires) && featureIsDoodad(spire, DoodadKind::Spires) && !featureIsDoodad(spire, DoodadKind::Rocks),
            "a lava spire is LAVA_SPIRES and SPIRES, not ROCKS");
        expect(!featureIsDoodad(scar, DoodadKind::Rocks) && !featureIsDoodad(scar, DoodadKind::Plants), "scars are never doodads");
        expect(featureIsDoodad(vine, DoodadKind::Vines) && featureIsDoodad(vine, DoodadKind::Foliage), "vines are VINES and FOLIAGE");
        expect(featureIsDoodad(crystal, DoodadKind::CrystalSpires) && doodadLand(crystal, DoodadKind::CrystalSpires) == "Crystal",
            "crystals are CRYSTAL_SPIRES for Crystal ground");
        const RmsFeature rockMetal{"RockMetal1", "greenworld", "rocks", 3, 3};
        const RmsFeature aquaOre{"GreenAquaOre1", "greenworld", "Metal", 3, 3};
        const RmsFeature reclaim{"BigRock", "All Worlds", "reclaimable metal", 2, 2};
        const RmsFeature teeth{"RockTeeth", "greenworld", "rocks", 1, 1};
        const RmsFeature shore{"ShoreRock2", "greenworld", "rocks", 1, 1};
        const RmsFeature tower{"MetalTower03", "Metal", "building", 2, 2};
        expect(!featureIsDoodad(rockMetal, DoodadKind::Rocks) && !featureIsDoodad(aquaOre, DoodadKind::Rocks)
                   && !featureIsDoodad(reclaim, DoodadKind::Rocks),
            "metal deposits are not ROCKS, even when an archive files them as rocks");
        expect(featureIsDoodad(teeth, DoodadKind::Rocks) && featureIsDoodad(shore, DoodadKind::Rocks), "ordinary rocks are still ROCKS");
        expect(featureIsDoodad(tower, DoodadKind::MetalTowers), "metal towers are still METAL_TOWERS");
        const RmsFeature evergreen{"EGSpire1", "Evergreen", "Spires", 3, 3};
        expect(doodadLand(evergreen, DoodadKind::Spires).empty() && doodadLand(evergreen, DoodadKind::Rocks).empty(),
            "Evergreen doodads suit no Tile Brush land, so kinds never put them on the ice");
        const RmsFeature snowTree{"SnowTree04", "Evergreen", "Snowtrees", 1, 1};
        const RmsFeature smudge{"smudge02_01", "Evergreen", "Snowtrees", 1, 1};
        expect(featureIsDoodad(snowTree, DoodadKind::Trees) && doodadLand(snowTree, DoodadKind::Trees) == "Ice",
            "Evergreen's snow trees are the trees on Ice ground");
        expect(!featureIsDoodad(smudge, DoodadKind::Trees), "smudges filed with the snow trees are never trees");
        expect(doodadLand(tree, DoodadKind::Trees) == "Green" && doodadLand(palm, DoodadKind::Trees) == "Archi" && doodadLand(chunk, DoodadKind::Rocks) == "Ice",
            "a feature suits its own world's ground");
    }

    // A map of water with a grass island on the left and a lava island on the right.
    RmsObjectSettings objects;
    objects.features = {
        {"Tree1", "greenworld", "trees", 1, 1},
        {"Tree2Dead", "greenworld", "trees", 1, 1},
        {"Rock", "greenworld", "rocks", 1, 1},
        {"LavaSpire002", "lava", "spires", 2, 2},
        {"ZhonPlant", "Zhon", "plants", 1, 1},
    };
    objects.terrainLands = {"", "Green", "Lava", "Desert"};
    objects.terrainLiquid = {true, false, false, false};
    objects.cellsPerNode = 4;
    objects.cellsWide = 16 * 4;
    objects.cellsHigh = 8 * 4;
    RandomMapOptions options;
    options.players = 2;
    options.objects = &objects;
    PlainCanvas canvas(17, 9);
    std::mt19937 rng(4);
    const RmsScript script = readScript(
        "<LAND_GENERATION>\nbase_terrain WATER\n"
        "create_land { terrain_type GRASS land_position 20 50 base_size 3 number_of_tiles 0 land_id 7 }\n"
        "create_land { terrain_type LAVA land_position 75 50 base_size 3 number_of_tiles 0 }\n"
        "<OBJECTS_GENERATION>\n"
        "create_object TREES { number_of_objects 30 }\n"
        "create_object LAVA_SPIRES { number_of_objects 6 }\n"
        "create_object ROCKS { number_of_objects 5 number_of_groups 2 set_tight_grouping place_on_specific_land_id 7 }\n"
        "create_object Tree1 { number_of_objects 3 terrain_to_place_on LAVA }\n"
        "create_object ZHON_PLANTS { number_of_objects 2 terrain_to_place_on GRASS }\n"
        "create_object BANANAS { }\n"
        "create_object PIPES { }\n");
    const RandomMapOutcome outcome = runRandomMapScript(script, canvas, plainNames(), options, rng);
    expect(outcome.placesObjects, "a script with objects places features");
    const auto groundAt = [&](int x, int y) {
        const int lx = x / 4;
        const int ly = y / 4;
        const int corner = canvas.at(lx, ly);
        const bool flat = corner == canvas.at(lx + 1, ly) && corner == canvas.at(lx, ly + 1) && corner == canvas.at(lx + 1, ly + 1);
        return flat ? corner : -1;
    };
    int trees = 0;
    int spires = 0;
    int rocks = 0;
    int lavaTrees = 0;
    int plants = 0;
    bool fits = true;
    for (const RmsPlacedFeature& feature : outcome.features) {
        const int ground = groundAt(feature.x, feature.y);
        fits = fits && ground > 0;
        if (feature.name == "Tree1" && ground == 1) {
            ++trees;
        } else if (feature.name == "Tree1" && ground == 2) {
            ++lavaTrees;
        } else if (feature.name == "LavaSpire002") {
            spires += ground == 2 && groundAt(feature.x + 1, feature.y + 1) == 2 ? 1 : 0;
        } else if (feature.name == "Rock") {
            rocks += ground == 1 ? 1 : 0;
        } else if (feature.name == "ZhonPlant") {
            plants += ground == 1 ? 1 : 0;
        } else {
            fits = false;
        }
    }
    expect(fits, "features stay off water and edges, and dead trees are never picked");
    expect(trees == 30, "TREES puts GreenWorld trees on the grass: " + std::to_string(trees));
    expect(spires == 6, "LAVA_SPIRES go on the lava, whole footprint: " + std::to_string(spires));
    expect(rocks == 10, "two groups of five rocks on land 7: " + std::to_string(rocks));
    expect(lavaTrees == 3, "an exact feature goes where terrain_to_place_on says");
    expect(plants == 2, "ZHON_PLANTS picks Zhon's plants");
    expect(hasMessage(outcome.messages, 11, "BANANAS"), "an unknown object is named with its line");
    expect(hasMessage(outcome.messages, 12, "No loaded feature is a PIPES"), "a kind with no features says so");
    std::set<std::pair<int, int>> cells;
    for (const RmsPlacedFeature& feature : outcome.features) {
        cells.insert({feature.x, feature.y});
    }
    expect(cells.size() == outcome.features.size(), "no two features share a cell");
}

void testBlendDoodads() {
    using namespace galaxy;
    // A Lush forest (GRASS, 77) with a GreenWorld clearing (DESERT, 85) in the middle,
    // a cliff plateau (LAVA, 300) at the left and a pond (WATER) at the right.
    RmsObjectSettings objects;
    objects.features = {
        {"LushTree01", "lush", "trees", 1, 1, 0, false},
        {"LushMetal1", "lush", "metal", 1, 1, 100, false},
    };
    objects.terrainLands = {"Lush", "Lush", "Lush", "Green"};
    objects.terrainLiquid = {true, false, false, false};
    objects.terrainHeights = {20, 77, 300, 85};
    objects.cellsPerNode = 4;
    objects.cellsWide = 16 * 4;
    objects.cellsHigh = 8 * 4;
    RandomMapOptions options;
    options.players = 0;
    options.objects = &objects;
    PlainCanvas canvas(17, 9);
    std::mt19937 rng(11);
    const RmsScript script = readScript(
        "<LAND_GENERATION>\nbase_terrain GRASS\n"
        "create_land { terrain_type DESERT land_position 50 50 base_size 1 number_of_tiles 0 }\n"
        "create_land { terrain_type LAVA land_position 10 50 base_size 1 number_of_tiles 0 }\n"
        "create_land { terrain_type WATER land_position 90 50 base_size 1 number_of_tiles 0 }\n"
        "<OBJECTS_GENERATION>\n"
        "create_object TREES { number_of_objects 400 }\n"
        "create_object METAL_NODES { number_of_objects 40 }\n");
    const RandomMapOutcome outcome = runRandomMapScript(script, canvas, plainNames(), options, rng);
    int blendTrees = 0;
    int cliffTrees = 0;
    int coastTrees = 0;
    bool treesRight = true;
    bool metalFlat = true;
    for (const RmsPlacedFeature& feature : outcome.features) {
        const int lx = feature.x / 4;
        const int ly = feature.y / 4;
        const std::array<int, 4> corners = {canvas.at(lx, ly), canvas.at(lx + 1, ly), canvas.at(lx, ly + 1), canvas.at(lx + 1, ly + 1)};
        const bool flat = corners[0] == corners[1] && corners[0] == corners[2] && corners[0] == corners[3];
        if (feature.name == "LushMetal1") {
            metalFlat = metalFlat && flat && corners[0] != 0 && corners[0] != 3;
            continue;
        }
        if (flat) {
            treesRight = treesRight && corners[0] != 0 && corners[0] != 3;
            continue;
        }
        // On a blend the corner nearest the tree is Lush ground, the forest or the cliff
        // plateau, never the water. Trees may stand on cliff and coast tiles: the ground
        // built later leaves out any whose tile is not level.
        const int nearest = canvas.at(lx + ((feature.x % 4) >= 2 ? 1 : 0), ly + ((feature.y % 4) >= 2 ? 1 : 0));
        treesRight = treesRight && (nearest == 1 || nearest == 2);
        bool cliff = false;
        bool coast = false;
        for (const int corner : corners) {
            cliff = cliff || corner == 2;
            coast = coast || corner == 0;
        }
        cliffTrees += cliff ? 1 : 0;
        coastTrees += coast ? 1 : 0;
        ++blendTrees;
    }
    expect(treesRight, "trees stand on Lush quarters of a blend, cliff or coast, never on the water's");
    expect(cliffTrees > 0, "trees reach onto cliff tiles: " + std::to_string(cliffTrees));
    expect(coastTrees > 0, "trees reach onto coast tiles: " + std::to_string(coastTrees));
    expect(blendTrees > 0, "trees reach onto the blend at the forest's edge: " + std::to_string(blendTrees));
    expect(metalFlat, "metal nodes still keep to flat cells of one ground");
}

void testDesertTrees() {
    using namespace galaxy;
    const RmsFeature archiTree{"ArchiTree01", "archipelago", "trees", 1, 1, 0, false};
    const RmsFeature palm{"Palm02", "archipelago", "trees", 1, 1, 0, false};
    expect(featureSuitsLand(archiTree, DoodadKind::Trees, "Desert") && featureSuitsLand(palm, DoodadKind::Palms, "Desert")
               && featureSuitsLand(archiTree, DoodadKind::Trees, "Archi") && !featureSuitsLand(archiTree, DoodadKind::Rocks, "Desert"),
        "Archipelago trees and palms are Desert's TREES and PALMS too");
    // A desert map: TREES finds Archipelago trees for it, and puts no more than one on a tile.
    RmsObjectSettings objects;
    objects.features = {archiTree, palm};
    objects.terrainLands = {"", "Desert", "Lava", "Desert"};
    objects.terrainLiquid = {true, false, false, false};
    objects.cellsPerNode = 4;
    objects.cellsWide = 8 * 4;
    objects.cellsHigh = 8 * 4;
    RandomMapOptions options;
    options.objects = &objects;
    PlainCanvas canvas(9, 9);
    std::mt19937 rng(21);
    const RmsScript script = readScript(
        "<LAND_GENERATION>\nbase_terrain GRASS\n<OBJECTS_GENERATION>\n"
        "create_object TREES { number_of_objects 120 number_of_groups 4 set_tight_grouping }\n");
    const RandomMapOutcome outcome = runRandomMapScript(script, canvas, plainNames(), options, rng);
    std::map<std::pair<int, int>, int> perTile;
    for (const RmsPlacedFeature& feature : outcome.features) {
        ++perTile[{feature.x / 2, feature.y / 2}];
    }
    int most = 0;
    for (const auto& [tile, count] : perTile) {
        most = std::max(most, count);
    }
    expect(outcome.features.size() > 80, "a desert gets its trees: " + std::to_string(outcome.features.size()));
    expect(most <= kMaxTreesPerTile, "no map tile holds more than one tree: " + std::to_string(most));
    std::set<std::pair<int, int>> cells;
    for (const RmsPlacedFeature& feature : outcome.features) {
        cells.insert({feature.x, feature.y});
    }
    bool apart = true;
    for (const auto& [x, y] : cells) {
        apart = apart && cells.count({x + 1, y}) == 0 && cells.count({x, y + 1}) == 0;
    }
    expect(apart, "no two trees stand side by side");
    // Tight groves grow as clumps. Trees one step apart could only grow diagonally, into
    // lines where no tree has more than four others within two cells.
    int crowded = 0;
    for (const auto& [x, y] : cells) {
        int near = 0;
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                near += (dx != 0 || dy != 0) && cells.count({x + dx, y + dy}) != 0 ? 1 : 0;
            }
        }
        crowded = std::max(crowded, near);
    }
    // A tight grove grows as a clump with room for every tree. Trees one cell apart
    // could only step diagonally, into thin lines that soon run out of room.
    {
        PlainCanvas open(17, 17);
        RmsObjectSettings wide = objects;
        wide.cellsPerNode = 32;
        wide.cellsWide = 16 * 32;
        wide.cellsHigh = 16 * 32;
        RandomMapOptions groveOptions;
        groveOptions.objects = &wide;
        std::mt19937 groveRng(8);
        const RandomMapOutcome grove = runRandomMapScript(readScript(
            "<LAND_GENERATION>\nbase_terrain GRASS\n<OBJECTS_GENERATION>\n"
            "create_object TREES { number_of_objects 90 number_of_groups 1 set_tight_grouping }\n"), open, plainNames(), groveOptions, groveRng);
        int left = 1 << 20, right = -1, top = 1 << 20, bottom = -1;
        for (const RmsPlacedFeature& feature : grove.features) {
            left = std::min(left, feature.x);
            right = std::max(right, feature.x);
            top = std::min(top, feature.y);
            bottom = std::max(bottom, feature.y);
        }
        expect(grove.features.size() == 90, "a tight grove has room for all its trees: " + std::to_string(grove.features.size()));
        expect((right - left + 1) * (bottom - top + 1) <= 90 * 12, "a tight grove of trees stays a clump");
    }
}

void testFineBrush() {
    using namespace galaxy;
    // The -8x8 folders hold the halved pieces.
    std::string kind;
    expect(brushPieceFolderTiles("CoastTiles-8x8", kind) == 8 && kind == "CoastTiles", "CoastTiles-8x8 holds 8 x 8 coast pieces");
    expect(brushPieceFolderTiles("blendtiles-8X8", kind) == 8 && kind == "blendtiles", "the -8x8 ending is read in any case");
    expect(brushPieceFolderTiles("BlendTiles", kind) == 16 && kind == "BlendTiles", "the plain folders hold 16 x 16 pieces");

    // On the 8 tile cells the corners are 8 tiles apart.
    int nodeX = 0;
    int nodeY = 0;
    expect(brushCornerNode(11, 4, 16, 16, nodeX, nodeY, 8) && nodeX == 1 && nodeY == 1, "the 4 x 4 brush snaps to the nearest meeting of 8 x 8 cells");
    expect(brushCornerNode(13, 21, 16, 16, nodeX, nodeY, 8) && nodeX == 2 && nodeY == 3, "a point past halfway snaps to the next meeting");
    int originX = 0;
    int originY = 0;
    brushBlockOrigin(13, 21, 8, 16, 16, originX, originY, 8);
    expect(originX == 1 && originY == 2, "the 8 x 8 brush fills the 8 x 8 cell under the pointer");
    brushBlockOrigin(13, 21, 16, 16, 16, originX, originY, 8);
    expect(originX == 1 && originY == 2, "a 16 tile brush on 8 tile cells centers on the nearest meeting of cells");

    // An 8 tile stroke that changes one quarter of a 16 x 16 coast cell redraws the other three.
    {
        // Land on the corners up to (1, 1) of the 8 tile grid: the top-left 16 x 16 cell is a coast.
        const BrushNodeReader coast = [](int x, int y) { return x <= 1 && y <= 1 ? 1 : 0; };
        BrushPlan plan;
        plan.nodes = {BrushNode{2, 2, 1}};
        plan.cells = {BrushCell{1, 1, 0, 1, 1, {1, 0, 0, 1}}};
        redrawWholeCoarseCells(plan, 4, 4, 0, 0, 0, coast);
        std::vector<std::pair<int, int>> cells;
        for (const BrushCell& cell : plan.cells) {
            cells.emplace_back(cell.x, cell.y);
        }
        std::sort(cells.begin(), cells.end());
        expect(cells == std::vector<std::pair<int, int>>{{0, 0}, {0, 1}, {1, 0}, {1, 1}}, "the rest of the 16 x 16 coast cell is redrawn");
        const auto right = std::find_if(plan.cells.begin(), plan.cells.end(), [](const BrushCell& cell) { return cell.x == 1 && cell.y == 0; });
        expect(right != plan.cells.end() && right->mask == (kCornerTopLeft | kCornerBottomLeft) && right->upper == 1 && right->level == 0,
            "a redrawn quarter takes its corners from the map");
        BrushPlan flat;
        flat.cells = {BrushCell{3, 3, 0, 0, 0, {0, 0, 0, 0}}};
        redrawWholeCoarseCells(flat, 4, 4, 0, 0, 0, coast);
        expect(flat.cells.size() == 1, "a flat 16 x 16 cell is left alone");
    }

    // A band keeps one size: an 8 x 8 stroke on a 16 x 16 coast redraws the coast along its band.
    {
        // Land on the top two rows of corners of the 8 tile grid, water below: a coast along the
        // top row of 16 x 16 cells, which all hold 16 x 16 pieces. The row below is flat water.
        const BrushNodeReader coast = [](int, int y) { return y <= 1 ? 1 : 0; };
        const auto plainCoast = [](int, int y) { return y == 0 ? kCoarseBand : 0; };
        const auto touchFirst = [] {
            BrushPlan plan;
            plan.nodes = {BrushNode{0, 1, 1}};
            plan.cells = {BrushCell{0, 0, 0, 1, 3, {1, 1, 1, 1}}};
            return plan;
        };
        BrushPlan plan = touchFirst();
        expect(matchBandSizes(plan, 8, 4, 0, 0, 0, coast, plainCoast) == 3, "the whole 16 x 16 coast along the band is redrawn as 8 x 8");
        int bandCells = 0;
        bool onlyTheCoast = true;
        for (const BrushCell& cell : plan.cells) {
            bandCells += cell.y <= 1 ? 1 : 0;
            onlyTheCoast = onlyTheCoast && cell.y <= 1;
        }
        expect(bandCells == 16 && onlyTheCoast, "every 8 x 8 cell of the coast is redrawn, and none of the flat water below");
        BrushPlan stopped = touchFirst();
        const auto fineBeyond = [](int x, int y) { return y != 0 ? 0 : (x == 2 ? kFineBand : kCoarseBand); };
        expect(matchBandSizes(stopped, 8, 4, 0, 0, 0, coast, fineBeyond) == 1, "the walk stops at 8 x 8 pieces");
        BrushPlan limited = touchFirst();
        expect(matchBandSizes(limited, 8, 4, 0, 0, 0, coast, plainCoast, 1) == 1, "the walk stops at its limit");
        BrushPlan nothing = touchFirst();
        expect(matchBandSizes(nothing, 8, 4, 0, 0, 0, coast, [](int, int) { return 0; }) == 0 && nothing.cells.size() == 1,
            "tiles the brush did not lay are left alone");
        // A 16 x 16 stroke beside an 8 x 8 band is painted on the 8 tile cells.
        BrushPlan coarse;
        coarse.cells = {BrushCell{1, 1, 0, 1, 1, {1, 0, 0, 0}}};
        expect(coarseStrokeMeetsFineBand(coarse, 4, 4, 0, 0, 0, [](int x, int y) { return x == 2 && y == 1 ? kFineBand : 0; }),
            "a 16 x 16 stroke beside an 8 x 8 piece is found");
        expect(!coarseStrokeMeetsFineBand(coarse, 4, 4, 0, 0, 0, [](int x, int y) { return x == 3 && y == 3 ? kFineBand : 0; }),
            "8 x 8 pieces elsewhere do not matter");
        expect(!coarseStrokeMeetsFineBand(coarse, 4, 4, 2, 1, 1, [](int x, int y) { return x == 2 && y == 1 ? kFineBand : 0; }),
            "8 x 8 pieces the stroke paints over do not matter");
    }

    // Inside a 16 x 16 piece, a point is one of the piece's own lands.
    {
        const std::vector<int> heights = {0, 68, 85};  // water, shallows, land
        // A coast: land on the top corners, water on the bottom ones, and the pale water read as shallows.
        const BrushNodeReader coast = [](int x, int y) { return x % 2 == 0 && y % 2 == 0 ? (y == 0 ? 2 : 0) : 1; };
        const BrushNodeReader inside = coarseInteriorReader(heights, coast, [](int x, int y) { return x == 0 && y == 0 ? kCoarseBand : 0; });
        expect(inside(1, 0) == 2 && inside(1, 2) == 0, "a point between two corners of one land is that land");
        expect(inside(0, 1) == 2 && inside(1, 1) == 2, "pale shore water inside a 16 x 16 coast is read as the coast's own land, not Base-68");
        const BrushNodeReader besideFine = coarseInteriorReader(heights, coast, [](int x, int y) { return x == 0 && y == 0 ? kCoarseBand : (x == 0 && y == 1 ? kFineBand : 0); });
        expect(besideFine(1, 2) == 1, "a point beside an 8 x 8 piece keeps its reading");
        const BrushNodeReader plain = coarseInteriorReader(heights, coast, [](int, int) { return 0; });
        expect(plain(1, 1) == 1, "cells without 16 x 16 pieces are read as they are");
        // Water only at the bottom-right corner, and the middle read as water: the bottom-right quarter
        // would have water on two opposite corners, so the middle is land.
        const BrushNodeReader corner = [](int x, int y) { return x % 2 == 0 && y % 2 == 0 ? (x == 2 && y == 2 ? 0 : 2) : (x == 1 && y == 1 ? 0 : 1); };
        const BrushNodeReader cornerInside = coarseInteriorReader(heights, corner, [](int x, int y) { return x == 0 && y == 0 ? kCoarseBand : 0; });
        expect(cornerInside(1, 1) == 2, "the middle of a 16 x 16 cell is chosen so no quarter is a diagonal");
    }

    // A halved piece's flat ground is moved into line with the land's ground on the map.
    {
        PaletteImage ground;
        ground.width = 512;
        ground.height = 512;
        for (int y = 0; y < 512; ++y) {
            for (int x = 0; x < 512; ++x) {
                ground.pixels.push_back(static_cast<std::uint8_t>(20 + ((x / 32) + (y / 32) * 16) % 200));
            }
        }
        // An 8 x 8 tile piece of that ground from its top-left corner, with a band of colour 5 across it.
        SectionStamp piece;
        piece.tileWidth = 8;
        piece.tileHeight = 8;
        piece.tileCount = 64;
        for (int ty = 0; ty < 8; ++ty) {
            for (int tx = 0; tx < 8; ++tx) {
                piece.indices.push_back(static_cast<std::uint32_t>(ty * 8 + tx));
                for (int y = 0; y < 32; ++y) {
                    for (int x = 0; x < 32; ++x) {
                        const int py = ty * 32 + y;
                        piece.tileImages.push_back(py >= 100 && py < 110 ? 5 : ground.at(tx * 32 + x, py));
                    }
                }
            }
        }
        piece.heights.assign(256, 85);
        const SectionStamp same = anchorPieceGround(piece, {&ground}, 16, 32);
        expect(sectionImage(same).pixels == sectionImage(piece).pixels, "a piece on the ground's own grid is left as it is");
        const PaletteImage moved = sectionImage(anchorPieceGround(piece, {&ground}, 8, 0));
        expect(moved.at(0, 0) == ground.at(256, 0) && moved.at(255, 40) == ground.at(511, 40) && moved.at(10, 200) == ground.at(266, 200),
            "a piece half a section along takes the ground from half a section along");
        expect(moved.at(5, 104) == 5 && moved.at(200, 100) == 5, "the band is left as it is");
        expect(anchorPieceGround(piece, {&ground}, 8, 0).heights == piece.heights, "anchoring keeps the heights");
    }

    // The band tile lists keep their hashes sorted.
    expect(decodeTileHashes(encodeTileHashes({5, 1, 5, 0xFFFFFFFFFFFFFFFFull})) == std::vector<std::uint64_t>{1, 5, 0xFFFFFFFFFFFFFFFFull},
        "band tile lists are sorted and kept whole");

    // Inside a 16 x 16 coast, the raised rim is the shore's land, not a cliff top.
    {
        const BrushGraph graph({0, 85, 219});
        expect(brushCliffLevel(graph, 2) && !brushCliffLevel(graph, 1) && !brushCliffLevel(graph, 0), "Base-219 is a cliff top and Base-85 is not");
        // The 16 tile corners are water and land; the point between them reads as the cliff top by its height.
        const BrushNodeReader rim = [](int x, int y) { return x == 1 && y == 0 ? 2 : (x == 0 ? 1 : 0); };
        const BrushNodeReader fine = fineNodeReader(graph, rim);
        expect(fine(1, 0) == 1, "a rim between water and land on the 8 tile grid is read as the land");
        expect(fine(0, 0) == 1 && fine(2, 0) == 0, "the 16 tile corners are read as they are");
        const BrushNodeReader cliff = [](int x, int) { return x <= 1 ? 2 : 1; };
        expect(fineNodeReader(graph, cliff)(1, 0) == 2, "a point beside a cliff top corner stays a cliff top");
    }

    // A quarter of a section keeps only the pictures it uses, and two heights a tile.
    SectionStamp section;
    section.tileWidth = 2;
    section.tileHeight = 2;
    section.tileCount = 3;
    section.indices = {0, 1, 2, 1};
    section.tileImages.assign(3 * 1024, 0);
    for (int tile = 0; tile < 3; ++tile) {
        std::fill(section.tileImages.begin() + tile * 1024, section.tileImages.begin() + (tile + 1) * 1024, static_cast<std::uint8_t>(10 + tile));
    }
    for (int i = 0; i < 16; ++i) {
        section.heights.push_back(static_cast<std::uint8_t>(i));
    }
    const SectionStamp quarter = cropSectionStamp(section, 1, 1, 1, 1);
    expect(quarter.tileWidth == 1 && quarter.tileHeight == 1 && quarter.tileCount == 1 && quarter.indices == std::vector<std::uint32_t>{0}
               && quarter.tileImages.size() == 1024 && quarter.tileImages[0] == 11,
        "a cropped section keeps its one picture");
    expect(quarter.heights == std::vector<std::uint8_t>{10, 11, 14, 15}, "a cropped section keeps the heights under its tiles");

    // The lands a blend joins come from its name.
    expect(blendPieceWorlds("Blend-GreenMars-B-01") == std::vector<std::string>{"GreenWorld", "Mars"}, "Blend-GreenMars joins GreenWorld and Mars");
    expect(blendPieceWorlds("Blend-Archi-T-02") == std::vector<std::string>{"Archipelago", "GreenWorld"}, "Blend-Archi joins Archipelago and GreenWorld");
    expect(blendPieceWorlds("Blend-Lush-Low-BL-02") == std::vector<std::string>{"Lush", "Lava"}, "a one-land blend joins Lava");
    expect(blendPieceWorlds("Blend-Tri-Acid-T-Ice-R-01") == std::vector<std::string>{"Acid", "Ice", "Lava"}, "a three-way blend naming two lands has Lava too");
    expect(blendPieceWorlds("Blend-Tri-Grass-L-Archi-T-Crystal-01") == std::vector<std::string>{"GreenWorld", "Archipelago", "Crystal"},
        "a three-way blend naming three lands joins those");
    expect(blendPieceWorlds("Coast-Land-BL-01").empty(), "a coast is not a blend");

    // A halved piece: grass on the left, water on the right, and a sand band down the middle.
    const auto nearestIndex = [](int r, int g, int b) {
        int best = 0;
        int bestDistance = 1 << 30;
        for (int i = 0; i < 256; ++i) {
            const int dr = kTaPalette[i][0] - r;
            const int dg = kTaPalette[i][1] - g;
            const int db = kTaPalette[i][2] - b;
            if (dr * dr + dg * dg + db * db < bestDistance) {
                bestDistance = dr * dr + dg * dg + db * db;
                best = i;
            }
        }
        return static_cast<std::uint8_t>(best);
    };
    const std::uint8_t greens[2] = {nearestIndex(40, 110, 30), nearestIndex(55, 130, 40)};
    const std::uint8_t blues[2] = {nearestIndex(30, 60, 200), nearestIndex(40, 80, 220)};
    const std::uint8_t sand = nearestIndex(230, 210, 140);
    std::mt19937 noise(4);
    const auto groundOf = [&](const std::uint8_t* colours) {
        PaletteImage ground;
        ground.width = 256;
        ground.height = 256;
        for (int i = 0; i < 256 * 256; ++i) {
            ground.pixels.push_back(colours[noise() % 2]);
        }
        return ground;
    };
    std::vector<PieceLand> lands = {makePieceLand(groundOf(greens), 85), makePieceLand(groundOf(blues), 0)};
    SectionStamp piece;
    piece.tileWidth = 16;
    piece.tileHeight = 16;
    for (int ty = 0; ty < 16; ++ty) {
        for (int tx = 0; tx < 16; ++tx) {
            piece.indices.push_back(static_cast<std::uint32_t>(ty * 16 + tx));
            for (int y = 0; y < 32; ++y) {
                for (int x = 0; x < 32; ++x) {
                    const int px = tx * 32 + x;
                    const int py = ty * 32 + y;
                    const std::uint8_t colour = px < 232 ? lands[0].ground.at(px % 256, py % 256)
                        : px >= 280 ? lands[1].ground.at(px % 256, py % 256) : sand;
                    piece.tileImages.push_back(colour);
                }
            }
        }
    }
    piece.tileCount = 256;
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            piece.heights.push_back(static_cast<std::uint8_t>(x < 15 ? 85 : 0));
        }
    }
    expect(pieceCornerLands(piece, lands, {0, 1}) == std::array<int, 4>{0, 1, 0, 1}, "the corners of a piece are found by height and colour");
    const SectionStamp halved = halvePiece(piece, lands, {0, 1}, 7);
    expect(halved.tileWidth == 8 && halved.tileHeight == 8 && halved.heights.size() == 256, "a halved piece is 8 x 8 tiles with two heights a tile");
    expect(halved.heights.front() == 85 && halved.heights[15] == 0, "the heights are halved too");
    const PaletteImage out = sectionImage(halved);
    // The corner tiles are flat ground, so they are the lands' own tiles, whole.
    const auto isGroundTile = [&](int tileX, int tileY, const PaletteImage& ground) {
        for (int oy = 0; oy < ground.height; oy += 32) {
            for (int ox = 0; ox < ground.width; ox += 32) {
                bool same = true;
                for (int y = 0; y < 32 && same; ++y) {
                    for (int x = 0; x < 32 && same; ++x) {
                        same = out.at(tileX * 32 + x, tileY * 32 + y) == ground.at(ox + x, oy + y);
                    }
                }
                if (same) {
                    return true;
                }
            }
        }
        return false;
    };
    expect(isGroundTile(0, 0, lands[0].ground) && isGroundTile(0, 7, lands[0].ground), "flat grass in a halved piece is the grass's own tiles");
    expect(isGroundTile(7, 0, lands[1].ground) && isGroundTile(7, 7, lands[1].ground), "flat water in a halved piece is the water's own tiles");
    int sandPixels = 0;
    for (int y = 0; y < 256; ++y) {
        for (int x = 120; x < 136; ++x) {
            sandPixels += out.at(x, y) == sand ? 1 : 0;
        }
    }
    expect(sandPixels > 256 * 8, "the sand band survives, at half width: " + std::to_string(sandPixels));

    // A coast kept at full detail. Its 16 x 16 pieces have flat grass where their corners are land, a band of
    // rock 160 pixels wide beyond it, and water past that.
    expect(coastPieceCorners("Coast-Land-TL-01") == LandCorners{true, false, false, false}, "Coast-Land-TL is land at the top left");
    expect(coastPieceCorners("Coast-Water-BR-02") == LandCorners{true, true, true, false}, "Coast-Water-BR is land but for the bottom right");
    expect(coastPieceCorners("Coast-Water-B-01") == LandCorners{true, true, false, false}, "Coast-Water-B has its water along the bottom");
    expect(!coastPieceCorners("Blend-GreenMars-B-01"), "a blend is not a coast piece");
    expect(coastPieceCorners("Coast-Lava-B") == LandCorners{true, true, false, false}, "Coast-Lava-B has its lava along the bottom");
    using Levels = std::array<int, 4>;
    expect(coastPieceLevels("ShallowCoast-Water-B-01") == Levels{0, 0, 1, 1}, "ShallowCoast-Water-B has shallows along the bottom");
    expect(coastPieceLevels("ShallowDeep-Shallow-T-01") == Levels{1, 1, 2, 2}, "ShallowDeep-Shallow-T has shallows along the top and water below");
    expect(coastPieceLevels("ShallowDeep-Deep-BL-02") == Levels{1, 1, 2, 1}, "ShallowDeep-Deep-BL is water at the bottom left");
    expect(coastPieceLevels("DSL-Land-B-Shallow-TL-Water-TR") == Levels{1, 2, 0, 0}, "a DSL piece names land, shallows and water");
    expect(coastPieceLevels("DSL-Land-TL-Shallow-BL_and_TR-Water-BR") == Levels{0, 1, 1, 2}, "a DSL piece can name shallows at two corners");
    expect(!coastPieceLevels("DSL-Land-B-Shallow-TL-Water-TL"), "a DSL piece must name every corner once");
    const std::uint8_t rockColours[4] = {nearestIndex(120, 90, 140), nearestIndex(70, 50, 80), nearestIndex(170, 150, 190), nearestIndex(25, 20, 35)};
    const auto bigGroundOf = [&](const std::uint8_t* colours) {
        PaletteImage ground;
        ground.width = 512;
        ground.height = 512;
        for (int i = 0; i < 512 * 512; ++i) {
            ground.pixels.push_back(colours[noise() % 2]);
        }
        return ground;
    };
    const PaletteImage grass = bigGroundOf(greens);
    const PaletteImage sea = bigGroundOf(blues);
    const auto coastPiece = [&](const LandCorners& corners) {
        SectionStamp coast;
        coast.tileWidth = 16;
        coast.tileHeight = 16;
        coast.tileCount = 256;
        PaletteImage picture;
        picture.width = 512;
        picture.height = 512;
        for (int y = 0; y < 512; ++y) {
            for (int x = 0; x < 512; ++x) {
                double nearest = 1.0e9;
                for (int corner = 0; corner < 4; ++corner) {
                    if (!corners[static_cast<std::size_t>(corner)]) {
                        continue;
                    }
                    const int x0 = (corner & 1) != 0 ? 256 : 0;
                    const int y0 = (corner & 2) != 0 ? 256 : 0;
                    const double dx = std::max({0, x0 - x, x - (x0 + 255)});
                    const double dy = std::max({0, y0 - y, y - (y0 + 255)});
                    nearest = std::min(nearest, std::sqrt(dx * dx + dy * dy));
                }
                picture.pixels.push_back(nearest <= 0.0 ? grass.at(x, y) : nearest < 160.0 ? rockColours[noise() % 4] : sea.at(x, y));
            }
        }
        for (int ty = 0; ty < 16; ++ty) {
            for (int tx = 0; tx < 16; ++tx) {
                coast.indices.push_back(static_cast<std::uint32_t>(ty * 16 + tx));
                for (int y = 0; y < 32; ++y) {
                    for (int x = 0; x < 32; ++x) {
                        coast.tileImages.push_back(picture.at(tx * 32 + x, ty * 32 + y));
                    }
                }
            }
        }
        for (int y = 0; y < 32; ++y) {
            for (int x = 0; x < 32; ++x) {
                const bool land = corners[static_cast<std::size_t>((y >= 16 ? 2 : 0) + (x >= 16 ? 1 : 0))];
                coast.heights.push_back(static_cast<std::uint8_t>(land ? 85 : 0));
            }
        }
        return coast;
    };
    std::array<SectionStamp, 4> straights;
    const char* straightNames[4] = {"Coast-Water-B-01", "Coast-Water-T-01", "Coast-Water-R-01", "Coast-Water-L-01"};
    for (std::size_t s = 0; s < 4; ++s) {
        straights[s] = coastPiece(*coastPieceCorners(straightNames[s]));
    }
    const DetailedCoastMaker coastMaker(grass, sea, straights);
    expect(coastMaker.canMake({0, 0, 1, 1}) && !coastMaker.canMake({0, 1, 2, 2}), "a coast maker draws only the grounds it knows");
    const LandCorners topLeft = *coastPieceCorners("Coast-Land-TL-01");
    const SectionStamp cornerSource = coastPiece(topLeft);
    const SectionStamp corner = coastMaker.make(cornerSource, topLeft);
    const SectionStamp straight = coastMaker.make(straights[0], *coastPieceCorners("Coast-Water-B-01"));
    const SectionStamp sideways = coastMaker.make(straights[2], *coastPieceCorners("Coast-Water-R-01"));
    expect(corner.tileWidth == 8 && corner.tileHeight == 8 && corner.heights.size() == 256, "a full-detail coast piece is 8 x 8 tiles with two heights a tile");
    expect(corner.heights.front() == 85 && corner.heights.back() == 0, "a full-detail coast piece's heights are halved");
    const PaletteImage cornerOut = sectionImage(corner);
    bool groundAligned = true;
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            groundAligned = groundAligned && cornerOut.at(x, y) == grass.at(x, y) && cornerOut.at(224 + x, 224 + y) == sea.at(224 + x, 224 + y);
        }
    }
    expect(groundAligned, "a full-detail coast piece's flat ground is its bases' texture from their top-left corners");
    // The band is drawn with full-size copies of the 16 x 16 band, where a halved band has none. Windows across
    // a seam between two patches, or in a side strip drawn from another piece, are not whole copies.
    const PaletteImage cornerIn = sectionImage(cornerSource);
    const auto isRock = [&](std::uint8_t colour) { return std::find(std::begin(rockColours), std::end(rockColours), colour) != std::end(rockColours); };
    const auto windowAt = [](const PaletteImage& image, int x, int y) {
        std::uint64_t hash = 1469598103934665603ull;
        for (int v = 0; v < 4; ++v) {
            for (int u = 0; u < 4; ++u) {
                hash = (hash ^ image.at(x + u, y + v)) * 1099511628211ull;
            }
        }
        return hash;
    };
    std::set<std::uint64_t> sourceWindows;
    for (int y = 0; y + 4 <= 512; ++y) {
        for (int x = 0; x + 4 <= 512; ++x) {
            sourceWindows.insert(windowAt(cornerIn, x, y));
        }
    }
    int rockWindows = 0;
    int copiedWindows = 0;
    for (int y = 0; y + 4 <= 256; y += 2) {
        for (int x = 0; x + 4 <= 256; x += 2) {
            bool allRock = true;
            for (int v = 0; v < 4 && allRock; ++v) {
                for (int u = 0; u < 4 && allRock; ++u) {
                    allRock = isRock(cornerOut.at(x + u, y + v));
                }
            }
            if (allRock) {
                ++rockWindows;
                copiedWindows += sourceWindows.count(windowAt(cornerOut, x, y)) != 0 ? 1 : 0;
            }
        }
    }
    expect(rockWindows > 400 && copiedWindows * 10 > rockWindows * 6,
        "a full-detail band is full-size copies of the 16 x 16 band: " + std::to_string(copiedWindows) + " of " + std::to_string(rockWindows));
    // Pieces whose sides the coast crosses the same way end in the same strip there.
    const PaletteImage straightOut = sectionImage(straight);
    const PaletteImage sidewaysOut = sectionImage(sideways);
    bool sameLeft = true;
    bool sameTop = true;
    for (int i = 0; i < 256; ++i) {
        for (int d = 0; d < 3; ++d) {
            sameLeft = sameLeft && cornerOut.at(d, i) == straightOut.at(d, i);
            sameTop = sameTop && cornerOut.at(i, d) == sidewaysOut.at(i, d);
        }
    }
    expect(sameLeft && sameTop, "coast pieces crossed the same way along a side share that side's strip");
    // The band runs from the land for about two thirds of its 16 x 16 width: neither halved nor whole.
    int bandRows = 0;
    for (int y = 0; y < 256; ++y) {
        bandRows += isRock(straightOut.at(128, y)) ? 1 : 0;
    }
    expect(bandRows > 90 && bandRows < 125, "a full-detail band is cut to about two thirds of its width: " + std::to_string(bandRows));
}

void testRandomMapProgress() {
    using namespace galaxy;
    RmsObjectSettings objects;
    objects.features = {{"ArchiTree01", "archipelago", "trees", 1, 1, 0, false}};
    objects.terrainLands = {"", "Desert", "Lava", "Desert"};
    objects.terrainLiquid = {true, false, false, false};
    objects.cellsPerNode = 4;
    objects.cellsWide = 8 * 4;
    objects.cellsHigh = 8 * 4;
    const RmsScript script = readScript(
        "<LAND_GENERATION>\nbase_terrain GRASS\n<OBJECTS_GENERATION>\n"
        "create_object TREES { number_of_objects 4 number_of_groups 3 }\n"
        "create_object TREES { number_of_objects 6 }\n");
    // Each step is reported in order, and the run ends with the objects step finished.
    std::vector<std::pair<RandomMapStage, double>> reports;
    RandomMapOptions options;
    options.objects = &objects;
    options.progress = [&](RandomMapStage stage, double fraction) { reports.emplace_back(stage, fraction); };
    PlainCanvas canvas(9, 9);
    std::mt19937 rng(5);
    runRandomMapScript(script, canvas, plainNames(), options, rng);
    bool ordered = !reports.empty() && reports.front().first == RandomMapStage::Lands;
    for (std::size_t i = 1; i < reports.size(); ++i) {
        const auto& [stage, fraction] = reports[i];
        const auto& [before, beforeFraction] = reports[i - 1];
        ordered = ordered && (stage > before || (stage == before && fraction >= beforeFraction)) && fraction >= 0.0 && fraction <= 1.0;
    }
    expect(ordered, "random map progress moves forward through the steps");
    expect(!reports.empty() && reports.back().first == RandomMapStage::Objects && reports.back().second == 1.0,
        "random map progress ends with the objects placed");
    // A cancelled run stops with RandomMapCancelled.
    std::atomic<bool> cancel{false};
    options.cancel = &cancel;
    options.progress = [&](RandomMapStage stage, double) {
        if (stage == RandomMapStage::Terrain) {
            cancel = true;
        }
    };
    bool stopped = false;
    try {
        PlainCanvas again(9, 9);
        runRandomMapScript(script, again, plainNames(), options, rng);
    } catch (const RandomMapCancelled&) {
        stopped = true;
    }
    expect(stopped, "a cancelled random map stops");
}

void testStartsAndResources() {
    using namespace galaxy;
    RmsObjectSettings objects;
    objects.features = {
        {"Tree1", "greenworld", "trees", 1, 1, 0, false},
        {"RockMetal1", "greenworld", "rocks", 3, 3, 127, false},
        {"Scrap1", "All Worlds", "reclaimable metal", 2, 2, 50, false},
        {"GreenVent01", "greenworld", "steamvents", 1, 1, 0, true},
        {"Rock", "greenworld", "rocks", 1, 1, 6, false},
        {"GreenAquaOre1", "greenworld", "Metal", 3, 3, 116, false},
    };
    objects.terrainLands = {"Green", "Green", "Lava", "Desert"};
    objects.terrainLiquid = {true, false, false, false};
    objects.cellsPerNode = 4;
    objects.cellsWide = 24 * 4;
    objects.cellsHigh = 12 * 4;
    RandomMapOptions options;
    options.players = 2;
    options.objects = &objects;
    const auto groundOf = [](const PlainCanvas& canvas, int x, int y) {
        const int lx = x / 4;
        const int ly = y / 4;
        const int corner = canvas.at(lx, ly);
        return corner == canvas.at(lx + 1, ly) && corner == canvas.at(lx, ly + 1) && corner == canvas.at(lx + 1, ly + 1) ? corner : -1;
    };
    {
        // Player lands bring their starts; metal and vents go near each player.
        PlainCanvas canvas(25, 13);
        std::mt19937 rng(8);
        const RmsScript script = readScript(
            "<LAND_GENERATION>\nbase_terrain WATER\n"
            "create_player_lands { terrain_type GRASS land_percent 60 base_size 2 }\n"
            "<OBJECTS_GENERATION>\n"
            "create_object METAL_NODES { number_of_objects 2 set_place_for_every_player min_distance_to_players 8 max_distance_to_players 20 }\n"
            "create_object GEO_VENTS { number_of_objects 1 set_place_for_every_player max_distance_to_players 24 }\n"
            "create_object TREES { number_of_objects 60 }\n");
        const RandomMapOutcome outcome = runRandomMapScript(script, canvas, plainNames(), options, rng);
        expect(outcome.placesStarts && outcome.starts.size() == 2, "player lands get a start each");
        bool onLand = true;
        for (const RmsStart& start : outcome.starts) {
            onLand = onLand && groundOf(canvas, start.x, start.y) == 1;
            const auto& origin = outcome.playerOrigins[static_cast<std::size_t>(start.player - 1)];
            onLand = onLand && std::abs(start.x - origin.first * 4) <= 8 && std::abs(start.y - origin.second * 4) <= 8;
        }
        expect(onLand, "each start sits on its land's origin");
        int metal = 0;
        int vents = 0;
        bool clear = true;
        bool near = true;
        for (const RmsPlacedFeature& feature : outcome.features) {
            double closest = 1e9;
            for (const RmsStart& start : outcome.starts) {
                closest = std::min(closest, std::hypot(feature.x - start.x, feature.y - start.y));
            }
            clear = clear && closest > 6.0;
            if (feature.name == "RockMetal1") {
                ++metal;
                near = near && closest <= 21.0;
            } else if (feature.name == "GreenVent01") {
                ++vents;
                near = near && closest <= 25.0;
            }
        }
        expect(metal == 4 && vents == 2, "two metal nodes and a vent for each player: " + std::to_string(metal) + ", " + std::to_string(vents));
        bool dry = true;
        for (const RmsPlacedFeature& feature : outcome.features) {
            dry = dry && feature.name != "GreenAquaOre1";
        }
        expect(dry, "underwater metal never goes on dry land");
        expect(near, "resources stay within max_distance_to_players");
        expect(clear, "no doodad lands on a start");
    }
    {
        // terrain_to_place_on a sea base puts the sea-floor deposits there, and only those.
        PlainCanvas canvas(25, 13);
        std::mt19937 rng(3);
        const RmsScript script = readScript(
            "<LAND_GENERATION>\nbase_terrain WATER\n"
            "<OBJECTS_GENERATION>\ncreate_object METAL_NODES { number_of_objects 6 terrain_to_place_on WATER }\n");
        const RandomMapOutcome outcome = runRandomMapScript(script, canvas, plainNames(), options, rng);
        int aqua = 0;
        for (const RmsPlacedFeature& feature : outcome.features) {
            aqua += feature.name == "GreenAquaOre1" ? 1 : 0;
        }
        expect(aqua == 6 && outcome.features.size() == 6, "metal in the sea is all underwater metal");
    }
    {
        // Ground with no metal of its own falls back to the deposits made for all worlds.
        PlainCanvas canvas(25, 13);
        std::mt19937 rng(2);
        const RmsScript script = readScript(
            "<LAND_GENERATION>\nbase_terrain DESERT\n"
            "<OBJECTS_GENERATION>\ncreate_object METAL_NODES { number_of_objects 5 }\ncreate_object GEO_VENTS { number_of_objects 2 }\n");
        const RandomMapOutcome outcome = runRandomMapScript(script, canvas, plainNames(), options, rng);
        int scrap = 0;
        for (const RmsPlacedFeature& feature : outcome.features) {
            scrap += feature.name == "Scrap1" ? 1 : 0;
        }
        expect(scrap == 5, "desert without metal of its own uses the all-worlds deposits");
        expect(!outcome.placesStarts, "no player lands and no START_POSITION leave the starts alone");
        expect(hasMessage(outcome.messages, 5, "GEO_VENTS placed nothing"), "no vent suits the desert, and no all-worlds vent exists here");
    }
    {
        // START_POSITION without player lands spreads the players out.
        RandomMapOptions four = options;
        four.players = 4;
        PlainCanvas canvas(25, 13);
        std::mt19937 rng(6);
        const RmsScript script = readScript(
            "<LAND_GENERATION>\nbase_terrain GRASS\n<OBJECTS_GENERATION>\ncreate_object START_POSITION { min_distance_to_map_edge 6 }\n");
        const RandomMapOutcome outcome = runRandomMapScript(script, canvas, plainNames(), four, rng);
        expect(outcome.starts.size() == 4, "START_POSITION places one start per player");
        double closest = 1e9;
        for (std::size_t a = 0; a < outcome.starts.size(); ++a) {
            for (std::size_t b = a + 1; b < outcome.starts.size(); ++b) {
                closest = std::min(closest, std::hypot(outcome.starts[a].x - outcome.starts[b].x, outcome.starts[a].y - outcome.starts[b].y));
            }
        }
        expect(closest > 25.0, "starts spread out across the map: " + std::to_string(closest));
        std::set<int> players;
        for (const RmsStart& start : outcome.starts) {
            players.insert(start.player);
        }
        expect(players.size() == 4, "each player has their own start");
    }
    const RmsFeature vent{"LavaVent001", "lava", "steamvents", 1, 1, 0, true};
    const RmsFeature ore{"GreenAquaOre1", "greenworld", "Metal", 3, 3, 116, false};
    expect(underwaterFeature(ore) && underwaterFeature({"genericmetal1aqua", "allworld", "All Worlds (Aqua)", 2, 2, 255, false})
               && underwaterFeature({"Kelp03", "cd_lost_kelp", "kelp", 1, 1, 0, false}),
        "aqua deposits and kelp are underwater features");
    expect(!underwaterFeature({"RockMetal1", "greenworld", "rocks", 3, 3, 127, false}) && !underwaterFeature({"Tree1", "greenworld", "trees", 1, 1, 0, false}),
        "rocks and trees are not");
    const RmsFeature hidden{"InvisMetal", "All Worlds", "Invisible Metal", 1, 1, 50, false};
    expect(featureIsDoodad(vent, DoodadKind::GeoVents) && doodadLand(vent, DoodadKind::GeoVents) == "Lava", "a lava vent is a GEO_VENT for lava");
    {
        RmsFeature desertVent{"DesertVent03", "Desert", "steamvents", 1, 1};
        desertVent.geothermal = true;
        RmsFeature deathValleyVent{"DVVent01", "deathvalley", "DeathValley", 1, 1};
        deathValleyVent.geothermal = true;
        expect(featureIsDoodad(desertVent, DoodadKind::GeoVents) && doodadLand(desertVent, DoodadKind::GeoVents) == "Desert",
            "Desert's steamvents are its GEO_VENTS");
        expect(!featureIsDoodad(deathValleyVent, DoodadKind::GeoVents), "the Death Valley vents are never put on Desert ground");
    }
    expect(featureIsDoodad(ore, DoodadKind::MetalNodes) && !featureIsDoodad(ore, DoodadKind::Rocks), "ore is a METAL_NODE, not a rock");
    expect(!featureIsDoodad(hidden, DoodadKind::MetalNodes), "invisible metal is not a metal node");
    expect(featureIsDoodad({"RockMetal1", "greenworld", "rocks", 3, 3, 127, false}, DoodadKind::MetalNodes)
               && featureIsDoodad({"RockMetal3", "greenworld", "metal", 3, 3, 127, false}, DoodadKind::MetalNodes),
        "Cavedog's RockMetal deposits are GreenWorld metal nodes");
    expect(!featureIsDoodad({"gwmetal2", "Greenland", "metal", 6, 3, 255, false}, DoodadKind::MetalNodes)
               && !featureIsDoodad({"TAVMetal1", "greenworld", "TAV", 3, 3, 223, false}, DoodadKind::MetalNodes)
               && !featureIsDoodad({"TAVMETAL2", "All Worlds", "TAV", 3, 3, 127, false}, DoodadKind::MetalNodes)
               && !featureIsDoodad({"GreenRockOre1", "greenworld", "metal", 3, 3, 100, false}, DoodadKind::MetalNodes)
               && !featureIsDoodad({"GZMetal01", "Archipelago", "GZ", 3, 3, 150, false}, DoodadKind::MetalNodes),
        "third-party metal deposits are left out, and only RockMetal goes on GreenWorld land");
    expect(featureIsDoodad({"DryMetal01", "Desert", "metal", 3, 3, 112, false}, DoodadKind::MetalNodes)
               && featureIsDoodad({"DryMetal03", "Desert", "metal", 3, 3, 223, false}, DoodadKind::MetalNodes)
               && !featureIsDoodad({"DVMetal1", "deathvalley", "DeathValley", 3, 3, 223, false}, DoodadKind::MetalNodes)
               && !featureIsDoodad({"ClayMetal4", "claydesert", "ClayDesert", 3, 3, 161, false}, DoodadKind::MetalNodes)
               && !featureIsDoodad({"DryMetalB02", "Desert", "metal", 3, 3, 100, false}, DoodadKind::MetalNodes)
               && !featureIsDoodad({"DVAquaOre1", "deathvalley", "DeathValley", 3, 3, 100, false}, DoodadKind::MetalNodes)
               && featureIsDoodad({"wetaquaore1", "WetDesert", "metal", 3, 3, 100, false}, DoodadKind::MetalNodes),
        "only DryMetal01 to 03 are Desert metal nodes");
    {
        const RmsFeature arch{"ArchMetal2", "archipelago", "metal", 3, 3, 116, false};
        const RmsFeature archB{"ArchMetalB1", "archipelago", "metal", 3, 3, 150, false};
        const RmsFeature archC{"ArchMetalC1", "archipelago", "metal", 3, 3, 127, false};
        expect(doodadLand(arch, DoodadKind::MetalNodes) == "Archi" && featureSuitsBase(arch, "Base-78") && !featureSuitsBase(arch, "Base-194"),
            "ArchMetal1 to 3 suit Archipelago Base-78 only");
        expect(doodadLand(archB, DoodadKind::MetalNodes) == "Archi" && featureSuitsBase(archB, "Base-194") && !featureSuitsBase(archB, "Base-78"),
            "ArchMetalB suits Archipelago Base-194 only");
        expect(doodadLand(archC, DoodadKind::MetalNodes) == "Lava" && featureSuitsBase(archC, "Base-86") && featureSuitsBase(archC, "base-190")
                   && !featureSuitsBase(archC, "Base-78"),
            "ArchMetalC belongs to Lava Base-86 and Base-190");
        expect(featureSuitsBase({"LavaMetal1", "lava", "metal", 3, 3, 100, false}, "Base-1"), "features without a home suit every Base tile");
        const RmsFeature palm{"Palm03", "archipelago", "trees", 1, 1, 0, false};
        expect(featureIsDoodad(palm, DoodadKind::Palms) && featureIsDoodad(palm, DoodadKind::Trees)
                   && !featureIsDoodad({"ArchiTree01", "archipelago", "trees", 1, 1, 0, false}, DoodadKind::Palms)
                   && !featureIsDoodad({"Palm03crisp", "archipelago", "trees", 1, 1, 0, false}, DoodadKind::Palms),
            "PALMS are the palm trees, and not burnt ones");
        const RmsFeature lushRock{"LushRock03", "lush", "rocks", 2, 2, 25, false};
        const RmsFeature crushed{"LushCrushed205", "lush", "rocks", 3, 3, 25, false};
        expect(featureIsDoodad(lushRock, DoodadKind::Rocks) && featureIsDoodad(crushed, DoodadKind::Rocks)
                   && featureSuitsLand(lushRock, DoodadKind::Rocks, "Acid") && featureSuitsLand(crushed, DoodadKind::Rocks, "Acid")
                   && featureSuitsLand(lushRock, DoodadKind::Rocks, "Lush"),
            "Lush rocks, crushed ones too, are Acid's ROCKS as well as Lush's");
        for (const char* crystal : {"CrysBIGvar1", "CrysBIGvar2", "Crysvar1", "Crysvar2"}) {
            const RmsFeature feature{crystal, "ground zero", "Crystals", 2, 2, 50, false};
            bool any = false;
            for (const DoodadKindInfo& info : doodadKinds()) {
                any = any || featureIsDoodad(feature, info.kind);
            }
            expect(!any, "Ground Zero crystals are in no doodad kind");
        }
        // A 6 x 4 height grid: flat at 40 with a 3 x 2 hill rising to 90 at the right.
        std::vector<std::uint8_t> heights(24, 40);
        for (int y = 1; y <= 2; ++y) {
            for (int x = 3; x <= 5; ++x) {
                heights[static_cast<std::size_t>(y * 6 + x)] = 90;
            }
        }
        expect(footprintRise(heights, 6, 4, 0, 0, 2, 2) == 0, "flat ground does not rise");
        expect(footprintRise(heights, 6, 4, 2, 0, 1, 1) == 50 && footprintRise(heights, 6, 4, 2, 0, 1, 1) > kMetalNodeMaxRise,
            "a footprint whose far edge touches the hill rises with it");
        expect(footprintRise(heights, 6, 4, 4, 2, 5, 5) == 50, "a footprint past the map's edge is measured inside it");
        expect(tileIsLevel(heights, 6, 4, 1, 1) && tileIsLevel(heights, 6, 4, 0, 0), "a tile with four equal heights is level");
        expect(!tileIsLevel(heights, 6, 4, 2, 0) && !tileIsLevel(heights, 6, 4, 3, 1), "a tile with one raised height cell is not level");
        expect(tileIsLevel(heights, 5, 4, 4, 0) == (heights[4] == heights[9]), "a tile cut by the map's edge checks only its cells inside");
        expect(footprintIsLevel(heights, 6, 4, 0, 0, 3, 4), "a 3 x 4 footprint on flat ground is level");
        expect(!footprintIsLevel(heights, 6, 4, 1, 0, 3, 2), "a footprint with one raised height cell is not level");
        expect(footprintIsLevel(heights, 6, 4, 3, 1, 3, 2), "a footprint wholly on the hilltop is level");
        expect(!footprintIsLevel(heights, 6, 4, 4, 2, 4, 4), "a footprint past the map's edge is not level");
        {
            // A node on the hill at (4, 1) moves to the nearest flat, free spot at level 40.
            std::vector<std::uint8_t> occupied(24, 0);
            occupied[static_cast<std::size_t>(0 * 6 + 2)] = 1;
            int x = -1;
            int y = -1;
            expect(findFlatSpot(heights, occupied, 6, 4, 1, 1, 4, 1, 40, kMetalNodeMaxRise, 8, x, y) && x == 4 && y == 3,
                "a node on a hill moves to the nearest free flat cell");
            expect(!findFlatSpot(heights, occupied, 6, 4, 1, 1, 4, 1, 40, kMetalNodeMaxRise, 1, x, y), "and stays put when none is in reach");
            expect(!findFlatSpot(heights, occupied, 6, 4, 1, 1, 4, 1, 120, kMetalNodeMaxRise, 8, x, y), "and never moves to another level");
        }
        expect(!featureSuitsLand(lushRock, DoodadKind::Rocks, "Green") && !featureSuitsLand({"LushTree1", "lush", "trees", 1, 1, 0, false}, DoodadKind::Trees, "Acid"),
            "only rocks are lent, and only to Acid");
    }
}

void testStampBrushes() {
    using namespace galaxy;
    expect(stampBrushScriptName("Lava", "Pool-86 16x16") == "LAVA_POOL-61_16X16" && stampBrushScriptName("GreenWorld", "Island 8x8") == "GREENWORLD_ISLAND_8X8",
        "a stamp button's script name is its world and its name");
    const std::vector<RandomMapStampBrush> brushes = {
        {"GREENWORLD_HILL-60_8X8", "GREENWORLD_BASE-60", {{"h8", 8, 8}}},
        {"GREENWORLD_HILL-60_16X16", "GREENWORLD_BASE-60", {{"h16", 16, 16}}},
        {"GREENWORLD_ISLAND_8X8", "GREENWORLD_BASE-0", {{"i16", 16, 16}}},
        {"GREENWORLD_ROUGH-60", "GREENWORLD_BASE-60", {{"r8", 8, 8}}},
        // Desert's plateaus mix sizes, rectangles among them.
        {"DESERT_PLATEAUS-55", "GREENWORLD_BASE-60", {{"p32", 32, 32}, {"p56", 56, 32}}},
    };
    const auto sizeOf = [&](const std::string& path) {
        for (const RandomMapStampBrush& brush : brushes) {
            for (const RandomMapStampSection& section : brush.sections) {
                if (section.path == path) {
                    return std::make_pair(section.width, section.height);
                }
            }
        }
        return std::make_pair(0, 0);
    };
    const BrushGraph graph({0, 85}, {"Green", "Green"});
    BrushCanvas canvas(13, 9, graph);
    RmsTerrainNames names;
    names.find = [](std::string_view name) { return name == "GREENWORLD_BASE-0" ? 0 : (name == "GREENWORLD_BASE-60" ? 1 : -1); };
    names.isStamp = [&](std::string_view name) {
        for (const RandomMapStampBrush& brush : brushes) {
            if (brush.name == name) {
                return true;
            }
        }
        return false;
    };
    std::mt19937 rng(5);
    const RmsScript script = readScript(
        "<TERRAIN_GENERATION>\n"
        "create_terrain DESERT_PLATEAUS-55 { number_of_clumps 4 }\n"
        "create_terrain GREENWORLD_HILL-60_16X16 { number_of_clumps 6 spacing_to_other_terrain_types 1 }\n"
        "create_terrain GREENWORLD_HILL-60_8X8 { number_of_clumps 30 }\n"
        "create_terrain GREENWORLD_ISLAND_8X8 { number_of_clumps 2 base_terrain GREENWORLD_BASE-60 }\n"
        "create_terrain GREENWORLD_ROUGH-60 { land_percent 2 }\n");
    RandomMapOptions options;
    RmsCanvas& plain = canvas;
    RandomMapOutcome outcome = runRandomMapScript(script, plain, names, options, rng);
    expect(outcome.stampCommands.size() == 5 && outcome.messages.empty(), "stamp brushes are set aside without notes");
    // Water on the left third, grass on the rest.
    canvas.fill(1);
    for (int y = 0; y < 9; ++y) {
        for (int x = 0; x < 4; ++x) {
            canvas.paint(x, y, 0);
        }
    }
    std::vector<RmsMessage> notes;
    const std::vector<RandomMapStamp> stamps = planStampBrushes(script, outcome, brushes, canvas, names, 12 * 16, 8 * 16, rng, notes);
    std::map<std::string, int> counts;
    bool placedWell = true;
    std::set<std::pair<int, int>> tiles;
    for (const RandomMapStamp& stamp : stamps) {
        const auto [w, h] = sizeOf(stamp.sectionPath);
        const int want = stamp.sectionPath == "i16" ? 0 : 1;
        for (int cy = stamp.tileY / 16; cy <= (stamp.tileY + h - 1) / 16; ++cy) {
            for (int cx = stamp.tileX / 16; cx <= (stamp.tileX + w - 1) / 16; ++cx) {
                const std::array<int, 4> corners = canvas.cellCorners(cx, cy);
                placedWell = placedWell && corners[0] == want && corners[1] == want && corners[2] == want && corners[3] == want;
            }
        }
        // Snapped as the Tile Brush snaps: a cell or smaller on its grid, larger centred on a cell corner.
        const auto snapped = [](int origin, int size) { return size > 16 ? (origin + size / 2) % 16 == 0 : origin % size == 0; };
        placedWell = placedWell && snapped(stamp.tileX, w) && snapped(stamp.tileY, h) && stamp.tileX + w <= 192 && stamp.tileY + h <= 128;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                placedWell = placedWell && tiles.insert({stamp.tileX + x, stamp.tileY + y}).second;
            }
        }
        ++counts[stamp.sectionPath];
    }
    expect(placedWell, "stamps sit on flat ground of their base, snapped like the brush, and never overlap");
    expect(counts["p32"] + counts["p56"] == 4 && counts["h16"] == 6 && counts["h8"] == 30 && counts["i16"] == 2,
        "every stamp as many as asked, plateaus of both sizes included");
    expect(counts["r8"] == 8, "land_percent 2 of a 192 x 128 map is eight 8 x 8 rough patches: " + std::to_string(counts["r8"]));
    expect(hasMessage(notes, 5, "only goes on GREENWORLD_BASE-0"), "a base_terrain the stamp cannot use is pointed out");

    {
        // create_elevation places the hills of its base_terrain, 16 x 16 ones only from elevation 4 up.
        BrushCanvas ground(13, 9, graph);
        const RmsScript hills = readScript(
            "<ELEVATION_GENERATION>\n"
            "create_elevation 2 { base_terrain GREENWORLD_BASE-60 number_of_clumps 6 number_of_tiles 2000 }\n"
            "create_elevation 7 { base_terrain GREENWORLD_BASE-60 number_of_clumps 6 }\n"
            "create_elevation 3 { number_of_clumps 2 }\n"
            "create_elevation 3 { base_terrain GREENWORLD_BASE-0 number_of_clumps 2 }\n");
        RmsCanvas& plainGround = ground;
        const RandomMapOutcome raised = runRandomMapScript(hills, plainGround, names, options, rng);
        ground.fill(1);
        expect(raised.elevationCommands.size() == 4, "every create_elevation is set aside");
        std::vector<RmsMessage> hillNotes;
        const std::vector<RandomMapStamp> placed = planStampBrushes(hills, raised, brushes, ground, names, 12 * 16, 8 * 16, rng, hillNotes);
        int small = 0;
        int big = 0;
        bool hillsOnly = true;
        for (const RandomMapStamp& stamp : placed) {
            small += stamp.sectionPath == "h8" ? 1 : 0;
            big += stamp.sectionPath == "h16" ? 1 : 0;
            hillsOnly = hillsOnly && (stamp.sectionPath == "h8" || stamp.sectionPath == "h16");
        }
        expect(hillsOnly && small + big == 12 && big > 0, "elevation is the base's hills, and number_of_tiles does not multiply them: "
                                                                + std::to_string(small) + " + " + std::to_string(big));
        expect(hasMessage(hillNotes, 4, "needs base_terrain") && hasMessage(hillNotes, 5, "found no hills for GREENWORLD_BASE-0"),
            "elevation without base_terrain, or on ground with no hills, says so");
    }
}

void testCliffs() {
    using namespace galaxy;
    // GRASS rises by cliffs to LAVA, standing in for GreenWorld Base-85 and Base-219.
    RmsTerrainNames names = plainNames();
    names.cliffAbove = [](int terrain) { return terrain == 1 ? 2 : -1; };
    RandomMapOptions options;
    options.players = 2;
    PlainCanvas canvas(20, 20);
    std::mt19937 rng(3);
    const RmsScript script = readScript(
        "<LAND_GENERATION>\nbase_terrain WATER\n"
        "create_land { terrain_type GRASS land_position 50 50 base_size 7 number_of_tiles 0 }\n"
        "<CLIFF_GENERATION>\n"
        "min_number_of_cliffs 2\nmax_number_of_cliffs 2\nmin_length_of_cliff 3\nmax_length_of_cliff 3\n"
        "cliff_curliness 30\nmin_distance_cliffs 2\ncliff_type CT_ROCK\n");
    const RandomMapOutcome outcome = runRandomMapScript(script, canvas, names, options, rng);
    // Two cliffs scaled by a 20 x 20 map, four times the reference size.
    expect(outcome.cliffs > 0 && outcome.cliffs <= 8, "cliffs are drawn: " + std::to_string(outcome.cliffs));
    int high = 0;
    bool clear = true;
    bool noSaddle = true;
    for (int y = 0; y < 20; ++y) {
        for (int x = 0; x < 20; ++x) {
            if (canvas.at(x, y) != 2) {
                continue;
            }
            ++high;
            // Each cliff node stands in grass, away from the water.
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int there = canvas.at(x + dx, y + dy);
                    clear = clear && there != 0;
                }
            }
        }
    }
    for (int y = 0; y + 1 < 20; ++y) {
        for (int x = 0; x + 1 < 20; ++x) {
            const bool a = canvas.at(x, y) == 2;
            const bool b = canvas.at(x + 1, y) == 2;
            const bool c = canvas.at(x, y + 1) == 2;
            const bool d = canvas.at(x + 1, y + 1) == 2;
            noSaddle = noSaddle && !((a && d && !b && !c) || (b && c && !a && !d));
        }
    }
    expect(high >= outcome.cliffs * 2 && high <= outcome.cliffs * 3, "each cliff is two or three nodes of high ground: " + std::to_string(high));
    expect(clear, "cliffs keep off the coast");
    expect(noSaddle, "no two cliff nodes touch only at a corner");
    expect(hasMessage(outcome.messages, 11, "cliff_type is skipped"), "cliff_type is pointed out");

    // Without a way to raise ground, the section is skipped with a note.
    PlainCanvas flat(20, 20);
    const RandomMapOutcome skipped = runRandomMapScript(script, flat, plainNames(), options, rng);
    expect(skipped.cliffs == 0 && hasMessage(skipped.messages, 4, "Cliffs cannot be drawn here"), "no cliffs without high ground");
}

void testAutoMetal() {
    using namespace galaxy;
    // A 20 x 16 tile map with Metal in the top-left 16 x 16 tile and one stray tile at 17, 9.
    const auto isMetal = [](int x, int y) { return (x < 16 && y < 16) || (x == 17 && y == 9); };
    const std::vector<std::pair<int, int>> cells = autoMetalCells(20, 16, isMetal);
    const std::vector<std::pair<int, int>> expected = {{0, 0}, {16, 0}, {0, 16}, {16, 16}, {32, 16}};
    expect(cells == expected, "a 16 x 16 Metal tile takes four MegaMetal4, and a block cut short by the edge still counts");
    expect(autoMetalCells(64, 64, [](int, int) { return false; }).empty(), "a map with no Metal gets none");

    LoadedMap map = createBlankMap(16, 16);
    expect(placeMapFeature(map, 16, 16, "Rock") == FeatureEdit::Placed, "a rock in the way");
    int placed = 0;
    int blocked = 0;
    const FeatureBatchChange change = addMapFeatures(map, {{0, 0, kAutoMetalFeature}, {16, 0, kAutoMetalFeature}, {16, 16, kAutoMetalFeature}}, &placed, &blocked);
    expect(placed == 2 && blocked == 1 && map.features.size() == 3, "adding keeps the rock and does not cover its cell");
    int again = 0;
    addMapFeatures(map, {{0, 0, kAutoMetalFeature}}, &again, &blocked);
    expect(again == 0 && blocked == 0, "running it twice adds nothing and is not blocked by its own metal");
    // On raised ground a zone moves down by half the height, in whole cells, so that drawn
    // raised as the game draws it, it sits on its block's tiles.
    const auto flat = [](int, int) { return 0; };
    const auto raised = [](int, int) { return 42; };  // ground at 85: lifted 42 pixels
    expect(autoMetalDrop(0, 16, 64, flat) == 0, "on flat ground a zone stays on its block");
    expect(autoMetalDrop(0, 16, 64, raised) == 3, "ground at 85 moves a zone down three cells: " + std::to_string(autoMetalDrop(0, 16, 64, raised)));
    expect(autoMetalDrop(0, 62, 64, raised) == 1, "a zone moved down stays on the map");
    // The lift where the zone ends up counts: here the ground rises from row 18.
    const auto step = [](int, int y) { return y >= 18 ? 64 : 32; };
    expect(autoMetalDrop(0, 16, 64, step) == 4, "the lift is read where the zone lands");
    revertFeatureBatch(map, change);
    expect(map.features.size() == 1 && map.features[0].name == "Rock", "undo takes the metal back off");
}

void testBrushCanvas() {
    using namespace galaxy;
    // GreenWorld water and grass, and Lava ground, which blends with the grass but not the water.
    const BrushGraph graph({0, 85, 86}, {"Green", "Green", "Lava"});
    BrushCanvas canvas(9, 9, graph);
    canvas.fill(0);
    canvas.paint(4, 4, 2);
    expect(canvas.at(4, 4) == 2, "the painted corner takes the lava");
    bool ring = true;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx != 0 || dy != 0) {
                ring = ring && canvas.at(4 + dx, 4 + dy) == 1;
            }
        }
    }
    expect(ring, "the brush rings lava in water with grass, the way it does by hand");
    int invalid = 0;
    for (int cy = 0; cy < 8; ++cy) {
        for (int cx = 0; cx < 8; ++cx) {
            invalid += brushCellValid(graph, canvas.cellCorners(cx, cy)) ? 0 : 1;
        }
    }
    expect(invalid == 0, "every cell has a piece after painting");
    const int left = canvas.repair([](const std::array<int, 4>& corners) { return corners[0] == corners[3]; }, 4);
    expect(left >= 0, "repair reports what is left");
}

// Big files are read and written in pieces, since Windows refuses one read or write over 2 GB.
void testStreamPieces() {
    using namespace galaxy;
    const std::size_t size = kStreamPieceBytes * 2 + 12345;
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<std::uint8_t>((i * 2654435761u) >> 13);
    }
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "galaxy-stream-pieces.bin";
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        expect(writeFully(out, bytes.data(), bytes.size()), "a buffer of several pieces is written");
    }
    std::vector<std::uint8_t> back(size);
    {
        std::ifstream in(path, std::ios::binary);
        expect(readFully(in, back.data(), back.size()), "a buffer of several pieces is read");
    }
    expect(back == bytes, "the pieces come back in order");
    std::vector<std::uint8_t> longer(size + 1);
    {
        std::ifstream in(path, std::ios::binary);
        expect(!readFully(in, longer.data(), longer.size()), "a file shorter than asked for is a failed read");
    }
    std::filesystem::remove(path);
}

void testRandomMapTiles() {
    using namespace galaxy;
    std::vector<TilesetSection> sections = {
        {"BaseTiles", "GreenWorld", "Base-85", "sections/BaseTiles/GreenWorld/Base-85.sct"},
        {"BaseTiles", "GreenWorld", "Base-0", "sections/BaseTiles/GreenWorld/Base-0.sct"},
        {"BaseTiles", "Lava", "Base-86", "sections/BaseTiles/Lava/Base-86.sct"},
        {"BaseTiles", "Lava", "Base-41", "sections/BaseTiles/Lava/Base-41.sct"},
        {"BaseTiles", "Mars", "Base-85", "sections/BaseTiles/Mars/Base-85.sct"},
        {"BaseTileBrushStrokes", "GreenWorld", "Base-85-16x16-01", "a"},
        {"BaseTileBrushStrokes", "GreenWorld", "Base-85-32x32-01", "b"},
        {"CoastTiles", "Lava", "Coast-Lava-T-01", "c"},
        {"CoastTiles", "GreenWorld", "Coast-Water-T-01", "d"},
    };
    const RandomMapTiles tiles(sections);
    expect(tiles.paints().size() == 5, "every base is a paint");
    // The folder a cell's piece comes from, the same for the Tile Brush and the generator.
    {
        const auto folder = [](std::array<PieceCorner, 4> corners, TransitionStyle style, const char* fallback) {
            PieceCorner low = corners[0];
            PieceCorner high = corners[0];
            for (const PieceCorner& corner : corners) {
                low = corner.height < low.height ? corner : low;
                high = corner.height > high.height ? corner : high;
            }
            return brushPieceFolder(corners, low, high, style, fallback);
        };
        const PieceCorner water{"Evergreen", 0};
        const PieceCorner grass2{"Evergreen2", 85};
        expect(folder({grass2, grass2, water, water}, TransitionStyle::Coast, "Evergreen") == "Evergreen2",
            "Evergreen2's coast into Evergreen's water is filed under Evergreen2");
        expect(folder({PieceCorner{"Evergreen2", 190}, PieceCorner{"Evergreen2", 190}, PieceCorner{"Evergreen", 85}, PieceCorner{"Evergreen", 85}},
                   TransitionStyle::Cliff, "Evergreen") == "Evergreen2-Evergreen",
            "the cliffs from Base-85-1 up to Base-190-2 are filed in Evergreen2-Evergreen");
        expect(folder({PieceCorner{"Evergreen", 255}, PieceCorner{"Evergreen", 255}, PieceCorner{"Evergreen", 190}, PieceCorner{"Evergreen", 190}},
                   TransitionStyle::Cliff, "Evergreen") == "Evergreen-190",
            "Evergreen's cliffs up to Base-255 are filed in Evergreen-190");
        expect(folder({PieceCorner{"Metal", 85}, PieceCorner{"Metal", 85}, PieceCorner{"Metal2", 0}, PieceCorner{"Metal2", 0}},
                   TransitionStyle::Coast, "Metal2") == "Metal2",
            "Metal's coast into Metal2's water is filed under Metal2");
        expect(folder({PieceCorner{"SnowyEvergreen", 65}, PieceCorner{"SnowyEvergreen", 65}, PieceCorner{"SnowyEvergreen", 0}, PieceCorner{"SnowyEvergreen", 0}},
                   TransitionStyle::ShallowDeep, "SnowyEvergreen") == kSnowShallowFolder,
            "SnowyEvergreen's shallows are filed in SnowyEvergreen-65");
        expect(folder({PieceCorner{"Lava", 86}, PieceCorner{"Lava", 86}, PieceCorner{"Lava", 76}, PieceCorner{"Lava", 76}},
                   TransitionStyle::Cliff, "Lava") == kLavaShoreFolder,
            "Lava's low shore is filed in Lava-76");
        expect(folder({PieceCorner{"GreenWorld", 219}, PieceCorner{"GreenWorld", 219}, PieceCorner{"GreenWorld", 85}, PieceCorner{"GreenWorld", 85}},
                   TransitionStyle::Cliff, "GreenWorld") == "GreenWorld",
            "a plain cliff comes from its own world's folder");
        // Metal has a Base-219 but no coastal cliffs, so its water reaches it through Base-85.
        const BrushGraph metal({0, 85, 219}, {"Metal", "Metal", "Metal"}, true);
        expect(metal.style(0, 2) == TransitionStyle::None && metal.distance(0, 2) == 2, "Metal's water does not join its Base-219 directly");
        const BrushGraph green({0, 85, 219}, {"Green", "Green", "Green"}, true);
        expect(green.style(0, 2) == TransitionStyle::CoastalCliffDeep, "GreenWorld's water joins its Base-219 through a coastal cliff");
        // Quagmire's ground blends with Archipelago's and Desert's sand and Lava's ground, and the piece marks Quagmire.
        const BrushGraph quagArchi({78, 85}, {"Archi", "Quag"}, true);
        expect(brushPieceName(quagArchi, {1, 1, 0, 0}) == "Blend-QuagArchi-T", "Quagmire blends with Archipelago's sand");
        const BrushGraph quagDesert({80, 85}, {"Desert", "Quag"}, true);
        expect(brushPieceName(quagDesert, {1, 1, 0, 0}) == "Blend-QuagDesert-T", "Quagmire blends with Desert's sand");
        const BrushGraph quagLava({85, 86}, {"Quag", "Lava"}, true);
        expect(brushPieceName(quagLava, {0, 0, 1, 1}) == "Blend-QuagLava-T", "Quagmire blends with Lava's ground");
        const BrushGraph quagGreen({85, 85}, {"Quag", "Green"}, true);
        expect(quagGreen.style(0, 1) == TransitionStyle::WorldBlend, "Quagmire still blends with GreenWorld");
        // Quagmire blends with Lush's lower ground, and the piece marks Quagmire whichever is painted over the other.
        const BrushGraph quagLush({77, 85}, {"Lush", "Quag"}, true);
        expect(quagLush.style(0, 1) == TransitionStyle::WorldBlend && brushPieceName(quagLush, {1, 1, 0, 0}) == "Blend-QuagLush-T"
                && brushPieceName(quagLush, {0, 0, 1, 1}) == "Blend-QuagLush-B",
            "Quagmire and Lush join with a Blend-QuagLush piece");
        const BrushGraph quagLushGreen({77, 85, 85}, {"Lush", "Quag", "Green"}, true);
        expect(brushPieceName(quagLushGreen, {1, 1, 2, 0}) == "Blend-Tri-Quag-T-Green-L-Lush", "Quagmire, GreenWorld and Lush share a three-way piece");
    }
    const int grass = tiles.findPaint("greenworld_base-60");
    expect(grass >= 0 && tiles.paints()[static_cast<std::size_t>(grass)].terrain == "GREENWORLD_BASE-60", "terrain names ignore case");
    expect(tiles.findPaint("GREENWORLD_BASE-61") < 0, "an unknown base is not a paint");
    const std::vector<int> levels = tiles.levelsFor({tiles.findPaint("LAVA_BASE-61")});
    expect(levels.size() == 2 && tiles.paints()[static_cast<std::size_t>(levels[0])].height == 41, "a world brings all its bases, lowest first");
    expect(tiles.liquidOf("Lava") == "Lava" && tiles.liquidOf("GreenWorld") == "Water", "Lava's coasts name the sea Lava");
    expect(tiles.strokes(tiles.paints()[static_cast<std::size_t>(grass)], 32).size() == 1, "a 32 x 32 GreenWorld stroke is found");
    expect(tiles.strokes(tiles.paints()[static_cast<std::size_t>(tiles.findPaint("MARS_BASE-60"))], 16).empty(),
        "Mars has no strokes, so its base section fills a cell");

    // A whole map from the real tileset, when the build folder has it.
    const std::filesystem::path path = std::filesystem::path(GALAXY_SOURCE_DIR) / "build" / "GE-Favorites-RandomMapGeneratorTiles.hpi";
    if (!std::filesystem::exists(path)) {
        std::cout << "skipped random map tileset checks: " << path.string() << " is missing" << std::endl;
        return;
    }
    const TilesetArchive archive = openTilesetArchive(path);
    const RandomMapTiles real(archive.sections);
    expect(real.findPaint("GREENWORLD_BASE-60") >= 0 && real.findPaint("LAVA_BASE-61") >= 0, "the random map tileset has GreenWorld and Lava");
    const char* scripts[] = {
        "<LAND_GENERATION>\nbase_terrain GREENWORLD_BASE-0\n"
        "create_player_lands { terrain_type GREENWORLD_BASE-60 land_percent 50 base_size 2 }\n"
        "<TERRAIN_GENERATION>\ncreate_terrain GREENWORLD_BASE-194 { base_terrain GREENWORLD_BASE-60 land_percent 8 number_of_clumps 3 }\n"
        "create_terrain GREENWORLD_BASE-43 { base_terrain GREENWORLD_BASE-0 land_percent 6 number_of_clumps 4 }\n",
        "<LAND_GENERATION>\nbase_terrain GREENWORLD_BASE-0\n"
        "create_land { terrain_type DESERT_BASE-55 land_position 50 50 base_size 2 number_of_tiles 4 }\n"
        "create_land { terrain_type ICE_BASE-60 land_position 20 20 base_size 1 number_of_tiles 2 }\n",
        "<LAND_GENERATION>\nbase_terrain LAVA_BASE-61\n"
        "create_player_lands { terrain_type GREENWORLD_BASE-60 land_percent 40 base_size 2 }\n"
        "create_land { terrain_type DESERT_BASE-55 land_percent 15 land_position 50 50 base_size 1 }\n"
        "<TERRAIN_GENERATION>\ncreate_terrain MARS_BASE-60 { base_terrain LAVA_BASE-61 land_percent 10 number_of_clumps 3 }\n",
        // Pairs filed in folders of their own: Evergreen2's grass on Evergreen's water, Metal's land on Metal2's dark
        // water, SnowyEvergreen's shallows in its water, and Metal's Base-219 rising out of its water.
        "<LAND_GENERATION>\nbase_terrain EVERGREEN_BASE-0\n"
        "create_player_lands { terrain_type EVERGREEN2_BASE-60 land_percent 40 base_size 2 }\n",
        "<LAND_GENERATION>\nbase_terrain METAL2_BASE-0\n"
        "create_player_lands { terrain_type METAL_BASE-60 land_percent 40 base_size 2 }\n",
        "<LAND_GENERATION>\nbase_terrain SNOWYEVERGREEN_BASE-0\n"
        "create_player_lands { terrain_type SNOWYEVERGREEN_BASE-60 land_percent 30 base_size 1 }\n"
        "<TERRAIN_GENERATION>\ncreate_terrain SNOWYEVERGREEN_BASE-40 { base_terrain SNOWYEVERGREEN_BASE-0 land_percent 10 number_of_clumps 3 }\n",
        "<LAND_GENERATION>\nbase_terrain METAL_BASE-0\n"
        "create_player_lands { terrain_type METAL_BASE-194 land_percent 30 base_size 1 }\n",
        // Quagmire beside Lush, with a third land near both.
        "<LAND_GENERATION>\nbase_terrain LUSH_BASE-52\n"
        "create_player_lands { terrain_type QUAGMIRE_BASE-60 land_percent 30 base_size 2 }\n"
        "<TERRAIN_GENERATION>\ncreate_terrain GREENWORLD_BASE-60 { base_terrain LUSH_BASE-52 land_percent 15 number_of_clumps 5 }\n",
    };
    for (const char* text : scripts) {
        std::mt19937 rng(21);
        const RmsScript script = readScript(text, 21);
        std::vector<int> used;
        for (const std::string& name : rmsTerrainNames(script, "GREENWORLD_BASE-60")) {
            used.push_back(real.findPaint(name));
        }
        const std::vector<int> levels = real.levelsFor(used);
        BrushCanvas canvas(17, 17, real.graphFor(levels));
        RmsTerrainNames names;
        names.find = [&](std::string_view name) {
            const int paint = real.findPaint(name);
            const auto found = std::find(levels.begin(), levels.end(), paint);
            return found == levels.end() ? -1 : static_cast<int>(found - levels.begin());
        };
        names.fallback = names.find("GREENWORLD_BASE-60");
        RandomMapOptions options;
        options.players = 2;
        const RandomMapOutcome outcome = runRandomMapScript(script, canvas, names, options, rng);
        expect(outcome.messages.empty(), "the tileset script runs without notes");
        const int left = canvas.repair([&](const std::array<int, 4>& corners) { return !real.pieces(canvas.graph(), levels, corners).empty(); });
        const RandomMapStampPlan plan = planRandomMapStamps(real, levels, canvas, rng);
        std::string missing;
        for (const std::string& name : plan.missing) {
            missing += " " + name;
        }
        expect(left == 0 && plan.missingCells == 0, "every cell of a generated map has a piece:" + missing);
        // Each land the script paints is still on the map after the brush joins it to the sea.
        for (const RmsCommand& command : script.commands) {
            const RmsAttribute* type = command.find("terrain_type");
            if (type == nullptr) {
                continue;
            }
            const int level = names.find(type->args[0].text);
            expect(std::count(canvas.nodes().begin(), canvas.nodes().end(), level) > 0, type->args[0].text + " survives on the map");
        }
        expect(!plan.stamps.empty(), "the plan stamps the map");
    }

    // Lava's Base-41 pours straight into Metal's Base-85 through the Lava-Metal coasts, with no Lava Base-86 between.
    {
        const std::vector<int> levels = real.levelsFor({real.findPaint("METAL_BASE-60"), real.findPaint("LAVA_BASE-16")});
        const BrushGraph graph = real.graphFor(levels);
        int lava = -1;
        int metal = -1;
        for (std::size_t i = 0; i < levels.size(); ++i) {
            const std::string& terrain = real.paints()[static_cast<std::size_t>(levels[i])].terrain;
            lava = terrain == "LAVA_BASE-16" ? static_cast<int>(i) : lava;
            metal = terrain == "METAL_BASE-60" ? static_cast<int>(i) : metal;
        }
        expect(lava >= 0 && metal >= 0 && graph.style(lava, metal) == TransitionStyle::Coast,
            "the random map graph joins Lava Base-41 to Metal Base-85 by a coast");
        bool allFromLavaMetal = true;
        int cells = 0;
        for (const std::array<int, 4>& corners : {std::array<int, 4>{lava, metal, metal, metal}, std::array<int, 4>{lava, lava, metal, metal},
                                                  std::array<int, 4>{lava, lava, lava, metal}, std::array<int, 4>{metal, lava, metal, lava}}) {
            const std::vector<const RandomMapSection*> found = real.pieces(graph, levels, corners);
            cells += !found.empty();
            for (const RandomMapSection* section : found) {
                allFromLavaMetal = allFromLavaMetal && section->category == "Lava-Metal";
            }
        }
        expect(cells == 4 && allFromLavaMetal, "Lava-Metal coast cells take their pieces from the Lava-Metal folder: "
            + std::to_string(cells) + " of 4 found");
        // And a whole map of lava pools in Metal plating draws with no missing pieces.
        std::mt19937 rng(5);
        const RmsScript script = readScript(
            "<LAND_GENERATION>\nbase_terrain METAL_BASE-60\n"
            "<TERRAIN_GENERATION>\ncreate_terrain LAVA_BASE-16 { base_terrain METAL_BASE-60 land_percent 12 number_of_clumps 4 }\n", 5);
        BrushCanvas canvas(17, 17, graph);
        RmsTerrainNames names;
        names.find = [&](std::string_view name) {
            const int paint = real.findPaint(name);
            const auto found = std::find(levels.begin(), levels.end(), paint);
            return found == levels.end() ? -1 : static_cast<int>(found - levels.begin());
        };
        names.fallback = metal;
        RandomMapOptions options;
        options.players = 2;
        runRandomMapScript(script, canvas, names, options, rng);
        const int left = canvas.repair([&](const std::array<int, 4>& corners) { return !real.pieces(canvas.graph(), levels, corners).empty(); });
        const RandomMapStampPlan plan = planRandomMapStamps(real, levels, canvas, rng);
        const int slag = names.find("LAVA_BASE-61");
        expect(left == 0 && plan.missingCells == 0, "lava pools in Metal plating have every piece");
        expect(std::count(canvas.nodes().begin(), canvas.nodes().end(), slag) == 0, "lava pools in Metal plating need no Lava Base-86 rim");
    }
}

void testVanillaLimits() {
    using galaxy::supportsVanillaTa;
    expect(supportsVanillaTa(64, 64, 100), "a small map plays in TA 3.1");
    expect(supportsVanillaTa(1008, 1008, 65536), "game size 63 with a full tile pool still plays in TA 3.1");
    expect(!supportsVanillaTa(1008, 1008, 65537), "one tile image past 65536 is too many for TA 3.1");
    expect(!supportsVanillaTa(1009, 64, 100), "wider than game size 63 is too large for TA 3.1");
    expect(!supportsVanillaTa(64, 1024, 100), "taller than game size 63 is too large for TA 3.1");
}

void testDocumentNames() {
    using galaxy::lowestUnusedUntitledNumber;
    expect(lowestUnusedUntitledNumber({}) == 1, "the first untitled map is Untitled Map 1");
    expect(lowestUnusedUntitledNumber({1}) == 2, "the second untitled map is Untitled Map 2");
    expect(lowestUnusedUntitledNumber({1, 2, 3}) == 4, "untitled numbers count up");
    expect(lowestUnusedUntitledNumber({2, 3}) == 1, "a closed Untitled Map 1 frees its number");
    expect(lowestUnusedUntitledNumber({3, 1}) == 2, "the lowest gap is used, in any order");
    expect(lowestUnusedUntitledNumber({0, 0, 1}) == 2, "maps with files do not take a number");
    expect(lowestUnusedUntitledNumber({1, 1, 2}) == 3, "repeated numbers are counted once");

    using galaxy::documentTabTitle;
    expect(documentTabTitle(std::filesystem::path("maps") / "Coast To Coast.ufo", "Coast To Coast Map") == "Coast To Coast",
        "a tab shows the file name without its extension");
    expect(documentTabTitle(std::filesystem::path("Lava.Lake.tnt"), "x") == "Lava.Lake", "only the last extension is dropped");
    expect(documentTabTitle({}, "Untitled Map 2") == "Untitled Map 2", "a map with no file shows its own name");

    using galaxy::activeIndexAfterClose;
    expect(activeIndexAfterClose(1, 0, 0) == -1, "closing the only map leaves none");
    expect(activeIndexAfterClose(3, 1, 1) == 1, "closing the current tab moves to the one on its right");
    expect(activeIndexAfterClose(3, 2, 2) == 1, "closing the last tab moves to the one on its left");
    expect(activeIndexAfterClose(3, 2, 0) == 1, "closing a tab to the left keeps the same map current");
    expect(activeIndexAfterClose(3, 0, 2) == 0, "closing a tab to the right keeps the same map current");
}

std::uint32_t le32(const std::vector<std::uint8_t>& b, std::size_t at) {
    return static_cast<std::uint32_t>(b[at]) | (static_cast<std::uint32_t>(b[at + 1]) << 8)
        | (static_cast<std::uint32_t>(b[at + 2]) << 16) | (static_cast<std::uint32_t>(b[at + 3]) << 24);
}

void testBmp24Writer() {
    // 3 x 2 pixels: each row is 9 bytes, padded to 12.
    const std::uint8_t palette[4][3] = {{0, 0, 0}, {10, 20, 30}, {40, 50, 60}, {70, 80, 90}};
    const std::uint8_t indices[6] = {1, 2, 3, 3, 2, 1};
    const std::vector<std::uint8_t> bmp = galaxy::encodeBmp24(3, 2, indices, palette);
    expect(bmp.size() == 54 + 24, "BMP size is headers plus two padded rows");
    expect(bmp[0] == 'B' && bmp[1] == 'M', "BMP signature");
    expect(le32(bmp, 2) == bmp.size(), "BMP file size field");
    expect(le32(bmp, 10) == 54, "BMP pixel data offset");
    expect(le32(bmp, 14) == 40, "BMP info header size");
    expect(le32(bmp, 18) == 3 && le32(bmp, 22) == 2, "BMP width and positive (bottom-up) height");
    expect(bmp[26] == 1 && bmp[27] == 0 && bmp[28] == 24 && bmp[29] == 0, "BMP planes and 24 bits per pixel");
    expect(le32(bmp, 30) == 0, "BMP is uncompressed");
    expect(le32(bmp, 34) == 24, "BMP image size field");
    // The first stored row is the bottom row of the picture: indices 3, 2, 1, as BGR.
    const std::uint8_t bottom[12] = {90, 80, 70, 60, 50, 40, 30, 20, 10, 0, 0, 0};
    const std::uint8_t top[12] = {30, 20, 10, 60, 50, 40, 90, 80, 70, 0, 0, 0};
    expect(std::equal(bottom, bottom + 12, bmp.begin() + 54), "BMP stores the bottom row first, BGR, zero padded");
    expect(std::equal(top, top + 12, bmp.begin() + 66), "BMP stores the top row last, BGR, zero padded");

    // A row of 4 pixels is 12 bytes and needs no padding.
    const std::uint8_t wide[4] = {0, 1, 2, 3};
    expect(galaxy::encodeBmp24(4, 1, wide, palette).size() == 54 + 12, "BMP row of 4 pixels has no padding");
    // A 1 x 1 tile section picture through the TA palette.
    std::vector<std::uint8_t> tile(32 * 32, 9);
    const std::vector<std::uint8_t> tileBmp = galaxy::encodeBmp24(32, 32, tile.data(), galaxy::kTaPalette);
    expect(tileBmp.size() == 54 + 32 * 96, "32 x 32 tile BMP size");
    expect(tileBmp[54] == galaxy::kTaPalette[9][2] && tileBmp[56] == galaxy::kTaPalette[9][0], "tile BMP uses the TA palette");
}

void testTouchpadPan() {
    using galaxy::ScrollPlatform;
    using galaxy::scrollPixelsPerUnit;
    using galaxy::touchpadPanDelta;
    const galaxy::PanDelta mac = touchpadPanDelta(0.3f, -1.2f, scrollPixelsPerUnit(ScrollPlatform::MacOS));
    expect(std::fabs(mac.x - 3.0f) < 1e-4f && std::fabs(mac.y + 12.0f) < 1e-4f,
        "macOS touchpad offsets (scaled by 0.1 in GLFW) pan by the fingers' points");
    const galaxy::PanDelta right = touchpadPanDelta(1.0f, 0.0f, 10.0f);
    expect(right.x > 0.0f && right.y == 0.0f, "a positive horizontal offset moves the map right only");
    const galaxy::PanDelta down = touchpadPanDelta(0.0f, 1.0f, 10.0f);
    expect(down.x == 0.0f && down.y > 0.0f, "a positive vertical offset moves the map down only");
    const galaxy::PanDelta none = touchpadPanDelta(0.0f, 0.0f, 50.0f);
    expect(none.x == 0.0f && none.y == 0.0f, "no scroll does not pan");
    expect(scrollPixelsPerUnit(ScrollPlatform::Wayland) == scrollPixelsPerUnit(ScrollPlatform::MacOS),
        "Wayland and macOS offsets are both a tenth of a point");
    expect(scrollPixelsPerUnit(ScrollPlatform::Windows) > scrollPixelsPerUnit(ScrollPlatform::X11),
        "a whole Windows wheel notch moves further than one X11 click");
}

int main() {
    testTouchpadPan();
    testBmp24Writer();
    testDocumentNames();
    testRmsReader();
    testRandomMapGenerator();
    testBrushCanvas();
    testDoodads();
    testBlendDoodads();
    testCliffs();
    testDesertTrees();
    testRandomMapProgress();
    testFineBrush();
    testStartsAndResources();
    testStampBrushes();
    testAutoMetal();
    testStreamPieces();
    testRandomMapTiles();
    testVanillaLimits();
    testBrushStrokeNames();
    testBrushCells();
    testBlendColours();
    testRivers();
    testRidges();
    testHeightShift();
    testSlopes();
    testFavorites();
    testArchiveDocument();
    testPcxImages();
    testTextPreview();
    testBlankMap();
    testMapPng();
    testArchiveFooterAndStarts();
    testTileOpacity();
    testWideTilePool();
    testBackupNames();
    testPlacementHistory();
    testStampAboveMap();
    testTerrainClipboard();
    testHeightClipboard();
    testSelectionMask();
    testAdjustSelectionHeight();
    testBlendSelectionTextures();
    testFeaturePlacement();
    testFeatureUndo();
    testFeatureBatchPaste();
    testGafImages();
    testMapSettings();
    testEditorSettings();
    testLanguage();
    testGameFolder();
    testVersion();
    testAppearanceSettings();
    testSeaSettings();
    testOrbitCamera();
    testResizeMap();
    testSyntheticSections();
    testHeightGrid();

    const std::filesystem::path maps = GALAXY_EXAMPLE_MAPS;
    // GreenWorld.hpi is the game's own archive, not part of the repository. The checks that read it
    // look next to the sources and in the build folder, and are skipped when neither has it.
    std::filesystem::path tileset = std::filesystem::path(GALAXY_SOURCE_DIR) / "GreenWorld.hpi";
    if (!std::filesystem::exists(tileset)) {
        tileset = std::filesystem::path(GALAXY_SOURCE_DIR) / "build" / "GreenWorld.hpi";
    }
    const bool haveGreenWorld = std::filesystem::exists(tileset);
    galaxy::TilesetLibrary library;
    if (haveGreenWorld) {
        library.addArchive(tileset);
        expect(library.archives().size() == 1, "one tileset archive");
        expect(library.sectionCount() == 453, "GreenWorld section count");
        const auto counts = library.archives().front().categoryCounts();
        expect(counts.count("GreenWorld") == 1, "world name GreenWorld");
        expect(counts.count("GreenWorld") == 1 && counts.at("GreenWorld").count("Flat") == 1 && counts.at("GreenWorld").at("Flat") == 5, "Flat category");
        expect(counts.count("GreenWorld") == 1 && counts.at("GreenWorld").count("Hills") == 1 && counts.at("GreenWorld").at("Hills") == 72, "Hills category");
    } else {
        std::cout << "skipped GreenWorld.hpi checks: it is not in " << GALAXY_SOURCE_DIR << " or its build folder" << std::endl;
    }

    const auto grass = galaxy::loadMapFile(maps / "64x64_SimpleFlatMapWithGrass.ufo");
    expect(grass.tileWidth == 64 && grass.tileHeight == 64, "grass size");
    expect(grass.tileCount == 17, "grass tile pool");
    expect(grass.seaLevel == 75, "grass sea level");
    expect(grass.features.empty(), "grass has no features");
    expect(!grass.heights.empty() && grass.heights.front() == 85, "grass height");
    expect(grass.missionName == "Untitled Map", "grass mission name");
    expectMatchesBmp(grass, maps / "64x64_SimpleFlatMapWithGrass.bmp");
    if (haveGreenWorld) {
        testGreenFlat(library, grass, maps);
    }

    const auto rendered = galaxy::renderMapRgba(grass);
    expect(rendered.size() == static_cast<std::size_t>(grass.pixelWidth() * grass.pixelHeight() * 4), "rgba size");
    expect(rendered[0] == galaxy::kTaPalette[grass.tileImages[grass.indices[0] * 1024]][0], "rendered red channel");
    expect(galaxy::kTaPalette[167][0] == 47 && galaxy::kTaPalette[167][1] == 119 && galaxy::kTaPalette[167][2] == 27, "grass palette color");

    const auto water = galaxy::loadMapFile(maps / "64x64_MapWithGrassAndWater.ufo");
    expect(water.tileCount == 499, "water tile pool");
    expectMatchesBmp(water, maps / "64x64_MapWithGrassAndWater.bmp");

    const auto rocks = galaxy::loadMapFile(maps / "64x64_SimpleFlatMapWithGrass_3Rocks_5Trees.ufo");
    expect(rocks.features.size() == 8, "eight features");
    expect(rocks.features[0].name == "Rock", "first feature is Rock");

    const auto starts = galaxy::loadMapFile(maps / "64x64_SimpleFlatMapWithGrass_With_Player1AndPlayer2StartPositions.ufo");
    expect(starts.starts.size() == 2, "two start positions");
    expect(starts.starts[0].player == 1 && starts.starts[0].x == 448 && starts.starts[0].y == 555, "player 1");
    expect(starts.starts[1].player == 2 && starts.starts[1].x == 455 && starts.starts[1].y == 1326, "player 2");

    const auto savedir = std::filesystem::temp_directory_path();
    auto edited = grass;
    edited.heights[0] = 90;
    const std::size_t editedPixel = static_cast<std::size_t>(edited.indices[0]) * 1024;
    edited.tileImages[editedPixel] = static_cast<std::uint8_t>(edited.tileImages[editedPixel] ^ 0x5A);
    testSaveRoundTrip(edited, savedir / "galaxy-grass-edit.ufo", "edited grass");
    testSaveRoundTrip(rocks, savedir / "galaxy-rocks.ufo", "rocks");
    testSaveRoundTrip(starts, savedir / "galaxy-starts.tnt", "starts tnt");

    const auto big = galaxy::loadMapFile(maps / "96x96_MapWithGrassAndWater.ufo");
    expect(big.tileWidth == 96 && big.tileHeight == 96, "96 map size");
    expectMatchesBmp(big, maps / "96x96_MapWithGrassAndWater.bmp");

    std::vector<std::uint8_t> view(64 * 64 * 4);
    galaxy::renderMapView(grass, view.data(), 64, 64, 64.0f, 64.0f, -320.0f, -128.0f, 1.0f);
    const IndexedBmp grassBmp = readBmp8(maps / "64x64_SimpleFlatMapWithGrass.bmp");
    int viewMismatches = 0;
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            const std::uint8_t index = grassBmp.pixels[static_cast<std::size_t>(y + 128) * grassBmp.width + static_cast<std::size_t>(x + 320)];
            const std::uint8_t* rgb = galaxy::kTaPalette[index];
            const std::uint8_t* got = view.data() + (static_cast<std::size_t>(y * 64 + x) * 4);
            if (got[0] != rgb[0] || got[1] != rgb[1] || got[2] != rgb[2]) {
                ++viewMismatches;
            }
        }
    }
    expect(viewMismatches == 0, "viewport sample differs in " + std::to_string(viewMismatches) + " pixels");

    const auto huge = galaxy::loadMapFile(maps / "ASSHOLE.ufo");
    expect(huge.tileWidth == 620 && huge.tileHeight == 256, "ASSHOLE size");
    expect(huge.pixelWidth() == 19840, "ASSHOLE is wider than a single texture");
    expect(!huge.features.empty(), "ASSHOLE features");
    expect(!huge.starts.empty(), "ASSHOLE starts");
    const float fit = std::min(320.0f / huge.pixelWidth(), 128.0f / huge.pixelHeight());
    std::vector<std::uint8_t> overview(320 * 128 * 4);
    galaxy::renderMapView(huge, overview.data(), 320, 128, 320.0f, 128.0f, 0.0f, 0.0f, fit);
    int unique = 0;
    std::uint8_t seen[256] = {};
    for (std::size_t i = 0; i < overview.size(); i += 4) {
        const std::uint8_t key = overview[i] ^ overview[i + 1] ^ overview[i + 2];
        if (seen[key] == 0) {
            seen[key] = 1;
            ++unique;
        }
    }
    expect(unique > 8, "ASSHOLE overview has terrain color");

    if (failures == 0) {
        std::cout << "All map format checks passed\n";
        return 0;
    }
    std::cerr << failures << " checks failed\n";
    return 1;
}
