// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License.

#pragma once

#include <propidl.h>
#include <wincodec.h>
#include <winrt/base.h>

namespace Microsoft::ReactNative {

// The EXIF orientation (1-8) of a decoded frame, or 1 when it has none. WIC never applies it, so a
// camera photo stored sideways or a picture an editor mirrored by tag alone would draw as stored,
// where browsers, Android and iOS turn it upright.
inline uint16_t ImageOrientation(IWICBitmapFrameDecode *frame) noexcept {
  winrt::com_ptr<IWICMetadataQueryReader> reader;
  if (FAILED(frame->GetMetadataQueryReader(reader.put())) || !reader) {
    return 1;
  }
  // The photo policy covers JPEG, TIFF and HEIF; the raw paths are the JPEG and TIFF tag itself.
  for (auto query : {L"System.Photo.Orientation", L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}"}) {
    PROPVARIANT value;
    PropVariantInit(&value);
    uint16_t orientation = 0;
    if (SUCCEEDED(reader->GetMetadataByName(query, &value)) && value.vt == VT_UI2) {
      orientation = value.uiVal;
    }
    PropVariantClear(&value);
    if (orientation >= 1 && orientation <= 8) {
      return orientation;
    }
  }
  return 1;
}

// Whether an EXIF orientation swaps the stored width and height.
inline bool ImageOrientationSwapsSize(uint16_t orientation) noexcept {
  return orientation >= 5 && orientation <= 8;
}

// Returns the source turned upright for an EXIF orientation, or the source itself for 1. The
// rotation comes first and a mirror second, each in its own WIC flip-rotator, so the result doesn't
// depend on the order WIC would apply a combined option in. Width and height swap for 5-8.
// A flip-rotator reads its source a pixel at a time, which a decoder or scaler serves a scanline at a
// time: pass an IWICBitmap already in memory when the pixels will be read, not just the size.
inline winrt::com_ptr<IWICBitmapSource>
OrientedBitmapSource(IWICImagingFactory *factory, IWICBitmapSource *source, uint16_t orientation) {
  WICBitmapTransformOptions rotation = WICBitmapTransformRotate0;
  bool mirror = false;
  switch (orientation) {
    case 2: // mirrored left to right
      mirror = true;
      break;
    case 3: // upside down
      rotation = WICBitmapTransformRotate180;
      break;
    case 4: // mirrored top to bottom: a half turn, then a mirror left to right
      rotation = WICBitmapTransformRotate180;
      mirror = true;
      break;
    case 5: // transposed: a quarter turn clockwise, then a mirror left to right
      rotation = WICBitmapTransformRotate90;
      mirror = true;
      break;
    case 6: // stored a quarter turn anticlockwise
      rotation = WICBitmapTransformRotate90;
      break;
    case 7: // transversed: a quarter turn anticlockwise, then a mirror left to right
      rotation = WICBitmapTransformRotate270;
      mirror = true;
      break;
    case 8: // stored a quarter turn clockwise
      rotation = WICBitmapTransformRotate270;
      break;
  }

  winrt::com_ptr<IWICBitmapSource> result;
  result.copy_from(source);
  if (rotation != WICBitmapTransformRotate0) {
    winrt::com_ptr<IWICBitmapFlipRotator> rotator;
    winrt::check_hresult(factory->CreateBitmapFlipRotator(rotator.put()));
    winrt::check_hresult(rotator->Initialize(result.get(), rotation));
    result = rotator;
  }
  if (mirror) {
    winrt::com_ptr<IWICBitmapFlipRotator> flipper;
    winrt::check_hresult(factory->CreateBitmapFlipRotator(flipper.put()));
    winrt::check_hresult(flipper->Initialize(result.get(), WICBitmapTransformFlipHorizontal));
    result = flipper;
  }
  return result;
}

} // namespace Microsoft::ReactNative
