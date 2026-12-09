// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License.

#include "pch.h"

#include "AnimatedImage.h"

#include <wincodecsdk.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <optional>

namespace Microsoft::ReactNative {

namespace {

// From wincodec.h/wincodecsdk.h, defined here so they need no GUID library.
constexpr GUID kContainerFormatGif = {0x1f8a5601, 0x7d4d, 0x4cbd, {0x9c, 0x82, 0x1b, 0xc8, 0xd4, 0xee, 0xb9, 0xa5}};
constexpr GUID kContainerFormatPng = {0x1b7cfaf4, 0x713f, 0x473c, {0xbb, 0xcd, 0x61, 0x37, 0x42, 0x5f, 0xae, 0xaf}};
constexpr GUID kContainerFormatWebp = {0xe094b0e2, 0x67f2, 0x45b3, {0xb0, 0xea, 0x11, 0x53, 0x37, 0xca, 0x7c, 0xf3}};
constexpr GUID kMetadataFormatWebpAnim = {0x6dc4fda6, 0x78e6, 0x4102, {0xae, 0x35, 0xbc, 0xfa, 0x1e, 0xdc, 0xc7, 0x8b}};
constexpr GUID kMetadataFormatWebpAnmf = {0x43c105ee, 0xb93b, 0x4abb, {0xb0, 0x03, 0xa0, 0x8c, 0x0d, 0x87, 0x04, 0x71}};

// Dispose operations, in APNG's numbering. GIF's are mapped onto these.
constexpr uint32_t kDisposeNone = 0;
constexpr uint32_t kDisposeBackground = 1;
constexpr uint32_t kDisposePrevious = 2;

constexpr uint8_t kPngSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};

// Browsers show frames with no or a tiny duration for 100ms, and files are authored for them.
uint32_t NormalizeDuration(uint32_t durationMs) noexcept {
  return durationMs <= 10 ? 100 : durationMs;
}

uint32_t ReadBigEndian32(const uint8_t *p) noexcept {
  return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3];
}

uint16_t ReadBigEndian16(const uint8_t *p) noexcept {
  return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

void WriteBigEndian32(std::vector<uint8_t> &out, uint32_t value) {
  out.push_back(static_cast<uint8_t>(value >> 24));
  out.push_back(static_cast<uint8_t>(value >> 16));
  out.push_back(static_cast<uint8_t>(value >> 8));
  out.push_back(static_cast<uint8_t>(value));
}

uint32_t Crc32(const uint8_t *data, size_t length, uint32_t crc = 0xffffffff) noexcept {
  static const auto table = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t n = 0; n < 256; n++) {
      uint32_t c = n;
      for (int k = 0; k < 8; k++) {
        c = (c & 1) ? 0xedb88320 ^ (c >> 1) : c >> 1;
      }
      t[n] = c;
    }
    return t;
  }();
  for (size_t i = 0; i < length; i++) {
    crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
  }
  return crc;
}

void WritePngChunk(std::vector<uint8_t> &out, const char type[4], const uint8_t *data, size_t length) {
  WriteBigEndian32(out, static_cast<uint32_t>(length));
  size_t typeStart = out.size();
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), data, data + length);
  WriteBigEndian32(out, Crc32(out.data() + typeStart, length + 4) ^ 0xffffffff);
}

std::optional<uint32_t> PropVariantToUInt(const PROPVARIANT &value) noexcept {
  switch (value.vt) {
    case VT_UI1:
      return value.bVal;
    case VT_UI2:
      return value.uiVal;
    case VT_UI4:
      return value.ulVal;
    case VT_UI8:
      return static_cast<uint32_t>(std::min<ULONGLONG>(value.uhVal.QuadPart, UINT32_MAX));
    case VT_I2:
      return value.iVal >= 0 ? std::optional<uint32_t>(value.iVal) : std::nullopt;
    case VT_I4:
      return value.lVal >= 0 ? std::optional<uint32_t>(value.lVal) : std::nullopt;
    default:
      return std::nullopt;
  }
}

