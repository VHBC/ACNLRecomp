// Copyright 2015-2024 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* y2r:u, image conversion: the 3DS has a chip that turns the camera's pictures (YUV: brightness and two colour
   differences) into RGB for the screen. The game sets up what goes in and what comes out (formats, sizes, the
   matrix, where in its memory), starts a conversion and waits for the "done" event. It uses it for the QR code
   reader's live picture.

   The service is written for the raw command buffer; the conversion itself is the emulator's (core/hw/y2r.cpp),
   ported: the pixels must come out as they did. */

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include "common/assert.h"
#include "common/color.h"
#include "common/common_types.h"
#include "common/logging/log.h"
#include "common/vector_math.h"
#include "core/arm/recomp/os/os.h"

namespace Os {

namespace {

enum class InputFormat : u8 { YUV422_Indiv8 = 0, YUV420_Indiv8 = 1, YUV422_Indiv16 = 2, YUV420_Indiv16 = 3, YUYV422_Interleaved = 4 };
enum class OutputFormat : u8 { RGBA8 = 0, RGB8 = 1, RGB5A1 = 2, RGB565 = 3 };
enum class Rotation : u8 { None = 0, Clockwise_90 = 1, Clockwise_180 = 2, Clockwise_270 = 3 };
enum class BlockAlignment : u8 { Linear = 0, Block8x8 = 1 };
using CoefficientSet = std::array<s16, 8>;

struct ConversionBuffer {
    VAddr address;
    u32 image_size;
    u16 transfer_unit;
    u16 gap;
};

constexpr u32 kOutOfRange = 0xE0E053FD, kInvalidEnumValue = 0xE0E053ED;

constexpr std::array<CoefficientSet, 4> standard_coefficients{{
    {{0x100, 0x166, 0xB6, 0x58, 0x1C5, -0x166F, 0x10EE, -0x1C5B}}, // ITU_Rec601
    {{0x100, 0x193, 0x77, 0x2F, 0x1DB, -0x1933, 0xA7C, -0x1D51}},  // ITU_Rec709
    {{0x12A, 0x198, 0xD0, 0x64, 0x204, -0x1BDE, 0x10F2, -0x229B}}, // ITU_Rec601_Scaling
    {{0x12A, 0x1CA, 0x88, 0x36, 0x21C, -0x1F04, 0x99C, -0x2421}},  // ITU_Rec709_Scaling
}};

struct ConversionConfiguration {
    InputFormat input_format;
    OutputFormat output_format;
    Rotation rotation;
    BlockAlignment block_alignment;
    u16 input_line_width;
    u16 input_lines;
    CoefficientSet coefficients;
    u8 padding;
    u16 alpha;
    ConversionBuffer src_Y, src_U, src_V, src_YUYV;
    ConversionBuffer dst;

