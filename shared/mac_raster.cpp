#include "mac_raster.h"
#include "native_paths.h"
#include <QImageReader>
#include <QImageWriter>
#include <QTemporaryFile>
#include <tiffio.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <system_error>

namespace pp {
namespace {

void checkGeometry(uint32_t width, uint32_t height, int channels) {
    if (!width || !height || width > INT_MAX || height > INT_MAX ||
        uint64_t(width) * height * channels > 2000000000ULL)
        throw std::runtime_error("Invalid or excessively large image");
}

bool isOneBitIndexed(QImage::Format format) {
    return format == QImage::Format_Mono || format == QImage::Format_MonoLSB;
}

bool isTiff(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("Cannot open image: " + path.toStdString());
    const auto signature = file.read(4);
    return signature == QByteArray("II*\0", 4) || signature == QByteArray("MM\0*", 4) ||
           signature == QByteArray("II+\0", 4) || signature == QByteArray("MM\0+", 4);
}

// First output coordinate whose nearest source sample lies on or after input.
int boundary(int input, int sourceSize, int outputSize) {
    return int((int64_t(input) * outputSize + sourceSize - 1) / sourceSize);
}

using TiffHandle = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

struct TiffReader {
    TiffHandle file;
    RasterGeometry geometry{};
    uint16_t bits = 0;
    uint16_t samples = 0;
    uint16_t photometric = 0;
    uint16_t planar = 0;
    bool floating = false;
    bool palette = false;
    bool fallback = false;
    uint16_t* colorMap[3]{};

    explicit TiffReader(const std::filesystem::path& path) : file(TIFFOpen(path.c_str(), "r"), &TIFFClose) {
        if (!file)
            throw std::runtime_error("Cannot open TIFF");
        uint32_t width = 0, height = 0;
        uint16_t format = 0;
        TIFFGetField(file.get(), TIFFTAG_IMAGEWIDTH, &width);
        TIFFGetField(file.get(), TIFFTAG_IMAGELENGTH, &height);
        TIFFGetFieldDefaulted(file.get(), TIFFTAG_BITSPERSAMPLE, &bits);
        TIFFGetFieldDefaulted(file.get(), TIFFTAG_SAMPLESPERPIXEL, &samples);
        TIFFGetFieldDefaulted(file.get(), TIFFTAG_PLANARCONFIG, &planar);
        TIFFGetFieldDefaulted(file.get(), TIFFTAG_SAMPLEFORMAT, &format);
        if (!TIFFGetField(file.get(), TIFFTAG_PHOTOMETRIC, &photometric))
            throw std::runtime_error("TIFF has no photometric interpretation");
        const bool gray = photometric == PHOTOMETRIC_MINISBLACK || photometric == PHOTOMETRIC_MINISWHITE;
        const bool rgb = photometric == PHOTOMETRIC_RGB;
        palette = photometric == PHOTOMETRIC_PALETTE;
        floating = format == SAMPLEFORMAT_IEEEFP && bits == 32;
        const int channels = gray ? 1 : 3;
        checkGeometry(width, height, channels);
        geometry = {int(width), int(height), channels};

        const bool normalized = (format == SAMPLEFORMAT_UINT || format == SAMPLEFORMAT_VOID) &&
            (bits == 8 || bits == 16 || ((gray || palette) && (bits == 1 || bits == 2 || bits == 4)));
        const bool raw = (gray || rgb) && (normalized || floating) && samples >= channels;
        if (palette && normalized && samples == 1) {
            if (!TIFFGetField(file.get(), TIFFTAG_COLORMAP, &colorMap[0], &colorMap[1], &colorMap[2]))
                throw std::runtime_error("TIFF is missing its color map");
        } else if (!raw) {
            if (bits > 8)
                throw std::runtime_error("Unsupported high-bit-depth TIFF pixel format");
            fallback = true;
        }
    }

    uint16_t integerSample(const uint8_t* row, size_t index) const {
        if (bits == 16) {
            uint16_t value;
            std::memcpy(&value, row + 2 * index, sizeof(value));
            return value;
        }
        if (bits == 8)
            return row[index];
        const size_t offset = index * bits;
        return uint16_t((row[offset / 8] >> (8 - bits - offset % 8)) & ((1u << bits) - 1));
    }

