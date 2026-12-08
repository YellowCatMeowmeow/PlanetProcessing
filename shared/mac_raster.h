#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace pp {

struct RasterGeometry {
    int width;
    int height;
    int channels;
};

class RasterReader {
public:
    explicit RasterReader(const std::filesystem::path& path);
    ~RasterReader();
    RasterGeometry geometry() const;
    std::vector<float> read(int width, int height, bool rejectNonfinite = true);

private:
    struct Impl;
    std::unique_ptr<Impl> data;
};

enum class RasterEncoding { Tiff16, Png16, Png8 };
enum class RasterCompression { None, Lzw, Zip };
using RasterRow = std::function<void(int, std::span<uint16_t>)>;

void writeRaster(const std::filesystem::path& path, RasterGeometry geometry, RasterEncoding encoding,
                 RasterCompression compression, bool exclusive, const RasterRow& readRow);

} // namespace pp