    u32 SetInputLineWidth(u32 width) {
        const u16 w = static_cast<u16>(width);
        if (w == 0 || w > 1024 || w % 8 != 0) {
            return kOutOfRange;
        }
        input_line_width = w;
        return 0;
    }
    u32 SetInputLines(u32 lines) {
        const u16 l = static_cast<u16>(lines);
        if (l == 0 || l > 1024) {
            return kOutOfRange;
        }
        if (l != 1024) {
            input_lines = l;
        }
        return 0;
    }
    u32 SetStandardCoefficient(u32 index) {
        if (static_cast<u8>(index) >= standard_coefficients.size()) {
            return kInvalidEnumValue;
        }
        coefficients = standard_coefficients[static_cast<u8>(index)];
        return 0;
    }
};

// ---- the conversion (ported) ----
static const std::size_t MAX_TILES = 1024 / 8;
static const std::size_t TILE_SIZE = 8 * 8;
using ImageTile = std::array<u32, TILE_SIZE>;

/// Converts a image strip from the source YUV format into individual 8x8 RGB32 tiles.
template <InputFormat input_format>
static void ConvertYUVToRGB(const u8* input_Y, const u8* input_U, const u8* input_V,
                            ImageTile output[], unsigned int width, unsigned int height,
                            const CoefficientSet& coefficients) {

    for (unsigned int y = 0; y < height; ++y) {
        for (unsigned int x = 0; x < width; ++x) {
            s32 Y;
            s32 U;
            s32 V;
            if constexpr (input_format == InputFormat::YUV422_Indiv8 ||
                          input_format == InputFormat::YUV422_Indiv16) {
                Y = input_Y[y * width + x];
                U = input_U[(y * width + x) / 2];
                V = input_V[(y * width + x) / 2];
            } else if constexpr (input_format == InputFormat::YUV420_Indiv8 ||
                                 input_format == InputFormat::YUV420_Indiv16) {
                Y = input_Y[y * width + x];
                U = input_U[((y / 2) * width + x) / 2];
                V = input_V[((y / 2) * width + x) / 2];
            } else if constexpr (input_format == InputFormat::YUYV422_Interleaved) {
                Y = input_Y[(y * width + x) * 2];
                U = input_Y[(y * width + (x / 2) * 2) * 2 + 1];
                V = input_Y[(y * width + (x / 2) * 2) * 2 + 3];
            } else {
                UNREACHABLE_MSG("Unknown Y2R input format {}", input_format);
                return;
            }

            // This conversion process is bit-exact with hardware, as far as could be tested.
            auto& c = coefficients;
            s32 cY = c[0] * Y;

            s32 r = cY + c[1] * V;
            s32 g = cY - c[2] * V - c[3] * U;
            s32 b = cY + c[4] * U;

            const s32 rounding_offset = 0x18;
            r = (r >> 3) + c[5] + rounding_offset;
            g = (g >> 3) + c[6] + rounding_offset;
            b = (b >> 3) + c[7] + rounding_offset;

            unsigned int tile = x / 8;
            unsigned int tile_x = x % 8;
            u32* out = &output[tile][y * 8 + tile_x];
            *out = ((u32)std::clamp(r >> 5, 0, 0xFF) << 24) |
                   ((u32)std::clamp(g >> 5, 0, 0xFF) << 16) |
                   ((u32)std::clamp(b >> 5, 0, 0xFF) << 8);
        }
    }
}

/// Simulates an incoming CDMA transfer. The N parameter is used to automatically convert 16-bit
/// formats to 8-bit.
template <std::size_t N>
static void ReceiveData(Host& memory, u8* output, ConversionBuffer& buf,
                        std::size_t amount_of_data) {
    const u8* input = memory.Mem(buf.address);

    std::size_t output_unit = buf.transfer_unit / N;
    ASSERT(amount_of_data % output_unit == 0);

    while (amount_of_data > 0) {
        for (std::size_t i = 0; i < output_unit; ++i) {
            output[i] = input[i * N];
        }

        output += output_unit;
        input += buf.transfer_unit + buf.gap;

        buf.address += buf.transfer_unit + buf.gap;
        buf.image_size -= buf.transfer_unit;
        amount_of_data -= output_unit;
    }
}

/// Convert intermediate RGB32 format to the final output format while simulating an outgoing CDMA
/// transfer.
template <OutputFormat output_format>
static void SendData(Host& memory, const u32* input, ConversionBuffer& buf,
                     int amount_of_data, u8 alpha) {

    u8* output = memory.Mem(buf.address);

    while (amount_of_data > 0) {
        u8* unit_end = output + buf.transfer_unit;
        while (output < unit_end) {
            u32 color = *input++;
            Common::Vec4<u8> col_vec{(u8)(color >> 24), (u8)(color >> 16), (u8)(color >> 8), alpha};

            if constexpr (output_format == OutputFormat::RGBA8) {
                Common::Color::EncodeRGBA8(col_vec, output);
                output += 4;
            } else if constexpr (output_format == OutputFormat::RGB8) {
                Common::Color::EncodeRGB8(col_vec, output);
                output += 3;
            } else if constexpr (output_format == OutputFormat::RGB5A1) {
                Common::Color::EncodeRGB5A1(col_vec, output);
                output += 2;
            } else if constexpr (output_format == OutputFormat::RGB565) {
                Common::Color::EncodeRGB565(col_vec, output);
                output += 2;
            } else {
                UNREACHABLE_MSG("Unknown Y2R output format {}", output_format);
            }

            amount_of_data -= 1;
        }

        output += buf.gap;
        buf.address += buf.transfer_unit + buf.gap;
        buf.image_size -= buf.transfer_unit;
    }
}

static const u8 linear_lut[TILE_SIZE] = {
    // clang-format off
     0,  1,  2,  3,  4,  5,  6,  7,
     8,  9, 10, 11, 12, 13, 14, 15,
    16, 17, 18, 19, 20, 21, 22, 23,
    24, 25, 26, 27, 28, 29, 30, 31,
    32, 33, 34, 35, 36, 37, 38, 39,
    40, 41, 42, 43, 44, 45, 46, 47,
    48, 49, 50, 51, 52, 53, 54, 55,
    56, 57, 58, 59, 60, 61, 62, 63,
    // clang-format on
};

static const u8 morton_lut[TILE_SIZE] = {
    // clang-format off
     0,  1,  4,  5, 16, 17, 20, 21,
     2,  3,  6,  7, 18, 19, 22, 23,
     8,  9, 12, 13, 24, 25, 28, 29,
    10, 11, 14, 15, 26, 27, 30, 31,
    32, 33, 36, 37, 48, 49, 52, 53,
    34, 35, 38, 39, 50, 51, 54, 55,
    40, 41, 44, 45, 56, 57, 60, 61,
    42, 43, 46, 47, 58, 59, 62, 63,
    // clang-format on
};

static void RotateTile0(const ImageTile& input, ImageTile& output, int height,
                        const u8 out_map[64]) {
    for (int i = 0; i < height * 8; ++i) {
        output[out_map[i]] = input[i];
    }
}

static void RotateTile90(const ImageTile& input, ImageTile& output, int height,
                         const u8 out_map[64]) {
    int out_i = 0;
    for (int x = 0; x < 8; ++x) {
        for (int y = height - 1; y >= 0; --y) {
            output[out_map[out_i++]] = input[y * 8 + x];
        }
    }
}

static void RotateTile180(const ImageTile& input, ImageTile& output, int height,
                          const u8 out_map[64]) {
    int out_i = 0;
    for (int i = height * 8 - 1; i >= 0; --i) {
        output[out_map[out_i++]] = input[i];
    }
}

static void RotateTile270(const ImageTile& input, ImageTile& output, int height,
                          const u8 out_map[64]) {
    int out_i = 0;
    for (int x = 8 - 1; x >= 0; --x) {
        for (int y = 0; y < height; ++y) {
            output[out_map[out_i++]] = input[y * 8 + x];
        }
    }
}

static void WriteTileToOutput(u32* output, const ImageTile& tile, int height, int line_stride) {
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < 8; ++x) {
            output[y * line_stride + x] = tile[y * 8 + x];
        }
    }
}