std::optional<uint32_t> QueryUInt(IWICMetadataQueryReader *reader, const wchar_t *name) noexcept {
  if (!reader) {
    return std::nullopt;
  }
  PROPVARIANT value;
  PropVariantInit(&value);
  std::optional<uint32_t> result;
  if (SUCCEEDED(reader->GetMetadataByName(name, &value))) {
    result = PropVariantToUInt(value);
  }
  PropVariantClear(&value);
  return result;
}

// The first value of the metadata block with the given format (WebP's ANIM and ANMF chunks are only
// reachable as blocks; the Microsoft WebP decoder's query reader has no names for them).
std::optional<uint32_t> BlockUInt(IUnknown *container, const GUID &format) noexcept {
  winrt::com_ptr<IWICMetadataBlockReader> blockReader;
  if (FAILED(container->QueryInterface(IID_PPV_ARGS(blockReader.put())))) {
    return std::nullopt;
  }
  UINT count = 0;
  blockReader->GetCount(&count);
  for (UINT i = 0; i < count; i++) {
    winrt::com_ptr<IWICMetadataReader> reader;
    GUID readerFormat;
    if (FAILED(blockReader->GetReaderByIndex(i, reader.put())) || FAILED(reader->GetMetadataFormat(&readerFormat)) ||
        readerFormat != format) {
      continue;
    }
    PROPVARIANT schema, id, value;
    PropVariantInit(&schema);
    PropVariantInit(&id);
    PropVariantInit(&value);
    std::optional<uint32_t> result;
    if (SUCCEEDED(reader->GetValueByIndex(0, &schema, &id, &value))) {
      result = PropVariantToUInt(value);
    }
    PropVariantClear(&schema);
    PropVariantClear(&id);
    PropVariantClear(&value);
    return result;
  }
  return std::nullopt;
}

bool ReadAllBytes(IStream *stream, std::vector<uint8_t> &bytes) noexcept {
  STATSTG stat{};
  if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart > UINT32_MAX) {
    return false;
  }
  bytes.resize(static_cast<size_t>(stat.cbSize.QuadPart));
  LARGE_INTEGER zero{};
  if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) {
    return false;
  }
  size_t offset = 0;
  while (offset < bytes.size()) {
    ULONG read = 0;
    HRESULT hr = stream->Read(bytes.data() + offset, static_cast<ULONG>(bytes.size() - offset), &read);
    if (FAILED(hr) || read == 0) {
      break;
    }
    offset += read;
  }
  bytes.resize(offset);
  return !bytes.empty();
}

// Whether a PNG stream has an acTL chunk before its image data, which makes it an APNG. Reads only the
// chunk headers.
bool PngHasAnimationControl(IStream *stream) noexcept {
  LARGE_INTEGER zero{};
  if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) {
    return false;
  }
  uint8_t signature[8];
  ULONG read = 0;
  if (FAILED(stream->Read(signature, 8, &read)) || read != 8 || memcmp(signature, kPngSignature, 8) != 0) {
    return false;
  }
  for (int chunks = 0; chunks < 1000; chunks++) {
    uint8_t header[8];
    if (FAILED(stream->Read(header, 8, &read)) || read != 8) {
      return false;
    }
    uint32_t length = ReadBigEndian32(header);
    if (memcmp(header + 4, "acTL", 4) == 0) {
      return true;
    }
    if (memcmp(header + 4, "IDAT", 4) == 0 || memcmp(header + 4, "IEND", 4) == 0) {
      return false;
    }
    LARGE_INTEGER skip;
    skip.QuadPart = static_cast<LONGLONG>(length) + 4; // data and CRC
    if (FAILED(stream->Seek(skip, STREAM_SEEK_CUR, nullptr))) {
      return false;
    }
  }
  return false;
}