    float sample(const uint8_t* row, size_t index, int channel, bool rejectNonfinite) const {
        float value;
        if (floating) {
            std::memcpy(&value, row + sizeof(float) * index, sizeof(value));
            if (!std::isfinite(value)) {
                if (rejectNonfinite)
                    throw std::runtime_error("Nonfinite image pixels are unsupported");
                return 0;
            }
        } else {
            const auto integer = integerSample(row, index);
            if (palette)
                return colorMap[channel][integer] / 65535.f;
            value = float(integer) / float((1u << bits) - 1);
        }
        return photometric == PHOTOMETRIC_MINISWHITE ? 1 - value : value;
    }

    std::vector<float> read(int width, int height, bool rejectNonfinite) {
        const auto [w, h, channels] = geometry;
        std::vector<float> pixels(size_t(width) * height * channels);
        if (fallback) {
            std::vector<uint32_t> rgba(size_t(w) * h);
            if (!TIFFReadRGBAImageOriented(file.get(), w, h, rgba.data(), ORIENTATION_TOPLEFT, 1))
                throw std::runtime_error("Cannot read TIFF pixels");
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const auto color = rgba[size_t(int64_t(y) * h / height) * w + int64_t(x) * w / width];
                    auto* output = pixels.data() + (size_t(y) * width + x) * channels;
                    output[0] = TIFFGetR(color) / 255.f;
                    if (channels == 3) {
                        output[1] = TIFFGetG(color) / 255.f;
                        output[2] = TIFFGetB(color) / 255.f;
                    }
                }
            }
            return pixels;
        }

        const bool separate = planar == PLANARCONFIG_SEPARATE && samples > 1;
        const int stride = separate ? 1 : samples;
        auto minimumRowBytes = [stride, this](uint32_t pixelsPerRow) {
            return (uint64_t(pixelsPerRow) * stride * bits + 7) / 8;
        };
        const bool validateUnseen = floating && rejectNonfinite && (width != w || height != h);
        auto copyBlock = [&](const uint8_t* buffer, size_t rowBytes, int left, int top,
                             int blockWidth, int blockHeight, int plane) {
            const int firstChannel = separate ? plane : 0;
            const int lastChannel = separate ? plane + 1 : channels;
            if (validateUnseen) {
                for (int row = 0; row < blockHeight; ++row)
                    for (int col = 0; col < blockWidth; ++col)
                        for (int c = firstChannel; c < lastChannel; ++c)
                            sample(buffer + size_t(row) * rowBytes, size_t(col) * stride + (separate ? 0 : c), c, true);
            }
            const int xBegin = boundary(left, w, width);
            const int xEnd = boundary(left + blockWidth, w, width);
            const int yEnd = boundary(top + blockHeight, h, height);
            for (int y = boundary(top, h, height); y < yEnd; ++y) {
                const auto* row = buffer + size_t(int64_t(y) * h / height - top) * rowBytes;
                for (int x = xBegin; x < xEnd; ++x) {
                    const size_t index = size_t(int64_t(x) * w / width - left) * stride;
                    auto* output = pixels.data() + (size_t(y) * width + x) * channels;
                    for (int c = firstChannel; c < lastChannel; ++c)
                        output[c] = sample(row, index + (separate || palette ? 0 : c), c, rejectNonfinite);
                }
            }
        };
        const int planes = separate ? channels : 1;
        if (TIFFIsTiled(file.get())) {
            uint32_t tileWidth = 0, tileHeight = 0;
            TIFFGetField(file.get(), TIFFTAG_TILEWIDTH, &tileWidth);
            TIFFGetField(file.get(), TIFFTAG_TILELENGTH, &tileHeight);
            const auto rowBytes = TIFFTileRowSize64(file.get());
            const auto tileBytes = TIFFTileSize64(file.get());
            if (!tileWidth || !tileHeight || tileWidth > INT_MAX || tileHeight > INT_MAX ||
                rowBytes < minimumRowBytes(tileWidth) || tileBytes / rowBytes < tileHeight ||
                tileBytes > uint64_t(std::numeric_limits<tmsize_t>::max()))
                throw std::runtime_error("Invalid TIFF tile geometry");
            std::vector<uint8_t> buffer(static_cast<size_t>(tileBytes));
            for (int plane = 0; plane < planes; ++plane) {
                for (int64_t y = 0; y < h; y += tileHeight) {
                    for (int64_t x = 0; x < w; x += tileWidth) {
                        const int cols = int(std::min<int64_t>(w - x, tileWidth));
                        const int rows = int(std::min<int64_t>(h - y, tileHeight));
                        const auto decoded = TIFFReadTile(file.get(), buffer.data(), uint32_t(x), uint32_t(y), 0, plane);
                        if (decoded < 0 || uint64_t(decoded) < tileBytes)
                            throw std::runtime_error("Cannot read TIFF tile");
                        copyBlock(buffer.data(), rowBytes, int(x), int(y), cols, rows, plane);
                    }
                }
            }
        } else {
            const auto rowBytes = TIFFScanlineSize64(file.get());
            if (rowBytes < minimumRowBytes(uint32_t(w)) || rowBytes > SIZE_MAX)
                throw std::runtime_error("Invalid TIFF scanline size");
            std::vector<uint8_t> row(static_cast<size_t>(rowBytes));
            for (int plane = 0; plane < planes; ++plane) {
                for (int y = 0; y < h; ++y) {
                    if (TIFFReadScanline(file.get(), row.data(), y, plane) != 1)
                        throw std::runtime_error("Cannot read TIFF scanline");
                    copyBlock(row.data(), rowBytes, 0, y, w, 1, plane);
                }
            }
        }
        return pixels;
    }
};

