// ITU-T T.81 Lossless JPEG (SOF3 / LJ92) encoder & decoder for Adobe CinemaDNG
// (TIFF Compression = 7, 2-component interleaved Bayer RG/GB, Predictor 1).
// Compatible with Blackmagic CinemaDNG, DaVinci Resolve, Adobe Camera Raw,
// Lightroom, LibRaw, and dcraw.
#pragma once

#include <cstdint>
#include <vector>

#include "core/result.h"

namespace lb {

// Encode a Bayer CFA frame (width x height, width even, 2-component interleaved)
// into a standard ITU-T T.81 Lossless JPEG (SOF3, Predictor Ss=1) bitstream.
//   samples   : width * height values in range [0, (1 << precision) - 1]
//   precision : 8, 10, 12, or 16 bits per sample
Result<std::vector<uint8_t>> lj92_encode_bayer(const uint16_t* samples,
                                               uint32_t width,
                                               uint32_t height,
                                               uint8_t precision);

// Decode a 2-component Bayer Lossless JPEG (SOF3, Predictor Ss=1) bitstream back
// to width * height samples (used for round-trip verification & tests).
Result<std::vector<uint16_t>> lj92_decode_bayer(const uint8_t* data,
                                                size_t len,
                                                uint32_t expected_width,
                                                uint32_t expected_height,
                                                uint8_t* precision_out = nullptr);

}  // namespace lb