bool ParseApng(AnimatedImage &image) noexcept {
  const auto &bytes = image.bytes;
  if (bytes.size() < 8 || memcmp(bytes.data(), kPngSignature, 8) != 0) {
    return false;
  }
  bool haveAnimationControl = false;
  bool seenImageData = false;
  ApngFrameInfo *frame = nullptr;
  size_t pos = 8;
  while (pos + 12 <= bytes.size()) {
    uint32_t length = ReadBigEndian32(&bytes[pos]);
    if (length > bytes.size() - pos - 12) {
      return false;
    }
    const uint8_t *type = &bytes[pos + 4];
    const uint8_t *data = &bytes[pos + 8];
    if (memcmp(type, "IHDR", 4) == 0) {
      if (length != 13) {
        return false;
      }
      image.apngHeader.assign(data, data + 13);
      image.width = ReadBigEndian32(data);
      image.height = ReadBigEndian32(data + 4);
    } else if (memcmp(type, "acTL", 4) == 0) {
      if (length != 8) {
        return false;
      }
      haveAnimationControl = true;
      image.playCount = ReadBigEndian32(data + 4);
    } else if (memcmp(type, "fcTL", 4) == 0) {
      if (length != 26) {
        return false;
      }
      auto &next = image.apngFrames.emplace_back();
      next.width = ReadBigEndian32(data + 4);
      next.height = ReadBigEndian32(data + 8);
      next.x = ReadBigEndian32(data + 12);
      next.y = ReadBigEndian32(data + 16);
      uint16_t delayNumerator = ReadBigEndian16(data + 20);
      uint16_t delayDenominator = ReadBigEndian16(data + 22);
      next.durationMs = NormalizeDuration(delayNumerator * 1000u / (delayDenominator ? delayDenominator : 100u));
      next.disposeOp = data[24];
      next.blendOp = data[25];
      if (next.width == 0 || next.height == 0 || next.x > image.width || next.y > image.height ||
          next.width > image.width - next.x || next.height > image.height - next.y) {
        return false;
      }
      frame = &next;
    } else if (memcmp(type, "IDAT", 4) == 0) {
      // Image data before any fcTL is a default image that isn't part of the animation.
      seenImageData = true;
      if (frame) {
        frame->data.emplace_back(pos + 8, length);
      }
    } else if (memcmp(type, "fdAT", 4) == 0) {
      if (!frame || length < 4) {
        return false;
      }
      frame->data.emplace_back(pos + 12, length - 4);
    } else if (memcmp(type, "IEND", 4) == 0) {
      break;
    } else if (!seenImageData) {
      // PLTE, tRNS, gAMA, iCCP, ...: needed to decode every frame.
      image.apngSharedChunks.emplace_back(pos, length + 12);
    }
    pos += length + 12;
  }

  // Frames without data come from truncated files; drop them rather than fail the whole image.
  image.apngFrames.erase(
      std::remove_if(
          image.apngFrames.begin(), image.apngFrames.end(), [](const ApngFrameInfo &f) { return f.data.empty(); }),
      image.apngFrames.end());
  image.frameCount = static_cast<uint32_t>(image.apngFrames.size());
  return haveAnimationControl && image.apngHeader.size() == 13 && image.frameCount > 1;
}

} // namespace