void encodeTiff(QFile& device, RasterGeometry geometry, RasterCompression compression, const RasterRow& readRow) {
    const int fd = dup(device.handle());
    if (fd < 0)
        throw std::runtime_error("Cannot open TIFF stream");
    TiffHandle tiff(TIFFFdOpen(fd, "output.tif", "w"), &TIFFClose);
    if (!tiff) {
        close(fd);
        throw std::runtime_error("Cannot initialize TIFF encoder");
    }
    const auto [w, h, channels] = geometry;
    const int method = compression == RasterCompression::Lzw ? COMPRESSION_LZW :
        compression == RasterCompression::Zip ? COMPRESSION_ADOBE_DEFLATE : COMPRESSION_NONE;
    if (!TIFFSetField(tiff.get(), TIFFTAG_IMAGEWIDTH, uint32_t(w)) ||
        !TIFFSetField(tiff.get(), TIFFTAG_IMAGELENGTH, uint32_t(h)) ||
        !TIFFSetField(tiff.get(), TIFFTAG_SAMPLESPERPIXEL, channels) ||
        !TIFFSetField(tiff.get(), TIFFTAG_BITSPERSAMPLE, 16) ||
        !TIFFSetField(tiff.get(), TIFFTAG_PHOTOMETRIC, channels == 1 ? PHOTOMETRIC_MINISBLACK : PHOTOMETRIC_RGB) ||
        !TIFFSetField(tiff.get(), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
        !TIFFSetField(tiff.get(), TIFFTAG_COMPRESSION, method) ||
        !TIFFSetField(tiff.get(), TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(tiff.get(), 0)))
        throw std::runtime_error("Cannot configure TIFF output");
    std::vector<uint16_t> row(size_t(w) * channels);
    for (int y = 0; y < h; ++y) {
        readRow(y, row);
        if (TIFFWriteScanline(tiff.get(), row.data(), y, 0) < 0)
            throw std::runtime_error("Cannot write TIFF scanline");
    }
    if (!TIFFWriteDirectory(tiff.get()) || !TIFFFlush(tiff.get()))
        throw std::runtime_error("Cannot finish TIFF output");
}

void encodePng(QFile& device, RasterGeometry geometry, bool eightBit, const RasterRow& readRow) {
    const auto [w, h, channels] = geometry;
    const auto format = channels == 1
        ? (eightBit ? QImage::Format_Grayscale8 : QImage::Format_Grayscale16)
        : (eightBit ? QImage::Format_RGB888 : QImage::Format_RGBX64);
    QImage image(w, h, format);
    if (image.isNull())
        throw std::runtime_error("Cannot allocate PNG");
    std::vector<uint16_t> row(size_t(w) * channels);
    for (int y = 0; y < h; ++y) {
        readRow(y, row);
        if (eightBit) {
            auto* output = image.scanLine(y);
            for (size_t i = 0; i < row.size(); ++i)
                output[i] = uint8_t((unsigned(row[i]) + 128) / 257);
        } else if (channels == 1) {
            std::memcpy(image.scanLine(y), row.data(), row.size() * sizeof(uint16_t));
        } else {
            auto* output = reinterpret_cast<QRgba64*>(image.scanLine(y));
            for (int x = 0; x < w; ++x)
                output[x] = QRgba64::fromRgba64(row[3*x], row[3*x + 1], row[3*x + 2], 65535);
        }
    }
    QImageWriter writer(&device, "png");
    if (!writer.write(image))
        throw std::runtime_error("Cannot write PNG: " + writer.errorString().toStdString());
}

} // namespace