/**
 * Performs a Y2R colorspace conversion.
 *
 * The Y2R hardware implements hardware-accelerated YUV to RGB colorspace conversions. It is most
 * commonly used for video playback or to display camera input to the screen.
 *
 * The conversion process is quite configurable, and can be divided in distinct steps. From
 * observation, it appears that the hardware buffers a single 8-pixel tall strip of image data
 * internally and converts it in one go before writing to the output and loading the next strip.
 *
 * The steps taken to convert one strip of image data are:
 *
 * - The hardware receives data via CDMA (http://3dbrew.org/wiki/Corelink_DMA_Engines), which is
 *   presumably stored in one or more internal buffers. This process can be done in several separate
 *   transfers, as long as they don't exceed the size of the internal image buffer. This allows
 *   flexibility in input strides.
 * - The input data is decoded into a YUV tuple. Several formats are suported, see the `InputFormat`
 *   enum.
 * - The YUV tuple is converted, using fixed point calculations, to RGB. This step can be configured
 *   using a set of coefficients to support different colorspace standards. See `CoefficientSet`.
 * - The strip can be optionally rotated 90, 180 or 270 degrees. Since each strip is processed
 *   independently, this notably rotates each *strip*, not the entire image. This means that for 90
 *   or 270 degree rotations, the output will be in terms of several 8 x height images, and for any
 *   non-zero rotation the strips will have to be re-arranged so that the parts of the image will
 *   not be shuffled together. This limitation makes this a feature of somewhat dubious utility. 90
 *   or 270 degree rotations in images with non-even height don't seem to work properly.
 * - The data is converted to the output RGB format. See the `OutputFormat` enum.
 * - The data can be output either linearly line-by-line or in the swizzled 8x8 tile format used by
 *   the PICA. This is decided by the `BlockAlignment` enum. If 8x8 alignment is used, then the
 *   image must have a height divisible by 8. The image width must always be divisible by 8.
 * - The final data is then CDMAed out to main memory and the next image strip is processed. This
 *   offers the same flexibility as the input stage.
 *
 * In this implementation, to avoid the combinatorial explosion of parameter combinations, common
 * intermediate formats are used and where possible tables or parameters are used instead of
 * diverging code paths to keep the amount of branches in check. Some steps are also merged to
 * increase efficiency.
 *
 * Output for all valid settings combinations matches hardware, however output in some edge-cases
 * differs:
 *
 * - `Block8x8` alignment with non-mod8 height produces different garbage patterns on the last
 *   strip, especially when combined with rotation.
 * - Hardware, when using `Linear` alignment with a non-even height and 90 or 270 degree rotation
 *   produces misaligned output on the last strip. This implmentation produces output with the
 *   correct "expected" alignment.
 *
 * Hardware behaves strangely (doesn't fire the completion interrupt, for example) in these cases,
 * so they are believed to be invalid configurations anyway.
 */