std::shared_ptr<AnimatedImage>
AnimatedImage::TryCreate(IWICImagingFactory *factory, IWICBitmapDecoder *decoder, IStream *stream) noexcept {
  try {
    GUID container;
    UINT frameCount = 0;
    if (FAILED(decoder->GetContainerFormat(&container)) || FAILED(decoder->GetFrameCount(&frameCount))) {
      return nullptr;
    }
    bool gif = container == kContainerFormatGif && frameCount > 1;
    bool webp = container == kContainerFormatWebp && frameCount > 1;
    bool png = container == kContainerFormatPng;
    if (!gif && !webp && !png) {
      return nullptr;
    }

    LARGE_INTEGER zero{};
    ULARGE_INTEGER position{};
    if (FAILED(stream->Seek(zero, STREAM_SEEK_CUR, &position))) {
      return nullptr;
    }
    // Put the stream back where the caller's decoder left it.
    struct RestorePosition {
      IStream *stream;
      ULARGE_INTEGER position;
      ~RestorePosition() {
        LARGE_INTEGER offset;
        offset.QuadPart = static_cast<LONGLONG>(position.QuadPart);
        stream->Seek(offset, STREAM_SEEK_SET, nullptr);
      }
    } restore{stream, position};

    if (png && !PngHasAnimationControl(stream)) {
      return nullptr;
    }

    auto image = std::make_shared<AnimatedImage>();
    image->factory.copy_from(factory);
    if (!ReadAllBytes(stream, image->bytes)) {
      return nullptr;
    }

    if (gif) {
      image->format = Format::Gif;
      image->frameCount = frameCount;
      winrt::com_ptr<IWICMetadataQueryReader> reader;
      decoder->GetMetadataQueryReader(reader.put());
      image->width = QueryUInt(reader.get(), L"/logscrdesc/Width").value_or(0);
      image->height = QueryUInt(reader.get(), L"/logscrdesc/Height").value_or(0);
      if (image->width == 0 || image->height == 0) {
        winrt::com_ptr<IWICBitmapFrameDecode> first;
        winrt::check_hresult(decoder->GetFrame(0, first.put()));
        winrt::check_hresult(first->GetSize(&image->width, &image->height));
      }
      // The NETSCAPE2.0 extension's loop count says how many times to repeat after the first play
      // (0 = forever). Without it a GIF plays once.
      image->playCount = 1;
      PROPVARIANT data;
      PropVariantInit(&data);
      if (reader && SUCCEEDED(reader->GetMetadataByName(L"/appext/Data", &data)) && data.vt == (VT_UI1 | VT_VECTOR) &&
          data.caub.cElems >= 4 && data.caub.pElems[0] >= 3 && data.caub.pElems[1] == 1) {
        uint32_t loops = data.caub.pElems[2] | (data.caub.pElems[3] << 8);
        image->playCount = loops == 0 ? 0 : loops + 1;
      }
      PropVariantClear(&data);
    } else if (webp) {
      // The Microsoft WebP decoder composites every frame onto the full canvas.
      image->format = Format::Webp;
      image->frameCount = frameCount;
      winrt::com_ptr<IWICBitmapFrameDecode> first;
      winrt::check_hresult(decoder->GetFrame(0, first.put()));
      winrt::check_hresult(first->GetSize(&image->width, &image->height));
      image->playCount = BlockUInt(decoder, kMetadataFormatWebpAnim).value_or(0);
    } else {
      image->format = Format::Apng;
      if (!ParseApng(*image)) {
        return nullptr;
      }
    }

    if (image->width == 0 || image->height == 0 || image->width > 16384 || image->height > 16384) {
      return nullptr;
    }
    return image;
  } catch (...) {
    return nullptr;
  }
}

AnimatedImageReader::AnimatedImageReader(std::shared_ptr<const AnimatedImage> image) noexcept
    : m_image(std::move(image)) {}

AnimatedImageFrame AnimatedImageReader::Next() {
  if (m_next >= m_image->frameCount) {
    m_next = 0;
  }
  if (m_next == 0) {
    ResetCanvas();
  }
  AnimatedImageFrame frame;
  switch (m_image->format) {
    case AnimatedImage::Format::Gif:
      frame = NextGif();
      break;
    case AnimatedImage::Format::Webp:
      frame = NextWebp();
      break;
    case AnimatedImage::Format::Apng:
      frame = NextApng();
      break;
  }
  m_decodedAny = true;
  m_next++;
  frame.isLastFrame = m_next >= m_image->frameCount;
  return frame;
}

void AnimatedImageReader::EnsureDecoder() {
  if (m_decoder) {
    return;
  }
  winrt::check_hresult(m_image->factory->CreateStream(m_stream.put()));
  winrt::check_hresult(m_stream->InitializeFromMemory(
      const_cast<BYTE *>(m_image->bytes.data()), static_cast<DWORD>(m_image->bytes.size())));
  winrt::check_hresult(m_image->factory->CreateDecoderFromStream(
      m_stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, m_decoder.put()));
}

void AnimatedImageReader::ResetCanvas() noexcept {
  if (m_image->format != AnimatedImage::Format::Webp) {
    m_canvas.assign(static_cast<size_t>(m_image->width) * m_image->height * 4, 0);
  }
  m_savedCanvas.clear();
  m_disposeOp = kDisposeNone;
}

void AnimatedImageReader::ClearRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height) noexcept {
  x = std::min(x, m_image->width);
  y = std::min(y, m_image->height);
  width = std::min(width, m_image->width - x);
  height = std::min(height, m_image->height - y);
  for (uint32_t row = 0; row < height; row++) {
    memset(&m_canvas[(static_cast<size_t>(y + row) * m_image->width + x) * 4], 0, static_cast<size_t>(width) * 4);
  }
}

