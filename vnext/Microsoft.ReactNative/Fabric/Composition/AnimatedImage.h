// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License.

#pragma once

#include <wincodec.h>
#include <winrt/base.h>
#include <memory>
#include <vector>

namespace Microsoft::ReactNative {

struct ApngFrameInfo {
  uint32_t x{0};
  uint32_t y{0};
  uint32_t width{0};
  uint32_t height{0};
  uint32_t durationMs{0};
  uint8_t disposeOp{0};
  uint8_t blendOp{0};
  // Offset and length of each zlib data span (IDAT or fdAT payload) in the encoded bytes.
  std::vector<std::pair<size_t, size_t>> data;
};

// An image with more than one frame: an animated GIF, an animated WebP or an APNG. Holds the encoded
// bytes, so every view showing it can decode its own frames with an AnimatedImageReader.
struct AnimatedImage {
  enum class Format { Gif, Webp, Apng };

  // Returns nullptr for still images. Reads the encoded bytes out of the stream when the image is
  // animated, and leaves the stream's position where it was.
  static std::shared_ptr<AnimatedImage>
  TryCreate(IWICImagingFactory *factory, IWICBitmapDecoder *decoder, IStream *stream) noexcept;

  Format format{Format::Gif};
  winrt::com_ptr<IWICImagingFactory> factory;
  std::vector<uint8_t> bytes;
  uint32_t width{0};
  uint32_t height{0};
  uint32_t frameCount{0};
  // How many times the animation plays; 0 plays it forever.
  uint32_t playCount{0};

  // APNG: the IHDR payload and the chunks (PLTE, tRNS, gAMA, ...) every frame's PNG needs.
  std::vector<uint8_t> apngHeader;
  std::vector<std::pair<size_t, size_t>> apngSharedChunks;
  std::vector<ApngFrameInfo> apngFrames;
};

struct AnimatedImageFrame {
  winrt::com_ptr<IWICBitmap> bitmap; // 32bppPBGRA, the full canvas
  uint32_t durationMs{0};
  bool isLastFrame{false};
};

// Decodes an AnimatedImage's frames in order, compositing each onto the canvas, and starts over after
// the last one. Frames must be read in order: WebP and GIF decode cheaply only from the previous frame.
// Not thread-safe; use it from one thread at a time.
struct AnimatedImageReader {
  explicit AnimatedImageReader(std::shared_ptr<const AnimatedImage> image) noexcept;

  // Throws winrt::hresult_error if the frame cannot be decoded.
  AnimatedImageFrame Next();

  bool IsAtStart() const noexcept {
    return m_next == 0 && !m_decodedAny;
  }

 private:
  AnimatedImageFrame NextGif();
  AnimatedImageFrame NextWebp();
  AnimatedImageFrame NextApng();
  void EnsureDecoder();
  void ResetCanvas() noexcept;
  void ClearRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height) noexcept;
  void DrawPixels(
      const std::vector<uint8_t> &pixels,
      uint32_t x,
      uint32_t y,
      uint32_t width,
      uint32_t height,
      bool blendOver) noexcept;
  winrt::com_ptr<IWICBitmap> CanvasBitmap();

  std::shared_ptr<const AnimatedImage> m_image;
  winrt::com_ptr<IWICStream> m_stream;
  winrt::com_ptr<IWICBitmapDecoder> m_decoder;
  uint32_t m_next{0};
  bool m_decodedAny{false};

  // The composited canvas (GIF, APNG), and what the previous frame asked to be disposed.
  std::vector<uint8_t> m_canvas;
  std::vector<uint8_t> m_savedCanvas;
  uint32_t m_disposeOp{0};
  uint32_t m_disposeRect[4]{};
};

} // namespace Microsoft::ReactNative