struct RasterReader::Impl {
    std::unique_ptr<TiffReader> tiff;
    std::unique_ptr<QImageReader> reader;
    QImage image;
    RasterGeometry geometry{};

    void decode() {
        if (image.isNull() && !reader->read(&image))
            throw std::runtime_error("Cannot decode image: " + reader->errorString().toStdString());
    }
};

RasterReader::RasterReader(const std::filesystem::path& path) : data(std::make_unique<Impl>()) {
    const auto name = fileName(path);
    if (isTiff(name)) {
        data->tiff = std::make_unique<TiffReader>(path);
        data->geometry = data->tiff->geometry;
        return;
    }
    data->reader = std::make_unique<QImageReader>(name);
    auto size = data->reader->size();
    auto format = data->reader->imageFormat();
    // Qt also uses its one-bit formats for indexed images with two arbitrary colors.
    if (!size.isValid() || format == QImage::Format_Invalid || isOneBitIndexed(format)) {
        data->decode();
        size = data->image.size();
        format = data->image.format();
    }
    const bool monochrome = format == QImage::Format_Grayscale8 || format == QImage::Format_Grayscale16 ||
        (isOneBitIndexed(format) && data->image.allGray());
    const int channels = monochrome ? 1 : 3;
    checkGeometry(size.width(), size.height(), channels);
    data->geometry = {size.width(), size.height(), channels};
}

RasterReader::~RasterReader() = default;
RasterGeometry RasterReader::geometry() const { return data->geometry; }

std::vector<float> RasterReader::read(int width, int height, bool rejectNonfinite) {
    const auto [w, h, channels] = data->geometry;
    if (width <= 0 || height <= 0 || width > w || height > h)
        throw std::runtime_error("Invalid raster sampling dimensions");
    if (data->tiff)
        return data->tiff->read(width, height, rejectNonfinite);

    data->decode();
    const auto image = data->image.convertToFormat(channels == 1 ? QImage::Format_Grayscale16 : QImage::Format_RGBA64);
    if (image.isNull())
        throw std::runtime_error("Cannot convert image pixels");
    std::vector<float> pixels(size_t(width) * height * channels);
    for (int y = 0; y < height; ++y) {
        const auto* row = image.constScanLine(int(int64_t(y) * h / height));
        auto* output = pixels.data() + size_t(y) * width * channels;
        for (int x = 0; x < width; ++x) {
            const auto column = int64_t(x) * w / width;
            if (channels == 1) {
                *output++ = reinterpret_cast<const uint16_t*>(row)[column] / 65535.f;
            } else {
                const auto pixel = reinterpret_cast<const QRgba64*>(row)[column];
                *output++ = pixel.red() / 65535.f;
                *output++ = pixel.green() / 65535.f;
                *output++ = pixel.blue() / 65535.f;
            }
        }
    }
    return pixels;
}

void writeRaster(const std::filesystem::path& path, RasterGeometry geometry, RasterEncoding encoding,
                 RasterCompression compression, bool exclusive, const RasterRow& readRow) {
    if (geometry.channels != 1 && geometry.channels != 3)
        throw std::runtime_error("Invalid raster channel count");
    checkGeometry(geometry.width, geometry.height, geometry.channels);
    const auto name = fileName(path);
    if (name.isEmpty())
        throw std::runtime_error("Missing raster output path");
    QTemporaryFile output(QFileInfo(name).dir().filePath(".planetprocessing-raster.XXXXXX"));
    if (!output.open())
        throw std::runtime_error("Cannot create raster output: " + output.errorString().toStdString());
    if (encoding == RasterEncoding::Tiff16)
        encodeTiff(output, geometry, compression, readRow);
    else
        encodePng(output, geometry, encoding == RasterEncoding::Png8, readRow);
    if (!output.flush())
        throw std::runtime_error("Cannot finish raster output");
    output.close();
    const auto staged = QFile::encodeName(output.fileName());
    const auto destination = QFile::encodeName(name);
    if (::renamex_np(staged.constData(), destination.constData(), exclusive ? RENAME_EXCL : 0) != 0)
        throw std::system_error(errno, std::generic_category(), "Cannot commit raster output: " + name.toStdString());
    output.setAutoRemove(false);
}

} // namespace pp