static void PerformConversion(Host& memory, ConversionConfiguration cvt) {

    ASSERT(cvt.input_line_width % 8 == 0);
    ASSERT(cvt.block_alignment != BlockAlignment::Block8x8 || cvt.input_lines % 8 == 0);
    // Tiles per row
    std::size_t num_tiles = cvt.input_line_width / 8;
    ASSERT(num_tiles <= MAX_TILES);

    // Buffer used as a CDMA source/target.
    std::unique_ptr<u8[]> data_buffer(new u8[cvt.input_line_width * 8 * 4]);
    // Intermediate storage for decoded 8x8 image tiles. Always stored as RGB32.
    std::unique_ptr<ImageTile[]> tiles(new ImageTile[num_tiles]);
    ImageTile tmp_tile;

    // LUT used to remap writes to a tile. Used to allow linear or swizzled output without
    // requiring two different code paths.
    const u8* tile_remap = nullptr;
    switch (cvt.block_alignment) {
    case BlockAlignment::Linear:
        tile_remap = linear_lut;
        break;
    case BlockAlignment::Block8x8:
        tile_remap = morton_lut;
        break;
    }

    for (unsigned int y = 0; y < cvt.input_lines; y += 8) {
        unsigned int row_height = std::min(cvt.input_lines - y, 8u);

        // Total size in pixels of incoming data required for this strip.
        const std::size_t row_data_size = row_height * cvt.input_line_width;

        u8* input_Y = data_buffer.get();
        u8* input_U = input_Y + 8 * cvt.input_line_width;
        u8* input_V = input_U + 8 * cvt.input_line_width / 2;

        switch (cvt.input_format) {
        case InputFormat::YUV422_Indiv8:
            ReceiveData<1>(memory, input_Y, cvt.src_Y, row_data_size);
            ReceiveData<1>(memory, input_U, cvt.src_U, row_data_size / 2);
            ReceiveData<1>(memory, input_V, cvt.src_V, row_data_size / 2);
            ConvertYUVToRGB<InputFormat::YUV422_Indiv8>(input_Y, input_U, input_V, tiles.get(),
                                                        cvt.input_line_width, row_height,
                                                        cvt.coefficients);
            break;
        case InputFormat::YUV420_Indiv8:
            ReceiveData<1>(memory, input_Y, cvt.src_Y, row_data_size);
            ReceiveData<1>(memory, input_U, cvt.src_U, row_data_size / 4);
            ReceiveData<1>(memory, input_V, cvt.src_V, row_data_size / 4);
            ConvertYUVToRGB<InputFormat::YUV420_Indiv8>(input_Y, input_U, input_V, tiles.get(),
                                                        cvt.input_line_width, row_height,
                                                        cvt.coefficients);
            break;
        case InputFormat::YUV422_Indiv16:
            ReceiveData<2>(memory, input_Y, cvt.src_Y, row_data_size);
            ReceiveData<2>(memory, input_U, cvt.src_U, row_data_size / 2);
            ReceiveData<2>(memory, input_V, cvt.src_V, row_data_size / 2);
            ConvertYUVToRGB<InputFormat::YUV422_Indiv16>(input_Y, input_U, input_V, tiles.get(),
                                                         cvt.input_line_width, row_height,
                                                         cvt.coefficients);
            break;
        case InputFormat::YUV420_Indiv16:
            ReceiveData<2>(memory, input_Y, cvt.src_Y, row_data_size);
            ReceiveData<2>(memory, input_U, cvt.src_U, row_data_size / 4);
            ReceiveData<2>(memory, input_V, cvt.src_V, row_data_size / 4);
            ConvertYUVToRGB<InputFormat::YUV420_Indiv16>(input_Y, input_U, input_V, tiles.get(),
                                                         cvt.input_line_width, row_height,
                                                         cvt.coefficients);
            break;
        case InputFormat::YUYV422_Interleaved:
            input_U = nullptr;
            input_V = nullptr;
            ReceiveData<1>(memory, input_Y, cvt.src_YUYV, row_data_size * 2);
            ConvertYUVToRGB<InputFormat::YUYV422_Interleaved>(input_Y, input_U, input_V,
                                                              tiles.get(), cvt.input_line_width,
                                                              row_height, cvt.coefficients);
            break;
        default:
            UNREACHABLE_MSG("Unknown Y2R input format {}", cvt.input_format);
            return;
        }

        u32* output_buffer = reinterpret_cast<u32*>(data_buffer.get());

        for (std::size_t i = 0; i < num_tiles; ++i) {
            int image_strip_width = 0;
            int output_stride = 0;

            switch (cvt.rotation) {
            case Rotation::None:
                RotateTile0(tiles[i], tmp_tile, row_height, tile_remap);
                image_strip_width = cvt.input_line_width;
                output_stride = 8;
                break;
            case Rotation::Clockwise_90:
                RotateTile90(tiles[i], tmp_tile, row_height, tile_remap);
                image_strip_width = 8;
                output_stride = 8 * row_height;
                break;
            case Rotation::Clockwise_180:
                // For 180 and 270 degree rotations we also invert the order of tiles in the strip,
                // since the rotates are done individually on each tile.
                RotateTile180(tiles[num_tiles - i - 1], tmp_tile, row_height, tile_remap);
                image_strip_width = cvt.input_line_width;
                output_stride = 8;
                break;
            case Rotation::Clockwise_270:
                RotateTile270(tiles[num_tiles - i - 1], tmp_tile, row_height, tile_remap);
                image_strip_width = 8;
                output_stride = 8 * row_height;
                break;
            }

            switch (cvt.block_alignment) {
            case BlockAlignment::Linear:
                WriteTileToOutput(output_buffer, tmp_tile, row_height, image_strip_width);
                output_buffer += output_stride;
                break;
            case BlockAlignment::Block8x8:
                WriteTileToOutput(output_buffer, tmp_tile, 8, 8);
                output_buffer += TILE_SIZE;
                break;
            }
        }

        switch (cvt.output_format) {
        case OutputFormat::RGBA8:
            SendData<OutputFormat::RGBA8>(memory, reinterpret_cast<u32*>(data_buffer.get()),
                                          cvt.dst, static_cast<int>(row_data_size),
                                          static_cast<u8>(cvt.alpha));
            break;
        case OutputFormat::RGB8:
            SendData<OutputFormat::RGB8>(memory, reinterpret_cast<u32*>(data_buffer.get()), cvt.dst,
                                         static_cast<int>(row_data_size),
                                         static_cast<u8>(cvt.alpha));
            break;
        case OutputFormat::RGB5A1:
            SendData<OutputFormat::RGB5A1>(memory, reinterpret_cast<u32*>(data_buffer.get()),
                                           cvt.dst, static_cast<int>(row_data_size),
                                           static_cast<u8>(cvt.alpha));
            break;
        case OutputFormat::RGB565:
            SendData<OutputFormat::RGB565>(memory, reinterpret_cast<u32*>(data_buffer.get()),
                                           cvt.dst, static_cast<int>(row_data_size),
                                           static_cast<u8>(cvt.alpha));
            break;
        default:
            UNREACHABLE_MSG("Unknown Y2R output format {}", cvt.output_format);
            return;
        }
    }
}