void AnimatedImageReader::DrawPixels(
    const std::vector<uint8_t> &pixels,
    uint32_t x,
    uint32_t y,
    uint32_t width,
    uint32_t height,
    bool blendOver) noexcept {
  if (x >= m_image->width || y >= m_image->height) {
    return;
  }
  uint32_t visibleWidth = std::min(width, m_image->width - x);
  uint32_t visibleHeight = std::min(height, m_image->height - y);
  for (uint32_t row = 0; row < visibleHeight; row++) {
    const uint8_t *src = &pixels[static_cast<size_t>(row) * width * 4];
    uint8_t *dst = &m_canvas[(static_cast<size_t>(y + row) * m_image->width + x) * 4];
    if (!blendOver) {
      memcpy(dst, src, static_cast<size_t>(visibleWidth) * 4);
      continue;
    }
    for (uint32_t col = 0; col < visibleWidth; col++, src += 4, dst += 4) {
      uint32_t alpha = src[3];
      if (alpha == 255) {
        memcpy(dst, src, 4);
      } else if (alpha != 0) {
        // Premultiplied source-over.
        uint32_t inverse = 255 - alpha;
        for (int c = 0; c < 4; c++) {
          dst[c] = static_cast<uint8_t>(src[c] + (dst[c] * inverse + 127) / 255);
        }
      }
    }
  }
}

winrt::com_ptr<IWICBitmap> AnimatedImageReader::CanvasBitmap() {
  winrt::com_ptr<IWICBitmap> bitmap;
  winrt::check_hresult(m_image->factory->CreateBitmapFromMemory(
      m_image->width,
      m_image->height,
      GUID_WICPixelFormat32bppPBGRA,
      m_image->width * 4,
      static_cast<UINT>(m_canvas.size()),
      m_canvas.data(),
      bitmap.put()));
  return bitmap;
}

namespace {

std::vector<uint8_t> DecodeToPremultipliedBgra(IWICImagingFactory *factory, IWICBitmapSource *source) {
  UINT width = 0, height = 0;
  winrt::check_hresult(source->GetSize(&width, &height));
  winrt::com_ptr<IWICFormatConverter> converter;
  winrt::check_hresult(factory->CreateFormatConverter(converter.put()));
  winrt::check_hresult(converter->Initialize(
      source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0f, WICBitmapPaletteTypeCustom));
  std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
  winrt::check_hresult(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data()));
  return pixels;
}

} // namespace

AnimatedImageFrame AnimatedImageReader::NextGif() {
  EnsureDecoder();
  winrt::com_ptr<IWICBitmapFrameDecode> source;
  winrt::check_hresult(m_decoder->GetFrame(m_next, source.put()));

  winrt::com_ptr<IWICMetadataQueryReader> metadata;
  source->GetMetadataQueryReader(metadata.put());
  UINT width = 0, height = 0;
  winrt::check_hresult(source->GetSize(&width, &height));
  uint32_t x = QueryUInt(metadata.get(), L"/imgdesc/Left").value_or(0);
  uint32_t y = QueryUInt(metadata.get(), L"/imgdesc/Top").value_or(0);
  uint32_t delay = QueryUInt(metadata.get(), L"/grctlext/Delay").value_or(0); // in 10ms units
  uint32_t disposal = QueryUInt(metadata.get(), L"/grctlext/Disposal").value_or(0);

  if (m_disposeOp == kDisposeBackground) {
    ClearRect(m_disposeRect[0], m_disposeRect[1], m_disposeRect[2], m_disposeRect[3]);
  } else if (m_disposeOp == kDisposePrevious && !m_savedCanvas.empty()) {
    m_canvas = m_savedCanvas;
  }

  m_disposeOp = disposal == 2 ? kDisposeBackground : disposal == 3 ? kDisposePrevious : kDisposeNone;
  m_disposeRect[0] = x;
  m_disposeRect[1] = y;
  m_disposeRect[2] = width;
  m_disposeRect[3] = height;
  if (m_disposeOp == kDisposePrevious) {
    m_savedCanvas = m_canvas;
  }

  // GIF transparency is all-or-nothing, so drawing over keeps the pixels under transparent ones.
  DrawPixels(DecodeToPremultipliedBgra(m_image->factory.get(), source.get()), x, y, width, height, true);

  AnimatedImageFrame frame;
  frame.bitmap = CanvasBitmap();
  frame.durationMs = NormalizeDuration(delay * 10);
  return frame;
}

AnimatedImageFrame AnimatedImageReader::NextWebp() {
  EnsureDecoder();
  winrt::com_ptr<IWICBitmapFrameDecode> source;
  winrt::check_hresult(m_decoder->GetFrame(m_next, source.put()));

  winrt::com_ptr<IWICFormatConverter> converter;
  winrt::check_hresult(m_image->factory->CreateFormatConverter(converter.put()));
  winrt::check_hresult(converter->Initialize(
      source.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0f, WICBitmapPaletteTypeCustom));

  AnimatedImageFrame frame;
  winrt::check_hresult(
      m_image->factory->CreateBitmapFromSource(converter.get(), WICBitmapCacheOnLoad, frame.bitmap.put()));
  frame.durationMs = NormalizeDuration(BlockUInt(source.get(), kMetadataFormatWebpAnmf).value_or(0));
  return frame;
}

AnimatedImageFrame AnimatedImageReader::NextApng() {
  const auto &info = m_image->apngFrames[m_next];
  const auto &bytes = m_image->bytes;

  // Each frame is decoded as a standalone PNG: the IHDR at the frame's size, the shared chunks, and
  // the frame's data as IDAT.
  std::vector<uint8_t> png(kPngSignature, kPngSignature + 8);
  std::vector<uint8_t> header = m_image->apngHeader;
  header[0] = static_cast<uint8_t>(info.width >> 24);
  header[1] = static_cast<uint8_t>(info.width >> 16);
  header[2] = static_cast<uint8_t>(info.width >> 8);
  header[3] = static_cast<uint8_t>(info.width);
  header[4] = static_cast<uint8_t>(info.height >> 24);
  header[5] = static_cast<uint8_t>(info.height >> 16);
  header[6] = static_cast<uint8_t>(info.height >> 8);
  header[7] = static_cast<uint8_t>(info.height);
  WritePngChunk(png, "IHDR", header.data(), header.size());
  for (const auto &[offset, length] : m_image->apngSharedChunks) {
    png.insert(png.end(), bytes.begin() + offset, bytes.begin() + offset + length);
  }
  for (const auto &[offset, length] : info.data) {
    WritePngChunk(png, "IDAT", bytes.data() + offset, length);
  }
  WritePngChunk(png, "IEND", nullptr, 0);

  winrt::com_ptr<IWICStream> stream;
  winrt::check_hresult(m_image->factory->CreateStream(stream.put()));
  winrt::check_hresult(stream->InitializeFromMemory(png.data(), static_cast<DWORD>(png.size())));
  winrt::com_ptr<IWICBitmapDecoder> decoder;
  winrt::check_hresult(
      m_image->factory->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put()));
  winrt::com_ptr<IWICBitmapFrameDecode> source;
  winrt::check_hresult(decoder->GetFrame(0, source.put()));
  auto pixels = DecodeToPremultipliedBgra(m_image->factory.get(), source.get());

  if (m_disposeOp == kDisposeBackground) {
    ClearRect(m_disposeRect[0], m_disposeRect[1], m_disposeRect[2], m_disposeRect[3]);
  } else if (m_disposeOp == kDisposePrevious && !m_savedCanvas.empty()) {
    m_canvas = m_savedCanvas;
  }

  // The first frame has no previous canvas to go back to, so APNG treats "previous" as "background".
  m_disposeOp = info.disposeOp;
  if (m_disposeOp == kDisposePrevious && m_next == 0) {
    m_disposeOp = kDisposeBackground;
  }
  m_disposeRect[0] = info.x;
  m_disposeRect[1] = info.y;
  m_disposeRect[2] = info.width;
  m_disposeRect[3] = info.height;
  if (m_disposeOp == kDisposePrevious) {
    m_savedCanvas = m_canvas;
  }

  DrawPixels(pixels, info.x, info.y, info.width, info.height, info.blendOp == 1);

  AnimatedImageFrame frame;
  frame.bitmap = CanvasBitmap();
  frame.durationMs = info.durationMs;
  return frame;
}

} // namespace Microsoft::ReactNative