// ---- the service ----

class Y2r final : public Service, public std::enable_shared_from_this<Y2r> {
public:
    explicit Y2r(Host& os_) : os(os_) {
        std::memset(static_cast<void*>(&conversion), 0, sizeof(conversion));
        completion_event = os.NewEvent(Reset::OneShot, "y2r: conversion done");
    }

    void Handle(Request& r) override {
        u32* const c = r.cmd;
        const auto ok = [&r] { r.Answer(1, 0); };
        const auto value = [&r, c](u32 v) {
            r.Answer(2, 0);
            c[2] = v;
        };
        const auto buffer = [c](ConversionBuffer& b) { // (address, size, bytes per line, gap; a process)
            b.address = c[1];
            b.image_size = c[2];
            b.transfer_unit = static_cast<u16>(c[3]);
            b.gap = static_cast<u16>(c[4]);
        };
        switch (r.Command()) {
        case 0x0001:
            conversion.input_format = static_cast<InputFormat>(c[1] & 0xFF);
            ok();
            break;
        case 0x0002:
            value(static_cast<u32>(conversion.input_format));
            break;
        case 0x0003:
            conversion.output_format = static_cast<OutputFormat>(c[1] & 0xFF);
            ok();
            break;
        case 0x0004:
            value(static_cast<u32>(conversion.output_format));
            break;
        case 0x0005:
            conversion.rotation = static_cast<Rotation>(c[1] & 0xFF);
            ok();
            break;
        case 0x0006:
            value(static_cast<u32>(conversion.rotation));
            break;
        case 0x0007:
            conversion.block_alignment = static_cast<BlockAlignment>(c[1] & 0xFF);
            ok();
            break;
        case 0x0008:
            value(static_cast<u32>(conversion.block_alignment));
            break;
        case 0x0009:
            spacial_dithering = (c[1] & 0xFF) != 0;
            ok();
            break;
        case 0x000A:
            value(spacial_dithering);
            break;
        case 0x000B:
            temporal_dithering = (c[1] & 0xFF) != 0;
            ok();
            break;
        case 0x000C:
            value(temporal_dithering);
            break;
        case 0x000D: // SetTransferEndInterrupt (on)
            transfer_end_interrupt = (c[1] & 0xFF) != 0;
            ok();
            break;
        case 0x000E:
            value(transfer_end_interrupt);
            break;
        case 0x000F: // GetTransferEndEvent
            r.Answer(1, 2);
            c[2] = CopyHandles(1);
            c[3] = os.Give(completion_event);
            break;
        case 0x0010:
            buffer(conversion.src_Y);
            ok();
            break;
        case 0x0011:
            buffer(conversion.src_U);
            ok();
            break;
        case 0x0012:
            buffer(conversion.src_V);
            ok();
            break;
        case 0x0013: // SetSendingYUYV: where the camera's picture is
            buffer(conversion.src_YUYV);
            ok();
            break;
        case 0x0014: // IsFinishedSending...: at once, always
        case 0x0015:
        case 0x0016:
        case 0x0017:
        case 0x0019: // IsFinishedReceiving
            value(1);
            break;
        case 0x0018: // SetReceiving: where the RGB picture goes
            buffer(conversion.dst);
            ok();
            break;
        case 0x001A:
            r.Answer(1, 0, conversion.SetInputLineWidth(c[1]));
            break;
        case 0x001B:
            value(conversion.input_line_width);
            break;
        case 0x001C:
            r.Answer(1, 0, conversion.SetInputLines(c[1]));
            break;
        case 0x001D:
            value(conversion.input_lines);
            break;
        case 0x001E: // SetCoefficient: the matrix, eight 16-bit numbers
            std::memcpy(conversion.coefficients.data(), &c[1], 16);
            ok();
            break;
        case 0x001F:
            r.Answer(5, 0);
            std::memcpy(&c[2], conversion.coefficients.data(), 16);
            break;
        case 0x0020:
            r.Answer(1, 0, conversion.SetStandardCoefficient(c[1]));
            break;
        case 0x0021: {
            const u32 index = c[1];
            if (index < standard_coefficients.size()) {
                r.Answer(5, 0);
                std::memcpy(&c[2], standard_coefficients[index].data(), 16);
            } else {
                r.Answer(1, 0, kInvalidEnumValue);
            }
            break;
        }
        case 0x0022:
            conversion.alpha = static_cast<u16>(c[1]);
            ok();
            break;
        case 0x0023:
            value(conversion.alpha);
            break;
        case 0x0024:
            std::memcpy(dithering_weights, &c[1], sizeof(dithering_weights));
            ok();
            break;
        case 0x0025:
            r.Answer(9, 0);
            std::memcpy(&c[2], dithering_weights, sizeof(dithering_weights));
            break;
        case 0x0026: { // StartConversion: done at once; the "done" event a little later
            const u32 total = conversion.input_lines * (conversion.dst.transfer_unit + conversion.dst.gap);
            os.Graphics().MemoryChanged(conversion.dst.address, total);
            PerformConversion(os, conversion);
            busy = true;
            serial++;
            os.AfterTicks(50000, [self = weak_from_this(), mine = serial] {
                if (const auto y2r = self.lock(); y2r && y2r->serial == mine && y2r->busy) {
                    y2r->os.Signal(y2r->completion_event);
                    y2r->busy = false;
                }
            });
            ok();
            break;
        }
        case 0x0027: // StopConversion
            if (busy) {
                busy = false;
                serial++;
            }
            ok();
            break;
        case 0x0028:
            value(busy);
            break;
        case 0x0029: { // SetPackageParameter: formats, rotation, alignment, sizes, matrix and alpha in one
            u8 p[12];
            std::memcpy(p, &c[1], 12);
            u16 width, lines, alpha;
            std::memcpy(&width, p + 4, 2);
            std::memcpy(&lines, p + 6, 2);
            std::memcpy(&alpha, p + 10, 2);
            conversion.input_format = static_cast<InputFormat>(p[0]);
            conversion.output_format = static_cast<OutputFormat>(p[1]);
            conversion.rotation = static_cast<Rotation>(p[2]);
            conversion.block_alignment = static_cast<BlockAlignment>(p[3]);
            u32 result = conversion.SetInputLineWidth(width);
            if (result == 0) {
                result = conversion.SetInputLines(lines);
            }
            if (result == 0) {
                result = conversion.SetStandardCoefficient(p[8]);
            }
            if (result == 0) {
                conversion.padding = p[9];
                conversion.alpha = alpha;
            }
            r.Answer(1, 0, result);
            break;
        }
        case 0x002A: // PingProcess
            value(0);
            break;
        case 0x002B: { // DriverInitialize: everything back to its start
            conversion.input_format = InputFormat::YUV422_Indiv8;
            conversion.output_format = OutputFormat::RGBA8;
            conversion.rotation = Rotation::None;
            conversion.block_alignment = BlockAlignment::Linear;
            conversion.coefficients.fill(0);
            conversion.SetInputLineWidth(1024);
            conversion.SetInputLines(1024);
            conversion.alpha = 0;
            const ConversionBuffer zero{};
            conversion.src_Y = conversion.src_U = conversion.src_V = conversion.dst = zero;
            os.Clear(completion_event);
            ok();
            break;
        }
        case 0x002C: // DriverFinalize
            ok();
            break;
        default:
            Unknown(r, "y2r:u");
        }
    }

private:
    Host& os;
    Obj completion_event;
    ConversionConfiguration conversion;
    u16 dithering_weights[16]{};
    bool temporal_dithering = false, transfer_end_interrupt = false, spacial_dithering = false, busy = false;
    u64 serial = 0; // of the conversion whose "done" is still to come
};

} // namespace

std::shared_ptr<Service> MakeY2r(Host& os) {
    return std::make_shared<Y2r>(os);
}

} // namespace Os
